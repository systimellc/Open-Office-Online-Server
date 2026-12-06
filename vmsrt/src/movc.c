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
 * movc.c - LIB$MOVC3 and LIB$MOVC5, and the copy/fill/compare helpers the
 * rest of VMSRT uses instead of memcpy, memmove, memset and memcmp.
 *
 * LIB$MOVC3 length, source, destination
 * LIB$MOVC5 source-length, source, fill, destination-length, destination
 *
 * They are the RTL forms of the VAX MOVC3/MOVC5 instructions:
 *   - all arguments are passed by reference, lengths are unsigned words
 *     (0..65535), as in the OpenVMS RTL Library (LIB$) manual;
 *   - MOVC5 copies min(source-length, destination-length) bytes and fills
 *     the rest of the destination with the fill byte; a source length of 0
 *     makes it a pure fill, which is how VAX code cleared memory;
 *   - overlap: the result is as if the whole source had been read before
 *     the first destination byte is written. The VAX architecture
 *     guarantees this for MOVC3/MOVC5, so they are memmove, not memcpy.
 *
 * Why VMSRT copies through these routines: VMSRT itself, and programs
 * built on it such as the WOPI server, copy strings with LIB$MOVC5, so the
 * same routine - with the same overlap rule - is used everywhere, and the
 * C library's memory functions are not needed at all.
 * The loops below are plain C; this file is compiled with -fno-builtin
 * (and, for GCC, -fno-tree-loop-distribute-patterns) so that the compiler
 * does not turn them back into calls to memmove or memset (both GCC and
 * clang do so for the fill loop without it). "make check-syms" and the
 * CTest check-syms test verify that no object of the library refers to
 * those functions.
 */
#include "vrt_int.h"

/*
* Function: move_bytes
*
* Description: The copy itself. Direction is chosen by address: when the
*              destination starts inside the source, a forward copy would
*              overwrite source bytes before reading them, so the copy runs
*              backwards from the end. In every other case (destination before
*              the source, or no overlap at all) a forward copy reads each
*              source byte before it can be overwritten. Comparing addresses
*              with uintptr_t avoids the undefined behaviour of relational
*              operators on pointers into different objects.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       d          unsigned char *  -               IN/OUT
*       s          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void move_bytes(unsigned char *d, const unsigned char *s, size_t n)
{
    uintptr_t du = (uintptr_t) d, su = (uintptr_t) s;
    size_t i;
    if (n == 0 || du == su) return;
    if (du > su && du - su < n) {
        for (i = n; i > 0; i--) d[i - 1] = s[i - 1];
    } else {
        for (i = 0; i < n; i++) d[i] = s[i];
    }
}

/*
* Function: fill_bytes
*
* Description: Stores the byte c into the n bytes at d, one at a time.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       d          unsigned char *  -               OUT
*       c          unsigned char    -               IN
*       n          size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void fill_bytes(unsigned char *d, unsigned char c, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) d[i] = c;
}

/*
* Function: lib$movc3
*
* Description: MOVC3/MOVC5 (byte copy and copy-with-fill). Lengths are unsigned
*              words, all arguments by reference; overlapping source and
*              destination give the result of reading the whole source first,
*              as the VAX instructions do.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       length       unsigned short *  const           IN
*       source       void *            const           IN
*       destination  void *            -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc3(const unsigned short *length, const void *source,
                       void *destination)
{
    if (!length) return LIB$_WRONUMARG;
    if (*length == 0) return SS$_NORMAL;
    /* OpenVMS would take an access violation here; returning the status
     * that it signals keeps the caller in control */
    if (!source || !destination) return SS$_ACCVIO;
    move_bytes((unsigned char *) destination, (const unsigned char *) source, *length);
    return SS$_NORMAL;
}

/*
* Function: lib$movc5
*
* Description: LIB$MOVC5: copies min(srclen, dstlen) bytes of src to dst and
*              fills the rest of dst with the byte fill; lengths are unsigned
*              words, all arguments by reference, overlapping source and
*              destination copied correctly.
*
* Parameters:
*
*       Parameter           Datatype          const/volatile  Input/Output/Both
*       source_length       unsigned short *  const           IN
*       source              void *            const           IN
*       fill                char *            const           IN
*       destination_length  unsigned short *  const           IN
*       destination         void *            -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc5(const unsigned short *source_length, const void *source,
                       const char *fill, const unsigned short *destination_length,
                       void *destination)
{
    size_t sl, dl, n;
    if (!source_length || !fill || !destination_length) return LIB$_WRONUMARG;
    sl = *source_length;
    dl = *destination_length;
    if (dl == 0) return SS$_NORMAL;
    if (!destination || (sl && !source)) return SS$_ACCVIO;
    n = sl < dl ? sl : dl;
    /* copy first, then fill: when source and destination overlap, the fill
     * region lies behind the copied part and is written only after every
     * source byte that is copied has been read */
    move_bytes((unsigned char *) destination, (const unsigned char *) source, n);
    if (dl > n) fill_bytes((unsigned char *) destination + n, (unsigned char) *fill, dl - n);
    return SS$_NORMAL;
}

/* ---- internal helpers for lengths beyond a word -------------------- */
/*
 * Zone blocks and arrays can be larger than 65535 bytes, so the internal
 * helpers split the work into word-sized LIB$MOVC5 calls. With
 * overlapping ranges the order of the pieces matters as much as the order
 * of the bytes: pieces go front to back when the destination lies before
 * the source, back to front when it lies inside the source, by the same
 * argument as in move_bytes().
 */
#define CHUNK 65535u

/*
* Function: vrt$$move
*
* Description: Copies n bytes from s to d, correctly also when the two overlap
*              - what VMSRT uses instead of memmove and memcpy.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       dst        void *    -               IN/OUT
*       src        void *    const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$move(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *) dst;
    const unsigned char *s = (const unsigned char *) src;
    uintptr_t du = (uintptr_t) d, su = (uintptr_t) s;
    static const char nofill = 0;
    if (n == 0 || du == su) return;
    if (du > su && du - su < n) {
        size_t left = n;
        while (left) {
            unsigned short c = (unsigned short) (left > CHUNK ? CHUNK : left);
            left -= c;
            lib$movc5(&c, s + left, &nofill, &c, d + left);
        }
    } else {
        size_t done = 0;
        while (done < n) {
            unsigned short c = (unsigned short) (n - done > CHUNK ? CHUNK : n - done);
            lib$movc5(&c, s + done, &nofill, &c, d + done);
            done += c;
        }
    }
}

/*
* Function: vrt$$fill
*
* Description: Stores the byte c into the n bytes at d - what VMSRT uses
*              instead of memset.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       dst        void *         -               IN/OUT
*       c          unsigned char  -               IN
*       n          size_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fill(void *dst, unsigned char c, size_t n)
{
    static const unsigned short zero = 0;
    unsigned char *d = (unsigned char *) dst;
    char f = (char) c;
    while (n) {
        unsigned short k = (unsigned short) (n > CHUNK ? CHUNK : n);
        lib$movc5(&zero, NULL, &f, &k, d);
        d += k;
        n -= k;
    }
}

/*
* Function: vrt$$bcmp
*
* Description: memcmp semantics: <0, 0, >0 by the first differing byte,
*              unsigned
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          void *    const           IN
*       b          void *    const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$bcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *) a, *q = (const unsigned char *) b;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != q[i]) return p[i] < q[i] ? -1 : 1;
    return 0;
}

/*
* Function: vrt$$bfind
*
* Description: memchr semantics: first byte equal to (unsigned char) c, or NULL
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          void *    const           IN
*       c          int       -               IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
const void *vrt$$bfind(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *) s;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] == (unsigned char) c) return p + i;
    return NULL;
}

/*
* Function: vrt$$strlen
*
* Description: The length of the NUL-terminated string s - what VMSRT uses
*              instead of strlen, for the few C strings it is given
*              (environment variables, names).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
size_t vrt$$strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/*
* Function: vrt$$streq
*
* Description: 1 if the NUL-terminated strings a and b are equal, else 0 - what
*              VMSRT uses instead of strcmp(a, b) == 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          char *    const           IN
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/*
* Function: vrt$$contains
*
* Description: does s contain w anywhere (substring test, as strstr() was used
*              for the VRT_VM_CHECK=full,abort style option lists)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          char *    const           IN
*       w          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$contains(const char *s, const char *w)
{
    size_t n = vrt$$strlen(w), m = vrt$$strlen(s), i;
    if (n == 0) return 1;
    for (i = 0; i + n <= m; i++)
        if (vrt$$bcmp(s + i, w, n) == 0) return 1;
    return 0;
}

VRT$UPPER(lib$movc3, LIB$MOVC3);
VRT$UPPER(lib$movc5, LIB$MOVC5);
