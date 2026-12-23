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
 * webfont.c - a font file as a web page needs it (see webfont.h)
 *
 * A font file is data from outside: every number in it is compared with
 * the length of what it points into before anything is read there
 * (wf_in). The accessors (dscacc.h) would stop the process on a read
 * outside a descriptor - that is for an error of this program, and a
 * damaged font file is not one.
 *
 * All numbers of a font file are big-endian and stand where they stand,
 * aligned or not: they are read a byte at a time (rd_be16, rd_be32).
 */
#include "webfont.h"
#include "dscacc.h"
#include <str$routines.h>

#define TAG(a, b, c, d) ((uint32_t) (a) << 24 | (uint32_t) (b) << 16 | (uint32_t) (c) << 8 | (uint32_t) (d))
#define T_TTCF TAG('t', 't', 'c', 'f')      /* a collection                          */
#define T_OTTO TAG('O', 'T', 'T', 'O')      /* a font with CFF outlines              */
#define T_TRUE TAG('t', 'r', 'u', 'e')      /* TrueType, as Apple wrote it           */
#define T_TTF  0x00010000u                  /* TrueType                              */
#define T_HEAD TAG('h', 'e', 'a', 'd')
#define T_NAME TAG('n', 'a', 'm', 'e')
#define T_CMAP TAG('c', 'm', 'a', 'p')
#define T_OS2  TAG('O', 'S', '/', '2')
#define T_MAXP TAG('m', 'a', 'x', 'p')
#define T_GLYF TAG('g', 'l', 'y', 'f')
#define T_LOCA TAG('l', 'o', 'c', 'a')
#define T_CFF  TAG('C', 'F', 'F', ' ')
#define T_CFF2 TAG('C', 'F', 'F', '2')
#define T_DSIG TAG('D', 'S', 'I', 'G')
#define T_FVAR TAG('f', 'v', 'a', 'r')      /* the axes of a font of many weights    */

#define WF_NONE      UINT64_MAX     /* "no such font": no place in a file            */
#define WF_NAMES_MAX 4096u          /* records of a name table that are looked at    */
#define WF_AXES_MAX  64u            /* axes of a font that are looked at             */
#define WF_BLOCK_MAX 16777216u      /* bytes of one stored meta-block of Brotli: its
                                     * length less one is written in 24 bits         */

/*
* Function: wf_in
*
* Description: 1 if the n bytes from off on lie inside f - asked before every
*              read at a place a font file names.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       f          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if f is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_in(const struct dsc64$descriptor *f, uint64_t off, uint64_t n)
{
    DSC64_IN(f);
    return off <= f->dsc64$q_length && n <= f->dsc64$q_length - off;
}

/*
* Function: wf_name_fits
*
* Description: 1 if name is 1 to max letters, digits, spaces, hyphens and
*              underscores - and full stops, with stop - and has no space first
*              or last: a name that is written into a stylesheet and a style as
*              it is, where no other character is let in.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*       max        size_t            -               IN
*       stop       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_name_fits(const struct dsc$descriptor *name, size_t max, int stop)
{
    DSC_IN(name);
    size_t i, len = name->dsc$w_length;
    int fits = len >= 1u && len <= max && ch_at(name, 0) != ' ' && ch_at(name, len - 1u) != ' ';
    for (i = 0; fits && i < len; i++) {
        unsigned int c = ch_at(name, i);
        fits = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' ||
               c == '-' || c == '_' || (stop && c == '.');
    }
    return fits;
}

/*
* Function: webfont_family_fits
*
* Description: webfont_family_fits() - webfont.h.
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
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
int webfont_family_fits(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    return wf_name_fits(name, WEBFONT_FAMILY_MAX, 0);
}

/* what wf_spelled puts between two words of a name */
#define WF_BETWEEN_NONE  0      /* nothing, or the one hyphen it is told   */
#define WF_BETWEEN_BLANK 1      /* a blank                                 */

/*
* Function: wf_spelled
*
* Description: Appends to list one spelling of the words of name (see
*              webfont_spellings) and a line feed after it: the words - what
*              blanks and hyphens keep apart - with between (WF_BETWEEN_BLANK)
*              a blank between each two, or with nothing between them but,
*              where hyphen is not 0, a hyphen before the word of that number
*              (from 1: before the second word). Nothing is appended where the
*              spelling is name itself. 1, or 0 if list or the memory for the
*              spelling failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       between    int               -               IN
*       hyphen     unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if list is not
*               a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the names an installed font is found by, guessed from its family's)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_spelled(buf *list, const struct dsc$descriptor *name, int between, unsigned int hyphen)
{
    BLK_IN(list, buf);
    DSC_IN(name);
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(k_hyphen, "-");
    static const $DESCRIPTOR(k_nl, "\n");
    $DESCRIPTOR_D(spelled);
    struct dsc$descriptor part;
    size_t i, from = 0, len = name->dsc$w_length;
    unsigned int words = 0, c;
    int ok = 1, inside = 0;
    /* a word ends before a blank, a hyphen or the end of the name; what
     * goes between it and the word before it is put in front of it */
    for (i = 0; ok && i <= len; i++) {
        c = i < len ? ch_at(name, i) : ' ';
        if (c != ' ' && c != '-' && !inside) {
            from = i;
            inside = 1;
        } else if ((c == ' ' || c == '-') && inside) {
            if (words && between == WF_BETWEEN_BLANK) ok = $VMS_STATUS_SUCCESS(str$append(&spelled, &k_blank));
            else if (words && words == hyphen) ok = $VMS_STATUS_SUCCESS(str$append(&spelled, &k_hyphen));
            dsc_part(&part, name, from, i - from);
            ok = ok && $VMS_STATUS_SUCCESS(str$append(&spelled, &part));
            words++;
            inside = 0;
        }
    }
    if (ok && str$compare_eql(&spelled, name) != 0) ok = buf_append(list, &spelled) && buf_append(list, &k_nl);
    str$free1_dx(&spelled);
    return ok;
}

/*
* Function: webfont_spellings
*
* Description: webfont_spellings() - webfont.h. The words are counted first: a
*              name of one word has its two lines and no other.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       family     dsc$descriptor *  const           IN
*       list       buf *             -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if family is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if list is not
*               a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the names an installed font is found by, guessed from its family's)
*
* Copyright: (C) Bruli, 2026
*
*/
int webfont_spellings(const struct dsc$descriptor *family, buf *list)
{
    DSC_IN(family);
    BLK_IN(list, buf);
    static const $DESCRIPTOR(k_regular, " Regular\n");
    static const $DESCRIPTOR(k_nl, "\n");
    size_t i, len = family->dsc$w_length;
    unsigned int words = 0, k, c;
    int ok, inside = 0;
    for (i = 0; i < len; i++) {
        c = ch_at(family, i);
        if (c != ' ' && c != '-' && !inside) words++;
        inside = c != ' ' && c != '-';
    }
    ok = buf_append(list, family) && buf_append(list, &k_nl) && buf_append(list, family) && buf_append(list, &k_regular);
    if (ok && words > 1u) {
        /* the full name's way; the PostScript name's ways - the style may
         * begin at any word but the first -; and its way without a hyphen */
        ok = wf_spelled(list, family, WF_BETWEEN_BLANK, 0);
        for (k = 1; ok && k < words; k++) ok = wf_spelled(list, family, WF_BETWEEN_NONE, k);
        ok = ok && wf_spelled(list, family, WF_BETWEEN_NONE, 0);
    }
    return ok;
}

/*
* Function: webfont_sum
*
* Description: webfont_sum() - webfont.h: FNV-1a in 64 bits - for each byte,
*              the sum so far exclusive-or the byte, times the prime
*              0x100000001B3, begun at 0xCBF29CE484222325.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t webfont_sum(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    uint64_t sum = 0xCBF29CE484222325ull, i;
    for (i = 0; i < data->dsc64$q_length; i++) sum = (sum ^ rd_u8(data, i)) * 0x100000001B3ull;
    return sum;
}

/*
* Function: wf_font_at
*
* Description: Where in the file the font number index begins - its table
*              directory -, or WF_NONE: a font file is its one font (index 0),
*              a collection ('ttcf') lists where each of its fonts begins. The
*              place is what the file says; wf_tables finds out whether a font
*              is there.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       index      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t wf_font_at(const struct dsc64$descriptor *file, unsigned int index)
{
    DSC64_IN(file);
    uint64_t at = WF_NONE;
    if (wf_in(file, 0, 12)) {
        if (rd_be32(file, 0) == T_TTCF) {
            /* 'ttcf', a version, the number of fonts, and a place for each */
            if (index < rd_be32(file, 8) && index < WEBFONT_FACES_MAX && wf_in(file, 12u + 4u * (uint64_t) index, 4))
                at = rd_be32(file, 12u + 4u * (uint64_t) index);
        } else if (index == 0u) {
            at = 0;
        }
    }
    return at;
}

/*
* Function: wf_tables
*
* Description: How many tables the font at the place at has, or 0 if what is
*              there is not a font this module reads: a version it knows
*              (TrueType, 'OTTO', 'true'), 1 to WEBFONT_TABLES_MAX tables, the
*              directory and every table inside the file, every tag four
*              printable characters, and no tag twice. After this the tables of
*              the font can be read without asking again (wf_table).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int wf_tables(const struct dsc64$descriptor *file, uint64_t at)
{
    DSC64_IN(file);
    uint32_t version, n = 0, i, j, b;
    int ok = at != WF_NONE && wf_in(file, at, 12);
    if (ok) {
        version = rd_be32(file, at);
        n = rd_be16(file, at + 4u);
        ok = (version == T_TTF || version == T_OTTO || version == T_TRUE) && n >= 1u && n <= WEBFONT_TABLES_MAX &&
             wf_in(file, at + 12u, 16u * (uint64_t) n);
    }
    /* a record: the tag, a checksum, where the table is and how long */
    for (i = 0; ok && i < n; i++) {
        uint64_t rec = at + 12u + 16u * (uint64_t) i;
        ok = wf_in(file, rd_be32(file, rec + 8u), rd_be32(file, rec + 12u));
        for (b = 0; ok && b < 4u; b++) ok = rd_u8(file, rec + b) >= 0x20u && rd_u8(file, rec + b) <= 0x7Eu;
        for (j = 0; ok && j < i; j++) ok = rd_be32(file, at + 12u + 16u * (uint64_t) j) != rd_be32(file, rec);
    }
    return ok ? n : 0u;
}

/*
* Function: wf_table
*
* Description: The table tag of the font at the place at, which has n tables
*              (wf_tables said so: every table is inside the file): tab becomes
*              a view of it and the answer is 1, or tab is empty and the answer
*              0 where the font has no such table.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       n          unsigned int        -               IN
*       tag        uint32_t            -               IN
*       tab        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_table(const struct dsc64$descriptor *file, uint64_t at, unsigned int n, uint32_t tag,
                    struct dsc64$descriptor *tab)
{
    DSC64_IN(file);
    unsigned int i;
    int found = 0;
    dsc64_part(tab, file, 0, 0);
    for (i = 0; !found && i < n; i++) {
        uint64_t rec = at + 12u + 16u * (uint64_t) i;
        if (rd_be32(file, rec) == tag) {
            dsc64_part(tab, file, rd_be32(file, rec + 8u), rd_be32(file, rec + 12u));
            found = 1;
        }
    }
    return found;
}

/*
* Function: wf_name_rank
*
* Description: How much a record of a name table is wanted, by the platform,
*              encoding and language it is for: 4 Windows' English (United
*              States) name - what Windows and LibreOffice show -, 3 a Unicode
*              name, 2 a Windows name in another language, 1 the Macintosh's
*              English name, 0 anything else (not read).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       platform   uint32_t  -               IN
*       encoding   uint32_t  -               IN
*       language   uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_name_rank(uint32_t platform, uint32_t encoding, uint32_t language)
{
    int rank = 0;
    if (platform == 3u && (encoding == 1u || encoding == 10u)) rank = language == 0x0409u ? 4 : 2;
    else if (platform == 0u) rank = 3;
    else if (platform == 1u && encoding == 0u && language == 0u) rank = 1;
    return rank;
}

/*
* Function: wf_name_text
*
* Description: One string of a name table - the len bytes at off, UTF-16 (wide)
*              or one byte a character - as a name: 1 and the name in out if it
*              is 1 to max characters that wf_name_fits takes, 0 and out as it
*              was otherwise. A character outside ASCII ends it: such a name is
*              not one this server writes into a page.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       names      dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       len        uint32_t            -               IN
*       wide       int                 -               IN
*       max        size_t              -               IN
*       stop       int                 -               IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if names or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_name_text(const struct dsc64$descriptor *names, uint64_t off, uint32_t len, int wide, size_t max,
                        int stop, struct dsc$descriptor *out)
{
    DSC64_IN(names);
    DSC_IN(out);
    unsigned char raw_[WEBFONT_LOCAL_MAX];
    struct dsc$descriptor raw, text;
    uint32_t step = wide ? 2u : 1u, n = len / step, i;
    int fits = len % step == 0u && n >= 1u && n <= max && max <= sizeof raw_ &&
               $VMS_STATUS_SUCCESS(dsc_view(&raw, raw_, sizeof raw_));
    for (i = 0; fits && i < n; i++) {
        uint32_t c = wide ? rd_be16(names, off + 2u * (uint64_t) i) : rd_u8(names, off + i);
        fits = c < 0x80u;
        if (fits) ch_put(&raw, i, c);
    }
    if (fits) {
        dsc_part(&text, &raw, 0, n);
        fits = wf_name_fits(&text, max, stop) && $VMS_STATUS_SUCCESS(str$copy_dx(out, &text));
    }
    return fits;
}

/*
* Function: wf_name
*
* Description: The name number id of a name table (1 the family, 4 the full
*              name, 6 the PostScript name) into out: of the records with that
*              number, the first of the most wanted kind (wf_name_rank) that is
*              a name wf_name_text takes - a font whose Windows name is
*              Japanese may still have an English one for the Macintosh. 1, or
*              0 and out empty where there is none. A table whose records are
*              not all inside it has no names.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       names      dsc64$descriptor *  const           IN
*       id         unsigned int        -               IN
*       max        size_t              -               IN
*       stop       int                 -               IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if names or out
*               are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_name(const struct dsc64$descriptor *names, unsigned int id, size_t max, int stop,
                   struct dsc$descriptor *out)
{
    DSC64_IN(names);
    DSC_IN(out);
    uint32_t count = 0, strings = 0, i;
    int rank, found = 0;
    str$free1_dx(out);
    /* a format, the number of records, where the strings begin; then the
     * records: platform, encoding, language, number, length, place */
    if (wf_in(names, 0, 6)) {
        count = rd_be16(names, 2);
        strings = rd_be16(names, 4);
        if (count > WF_NAMES_MAX) count = WF_NAMES_MAX;
        if (!wf_in(names, 6, 12u * (uint64_t) count)) count = 0;
    }
    for (rank = 4; !found && rank >= 1; rank--) {
        for (i = 0; !found && i < count; i++) {
            uint64_t rec = 6u + 12u * (uint64_t) i;
            uint32_t platform = rd_be16(names, rec), length = rd_be16(names, rec + 8u);
            uint64_t place = (uint64_t) strings + rd_be16(names, rec + 10u);
            if (rd_be16(names, rec + 6u) == id &&
                wf_name_rank(platform, rd_be16(names, rec + 2u), rd_be16(names, rec + 4u)) == rank &&
                wf_in(names, place, length))
                found = wf_name_text(names, place, length, platform != 1u, max, stop, out);
        }
    }
    return found;
}

/*
* Function: wf_text_map
*
* Description: 1 if a character map (the cmap table) has a map for text: one
*              for Unicode (platform 0) or Windows' Unicode maps (platform 3,
*              encoding 1 or 10). A font with Windows' symbol map alone
*              (Wingdings) has its drawings at places no text is written with,
*              and a browser draws a text in it with another font.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       cmap       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmap is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_text_map(const struct dsc64$descriptor *cmap)
{
    DSC64_IN(cmap);
    uint32_t count = wf_in(cmap, 0, 4) ? rd_be16(cmap, 2) : 0u, i;
    int text = 0;
    /* a version, the number of maps; then for each its platform, its
     * encoding and where it is */
    for (i = 0; !text && i < count && wf_in(cmap, 4u + 8u * (uint64_t) i, 8); i++) {
        uint32_t platform = rd_be16(cmap, 4u + 8u * (uint64_t) i), encoding = rd_be16(cmap, 6u + 8u * (uint64_t) i);
        text = platform == 0u || (platform == 3u && (encoding == 1u || encoding == 10u));
    }
    return text;
}

/*
* Function: webfont_count
*
* Description: webfont_count() - webfont.h.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int webfont_count(const struct dsc64$descriptor *file)
{
    DSC64_IN(file);
    uint32_t n = 0;
    if (wf_in(file, 0, 12)) {
        if (rd_be32(file, 0) == T_TTCF) {
            n = rd_be32(file, 8);
            if (n > WEBFONT_FACES_MAX) n = WEBFONT_FACES_MAX;
            if (!wf_in(file, 12, 4u * (uint64_t) n)) n = 0;
        } else {
            n = wf_tables(file, 0) ? 1u : 0u;
        }
    }
    return n;
}

/*
* Function: webfont_face
*
* Description: webfont_face() - webfont.h. A font is taken that has the tables
*              a browser cannot do without - head, name, cmap, OS/2, maxp - and
*              outlines: glyf with loca, or CFF. What its maker allows is the
*              embedding permission of OS/2 (fsType): nothing where only
*              bitmaps may be embedded (0x0200); otherwise the least
*              restrictive of the bits that are set, as the OpenType
*              specification has it for a font that sets several - none or
*              "editable" (0x0008): to edit; "preview and print" (0x0004): to
*              view; "restricted" (0x0002) alone: nothing. The weight is the
*              font's own (usWeightClass), or 400 and 700 by its bold bit where
*              that is not 1 to 1000. A font whose family name is that of a
*              part of a larger family says so by naming the whole as well
*              (name 16, where it differs from name 1).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       index      unsigned int        -               IN
*       family     dsc$descriptor *    -               IN/OUT
*       full       dsc$descriptor *    -               IN/OUT
*       ps         dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file,
*               family, full or ps are not a valid descriptor.
*               Can give the memory of family, full and ps back (they are empty
*               then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*   2026-12-23  Bruli       Claude       WEBFONT_PART: the family name is that of a part of a larger family
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t webfont_face(const struct dsc64$descriptor *file, unsigned int index, struct dsc$descriptor *family,
                      struct dsc$descriptor *full, struct dsc$descriptor *ps)
{
    DSC64_IN(file);
    DSC_IN(family);
    DSC_IN(full);
    DSC_IN(ps);
    struct dsc64$descriptor head, names, cmap, os2, tab;
    $DESCRIPTOR_D(whole);       /* the name of the larger family it is a part of */
    uint64_t at = wf_font_at(file, index);
    unsigned int n = wf_tables(file, at);
    uint32_t look = 0, weight, select, type;
    str$free1_dx(family);
    str$free1_dx(full);
    str$free1_dx(ps);
    if (n && wf_table(file, at, n, T_HEAD, &head) && head.dsc64$q_length >= 54u &&
        wf_table(file, at, n, T_NAME, &names) && wf_table(file, at, n, T_CMAP, &cmap) &&
        wf_table(file, at, n, T_OS2, &os2) && os2.dsc64$q_length >= 64u && wf_table(file, at, n, T_MAXP, &tab) &&
        ((wf_table(file, at, n, T_GLYF, &tab) && wf_table(file, at, n, T_LOCA, &tab)) ||
         wf_table(file, at, n, T_CFF, &tab) || wf_table(file, at, n, T_CFF2, &tab)) &&
        wf_name(&names, 1, WEBFONT_FAMILY_MAX, 0, family)) {
        wf_name(&names, 4, WEBFONT_LOCAL_MAX, 1, full);
        wf_name(&names, 6, WEBFONT_LOCAL_MAX, 1, ps);
        weight = rd_be16(&os2, 4);
        type = rd_be16(&os2, 8);
        select = rd_be16(&os2, 62);
        if (weight < 1u || weight > 1000u) weight = (select & 0x0020u) ? 700u : 400u;
        look = WEBFONT_IS | weight;
        /* italic or oblique by OS/2, or italic by the head table's style */
        if ((select & 0x0201u) || (rd_be16(&head, 44) & 0x0002u)) look |= WEBFONT_ITALIC;
        if (!wf_text_map(&cmap)) look |= WEBFONT_SYMBOL;
        /* "Montserrat Thin" of "Montserrat": the family's name is that of
         * one weight or width, and the font has another name for the whole
         * (name 16) */
        if (wf_name(&names, 16, WEBFONT_LOCAL_MAX, 1, &whole) && str$case_blind_compare(&whole, family) != 0)
            look |= WEBFONT_PART;
        if (type & 0x0200u) look |= WEBFONT_EMBED_NO;
        else if (!(type & 0x000Eu) || (type & 0x0008u)) look |= WEBFONT_EMBED_EDIT;
        else if (type & 0x0004u) look |= WEBFONT_EMBED_VIEW;
    }
    str$free1_dx(&whole);
    return look;
}

/*
* Function: webfont_axis
*
* Description: webfont_axis() - webfont.h. A font that can be drawn in more
*              than one weight or width says so in its table of variations
*              (fvar): a header of 16 bytes - at 4 where the axes begin, at 8
*              how many there are, at 10 how long the record of one is - and
*              for each axis its tag and, as numbers of 16 bits before and 16
*              bits after the point, the least, the usual and the greatest
*              value. The range is given in whole numbers that leave nothing
*              out: the least value rounded down, the greatest rounded up. No
*              range for an axis that is not there, that has one value only, or
*              whose values are not 1 to 1000 - which a stylesheet could not
*              say.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       index      unsigned int        -               IN
*       tag        uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a variable font is declared with its ranges)
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t webfont_axis(const struct dsc64$descriptor *file, unsigned int index, uint32_t tag)
{
    DSC64_IN(file);
    struct dsc64$descriptor fvar;
    uint64_t at = wf_font_at(file, index), rec;
    unsigned int n = wf_tables(file, at), axes, size, i;
    uint32_t low, high, range = 0;
    if (n && wf_table(file, at, n, T_FVAR, &fvar) && fvar.dsc64$q_length >= 16u) {
        rec = rd_be16(&fvar, 4);
        axes = rd_be16(&fvar, 8);
        size = rd_be16(&fvar, 10);
        for (i = 0; !range && size >= 20u && i < axes && i < WF_AXES_MAX && wf_in(&fvar, rec, size); i++) {
            low = rd_be32(&fvar, rec + 4u);
            high = rd_be32(&fvar, rec + 12u);
            /* a value below zero has its highest bit set: no weight and no
             * width is that */
            if (rd_be32(&fvar, rec) == tag && !(low & 0x80000000u) && !(high & 0x80000000u)) {
                low >>= 16;
                high = (high + 0xFFFFu) >> 16;
                if (low >= 1u && low < high && high <= 1000u) range = WEBFONT_AXIS_IS | (low << 12) | high;
            }
            rec += size;
        }
    }
    return range;
}

/* ---- the WOFF2 file ----------------------------------------------------------
 *
 * A WOFF2 file (W3C, "WOFF File Format 2.0") is a header of 48 bytes, a
 * directory with an entry for each table, and one Brotli stream with the
 * tables one after the other in the directory's order:
 *
 *   header     'wOF2', the font's version tag (flavor), the file's length,
 *              the number of tables, 0, the size of the font a reader
 *              rebuilds (12 + 16 for each table + the tables, each filled up
 *              to four bytes), the stream's length, a version (0.0), and
 *              five zeros: no metadata, no private data
 *   an entry   one byte - in its low six bits the table's place in the
 *              format's list of well-known tags, or 63 and then the tag
 *              itself; in its high two bits which transform the table went
 *              through -, then the table's length as a number of seven bits
 *              a byte (UIntBase128)
 *   the stream RFC 7932
 *
 * No table is transformed here. For glyf and loca "not transformed" is
 * the number 3, for every other table 0. The digital signature (DSIG) is
 * left out and bit 11 of the head table's flags is set, as the format
 * demands of whoever writes one: the font a reader rebuilds is not, byte
 * for byte, the file that was signed. loca stands directly after glyf,
 * wherever the font file had it.
 *
 * The stream is not compressed: each table is a stored meta-block of
 * Brotli - a header of three or four bytes, then the bytes as they are -,
 * a table of more than 16 MB several. The tree has no Brotli compressor;
 * a file written here is as large as the font it was made from, and every
 * reader of WOFF2 reads it.
 */

/* the format's well-known tags: a table's place here is its number in an
 * entry of the directory (W3C WOFF2, "Known Table Tags") */
static const uint32_t k_known_[63] = {
    TAG('c', 'm', 'a', 'p'), TAG('h', 'e', 'a', 'd'), TAG('h', 'h', 'e', 'a'), TAG('h', 'm', 't', 'x'),
    TAG('m', 'a', 'x', 'p'), TAG('n', 'a', 'm', 'e'), TAG('O', 'S', '/', '2'), TAG('p', 'o', 's', 't'),
    TAG('c', 'v', 't', ' '), TAG('f', 'p', 'g', 'm'), TAG('g', 'l', 'y', 'f'), TAG('l', 'o', 'c', 'a'),
    TAG('p', 'r', 'e', 'p'), TAG('C', 'F', 'F', ' '), TAG('V', 'O', 'R', 'G'), TAG('E', 'B', 'D', 'T'),
    TAG('E', 'B', 'L', 'C'), TAG('g', 'a', 's', 'p'), TAG('h', 'd', 'm', 'x'), TAG('k', 'e', 'r', 'n'),
    TAG('L', 'T', 'S', 'H'), TAG('P', 'C', 'L', 'T'), TAG('V', 'D', 'M', 'X'), TAG('v', 'h', 'e', 'a'),
    TAG('v', 'm', 't', 'x'), TAG('B', 'A', 'S', 'E'), TAG('G', 'D', 'E', 'F'), TAG('G', 'P', 'O', 'S'),
    TAG('G', 'S', 'U', 'B'), TAG('E', 'B', 'S', 'C'), TAG('J', 'S', 'T', 'F'), TAG('M', 'A', 'T', 'H'),
    TAG('C', 'B', 'D', 'T'), TAG('C', 'B', 'L', 'C'), TAG('C', 'O', 'L', 'R'), TAG('C', 'P', 'A', 'L'),
    TAG('S', 'V', 'G', ' '), TAG('s', 'b', 'i', 'x'), TAG('a', 'c', 'n', 't'), TAG('a', 'v', 'a', 'r'),
    TAG('b', 'd', 'a', 't'), TAG('b', 'l', 'o', 'c'), TAG('b', 's', 'l', 'n'), TAG('c', 'v', 'a', 'r'),
    TAG('f', 'd', 's', 'c'), TAG('f', 'e', 'a', 't'), TAG('f', 'm', 't', 'x'), TAG('f', 'v', 'a', 'r'),
    TAG('g', 'v', 'a', 'r'), TAG('h', 's', 't', 'y'), TAG('j', 'u', 's', 't'), TAG('l', 'c', 'a', 'r'),
    TAG('m', 'o', 'r', 't'), TAG('m', 'o', 'r', 'x'), TAG('o', 'p', 'b', 'd'), TAG('p', 'r', 'o', 'p'),
    TAG('t', 'r', 'a', 'k'), TAG('Z', 'a', 'p', 'f'), TAG('S', 'i', 'l', 'f'), TAG('G', 'l', 'a', 't'),
    TAG('G', 'l', 'o', 'c'), TAG('F', 'e', 'a', 't'), TAG('S', 'i', 'l', 'l')
};
static const $ARRAY(k_known, k_known_);

/*
* Function: wf_known
*
* Description: A tag's place in the format's list of well-known tags, or 63
*              ("the tag follows") where it is not one of them.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tag        uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int wf_known(uint32_t tag)
{
    unsigned int i, at = 63u;
    for (i = 0; at == 63u && i < arr_count(&k_known); i++)
        if (arr_u32(&k_known, i) == tag) at = i;
    return at;
}

/*
* Function: wf_put
*
* Description: Appends the low n bytes (1 to 8) of v to b, the highest first
*              (big) or the lowest first: a number of a WOFF2 file is
*              big-endian, the bits of a Brotli stream fill each byte from its
*              lowest. 1, or 0 if b did not take them.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       b          buf *         -               IN/OUT
*       v          uint64_t      -               IN
*       n          unsigned int  -               IN
*       big        int           -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_put(buf *b, uint64_t v, unsigned int n, int big)
{
    BLK_IN(b, buf);
    PROGRAM_ERROR_IF(n < 1u || n > 8u, "a number of 1 to 8 bytes");
    uint8_t raw_[8];
    $BYTES64(raw, raw_);
    struct dsc64$descriptor part;
    if (big) wr_be64(&raw, 0, v);
    else wr_le64(&raw, 0, v);
    dsc64_part(&part, &raw, big ? 8u - n : 0u, n);
    return buf_append64(b, &part);
}

/*
* Function: wf_put128
*
* Description: Appends v to b as the format writes a length (UIntBase128):
*              seven bits a byte, the highest first, every byte but the last
*              with its top bit set, and no byte more than the number needs. 1,
*              or 0 if b did not take them.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_put128(buf *b, uint32_t v)
{
    BLK_IN(b, buf);
    unsigned int groups = 1u, i;
    int ok = 1;
    while (groups < 5u && (v >> (7u * groups)) != 0u) groups++;
    for (i = groups; ok && i > 0u; i--)
        ok = wf_put(b, ((v >> (7u * (i - 1u))) & 0x7Fu) | (i > 1u ? 0x80u : 0u), 1, 1);
    return ok;
}

/*
* Function: wf_pick
*
* Description: The table number k (from 0) of the font at the place at, in the
*              order the WOFF2 file has them: the font's own order, without the
*              digital signature, and loca directly after glyf. The answer is
*              the table's tag and tab a view of the table, or 0 where the file
*              has fewer tables (a tag is four printable characters:
*              wf_tables). loca without glyf is in no file: such a font has no
*              outlines to find with it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       n          unsigned int        -               IN
*       k          unsigned int        -               IN
*       tab        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t wf_pick(const struct dsc64$descriptor *file, uint64_t at, unsigned int n, unsigned int k,
                        struct dsc64$descriptor *tab)
{
    DSC64_IN(file);
    unsigned int i, count = 0;
    uint32_t tag, picked = 0;
    int loca = wf_table(file, at, n, T_LOCA, tab);
    for (i = 0; !picked && i < n; i++) {
        tag = rd_be32(file, at + 12u + 16u * (uint64_t) i);
        if (tag != T_DSIG && tag != T_LOCA) {
            if (count == k) picked = tag;
            count++;
            if (!picked && tag == T_GLYF && loca) {
                if (count == k) picked = T_LOCA;
                count++;
            }
        }
    }
    wf_table(file, at, n, picked, tab);
    return picked;
}

/*
* Function: wf_stored
*
* Description: Appends data to the Brotli stream in out as stored meta-blocks,
*              at most WF_BLOCK_MAX bytes each. A meta-block's header, its bits
*              from the lowest: "not the last" (0); how many half bytes the
*              length takes (two bits: 0 for four, 1 for five, 2 for six); the
*              length less one; "stored" (1); and zeros up to the next byte.
*              The length is written in no more half bytes than it needs - a
*              reader refuses a longer form. The stream's very first block
*              (first) has one bit before it: 0, a window of 64 KB, which is
*              all a stream without references needs. Nothing for data that is
*              empty. 1, or 0 if out did not take it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        buf *               -               IN/OUT
*       data       dsc64$descriptor *  const           IN
*       first      int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_stored(buf *out, const struct dsc64$descriptor *data, int first)
{
    BLK_IN(out, buf);
    DSC64_IN(data);
    struct dsc64$descriptor part;
    uint64_t done = 0, len = data->dsc64$q_length, piece, header;
    unsigned int half, bits;
    int ok = 1;
    while (ok && done < len) {
        piece = len - done < WF_BLOCK_MAX ? len - done : WF_BLOCK_MAX;
        half = piece - 1u < 0x10000u ? 4u : piece - 1u < 0x100000u ? 5u : 6u;
        header = (uint64_t) (half - 4u) << 1 | (piece - 1u) << 3 | (uint64_t) 1 << (3u + 4u * half);
        bits = 4u + 4u * half;
        if (first) {
            header <<= 1;
            bits++;
            first = 0;
        }
        dsc64_part(&part, data, done, piece);
        ok = wf_put(out, header, (bits + 7u) / 8u, 0) && buf_append64(out, &part);
        done += piece;
    }
    return ok;
}

/*
* Function: wf_stream
*
* Description: Appends the Brotli stream of a WOFF2 file to out: the m tables
*              of the font at the place at in the file's order (wf_pick), each
*              stored (wf_stored) - the head table with bit 11 of its flags
*              set, which is bit 3 of its byte 16 -, and the stream's end: a
*              last, empty meta-block (two bits 1; with the window's bit before
*              them where no table had a byte). 1, or 0 if out did not take it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       n          unsigned int        -               IN
*       m          unsigned int        -               IN
*       out        buf *               -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wf_stream(const struct dsc64$descriptor *file, uint64_t at, unsigned int n, unsigned int m, buf *out)
{
    DSC64_IN(file);
    BLK_IN(out, buf);
    struct dsc64$descriptor tab, part;
    uint8_t flag_[1];
    $BYTES64(flag, flag_);
    uint64_t begun = out->d.dsc64$q_length;
    unsigned int k;
    int ok = 1;
    for (k = 0; ok && k < m; k++) {
        if (wf_pick(file, at, n, k, &tab) == T_HEAD && tab.dsc64$q_length > 16u) {
            wr_u8(&flag, 0, rd_u8(&tab, 16) | 0x08u);
            dsc64_part(&part, &tab, 0, 16);
            ok = wf_stored(out, &part, out->d.dsc64$q_length == begun) && wf_stored(out, &flag, 0);
            dsc64_part(&part, &tab, 17, tab.dsc64$q_length - 17u);
            ok = ok && wf_stored(out, &part, 0);
        } else {
            ok = wf_stored(out, &tab, out->d.dsc64$q_length == begun);
        }
    }
    return ok && wf_put(out, out->d.dsc64$q_length == begun ? 0x06u : 0x03u, 1, 0);
}

/*
* Function: webfont_woff2
*
* Description: webfont_woff2() - webfont.h; the file's layout is described
*              above. A font whose tables are together longer than its file -
*              tables that lie over one another - is not written: a font file
*              has each of its bytes in one table, and the copy is never larger
*              than what it was made from. The header's two lengths are written
*              last, when they are known.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       index      unsigned int        -               IN
*       out        buf *               -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
int webfont_woff2(const struct dsc64$descriptor *file, unsigned int index, buf *out)
{
    DSC64_IN(file);
    BLK_IN(out, buf);
    struct dsc64$descriptor tab;
    uint64_t at = wf_font_at(file, index), start = out->d.dsc64$q_length, stream, bytes = 0, rebuilt = 12;
    unsigned int n = wf_tables(file, at), m = 0, k, known;
    uint32_t tag;
    int ok;
    /* how many tables the file gets, and how large the font is that a
     * reader rebuilds from it */
    while (n && wf_pick(file, at, n, m, &tab)) {
        bytes += tab.dsc64$q_length;
        rebuilt += 16u + ((tab.dsc64$q_length + 3u) & ~(uint64_t) 3u);
        m++;
    }
    ok = m && bytes <= file->dsc64$q_length && rebuilt <= 0xFFFFFFFFu;
    /* the header; the file's and the stream's lengths follow below */
    ok = ok && wf_put(out, TAG('w', 'O', 'F', '2'), 4, 1) && wf_put(out, rd_be32(file, at), 4, 1) &&
         wf_put(out, 0, 4, 1) && wf_put(out, m, 2, 1) && wf_put(out, 0, 2, 1) && wf_put(out, rebuilt, 4, 1) &&
         wf_put(out, 0, 8, 1) && wf_put(out, 0, 8, 1) && wf_put(out, 0, 8, 1) && wf_put(out, 0, 4, 1);
    for (k = 0; ok && k < m; k++) {
        tag = wf_pick(file, at, n, k, &tab);
        known = wf_known(tag);
        ok = wf_put(out, known | (tag == T_GLYF || tag == T_LOCA ? 0xC0u : 0u), 1, 1) &&
             (known != 63u || wf_put(out, tag, 4, 1)) && wf_put128(out, (uint32_t) tab.dsc64$q_length);
    }
    stream = out->d.dsc64$q_length;
    ok = ok && wf_stream(file, at, n, m, out);
    if (ok) {
        wr_be32(&out->d, start + 20u, (uint32_t) (out->d.dsc64$q_length - stream));
        /* a WOFF2 file ends on a multiple of four bytes */
        while (ok && ((out->d.dsc64$q_length - start) & 3u) != 0u) ok = wf_put(out, 0, 1, 1);
    }
    if (ok) wr_be32(&out->d, start + 8u, (uint32_t) (out->d.dsc64$q_length - start));
    return ok && !out->failed;
}
