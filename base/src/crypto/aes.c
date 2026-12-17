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
 * aes.c - AES (FIPS 197), encryption and decryption: the portable code,
 * bitsliced and in constant time, and the choice of the processor's
 * instructions where cr_init found them (aes_x64.c). aes.h says why there
 * is no table and how the bitslicing works.
 *
 * The layout of a batch. A batch is 64 bytes, four blocks of 16. Byte k of
 * the batch is byte p = k mod 16 of block k / 16; within a block, byte p is
 * the state's row r = p mod 4 and column c = p / 4 (FIPS 197, 3.4: the
 * input fills the state column by column). Plane j holds bit j of byte k
 * at bit position k. So within each 16-bit group of a plane - one block -
 * the bits run column by column, four rows per column: a column is a group
 * of four bits (a nibble), and a row is every fourth bit. ShiftRows moves
 * bits between nibbles of the same group, MixColumns within a nibble;
 * nothing ever crosses into another block's group.
 *
 * GF(2^8). A byte is the polynomial b7 x^7 + ... + b0 over GF(2) (FIPS 197,
 * 4), so plane j is the coefficient of x^j for all 64 bytes. Products are
 * reduced modulo m(x) = x^8 + x^4 + x^3 + x + 1 (4.2).
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   AF_VARS  quadwords: the number of rounds
 *   AF_RK    quadword matrix, 15 rows of 8: the round keys bitsliced, row r
 *            the eight planes of round key r (the same 16 bytes in each of
 *            the four blocks)
 *   AF_RKB   bytes: the key schedule of FIPS 197, 5.2, as bytes - the round
 *            keys of the processor's instructions, which take them so
 *   AF_PL    quadword matrix, 7 rows of 8: the planes of the state and of
 *            the powers the S-box computes (rows PL_Q .. PL_T)
 *   AF_IO    bytes: the batch, four blocks in and out
 *   AF_DKB   bytes: the round keys of the processor's decryption
 *            instructions (FIPS 197, 5.3.5, the equivalent inverse cipher:
 *            the schedule in reverse, InvMixColumns applied to the middle
 *            keys); zeros on the portable path, whose inverse cipher (5.3)
 *            uses the round keys of AF_RK in reverse order
 *   AF_CV    bytes: the chaining value of CBC and CTS (cbc.c): the IV going
 *            in, the last ciphertext block coming out
 *   AF_CS    bytes: what cbc.c keeps while it works: the ciphertext blocks
 *            of a batch, which an in-place decryption overwrites before the
 *            next block needs them, and the last two blocks of CTS
 *
 * A function loads the planes it works on into scalars through the access
 * primitives (each dimension checked), computes on the scalars, and stores
 * the result the same way; it keeps no array. Every loop index is bounded
 * by a constant or by the key schedule's length, and no memory access
 * depends on a secret.
 */
#include "aes.h"
#include "cr_int.h"

#define AF_VARS 1
#define AF_RK   2
#define AF_RKB  3
#define AF_PL   4
#define AF_IO   5
#define AF_DKB  6
#define AF_CV   7
#define AF_CS   8

/* the rows of AF_PL */
#define PL_Q    0     /* the state                 */
#define PL_X2   1     /* x^2  of the state         */
#define PL_X3   2     /* x^3                       */
#define PL_X12  3     /* x^12                      */
#define PL_X15  4     /* x^15                      */
#define PL_X240 5     /* x^240                     */
#define PL_T    6     /* the power being computed  */

static const unsigned int k_aes_layout[] = {
    DSC$K_DTYPE_QU, 1, 0,                     /* AF_VARS */
    DSC$K_DTYPE_QU, 15, 8,                    /* AF_RK   */
    DSC$K_DTYPE_BU, 240, 0,                   /* AF_RKB  */
    DSC$K_DTYPE_QU, 7, 8,                     /* AF_PL   */
    DSC$K_DTYPE_BU, AES_BATCH * AES_BLOCK, 0, /* AF_IO   */
    DSC$K_DTYPE_BU, 240, 0,                   /* AF_DKB  */
    DSC$K_DTYPE_BU, AES_BLOCK, 0,             /* AF_CV   */
    DSC$K_DTYPE_BU, AES_BATCH * AES_BLOCK, 0  /* AF_CS   */
};
CR$TABLE(k_aes_lay, DSC$K_DTYPE_LU, 4, k_aes_layout);

/* masks of a 16-bit group (one block), repeated for the four blocks */
#define REP4(x) ((uint64_t) (x) * 0x0001000100010001u)

/*
* Function: bitslice
*
* Description: The 64 bytes of io into the planes of row PL_Q of pl: bit j of
*              byte k becomes bit k of plane j.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void bitslice(const struct dsc$descriptor_a *pl, const struct dsc$descriptor_a *io)
{
    uint64_t q0 = 0, q1 = 0, q2 = 0, q3 = 0, q4 = 0, q5 = 0, q6 = 0, q7 = 0;
    unsigned int k, b;
    for (k = 0; k < 64; k++) {
        b = cr_b(io, k);
        q0 |= (uint64_t) (b & 1u) << k;
        q1 |= (uint64_t) ((b >> 1) & 1u) << k;
        q2 |= (uint64_t) ((b >> 2) & 1u) << k;
        q3 |= (uint64_t) ((b >> 3) & 1u) << k;
        q4 |= (uint64_t) ((b >> 4) & 1u) << k;
        q5 |= (uint64_t) ((b >> 5) & 1u) << k;
        q6 |= (uint64_t) ((b >> 6) & 1u) << k;
        q7 |= (uint64_t) ((b >> 7) & 1u) << k;
    }
    cr_q2s(pl, PL_Q, 0, q0);
    cr_q2s(pl, PL_Q, 1, q1);
    cr_q2s(pl, PL_Q, 2, q2);
    cr_q2s(pl, PL_Q, 3, q3);
    cr_q2s(pl, PL_Q, 4, q4);
    cr_q2s(pl, PL_Q, 5, q5);
    cr_q2s(pl, PL_Q, 6, q6);
    cr_q2s(pl, PL_Q, 7, q7);
}

/*
* Function: unbitslice
*
* Description: The planes of row PL_Q of pl back into the 64 bytes of io.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void unbitslice(const struct dsc$descriptor_a *pl, const struct dsc$descriptor_a *io)
{
    uint64_t q0 = cr_q2(pl, PL_Q, 0), q1 = cr_q2(pl, PL_Q, 1), q2 = cr_q2(pl, PL_Q, 2), q3 = cr_q2(pl, PL_Q, 3);
    uint64_t q4 = cr_q2(pl, PL_Q, 4), q5 = cr_q2(pl, PL_Q, 5), q6 = cr_q2(pl, PL_Q, 6), q7 = cr_q2(pl, PL_Q, 7);
    unsigned int k, b;
    for (k = 0; k < 64; k++) {
        b = (unsigned int) ((q0 >> k) & 1u) | (unsigned int) ((q1 >> k) & 1u) << 1 |
            (unsigned int) ((q2 >> k) & 1u) << 2 | (unsigned int) ((q3 >> k) & 1u) << 3 |
            (unsigned int) ((q4 >> k) & 1u) << 4 | (unsigned int) ((q5 >> k) & 1u) << 5 |
            (unsigned int) ((q6 >> k) & 1u) << 6 | (unsigned int) ((q7 >> k) & 1u) << 7;
        cr_bs(io, k, b);
    }
}

/*
* Function: gf_mul
*
* Description: Row r of pl = row x * row y in GF(2^8), for the 64 lanes at
*              once. The coefficient c_k of the product is the sum (xor) of x_i
*              AND y_j over i + j = k (the 64 terms below, generated from that
*              rule); then the reduction modulo m(x): x^8 = x^4 + x^3 + x + 1,
*              so c_k for k >= 8 is added to c_(k-4), c_(k-5), c_(k-7) and
*              c_(k-8), from c_14 down, so that a term landing at 8 or above is
*              reduced later in the same sequence. Both operands are loaded
*              before r is stored, so r may be x or y.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       x          unsigned int        -               IN
*       y          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void gf_mul(const struct dsc$descriptor_a *pl, unsigned int r, unsigned int x, unsigned int y)
{
    uint64_t x0 = cr_q2(pl, x, 0), x1 = cr_q2(pl, x, 1), x2 = cr_q2(pl, x, 2), x3 = cr_q2(pl, x, 3);
    uint64_t x4 = cr_q2(pl, x, 4), x5 = cr_q2(pl, x, 5), x6 = cr_q2(pl, x, 6), x7 = cr_q2(pl, x, 7);
    uint64_t y0 = cr_q2(pl, y, 0), y1 = cr_q2(pl, y, 1), y2 = cr_q2(pl, y, 2), y3 = cr_q2(pl, y, 3);
    uint64_t y4 = cr_q2(pl, y, 4), y5 = cr_q2(pl, y, 5), y6 = cr_q2(pl, y, 6), y7 = cr_q2(pl, y, 7);
    uint64_t c0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14;
    c0 = (x0 & y0);
    c1 = (x0 & y1) ^ (x1 & y0);
    c2 = (x0 & y2) ^ (x1 & y1) ^ (x2 & y0);
    c3 = (x0 & y3) ^ (x1 & y2) ^ (x2 & y1) ^ (x3 & y0);
    c4 = (x0 & y4) ^ (x1 & y3) ^ (x2 & y2) ^ (x3 & y1) ^ (x4 & y0);
    c5 = (x0 & y5) ^ (x1 & y4) ^ (x2 & y3) ^ (x3 & y2) ^ (x4 & y1) ^ (x5 & y0);
    c6 = (x0 & y6) ^ (x1 & y5) ^ (x2 & y4) ^ (x3 & y3) ^ (x4 & y2) ^ (x5 & y1) ^ (x6 & y0);
    c7 = (x0 & y7) ^ (x1 & y6) ^ (x2 & y5) ^ (x3 & y4) ^ (x4 & y3) ^ (x5 & y2) ^ (x6 & y1) ^ (x7 & y0);
    c8 = (x1 & y7) ^ (x2 & y6) ^ (x3 & y5) ^ (x4 & y4) ^ (x5 & y3) ^ (x6 & y2) ^ (x7 & y1);
    c9 = (x2 & y7) ^ (x3 & y6) ^ (x4 & y5) ^ (x5 & y4) ^ (x6 & y3) ^ (x7 & y2);
    c10 = (x3 & y7) ^ (x4 & y6) ^ (x5 & y5) ^ (x6 & y4) ^ (x7 & y3);
    c11 = (x4 & y7) ^ (x5 & y6) ^ (x6 & y5) ^ (x7 & y4);
    c12 = (x5 & y7) ^ (x6 & y6) ^ (x7 & y5);
    c13 = (x6 & y7) ^ (x7 & y6);
    c14 = (x7 & y7);
    c10 ^= c14;
    c9 ^= c14;
    c7 ^= c14;
    c6 ^= c14;
    c9 ^= c13;
    c8 ^= c13;
    c6 ^= c13;
    c5 ^= c13;
    c8 ^= c12;
    c7 ^= c12;
    c5 ^= c12;
    c4 ^= c12;
    c7 ^= c11;
    c6 ^= c11;
    c4 ^= c11;
    c3 ^= c11;
    c6 ^= c10;
    c5 ^= c10;
    c3 ^= c10;
    c2 ^= c10;
    c5 ^= c9;
    c4 ^= c9;
    c2 ^= c9;
    c1 ^= c9;
    c4 ^= c8;
    c3 ^= c8;
    c1 ^= c8;
    c0 ^= c8;
    cr_q2s(pl, r, 0, c0);
    cr_q2s(pl, r, 1, c1);
    cr_q2s(pl, r, 2, c2);
    cr_q2s(pl, r, 3, c3);
    cr_q2s(pl, r, 4, c4);
    cr_q2s(pl, r, 5, c5);
    cr_q2s(pl, r, 6, c6);
    cr_q2s(pl, r, 7, c7);
}

/*
* Function: gf_sq
*
* Description: Row r of pl = row x squared in GF(2^8). Squaring over GF(2) only
*              spreads the coefficients (x_i goes to x^2i, the cross terms
*              cancel), so it needs no AND, only the reduction of gf_mul. r may
*              be x.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*       x          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void gf_sq(const struct dsc$descriptor_a *pl, unsigned int r, unsigned int x)
{
    uint64_t x0 = cr_q2(pl, x, 0), x1 = cr_q2(pl, x, 1), x2 = cr_q2(pl, x, 2), x3 = cr_q2(pl, x, 3);
    uint64_t x4 = cr_q2(pl, x, 4), x5 = cr_q2(pl, x, 5), x6 = cr_q2(pl, x, 6), x7 = cr_q2(pl, x, 7);
    uint64_t c0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14;
    c0 = x0;
    c1 = 0;
    c2 = x1;
    c3 = 0;
    c4 = x2;
    c5 = 0;
    c6 = x3;
    c7 = 0;
    c8 = x4;
    c9 = 0;
    c10 = x5;
    c11 = 0;
    c12 = x6;
    c13 = 0;
    c14 = x7;
    c10 ^= c14;
    c9 ^= c14;
    c7 ^= c14;
    c6 ^= c14;
    c9 ^= c13;
    c8 ^= c13;
    c6 ^= c13;
    c5 ^= c13;
    c8 ^= c12;
    c7 ^= c12;
    c5 ^= c12;
    c4 ^= c12;
    c7 ^= c11;
    c6 ^= c11;
    c4 ^= c11;
    c3 ^= c11;
    c6 ^= c10;
    c5 ^= c10;
    c3 ^= c10;
    c2 ^= c10;
    c5 ^= c9;
    c4 ^= c9;
    c2 ^= c9;
    c1 ^= c9;
    c4 ^= c8;
    c3 ^= c8;
    c1 ^= c8;
    c0 ^= c8;
    cr_q2s(pl, r, 0, c0);
    cr_q2s(pl, r, 1, c1);
    cr_q2s(pl, r, 2, c2);
    cr_q2s(pl, r, 3, c3);
    cr_q2s(pl, r, 4, c4);
    cr_q2s(pl, r, 5, c5);
    cr_q2s(pl, r, 6, c6);
    cr_q2s(pl, r, 7, c7);
}

/*
* Function: invert
*
* Description: Row PL_T of pl = the multiplicative inverse in GF(2^8) of every
*              byte of row PL_Q (FIPS 197, 4.4), for SubBytes and InvSubBytes:
*              computed as x^254, which is x^-1 for x != 0 (the group has 255
*              elements) and 0 for 0, as the standard maps {00} to itself. The
*              chain: x^2, x^3 = x^2 x, x^12 = (x^3)^4, x^15 = x^12 x^3, x^240
*              = (x^15)^16, x^252 = x^240 x^12, x^254 = x^252 x^2: four
*              multiplications and seven squarings. Rows PL_X2 .. PL_X240 hold
*              the intermediate powers; PL_Q is not changed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static void invert(const struct dsc$descriptor_a *pl)
{
    gf_sq(pl, PL_X2, PL_Q);                      /* x^2   */
    gf_mul(pl, PL_X3, PL_X2, PL_Q);              /* x^3   */
    gf_sq(pl, PL_T, PL_X3);                      /* x^6   */
    gf_sq(pl, PL_X12, PL_T);                     /* x^12  */
    gf_mul(pl, PL_X15, PL_X12, PL_X3);           /* x^15  */
    gf_sq(pl, PL_T, PL_X15);                     /* x^30  */
    gf_sq(pl, PL_T, PL_T);                       /* x^60  */
    gf_sq(pl, PL_T, PL_T);                       /* x^120 */
    gf_sq(pl, PL_X240, PL_T);                    /* x^240 */
    gf_mul(pl, PL_T, PL_X240, PL_X12);           /* x^252 */
    gf_mul(pl, PL_T, PL_T, PL_X2);               /* x^254 = x^-1 */
}

/*
* Function: sub_bytes
*
* Description: SubBytes (FIPS 197, 5.1.1) on all 64 bytes of row PL_Q of pl:
*              the multiplicative inverse in GF(2^8) (invert), then the affine
*              map b'_i = b_i ^ b_(i+4) ^ b_(i+5) ^ b_(i+6) ^ b_(i+7) ^ c_i,
*              indices mod 8, c = {63}.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*   2026-12-17  Bruli       Claude       The inverse moved to invert, which InvSubBytes shares
*
* Copyright: (C) Bruli, 2026
*
*/
static void sub_bytes(const struct dsc$descriptor_a *pl)
{
    uint64_t t0, t1, t2, t3, t4, t5, t6, t7, c;
    invert(pl);
    t0 = cr_q2(pl, PL_T, 0);
    t1 = cr_q2(pl, PL_T, 1);
    t2 = cr_q2(pl, PL_T, 2);
    t3 = cr_q2(pl, PL_T, 3);
    t4 = cr_q2(pl, PL_T, 4);
    t5 = cr_q2(pl, PL_T, 5);
    t6 = cr_q2(pl, PL_T, 6);
    t7 = cr_q2(pl, PL_T, 7);
    /* {63} = 0110 0011: c_j is 1 for j = 0, 1, 5, 6; a 1 complements the
     * plane in every lane */
    c = ~(uint64_t) 0;
    cr_q2s(pl, PL_Q, 0, t0 ^ t4 ^ t5 ^ t6 ^ t7 ^ c);
    cr_q2s(pl, PL_Q, 1, t1 ^ t5 ^ t6 ^ t7 ^ t0 ^ c);
    cr_q2s(pl, PL_Q, 2, t2 ^ t6 ^ t7 ^ t0 ^ t1);
    cr_q2s(pl, PL_Q, 3, t3 ^ t7 ^ t0 ^ t1 ^ t2);
    cr_q2s(pl, PL_Q, 4, t4 ^ t0 ^ t1 ^ t2 ^ t3);
    cr_q2s(pl, PL_Q, 5, t5 ^ t1 ^ t2 ^ t3 ^ t4 ^ c);
    cr_q2s(pl, PL_Q, 6, t6 ^ t2 ^ t3 ^ t4 ^ t5 ^ c);
    cr_q2s(pl, PL_Q, 7, t7 ^ t3 ^ t4 ^ t5 ^ t6);
}

/*
* Function: shift_rows
*
* Description: ShiftRows (FIPS 197, 5.1.2): s'(r,c) = s(r, (c + r) mod 4). In a
*              group, byte (r,c) is bit 4c + r, so the new bit 4c + r is the
*              old bit 4((c + r) mod 4) + r: row 0 stays; row 1 takes the bit 4
*              above (columns 0-2) or 12 below (column 3); row 2 the bit 8
*              above (columns 0, 1) or 8 below (2, 3); row 3 the bit 12 above
*              (column 0) or 4 below (1-3). Each mask picks the rows and
*              columns one shift serves; the seven masks of a group cover its
*              16 bits once (0x1111 + 0x0222 + 0x2000 + 0x0044 + 0x4400 +
*              0x0008 + 0x8880 = 0xFFFF), and no shifted bit leaves its group.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void shift_rows(const struct dsc$descriptor_a *pl)
{
    unsigned int j;
    uint64_t x;
    for (j = 0; j < 8; j++) {
        x = cr_q2(pl, PL_Q, j);
        cr_q2s(pl, PL_Q, j,
               (x & REP4(0x1111)) |                                        /* row 0 */
                   ((x >> 4) & REP4(0x0222)) | ((x << 12) & REP4(0x2000)) |    /* row 1 */
                   ((x >> 8) & REP4(0x0044)) | ((x << 8) & REP4(0x4400)) |     /* row 2 */
                   ((x >> 12) & REP4(0x0008)) | ((x << 4) & REP4(0x8880)));    /* row 3 */
    }
}

/*
* Function: rot1
*
* Description: The nibbles (columns) of x rotated by one row: new bit r of a
*              nibble = old bit (r + 1) mod 4 of the same nibble - s_(r+1) for
*              every byte at once.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t rot1(uint64_t x)
{
    return ((x >> 1) & REP4(0x7777)) | ((x << 3) & REP4(0x8888));
}

/*
* Function: rot23
*
* Description: s_(r+2) ^ s_(r+3) for every byte of the plane x: its nibbles
*              rotated by two rows and by three rows, xored.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t rot23(uint64_t x)
{
    return (((x >> 2) & REP4(0x3333)) | ((x << 2) & REP4(0xCCCC))) ^
           (((x >> 3) & REP4(0x1111)) | ((x << 1) & REP4(0xEEEE)));
}

/*
* Function: mix_columns
*
* Description: MixColumns (FIPS 197, 5.1.3): s'_r = 2 s_r ^ 3 s_(r+1) ^ s_(r+2)
*              ^ s_(r+3) in each column, rows mod 4, which is 2 (s_r ^ s_(r+1))
*              ^ s_(r+1) ^ s_(r+2) ^ s_(r+3). A column is a nibble, so s_(r+k)
*              for every byte at once is the plane with each nibble rotated by
*              k rows. Multiplying by 2 (xtime, 4.2.1) moves each coefficient
*              up one plane, and the one that falls out at x^8 comes back as
*              x^4 + x^3 + x + 1 (planes 4, 3, 1 and 0).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void mix_columns(const struct dsc$descriptor_a *pl)
{
    uint64_t q0 = cr_q2(pl, PL_Q, 0), q1 = cr_q2(pl, PL_Q, 1), q2 = cr_q2(pl, PL_Q, 2), q3 = cr_q2(pl, PL_Q, 3);
    uint64_t q4 = cr_q2(pl, PL_Q, 4), q5 = cr_q2(pl, PL_Q, 5), q6 = cr_q2(pl, PL_Q, 6), q7 = cr_q2(pl, PL_Q, 7);
    /* t = s_r ^ s_(r+1), plane by plane */
    uint64_t t0 = q0 ^ rot1(q0), t1 = q1 ^ rot1(q1), t2 = q2 ^ rot1(q2), t3 = q3 ^ rot1(q3);
    uint64_t t4 = q4 ^ rot1(q4), t5 = q5 ^ rot1(q5), t6 = q6 ^ rot1(q6), t7 = q7 ^ rot1(q7);
    /* xtime(t) ^ s_(r+1) ^ s_(r+2) ^ s_(r+3) */
    cr_q2s(pl, PL_Q, 0, t7 ^ rot1(q0) ^ rot23(q0));
    cr_q2s(pl, PL_Q, 1, t0 ^ t7 ^ rot1(q1) ^ rot23(q1));
    cr_q2s(pl, PL_Q, 2, t1 ^ rot1(q2) ^ rot23(q2));
    cr_q2s(pl, PL_Q, 3, t2 ^ t7 ^ rot1(q3) ^ rot23(q3));
    cr_q2s(pl, PL_Q, 4, t3 ^ t7 ^ rot1(q4) ^ rot23(q4));
    cr_q2s(pl, PL_Q, 5, t4 ^ rot1(q5) ^ rot23(q5));
    cr_q2s(pl, PL_Q, 6, t5 ^ rot1(q6) ^ rot23(q6));
    cr_q2s(pl, PL_Q, 7, t6 ^ rot1(q7) ^ rot23(q7));
}

/*
* Function: inv_sub_bytes
*
* Description: InvSubBytes (FIPS 197, 5.3.2) on all 64 bytes of row PL_Q of pl:
*              the inverse of SubBytes's affine map first, b_i = b'_(i+2) ^
*              b'_(i+5) ^ b'_(i+7) ^ d_i, indices mod 8, d = {05} (the
*              circulant matrix with ones at 0, 4, 5, 6, 7 has the inverse with
*              ones at 2, 5, 7, and that inverse maps {63} to {05}), then the
*              multiplicative inverse (invert), whose result is copied back
*              into PL_Q. All eight planes are loaded before the first is
*              stored, because each new plane reads three old ones.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static void inv_sub_bytes(const struct dsc$descriptor_a *pl)
{
    uint64_t q0 = cr_q2(pl, PL_Q, 0), q1 = cr_q2(pl, PL_Q, 1), q2 = cr_q2(pl, PL_Q, 2), q3 = cr_q2(pl, PL_Q, 3);
    uint64_t q4 = cr_q2(pl, PL_Q, 4), q5 = cr_q2(pl, PL_Q, 5), q6 = cr_q2(pl, PL_Q, 6), q7 = cr_q2(pl, PL_Q, 7);
    /* {05} = 0000 0101: d_j is 1 for j = 0 and 2 */
    uint64_t c = ~(uint64_t) 0;
    unsigned int j;
    cr_q2s(pl, PL_Q, 0, q2 ^ q5 ^ q7 ^ c);
    cr_q2s(pl, PL_Q, 1, q3 ^ q6 ^ q0);
    cr_q2s(pl, PL_Q, 2, q4 ^ q7 ^ q1 ^ c);
    cr_q2s(pl, PL_Q, 3, q5 ^ q0 ^ q2);
    cr_q2s(pl, PL_Q, 4, q6 ^ q1 ^ q3);
    cr_q2s(pl, PL_Q, 5, q7 ^ q2 ^ q4);
    cr_q2s(pl, PL_Q, 6, q0 ^ q3 ^ q5);
    cr_q2s(pl, PL_Q, 7, q1 ^ q4 ^ q6);
    invert(pl);
    for (j = 0; j < 8; j++) cr_q2s(pl, PL_Q, j, cr_q2(pl, PL_T, j));
}

/*
* Function: inv_shift_rows
*
* Description: InvShiftRows (FIPS 197, 5.3.1): s'(r, c) = s(r, (c - r) mod 4),
*              the inverse of shift_rows. The new bit 4c + r is the old bit
*              4((c - r) mod 4) + r: row 0 stays; row 1 takes the bit 4 below
*              (columns 1-3) or 12 above (column 0); row 2 the bit 8 below
*              (columns 2, 3) or 8 above (0, 1); row 3 the bit 4 above (columns
*              0-2) or 12 below (column 3). The seven masks of a group cover
*              its 16 bits once (0x1111 + 0x2220 + 0x0002 + 0x4400 + 0x0044 +
*              0x0888 + 0x8000 = 0xFFFF); a bit that a shift carries into the
*              next or the previous group lands where that group's mask for the
*              same shift is zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static void inv_shift_rows(const struct dsc$descriptor_a *pl)
{
    unsigned int j;
    uint64_t x;
    for (j = 0; j < 8; j++) {
        x = cr_q2(pl, PL_Q, j);
        cr_q2s(pl, PL_Q, j,
               (x & REP4(0x1111)) |                                        /* row 0 */
                   ((x << 4) & REP4(0x2220)) | ((x >> 12) & REP4(0x0002)) |    /* row 1 */
                   ((x << 8) & REP4(0x4400)) | ((x >> 8) & REP4(0x0044)) |     /* row 2 */
                   ((x >> 4) & REP4(0x0888)) | ((x << 12) & REP4(0x8000)));    /* row 3 */
    }
}

/*
* Function: rot2
*
* Description: The nibbles (columns) of x rotated by two rows: new bit r of a
*              nibble = old bit (r + 2) mod 4 of the same nibble - s_(r+2) for
*              every byte at once.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t rot2(uint64_t x)
{
    return ((x >> 2) & REP4(0x3333)) | ((x << 2) & REP4(0xCCCC));
}

/*
* Function: inv_mix_columns
*
* Description: InvMixColumns (FIPS 197, 5.3.3) on row PL_Q of pl: a column
*              times {0b}x^3 + {0d}x^2 + {09}x + {0e} modulo x^4 + 1. That
*              polynomial is MixColumns's {03}x^3 + {01}x^2 + {01}x + {02}
*              times {04}x^2 + {05} (multiplied out: x^5 = x and x^4 = 1 modulo
*              x^4 + 1, and {0c} ^ {05} = {09}, {04} ^ {0a} = {0e}), so the
*              column is first multiplied by {04}x^2 + {05} - a_r ^= {04}(a_r ^
*              a_(r+2)) for every row r - and then given to mix_columns ("The
*              Design of Rijndael", 4.1.3). {04}w is xtime applied twice,
*              written out per plane: xtime moves plane j to j + 1 and adds
*              plane 7 into planes 0, 1, 3 and 4 (the reduction by {1b}).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static void inv_mix_columns(const struct dsc$descriptor_a *pl)
{
    uint64_t q0 = cr_q2(pl, PL_Q, 0), q1 = cr_q2(pl, PL_Q, 1), q2 = cr_q2(pl, PL_Q, 2), q3 = cr_q2(pl, PL_Q, 3);
    uint64_t q4 = cr_q2(pl, PL_Q, 4), q5 = cr_q2(pl, PL_Q, 5), q6 = cr_q2(pl, PL_Q, 6), q7 = cr_q2(pl, PL_Q, 7);
    /* w = s_r ^ s_(r+2): a0 ^ a2 at rows 0 and 2, a1 ^ a3 at rows 1 and 3 */
    uint64_t w0 = q0 ^ rot2(q0), w1 = q1 ^ rot2(q1), w2 = q2 ^ rot2(q2), w3 = q3 ^ rot2(q3);
    uint64_t w4 = q4 ^ rot2(q4), w5 = q5 ^ rot2(q5), w6 = q6 ^ rot2(q6), w7 = q7 ^ rot2(q7);
    /* s ^= {04} w: xtime(w) = (w7, w0^w7, w1, w2^w7, w3^w7, w4, w5, w6) for
     * planes 0 .. 7; xtime of that = (w6, w6^w7, w0^w7, w1^w6, w2^w6^w7,
     * w3^w7, w4, w5) */
    cr_q2s(pl, PL_Q, 0, q0 ^ w6);
    cr_q2s(pl, PL_Q, 1, q1 ^ w6 ^ w7);
    cr_q2s(pl, PL_Q, 2, q2 ^ w0 ^ w7);
    cr_q2s(pl, PL_Q, 3, q3 ^ w1 ^ w6);
    cr_q2s(pl, PL_Q, 4, q4 ^ w2 ^ w6 ^ w7);
    cr_q2s(pl, PL_Q, 5, q5 ^ w3 ^ w7);
    cr_q2s(pl, PL_Q, 6, q6 ^ w4);
    cr_q2s(pl, PL_Q, 7, q7 ^ w5);
    mix_columns(pl);
}

/*
* Function: add_round_key
*
* Description: AddRoundKey (FIPS 197, 5.1.4) with round key r: row r of rk (the
*              planes of the key, the same 16 bytes for each block) xored into
*              the state.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pl         dsc$descriptor_a *  const           IN
*       rk         dsc$descriptor_a *  const           IN
*       r          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_round_key(const struct dsc$descriptor_a *pl, const struct dsc$descriptor_a *rk, unsigned int r)
{
    unsigned int j;
    for (j = 0; j < 8; j++) cr_q2s(pl, PL_Q, j, cr_q2(pl, PL_Q, j) ^ cr_q2(rk, r, j));
}

/*
* Function: encrypt_portable
*
* Description: Encrypts the four blocks of the batch array of the AES context
*              ctx in place (FIPS 197, 5.1, Cipher) with the portable code:
*              AddRoundKey with key 0; nr - 1 rounds of SubBytes, ShiftRows,
*              MixColumns and AddRoundKey; a last round without MixColumns.
*              After the result is written back, the planes (the state and the
*              powers of the S-box) are wiped.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void encrypt_portable(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *pl = cr_fld(ctx, BLK$K_AES, AF_PL);
    const struct dsc$descriptor_a *rk = cr_fld(ctx, BLK$K_AES, AF_RK);
    const struct dsc$descriptor_a *io = cr_fld(ctx, BLK$K_AES, AF_IO);
    unsigned int nr = aes_rounds(ctx), r;
    bitslice(pl, io);
    add_round_key(pl, rk, 0);
    for (r = 1; r < nr; r++) {
        sub_bytes(pl);
        shift_rows(pl);
        mix_columns(pl);
        add_round_key(pl, rk, r);
    }
    sub_bytes(pl);
    shift_rows(pl);
    add_round_key(pl, rk, nr);
    unbitslice(pl, io);
    cr_wipe(pl);
}

/*
* Function: decrypt_portable
*
* Description: Decrypts the four blocks of the batch array of the AES context
*              ctx in place (FIPS 197, 5.3, InvCipher) with the portable code:
*              AddRoundKey with the last round key; nr - 1 rounds of
*              InvShiftRows, InvSubBytes, AddRoundKey and InvMixColumns, the
*              round keys taken backwards; a last round without InvMixColumns,
*              ending with round key 0. The planes are wiped after.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
static void decrypt_portable(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *pl = cr_fld(ctx, BLK$K_AES, AF_PL);
    const struct dsc$descriptor_a *rk = cr_fld(ctx, BLK$K_AES, AF_RK);
    const struct dsc$descriptor_a *io = cr_fld(ctx, BLK$K_AES, AF_IO);
    unsigned int nr = aes_rounds(ctx), r;
    bitslice(pl, io);
    add_round_key(pl, rk, nr);
    for (r = nr - 1; r > 0; r--) {
        inv_shift_rows(pl);
        inv_sub_bytes(pl);
        add_round_key(pl, rk, r);
        inv_mix_columns(pl);
    }
    inv_shift_rows(pl);
    inv_sub_bytes(pl);
    add_round_key(pl, rk, 0);
    unbitslice(pl, io);
    cr_wipe(pl);
}

/*
* Function: aes_rounds
*
* Description: The number of rounds of the AES context ctx: 10, 12 or 14.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int aes_rounds(const struct dsc$descriptor_a *ctx)
{
    return (unsigned int) cr_q(cr_fld(ctx, BLK$K_AES, AF_VARS), 0);
}

/*
* Function: aes_batch
*
* Description: The batch array (64 bytes) of the AES context ctx, which gcm.c
*              fills with counter blocks and reads the key stream from.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *aes_batch(const struct dsc$descriptor_a *ctx)
{
    return cr_fld(ctx, BLK$K_AES, AF_IO);
}

/*
* Function: aes_round_keys
*
* Description: The key schedule of the AES context ctx as bytes, for the
*              processor's instructions.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *aes_round_keys(const struct dsc$descriptor_a *ctx)
{
    return cr_fld(ctx, BLK$K_AES, AF_RKB);
}

/*
* Function: aes_encrypt_batch
*
* Description: Encrypts the four blocks of the batch array of the AES context
*              ctx in place: on the processor's instructions when cr_init chose
*              them, else with the portable code.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_encrypt_batch(const struct dsc$descriptor_a *ctx)
{
    if (cr_hardware()) {
        aesx_encrypt_batch(aes_round_keys(ctx), aes_rounds(ctx), aes_batch(ctx));
    } else {
        encrypt_portable(ctx);
    }
}

/*
* Function: aes_decrypt_batch
*
* Description: Decrypts the four blocks of the batch array of the AES context
*              ctx in place: on the processor's instructions when cr_init chose
*              them, with the decryption round keys aes_new made for them, else
*              with the portable code.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_decrypt_batch(const struct dsc$descriptor_a *ctx)
{
    if (cr_hardware()) {
        aesx_decrypt_batch(aes_decrypt_keys(ctx), aes_rounds(ctx), aes_batch(ctx));
    } else {
        decrypt_portable(ctx);
    }
}

/*
* Function: aes_decrypt_keys
*
* Description: The round keys of the processor's decryption instructions of the
*              AES context ctx (FIPS 197, 5.3.5): zeros on the portable path.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *aes_decrypt_keys(const struct dsc$descriptor_a *ctx)
{
    return cr_fld(ctx, BLK$K_AES, AF_DKB);
}

/*
* Function: aes_chain
*
* Description: The chaining-value array (16 bytes) of the AES context ctx, in
*              which cbc.c keeps the IV and then the last ciphertext block.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *aes_chain(const struct dsc$descriptor_a *ctx)
{
    return cr_fld(ctx, BLK$K_AES, AF_CV);
}

/*
* Function: aes_saved
*
* Description: The array (64 bytes) in which cbc.c keeps the ciphertext blocks
*              of a batch and the last blocks of CTS.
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
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *aes_saved(const struct dsc$descriptor_a *ctx)
{
    return cr_fld(ctx, BLK$K_AES, AF_CS);
}

/*
* Function: sub_word
*
* Description: SubWord (FIPS 197, 5.2): the S-box on bytes i .. i + 3 of the
*              key schedule rkb, in place, through the same bitsliced sub_bytes
*              as the cipher (lanes 0 to 3 of a batch; the other 60 lanes are
*              zeros, and their results are not read) - so the key schedule,
*              which works on the key's own bytes, uses no table either.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void sub_word(const struct dsc$descriptor_a *ctx, size_t i)
{
    const struct dsc$descriptor_a *rkb = cr_fld(ctx, BLK$K_AES, AF_RKB);
    const struct dsc$descriptor_a *io = cr_fld(ctx, BLK$K_AES, AF_IO);
    const struct dsc$descriptor_a *pl = cr_fld(ctx, BLK$K_AES, AF_PL);
    unsigned int k;
    cr_wipe(io);
    for (k = 0; k < 4; k++) cr_bs(io, k, cr_b(rkb, i + k));
    bitslice(pl, io);
    sub_bytes(pl);
    unbitslice(pl, io);
    for (k = 0; k < 4; k++) cr_bs(rkb, i + k, cr_b(io, k));
}

/*
* Function: expand_key
*
* Description: KeyExpansion (FIPS 197, 5.2) of the nk-word key already in the
*              first 4 nk bytes of the key schedule array into its 4 (nr + 1)
*              words: word i is w[i - nk] xor temp, temp = w[i - 1], after
*              RotWord, SubWord and Rcon for i a multiple of nk, after SubWord
*              alone for i = 4 mod 8 with a 256-bit key. Then each round key -
*              16 bytes, the state's order - repeated for the four blocks and
*              bitsliced into a row of the round key matrix. Rcon is the power
*              of x for the round, {01}, {02}, ..., {1b}, {36}: public,
*              computed by xtime. The batch and the planes are wiped after.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nk         unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static void expand_key(const struct dsc$descriptor_a *ctx, unsigned int nk)
{
    const struct dsc$descriptor_a *rkb = cr_fld(ctx, BLK$K_AES, AF_RKB);
    const struct dsc$descriptor_a *rk = cr_fld(ctx, BLK$K_AES, AF_RK);
    const struct dsc$descriptor_a *io = cr_fld(ctx, BLK$K_AES, AF_IO);
    const struct dsc$descriptor_a *pl = cr_fld(ctx, BLK$K_AES, AF_PL);
    unsigned int nr = aes_rounds(ctx);
    size_t words = 4 * ((size_t) nr + 1), i, k;
    unsigned int r, j, rcon = 1, t;
    for (i = nk; i < words; i++) {
        /* temp = w[i - 1], built in place at w[i] */
        for (k = 0; k < 4; k++) cr_bs(rkb, 4 * i + k, cr_b(rkb, 4 * (i - 1) + k));
        if (i % nk == 0) {
            t = cr_b(rkb, 4 * i);                                   /* RotWord */
            cr_bs(rkb, 4 * i, cr_b(rkb, 4 * i + 1));
            cr_bs(rkb, 4 * i + 1, cr_b(rkb, 4 * i + 2));
            cr_bs(rkb, 4 * i + 2, cr_b(rkb, 4 * i + 3));
            cr_bs(rkb, 4 * i + 3, t);
            sub_word(ctx, 4 * i);
            cr_bs(rkb, 4 * i, cr_b(rkb, 4 * i) ^ rcon);
            rcon = ((rcon << 1) ^ ((rcon >> 7) * 0x1bu)) & 0xffu;   /* xtime */
        } else if (nk > 6 && i % nk == 4) {
            sub_word(ctx, 4 * i);
        }
        for (k = 0; k < 4; k++) cr_bs(rkb, 4 * i + k, cr_b(rkb, 4 * i + k) ^ cr_b(rkb, 4 * (i - nk) + k));
    }
    for (r = 0; r <= nr; r++) {
        for (k = 0; k < AES_BATCH * AES_BLOCK; k++) cr_bs(io, k, cr_b(rkb, 16 * r + k % 16));
        bitslice(pl, io);
        for (j = 0; j < 8; j++) cr_q2s(rk, r, j, cr_q2(pl, PL_Q, j));
    }
    cr_wipe(io);
    cr_wipe(pl);
}

/*
* Function: aes_new
*
* Description: A new expanded key in the crypto zone, described into ctx (empty
*              before), from key: 16, 24 or 32 bytes (nk = 4, 6, 8 words, nr =
*              10, 12, 14 rounds, FIPS 197 5, Figure 4); another length is a
*              program error. On the processor path the decryption round keys
*              are made as well (aesx_decrypt_keys). SS$_NORMAL, or the zone's
*              failure with ctx still empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       key        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*   2026-12-17  Bruli       Claude       The decryption round keys of the processor path
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int aes_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    size_t kl = key->dsc$w_length;
    struct dsc64$descriptor k64;
    unsigned int st;
    PROGRAM_ERROR_IF(kl != 16 && kl != 24 && kl != 32, "AES key of another length than 16, 24 or 32 bytes");
    st = cr_ctx_new(ctx, BLK$K_AES, &k_aes_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(ctx, BLK$K_AES, AF_VARS), 0, kl / 4 + 6);
        dsc64_of(&k64, key);
        cr_in(cr_fld(ctx, BLK$K_AES, AF_RKB), 0, &k64, 0, kl);
        expand_key(ctx, (unsigned int) (kl / 4));
        if (cr_hardware()) {
            aesx_decrypt_keys(cr_fld(ctx, BLK$K_AES, AF_RKB), aes_rounds(ctx), cr_fld(ctx, BLK$K_AES, AF_DKB));
        }
    }
    return st;
}

/*
* Function: aes_encrypt
*
* Description: Encrypts the 16 bytes of in into out (16 bytes; it may be the
*              same string as in): one block in lane block 0 of a batch, the
*              other three zeros. Lengths other than 16 are program errors.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc$descriptor *    const           IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *in, struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx);
    struct dsc64$descriptor i64, o64;
    PROGRAM_ERROR_IF(in->dsc$w_length != AES_BLOCK || out->dsc$w_length != AES_BLOCK, "AES block not 16 bytes");
    cr_wipe(io);
    dsc64_of(&i64, in);
    cr_in(io, 0, &i64, 0, AES_BLOCK);
    aes_encrypt_batch(ctx);
    dsc64_of(&o64, out);
    cr_out(&o64, 0, io, 0, AES_BLOCK);
    cr_wipe(io);
}

/*
* Function: aes_decrypt
*
* Description: Decrypts the 16 bytes of in into out (16 bytes; it may be the
*              same string as in), as aes_encrypt encrypts. Lengths other than
*              16 are program errors.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc$descriptor *    const           IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption, for CBC and CTS
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *in, struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx);
    struct dsc64$descriptor i64, o64;
    PROGRAM_ERROR_IF(in->dsc$w_length != AES_BLOCK || out->dsc$w_length != AES_BLOCK, "AES block not 16 bytes");
    cr_wipe(io);
    dsc64_of(&i64, in);
    cr_in(io, 0, &i64, 0, AES_BLOCK);
    aes_decrypt_batch(ctx);
    dsc64_of(&o64, out);
    cr_out(&o64, 0, io, 0, AES_BLOCK);
    cr_wipe(io);
}

/*
* Function: aes_free
*
* Description: Ends the key ctx: wiped, given back to the crypto zone, ctx
*              emptied (cr.h, ownership).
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_free(struct dsc$descriptor_a *ctx)
{
    cr_ctx_free(ctx, BLK$K_AES);
}
