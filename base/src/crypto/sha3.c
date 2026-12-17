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
 * sha3.c - Keccak-f[1600], SHA-3 and SHAKE (FIPS 202). sha3.h says where
 * they are used and how a sponge works.
 *
 * The state (FIPS 202, 3.1): 25 lanes of 64 bits, lane (x, y) at index
 * x + 5y, the bits of a lane in little-endian order - byte i of the state
 * is byte i mod 8 of lane i / 8 (3.1.2 and the conversion of B.1). The
 * permutation loads the 25 lanes into scalars, runs the 24 rounds on them
 * and stores them back; each round is theta, rho, pi, chi and iota as
 * written out below. The rotation offsets of rho (3.2.2) and the round
 * constants of iota (3.2.5) were computed from their definitions by the
 * generator of this code and checked against the tables FIPS 202 prints;
 * the round constants are the table k_rc.
 *
 * The functions (6.1, 6.2): SHA3-d is KECCAK[2d] on M || 01 with d bits
 * out; SHAKE128 and SHAKE256 are KECCAK[256] and KECCAK[512] on M || 1111.
 * The capacity c = 2d (or 256, 512) leaves a rate of 200 - c/8 bytes. The
 * suffix bits and the first bit of pad10*1 together are the "domain byte"
 * xored in after the message - 0x06 for SHA-3, 0x1F for SHAKE - and the
 * final 1 bit of pad10*1 is 0x80 in the last byte of the rate.
 *
 * The context (cr.h) is two arrays in the crypto zone:
 *
 *   SF_VARS  quadwords: the function, the rate in bytes, the position in
 *            the rate block (bytes absorbed, or squeezed, since the last
 *            permutation), 1 once squeezing has begun
 *   SF_ST    quadwords: the 25 lanes
 */
#include "sha3.h"
#include "cr_int.h"

#define SF_VARS 1
#define SF_ST   2

/* the elements of SF_VARS */
#define SV_ALG  0
#define SV_RATE 1
#define SV_POS  2
#define SV_SQZ  3

static const unsigned int k_sha3_layout[] = {
    DSC$K_DTYPE_QU, 4, 0,                     /* SF_VARS */
    DSC$K_DTYPE_QU, 25, 0                     /* SF_ST   */
};
CR$TABLE(k_sha3_lay, DSC$K_DTYPE_LU, 4, k_sha3_layout);

/* the six functions, one row each: rate in bytes, digest bytes (0: SHAKE),
 * domain byte */
#define FI_RATE 0
#define FI_DLEN 1
#define FI_DOM  2
#define FI_N    3
static const unsigned int k_fn_info[6 * FI_N] = {
    144, 28, 0x06,                            /* SHA3$K_224      */
    136, 32, 0x06,                            /* SHA3$K_256      */
    104, 48, 0x06,                            /* SHA3$K_384      */
    72, 64, 0x06,                             /* SHA3$K_512      */
    168, 0, 0x1f,                             /* SHA3$K_SHAKE128 */
    136, 0, 0x1f                              /* SHA3$K_SHAKE256 */
};
CR$TABLE(k_fn, DSC$K_DTYPE_LU, 4, k_fn_info);

/* the round constants of iota, RC[i_r] of FIPS 202, 3.2.5 */
static const uint64_t k_rc[24] = {
    0x0000000000000001u, 0x0000000000008082u, 0x800000000000808au,
    0x8000000080008000u, 0x000000000000808bu, 0x0000000080000001u,
    0x8000000080008081u, 0x8000000000008009u, 0x000000000000008au,
    0x0000000000000088u, 0x0000000080008009u, 0x000000008000000au,
    0x000000008000808bu, 0x800000000000008bu, 0x8000000000008089u,
    0x8000000000008003u, 0x8000000000008002u, 0x8000000000000080u,
    0x000000000000800au, 0x800000008000000au, 0x8000000080008081u,
    0x8000000000008080u, 0x0000000080000001u, 0x8000000080008008u
};
CR$TABLE(k_rc_d, DSC$K_DTYPE_QU, 8, k_rc);

/*
* Function: fn_info
*
* Description: Entry what (FI_...) of the row of alg in k_fn_info; an alg that
*              is not one of the six SHA3$K_ ids is a program error.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       alg        unsigned int  -               IN
*       what       unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int fn_info(unsigned int alg, unsigned int what)
{
    PROGRAM_ERROR_IF(alg < SHA3$K_224 || alg > SHA3$K_SHAKE256, "no such SHA-3 function");
    return cr_l(&k_fn, (size_t) (alg - SHA3$K_224) * FI_N + what);
}

/*
* Function: sha3_len
*
* Description: The digest length of alg in bytes: 28, 32, 48 or 64 for SHA-3, 0
*              for SHAKE, whose output is as long as asked for.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       alg        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t sha3_len(unsigned int alg)
{
    return fn_info(alg, FI_DLEN);
}

/*
* Function: keccak_f
*
* Description: Keccak-f[1600] (FIPS 202, 3.3 and 3.4: Keccak-p with 24 rounds)
*              on the 25 lanes of st, in place: loaded into scalars, 24 rounds
*              of theta, rho, pi, chi and iota, stored back. Scalar names: a_xy
*              is lane (x, y), b_xy the lanes after rho and pi, c_x the column
*              parities, d_x what theta xors into column x. The intermediate
*              lanes are left in no array.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       st         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
static void keccak_f(const struct dsc$descriptor_a *st)
{
    uint64_t a00 = cr_q(st, 0), a10 = cr_q(st, 1), a20 = cr_q(st, 2), a30 = cr_q(st, 3), a40 = cr_q(st, 4);
    uint64_t a01 = cr_q(st, 5), a11 = cr_q(st, 6), a21 = cr_q(st, 7), a31 = cr_q(st, 8), a41 = cr_q(st, 9);
    uint64_t a02 = cr_q(st, 10), a12 = cr_q(st, 11), a22 = cr_q(st, 12), a32 = cr_q(st, 13), a42 = cr_q(st, 14);
    uint64_t a03 = cr_q(st, 15), a13 = cr_q(st, 16), a23 = cr_q(st, 17), a33 = cr_q(st, 18), a43 = cr_q(st, 19);
    uint64_t a04 = cr_q(st, 20), a14 = cr_q(st, 21), a24 = cr_q(st, 22), a34 = cr_q(st, 23), a44 = cr_q(st, 24);
    uint64_t b00, b10, b20, b30, b40, b01, b11, b21, b31, b41, b02, b12, b22, b32, b42;
    uint64_t b03, b13, b23, b33, b43, b04, b14, b24, b34, b44;
    uint64_t c0, c1, c2, c3, c4, d0, d1, d2, d3, d4;
    unsigned int ir;
    for (ir = 0; ir < 24; ir++) {
        /* theta: each lane xored with the parities of two neighbouring columns */
        c0 = a00 ^ a01 ^ a02 ^ a03 ^ a04;
        c1 = a10 ^ a11 ^ a12 ^ a13 ^ a14;
        c2 = a20 ^ a21 ^ a22 ^ a23 ^ a24;
        c3 = a30 ^ a31 ^ a32 ^ a33 ^ a34;
        c4 = a40 ^ a41 ^ a42 ^ a43 ^ a44;
        d0 = c4 ^ cr_rol64(c1, 1);
        d1 = c0 ^ cr_rol64(c2, 1);
        d2 = c1 ^ cr_rol64(c3, 1);
        d3 = c2 ^ cr_rol64(c4, 1);
        d4 = c3 ^ cr_rol64(c0, 1);
        a00 ^= d0; a10 ^= d1; a20 ^= d2; a30 ^= d3; a40 ^= d4;
        a01 ^= d0; a11 ^= d1; a21 ^= d2; a31 ^= d3; a41 ^= d4;
        a02 ^= d0; a12 ^= d1; a22 ^= d2; a32 ^= d3; a42 ^= d4;
        a03 ^= d0; a13 ^= d1; a23 ^= d2; a33 ^= d3; a43 ^= d4;
        a04 ^= d0; a14 ^= d1; a24 ^= d2; a34 ^= d3; a44 ^= d4;
        /* rho and pi: lane (x, y) rotated by its offset, moved to (y, 2x + 3y) */
        b00 = a00;
        b02 = cr_rol64(a10, 1);
        b04 = cr_rol64(a20, 62);
        b01 = cr_rol64(a30, 28);
        b03 = cr_rol64(a40, 27);
        b13 = cr_rol64(a01, 36);
        b10 = cr_rol64(a11, 44);
        b12 = cr_rol64(a21, 6);
        b14 = cr_rol64(a31, 55);
        b11 = cr_rol64(a41, 20);
        b21 = cr_rol64(a02, 3);
        b23 = cr_rol64(a12, 10);
        b20 = cr_rol64(a22, 43);
        b22 = cr_rol64(a32, 25);
        b24 = cr_rol64(a42, 39);
        b34 = cr_rol64(a03, 41);
        b31 = cr_rol64(a13, 45);
        b33 = cr_rol64(a23, 15);
        b30 = cr_rol64(a33, 21);
        b32 = cr_rol64(a43, 8);
        b42 = cr_rol64(a04, 18);
        b44 = cr_rol64(a14, 2);
        b41 = cr_rol64(a24, 61);
        b43 = cr_rol64(a34, 56);
        b40 = cr_rol64(a44, 14);
        /* chi: each lane xored with the AND of the next one negated and the one after */
        a00 = b00 ^ (~b10 & b20);
        a10 = b10 ^ (~b20 & b30);
        a20 = b20 ^ (~b30 & b40);
        a30 = b30 ^ (~b40 & b00);
        a40 = b40 ^ (~b00 & b10);
        a01 = b01 ^ (~b11 & b21);
        a11 = b11 ^ (~b21 & b31);
        a21 = b21 ^ (~b31 & b41);
        a31 = b31 ^ (~b41 & b01);
        a41 = b41 ^ (~b01 & b11);
        a02 = b02 ^ (~b12 & b22);
        a12 = b12 ^ (~b22 & b32);
        a22 = b22 ^ (~b32 & b42);
        a32 = b32 ^ (~b42 & b02);
        a42 = b42 ^ (~b02 & b12);
        a03 = b03 ^ (~b13 & b23);
        a13 = b13 ^ (~b23 & b33);
        a23 = b23 ^ (~b33 & b43);
        a33 = b33 ^ (~b43 & b03);
        a43 = b43 ^ (~b03 & b13);
        a04 = b04 ^ (~b14 & b24);
        a14 = b14 ^ (~b24 & b34);
        a24 = b24 ^ (~b34 & b44);
        a34 = b34 ^ (~b44 & b04);
        a44 = b44 ^ (~b04 & b14);
        /* iota */
        a00 ^= cr_q(&k_rc_d, ir);
    }
    cr_qs(st, 0, a00); cr_qs(st, 1, a10); cr_qs(st, 2, a20); cr_qs(st, 3, a30); cr_qs(st, 4, a40);
    cr_qs(st, 5, a01); cr_qs(st, 6, a11); cr_qs(st, 7, a21); cr_qs(st, 8, a31); cr_qs(st, 9, a41);
    cr_qs(st, 10, a02); cr_qs(st, 11, a12); cr_qs(st, 12, a22); cr_qs(st, 13, a32); cr_qs(st, 14, a42);
    cr_qs(st, 15, a03); cr_qs(st, 16, a13); cr_qs(st, 17, a23); cr_qs(st, 18, a33); cr_qs(st, 19, a43);
    cr_qs(st, 20, a04); cr_qs(st, 21, a14); cr_qs(st, 22, a24); cr_qs(st, 23, a34); cr_qs(st, 24, a44);
}

/*
* Function: sha3_reset
*
* Description: Starts a new message in the sponge ctx (checked): lanes and
*              position zeroed, squeezing off; the function and its rate stay.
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
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_reset(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_SHA3, SF_VARS);
    cr_wipe(cr_fld(ctx, BLK$K_SHA3, SF_ST));
    cr_qs(v, SV_POS, 0);
    cr_qs(v, SV_SQZ, 0);
}

/*
* Function: sha3_new
*
* Description: A new sponge of alg in the crypto zone, described into ctx
*              (empty before). An unknown alg is a program error, found before
*              memory is taken. SS$_NORMAL, or the zone's failure with ctx
*              still empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       alg        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sha3_new(struct dsc$descriptor_a *ctx, unsigned int alg)
{
    unsigned int rate = fn_info(alg, FI_RATE);
    unsigned int st = cr_ctx_new(ctx, BLK$K_SHA3, &k_sha3_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(ctx, BLK$K_SHA3, SF_VARS), SV_ALG, alg);
        cr_qs(cr_fld(ctx, BLK$K_SHA3, SF_VARS), SV_RATE, rate);
    }
    return st;
}

/*
* Function: sha3_add
*
* Description: Absorbs the bytes of data (FIPS 202, Algorithm 8, step 6, one
*              byte at a time): byte p of the rate block is xored into lane p /
*              8 at bit 8 (p mod 8); a full rate block is followed by the
*              permutation. Adding after squeezing began is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_SHA3, SF_VARS);
    const struct dsc$descriptor_a *st = cr_fld(ctx, BLK$K_SHA3, SF_ST);
    uint64_t len = cr_dspan(data, 0, 0), i;
    size_t rate = (size_t) cr_q(v, SV_RATE), pos = (size_t) cr_q(v, SV_POS);
    PROGRAM_ERROR_IF(cr_q(v, SV_SQZ) != 0, "SHA-3 message added after squeezing began");
    for (i = 0; i < len; i++) {
        cr_qs(st, pos / 8, cr_q(st, pos / 8) ^ ((uint64_t) cr_db(data, i) << (8 * (pos % 8))));
        pos++;
        if (pos == rate) {
            keccak_f(st);
            pos = 0;
        }
    }
    cr_qs(v, SV_POS, pos);
}

/*
* Function: sha3_add_dx
*
* Description: sha3_add for a 32-bit string descriptor.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       s          dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    struct dsc64$descriptor s64;
    dsc64_of(&s64, s);
    sha3_add(ctx, &s64);
}

/*
* Function: pad
*
* Description: Ends the message (FIPS 202, 5.1 and 6): the domain byte xored in
*              at the position, 0x80 into the last byte of the rate (the two
*              coincide when one byte is left: 0x86 or 0x9F), the permutation;
*              then squeezing starts at position 0.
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
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pad(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_SHA3, SF_VARS);
    const struct dsc$descriptor_a *st = cr_fld(ctx, BLK$K_SHA3, SF_ST);
    size_t rate = (size_t) cr_q(v, SV_RATE), pos = (size_t) cr_q(v, SV_POS);
    uint64_t dom = fn_info((unsigned int) cr_q(v, SV_ALG), FI_DOM);
    cr_qs(st, pos / 8, cr_q(st, pos / 8) ^ (dom << (8 * (pos % 8))));
    cr_qs(st, (rate - 1) / 8, cr_q(st, (rate - 1) / 8) ^ ((uint64_t) 0x80 << (8 * ((rate - 1) % 8))));
    keccak_f(st);
    cr_qs(v, SV_POS, 0);
    cr_qs(v, SV_SQZ, 1);
}

/*
* Function: squeeze
*
* Description: The next n bytes of output into out at off (FIPS 202, Algorithm
*              8, steps 7 - 10): byte p of the rate block is byte p mod 8 of
*              lane p / 8; when the rate block is used up the permutation makes
*              the next one. Pads first if squeezing has not begun.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
static void squeeze(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out, uint64_t off, uint64_t n)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_SHA3, SF_VARS);
    const struct dsc$descriptor_a *st = cr_fld(ctx, BLK$K_SHA3, SF_ST);
    size_t rate, pos;
    uint64_t i;
    cr_dspan(out, off, n);
    if (cr_q(v, SV_SQZ) == 0) pad(ctx);
    rate = (size_t) cr_q(v, SV_RATE);
    pos = (size_t) cr_q(v, SV_POS);
    for (i = 0; i < n; i++) {
        if (pos == rate) {
            keccak_f(st);
            pos = 0;
        }
        cr_dbs(out, off + i, (unsigned int) (cr_q(st, pos / 8) >> (8 * (pos % 8))) & 0xffu);
        pos++;
    }
    cr_qs(v, SV_POS, pos);
}

/*
* Function: sha3_end
*
* Description: SHA-3: the digest of the message into digest, which must have
*              the function's length (another is the caller's mistake: a
*              program error), then the sponge starts again. On a SHAKE sponge
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       digest     dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *digest)
{
    DSC_IN(digest);
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_SHA3, SF_VARS), SV_ALG);
    size_t dl = fn_info(alg, FI_DLEN);
    struct dsc64$descriptor d64;
    PROGRAM_ERROR_IF(dl == 0, "sha3_end on SHAKE: SHAKE output is squeezed");
    PROGRAM_ERROR_IF(digest->dsc$w_length != dl, "SHA-3 digest string not of the function's length");
    dsc64_of(&d64, digest);
    squeeze(ctx, &d64, 0, dl);
    sha3_reset(ctx);
}

/*
* Function: sha3_squeeze
*
* Description: SHAKE: the next out-length bytes of output into out; the first
*              call ends the message. On a SHA-3 sponge a program error (its
*              output has one length: sha3_end).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_squeeze(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_SHA3, SF_VARS), SV_ALG);
    PROGRAM_ERROR_IF(fn_info(alg, FI_DLEN) != 0, "sha3_squeeze on SHA-3: its digest has one length");
    squeeze(ctx, out, 0, cr_dspan(out, 0, 0));
}

/*
* Function: sha3_free
*
* Description: Ends the sponge ctx: wiped, given back to the crypto zone, ctx
*              emptied.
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
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
void sha3_free(struct dsc$descriptor_a *ctx)
{
    cr_ctx_free(ctx, BLK$K_SHA3);
}

/*
* Function: sha3_digest
*
* Description: The digest of data under alg into out in one call, in a sponge
*              of its own freed before the call returns: SHA-3 wants out of the
*              function's length, SHAKE fills out whatever its length.
*              SS$_NORMAL, or the zone's failure - out is then untouched.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       alg        unsigned int        -               IN
*       data       dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SHA-3 and SHAKE (FIPS 202)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int sha3_digest(unsigned int alg, const struct dsc64$descriptor *data, const struct dsc64$descriptor *out)
{
    DSC64_IN(data);
    DSC64_IN(out);
    CR$CONTEXT(s);
    size_t dl = sha3_len(alg);
    unsigned int st;
    PROGRAM_ERROR_IF(dl != 0 && cr_dspan(out, 0, 0) != dl, "SHA-3 digest string not of the function's length");
    st = sha3_new(&s, alg);
    if ($VMS_STATUS_SUCCESS(st)) {
        sha3_add(&s, data);
        squeeze(&s, out, 0, cr_dspan(out, 0, 0));
        sha3_free(&s);
    }
    return st;
}
