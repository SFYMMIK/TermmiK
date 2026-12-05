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

#ifndef URL_H
#define URL_H

#include <stddef.h>

#include "vt_parser.h"

// Plain-text URL detection for Ctrl+click and the Ctrl+hover underline.
//
// `rows` is one logical line (already unwrapped), `cols` wide. On a match `out`
// gets the link to open (a bare "www." gets an "http://" prefix), *c1/*c2 the
// column span on `row_index`, and the return value is 1. ASCII only, matched by
// scheme, trailing punctuation trimmed.
int url_at_cells(const Cell *const *rows, int num_rows, int cols,
                 int row_index, int col, char *out, size_t cap,
                 int *c1, int *c2);

#endif
