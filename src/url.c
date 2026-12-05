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

#include "url.h"

#include <stdint.h>
#include <string.h>

static int has_prefix_ci(const char *s, const char *prefix)
{
    for (int i = 0; prefix[i]; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != prefix[i]) return 0;
    }
    return 1;
}

static int url_scheme_at(const char *line, int i)
{
    static const char *prefixes[] = {
        "https://", "http://", "ftps://", "ftp://", "file://", "mailto:", "www.",
    };
    for (unsigned p = 0; p < sizeof(prefixes) / sizeof(*prefixes); p++) {
        if (has_prefix_ci(line + i, prefixes[p])) return 1;
    }
    return 0;
}

// ASCII only: terminal URLs are ASCII in practice, and treating anything else
// as a terminator keeps wide cells from splitting a match.
static int url_body_char(unsigned char c)
{
    if (c <= 0x20 || c >= 0x7F) return 0;
    switch (c) {
        case '"': case '\'': case '<': case '>': case '`': case '|': case '\\':
            return 0;
    }
    return 1;
}

// Characters that can belong to a URL token. Only used to reject a match that
// starts in the middle of one ("xhttps://..."), so an opening bracket or quote
// in front of a link is still a boundary.
static int url_token_char(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
        return 1;
    switch (c) {
        case '.': case '_': case '-': case ':': case '@': case '/': case '%':
        case '+': case '=': case '&': case '?': case '#': case '~': case '$':
            return 1;
    }
    return 0;
}

// Trailing characters that are nearly always sentence punctuation.
static int url_trailing_punct(unsigned char c)
{
    return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
           c == '?' || c == ')' || c == ']' || c == '}' || c == '*' || c == '-';
}

int url_at_cells(const Cell *const *rows, int num_rows, int cols,
                 int row_index, int col, char *out, size_t cap,
                 int *c1, int *c2)
{
    if (!rows || !out || num_rows <= 0 || cols <= 0) return 0;
    if (row_index < 0 || row_index >= num_rows) return 0;
    if (col < 0 || col >= cols) return 0;

    size_t total = (size_t)cols * (size_t)num_rows;
    char line[(size_t)cols * 8 > 4096 ? 4096 : (size_t)cols * 8];
    if (total + 1 > sizeof(line)) return 0; // caller passed a huge grid

    size_t n = 0;
    for (int r = 0; r < num_rows; r++) {
        for (int x = 0; x < cols; x++) {
            uint32_t cp = rows[r][x].char_code;
            // Trail halves of wide characters and blank cells read as spaces
            // and therefore end a URL, like any other whitespace.
            line[n++] = (cp > 0x20 && cp < 0x7F) ? (char)cp : ' ';
        }
    }
    line[n] = '\0';

    int clicked = row_index * cols + col;

    for (int i = 0; i + 4 < (int)n; i++) {
        if (!url_scheme_at(line, i)) continue;
        if (i > 0 && url_token_char((unsigned char)line[i - 1])) continue; // mid-token
        int end = i;
        while (end < (int)n && url_body_char((unsigned char)line[end])) end++;
        while (end > i && url_trailing_punct((unsigned char)line[end - 1])) end--;
        int len = end - i;
        if (len < 4 || clicked < i || clicked >= end) continue;
        if ((size_t)len + 8 > cap) return 0;

        // Underline only the part of the link that lives on the clicked row.
        int start = row_index * cols, stop = start + cols;
        int a = (i > start) ? i - start : 0;
        int b = (end < stop) ? end - start : cols;
        if (b <= a) return 0;
        *c1 = a;
        *c2 = b - 1;

        size_t off = 0;
        if (has_prefix_ci(line + i, "www.")) {
            memcpy(out, "http://", 7);
            off = 7;
        }
        memcpy(out + off, line + i, (size_t)len);
        out[off + (size_t)len] = '\0';
        return 1;
    }
    return 0;
}
