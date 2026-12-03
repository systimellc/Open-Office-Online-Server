/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * font.c - font validation and alias parsing (see font.h)
 */
#include "font.h"
#include "text.h"

int font_sfnt_kind(const unsigned char *head, size_t n)
{
    if (n < 4) return FONT_NONE;
    /* the sfnt version / collection tag in the first four bytes */
    if (head[0] == 0x00 && head[1] == 0x01 && head[2] == 0x00 && head[3] == 0x00) return FONT_TTF;   /* TrueType  */
    if (head[0] == 'O' && head[1] == 'T' && head[2] == 'T' && head[3] == 'O') return FONT_OTF;        /* CFF/OTF   */
    if (head[0] == 't' && head[1] == 't' && head[2] == 'c' && head[3] == 'f') return FONT_TTC;        /* collection */
    if (head[0] == 't' && head[1] == 'r' && head[2] == 'u' && head[3] == 'e') return FONT_LEGACY;     /* old Mac TT */
    if (head[0] == 't' && head[1] == 'y' && head[2] == 'p' && head[3] == '1') return FONT_LEGACY;     /* sfnt Type1 */
    return FONT_NONE;
}

int font_file_name(const struct dsc$descriptor *name)
{
    static const $DESCRIPTOR(k_ttf, ".ttf");
    static const $DESCRIPTOR(k_otf, ".otf");
    static const $DESCRIPTOR(k_ttc, ".ttc");
    struct dsc$descriptor end;
    if (name->dsc$w_length <= 4) return 0;
    dsc_part(&end, name, (size_t) name->dsc$w_length - 4, 4);
    return str$case_blind_compare(&end, &k_ttf) == 0 || str$case_blind_compare(&end, &k_otf) == 0 ||
           str$case_blind_compare(&end, &k_ttc) == 0;
}

/* a view of s[from..to) with leading and trailing blanks and tabs dropped */
static void trim(const struct dsc$descriptor *s, size_t from, size_t to, struct dsc$descriptor *out)
{
    const char *p = s->dsc$a_pointer;
    while (from < to && (p[from] == ' ' || p[from] == '\t')) from++;
    while (to > from && (p[to - 1] == ' ' || p[to - 1] == '\t')) to--;
    dsc_part(out, s, from, to - from);
}

int font_alias_next(const struct dsc$descriptor *list, int *pos, struct dsc$descriptor *from,
                    struct dsc$descriptor *to)
{
    const char *p = list->dsc$a_pointer;
    size_t n = list->dsc$w_length;
    while ((size_t) *pos < n) {
        size_t start = (size_t) *pos, e = start, eq = n;
        /* the entry runs to the next ';'; the first '=' splits name=subst */
        while (e < n && p[e] != ';') {
            if (p[e] == '=' && eq == n) eq = e;
            e++;
        }
        *pos = (int) (e < n ? e + 1 : n);
        if (eq < e) {
            trim(list, start, eq, from);
            trim(list, eq + 1, e, to);
            if (from->dsc$w_length && to->dsc$w_length) return 1;
        }
        /* no '=' or an empty side: skip and go on to the next entry */
    }
    return 0;
}

int font_pair_next(const struct dsc$descriptor *list, int *pos, unsigned *n, struct dsc$descriptor *from,
                   struct dsc$descriptor *to)
{
    while (*n < FONT_PAIRS_MAX && font_alias_next(list, pos, from, to)) {
        const struct dsc$descriptor *side[2];
        int i, ok = 1;
        side[0] = from;
        side[1] = to;
        for (i = 0; i < 2 && ok; i++) {
            const unsigned char *p = (const unsigned char *) side[i]->dsc$a_pointer;
            size_t len = side[i]->dsc$w_length, k;
            ok = len <= FONT_PAIR_NAME_MAX && utf8_valid(p, len);
            for (k = 0; k < len && ok; k++) ok = p[k] >= 0x20 && p[k] != 0x7F;
        }
        if (ok) {
            (*n)++;
            return 1;
        }
    }
    return 0;
}
