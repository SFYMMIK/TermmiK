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

#include <stdio.h>
#include <time.h>
#include "alloc.h"
#include <stdlib.h>
#include <unistd.h>
#include <poll.h>
#include <string.h>
#include <errno.h>
#include <sys/wait.h>

#include "pty.h"
#include "vt_parser.h"
#include "render.h"
#include "config.h"
#include "backend.h"
#include "url.h"
#include "gpu.h"

int g_width = 80 * 9;
int g_height = 24 * 18;
uint32_t *g_framebuffer = NULL;
// Focus state of the window, driven by the backend. Starts focused so the
// first frame after startup draws a solid cursor.
int g_window_focused = 1;

#define CURSOR_BLINK_INTERVAL_MS 300 // fixed blink cadence

int g_pty_fd = -1;
static VTState vt_state;
static int needs_render = 1;
static int64_t last_render_ms = 0;
static int vt_initialized = 0;
WindowBackend *g_backend = NULL;

int g_select_active = 0;
int g_select_dragging = 0;
int g_select_start_row = 0;
int g_select_start_col = 0;
int g_select_end_row = 0;
int g_select_end_col = 0;

// Cursor blink phase (toggled on idle by the main loop, reset on activity)
int g_cursor_blink_on = 1;

// Visual bell flash window (monotonic ms; 0 = no flash)
int64_t g_bell_flash_until = 0;
int64_t g_bell_flash_start = 0;

extern int64_t bell_now_ms(void);

void term_copy(void);

// BEL received from the child — flash the screen if configured
void term_bell(void) {
    if (g_config.visual_bell_duration > 0) {
        g_bell_flash_start = bell_now_ms();
        g_bell_flash_until = g_bell_flash_start + g_config.visual_bell_duration;
    }
    needs_render = 1;
}

// Used by the GPU renderer's frame-callback gate: a frame was drawn while the
// compositor was busy and should be presented when it is ready.
void term_request_render(void) {
    needs_render = 1;
}

void term_resize(int width, int height) {
    if (!vt_initialized) return;
    
    int new_cols = (width - g_config.padding_left - g_config.padding_right) / g_cell_width;
    if (new_cols < 1) new_cols = 1;
    int new_rows = (height - g_config.padding_top - g_config.padding_bottom) / g_cell_height;
    if (new_rows < 1) new_rows = 1;

    if (new_cols != vt_state.cols || new_rows != vt_state.rows) {
        vt_resize(&vt_state, new_rows, new_cols);
        pty_resize(g_pty_fd, new_rows, new_cols);
    }
#ifdef _HAS_GPU
    if (g_use_gpu) gpu_resize(width, height);
#endif
    needs_render = 1;
}

// Selection is dismissed by typing, like kitty and other terminals
void term_clear_selection(void) {
    if (g_select_active) {
        g_select_active = 0;
        needs_render = 1;
    }
}

void term_send_input(const char *buf, int len) {
    if (len > 0) {
        pty_write(g_pty_fd, buf, len);
    }
}

// Paste text into the PTY, wrapping it in bracketed-paste markers if the
// running application has enabled mode ?2004. This lets shells and TUI apps
// (fish, zsh, nvim, opencode...) treat the paste as a single operation.
// A bracketed-paste end marker embedded in the payload is treated as the end
// of the paste (spec-compliant safety measure against escape injection).
void term_paste(const char *text, int len) {
    if (len <= 0) return;
    if (vt_state.bracketed_paste) {
        // Truncate the payload at an embedded end/start marker
        for (int i = 0; i + 6 <= len; i++) {
            if (text[i] == '\033' && text[i+1] == '[' &&
                text[i+2] == '2' && text[i+3] == '0' &&
                text[i+4] == '1' && text[i+5] == '~') {
                len = i;
                break;
            }
        }
        pty_write(g_pty_fd, "\033[200~", 6);
        if (len > 0) pty_write(g_pty_fd, text, len);
        pty_write(g_pty_fd, "\033[201~", 6);
    } else {
        pty_write(g_pty_fd, text, len);
    }
}

// Send a focus event to the application if it requested focus reporting (?1004)
void term_focus(int focused) {
    int now_focused = focused ? 1 : 0;
    if (now_focused != g_window_focused) {
        // The cells are unchanged, so the damage tracker cannot see this.
        g_window_focused = now_focused;
        render_forget_all_buffers();
        needs_render = 1;
    }
    if (vt_state.focus_reporting) {
        pty_write(g_pty_fd, focused ? "\033[I" : "\033[O", 3);
    }
}

// Hooks used by the VT parser (OSC sequences)
void term_set_title(const char *title) {
    if (g_backend && g_backend->set_title) g_backend->set_title(title);
}

void term_set_clipboard(const char *text) {
    if (g_backend && g_backend->set_clipboard) g_backend->set_clipboard(text);
}

// The parser keeps its externs local, so the two switches below are exported.
int term_keyboard_flags(void) {
    return g_config.keyboard_protocol ? vt_state.key_flags : 0;
}

int config_keyboard_protocol(void) {
    return g_config.keyboard_protocol;
}

// Extended keyboard protocol: fills `out` with `CSI codepoint;mods u` and
// returns its length, or 0 to let the caller use the legacy encoding. Only
// flags 1 (disambiguate), 2 (event types), 4 (alternate keys), 8 (all keys) and
// 16 (associated text) are honoured. `keysym` is an X11/xkbcommon keysym.
int term_encode_key(uint32_t keysym, int mods, int event, char *out) {
    int flags = vt_state.key_flags;
    if (!flags || !g_config.keyboard_protocol) return 0;

    uint32_t cp = 0;
    switch (keysym) {
        case 0xFF1B: cp = 27; break;       // Escape
        case 0xFF09: cp = 9; break;        // Tab
        case 0xFF0D: cp = 13; break;       // Return
        case 0xFF8D: cp = 13; break;       // KP_Enter
        case 0xFF08: cp = 127; break;      // BackSpace
        default:
            if (keysym >= 0x20 && keysym < 0x7F) cp = keysym;
            break;
    }
    if (!cp) return 0;

    int shift = mods & 1;
    int alt = (mods & 2) != 0;
    int ctrl = (mods & 4) != 0;

    int disambiguate = (flags & 1) && (cp == 27 || cp == 9 || cp == 13 || cp == 127 || ctrl);
    if (!disambiguate && !(flags & 8)) return 0;

    // Alternate keys (flag 4) report the shifted character next to the base
    // codepoint; associated text (flag 16) appends what the key would type.
    uint32_t shifted_cp = cp;
    if (cp >= 'a' && cp <= 'z') shifted_cp = cp - 32;
    // The protocol wants the key's base codepoint, not the shifted character.
    if (cp >= 'A' && cp <= 'Z') cp += 32;
    if (shifted_cp >= 'A' && shifted_cp <= 'Z' && !shift) shifted_cp = cp;

    int m = 1 + shift + (alt ? 2 : 0) + (ctrl ? 4 : 0);

    char alt_keys[16] = "";
    if ((flags & 4) && shifted_cp != cp) snprintf(alt_keys, sizeof(alt_keys), ":%u", shifted_cp);

    char event_part[16] = "";
    if (flags & 2) snprintf(event_part, sizeof(event_part), ":%d", event);

    char text_part[16] = "";
    if ((flags & 16) && shifted_cp >= 32 && shifted_cp < 0x7F)
        snprintf(text_part, sizeof(text_part), ";%u", shifted_cp);

    int n = snprintf(out, 32, "\033[%u%s;%d%s%su", cp, alt_keys, m, event_part, text_part);
    return n > 0 ? n : 0;
}

// mods bitfield: bit0 = shift, bit1 = alt, bit2 = ctrl
// Fills `out` with the xterm-style escape sequence and returns its length.
int term_send_special(int key, int mods, char *out) {
    static const struct { int code; char final; } nav[] = {
        [TKEY_HOME] = {1, 'H'}, [TKEY_END] = {1, 'F'},
    };
    static const struct { int code; char final; } tilde[] = {
        [TKEY_INSERT] = {2, '~'}, [TKEY_DELETE] = {3, '~'},
        [TKEY_PAGEUP] = {5, '~'}, [TKEY_PAGEDOWN] = {6, '~'},
    };
    static const struct { int code; char final; } fkeys[] = {
        [TKEY_F5] = {15, '~'}, [TKEY_F6] = {17, '~'}, [TKEY_F7] = {18, '~'},
        [TKEY_F8] = {19, '~'}, [TKEY_F9] = {20, '~'}, [TKEY_F10] = {21, '~'},
        [TKEY_F11] = {23, '~'}, [TKEY_F12] = {24, '~'},
    };
    static const char f1234[] = { 'P', 'Q', 'R', 'S' };

    int mod = 1 + (mods & 1) + ((mods >> 1) & 1) * 2 + ((mods >> 2) & 1) * 4;
    int app = vt_state.app_cursor_keys;

    switch (key) {
        case TKEY_UP: case TKEY_DOWN: case TKEY_RIGHT: case TKEY_LEFT: {
            char f = 'A' + (key - TKEY_UP);
            if (mod > 1) return snprintf(out, 32, "\033[1;%d%c", mod, f);
            if (app) return snprintf(out, 32, "\033O%c", f);
            return snprintf(out, 32, "\033[%c", f);
        }
        case TKEY_HOME: case TKEY_END:
            if (mod > 1) return snprintf(out, 32, "\033[1;%d%c", mod, nav[key].final);
            if (app) return snprintf(out, 32, "\033O%c", nav[key].final);
            return snprintf(out, 32, "\033[%c", nav[key].final);
        case TKEY_INSERT: case TKEY_DELETE: case TKEY_PAGEUP: case TKEY_PAGEDOWN:
            if (mod > 1) return snprintf(out, 32, "\033[%d;%d%c", tilde[key].code, mod, tilde[key].final);
            return snprintf(out, 32, "\033[%d%c", tilde[key].code, tilde[key].final);
        case TKEY_F5: case TKEY_F6: case TKEY_F7: case TKEY_F8:
        case TKEY_F9: case TKEY_F10: case TKEY_F11: case TKEY_F12:
            if (mod > 1) return snprintf(out, 32, "\033[%d;%d%c", fkeys[key].code, mod, fkeys[key].final);
            return snprintf(out, 32, "\033[%d%c", fkeys[key].code, fkeys[key].final);
        case TKEY_F1: case TKEY_F2: case TKEY_F3: case TKEY_F4:
            if (mod > 1) return snprintf(out, 32, "\033[1;%d%c", mod, f1234[key - TKEY_F1]);
            return snprintf(out, 32, "\033O%c", f1234[key - TKEY_F1]);
        case TKEY_SHIFT_TAB:
            return snprintf(out, 32, "\033[Z");
    }
    return 0;
}

static int last_mouse_col = 0;
static int last_mouse_row = 0;
static int held_mouse_button = -1; // 0=left, 1=middle, 2=right, -1=none

static void term_send_mouse_event(int button, int is_press, int col, int row) {
    if (vt_state.mouse_tracking_mode == 0) return;
    int x = col + 1;
    int y = row + 1;
    if (vt_state.mouse_sgr_mode) {
        char buf[64];
        int len = snprintf(buf, sizeof(buf), "\033[<%d;%d;%d%c", button, x, y, is_press ? 'M' : 'm');
        term_send_input(buf, len);
    } else {
        if (x > 223) x = 223;
        if (y > 223) y = 223;
        int b = is_press ? button : 3;
        char buf[6];
        buf[0] = '\033'; buf[1] = '['; buf[2] = 'M';
        buf[3] = (char)(32 + b);
        buf[4] = (char)(32 + x);
        buf[5] = (char)(32 + y);
        term_send_input(buf, 6);
    }
}

// ---------------------------------------------------------------------------
// Selection helpers: logical rows (negative = scrollback), word/line picking
// ---------------------------------------------------------------------------

static Cell *logical_row_cells(int r) {
    if (r < 0) {
        int max_sb = g_config.scrollback_lines;
        if (max_sb > MAX_SCROLLBACK) max_sb = MAX_SCROLLBACK;
        if (max_sb <= 0) max_sb = 1;
        int back = -r;
        if (back > vt_state.scrollback_count) return NULL;
        int real_idx = (vt_state.scrollback_head - back + max_sb) % max_sb;
        return vt_state.scrollback[real_idx].cells;
    }
    if (r < vt_state.rows) return &vt_state.cells[r * vt_state.cols];
    return NULL;
}

// What double-click treats as one word: alphanumerics plus path/URL/identifier
// punctuation. Non-ASCII text counts as word content (CJK, emoji, letters).
static int cell_is_word_char(uint32_t cp) {
    if (cp >= 0x80) return 1;
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))
        return 1;
    switch (cp) {
        case '_': case '-': case '.': case '/': case '~': case ':': case '@':
        case '+': case '=': case '?': case '&': case '#': case '%': case ',':
        case '\'': case '"': case '\\': case '|':
            return 1;
    }
    return 0;
}

static void select_word_at(int col, int row) {
    int r = row - vt_state.scroll_offset;
    Cell *cells = logical_row_cells(r);
    if (!cells) return;
    if (col < 0) col = 0;
    if (col >= vt_state.cols) col = vt_state.cols - 1;
    // Clicking the spacing half of a wide character selects from its lead.
    if ((cells[col].attrs & CELL_TRAIL) && col > 0) col--;

    int word = cell_is_word_char(cells[col].char_code);
    int a = col, b = col;
    while (a > 0) {
        int p = a - 1;
        if ((cells[p].attrs & CELL_TRAIL) && p > 0 && cell_is_word_char(cells[p - 1].char_code) == word)
            p--;
        if (cell_is_word_char(cells[p].char_code) != word) break;
        a = p;
    }
    while (b + 1 < vt_state.cols) {
        if (cell_is_word_char(cells[b + 1].char_code) != word) break;
        b++;
        if (cells[b].attrs & CELL_WIDE && b + 1 < vt_state.cols) b++; // include both halves
    }

    g_select_active = 1;
    g_select_dragging = 0;
    g_select_start_row = r; g_select_start_col = a;
    g_select_end_row = r; g_select_end_col = b;
    needs_render = 1;
}

static void select_line_at(int row) {
    int r = row - vt_state.scroll_offset;
    if (!logical_row_cells(r)) return;
    int first = r, last = r;
    while (first > -vt_state.scrollback_count) {
        Cell *prev = logical_row_cells(first - 1);
        if (!prev || !prev[vt_state.cols - 1].wrapped) break;
        first--;
    }
    for (;;) {
        Cell *cur = logical_row_cells(last);
        if (!cur || !cur[vt_state.cols - 1].wrapped) break;
        last++;
    }
    g_select_active = 1;
    g_select_dragging = 0;
    g_select_start_row = first; g_select_start_col = 0;
    g_select_end_row = last; g_select_end_col = vt_state.cols - 1;
    needs_render = 1;
}

// Click tracking for double/triple click (same cell, within 400 ms).
static int64_t last_click_ms = 0;
static int click_count = 0;
static int last_click_col = -1, last_click_row = -1;

void term_mouse_down(int x, int y) {
    int col = (x - g_config.padding_left) / g_cell_width;
    int row = (y - g_config.padding_top) / g_cell_height;
    last_mouse_col = col;
    last_mouse_row = row;
    held_mouse_button = 0;

    if (vt_state.mouse_tracking_mode > 0) {
        term_send_mouse_event(0, 1, col, row);
        return;
    }

    int64_t now = bell_now_ms();
    if (now - last_click_ms <= 400 && col == last_click_col && row == last_click_row) {
        click_count++;
    } else {
        click_count = 1;
    }
    last_click_ms = now;
    last_click_col = col;
    last_click_row = row;

    if (click_count == 2) {
        select_word_at(col, row);
        return;
    }
    if (click_count >= 3) {
        click_count = 0; // a fourth click starts over
        select_line_at(row);
        return;
    }

    g_select_active = 0;
    g_select_dragging = 1;
    g_select_start_col = col;
    g_select_start_row = row - vt_state.scroll_offset;
    g_select_end_col = col;
    g_select_end_row = g_select_start_row;
    needs_render = 1;
}

// ---------------------------------------------------------------------------
// Links: OSC 8 hyperlinks and plain-text URLs, both opened with Ctrl+click
// ---------------------------------------------------------------------------

// URL under the pointer while Ctrl is held (logical row, negative in
// scrollback); the renderers underline it.
int g_hover_link_row = -1;
int g_hover_link_c1 = -1;
int g_hover_link_c2 = -1;

#define URL_MAX_ROWS 8   // a wrapped URL may span this many rows
#define URL_MAX_LEN 512

// Collect the logical (unwrapped) line containing `row` and look for a URL
// under `col`. The scan itself lives in url.c so it can be tested standalone.
static int url_at(int row, int col, char *out, size_t cap, int *c1, int *c2)
{
    if (col < 0 || col >= vt_state.cols) return 0;
    int cols = vt_state.cols;
    int top = row;
    for (int guard = 0; guard < URL_MAX_ROWS; guard++) {
        Cell *prev = logical_row_cells(top - 1);
        if (!prev || !prev[cols - 1].wrapped) break;
        top--;
    }
    const Cell *rows[URL_MAX_ROWS];
    int n = 0;
    for (int r = top; r < top + URL_MAX_ROWS; r++) {
        Cell *cells = logical_row_cells(r);
        if (!cells) break;
        rows[n++] = cells;
        if (!cells[cols - 1].wrapped) break;
    }
    return url_at_cells(rows, n, cols, row - top, col, out, cap, c1, c2);
}

static void open_url(const char *uri) {
    pid_t pid = fork();
    if (pid == 0) {
        // Detach into its own session so no zombie is left behind.
        setsid();
        pid_t child = fork();
        if (child == 0) {
            execlp("xdg-open", "xdg-open", uri, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

// Ctrl+click: an OSC 8 hyperlink wins, otherwise a plain-text URL is opened.
// Anywhere else the click behaves like a normal one, so Ctrl+click still
// starts a selection (and applications that grab the mouse still get it).
void term_open_link(int x, int y) {
    if (vt_state.mouse_tracking_mode > 0) { term_mouse_down(x, y); return; }
    int col = (x - g_config.padding_left) / g_cell_width;
    int row = (y - g_config.padding_top) / g_cell_height;
    if (col >= 0 && col < vt_state.cols && row >= 0 && row < vt_state.rows) {
        int logical = row - vt_state.scroll_offset;
        Cell *cells = logical_row_cells(logical);
        int idx = cells ? (int)cells[col].link - 1 : -1;
        if (idx >= 0 && idx < vt_state.num_hyperlinks) {
            const char *uri = vt_state.hyperlink[idx];
            if (uri && *uri) { open_url(uri); return; }
        }
        char url[URL_MAX_LEN];
        int c1 = 0, c2 = 0;
        if (url_at(logical, col, url, sizeof(url), &c1, &c2)) { open_url(url); return; }
    }
    term_mouse_down(x, y);
}

// Ctrl+hover: underline the URL under the pointer so a click is obvious.
void term_hover(int x, int y, int mods) {
    int row = -1, c1 = -1, c2 = -1;
    if ((mods & 4) && x >= 0 && y >= 0 && vt_state.mouse_tracking_mode == 0 &&
        !g_select_dragging) {
        int col = (x - g_config.padding_left) / g_cell_width;
        int line = (y - g_config.padding_top) / g_cell_height;
        if (col >= 0 && col < vt_state.cols && line >= 0 && line < vt_state.rows) {
            char url[URL_MAX_LEN];
            int a = 0, b = 0;
            if (url_at(line - vt_state.scroll_offset, col, url, sizeof(url), &a, &b)) {
                row = line - vt_state.scroll_offset;
                c1 = a;
                c2 = b;
            }
        }
    }
    if (row != g_hover_link_row || c1 != g_hover_link_c1 || c2 != g_hover_link_c2) {
        g_hover_link_row = row;
        g_hover_link_c1 = c1;
        g_hover_link_c2 = c2;
        // The cells are unchanged, so the damage tracker cannot see this.
        render_forget_all_buffers();
        needs_render = 1;
    }
}

// ---------------------------------------------------------------------------
// Runtime font zoom (Ctrl+Shift+=/-/0, Ctrl+wheel)
// ---------------------------------------------------------------------------

static int base_font_size = 14; // as configured at startup

static void apply_zoom(int new_size) {
    if (!vt_initialized) return;
    if (new_size < 4) new_size = 4;
    if (new_size > 96) new_size = 96;
    if (new_size == g_config.font_size) return;
    g_config.font_size = new_size;
    render_update_font();
    render_forget_all_buffers(); // metrics changed: everything is repainted
    term_resize(g_width, g_height); // recompute the grid for the window size
}

void term_zoom(int delta) {
    apply_zoom(g_config.font_size + delta);
}

void term_zoom_reset(void) {
    apply_zoom(base_font_size);
}

// Display scale factor (Wayland output scale / Xft.dpi) applied on top of the
// configured font size. The backend drives this and recreates its buffers
// afterwards; the logical window size is unchanged (buffer scale).
static float g_scale = 1.0f;

void term_set_scale(float scale) {
    if (scale < 0.5f) scale = 0.5f;
    if (scale > 4.0f) scale = 4.0f;
    if (scale == g_scale) return;
    g_scale = scale;
    render_set_scale(scale);
    render_forget_all_buffers();
    if (vt_initialized) {
        // Same grid, larger pixel buffer: the backend maps it 1:1 to the new
        // logical surface size via the surface buffer scale.
        g_width = vt_state.cols * g_cell_width + g_config.padding_left + g_config.padding_right;
        g_height = vt_state.rows * g_cell_height + g_config.padding_top + g_config.padding_bottom;
    }
    needs_render = 1;
}

// Forward middle/right (or extra) buttons to the application when it has
// requested mouse events. No-op otherwise.
void term_mouse_other(int x, int y, int button, int pressed) {
    int col = (x - g_config.padding_left) / g_cell_width;
    int row = (y - g_config.padding_top) / g_cell_height;
    last_mouse_col = col;
    last_mouse_row = row;

    if (vt_state.mouse_tracking_mode == 0) return;
    held_mouse_button = pressed ? button : -1;
    term_send_mouse_event(button, pressed, col, row);
}

void term_mouse_motion(int x, int y) {
    int col = (x - g_config.padding_left) / g_cell_width;
    int row = (y - g_config.padding_top) / g_cell_height;
    last_mouse_col = col;
    last_mouse_row = row;

    if (vt_state.mouse_tracking_mode > 0) {
        if (vt_state.mouse_tracking_mode == 1003) {
            // Any-motion tracking: 35 = plain hover, 32-34 = motion with button held
            int code = (held_mouse_button >= 0) ? 32 + held_mouse_button : 35;
            term_send_mouse_event(code, 1, col, row);
        } else if (vt_state.mouse_tracking_mode >= 1002 && held_mouse_button >= 0) {
            // Button-event tracking: motion while a button is held
            term_send_mouse_event(32 + held_mouse_button, 1, col, row);
        }
        return;
    }

    if (g_select_dragging) {
        // Drag threshold: a selection only starts once the mouse leaves the
        // cell it was pressed in — a plain click (or jitter) never selects.
        if (!g_select_active && col == g_select_start_col &&
            row - vt_state.scroll_offset == g_select_start_row) {
            return;
        }
        g_select_active = 1;
        if (col < 0) col = 0;
        if (col >= vt_state.cols) col = vt_state.cols - 1;
        g_select_end_col = col;
        g_select_end_row = row - vt_state.scroll_offset;
        needs_render = 1;
    }
}

void term_mouse_up(int x, int y) {
    held_mouse_button = -1;
    if (vt_state.mouse_tracking_mode > 0) {
        term_send_mouse_event(0, 0, last_mouse_col, last_mouse_row);
        return;
    }
    g_select_dragging = 0;
}

void term_copy(void) {
    if (!g_select_active || !g_backend->set_clipboard) return;

    int r1 = g_select_start_row, c1 = g_select_start_col;
    int r2 = g_select_end_row, c2 = g_select_end_col;

    if (r1 > r2 || (r1 == r2 && c1 > c2)) {
        int tr = r1; r1 = r2; r2 = tr;
        int tc = c1; c1 = c2; c2 = tc;
    }

    const int copy_cap = 1024 * 1024;
    char *buf = malloc(copy_cap);
    if (!buf) return;
    int idx = 0;

    for (int r = r1; r <= r2; r++) {
        int start_c = (r == r1) ? c1 : 0;
        int end_c = (r == r2) ? c2 : vt_state.cols - 1;

        // Selection anchors can be stale (resize/zoom) or outside the grid
        // (click in the margin/padding), so clamp them before indexing rows.
        if (start_c < 0) start_c = 0;
        if (end_c >= vt_state.cols) end_c = vt_state.cols - 1;

        Cell *row_cells = NULL;
        if (r < 0) {
            int max_sb = g_config.scrollback_lines;
            if (max_sb > MAX_SCROLLBACK) max_sb = MAX_SCROLLBACK;
            if (max_sb <= 0) max_sb = 1;

            int back = -r;
            if (back <= vt_state.scrollback_count) {
                int real_idx = (vt_state.scrollback_head - back + max_sb) % max_sb;
                row_cells = vt_state.scrollback[real_idx].cells;
            }
        } else if (r < vt_state.rows) {
            row_cells = &vt_state.cells[r * vt_state.cols];
        }

        if (row_cells) {
            for (int c = start_c; c <= end_c && idx < copy_cap - 8; c++) {
                uint32_t code = row_cells[c].char_code;
                if (!code) code = ' ';
                // Encode as UTF-8 so selections keep non-ASCII characters
                if (code < 0x80) {
                    buf[idx++] = (char)code;
                } else if (code < 0x800) {
                    buf[idx++] = (char)(0xC0 | (code >> 6));
                    buf[idx++] = (char)(0x80 | (code & 0x3F));
                } else if (code < 0x10000) {
                    buf[idx++] = (char)(0xE0 | (code >> 12));
                    buf[idx++] = (char)(0x80 | ((code >> 6) & 0x3F));
                    buf[idx++] = (char)(0x80 | (code & 0x3F));
                } else if (code <= 0x10FFFF) {
                    buf[idx++] = (char)(0xF0 | (code >> 18));
                    buf[idx++] = (char)(0x80 | ((code >> 12) & 0x3F));
                    buf[idx++] = (char)(0x80 | ((code >> 6) & 0x3F));
                    buf[idx++] = (char)(0x80 | (code & 0x3F));
                }
            }
        }
        // The per-cell guard above bounds only the UTF-8 bytes; the row
        // separator and the terminating NUL need the same protection or a
        // huge selection writes past the buffer once it is nearly full.
        if (idx >= copy_cap - 1) break;
        if (r != r2) buf[idx++] = '\n';
    }
    if (idx >= copy_cap) idx = copy_cap - 1;
    buf[idx] = '\0';
    g_backend->set_clipboard(buf);
    free(buf);
}

// Move the local scrollback view. Never forwarded to the application.
static void scroll_local(int offset) {
    vt_state.scroll_offset += offset;
    if (vt_state.scroll_offset < 0) vt_state.scroll_offset = 0;
    if (vt_state.scroll_offset > vt_state.scrollback_count) {
        vt_state.scroll_offset = vt_state.scrollback_count;
    }
    needs_render = 1;
}

void term_scroll(int offset) {
    if (vt_state.mouse_tracking_mode > 0) {
        int button = (offset > 0) ? 64 : 65; // 64 = up, 65 = down
        term_send_mouse_event(button, 1, last_mouse_col, last_mouse_row);
        return;
    }

    if (vt_state.alt_screen_active) {
        if (vt_state.alt_scroll) {
            // Alternate scroll mode (?1007): the app is full-screen, forward the
            // wheel as arrow keys so pagers like `less` scroll naturally.
            char buf[32];
            int len = term_send_special(offset > 0 ? TKEY_UP : TKEY_DOWN, 0, buf);
            term_send_input(buf, len);
        }
        // Without ?1007 there is nothing to scroll in the alt screen — do not
        // overlay scrollback on top of the alternate buffer.
        return;
    }

    scroll_local(offset);
}

// Shift+wheel and the scrollback keys must reach the history even while a
// full-screen program owns the mouse or the wheel.
void term_scroll_forced(int offset) {
    if (vt_state.alt_screen_active) return; // no history there
    scroll_local(offset);
}

void term_scroll_page(int pages) {
    int rows = vt_state.rows > 1 ? vt_state.rows - 1 : 1;
    term_scroll_forced(pages * rows);
}

void term_scroll_top(void) {
    if (vt_state.alt_screen_active) return;
    scroll_local(vt_state.scrollback_count);
}

void term_scroll_bottom(void) {
    if (vt_state.alt_screen_active) return;
    scroll_local(-vt_state.scrollback_count);
}

// Jump to the previous (-1) or next (+1) OSC 133 prompt mark.
void term_prompt_jump(int dir) {
    if (vt_state.alt_screen_active || vt_state.prompt_mark_count == 0) return;

    long long top = vt_state.lines_pushed - vt_state.scroll_offset;
    long long best = -1;
    for (int i = 0; i < vt_state.prompt_mark_count; i++) {
        int idx = (vt_state.prompt_mark_head - 1 - i + MAX_PROMPT_MARKS * 2) % MAX_PROMPT_MARKS;
        long long mark = vt_state.prompt_marks[idx];
        if (dir < 0) {
            if (mark < top && mark > best) best = mark;
        } else {
            if (mark > top && (best < 0 || mark < best)) best = mark;
        }
    }
    if (best < 0) return;

    long long offset = vt_state.lines_pushed - best;
    if (offset < 0) offset = 0;
    if (offset > vt_state.scrollback_count) offset = vt_state.scrollback_count;
    vt_state.scroll_offset = (int)offset;
    needs_render = 1;
}

// True when the program asked for mouse events (?1000/?1002/?1003).
int term_mouse_tracked(void) {
    return vt_state.mouse_tracking_mode > 0;
}

// Caret rectangle in buffer pixels, so input methods can place their candidate
// window next to the cursor.
void term_cursor_pixel(int *x, int *y, int *w, int *h) {
    int cw = g_cell_width > 0 ? g_cell_width : 1;
    int ch = g_cell_height > 0 ? g_cell_height : 1;
    int cx = vt_initialized ? vt_state.cursor_x : 0;
    int cy = vt_initialized ? vt_state.cursor_y : 0;
    if (x) *x = g_config.padding_left + cx * cw;
    if (y) *y = g_config.padding_top + cy * ch;
    if (w) *w = cw;
    if (h) *h = ch;
}

#define TERMMIK_VERSION "1.0"

static void usage(FILE *out) {
    fprintf(out,
            "Usage: termmik [options] [-e command [args...]]\n"
            "\n"
            "  -e, --exec CMD [ARGS]   run CMD instead of the shell\n"
            "      --title TEXT        initial window title\n"
            "  -h, --help              show this help and exit\n"
            "  -v, --version           print the version and exit\n"
            "\n"
            "Configuration: ~/.config/termmiK/config (see CONFIG.md).\n");
}

int main(int argc, char **argv) {
    // --help/--version must not need (or complain about) the config file, and
    // nothing after -e belongs to us.
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "--exec") == 0) break;
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("TermmiK %s\n", TERMMIK_VERSION);
            return 0;
        }
    }

    // The config file loads before the rest of the options so they win.
    config_load();

    const char *cli_title = NULL;
    char **exec_argv = NULL;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--title") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "termmik: --title needs a value\n");
                return 2;
            }
            cli_title = argv[++i];
            continue;
        }
        if (strncmp(arg, "--title=", 8) == 0) {
            cli_title = arg + 8;
            continue;
        }
        if (strcmp(arg, "-e") == 0 || strcmp(arg, "--exec") == 0) {
            exec_argv = &argv[i + 1];
            if (!exec_argv[0]) {
                fprintf(stderr, "termmik: %s needs a command\n", arg);
                return 2;
            }
            break;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "termmik: unknown option '%s'\n", arg);
            usage(stderr);
            return 2;
        }
        // A bare word starts the command, like `termmik htop`.
        exec_argv = &argv[i];
        break;
    }
    base_font_size = g_config.font_size;

#ifdef _HAS_WAYLAND
    // An empty (but set) variable is as good as unset.
    const char *wl_display = getenv("WAYLAND_DISPLAY");
    if (wl_display && *wl_display) {
        my_print("Starting Wayland backend...\n");
        g_backend = get_wayland_backend();
    }
#endif
#ifdef _HAS_X11
    const char *x_display = getenv("DISPLAY");
    if (!g_backend && x_display && *x_display) {
        my_print("Starting X11 backend...\n");
        g_backend = get_x11_backend();
    }
#endif

    if (!g_backend) {
        my_print("No display server found or built without backend support\n");
        return 1;
    }

    if (render_init(g_config.font_name) != 0) {
        my_print("Render init failed\n");
        return 1;
    }

    g_width = 80 * g_cell_width + g_config.padding_left + g_config.padding_right;
    g_height = 24 * g_cell_height + g_config.padding_top + g_config.padding_bottom;

    if (g_backend->init(g_config.font_name) != 0) {
        my_print("Backend init failed\n");
        return 1;
    }

    // --title only sets the starting title; OSC 0/2 from the application still
    // takes over afterwards.
    if (cli_title && g_backend->set_title) g_backend->set_title(cli_title);

#ifdef _HAS_GPU
    if (g_config.gpu) {
        if (gpu_init() == 0) {
            g_use_gpu = 1;
        } else {
            my_print("GPU unavailable — using the CPU renderer\n");
        }
    }
#endif

    int initial_cols = (g_width - g_config.padding_left - g_config.padding_right) / g_cell_width;
    if (initial_cols < 1) initial_cols = 1;
    int initial_rows = (g_height - g_config.padding_top - g_config.padding_bottom) / g_cell_height;
    if (initial_rows < 1) initial_rows = 1;

    vt_init(&vt_state, initial_rows, initial_cols, -1);
    vt_initialized = 1;
    if (!vt_state.cells || vt_state.rows <= 0) {
        my_print("Failed to allocate the terminal grid\n");
        return 1;
    }

    pid_t child_pid;
    if (pty_spawn(&g_pty_fd, &child_pid, initial_rows, initial_cols, exec_argv) != 0) {
        my_print("Failed to spawn PTY\n");
        return 1;
    }
    vt_state.pty_fd = g_pty_fd;

    struct pollfd fds[3];
    int nfds = 2;
    fds[0].fd = g_pty_fd;
    fds[0].events = POLLIN;
    fds[1].fd = g_backend->get_fd();
    fds[1].events = POLLIN;

    int timer_fd = g_backend->get_timer_fd ? g_backend->get_timer_fd() : -1;
    if (timer_fd >= 0) {
        fds[2].fd = timer_fd;
        fds[2].events = POLLIN;
        nfds = 3;
    }

    char buf[65536];
    struct timespec last_scroll_time = {0};
    int64_t last_activity_ms = 0;
    // Earliest time the next frame may be presented (frame_rate pacing).
    int64_t next_frame_ms = 0;
    // Set while a frame is held back because the compositor still owns every
    // presentation buffer — polling must not spin on a frame that cannot be
    // drawn yet.
    int frame_waiting_buffer = 0;

    while (1) {
        int timeout = -1;
        if (g_select_dragging) {
            timeout = 100;
        } else if (g_config.cursor_blink == 1) {
            timeout = CURSOR_BLINK_INTERVAL_MS;
        }
        // A frame waiting for a free presentation buffer (Wayland): retry
        // even if the compositor's release event is late.
        if (needs_render && timeout < 0) {
            timeout = 50;
        }
        // Frame-rate cap: output is still read and parsed while waiting, it
        // is just presented at most frame_rate times per second. Wake up
        // exactly when the next frame becomes due.
        if (needs_render && g_config.frame_rate > 0 && !frame_waiting_buffer) {
            int64_t rem = next_frame_ms - bell_now_ms();
            if (rem <= 0) {
                timeout = 0;
            } else if (timeout < 0 || rem < timeout) {
                timeout = (int)rem;
            }
        }
        // Wake up when the visual bell flash should end
        if (g_bell_flash_until) {
            int64_t rem = g_bell_flash_until - bell_now_ms();
            if (rem <= 0) {
                g_bell_flash_until = 0;
                needs_render = 1;
            } else if (timeout < 0 || rem < timeout) {
                timeout = (rem < 1) ? 1 : (int)rem;
            }
        }

        int poll_result = poll(fds, nfds, timeout);
        if (poll_result < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (poll_result == 0) {
            if (g_config.cursor_blink == 1 && !g_select_dragging) {
                // Blink only while the cursor is still and the user hasn't
                // been idle beyond cursor_stop_blinking_after (solid then).
                float stop_after = g_config.cursor_stop_blinking_after;
                int64_t idle = bell_now_ms() - last_activity_ms;
                if (stop_after > 0 && idle >= (int64_t)(stop_after * 1000.0f)) {
                    if (!g_cursor_blink_on) {
                        g_cursor_blink_on = 1;
                        needs_render = 1;
                    }
                } else {
                    g_cursor_blink_on = !g_cursor_blink_on;
                    needs_render = 1;
                }
            }
        } else {
            last_activity_ms = bell_now_ms();
            // Any activity keeps the cursor solid and resets the phase
            if (g_config.cursor_blink == 1 && !g_cursor_blink_on) {
                g_cursor_blink_on = 1;
                needs_render = 1;
            }
        }

        if (g_select_dragging) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            long elapsed_ms = (now.tv_sec - last_scroll_time.tv_sec) * 1000 + 
                              (now.tv_nsec - last_scroll_time.tv_nsec) / 1000000;
            if (elapsed_ms >= 100) {
                int scrolled = 0;
                if (last_mouse_row <= 0) {
                    term_scroll(1);
                    scrolled = 1;
                } else if (last_mouse_row >= vt_state.rows - 1) {
                    term_scroll(-1);
                    scrolled = 1;
                }
                
                if (scrolled) {
                    g_select_active = 1;
                    int col = last_mouse_col;
                    if (col < 0) col = 0;
                    if (col >= vt_state.cols) col = vt_state.cols - 1;
                    g_select_end_col = col;
                    g_select_end_row = last_mouse_row - vt_state.scroll_offset;
                    needs_render = 1;
                }
                last_scroll_time = now;
            }
        }

        if (fds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) {
            if (g_backend->poll_events() < 0) break;
#ifdef _HAS_GPU
            if (g_use_gpu) gpu_pump();
#endif
        }
        if (nfds == 3 && (fds[2].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
            if (g_backend->handle_timer) g_backend->handle_timer();
        }

        if (fds[0].revents & POLLIN) {
            // Coalesce bursts of output: drain everything already pending
            // before drawing. The 100 ms liveness cap keeps the screen
            // updating during endless floods.
            int budget = 4096;
            int pty_closed = 0;
            while (budget > 0) {
                ssize_t bytes = pty_read(g_pty_fd, buf, sizeof(buf));
                if (bytes > 0) {
                    vt_state.scroll_offset = 0;
                    vt_process(&vt_state, buf, bytes);
                    needs_render = 1;
                    budget--;
                } else if (bytes == 0) {
                    pty_closed = 1; // Child died
                    break;
                } else if (errno == EINTR) {
                    continue; // retry without spending budget
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break; // no more pending input
                } else {
                    pty_closed = 1; // Real read error
                    break;
                }
                if (bell_now_ms() - last_render_ms >= 100) break;
                struct pollfd more = { g_pty_fd, POLLIN, 0 };
                if (poll(&more, 1, 0) <= 0 || !(more.revents & POLLIN)) break;
            }
            if (pty_closed) break;
        } else if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            break;
        }

        if (needs_render) {
            int64_t now_ms = bell_now_ms();
            // frame_rate pacing: output has already been parsed while waiting,
            // so the frame simply presents everything received so far.
            int frame_due = (g_config.frame_rate <= 0) || (now_ms >= next_frame_ms);
            if (frame_due) {
#ifdef _HAS_GPU
                if (g_use_gpu) {
                    gpu_draw(&vt_state);
                    gpu_present();
                    needs_render = 0;
                    frame_waiting_buffer = 0;
                } else
#endif
                {
                    // Ask the backend for a drawable buffer first (Wayland arms a
                    // released SHM buffer here); NULL hook means always ready.
                    int can_draw = !g_backend->ready_to_draw || g_backend->ready_to_draw();
                    // Three-way result: drew something / nothing changed / no
                    // presentation buffer is available yet. Only in the last case
                    // does the request stay pending (a release event re-arms it).
                    int drew = can_draw ? render_draw(&vt_state) : -1;
                    if (drew > 0) {
                        g_backend->flush();
                        needs_render = 0;
                    } else if (drew == 0) {
                        needs_render = 0;
                    }
                    frame_waiting_buffer = (drew < 0);
                }
                if (needs_render == 0 && g_config.frame_rate > 0) {
                    // Schedule from the actual present time; intervals shorter
                    // than the clock resolution present back-to-back.
                    next_frame_ms = now_ms + 1000 / g_config.frame_rate;
                }
                last_render_ms = now_ms;
            }
            // else: keep needs_render set; the poll timeout above wakes us
            // exactly when the frame becomes due.
        }
    }

#ifdef _HAS_GPU
    gpu_cleanup();
#endif
    g_backend->cleanup();
    return 0;
}