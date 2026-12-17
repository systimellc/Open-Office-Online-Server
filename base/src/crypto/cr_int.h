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
 * cr_int.h - the access primitives of the cryptography, and the context
 * routines of cr_ctx.c. Nothing a program that uses the library calls -
 * with one exception: the entropy daemon (entropyd/src), whose state is
 * key material like the library's own contexts (the pool, the DRBG's
 * seed, the bytes it serves), keeps that state in contexts of the crypto
 * zone and reaches it through these same checked routines.
 *
 * THE ONE PLACE. The functions below are the only code of the
 * cryptography that reads the data pointer of a descriptor (dsc$a_pointer,
 * dsc64$pq_pointer) - besides cr_ctx.c, which builds the descriptors of a
 * context. Every one of them first checks the descriptor (class, data
 * type, element length, dimensions) and the index or the byte range
 * against the array's own size, and ends the process when either is
 * wrong. Every other function of the cryptography reaches memory only by
 * calling them, so no index anywhere can leave its array unnoticed.
 * test/check_crypto_mem.py checks that the data pointers are named nowhere
 * else, and that the two functions which hand an address on (cr_addr,
 * cr_daddr: for the processor's AES instructions, which know no
 * descriptors) are called only from aes_x64.c.
 *
 * Arrays of a context are CLASS_A, contiguous, row by row, lower bounds 0:
 *   - one dimension: Block 1 alone, the element count arsize / length;
 *   - two dimensions (quadwords only): Blocks 1 to 3, DSC$M_FL_COEFF and
 *     DSC$M_FL_BOUNDS set, both dimensions checked against Block 3.
 * Arrays of longwords and quadwords are aligned to their element size (the
 * context's arrays start at 16-byte boundaries; the constant tables are C
 * arrays of their type), which cr_count1 checks: an element is then read
 * with an aligned load of its own type. Bytes of a caller's string, which
 * can sit at any address, are read and written one at a time (coding
 * standard 12); a multi-byte value is composed from its bytes in the order
 * its standard defines.
 *
 * All functions here are static inline: they are small, and the compiler
 * can merge the checks of neighbouring accesses to the same array.
 */
#ifndef BASE_CR_INT_H
#define BASE_CR_INT_H

#include <stddef.h>
#include <stdint.h>

#include "dsc.h"
#include "cr.h"

/* the constant-time test build only (make check-ct): cr_declassify below */
#ifdef CR_CT_CHECK
#include <valgrind/memcheck.h>
#endif

/* the layout of a two-dimensional array descriptor, Blocks 1 to 3, as
 * descrip.h declares it (vmsrt's descrip.c names its one-dimensional twin
 * the same way); a context keeps each of its array descriptors in a slot
 * of this size */
typedef DSC$DESCRIPTOR_A_TYPE(2) cr_dsc_a2;
#define CR$K_SLOT ((unsigned int) sizeof(cr_dsc_a2))

/* A table of constants of a source file - round constants, initial
 * states, the vectors of the self-test - as a one-dimensional array
 * descriptor that exists from the start, as $DESCRIPTOR does for strings.
 * The table is read only through the primitives below, like every array. */
#define CR$TABLE(name, dtype, elen, arr)                                                    \
    static const struct dsc$descriptor_a name = { (elen), (dtype), DSC$K_CLASS_A,          \
                                                  (char *) (arr), 0, 0, { 0 }, 1,          \
                                                  (unsigned int) sizeof(arr) }

/*
* Function: cr_count1
*
* Description: The element count of a, after checking that it is a
*              one-dimensional contiguous array of dtype with elements of elen
*              bytes, with a data pointer unless it is empty, aligned for its
*              elements: to the element size for 1, 2, 4 and 8 bytes, to 8 for
*              anything longer (an array of context descriptors, whose widest
*              member is a pointer). Anything else is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       dtype      unsigned int        -               IN
*       elen       unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t cr_count1(const struct dsc$descriptor_a *a, unsigned int dtype, unsigned int elen)
{
    PROGRAM_ERROR_IF(a == NULL || a->dsc$b_class != DSC$K_CLASS_A || a->dsc$b_dtype != dtype ||
                     a->dsc$w_length != elen || a->dsc$b_dimct != 1 || a->dsc$l_arsize % elen != 0 ||
                     (a->dsc$a_pointer == NULL && a->dsc$l_arsize != 0) ||
                     ((uintptr_t) a->dsc$a_pointer & ((elen < 8 ? elen : 8u) - 1u)) != 0,
                     "not a one-dimensional array of this type");
    return a->dsc$l_arsize / elen;
}

/*
* Function: cr_index2
*
* Description: The linear index of element (i, j) of a, after checking that a
*              is a two-dimensional contiguous array of elements of dtype and
*              elen bytes (quadwords for the bit planes of AES, longwords for
*              the polynomials of ML-KEM and ML-DSA) in row order with lower
*              bounds 0, whose bounds describe exactly its size, and that i and
*              j are within their bounds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       dtype      unsigned int        -               IN
*       elen       unsigned int        -               IN
*       i          size_t              -               IN
*       j          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*   2026-12-17  Bruli       Claude       Any element type: longword matrices for the lattice schemes
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t cr_index2(const struct dsc$descriptor_a *a, unsigned int dtype, unsigned int elen, size_t i,
                               size_t j)
{
    const cr_dsc_a2 *d = (const cr_dsc_a2 *) (const void *) a;
    unsigned int f;
    PROGRAM_ERROR_IF(a == NULL || a->dsc$b_class != DSC$K_CLASS_A || a->dsc$b_dtype != dtype ||
                     a->dsc$w_length != elen || a->dsc$b_dimct != 2 || a->dsc$a_pointer == NULL ||
                     ((uintptr_t) a->dsc$a_pointer & (elen - 1u)) != 0,
                     "not a two-dimensional array of the element type asked for");
    /* the flags byte is read as a byte: descrip.h declares it as bit-fields,
     * whose layout C leaves to the compiler */
    f = *(const unsigned char *) &a->dsc$b_aflags;
    PROGRAM_ERROR_IF((f & (DSC$M_FL_COEFF | DSC$M_FL_BOUNDS)) != (DSC$M_FL_COEFF | DSC$M_FL_BOUNDS) ||
                     (f & DSC$M_FL_COLUMN) != 0 || d->dsc$bounds[0].dsc$l_l != 0 || d->dsc$bounds[1].dsc$l_l != 0 ||
                     d->dsc$bounds[0].dsc$l_u < 0 || d->dsc$bounds[1].dsc$l_u < 0 ||
                     ((size_t) d->dsc$bounds[0].dsc$l_u + 1) * ((size_t) d->dsc$bounds[1].dsc$l_u + 1) * elen !=
                         a->dsc$l_arsize,
                     "two-dimensional array whose bounds do not describe it");
    PROGRAM_ERROR_IF(i > (size_t) d->dsc$bounds[0].dsc$l_u || j > (size_t) d->dsc$bounds[1].dsc$l_u,
                     "index outside its array");
    return i * ((size_t) d->dsc$bounds[1].dsc$l_u + 1) + j;
}

/*
* Function: cr_q
*
* Description: Element i of the quadword array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_q(const struct dsc$descriptor_a *a, size_t i)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_QU, 8), "index outside its array");
    return ((const uint64_t *) (const void *) a->dsc$a_pointer)[i];
}

/*
* Function: cr_qs
*
* Description: Sets element i of the quadword array a to v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_qs(const struct dsc$descriptor_a *a, size_t i, uint64_t v)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_QU, 8), "index outside its array");
    ((uint64_t *) (void *) a->dsc$a_pointer)[i] = v;
}

/*
* Function: cr_l
*
* Description: Element i of the longword array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_l(const struct dsc$descriptor_a *a, size_t i)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_LU, 4), "index outside its array");
    return ((const uint32_t *) (const void *) a->dsc$a_pointer)[i];
}

/*
* Function: cr_ls
*
* Description: Sets element i of the longword array a to v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_ls(const struct dsc$descriptor_a *a, size_t i, uint32_t v)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_LU, 4), "index outside its array");
    ((uint32_t *) (void *) a->dsc$a_pointer)[i] = v;
}

/*
* Function: cr_b
*
* Description: Element i of the byte array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int cr_b(const struct dsc$descriptor_a *a, size_t i)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_BU, 1), "index outside its array");
    return ((const unsigned char *) a->dsc$a_pointer)[i];
}

/*
* Function: cr_bs
*
* Description: Sets element i of the byte array a to the low byte of v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_bs(const struct dsc$descriptor_a *a, size_t i, unsigned int v)
{
    PROGRAM_ERROR_IF(i >= cr_count1(a, DSC$K_DTYPE_BU, 1), "index outside its array");
    ((unsigned char *) a->dsc$a_pointer)[i] = (unsigned char) v;
}

/*
* Function: cr_q2
*
* Description: Element (i, j) of the two-dimensional quadword array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       j          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_q2(const struct dsc$descriptor_a *a, size_t i, size_t j)
{
    size_t k = cr_index2(a, DSC$K_DTYPE_QU, 8, i, j);
    return ((const uint64_t *) (const void *) a->dsc$a_pointer)[k];
}

/*
* Function: cr_q2s
*
* Description: Sets element (i, j) of the two-dimensional quadword array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       j          size_t              -               IN
*       v          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_q2s(const struct dsc$descriptor_a *a, size_t i, size_t j, uint64_t v)
{
    size_t k = cr_index2(a, DSC$K_DTYPE_QU, 8, i, j);
    ((uint64_t *) (void *) a->dsc$a_pointer)[k] = v;
}

/*
* Function: cr_l2
*
* Description: Element (i, j) of the two-dimensional longword array a (checked
*              by cr_index2): coefficient j of polynomial i in the lattice
*              schemes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       j          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: longword matrices for the lattice schemes
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_l2(const struct dsc$descriptor_a *a, size_t i, size_t j)
{
    size_t k = cr_index2(a, DSC$K_DTYPE_LU, 4, i, j);
    return ((const uint32_t *) (const void *) a->dsc$a_pointer)[k];
}

/*
* Function: cr_l2s
*
* Description: Sets element (i, j) of the two-dimensional longword array a to v
*              (checked by cr_index2).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       j          size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: longword matrices for the lattice schemes
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_l2s(const struct dsc$descriptor_a *a, size_t i, size_t j, uint32_t v)
{
    size_t k = cr_index2(a, DSC$K_DTYPE_LU, 4, i, j);
    ((uint32_t *) (void *) a->dsc$a_pointer)[k] = v;
}

/*
* Function: cr_span
*
* Description: Checks that bytes off .. off + n - 1 lie inside the byte array a
*              (n may be 0), and returns the array's byte count.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t cr_span(const struct dsc$descriptor_a *a, size_t off, size_t n)
{
    size_t len = cr_count1(a, DSC$K_DTYPE_BU, 1);
    PROGRAM_ERROR_IF(off > len || n > len - off, "byte range outside its array");
    return len;
}

/*
* Function: cr_dspan
*
* Description: Checks that d is a 64-bit text descriptor of class S (a caller's
*              string or a view of one) and that bytes off .. off + n - 1 lie
*              inside it; returns its length.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_dspan(const struct dsc64$descriptor *d, uint64_t off, uint64_t n)
{
    DSC64_IN_OPT(d);
    PROGRAM_ERROR_IF(d == NULL || d->dsc64$w_mbo != 1 || d->dsc64$l_mbmo != -1 ||
                     d->dsc64$b_class != DSC$K_CLASS_S || d->dsc64$b_dtype != DSC$K_DTYPE_T ||
                     (d->dsc64$pq_pointer == NULL && d->dsc64$q_length != 0),
                     "not a 64-bit string descriptor");
    PROGRAM_ERROR_IF(off > d->dsc64$q_length || n > d->dsc64$q_length - off, "byte range outside its string");
    return d->dsc64$q_length;
}

/*
* Function: cr_be32
*
* Description: The 32-bit value at bytes off .. off + 3 of the byte array a,
*              big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_be32(const struct dsc$descriptor_a *a, size_t off)
{
    const unsigned char *p;
    cr_span(a, off, 4);
    p = (const unsigned char *) a->dsc$a_pointer + off;
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

/*
* Function: cr_le32
*
* Description: The 32-bit value at bytes off .. off + 3 of the byte array a,
*              little-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_le32(const struct dsc$descriptor_a *a, size_t off)
{
    const unsigned char *p;
    cr_span(a, off, 4);
    p = (const unsigned char *) a->dsc$a_pointer + off;
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/*
* Function: cr_be64
*
* Description: The 64-bit value at bytes off .. off + 7 of the byte array a,
*              big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_be64(const struct dsc$descriptor_a *a, size_t off)
{
    return ((uint64_t) cr_be32(a, off) << 32) | (uint64_t) cr_be32(a, off + 4);
}

/*
* Function: cr_sbe32
*
* Description: Stores v at bytes off .. off + 3 of the byte array a,
*              big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_sbe32(const struct dsc$descriptor_a *a, size_t off, uint32_t v)
{
    unsigned char *p;
    cr_span(a, off, 4);
    p = (unsigned char *) a->dsc$a_pointer + off;
    p[0] = (unsigned char) (v >> 24);
    p[1] = (unsigned char) (v >> 16);
    p[2] = (unsigned char) (v >> 8);
    p[3] = (unsigned char) v;
}

/*
* Function: cr_sle32
*
* Description: Stores v at bytes off .. off + 3 of the byte array a,
*              little-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_sle32(const struct dsc$descriptor_a *a, size_t off, uint32_t v)
{
    unsigned char *p;
    cr_span(a, off, 4);
    p = (unsigned char *) a->dsc$a_pointer + off;
    p[0] = (unsigned char) v;
    p[1] = (unsigned char) (v >> 8);
    p[2] = (unsigned char) (v >> 16);
    p[3] = (unsigned char) (v >> 24);
}

/*
* Function: cr_sbe64
*
* Description: Stores v at bytes off .. off + 7 of the byte array a,
*              big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       v          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_sbe64(const struct dsc$descriptor_a *a, size_t off, uint64_t v)
{
    cr_sbe32(a, off, (uint32_t) (v >> 32));
    cr_sbe32(a, off + 4, (uint32_t) v);
}

/*
* Function: cr_sle64
*
* Description: Stores v at bytes off .. off + 7 of the byte array a,
*              little-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       v          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_sle64(const struct dsc$descriptor_a *a, size_t off, uint64_t v)
{
    cr_sle32(a, off, (uint32_t) v);
    cr_sle32(a, off + 4, (uint32_t) (v >> 32));
}

/*
* Function: cr_db
*
* Description: Byte i of the caller's string d.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       i          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int cr_db(const struct dsc64$descriptor *d, uint64_t i)
{
    DSC64_IN(d);
    cr_dspan(d, i, 1);
    return ((const unsigned char *) d->dsc64$pq_pointer)[i];
}

/*
* Function: cr_dbs
*
* Description: Sets byte i of the caller's string d to the low byte of v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       i          uint64_t            -               IN
*       v          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dbs(const struct dsc64$descriptor *d, uint64_t i, unsigned int v)
{
    DSC64_IN(d);
    cr_dspan(d, i, 1);
    ((unsigned char *) d->dsc64$pq_pointer)[i] = (unsigned char) v;
}

/*
* Function: cr_dbe64
*
* Description: The 64-bit value at bytes off .. off + 7 of the caller's string
*              d, big-endian; bytes at or past the string's end count as zero
*              (the zero padding of a last partial block), and none of them is
*              read. off itself must lie inside the string or at its end.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_dbe64(const struct dsc64$descriptor *d, uint64_t off)
{
    DSC64_IN(d);
    uint64_t len = cr_dspan(d, off, 0), v = 0, i;
    const unsigned char *p = (const unsigned char *) d->dsc64$pq_pointer;
    for (i = 0; i < 8; i++) v |= (off + i < len ? (uint64_t) p[off + i] : 0u) << (56 - 8 * i);
    return v;
}

/*
* Function: cr_in
*
* Description: Copies n bytes of the caller's string src, from byte soff, into
*              the byte array dst at byte doff. Both ranges are checked.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc$descriptor_a *  const           IN
*       doff       size_t              -               IN
*       src        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*       n          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_in(const struct dsc$descriptor_a *dst, size_t doff, const struct dsc64$descriptor *src,
                         uint64_t soff, size_t n)
{
    DSC64_IN(src);
    cr_span(dst, doff, n);
    cr_dspan(src, soff, n);
    if (n > 0) mem_move(dst->dsc$a_pointer + doff, src->dsc64$pq_pointer + soff, n);
}

/*
* Function: cr_out
*
* Description: Copies n bytes of the byte array src, from byte soff, into the
*              caller's string dst at byte doff. Both ranges are checked.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc64$descriptor *  const           IN
*       doff       uint64_t            -               IN
*       src        dsc$descriptor_a *  const           IN
*       soff       size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dst is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_out(const struct dsc64$descriptor *dst, uint64_t doff, const struct dsc$descriptor_a *src,
                          size_t soff, size_t n)
{
    DSC64_IN(dst);
    cr_dspan(dst, doff, n);
    cr_span(src, soff, n);
    if (n > 0) mem_move(dst->dsc64$pq_pointer + doff, src->dsc$a_pointer + soff, n);
}

/*
* Function: cr_copy
*
* Description: Copies n bytes of the byte array src, from byte soff, into the
*              byte array dst at byte doff (the two may be the same array; the
*              ranges may overlap, mem_move copies as if through a buffer).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc$descriptor_a *  const           IN
*       doff       size_t              -               IN
*       src        dsc$descriptor_a *  const           IN
*       soff       size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_copy(const struct dsc$descriptor_a *dst, size_t doff, const struct dsc$descriptor_a *src,
                           size_t soff, size_t n)
{
    cr_span(dst, doff, n);
    cr_span(src, soff, n);
    if (n > 0) mem_move(dst->dsc$a_pointer + doff, src->dsc$a_pointer + soff, n);
}

/*
* Function: cr_same
*
* Description: Checks that dst and src are arrays of the same type and shape -
*              data type, element length, dimensions, size - and returns the
*              size in bytes. For copies and comparisons of whole arrays of any
*              type.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc$descriptor_a *  const           IN
*       src        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t cr_same(const struct dsc$descriptor_a *dst, const struct dsc$descriptor_a *src)
{
    PROGRAM_ERROR_IF(dst == NULL || src == NULL || dst->dsc$b_class != DSC$K_CLASS_A ||
                     src->dsc$b_class != DSC$K_CLASS_A || dst->dsc$b_dtype != src->dsc$b_dtype ||
                     dst->dsc$w_length != src->dsc$w_length || dst->dsc$b_dimct != src->dsc$b_dimct ||
                     dst->dsc$l_arsize != src->dsc$l_arsize ||
                     (dst->dsc$l_arsize != 0 && (dst->dsc$a_pointer == NULL || src->dsc$a_pointer == NULL)),
                     "arrays of different types or sizes");
    return dst->dsc$l_arsize;
}

/*
* Function: cr_assign
*
* Description: Copies the whole array src into dst, which has the same type and
*              shape (cr_same).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        dsc$descriptor_a *  const           IN
*       src        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_assign(const struct dsc$descriptor_a *dst, const struct dsc$descriptor_a *src)
{
    size_t n = cr_same(dst, src);
    if (n > 0) mem_move(dst->dsc$a_pointer, src->dsc$a_pointer, n);
}

/*
* Function: cr_wipe
*
* Description: Overwrites every byte of the array a (any type and shape) with
*              zeros, through volatile stores: for a secret, which must not
*              outlive its use even inside a live context. A plain store of
*              zeros into memory nobody reads afterwards is a dead store, which
*              an optimiser may remove or turn into a memset call (coding
*              standard 11); stores through a volatile pointer can be neither.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_wipe(const struct dsc$descriptor_a *a)
{
    size_t n = cr_same(a, a), i;
    volatile unsigned char *b = (volatile unsigned char *) a->dsc$a_pointer;
    for (i = 0; i < n; i++) b[i] = 0;
}

/*
* Function: cr_dfill
*
* Description: Sets every byte of the caller's string d to the low byte of v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       v          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dfill(const struct dsc64$descriptor *d, unsigned int v)
{
    DSC64_IN(d);
    uint64_t n = cr_dspan(d, 0, 0);
    if (n > 0) mem_fill(d->dsc64$pq_pointer, (int) (v & 0xffu), (size_t) n);
}

/*
* Function: cr_barrier
*
* Description: x, unchanged - passed through an empty assembler statement the
*              compiler cannot see into, so that it cannot know what the value
*              is. Every mask that selects between secrets goes through it: a
*              compiler that sees a mask can only be all ones or zero may turn
*              the selection made with it into a branch on the secret. clang
*              -O3 did exactly that in RC4's table pass (ct_test.c, Valgrind,
*              found it); the statement costs nothing at run time. gcc and
*              clang (and clang-cl, which the Visual Studio projects use)
*              understand it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: masks the optimiser cannot see through
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_barrier(uint64_t x)
{
    __asm__ __volatile__("" : "+r"(x));
    return x;
}

/*
* Function: cr_declassify
*
* Description: x - a value computed from secrets that may be told: the verdict
*              on a key's parts, the fault check of a private operation. A
*              plain function in every build of the library; in the
*              constant-time test build (make check-ct, -DCR_CT_CHECK) it tells
*              Valgrind's memcheck that x is defined again, so that the one
*              branch on it is not reported. Each call is a place a reviewer
*              looked at and found that the branch tells nothing an attacker
*              does not know: whether a key is good, whether the machine
*              failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the told verdicts of RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_declassify(uint64_t x)
{
#ifdef CR_CT_CHECK
    (void) VALGRIND_MAKE_MEM_DEFINED(&x, sizeof x);
#endif
    return x;
}

/*
* Function: cr_eq_ct
*
* Description: 1 if bytes off .. off + len(s) - 1 of the byte array a equal the
*              caller's string s, else 0 - in constant time: every byte is
*              compared, the differences are or-ed together, and only the end
*              result decides (threat model, T17); that result, too, is made by
*              arithmetic behind cr_barrier, not by a comparison, since ML-KEM
*              keeps it secret (its implicit rejection).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*   2026-12-17  Bruli       Claude       The result by arithmetic behind cr_barrier
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int cr_eq_ct(const struct dsc$descriptor_a *a, size_t off, const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    uint64_t n = cr_dspan(s, 0, 0), i;
    const unsigned char *x, *y;
    unsigned int d = 0;
    cr_span(a, off, (size_t) n);
    x = (const unsigned char *) a->dsc$a_pointer + off;
    y = (const unsigned char *) s->dsc64$pq_pointer;
    for (i = 0; i < n; i++) d |= (unsigned int) (x[i] ^ y[i]);
    return (int) (((uint32_t) cr_barrier(d) - 1u) >> 31);       /* 1 if d is 0: d - 1 wraps */
}

/*
* Function: cr_view64
*
* Description: A 64-bit string descriptor in v of bytes off .. off + n - 1 of
*              the byte array a, for the routines that take a caller's string
*              (a context hashing its own buffer, the self-test). The range is
*              checked; v describes no byte outside a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_view64(struct dsc64$descriptor *v, const struct dsc$descriptor_a *a, size_t off, size_t n)
{
    cr_span(a, off, n);
    v->dsc64$w_mbo = 1;
    v->dsc64$b_dtype = DSC$K_DTYPE_T;
    v->dsc64$b_class = DSC$K_CLASS_S;
    v->dsc64$l_mbmo = -1;
    v->dsc64$q_length = n;
    v->dsc64$pq_pointer = a->dsc$a_pointer + off;
}

/*
* Function: cr_view
*
* Description: A 32-bit string descriptor in v of bytes off .. off + n - 1 of
*              the byte array a (n at most 65535), checked like cr_view64.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor *    -               OUT
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_view(struct dsc$descriptor *v, const struct dsc$descriptor_a *a, size_t off, size_t n)
{
    cr_span(a, off, n);
    PROGRAM_ERROR_IF(n > 65535, "view longer than a 32-bit string");
    v->dsc$w_length = (unsigned short) n;
    v->dsc$b_dtype = DSC$K_DTYPE_T;
    v->dsc$b_class = DSC$K_CLASS_S;
    v->dsc$a_pointer = a->dsc$a_pointer + off;
}

/*
* Function: cr_dview64
*
* Description: A 64-bit string descriptor in v of bytes off .. off + n - 1 of
*              the caller's string d - a part of a message handed on to a
*              routine that takes a whole string (CTS on the part of a Kerberos
*              message behind its first block). The range is checked; v
*              describes no byte outside d.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: parts of a caller's string for CBC, CTS and Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dview64(struct dsc64$descriptor *v, const struct dsc64$descriptor *d, uint64_t off, uint64_t n)
{
    DSC64_IN(d);
    cr_dspan(d, off, n);
    v->dsc64$w_mbo = 1;
    v->dsc64$b_dtype = DSC$K_DTYPE_T;
    v->dsc64$b_class = DSC$K_CLASS_S;
    v->dsc64$l_mbmo = -1;
    v->dsc64$q_length = n;
    v->dsc64$pq_pointer = d->dsc64$pq_pointer + off;
}

/*
* Function: cr_dview
*
* Description: A 32-bit string descriptor in v of bytes off .. off + n - 1 of
*              the caller's string d (n at most 65535), checked like cr_dview64
*              - for a block of a message passed where a routine takes a short
*              string (an IV, a key).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor *    -               OUT
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: parts of a caller's string for CBC, CTS and Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dview(struct dsc$descriptor *v, const struct dsc64$descriptor *d, uint64_t off, uint64_t n)
{
    DSC64_IN(d);
    cr_dspan(d, off, n);
    PROGRAM_ERROR_IF(n > 65535, "view longer than a 32-bit string");
    v->dsc$w_length = (unsigned short) n;
    v->dsc$b_dtype = DSC$K_DTYPE_T;
    v->dsc$b_class = DSC$K_CLASS_S;
    v->dsc$a_pointer = d->dsc64$pq_pointer + off;
}

/*
* Function: cr_dapart
*
* Description: Ends the process if the caller's strings a and b share a byte.
*              For the routines whose output is longer than their input or
*              shifted against it (Kerberos: the ciphertext carries the
*              confounder in front of the plaintext): written into the same
*              memory, the output would overwrite input not yet read, and the
*              result would be wrong without any sign of it. Empty strings
*              share nothing. The addresses are compared as numbers.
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
*   2026-12-17  Bruli       Claude       New: parts of a caller's string for CBC, CTS and Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dapart(const struct dsc64$descriptor *a, const struct dsc64$descriptor *b)
{
    DSC64_IN(a);
    DSC64_IN(b);
    uint64_t la = cr_dspan(a, 0, 0), lb = cr_dspan(b, 0, 0);
    uintptr_t pa = (uintptr_t) a->dsc64$pq_pointer, pb = (uintptr_t) b->dsc64$pq_pointer;
    PROGRAM_ERROR_IF(la != 0 && lb != 0 && pa < pb + lb && pb < pa + la, "input and output strings overlap");
}

/*
* Function: cr_dinplace
*
* Description: Ends the process if the caller's strings in and out overlap
*              without starting at the same byte. The block modes accept the
*              same string for both (in place: every block is read before its
*              own output is written, and kept where the chaining still needs
*              it), but not a string shifted against the other, where a block
*              would be overwritten before it is read.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: parts of a caller's string for CBC, CTS and Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_dinplace(const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t li = cr_dspan(in, 0, 0), lo = cr_dspan(out, 0, 0);
    uintptr_t pi = (uintptr_t) in->dsc64$pq_pointer, po = (uintptr_t) out->dsc64$pq_pointer;
    PROGRAM_ERROR_IF(pi != po && li != 0 && lo != 0 && pi < po + lo && po < pi + li,
                     "input and output strings overlap without being the same");
}

/*
* Function: cr_addr
*
* Description: The address of bytes off .. off + n - 1 of the byte array a,
*              after checking the range - only for the processor's AES and
*              carry-less multiply instructions, which take addresses
*              (aes_x64.c; check_crypto_mem.py refuses a call anywhere else).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned char *cr_addr(const struct dsc$descriptor_a *a, size_t off, size_t n)
{
    cr_span(a, off, n);
    return (unsigned char *) a->dsc$a_pointer + off;
}

/*
* Function: cr_daddr
*
* Description: The address of bytes off .. off + n - 1 of the caller's string
*              d, after checking the range - for the same instructions as
*              cr_addr, and only in aes_x64.c.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every access of the cryptography through array descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned char *cr_daddr(const struct dsc64$descriptor *d, uint64_t off, uint64_t n)
{
    DSC64_IN(d);
    cr_dspan(d, off, n);
    return (unsigned char *) d->dsc64$pq_pointer + off;
}

/*
* Function: cr_rol32
*
* Description: x rotated left by n bits, n between 1 and 31 (a constant of the
*              algorithm or an entry of its table of shifts; 0 and 32 would be
*              undefined shifts in C).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       x          uint32_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_rol32(uint32_t x, unsigned int n)
{
    return (x << n) | (x >> (32u - n));
}

/*
* Function: cr_ror32
*
* Description: x rotated right by n bits, n between 1 and 31 (see cr_rol32).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       x          uint32_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t cr_ror32(uint32_t x, unsigned int n)
{
    return (x >> n) | (x << (32u - n));
}

/*
* Function: cr_ror64
*
* Description: x rotated right by n bits, n between 1 and 63 (a constant of
*              SHA-512 at every call).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       x          uint64_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_ror64(uint64_t x, unsigned int n)
{
    return (x >> n) | (x << (64u - n));
}

/*
* Function: cr_rol64
*
* Description: x rotated left by n bits, n between 1 and 63 (an offset of
*              Keccak's rho step; 0 and 64 would be undefined shifts in C, and
*              the lane whose offset is 0 is not rotated at all).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       x          uint64_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: for SHA-3
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t cr_rol64(uint64_t x, unsigned int n)
{
    return (x << n) | (x >> (64u - n));
}

/* ---- contexts (cr_ctx.c) ---------------------------------------------------
 * A context: one block of the crypto zone with the descriptors of its
 * arrays (slots of CR$K_SLOT bytes) and the arrays themselves. Slot 0 is
 * the head, a quadword array of two elements: [0] the block id, the slot
 * count and the block size; [1] a check value made of the block's address.
 * The layout of a context type is a table of longwords, three per array:
 * data type (BU, LU, QU, or DSC for the descriptors of contexts it owns),
 * first dimension, second dimension (0: one-dimensional; a second
 * dimension only for QU). The slots of a module's arrays are numbered 1 ..
 * in the order of its table. */
unsigned int cr_ctx_new(struct dsc$descriptor_a *ctx, unsigned int bid, const struct dsc$descriptor_a *layout);
void cr_ctx_check(const struct dsc$descriptor_a *ctx, unsigned int bid);
const struct dsc$descriptor_a *cr_fld(const struct dsc$descriptor_a *ctx, unsigned int bid, unsigned int f);
struct dsc$descriptor_a *cr_sub(const struct dsc$descriptor_a *field, size_t i);
void cr_ctx_free(struct dsc$descriptor_a *ctx, unsigned int bid);
int cr_ctx_empty(const struct dsc$descriptor_a *ctx);

/* ---- what the modules need of each other ---------------------------------- */
/* hash.c, for hmac.c: copies the state of digest src into dst (same alg);
 * wipes the working arrays of a digest (schedule, output) */
void hash_copy(const struct dsc$descriptor_a *dst, const struct dsc$descriptor_a *src);
void hash_scrub(const struct dsc$descriptor_a *ctx);
/* aes.c, for gcm.c: encrypts the four blocks of the context's batch array in
 * place, and the batch array itself */
void aes_encrypt_batch(const struct dsc$descriptor_a *ctx);
void aes_decrypt_batch(const struct dsc$descriptor_a *ctx);
const struct dsc$descriptor_a *aes_chain(const struct dsc$descriptor_a *ctx);
const struct dsc$descriptor_a *aes_saved(const struct dsc$descriptor_a *ctx);
const struct dsc$descriptor_a *aes_decrypt_keys(const struct dsc$descriptor_a *ctx);
const struct dsc$descriptor_a *aes_batch(const struct dsc$descriptor_a *ctx);
const struct dsc$descriptor_a *aes_round_keys(const struct dsc$descriptor_a *ctx);
unsigned int aes_rounds(const struct dsc$descriptor_a *ctx);
/* aes_x64.c: the processor's instructions, for aes.c and gcm.c */
unsigned int cr_cpu_aes(void);
void aesx_encrypt_batch(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *io);
void aesx_gctr(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *j0,
               const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);
void aesx_ghash(const struct dsc$descriptor_a *hy, const struct dsc64$descriptor *data);
void aesx_decrypt_keys(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *dkb);
void aesx_decrypt_batch(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *io);
void aesx_cbc_encrypt(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                      const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);
void aesx_cbc_decrypt(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                      const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);

/* prehash.c: the pre-hash functions of HashML-DSA and HashSLH-DSA */
size_t ph_len(unsigned int ph);
void ph_oid(unsigned int ph, const struct dsc$descriptor_a *dst, size_t off);
unsigned int ph_digest(unsigned int ph, const struct dsc64$descriptor *msg, const struct dsc$descriptor_a *dst,
                       size_t off);

/* kdf.c: PBKDF2 whose salt is two strings one after the other (RFC 8009:
 * the enctype's name and a zero byte in front of the caller's salt) */
unsigned int pbkdf2_salt2(unsigned int alg, const struct dsc$descriptor *password, const struct dsc$descriptor *salt1,
                          const struct dsc$descriptor *salt2, unsigned int iterations, struct dsc$descriptor *dk);

#endif
