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
 * oneauthor.h - who wrote a paragraph of OneNote, as OneNote shows it
 *
 * OneNote shows beside each paragraph who changed it last: the person's
 * initials after a bar of a colour of that person's ("MB" for Martin
 * Brülisauer), and "Unknown" where the paragraph names nobody (onepkg.c,
 * "Who wrote a paragraph"). The view shows the same (onehtml.c, para_open),
 * and the editing page marks the paragraphs a change has written the same
 * way without reading the page again (app.c, onechange_answer, gives it the
 * initials and the colour). Both are made here, in one place, so that a
 * paragraph looks the same whichever of the two marked it: the view is the
 * worker's and the answer the service's, and the two programs share no
 * other code of OneNote's.
 *
 * The name is UTF-8 and comes from a file or from a WOPI host: these
 * functions read it through its descriptor and write the initials through
 * the caller's, and what they make is text that still has to be escaped
 * where it goes (HTML, JSON).
 */
#ifndef WOPI_ONEAUTHOR_H
#define WOPI_ONEAUTHOR_H

#include "dsc.h"
#include "dscacc.h"

/* how many colours the bars have (the view's style sheet has one rule for
 * each: app.c, the section page's style) */
#define ONE_AUTHOR_COLOURS 8u

/* bytes of initials, at most: two characters of UTF-8, four bytes each */
#define ONE_INITIALS_MAX 8u

/*
* Function: one_author_colour
*
* Description: The colour of the bar of the author name, 0 to
*              ONE_AUTHOR_COLOURS - 1: the 32-bit FNV-1a hash of the name's
*              bytes, modulo the colours - the same name has the same colour on
*              every page, in every section and after every restart, as each
*              person has a colour of their own in OneNote.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the authors in the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int one_author_colour(const struct dsc64$descriptor *name)
{
    DSC64_IN(name);
    uint32_t h = 2166136261u;
    uint64_t i;
    for (i = 0; i < name->dsc64$q_length; i++) h = (h ^ rd_u8(name, i)) * 16777619u;
    return h % ONE_AUTHOR_COLOURS;
}

/*
* Function: one_author_char
*
* Description: The character of the name that begins at byte at, copied into
*              out from byte to on: its first byte, a lower-case ASCII letter
*              as the capital, and the UTF-8 continuation bytes after it (10xx
*              xxxx), three at the most. Returns the bytes written. A place
*              outside out is a program error (wr_u8): the caller gives room
*              for four.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       out        dsc64$descriptor *  const           IN
*       to         size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the authors in the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t one_author_char(const struct dsc64$descriptor *name, uint64_t at,
                                     const struct dsc64$descriptor *out, size_t to)
{
    DSC64_IN(name);
    DSC64_IN(out);
    unsigned int c = rd_u8(name, at);
    size_t n = 1;
    wr_u8(out, to, c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
    while (n < 4u && at + n < name->dsc64$q_length && (rd_u8(name, at + n) & 0xC0u) == 0x80u) {
        wr_u8(out, to + n, rd_u8(name, at + n));
        n++;
    }
    return n;
}

/*
* Function: one_author_initials
*
* Description: The initials of the author name into out (ONE_INITIALS_MAX bytes
*              at least; less is a program error): the first character of its
*              first word and of its last - "MB" for "Martin Brülisauer", "BM"
*              for "Brülisauer, Martin", "A" for "Administrator" -, the words
*              parted by blanks and commas, an ASCII letter as a capital.
*              Returns the bytes written: 0 for a name without a word, which
*              OneNote shows as "Unknown".
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the authors in the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t one_author_initials(const struct dsc64$descriptor *name, const struct dsc64$descriptor *out)
{
    DSC64_IN(name);
    DSC64_IN(out);
    uint64_t i, first = 0, last = 0;
    unsigned int c;
    int words = 0, apart = 1;
    size_t n = 0;
    PROGRAM_ERROR_IF(out->dsc64$q_length < ONE_INITIALS_MAX, "one_author_initials: no room for two characters");
    /* where each word begins: a byte that is not a blank or a comma after
     * one that is (a continuation byte of UTF-8 is never either) */
    for (i = 0; i < name->dsc64$q_length; i++) {
        c = rd_u8(name, i);
        if (c == ' ' || c == '\t' || c == ',') {
            apart = 1;
        } else if (apart) {
            apart = 0;
            if (!words) first = i;
            last = i;
            words++;
        }
    }
    if (words) n = one_author_char(name, first, out, 0);
    if (words > 1) n += one_author_char(name, last, out, n);
    return n;
}

#endif
