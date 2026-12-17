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
 * bn.c - numbers modulo m in constant time (bn.h says what and why).
 *
 * A number is nl limbs of 32 bits, least significant first, nl = the
 * modulus's length in 32-bit words. Products of two limbs and the sums
 * around them fit 64 bits: (2^32 - 1)^2 + 2 (2^32 - 1) = 2^64 - 1.
 *
 * Montgomery multiplication (interleaved multiplication and reduction):
 * with R = 2^(32 nl) and m' = -m^-1 mod 2^32, mont(a, b) = a b R^-1 mod
 * m. Each of the nl rounds adds a b_i to the accumulator t and, in the
 * same pass over the limbs, a multiple q m of the modulus that makes the
 * lowest limb zero, and shifts t down a limb; each of the two sums has
 * its own carry, and each fits 64 bits for the reason above. For a, b < m
 * the result is below 2m; one subtraction of m, chosen by a mask, brings
 * it below m. A number in normal form enters as mont(a, R^2) = a R
 * (Montgomery form) and leaves as mont(a R, 1) = a; R^2 mod m is made
 * once, in bn_new.
 *
 * Reduction of a longer number (bn_load): bit by bit from the top - the
 * remainder doubled, the bit added, m subtracted under a mask when the
 * remainder reached it - the long division of school, in binary, with the
 * same steps for every value. R^2 mod m is the same walk over the bits of
 * 2^(64 nl).
 *
 * Exponentiation: a fixed window of 4 bits. The table holds a^0 .. a^15 in
 * Montgomery form; for every window of the exponent, from the top: four
 * squarings, then a multiplication by the entry the window names, read by
 * going over all 16 entries and keeping the one a mask selects. A window
 * of zero multiplies by a^0 = R mod m, so every window costs the same.
 *
 * The context (cr.h) is a set of arrays in the crypto zone, sized for the
 * longest modulus of its class (4096 or 8192 bits), the loops running over
 * the modulus's own nl limbs:
 *
 *   BF_VARS  quadwords: nl, the modulus's bits, m', the registers' count
 *   BF_M     longwords: m
 *   BF_NUM   longwords: the numbers, nl limbs each - the registers, then
 *            the table (16), R^2 mod m, a work number
 *   BF_T     longwords: the accumulator of a multiplication (nl + 1)
 *   BF_U     longwords: a remainder or a difference (nl + 1)
 */
#include "bn.h"
#include "cr_int.h"

#define BF_VARS 1
#define BF_M    2
#define BF_NUM  3
#define BF_T    4
#define BF_U    5

#define BV_NL   0
#define BV_BITS 1
#define BV_M0   2
#define BV_REGS 3

#define LIMBS_S 128                    /* up to 4096 bits */
#define LIMBS_L 256                    /* up to 8192 bits */
#define N_ALL   (BN_MAXREGS + 18)      /* registers, table, R^2, work */

static const unsigned int k_bn_layout_s[] = {
    DSC$K_DTYPE_QU, 4, 0,                       /* BF_VARS */
    DSC$K_DTYPE_LU, LIMBS_S, 0,                 /* BF_M    */
    DSC$K_DTYPE_LU, N_ALL * LIMBS_S, 0,         /* BF_NUM  */
    DSC$K_DTYPE_LU, LIMBS_S + 1, 0,             /* BF_T    */
    DSC$K_DTYPE_LU, LIMBS_S + 1, 0              /* BF_U    */
};
CR$TABLE(k_bn_lay_s, DSC$K_DTYPE_LU, 4, k_bn_layout_s);

static const unsigned int k_bn_layout_l[] = {
    DSC$K_DTYPE_QU, 4, 0,                       /* BF_VARS */
    DSC$K_DTYPE_LU, LIMBS_L, 0,                 /* BF_M    */
    DSC$K_DTYPE_LU, N_ALL * LIMBS_L, 0,         /* BF_NUM  */
    DSC$K_DTYPE_LU, LIMBS_L + 1, 0,             /* BF_T    */
    DSC$K_DTYPE_LU, LIMBS_L + 1, 0              /* BF_U    */
};
CR$TABLE(k_bn_lay_l, DSC$K_DTYPE_LU, 4, k_bn_layout_l);

/*
* Function: fld
*
* Description: Array f of the context.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_BN, f);
}

/*
* Function: bv
*
* Description: Variable v of BF_VARS.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t bv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, BF_VARS), v);
}

/*
* Function: at
*
* Description: The first limb of number i in BF_NUM; a register (i below the
*              count bn_new was given) or, from there on, the table, R^2 and
*              the work number.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t at(const struct dsc$descriptor_a *ctx, size_t i)
{
    return i * (size_t) bv(ctx, BV_NL);
}

/*
* Function: reg
*
* Description: The first limb of register r - a program error if there is no
*              such register.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t reg(const struct dsc$descriptor_a *ctx, unsigned int r)
{
    PROGRAM_ERROR_IF(r >= bv(ctx, BV_REGS), "big-number register outside its context");
    return at(ctx, r);
}

/*
* Function: n_tab
*
* Description: The index of the table's entry 0, of R^2 mod m and of the work
*              number.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t n_tab(const struct dsc$descriptor_a *ctx)
{
    return (size_t) bv(ctx, BV_REGS);
}

/*
* Function: mask_eq
*
* Description: All ones if a = b, else zero, by arithmetic behind cr_barrier.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint64_t  -               IN
*       b          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t mask_eq(uint64_t a, uint64_t b)
{
    uint64_t d = a ^ b;
    return cr_barrier(((d | (0u - d)) >> 63) - 1u);
}

/*
* Function: mont
*
* Description: The Montgomery product of numbers a and b of BF_NUM (limb
*              offsets) into number d: mont(a, b) = a b R^-1 mod m, for a, b
*              below m (bn.c's head); d may be a or b, since it is written only
*              at the end. Each round adds a b_i and q m in one pass over the
*              limbs, with a carry for each sum - four array accesses per limb
*              instead of seven in two passes. The accumulator and the
*              difference stay in BF_T and BF_U; the public call that used mont
*              wipes them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          size_t              -               IN
*       a          size_t              -               IN
*       b          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static void mont(const struct dsc$descriptor_a *ctx, size_t d, size_t a, size_t b)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM), *m = fld(ctx, BF_M);
    const struct dsc$descriptor_a *t = fld(ctx, BF_T), *u = fld(ctx, BF_U);
    size_t nl = (size_t) bv(ctx, BV_NL), i, j;
    uint32_t m0 = (uint32_t) bv(ctx, BV_M0), bi, q;
    uint64_t s, r, c1, c2, keep;
    for (j = 0; j <= nl; j++) cr_ls(t, j, 0);
    for (i = 0; i < nl; i++) {
        bi = cr_l(num, b + i);
        s = (uint64_t) cr_l(t, 0) + (uint64_t) cr_l(num, a) * bi;
        q = (uint32_t) s * m0;                       /* t + a b_i + q m ends in a zero limb */
        r = (uint64_t) (uint32_t) s + (uint64_t) q * cr_l(m, 0);
        c1 = s >> 32;
        c2 = r >> 32;
        for (j = 1; j < nl; j++) {                   /* (t + a b_i + q m) / 2^32, two carries */
            s = (uint64_t) cr_l(t, j) + (uint64_t) cr_l(num, a + j) * bi + c1;
            r = (uint64_t) (uint32_t) s + (uint64_t) q * cr_l(m, j) + c2;
            cr_ls(t, j - 1, (uint32_t) r);
            c1 = s >> 32;
            c2 = r >> 32;
        }
        s = (uint64_t) cr_l(t, nl) + c1 + c2;
        cr_ls(t, nl - 1, (uint32_t) s);
        cr_ls(t, nl, (uint32_t) (s >> 32));
    }
    c1 = 0;                                          /* u = t - m, and its borrow */
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(t, j) - cr_l(m, j) - c1;
        cr_ls(u, j, (uint32_t) s);
        c1 = s >> 63;
    }
    c1 = ((uint64_t) cr_l(t, nl) - c1) >> 63;        /* 1: t < m, keep t */
    keep = cr_barrier(0u - c1);
    for (j = 0; j < nl; j++) cr_ls(num, d + j, (uint32_t) ((cr_l(t, j) & keep) | (cr_l(u, j) & ~keep)));
}

/*
* Function: double_add
*
* Description: BF_U = 2 BF_U + bit, then m taken off under a mask if that
*              reached m: one step of the reduction (bn.c's head). BF_U holds
*              nl + 1 limbs and is below m before the step; BF_T takes the
*              difference.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       bit        uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
static void double_add(const struct dsc$descriptor_a *ctx, uint32_t bit)
{
    const struct dsc$descriptor_a *m = fld(ctx, BF_M), *t = fld(ctx, BF_T), *u = fld(ctx, BF_U);
    size_t nl = (size_t) bv(ctx, BV_NL), j;
    uint32_t carry = bit, x;
    uint64_t s, c = 0, keep;
    for (j = 0; j <= nl; j++) {                      /* u = 2u + bit */
        x = cr_l(u, j);
        cr_ls(u, j, (x << 1) | carry);
        carry = x >> 31;
    }
    for (j = 0; j < nl; j++) {                       /* t = u - m */
        s = (uint64_t) cr_l(u, j) - cr_l(m, j) - c;
        cr_ls(t, j, (uint32_t) s);
        c = s >> 63;
    }
    s = (uint64_t) cr_l(u, nl) - c;
    cr_ls(t, nl, (uint32_t) s);
    keep = cr_barrier(0u - (s >> 63));               /* all ones: u < m, keep u */
    for (j = 0; j <= nl; j++) cr_ls(u, j, (uint32_t) ((cr_l(u, j) & keep) | (cr_l(t, j) & ~keep)));
}

/*
* Function: bn_new
*
* Description: A new context (bn.h): the modulus's length found (public), the
*              checks of a modulus, the limbs of m, m' by Newton's iteration,
*              R^2 mod m by doubling 1 for 64 nl steps.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       m          dsc64$descriptor *  const           IN
*       nregs      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if m is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int bn_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *m, unsigned int nregs)
{
    DSC64_IN(m);
    uint64_t len = cr_dspan(m, 0, 0), first = 0, i;
    unsigned int st = CR$_BADKEY, bits = 0, top;
    size_t nl, j;
    uint32_t inv;
    PROGRAM_ERROR_IF(nregs < 1 || nregs > BN_MAXREGS, "big-number context with 0 or more than 16 registers");
    while (first < len && cr_db(m, first) == 0) first++;       /* the modulus is public */
    if (first < len) {
        top = cr_db(m, first);
        bits = (unsigned int) (8 * (len - first - 1));
        while (top != 0) {
            bits++;
            top >>= 1;
        }
    }
    if (bits >= 2 && bits <= BN_MAXBITS && (cr_db(m, len - 1) & 1u) == 1u && !(bits == 2 && cr_db(m, len - 1) < 3)) {
        nl = (bits + 31) / 32;
        st = cr_ctx_new(ctx, BLK$K_BN, nl <= LIMBS_S ? &k_bn_lay_s : &k_bn_lay_l);
    }
    if ($VMS_STATUS_SUCCESS(st)) {
        nl = (bits + 31) / 32;
        cr_qs(fld(ctx, BF_VARS), BV_NL, nl);
        cr_qs(fld(ctx, BF_VARS), BV_BITS, bits);
        cr_qs(fld(ctx, BF_VARS), BV_REGS, nregs);
        for (i = 0; i < len - first; i++) {
            j = (size_t) (i / 4);
            cr_ls(fld(ctx, BF_M), j, cr_l(fld(ctx, BF_M), j) | (uint32_t) cr_db(m, len - 1 - i) << (8 * (i % 4)));
        }
        inv = 1;                                        /* m0^-1 mod 2^32: each step doubles the bits */
        for (j = 0; j < 5; j++) inv *= 2u - cr_l(fld(ctx, BF_M), 0) * inv;
        cr_qs(fld(ctx, BF_VARS), BV_M0, (uint32_t) (0u - inv));
        cr_ls(fld(ctx, BF_U), 0, 1);                    /* R^2 = 2^(64 nl) mod m */
        for (j = 0; j < 64 * nl; j++) double_add(ctx, 0);
        for (j = 0; j < nl; j++) cr_ls(fld(ctx, BF_NUM), at(ctx, n_tab(ctx) + 16) + j, cr_l(fld(ctx, BF_U), j));
        cr_wipe(fld(ctx, BF_U));
        cr_wipe(fld(ctx, BF_T));
    }
    return st;
}

/*
* Function: bn_bits
*
* Description: The modulus's length in bits (bn.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int bn_bits(const struct dsc$descriptor_a *ctx)
{
    return (unsigned int) bv(ctx, BV_BITS);
}

/*
* Function: bn_bytes
*
* Description: The modulus's length in bytes (bn.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
size_t bn_bytes(const struct dsc$descriptor_a *ctx)
{
    return (size_t) (bv(ctx, BV_BITS) + 7) / 8;
}

/*
* Function: bn_load
*
* Description: x mod m into register r (bn.h): every bit of x, from the top,
*              through double_add.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       x          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_load(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *x)
{
    DSC64_IN(x);
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM), *u = fld(ctx, BF_U);
    uint64_t len = cr_dspan(x, 0, 0), i;
    size_t d = reg(ctx, r), nl = (size_t) bv(ctx, BV_NL), j;
    unsigned int k;
    cr_wipe(u);
    for (i = 0; i < len; i++) {
        for (k = 8; k > 0; k--) double_add(ctx, (cr_db(x, i) >> (k - 1)) & 1u);
    }
    for (j = 0; j < nl; j++) cr_ls(num, d + j, cr_l(u, j));
    cr_wipe(u);
    cr_wipe(fld(ctx, BF_T));
}

/*
* Function: bn_load_lt
*
* Description: x into register r as it is (bn.h), then x - m in BF_U only for
*              its borrow: 1 if x < m. A string longer than the modulus's bytes
*              is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       x          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
int bn_load_lt(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *x)
{
    DSC64_IN(x);
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM), *m = fld(ctx, BF_M);
    uint64_t len = cr_dspan(x, 0, 0), i, s, c = 0;
    size_t d = reg(ctx, r), nl = (size_t) bv(ctx, BV_NL), j;
    PROGRAM_ERROR_IF(len > bn_bytes(ctx), "number longer than its modulus");
    for (j = 0; j < nl; j++) cr_ls(num, d + j, 0);
    for (i = 0; i < len; i++) {
        j = d + (size_t) (i / 4);
        cr_ls(num, j, cr_l(num, j) | (uint32_t) cr_db(x, len - 1 - i) << (8 * (i % 4)));
    }
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(num, d + j) - cr_l(m, j) - c;
        c = s >> 63;
    }
    return (int) (cr_barrier(c) & 1u);
}

/*
* Function: bn_store
*
* Description: Register r into out (bn.h), big-endian, as long as the modulus's
*              bytes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_store(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    uint64_t len = cr_dspan(out, 0, 0), i;
    size_t d = reg(ctx, r);
    PROGRAM_ERROR_IF(len != bn_bytes(ctx), "big-number output not of its modulus's length");
    for (i = 0; i < len; i++) cr_dbs(out, len - 1 - i, (cr_l(num, d + (size_t) (i / 4)) >> (8 * (i % 4))) & 0xffu);
}

/*
* Function: bn_set
*
* Description: Register r = v (bn.h); v below m is the caller's to know.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_set(const struct dsc$descriptor_a *ctx, unsigned int r, uint32_t v)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    size_t d = reg(ctx, r), nl = (size_t) bv(ctx, BV_NL), j;
    for (j = 0; j < nl; j++) cr_ls(num, d + j, j == 0 ? v : 0);
}

/*
* Function: bn_copy
*
* Description: d = a (bn.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          unsigned int        -               IN
*       a          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_copy(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    size_t dd = reg(ctx, d), aa = reg(ctx, a), nl = (size_t) bv(ctx, BV_NL), j;
    for (j = 0; j < nl; j++) cr_ls(num, dd + j, cr_l(num, aa + j));
}

/*
* Function: bn_add
*
* Description: d = a + b mod m (bn.h): the sum into BF_U (nl + 1 limbs), the
*              difference to m into BF_T, the one below m kept by a mask.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          unsigned int        -               IN
*       a          unsigned int        -               IN
*       b          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_add(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM), *m = fld(ctx, BF_M);
    const struct dsc$descriptor_a *t = fld(ctx, BF_T), *u = fld(ctx, BF_U);
    size_t dd = reg(ctx, d), aa = reg(ctx, a), bb = reg(ctx, b), nl = (size_t) bv(ctx, BV_NL), j;
    uint64_t s, c = 0, keep;
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(num, aa + j) + cr_l(num, bb + j) + c;
        cr_ls(u, j, (uint32_t) s);
        c = s >> 32;
    }
    cr_ls(u, nl, (uint32_t) c);
    c = 0;
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(u, j) - cr_l(m, j) - c;
        cr_ls(t, j, (uint32_t) s);
        c = s >> 63;
    }
    keep = cr_barrier(0u - (((uint64_t) cr_l(u, nl) - c) >> 63));     /* all ones: the sum is below m */
    for (j = 0; j < nl; j++) cr_ls(num, dd + j, (uint32_t) ((cr_l(u, j) & keep) | (cr_l(t, j) & ~keep)));
    cr_wipe(t);
    cr_wipe(u);
}

/*
* Function: bn_sub
*
* Description: d = a - b mod m (bn.h): the difference into BF_U, and m added
*              back under a mask when it borrowed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          unsigned int        -               IN
*       a          unsigned int        -               IN
*       b          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_sub(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM), *m = fld(ctx, BF_M), *u = fld(ctx, BF_U);
    size_t dd = reg(ctx, d), aa = reg(ctx, a), bb = reg(ctx, b), nl = (size_t) bv(ctx, BV_NL), j;
    uint64_t s, c = 0, add;
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(num, aa + j) - cr_l(num, bb + j) - c;
        cr_ls(u, j, (uint32_t) s);
        c = s >> 63;
    }
    add = cr_barrier(0u - c);                          /* all ones: it borrowed, add m */
    c = 0;
    for (j = 0; j < nl; j++) {
        s = (uint64_t) cr_l(u, j) + (cr_l(m, j) & add) + c;
        cr_ls(num, dd + j, (uint32_t) s);
        c = s >> 32;
    }
    cr_wipe(u);
}

/*
* Function: bn_mul
*
* Description: d = a b mod m (bn.h): a into Montgomery form in the work number,
*              then its Montgomery product with b, which takes the R back out;
*              the work number and mont's arrays wiped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          unsigned int        -               IN
*       a          unsigned int        -               IN
*       b          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_mul(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b)
{
    size_t w = at(ctx, n_tab(ctx) + 17), rr = at(ctx, n_tab(ctx) + 16);
    size_t dd = reg(ctx, d), aa = reg(ctx, a), bb = reg(ctx, b), nl = (size_t) bv(ctx, BV_NL), j;
    mont(ctx, w, aa, rr);
    mont(ctx, dd, w, bb);
    for (j = 0; j < nl; j++) cr_ls(fld(ctx, BF_NUM), w + j, 0);
    cr_wipe(fld(ctx, BF_T));
    cr_wipe(fld(ctx, BF_U));
}

/*
* Function: bn_exp
*
* Description: d = a ^ e mod m (bn.h): the table of a^0 .. a^15 in Montgomery
*              form, then four squarings and one multiplication by the selected
*              entry per window of 4 bits, from the top; out of Montgomery form
*              at the end, the table, the work number and mont's arrays wiped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       d          unsigned int        -               IN
*       a          unsigned int        -               IN
*       e          dsc64$descriptor *  const           IN
*       ebits      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if e is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_exp(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, const struct dsc64$descriptor *e,
            unsigned int ebits)
{
    DSC64_IN(e);
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    uint64_t elen = cr_dspan(e, 0, 0), sel, bit;
    size_t nl = (size_t) bv(ctx, BV_NL), dd = reg(ctx, d), aa = reg(ctx, a);
    size_t tab = at(ctx, n_tab(ctx)), rr = at(ctx, n_tab(ctx) + 16), w = at(ctx, n_tab(ctx) + 17), j;
    unsigned int windows, win, i, k, pos, val;
    PROGRAM_ERROR_IF(ebits < 1 || ebits > 8 * elen, "exponent length outside its string");
    for (j = 0; j < nl; j++) cr_ls(num, w + j, j == 0 ? 1u : 0u);
    mont(ctx, tab, w, rr);                              /* a^0 = R mod m */
    mont(ctx, tab + nl, aa, rr);                        /* a^1 = a R     */
    for (i = 2; i < 16; i++) mont(ctx, tab + i * nl, tab + (i - 1) * nl, tab + nl);
    for (j = 0; j < nl; j++) cr_ls(num, dd + j, cr_l(num, tab + j));
    windows = (ebits + 3) / 4;
    for (win = windows; win > 0; win--) {
        for (k = 0; k < 4; k++) mont(ctx, dd, dd, dd);
        val = 0;                                        /* the window's 4 bits, at public positions */
        for (k = 4; k > 0; k--) {
            pos = 4 * (win - 1) + (k - 1);
            bit = pos < ebits ? (cr_db(e, elen - 1 - pos / 8) >> (pos % 8)) & 1u : 0u;
            val = (val << 1) | (unsigned int) bit;
        }
        for (j = 0; j < nl; j++) {                      /* the entry, from all 16 */
            sel = 0;
            for (i = 0; i < 16; i++) sel |= cr_l(num, tab + i * nl + j) & mask_eq(i, val);
            cr_ls(num, w + j, (uint32_t) sel);
        }
        mont(ctx, dd, dd, w);
    }
    for (j = 0; j < nl; j++) cr_ls(num, w + j, j == 0 ? 1u : 0u);
    mont(ctx, dd, dd, w);                               /* out of Montgomery form */
    for (j = 0; j < 16 * nl; j++) cr_ls(num, tab + j, 0);
    for (j = 0; j < nl; j++) cr_ls(num, w + j, 0);
    cr_wipe(fld(ctx, BF_T));
    cr_wipe(fld(ctx, BF_U));
}

/*
* Function: bn_eq
*
* Description: 1 if registers a and b are equal (bn.h): the xor of every limb
*              pair or-ed together, then tested by arithmetic.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          unsigned int        -               IN
*       b          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
int bn_eq(const struct dsc$descriptor_a *ctx, unsigned int a, unsigned int b)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    size_t aa = reg(ctx, a), bb = reg(ctx, b), nl = (size_t) bv(ctx, BV_NL), j;
    uint64_t d = 0;
    for (j = 0; j < nl; j++) d |= cr_l(num, aa + j) ^ cr_l(num, bb + j);
    return (int) (mask_eq(d, 0) & 1u);
}

/*
* Function: bn_is_zero
*
* Description: 1 if register a is zero (bn.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
int bn_is_zero(const struct dsc$descriptor_a *ctx, unsigned int a)
{
    const struct dsc$descriptor_a *num = fld(ctx, BF_NUM);
    size_t aa = reg(ctx, a), nl = (size_t) bv(ctx, BV_NL), j;
    uint64_t d = 0;
    for (j = 0; j < nl; j++) d |= cr_l(num, aa + j);
    return (int) (mask_eq(d, 0) & 1u);
}

/*
* Function: bn_free
*
* Description: The end of a context (bn.h): the numbers wiped, the context
*              given back (cr_ctx_free wipes it whole again and empties ctx).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: numbers modulo m in constant time, the arithmetic under RSA
*
* Copyright: (C) Bruli, 2026
*
*/
void bn_free(struct dsc$descriptor_a *ctx)
{
    cr_wipe(fld(ctx, BF_NUM));
    cr_wipe(fld(ctx, BF_T));
    cr_wipe(fld(ctx, BF_U));
    cr_ctx_free(ctx, BLK$K_BN);
}
