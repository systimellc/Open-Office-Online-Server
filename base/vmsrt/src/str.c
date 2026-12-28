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
*               Through vrt$$named_zone: changes g_default_once,
*               g_fatal_entered, g_named, g_reg, g_strzone_once and g_zones;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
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
*   Date        Designer    Coder        What was changed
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
*               g_strzone_once and t_zstatus; writes files, pipes or devices;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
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
*               g_default_once, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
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
*               g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       One exit
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int nomem(void)
{
    unsigned int s = vrt$$zstatus();
    return (VRT$OK(s) || s == LIB$_INSVIRMEM || s == LIB$_PAGLIMEXC) ? STR$_INSVIRMEM : s;
}

/* ---- varying strings (class VS) ---------------------------------- */

/*
 * A varying string is a word with the current length and, behind it, the
 * text (descrip.h, struct dsc$varying); its descriptor points at the word
 * and carries the maximum. Nothing says that the word stands at an even
 * address: a VARYING field of a record - a BASIC MAP, a Pascal record -
 * begins where the fields before it end. STR$ therefore reads and writes
 * the word as its two bytes (vs_curlen, vs_set_curlen) and takes the text
 * at its offset in the structure (VS_BODY). It never uses a pointer to
 * the structure: a member access through one is a word access at an
 * address that need not be a word's, which C does not define and an
 * Alpha or Itanium traps on.
 *
 * The two bytes are in the byte order of this machine - the order the
 * program that declared the string reads and writes its length in.
 */
#define VS_BODY offsetof(struct dsc$varying, dsc$t_body)

/*
* Function: vs_curlen
*
* Description: The current length of the varying string at vs, which is the
*              address its descriptor holds and need not be even.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       vs         char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the length word of a varying string, read as two bytes
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned short vs_curlen(const char *vs)
{
    unsigned short n;
    vrt$$move(&n, vs, sizeof n);
    return n;
}

/*
* Function: vs_set_curlen
*
* Description: Sets the current length of the varying string at vs to n. The
*              caller has seen to it that n is not beyond the maximum in the
*              string's descriptor.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       vs         char *          -               IN/OUT
*       n          unsigned short  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the length word of a varying string, written as two bytes
*
* Copyright: (C) Bruli, 2026
*
*/
static void vs_set_curlen(char *vs, unsigned short n)
{
    vrt$$move(vs, &n, sizeof n);
}

/* ---- descriptor access ------------------------------------------- */

/*
 * WHAT A STRING DESCRIPTOR MUST BE, AND WHAT HAPPENS WHEN IT IS NOT.
 *
 * Every string the STR$ routines are given is checked before it is read
 * or written, by str_check below. A descriptor that does not pass is not
 * an error of the data: it is an error of the PROGRAM - a descriptor
 * filled wrongly, a string freed twice, memory written over - and no
 * status would make the result right. It ends the process with a report
 * (vrt$$fatal, fatal.c), where it is found, so that the call stack and
 * the dump show the code to be fixed. On OpenVMS these conditions are
 * signalled; with no handler the image ends with a traceback.
 *
 * What passes, by the OpenVMS RTL String Manipulation (STR$) Manual, which
 * names the classes the STR$ routines read and write and their rules:
 *   - the data type text (DSC$K_DTYPE_T); a varying string also
 *     DSC$K_DTYPE_VT, the type the calling standard gives it;
 *   - class Z, S and SD: a pointer, or none with the length 0 (the empty
 *     string), and a string that does not reach past the end of the
 *     address space;
 *   - class D: no pointer and the length 0, or a block of STR$'s zone that
 *     is intact (header and trailer) and has exactly the descriptor's
 *     length - a longer length would let a read run past the block, where
 *     its trailer check does not look;
 *   - class VS: a pointer to the length word, and a current length that is
 *     not above the maximum (the manual: it must not exceed it);
 *   - class A, as a source: one dimension, elements of one byte (the
 *     manual's rule for an array that is a string).
 * Class NCA (a source or a destination) and class A as a destination are
 * string classes of OpenVMS that VMSRT does not have yet: they end the
 * process as well, with a report that says so (SS$_UNSUPPORTED) - such a
 * program cannot run right on VMSRT, and is to be found at once.
 *
 * vrt$str_check gives the same answer as a status, without ending the
 * process, to a program that checks its descriptors itself.
 */

/*
* Function: str_check
*
* Description: Whether d is a string the STR$ routines read (see above), and if
*              it is, the address and the length of its characters, into p and
*              n: class S, Z and SD as they are, class D after checking its
*              block in STR$'s zone, a varying string by its current length, an
*              array as its bytes. SS$_NORMAL, or the condition that says what
*              is wrong, and in why a sentence for the report. Never ends the
*              process itself. reading is 0 for a destination: a varying
*              string's current length is then not looked at - it is about to
*              be written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       reading    int               -               IN
*       p          char **           const           OUT
*       n          size_t *          -               OUT
*       why        char **           const           OUT
*
* Side effects: Through strzone, vrt$$zcheck_len: changes g_default_once, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*   2026-12-11  Bruli       Claude       A varying string's length word is read as two bytes: it need not be aligned
*   2026-12-11  Bruli       Claude       One exit: the status in a variable, the classes end at the switch
*   2026-12-11  Bruli       Claude       The check of every string (was src_of), apart from its failure; type and pointer checked
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int str_check(const struct dsc$descriptor *d, int reading, const char **p, size_t *n,
                              const char **why)
{
    unsigned int s = SS$_NORMAL;
    *p = "";
    *n = 0;
    *why = "";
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
    if (!d) {
        s = SS$_ACCVIO;
        *why = "no descriptor: the pointer to it is NULL";
    } else if (d->dsc$b_dtype != DSC$K_DTYPE_T &&
               !(d->dsc$b_class == DSC$K_CLASS_VS && d->dsc$b_dtype == DSC$K_DTYPE_VT)) {
        s = LIB$_INVSTRDES;
        *why = "the data type is not text (DSC$K_DTYPE_T; for a varying string also DSC$K_DTYPE_VT)";
    } else {
        switch (d->dsc$b_class) {
        case DSC$K_CLASS_D:
            /* a class D pointer must come from STR$/LIB$ (on OpenVMS, too,
             * the RTL owns dynamic strings) and its length must be the size
             * of its block: STR$ allocates a class D string with exactly
             * its length. Checked before it is read: reading a string that
             * was written over would copy the damage into the result. */
            if (d->dsc$a_pointer) {
                s = vrt$$zcheck_len(strzone(), d->dsc$a_pointer, d->dsc$w_length);
                if (s == LIB$_BADBLOADR) *why = "a dynamic string whose pointer is no block of STR$'s";
                else if (s == LIB$_BADBLOSIZ) *why = "a dynamic string whose length is not the size of its block";
                else if (!VRT$OK(s)) *why = "a dynamic string whose block is damaged";
            } else if (d->dsc$w_length) {
                s = SS$_ACCVIO;
                *why = "a length without a pointer";
            }
            if (VRT$OK(s) && d->dsc$a_pointer) {
                *p = d->dsc$a_pointer;
                *n = d->dsc$w_length;
            }
            break;
        case DSC$K_CLASS_Z:
        case DSC$K_CLASS_S:
        case DSC$K_CLASS_SD:
            if (!d->dsc$a_pointer && d->dsc$w_length) {
                s = SS$_ACCVIO;
                *why = "a length without a pointer";
            } else if ((uintptr_t) d->dsc$a_pointer + d->dsc$w_length < (uintptr_t) d->dsc$a_pointer) {
                s = SS$_ACCVIO;
                *why = "a string that would reach past the end of the address space";
            } else if (d->dsc$a_pointer) {
                *p = d->dsc$a_pointer;
                *n = d->dsc$w_length;
            }
            break;
        case DSC$K_CLASS_VS: {
            /* the pointer is the length word's address, the characters
             * follow it; the word is not aligned (vs_curlen) */
            const char *vs = d->dsc$a_pointer;
            if (!vs) {
                s = SS$_ACCVIO;
                *why = "a varying string without its length word: the pointer is NULL";
            } else if ((uintptr_t) vs + VS_BODY + d->dsc$w_length < (uintptr_t) vs) {
                s = SS$_ACCVIO;
                *why = "a varying string that would reach past the end of the address space";
            } else if (reading && vs_curlen(vs) > d->dsc$w_length) {
                /* the current length counts only where the string is read:
                 * a destination's is written, and a record that was never
                 * written is a destination like any other */
                s = LIB$_INVSTRDES;
                *why = "a varying string whose current length is above its maximum";
            } else {
                *p = vs + VS_BODY;
                *n = vs_curlen(vs);
            }
            break;
        }
        case DSC$K_CLASS_A: {
            const struct dsc$descriptor_a *a = (const struct dsc$descriptor_a *) d;
            if (a->dsc$b_dimct != 1 || a->dsc$w_length != 1) {
                s = LIB$_INVSTRDES;
                *why = "an array that is to be a string has one dimension and elements of one byte";
            } else if (!a->dsc$a_pointer && a->dsc$l_arsize) {
                s = SS$_ACCVIO;
                *why = "an array with a size and without a pointer";
            } else if ((uintptr_t) a->dsc$a_pointer + a->dsc$l_arsize < (uintptr_t) a->dsc$a_pointer) {
                s = SS$_ACCVIO;
                *why = "an array that would reach past the end of the address space";
            } else if (a->dsc$a_pointer) {
                *p = a->dsc$a_pointer;
                *n = a->dsc$l_arsize;
            }
            break;
        }
        case DSC$K_CLASS_NCA:
            s = SS$_UNSUPPORTED;
            *why = "class NCA: a string class of OpenVMS that VMSRT does not read yet";
            break;
        default:
            s = STR$_ILLSTRCLA;
            *why = "the class is no string class";
        }
    }
    return s;
}

/*
* Function: src_of
*
* Description: The address and the length of the string the source descriptor d
*              describes, into p and n, for the STR$ routine named routine. A
*              descriptor that does not pass str_check is a program error: it
*              ends the process (vrt$$fatal), so this function returns only
*              with a string that was read.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       d          dsc$descriptor *  const           IN
*       p          char **           const           OUT
*       n          size_t *          -               OUT
*
* Side effects: Through str_check, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the reader of every source; what is not a string ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static void src_of(const char *routine, const struct dsc$descriptor *d, const char **p, size_t *n)
{
    const char *why;
    unsigned int s = str_check(d, 1, p, n, &why);
    if (!VRT$OK(s)) vrt$$fatal(routine, s, why, d, 32);
}

/*
* Function: dst_check
*
* Description: Whether the destination d of the STR$ routine named routine is a
*              string STR$ can write: the checks of a source (str_check),
*              except a varying string's current length, which is written, not
*              read; and none of the array classes, which VMSRT does not write
*              yet. What does not pass ends the process (vrt$$fatal).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       d          dsc$descriptor *  const           IN
*
* Side effects: Through str_check, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the check of every destination; what is not a string ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static void dst_check(const char *routine, const struct dsc$descriptor *d)
{
    const char *p, *why;
    size_t n;
    unsigned int s;
    if (d && (d->dsc$b_class == DSC$K_CLASS_A || d->dsc$b_class == DSC$K_CLASS_NCA))
        vrt$$fatal(routine, SS$_UNSUPPORTED, "an array as the destination: a string class of OpenVMS that VMSRT "
                   "does not write yet", d, 32);
    s = str_check(d, 0, &p, &n, &why);
    if (!VRT$OK(s)) vrt$$fatal(routine, s, why, d, 32);
}

/*
* Function: vrt$str_check
*
* Description: VRT$STR_CHECK: whether the STR$ routines can read the string d
*              describes - SS$_NORMAL, or the condition they would end the
*              process with (str_check). Ends the process never: for a program
*              that checks its descriptors itself and reports a bad one in its
*              own way (the WOPI server's dsc_ok).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*
* Side effects: Through str_check: changes g_default_once, g_reg and
*               g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the check of a string as a status, for a program that reports in its own way
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$str_check(const struct dsc$descriptor *d)
{
    const char *p, *why;
    size_t n;
    return str_check(d, 1, &p, &n, &why);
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
*              storage. routine names the STR$ routine: a destination that is
*              no string STR$ writes ends the process (dst_check), so the
*              statuses are those of the data - STR$_TRU, STR$_STRTOOLON, no
*              memory.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       d          dsc$descriptor *  -               IN/OUT
*       s          char *            const           IN
*       n          size_t            -               IN
*
* Side effects: Through dst_check, strzone, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*   2026-12-11  Bruli       Claude       A varying string's length word is written as two bytes: it need not be aligned
*   2026-12-11  Bruli       Claude       One exit for what is stored; the early returns left are failures
*   2026-12-11  Bruli       Claude       The destination checked by dst_check: what is no string ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int dst_store(const char *routine, struct dsc$descriptor *d, const char *s, size_t n)
{
    unsigned int st = SS$_NORMAL;
    /* the destination is checked as a source is: its block is written in
     * place when the length stays, and freed otherwise - neither may happen
     * to a block that is not STR$'s or is damaged. What does not pass ends
     * the process; what is left here are the classes STR$ writes. */
    dst_check(routine, d);
    switch (d->dsc$b_class) {
    case DSC$K_CLASS_D: {
        char *np = NULL;
        unsigned int z = strzone();
        if (n > STR_MAX) return STR$_STRTOOLON;
        /* same length: reuse the block; otherwise allocate the new one before
         * freeing the old one, so a failed allocation leaves the destination
         * intact */
        if (d->dsc$a_pointer && d->dsc$w_length == n) {
            if (n) vrt$$move(d->dsc$a_pointer, s, n);
        } else {
            if (n) {
                np = (char *) vrt$$zalloc(z, n);
                if (!np) return nomem();
                vrt$$move(np, s, n);
            }
            if (d->dsc$a_pointer) vrt$$zfree(z, d->dsc$a_pointer, d->dsc$w_length);
            d->dsc$a_pointer = np;
            d->dsc$w_length = (unsigned short) n;
        }
        st = SS$_NORMAL;
        break;
    }
    case DSC$K_CLASS_VS: {
        char *vs = d->dsc$a_pointer;             /* the length word; not aligned (vs_curlen) */
        size_t c = n < d->dsc$w_length ? n : d->dsc$w_length;
        if (c) vrt$$move(vs + VS_BODY, s, c);
        vs_set_curlen(vs, (unsigned short) c);
        if (n > d->dsc$w_length) st = STR$_TRU;
        break;
    }
    default: {
        /* Z, S and SD: dst_check let no other class through */
        size_t len = d->dsc$w_length, c = n < len ? n : len;
        /* MOVC5 does copy and blank padding in one call, exactly the class S
         * assignment rule (copy, truncate or pad with blanks) */
        {
            unsigned short sl = (unsigned short) c, dl = (unsigned short) len;
            static const char blank = ' ';
            lib$movc5(&sl, s, &blank, &dl, d->dsc$a_pointer);
        }
        if (n > len) st = STR$_TRU;
        break;
    }
    }
    return st;
}

/* the store's own status wins only if it is an error or STR$_TRU; else the
 * operation's alternate success (e.g. STR$_ILLSTRPOS) is returned */
/*
* Function: store_tb
*
* Description: Stores the temporary buffer t into d and frees it. The status of
*              the store if it failed or truncated (STR$_TRU), otherwise st -
*              so a routine's own alternate success (STR$_ILLSTRPOS,
*              STR$_ILLSTRSPE, STR$_NEGSTRLEN) is not lost.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       d          dsc$descriptor *  -               IN/OUT
*       t          tbuf *            -               IN/OUT
*       st         unsigned int      -               IN
*
* Side effects: Through dst_store, tb_free: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       One exit
*   2026-12-11  Bruli       Claude       Hands the routine name on to dst_store, for the report of a bad destination
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int store_tb(const char *routine, struct dsc$descriptor *d, tbuf *t, unsigned int st)
{
    unsigned int s = dst_store(routine, d, t->p, t->len);
    tb_free(t);
    /* what the store says comes first - its failure, or that it cut the
     * string; otherwise the status the caller brought */
    return (!VRT$OK(s) || s == STR$_TRU) ? s : st;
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       One exit
*
* Copyright: (C) Bruli, 2026
*
*/
static int up1(int c)
{
    int lower = (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xEF) || (c >= 0xF1 && c <= 0xFD);
    return lower ? c - 32 : c;
}

/* ================================================================== */
/*
* Function: str$analyze_sdesc
*
* Description: STR$ANALYZE_SDESC: the length and the address of the string that
*              in describes, into len and ptr (each optional). A class D string
*              is checked against STR$'s zone first. SS$_NORMAL: a descriptor
*              STR$ does not read ends the process (src_of).
*
*              Difference from OpenVMS: there the function value is the length,
*              and an illegal class is signalled. Here it is a condition value,
*              and the callers test it - this is the routine a program asks
*              whether a descriptor can be read at all (README, "Differences
*              from OpenVMS").
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       len        unsigned short *  -               OUT
*       ptr        char **           -               OUT
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       What STR$ cannot read ends the process (src_of)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$analyze_sdesc(const struct dsc$descriptor *in,
                               unsigned short *len, char **ptr)
{
    const char *p;
    size_t n;
    src_of("STR$ANALYZE_SDESC", in, &p, &n);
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
*                - The by-value return is a condition value, always SS$_NORMAL: a
*                  descriptor this routine does not read ends the process (see "what a
*                  string descriptor must be"); the length is delivered only through
*                  integer-length.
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
* Side effects: Through vrt$$fatal: changes g_fatal_entered; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       What is no 64-bit string descriptor ends the process; type and pointer checked
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$analyze_sdesc_64(const struct dsc64$descriptor *in,
                                  uint64_t *len, void **ptr,
                                  unsigned short *dtype)
{
    static const char k_rtn[] = "STR$ANALYZE_SDESC_64";
    if (!in) vrt$$fatal(k_rtn, SS$_ACCVIO, "no descriptor: the pointer to it is NULL", in, 64);
    if (dtype) *dtype = 1;
    /* What is no 64-bit string descriptor ends the process (see "what a
     * string descriptor must be", above): the two marks first - without
     * them the structure is no 64-bit descriptor, and its other fields are
     * not read -, then the class (S, Z, SD: STR$ allocates no 64-bit
     * dynamic strings on this port, so there is no zone a class D one
     * could be checked against), the data type, and a pointer for the
     * length. */
    if (in->dsc64$w_mbo != 1 || in->dsc64$l_mbmo != -1)
        vrt$$fatal(k_rtn, LIB$_INVSTRDES, "no 64-bit descriptor: MBO is not 1 or MBMO not -1", in, 64);
    if (in->dsc64$b_class != DSC$K_CLASS_Z && in->dsc64$b_class != DSC$K_CLASS_S &&
        in->dsc64$b_class != DSC$K_CLASS_SD)
        vrt$$fatal(k_rtn, STR$_ILLSTRCLA, "the class is not S, Z or SD, the classes of a 64-bit string here", in, 64);
    if (in->dsc64$b_dtype != DSC$K_DTYPE_T)
        vrt$$fatal(k_rtn, LIB$_INVSTRDES, "the data type is not text (DSC$K_DTYPE_T)", in, 64);
    if (!in->dsc64$pq_pointer && in->dsc64$q_length)
        vrt$$fatal(k_rtn, SS$_ACCVIO, "a length without a pointer", in, 64);
    if (in->dsc64$q_length && in->dsc64$q_length - 1 > (uint64_t) (UINTPTR_MAX - (uintptr_t) in->dsc64$pq_pointer))
        vrt$$fatal(k_rtn, SS$_ACCVIO, "a string that would reach past the end of the address space", in, 64);
    if (len) *len = in->dsc64$q_length;
    if (ptr) *ptr = in->dsc64$pq_pointer ? (void *) in->dsc64$pq_pointer : (void *) "";
    return SS$_NORMAL;
}

/*
* Function: dyn_check
*
* Description: Whether d, given to the STR$ routine named routine, is a dynamic
*              string (class D) STR$ can read - the only class STR$GET1_DX and
*              STR$FREE1_DX take. What is not ends the process (vrt$$fatal,
*              src_of): a block that is damaged or is not STR$'s is neither
*              freed nor replaced.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       d          dsc$descriptor *  const           IN
*
* Side effects: Through src_of, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the check of the string STR$GET1_DX and STR$FREE1_DX are given
*
* Copyright: (C) Bruli, 2026
*
*/
static void dyn_check(const char *routine, const struct dsc$descriptor *d)
{
    const char *p;
    size_t n;
    if (d && d->dsc$b_class != DSC$K_CLASS_D)
        vrt$$fatal(routine, STR$_ILLSTRCLA, "not a dynamic string (class D), the only class this routine takes", d, 32);
    src_of(routine, d, &p, &n);
}

/*
* Function: str$get1_dx
*
* Description: STR$GET1_DX: gives the class D string d a new block of len bytes
*              from STR$'s zone, filled with blanks, and frees its old one.
*              SS$_NORMAL, or the status of the allocation. A missing argument,
*              or a descriptor that is no class D string of STR$'s (only class
*              D owns memory: others are not converted), ends the process
*              (dyn_check).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       len        unsigned short *  const           IN
*       d          dsc$descriptor *  -               IN/OUT
*
* Side effects: Through dyn_check, strzone, vrt$$fatal, vrt$$zalloc,
*               vrt$$zfree: changes g_default_once, g_fatal_entered, g_reg,
*               g_strzone_once and t_zstatus; writes files, pipes or devices;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Old block checked (and its length) first
*   2026-12-11  Bruli       Claude       A missing length or a descriptor that is no STR$ string ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$get1_dx(const unsigned short *len, struct dsc$descriptor *d)
{
    unsigned int z = strzone();
    char *np = NULL;
    if (!len) vrt$$fatal("STR$GET1_DX", STR$_WRONUMARG, "the length is missing", NULL, 0);
    /* the old block is checked before anything is allocated, as STR$FREE1_DX
     * checks it: a damaged string ends the process, and is not freed */
    dyn_check("STR$GET1_DX", d);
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
*              memory: like a descriptor that is no class D string of STR$'s,
*              it ends the process (dyn_check).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*
* Side effects: Through dyn_check, strzone, vrt$$zfree: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Class D length checked against its block
*   2026-12-11  Bruli       Claude       A descriptor that is no dynamic STR$ string ends the process; it is not freed
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$free1_dx(struct dsc$descriptor *d)
{
    /* the size given to the free must be the block's: a string whose
     * length no longer matches is damage - it ends the process, and is not
     * freed */
    dyn_check("STR$FREE1_DX", d);
    if (d->dsc$a_pointer) vrt$$zfree(strzone(), d->dsc$a_pointer, d->dsc$w_length);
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
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$copy_dx(struct dsc$descriptor *dst,
                         const struct dsc$descriptor *src)
{
    const char *p;
    size_t n;
    tbuf t;
    src_of("STR$COPY_DX", src, &p, &n);
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    return store_tb("STR$COPY_DX", dst, &t, SS$_NORMAL);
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
* Side effects: Through store_tb, tb_init, tb_put, vrt$$fatal: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A missing length or address ends the process (STR$_WRONUMARG)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$copy_r(struct dsc$descriptor *dst, const unsigned short *len,
                        const void *src)
{
    tbuf t;
    if (!len || (!src && *len)) vrt$$fatal("STR$COPY_R", STR$_WRONUMARG, "the length is missing, or the address of the characters", NULL, 0);
    if (!tb_init(&t, *len) || !tb_put(&t, (const char *) src, *len))
        return nomem();
    return store_tb("STR$COPY_R", dst, &t, SS$_NORMAL);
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
*       routine    char *            const           IN
*       dst        dsc$descriptor *  -               IN/OUT
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Names the routine to src_of and store_tb: a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int join(const char *routine, struct dsc$descriptor *dst,
                         const struct dsc$descriptor *a,
                         const struct dsc$descriptor *b)
{
    const char *pa, *pb;
    size_t na, nb;
    tbuf t;
    src_of(routine, a, &pa, &na);
    src_of(routine, b, &pb, &nb);
    if (na + nb > STR_MAX) return STR$_STRTOOLON;
    if (!tb_init(&t, na + nb) || !tb_put(&t, pa, na) || !tb_put(&t, pb, nb))
        return nomem();
    return store_tb(routine, dst, &t, SS$_NORMAL);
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
* Side effects: Through join: changes g_default_once, g_fatal_entered, g_reg,
*               g_strzone_once and t_zstatus; writes files, pipes or devices;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$append(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    return join("STR$APPEND", dst, dst, src);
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
* Side effects: Through join: changes g_default_once, g_fatal_entered, g_reg,
*               g_strzone_once and t_zstatus; writes files, pipes or devices;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$prefix(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    return join("STR$PREFIX", dst, src, dst);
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
* Side effects: Through src_of, store_tb, tb_free, tb_init, tb_put, vrt$$fatal:
*               changes g_default_once, g_fatal_entered, g_reg, g_strzone_once
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends by its condition; no break
*   2026-12-11  Bruli       Claude       A missing argument or a descriptor STR$ does not read ends the process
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

    if (!dst || !src) vrt$$fatal("STR$CONCAT", STR$_WRONUMARG, "the destination is missing, or the first source", NULL, 0);
    if (!tb_init(&t, 256)) return nomem();
    va_start(ap, src);
    /* string after string, up to the NULL that ends the list - or to the
     * first that no longer fits (one that cannot be read ends the process) */
    while (d && VRT$OK(s)) {
        const char *p;
        size_t n;
        src_of("STR$CONCAT", d, &p, &n);
        if (t.len + n > STR_MAX) s = STR$_STRTOOLON;
        if (VRT$OK(s) && !tb_put(&t, p, n)) s = nomem();
        if (VRT$OK(s)) d = va_arg(ap, const struct dsc$descriptor *);
    }
    va_end(ap);
    if (!VRT$OK(s)) { tb_free(&t); return s; }
    return store_tb("STR$CONCAT", dst, &t, SS$_NORMAL);
}

/* ---- substrings: positions, and what the status says ---------------- */

/*
 * STR$POS_EXTR, STR$LEFT, STR$RIGHT, STR$LEN_EXTR and STR$REPLACE take
 * positions in a string, counted from 1. A position the string does not
 * have is no error on OpenVMS: the routine does the nearest thing and says
 * so in an ALTERNATE SUCCESS - a status of severity "success" that is not
 * SS$_NORMAL. What is done stands in the OpenVMS RTL String Manipulation
 * (STR$) Manual, routine by routine, and is what the routines below do:
 *
 *   a start position below 1                      1 is used
 *   an end position behind the last character     the last character is used
 *   a start position behind the last character    the null string is copied
 *   a length below 1 (STR$LEN_EXTR)               the null string is copied
 *
 * (STR$REPLACE copies no substring; what it does with such positions is
 * said there.) The status, as the manual's tables explain it:
 *
 *   STR$_ILLSTRPOS  an argument named a position outside the string, and a
 *                   default was used
 *   STR$_ILLSTRSPE  the end position was less than the start position
 *                   (STR$POS_EXTR, STR$REPLACE), or the length was too long
 *                   for the string (STR$LEN_EXTR)
 *   STR$_NEGSTRLEN  the length was negative, and zero was used
 *                   (STR$LEN_EXTR)
 *
 * WHAT THE MANUAL DOES NOT SAY, and how it is decided here. These are the
 * places to hold against an OpenVMS system (README, "Differences from
 * OpenVMS"):
 *
 *   - What is copied when the end position is less than the start
 *     position: the manual's table has the status for it and says that
 *     default values were used, not which. Here STR$POS_EXTR and STR$LEFT
 *     copy the null string.
 *   - Which status it is when two apply. Here: STR$_NEGSTRLEN before
 *     STR$_ILLSTRSPE, and STR$_ILLSTRSPE before STR$_ILLSTRPOS.
 *   - The status for a start position behind the string. Here it has none
 *     of its own, because no default is used in its place; the other
 *     argument decides: an end position behind the string is
 *     STR$_ILLSTRPOS, a length that is not there STR$_ILLSTRSPE. STR$RIGHT
 *     has no other argument and returns SS$_NORMAL.
 *   - What STR$_ILLSTRSPE means in STR$LEFT, whose table words it in
 *     another way than STR$POS_EXTR's. The manual calls STR$LEFT a
 *     variation of STR$POS_EXTR, with the start position 1, and that is
 *     how it is done: an end position below 1 is less than the start
 *     position.
 *   - The second reason the manual's table gives for STR$_ILLSTRSPE in
 *     STR$REPLACE, a substring that is too long for the string: its text
 *     names no case for it. Here STR$REPLACE returns STR$_ILLSTRSPE for an
 *     end position that is less than the start position, and for nothing
 *     else.
 */
/*
* Function: store_part
*
* Description: The characters first to last of the string at p (1-based,
*              inclusive; none if last is in front of first), into dst. The
*              caller has seen to it that they lie inside the string. alt is
*              the alternate success the caller found in its own arguments
*              (STR$_ILLSTRPOS, STR$_ILLSTRSPE, STR$_NEGSTRLEN - or
*              SS$_NORMAL): it is the status, unless the store has something to
*              say - a failure, or STR$_TRU.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       dst        dsc$descriptor *  -               IN/OUT
*       p          char *            const           IN
*       first      int64_t           -               IN
*       last       int64_t           -               IN
*       alt        unsigned int      -               IN
*
* Side effects: Through store_tb, tb_free, tb_init, tb_put: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the store of a substring, apart from the rules of each routine
*   2026-12-11  Bruli       Claude       Names the routine to store_tb, for the report of a bad destination
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int store_part(const char *routine, struct dsc$descriptor *dst, const char *p, int64_t first, int64_t last,
                               unsigned int alt)
{
    tbuf t;
    if (!tb_init(&t, 16)) return nomem();
    if (last >= first && !tb_put(&t, p + first - 1, (size_t) (last - first + 1))) {
        tb_free(&t);
        return nomem();
    }
    return store_tb(routine, dst, &t, alt);
}

/*
* Function: extract
*
* Description: The characters start to end of src (1-based, inclusive) into
*              dst, by the rules the manual gives for STR$POS_EXTR: a start
*              position below 1 is taken as 1, an end position behind the
*              string as its last character, and the status is then
*              STR$_ILLSTRPOS; an end position in front of the start position
*              has the status STR$_ILLSTRSPE, and the null string is copied
*              (what is copied then the manual leaves open: "substrings",
*              above).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int64_t           -               IN
*       end        int64_t           -               IN
*
* Side effects: Through src_of, store_part: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       End in front of start: STR$_ILLSTRSPE, as the manual says; the store apart
*   2026-12-11  Bruli       Claude       Names the routine to src_of and store_part: a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int extract(const char *routine, struct dsc$descriptor *dst,
                            const struct dsc$descriptor *src,
                            int64_t start, int64_t end)
{
    const char *p;
    size_t n;
    unsigned int alt = SS$_NORMAL;
    src_of(routine, src, &p, &n);
    /* The two alternate successes of STR$POS_EXTR ("substrings", above):
     * STR$_ILLSTRSPE for an end position that is less than the start
     * position, STR$_ILLSTRPOS for a position outside the string in whose
     * place a default is used. The positions are judged as the caller gave
     * them, before a default takes their place - and the range that is no
     * range first. */
    if (end < start) alt = STR$_ILLSTRSPE;
    else if (start < 1 || end > (int64_t) n) alt = STR$_ILLSTRPOS;
    if (start < 1) start = 1;
    if (end > (int64_t) n) end = (int64_t) n;
    return store_part(routine, dst, p, start, end, alt);
}

/*
* Function: str$left
*
* Description: STR$LEFT: the characters of source from the first to
*              end_position, into destination. Done as STR$POS_EXTR with the
*              start position 1 - the manual calls it a variation of that
*              routine: an end position behind the string is its last character
*              (STR$_ILLSTRPOS), one below 1 gives the null string
*              (STR$_ILLSTRSPE).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       end        int *             const           IN
*
* Side effects: Through extract, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       An end position below 1: STR$_ILLSTRSPE, through extract (was SS$_NORMAL)
*   2026-12-11  Bruli       Claude       A missing end position or a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$left(struct dsc$descriptor *dst,
                      const struct dsc$descriptor *src, const int *end)
{
    if (!end) vrt$$fatal("STR$LEFT", STR$_WRONUMARG, "the end position is missing", NULL, 0);
    return extract("STR$LEFT", dst, src, 1, *end);
}

/*
* Function: str$right
*
* Description: STR$RIGHT: the characters of source from start_position to the
*              end, into destination. A start position below 1 is taken as 1
*              (STR$_ILLSTRPOS); one behind the string copies the null string.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*
* Side effects: Through src_of, store_part, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Its own rule for the status, stated; no claim about OpenVMS the manual lacks
*   2026-12-11  Bruli       Claude       A missing start position or a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$right(struct dsc$descriptor *dst,
                       const struct dsc$descriptor *src, const int *start)
{
    const char *p;
    size_t n;
    int64_t first;
    unsigned int alt = SS$_NORMAL;
    if (!start) vrt$$fatal("STR$RIGHT", STR$_WRONUMARG, "the start position is missing", NULL, 0);
    src_of("STR$RIGHT", src, &p, &n);
    /* The manual: a start position below 2 copies the whole string, one
     * behind the string the null string. STR$_ILLSTRPOS is in this
     * routine's table, with the same words as everywhere - a position
     * outside the string, a default used - but not for which start
     * positions. Here it is returned where a default is used in fact: for
     * a start position below 1, which is taken as 1. A start position
     * behind the string copies the null string, and the status is
     * SS$_NORMAL ("substrings", above: one of the places to hold against
     * an OpenVMS system). */
    first = *start;
    if (first < 1) {
        first = 1;
        alt = STR$_ILLSTRPOS;
    }
    return store_part("STR$RIGHT", dst, p, first, (int64_t) n, alt);
}

/*
* Function: str$pos_extr
*
* Description: STR$POS_EXTR: the characters of source from start_position to
*              end_position (1-based, inclusive), into destination. By the
*              manual: a start position below 1 is taken as 1 and an end
*              position behind the string as its last character
*              (STR$_ILLSTRPOS, an alternate success); an end position in front
*              of the start position returns STR$_ILLSTRSPE, and the null
*              string is copied.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*       end        int *             const           IN
*
* Side effects: Through extract, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       End in front of start: STR$_ILLSTRSPE, through extract (was SS$_NORMAL)
*   2026-12-11  Bruli       Claude       A missing position or a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$pos_extr(struct dsc$descriptor *dst,
                          const struct dsc$descriptor *src,
                          const int *start, const int *end)
{
    if (!start || !end) vrt$$fatal("STR$POS_EXTR", STR$_WRONUMARG, "the start or the end position is missing", NULL, 0);
    return extract("STR$POS_EXTR", dst, src, *start, *end);
}

/*
* Function: str$len_extr
*
* Description: STR$LEN_EXTR: longword_length characters of source from
*              start_position on, into destination. By the manual: a negative
*              length gives the null string and STR$_NEGSTRLEN; a start
*              position below 1 is taken as 1 (STR$_ILLSTRPOS); a length that
*              reaches behind the string takes what is there (STR$_ILLSTRSPE).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       start      int *             const           IN
*       len        int *             const           IN
*
* Side effects: Through src_of, store_part, vrt$$fatal: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A negative length is a branch; one exit behind the checks
*   2026-12-11  Bruli       Claude       Too long: STR$_ILLSTRSPE; start below 1: the length from 1 - the manual
*   2026-12-11  Bruli       Claude       A missing argument or a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$len_extr(struct dsc$descriptor *dst,
                          const struct dsc$descriptor *src,
                          const int *start, const int *len)
{
    const char *p;
    size_t n;
    int64_t first, last;
    unsigned int alt = SS$_NORMAL;
    if (!start || !len) vrt$$fatal("STR$LEN_EXTR", STR$_WRONUMARG, "the start position or the length is missing", NULL, 0);
    src_of("STR$LEN_EXTR", src, &p, &n);
    /* The manual's rules ("substrings", above). A negative length: zero
     * is used, and the status says so (STR$_NEGSTRLEN). A start position
     * below 1: 1 is used (STR$_ILLSTRPOS) - and the length counts from
     * there, not from the position that was given. A length that reaches
     * behind the string - also one that begins behind it: what is there is
     * taken, and the status is STR$_ILLSTRSPE, the manual's status for a
     * length that is too long for the string. A length of 0 is the null
     * string and no reason for a status. */
    if (*len < 0) {
        first = 1;
        last = 0;
        alt = STR$_NEGSTRLEN;
    } else {
        first = *start;
        if (first < 1) {
            first = 1;
            alt = STR$_ILLSTRPOS;
        }
        last = first + *len - 1;
        if (last > (int64_t) n) {
            last = (int64_t) n;
            if (*len > 0) alt = STR$_ILLSTRSPE;
        }
    }
    return store_part("STR$LEN_EXTR", dst, p, first, last, alt);
}

/*
* Function: str$position
*
* Description: STR$POSITION: the 1-based position of the first occurrence of
*              substring in source at or after start_position (default 1), or
*              0. A substring of no length is found where the search begins,
*              but no further back than the place behind the last character
*              (the manual: the smaller of the start position and the source's
*              length plus one). A descriptor STR$ does not read ends the
*              process (src_of).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       sub        dsc$descriptor *  const           IN
*       start      int *             const           IN
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The search ends by its condition; one result, one exit
*   2026-12-11  Bruli       Claude       Empty substring: min(start, length + 1), as the manual says; unreadable: signal
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process (was: signalled)
*
* Copyright: (C) Bruli, 2026
*
*/
int str$position(const struct dsc$descriptor *src,
                 const struct dsc$descriptor *sub, const int *start)
{
    const char *p = "", *q = "";
    size_t n = 0, m = 0, i;
    long st = start ? *start : 1;
    int at = 0;
    src_of("STR$POSITION", src, &p, &n);
    src_of("STR$POSITION", sub, &q, &m);
    if (st < 1) st = 1;
    if (m == 0) {
        /* The manual, for a substring of no length: the smaller of the
         * start position and the source's length plus one - the empty
         * string is where the search begins, but not behind the place
         * that follows the last character. */
        at = (size_t) st <= n ? (int) st : (int) (n + 1);
    } else {
        /* from there on, at every place where sub still fits, until it is
         * found */
        i = (size_t) st - 1;
        while (i + m <= n && vrt$$bcmp(p + i, q, m) != 0) i++;
        if (i + m <= n) at = (int) (i + 1);
    }
    return at;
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
*   Date        Designer    Coder        What was changed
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
*              character of source that is one of the characters of set, or 0
*              - also if the string or the set has no characters. A descriptor
*              STR$ does not read ends the process (src_of).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       set        dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The search ends by its condition; one exit
*   2026-12-11  Bruli       Claude       A string that cannot be read is signalled (was: the answer 0)
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process, with its report
*
* Copyright: (C) Bruli, 2026
*
*/
int str$find_first_in_set(const struct dsc$descriptor *src,
                          const struct dsc$descriptor *set)
{
    const char *p = "", *q = "";
    size_t n = 0, m = 0, i = 0;
    src_of("STR$FIND_FIRST_IN_SET", src, &p, &n);
    src_of("STR$FIND_FIRST_IN_SET", set, &q, &m);
    /* with no characters in the string or none in the set nothing is
     * found, and the answer is 0 - as the manual has it */
    while (i < n && !in_set((unsigned char) p[i], q, m)) i++;
    return i < n ? (int) (i + 1) : 0;
}

/*
* Function: str$find_first_not_in_set
*
* Description: STR$FIND_FIRST_NOT_IN_SET: the 1-based position of the first
*              character of source that is none of the characters of set, or 0
*              if all are. By the manual: 0 for a set of no characters, and 1
*              for a string of no characters. A descriptor STR$ does not read
*              ends the process (src_of).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       set        dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The search ends by its condition; one exit
*   2026-12-11  Bruli       Claude       Empty set: 0, empty string: 1, as the manual says; unreadable: signalled
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process, with its report
*
* Copyright: (C) Bruli, 2026
*
*/
int str$find_first_not_in_set(const struct dsc$descriptor *src,
                              const struct dsc$descriptor *set)
{
    const char *p = "", *q = "";
    size_t n = 0, m = 0, i = 0;
    int at;
    src_of("STR$FIND_FIRST_NOT_IN_SET", src, &p, &n);
    src_of("STR$FIND_FIRST_NOT_IN_SET", set, &q, &m);
    /* The two answers the manual gives for strings of no length are not
     * the ones a loop over the string would give, and they are kept as the
     * manual has them. A set of no characters: 0 - the manual's reason is
     * that "nothing" is found in every string, so no character stands
     * outside the set. A string of no characters: 1 - its reason is that
     * no character of the set, the first one in particular, is found in
     * such a string; that presumes the set has a character, so the empty
     * set is asked first. (For both empty the manual does not say; README,
     * "Differences from OpenVMS".) */
    if (m == 0) {
        at = 0;
    } else if (n == 0) {
        at = 1;
    } else {
        while (i < n && in_set((unsigned char) p[i], q, m)) i++;
        at = i < n ? (int) (i + 1) : 0;
    }
    return at;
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
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$upcase(struct dsc$descriptor *dst,
                        const struct dsc$descriptor *src)
{
    const char *p;
    size_t n, i;
    tbuf t;
    src_of("STR$UPCASE", src, &p, &n);
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    for (i = 0; i < t.len; i++) t.p[i] = (char) up1((unsigned char) t.p[i]);
    return store_tb("STR$UPCASE", dst, &t, SS$_NORMAL);
}

/*
* Function: str$trim
*
* Description: STR$TRIM: source without its trailing blanks and tabs, into
*              destination. resultant_length, if given, receives the number of
*              bytes written - without the blanks a fixed-length destination is
*              padded with, and the destination's size if the string was cut to
*              it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*       outlen     unsigned short *  -               OUT
*
* Side effects: Through src_of, store_tb, tb_init, tb_put: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       resultant-length of a string that was cut: the destination size (manual)
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$trim(struct dsc$descriptor *dst,
                      const struct dsc$descriptor *src, unsigned short *outlen)
{
    const char *p;
    size_t n;
    unsigned int s;
    tbuf t;
    src_of("STR$TRIM", src, &p, &n);
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    s = store_tb("STR$TRIM", dst, &t, SS$_NORMAL);
    /* resultant-length, by the manual: the bytes written into the
     * destination, not counting the blanks a fixed-length string is padded
     * with - and, when the string was cut to the destination's size, that
     * size. So it always names characters that are there. */
    if (outlen && s == STR$_TRU) *outlen = dst->dsc$w_length;
    else if (outlen && VRT$OK(s)) *outlen = (unsigned short) n;
    return s;
}

/*
* Function: cmp_pad
*
* Description: OpenVMS comparison: the shorter string counts as padded with
*              blanks, so "ABC" equals "ABC " (STR$COMPARE_EQL is the exact
*              comparison). routine is the name of the STR$ routine this is
*              done for: a descriptor STR$ does not read ends the process in
*              its name (src_of).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       routine    char *            const           IN
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*       blind      int               -               IN
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends at the first difference by its condition; one exit
*   2026-12-11  Bruli       Claude       A string that cannot be read is signalled (was: the answer 0, "equal")
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process, with its report
*
* Copyright: (C) Bruli, 2026
*
*/
static int cmp_pad(const char *routine, const struct dsc$descriptor *a,
                   const struct dsc$descriptor *b, int blind)
{
    const char *p = "", *q = "";
    size_t n = 0, m = 0, i, mx;
    int order = 0;
    src_of(routine, a, &p, &n);
    src_of(routine, b, &q, &m);
    mx = n > m ? n : m;
    /* to the first place where they differ: it decides */
    for (i = 0; i < mx && order == 0; i++) {
        int x = i < n ? (unsigned char) p[i] : ' ';
        int y = i < m ? (unsigned char) q[i] : ' ';
        if (blind) { x = up1(x); y = up1(y); }
        if (x != y) order = x < y ? -1 : 1;
    }
    return order;
}

/*
* Function: str$compare
*
* Description: STR$COMPARE: -1, 0 or 1 as string1 is less than, equal to or
*              greater than string2, the shorter one taken as padded with
*              blanks. A descriptor STR$ does not read ends the process.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through cmp_pad: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Says its name to cmp_pad, which signals a string that cannot be read
*
* Copyright: (C) Bruli, 2026
*
*/
int str$compare(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    return cmp_pad("STR$COMPARE", a, b, 0);
}

/*
* Function: str$case_blind_compare
*
* Description: STR$CASE_BLIND_COMPARE: as STR$COMPARE, with upper and lower
*              case taken as the same (DEC Multinational Character Set). A
*              descriptor STR$ does not read ends the process.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through cmp_pad: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Says its name to cmp_pad, which signals a string that cannot be read
*
* Copyright: (C) Bruli, 2026
*
*/
int str$case_blind_compare(const struct dsc$descriptor *a,
                           const struct dsc$descriptor *b)
{
    return cmp_pad("STR$CASE_BLIND_COMPARE", a, b, 1);
}

/*
* Function: str$compare_eql
*
* Description: STR$COMPARE_EQL: 0 if string1 and string2 have the same length
*              and the same bytes, else 1 (no padding: the lengths count). A
*              descriptor STR$ does not read ends the process (src_of).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A string that cannot be read is signalled (was: the answer 1)
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process, with its report
*
* Copyright: (C) Bruli, 2026
*
*/
int str$compare_eql(const struct dsc$descriptor *a,
                    const struct dsc$descriptor *b)
{
    const char *p = "", *q = "";
    size_t n = 0, m = 0;
    src_of("STR$COMPARE_EQL", a, &p, &n);
    src_of("STR$COMPARE_EQL", b, &q, &m);
    return (n == m && vrt$$bcmp(p, q, n) == 0) ? 0 : 1;
}

/*
* Function: str$dupl_char
*
* Description: STR$DUPL_CHAR: repetition_count (default 1) copies of
*              ascii_character (default a blank) into destination; a negative
*              count gives an empty string and the alternate success
*              STR$_NEGSTRLEN.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dst        dsc$descriptor *  -               IN/OUT
*       count      int *             const           IN
*       ch         char *            const           IN
*
* Side effects: Through store_tb, tb_init: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and t_zstatus; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A destination that is no string STR$ writes ends the process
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
    return store_tb("STR$DUPL_CHAR", dst, &t, w);
}

/*
* Function: str$replace
*
* Description: STR$REPLACE: source with its characters from start_position to
*              end_position (1-based, inclusive) replaced by replacement, into
*              destination. By the manual: a start position below 1 is taken as
*              1 and an end position behind the string as its last character
*              (STR$_ILLSTRPOS); with an end position in front of the start
*              position the part of the source between them is copied twice
*              (STR$_ILLSTRSPE).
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
* Side effects: Through src_of, store_tb, tb_free, tb_init, tb_put, vrt$$fatal:
*               changes g_default_once, g_fatal_entered, g_reg, g_strzone_once
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       End in front of start: overlap copied twice, STR$_ILLSTRSPE (manual)
*   2026-12-11  Bruli       Claude       A missing position or a bad descriptor ends the process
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
    int64_t st, en;
    size_t keep, from;
    unsigned int alt = SS$_NORMAL;
    int built;
    tbuf t;
    if (!start || !end) vrt$$fatal("STR$REPLACE", STR$_WRONUMARG, "the start or the end position is missing", NULL, 0);
    src_of("STR$REPLACE", src, &p, &n);
    src_of("STR$REPLACE", rep, &r, &m);
    st = *start;
    en = *end;
    /* The manual's rules ("substrings", above): a start position below 1
     * is taken as 1, an end position behind the string as its last
     * character (STR$_ILLSTRPOS); an end position that is less than the
     * start position is the other alternate success, STR$_ILLSTRSPE -
     * judged as the caller gave them, the range first, as in extract. */
    if (en < st) alt = STR$_ILLSTRSPE;
    else if (st < 1 || en > (int64_t) n) alt = STR$_ILLSTRPOS;
    if (st < 1) st = 1;
    if (en > (int64_t) n) en = (int64_t) n;
    /* What is kept of the source: its characters in front of the start
     * position, and those behind the end position. With an end position
     * in front of the start position the two overlap - and the manual
     * says what happens then: the part of the source that both cover is
     * copied twice. Neither part reaches outside the string: a start
     * position behind it keeps the whole string in front of the
     * replacement, and an end position below 1 the whole string behind
     * it. */
    keep = st - 1 > (int64_t) n ? n : (size_t) (st - 1);
    from = en < 0 ? 0 : (size_t) en;
    built = tb_init(&t, n + m);
    if (built) {
        built = tb_put(&t, p, keep) && tb_put(&t, r, m) && tb_put(&t, p + from, n - from);
        if (!built) tb_free(&t);
    }
    if (!built) return nomem();
    if (t.len > STR_MAX) { tb_free(&t); return STR$_STRTOOLON; }
    return store_tb("STR$REPLACE", dst, &t, alt);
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
* Side effects: Through src_of, store_tb, tb_init, tb_put, vrt$$fatal: changes
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The search ends by its condition; found is stored at the one exit
*   2026-12-11  Bruli       Claude       A missing element number or a bad descriptor ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$element(struct dsc$descriptor *dst, const int *num,
                         const struct dsc$descriptor *delim,
                         const struct dsc$descriptor *src)
{
    const char *p, *dl;
    size_t n, m, i = 0, from = 0;
    long want, idx = 0;
    int found = 0;
    tbuf t;
    if (!num) vrt$$fatal("STR$ELEMENT", STR$_WRONUMARG, "the element number is missing", NULL, 0);
    src_of("STR$ELEMENT", delim, &dl, &m);
    src_of("STR$ELEMENT", src, &p, &n);
    /* a delimiter of more or fewer than one character: a warning the
     * manual returns (STR$_INVDELIM), not a program error */
    if (m != 1) return STR$_INVDELIM;
    want = *num;
    if (want < 0) return STR$_NOELEM;
    /* The elements one after the other: each ends at a delimiter or at the
     * end of the string. The loop stops at the end of the wanted one -
     * from is where it begins, i where it ends - or behind the string. */
    while (!found && i <= n) {
        if (i == n || p[i] == dl[0]) {
            found = idx == want;
            if (!found) {
                idx++;
                from = i + 1;
            }
        }
        if (!found) i++;
    }
    if (!found) return STR$_NOELEM;
    if (!tb_init(&t, i - from + 1) || !tb_put(&t, p + from, i - from)) return nomem();
    return store_tb("STR$ELEMENT", dst, &t, SS$_NORMAL);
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
*               g_default_once, g_fatal_entered, g_reg, g_strzone_once and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads or writes ends the process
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
    tbuf t;
    src_of("STR$TRANSLATE", src, &p, &n);
    src_of("STR$TRANSLATE", tr, &tp, &tn);
    src_of("STR$TRANSLATE", match, &mp, &mn);
    if (!tb_init(&t, n) || !tb_put(&t, p, n)) return nomem();
    for (i = 0; i < n; i++) {
        const char *hit = (const char *) vrt$$bfind(mp, (unsigned char) p[i], mn);
        if (hit) {
            size_t k = (size_t) (hit - mp);
            t.p[i] = k < tn ? tp[k] : ' ';
        }
    }
    return store_tb("STR$TRANSLATE", dst, &t, SS$_NORMAL);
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
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       No match is a state of the loop, not a return out of it
*
* Copyright: (C) Bruli, 2026
*
*/
static int wild(const char *c, size_t cn, const char *p, size_t pn)
{
    size_t ci = 0, pi = 0, star_p = (size_t) -1, star_c = 0;
    int matches = 1;
    while (matches && ci < cn) {
        if (pi < pn && (p[pi] == '%' || p[pi] == c[ci])) { ci++; pi++; }
        else if (pi < pn && p[pi] == '*') { star_p = pi++; star_c = ci; }
        else if (star_p != (size_t) -1) { pi = star_p + 1; ci = ++star_c; }
        else matches = 0;               /* no way on, and no star to go back to */
    }
    if (matches) {
        /* the candidate is used up: what is left of the pattern may only
         * be stars */
        while (pi < pn && p[pi] == '*') pi++;
        matches = pi == pn;
    }
    return matches;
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
* Side effects: Through src_of: changes g_default_once, g_fatal_entered, g_reg
*               and g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no string STR$ reads ends the process
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int str$match_wild(const struct dsc$descriptor *cand,
                            const struct dsc$descriptor *pat)
{
    const char *c, *p;
    size_t cn, pn;
    src_of("STR$MATCH_WILD", cand, &c, &cn);
    src_of("STR$MATCH_WILD", pat, &p, &pn);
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
