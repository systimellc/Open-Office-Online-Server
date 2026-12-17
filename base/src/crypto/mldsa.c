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
 * mldsa.c - ML-DSA (FIPS 204). mldsa.h says what it is for, which inputs
 * come from the caller, and what is a data error.
 *
 * The ring (FIPS 204, 2.3): polynomials of degree below 256 with
 * coefficients modulo q = 8380417 = 2^23 - 2^13 + 1, multiplied modulo
 * X^256 + 1. As in mlkem.c, a polynomial is one row of 256 longwords of a
 * two-dimensional longword array in the work context, coefficients kept in
 * 0 .. q - 1; a vector of k or l polynomials is k or l rows, the matrix A
 * k x l rows (A[r][s] in row r l + s). Signed values (s1, s2, t0, z, the
 * low bits) are kept as their representative modulo q; packing turns them
 * back into the ranges FIPS 204 encodes. NTT and NTT^-1 are Algorithms 41
 * and 42 with zeta = 1753, k_zetas[m] = zeta^BitRev8(m) (Appendix B;
 * computed by the generator of this code and checked against it); in the
 * NTT domain multiplication is coefficient by coefficient.
 *
 * Reduction modulo q without division: 2^23 = q + 8191, so a value x below
 * 2^46 - every product of two coefficients - equals (x >> 23) 8191 + (x &
 * (2^23 - 1)) modulo q. Three such folds bring it below 2 q (below 2^36,
 * then 2^26 + 2^23, then 8 * 8191 + 2^23 < 2q) and one subtraction under a
 * mask below q. The rounding functions divide by the public constants
 * 2^13 and 2 gamma2: Power2Round by a shift, Decompose (Algorithm 36) as
 * floor((r + gamma2 - 1) / (2 gamma2)) through divc, the same "estimate by
 * multiplication, correct by the sign of the remainder" as mlkem.c's divq,
 * then the special case r - r0 = q - 1 applied with masks.
 *
 * The work context (cr.h) of one call, made at its start and freed - wiped
 * - before it returns, sized for the parameter set (a table per (k, l)):
 *
 *   DF_VARS  quadwords: the parameter set
 *   DF_SUB   context descriptors: the sponges H (SHAKE256) and G (SHAKE128)
 *   DF_A     longword matrix, k l rows of 256: A in the NTT domain
 *   DF_S1    l rows: s1, then ŝ1 (signing)
 *   DF_S2    k rows: s2 / ŝ2
 *   DF_T0    k rows: t0 / t̂0; t during key generation
 *   DF_T1    k rows: t1, then NTT(t1 2^d) during verification
 *   DF_Y     l rows: the mask y
 *   DF_YH    l rows: NTT of y, s1 or z
 *   DF_Z     l rows: z
 *   DF_W     k rows: w, w'_approx
 *   DF_W1    k rows: w1, w1'
 *   DF_R     k rows: c s2, then w - c s2; c t1 2^d during verification
 *   DF_CT0   k rows: c t0
 *   DF_H     k rows: the hint, one 0 or 1 per coefficient
 *   DF_C     2 rows: c, ĉ
 *   DF_SEED  bytes: rho (0 - 31), rho' (32 - 95), K (96 - 127)
 *   DF_TR    bytes: tr = H(pk, 64)
 *   DF_MU    bytes: mu
 *   DF_RHO2  bytes: rho''
 *   DF_CT    bytes: c-tilde
 *   DF_CT2   bytes: c-tilde' of verification
 *   DF_IN    bytes: the input of a sampler: rho || s || r, rho' || r,
 *            rho'' || kappa + r
 *   DF_BUF   bytes: squeezed output: a rate block, or a mask polynomial's
 *            32 c bytes
 *   DF_W1E   bytes: w1Encode of one polynomial
 *   DF_PRE   bytes: the head of M' - the domain byte (0 pure, 1 pre-hash)
 *            and |ctx| (bytes 0, 1), the OID (2 - 12) and PH(M) (from 13)
 *
 * The private parts - s1, s2, t0, K, rho', rho'', y, the hint candidates -
 * exist only in this context and are wiped with it.
 */
#include "mldsa.h"
#include "sha3.h"
#include "cr_int.h"

#define Q        8380417u
#define QHALF    4190208u          /* (q - 1) / 2 */
#define INV256   8347681u          /* 256^-1 mod q, the factor of NTT^-1 */
#define DROP     13u               /* d: bits dropped from t */
#define N256     256u
#define SIGN_MAX 814u              /* see sign_core */

#define DF_VARS  1
#define DF_SUB   2
#define DF_A     3
#define DF_S1    4
#define DF_S2    5
#define DF_T0    6
#define DF_T1    7
#define DF_Y     8
#define DF_YH    9
#define DF_Z     10
#define DF_W     11
#define DF_W1    12
#define DF_R     13
#define DF_CT0   14
#define DF_H     15
#define DF_C     16
#define DF_SEED  17
#define DF_TR    18
#define DF_MU    19
#define DF_RHO2  20
#define DF_CT    21
#define DF_CT2   22
#define DF_IN    23
#define DF_BUF   24
#define DF_W1E   25
#define DF_PRE   26

/* the sponges of DF_SUB */
#define KS_H     0
#define KS_G     1

#define DSA_LAYOUT(k, l)                                                                    \
    DSC$K_DTYPE_QU, 1, 0,              /* DF_VARS */                                        \
    DSC$K_DTYPE_DSC, 2, 0,             /* DF_SUB  */                                        \
    DSC$K_DTYPE_LU, (k) * (l), N256,   /* DF_A    */                                        \
    DSC$K_DTYPE_LU, (l), N256,         /* DF_S1   */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_S2   */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_T0   */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_T1   */                                        \
    DSC$K_DTYPE_LU, (l), N256,         /* DF_Y    */                                        \
    DSC$K_DTYPE_LU, (l), N256,         /* DF_YH   */                                        \
    DSC$K_DTYPE_LU, (l), N256,         /* DF_Z    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_W    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_W1   */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_R    */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_CT0  */                                        \
    DSC$K_DTYPE_LU, (k), N256,         /* DF_H    */                                        \
    DSC$K_DTYPE_LU, 2, N256,           /* DF_C    */                                        \
    DSC$K_DTYPE_BU, 128, 0,            /* DF_SEED */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* DF_TR   */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* DF_MU   */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* DF_RHO2 */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* DF_CT   */                                        \
    DSC$K_DTYPE_BU, 64, 0,             /* DF_CT2  */                                        \
    DSC$K_DTYPE_BU, 66, 0,             /* DF_IN   */                                        \
    DSC$K_DTYPE_BU, 640, 0,            /* DF_BUF  */                                        \
    DSC$K_DTYPE_BU, 192, 0,            /* DF_W1E  */                                        \
    DSC$K_DTYPE_BU, 80, 0              /* DF_PRE  */
static const unsigned int k_lay44[] = { DSA_LAYOUT(4, 4) };
static const unsigned int k_lay65[] = { DSA_LAYOUT(6, 5) };
static const unsigned int k_lay87[] = { DSA_LAYOUT(8, 7) };
CR$TABLE(k_lay44_d, DSC$K_DTYPE_LU, 4, k_lay44);
CR$TABLE(k_lay65_d, DSC$K_DTYPE_LU, 4, k_lay65);
CR$TABLE(k_lay87_d, DSC$K_DTYPE_LU, 4, k_lay87);

/* the parameter sets (FIPS 204, 4, Table 1), one row each; PC_CT is
 * lambda / 4, the bytes of c-tilde; PC_G1 the exponent of gamma1; PC_EB the
 * bits of a packed coefficient of s1, s2 (bitlen 2 eta); PC_WB the bits of
 * w1 (bitlen ((q - 1) / (2 gamma2) - 1)) */
#define PC_SET   0
#define PC_K     1
#define PC_L     2
#define PC_ETA   3
#define PC_TAU   4
#define PC_CT    5
#define PC_G1    6
#define PC_G2    7
#define PC_BETA  8
#define PC_OMEGA 9
#define PC_EB    10
#define PC_WB    11
#define PC_N     12
static const unsigned int k_sets[3 * PC_N] = {
    MLDSA$K_44, 4, 4, 2, 39, 32, 17, 95232, 78, 80, 3, 6,
    MLDSA$K_65, 6, 5, 4, 49, 48, 19, 261888, 196, 55, 4, 4,
    MLDSA$K_87, 8, 7, 2, 60, 64, 19, 261888, 120, 75, 3, 4
};
CR$TABLE(k_sets_d, DSC$K_DTYPE_LU, 4, k_sets);

static const uint32_t k_zetas[256] = {
    1, 4808194, 3765607, 3761513, 5178923, 5496691, 5234739, 5178987,
    7778734, 3542485, 2682288, 2129892, 3764867, 7375178, 557458, 7159240,
    5010068, 4317364, 2663378, 6705802, 4855975, 7946292, 676590, 7044481,
    5152541, 1714295, 2453983, 1460718, 7737789, 4795319, 2815639, 2283733,
    3602218, 3182878, 2740543, 4793971, 5269599, 2101410, 3704823, 1159875,
    394148, 928749, 1095468, 4874037, 2071829, 4361428, 3241972, 2156050,
    3415069, 1759347, 7562881, 4805951, 3756790, 6444618, 6663429, 4430364,
    5483103, 3192354, 556856, 3870317, 2917338, 1853806, 3345963, 1858416,
    3073009, 1277625, 5744944, 3852015, 4183372, 5157610, 5258977, 8106357,
    2508980, 2028118, 1937570, 4564692, 2811291, 5396636, 7270901, 4158088,
    1528066, 482649, 1148858, 5418153, 7814814, 169688, 2462444, 5046034,
    4213992, 4892034, 1987814, 5183169, 1736313, 235407, 5130263, 3258457,
    5801164, 1787943, 5989328, 6125690, 3482206, 4197502, 7080401, 6018354,
    7062739, 2461387, 3035980, 621164, 3901472, 7153756, 2925816, 3374250,
    1356448, 5604662, 2683270, 5601629, 4912752, 2312838, 7727142, 7921254,
    348812, 8052569, 1011223, 6026202, 4561790, 6458164, 6143691, 1744507,
    1753, 6444997, 5720892, 6924527, 2660408, 6600190, 8321269, 2772600,
    1182243, 87208, 636927, 4415111, 4423672, 6084020, 5095502, 4663471,
    8352605, 822541, 1009365, 5926272, 6400920, 1596822, 4423473, 4620952,
    6695264, 4969849, 2678278, 4611469, 4829411, 635956, 8129971, 5925040,
    4234153, 6607829, 2192938, 6653329, 2387513, 4768667, 8111961, 5199961,
    3747250, 2296099, 1239911, 4541938, 3195676, 2642980, 1254190, 8368000,
    2998219, 141835, 8291116, 2513018, 7025525, 613238, 7070156, 6161950,
    7921677, 6458423, 4040196, 4908348, 2039144, 6500539, 7561656, 6201452,
    6757063, 2105286, 6006015, 6346610, 586241, 7200804, 527981, 5637006,
    6903432, 1994046, 2491325, 6987258, 507927, 7192532, 7655613, 6545891,
    5346675, 8041997, 2647994, 3009748, 5767564, 4148469, 749577, 4357667,
    3980599, 2569011, 6764887, 1723229, 1665318, 2028038, 1163598, 5011144,
    3994671, 8368538, 7009900, 3020393, 3363542, 214880, 545376, 7609976,
    3105558, 7277073, 508145, 7826699, 860144, 3430436, 140244, 6866265,
    6195333, 3123762, 2358373, 6187330, 5365997, 6663603, 2926054, 7987710,
    8077412, 3531229, 4405932, 4606686, 1900052, 7598542, 1054478, 7648983
};
CR$TABLE(k_zetas_d, DSC$K_DTYPE_LU, 4, k_zetas);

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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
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
    PROGRAM_ERROR_IF(row == 3, "not an ML-DSA parameter set");
    return cr_l(&k_sets_d, PC_N * row + col);
}

/*
* Function: mldsa_pk_len
*
* Description: The public key length of param (FIPS 204, Algorithm 22): rho and
*              320 bytes of t1 per polynomial, 32 + 320 k.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mldsa_pk_len(unsigned int param)
{
    return 32u + 320u * prm(param, PC_K);
}

/*
* Function: mldsa_sk_len
*
* Description: The private key length of param (FIPS 204, Algorithm 24): rho,
*              K, tr, then l + k polynomials of 32 bitlen(2 eta) bytes and k of
*              416.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mldsa_sk_len(unsigned int param)
{
    return 128u + 32u * prm(param, PC_EB) * (prm(param, PC_K) + prm(param, PC_L)) + 416u * prm(param, PC_K);
}

/*
* Function: mldsa_sig_len
*
* Description: The signature length of param (FIPS 204, Algorithm 26): c-tilde,
*              l polynomials of 32 (1 + bitlen(gamma1 - 1)) bytes, omega + k
*              hint bytes.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t mldsa_sig_len(unsigned int param)
{
    return prm(param, PC_CT) + 32u * (1u + prm(param, PC_G1)) * prm(param, PC_L) + prm(param, PC_OMEGA) +
           prm(param, PC_K);
}

/*
* Function: red
*
* Description: x mod q for any x below 2^46, without division or branch: three
*              folds of 2^23 = 8191 (mod q) bring x below 2 q (the head of this
*              file gives the bounds), then q is subtracted under the mask of
*              the sign of x - q.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t red(uint64_t x)
{
    uint32_t r;
    x = (x >> 23) * 8191u + (x & 0x7fffffu);
    x = (x >> 23) * 8191u + (x & 0x7fffffu);
    x = (x >> 23) * 8191u + (x & 0x7fffffu);
    r = (uint32_t) x - Q;
    return r + (Q & (uint32_t) ((int32_t) r >> 31));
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t addq(uint32_t a, uint32_t b)
{
    return red((uint64_t) a + b);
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t subq(uint32_t a, uint32_t b)
{
    return red((uint64_t) a + Q - b);
}

/*
* Function: mulq
*
* Description: a b mod q for coefficients a, b below q.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t mulq(uint32_t a, uint32_t b)
{
    return red((uint64_t) a * b);
}

/*
* Function: divc
*
* Description: floor(y / alpha) for y below 2^31 and a public divisor alpha:
*              the estimate floor(y m / 2^32), m = floor((2^32 - 1) / alpha),
*              is the quotient or one less, so the remainder is below 2 alpha;
*              where it is at least alpha, alpha - 1 - r turns negative and its
*              sign adds one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       y          uint32_t  -               IN
*       alpha      uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t divc(uint32_t y, uint32_t alpha)
{
    uint32_t m = 0xffffffffu / alpha;
    uint32_t t = (uint32_t) (((uint64_t) y * m) >> 32);
    uint32_t r = y - t * alpha;
    return t + ((alpha - 1u - r) >> 31);
}

/*
* Function: absq
*
* Description: |x| of the representative of x modulo q in -(q - 1) / 2 .. (q -
*              1) / 2, for x below q: x itself or q - x, chosen with the mask
*              of (q - 1) / 2 - x's sign.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t absq(uint32_t x)
{
    uint32_t m = (uint32_t) ((int32_t) (QHALF - x) >> 31);
    return x ^ ((x ^ (Q - x)) & m);
}

/*
* Function: p2r_hi
*
* Description: The high part r1 of Power2Round (FIPS 204, Algorithm 35) of x
*              below q: r0 = x mod+- 2^13 lies in -2^12 < r0 <= 2^12, so r1 =
*              (x - r0) / 2^13 = floor((x + 2^12 - 1) / 2^13).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t p2r_hi(uint32_t x)
{
    return (x + 4095u) >> DROP;
}

/*
* Function: p2r_lo
*
* Description: The low part r0 of Power2Round of x, as its representative
*              modulo q.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t p2r_lo(uint32_t x)
{
    return subq(x, p2r_hi(x) << DROP);
}

/*
* Function: dec_hi
*
* Description: The high part r1 of Decompose (FIPS 204, Algorithm 36) of x
*              below q with the parameter g2 = gamma2: r1 = floor((x + gamma2 -
*              1) / (2 gamma2)) puts r0 = x - 2 gamma2 r1 in -gamma2 < r0 <=
*              gamma2; where 2 gamma2 r1 = q - 1, r1 becomes 0. Constant time.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint32_t  -               IN
*       g2         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t dec_hi(uint32_t x, uint32_t g2)
{
    uint32_t r1 = divc(x + g2 - 1u, 2u * g2);
    uint32_t e = r1 ^ ((Q - 1u) / (2u * g2));
    uint32_t z = ((e - 1u) & ~e) >> 31;        /* 1 exactly where e = 0 */
    return r1 & (z - 1u);
}

/*
* Function: dec_lo
*
* Description: The low part r0 of Decompose of x with gamma2 = g2, as a signed
*              number: x - 2 gamma2 r1, one less where the special case of
*              Algorithm 36 applies (the same test as dec_hi).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint32_t  -               IN
*       g2         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static int32_t dec_lo(uint32_t x, uint32_t g2)
{
    uint32_t r1 = divc(x + g2 - 1u, 2u * g2);
    uint32_t e = r1 ^ ((Q - 1u) / (2u * g2));
    uint32_t z = ((e - 1u) & ~e) >> 31;
    return (int32_t) x - (int32_t) (r1 * 2u * g2) - (int32_t) z;
}

/*
* Function: use_hint
*
* Description: UseHint (FIPS 204, Algorithm 40) of hint bit h on x below q with
*              gamma2 = g2: r1 moved one up or down (modulo m = (q - 1) / (2
*              gamma2)) in the direction of r0's sign where h is 1. Only
*              verification uses it, on public values, so it may branch.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          uint32_t  -               IN
*       x          uint32_t  -               IN
*       g2         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t use_hint(uint32_t h, uint32_t x, uint32_t g2)
{
    uint32_t m = (Q - 1u) / (2u * g2), r1 = dec_hi(x, g2);
    int32_t r0 = dec_lo(x, g2);
    if (h != 0) {
        r1 = r0 > 0 ? (r1 + 1u) % m : (r1 + m - 1u) % m;
    }
    return r1;
}

/*
* Function: sponge
*
* Description: The sponge i (KS_H, KS_G) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sponge(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_MLDSA, DF_SUB), i);
}

/*
* Function: fld
*
* Description: The array f (DF_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_MLDSA, f);
}

/*
* Function: cp
*
* Description: Column col of the parameter set of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cp(const struct dsc$descriptor_a *ctx, unsigned int col)
{
    return prm((unsigned int) cr_q(fld(ctx, DF_VARS), 0), col);
}

/*
* Function: ntt
*
* Description: NTT (FIPS 204, Algorithm 41) of row r of m, in place: eight
*              layers of butterflies, lengths 128 down to 1, zeta the next
*              entry of k_zetas from index 1; (w_j, w_(j+len)) becomes (w_j +
*              zeta w_(j+len), w_j - zeta w_(j+len)).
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ntt(const struct dsc$descriptor_a *m, size_t r)
{
    size_t len, start, j, i = 0;
    uint32_t z, t;
    for (len = 128; len >= 1; len /= 2) {
        for (start = 0; start < N256; start += 2 * len) {
            i++;
            z = cr_l(&k_zetas_d, i);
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
* Description: NTT^-1 (FIPS 204, Algorithm 42) of row r of m, in place: lengths
*              1 up to 128, zeta = -k_zetas[i] with i from 255 down; (w_j,
*              w_(j+len)) becomes (w_j + w_(j+len), zeta (w_j - w_(j+len)));
*              then every coefficient times 256^-1 = 8347681.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void intt(const struct dsc$descriptor_a *m, size_t r)
{
    size_t len, start, j, i = 256;
    uint32_t z, t;
    for (len = 1; len < N256; len *= 2) {
        for (start = 0; start < N256; start += 2 * len) {
            i--;
            z = Q - cr_l(&k_zetas_d, i);
            for (j = start; j < start + len; j++) {
                t = cr_l2(m, r, j);
                cr_l2s(m, r, j, addq(t, cr_l2(m, r, j + len)));
                cr_l2s(m, r, j + len, mulq(z, subq(t, cr_l2(m, r, j + len))));
            }
        }
    }
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, mulq(cr_l2(m, r, j), INV256));
}

/*
* Function: pmul_add
*
* Description: Row rd of d plus row ra of a times row rb of b, coefficient by
*              coefficient (MultiplyNTT, FIPS 204 Algorithm 45, accumulated).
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pmul_add(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *a, size_t ra,
                     const struct dsc$descriptor_a *b, size_t rb)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(d, rd, j, addq(cr_l2(d, rd, j), mulq(cr_l2(a, ra, j), cr_l2(b, rb, j))));
}

/*
* Function: pmul
*
* Description: Row rd of d set to row ra of a times row rb of b, coefficient by
*              coefficient.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pmul(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *a, size_t ra,
                 const struct dsc$descriptor_a *b, size_t rb)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(d, rd, j, mulq(cr_l2(a, ra, j), cr_l2(b, rb, j)));
}

/*
* Function: pcopy
*
* Description: Row rd of d set to row rs of s.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pcopy(const struct dsc$descriptor_a *d, size_t rd, const struct dsc$descriptor_a *s, size_t rs)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(d, rd, j, cr_l2(s, rs, j));
}

/*
* Function: pzero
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pzero(const struct dsc$descriptor_a *m, size_t r)
{
    size_t j;
    for (j = 0; j < N256; j++) cr_l2s(m, r, j, 0);
}

/*
* Function: norm_below
*
* Description: 1 if every coefficient of row r of m is below bound in absolute
*              value (the infinity norm of 2.3, through absq), every
*              coefficient looked at, the answer gathered without a branch.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       bound      uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static int norm_below(const struct dsc$descriptor_a *m, size_t r, uint32_t bound)
{
    size_t j;
    uint32_t bad = 0;
    for (j = 0; j < N256; j++) bad |= (bound - 1u - absq(cr_l2(m, r, j))) >> 31;
    return bad == 0;
}

/*
* Function: pack
*
* Description: Packs row r of m into 32 bits bytes of out from off
*              (SimpleBitPack and BitPack, FIPS 204 Algorithms 16, 17): each
*              coefficient as bits bits, least significant first; with sgn, the
*              value packed is b - w (mod q, which for a w in -a .. b is that
*              number in 0 .. a + b), else w itself.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       bits       unsigned int        -               IN
*       b          uint32_t            -               IN
*       sgn        int                 -               IN
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pack(const struct dsc$descriptor_a *m, size_t r, unsigned int bits, uint32_t b, int sgn,
                 const struct dsc64$descriptor *out, uint64_t off)
{
    DSC64_IN(out);
    uint64_t acc = 0, o = off;
    unsigned int nb = 0;
    uint32_t v;
    size_t i;
    cr_dspan(out, off, 32u * bits);
    for (i = 0; i < N256; i++) {
        v = sgn ? subq(b, cr_l2(m, r, i)) : cr_l2(m, r, i);
        acc |= (uint64_t) (v & ((1u << bits) - 1u)) << nb;
        nb += bits;
        while (nb >= 8) {
            cr_dbs(out, o, (unsigned int) (acc & 0xffu));
            o++;
            acc >>= 8;
            nb -= 8;
        }
    }
}

/*
* Function: unpack
*
* Description: The inverse of pack (SimpleBitUnpack, BitUnpack, Algorithms 18,
*              19): 256 values of bits bits from in at off into row r of m;
*              with sgn the coefficient is b - value modulo q.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          dsc$descriptor_a *  const           IN
*       r          size_t              -               IN
*       bits       unsigned int        -               IN
*       b          uint32_t            -               IN
*       sgn        int                 -               IN
*       in         dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void unpack(const struct dsc$descriptor_a *m, size_t r, unsigned int bits, uint32_t b, int sgn,
                   const struct dsc64$descriptor *in, uint64_t off)
{
    DSC64_IN(in);
    uint64_t acc = 0, p = off;
    unsigned int nb = 0;
    uint32_t v;
    size_t i;
    cr_dspan(in, off, 32u * bits);
    for (i = 0; i < N256; i++) {
        while (nb < bits) {
            acc |= (uint64_t) cr_db(in, p) << nb;
            p++;
            nb += 8;
        }
        v = (uint32_t) (acc & ((1u << bits) - 1u));
        acc >>= bits;
        nb -= bits;
        cr_l2s(m, r, i, sgn ? red((uint64_t) b + Q - v) : v);
    }
}

/* bounds of the samplers' loops. RejNTTPoly keeps a 23-bit candidate with
 * probability q / 2^23 > 0.999: 32 blocks of 56 candidates for 256 are far
 * beyond any chance of falling short. RejBoundedPoly keeps a half-byte
 * with probability 15/16 (eta 2) or 9/16 (eta 4): 64 blocks of 272
 * half-bytes for 256. SampleInBall's inner loop draws j until j <= i, i at
 * least 196: 4096 draws for at most 60 positions. Reaching a bound would
 * take SHAKE output far from random - an invariant, not a data error. */
#define REJ_NTT_BLOCKS  32
#define REJ_BND_BLOCKS  64
#define BALL_DRAWS      4096
#define RATE128         168
#define RATE256         136

/*
* Function: rej_ntt
*
* Description: RejNTTPoly (FIPS 204, Algorithm 30) into row r of m from the 34
*              bytes of DF_IN: SHAKE128 squeezed a block at a time; three bytes
*              give a 23-bit candidate (CoeffFromThreeBytes, Algorithm 14: the
*              top bit of the third byte dropped), kept if below q. The seed is
*              public.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rej_ntt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t r)
{
    const struct dsc$descriptor_a *buf = fld(ctx, DF_BUF);
    struct dsc64$descriptor iv, bv;
    size_t j = 0, p, blocks = 0;
    uint32_t z;
    cr_view64(&iv, fld(ctx, DF_IN), 0, 34);
    cr_view64(&bv, buf, 0, RATE128);
    sha3_reset(sponge(ctx, KS_G));
    sha3_add(sponge(ctx, KS_G), &iv);
    while (j < N256) {
        PROGRAM_ERROR_IF(blocks == REJ_NTT_BLOCKS, "RejNTTPoly: SHAKE128 output rejected beyond all probability");
        sha3_squeeze(sponge(ctx, KS_G), &bv);
        blocks++;
        for (p = 0; p < RATE128; p += 3) {
            z = cr_b(buf, p) | (cr_b(buf, p + 1) << 8) | ((cr_b(buf, p + 2) & 0x7fu) << 16);
            if (z < Q && j < N256) {
                cr_l2s(m, r, j, z);
                j++;
            }
        }
    }
}

/*
* Function: half_byte
*
* Description: CoeffFromHalfByte (FIPS 204, Algorithm 15) folded into a value
*              modulo q: for eta 2, 2 - (b mod 5), b mod 5 = b - 5 floor(b 205
*              / 1024) (exact for b below 15); for eta 4, 4 - b. The caller has
*              checked b against 15 or 9.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       b          uint32_t      -               IN
*       eta        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t half_byte(uint32_t b, unsigned int eta)
{
    uint32_t v = eta == 2 ? 2u + Q - (b - 5u * ((b * 205u) >> 10)) : 4u + Q - b;
    return red(v);
}

/*
* Function: rej_bounded
*
* Description: RejBoundedPoly (FIPS 204, Algorithm 31) into row r of m from the
*              66 bytes of DF_IN: SHAKE256 squeezed a block at a time; each
*              byte gives two half-bytes, the low one first, kept if below 15
*              (eta 2) or 9 (eta 4). What is rejected is thrown away; which
*              half-bytes were is all the timing can show.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rej_bounded(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t r,
                        unsigned int eta)
{
    const struct dsc$descriptor_a *buf = fld(ctx, DF_BUF);
    struct dsc64$descriptor iv, bv;
    size_t j = 0, p, blocks = 0;
    uint32_t b, z0, z1, lim = eta == 2 ? 15u : 9u;
    cr_view64(&iv, fld(ctx, DF_IN), 0, 66);
    cr_view64(&bv, buf, 0, RATE256);
    sha3_reset(sponge(ctx, KS_H));
    sha3_add(sponge(ctx, KS_H), &iv);
    while (j < N256) {
        PROGRAM_ERROR_IF(blocks == REJ_BND_BLOCKS, "RejBoundedPoly: SHAKE256 output rejected beyond all probability");
        sha3_squeeze(sponge(ctx, KS_H), &bv);
        blocks++;
        for (p = 0; p < RATE256; p++) {
            b = cr_b(buf, p);
            z0 = b & 15u;
            z1 = b >> 4;
            if (z0 < lim && j < N256) {
                cr_l2s(m, r, j, half_byte(z0, eta));
                j++;
            }
            if (z1 < lim && j < N256) {
                cr_l2s(m, r, j, half_byte(z1, eta));
                j++;
            }
        }
    }
}

/*
* Function: expand_a
*
* Description: ExpandA (FIPS 204, Algorithm 32) into DF_A, rho already in the
*              first 32 bytes of DF_IN: A[r][s] = RejNTTPoly(rho || s || r), in
*              row r l + s.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void expand_a(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *in = fld(ctx, DF_IN);
    size_t k = cp(ctx, PC_K), l = cp(ctx, PC_L), r, s;
    for (r = 0; r < k; r++) {
        for (s = 0; s < l; s++) {
            cr_bs(in, 32, (unsigned int) s);
            cr_bs(in, 33, (unsigned int) r);
            rej_ntt(ctx, fld(ctx, DF_A), r * l + s);
        }
    }
}

/*
* Function: expand_s
*
* Description: ExpandS (FIPS 204, Algorithm 33) into DF_S1 and DF_S2 from rho'
*              (bytes 32 - 95 of DF_SEED): s1[r] = RejBoundedPoly(rho' || r),
*              s2[r] = RejBoundedPoly(rho' || r + l), the index as two bytes
*              little-endian.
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void expand_s(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *in = fld(ctx, DF_IN);
    size_t k = cp(ctx, PC_K), l = cp(ctx, PC_L), r;
    unsigned int eta = cp(ctx, PC_ETA);
    cr_copy(in, 0, fld(ctx, DF_SEED), 32, 64);
    for (r = 0; r < l + k; r++) {
        cr_bs(in, 64, (unsigned int) (r & 0xffu));
        cr_bs(in, 65, (unsigned int) (r >> 8));
        rej_bounded(ctx, r < l ? fld(ctx, DF_S1) : fld(ctx, DF_S2), r < l ? r : r - l, eta);
    }
}

/*
* Function: expand_mask
*
* Description: ExpandMask (FIPS 204, Algorithm 34) into DF_Y for kappa: y[r] =
*              BitUnpack(H(rho'' || kappa + r, 32 c), gamma1 - 1, gamma1), c =
*              1 + bitlen(gamma1 - 1), the index as two bytes little-endian
*              (kappa is below 2^16 for SIGN_MAX rounds: sign_core).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       kappa      unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void expand_mask(const struct dsc$descriptor_a *ctx, unsigned int kappa)
{
    const struct dsc$descriptor_a *in = fld(ctx, DF_IN);
    size_t l = cp(ctx, PC_L), r;
    unsigned int g1 = cp(ctx, PC_G1), c = 1u + g1, n;
    struct dsc64$descriptor iv, bv;
    cr_copy(in, 0, fld(ctx, DF_RHO2), 0, 64);
    cr_view64(&iv, in, 0, 66);
    cr_view64(&bv, fld(ctx, DF_BUF), 0, 32u * c);
    for (r = 0; r < l; r++) {
        n = kappa + (unsigned int) r;
        cr_bs(in, 64, n & 0xffu);
        cr_bs(in, 65, (n >> 8) & 0xffu);
        sha3_reset(sponge(ctx, KS_H));
        sha3_add(sponge(ctx, KS_H), &iv);
        sha3_squeeze(sponge(ctx, KS_H), &bv);
        unpack(fld(ctx, DF_Y), r, c, 1u << g1, 1, &bv, 0);
    }
}

/*
* Function: sample_in_ball
*
* Description: SampleInBall (FIPS 204, Algorithm 29) into row 0 of DF_C from
*              the lambda / 4 bytes of c-tilde in the byte array ct: SHAKE256
*              of c-tilde; eight bytes of sign bits; then for i from 256 - tau
*              to 255 a byte j drawn until j <= i, c_i = c_j, c_j = (-1)^(sign
*              bit i + tau - 256). c-tilde is public - part of the signature -
*              so the draws may branch.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sample_in_ball(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *ct)
{
    const struct dsc$descriptor_a *c = fld(ctx, DF_C), *buf = fld(ctx, DF_BUF);
    unsigned int tau = cp(ctx, PC_TAU), draws = 0, j, t;
    struct dsc64$descriptor cv, sv, jv;
    uint64_t signs;
    size_t i;
    cr_view64(&cv, ct, 0, cp(ctx, PC_CT));
    cr_view64(&sv, buf, 0, 8);
    cr_view64(&jv, buf, 8, 1);
    pzero(c, 0);
    sha3_reset(sponge(ctx, KS_H));
    sha3_add(sponge(ctx, KS_H), &cv);
    sha3_squeeze(sponge(ctx, KS_H), &sv);
    signs = (uint64_t) cr_le32(buf, 0) | ((uint64_t) cr_le32(buf, 4) << 32);
    for (i = N256 - tau; i < N256; i++) {
        do {
            PROGRAM_ERROR_IF(draws == BALL_DRAWS, "SampleInBall: SHAKE256 output rejected beyond all probability");
            sha3_squeeze(sponge(ctx, KS_H), &jv);
            draws++;
            j = cr_b(buf, 8);
        } while (j > i);
        cr_l2s(c, 0, i, cr_l2(c, 0, j));
        t = (unsigned int) ((signs >> (i + tau - N256)) & 1u);
        cr_l2s(c, 0, j, t ? Q - 1u : 1u);
    }
}

/*
* Function: hint_pack
*
* Description: HintBitPack (FIPS 204, Algorithm 20) of DF_H into the omega + k
*              bytes of out from off: for each polynomial the positions of its
*              ones, then in byte omega + i the running count after polynomial
*              i. The hint is part of the signature: public.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void hint_pack(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out, uint64_t off)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *h = fld(ctx, DF_H);
    size_t k = cp(ctx, PC_K), omega = cp(ctx, PC_OMEGA), i, j, index = 0;
    for (i = 0; i < omega + k; i++) cr_dbs(out, off + i, 0);
    for (i = 0; i < k; i++) {
        for (j = 0; j < N256; j++) {
            if (cr_l2(h, i, j) != 0) {
                cr_dbs(out, off + index, (unsigned int) j);
                index++;
            }
        }
        cr_dbs(out, off + omega + i, (unsigned int) index);
    }
}

/*
* Function: hint_unpack
*
* Description: HintBitUnpack (FIPS 204, Algorithm 21) of the omega + k bytes of
*              in from off into DF_H: 1, or 0 for a malformed hint - a count
*              that falls or passes omega, positions not strictly increasing
*              within a polynomial, unused position bytes not zero (the
*              encoding is then not unique, and a signature could be changed
*              without changing what it says).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static int hint_unpack(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in, uint64_t off)
{
    DSC64_IN(in);
    const struct dsc$descriptor_a *h = fld(ctx, DF_H);
    size_t k = cp(ctx, PC_K), omega = cp(ctx, PC_OMEGA), i, index = 0, first, end;
    int ok = 1;
    for (i = 0; i < k; i++) pzero(h, i);
    for (i = 0; i < k && ok; i++) {
        end = cr_db(in, off + omega + i);
        ok = end >= index && end <= omega;
        first = index;
        while (ok && index < end) {
            if (index > first && cr_db(in, off + index - 1) >= cr_db(in, off + index)) {
                ok = 0;
            } else {
                cr_l2s(h, i, cr_db(in, off + index), 1);
                index++;
            }
        }
    }
    for (i = index; i < omega && ok; i++) ok = cr_db(in, off + i) == 0;
    return ok;
}

/*
* Function: m_head
*
* Description: The head of M' into DF_PRE (FIPS 204, Algorithms 2 and 4): the
*              domain byte - 0 for pure ML-DSA, 1 for HashML-DSA - and |ctx|;
*              for HashML-DSA also the OID of ph (11 bytes) and PH(msg) from
*              byte 2 - ph_len(ph) bytes from byte 13, which mu_of knows from
*              ph. SS$_NORMAL, or the zone's failure of the pre-hash.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ph         unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int m_head(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *cs,
                           const struct dsc64$descriptor *msg, unsigned int ph)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    const struct dsc$descriptor_a *pre = fld(ctx, DF_PRE);
    unsigned int st = SS$_NORMAL;
    cr_bs(pre, 0, ph != 0);
    cr_bs(pre, 1, cs->dsc$w_length);
    if (ph != 0) {
        ph_oid(ph, pre, 2);
        st = ph_digest(ph, msg, pre, 13);
    }
    return st;
}

/*
* Function: mu_of
*
* Description: mu = H(tr || M', 64) (FIPS 204, Algorithm 7 line 6) into DF_MU,
*              tr in DF_TR, M' as m_head put its head into DF_PRE: the head's
*              two bytes, ctx, then msg (pure) or the OID and PH(msg) (pre-
*              hash) - streamed into the sponge, never copied together.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ph         unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mu_of(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *cs,
                  const struct dsc64$descriptor *msg, unsigned int ph)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    struct dsc64$descriptor v;
    sha3_reset(sponge(ctx, KS_H));
    cr_view64(&v, fld(ctx, DF_TR), 0, 64);
    sha3_add(sponge(ctx, KS_H), &v);
    cr_view64(&v, fld(ctx, DF_PRE), 0, 2);
    sha3_add(sponge(ctx, KS_H), &v);
    sha3_add_dx(sponge(ctx, KS_H), cs);
    if (ph != 0) {
        cr_view64(&v, fld(ctx, DF_PRE), 2, 11u + ph_len(ph));
        sha3_add(sponge(ctx, KS_H), &v);
    } else {
        sha3_add(sponge(ctx, KS_H), msg);
    }
    cr_view64(&v, fld(ctx, DF_MU), 0, 64);
    sha3_squeeze(sponge(ctx, KS_H), &v);
}

/*
* Function: tr_of
*
* Description: tr = H(pk, 64) (FIPS 204, Algorithm 6 line 7) of the public key
*              pk into DF_TR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       pk         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void tr_of(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *pk)
{
    DSC64_IN(pk);
    struct dsc64$descriptor v;
    cr_view64(&v, fld(ctx, DF_TR), 0, 64);
    sha3_reset(sponge(ctx, KS_H));
    sha3_add(sponge(ctx, KS_H), pk);
    sha3_squeeze(sponge(ctx, KS_H), &v);
}

/*
* Function: challenge
*
* Description: c-tilde = H(mu || w1Encode(w1), lambda / 4) (FIPS 204, Algorithm
*              7 line 15, Algorithm 8 line 12) into the byte array ct from
*              DF_MU and DF_W1: each polynomial of w1 packed (Algorithm 28)
*              into DF_W1E and absorbed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void challenge(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *ct)
{
    size_t k = cp(ctx, PC_K), i;
    unsigned int wb = cp(ctx, PC_WB);
    struct dsc64$descriptor v, e;
    sha3_reset(sponge(ctx, KS_H));
    cr_view64(&v, fld(ctx, DF_MU), 0, 64);
    sha3_add(sponge(ctx, KS_H), &v);
    cr_view64(&e, fld(ctx, DF_W1E), 0, 32u * wb);
    for (i = 0; i < k; i++) {
        pack(fld(ctx, DF_W1), i, wb, 0, 0, &e, 0);
        sha3_add(sponge(ctx, KS_H), &e);
    }
    cr_view64(&v, ct, 0, cp(ctx, PC_CT));
    sha3_squeeze(sponge(ctx, KS_H), &v);
}

/*
* Function: sk_decode
*
* Description: skDecode (FIPS 204, Algorithm 25) of sk: rho into bytes 0 - 31
*              of DF_SEED, K into bytes 96 - 127, tr into DF_TR, s1, s2 and t0
*              unpacked (BitUnpack with eta, eta and 2^12 - 1, 2^12).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sk         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sk_decode(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *sk)
{
    DSC64_IN(sk);
    size_t k = cp(ctx, PC_K), l = cp(ctx, PC_L), i;
    unsigned int eb = cp(ctx, PC_EB), eta = cp(ctx, PC_ETA);
    uint64_t off = 128;
    cr_in(fld(ctx, DF_SEED), 0, sk, 0, 32);
    cr_in(fld(ctx, DF_SEED), 96, sk, 32, 32);
    cr_in(fld(ctx, DF_TR), 0, sk, 64, 64);
    for (i = 0; i < l; i++) {
        unpack(fld(ctx, DF_S1), i, eb, eta, 1, sk, off);
        off += 32u * eb;
    }
    for (i = 0; i < k; i++) {
        unpack(fld(ctx, DF_S2), i, eb, eta, 1, sk, off);
        off += 32u * eb;
    }
    for (i = 0; i < k; i++) {
        unpack(fld(ctx, DF_T0), i, DROP, 1u << (DROP - 1), 1, sk, off);
        off += 32u * DROP;
    }
}

/*
* Function: sign_core
*
* Description: Sign_internal (FIPS 204, Algorithm 7) after skDecode and mu: the
*              signature into sig. s1, s2, t0 to the NTT domain; A from rho;
*              rho'' = H(K || rnd || mu, 64); then candidates until one passes:
*              y = ExpandMask(rho'', kappa), w = NTT^-1(A ŷ), w1 = HighBits(w),
*              c-tilde, c = SampleInBall(c-tilde), z = y + c s1, r = w - c s2;
*              rejected if |z| >= gamma1 - beta or |LowBits(r)| >= gamma2 -
*              beta, then with c t0: if |c t0| >= gamma2 or the hint
*              MakeHint(-c t0, r + c t0) has more than omega ones. Every test
*              is gathered without a branch; the one branch is on the verdict.
*              The loop is bounded by SIGN_MAX = 814 rounds: a round passes
*              with probability above 1/5.1 for every set, and 0.804^814 <
*              2^-256, the bound FIPS 204 itself gives for the loop.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       rnd        dsc$descriptor *    const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if rnd or sig
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sign_core(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *rnd,
                      const struct dsc64$descriptor *sig)
{
    DSC_IN(rnd);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *a = fld(ctx, DF_A), *s1 = fld(ctx, DF_S1), *s2 = fld(ctx, DF_S2);
    const struct dsc$descriptor_a *t0 = fld(ctx, DF_T0), *y = fld(ctx, DF_Y), *yh = fld(ctx, DF_YH);
    const struct dsc$descriptor_a *z = fld(ctx, DF_Z), *w = fld(ctx, DF_W), *w1 = fld(ctx, DF_W1);
    const struct dsc$descriptor_a *rr = fld(ctx, DF_R), *ct0 = fld(ctx, DF_CT0), *h = fld(ctx, DF_H);
    const struct dsc$descriptor_a *c = fld(ctx, DF_C);
    size_t k = cp(ctx, PC_K), l = cp(ctx, PC_L), i, j;
    uint32_t g2 = cp(ctx, PC_G2), beta = cp(ctx, PC_BETA), omega = cp(ctx, PC_OMEGA), g1 = 1u << cp(ctx, PC_G1);
    uint32_t ones, hint, bad, v, x, lo, ab;
    unsigned int kappa = 0, rounds = 0, zb = 1u + cp(ctx, PC_G1);
    int done = 0, ok;
    struct dsc64$descriptor v1, v2;
    int32_t r0;
    for (i = 0; i < l; i++) ntt(s1, i);
    for (i = 0; i < k; i++) {
        ntt(s2, i);
        ntt(t0, i);
    }
    cr_copy(fld(ctx, DF_IN), 0, fld(ctx, DF_SEED), 0, 32);
    expand_a(ctx);
    sha3_reset(sponge(ctx, KS_H));
    cr_view64(&v1, fld(ctx, DF_SEED), 96, 32);
    sha3_add(sponge(ctx, KS_H), &v1);
    sha3_add_dx(sponge(ctx, KS_H), rnd);
    cr_view64(&v1, fld(ctx, DF_MU), 0, 64);
    sha3_add(sponge(ctx, KS_H), &v1);
    cr_view64(&v2, fld(ctx, DF_RHO2), 0, 64);
    sha3_squeeze(sponge(ctx, KS_H), &v2);
    while (!done) {
        PROGRAM_ERROR_IF(rounds == SIGN_MAX, "ML-DSA signing rejected beyond all probability");
        expand_mask(ctx, kappa);
        for (i = 0; i < l; i++) {
            pcopy(yh, i, y, i);
            ntt(yh, i);
        }
        for (i = 0; i < k; i++) {
            pzero(w, i);
            for (j = 0; j < l; j++) pmul_add(w, i, a, i * l + j, yh, j);
            intt(w, i);
            for (j = 0; j < N256; j++) cr_l2s(w1, i, j, dec_hi(cr_l2(w, i, j), g2));
        }
        challenge(ctx, fld(ctx, DF_CT));
        sample_in_ball(ctx, fld(ctx, DF_CT));
        pcopy(c, 1, c, 0);
        ntt(c, 1);
        ok = 1;
        for (i = 0; i < l; i++) {
            pmul(z, i, c, 1, s1, i);
            intt(z, i);
            for (j = 0; j < N256; j++) cr_l2s(z, i, j, addq(cr_l2(z, i, j), cr_l2(y, i, j)));
            ok &= norm_below(z, i, g1 - beta);
        }
        bad = 0;
        for (i = 0; i < k; i++) {
            pmul(rr, i, c, 1, s2, i);
            intt(rr, i);
            for (j = 0; j < N256; j++) {
                v = subq(cr_l2(w, i, j), cr_l2(rr, i, j));
                cr_l2s(rr, i, j, v);
                r0 = dec_lo(v, g2);
                lo = (uint32_t) r0;
                ab = lo ^ ((lo ^ (0u - lo)) & (uint32_t) (r0 >> 31));     /* |r0| */
                bad |= (g2 - beta - 1u - ab) >> 31;
            }
        }
        ok &= bad == 0;
        if (ok) {
            ones = 0;
            for (i = 0; i < k; i++) {
                pmul(ct0, i, c, 1, t0, i);
                intt(ct0, i);
                ok &= norm_below(ct0, i, g2);
                for (j = 0; j < N256; j++) {
                    v = cr_l2(rr, i, j);
                    x = dec_hi(addq(v, cr_l2(ct0, i, j)), g2) ^ dec_hi(v, g2);
                    hint = (x | (0u - x)) >> 31;
                    cr_l2s(h, i, j, hint);
                    ones += hint;
                }
            }
            ok &= ones <= omega;
        }
        if (ok) {
            cr_out(sig, 0, fld(ctx, DF_CT), 0, cp(ctx, PC_CT));
            for (i = 0; i < l; i++) pack(z, i, zb, g1, 1, sig, cp(ctx, PC_CT) + 32u * zb * i);
            hint_pack(ctx, sig, cp(ctx, PC_CT) + 32u * zb * l);
            done = 1;
        }
        kappa += (unsigned int) l;
        rounds++;
    }
}

/*
* Function: verify_core
*
* Description: Verify_internal (FIPS 204, Algorithm 8) of sig under pk after tr
*              and mu: 1 if it verifies. rho and t1 from pk, c-tilde, z and the
*              hint from sig (a malformed hint: 0); c = SampleInBall(c-tilde);
*              w'_approx = NTT^-1(A NTT(z) - ĉ NTT(t1 2^d)); w1' = UseHint(h,
*              w'_approx); it verifies if |z| < gamma1 - beta and H(mu ||
*              w1Encode(w1')) = c-tilde. All inputs are public.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       pk         dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk or sig
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static int verify_core(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *pk,
                       const struct dsc64$descriptor *sig)
{
    DSC64_IN(pk);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *a = fld(ctx, DF_A), *t1 = fld(ctx, DF_T1), *yh = fld(ctx, DF_YH);
    const struct dsc$descriptor_a *z = fld(ctx, DF_Z), *w = fld(ctx, DF_W), *w1 = fld(ctx, DF_W1);
    const struct dsc$descriptor_a *rr = fld(ctx, DF_R), *h = fld(ctx, DF_H), *c = fld(ctx, DF_C);
    size_t k = cp(ctx, PC_K), l = cp(ctx, PC_L), cl = cp(ctx, PC_CT), i, j;
    uint32_t g2 = cp(ctx, PC_G2), beta = cp(ctx, PC_BETA), g1 = 1u << cp(ctx, PC_G1);
    unsigned int zb = 1u + cp(ctx, PC_G1);
    struct dsc64$descriptor v;
    int ok;
    cr_in(fld(ctx, DF_CT), 0, sig, 0, cl);
    for (i = 0; i < l; i++) unpack(z, i, zb, g1, 1, sig, cl + 32u * zb * i);
    ok = hint_unpack(ctx, sig, cl + 32u * zb * l);
    if (ok) {
        cr_in(fld(ctx, DF_IN), 0, pk, 0, 32);
        expand_a(ctx);
        for (i = 0; i < k; i++) unpack(t1, i, 10, 0, 0, pk, 32u + 320u * i);
        sample_in_ball(ctx, fld(ctx, DF_CT));
        pcopy(c, 1, c, 0);
        ntt(c, 1);
        for (i = 0; i < l; i++) {
            pcopy(yh, i, z, i);
            ntt(yh, i);
            ok &= norm_below(z, i, g1 - beta);
        }
        for (i = 0; i < k; i++) {
            for (j = 0; j < N256; j++) cr_l2s(t1, i, j, cr_l2(t1, i, j) << DROP);
            ntt(t1, i);
            pzero(w, i);
            for (j = 0; j < l; j++) pmul_add(w, i, a, i * l + j, yh, j);
            pmul(rr, i, c, 1, t1, i);
            for (j = 0; j < N256; j++) cr_l2s(w, i, j, subq(cr_l2(w, i, j), cr_l2(rr, i, j)));
            intt(w, i);
            for (j = 0; j < N256; j++) cr_l2s(w1, i, j, use_hint(cr_l2(h, i, j), cr_l2(w, i, j), g2));
        }
        challenge(ctx, fld(ctx, DF_CT2));
        cr_view64(&v, fld(ctx, DF_CT2), 0, cl);
        ok &= cr_eq_ct(fld(ctx, DF_CT), 0, &v);
    }
    return ok;
}

/*
* Function: dsa_free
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static void dsa_free(struct dsc$descriptor_a *ctx)
{
    size_t i;
    for (i = 0; i < 2; i++) {
        if (!cr_ctx_empty(sponge(ctx, i))) sha3_free(sponge(ctx, i));
    }
    cr_ctx_free(ctx, BLK$K_MLDSA);
}

/*
* Function: dsa_new
*
* Description: The work context of one call for param, described into ctx
*              (empty before), with its two sponges. SS$_NORMAL, or the zone's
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
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int dsa_new(struct dsc$descriptor_a *ctx, unsigned int param)
{
    unsigned int k = prm(param, PC_K);
    unsigned int st = cr_ctx_new(ctx, BLK$K_MLDSA, k == 4 ? &k_lay44_d : k == 6 ? &k_lay65_d : &k_lay87_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(fld(ctx, DF_VARS), 0, param);
        st = sha3_new(sponge(ctx, KS_H), SHA3$K_SHAKE256);
        if ($VMS_STATUS_SUCCESS(st)) st = sha3_new(sponge(ctx, KS_G), SHA3$K_SHAKE128);
        if (!$VMS_STATUS_SUCCESS(st)) dsa_free(ctx);
    }
    return st;
}

/*
* Function: mldsa_keygen
*
* Description: ML-DSA.KeyGen_internal (FIPS 204, Algorithm 6) from xi: (rho,
*              rho', K) = H(xi || k || l, 128); A; s1, s2; t = NTT^-1(A ŝ1) +
*              s2; (t1, t0) = Power2Round(t); pk = rho || t1 packed; tr = H(pk,
*              64); sk = rho || K || tr || s1, s2, t0 packed. Lengths and
*              overlapping strings are program errors. SS$_NORMAL, or the
*              zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       seed       dsc$descriptor *  const           IN
*       pk         dsc$descriptor *  -               IN/OUT
*       sk         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, pk or
*               sk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                          struct dsc$descriptor *sk)
{
    DSC_IN(seed);
    DSC_IN(pk);
    DSC_IN(sk);
    size_t k = prm(param, PC_K), l = prm(param, PC_L), i, j;
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *a, *s1, *s2, *t0, *t1, *yh, *t;
    struct dsc64$descriptor s64, p64, k64, v;
    unsigned int st, eb = prm(param, PC_EB), eta = prm(param, PC_ETA);
    uint64_t off;
    PROGRAM_ERROR_IF(seed->dsc$w_length != MLDSA_SEED, "ML-DSA seed not 32 bytes");
    PROGRAM_ERROR_IF(pk->dsc$w_length != mldsa_pk_len(param) || sk->dsc$w_length != mldsa_sk_len(param),
                     "ML-DSA key string not of its parameter set's length");
    dsc64_of(&s64, seed);
    dsc64_of(&p64, pk);
    dsc64_of(&k64, sk);
    cr_dapart(&s64, &p64);
    cr_dapart(&s64, &k64);
    cr_dapart(&p64, &k64);
    st = dsa_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        a = fld(&w, DF_A);
        s1 = fld(&w, DF_S1);
        s2 = fld(&w, DF_S2);
        t0 = fld(&w, DF_T0);
        t1 = fld(&w, DF_T1);
        yh = fld(&w, DF_YH);
        t = fld(&w, DF_W);
        cr_in(fld(&w, DF_IN), 0, &s64, 0, 32);
        cr_bs(fld(&w, DF_IN), 32, (unsigned int) k);
        cr_bs(fld(&w, DF_IN), 33, (unsigned int) l);
        cr_view64(&v, fld(&w, DF_IN), 0, 34);
        sha3_add(sponge(&w, KS_H), &v);
        cr_view64(&v, fld(&w, DF_SEED), 0, 128);
        sha3_squeeze(sponge(&w, KS_H), &v);
        cr_copy(fld(&w, DF_IN), 0, fld(&w, DF_SEED), 0, 32);
        expand_a(&w);
        expand_s(&w);
        for (i = 0; i < l; i++) {
            pcopy(yh, i, s1, i);
            ntt(yh, i);
        }
        for (i = 0; i < k; i++) {
            pzero(t, i);
            for (j = 0; j < l; j++) pmul_add(t, i, a, i * l + j, yh, j);
            intt(t, i);
            for (j = 0; j < N256; j++) {
                cr_l2s(t, i, j, addq(cr_l2(t, i, j), cr_l2(s2, i, j)));
                cr_l2s(t1, i, j, p2r_hi(cr_l2(t, i, j)));
                cr_l2s(t0, i, j, p2r_lo(cr_l2(t, i, j)));
            }
        }
        cr_out(&p64, 0, fld(&w, DF_SEED), 0, 32);
        for (i = 0; i < k; i++) pack(t1, i, 10, 0, 0, &p64, 32u + 320u * i);
        tr_of(&w, &p64);
        cr_out(&k64, 0, fld(&w, DF_SEED), 0, 32);
        cr_out(&k64, 32, fld(&w, DF_SEED), 96, 32);
        cr_out(&k64, 64, fld(&w, DF_TR), 0, 64);
        off = 128;
        for (i = 0; i < l; i++) {
            pack(s1, i, eb, eta, 1, &k64, off);
            off += 32u * eb;
        }
        for (i = 0; i < k; i++) {
            pack(s2, i, eb, eta, 1, &k64, off);
            off += 32u * eb;
        }
        for (i = 0; i < k; i++) {
            pack(t0, i, DROP, 1u << (DROP - 1), 1, &k64, off);
            off += 32u * DROP;
        }
        dsa_free(&w);
    }
    return st;
}

/*
* Function: sign_msg
*
* Description: The common part of ML-DSA.Sign and HashML-DSA.Sign (FIPS 204,
*              Algorithms 2 and 4): ph 0 for pure, else the pre-hash function.
*              Lengths, a ctx longer than 255 bytes and a pre-hash not allowed
*              are program errors. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       cs         dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       rnd        dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg, cs,
*               rnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int sign_msg(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                             const struct dsc$descriptor *cs, unsigned int ph, const struct dsc$descriptor *rnd,
                             struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(cs);
    DSC_IN(rnd);
    DSC_IN(sig);
    CR$CONTEXT(w);
    struct dsc64$descriptor k64, g64;
    unsigned int st;
    PROGRAM_ERROR_IF(cs->dsc$w_length > MLDSA_CTXMAX, "ML-DSA context string longer than 255 bytes");
    PROGRAM_ERROR_IF(ph != 0 && ph_len(ph) == 0, "pre-hash function with no output");
    PROGRAM_ERROR_IF(sk->dsc$w_length != mldsa_sk_len(param) || rnd->dsc$w_length != MLDSA_RND ||
                     sig->dsc$w_length != mldsa_sig_len(param),
                     "ML-DSA private key, randomness or signature string not of its length");
    dsc64_of(&k64, sk);
    dsc64_of(&g64, sig);
    st = dsa_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        sk_decode(&w, &k64);
        st = m_head(&w, cs, msg, ph);
        if ($VMS_STATUS_SUCCESS(st)) {
            mu_of(&w, cs, msg, ph);
            sign_core(&w, rnd, &g64);
        }
        dsa_free(&w);
    }
    return st;
}

/*
* Function: verify_msg
*
* Description: The common part of ML-DSA.Verify and HashML-DSA.Verify (FIPS
*              204, Algorithms 3 and 5): CR$_BADKEY for a pk of the wrong
*              length, CR$_BADSIG for a sig of the wrong length or one that
*              does not verify, SS$_NORMAL if it does; or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       cs         dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, cs
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int verify_msg(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                               const struct dsc$descriptor *cs, unsigned int ph, const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(cs);
    DSC_IN(sig);
    CR$CONTEXT(w);
    struct dsc64$descriptor p64, g64;
    unsigned int st;
    PROGRAM_ERROR_IF(cs->dsc$w_length > MLDSA_CTXMAX, "ML-DSA context string longer than 255 bytes");
    PROGRAM_ERROR_IF(ph != 0 && ph_len(ph) == 0, "pre-hash function with no output");
    dsc64_of(&p64, pk);
    dsc64_of(&g64, sig);
    if (pk->dsc$w_length != mldsa_pk_len(param)) {
        st = CR$_BADKEY;
    } else if (sig->dsc$w_length != mldsa_sig_len(param)) {
        st = CR$_BADSIG;
    } else {
        st = dsa_new(&w, param);
        if ($VMS_STATUS_SUCCESS(st)) {
            tr_of(&w, &p64);
            st = m_head(&w, cs, msg, ph);
            if ($VMS_STATUS_SUCCESS(st)) {
                mu_of(&w, cs, msg, ph);
                st = verify_core(&w, &p64, &g64) ? SS$_NORMAL : CR$_BADSIG;
            }
            dsa_free(&w);
        }
    }
    return st;
}

/*
* Function: mldsa_sign
*
* Description: ML-DSA.Sign (FIPS 204, Algorithm 2): sign_msg, pure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       rnd        dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg,
*               ctx, rnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_sign(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                        const struct dsc$descriptor *ctx, const struct dsc$descriptor *rnd, struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(rnd);
    DSC_IN(sig);
    return sign_msg(param, sk, msg, ctx, 0, rnd, sig);
}

/*
* Function: mldsa_verify
*
* Description: ML-DSA.Verify (FIPS 204, Algorithm 3): verify_msg, pure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, ctx
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                          const struct dsc$descriptor *ctx, const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(sig);
    return verify_msg(param, pk, msg, ctx, 0, sig);
}

/*
* Function: mldsa_sign_prehash
*
* Description: HashML-DSA.Sign (FIPS 204, Algorithm 4): sign_msg with the pre-
*              hash ph.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       rnd        dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg,
*               ctx, rnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_sign_prehash(unsigned int param, const struct dsc$descriptor *sk,
                                const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                const struct dsc$descriptor *rnd, struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(rnd);
    DSC_IN(sig);
    PROGRAM_ERROR_IF(ph == 0, "HashML-DSA without a pre-hash function");
    return sign_msg(param, sk, msg, ctx, ph, rnd, sig);
}

/*
* Function: mldsa_verify_prehash
*
* Description: HashML-DSA.Verify (FIPS 204, Algorithm 5): verify_msg with the
*              pre-hash ph.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, ctx
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_verify_prehash(unsigned int param, const struct dsc$descriptor *pk,
                                  const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                  const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(sig);
    PROGRAM_ERROR_IF(ph == 0, "HashML-DSA without a pre-hash function");
    return verify_msg(param, pk, msg, ctx, ph, sig);
}

/*
* Function: mldsa_sign_mu
*
* Description: Sign_internal (FIPS 204, Algorithm 7) with mu (64 bytes)
*              computed by the caller (6.2: mu may be computed in another
*              module). Lengths are program errors. SS$_NORMAL, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       sk         dsc$descriptor *  const           IN
*       mu         dsc$descriptor *  const           IN
*       rnd        dsc$descriptor *  const           IN
*       sig        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, mu, rnd
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_sign_mu(unsigned int param, const struct dsc$descriptor *sk, const struct dsc$descriptor *mu,
                           const struct dsc$descriptor *rnd, struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC_IN(mu);
    DSC_IN(rnd);
    DSC_IN(sig);
    CR$CONTEXT(w);
    struct dsc64$descriptor k64, m64, g64;
    unsigned int st;
    PROGRAM_ERROR_IF(sk->dsc$w_length != mldsa_sk_len(param) || mu->dsc$w_length != MLDSA_MU ||
                     rnd->dsc$w_length != MLDSA_RND || sig->dsc$w_length != mldsa_sig_len(param),
                     "ML-DSA private key, mu, randomness or signature string not of its length");
    dsc64_of(&k64, sk);
    dsc64_of(&m64, mu);
    dsc64_of(&g64, sig);
    st = dsa_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        sk_decode(&w, &k64);
        cr_in(fld(&w, DF_MU), 0, &m64, 0, MLDSA_MU);
        sign_core(&w, rnd, &g64);
        dsa_free(&w);
    }
    return st;
}

/*
* Function: mldsa_verify_mu
*
* Description: Verify_internal (FIPS 204, Algorithm 8) with mu computed by the
*              caller: CR$_BADKEY for a pk of the wrong length, CR$_BADSIG for
*              a sig of the wrong length or one that does not verify,
*              SS$_NORMAL if it does; a mu of another length than 64 is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       pk         dsc$descriptor *  const           IN
*       mu         dsc$descriptor *  const           IN
*       sig        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, mu or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ML-DSA (FIPS 204)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int mldsa_verify_mu(unsigned int param, const struct dsc$descriptor *pk, const struct dsc$descriptor *mu,
                             const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC_IN(mu);
    DSC_IN(sig);
    CR$CONTEXT(w);
    struct dsc64$descriptor p64, m64, g64;
    unsigned int st;
    PROGRAM_ERROR_IF(mu->dsc$w_length != MLDSA_MU, "ML-DSA mu not 64 bytes");
    dsc64_of(&p64, pk);
    dsc64_of(&m64, mu);
    dsc64_of(&g64, sig);
    if (pk->dsc$w_length != mldsa_pk_len(param)) {
        st = CR$_BADKEY;
    } else if (sig->dsc$w_length != mldsa_sig_len(param)) {
        st = CR$_BADSIG;
    } else {
        st = dsa_new(&w, param);
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_in(fld(&w, DF_MU), 0, &m64, 0, MLDSA_MU);
            st = verify_core(&w, &p64, &g64) ? SS$_NORMAL : CR$_BADSIG;
            dsa_free(&w);
        }
    }
    return st;
}
