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

/*
* Function: font_sfnt_kind
*
* Description: the sfnt kind from the first bytes of a font file (head: four of
*              them or more), or FONT_NONE if the magic is not one of the font
*              signatures
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       first      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if first is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int font_sfnt_kind(const struct dsc$descriptor *first)
{
    DSC_IN(first);
    /* unsigned bytes: the TrueType signature is compared with 0x00 0x01,
     * and a plain char may be signed */
    const unsigned char *head = (const unsigned char *) first->dsc$a_pointer;
    if (first->dsc$w_length < 4) return FONT_NONE;
    /* the sfnt version / collection tag in the first four bytes */
    if (head[0] == 0x00 && head[1] == 0x01 && head[2] == 0x00 && head[3] == 0x00) return FONT_TTF;   /* TrueType  */
    if (head[0] == 'O' && head[1] == 'T' && head[2] == 'T' && head[3] == 'O') return FONT_OTF;        /* CFF/OTF   */
    if (head[0] == 't' && head[1] == 't' && head[2] == 'c' && head[3] == 'f') return FONT_TTC;        /* collection */
    if (head[0] == 't' && head[1] == 'r' && head[2] == 'u' && head[3] == 'e') return FONT_LEGACY;     /* old Mac TT */
    if (head[0] == 't' && head[1] == 'y' && head[2] == 'p' && head[3] == '1') return FONT_LEGACY;     /* sfnt Type1 */
    return FONT_NONE;
}

/*
* Function: font_file_name
*
* Description: Is this a font file by its name - .ttf, .otf or .ttc? (What the
*              file really is, its first bytes say: font_sfnt_kind.) The
*              comparison is case-blind against ASCII constants of the same
*              length as the tail cut out for it - the two conditions under
*              which dsc.h allows STR$CASE_BLIND_COMPARE.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int font_file_name(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_ttf, ".ttf");
    static const $DESCRIPTOR(k_otf, ".otf");
    static const $DESCRIPTOR(k_ttc, ".ttc");
    struct dsc$descriptor end;
    if (name->dsc$w_length <= 4) return 0;
    dsc_part(&end, name, (size_t) name->dsc$w_length - 4, 4);
    return str$case_blind_compare(&end, &k_ttf) == 0 || str$case_blind_compare(&end, &k_otf) == 0 ||
           str$case_blind_compare(&end, &k_ttc) == 0;
}

/*
* Function: trim
*
* Description: a view of s[from..to) with leading and trailing blanks and tabs
*              dropped
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       from       size_t            -               IN
*       to         size_t            -               IN
*       out        dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void trim(const struct dsc$descriptor *s, size_t from, size_t to, struct dsc$descriptor *out)
{
    DSC_IN(s);
    const char *p = s->dsc$a_pointer;
    while (from < to && (p[from] == ' ' || p[from] == '\t')) from++;
    while (to > from && (p[to - 1] == ' ' || p[to - 1] == '\t')) to--;
    dsc_part(out, s, from, to - from);
}

/*
* Function: font_alias_next
*
* Description: iterate "from=to; from2=to2": with *pos starting at 0, each call
*              fills from/to (views into list, trimmed of blanks) and advances
*              *pos, and returns 1 while an entry with a non-empty name and
*              substitute remains, 0 at the end. Malformed entries (no '=',
*              empty side) are skipped.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*       pos        int *             -               IN/OUT
*       from       dsc$descriptor *  -               OUT
*       to         dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int font_alias_next(const struct dsc$descriptor *list, int *pos, struct dsc$descriptor *from,
                    struct dsc$descriptor *to)
{
    DSC_IN(list);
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

/*
* Function: font_pair_next
*
* Description: The next pair of FontAliases that may be passed on. A pair ends
*              up in LibreOffice's configuration file, so each side must be
*              what a name can be: well-formed UTF-8, no control character, not
*              over-long. A pair that is not is passed over, not treated as the
*              end; at most FONT_PAIRS_MAX pairs are given out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*       pos        int *             -               IN/OUT
*       n          unsigned *        -               IN/OUT
*       from       dsc$descriptor *  -               OUT
*       to         dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int font_pair_next(const struct dsc$descriptor *list, int *pos, unsigned *n, struct dsc$descriptor *from,
                   struct dsc$descriptor *to)
{
    DSC_IN(list);
    while (*n < FONT_PAIRS_MAX && font_alias_next(list, pos, from, to)) {
        const struct dsc$descriptor *side[2];
        int i, ok = 1;
        side[0] = from;
        side[1] = to;
        for (i = 0; i < 2 && ok; i++) {
            const unsigned char *p = (const unsigned char *) side[i]->dsc$a_pointer;
            size_t len = side[i]->dsc$w_length, k;
            ok = len <= FONT_PAIR_NAME_MAX && utf8_valid_dx(side[i]);
            for (k = 0; k < len && ok; k++) ok = p[k] >= 0x20 && p[k] != 0x7F;
        }
        if (ok) {
            (*n)++;
            return 1;
        }
    }
    return 0;
}
