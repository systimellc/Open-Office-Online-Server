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
 * descrip.c - VRT$ARRAY_xxx: contiguous (CLASS_A) and non-contiguous
 * (CLASS_NCA) array descriptors
 *
 * Element address, OpenVMS calling standard:
 *   CLASS_A   : A0 + L * linear index (row or column order, multipliers)
 *   CLASS_NCA : A0 + S1*I1 + ... + Sn*In  (byte strides S)
 * Internally both are reduced to byte strides.
 */
#include "vrt_int.h"
#include <limits.h>

typedef DSC$DESCRIPTOR_A_TYPE(1) dsc_a1;
_Static_assert(offsetof(dsc_a1, dsc$a_a0) == sizeof(struct dsc$descriptor_a),
               "Block 2 must follow Block 1");
_Static_assert(sizeof(struct dsc$descriptor) == 16, "descriptor layout");
/* check() below asks one thing of dsc$b_dimct, that it is not 0: a byte
 * holds nothing above VRT$K_MAX_DIMCT. A smaller limit would need its
 * comparison back. */
_Static_assert(VRT$K_MAX_DIMCT == 255, "dsc$b_dimct is a byte: every value but 0 is a number of dimensions");
/* The limit was DSC$K_MAX_DIMCT, in descrip.h, up to the server's 1.0.1950:
 * a name of OpenVMS's form for a constant OpenVMS does not have
 * (vrt$routines.h says more). A header taken over from another VMSRT tree
 * may still define it, and then the limit would have two names here. */
#ifdef DSC$K_MAX_DIMCT
#error "DSC$K_MAX_DIMCT is not a name of OpenVMS: the limit is VRT$K_MAX_DIMCT, in vrt$routines.h"
#endif

/*
 * Block 2 (A0, multipliers or strides) and Block 3 (bounds) are reached
 * through computed addresses, not through struct members: in the calling
 * standard Block 3 starts directly after the dimct multipliers, so its
 * offset depends on dimct. A struct sized for the maximum dimension count
 * would put the bounds at the wrong place for a descriptor built by another
 * language. The flags byte is read with a byte copy because <descrip.h> declares
 * it as a bit-field struct, whose layout C leaves to the compiler.
 */
#define HDR(d) ((const struct dsc$descriptor_a *) (d))

/*
* Function: a0p
*
* Description: The address of the A0 field of an array descriptor (Block 2: the
*              address of the element with all subscripts 0), which follows the
*              fixed part of the descriptor (Block 1).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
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
static char **a0p(const void *d)
{
    return (char **) ((char *) d + sizeof(struct dsc$descriptor_a));
}

/*
* Function: coefp
*
* Description: The address of the first multiplier of an array descriptor
*              (Block 2, after A0). There are dsc$b_dimct of them.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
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
static int *coefp(const void *d)
{
    return (int *) ((char *) d + sizeof(struct dsc$descriptor_a) + sizeof(char *));
}

/*
* Function: boundp
*
* Description: The address of the bounds of an array descriptor (Block 3):
*              directly after the dsc$b_dimct multipliers, so its place depends
*              on the dimension count.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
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
static int *boundp(const void *d)
{
    return coefp(d) + HDR(d)->dsc$b_dimct;
}

/*
* Function: aflags
*
* Description: The flags byte (dsc$b_aflags) of an array descriptor, read with
*              a byte copy: <descrip.h> declares it as a bit-field structure,
*              whose layout C leaves to the compiler.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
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
static unsigned char aflags(const void *d)
{
    unsigned char b;
    vrt$$move(&b, &HDR(d)->dsc$b_aflags, 1);
    return b;
}

/*
* Function: set_aflags
*
* Description: Stores b as the flags byte (dsc$b_aflags) of an array
*              descriptor, with a byte copy (see aflags).
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       d          void *         -               IN/OUT
*       b          unsigned char  -               IN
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
static void set_aflags(void *d, unsigned char b)
{
    vrt$$move(&((struct dsc$descriptor_a *) d)->dsc$b_aflags, &b, 1);
}

/*
* Function: elem_bytes
*
* Description: The size of one element of the array described by d in bytes.
*              For packed decimal dsc$w_length counts digits: n digits and the
*              sign nibble take n/2 + 1 bytes (calling standard).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       One exit: the size in a variable
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t elem_bytes(const void *d)
{
    size_t bytes = HDR(d)->dsc$w_length;
    if (HDR(d)->dsc$b_dtype == DSC$K_DTYPE_P)        /* packed decimal   */
        bytes = (size_t) HDR(d)->dsc$w_length / 2 + 1;
    return bytes;
}

/*
* Function: check
*
* Description: SS$_NORMAL if d, given to the routine named routine, is an array
*              descriptor this module can work with: class A or NCA, 1 to
*              VRT$K_MAX_DIMCT dimensions, with multipliers (FL_COEFF -
*              addresses are computed from them; SS$_BADPARAM without) and not
*              an aligned bit string (SS$_UNSUPPORTED). No descriptor, another
*              class or another number of dimensions is a program error and
*              ends the process (vrt$$fatal).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       routine    char *    const           IN
*       d          void *    const           IN
*
* Side effects: Through vrt$$fatal: changes g_fatal_entered; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       What no array descriptor can be ends the process, in the routine named
*   2026-12-28  Bruli       Claude       A descriptor has 1 to 255 dimensions, as on OpenVMS (the limit was 31)
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int check(const char *routine, const void *d)
{
    unsigned int s = SS$_NORMAL;
    /* What no array descriptor can be is a program error - no descriptor,
     * a class that is no array class, a number of dimensions outside 1 to
     * VRT$K_MAX_DIMCT (255, all a byte holds: 0 is the one number that is
     * outside): it ends the process (vrt$routines.h, "program
     * errors"). What an array descriptor may be but this module does not
     * work with - no multipliers, an aligned bit string - is answered with
     * a status, as it always was. */
    if (!d) vrt$$fatal(routine, SS$_ACCVIO, "no descriptor: the pointer to it is NULL", d, 0);
    if (HDR(d)->dsc$b_class != DSC$K_CLASS_A && HDR(d)->dsc$b_class != DSC$K_CLASS_NCA)
        vrt$$fatal(routine, SS$_BADPARAM, "the class is no array class (A, NCA)", d, 32);
    if (HDR(d)->dsc$b_dimct < 1)
        vrt$$fatal(routine, SS$_BADPARAM, "the number of dimensions is not 1 to 255", d, 32);
    if (!(aflags(d) & DSC$M_FL_COEFF)) s = SS$_BADPARAM;
    else if (HDR(d)->dsc$b_dtype == DSC$K_DTYPE_V) s = SS$_UNSUPPORTED;
    return s;
}

/*
 * CLASS_A stores multipliers (elements per dimension, ub - lb + 1); the
 * byte stride of a dimension is the product of the multipliers of the
 * dimensions that vary faster, times the element size. Row major (BASIC, C,
 * Pascal) lets the last subscript vary fastest, FL_COLUMN (Fortran) the
 * first. CLASS_NCA stores the byte strides directly. Strides are computed
 * in 64 bits so that the products cannot overflow an int.
 */
/*
* Function: strides
*
* Description: The byte stride of every dimension of the array described by d,
*              into st: an NCA descriptor's multipliers as they are; for class
*              A computed from the multipliers and the element size, in row or
*              column order (DSC$M_FL_COLUMN).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          void *     const           IN
*       st         int64_t *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The three layouts are three branches; no early return
*
* Copyright: (C) Bruli, 2026
*
*/
static void strides(const void *d, int64_t *st)
{
    int n = HDR(d)->dsc$b_dimct, k;
    const int *c = coefp(d);
    if (HDR(d)->dsc$b_class == DSC$K_CLASS_NCA) {
        for (k = 0; k < n; k++) st[k] = c[k];
    } else if (aflags(d) & DSC$M_FL_COLUMN) {
        st[0] = (int64_t) elem_bytes(d);
        for (k = 1; k < n; k++) st[k] = st[k - 1] * c[k - 1];
    } else {
        st[n - 1] = (int64_t) elem_bytes(d);
        for (k = n - 2; k >= 0; k--) st[k] = st[k + 1] * c[k + 1];
    }
}

/*
* Function: vrt$array_init
*
* Description: Build an array descriptor (storage DSC$K_A_SIZE(dimct) bytes).
*              class_code DSC$K_CLASS_A (multipliers) or DSC$K_CLASS_NCA
*              (strides); column_major != 0 stores by columns (FORTRAN order).
*
* Parameters:
*
*       Parameter       Datatype      const/volatile  Input/Output/Both
*       desc            void *        -               IN/OUT
*       class_code      unsigned int  -               IN
*       dtype           unsigned int  -               IN
*       element_length  unsigned int  -               IN
*       base            char *        -               IN/OUT
*       dimct           unsigned int  -               IN
*       lb              int *         const           IN
*       ub              int *         const           IN
*       column_major    int           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       Up to 255 dimensions, all the descriptor's byte holds (the limit was 31)
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_init(void *desc, unsigned int class_code,
                            unsigned int dtype, unsigned int element_length,
                            char *base, unsigned int dimct,
                            const int *lb, const int *ub, int column_major)
{
    struct dsc$descriptor_a *d = (struct dsc$descriptor_a *) desc;
    int64_t st[VRT$K_MAX_DIMCT], off = 0;
    uint64_t total;
    unsigned int k;
    int *c, *b;

    if (!d || !lb || !ub) return SS$_ACCVIO;
    if ((class_code != DSC$K_CLASS_A && class_code != DSC$K_CLASS_NCA) ||
        dimct < 1 || dimct > VRT$K_MAX_DIMCT || element_length < 1 ||
        element_length > 65535 || dtype == DSC$K_DTYPE_V)
        return SS$_BADPARAM;
    vrt$$fill(d, 0, DSC$K_A_SIZE(dimct));
    d->dsc$w_length = (unsigned short) element_length;
    d->dsc$b_dtype = (unsigned char) dtype;
    /* built as CLASS_A first so that strides() can derive the byte strides
     * from the multipliers; an NCA descriptor gets them afterwards */
    d->dsc$b_class = DSC$K_CLASS_A;     /* multipliers first, see below */
    d->dsc$a_pointer = base;
    d->dsc$b_dimct = (unsigned char) dimct;
    set_aflags(d, DSC$M_FL_COEFF | DSC$M_FL_BOUNDS |
                  (column_major ? DSC$M_FL_COLUMN : 0));
    c = coefp(d);
    b = boundp(d);
    total = elem_bytes(d);
    for (k = 0; k < dimct; k++) {
        /* in 64 bits: ub - lb + 1 overflows an int for extreme bounds */
        int64_t cnt = (int64_t) ub[k] - lb[k] + 1;
        if (cnt < 1 || cnt > INT_MAX) return SS$_BADPARAM;
        c[k] = (int) cnt;
        b[2 * k] = lb[k];
        b[2 * k + 1] = ub[k];
        total *= (uint64_t) c[k];
        /* dsc$l_arsize is a longword: refuse arrays it cannot describe */
        if (total > 0xFFFFFFFFull) return SS$_BADPARAM;
    }
    d->dsc$l_arsize = (unsigned int) total;
    strides(d, st);
    if (class_code == DSC$K_CLASS_NCA) {
        /* NCA strides are signed longwords; an array of more than 2 GB can
         * have a stride that does not fit */
        for (k = 0; k < dimct; k++) {
            if (st[k] > INT_MAX) return SS$_BADPARAM;
            c[k] = (int) st[k];
        }
        d->dsc$b_class = DSC$K_CLASS_NCA;
        /* an NCA's strides already encode the order; FL_COLUMN would be read
         * as a second, contradicting statement of it */
        set_aflags(d, aflags(d) & ~DSC$M_FL_COLUMN);
    }
    /*
     * A0 is the virtual origin, the address the element with all subscripts 0
     * would have; element address = A0 + sum(sub[k] * stride[k]) with no
     * subtraction of lower bounds (calling standard). A0 may lie outside the
     * array, so it is computed in uintptr_t: pointer arithmetic outside an
     * object is undefined behaviour in C.
     */
    for (k = 0; k < dimct; k++) off += (int64_t) lb[k] * st[k];
    *a0p(d) = (char *) ((uintptr_t) base - (uintptr_t) off);
    return SS$_NORMAL;
}

/*
* Function: vrt$array_bounds
*
* Description: The lower and upper bound of dimension dim (1-based) of the
*              array described by desc, into lower_bound and upper_bound (each
*              optional). SS$_NORMAL; SS$_BADPARAM for a dimension the
*              descriptor does not have, SS$_UNSUPPORTED for a descriptor
*              without bounds, or the status of the descriptor check.
*
* Parameters:
*
*       Parameter    Datatype      const/volatile  Input/Output/Both
*       desc         void *        const           IN
*       dim          unsigned int  -               IN
*       lower_bound  int *         -               OUT
*       upper_bound  int *         -               OUT
*
* Side effects: Through check: changes g_fatal_entered; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_bounds(const void *desc, unsigned int dim,
                              int *lower_bound, int *upper_bound)
{
    unsigned int s = check("VRT$ARRAY_BOUNDS", desc);
    if (!VRT$OK(s)) return s;
    if (dim < 1 || dim > HDR(desc)->dsc$b_dimct) return SS$_BADPARAM;
    if (!(aflags(desc) & DSC$M_FL_BOUNDS)) return SS$_UNSUPPORTED;
    if (lower_bound) *lower_bound = boundp(desc)[2 * (dim - 1)];
    if (upper_bound) *upper_bound = boundp(desc)[2 * (dim - 1) + 1];
    return SS$_NORMAL;
}

/*
* Function: vrt$array_count
*
* Description: The number of elements of the array described by desc (the
*              product of the extents of its dimensions), into count.
*              SS$_NORMAL; SS$_UNSUPPORTED for a descriptor without bounds,
*              SS$_BADPARAM for an empty extent, or the status of the
*              descriptor check.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       desc       void *      const           IN
*       count      uint64_t *  -               OUT
*
* Side effects: Through check: changes g_fatal_entered; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_count(const void *desc, uint64_t *count)
{
    unsigned int s = check("VRT$ARRAY_COUNT", desc), k;
    uint64_t n = 1;
    if (!VRT$OK(s)) return s;
    if (!(aflags(desc) & DSC$M_FL_BOUNDS)) return SS$_UNSUPPORTED;
    for (k = 0; k < HDR(desc)->dsc$b_dimct; k++) {
        int64_t cnt = (int64_t) boundp(desc)[2 * k + 1] - boundp(desc)[2 * k] + 1;
        if (cnt < 1) return SS$_BADPARAM;    /* not a descriptor of ours */
        n *= (uint64_t) cnt;
    }
    if (count) *count = n;
    return SS$_NORMAL;
}

/*
* Function: vrt$array_elem
*
* Description: The calling standard leaves subscript checking to the language;
*              here every subscript is checked whenever the descriptor carries
*              bounds, so an out-of-range subscript returns SS$_BADPARAM
*              instead of an address outside the array.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       desc       void *    const           IN
*       sub        int *     const           IN
*       addr       char **   -               OUT
*
* Side effects: Through check: changes g_fatal_entered; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_elem(const void *desc, const int *sub, char **addr)
{
    unsigned int s = check("VRT$ARRAY_ELEM", desc), k, n;
    int64_t st[VRT$K_MAX_DIMCT], off = 0;
    if (!VRT$OK(s)) return s;
    if (!sub || !addr) return SS$_ACCVIO;
    n = HDR(desc)->dsc$b_dimct;
    if (aflags(desc) & DSC$M_FL_BOUNDS)
        for (k = 0; k < n; k++)
            if (sub[k] < boundp(desc)[2 * k] || sub[k] > boundp(desc)[2 * k + 1])
                return SS$_BADPARAM;
    strides(desc, st);
    for (k = 0; k < n; k++) off += (int64_t) sub[k] * st[k];
    *addr = (char *) ((uintptr_t) *a0p(desc) + (uintptr_t) off);
    return SS$_NORMAL;
}

/*
 * The visiting order follows the subscripts, not the storage: row major,
 * column major and NCA sections are all visited in the same order, which
 * is what vrt$array_copy() needs to pair elements between differently
 * laid-out arrays.
 */
/*
* Function: odo_next
*
* Description: next subscript tuple, last dimension fastest; 0 after the last
*              one
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          void *    const           IN
*       sub        int *     -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The loop ends by its condition, one exit; stands before vrt$array_iterate
*
* Copyright: (C) Bruli, 2026
*
*/
static int odo_next(const void *d, int *sub)
{
    unsigned int k = HDR(d)->dsc$b_dimct;
    int stepped = 0;
    /* Like an odometer, from the last subscript: one that is below its
     * upper bound moves on by one, and that is the step. One that is at
     * its upper bound goes back to its lower bound, and the subscript
     * before it is looked at. When all have gone back, there was no next
     * tuple. */
    while (!stepped && k-- > 0) {
        if (sub[k] < boundp(d)[2 * k + 1]) {
            sub[k]++;
            stepped = 1;
        } else {
            sub[k] = boundp(d)[2 * k];
        }
    }
    return stepped;
}

/*
* Function: vrt$array_iterate
*
* Description: odometer over all subscripts, first dimension varies slowest
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       desc       void *        const           IN
*       cb         vrt$array_cb  -               IN
*       arg        void *        -               IN/OUT
*
* Side effects: Calls cb, which the caller passed: what that does is the
*               caller's.
*               Through check: changes g_fatal_entered; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The walk ends by its condition and steps with odo_next; no break
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_iterate(const void *desc, vrt$array_cb cb, void *arg)
{
    unsigned int s = check("VRT$ARRAY_ITERATE", desc), n, k;
    int sub[VRT$K_MAX_DIMCT];
    int64_t st[VRT$K_MAX_DIMCT];
    int more = 1;
    if (!VRT$OK(s)) return s;
    if (!cb) return SS$_ACCVIO;
    if (!(aflags(desc) & DSC$M_FL_BOUNDS)) return SS$_UNSUPPORTED;
    n = HDR(desc)->dsc$b_dimct;
    strides(desc, st);
    for (k = 0; k < n; k++) sub[k] = boundp(desc)[2 * k];
    /* every element in turn (odo_next), as long as the callback succeeds:
     * its first failure ends the walk and is the result */
    while (more && VRT$OK(s)) {
        int64_t off = 0;
        for (k = 0; k < n; k++) off += (int64_t) sub[k] * st[k];
        s = cb((char *) ((uintptr_t) *a0p(desc) + (uintptr_t) off), sub, arg);
        if (VRT$OK(s)) more = odo_next(desc, sub);
    }
    return VRT$OK(s) ? SS$_NORMAL : s;
}

/*
* Function: vrt$array_section
*
* Description: A section is a view, not a copy: an NCA descriptor over the
*              source's memory whose strides are the source strides times the
*              step. The section keeps the first selected subscript as its
*              lower bound and numbers the selected elements consecutively from
*              there; A0 is recomputed so that the usual formula A0 + sum(sub *
*              stride) lands on the right source element. dsc$l_arsize is
*              informational for NCA and saturates at the longword limit.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       nca        void *    -               IN/OUT
*       src        void *    const           IN
*       lo         int *     const           IN
*       hi         int *     const           IN
*       step       int *     const           IN
*
* Side effects: Through check: changes g_fatal_entered; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_section(void *nca, const void *src, const int *lo,
                               const int *hi, const int *step)
{
    struct dsc$descriptor_a *d = (struct dsc$descriptor_a *) nca;
    unsigned int s = check("VRT$ARRAY_SECTION", src), n, k;
    int64_t st[VRT$K_MAX_DIMCT], start = 0, a0off = 0;
    uint64_t total;
    int *c, *b;

    if (!VRT$OK(s)) return s;
    if (!nca) return SS$_ACCVIO;
    if (!(aflags(src) & DSC$M_FL_BOUNDS)) return SS$_UNSUPPORTED;
    n = HDR(src)->dsc$b_dimct;
    strides(src, st);
    vrt$$fill(d, 0, DSC$K_A_SIZE(n));
    d->dsc$w_length = HDR(src)->dsc$w_length;
    d->dsc$b_dtype = HDR(src)->dsc$b_dtype;
    d->dsc$b_class = DSC$K_CLASS_NCA;
    d->dsc$b_scale = HDR(src)->dsc$b_scale;
    d->dsc$b_digits = HDR(src)->dsc$b_digits;
    d->dsc$b_dimct = (unsigned char) n;
    set_aflags(d, DSC$M_FL_COEFF | DSC$M_FL_BOUNDS);
    c = coefp(d);
    b = boundp(d);
    total = elem_bytes(src);
    for (k = 0; k < n; k++) {
        int l = boundp(src)[2 * k], u = boundp(src)[2 * k + 1];
        int f = lo ? lo[k] : l, t = hi ? hi[k] : u, sp = step ? step[k] : 1;
        int cnt;
        if (sp == 0 || f < l || f > u || t < l || t > u) return SS$_BADPARAM;
        if ((sp > 0 && t < f) || (sp < 0 && t > f)) return SS$_BADPARAM;
        cnt = (t - f) / sp + 1;
        if (st[k] * sp > INT_MAX || st[k] * sp < INT_MIN) return SS$_BADPARAM;
        c[k] = (int) (st[k] * sp);
        b[2 * k] = f;
        b[2 * k + 1] = f + cnt - 1;
        start += (int64_t) f * st[k];
        a0off += (int64_t) f * c[k];
        total *= (uint64_t) cnt;
    }
    d->dsc$l_arsize = total > 0xFFFFFFFFull ? 0xFFFFFFFFu : (unsigned int) total;
    d->dsc$a_pointer = (char *) ((uintptr_t) *a0p(src) + (uintptr_t) start);
    *a0p(d) = (char *) ((uintptr_t) d->dsc$a_pointer - (uintptr_t) a0off);
    return SS$_NORMAL;
}

/*
* Function: extent
*
* Description: lowest and highest byte address (exclusive) that the array
*              touches
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       d          void *       const           IN
*       st         int64_t *    const           IN
*       lo         uintptr_t *  -               OUT
*       hi         uintptr_t *  -               OUT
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
static void extent(const void *d, const int64_t *st, uintptr_t *lo, uintptr_t *hi)
{
    unsigned int k, n = HDR(d)->dsc$b_dimct;
    int64_t mn = 0, mx = 0;
    for (k = 0; k < n; k++) {
        int64_t a = (int64_t) boundp(d)[2 * k] * st[k];
        int64_t b = (int64_t) boundp(d)[2 * k + 1] * st[k];
        mn += a < b ? a : b;
        mx += a < b ? b : a;
    }
    *lo = (uintptr_t) *a0p(d) + (uintptr_t) mn;
    *hi = (uintptr_t) *a0p(d) + (uintptr_t) mx + elem_bytes(d);
}

/*
* Function: elem_at
*
* Description: The address of the element with the zero-based subscripts sub of
*              an array descriptor, from A0 and the byte strides st (one per
*              dimension).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          void *     const           IN
*       sub        int *      const           IN
*       st         int64_t *  const           IN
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
static char *elem_at(const void *d, const int *sub, const int64_t *st)
{
    unsigned int k;
    int64_t off = 0;
    for (k = 0; k < HDR(d)->dsc$b_dimct; k++) off += (int64_t) sub[k] * st[k];
    return (char *) ((uintptr_t) *a0p(d) + (uintptr_t) off);
}

/*
* Function: vrt$array_copy
*
* Description: Element by element in subscript order, so source and destination
*              may have different layouts (row/column major, sections with
*              steps) as long as the element counts and sizes match. The result
*              is that of an array assignment: as if the whole source were read
*              before anything is written. When the two arrays share memory (a
*              section and its own array, two overlapping sections), copying in
*              place could read elements that were already overwritten, so the
*              source goes through a temporary block of the default zone first.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       dst        void *    -               IN/OUT
*       src        void *    const           IN
*
* Side effects: Through lib$free_vm_64, lib$get_vm_64, vrt$array_count: changes
*               g_default_once, g_fatal_entered and g_reg; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Overlapping or not are two branches; success has one exit
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_copy(void *dst, const void *src)
{
    unsigned int s, k, nd, ns;
    uint64_t cd, cs, i;
    /* Subscripts and strides of both arrays, for the most dimensions a
     * descriptor has: 6 KB, more than a page of stack. A compiler for
     * Windows puts its probe of the stack in front of such a routine (the
     * server lists it for this module: test/os_calls.txt, "compiler"). */
    int sd[VRT$K_MAX_DIMCT], ss[VRT$K_MAX_DIMCT];
    int64_t std[VRT$K_MAX_DIMCT], sts[VRT$K_MAX_DIMCT];
    uintptr_t dlo, dhi, slo, shi;
    size_t len;
    char *tmp = NULL;
    uint64_t tbytes = 0;

    if (!VRT$OK(s = vrt$array_count(dst, &cd))) return s;
    if (!VRT$OK(s = vrt$array_count(src, &cs))) return s;
    if (cd != cs || elem_bytes(dst) != elem_bytes(src)) return SS$_BADPARAM;
    len = elem_bytes(src);
    nd = HDR(dst)->dsc$b_dimct;
    ns = HDR(src)->dsc$b_dimct;
    strides(dst, std);
    strides(src, sts);
    for (k = 0; k < nd; k++) sd[k] = boundp(dst)[2 * k];
    for (k = 0; k < ns; k++) ss[k] = boundp(src)[2 * k];
    extent(dst, std, &dlo, &dhi);
    extent(src, sts, &slo, &shi);
    if (dlo < shi && slo < dhi) {                  /* the arrays overlap */
        tbytes = cs * len;
        if (!VRT$OK(s = lib$get_vm_64(&tbytes, &tmp, NULL))) return s;
        for (i = 0; i < cs; i++, odo_next(src, ss))
            vrt$$move(tmp + i * len, elem_at(src, ss, sts), len);
        for (i = 0; i < cs; i++, odo_next(dst, sd))
            vrt$$move(elem_at(dst, sd, std), tmp + i * len, len);
        lib$free_vm_64(&tbytes, &tmp, NULL);
    } else {
        for (i = 0; i < cs; i++) {
            vrt$$move(elem_at(dst, sd, std), elem_at(src, ss, sts), len);
            odo_next(dst, sd);
            odo_next(src, ss);
        }
    }
    return SS$_NORMAL;
}

/*
* Function: vrt$array_alloc
*
* Description: Descriptor and data in one zone block: one allocation, one free,
*              and the zone's header/trailer checks cover the data. The data
*              starts at a 16-byte boundary after the descriptor.
*
* Parameters:
*
*       Parameter       Datatype             const/volatile  Input/Output/Both
*       zone_id         unsigned int *       const           IN
*       dtype           unsigned int         -               IN
*       element_length  unsigned int         -               IN
*       dimct           unsigned int         -               IN
*       lb              int *                const           IN
*       ub              int *                const           IN
*       column_major    int                  -               IN
*       out             dsc$descriptor_a **  -               OUT
*
* Side effects: Through lib$get_vm_64: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       The scratch descriptor is declared as one, not as bytes cast to one
*   2026-12-29  Bruli       Claude       The limit of dimensions has VMSRT's name, VRT$K_MAX_DIMCT
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_alloc(const unsigned int *zone_id, unsigned int dtype,
                             unsigned int element_length, unsigned int dimct,
                             const int *lb, const int *ub, int column_major,
                             struct dsc$descriptor_a **out)
{
    /* a descriptor of the most dimensions there are, to learn the size of
     * the data from: declared as one, so that it is aligned as one */
    DSC$DESCRIPTOR_A_TYPE(VRT$K_MAX_DIMCT) tmp;
    struct dsc$descriptor_a *t = (struct dsc$descriptor_a *) &tmp;
    size_t dsz;
    uint64_t total;
    char *mem = NULL;
    unsigned int s;

    if (!out) return SS$_ACCVIO;
    s = vrt$array_init(t, DSC$K_CLASS_A, dtype, element_length, NULL, dimct,
                       lb, ub, column_major);
    if (!VRT$OK(s)) return s;
    dsz = VRT$ALIGN_UP(DSC$K_A_SIZE(dimct), 16);
    total = dsz + t->dsc$l_arsize;
    s = lib$get_vm_64(&total, &mem, zone_id);
    if (!VRT$OK(s)) return s;
    vrt$$fill(mem, 0, (size_t) total);
    s = vrt$array_init(mem, DSC$K_CLASS_A, dtype, element_length, mem + dsz,
                       dimct, lb, ub, column_major);
    *out = (struct dsc$descriptor_a *) mem;
    return s;
}

/*
* Function: vrt$array_free
*
* Description: Gives an array made by vrt$array_alloc back to zone zone_id,
*              descriptor and data in one block. LIB$_BADBLOADR for a
*              descriptor whose data does not lie right behind it (not made
*              there); otherwise the status of the check or of LIB$FREE_VM_64.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone_id    unsigned int *      const           IN
*       d          dsc$descriptor_a *  -               IN/OUT
*
* Side effects: Can give the memory of d back (it is empty then).
*               Through check, lib$free_vm_64, vrt$$fatal: changes
*               g_default_once, g_fatal_entered and g_reg; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor that is no array descriptor ends the process (check)
*   2026-12-11  Bruli       Claude       An array VRT$ARRAY_ALLOC did not make ends the process (was LIB$_BADBLOADR)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$array_free(const unsigned int *zone_id,
                            struct dsc$descriptor_a *d)
{
    unsigned int s = check("VRT$ARRAY_FREE", d);
    uint64_t total;
    if (!VRT$OK(s)) return s;
    /* only a descriptor made by vrt$array_alloc() has its data right behind
     * it; anything else would make us free a block we did not allocate - a
     * descriptor this routine does not take, a program error that ends the
     * process (vrt$routines.h, "program errors") */
    if (d->dsc$a_pointer != (char *) d + VRT$ALIGN_UP(DSC$K_A_SIZE(d->dsc$b_dimct), 16))
        vrt$$fatal("VRT$ARRAY_FREE", LIB$_BADBLOADR, "an array that VRT$ARRAY_ALLOC did not make", d, 32);
    total = VRT$ALIGN_UP(DSC$K_A_SIZE(d->dsc$b_dimct), 16) + d->dsc$l_arsize;
    return lib$free_vm_64(&total, &d, zone_id);
}

VRT$UPPER(vrt$array_init,    VRT$ARRAY_INIT);
VRT$UPPER(vrt$array_elem,    VRT$ARRAY_ELEM);
VRT$UPPER(vrt$array_bounds,  VRT$ARRAY_BOUNDS);
VRT$UPPER(vrt$array_count,   VRT$ARRAY_COUNT);
VRT$UPPER(vrt$array_iterate, VRT$ARRAY_ITERATE);
VRT$UPPER(vrt$array_section, VRT$ARRAY_SECTION);
VRT$UPPER(vrt$array_copy,    VRT$ARRAY_COPY);
VRT$UPPER(vrt$array_alloc,   VRT$ARRAY_ALLOC);
VRT$UPPER(vrt$array_free,    VRT$ARRAY_FREE);
