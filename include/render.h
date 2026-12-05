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

#ifndef RENDER_H
#define RENDER_H


#include "vt_parser.h"

extern int g_cell_width;
extern int g_cell_height;
extern int g_baseline;

// A rasterized glyph (CPU bitmap + GPU atlas placement, filled lazily).
// Which face a cell asks for. A face that is not installed (or that lacks the
// codepoint) falls back to the regular glyph and the renderer synthesizes the
// style, so bold/italic never disappear.
#define GLYPH_BOLD   (1u << 0)
#define GLYPH_ITALIC (1u << 1)

typedef struct {
    unsigned char *bitmap;
    int w, h, xoff, yoff;
    // GPU atlas cache — set by gpu.c after uploading
    float u0, v0, u1, v1;
    int in_atlas;
    // GLYPH_* bits this bitmap genuinely carries; the rest is synthesized.
    unsigned char style_ok;
} Glyph;

int render_init(const char *font_pattern);

// Draw the frame into g_framebuffer. Only rows that actually changed since
// this buffer's previous frame are repainted. Returns:
//   1  pixels were written (g_damage_y0/y1 hold the affected pixel rows)
//   0  nothing changed, nothing was written
//  -1  no presentation buffer is available (drawing must be retried later)
int render_draw(VTState *state);

void render_cleanup(void);
void render_resize(int width, int height);
void render_invalidate_background(void); // rebuild after OSC 10/11 color changes

// Presentation buffer lifetime: forget cached frame state when a backend
// destroys its buffers (resize / renderer switch), so the next frame into a
// fresh buffer always repaints fully.
void render_forget_all_buffers(void);

// Re-rasterize every glyph at the current font size (runtime zoom) and
// re-apply a display scale factor (Wayland output scale / Xft.dpi).
void render_update_font(void);
void render_set_scale(float scale);

// The GPU renderer registers a callback that rebuilds its glyph atlas when
// the caches above are dropped.
void render_set_glyph_reset_callback(void (*cb)(void));

// Pixel rows [y0, y1) written by the last render_draw() (full width).
extern int g_damage_y0, g_damage_y1;

int64_t bell_now_ms(void);

// A shaped glyph covering one or more cells of a row.
typedef struct {
    uint32_t glyph;  // glyph index in the primary face
    uint16_t start;  // first cell column
    uint16_t span;   // number of cells it covers (1 for a normal glyph)
} ShapedCell;

// True when shaping (ligatures / font features) is active.
int render_shaping_active(void);

// Lays out `row` columns [x0, x1) with the font's GSUB substitutions. Returns
// how many ShapedCell entries were written, or 0 when shaping is off, the face
// has no GSUB, or the run is not shapeable (bold/italic, wide cells).
int render_shape_row(const Cell *row, int cols, int x0, int x1,
                     ShapedCell *out, int cap);

// Glyph for a glyph index of the primary face (used by shaped runs).
Glyph *render_glyph_index(uint32_t glyph);

// Clear the atlas placement of every cached glyph (the GPU renderer rebuilds
// its atlas and re-uploads on demand).
void render_reset_atlas_flags(void);

// True for the codepoints the renderer draws itself (line art, block elements,
// scan lines). Those are never sheared for italic: the geometry is ours.
int render_is_procedural(uint32_t cp);

// Shared glyph machinery (used by the CPU and GPU renderers)
Glyph *render_lookup_glyph(uint32_t cp, int wide, int style);
unsigned char render_gamma(unsigned char v);
const unsigned char *render_bg_image(int *w, int *h);

#endif
