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
 * movc.c - LIB$MOVC3, LIB$MOVC5 and LIB$MOVC5_64, and the copy/fill/compare
 * helpers the rest of VMSRT uses instead of memcpy, memmove, memset and
 * memcmp.
 *
 * LIB$MOVC3    length, source, destination
 * LIB$MOVC5    source-length, source, fill, destination-length, destination
 * LIB$MOVC5_64 source, fill, destination - both 64-bit descriptors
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
 * LIB$MOVC5_64 is MOVC5 for data longer than a word can count. Its source
 * and destination are 64-bit descriptors (DSC64$, class S, Z or SD), not
 * an address with a quadword length beside it: the length travels with the
 * address, as for every string in VMSRT, and a caller cannot hand over a
 * length that belongs to another buffer. OpenVMS has no routine of that
 * name - it is a VMSRT extension, named after the routine it extends in
 * the pattern of LIB$GET_VM_64, the one exception to the rule that
 * extensions are called VRT$. MOVC5 has not been a machine instruction
 * since the VAX; Alpha, Itanium and x86 run it as a routine, and so does
 * this one, so taking the lengths from 64-bit descriptors costs nothing
 * but the type. Why it exists: up to now a copy longer than 65535 bytes
 * was cut into pieces of LIB$MOVC5, and with overlapping ranges the ORDER
 * of the pieces decides whether the result is right (front to back when
 * the destination lies before the source, back to front when it lies
 * inside it). That rule had to be got right by every caller that cut -
 * VMSRT's own helpers and the WOPI server's mem_move, two copies of the
 * same loop. LIB$MOVC5_64 keeps it in one place, the byte loop below, for
 * every length.
 *
 * Why VMSRT copies through these routines: VMSRT itself, and programs
 * built on it such as the WOPI server, copy strings with LIB$MOVC5 and
 * data with LIB$MOVC5_64, so the same code - with the same overlap rule -
 * is used everywhere, and the C library's memory functions are not needed
 * at all.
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

/*
* Function: sdesc64_ok
*
* Description: Is d a 64-bit descriptor LIB$MOVC5_64 may read: both marks (MBO
*              1, MBMO -1) and a class whose memory the caller manages (S, Z,
*              SD)? The marks are checked rather than trusted: memory that was
*              never made a 64-bit descriptor is not read as one, and a 32-bit
*              descriptor passed by mistake is refused - on this port its
*              offset 4 is padding, so it rarely carries the marks (see
*              $IS_DESC64 in descrip.h). Class D is refused as in
*              STR$ANALYZE_SDESC_64: STR$ makes no 64-bit dynamic strings, so
*              there is no zone such a string could be checked against.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-07  Bruli       Claude       New (the descriptors of LIB$MOVC5_64)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sdesc64_ok(const struct dsc64$descriptor *d)
{
    if (d->dsc64$w_mbo != 1 || d->dsc64$l_mbmo != -1) return 0;
    return d->dsc64$b_class == DSC$K_CLASS_S || d->dsc64$b_class == DSC$K_CLASS_Z ||
           d->dsc64$b_class == DSC$K_CLASS_SD;
}

/*
* Function: lib$movc5_64
*
* Description: LIB$MOVC5_64 source, fill, destination: LIB$MOVC5 for data of
*              any length, source and destination given as 64-bit descriptors
*              (their lengths are quadwords). Copies min(source length,
*              destination length) bytes of the source to the destination, as
*              if the whole source were read before the first byte is written
*              (overlap in either direction), and fills the rest of the
*              destination with the byte fill (0 zeroes it). A source of length
*              0 is a pure fill. Missing arguments return LIB$_WRONUMARG; a
*              descriptor without the 64-bit marks, or of a class other than S,
*              Z or SD, returns LIB$_INVSTRDES; a null address with a length,
*              or a range that runs past the end of the address space, returns
*              SS$_ACCVIO (OpenVMS would take that access violation); a
*              destination longer than the address space can hold (a 32-bit
*              build) returns LIB$_INVARG. Nothing is written when a status
*              other than SS$_NORMAL is returned.
*
* Parameters:
*
*       Parameter    Datatype            const/volatile  Input/Output/Both
*       source       dsc64$descriptor *  const           IN
*       fill         char *              const           IN
*       destination  dsc64$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-07  Bruli       Claude       New (MOVC5 for data longer than a word)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$movc5_64(const struct dsc64$descriptor *source, const char *fill,
                          const struct dsc64$descriptor *destination)
{
    const unsigned char *s;
    unsigned char *d;
    uint64_t sl, dl, n;
    uintptr_t du, su;
    if (!source || !fill || !destination) return LIB$_WRONUMARG;
    if (!sdesc64_ok(source) || !sdesc64_ok(destination)) return LIB$_INVSTRDES;
    /* the destination descriptor is const: its bytes are written, not the
     * descriptor itself, as with MOVC5's destination address */
    sl = source->dsc64$q_length;
    s = (const unsigned char *) source->dsc64$pq_pointer;
    dl = destination->dsc64$q_length;
    d = (unsigned char *) destination->dsc64$pq_pointer;
    if (dl == 0) return SS$_NORMAL;
    if (!d || (sl && !s)) return SS$_ACCVIO;
    n = sl < dl ? sl : dl;
#if SIZE_MAX < UINT64_MAX
    /* a 32-bit build: no block can be this long. Only the destination
     * length is checked - the source is read for n <= destination length
     * bytes, so a longer source is merely cut, as MOVC5 cuts it */
    if (dl > (uint64_t) SIZE_MAX) return LIB$_INVARG;
#endif
    /* Neither range may run past the end of the address space. With a
     * length from a damaged descriptor the copy would otherwise wrap around
     * to address 0 and write over whatever lies there; checked before
     * anything is written, so a refusal leaves memory as it was. (dl - 1
     * and n - 1: a range of length k at address a ends at a + k - 1, which
     * must not exceed UINTPTR_MAX.) */
    du = (uintptr_t) d;
    su = (uintptr_t) s;
    if (dl - 1 > (uint64_t) (UINTPTR_MAX - du)) return SS$_ACCVIO;
    if (n && n - 1 > (uint64_t) (UINTPTR_MAX - su)) return SS$_ACCVIO;
    /* copy first, then fill - for the reason given in lib$movc5: the fill
     * lies behind the copied part and is written only after every source
     * byte that is copied has been read */
    move_bytes(d, s, (size_t) n);
    if (dl > n) fill_bytes(d + (size_t) n, (unsigned char) *fill, (size_t) (dl - n));
    return SS$_NORMAL;
}

/* ---- internal helpers for lengths of any size ---------------------- */
/*
 * Zone blocks and arrays can be larger than 65535 bytes. The helpers below
 * used to split such work into word-sized LIB$MOVC5 calls and order the
 * pieces themselves; now each describes its memory with 64-bit descriptors
 * and makes one LIB$MOVC5_64 call, which keeps the overlap rule in
 * move_bytes() alone. The status is not looked at: the callers move within
 * blocks they own, and the only refusals - a null address, a range past
 * the end of the address space - write nothing, which is what these
 * helpers did with them before as well.
 */

/*
* Function: view64
*
* Description: Makes v a class S 64-bit descriptor of the n bytes at p, field
*              by field: an initialiser of the whole structure may be compiled
*              into a call of memset or memcpy without optimisation, a C
*              library function this file must not refer to.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       p          void *              const           IN
*       n          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-07  Bruli       Claude       New (the descriptors of vrt$$move and vrt$$fill)
*
* Copyright: (C) Bruli, 2026
*
*/
static void view64(struct dsc64$descriptor *v, const void *p, uint64_t n)
{
    v->dsc64$w_mbo = 1;
    v->dsc64$b_dtype = DSC$K_DTYPE_T;
    v->dsc64$b_class = DSC$K_CLASS_S;
    v->dsc64$l_mbmo = -1;
    v->dsc64$q_length = n;
    /* descriptors carry a non-const pointer; a source is never written */
    v->dsc64$pq_pointer = (char *) p;
}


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
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$move(void *dst, const void *src, size_t n)
{
    static const char nofill = 0;
    struct dsc64$descriptor s, d;
    if (n == 0 || (uintptr_t) dst == (uintptr_t) src) return;
    /* source and destination of the same length: a plain copy, nothing
     * filled */
    view64(&s, src, (uint64_t) n);
    view64(&d, dst, (uint64_t) n);
    (void) lib$movc5_64(&s, &nofill, &d);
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
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fill(void *dst, unsigned char c, size_t n)
{
    struct dsc64$descriptor none, d;
    const char f = (char) c;
    if (n == 0) return;
    /* a source of length 0: MOVC5's pure fill, as VAX code cleared memory */
    view64(&none, NULL, 0);
    view64(&d, dst, (uint64_t) n);
    (void) lib$movc5_64(&none, &f, &d);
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
VRT$UPPER(lib$movc5_64, LIB$MOVC5_64);
