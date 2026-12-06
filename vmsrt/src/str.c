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
 * str.c - STR$ string routines on descriptors
 *
 * Dynamic strings (CLASS_D) live in the named zone STR$STRING_ZONE
 * (QUICK_FIT, NX). Results are built in a temporary zone buffer and then
 * stored according to the destination class:
 *   S/Z/SD  copy, blank-pad, truncate (STR$_TRU)
 *   D       reallocate to the exact length
 *   VS      copy up to the maximum length, set current length
 *
 * Why a temporary buffer first: the destination may be one of the sources
 * (STR$APPEND(A, A), STR$PREFIX, STR$CONCAT(A, B, A)). Building the result
 * separately and storing it last gives the OpenVMS semantics for every
 * overlap without special cases, and a failure half-way leaves the
 * destination unchanged.
 *
 * Why dynamic strings sit in a zone of their own: every class D pointer is
 * checked (header and trailer) before it is read, written or freed. A
 * string overrun by the program is reported as LIB$_BADTAGVAL at the next
 * STR$ call that touches it, instead of corrupting the next string.
 */
#include "vrt_int.h"
#include <stdarg.h>

/* dsc$w_length is a word: no string can be longer, whatever the class */
#define STR_MAX 65535u

static unsigned int g_strzone;
static vrt$$once_t g_strzone_once = VRT$ONCE_INIT;

/*
* Function: strzone_init
*
* Description: QUICK_FIT with 64 lists of 16 bytes: most strings are short and
*              change length often; lookaside lists make the frequent
*              reallocations O(1). Created on first use, once per process.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_strzone.
*               Through vrt$$named_zone: changes g_default_once, g_named,
*               g_reg, g_strzone_once and g_zones; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void strzone_init(void)
{
    g_strzone = vrt$$named_zone("STR$STRING_ZONE", LIB$K_VM_QUICK_FIT, 64, 64);
}

/*
* Function: strzone
*
* Description: The zone that STR$ allocates its strings in (dynamic strings and
*              temporary buffers), created on first use.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_strzone_once.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int strzone(void)
{
    vrt$$once(&g_strzone_once, strzone_init);
    return g_strzone;
}

/* ---- temporary buffers ------------------------------------------- */
typedef struct {
    char  *p;
    size_t len;
    size_t cap;
} tbuf;

/*
* Function: tb_init
*
* Description: Makes t an empty temporary buffer with room for cap bytes (at
*              least one), allocated in STR$'s zone. 1, or 0 if there is no
*              memory.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          tbuf *    -               OUT
*       cap        size_t    -               IN
*
* Side effects: Through strzone, vrt$$zalloc: changes g_default_once, g_reg,
*               g_strzone_once and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int tb_init(tbuf *t, size_t cap)
{
    t->len = 0;
    t->cap = cap ? cap : 1;
    t->p = (char *) vrt$$zalloc(strzone(), t->cap);
    return t->p != NULL;
}

/*
* Function: tb_put
*
* Description: Appends the n bytes at s to the temporary buffer t, doubling its
*              room when it is full (O(n) copying in all for STR$CONCAT of many
*              pieces). 1, or 0 if there was no memory (t stays as it was).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          tbuf *    -               IN/OUT
*       s          char *    const           IN
*       n          size_t    -               IN
*
* Side effects: Through strzone, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int tb_put(tbuf *t, const char *s, size_t n)
{
    if (t->len + n > t->cap) {
        size_t nc = t->cap;
        char *np;
        while (nc < t->len + n) nc *= 2;
        np = (char *) vrt$$zalloc(strzone(), nc);
        if (!np) return 0;
        vrt$$move(np, t->p, t->len);
        vrt$$zfree(strzone(), t->p, t->cap);
        t->p = np;
        t->cap = nc;
    }
    vrt$$move(t->p + t->len, s, n);
    t->len += n;
    return 1;
}

/*
* Function: tb_free
*
* Description: Gives the memory of the temporary buffer t back to STR$'s zone.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          tbuf *    -               IN/OUT
*
* Side effects: Through strzone, vrt$$zfree: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void tb_free(tbuf *t)
{
    vrt$$zfree(strzone(), t->p, t->cap);
    t->p = NULL;
}

/*
 * vrt$$zalloc() only returns NULL; the zone status of this thread says why.
 * Damage must not be reported as STR$_INSVIRMEM: a program would retry or
 * free memory, while the real problem is an overrun somewhere else.
 */
/*
* Function: nomem
*
* Description: An allocation failed: out of memory, or VMSRT found a damaged
*              block next to the new one. Report the damage as such, not as a
*              lack of memory.
*
* Parameters:
*
*       None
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
static unsigned int nomem(void)
{
    unsigned int s = vrt$$zstatus();
    if (VRT$OK(s) || s == LIB$_INSVIRMEM || s == LIB$_PAGLIMEXC) return STR$_INSVIRMEM;
    return s;
}

/* ---- descriptor access ------------------------------------------- */

/*
* Function: src_of
*
* Description: The address and the length of the string the source descriptor d
*              describes, into p and n, for every STR$ routine: class S, Z and
*              SD as they are, class D after checking its block in STR$'s zone,
*              a varying string (VS) by its current length, an array (A) as its
*              bytes. STR$_ILLSTRCLA for another class or no descriptor, or the
*              status of the zone check.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       p          char **           const           OUT
*       n          size_t *          -               OUT
*
* Side effects: Through strzone, vrt$$zcheck_len: changes g_default_once, g_reg
*               and g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int src_of(const struct dsc$descriptor *d, const char **p,
                           size_t *n)
{
    if (!d) return STR$_ILLSTRCLA;
    /*
     * A source is read as the 32-bit descriptor its type says it is. It is
     * NOT inspected for the marks of the 64-bit form (MBO = 1, MBMO = -1),
     * as the OpenVMS STR$ facility does, and that is deliberate:
     *
     * On OpenVMS the longword at offset 4 of a 32-bit descriptor is its
     * pointer, so "length 1, longword -1" cannot be a real 32-bit
     * descriptor and the test is sound. On this port the pointer is native
     * and stands at offset 8; offset 4 is four bytes of COMPILER PADDING
     * (descrip.h: that is what lets the positional initialisers
     * { len, dtype, class, ptr } work). What a compiler leaves in padding
     * is not defined, and measured it is whatever the stack held: GCC at
     * -O0 for $DESCRIPTOR_D, clang at -O0 for $DESCRIPTOR_S, GCC at -O1 for
     * an initialiser with variables, and every compiler for a descriptor
     * filled field by field. A one-character string whose padding happened
     * to hold -1 - which is exactly what a 64-bit descriptor leaves in a
     * stack slot it used before - was then read as a 64-bit descriptor:
     * its pointer taken for a length, and eight bytes behind the
     * descriptor for its pointer. (Found by the WOPI server's fuzz tests
     * the day 64-bit descriptors came into use there.)
     *
     * So on this port the FORM IS SAID BY THE ROUTINE THAT IS CALLED, not
     * read out of the descriptor: every STR$ routine takes 32-bit
     * descriptors, and STR$ANALYZE_SDESC_64 below, whose parameter is typed
     * as a 64-bit descriptor, is the one that reads the 64-bit form.
     */
    switch (d->dsc$b_class) {
    case DSC$K_CLASS_D:
        /* a class D source is checked before it is read: reading an overrun
         * string would copy the damage into the result. A class D pointer
         * must therefore come from STR$/LIB$ (on OpenVMS, too, the RTL owns
         * dynamic strings); any other pointer is refused (LIB$_BADBLOADR).
         * Its length must be the size of its block (LIB$_BADBLOSIZ): STR$
         * allocates a class D string with exactly its length, and a longer
         * length would have the read run past the block, where the
         * trailer check does not look. */
        if (d->dsc$a_pointer) {               /* header/trailer/size intact? */
            unsigned int s = vrt$$zcheck_len(strzone(), d->dsc$a_pointer, d->dsc$w_length);
            if (!VRT$OK(s)) return s;
        }
        /* fall through */
    case DSC$K_CLASS_Z:
    case DSC$K_CLASS_S:
    case DSC$K_CLASS_SD:
        *p = d->dsc$a_pointer ? d->dsc$a_pointer : "";
        *n = d->dsc$a_pointer ? d->dsc$w_length : 0;
        return SS$_NORMAL;
    /* a current length larger than the maximum is damage in the caller's
     * buffer; it is clamped so we never read past the declared body */
    case DSC$K_CLASS_VS: {
        const struct dsc$varying *v = (const struct dsc$varying *) d->dsc$a_pointer;
        if (!v) { *p = ""; *n = 0; return SS$_NORMAL; }
        *p = v->dsc$t_body;
        *n = v->dsc$w_curlen <= d->dsc$w_length ? v->dsc$w_curlen : d->dsc$w_length;
        return SS$_NORMAL;
    }
    case DSC$K_CLASS_A: {
        const struct dsc$descriptor_a *a = (const struct dsc$descriptor_a *) d;
        *p = a->dsc$a_pointer ? a->dsc$a_pointer : "";
        *n = a->dsc$l_arsize;
        return SS$_NORMAL;
    }
    default:
        return STR$_ILLSTRCLA;
    }
}

/*
 * Storing follows the destination class, as on OpenVMS: fixed classes are
 * blank-padded or truncated (STR$_TRU is a warning, the copy happened),
 * class D gets exactly n bytes, VS sets its current length. The copies use
 * LIB$MOVC5/vrt$$move, which (like MOVC5 on the VAX) are correct for
 * overlapping ranges: the result may come from the destination itself.
 */
/*
* Function: dst_store
*
* Description: Stores the n bytes at s into the destination d: class D gets a
*              block of exactly n bytes (the same block if the length does not
*              change); a fixed-length string (S, Z, SD) is truncated
*              (STR$_TRU) or padded with blanks; a varying string takes up to
*              its maximum length (STR$_TRU beyond). s may point into d's own
*              storage.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*       s          char *            const           IN
*       n          size_t            -               IN
*
* Side effects: Through strzone, vrt$$zalloc, vrt$$zcheck_len, vrt$$zfree:
*               changes g_default_once, g_reg, g_strzone_once and t_zstatus;
*               may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int dst_store(struct dsc$descriptor *d, const char *s, size_t n)
{
    if (!d) return STR$_ILLSTRCLA;
    switch (d->dsc$b_class) {
    case DSC$K_CLASS_D: {
        char *np = NULL;
        unsigned int z = strzone();
        if (n > STR_MAX) return STR$_STRTOOLON;
        /* the destination's block is checked as a source is (src_of): it
         * is written in place when the length stays, and freed otherwise */
        if (d->dsc$a_pointer) {
            unsigned int s = vrt$$zcheck_len(z, d->dsc$a_pointer, d->dsc$w_length);
            if (!VRT$OK(s)) return s;
        }
        /* same length: reuse the block; otherwise allocate the new one before
         * freeing the old one, so a failed allocation leaves the destination
         * intact */
        if (d->dsc$a_pointer && d->dsc$w_length == n) {
            if (n) vrt$$move(d->dsc$a_pointer, s, n);
            return SS$_NORMAL;
        }
        if (n) {
            np = (char *) vrt$$zalloc(z, n);
            if (!np) return nomem();
            vrt$$move(np, s, n);
        }
        if (d->dsc$a_pointer) vrt$$zfree(z, d->dsc$a_pointer, d->dsc$w_length);
        d->dsc$a_pointer = np;
        d->dsc$w_length = (unsigned short) n;
        return SS$_NORMAL;
    }
    case DSC$K_CLASS_Z:
    case DSC$K_CLASS_S:
    case DSC$K_CLASS_SD: {
        size_t len = d->dsc$w_length, c = n < len ? n : len;
        if (len && !d->dsc$a_pointer) return SS$_ACCVIO;
        /* MOVC5 does copy and blank padding in one call, exactly the class S
         * assignment rule (copy, truncate or pad with blanks) */
        {
            unsigned short sl = (unsigned short) c, dl = (unsigned short) len;
            static const char blank = ' ';
            lib$movc5(&sl, s, &blank, &dl, d->dsc$a_pointer);
        }
        return n > len ? STR$_TRU : SS$_NORMAL;
    }
    case DSC$K_CLASS_VS: {
        struct dsc$varying *v = (struct dsc$varying *) d->dsc$a_pointer;
        size_t c = n < d->dsc$w_length ? n : d->dsc$w_length;
        if (!v) return SS$_ACCVIO;
        if (c) vrt$$move(v->dsc$t_body, s, c);
        v->dsc$w_curlen = (unsigned short) c;
        return n > d->dsc$w_length ? STR$_TRU : SS$_NORMAL;
    }
    default:
        return STR$_ILLSTRCLA;
    }
}

/* the store's own status wins only if it is an error or STR$_TRU; else the
 * operation's warning (e.g. STR$_ILLSTRPOS) is returned */
/*
* Function: store_tb
*
* Description: Stores the temporary buffer t into d and frees it. The status of
*              the store if it failed or truncated (STR$_TRU), otherwise st -
*              so a routine's own warning (STR$_ILLSTRPOS, STR$_NEGSTRLEN) is
*              not lost.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*       t          tbuf *            -               IN/OUT
*       st         unsigned int      -               IN
*
* Side effects: Through dst_store, tb_free: changes g_default_once, g_reg,
*               g_strzone_once and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int store_tb(struct dsc$descriptor *d, tbuf *t, unsigned int st)
{
    unsigned int s = dst_store(d, t->p, t->len);
    tb_free(t);
    if (!VRT$OK(s) || s == STR$_TRU) return s;
    return st;
}

/*
* Function: up1
*
* Description: Upper case of the DEC Multinational Character Set, which the
*              manual names for STR$UPCASE ("converts all characters in the DEC
*              Multinational Character Set"); independent of the C locale, so
*              results do not change with LANG. MCS and ISO Latin-1 place all
*              accented letters alike, except:
*                0xF7  MCS oe ligature -> 0xD7 (OE); in Latin-1 the division sign,
*                      which therefore becomes the multiplication sign, as on OpenVMS;
*                0xF0, 0xFE  reserved in MCS and left alone (Latin-1 eth, thorn);
*                0xFD  MCS y diaeresis -> 0xDD (Y diaeresis); Latin-1 y acute maps to
*                      the same 0xDD.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          int       -               IN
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
static int up1(int c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if ((c >= 0xE0 && c <= 0xEF) || (c >= 0xF1 && c <= 0xFD)) return c - 32;
    return c;
}

/* ================================================================== */
/*
* Function: str$analyze_sdesc
*
* Description: STR$ANALYZE_SDESC: the length and the address of the string that
*              in describes, into len and ptr (each optional). A class D string
*              is checked against STR$'s zone first. SS$_NORMAL, or the failure
*              status of the check (STR$_ILLSTRCLA for a class this port does
*              not read).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       len        unsigned short *  -               OUT
*       ptr        char **           -               OUT
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$analyze_sdesc(const struct dsc$descriptor *in,
                               unsigned short *len, char **ptr)
{
    const char *p;
    size_t n;
    unsigned int s = src_of(in, &p, &n);
    if (!VRT$OK(s)) return s;
    if (len) *len = (unsigned short) (n > STR_MAX ? STR_MAX : n);
    if (ptr) *ptr = (char *) p;
    return SS$_NORMAL;
}

/*
* Function: str$analyze_sdesc_64
*
* Description: STR$ANALYZE_SDESC_64 input-descriptor, integer-length,
*              data-address
*                                   [, descriptor-type]
*
*              The 64-bit counterpart of STR$ANALYZE_SDESC: it turns a 64-bit
*              (DSC64$) descriptor into a plain (address, length) pair. The
*              length is a quadword and the address native - this entry point
*              exists for data past a 32-bit descriptor's 65535-byte length
*              word (an embedded picture, an ink stream, a response body).
*
*              Differences from OpenVMS:
*                - There the routine takes a descriptor of either form and tells them
*                  apart by MBO and MBMO. On this port that test is not sound for a
*                  32-bit descriptor (see src_of above: its offset 4 is padding), so
*                  the input here IS a 64-bit descriptor, and the parameter is typed as
*                  one - a 32-bit descriptor is analysed with STR$ANALYZE_SDESC. The two
*                  marks are still verified: a descriptor without them is refused
*                  (STR$_ILLSTRCLA), so memory that was never made a 64-bit descriptor
*                  is not read as one.
*                - descriptor-type (optional, NULL allowed) therefore always receives 1.
*                - The by-value return is a condition value (SS$_NORMAL, or
*                  STR$_ILLSTRCLA for a class this routine does not read) and nothing is
*                  signalled, like every other STR$ routine here; the length is
*                  delivered only through integer-length.
*
*              Classes read: S, Z and SD - memory the caller manages. A 64-bit
*              class D descriptor is refused: STR$ allocates no 64-bit strings
*              on this port (its strings end at a word), so there is no zone it
*              could check such a string against, and an unchecked "dynamic"
*              string is not accepted as one. A null pointer reads as an empty
*              string, as in STR$ANALYZE_SDESC.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       in         dsc64$descriptor *  const           IN
*       len        uint64_t *          -               OUT
*       ptr        void **             -               OUT
*       dtype      unsigned short *    -               OUT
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
unsigned int str$analyze_sdesc_64(const struct dsc64$descriptor *in,
                                  uint64_t *len, void **ptr,
                                  unsigned short *dtype)
{
    if (!in) return STR$_ILLSTRCLA;
    if (dtype) *dtype = 1;
    if (in->dsc64$w_mbo != 1 || in->dsc64$l_mbmo != -1) return STR$_ILLSTRCLA;
    switch (in->dsc64$b_class) {
    case DSC$K_CLASS_Z:
    case DSC$K_CLASS_S:
    case DSC$K_CLASS_SD:
        break;
    default:
        return STR$_ILLSTRCLA;
    }
    if (len) *len = in->dsc64$pq_pointer ? in->dsc64$q_length : 0;
    if (ptr) *ptr = in->dsc64$pq_pointer ? (void *) in->dsc64$pq_pointer : (void *) "";
    return SS$_NORMAL;
}

/*
* Function: str$get1_dx
*
* Description: STR$GET1_DX: gives the class D string d a new block of len bytes
*              from STR$'s zone, filled with blanks, and frees its old one.
*              SS$_NORMAL; STR$_WRONUMARG without arguments, STR$_ILLSTRCLA for
*              a string that is not class D (only class D owns memory: others
*              are refused, not converted), or the status of the allocation.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       len        unsigned short *  const           IN
*       d          dsc$descriptor *  -               IN/OUT
*
* Side effects: Through strzone, vrt$$zalloc, vrt$$zcheck_len, vrt$$zfree:
*               changes g_default_once, g_reg, g_strzone_once and t_zstatus;
*               may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Old block checked (and its length) first
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$get1_dx(const unsigned short *len, struct dsc$descriptor *d)
{
    unsigned int z = strzone();
    char *np = NULL;
    if (!len || !d) return STR$_WRONUMARG;
    if (d->dsc$b_class != DSC$K_CLASS_D) return STR$_ILLSTRCLA;
    /* the old block is checked before anything is allocated, as STR$FREE1_DX
     * checks it: a damaged string is reported, and not freed */
    if (d->dsc$a_pointer) {
        unsigned int s = vrt$$zcheck_len(z, d->dsc$a_pointer, d->dsc$w_length);
        if (!VRT$OK(s)) return s;
    }
    if (*len) {
        np = (char *) vrt$$zalloc(z, *len);
        if (!np) return nomem();
        vrt$$fill(np, ' ', *len);
    }
    if (d->dsc$a_pointer) vrt$$zfree(z, d->dsc$a_pointer, d->dsc$w_length);
    d->dsc$a_pointer = np;
    d->dsc$w_length = *len;
    return SS$_NORMAL;
}

/*
* Function: str$free1_dx
*
* Description: STR$FREE1_DX: gives the memory of the class D string d back to
*              STR$'s zone and makes it empty. A damaged string is not freed -
*              freeing would hide the damage and could release a neighbour's
*              memory: the status of the zone check is returned instead.
*              STR$_WRONUMARG without a descriptor, STR$_ILLSTRCLA for another
*              class.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*
* Side effects: Through strzone, vrt$$zcheck_len, vrt$$zfree: changes
*               g_default_once, g_reg and g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$free1_dx(struct dsc$descriptor *d)
{
    if (!d) return STR$_WRONUMARG;
    if (d->dsc$b_class != DSC$K_CLASS_D) return STR$_ILLSTRCLA;
    if (d->dsc$a_pointer) {
        /* the size given to the free must be the block's: a string whose
         * length no longer matches is damage, and is reported, not freed */
        unsigned int s = vrt$$zcheck_len(strzone(), d->dsc$a_pointer, d->dsc$w_length);
        if (!VRT$OK(s)) return s;
        vrt$$zfree(strzone(), d->dsc$a_pointer, d->dsc$w_length);
    }
    d->dsc$a_pointer = NULL;
    d->dsc$w_length = 0;
    return SS$_NORMAL;
}

/*
* Function: str$copy_dx
*
* Description: STR$COPY_DX: copies the string source into destination (class D
*              resized to fit; a fixed-length class truncated or padded with
*              blanks, as on OpenVMS). The status of reading the source or of
*              the store.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$copy_dx(struct dsc$descriptor *dst,
                         const struct dsc$descriptor *src)
{
    const char *p;
    size_t n;
    unsigned int s = src_of(src, &p, &n);
    tbuf t;
    if (!VRT$OK(s)) return s;
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: str$copy_r
*
* Description: STR$COPY_R: copies *word_integer_source_length bytes from
*              source_string_address into destination (stored as by
*              STR$COPY_DX).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       len        unsigned short *  const           IN
*       src        void *            const           IN
*
* Side effects: Through store_tb, tb_init, tb_put: changes g_default_once,
*               g_reg, g_strzone_once and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$copy_r(struct dsc$descriptor *dst, const unsigned short *len,
                        const void *src)
{
    tbuf t;
    if (!len || (!src && *len)) return STR$_WRONUMARG;
    if (!tb_init(&t, *len) || !tb_put(&t, (const char *) src, *len))
        return nomem();
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: join
*
* Description: Stores the string a followed by the string b into dst (the work
*              of STR$APPEND and STR$PREFIX). STR$_STRTOOLON if the result
*              would be longer than a string can be; the status of storing it
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int join(struct dsc$descriptor *dst,
                         const struct dsc$descriptor *a,
                         const struct dsc$descriptor *b)
{
    const char *pa, *pb;
    size_t na, nb;
    unsigned int s;
    tbuf t;
    if (!VRT$OK(s = src_of(a, &pa, &na))) return s;
    if (!VRT$OK(s = src_of(b, &pb, &nb))) return s;
    if (na + nb > STR_MAX) return STR$_STRTOOLON;
    if (!tb_init(&t, na + nb) || !tb_put(&t, pa, na) || !tb_put(&t, pb, nb))
        return nomem();
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: str$append
*
* Description: STR$APPEND: appends source to the end of destination.
*              STR$_STRTOOLON if the result would be longer than a string can
*              be; else the status of the store.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*
* Side effects: Through join: changes g_default_once, g_reg, g_strzone_once and
*               t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$append(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    return join(dst, dst, src);
}

/*
* Function: str$prefix
*
* Description: STR$PREFIX: puts source in front of destination. STR$_STRTOOLON
*              if the result would be longer than a string can be; else the
*              status of the store.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*
* Side effects: Through join: changes g_default_once, g_reg, g_strzone_once and
*               t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$prefix(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    return join(dst, src, dst);
}

/*
* Function: str$concat
*
* Description: STR$CONCAT: the sources, one after the other, into destination.
*              The list of sources ends with a NULL pointer (DSC_END): C has no
*              argument count. STR$_STRTOOLON if the result would be too long;
*              else the status of the store.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       ...        ...               -               IN
*
* Side effects: Through src_of, store_tb, tb_free, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$concat(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src, ...)
{
    va_list ap;
    const struct dsc$descriptor *d = src;
    unsigned int s = SS$_NORMAL;
    tbuf t;

    if (!dst || !src) return STR$_WRONUMARG;
    if (!tb_init(&t, 256)) return nomem();
    va_start(ap, src);
    while (d) {
        const char *p;
        size_t n;
        if (!VRT$OK(s = src_of(d, &p, &n))) break;
        if (t.len + n > STR_MAX) { s = STR$_STRTOOLON; break; }
        if (!tb_put(&t, p, n)) { s = nomem(); break; }
        d = va_arg(ap, const struct dsc$descriptor *);
    }
    va_end(ap);
    if (!VRT$OK(s)) { tb_free(&t); return s; }
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
 * Out-of-range positions are clamped and reported with the warning
 * STR$_ILLSTRPOS, as on OpenVMS: the caller gets the overlapping part, not
 * an error.
 */
/*
* Function: extract
*
* Description: substring [start..end] (1-based, inclusive) with VMS position
*              rules
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      long              -               IN
*       end        long              -               IN
*
* Side effects: Through src_of, store_tb, tb_free, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int extract(struct dsc$descriptor *dst,
                            const struct dsc$descriptor *src,
                            long start, long end)
{
    const char *p;
    size_t n;
    unsigned int s = src_of(src, &p, &n), w = SS$_NORMAL;
    tbuf t;
    if (!VRT$OK(s)) return s;
    if (start < 1) { start = 1; w = STR$_ILLSTRPOS; }
    if (end > (long) n) { end = (long) n; w = STR$_ILLSTRPOS; }
    if (!tb_init(&t, 16)) return nomem();
    if (end >= start && !tb_put(&t, p + start - 1, (size_t) (end - start + 1))) {
        tb_free(&t);
        return nomem();
    }
    return store_tb(dst, &t, w);
}

/*
* Function: str$left
*
* Description: STR$LEFT: the characters of source from the first to
*              end_position, into destination (positions as in STR$POS_EXTR).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       end        int *             const           IN
*
* Side effects: Through extract: changes g_default_once, g_reg, g_strzone_once
*               and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$left(struct dsc$descriptor *dst,
                      const struct dsc$descriptor *src, const int *end)
{
    if (!end) return STR$_WRONUMARG;
    return extract(dst, src, 1, *end);
}

/*
* Function: str$right
*
* Description: STR$RIGHT: the characters of source from start_position to the
*              end, into destination (positions as in STR$POS_EXTR).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*
* Side effects: Through extract, src_of: changes g_default_once, g_reg,
*               g_strzone_once and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$right(struct dsc$descriptor *dst,
                       const struct dsc$descriptor *src, const int *start)
{
    const char *p;
    size_t n;
    unsigned int s;
    if (!start) return STR$_WRONUMARG;
    /* The implicit end is the last character of the source. Passing it as
     * the real length (not a "very large" end) keeps extract() from
     * reporting STR$_ILLSTRPOS for an end position the caller never gave:
     * only a start position below 1 yields that status, as on OpenVMS. */
    if (!VRT$OK(s = src_of(src, &p, &n))) return s;
    return extract(dst, src, *start, (long) n);
}

/*
* Function: str$pos_extr
*
* Description: STR$POS_EXTR: the characters of source from start_position to
*              end_position (1-based, inclusive), into destination; a start
*              before 1 or an end beyond the string is clamped with the warning
*              STR$_ILLSTRPOS.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*       end        int *             const           IN
*
* Side effects: Through extract: changes g_default_once, g_reg, g_strzone_once
*               and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$pos_extr(struct dsc$descriptor *dst,
                          const struct dsc$descriptor *src,
                          const int *start, const int *end)
{
    if (!start || !end) return STR$_WRONUMARG;
    return extract(dst, src, *start, *end);
}

/*
* Function: str$len_extr
*
* Description: STR$LEN_EXTR: longword_length characters of source from
*              start_position on, into destination; a negative length gives an
*              empty string and STR$_NEGSTRLEN.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*       len        int *             const           IN
*
* Side effects: Through extract: changes g_default_once, g_reg, g_strzone_once
*               and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$len_extr(struct dsc$descriptor *dst,
                          const struct dsc$descriptor *src,
                          const int *start, const int *len)
{
    if (!start || !len) return STR$_WRONUMARG;
    if (*len < 0) {
        extract(dst, src, 1, 0);
        return STR$_NEGSTRLEN;
    }
    return extract(dst, src, *start, (long) *start + *len - 1);
}

/*
* Function: str$position
*
* Description: STR$POSITION: the 1-based position of the first occurrence of
*              substring in source at or after start_position (default 1), or
*              0. An empty substring is found at the start position.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       sub        dsc$descriptor *  const           IN
*       start      int *             const           IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$position(const struct dsc$descriptor *src,
                 const struct dsc$descriptor *sub, const int *start)
{
    const char *p, *q;
    size_t n, m, i;
    long st = start ? *start : 1;
    if (!VRT$OK(src_of(src, &p, &n)) || !VRT$OK(src_of(sub, &q, &m))) return 0;
    if (st < 1) st = 1;
    if (m == 0) return (int) st;
    for (i = (size_t) st - 1; i + m <= n; i++)
        if (vrt$$bcmp(p + i, q, m) == 0) return (int) (i + 1);
    return 0;
}

/*
* Function: in_set
*
* Description: 1 if the byte c is one of the m bytes at set, else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          int       -               IN
*       set        char *    const           IN
*       m          size_t    -               IN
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
static int in_set(int c, const char *set, size_t m)
{
    return vrt$$bfind(set, c, m) != NULL;
}

/*
* Function: str$find_first_in_set
*
* Description: STR$FIND_FIRST_IN_SET: the 1-based position of the first
*              character of source that is one of the characters of set, or 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       set        dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$find_first_in_set(const struct dsc$descriptor *src,
                          const struct dsc$descriptor *set)
{
    const char *p, *q;
    size_t n, m, i;
    if (!VRT$OK(src_of(src, &p, &n)) || !VRT$OK(src_of(set, &q, &m))) return 0;
    for (i = 0; i < n; i++)
        if (in_set((unsigned char) p[i], q, m)) return (int) (i + 1);
    return 0;
}

/*
* Function: str$find_first_not_in_set
*
* Description: STR$FIND_FIRST_NOT_IN_SET: the 1-based position of the first
*              character of source that is none of the characters of set, or 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       set        dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$find_first_not_in_set(const struct dsc$descriptor *src,
                              const struct dsc$descriptor *set)
{
    const char *p, *q;
    size_t n, m, i;
    if (!VRT$OK(src_of(src, &p, &n)) || !VRT$OK(src_of(set, &q, &m))) return 0;
    for (i = 0; i < n; i++)
        if (!in_set((unsigned char) p[i], q, m)) return (int) (i + 1);
    return 0;
}

/*
* Function: str$upcase
*
* Description: STR$UPCASE: source in upper case (DEC Multinational Character
*              Set, up1), into destination.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$upcase(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    const char *p;
    size_t n, i;
    unsigned int s = src_of(src, &p, &n);
    tbuf t;
    if (!VRT$OK(s)) return s;
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    for (i = 0; i < t.len; i++) t.p[i] = (char) up1((unsigned char) t.p[i]);
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: str$trim
*
* Description: STR$TRIM: source without its trailing blanks and tabs, into
*              destination; the new length into resultant_length if given.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       outlen     unsigned short *  -               OUT
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$trim(struct dsc$descriptor *dst,
                      const struct dsc$descriptor *src, unsigned short *outlen)
{
    const char *p;
    size_t n;
    unsigned int s = src_of(src, &p, &n);
    tbuf t;
    if (!VRT$OK(s)) return s;
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    if (outlen) *outlen = (unsigned short) n;
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: cmp_pad
*
* Description: OpenVMS comparison: the shorter string counts as padded with
*              blanks, so "ABC" equals "ABC " (STR$COMPARE_EQL is the exact
*              comparison)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*       blind      int               -               IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int cmp_pad(const struct dsc$descriptor *a,
                   const struct dsc$descriptor *b, int blind)
{
    const char *p, *q;
    size_t n, m, i, mx;
    if (!VRT$OK(src_of(a, &p, &n)) || !VRT$OK(src_of(b, &q, &m))) return 0;
    mx = n > m ? n : m;
    for (i = 0; i < mx; i++) {
        int x = i < n ? (unsigned char) p[i] : ' ';
        int y = i < m ? (unsigned char) q[i] : ' ';
        if (blind) { x = up1(x); y = up1(y); }
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

/*
* Function: str$compare
*
* Description: STR$COMPARE: -1, 0 or 1 as string1 is less than, equal to or
*              greater than string2, the shorter one taken as padded with
*              blanks.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through cmp_pad: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$compare(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    return cmp_pad(a, b, 0);
}

/*
* Function: str$case_blind_compare
*
* Description: STR$CASE_BLIND_COMPARE: as STR$COMPARE, with upper and lower
*              case taken as the same.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through cmp_pad: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$case_blind_compare(const struct dsc$descriptor *a,
                           const struct dsc$descriptor *b)
{
    return cmp_pad(a, b, 1);
}

/*
* Function: str$compare_eql
*
* Description: STR$COMPARE_EQL: 0 if string1 and string2 have the same length
*              and the same bytes, else 1 (no padding: the lengths count).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int str$compare_eql(const struct dsc$descriptor *a,
                    const struct dsc$descriptor *b)
{
    const char *p, *q;
    size_t n, m;
    if (!VRT$OK(src_of(a, &p, &n)) || !VRT$OK(src_of(b, &q, &m))) return 1;
    return (n == m && vrt$$bcmp(p, q, n) == 0) ? 0 : 1;
}

/*
* Function: str$dupl_char
*
* Description: STR$DUPL_CHAR: repetition_count (default 1) copies of
*              ascii_character (default a blank) into destination; a negative
*              count gives an empty string and the warning STR$_NEGSTRLEN.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       count      int *             const           IN
*       ch         char *            const           IN
*
* Side effects: Through store_tb, tb_init: changes g_default_once, g_reg,
*               g_strzone_once and t_zstatus; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$dupl_char(struct dsc$descriptor *dst, const int *count,
                           const char *ch)
{
    long n = count ? *count : 1;
    char c = ch ? *ch : ' ';
    unsigned int w = SS$_NORMAL;
    tbuf t;
    if (n < 0) { n = 0; w = STR$_NEGSTRLEN; }
    if (n > (long) STR_MAX) return STR$_STRTOOLON;
    if (!tb_init(&t, (size_t) n)) return nomem();
    vrt$$fill(t.p, (unsigned char) c, (size_t) n);
    t.len = (size_t) n;
    return store_tb(dst, &t, w);
}

/*
* Function: str$replace
*
* Description: STR$REPLACE: source with its characters from start_position to
*              end_position (1-based, inclusive) replaced by replacement, into
*              destination; positions outside the string are clamped with the
*              warning STR$_ILLSTRPOS.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*       end        int *             const           IN
*       rep        dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_free, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$replace(struct dsc$descriptor *dst,
                         const struct dsc$descriptor *src,
                         const int *start, const int *end,
                         const struct dsc$descriptor *rep)
{
    const char *p, *r;
    size_t n, m;
    long st, en;
    unsigned int s, w = SS$_NORMAL;
    tbuf t;
    if (!start || !end) return STR$_WRONUMARG;
    if (!VRT$OK(s = src_of(src, &p, &n))) return s;
    if (!VRT$OK(s = src_of(rep, &r, &m))) return s;
    st = *start;
    en = *end;
    if (st < 1) { st = 1; w = STR$_ILLSTRPOS; }
    if (en > (long) n) { en = (long) n; w = STR$_ILLSTRPOS; }
    if (en < st - 1) en = st - 1;
    if (!tb_init(&t, n + m) ||
        !tb_put(&t, p, (size_t) (st - 1 > (long) n ? (long) n : st - 1)) ||
        !tb_put(&t, r, m) ||
        ((size_t) en < n && !tb_put(&t, p + en, n - (size_t) en)))
        return nomem();
    if (t.len > STR_MAX) { tb_free(&t); return STR$_STRTOOLON; }
    return store_tb(dst, &t, w);
}

/*
* Function: str$element
*
* Description: STR$ELEMENT: element element_number (0-based) of source, the
*              elements separated by the one-character delimiter, into
*              destination. STR$_INVDELIM for a delimiter of another length,
*              STR$_NOELEM when there is no such element.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       num        int *             const           IN
*       delim      dsc$descriptor *  const           IN
*       src        dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$element(struct dsc$descriptor *dst, const int *num,
                         const struct dsc$descriptor *delim,
                         const struct dsc$descriptor *src)
{
    const char *p, *dl;
    size_t n, m, i, from = 0;
    long want, idx = 0;
    unsigned int s;
    tbuf t;
    if (!num) return STR$_WRONUMARG;
    if (!VRT$OK(s = src_of(delim, &dl, &m))) return s;
    if (m != 1) return STR$_INVDELIM;
    if (!VRT$OK(s = src_of(src, &p, &n))) return s;
    want = *num;
    if (want < 0) return STR$_NOELEM;
    for (i = 0; i <= n; i++) {
        if (i == n || p[i] == dl[0]) {
            if (idx == want) {
                if (!tb_init(&t, i - from + 1) || !tb_put(&t, p + from, i - from))
                    return nomem();
                return store_tb(dst, &t, SS$_NORMAL);
            }
            idx++;
            from = i + 1;
        }
    }
    return STR$_NOELEM;
}

/*
* Function: str$translate
*
* Description: STR$TRANSLATE: source with every character that occurs in match
*              replaced by the character at the same place in translation (a
*              blank where translation is shorter), into destination.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       tr         dsc$descriptor *  const           IN
*       match      dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_reg, g_strzone_once and t_zstatus; may end
*               the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$translate(struct dsc$descriptor *dst,
                           const struct dsc$descriptor *src,
                           const struct dsc$descriptor *tr,
                           const struct dsc$descriptor *match)
{
    const char *p, *tp, *mp;
    size_t n, tn, mn, i;
    unsigned int s;
    tbuf t;
    if (!VRT$OK(s = src_of(src, &p, &n))) return s;
    if (!VRT$OK(s = src_of(tr, &tp, &tn))) return s;
    if (!VRT$OK(s = src_of(match, &mp, &mn))) return s;
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    for (i = 0; i < n; i++) {
        const char *hit = (const char *) vrt$$bfind(mp, (unsigned char) p[i], mn);
        if (hit) {
            size_t k = (size_t) (hit - mp);
            t.p[i] = k < tn ? tp[k] : ' ';
        }
    }
    return store_tb(dst, &t, SS$_NORMAL);
}

/*
* Function: wild
*
* Description: STR$MATCH_WILD: '*' any sequence, '%' one character. Iterative
*              with one backtrack point (the last '*'): linear in practice and
*              no recursion, so a hostile pattern cannot exhaust the stack.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          char *    const           IN
*       cn         size_t    -               IN
*       p          char *    const           IN
*       pn         size_t    -               IN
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
static int wild(const char *c, size_t cn, const char *p, size_t pn)
{
    size_t ci = 0, pi = 0, star_p = (size_t) -1, star_c = 0;
    while (ci < cn) {
        if (pi < pn && (p[pi] == '%' || p[pi] == c[ci])) { ci++; pi++; }
        else if (pi < pn && p[pi] == '*') { star_p = pi++; star_c = ci; }
        else if (star_p != (size_t) -1) { pi = star_p + 1; ci = ++star_c; }
        else return 0;
    }
    while (pi < pn && p[pi] == '*') pi++;
    return pi == pn;
}

/*
* Function: str$match_wild
*
* Description: STR$MATCH_WILD: STR$_MATCH if candidate matches pattern ('*' any
*              sequence of characters, '%' one character), else STR$_NOMATCH.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       cand       dsc$descriptor *  const           IN
*       pat        dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_reg and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$match_wild(const struct dsc$descriptor *cand,
                            const struct dsc$descriptor *pat)
{
    const char *c, *p;
    size_t cn, pn;
    unsigned int s;
    if (!VRT$OK(s = src_of(cand, &c, &cn))) return s;
    if (!VRT$OK(s = src_of(pat, &p, &pn))) return s;
    return wild(c, cn, p, pn) ? STR$_MATCH : STR$_NOMATCH;
}

VRT$UPPER(str$analyze_sdesc,         STR$ANALYZE_SDESC);
VRT$UPPER(str$analyze_sdesc_64,      STR$ANALYZE_SDESC_64);
VRT$UPPER(str$get1_dx,               STR$GET1_DX);
VRT$UPPER(str$free1_dx,              STR$FREE1_DX);
VRT$UPPER(str$copy_dx,               STR$COPY_DX);
VRT$UPPER(str$copy_r,                STR$COPY_R);
VRT$UPPER(str$append,                STR$APPEND);
VRT$UPPER(str$prefix,                STR$PREFIX);
VRT$UPPER(str$concat,                STR$CONCAT);
VRT$UPPER(str$left,                  STR$LEFT);
VRT$UPPER(str$right,                 STR$RIGHT);
VRT$UPPER(str$pos_extr,              STR$POS_EXTR);
VRT$UPPER(str$len_extr,              STR$LEN_EXTR);
VRT$UPPER(str$position,              STR$POSITION);
VRT$UPPER(str$find_first_in_set,     STR$FIND_FIRST_IN_SET);
VRT$UPPER(str$find_first_not_in_set, STR$FIND_FIRST_NOT_IN_SET);
VRT$UPPER(str$upcase,                STR$UPCASE);
VRT$UPPER(str$trim,                  STR$TRIM);
VRT$UPPER(str$compare,               STR$COMPARE);
VRT$UPPER(str$compare_eql,           STR$COMPARE_EQL);
VRT$UPPER(str$case_blind_compare,    STR$CASE_BLIND_COMPARE);
VRT$UPPER(str$dupl_char,             STR$DUPL_CHAR);
VRT$UPPER(str$replace,               STR$REPLACE);
VRT$UPPER(str$element,               STR$ELEMENT);
VRT$UPPER(str$translate,             STR$TRANSLATE);
VRT$UPPER(str$match_wild,            STR$MATCH_WILD);
