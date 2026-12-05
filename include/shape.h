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

#ifndef SHAPE_H
#define SHAPE_H

#include <stdint.h>

// Minimal OpenType substitution for the terminal grid: single substitutions
// (stylistic sets, slashed zero) and ligatures, selected by feature tag.
// Mark positioning and reordering (Arabic, Indic) are out of scope; those keep
// one glyph per cell. Works on glyph indices, not codepoints.

typedef struct ShapeFont ShapeFont;

typedef struct {
    uint32_t glyph;   // glyph index after substitution
    uint16_t cluster; // input index this glyph started at
} ShapedGlyph;

// Build a shaper for a face. `features` is a space separated tag list using
// the "+tag" / "-tag" / "tag=0|1" syntax; NULL means the defaults (liga, clig,
// calt).
ShapeFont *shape_font_create(const unsigned char *data, int fontstart,
                             const char *features);
void shape_font_destroy(ShapeFont *sf);

// True when the face has a usable GSUB table and at least one lookup.
int shape_font_usable(const ShapeFont *sf);

// Apply the enabled lookups to a run of glyph indices. Writes at most `cap`
// glyph/cluster pairs and returns how many were produced (the run shrinks when
// ligatures combine cells).
int shape_run(ShapeFont *sf, const uint32_t *glyphs, const uint16_t *clusters,
              int count, ShapedGlyph *out, int cap);

#endif
