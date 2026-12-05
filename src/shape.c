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

/*
 * GSUB subset: single, ligature and chaining contextual substitutions from the
 * mmap'd font file. Every read is bounds checked, so a malformed font degrades
 * to "no substitutions" instead of crashing.
 */

#include "shape.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// JetBrains Mono alone reaches ~150 lookups for `calt`; keep room for it plus
// the stylistic sets a user may enable.
#define MAX_LOOKUPS 512
#define MAX_FEATURES 64
#define TAG(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct {
    uint32_t tag;
    int enabled;
} FeatureChoice;

struct ShapeFont {
    const unsigned char *data;
    int data_len;
    int gsub;      // offset of the GSUB table (0 = none)
    int gsub_len;
    int lookup_list;
    int lookups[MAX_LOOKUPS];
    int lookup_count;
};

// ---------------------------------------------------------------------------
// Big-endian readers
// ---------------------------------------------------------------------------

static int rd16(const unsigned char *d, int off, int limit) {
    if (off < 0 || off + 2 > limit) return 0;
    return (d[off] << 8) | d[off + 1];
}

static int32_t rd32(const unsigned char *d, int off, int limit) {
    if (off < 0 || off + 4 > limit) return 0;
    return ((int32_t)(uint32_t)d[off] << 24) | (d[off + 1] << 16) | (d[off + 2] << 8) | d[off + 3];
}

// ---------------------------------------------------------------------------
// Table lookup
// ---------------------------------------------------------------------------

static void find_gsub(ShapeFont *sf, const unsigned char *data, int fontstart) {
    sf->gsub = 0;
    sf->gsub_len = 0;
    int num_tables = rd16(data, fontstart + 4, fontstart + 12);
    int records = fontstart + 12;
    for (int i = 0; i < num_tables && i < 256; i++) {
        int rec = records + i * 16;
        if (rd32(data, rec, sf->data_len) == (int32_t)TAG('G', 'S', 'U', 'B')) {
            int off = (int)rd32(data, rec + 8, sf->data_len);
            int len = (int)rd32(data, rec + 12, sf->data_len);
            if (off > 0 && len > 0 && off + len <= sf->data_len) {
                sf->gsub = off;
                sf->gsub_len = len;
            }
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Feature selection
// ---------------------------------------------------------------------------

static int feature_list_offset(const ShapeFont *sf) {
    return sf->gsub + rd16(sf->data, sf->gsub + 6, sf->gsub + sf->gsub_len);
}

// Collects the lookup indices of `feature_index` into the shaper.
static void add_feature_lookups(ShapeFont *sf, int feature_index) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int list = feature_list_offset(sf);
    int rec = list + 2 + feature_index * 6;
    if (rec + 6 > limit) return;
    int feature = list + rd16(d, rec + 4, limit);
    int count = rd16(d, feature + 2, limit);
    for (int i = 0; i < count && sf->lookup_count < MAX_LOOKUPS; i++) {
        int idx = rd16(d, feature + 4 + i * 2, limit);
        int dup = 0;
        for (int k = 0; k < sf->lookup_count; k++) {
            if (sf->lookups[k] == idx) { dup = 1; break; }
        }
        if (!dup) sf->lookups[sf->lookup_count++] = idx;
    }
}

// Reads the enabled feature tags from the config string into `choices`.
static int parse_feature_choices(const char *features, FeatureChoice *choices, int cap) {
    // `calt` matters as much as liga/clig: coding fonts (JetBrains Mono, Fira
    // Code, Cascadia) implement their ligatures as contextual alternates.
    int n = 3;
    choices[0].tag = TAG('l', 'i', 'g', 'a');
    choices[0].enabled = 1;
    choices[1].tag = TAG('c', 'l', 'i', 'g');
    choices[1].enabled = 1;
    choices[2].tag = TAG('c', 'a', 'l', 't');
    choices[2].enabled = 1;
    if (!features) return n;

    const char *p = features;
    while (*p && n < cap) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        int enable = 1;
        if (*p == '+') p++;
        else if (*p == '-') { enable = 0; p++; }
        char tag[5] = {0, 0, 0, 0, 0};
        int len = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '=' && len < 4) {
            tag[len++] = *p++;
        }
        int value = -1;
        if (*p == '=') {
            p++;
            value = (*p == '1') ? 1 : 0;
            while (*p && *p != ' ' && *p != '\t' && *p != ',') p++;
        }
        if (len == 0) continue;
        if (value >= 0) enable = value;
        while (len < 4) tag[len++] = ' ';
        uint32_t t = TAG(tag[0], tag[1], tag[2], tag[3]);
        int existing = -1;
        for (int i = 0; i < n; i++) if (choices[i].tag == t) { existing = i; break; }
        if (existing >= 0) choices[existing].enabled = enable;
        else { choices[n].tag = t; choices[n].enabled = enable; n++; }
    }
    return n;
}

// Picks the script's default LangSys (DFLT, else the first script).
static int default_langsys(const ShapeFont *sf) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int script_list = sf->gsub + rd16(d, sf->gsub + 4, limit);
    int count = rd16(d, script_list, limit);
    int chosen = -1;
    for (int i = 0; i < count && i < 256; i++) {
        int rec = script_list + 2 + i * 6;
        uint32_t tag = (uint32_t)rd32(d, rec, limit);
        if (tag == TAG('D', 'F', 'L', 'T')) { chosen = rec; break; }
        if (chosen < 0 && i == 0) chosen = rec;
    }
    if (chosen < 0) return -1;
    int script = script_list + rd16(d, chosen + 4, limit);
    int langsys = rd16(d, script, limit);
    if (!langsys) return -1;
    return script + langsys;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

ShapeFont *shape_font_create(const unsigned char *data, int fontstart,
                             const char *features) {
    if (!data || fontstart < 0) return NULL;
    ShapeFont *sf = calloc(1, sizeof(*sf));
    if (!sf) return NULL;
    sf->data = data;
    sf->data_len = 0x7FFFFFFF;
    find_gsub(sf, data, fontstart);
    if (!sf->gsub) return sf; // valid, but nothing to apply

    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    sf->lookup_list = sf->gsub + rd16(d, sf->gsub + 8, limit);

    FeatureChoice choices[MAX_FEATURES];
    int n_choices = parse_feature_choices(features, choices, MAX_FEATURES);

    int langsys = default_langsys(sf);
    if (langsys < 0) return sf;
    int required = rd16(d, langsys + 2, limit);
    if (required != 0xFFFF) add_feature_lookups(sf, required);
    int count = rd16(d, langsys + 4, limit);
    for (int i = 0; i < count && i < 256; i++) {
        int feature_index = rd16(d, langsys + 6 + i * 2, limit);
        int list = feature_list_offset(sf);
        int rec = list + 2 + feature_index * 6;
        uint32_t tag = (uint32_t)rd32(d, rec, limit);
        int enabled = 0;
        for (int c = 0; c < n_choices; c++) {
            if (choices[c].tag == tag) { enabled = choices[c].enabled; break; }
        }
        if (enabled) add_feature_lookups(sf, feature_index);
    }
    return sf;
}

void shape_font_destroy(ShapeFont *sf) {
    free(sf);
}

int shape_font_usable(const ShapeFont *sf) {
    return sf && sf->gsub && sf->lookup_count > 0;
}

// Coverage index for `glyph`, or -1 when not covered.
static int coverage_index(const ShapeFont *sf, int coverage, int glyph) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int format = rd16(d, coverage, limit);
    if (format == 1) {
        int count = rd16(d, coverage + 2, limit);
        int lo = 0, hi = count - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            int g = rd16(d, coverage + 4 + mid * 2, limit);
            if (g == glyph) return mid;
            if (g < glyph) lo = mid + 1;
            else hi = mid - 1;
        }
        return -1;
    }
    if (format == 2) {
        int count = rd16(d, coverage + 2, limit);
        for (int i = 0; i < count; i++) {
            int rec = coverage + 4 + i * 6;
            int start = rd16(d, rec, limit);
            int end = rd16(d, rec + 2, limit);
            if (glyph >= start && glyph <= end) {
                return rd16(d, rec + 4, limit) + (glyph - start);
            }
        }
        return -1;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Substitution (single, ligature, chaining contextual). Coding fonts drive
// ligatures through `calt`, so the backtrack/input/lookahead context has to be
// matched, not skipped.
// ---------------------------------------------------------------------------

typedef struct {
    ShapeFont *sf;
    uint32_t *glyphs;
    uint16_t *clusters;
    int n;
} Run;

static int lookup_offset(const ShapeFont *sf, int index) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    if (index < 0) return 0;
    int count = rd16(d, sf->lookup_list, limit);
    if (index >= count) return 0;
    return sf->lookup_list + rd16(d, sf->lookup_list + 2 + index * 2, limit);
}

// Class of a glyph according to a ClassDef table (0 when unlisted).
static int class_of(const ShapeFont *sf, int classdef, int glyph) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int format = rd16(d, classdef, limit);
    if (format == 1) {
        int start = rd16(d, classdef + 2, limit);
        int count = rd16(d, classdef + 4, limit);
        if (glyph < start || glyph >= start + count) return 0;
        return rd16(d, classdef + 6 + (glyph - start) * 2, limit);
    }
    if (format == 2) {
        int count = rd16(d, classdef + 2, limit);
        for (int i = 0; i < count; i++) {
            int rec = classdef + 4 + i * 6;
            int start = rd16(d, rec, limit);
            int end = rd16(d, rec + 2, limit);
            if (glyph >= start && glyph <= end) return rd16(d, rec + 4, limit);
        }
    }
    return 0;
}

static int cov_match(const ShapeFont *sf, int coverage, int glyph) {
    return coverage_index(sf, coverage, glyph) >= 0;
}

static int apply_single_at(const ShapeFont *sf, int sub, Run *run, int pos) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int format = rd16(d, sub, limit);
    int coverage = sub + rd16(d, sub + 2, limit);
    int idx = coverage_index(sf, coverage, (int)run->glyphs[pos]);
    if (idx < 0) return 0;
    if (format == 1) {
        int delta = (int16_t)rd16(d, sub + 4, limit);
        run->glyphs[pos] = (uint32_t)((int)run->glyphs[pos] + delta);
        return 1;
    }
    if (format == 2) {
        int count = rd16(d, sub + 4, limit);
        if (idx >= count) return 0;
        uint32_t repl = (uint32_t)rd16(d, sub + 6 + idx * 2, limit);
        if (!repl) return 0;
        run->glyphs[pos] = repl;
        return 1;
    }
    return 0;
}

// Returns the number of glyphs the ligature consumed, 0 when it did not match.
static int apply_ligature_at(const ShapeFont *sf, int sub, Run *run, int pos) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    if (rd16(d, sub, limit) != 1) return 0;
    int coverage = sub + rd16(d, sub + 2, limit);
    int set_count = rd16(d, sub + 4, limit);
    int cov = coverage_index(sf, coverage, (int)run->glyphs[pos]);
    if (cov < 0 || cov >= set_count) return 0;

    int set = sub + rd16(d, sub + 6 + cov * 2, limit);
    int lig_count = rd16(d, set, limit);
    for (int l = 0; l < lig_count; l++) {
        int lig = set + rd16(d, set + 2 + l * 2, limit);
        int lig_glyph = rd16(d, lig, limit);
        int comps = rd16(d, lig + 2, limit);
        if (comps < 2 || pos + comps > run->n) continue;
        int ok = 1;
        for (int c = 1; c < comps && ok; c++) {
            if ((int)run->glyphs[pos + c] != rd16(d, lig + 2 + c * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        run->glyphs[pos] = (uint32_t)lig_glyph;
        memmove(&run->glyphs[pos + 1], &run->glyphs[pos + comps],
                (size_t)(run->n - pos - comps) * sizeof(uint32_t));
        memmove(&run->clusters[pos + 1], &run->clusters[pos + comps],
                (size_t)(run->n - pos - comps) * sizeof(uint16_t));
        run->n -= comps - 1;
        return comps;
    }
    return 0;
}

static int apply_at(ShapeFont *sf, Run *run, int lookup_index, int pos, int depth);

static int ctx_match_fmt3(ShapeFont *sf, int sub, Run *run, int pos) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int p = sub + 2;
    int bt = rd16(d, p, limit); p += 2;
    for (int i = 0; i < bt; i++) {
        int cov = sub + rd16(d, p + i * 2, limit);
        if (pos - 1 - i < 0 || !cov_match(sf, cov, (int)run->glyphs[pos - 1 - i])) return 0;
    }
    p += bt * 2;
    int in = rd16(d, p, limit); p += 2;
    if (in < 1 || pos + in > run->n) return 0;
    for (int i = 0; i < in; i++) {
        int cov = sub + rd16(d, p + i * 2, limit);
        if (!cov_match(sf, cov, (int)run->glyphs[pos + i])) return 0;
    }
    p += in * 2;
    int la = rd16(d, p, limit); p += 2;
    for (int i = 0; i < la; i++) {
        int cov = sub + rd16(d, p + i * 2, limit);
        if (pos + in + i >= run->n || !cov_match(sf, cov, (int)run->glyphs[pos + in + i])) return 0;
    }
    p += la * 2;
    return p; // record array starts here; the caller reads the count from it
}

static int ctx_match_fmt1(ShapeFont *sf, int sub, Run *run, int pos) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int coverage = sub + rd16(d, sub + 2, limit);
    int set_count = rd16(d, sub + 4, limit);
    int cov = coverage_index(sf, coverage, (int)run->glyphs[pos]);
    if (cov < 0 || cov >= set_count) return 0;
    int set = sub + rd16(d, sub + 6 + cov * 2, limit);
    int rule_count = rd16(d, set, limit);
    for (int r = 0; r < rule_count; r++) {
        int rule = set + rd16(d, set + 2 + r * 2, limit);
        int p = rule;
        int bt = rd16(d, p, limit); p += 2;
        int ok = 1;
        for (int i = 0; i < bt && ok; i++) {
            if (pos - 1 - i < 0 || (int)run->glyphs[pos - 1 - i] != rd16(d, p + i * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += bt * 2;
        int in = rd16(d, p, limit); p += 2;
        if (in < 1 || pos + in > run->n) continue;
        for (int i = 1; i < in && ok; i++) {
            if ((int)run->glyphs[pos + i] != rd16(d, p + (i - 1) * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += (in - 1) * 2;
        int la = rd16(d, p, limit); p += 2;
        for (int i = 0; i < la && ok; i++) {
            if (pos + in + i >= run->n ||
                (int)run->glyphs[pos + in + i] != rd16(d, p + i * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += la * 2;
        return p;
    }
    return 0;
}

static int ctx_match_fmt2(ShapeFont *sf, int sub, Run *run, int pos) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int coverage = sub + rd16(d, sub + 2, limit);
    if (!cov_match(sf, coverage, (int)run->glyphs[pos])) return 0;
    int bt_def = sub + rd16(d, sub + 4, limit);
    int in_def = sub + rd16(d, sub + 6, limit);
    int la_def = sub + rd16(d, sub + 8, limit);
    int set_count = rd16(d, sub + 10, limit);
    int cls = class_of(sf, in_def, (int)run->glyphs[pos]);
    if (cls <= 0 || cls >= set_count) return 0;
    int set = sub + rd16(d, sub + 12 + cls * 2, limit);
    int rule_count = rd16(d, set, limit);
    for (int r = 0; r < rule_count; r++) {
        int rule = set + rd16(d, set + 2 + r * 2, limit);
        int p = rule;
        int bt = rd16(d, p, limit); p += 2;
        int ok = 1;
        for (int i = 0; i < bt && ok; i++) {
            if (pos - 1 - i < 0 ||
                class_of(sf, bt_def, (int)run->glyphs[pos - 1 - i]) != rd16(d, p + i * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += bt * 2;
        int in = rd16(d, p, limit); p += 2;
        if (in < 1 || pos + in > run->n) continue;
        for (int i = 1; i < in && ok; i++) {
            if (class_of(sf, in_def, (int)run->glyphs[pos + i]) != rd16(d, p + (i - 1) * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += (in - 1) * 2;
        int la = rd16(d, p, limit); p += 2;
        for (int i = 0; i < la && ok; i++) {
            if (pos + in + i >= run->n ||
                class_of(sf, la_def, (int)run->glyphs[pos + in + i]) != rd16(d, p + i * 2, limit)) ok = 0;
        }
        if (!ok) continue;
        p += la * 2;
        return p;
    }
    return 0;
}

static int apply_context_at(ShapeFont *sf, int sub, Run *run, int pos, int depth) {
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int format = rd16(d, sub, limit);
    int records = 0;
    if (format == 3) records = ctx_match_fmt3(sf, sub, run, pos);
    else if (format == 1) records = ctx_match_fmt1(sf, sub, run, pos);
    else if (format == 2) records = ctx_match_fmt2(sf, sub, run, pos);
    if (records <= 0) return 0;

    int count = rd16(d, records, limit);
    if (count > 64) count = 64;
    for (int i = 0; i < count; i++) {
        int rec = records + 2 + i * 4;
        int seq = rd16(d, rec, limit);
        int lookup = rd16(d, rec + 2, limit);
        if (pos + seq >= run->n) continue;
        apply_at(sf, run, lookup, pos + seq, depth + 1);
    }
    return 1;
}

static int apply_at(ShapeFont *sf, Run *run, int lookup_index, int pos, int depth) {
    if (depth > 6 || pos < 0 || pos >= run->n) return 0;
    const unsigned char *d = sf->data;
    int limit = sf->gsub + sf->gsub_len;
    int lookup = lookup_offset(sf, lookup_index);
    if (lookup <= 0) return 0;
    int type = rd16(d, lookup, limit);
    int subs = rd16(d, lookup + 4, limit);
    for (int s = 0; s < subs; s++) {
        int sub = lookup + rd16(d, lookup + 6 + s * 2, limit);
        int t = type;
        if (t == 7) {
            t = rd16(d, sub + 2, limit);
            sub = sub + rd32(d, sub + 4, limit);
        }
        if (t == 1) {
            if (apply_single_at(sf, sub, run, pos)) return 1;
        } else if (t == 4) {
            int used = apply_ligature_at(sf, sub, run, pos);
            if (used) return used;
        } else if (t == 6) {
            if (apply_context_at(sf, sub, run, pos, depth)) return 1;
        }
    }
    return 0;
}

int shape_run(ShapeFont *sf, const uint32_t *glyphs, const uint16_t *clusters,
              int count, ShapedGlyph *out, int cap) {
    if (!sf || !glyphs || count <= 0 || !out || cap <= 0) return 0;
    if (count > 1024) count = 1024;

    uint32_t work[1024];
    uint16_t work_clusters[1024];
    Run run = { sf, work, work_clusters, count };
    for (int i = 0; i < count; i++) {
        work[i] = glyphs[i];
        work_clusters[i] = clusters ? clusters[i] : (uint16_t)i;
    }

    if (shape_font_usable(sf)) {
        for (int i = 0; i < sf->lookup_count; i++) {
            int pos = 0;
            while (pos < run.n) {
                int used = apply_at(sf, &run, sf->lookups[i], pos, 0);
                pos += used > 0 ? used : 1;
            }
        }
    }

    int written = run.n < cap ? run.n : cap;
    for (int i = 0; i < written; i++) {
        out[i].glyph = work[i];
        out[i].cluster = work_clusters[i];
    }
    return written;
}
