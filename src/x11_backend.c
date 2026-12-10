/*
 * TermmiK
 * Copyright (C) 2026 SfymmiK
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "backend.h"
#include "config.h"
#include "render.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <X11/extensions/XShm.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static Display *g_dpy;
static Window g_win;
static GC g_gc;
static XImage *g_ximage;
static XShmSegmentInfo g_shminfo;
static int g_shm_supported = 0;
static Visual *g_visual;
static int g_depth;
static int x11_gl_active = 0;

static char *x11_clipboard_text = NULL;
static Atom atom_CLIPBOARD, atom_UTF8_STRING, atom_TARGETS, atom_PRIMARY;
static Atom x11_paste_target = None; // tracks in-flight paste conversion

static void x11_destroy_buffer(void);
static int x11_create_buffer(void);

static void x11_set_clipboard(const char *text) {
    if (x11_clipboard_text) free(x11_clipboard_text);
    x11_clipboard_text = strdup(text);
    XSetSelectionOwner(g_dpy, atom_CLIPBOARD, g_win, CurrentTime);
    // Selecting text traditionally fills PRIMARY too; that is what
    // middle-click pastes in other programs.
    if (atom_PRIMARY) XSetSelectionOwner(g_dpy, atom_PRIMARY, g_win, CurrentTime);
}

static void x11_get_clipboard(void) {
    x11_paste_target = atom_UTF8_STRING;
    XConvertSelection(g_dpy, atom_CLIPBOARD, atom_UTF8_STRING, atom_CLIPBOARD, g_win, CurrentTime);
}

// Middle click: paste the PRIMARY selection. The reply is handled by the same
// SelectionNotify path; the event carries the selection it belongs to.
static void x11_get_primary(void) {
    x11_paste_target = atom_UTF8_STRING;
    XConvertSelection(g_dpy, atom_PRIMARY, atom_UTF8_STRING, atom_CLIPBOARD, g_win, CurrentTime);
}

static int x11_get_timer_fd(void) {
    return -1; // X11 does key repeats automatically
}

static int x11_init(const char *font_pattern) {
    (void)font_pattern; // Fonts are handled by render.c
    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) return -1;

    // HiDPI: X11 has no per-window scale, but toolkits announce the display
    // density through Xft.dpi. Apply it as a scale factor before any cell
    // metrics are used (window sizing / font rasterization happen below).
    char *dpi_str = XGetDefault(g_dpy, "Xft", "dpi");
    if (dpi_str) {
        float dpi = (float)atof(dpi_str);
        if (dpi >= 120.0f) {
            float scale = dpi / 96.0f;
            if (scale > 4.0f) scale = 4.0f;
            term_set_scale(scale);
        }
    }

    int screen = DefaultScreen(g_dpy);
    Window root = RootWindow(g_dpy, screen);

    XVisualInfo vinfo;
    if (g_config.opacity < 1.0f && XMatchVisualInfo(g_dpy, screen, 32, TrueColor, &vinfo)) {
        g_visual = vinfo.visual;
        g_depth = vinfo.depth;
    } else {
        g_visual = DefaultVisual(g_dpy, screen);
        g_depth = DefaultDepth(g_dpy, screen);
    }
    
    XSetWindowAttributes attr;
    attr.colormap = XCreateColormap(g_dpy, root, g_visual, AllocNone);
    attr.border_pixel = 0;
    attr.background_pixel = 0;
    attr.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | StructureNotifyMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | FocusChangeMask | LeaveWindowMask;

    // Size the initial window relative to the screen (window_scale), matching
    // the Wayland backend behavior.
    {
        float scale = g_config.window_scale;
        if (scale <= 0.05f || scale > 1.0f) scale = 0.9f;
        int sw = DisplayWidth(g_dpy, screen);
        int sh = DisplayHeight(g_dpy, screen);
        int cols = (int)(sw * scale - g_config.padding_left - g_config.padding_right) / g_cell_width;
        int rows = (int)(sh * scale - g_config.padding_top - g_config.padding_bottom) / g_cell_height;
        if (cols < 1) cols = 1;
        if (rows < 1) rows = 1;
        g_width = cols * g_cell_width + g_config.padding_left + g_config.padding_right;
        g_height = rows * g_cell_height + g_config.padding_top + g_config.padding_bottom;
    }

    g_win = XCreateWindow(g_dpy, root, 0, 0, g_width, g_height, 0,
                          g_depth, InputOutput, g_visual,
                          CWColormap | CWBorderPixel | CWBackPixel | CWEventMask, &attr);

    atom_CLIPBOARD = XInternAtom(g_dpy, "CLIPBOARD", False);
    atom_PRIMARY = XInternAtom(g_dpy, "PRIMARY", False);
    atom_UTF8_STRING = XInternAtom(g_dpy, "UTF8_STRING", False);
    atom_TARGETS = XInternAtom(g_dpy, "TARGETS", False);

    XClassHint *class_hint = XAllocClassHint();
    if (class_hint) {
        class_hint->res_name = "TermmiK";
        class_hint->res_class = "TermmiK";
        XSetClassHint(g_dpy, g_win, class_hint);
        XFree(class_hint);
    }

    if (g_config.opacity < 1.0f) {
        unsigned long opacity = (unsigned long)(4294967295.0 * (double)g_config.opacity);
        Atom atom_opacity = XInternAtom(g_dpy, "_NET_WM_WINDOW_OPACITY", False);
        XChangeProperty(g_dpy, g_win, atom_opacity, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&opacity, 1);
    }

    g_gc = XCreateGC(g_dpy, g_win, 0, NULL);
    XMapWindow(g_dpy, g_win);

    int major, minor, pixmaps;
    if (XShmQueryVersion(g_dpy, &major, &minor, (Bool*)&pixmaps)) {
        g_shm_supported = 1;
    }

    if (x11_create_buffer() != 0) {
        return -1;
    }

    return 0;
}

static void x11_destroy_buffer(void) {
    if (!g_ximage) return;
    render_forget_all_buffers(); // cached frame state dies with the buffer
    if (g_shm_supported && g_ximage->data) {
        XShmDetach(g_dpy, &g_shminfo);
        XSync(g_dpy, False);
        g_ximage->data = NULL;
        XDestroyImage(g_ximage);
        if (g_shminfo.shmaddr) shmdt(g_shminfo.shmaddr);
        g_shminfo.shmaddr = NULL;
    } else {
        XDestroyImage(g_ximage); // frees the malloc'd data (non-SHM path)
    }
    g_ximage = NULL;
    g_framebuffer = NULL;
}

// (Re)create the pixel buffer at the current g_width x g_height. Every path
// allocates a fresh buffer, so resizing is safe with and without MIT-SHM.
static int x11_create_buffer(void) {
    if (g_shm_supported) {
        g_ximage = XShmCreateImage(g_dpy, g_visual, g_depth, ZPixmap, NULL,
                                   &g_shminfo, g_width, g_height);
        if (g_ximage) {
            g_shminfo.shmid = shmget(IPC_PRIVATE,
                                     g_ximage->bytes_per_line * g_ximage->height,
                                     IPC_CREAT | 0600);
            if (g_shminfo.shmid >= 0) {
                g_shminfo.shmaddr = g_ximage->data = shmat(g_shminfo.shmid, 0, 0);
                if (g_shminfo.shmaddr != (char *)-1) {
                    g_shminfo.readOnly = False;
                    XShmAttach(g_dpy, &g_shminfo);
                    XSync(g_dpy, False);
                    shmctl(g_shminfo.shmid, IPC_RMID, 0);
                    g_framebuffer = (uint32_t *)g_ximage->data;
                    return 0;
                }
                shmctl(g_shminfo.shmid, IPC_RMID, 0);
            }
            g_ximage->data = NULL;
            XDestroyImage(g_ximage);
            g_ximage = NULL;
        }
        // MIT-SHM advertised but unusable — use plain XPutImage for the
        // rest of the session.
        g_shm_supported = 0;
    }

    g_framebuffer = malloc((size_t)g_width * g_height * 4);
    if (!g_framebuffer) return -1;
    g_ximage = XCreateImage(g_dpy, g_visual, g_depth, ZPixmap, 0,
                            (char *)g_framebuffer, g_width, g_height, 32, 0);
    if (!g_ximage) {
        free(g_framebuffer);
        g_framebuffer = NULL;
        return -1;
    }
    return 0;
}

static void x11_cleanup(void) {
    x11_destroy_buffer();
    XFreeGC(g_dpy, g_gc);
    XDestroyWindow(g_dpy, g_win);
    XCloseDisplay(g_dpy);
}

// Map X11 keysyms to shared special-key codes (same numeric values as xkbcommon)
static int special_key_for_keysym(KeySym ks) {
    switch (ks) {
        case XK_Up: return TKEY_UP;
        case XK_Down: return TKEY_DOWN;
        case XK_Right: return TKEY_RIGHT;
        case XK_Left: return TKEY_LEFT;
        case XK_Home: return TKEY_HOME;
        case XK_End: return TKEY_END;
        case XK_Insert: return TKEY_INSERT;
        case XK_Delete: return TKEY_DELETE;
        case XK_Page_Up: return TKEY_PAGEUP;
        case XK_Page_Down: return TKEY_PAGEDOWN;
        case XK_F1: return TKEY_F1;
        case XK_F2: return TKEY_F2;
        case XK_F3: return TKEY_F3;
        case XK_F4: return TKEY_F4;
        case XK_F5: return TKEY_F5;
        case XK_F6: return TKEY_F6;
        case XK_F7: return TKEY_F7;
        case XK_F8: return TKEY_F8;
        case XK_F9: return TKEY_F9;
        case XK_F10: return TKEY_F10;
        case XK_F11: return TKEY_F11;
        case XK_F12: return TKEY_F12;
    }
    return -1;
}

// Re-evaluate the Ctrl+hover URL underline. Modifier changes do not produce
// pointer motion, so the current position has to be queried.
static void x11_update_hover(void) {
    Window root_ret, child_ret;
    int root_x, root_y, win_x, win_y;
    unsigned int mask = 0;
    if (!XQueryPointer(g_dpy, g_win, &root_ret, &child_ret, &root_x, &root_y,
                       &win_x, &win_y, &mask)) {
        term_hover(-1, -1, 0);
        return;
    }
    int mods = 0;
    if (mask & ShiftMask) mods |= 1;
    if (mask & Mod1Mask) mods |= 2;
    if (mask & ControlMask) mods |= 4;
    term_hover(win_x, win_y, mods);
}

static int x11_poll_events(void) {
    while (XPending(g_dpy) > 0) {
        XEvent ev;
        XNextEvent(g_dpy, &ev);

        if (ev.type == KeyPress) {
            KeySym keysym;
            char chars[32];
            int len = XLookupString(&ev.xkey, chars, sizeof(chars), &keysym, NULL);

            int mods = 0;
            if (ev.xkey.state & ShiftMask) mods |= 1;
            if (ev.xkey.state & Mod1Mask) mods |= 2;
            if (ev.xkey.state & ControlMask) mods |= 4;
            int shift = mods & 1;
            int ctrl = mods & 4;

            // Scrollback keys work even while a full-screen program owns the
            // keyboard.
            if (shift && !ctrl && (keysym == XK_Page_Up || keysym == XK_Page_Down)) {
                term_scroll_page(keysym == XK_Page_Up ? +1 : -1);
                continue;
            }
            if (ctrl && shift && keysym == XK_Home) { term_scroll_top(); continue; }
            if (ctrl && shift && keysym == XK_End) { term_scroll_bottom(); continue; }
            if (ctrl && shift && (keysym == XK_Up || keysym == XK_Down)) {
                term_prompt_jump(keysym == XK_Up ? -1 : 1);
                continue;
            }

            // Clipboard shortcuts come before the extended keyboard protocol,
            // which would otherwise encode Ctrl+Shift+C/V as CSI u and hand
            // them to the application instead of copying or pasting. Plain
            // Ctrl+C/V are never intercepted: they stay SIGINT and
            // quoted-insert for the shell.
            if (ctrl && keysym == XK_Insert) { term_copy(); continue; }
            if (shift && !ctrl && keysym == XK_Insert) {
                x11_get_clipboard();
                continue;
            }
            if (ctrl && shift && (keysym == XK_C || keysym == XK_c)) {
                term_copy();
                continue;
            }
            if (ctrl && shift && (keysym == XK_V || keysym == XK_v)) {
                x11_get_clipboard();
                continue;
            }

            // Extended keyboard protocol: ambiguous keys become CSI u sequences
            // when the application enabled it.
            {
                int klen = term_encode_key((uint32_t)keysym, mods, 1, chars);
                if (klen > 0) {
                    term_clear_selection();
                    term_send_input(chars, klen);
                    continue;
                }
            }

            if (ctrl && shift) {
                if (keysym == XK_plus || keysym == XK_equal || keysym == XK_KP_Add) {
                    term_zoom(+1);
                    continue;
                } else if (keysym == XK_minus || keysym == XK_underscore ||
                           keysym == XK_KP_Subtract) {
                    term_zoom(-1);
                    continue;
                } else if (keysym == XK_0 || keysym == XK_KP_0 ||
                           keysym == XK_parenright) { // Shift produces ')'
                    term_zoom_reset();
                    continue;
                }
            }

            if (keysym == XK_BackSpace) {
                chars[0] = '\x7f';
                len = 1;
            } else if (keysym == XK_KP_Enter) {
                chars[0] = '\r';
                len = 1;
            } else if (keysym == XK_ISO_Left_Tab || (keysym == XK_Tab && shift)) {
                len = term_send_special(TKEY_SHIFT_TAB, 0, chars);
            } else {
                int spec = special_key_for_keysym(keysym);
                if (spec >= 0) {
                    len = term_send_special(spec, mods, chars);
                } else if (len > 0 && (mods & 2)) {
                    // Alt/Meta sends an ESC prefix before the character
                    if (len < (int)sizeof(chars) - 1) {
                        memmove(chars + 1, chars, len);
                        chars[0] = '\033';
                        len++;
                    }
                }
            }

            if (len > 0) {
                term_clear_selection();
                term_send_input(chars, len);
            }
            // Ctrl pressed/released: refresh the URL underline under the
            // pointer, which does not move in the process.
            x11_update_hover();
        } else if (ev.type == FocusIn) {
            term_focus(1);
        } else if (ev.type == FocusOut) {
            term_focus(0);
        } else if (ev.type == ConfigureNotify) {
            int nw = ev.xconfigure.width;
            int nh = ev.xconfigure.height;
            if (nw != g_width || nh != g_height) {
                g_width = nw;
                g_height = nh;
                // Reallocate a correctly sized buffer (works for SHM and
                // the plain XImage fallback alike — previously the fallback
                // kept the old allocation and rendering would write past it)
                if (!x11_gl_active) {
                    x11_destroy_buffer();
                    x11_create_buffer();
                }
                term_resize(g_width, g_height);
            }
        } else if (ev.type == Expose) {
            if (ev.xexpose.count == 0) {
                // The X server may have discarded window contents — force a
                // full repaint instead of trusting the damage cache.
                render_forget_all_buffers();
                term_resize(g_width, g_height);
            }
        } else if (ev.type == ButtonPress) {
            int ctrl_held = (ev.xbutton.state & ControlMask) != 0;
            if (ev.xbutton.button == 4) { // Scroll up
                if (ctrl_held) term_zoom(+1);
                else term_scroll((g_config.mouse_scroll_step > 0) ? g_config.mouse_scroll_step : 3);
            } else if (ev.xbutton.button == 5) { // Scroll down
                if (ctrl_held) term_zoom(-1);
                else term_scroll(-((g_config.mouse_scroll_step > 0) ? g_config.mouse_scroll_step : 3));
            } else if (ev.xbutton.button == 1) { // Left click
                if (ctrl_held) term_open_link(ev.xbutton.x, ev.xbutton.y);
                else term_mouse_down(ev.xbutton.x, ev.xbutton.y);
            } else if (ev.xbutton.button == 2) { // Middle click: paste PRIMARY
                if (!term_mouse_tracked()) x11_get_primary();
                else term_mouse_other(ev.xbutton.x, ev.xbutton.y, 1, 1);
            } else if (ev.xbutton.button == 3) { // Right click
                term_mouse_other(ev.xbutton.x, ev.xbutton.y, 2, 1);
            }
        } else if (ev.type == ButtonRelease) {
            if (ev.xbutton.button == 1) {
                term_mouse_up(ev.xbutton.x, ev.xbutton.y);
                if (g_config.copy_on_select) term_copy();
            } else if (ev.xbutton.button == 2) {
                term_mouse_other(ev.xbutton.x, ev.xbutton.y, 1, 0);
            } else if (ev.xbutton.button == 3) {
                term_mouse_other(ev.xbutton.x, ev.xbutton.y, 2, 0);
            }
        } else if (ev.type == MotionNotify) {
            // Hover tracking (URL underline) needs every motion event, even
            // without a button held; selection dragging still needs the mask.
            int mmods = 0;
            if (ev.xmotion.state & ShiftMask) mmods |= 1;
            if (ev.xmotion.state & Mod1Mask) mmods |= 2;
            if (ev.xmotion.state & ControlMask) mmods |= 4;
            term_hover(ev.xmotion.x, ev.xmotion.y, mmods);
            if (ev.xmotion.state & (Button1Mask | Button2Mask | Button3Mask)) {
                term_mouse_motion(ev.xmotion.x, ev.xmotion.y);
            }
        } else if (ev.type == LeaveNotify) {
            term_hover(-1, -1, 0);
        } else if (ev.type == KeyRelease) {
            // Extended keyboard protocol: key releases, when event types
            // (flag 2) are enabled.
            if (term_keyboard_flags() & 2) {
                KeySym rel;
                char relbuf[32];
                int rlen = XLookupString(&ev.xkey, relbuf, sizeof(relbuf), &rel, NULL);
                (void)rlen;
                int rmods = 0;
                if (ev.xkey.state & ShiftMask) rmods |= 1;
                if (ev.xkey.state & Mod1Mask) rmods |= 2;
                if (ev.xkey.state & ControlMask) rmods |= 4;
                char enc[32];
                int n = term_encode_key((uint32_t)rel, rmods, 3, enc);
                if (n > 0) term_send_input(enc, n);
            }
            x11_update_hover();
        } else if (ev.type == SelectionRequest) {
            XSelectionRequestEvent *req = &ev.xselectionrequest;
            XSelectionEvent res = {0};
            res.type = SelectionNotify;
            res.display = req->display;
            res.requestor = req->requestor;
            res.selection = req->selection;
            res.target = req->target;
            res.time = req->time;
            res.property = None;

            int we_own = req->selection == atom_CLIPBOARD || req->selection == atom_PRIMARY;
            if (req->target == atom_TARGETS && we_own) {
                Atom targets[] = { atom_TARGETS, atom_UTF8_STRING, XA_STRING };
                XChangeProperty(g_dpy, req->requestor, req->property, XA_ATOM, 32,
                                PropModeReplace, (unsigned char *)&targets, 3);
                res.property = req->property;
            } else if (we_own && (req->target == atom_UTF8_STRING || req->target == XA_STRING) && x11_clipboard_text) {
                XChangeProperty(g_dpy, req->requestor, req->property, req->target, 8,
                                PropModeReplace, (unsigned char *)x11_clipboard_text, strlen(x11_clipboard_text));
                res.property = req->property;
            }
            XSendEvent(g_dpy, req->requestor, False, 0, (XEvent *)&res);
        } else if (ev.type == SelectionNotify) {
            XSelectionEvent *res = &ev.xselection;
            if (res->property == None && res->target == atom_UTF8_STRING) {
                // Owner doesn't support UTF8_STRING — retry with plain STRING
                x11_paste_target = XA_STRING;
                XConvertSelection(g_dpy, res->selection, XA_STRING, atom_CLIPBOARD, g_win, CurrentTime);
            } else if (res->property != None) {
                Atom actual_type;
                int actual_format;
                unsigned long nitems, bytes_after;
                unsigned char *data = NULL;
                XGetWindowProperty(g_dpy, g_win, res->property, 0, 1024 * 1024, False,
                                   AnyPropertyType, &actual_type, &actual_format,
                                   &nitems, &bytes_after, &data);
                if (data && actual_format == 8 && nitems > 0) {
                    term_paste((char *)data, (int)nitems);
                }
                if (data) XFree(data);
                XDeleteProperty(g_dpy, g_win, res->property);
            }
        }
    }
    return 0;
}

static void x11_set_title(const char *title) {
    static Atom atom_net_wm_name = None;
    static Atom atom_utf8 = None;
    if (atom_net_wm_name == None) {
        atom_net_wm_name = XInternAtom(g_dpy, "_NET_WM_NAME", False);
        atom_utf8 = XInternAtom(g_dpy, "UTF8_STRING", False);
    }
    XStoreName(g_dpy, g_win, title); // legacy WM_NAME
    if (atom_net_wm_name != None && atom_utf8 != None) {
        XChangeProperty(g_dpy, g_win, atom_net_wm_name, atom_utf8, 8,
                        PropModeReplace, (const unsigned char *)title,
                        (int)strlen(title));
    }
}

static int x11_get_fd(void) {
    return ConnectionNumber(g_dpy);
}

static void x11_flush(void) {
    if (x11_gl_active) return; // EGL owns presentation now
    int y0 = g_damage_y0, y1 = g_damage_y1;
    if (y1 <= y0) return;
    if (g_shm_supported) {
        XShmPutImage(g_dpy, g_win, g_gc, g_ximage, 0, y0, 0, y0, g_width, y1 - y0, False);
    } else {
        XPutImage(g_dpy, g_win, g_gc, g_ximage, 0, y0, 0, y0, g_width, y1 - y0);
    }
    // The server reads the shared image asynchronously; make sure it finished
    // before the next frame paints into the same memory. (Without this the
    // server could copy a half-redrawn buffer — the X11 black-flash race.)
    XSync(g_dpy, False);
}

static void *x11_native_display(void) { return g_dpy; }
static void *x11_native_window(void) { return (void *)(uintptr_t)g_win; }
static int x11_native_platform(void) { return 2; } // X11

static void x11_gl_begin(void) {
    x11_gl_active = 1;
    x11_destroy_buffer();
}

static WindowBackend _x11_backend = {
    .init = x11_init,
    .cleanup = x11_cleanup,
    .poll_events = x11_poll_events,
    .get_fd = x11_get_fd,
    .flush = x11_flush,
    .get_timer_fd = x11_get_timer_fd,
    .set_clipboard = x11_set_clipboard,
    .get_clipboard = x11_get_clipboard,
    .handle_timer = NULL,
    .set_title = x11_set_title,
    .get_native_display = x11_native_display,
    .get_native_window = x11_native_window,
    .get_native_platform = x11_native_platform,
    .gl_begin = x11_gl_begin
};

WindowBackend* get_x11_backend(void) {
    return &_x11_backend;
}
