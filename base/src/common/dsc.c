/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * dsc.c - what STR$ has no routine for, and LIB$MOVC5 byte copies
 * (see dsc.h)
 */
/* dladdr (the stack dump at the end of this file) is a GNU extension of the
 * C library: it must be asked for before the first system header */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "dsc.h"
#include "vrt$routines.h"

/* const: the byte is never written - STR$ only reads a source */
const $DESCRIPTOR(dsc_nul, "\0");

/*
* Function: dsc_init
*
* Description: A descriptor is zeroed as a whole before its fields are set -
*              here and in dsc_view, the two places this program builds one at
*              run time. Between the class byte and the pointer the compiler
*              leaves four bytes of padding (descrip.h), and padding keeps
*              whatever the memory held: without the fill a descriptor made in
*              a stack slot or a zone block would carry leftovers there.
*              vmsrt's STR$ routines do not look at them (str.c, src_of - they
*              did once, and a one-character view with -1 in its padding was
*              read as a 64-bit descriptor); zeroed, a descriptor of ours is
*              the same bytes every time, also for code that does look
*              ($IS_DESC64).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_init(struct dsc$descriptor *d)
{
    mem_fill(d, 0, sizeof *d);
    d->dsc$w_length = 0;
    d->dsc$b_dtype = DSC$K_DTYPE_T;
    d->dsc$b_class = DSC$K_CLASS_D;
    d->dsc$a_pointer = NULL;
}

/*
* Function: dsc_view
*
* Description: class S view of n bytes at p - the run-time form of
*              $DESCRIPTOR_S. SS$_NORMAL, or STR$_STRTOOLON when n does not fit
*              the length word or there is a length without a pointer (the view
*              is then empty).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  -               OUT
*       p          void *            const           IN
*       n          size_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_view(struct dsc$descriptor *v, const void *p, size_t n)
{
    mem_fill(v, 0, sizeof *v);          /* padding included: see dsc_init */
    v->dsc$b_dtype = DSC$K_DTYPE_T;
    v->dsc$b_class = DSC$K_CLASS_S;
    if (n > DSC_MAX || (n && !p)) {
        v->dsc$w_length = 0;
        v->dsc$a_pointer = NULL;
        return STR$_STRTOOLON;
    }
    v->dsc$w_length = (unsigned short) n;
    /* descriptors carry a non-const pointer; views are never written to */
    v->dsc$a_pointer = (char *) p;
    return SS$_NORMAL;
}

/*
* Function: dsc_part
*
* Description: class S view of len bytes of s from byte offset off (0-based,
*              like a C index); both are clamped to s
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  -               OUT
*       s          dsc$descriptor *  const           IN
*       off        size_t            -               IN
*       len        size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_part(struct dsc$descriptor *v, const struct dsc$descriptor *s, size_t off, size_t len)
{
    DSC_IN(s);
    size_t n = s->dsc$w_length;
    if (off > n) off = n;
    if (len > n - off) len = n - off;
    dsc_view(v, s->dsc$a_pointer ? s->dsc$a_pointer + off : NULL, len);
}

/*
* Function: dsc_rposition
*
* Description: STR$ searches from the front only; the last dot or slash of a
*              name is found from the end. 1-based like STR$POSITION, so 0 can
*              mean "none".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       c          char              -               IN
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
int dsc_rposition(const struct dsc$descriptor *s, char c)
{
    DSC_IN(s);
    size_t i = s->dsc$w_length;
    while (i > 0) {
        i--;
        if (s->dsc$a_pointer[i] == c) return (int) i + 1;
    }
    return 0;
}

/*
* Function: dsc_append_u64
*
* Description: Appends v to d in decimal. The STR$ status of the append.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*       v          uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of d strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_append_u64(struct dsc$descriptor *d, uint64_t v)
{
    DSC_IN(d);
    char t[20];                 /* 2^64-1 has 20 digits */
    size_t i = sizeof t;
    struct dsc$descriptor digits;
    do {
        t[--i] = (char) ('0' + (int) (v % 10u));
        v /= 10u;
    } while (v && i > 0);
    dsc_view(&digits, t + i, sizeof t - i);
    return str$append(d, &digits);
}

/*
* Function: dsc_append_hex
*
* Description: Appends the bytes of the string bytes to d as lower-case hex
*              digits, two per byte. The STR$ status of the append.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*       bytes      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d or bytes
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_append_hex(struct dsc$descriptor *d, const struct dsc$descriptor *bytes)
{
    DSC_IN(d);
    DSC_IN(bytes);
    const unsigned char *p = (const unsigned char *) bytes->dsc$a_pointer;
    size_t n = bytes->dsc$w_length;
    /* the digits as a descriptor; indexed through its pointer, a table */
    static const $DESCRIPTOR(hx, "0123456789abcdef");
    char t[64];
    struct dsc$descriptor chunk;
    size_t i = 0, k;
    unsigned int st = SS$_NORMAL;
    /* 32 bytes per STR$APPEND: one call per byte would reallocate the
     * destination for every two characters */
    while (i < n && $VMS_STATUS_SUCCESS(st)) {
        for (k = 0; k < sizeof t && i < n; i++) {
            t[k++] = hx.dsc$a_pointer[p[i] >> 4];
            t[k++] = hx.dsc$a_pointer[p[i] & 15];
        }
        dsc_view(&chunk, t, k);
        st = str$append(d, &chunk);
    }
    return st;
}

/*
* Function: dsc_to_u64
*
* Description: decimal digits only, no sign, no overflow: 1 and *v; otherwise 0
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       v          uint64_t *        -               OUT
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
int dsc_to_u64(const struct dsc$descriptor *s, uint64_t *v)
{
    DSC_IN(s);
    uint64_t r = 0;
    size_t i, n = s->dsc$w_length;
    if (n == 0 || n > 20) return 0;
    for (i = 0; i < n; i++) {
        unsigned d = (unsigned) (unsigned char) s->dsc$a_pointer[i] - '0';
        if (d > 9) return 0;
        if (r > (UINT64_MAX - d) / 10u) return 0;       /* would overflow */
        r = r * 10u + d;
    }
    *v = r;
    return 1;
}

/*
* Function: dsc_wipe
*
* Description: Overwrite the bytes of s with zeros - for a secret (an access
*              token, a URL that carries one) before its memory goes back to
*              STR$, which does not clear what it frees. The string keeps its
*              length; a null or empty string is left alone.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  -               IN/OUT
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
void dsc_wipe(struct dsc$descriptor *s)
{
    DSC_IN(s);
    if (s->dsc$a_pointer && s->dsc$w_length) mem_fill(s->dsc$a_pointer, 0, s->dsc$w_length);
}

/*
* Function: dsc_eq_ct
*
* Description: 1 if a and b have the same length and the same bytes, taking the
*              same time whatever the bytes are (see mem_eq_ct) - for secrets
*              and ids. The lengths are not secret: differing ones return 0 at
*              once.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a or b are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc_eq_ct(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    DSC_IN(a);
    DSC_IN(b);
    if (a->dsc$w_length != b->dsc$w_length) return 0;
    return mem_eq_ct(a->dsc$a_pointer, b->dsc$a_pointer, a->dsc$w_length);
}

/*
* Function: dsc_put
*
* Description: Store the bytes of src into dst from byte offset off (0-based),
*              inside dst's CURRENT length: nothing grows, nothing is
*              allocated. Returns 1, or 0
*              - with dst untouched - if src would not fit there. For filling a string
*              that was sized beforehand (STR$GET1_DX) piece by piece, where
*              appending would copy the whole string for every piece. dst must
*              be memory that may be written - a class D string or a view of a
*              buffer, never a constant.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       off        size_t            -               IN
*       src        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dst or src
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc_put(struct dsc$descriptor *dst, size_t off, const struct dsc$descriptor *src)
{
    DSC_IN(dst);
    DSC_IN(src);
    size_t n = src->dsc$w_length;
    /* written so that off + n cannot wrap: off is checked first, then n
     * against what is left after it */
    if (off > dst->dsc$w_length || n > (size_t) dst->dsc$w_length - off) return 0;
    if (n) mem_move(dst->dsc$a_pointer + off, src->dsc$a_pointer, n);
    return 1;
}

/* what a string that does not end in a NUL is replaced by */
static const char z_empty[1] = { 0 };

/*
* Function: dsc_z
*
* Description: The C string of a descriptor, for a callee that takes no length
*              - the C library's few system calls, the loader, LibreOfficeKit.
*              Two forms, because a string can end in a NUL in two ways, and
*              each form CHECKS that it does instead of trusting the caller's
*              reading of the code:
*
*                dsc_z    for a string built to end in one: STR$CONCAT(&z, s, &dsc_nul,
*                         DSC_END), with_nul. The NUL is the last counted byte.
*                dsc_zk   for a $DESCRIPTOR constant: the C literal behind it ends in a
*                         NUL that the length does not count. ONLY for such constants -
*                         the check reads the byte after the string, which exists for a
*                         literal and for nothing else (on any other string the address
*                         sanitizer of the tests reports that read).
*
*              A string that fails the check is not passed on: the callee gets
*              an empty C string and fails in its own way (no such file, no
*              such command) rather than reading on through memory until it
*              meets a zero.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       z          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if z is not a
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
const char *dsc_z(const struct dsc$descriptor *z)
{
    DSC_IN(z);
    size_t n = z->dsc$w_length;
    if (!n || !z->dsc$a_pointer || z->dsc$a_pointer[n - 1] != 0) return z_empty;
    return z->dsc$a_pointer;
}

/*
* Function: dsc_z16
*
* Description: The same check for UTF-16 text as Windows APIs take it
*              (winutil.h: the length of a wide descriptor counts its
*              terminating NUL, constants included, so one form covers both):
*              the pointer if the last two counted bytes are zero, else a
*              pointer to an empty UTF-16 string. void *, because wchar_t is
*              not 16 bits everywhere this file is compiled; the Windows files
*              cast it (W(), winutil.h).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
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
const void *dsc_z16(const struct dsc$descriptor *w)
{
    DSC_IN(w);
    /* two zero bytes, aligned for a 16-bit unit */
    static const unsigned short w_empty[1] = { 0 };
    size_t n = w->dsc$w_length;
    /* the two bytes are looked at one by one: no assumption about how the
     * string's memory is aligned */
    if (n < 2 || (n & 1u) || !w->dsc$a_pointer || w->dsc$a_pointer[n - 2] != 0 || w->dsc$a_pointer[n - 1] != 0)
        return w_empty;
    return w->dsc$a_pointer;
}

/*
* Function: dsc_zk
*
* Description: The pointer of the string constant k (made with $DESCRIPTOR) for
*              a C API that wants a NUL-terminated string, after checking that
*              a NUL follows its last byte (a C literal has one). A descriptor
*              that fails the check gives an empty C string, so that the callee
*              fails in its own way instead of reading on through memory.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if k is not a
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
const char *dsc_zk(const struct dsc$descriptor *k)
{
    DSC_IN(k);
    if (!k->dsc$a_pointer || k->dsc$a_pointer[k->dsc$w_length] != 0) return z_empty;
    return k->dsc$a_pointer;
}

/*
* Function: dsc_copy_out
*
* Description: Copy the bytes of s into the block dst of cap bytes; returns how
*              many were copied, which is less than the length of s when the
*              block is smaller. For the few fixed-size fields that are not
*              descriptors (a session's id).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        void *            -               OUT
*       cap        size_t            -               IN
*       s          dsc$descriptor *  const           IN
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
size_t dsc_copy_out(void *dst, size_t cap, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    size_t n = s->dsc$w_length < cap ? s->dsc$w_length : cap;
    if (n) mem_move(dst, s->dsc$a_pointer, n);
    return n;
}

/* ======================================================================== */
/* data past 65535 bytes: 64-bit descriptors (dsc.h)                         */

/*
* Function: set64
*
* Description: The OpenVMS Calling Standard marks the 64-bit form by an MBO
*              word of 1 at offset 0 (where a 32-bit descriptor has its length)
*              and an MBMO longword of -1 at offset 4 (where it has its
*              pointer), so a routine tells the two apart by those two fields;
*              the real length and pointer are the quadwords that follow. Every
*              routine that makes a 64-bit descriptor goes through this one, so
*              the two marks cannot be forgotten in one place.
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void set64(struct dsc64$descriptor *v, const void *p, uint64_t n)
{
    v->dsc64$w_mbo = 1;
    v->dsc64$b_dtype = DSC$K_DTYPE_T;
    v->dsc64$b_class = DSC$K_CLASS_S;
    v->dsc64$l_mbmo = -1;
    v->dsc64$q_length = n;
    /* descriptors carry a non-const pointer; a view is never written to */
    v->dsc64$pq_pointer = (char *) p;
}

/*
* Function: dsc64_init
*
* Description: an empty 64-bit string, for variables and structure members
*              before they are given a view or memory
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc64_init(struct dsc64$descriptor *d)
{
    set64(d, NULL, 0);
}

/*
* Function: dsc64_view
*
* Description: A 64-bit length has no practical ceiling here, so the only
*              failure is a null pointer with a non-zero length.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       p          void *              const           IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc64_view(struct dsc64$descriptor *v, const void *p, size_t n)
{
    if (n && !p) {
        set64(v, NULL, 0);
        return STR$_STRTOOLON;
    }
    set64(v, n ? p : NULL, (uint64_t) n);
    return SS$_NORMAL;
}

/*
* Function: dsc64_of
*
* Description: The source is taken apart by STR$ANALYZE_SDESC, the routine that
*              knows the string classes (a class D string is checked on the
*              way) - not by reading dsc$w_length here. A string STR$ refuses
*              becomes an empty view.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       s          dsc$descriptor *    const           IN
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
void dsc64_of(struct dsc64$descriptor *v, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    unsigned short n = 0;
    char *p = NULL;
    if (!$VMS_STATUS_SUCCESS(str$analyze_sdesc(s, &n, &p))) n = 0;
    set64(v, n ? p : NULL, n);
}

/*
* Function: dsc64_part
*
* Description: off is clamped first and len against what is left after it, so
*              off + len is never computed and cannot wrap
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       len        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc64_part(struct dsc64$descriptor *v, const struct dsc64$descriptor *s, uint64_t off, uint64_t len)
{
    DSC64_IN(s);
    uint64_t n = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    if (off > n) off = n;
    if (len > n - off) len = n - off;
    set64(v, len ? s->dsc64$pq_pointer + off : NULL, len);
}

/*
* Function: dsc64_text
*
* Description: The same as a 32-bit view, for a piece that is a string value (a
*              name, a number, a key) and goes on to STR$ or the routines here.
*              off and len are clamped to s; SS$_NORMAL, or STR$_STRTOOLON with
*              an empty view when the piece is longer than a 32-bit descriptor
*              holds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor *    -               OUT
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       len        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc64_text(struct dsc$descriptor *v, const struct dsc64$descriptor *s, uint64_t off, uint64_t len)
{
    DSC64_IN(s);
    struct dsc64$descriptor part;
    dsc64_part(&part, s, off, len);
    /* dsc_view refuses what a word cannot count, and leaves v empty */
    return dsc_view(v, part.dsc64$pq_pointer, (size_t) part.dsc64$q_length);
}

/*
* Function: dsc64_from_z
*
* Description: View of NUL-terminated text an API handed over (LibreOfficeKit:
*              a callback's payload, an answer of getCommandValues), without
*              the NUL. The text is measured here, once - there is no other way
*              to learn its length - and from then on its length travels with
*              it. A null pointer gives an empty view.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       z          char *              const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc64_from_z(struct dsc64$descriptor *v, const char *z)
{
    set64(v, z, z ? z_len(z) : 0);
    if (!v->dsc64$q_length) v->dsc64$pq_pointer = NULL;
}

/*
* Function: dsc64_find
*
* Description: A search of our own: STR$POSITION reads 32-bit descriptors
*              (dsc.h, "STR$ and a 64-bit descriptor"), and its positions are
*              longwords. The needle is a string; its first byte is looked for,
*              and where it stands the rest is compared with mem_eq. Every
*              index is tested against the two lengths: i + m <= n is written
*              as i <= n - m after m <= n, so nothing wraps.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       from       uint64_t            -               IN
*       what       dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s or what
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t dsc64_find(const struct dsc64$descriptor *s, uint64_t from, const struct dsc$descriptor *what)
{
    DSC64_IN(s);
    DSC_IN(what);
    const char *hay = s->dsc64$pq_pointer, *w = what->dsc$a_pointer;
    uint64_t n = hay ? s->dsc64$q_length : 0, i;
    size_t m = w ? what->dsc$w_length : 0;
    if (from > n) return DSC64_NONE;
    if (m == 0) return from;                    /* as STR$POSITION finds an empty string */
    if (m > n) return DSC64_NONE;
    for (i = from; i <= n - m; i++)
        if (hay[i] == w[0] && mem_eq(hay + i, w, m)) return i;
    return DSC64_NONE;
}

/*
* Function: dsc64_eq
*
* Description: the same length and the same bytes - what STR$COMPARE_EQL == 0
*              says of two 32-bit strings
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc64$descriptor *  const           IN
*       b          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a or b are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc64_eq(const struct dsc64$descriptor *a, const struct dsc64$descriptor *b)
{
    DSC64_IN(a);
    DSC64_IN(b);
    uint64_t n = a->dsc64$pq_pointer ? a->dsc64$q_length : 0;
    uint64_t m = b->dsc64$pq_pointer ? b->dsc64$q_length : 0;
    if (n != m) return 0;
    return n == 0 || mem_eq(a->dsc64$pq_pointer, b->dsc64$pq_pointer, (size_t) n);
}

/*
* Function: dsc64_get
*
* Description: Copy n bytes of s from offset off into dst. 1, or 0 - with dst
*              untouched - if s does not have them. For reading a fixed-size
*              field (a header, a number) out of data from outside; the check
*              is here, so no caller reads past the end by miscounting.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        void *              -               OUT
*       n          size_t              -               IN
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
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
int dsc64_get(void *dst, size_t n, const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    uint64_t have = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    if (off > have || n > have - off) return 0;
    if (n) mem_move(dst, s->dsc64$pq_pointer + off, n);
    return 1;
}

/*
* Function: dsc64_put
*
* Description: Store the bytes of src into dst from offset off, inside dst's
*              length: nothing grows. 1, or 0 with dst untouched if src does
*              not fit there. dst must be memory that may be written:
*              dsc64_get1's, or a view of a block the caller owns - never a
*              constant.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc64$descriptor *  -               IN/OUT
*       off        uint64_t            -               IN
*       src        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dst or src
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of dst, src strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc64_put(struct dsc64$descriptor *dst, uint64_t off, const struct dsc64$descriptor *src)
{
    DSC64_IN(dst);
    DSC64_IN(src);
    uint64_t room = dst->dsc64$pq_pointer ? dst->dsc64$q_length : 0;
    uint64_t n = src->dsc64$pq_pointer ? src->dsc64$q_length : 0;
    if (off > room || n > room - off) return 0;
    if (n) mem_move(dst->dsc64$pq_pointer + off, src->dsc64$pq_pointer, (size_t) n);
    return 1;
}

/*
* Function: dsc64_fill
*
* Description: Fill s with the byte c - zeros before a secret's or a document's
*              memory goes back to its zone, which does not clear what it
*              frees.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  -               IN/OUT
*       c          unsigned char       -               IN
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
void dsc64_fill(struct dsc64$descriptor *s, unsigned char c)
{
    DSC64_IN(s);
    if (s->dsc64$pq_pointer && s->dsc64$q_length) mem_fill(s->dsc64$pq_pointer, c, (size_t) s->dsc64$q_length);
}

/*
* Function: dsc64_get1
*
* Description: LIB$GET_VM_64 in the caller's zone: the block gets vmsrt's
*              checked header and trailer, and belongs to a zone that is
*              verified and given back as a whole (dsc.h, "whose memory"). The
*              length of the descriptor IS the size that was allocated -
*              LIB$FREE_VM_64 wants it back and compares it with the block's
*              header, so a descriptor whose length was changed by mistake is
*              refused at the free instead of freeing a wrong amount.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  -               IN/OUT
*       n          uint64_t            -               IN
*       zone       unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of d strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc64_get1(struct dsc64$descriptor *d, uint64_t n, unsigned int zone)
{
    DSC64_IN(d);
    void *p = NULL;
    unsigned int st;
    if (d->dsc64$pq_pointer) return LIB$_BADBLOADR;     /* still owns a block */
    st = lib$get_vm_64(&n, &p, &zone);
    if (!$VMS_STATUS_SUCCESS(st) || !p) {
        set64(d, NULL, 0);
        return $VMS_STATUS_SUCCESS(st) ? LIB$_INSVIRMEM : st;
    }
    set64(d, p, n);
    return SS$_NORMAL;
}

/*
* Function: dsc64_free1
*
* Description: Gives the memory of dsc64_get1 back to the zone it came from,
*              with the length it was allocated with (LIB$FREE_VM_64 checks
*              both against the block's header), and empties d. An empty d is
*              left alone, so clean-up code need not test. Only for
*              dsc64_get1's strings - never a view.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  -               IN/OUT
*       zone       unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of d strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc64_free1(struct dsc64$descriptor *d, unsigned int zone)
{
    DSC64_IN(d);
    unsigned int st = SS$_NORMAL;
    if (d->dsc64$pq_pointer) {
        uint64_t n = d->dsc64$q_length;
        void *p = d->dsc64$pq_pointer;
        st = lib$free_vm_64(&n, &p, &zone);
    }
    /* emptied whatever LIB$FREE_VM_64 said: a block it refused (damage, a
     * wrong zone) must not be used or freed again through this descriptor */
    set64(d, NULL, 0);
    return st;
}

/* ======================================================================== */

/*
* Function: mem_move
*
* Description: Copies n bytes from src to dst, correct also when the two
*              overlap: one LIB$MOVC5_64 call, source and destination described
*              by 64-bit descriptors of the same length (a plain copy, nothing
*              to fill). Up to 0.52.0 the copy was cut into LIB$MOVC5 pieces of
*              at most 65535 bytes, and with overlapping ranges the ORDER of
*              those pieces had to be right as well (back to front when the
*              destination lies inside the source) - the same rule VMSRT's own
*              helpers kept a second copy of. LIB$MOVC5_64 keeps it in one
*              place. Its status is not looked at: every caller copies within
*              memory it owns (a descriptor's bytes, a zone block, a fixed
*              field), and the only refusals - a null address with a length, a
*              range past the end of the address space - write nothing, which
*              is what this routine did with them before.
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*
* Copyright: (C) Bruli, 2026
*
*/
void mem_move(void *dst, const void *src, size_t n)
{
    static const char zero = 0;
    struct dsc64$descriptor s, d;
    if (n == 0 || dst == src) return;
    set64(&s, src, (uint64_t) n);
    set64(&d, dst, (uint64_t) n);
    (void) lib$movc5_64(&s, &zero, &d);
}

/*
* Function: mem_fill
*
* Description: Stores the byte c into the n bytes at dst: one LIB$MOVC5_64 call
*              with a source of length 0, MOVC5's pure fill (as VAX code
*              cleared memory), the destination described by a 64-bit
*              descriptor. Up to 0.52.0 it was cut into LIB$MOVC5 pieces of at
*              most 65535 bytes. The status is not looked at, for the reason
*              given in mem_move.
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-07  Bruli       Claude       One LIB$MOVC5_64 call with 64-bit descriptors, not 65535-byte pieces
*
* Copyright: (C) Bruli, 2026
*
*/
void mem_fill(void *dst, unsigned char c, size_t n)
{
    const char f = (char) c;
    struct dsc64$descriptor none, d;
    if (n == 0) return;
    set64(&none, NULL, 0);
    set64(&d, dst, (uint64_t) n);
    (void) lib$movc5_64(&none, &f, &d);
}

/*
* Function: mem_eq
*
* Description: Bytes compared in a loop of our own: STR$COMPARE_EQL compares
*              descriptors, whose length is a word, and a block here can be
*              longer; the C library's memcmp is not called (dsc.h). Stops at
*              the first difference - for secrets there is mem_eq_ct below.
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int mem_eq(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *) a, *q = (const unsigned char *) b;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != q[i]) return 0;
    return 1;
}

/*
* Function: mem_eq_ct
*
* Description: For secrets (session ids): the time taken must not depend on
*              where the first difference is, or an attacker could guess an id
*              byte by byte - which is why this is not STR$COMPARE_EQL, which
*              stops at the first difference.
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int mem_eq_ct(const void *a, const void *b, size_t n)
{
    const volatile unsigned char *p = (const volatile unsigned char *) a;
    const volatile unsigned char *q = (const volatile unsigned char *) b;
    unsigned char acc = 0;
    size_t i;
    for (i = 0; i < n; i++) acc |= (unsigned char) (p[i] ^ q[i]);
    return acc == 0;
}

/*
* Function: z_len
*
* Description: length of a NUL-terminated string an API handed over (argv,
*              getenv)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
size_t z_len(const char *z)
{
    size_t n = 0;
    while (z[n]) n++;
    return n;
}

/* 16 bytes in front of the block: the size for LIB$FREE_VM, and 16-byte
 * alignment of the returned address is kept */
#define ZHDR 16u

/*
* Function: zalloc
*
* Description: zone memory: LIB$GET_VM / LIB$FREE_VM, NULL on failure. The size
*              is kept in front of the block, because LIB$FREE_VM needs it
*              back.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone       unsigned int  -               IN
*       n          size_t        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void *zalloc(unsigned int zone, size_t n)
{
    int len;
    void *p = NULL;
    if (n > 0x7FFFFFF0u - ZHDR) return NULL;    /* LIB$GET_VM takes an int */
    len = (int) (n + ZHDR);
    if (!$VMS_STATUS_SUCCESS(lib$get_vm(&len, &p, &zone)) || !p) return NULL;
    *(size_t *) p = n;
    return (unsigned char *) p + ZHDR;
}

/*
* Function: zfree
*
* Description: LIB$FREE_VM wants the size it was given: it is read back from in
*              front of the block, where zalloc put it. NULL is allowed, like
*              free(NULL), so clean-up code need not test. A failure of
*              LIB$FREE_VM is a program error and ends the process: the block
*              was freed before (LIB$_MEMALRFRE), its header or trailer was
*              overwritten (LIB$_BADTAGVAL - a buffer overrun), or p is no
*              block of the zone (LIB$_BADBLOADR, LIB$_BADBLOSIZ). None of
*              these can be put right by the caller, and going on means running
*              on a heap that is known to be damaged.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone       unsigned int  -               IN
*       p          void *        -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-16  Bruli       Claude       A failed LIB$FREE_VM ends the process (double free, overrun)
*
* Copyright: (C) Bruli, 2026
*
*/
void zfree(unsigned int zone, void *p)
{
    void *b;
    int len;
    unsigned int st;
    if (!p) return;
    b = (unsigned char *) p - ZHDR;
    len = (int) (*(size_t *) b + ZHDR);
    st = lib$free_vm(&len, &b, &zone);
    /* until 2026-12-16 the status was dropped here, and a double free or an
     * overrun found by the zone went on unreported unless VRT_VM_CHECK=abort
     * was set: exactly the handled program error the coding standards forbid */
    PROGRAM_ERROR_IF(!$VMS_STATUS_SUCCESS(st), "LIB$FREE_VM refused the block: freed twice, overrun, or not a block of the zone");
}

/* ======================================================================== */
/* checked descriptor parameters (dsc.h, coding standard 15)                 */

static dsc_fatal_fn g_fatal_out;

/*
* Function: dsc_set_fatal_output
*
* Description: Sets where the lines of a fault report (dsc_fatal) go: out is
*              called once for each line; NULL sends them to the standard error
*              stream. What a function set here has to bear in mind - it runs
*              in the thread that found the fault, and it has to return - is
*              written at dsc_fatal_fn in dsc.h.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       out        dsc_fatal_fn  -               IN
*
* Side effects: Changes g_fatal_out.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-24  Bruli       Claude       Description: where the rules of a fault output are written
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_set_fatal_output(dsc_fatal_fn out)
{
    g_fatal_out = out;
}

/*
* Function: dsc_ok
*
* Description: The order of the tests matters only for reading: a NULL
*              descriptor is not looked into. Class D is handed to
*              STR$ANALYZE_SDESC, the routine that knows STR$'s zone: a pointer
*              that is no live block of it (freed, never allocated there, or
*              with a damaged header or trailer) is refused there. The
*              address-space test is written as "p + n < p", which an unsigned
*              sum makes exact.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Class D asked of VRT$STR_CHECK: STR$ itself now ends the process for a bad one
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc_ok(const struct dsc$descriptor *d)
{
    if (!d || d->dsc$b_dtype != DSC$K_DTYPE_T) return 0;
    switch (d->dsc$b_class) {
    case DSC$K_CLASS_S:
        if (!d->dsc$a_pointer) return d->dsc$w_length == 0;
        return (uintptr_t) d->dsc$a_pointer + d->dsc$w_length >= (uintptr_t) d->dsc$a_pointer;
    case DSC$K_CLASS_D:
        /* a block of STR$'s zone, intact, of exactly the descriptor's
         * length - or no pointer and the length 0. VRT$STR_CHECK answers
         * with a status; the STR$ routines themselves would end the process
         * for a bad one, and this function is asked whether it is bad. */
        return $VMS_STATUS_SUCCESS(vrt$str_check(d));
    default:
        return 0;
    }
}

/*
* Function: dsc64_ok
*
* Description: 1 if d is a valid 64-bit descriptor of this program: the marks
*              of the 64-bit form (MBO 1, MBMO -1), data type T, class S, a
*              pointer for any length, and an end that does not pass the end of
*              the address space. Else 0 (also for a NULL d). See dsc.h,
*              "checked descriptor parameters".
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int dsc64_ok(const struct dsc64$descriptor *d)
{
    if (!d || d->dsc64$w_mbo != 1 || d->dsc64$l_mbmo != -1) return 0;
    if (d->dsc64$b_dtype != DSC$K_DTYPE_T || d->dsc64$b_class != DSC$K_CLASS_S) return 0;
    if (!d->dsc64$pq_pointer) return d->dsc64$q_length == 0;
    return (uintptr_t) d->dsc64$pq_pointer + d->dsc64$q_length >= (uintptr_t) d->dsc64$pq_pointer;
}

/*
* Function: append_x64
*
* Description: sixteen hex digits of v, appended - addresses and fields of the
*              report
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       v          uint64_t          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void append_x64(struct dsc$descriptor *out, uint64_t v)
{
    static const $DESCRIPTOR(k_hex, "0123456789abcdef");
    char t[18];
    struct dsc$descriptor view;
    int i;
    t[0] = '0';
    t[1] = 'x';
    /* a digit of the constant by index: "& 15" keeps it below its length */
    for (i = 0; i < 16; i++) t[2 + i] = k_hex.dsc$a_pointer[(v >> (60 - 4 * i)) & 15u];
    dsc_view(&view, t, sizeof t);
    str$append(out, &view);
}

/* stack_lines counts the frames it skips (itself and dsc_fatal): inlined into
 * dsc_fatal it would skip the function that found the fault instead */
#if defined(_MSC_VER) && !defined(__clang__)
#define DSC_NOINLINE __declspec(noinline)
#else
#define DSC_NOINLINE __attribute__((noinline))
#endif

static void fatal_line(const struct dsc$descriptor *line);
DSC_NOINLINE static void stack_lines(void);
DSC_NORETURN static void stop_process(void);
static void report_limit(void);
static volatile int g_fatal_entered;   /* a fault while one is reported stops at once */

/* What is written when a report does not come to its end. It goes to the
 * standard error stream and not to the output that was set: that output
 * is what did not return. */
static const $DESCRIPTOR(k_noreport, "%DSC-F-NOREPORT, a fault report was not written within ten seconds - its output "
                                     "does not return; the process is ended without the rest of it");

/*
* Function: report_begin
*
* Description: The entry of every report of a program error (dsc_fatal,
*              dsc_bugcheck, blk_fatal, vrt_fatal). A second entry - a fault
*              found while one is being reported, in the output's own
*              descriptor, say - does not report again: it stops the process at
*              once. The first starts the report's time limit (report_limit):
*              the process has been found in a state its code cannot be in, and
*              it must not go on running in that state because the report's
*              output waits for something - a lock the faulting thread holds, a
*              pipe nobody reads. Ten seconds after this call the process is
*              ended, with the report or without it.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_fatal_entered.
*               Through report_limit, stop_process: changes g_stopping; starts,
*               ends or controls processes and jobs; starts threads; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-25  Bruli       Claude       New: one entry for the four reports, with the time limit of each
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_begin(void)
{
    if (g_fatal_entered) stop_process();
    g_fatal_entered = 1;
    report_limit();
}

/*
* Function: fatal_fields
*
* Description: The line of a fault report that shows the descriptor d as it is,
*              read as the form bits says (32 or 64), or that it is NULL.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
*       bits       int       -               IN
*
* Side effects: Through fatal_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the descriptor's line, apart from dsc_fatal (vrt_fatal writes it too)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fatal_fields(const void *d, int bits)
{
    static const $DESCRIPTOR(k_null, "-DSC-I-FIELDS, the descriptor pointer is NULL");
    static const $DESCRIPTOR(k_f32, "-DSC-I-FIELDS, expected a 32-bit descriptor: length ");
    static const $DESCRIPTOR(k_f64, "-DSC-I-FIELDS, expected a 64-bit descriptor: mbo ");
    static const $DESCRIPTOR(k_mbmo, ", mbmo ");
    static const $DESCRIPTOR(k_len, ", length ");
    static const $DESCRIPTOR(k_dtype, ", dtype ");
    static const $DESCRIPTOR(k_class, ", class ");
    static const $DESCRIPTOR(k_ptr, ", pointer ");
    $DESCRIPTOR_D(line);
    if (!d) {
        fatal_line(&k_null);
    } else if (bits == 64) {
        const struct dsc64$descriptor *q = (const struct dsc64$descriptor *) d;
        str$copy_dx(&line, &k_f64);
        dsc_append_u64(&line, q->dsc64$w_mbo);
        str$append(&line, &k_mbmo);
        append_x64(&line, (uint32_t) q->dsc64$l_mbmo);
        str$append(&line, &k_len);
        dsc_append_u64(&line, q->dsc64$q_length);
        str$append(&line, &k_dtype);
        dsc_append_u64(&line, q->dsc64$b_dtype);
        str$append(&line, &k_class);
        dsc_append_u64(&line, q->dsc64$b_class);
        str$append(&line, &k_ptr);
        append_x64(&line, (uint64_t) (uintptr_t) q->dsc64$pq_pointer);
        fatal_line(&line);
    } else {
        const struct dsc$descriptor *s = (const struct dsc$descriptor *) d;
        str$copy_dx(&line, &k_f32);
        dsc_append_u64(&line, s->dsc$w_length);
        str$append(&line, &k_dtype);
        dsc_append_u64(&line, s->dsc$b_dtype);
        str$append(&line, &k_class);
        dsc_append_u64(&line, s->dsc$b_class);
        str$append(&line, &k_ptr);
        append_x64(&line, (uint64_t) (uintptr_t) s->dsc$a_pointer);
        fatal_line(&line);
    }
    str$free1_dx(&line);
}

/*
* Function: dsc_fatal
*
* Description: The report is built in class D strings: STR$ is what is at hand,
*              and if memory is so damaged that it fails, the constant first
*              line is still written. A second entry does not report again, and
*              the report has ten seconds (report_begin).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       where      dsc$descriptor *  const           IN
*       d          void *            const           IN
*       bits       int               -               IN
*
* Side effects: Through fatal_fields, fatal_line, report_begin, stack_lines,
*               stop_process: changes g_fatal_entered and g_stopping; writes
*               files, pipes or devices; starts, ends or controls processes and
*               jobs; starts threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The fields line apart (fatal_fields), shared with vrt_fatal; one entered flag
*   2026-12-25  Bruli       Claude       Entered through report_begin: the report has ten seconds
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_fatal(const struct dsc$descriptor *where, const void *d, int bits)
{
    static const $DESCRIPTOR(k_head, "%DSC-F-BADDSC, invalid descriptor at ");
    $DESCRIPTOR_D(line);
    report_begin();
    str$concat(&line, &k_head, where, DSC_END);
    fatal_line(line.dsc$w_length ? &line : &k_head);
    str$free1_dx(&line);
    fatal_fields(d, bits);
    stack_lines();
    stop_process();
}

/*
* Function: dsc_bugcheck
*
* Description: The report of a program error that is neither an invalid
*              descriptor nor an invalid control block - a broken invariant of
*              the code (dsc.h, PROGRAM_ERROR_IF): "%DSC-F-BUGCHECK, program
*              error at <where>: <why>", the call stack, and the end of the
*              process, as dsc_fatal does it. Does not return.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       where      dsc$descriptor *  const           IN
*       why        dsc$descriptor *  const           IN
*
* Side effects: Through fatal_line, report_begin, stack_lines, stop_process:
*               changes g_fatal_entered and g_stopping; writes files, pipes or
*               devices; starts, ends or controls processes and jobs; starts
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: program errors of the base library's crypto and of the mail client
*   2026-12-25  Bruli       Claude       Entered through report_begin: the report has ten seconds
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_bugcheck(const struct dsc$descriptor *where, const struct dsc$descriptor *why)
{
    /* where and why are constants of the PROGRAM_ERROR_IF macro, not
     * checked here: a check that failed would report a fault while this one
     * is being reported (README, rule 15, the report's own functions) */
    static const $DESCRIPTOR(k_head, "%DSC-F-BUGCHECK, program error at ");
    static const $DESCRIPTOR(k_sep, ": ");
    $DESCRIPTOR_D(line);
    report_begin();
    str$concat(&line, &k_head, where, &k_sep, why, DSC_END);
    fatal_line(line.dsc$w_length ? &line : &k_head);
    str$free1_dx(&line);
    stack_lines();
    stop_process();
}

/*
* Function: blk_init
*
* Description: Makes h the head of a new control block (dsc.h, "control
*              blocks"): its block id bid, its block length bln - sizeof the
*              structure - and the half that must be zero. Called first by the
*              block's _init routine.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       h          blk_head *    -               OUT
*       bid        unsigned int  -               IN
*       bln        size_t        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: the head of a control block (FAB$B_BID, FAB$B_BLN)
*
* Copyright: (C) Bruli, 2026
*
*/
void blk_init(blk_head *h, unsigned int bid, size_t bln)
{
    blk_head v;
    v.bid = (uint16_t) bid;
    v.mbz = 0;
    v.bln = (uint32_t) bln;
    /* byte by byte, as every write through a pointer whose alignment is
     * not this function's to know (README, coding standards) */
    mem_move(h, &v, sizeof v);
}

/*
* Function: blk_ok
*
* Description: Whether h is the head of a control block of id bid and length
*              bln: all three fields as blk_init writes them. A NULL h is no
*              block. The head is read into a copy byte by byte - h is what is
*              being checked, so nothing about it, its alignment included, is
*              taken for granted.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       h          blk_head *    const           IN
*       bid        unsigned int  -               IN
*       bln        size_t        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: the check of a control block's head
*
* Copyright: (C) Bruli, 2026
*
*/
int blk_ok(const blk_head *h, unsigned int bid, size_t bln)
{
    blk_head v;
    int ok = 0;
    if (h) {
        mem_move(&v, h, sizeof v);
        ok = v.bid == bid && v.mbz == 0 && v.bln == bln;
    }
    return ok;
}

/*
* Function: blk_fatal
*
* Description: The report of a control block whose head is wrong, and the end
*              of the process (dsc.h, "control blocks"): "%DSC-F-BADBLK" with
*              the place of the check, a line with what the head holds and what
*              it should hold - or that the pointer is NULL -, the call stack,
*              and the stop. As dsc_fatal: a second entry stops at once.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       where      dsc$descriptor *  const           IN
*       h          blk_head *        const           IN
*       bid        unsigned int      -               IN
*       bln        size_t            -               IN
*
* Side effects: Through fatal_line, report_begin, stack_lines, stop_process:
*               changes g_fatal_entered and g_stopping; writes files, pipes or
*               devices; starts, ends or controls processes and jobs; starts
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: a control block that is not what it claims ends the process
*   2026-12-25  Bruli       Claude       Entered through report_begin: the report has ten seconds
*
* Copyright: (C) Bruli, 2026
*
*/
void blk_fatal(const struct dsc$descriptor *where, const blk_head *h, unsigned int bid, size_t bln)
{
    static const $DESCRIPTOR(k_head, "%DSC-F-BADBLK, invalid control block at ");
    static const $DESCRIPTOR(k_null, "-DSC-I-FIELDS, the block pointer is NULL");
    static const $DESCRIPTOR(k_bid, "-DSC-I-FIELDS, block id ");
    static const $DESCRIPTOR(k_mbz, ", mbz ");
    static const $DESCRIPTOR(k_bln, ", block length ");
    static const $DESCRIPTOR(k_want, " - expected block id ");
    static const $DESCRIPTOR(k_want_bln, ", mbz 0, block length ");
    $DESCRIPTOR_D(line);
    blk_head v;
    report_begin();
    str$concat(&line, &k_head, where, DSC_END);
    fatal_line(line.dsc$w_length ? &line : &k_head);
    if (h) {
        mem_move(&v, h, sizeof v);
        str$copy_dx(&line, &k_bid);
        dsc_append_u64(&line, v.bid);
        str$append(&line, &k_mbz);
        dsc_append_u64(&line, v.mbz);
        str$append(&line, &k_bln);
        dsc_append_u64(&line, v.bln);
        str$append(&line, &k_want);
        dsc_append_u64(&line, bid);
        str$append(&line, &k_want_bln);
        dsc_append_u64(&line, (uint64_t) bln);
        fatal_line(&line);
    } else {
        fatal_line(&k_null);
    }
    str$free1_dx(&line);
    stack_lines();
    stop_process();
}

/*
* Function: vrt_fatal
*
* Description: The report of a program error VMSRT found (vrt$routines.h,
*              "program errors": a descriptor a STR$, LIB$MOVC5_64 or array
*              routine does not take, a missing argument): set as VMSRT's fatal
*              handler by dsc_fault_init, so that it goes where every fault
*              report of this program goes - the service's log, a worker's note
*              - and not only to the standard error stream a service does not
*              have. first is VMSRT's first line ("%STR-F-ILLSTRCLA, illegal
*              string class - STR$COPY_DX: ..."), d the descriptor and bits its
*              form (32, 64; 0 when the error is no descriptor). The fields and
*              the call stack follow as in dsc_fatal, and the process stops.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       first      dsc$descriptor *  const           IN
*       d          void *            const           IN
*       bits       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if first is not
*               a valid descriptor.
*               Through fatal_fields, fatal_line, report_begin, stack_lines,
*               stop_process: changes g_fatal_entered and g_stopping; writes
*               files, pipes or devices; starts, ends or controls processes and
*               jobs; starts threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: VMSRT's program errors in this program's own fault report
*   2026-12-25  Bruli       Claude       Entered through report_begin: the report has ten seconds
*
* Copyright: (C) Bruli, 2026
*
*/
static void vrt_fatal(const struct dsc$descriptor *first, const void *d, int bits)
{
    DSC_IN(first);
    report_begin();
    fatal_line(first);
    if (bits != 0) fatal_fields(d, bits);
    stack_lines();
    stop_process();
}

/* A line of a fault report, built in place: no STR$, no allocation. A
 * segmentation fault can happen anywhere, also in a thread that holds the
 * lock of a zone - a report that asked that zone for memory would wait for
 * that lock forever. A line longer than the buffer is cut. */
typedef struct {
    char           b[512];
    unsigned short n;
} fline;

/*
* Function: fl_text
*
* Description: Appends the text t to the line l, as much of it as still fits.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       l          fline *           -               IN/OUT
*       t          dsc$descriptor *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_text(fline *l, const struct dsc$descriptor *t)
{
    size_t room = sizeof l->b - l->n, k = t->dsc$w_length;
    if (k > room) k = room;
    if (k) mem_move(l->b + l->n, t->dsc$a_pointer, k);
    l->n = (unsigned short) (l->n + k);
}

/*
* Function: fl_hex
*
* Description: Appends v to the line l as 0x and sixteen hexadecimal digits,
*              the form of every address in a report.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   -               IN/OUT
*       v          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_hex(fline *l, uint64_t v)
{
    static const $DESCRIPTOR(k_hex, "0123456789abcdef");
    char t[18];
    struct dsc$descriptor view;
    int i;
    t[0] = '0';
    t[1] = 'x';
    /* a digit of the constant by index: "& 15" keeps it below its length */
    for (i = 0; i < 16; i++) t[2 + i] = k_hex.dsc$a_pointer[(v >> (60 - 4 * i)) & 15u];
    dsc_view(&view, t, sizeof t);
    fl_text(l, &view);
}

/*
* Function: fl_dec
*
* Description: Appends v to the line l in decimal digits.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   -               IN/OUT
*       v          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_dec(fline *l, uint64_t v)
{
    char t[20];
    struct dsc$descriptor view;
    int i = 20;
    do {
        t[--i] = (char) ('0' + v % 10);
        v /= 10;
    } while (v && i > 0);
    dsc_view(&view, t + i, (size_t) (20 - i));
    fl_text(l, &view);
}

/*
* Function: fl_out
*
* Description: Writes the line l as one line of the report (fatal_line).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   const           IN
*
* Side effects: Through fatal_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fl_out(const fline *l)
{
    struct dsc$descriptor view;
    dsc_view(&view, l->b, l->n);
    fatal_line(&view);
}

/* where an address of code lies: "module+0xoffset (symbol)", or the bare
 * address outside every module (the platform part, below) */
static void addr_where(fline *l, uint64_t addr);

/*
* Function: frame_line
*
* Description: "-DSC-I-FRAME, #n module+0xoffset [(symbol)]" for one address of
*              code: the return address of a frame, or the instruction that
*              faulted. Built in place (fline), so that a report of a
*              segmentation fault can use it as well.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       n          unsigned int  -               IN
*       addr       uint64_t      -               IN
*
* Side effects: Through fl_out: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Built without STR$; the module looked up by the platform part
*
* Copyright: (C) Bruli, 2026
*
*/
static void frame_line(unsigned int n, uint64_t addr)
{
    static const $DESCRIPTOR(k_frame, "-DSC-I-FRAME, #");
    static const $DESCRIPTOR(k_sp, " ");
    fline l;
    l.n = 0;
    fl_text(&l, &k_frame);
    fl_dec(&l, n);
    fl_text(&l, &k_sp);
    addr_where(&l, addr);
    fl_out(&l);
}

/*
* Function: fault_head
*
* Description: The first line of the report of a segmentation fault:
*              "%DSC-F-ACCVIO, <what>: <op> 0x<address>, instruction at
*              <module>+0x<offset>". what says which fault (an access
*              violation, a bus error), op what the instruction did to the
*              address (write to, read from, execute at, access to) where the
*              system says so.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*       op         dsc$descriptor *  const           IN
*       addr       uint64_t          -               IN
*       pc         uint64_t          -               IN
*
* Side effects: Through fl_out: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fault_head(const struct dsc$descriptor *what, const struct dsc$descriptor *op, uint64_t addr,
                       uint64_t pc)
{
    static const $DESCRIPTOR(k_head, "%DSC-F-ACCVIO, ");
    static const $DESCRIPTOR(k_colon, ": ");
    static const $DESCRIPTOR(k_sp, " ");
    static const $DESCRIPTOR(k_at, ", instruction at ");
    fline l;
    l.n = 0;
    fl_text(&l, &k_head);
    fl_text(&l, what);
    fl_text(&l, &k_colon);
    fl_text(&l, op);
    fl_text(&l, &k_sp);
    fl_hex(&l, addr);
    fl_text(&l, &k_at);
    addr_where(&l, pc);
    fl_out(&l);
}

/* ---- the platform part: the standard error stream, the stack, the stop --
 * Kept at the end of the file so that no system header is seen by the code
 * above. Windows: RtlCaptureStackBackTrace for the return addresses and the
 * module that contains each (GetModuleHandleExW without taking a reference,
 * GetModuleFileNameW); a module's name is written with its ASCII characters
 * and '?' for others - the report must not depend on a conversion that
 * could fail. With the program's .pdb the offsets give the functions and
 * lines (WinDbg: "ln module+offset"). Elsewhere: _Unwind_Backtrace (the
 * compiler's unwinder, not the C library) and dladdr for the module and
 * the nearest exported symbol; addr2line gives the rest. */
#ifdef _WIN32
#include <windows.h>

/*
* Function: stderr_line
*
* Description: One line of a fault report to the standard error stream,
*              followed by CR LF (Windows). Nothing if the process has no such
*              stream.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Writes files, pipes or devices (WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void stderr_line(const struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_crlf, "\r\n");
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD w;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, line->dsc$a_pointer, line->dsc$w_length, &w, NULL);
    WriteFile(h, k_crlf.dsc$a_pointer, k_crlf.dsc$w_length, &w, NULL);
}

/*
* Function: addr_where
*
* Description: Appends where the code address addr lies to the line l:
*              "module+0xoffset", the module's file name in ASCII ('?' for any
*              other character - the report must not depend on a conversion
*              that could fail; GetModuleHandleExW without taking a reference,
*              GetModuleFileNameW); the bare address outside every module.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   -               IN/OUT
*       addr       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New, from stack_lines (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void addr_where(fline *l, uint64_t addr)
{
    static const $DESCRIPTOR(k_plus, "+");
    HMODULE m = NULL;
    WCHAR w[MAX_PATH];
    char a[MAX_PATH];
    DWORD k = 0, j, from = 0;
    struct dsc$descriptor name;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR) (uintptr_t) addr, &m) &&
        (k = GetModuleFileNameW(m, w, MAX_PATH)) > 0 && k < MAX_PATH) {
        for (j = 0; j < k; j++)
            if (w[j] == L'\\' || w[j] == L'/') from = j + 1;
        for (j = from; j < k; j++) a[j - from] = w[j] < 0x80 ? (char) w[j] : '?';
        dsc_view(&name, a, k - from);
        fl_text(l, &name);
        fl_text(l, &k_plus);
        fl_hex(l, addr - (uint64_t) (uintptr_t) m);
    } else {
        fl_hex(l, addr);
    }
}

/*
* Function: stack_lines
*
* Description: The call stack of the fault report, one -DSC-I-FRAME line per
*              return address, innermost first and without this function and
*              dsc_fatal: the module of each address and the offset into it
*              (RtlCaptureStackBackTrace, addr_where; at most 48 frames).
*
* Parameters:
*
*       None
*
* Side effects: Through frame_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The module looked up by addr_where
*
* Copyright: (C) Bruli, 2026
*
*/
static void stack_lines(void)
{
    void *frames[48];
    /* frame 0 is this function, 1 dsc_fatal: the report starts with the
     * function that found the invalid descriptor */
    USHORT n = RtlCaptureStackBackTrace(2, 48, frames, NULL), i;
    for (i = 0; i < n; i++) frame_line(i, (uint64_t) (uintptr_t) frames[i]);
}

/* A segmentation fault - an access violation nobody handled - is reported
 * by the process's unhandled-exception filter: the same moment at which
 * Windows would otherwise end the process. The filter writes the report
 * and lets the exception go on (EXCEPTION_CONTINUE_SEARCH): the process
 * ends as it always would, with STATUS_ACCESS_VIOLATION as its exit code
 * and through Windows Error Reporting, which keeps a crash dump where one
 * is configured. Nothing is handled: a write into a guard page behind a
 * zone (vmsrt, vm_zone.c) is a fault like any other, and is fixed, not
 * survived. g_fault_on: a report is being written; g_fault_tid: by which
 * thread. */
static volatile LONG g_fault_on;
static volatile DWORD g_fault_tid;
/* 1 from the moment a report ends the process (stop_process). Ending it
 * takes its time where Windows Error Reporting writes a dump; the
 * watchdog of a report that has come to its end must not take that time
 * for a report that hangs. */
static volatile LONG g_stopping;

/*
* Function: report_watchdog
*
* Description: The time limit of a report of a program error (report_limit), as
*              a thread: it waits ten seconds and, unless the report has
*              reached the end of the process by then, says that it has not
*              (%DSC-F-NOREPORT, to the standard error stream) and ends the
*              process the way the report would have (stop_process: fail fast,
*              so that Windows Error Reporting is told). A thread, because
*              nothing else in the process can be counted on to run: the thread
*              that reports is the one that is stuck.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       unused     LPVOID    -               IN
*
* Side effects: Through stderr_line, stop_process: changes g_stopping; writes
*               files, pipes or devices; starts, ends or controls processes and
*               jobs; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-25  Bruli       Claude       New: the time limit of the reports of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI report_watchdog(LPVOID unused)
{
    (void) unused;
    Sleep(10000);
    if (g_stopping == 0) {
        stderr_line(&k_noreport);
        stop_process();
    }
    return 0;
}

/*
* Function: report_limit
*
* Description: Starts the time limit of a report of a program error: the thread
*              report_watchdog. Should Windows give no thread, the report is
*              written without a limit, as before there was one - a report is
*              worth more than none.
*
* Parameters:
*
*       None
*
* Side effects: Starts threads (CreateThread).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-25  Bruli       Claude       New: the time limit of the reports of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_limit(void)
{
    HANDLE wd = CreateThread(NULL, 65536, report_watchdog, NULL, 0, NULL);
    if (wd) CloseHandle(wd);
}

/*
* Function: fault_watchdog
*
* Description: Ends the process ten seconds after a segmentation fault, with
*              the exception's code as the exit code, should the report not get
*              there itself: writing it goes through the program's fault
*              output, and that may wait for a lock the faulting thread holds.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       code       LPVOID    -               IN
*
* Side effects: Ends the process.
*               Starts, ends or controls processes and jobs (TerminateProcess).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI fault_watchdog(LPVOID code)
{
    Sleep(10000);
    TerminateProcess(GetCurrentProcess(), (UINT) (uintptr_t) code);
    return 0;
}

/*
* Function: fault_filter
*
* Description: The unhandled-exception filter (dsc_fault_init). For an access
*              violation or an in-page error: the first line says what the
*              instruction did to which address and where the instruction is,
*              then one -DSC-I-FRAME line per frame of the faulting thread's
*              stack, unwound from the context of the fault (RtlVirtualUnwind)
*              - not from the filter's own stack, whose first frames are the
*              system's dispatcher. Every other exception goes on unreported.
*              Always EXCEPTION_CONTINUE_SEARCH. A second fault while the
*              report is written: on the reporting thread the report is given
*              up (the process ends as it is), any other thread waits for the
*              end the first brings.
*
* Parameters:
*
*       Parameter  Datatype              const/volatile  Input/Output/Both
*       e          EXCEPTION_POINTERS *  -               IN/OUT
*
* Side effects: Changes g_fault_on and g_fault_tid.
*               Starts threads (CreateThread).
*               Through fault_head, frame_line, stack_lines: writes files,
*               pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static LONG WINAPI fault_filter(EXCEPTION_POINTERS *e)
{
    static const $DESCRIPTOR(k_av, "access violation");
    static const $DESCRIPTOR(k_inpage, "in-page error (the page could not be read in)");
    static const $DESCRIPTOR(k_read, "read from");
    static const $DESCRIPTOR(k_write, "write to");
    static const $DESCRIPTOR(k_exec, "execute at");
    static const $DESCRIPTOR(k_access, "access to");
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    const struct dsc$descriptor *op = &k_access;
    uint64_t addr = 0;
    HANDLE wd;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r->ExceptionCode != EXCEPTION_IN_PAGE_ERROR)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedExchange(&g_fault_on, 1)) {
        if (g_fault_tid == GetCurrentThreadId()) return EXCEPTION_CONTINUE_SEARCH;
        for (;;) Sleep(INFINITE);
    }
    g_fault_tid = GetCurrentThreadId();
    wd = CreateThread(NULL, 65536, fault_watchdog, (LPVOID) (uintptr_t) r->ExceptionCode, 0, NULL);
    if (wd) CloseHandle(wd);
    /* ExceptionInformation: [0] what was done (0 read, 1 write, 8 execute -
     * data execution prevention), [1] the address */
    if (r->NumberParameters >= 2) {
        addr = (uint64_t) r->ExceptionInformation[1];
        if (r->ExceptionInformation[0] == 0) op = &k_read;
        else if (r->ExceptionInformation[0] == 1) op = &k_write;
        else if (r->ExceptionInformation[0] == 8) op = &k_exec;
    }
    fault_head(r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ? &k_av : &k_inpage, op, addr,
               (uint64_t) (uintptr_t) r->ExceptionAddress);
#if defined(_M_X64) || defined(__x86_64__)
    {
        /* the faulting thread's frames, from the registers at the fault; a
         * function without unwind data is a leaf only as the innermost
         * frame (its return address on top of the stack); a caller's frame
         * lies above its callee's, so a stack pointer that does not move up
         * or is not aligned ends the walk */
        CONTEXT c;
        unsigned int n;
        mem_move(&c, e->ContextRecord, sizeof c);
        for (n = 0; n < 48 && c.Rip; n++) {
            DWORD64 base = 0, sp = c.Rsp;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, NULL);
            frame_line(n, (uint64_t) c.Rip);
            if (fn) {
                PVOID handler_data = NULL;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handler_data, &frame, NULL);
            } else {
                DWORD64 ret;
                if (n != 0) break;
                mem_move(&ret, (const void *) (uintptr_t) c.Rsp, sizeof ret);
                c.Rip = ret;
                c.Rsp += sizeof ret;
            }
            if (c.Rsp <= sp || (c.Rsp & 7)) break;
        }
    }
#else
    stack_lines();
#endif
    return EXCEPTION_CONTINUE_SEARCH;
}

/*
* Function: dsc_fault_init
*
* Description: Sets the report of a segmentation fault (fault_filter) as the
*              process's unhandled-exception filter. Again after a library that
*              sets its own (LibreOffice) is started: the last one set is the
*              one Windows calls. Sets vrt_fatal as VMSRT's report of the
*              program errors it finds.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*   2026-12-11  Bruli       Claude       Also sets vrt_fatal as VMSRT's report of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_fault_init(void)
{
    SetUnhandledExceptionFilter(fault_filter);
    /* VMSRT's program errors into this program's report as well */
    vrt$set_fatal_handler(vrt_fatal);
}

/*
* Function: stop_process
*
* Description: Ends the process after a fault report: RaiseFailFastException,
*              which runs no exception handler and tells Windows Error
*              Reporting (a crash dump where one is configured). The
*              TerminateProcess after it is a safeguard only. g_stopping tells
*              the report's watchdog that the end has begun.
*
* Parameters:
*
*       None
*
* Side effects: Ends the process.
*               Changes g_stopping.
*               Starts, ends or controls processes and jobs (TerminateProcess).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-25  Bruli       Claude       Tells the report's watchdog that the end has begun (g_stopping)
*
* Copyright: (C) Bruli, 2026
*
*/
static void stop_process(void)
{
    InterlockedExchange(&g_stopping, 1);
    /* no exception handler runs and Windows Error Reporting is told; the
     * TerminateProcess after it is never reached */
    RaiseFailFastException(NULL, NULL, 0);
    TerminateProcess(GetCurrentProcess(), 3);
    for (;;) {}
}
#else
#include <unistd.h>
#include <dlfcn.h>
#include <unwind.h>
#include <signal.h>
#include <ucontext.h>

/*
* Function: stderr_line
*
* Description: One line of a fault report to the standard error stream (file
*              descriptor 2), followed by LF.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Writes files, pipes or devices (write).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void stderr_line(const struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_lf, "\n");
    ssize_t k = write(2, line->dsc$a_pointer, line->dsc$w_length);
    k = write(2, k_lf.dsc$a_pointer, k_lf.dsc$w_length);
    (void) k;
}

typedef struct {
    void *ip[48];
    unsigned int n;
} trace;

/*
* Function: trace_one
*
* Description: The callback of _Unwind_Backtrace: records the return address of
*              one frame in the trace arg; ends the walk after 48.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       ctx        _Unwind_Context *  -               IN/OUT
*       arg        void *             -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       The end of the stack (return address 0) not listed
*
* Copyright: (C) Bruli, 2026
*
*/
static _Unwind_Reason_Code trace_one(struct _Unwind_Context *ctx, void *arg)
{
    trace *t = (trace *) arg;
    uintptr_t ip = _Unwind_GetIP(ctx);
    if (t->n >= 48) return _URC_END_OF_STACK;
    /* the frame past _start has no return address: the stack ends there,
     * and a line "0x0" would only look like a damaged stack */
    if (ip == 0) return _URC_END_OF_STACK;
    t->ip[t->n++] = (void *) ip;
    return _URC_NO_REASON;
}

/*
* Function: addr_where
*
* Description: Appends where the code address addr lies to the line l:
*              "module+0xoffset (symbol)" from dladdr - the module's file name
*              and the nearest exported symbol; addr2line gives the rest - or
*              the bare address outside every module.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       l          fline *   -               IN/OUT
*       addr       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New, from stack_lines (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void addr_where(fline *l, uint64_t addr)
{
    static const $DESCRIPTOR(k_plus, "+");
    static const $DESCRIPTOR(k_lb, " (");
    static const $DESCRIPTOR(k_rb, ")");
    Dl_info info;
    struct dsc$descriptor v;
    if (!dladdr((void *) (uintptr_t) addr, &info) || !info.dli_fname) {
        fl_hex(l, addr);
        return;
    }
    {
        const char *f = info.dli_fname;
        size_t k, from = 0, n = z_len(f);
        for (k = 0; k < n; k++)
            if (f[k] == '/') from = k + 1;
        dsc_view(&v, f + from, n - from);
        fl_text(l, &v);
        fl_text(l, &k_plus);
        fl_hex(l, addr - (uint64_t) (uintptr_t) info.dli_fbase);
    }
    if (info.dli_sname) {
        dsc_view(&v, info.dli_sname, z_len(info.dli_sname));
        fl_text(l, &k_lb);
        fl_text(l, &v);
        fl_text(l, &k_rb);
    }
}

/*
* Function: stack_lines
*
* Description: The call stack of the fault report, one -DSC-I-FRAME line per
*              return address, innermost first and without this function and
*              dsc_fatal (_Unwind_Backtrace, addr_where; at most 48 frames).
*
* Parameters:
*
*       None
*
* Side effects: Through frame_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The module looked up by addr_where
*
* Copyright: (C) Bruli, 2026
*
*/
static void stack_lines(void)
{
    trace t;
    unsigned int i;
    t.n = 0;
    _Unwind_Backtrace(trace_one, &t);
    /* the first two are this function and dsc_fatal (see the Windows part) */
    for (i = 2; i < t.n; i++) frame_line(i - 2, (uint64_t) (uintptr_t) t.ip[i]);
}

/* A segmentation fault - SIGSEGV, or SIGBUS, its kin for a mapping that
 * cannot be backed - is reported by a signal handler (dsc_fault_init),
 * then ends the process as it would have ended anyway: SA_RESETHAND has
 * put the default action back on entry, and the handler raises the signal
 * again, which arrives as it returns - a core dump where they are kept.
 * Nothing is handled: a write into a guard page behind a zone (vmsrt,
 * vm_zone.c) is a fault like any other, and is fixed, not survived.
 * g_fault_on: a report is being written; t_faulting: by this thread. */
static volatile sig_atomic_t g_fault_on;
static __thread int t_faulting;

/*
* Function: fault_default
*
* Description: Puts the default action of signal sig back (SIGALRM before the
*              watchdog's alarm, which must end the process; a fault's own
*              signal on a second fault).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sig        int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fault_default(int sig)
{
    struct sigaction sa;
    mem_fill(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

/*
* Function: report_overdue
*
* Description: The handler of the alarm report_limit set: ten seconds have
*              passed and the report of a program error has not ended the
*              process. Says so (%DSC-F-NOREPORT, to the standard error stream
*              - the output that was set is what did not return) and ends the
*              process as the report would have, with a trap. Only write is
*              called, which a handler may call at any moment.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sig        int       -               IN
*
* Side effects: Through stderr_line, stop_process: changes g_stopping; writes
*               files, pipes or devices; starts, ends or controls processes and
*               jobs; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-25  Bruli       Claude       New: the time limit of the reports of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_overdue(int sig)
{
    (void) sig;
    stderr_line(&k_noreport);
    stop_process();
}

/*
* Function: report_limit
*
* Description: Starts the time limit of a report of a program error: SIGALRM in
*              ten seconds, handled by report_overdue. An alarm the program had
*              set for itself is replaced - the program is at its end. The
*              signal interrupts a system call the report's output waits in,
*              and the handler runs in whichever thread the kernel gives the
*              signal to.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-25  Bruli       Claude       New: the time limit of the reports of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_limit(void)
{
    struct sigaction sa;
    mem_fill(&sa, 0, sizeof sa);
    sa.sa_handler = report_overdue;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGALRM, &sa, NULL);
    alarm(10);
}

/*
* Function: fault_signal
*
* Description: The handler of SIGSEGV and SIGBUS (dsc_fault_init). The first
*              line says what the instruction did to which address (x86-64: the
*              page fault's error code tells a write and an instruction fetch
*              from a read) and where the instruction is, then one
*              -DSC-I-FRAME line per frame of the faulting thread, from the
*              instruction that faulted on: the frames of the handler itself
*              and of the kernel's signal return are left out. Ten seconds
*              later the process ends by SIGALRM should the report hang on a
*              lock the faulting thread holds. A second fault on the thread
*              that reports ends the process as it is; another thread waits for
*              the end the first brings.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       sig        int          -               IN
*       si         siginfo_t *  -               IN/OUT
*       uc         void *       -               IN/OUT
*
* Side effects: Changes g_fault_on and t_faulting.
*               Through fault_head, frame_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fault_signal(int sig, siginfo_t *si, void *uc)
{
    static const $DESCRIPTOR(k_segv, "access violation (SIGSEGV)");
    static const $DESCRIPTOR(k_bus, "bus error (SIGBUS)");
    static const $DESCRIPTOR(k_access, "access to");
    uint64_t pc = 0;
    const struct dsc$descriptor *op = &k_access;
    trace t;
    unsigned int i, from = 0;
    if (t_faulting) {
        fault_default(sig);
        raise(sig);
        return;
    }
    if (__atomic_exchange_n(&g_fault_on, 1, __ATOMIC_SEQ_CST)) {
        for (;;) pause();
    }
    t_faulting = 1;
    fault_default(SIGALRM);
    alarm(10);
#if defined(__x86_64__)
    {
        static const $DESCRIPTOR(k_read, "read from");
        static const $DESCRIPTOR(k_write, "write to");
        static const $DESCRIPTOR(k_exec, "execute at");
        const ucontext_t *u = (const ucontext_t *) uc;
        /* the page fault's error code: bit 1 a write, bit 4 an instruction
         * fetch, neither a read */
        uint64_t err = (uint64_t) u->uc_mcontext.gregs[REG_ERR];
        pc = (uint64_t) u->uc_mcontext.gregs[REG_RIP];
        if (sig == SIGSEGV && si && si->si_code > 0) op = (err & 2u) ? &k_write : (err & 16u) ? &k_exec : &k_read;
    }
#elif defined(__aarch64__)
    pc = (uint64_t) ((const ucontext_t *) uc)->uc_mcontext.pc;
#else
    (void) uc;
#endif
    fault_head(sig == SIGBUS ? &k_bus : &k_segv, op, si ? (uint64_t) (uintptr_t) si->si_addr : 0, pc);
    /* the unwinder goes through the handler and the kernel's signal frame
     * into the faulting code: the report begins at the instruction that
     * faulted (all of it if that is not found) */
    t.n = 0;
    _Unwind_Backtrace(trace_one, &t);
    for (i = 0; i < t.n; i++)
        if ((uint64_t) (uintptr_t) t.ip[i] == pc) {
            from = i;
            break;
        }
    for (i = from; i < t.n; i++) frame_line(i - from, (uint64_t) (uintptr_t) t.ip[i]);
    /* not handled: the default action is back (SA_RESETHAND), and the signal
     * raised here arrives as the handler returns */
    raise(sig);
}

/*
* Function: dsc_fault_init
*
* Description: Sets the report of a segmentation fault (fault_signal) for
*              SIGSEGV and SIGBUS. Again after a library that sets its own
*              (LibreOffice) is started: the last one set is the one the kernel
*              calls. Sets vrt_fatal as VMSRT's report of the program errors it
*              finds.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the report of a segmentation fault)
*   2026-12-11  Bruli       Claude       Also sets vrt_fatal as VMSRT's report of program errors
*
* Copyright: (C) Bruli, 2026
*
*/
void dsc_fault_init(void)
{
    struct sigaction sa;
    mem_fill(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    /* VMSRT's program errors into this program's report as well */
    vrt$set_fatal_handler(vrt_fatal);
}

/*
* Function: stop_process
*
* Description: Ends the process after a fault report with a trap instruction:
*              the system stops it with SIGILL, and keeps a core dump where
*              that is configured.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void stop_process(void)
{
    __builtin_trap();
}
#endif

/*
* Function: fatal_line
*
* Description: One line of a fault report: to the output set with
*              dsc_set_fatal_output, or to the standard error stream when none
*              was set.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Through stderr_line: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void fatal_line(const struct dsc$descriptor *line)
{
    if (g_fatal_out) g_fatal_out(line);
    else stderr_line(line);
}
