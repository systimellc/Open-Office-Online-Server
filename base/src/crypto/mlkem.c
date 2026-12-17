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
 * mlkem.c - ML-KEM (FIPS 203). mlkem.h says what it is for, which checks
 * are data errors, and why no branch depends on a secret.
 *
 * The ring (FIPS 203, 2.4.4): polynomials of degree below 256 with
 * coefficients modulo q = 3329, multiplied modulo X^256 + 1. A polynomial
 * is one row of 256 longwords in a two-dimensional longword array of the
 * work context, each coefficient kept in 0 .. q - 1; vectors of k
 * polynomials are k rows, the matrix A is k x k rows (A[i][j] in row
 * i k + j). Multiplication goes through the number-theoretic transform
 * (4.3): NTT (Algorithm 9) maps a polynomial to 128 polynomials of degree
 * one, which multiply pairwise (Algorithms 11, 12); NTT^-1 (Algorithm 10)
 * maps back. k_zetas holds zeta^BitRev7(i) and k_gammas zeta^(2 BitRev7(i)
 * + 1), zeta = 17, both computed by the generator of this code and checked
 * against Appendix A of FIPS 203.
 *
 * Arithmetic modulo q without division and without a branch: a product of
 * two coefficients is below q^2 < 2^24; divq takes floor(y / q) for any y
 * below 2^32 as floor(y * m / 2^32) with m = floor(2^32 / q) = 1290167 -
 * at most one too small, since 2^32 - m q = 1353 makes the error below
 * 1353 / q < 1 - and adds the missing one where the remainder is still at
 * least q, read off the sign bit of q - 1 - r. Compress_d (4.7) is
 * floor((2^d x + 1664) / q) mod 2^d through the same divq: rounding x 2^d /
 * q to the nearest integer, halves up, is floor((2^d x + q / 2) / q), and
 * since q is odd, q / 2 may be taken as 1664 without changing a result.
 *
 * The work context (cr.h) of one call, made at its start and freed - wiped
 * - before it returns, sized for the parameter set (a table per k):
 *
 *   MF_VARS  quadwords: the parameter set, k
 *   MF_SUB   context descriptors: the sponges H (SHA3-256), G (SHA3-512),
 *            XOF (SHAKE128) and PRF (SHAKE256, also J)
 *   MF_A     longword matrix, k k rows of 256: A in the NTT domain
 *   MF_S     k rows: s (the secret vector) / ŝ
 *   MF_E     k rows: e (key generation), e1 (encryption)
 *   MF_T     k rows: t̂
 *   MF_Y     k rows: y / ŷ
 *   MF_U     k rows: u
 *   MF_P     4 rows: v, e2, mu (the message as a polynomial), w
 *   MF_RHO   bytes: G's 64 bytes - rho || sigma, or K || r
 *   MF_IN    bytes: the input of a hash: d || k, m || H(ek), rho || j || i,
 *            sigma || N
 *   MF_PRF   bytes: the output of PRF_eta, 64 eta bytes
 *   MF_XOF   bytes: one block of SHAKE128 output (its rate, 168 bytes)
 *   MF_M     bytes: the message m' found by decryption
 *   MF_KB    bytes: K-bar of implicit rejection
 *   MF_HEK   bytes: H(ek)
 *   MF_CT    bytes: the ciphertext c' of the re-encryption
 *
 * The private parts - s, m', K, r, sigma, the PRF output - exist only in
 * this context and are wiped with it.
 */
#include "mlkem.h"
#include "sha3.h"
#include "cr_int.h"

#define Q        3329u
#define BARRETT  1290167u        /* floor(2^32 / q) */
#define INV128   3303u           /* 128^-1 mod q, the factor of NTT^-1 */
#define N256     256u

#define MF_VARS 1
#define MF_SUB  2
#define MF_A    3
#define MF_S    4
#define MF_E    5
#define MF_T    6
#define MF_Y    7
#define MF_U    8
#define MF_P    9
#define MF_RHO  10
#define MF_IN   11
#define MF_PRF  12
#define MF_XOF  13
#define MF_M    14
#define MF_KB   15
#define MF_HEK  16
#define MF_CT   17

/* the sponges of MF_SUB */
#define KS_H    0
#define KS_G    1
#define KS_XOF  2
#define KS_PRF  3

/* the rows of MF_P */
#define P_V     0
#define P_E2    1
#define P_MU    2
#define P_W     3

#define XOF_RATE  168
/* SampleNTT accepts a 12-bit candidate with probability q / 4096 > 0.81;
 * 64 blocks are 3584 candidates for 256 coefficients. Falling short would
 * take SHAKE128 output so far from random that no seed can be found that
 * does it - an invariant, not a data error. */
#define XOF_BLOCKS_MAX 64

#define KEM_LAYOUT(k, ctlen)                                                                \
    DSC$K_DTYPE_QU, 2, 0,              /* MF_VARS */                                        \
    DSC$K_DTYPE_DSC, 4, 0,             /* MF_SUB  */                                        \
    DSC$K_DTYPE_LU, (k) * (k), N256,   /* MF_A    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* MF_S    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* MF_E    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* MF_T    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* MF_Y    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* MF_U    */                                        \
    DSC$K_DTYPE_LU, 4, N256,           /* MF_P    */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* MF_RHO  */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* MF_IN   */                                        \
    DSC$K_DTYPE_BU, 192, 0,            /* MF_PRF  */                                        \
    DSC$K_DTYPE_BU, XOF_RATE, 0,       /* MF_XOF  */                                        \
    DSC$K_DTYPE_BU, 32, 0,             /* MF_M    */                                        \
    DSC$K_DTYPE_BU, 32, 0,             /* MF_KB   */                                        \
    DSC$K_DTYPE_BU, 32, 0,             /* MF_HEK  */                                        \
    DSC$K_DTYPE_BU, (ctlen), 0         /* MF_CT   */
static const unsigned int k_lay2[] = { KEM_LAYOUT(2, 768) };
static const unsigned int k_lay3[] = { KEM_LAYOUT(3, 1088) };
static const unsigned int k_lay4[] = { KEM_LAYOUT(4, 1568) };
CR$TABLE(k_lay2_d, DSC$K_DTYPE_LU, 4, k_lay2);
CR$TABLE(k_lay3_d, DSC$K_DTYPE_LU, 4, k_lay3);
CR$TABLE(k_lay4_d, DSC$K_DTYPE_LU, 4, k_lay4);

/* the parameter sets (FIPS 203, 8, Table 2), one row each */
#define PC_SET  0
#define PC_K    1
#define PC_ETA1 2
#define PC_ETA2 3
#define PC_DU   4
#define PC_DV   5
#define PC_N    6
static const unsigned int k_sets[3 * PC_N] = {
    MLKEM$K_512, 2, 3, 2, 10, 4,
    MLKEM$K_768, 3, 2, 2, 10, 4,
    MLKEM$K_1024, 4, 2, 2, 11, 5
};
CR$TABLE(k_sets_d, DSC$K_DTYPE_LU, 4, k_sets);

static const uint32_t k_zetas[128] = {
    1, 1729, 2580, 3289, 2642, 630, 1897, 848, 1062, 1919, 193, 797, 2786, 3260, 569, 1746,
    296, 2447, 1339, 1476, 3046, 56, 2240, 1333, 1426, 2094, 535, 2882, 2393, 2879, 1974, 821,
    289, 331, 3253, 1756, 1197, 2304, 2277, 2055, 650, 1977, 2513, 632, 2865, 33, 1320, 1915,
    2319, 1435, 807, 452, 1438, 2868, 1534, 2402, 2647, 2617, 1481, 648, 2474, 3110, 1227, 910,
    17, 2761, 583, 2649, 1637, 723, 2288, 1100, 1409, 2662, 3281, 233, 756, 2156, 3015, 3050,
    1703, 1651, 2789, 1789, 1847, 952, 1461, 2687, 939, 2308, 2437, 2388, 733, 2337, 268, 641,
    1584, 2298, 2037, 3220, 375, 2549, 2090, 1645, 1063, 319, 2773, 757, 2099, 561, 2466, 2594,
    2804, 1092, 403, 1026, 1143, 2150, 2775, 886, 1722, 1212, 1874, 1029, 2110, 2935, 885, 2154
};
static const uint32_t k_gammas[128] = {
    17, 3312, 2761, 568, 583, 2746, 2649, 680, 1637, 1692, 723, 2606, 2288, 1041, 1100, 2229,
    1409, 1920, 2662, 667, 3281, 48, 233, 3096, 756, 2573, 2156, 1173, 3015, 314, 3050, 279,
    1703, 1626, 1651, 1678, 2789, 540, 1789, 1540, 1847, 1482, 952, 2377, 1461, 1868, 2687, 642,
    939, 2390, 2308, 1021, 2437, 892, 2388, 941, 733, 2596, 2337, 992, 268, 3061, 641, 2688,
    1584, 1745, 2298, 1031, 2037, 1292, 3220, 109, 375, 2954, 2549, 780, 2090, 1239, 1645, 1684,
    1063, 2266, 319, 3010, 2773, 556, 757, 2572, 2099, 1230, 561, 2768, 2466, 863, 2594, 735,
    2804, 525, 1092, 2237, 403, 2926, 1026, 2303, 1143, 2186, 2150, 1179, 2775, 554, 886, 2443,
    1722, 1607, 1212, 2117, 1874, 1455, 1029, 2300, 2110, 1219, 2935, 394, 885, 2444, 2154, 1175
};
CR$TABLE(k_zetas_d, DSC$K_DTYPE_LU, 4, k_zetas);
CR$TABLE(k_gammas_d, DSC$K_DTYPE_LU, 4, k_gammas);

/*
* Function: prm
*
* Description: Column col of the row of param in the table of parameter sets; a
*              param that is not one of the three is a program error. Every row
*              is looked at.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*       col        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int prm(unsigned int param, unsigned int col)
{
    size_t r, row = 3;
    for (r = 0; r < 3; r++) {
        if (cr_l(&k_sets_d, PC_N * r + PC_SET) == param) row = r;
    }
    PROGRAM_ERROR_IF(row == 3, "not an ML-KEM parameter set");
    return cr_l(&k_sets_d, PC_N * row + col);
}

/*
* Function: mlkem_ek_len
*
* Description: The length of the encapsulation key of param: 384 k + 32 (FIPS
*              203, 8).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mlkem_ek_len(unsigned int param)
{
    return 384u * prm(param, PC_K) + 32u;
}

/*
* Function: mlkem_dk_len
*
* Description: The length of the decapsulation key of param: 768 k + 96.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mlkem_dk_len(unsigned int param)
{
    return 768u * prm(param, PC_K) + 96u;
}

/*
* Function: mlkem_ct_len
*
* Description: The length of the ciphertext of param: 32 (d_u k + d_v).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mlkem_ct_len(unsigned int param)
{
    return 32u * (prm(param, PC_DU) * prm(param, PC_K) + prm(param, PC_DV));
}

/*
* Function: divq
*
* Description: floor(y / q) for any y below 2^32, without division or branch:
*              the estimate floor(y m / 2^32), m = floor(2^32 / q), is the
*              quotient or one less (the head of this file says why), so the
*              remainder r is below 2q; where it is at least q, q - 1 - r wraps
*              around and its top bit adds the missing one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       y          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t divq(uint32_t y)
{
    uint32_t t = (uint32_t) (((uint64_t) y * BARRETT) >> 32);
    uint32_t r = y - t * Q;
    return t + ((Q - 1u - r) >> 31);
}

/*
* Function: modq
*
* Description: y mod q for any y below 2^32 (divq).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       y          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t modq(uint32_t y)
{
    return y - divq(y) * Q;
}

/*
* Function: addq
*
* Description: a + b mod q for coefficients a, b below q.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t addq(uint32_t a, uint32_t b)
{
    return modq(a + b);
}

/*
* Function: subq
*
* Description: a - b mod q for coefficients a, b below q.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t subq(uint32_t a, uint32_t b)
{
    return modq(a + Q - b);
}

/*
* Function: mulq
*
* Description: a b mod q for coefficients a, b below q (the product is below
*              2^24).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t mulq(uint32_t a, uint32_t b)
{
    return modq(a * b);
}

/*
* Function: sponge
*
* Description: The sponge i (KS_H, KS_G, KS_XOF, KS_PRF) of the work context
*              ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sponge(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_MLKEM, MF_SUB), i);
}

/*
* Function: fld
*
* Description: The array f (MF_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_MLKEM, f);
}

/*
* Function: kk
*
* Description: k of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t kk(const struct dsc$descriptor_a *ctx)
{
    return (size_t) cr_q(fld(ctx, MF_VARS), 1);
}

/*
* Function: ntt
*
* Description: NTT (FIPS 203, Algorithm 9) of row r of m, in place: seven
*              layers of butterflies, lengths 128 down to 2, each pair (f_j,
*              f_(j+len)) becoming (f_j + zeta f_(j+len), f_j - zeta
*              f_(j+len)), zeta the next entry of k_zetas from index 1.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ntt(const struct dsc$descriptor_a *m, size_t r)
{
    size_t len, start, j, i = 1;
    uint32_t z, t;
    for (len = 128; len >= 2; len /= 2) {
        for (start = 0; start < N256; start += 2 * len) {
            z = cr_l(&k_zetas_d, i);
            i++;
            for (j = start; j < start + len; j++) {
                t = mulq(z, cr_l2(m, r, j + len));
                cr_l2s(m, r, j + len, subq(cr_l2(m, r, j), t));
                cr_l2s(m, r, j, addq(cr_l2(m, r, j), t));
            }
        }
    }
}

/*
* Function: intt
*
* Description: NTT^-1 (FIPS 203, Algorithm 10) of row r of m, in place: the
*              layers in reverse, lengths 2 up to 128, each pair (f_j,
*              f_(j+len)) becoming (f_j + f_(j+len), zeta (f_(j+len) - f_j)),
*              zeta from index 127 of k_zetas downwards; then every coefficient
*              times 128^-1 = 3303.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void intt(const struct dsc$descriptor_a *m, size_t r)
{
    size_t len, start, j, i = 127;
    uint32_t z, t;
    for (len = 2; len <= 128; len *= 2) {
        for (start = 0; start < N256; start += 2 * len) {
            z = cr_l(&k_zetas_d, i);
            i--;
            for (j = start; j < start + len; j++) {
                t = cr_l2(m, r, j);
                cr_l2s(m, r, j, addq(t, cr_l2(m, r, j + len)));
                cr_l2s(m, r, j + len, mulq(z, subq(cr_l2(m, r, j + len), t)));
            }
        }
    }
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, mulq(cr_l2(m, r, j), INV128));
}

/*
* Function: basemul_add
*
* Description: Row rd of d plus the product of row ra of a and row rb of b in
*              the NTT domain (FIPS 203, Algorithms 11 and 12): the 128 pairs
*              multiplied as polynomials of degree one modulo X^2 - gamma_i,
*              gamma_i = k_gammas[i]: c0 = a0 b0 + a1 b1 gamma, c1 = a0 b1 + a1
*              b0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc$descriptor_a *  const           IN
*       rd         size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       ra         size_t              -               IN
*       b          dsc$descriptor_a *  const           IN
*       rb         size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void basemul_add(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *a, size_t ra,
                        const struct dsc$descriptor_a *b, size_t rb)
{
    size_t i;
    uint32_t a0, a1, b0, b1, c0, c1;
    for (i = 0; i < 128; i++) {
        a0 = cr_l2(a, ra, 2 * i);
        a1 = cr_l2(a, ra, 2 * i + 1);
        b0 = cr_l2(b, rb, 2 * i);
        b1 = cr_l2(b, rb, 2 * i + 1);
        c0 = addq(mulq(a0, b0), mulq(mulq(a1, b1), cr_l(&k_gammas_d, i)));
        c1 = addq(mulq(a0, b1), mulq(a1, b0));
        cr_l2s(d, rd, 2 * i, addq(cr_l2(d, rd, 2 * i), c0));
        cr_l2s(d, rd, 2 * i + 1, addq(cr_l2(d, rd, 2 * i + 1), c1));
    }
}

/*
* Function: poly_zero
*
* Description: Row r of m set to the zero polynomial.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_zero(const struct dsc$descriptor_a *m, size_t r)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, 0);
}

/*
* Function: poly_add
*
* Description: Row rd of d plus row rs of s, coefficient by coefficient.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc$descriptor_a *  const           IN
*       rd         size_t              -               IN
*       s          dsc$descriptor_a *  const           IN
*       rs         size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_add(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *s, size_t rs)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(d, rd, j, addq(cr_l2(d, rd, j), cr_l2(s, rs, j)));
}

/*
* Function: poly_sub
*
* Description: Row rd of d set to row ra of a minus row rb of b.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc$descriptor_a *  const           IN
*       rd         size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       ra         size_t              -               IN
*       b          dsc$descriptor_a *  const           IN
*       rb         size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_sub(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *a, size_t ra,
                     const struct dsc$descriptor_a *b, size_t rb)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(d, rd, j, subq(cr_l2(a, ra, j), cr_l2(b, rb, j)));
}

/*
* Function: compress
*
* Description: Compress_d (FIPS 203, 4.7) of every coefficient of row r of m,
*              in place: floor((2^d x + 1664) / q) mod 2^d, through divq.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       d          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void compress(const struct dsc$descriptor_a *m, size_t r, unsigned int d)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, divq((cr_l2(m, r, j) << d) + 1664u) & ((1u << d) - 1u));
}

/*
* Function: decompress
*
* Description: Decompress_d (FIPS 203, 4.8) of every value of row r of m, in
*              place: round(q y / 2^d) = floor((q y + 2^(d-1)) / 2^d).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       d          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void decompress(const struct dsc$descriptor_a *m, size_t r, unsigned int d)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, (Q * cr_l2(m, r, j) + (1u << (d - 1))) >> d);
}

/*
* Function: encode
*
* Description: ByteEncode_d (FIPS 203, Algorithm 5) of row r of m into the 32 d
*              bytes of out from off: value i contributes its d low bits at bit
*              position i d of the output, bits within a byte from the least
*              significant up. The bits gather in acc and leave a byte at a
*              time.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       d          unsigned int        -               IN
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void encode(const struct dsc$descriptor_a *m, size_t r, unsigned int d, const struct dsc64$descriptor *out,
                   uint64_t off)
{
    DSC64_IN(out);
    uint64_t acc = 0, o = off;
    unsigned int nb = 0;
    size_t i;
    cr_dspan(out, off, 32u * d);
    for (i = 0; i < N256; i++) {
        acc |= (uint64_t) (cr_l2(m, r, i) & ((1u << d) - 1u)) << nb;
        nb += d;
        while (nb >= 8) {
            cr_dbs(out, o, (unsigned int) (acc & 0xffu));
            o++;
            acc >>= 8;
            nb -= 8;
        }
    }
}

/*
* Function: decode
*
* Description: ByteDecode_d (FIPS 203, Algorithm 6) of the 32 d bytes of in
*              from off into row r of m: the inverse of encode; for d = 12 each
*              value is taken modulo q, as the standard defines it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       d          unsigned int        -               IN
*       in         dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void decode(const struct dsc$descriptor_a *m, size_t r, unsigned int d, const struct dsc64$descriptor *in,
                   uint64_t off)
{
    DSC64_IN(in);
    uint64_t acc = 0, p = off;
    unsigned int nb = 0, v;
    size_t i;
    cr_dspan(in, off, 32u * d);
    for (i = 0; i < N256; i++) {
        while (nb < d) {
            acc |= (uint64_t) cr_db(in, p) << nb;
            p++;
            nb += 8;
        }
        v = (unsigned int) (acc & ((1u << d) - 1u));
        acc >>= d;
        nb -= d;
        cr_l2s(m, r, i, d == 12 ? modq(v) : v);
    }
}

/*
* Function: sample_ntt
*
* Description: SampleNTT (FIPS 203, Algorithm 7) into row r of m from the 34
*              bytes of MF_IN (rho || j || i): SHAKE128 squeezed a rate block
*              at a time; each 3 bytes give two 12-bit candidates, kept if
*              below q, until 256 are kept. The seed is public, so the
*              rejections may branch; the bound on blocks is explained at
*              XOF_BLOCKS_MAX.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sample_ntt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t r)
{
    const struct dsc$descriptor_a *in = fld(ctx, MF_IN), *xof = fld(ctx, MF_XOF);
    struct dsc64$descriptor iv, xv;
    size_t j = 0, p, blocks = 0;
    unsigned int c0, c1, c2, d1, d2;
    cr_view64(&iv, in, 0, 34);
    cr_view64(&xv, xof, 0, XOF_RATE);
    sha3_reset(sponge(ctx, KS_XOF));
    sha3_add(sponge(ctx, KS_XOF), &iv);
    while (j < N256) {
        PROGRAM_ERROR_IF(blocks == XOF_BLOCKS_MAX, "SampleNTT: SHAKE128 output rejected beyond all probability");
        sha3_squeeze(sponge(ctx, KS_XOF), &xv);
        blocks++;
        for (p = 0; p < XOF_RATE; p += 3) {
            c0 = cr_b(xof, p);
            c1 = cr_b(xof, p + 1);
            c2 = cr_b(xof, p + 2);
            d1 = c0 + 256u * (c1 & 15u);
            d2 = (c1 >> 4) + 16u * c2;
            if (d1 < Q && j < N256) {
                cr_l2s(m, r, j, d1);
                j++;
            }
            if (d2 < Q && j < N256) {
                cr_l2s(m, r, j, d2);
                j++;
            }
        }
    }
}

/*
* Function: gen_matrix
*
* Description: The matrix A in the NTT domain into MF_A (FIPS 203, Algorithm 13
*              lines 3 - 7 and Algorithm 14 lines 4 - 8), rho already in the
*              first 32 bytes of MF_IN: A[i][j] = SampleNTT(rho || j || i), in
*              row i k + j.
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
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void gen_matrix(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *in = fld(ctx, MF_IN);
    size_t k = kk(ctx), i, j;
    for (i = 0; i < k; i++) {
        for (j = 0; j < k; j++) {
            cr_bs(in, 32, (unsigned int) j);
            cr_bs(in, 33, (unsigned int) i);
            sample_ntt(ctx, fld(ctx, MF_A), i * k + j);
        }
    }
}

/*
* Function: prf
*
* Description: PRF_eta(s, n) (FIPS 203, 4.1): SHAKE256(s || n) cut to 64 eta
*              bytes, into MF_PRF; s is bytes 32 - 63 of MF_RHO (sigma or r), n
*              one byte.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       eta        unsigned int        -               IN
*       n          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void prf(const struct dsc$descriptor_a *ctx, unsigned int eta, unsigned int n)
{
    const struct dsc$descriptor_a *in = fld(ctx, MF_IN);
    struct dsc64$descriptor iv, pv;
    cr_copy(in, 0, fld(ctx, MF_RHO), 32, 32);
    cr_bs(in, 32, n);
    cr_view64(&iv, in, 0, 33);
    cr_view64(&pv, fld(ctx, MF_PRF), 0, 64u * eta);
    sha3_reset(sponge(ctx, KS_PRF));
    sha3_add(sponge(ctx, KS_PRF), &iv);
    sha3_squeeze(sponge(ctx, KS_PRF), &pv);
}

/*
* Function: cbd
*
* Description: SamplePolyCBD_eta (FIPS 203, Algorithm 8) of the 64 eta bytes of
*              MF_PRF into row r of m: coefficient i is the sum of eta bits
*              minus the sum of the next eta bits, at bit 2 i eta of the bytes
*              taken least significant first, modulo q. The bit positions are
*              fixed; only the values are secret.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       eta        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cbd(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t r, unsigned int eta)
{
    const struct dsc$descriptor_a *b = fld(ctx, MF_PRF);
    size_t i, j, t;
    uint32_t x, y;
    for (i = 0; i < N256; i++) {
        x = 0;
        y = 0;
        for (j = 0; j < eta; j++) {
            t = 2 * i * eta + j;
            x += (cr_b(b, t / 8) >> (t % 8)) & 1u;
            t += eta;
            y += (cr_b(b, t / 8) >> (t % 8)) & 1u;
        }
        cr_l2s(m, r, i, subq(x, y));
    }
}

/*
* Function: g_hash
*
* Description: G(c) = SHA3-512(c) (FIPS 203, 4.1) of the first n bytes of MF_IN
*              into the 64 bytes of MF_RHO.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void g_hash(const struct dsc$descriptor_a *ctx, size_t n)
{
    struct dsc64$descriptor iv;
    struct dsc$descriptor ov;
    cr_view64(&iv, fld(ctx, MF_IN), 0, n);
    cr_view(&ov, fld(ctx, MF_RHO), 0, 64);
    sha3_add(sponge(ctx, KS_G), &iv);
    sha3_end(sponge(ctx, KS_G), &ov);
}

/*
* Function: h_hash
*
* Description: H(s) = SHA3-256(s) (FIPS 203, 4.1) of the bytes s into MF_HEK.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_hash(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    struct dsc$descriptor ov;
    cr_view(&ov, fld(ctx, MF_HEK), 0, 32);
    sha3_add(sponge(ctx, KS_H), s);
    sha3_end(sponge(ctx, KS_H), &ov);
}

/*
* Function: set_prm
*
* Description: eta_1 or eta_2 (col PC_ETA1, PC_ETA2), d_u or d_v of the work
*              context's parameter set.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       col        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int set_prm(const struct dsc$descriptor_a *ctx, unsigned int col)
{
    return prm((unsigned int) cr_q(fld(ctx, MF_VARS), 0), col);
}

/*
* Function: kpke_keygen
*
* Description: K-PKE.KeyGen (FIPS 203, Algorithm 13) from the 32 bytes d at the
*              start of seed: (rho, sigma) = G(d || k); A from rho; s and e
*              from sigma, N counting from 0; t̂ = A ŝ + ê; ek =
*              ByteEncode_12(t̂) || rho, dk_PKE = ByteEncode_12(ŝ).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       seed       dsc64$descriptor *  const           IN
*       ek         dsc64$descriptor *  const           IN
*       dkpke      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, ek or
*               dkpke are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kpke_keygen(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *seed,
                        const struct dsc64$descriptor *ek, const struct dsc64$descriptor *dkpke)
{
    DSC64_IN(seed);
    DSC64_IN(ek);
    DSC64_IN(dkpke);
    const struct dsc$descriptor_a *a = fld(ctx, MF_A), *s = fld(ctx, MF_S), *e = fld(ctx, MF_E), *t = fld(ctx, MF_T);
    const struct dsc$descriptor_a *in = fld(ctx, MF_IN), *rho = fld(ctx, MF_RHO);
    size_t k = kk(ctx), i, j;
    unsigned int eta1 = set_prm(ctx, PC_ETA1), n = 0;
    cr_in(in, 0, seed, 0, 32);
    cr_bs(in, 32, (unsigned int) k);
    g_hash(ctx, 33);
    cr_copy(in, 0, rho, 0, 32);
    gen_matrix(ctx);
    for (i = 0; i < k; i++) {
        prf(ctx, eta1, n);
        n++;
        cbd(ctx, s, i, eta1);
    }
    for (i = 0; i < k; i++) {
        prf(ctx, eta1, n);
        n++;
        cbd(ctx, e, i, eta1);
    }
    for (i = 0; i < k; i++) {
        ntt(s, i);
        ntt(e, i);
    }
    for (i = 0; i < k; i++) {
        poly_zero(t, i);
        for (j = 0; j < k; j++) basemul_add(t, i, a, i * k + j, s, j);
        poly_add(t, i, e, i);
        encode(t, i, 12, ek, 384u * i);
        encode(s, i, 12, dkpke, 384u * i);
    }
    cr_out(ek, 384u * k, rho, 0, 32);
}

/*
* Function: kpke_encrypt
*
* Description: K-PKE.Encrypt (FIPS 203, Algorithm 14) of the 32 bytes of m
*              under ek with the randomness r in bytes 32 - 63 of MF_RHO, into
*              c: t̂ and rho from ek; y, e1, e2 from r; u = NTT^-1(A^T ŷ) + e1,
*              v = NTT^-1(t̂^T ŷ) + e2 + mu, mu = Decompress_1(m); c =
*              ByteEncode_du(Compress_du(u)) || ByteEncode_dv(Compress_dv(v)).
*              All of ek and m is read before c is written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ek         dsc64$descriptor *  const           IN
*       m          dsc64$descriptor *  const           IN
*       c          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ek, m or c
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kpke_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ek,
                         const struct dsc64$descriptor *m, const struct dsc64$descriptor *c)
{
    DSC64_IN(ek);
    DSC64_IN(m);
    DSC64_IN(c);
    const struct dsc$descriptor_a *a = fld(ctx, MF_A), *y = fld(ctx, MF_Y), *e = fld(ctx, MF_E), *t = fld(ctx, MF_T);
    const struct dsc$descriptor_a *u = fld(ctx, MF_U), *p = fld(ctx, MF_P);
    size_t k = kk(ctx), i, j;
    unsigned int eta1 = set_prm(ctx, PC_ETA1), eta2 = set_prm(ctx, PC_ETA2);
    unsigned int du = set_prm(ctx, PC_DU), dv = set_prm(ctx, PC_DV), n = 0;
    for (i = 0; i < k; i++) decode(t, i, 12, ek, 384u * i);
    cr_in(fld(ctx, MF_IN), 0, ek, 384u * k, 32);
    gen_matrix(ctx);
    for (i = 0; i < k; i++) {
        prf(ctx, eta1, n);
        n++;
        cbd(ctx, y, i, eta1);
    }
    for (i = 0; i < k; i++) {
        prf(ctx, eta2, n);
        n++;
        cbd(ctx, e, i, eta2);
    }
    prf(ctx, eta2, n);
    cbd(ctx, p, P_E2, eta2);
    for (i = 0; i < k; i++) ntt(y, i);
    for (i = 0; i < k; i++) {
        poly_zero(u, i);
        for (j = 0; j < k; j++) basemul_add(u, i, a, j * k + i, y, j);
        intt(u, i);
        poly_add(u, i, e, i);
    }
    decode(p, P_MU, 1, m, 0);
    decompress(p, P_MU, 1);
    poly_zero(p, P_V);
    for (j = 0; j < k; j++) basemul_add(p, P_V, t, j, y, j);
    intt(p, P_V);
    poly_add(p, P_V, p, P_E2);
    poly_add(p, P_V, p, P_MU);
    for (i = 0; i < k; i++) {
        compress(u, i, du);
        encode(u, i, du, c, 32u * du * i);
    }
    compress(p, P_V, dv);
    encode(p, P_V, dv, c, 32u * du * k);
}

/*
* Function: kpke_decrypt
*
* Description: K-PKE.Decrypt (FIPS 203, Algorithm 15) of c under dk_PKE into
*              MF_M: u' and v' decompressed from c, ŝ decoded from dk_PKE, w =
*              v' - NTT^-1(ŝ^T NTT(u')), m = ByteEncode_1(Compress_1(w)).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       dkpke      dsc64$descriptor *  const           IN
*       c          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dkpke or c
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kpke_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *dkpke,
                         const struct dsc64$descriptor *c)
{
    DSC64_IN(dkpke);
    DSC64_IN(c);
    const struct dsc$descriptor_a *s = fld(ctx, MF_S), *u = fld(ctx, MF_U), *p = fld(ctx, MF_P);
    size_t k = kk(ctx), i;
    unsigned int du = set_prm(ctx, PC_DU), dv = set_prm(ctx, PC_DV);
    struct dsc64$descriptor mv;
    for (i = 0; i < k; i++) {
        decode(u, i, du, c, 32u * du * i);
        decompress(u, i, du);
        decode(s, i, 12, dkpke, 384u * i);
        ntt(u, i);
    }
    decode(p, P_V, dv, c, 32u * du * k);
    decompress(p, P_V, dv);
    poly_zero(p, P_W);
    for (i = 0; i < k; i++) basemul_add(p, P_W, s, i, u, i);
    intt(p, P_W);
    poly_sub(p, P_W, p, P_V, p, P_W);
    compress(p, P_W, 1);
    cr_view64(&mv, fld(ctx, MF_M), 0, 32);
    encode(p, P_W, 1, &mv, 0);
}

/*
* Function: kem_free
*
* Description: Ends the work context ctx, which may be only partly made: each
*              sponge that exists is freed, then the context - wiped, given
*              back, ctx emptied.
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
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kem_free(struct dsc$descriptor_a *ctx)
{
    size_t i;
    for (i = 0; i < 4; i++) {
        if (!cr_ctx_empty(sponge(ctx, i))) sha3_free(sponge(ctx, i));
    }
    cr_ctx_free(ctx, BLK$K_MLKEM);
}

/*
* Function: kem_new
*
* Description: The work context of one call for param, described into ctx
*              (empty before), with its four sponges. SS$_NORMAL, or the zone's
*              failure - then nothing is left behind and ctx is empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       param      unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int kem_new(struct dsc$descriptor_a *ctx, unsigned int param)
{
    unsigned int k = prm(param, PC_K);
    unsigned int st = cr_ctx_new(ctx, BLK$K_MLKEM, k == 2 ? &k_lay2_d : k == 3 ? &k_lay3_d : &k_lay4_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(fld(ctx, MF_VARS), 0, param);
        cr_qs(fld(ctx, MF_VARS), 1, k);
        st = sha3_new(sponge(ctx, KS_H), SHA3$K_256);
        if ($VMS_STATUS_SUCCESS(st)) st = sha3_new(sponge(ctx, KS_G), SHA3$K_512);
        if ($VMS_STATUS_SUCCESS(st)) st = sha3_new(sponge(ctx, KS_XOF), SHA3$K_SHAKE128);
        if ($VMS_STATUS_SUCCESS(st)) st = sha3_new(sponge(ctx, KS_PRF), SHA3$K_SHAKE256);
        if (!$VMS_STATUS_SUCCESS(st)) kem_free(ctx);
    }
    return st;
}

/*
* Function: mlkem_keygen
*
* Description: ML-KEM.KeyGen_internal (FIPS 203, Algorithm 16) from seed = d ||
*              z: (ek, dk_PKE) = K-PKE.KeyGen(d); dk = dk_PKE || ek || H(ek) ||
*              z. Wrong lengths and overlapping strings are program errors.
*              SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       seed       dsc$descriptor *  const           IN
*       ek         dsc$descriptor *  -               IN/OUT
*       dk         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, ek or
*               dk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mlkem_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *ek,
                          struct dsc$descriptor *dk)
{
    DSC_IN(seed);
    DSC_IN(ek);
    DSC_IN(dk);
    size_t k = prm(param, PC_K), i;
    CR$CONTEXT(w);
    struct dsc64$descriptor s64, e64, d64, dpk;
    unsigned int st;
    PROGRAM_ERROR_IF(seed->dsc$w_length != MLKEM_SEED, "ML-KEM seed not 64 bytes");
    PROGRAM_ERROR_IF(ek->dsc$w_length != mlkem_ek_len(param) || dk->dsc$w_length != mlkem_dk_len(param),
                     "ML-KEM key string not of its parameter set's length");
    dsc64_of(&s64, seed);
    dsc64_of(&e64, ek);
    dsc64_of(&d64, dk);
    cr_dapart(&s64, &e64);
    cr_dapart(&s64, &d64);
    cr_dapart(&e64, &d64);
    st = kem_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_dview64(&dpk, &d64, 0, 384u * k);
        kpke_keygen(&w, &s64, &e64, &dpk);
        for (i = 0; i < 384u * k + 32u; i++) cr_dbs(&d64, 384u * k + i, cr_db(&e64, i));
        h_hash(&w, &e64);
        cr_out(&d64, 768u * k + 32u, fld(&w, MF_HEK), 0, 32);
        for (i = 0; i < 32; i++) cr_dbs(&d64, 768u * k + 64u + i, cr_db(&s64, 32u + i));
        kem_free(&w);
    }
    return st;
}

/*
* Function: ek_in_range
*
* Description: 1 if every 12-bit value of the first 384 k bytes of ek is below
*              q - the modulus check of FIPS 203, 7.2:
*              ByteEncode_12(ByteDecode_12(ek)) = ek holds exactly then. ek is
*              public; the loop may stop at nothing and looks at every value.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ek         dsc64$descriptor *  const           IN
*       k          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ek is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ek_in_range(const struct dsc64$descriptor *ek, size_t k)
{
    DSC64_IN(ek);
    size_t i;
    unsigned int b0, b1, b2;
    int ok = 1;
    for (i = 0; i < 384u * k; i += 3) {
        b0 = cr_db(ek, i);
        b1 = cr_db(ek, i + 1);
        b2 = cr_db(ek, i + 2);
        ok &= (b0 | ((b1 & 15u) << 8)) < Q;
        ok &= ((b1 >> 4) | (b2 << 4)) < Q;
    }
    return ok;
}

/*
* Function: mlkem_encaps
*
* Description: ML-KEM.Encaps_internal (FIPS 203, Algorithm 17) with the input
*              checks of 7.2: an ek of the wrong length or out of range is
*              CR$_BADKEY. (K, r) = G(m || H(ek)); ct = K-PKE.Encrypt(ek, m,
*              r); ss = K. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       ek         dsc$descriptor *  const           IN
*       m          dsc$descriptor *  const           IN
*       ct         dsc$descriptor *  -               IN/OUT
*       ss         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ek, m, ct or
*               ss are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mlkem_encaps(unsigned int param, const struct dsc$descriptor *ek, const struct dsc$descriptor *m,
                          struct dsc$descriptor *ct, struct dsc$descriptor *ss)
{
    DSC_IN(ek);
    DSC_IN(m);
    DSC_IN(ct);
    DSC_IN(ss);
    size_t k = prm(param, PC_K);
    CR$CONTEXT(w);
    struct dsc64$descriptor e64, m64, c64, s64;
    unsigned int st = CR$_BADKEY;
    PROGRAM_ERROR_IF(m->dsc$w_length != MLKEM_M, "ML-KEM encapsulation randomness not 32 bytes");
    PROGRAM_ERROR_IF(ct->dsc$w_length != mlkem_ct_len(param) || ss->dsc$w_length != MLKEM_SS,
                     "ML-KEM ciphertext or secret string not of its length");
    dsc64_of(&e64, ek);
    dsc64_of(&m64, m);
    dsc64_of(&c64, ct);
    dsc64_of(&s64, ss);
    if (ek->dsc$w_length == mlkem_ek_len(param) && ek_in_range(&e64, k)) {
        st = kem_new(&w, param);
        if ($VMS_STATUS_SUCCESS(st)) {
            h_hash(&w, &e64);
            cr_in(fld(&w, MF_IN), 0, &m64, 0, 32);
            cr_copy(fld(&w, MF_IN), 32, fld(&w, MF_HEK), 0, 32);
            g_hash(&w, 64);
            kpke_encrypt(&w, &e64, &m64, &c64);
            cr_out(&s64, 0, fld(&w, MF_RHO), 0, MLKEM_SS);
            kem_free(&w);
        }
    }
    return st;
}

/*
* Function: mlkem_decaps
*
* Description: ML-KEM.Decaps_internal (FIPS 203, Algorithm 18) with the input
*              checks of 7.3: a ct of the wrong length is CR$_BADLEN; a dk of
*              the wrong length, or whose H(ek) does not match its ek,
*              CR$_BADKEY. m' = Decrypt(dk_PKE, ct); (K', r') = G(m' || h);
*              K-bar = J(z || ct); ct' = Encrypt(ek, m', r'); ss = K' if ct' =
*              ct, else K-bar - compared in constant time and chosen with a
*              mask, so that nothing shows which.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       dk         dsc$descriptor *  const           IN
*       ct         dsc$descriptor *  const           IN
*       ss         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dk, ct or ss
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-KEM (FIPS 203)
*   2026-12-17  Bruli       Claude       The mask of the implicit rejection behind cr_barrier
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mlkem_decaps(unsigned int param, const struct dsc$descriptor *dk, const struct dsc$descriptor *ct,
                          struct dsc$descriptor *ss)
{
    DSC_IN(dk);
    DSC_IN(ct);
    DSC_IN(ss);
    size_t k = prm(param, PC_K), ctl = mlkem_ct_len(param), i;
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *rho, *kb;
    struct dsc64$descriptor d64, c64, s64, part, mv, cv;
    unsigned int st, mask, x;
    PROGRAM_ERROR_IF(ss->dsc$w_length != MLKEM_SS, "ML-KEM secret string not 32 bytes");
    dsc64_of(&d64, dk);
    dsc64_of(&c64, ct);
    dsc64_of(&s64, ss);
    if (ct->dsc$w_length != ctl) {
        st = CR$_BADLEN;
    } else if (dk->dsc$w_length != mlkem_dk_len(param)) {
        st = CR$_BADKEY;
    } else {
        st = kem_new(&w, param);
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_dview64(&part, &d64, 384u * k, 384u * k + 32u);
            h_hash(&w, &part);
            cr_dview64(&part, &d64, 768u * k + 32u, 32);
            if (cr_eq_ct(fld(&w, MF_HEK), 0, &part)) {
                cr_dview64(&part, &d64, 0, 384u * k);
                kpke_decrypt(&w, &part, &c64);
                cr_copy(fld(&w, MF_IN), 0, fld(&w, MF_M), 0, 32);
                cr_in(fld(&w, MF_IN), 32, &d64, 768u * k + 32u, 32);
                g_hash(&w, 64);
                kb = fld(&w, MF_KB);
                cr_view64(&mv, kb, 0, 32);
                cr_dview64(&part, &d64, 768u * k + 64u, 32);
                sha3_reset(sponge(&w, KS_PRF));
                sha3_add(sponge(&w, KS_PRF), &part);
                sha3_add(sponge(&w, KS_PRF), &c64);
                sha3_squeeze(sponge(&w, KS_PRF), &mv);
                cr_dview64(&part, &d64, 384u * k, 384u * k + 32u);
                cr_view64(&mv, fld(&w, MF_M), 0, 32);
                cr_view64(&cv, fld(&w, MF_CT), 0, ctl);
                kpke_encrypt(&w, &part, &mv, &cv);
                /* mask: 0 where c' = c, all ones where not */
                mask = (unsigned int) cr_barrier((uint64_t) cr_eq_ct(fld(&w, MF_CT), 0, &c64) - 1u);
                rho = fld(&w, MF_RHO);
                for (i = 0; i < MLKEM_SS; i++) {
                    x = cr_b(rho, i);
                    cr_dbs(&s64, i, (x ^ ((x ^ cr_b(kb, i)) & mask)) & 0xffu);
                }
            } else {
                st = CR$_BADKEY;
            }
            kem_free(&w);
        }
    }
    return st;
}
