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
 * hash.c - MD4 (RFC 1320), MD5 (RFC 1321), SHA-1, SHA-224, SHA-256,
 * SHA-384, SHA-512, SHA-512/224 and SHA-512/256 (FIPS 180-4). hash.h says
 * which is for what. (SHA-3 is a different construction: sha3.c.)
 *
 * Written from the standards, not from another library (the mail client's
 * standard S3). Each compression function follows its standard's
 * description, with the standard's section named at the function; where
 * the code folds the standard's written-out steps into a loop (MD4, MD5),
 * the function's header says how the two correspond.
 *
 * All nine share the frame: a block buffer, a message length, a
 * compression function, the padding "one bit, zeros, the length" (they
 * differ only in where the length goes and in which byte order). The frame
 * is written once (hash_add, finish); what differs is in the table
 * k_alg_info, one row of longwords per algorithm.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   HF_VARS  quadwords: the algorithm, the bytes waiting in the buffer, the
 *            message length in bytes (low and high 64 bits)
 *   HF_S32   longwords: the state of MD4, MD5, SHA-1, SHA-224, SHA-256
 *   HF_S64   quadwords: the state of SHA-384, SHA-512 and SHA-512/t
 *   HF_BUF   bytes: the block being filled
 *   HF_W32   longwords: the message schedule (MD4, MD5: the 16 words)
 *   HF_W64   quadwords: the message schedule of the SHA-512 family
 *   HF_OUT   bytes: the digest on its way out
 *
 * Every element is read and written through the access primitives of
 * cr_int.h, checked against its array; the functions here hold only
 * scalars and descriptors. Every block of a message is copied into HF_BUF
 * and compressed from there, so a compression function reads one array of
 * the context and never the caller's string.
 *
 * The schedule (HF_W32, HF_W64) is not wiped after every block: it holds
 * values derived from the message, which the caller has anyway. Where it
 * held values derived from a key - the padded keys of HMAC - hmac.c wipes
 * it (hash_scrub); hash_end and hash_free wipe everything.
 */
#include "hash.h"
#include "cr_int.h"

/* the arrays of a digest context, in the order of the layout */
#define HF_VARS 1
#define HF_S32  2
#define HF_S64  3
#define HF_BUF  4
#define HF_W32  5
#define HF_W64  6
#define HF_OUT  7

/* the elements of HF_VARS */
#define HV_ALG   0
#define HV_N     1
#define HV_LEN   2
#define HV_LENHI 3

static const unsigned int k_hash_layout[] = {
    DSC$K_DTYPE_QU, 4, 0,                     /* HF_VARS */
    DSC$K_DTYPE_LU, 8, 0,                     /* HF_S32  */
    DSC$K_DTYPE_QU, 8, 0,                     /* HF_S64  */
    DSC$K_DTYPE_BU, HASH_BLOCK_MAX, 0,        /* HF_BUF  */
    DSC$K_DTYPE_LU, 80, 0,                    /* HF_W32  */
    DSC$K_DTYPE_QU, 80, 0,                    /* HF_W64  */
    DSC$K_DTYPE_BU, HASH_MAX, 0               /* HF_OUT  */
};
CR$TABLE(k_hash_lay, DSC$K_DTYPE_LU, 4, k_hash_layout);

/* One row per algorithm (index HASH$K_), entry 0 no algorithm:
 *   AI_DLEN    digest bytes
 *   AI_BLEN    block bytes
 *   AI_LFIELD  bytes of the length at the end of the padding: 8, or 16 for
 *              SHA-384 and SHA-512
 *   AI_BIG     1: state words and length big-endian (SHA); 0: little-endian
 *   AI_WRAPS   1: the length is taken modulo 2^64 bits (RFC 1320 3.2, RFC
 *              1321 3.2); 0: the standard limits the message instead
 *   AI_WORDS   state words to set up
 *   AI_WIDE    1: 64-bit state words (HF_S64), 0: 32-bit (HF_S32) */
#define AI_DLEN   0
#define AI_BLEN   1
#define AI_LFIELD 2
#define AI_BIG    3
#define AI_WRAPS  4
#define AI_WORDS  5
#define AI_WIDE   6
#define AI_N      7
static const unsigned int k_alg_info[] = {
    0, 0, 0, 0, 0, 0, 0,
    16, 64, 8, 0, 1, 4, 0,        /* HASH$K_MD4    */
    16, 64, 8, 0, 1, 4, 0,        /* HASH$K_MD5    */
    20, 64, 8, 1, 0, 5, 0,        /* HASH$K_SHA1   */
    28, 64, 8, 1, 0, 8, 0,        /* HASH$K_SHA224 */
    32, 64, 8, 1, 0, 8, 0,        /* HASH$K_SHA256 */
    48, 128, 16, 1, 0, 8, 1,      /* HASH$K_SHA384 */
    64, 128, 16, 1, 0, 8, 1,      /* HASH$K_SHA512 */
    28, 128, 16, 1, 0, 8, 1,      /* HASH$K_SHA512_224 */
    32, 128, 16, 1, 0, 8, 1       /* HASH$K_SHA512_256 */
};
CR$TABLE(k_alg, DSC$K_DTYPE_LU, 4, k_alg_info);

/* ---- MD4 (RFC 1320) ------------------------------------------------------ */

/* the order in which round 2 and round 3 take the words of the block
 * (RFC 1320 3.4: [abcd 0 3] [dabc 4 5] ... and [abcd 0 3] [dabc 8 9] ...);
 * round 1 takes them in order */
static const unsigned char k_md4_x[48] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15,
    0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15
};
CR$TABLE(k_md4_xd, DSC$K_DTYPE_BU, 1, k_md4_x);
/* the rotations, four per round: they repeat for every group of four steps */
static const unsigned char k_md4_s[12] = { 3, 7, 11, 19, 3, 5, 9, 13, 3, 9, 11, 15 };
CR$TABLE(k_md4_sd, DSC$K_DTYPE_BU, 1, k_md4_s);

/*
* Function: md4_block
*
* Description: One compression of MD4 (RFC 1320, 3.4): the block in buf into
*              the state s32, through the schedule array w. The 48 steps are
*              one loop: each computes the new value of the register the RFC
*              names first in its brackets, then the four registers move one
*              place, which is the RFC's rotation of [abcd], [dabc], [cdab],
*              [bcda]. After 48 steps (a multiple of four) every register is
*              back in its place.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s32        dsc$descriptor_a *  const           IN
*       buf        dsc$descriptor_a *  const           IN
*       w          dsc$descriptor_a *  const           IN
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
static void md4_block(const struct dsc$descriptor_a *s32, const struct dsc$descriptor_a *buf,
                      const struct dsc$descriptor_a *w)
{
    uint32_t a, b, c, d, f, k, t;
    unsigned int i;
    for (i = 0; i < 16; i++) cr_ls(w, i, cr_le32(buf, 4 * i));
    a = cr_l(s32, 0);
    b = cr_l(s32, 1);
    c = cr_l(s32, 2);
    d = cr_l(s32, 3);
    for (i = 0; i < 48; i++) {
        if (i < 16) {
            f = (b & c) | (~b & d);                 /* F: if b then c else d */
            k = 0;
        } else if (i < 32) {
            f = (b & c) | (b & d) | (c & d);        /* G: majority           */
            k = 0x5a827999u;                        /* square root of 2      */
        } else {
            f = b ^ c ^ d;                          /* H: parity             */
            k = 0x6ed9eba1u;                        /* square root of 3      */
        }
        t = cr_rol32(a + f + cr_l(w, cr_b(&k_md4_xd, i)) + k, cr_b(&k_md4_sd, (i / 16) * 4 + i % 4));
        a = d;
        d = c;
        c = b;
        b = t;
    }
    cr_ls(s32, 0, cr_l(s32, 0) + a);
    cr_ls(s32, 1, cr_l(s32, 1) + b);
    cr_ls(s32, 2, cr_l(s32, 2) + c);
    cr_ls(s32, 3, cr_l(s32, 3) + d);
}

/* ---- MD5 (RFC 1321) ------------------------------------------------------ */

/* T[i] = the integer part of 2^32 * abs(sin(i + 1)), RFC 1321 3.4 */
static const uint32_t k_md5_t[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};
CR$TABLE(k_md5_td, DSC$K_DTYPE_LU, 4, k_md5_t);
/* the rotations, four per round (RFC 1321 3.4) */
static const unsigned char k_md5_s[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
CR$TABLE(k_md5_sd, DSC$K_DTYPE_BU, 1, k_md5_s);

/*
* Function: md5_block
*
* Description: One compression of MD5 (RFC 1321, 3.4): the block in buf into
*              the state s32, through the schedule array w. As in md4_block the
*              64 steps are one loop with the registers moving one place per
*              step; the word of the block a step takes is the RFC's: i, 5i+1,
*              3i+5 and 7i modulo 16 in the four rounds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s32        dsc$descriptor_a *  const           IN
*       buf        dsc$descriptor_a *  const           IN
*       w          dsc$descriptor_a *  const           IN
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
static void md5_block(const struct dsc$descriptor_a *s32, const struct dsc$descriptor_a *buf,
                      const struct dsc$descriptor_a *w)
{
    uint32_t a, b, c, d, f, t;
    unsigned int i, g;
    for (i = 0; i < 16; i++) cr_ls(w, i, cr_le32(buf, 4 * i));
    a = cr_l(s32, 0);
    b = cr_l(s32, 1);
    c = cr_l(s32, 2);
    d = cr_l(s32, 3);
    for (i = 0; i < 64; i++) {
        if (i < 16) {
            f = (b & c) | (~b & d);                 /* F */
            g = i;
        } else if (i < 32) {
            f = (b & d) | (c & ~d);                 /* G */
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;                          /* H */
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | ~d);                       /* I */
            g = (7 * i) % 16;
        }
        t = d;
        d = c;
        c = b;
        b = b + cr_rol32(a + f + cr_l(&k_md5_td, i) + cr_l(w, g), cr_b(&k_md5_sd, (i / 16) * 4 + i % 4));
        a = t;
    }
    cr_ls(s32, 0, cr_l(s32, 0) + a);
    cr_ls(s32, 1, cr_l(s32, 1) + b);
    cr_ls(s32, 2, cr_l(s32, 2) + c);
    cr_ls(s32, 3, cr_l(s32, 3) + d);
}

/* ---- SHA-1 (FIPS 180-4, 6.1.2) ------------------------------------------- */

/*
* Function: sha1_block
*
* Description: One compression of SHA-1 (FIPS 180-4, 6.1.2): the block in buf
*              into the state s32. The message schedule W (in w) is the
*              standard's; the function and the constant of a step change every
*              20 steps (4.1.1, 4.2.1).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s32        dsc$descriptor_a *  const           IN
*       buf        dsc$descriptor_a *  const           IN
*       w          dsc$descriptor_a *  const           IN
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
static void sha1_block(const struct dsc$descriptor_a *s32, const struct dsc$descriptor_a *buf,
                       const struct dsc$descriptor_a *w)
{
    uint32_t a, b, c, d, e, f, k, t;
    unsigned int i;
    for (i = 0; i < 16; i++) cr_ls(w, i, cr_be32(buf, 4 * i));
    for (i = 16; i < 80; i++) cr_ls(w, i, cr_rol32(cr_l(w, i - 3) ^ cr_l(w, i - 8) ^ cr_l(w, i - 14) ^ cr_l(w, i - 16), 1));
    a = cr_l(s32, 0);
    b = cr_l(s32, 1);
    c = cr_l(s32, 2);
    d = cr_l(s32, 3);
    e = cr_l(s32, 4);
    for (i = 0; i < 80; i++) {
        if (i < 20) {
            f = (b & c) ^ (~b & d);                 /* Ch     */
            k = 0x5a827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;                          /* Parity */
            k = 0x6ed9eba1u;
        } else if (i < 60) {
            f = (b & c) ^ (b & d) ^ (c & d);        /* Maj    */
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;                          /* Parity */
            k = 0xca62c1d6u;
        }
        t = cr_rol32(a, 5) + f + e + k + cr_l(w, i);
        e = d;
        d = c;
        c = cr_rol32(b, 30);
        b = a;
        a = t;
    }
    cr_ls(s32, 0, cr_l(s32, 0) + a);
    cr_ls(s32, 1, cr_l(s32, 1) + b);
    cr_ls(s32, 2, cr_l(s32, 2) + c);
    cr_ls(s32, 3, cr_l(s32, 3) + d);
    cr_ls(s32, 4, cr_l(s32, 4) + e);
}

/* ---- SHA-224 and SHA-256 (FIPS 180-4, 6.2.2 and 6.3) ---------------------- */

/* the first 32 bits of the fractional parts of the cube roots of the first
 * 64 primes (4.2.2) */
static const uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};
CR$TABLE(k_sha256_kd, DSC$K_DTYPE_LU, 4, k_sha256_k);

/*
* Function: sha256_block
*
* Description: One compression of SHA-256 (FIPS 180-4, 6.2.2), which SHA-224
*              shares (6.3: only the initial state and the length of the digest
*              differ): the block in buf into the state s32, through the first
*              64 words of w.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s32        dsc$descriptor_a *  const           IN
*       buf        dsc$descriptor_a *  const           IN
*       w          dsc$descriptor_a *  const           IN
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
static void sha256_block(const struct dsc$descriptor_a *s32, const struct dsc$descriptor_a *buf,
                         const struct dsc$descriptor_a *w)
{
    uint32_t a, b, c, d, e, f, g, hh, t1, t2, s0, s1, x;
    unsigned int i;
    for (i = 0; i < 16; i++) cr_ls(w, i, cr_be32(buf, 4 * i));
    for (i = 16; i < 64; i++) {
        x = cr_l(w, i - 15);
        s0 = cr_ror32(x, 7) ^ cr_ror32(x, 18) ^ (x >> 3);              /* sigma0 */
        x = cr_l(w, i - 2);
        s1 = cr_ror32(x, 17) ^ cr_ror32(x, 19) ^ (x >> 10);            /* sigma1 */
        cr_ls(w, i, cr_l(w, i - 16) + s0 + cr_l(w, i - 7) + s1);
    }
    a = cr_l(s32, 0);
    b = cr_l(s32, 1);
    c = cr_l(s32, 2);
    d = cr_l(s32, 3);
    e = cr_l(s32, 4);
    f = cr_l(s32, 5);
    g = cr_l(s32, 6);
    hh = cr_l(s32, 7);
    for (i = 0; i < 64; i++) {
        t1 = hh + (cr_ror32(e, 6) ^ cr_ror32(e, 11) ^ cr_ror32(e, 25)) + ((e & f) ^ (~e & g)) + cr_l(&k_sha256_kd, i) +
             cr_l(w, i);
        t2 = (cr_ror32(a, 2) ^ cr_ror32(a, 13) ^ cr_ror32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    cr_ls(s32, 0, cr_l(s32, 0) + a);
    cr_ls(s32, 1, cr_l(s32, 1) + b);
    cr_ls(s32, 2, cr_l(s32, 2) + c);
    cr_ls(s32, 3, cr_l(s32, 3) + d);
    cr_ls(s32, 4, cr_l(s32, 4) + e);
    cr_ls(s32, 5, cr_l(s32, 5) + f);
    cr_ls(s32, 6, cr_l(s32, 6) + g);
    cr_ls(s32, 7, cr_l(s32, 7) + hh);
}

/* ---- SHA-384 and SHA-512 (FIPS 180-4, 6.4.2 and 6.5) ---------------------- */

/* the first 64 bits of the fractional parts of the cube roots of the first
 * 80 primes (4.2.3) */
static const uint64_t k_sha512_k[80] = {
    0x428a2f98d728ae22u, 0x7137449123ef65cdu, 0xb5c0fbcfec4d3b2fu, 0xe9b5dba58189dbbcu,
    0x3956c25bf348b538u, 0x59f111f1b605d019u, 0x923f82a4af194f9bu, 0xab1c5ed5da6d8118u,
    0xd807aa98a3030242u, 0x12835b0145706fbeu, 0x243185be4ee4b28cu, 0x550c7dc3d5ffb4e2u,
    0x72be5d74f27b896fu, 0x80deb1fe3b1696b1u, 0x9bdc06a725c71235u, 0xc19bf174cf692694u,
    0xe49b69c19ef14ad2u, 0xefbe4786384f25e3u, 0x0fc19dc68b8cd5b5u, 0x240ca1cc77ac9c65u,
    0x2de92c6f592b0275u, 0x4a7484aa6ea6e483u, 0x5cb0a9dcbd41fbd4u, 0x76f988da831153b5u,
    0x983e5152ee66dfabu, 0xa831c66d2db43210u, 0xb00327c898fb213fu, 0xbf597fc7beef0ee4u,
    0xc6e00bf33da88fc2u, 0xd5a79147930aa725u, 0x06ca6351e003826fu, 0x142929670a0e6e70u,
    0x27b70a8546d22ffcu, 0x2e1b21385c26c926u, 0x4d2c6dfc5ac42aedu, 0x53380d139d95b3dfu,
    0x650a73548baf63deu, 0x766a0abb3c77b2a8u, 0x81c2c92e47edaee6u, 0x92722c851482353bu,
    0xa2bfe8a14cf10364u, 0xa81a664bbc423001u, 0xc24b8b70d0f89791u, 0xc76c51a30654be30u,
    0xd192e819d6ef5218u, 0xd69906245565a910u, 0xf40e35855771202au, 0x106aa07032bbd1b8u,
    0x19a4c116b8d2d0c8u, 0x1e376c085141ab53u, 0x2748774cdf8eeb99u, 0x34b0bcb5e19b48a8u,
    0x391c0cb3c5c95a63u, 0x4ed8aa4ae3418acbu, 0x5b9cca4f7763e373u, 0x682e6ff3d6b2b8a3u,
    0x748f82ee5defb2fcu, 0x78a5636f43172f60u, 0x84c87814a1f0ab72u, 0x8cc702081a6439ecu,
    0x90befffa23631e28u, 0xa4506cebde82bde9u, 0xbef9a3f7b2c67915u, 0xc67178f2e372532bu,
    0xca273eceea26619cu, 0xd186b8c721c0c207u, 0xeada7dd6cde0eb1eu, 0xf57d4f7fee6ed178u,
    0x06f067aa72176fbau, 0x0a637dc5a2c898a6u, 0x113f9804bef90daeu, 0x1b710b35131c471bu,
    0x28db77f523047d84u, 0x32caab7b40c72493u, 0x3c9ebe0a15c9bebcu, 0x431d67c49c100d4cu,
    0x4cc5d4becb3e42b6u, 0x597f299cfc657e2au, 0x5fcb6fab3ad6faecu, 0x6c44198c4a475817u
};
CR$TABLE(k_sha512_kd, DSC$K_DTYPE_QU, 8, k_sha512_k);

/*
* Function: sha512_block
*
* Description: One compression of SHA-512 (FIPS 180-4, 6.4.2), which SHA-384
*              shares (6.5): the block in buf into the state s64, through w.
*              The structure is SHA-256's on 64-bit words, with 80 steps and
*              the rotations of 4.1.3.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s64        dsc$descriptor_a *  const           IN
*       buf        dsc$descriptor_a *  const           IN
*       w          dsc$descriptor_a *  const           IN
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
static void sha512_block(const struct dsc$descriptor_a *s64, const struct dsc$descriptor_a *buf,
                         const struct dsc$descriptor_a *w)
{
    uint64_t a, b, c, d, e, f, g, hh, t1, t2, s0, s1, x;
    unsigned int i;
    for (i = 0; i < 16; i++) cr_qs(w, i, cr_be64(buf, 8 * i));
    for (i = 16; i < 80; i++) {
        x = cr_q(w, i - 15);
        s0 = cr_ror64(x, 1) ^ cr_ror64(x, 8) ^ (x >> 7);               /* sigma0 */
        x = cr_q(w, i - 2);
        s1 = cr_ror64(x, 19) ^ cr_ror64(x, 61) ^ (x >> 6);             /* sigma1 */
        cr_qs(w, i, cr_q(w, i - 16) + s0 + cr_q(w, i - 7) + s1);
    }
    a = cr_q(s64, 0);
    b = cr_q(s64, 1);
    c = cr_q(s64, 2);
    d = cr_q(s64, 3);
    e = cr_q(s64, 4);
    f = cr_q(s64, 5);
    g = cr_q(s64, 6);
    hh = cr_q(s64, 7);
    for (i = 0; i < 80; i++) {
        t1 = hh + (cr_ror64(e, 14) ^ cr_ror64(e, 18) ^ cr_ror64(e, 41)) + ((e & f) ^ (~e & g)) + cr_q(&k_sha512_kd, i) +
             cr_q(w, i);
        t2 = (cr_ror64(a, 28) ^ cr_ror64(a, 34) ^ cr_ror64(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    cr_qs(s64, 0, cr_q(s64, 0) + a);
    cr_qs(s64, 1, cr_q(s64, 1) + b);
    cr_qs(s64, 2, cr_q(s64, 2) + c);
    cr_qs(s64, 3, cr_q(s64, 3) + d);
    cr_qs(s64, 4, cr_q(s64, 4) + e);
    cr_qs(s64, 5, cr_q(s64, 5) + f);
    cr_qs(s64, 6, cr_q(s64, 6) + g);
    cr_qs(s64, 7, cr_q(s64, 7) + hh);
}

/* ---- initial states --------------------------------------------------------- */

/* MD4, MD5 and SHA-1 start from the same four words (SHA-1 adds a fifth):
 * RFC 1320 3.3, RFC 1321 3.3, FIPS 180-4 5.3.1 */
/* MD4, MD5 and SHA-1 start from the same four words (SHA-1 adds a fifth):
 * RFC 1320 3.3, RFC 1321 3.3, FIPS 180-4 5.3.1 */
static const uint32_t k_iv_md[5] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u };
static const uint32_t k_iv_sha224[8] = { 0xc1059ed8u, 0x367cd507u, 0x3070dd17u, 0xf70e5939u,
                                         0xffc00b31u, 0x68581511u, 0x64f98fa7u, 0xbefa4fa4u };
/* 5.3.2 */
static const uint32_t k_iv_sha256[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
/* 5.3.3 */
static const uint64_t k_iv_sha384[8] = { 0xcbbb9d5dc1059ed8u, 0x629a292a367cd507u, 0x9159015a3070dd17u,
                                         0x152fecd8f70e5939u, 0x67332667ffc00b31u, 0x8eb44a8768581511u,
                                         0xdb0c2e0d64f98fa7u, 0x47b5481dbefa4fa4u };
/* 5.3.4 */
static const uint64_t k_iv_sha512[8] = { 0x6a09e667f3bcc908u, 0xbb67ae8584caa73bu, 0x3c6ef372fe94f82bu,
                                         0xa54ff53a5f1d36f1u, 0x510e527fade682d1u, 0x9b05688c2b3e6c1fu,
                                         0x1f83d9abfb41bd6bu, 0x5be0cd19137e2179u };
/* FIPS 180-4, 5.3.6.1 and 5.3.6.2: SHA-512/224 and SHA-512/256 are SHA-512
 * from initial values of their own (made by the SHA-512/t IV generation
 * function of 5.3.6), cut to 224 and 256 bits */
static const uint64_t k_iv_sha512_224[8] = { 0x8c3d37c819544da2u, 0x73e1996689dcd4d6u, 0x1dfab7ae32ff9c82u,
                                             0x679dd514582f9fcfu, 0x0f6d2b697bd44da8u, 0x77e36f7304c48942u,
                                             0x3f9d85a86a1d36c8u, 0x1112e6ad91d692a1u };
static const uint64_t k_iv_sha512_256[8] = { 0x22312194fc2bf72cu, 0x9f555fa3c84c64c2u, 0x2393b86b6f53b151u,
                                             0x963877195940eabdu, 0x96283ee2a88effe3u, 0xbe5e1e2553863992u,
                                             0x2b0199fc2c85b8aau, 0x0eb72ddc81c52ca2u };
CR$TABLE(k_iv_mdd, DSC$K_DTYPE_LU, 4, k_iv_md);
CR$TABLE(k_iv_224d, DSC$K_DTYPE_LU, 4, k_iv_sha224);
CR$TABLE(k_iv_256d, DSC$K_DTYPE_LU, 4, k_iv_sha256);
CR$TABLE(k_iv_384d, DSC$K_DTYPE_QU, 8, k_iv_sha384);
CR$TABLE(k_iv_512d, DSC$K_DTYPE_QU, 8, k_iv_sha512);
CR$TABLE(k_iv_512_224d, DSC$K_DTYPE_QU, 8, k_iv_sha512_224);
CR$TABLE(k_iv_512_256d, DSC$K_DTYPE_QU, 8, k_iv_sha512_256);

/*
* Function: info
*
* Description: Entry what (AI_...) of the algorithm alg's row of k_alg_info. An
*              id that is not one of HASH$K_MD4 .. HASH$K_SHA512_256 is a
*              program error (hash.h: mapping an identifier from outside onto
*              an id is the parser's job, which refuses an unknown one before
*              it calls here).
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int info(unsigned int alg, unsigned int what)
{
    PROGRAM_ERROR_IF(alg < HASH$K_MD4 || alg > HASH$K_SHA512_256, "no such hash algorithm");
    return cr_l(&k_alg, (size_t) alg * AI_N + what);
}

/*
* Function: hash_len
*
* Description: The length of alg's digest in bytes.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
size_t hash_len(unsigned int alg)
{
    return info(alg, AI_DLEN);
}

/*
* Function: hash_block_len
*
* Description: The length of alg's block in bytes (HMAC pads its key to it).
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
size_t hash_block_len(unsigned int alg)
{
    return info(alg, AI_BLEN);
}

/*
* Function: restart
*
* Description: Makes the digest context ctx (checked) one of alg that has
*              absorbed nothing: every array wiped - no leftover of an earlier
*              message stays in its buffer, its schedule or its output - the
*              algorithm noted, its initial state set.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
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
static void restart(const struct dsc$descriptor_a *ctx, unsigned int alg)
{
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_HASH, HF_VARS);
    const struct dsc$descriptor_a *s32 = cr_fld(ctx, BLK$K_HASH, HF_S32);
    const struct dsc$descriptor_a *s64 = cr_fld(ctx, BLK$K_HASH, HF_S64);
    unsigned int i, f;
    for (f = HF_VARS; f <= HF_OUT; f++) cr_wipe(cr_fld(ctx, BLK$K_HASH, f));
    cr_qs(v, HV_ALG, alg);
    for (i = 0; i < info(alg, AI_WORDS); i++) {
        if (alg == HASH$K_SHA384) {
            cr_qs(s64, i, cr_q(&k_iv_384d, i));
        } else if (alg == HASH$K_SHA512) {
            cr_qs(s64, i, cr_q(&k_iv_512d, i));
        } else if (alg == HASH$K_SHA512_224) {
            cr_qs(s64, i, cr_q(&k_iv_512_224d, i));
        } else if (alg == HASH$K_SHA512_256) {
            cr_qs(s64, i, cr_q(&k_iv_512_256d, i));
        } else if (alg == HASH$K_SHA224) {
            cr_ls(s32, i, cr_l(&k_iv_224d, i));
        } else if (alg == HASH$K_SHA256) {
            cr_ls(s32, i, cr_l(&k_iv_256d, i));
        } else {
            cr_ls(s32, i, cr_l(&k_iv_mdd, i));        /* MD4, MD5, SHA-1 */
        }
    }
}

/*
* Function: hash_new
*
* Description: A new digest of alg in the crypto zone, described into ctx,
*              which must be empty. SS$_NORMAL, or the zone's failure
*              (LIB$_INSVIRMEM), with ctx still empty. An unknown alg is a
*              program error, found before any memory is taken.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int hash_new(struct dsc$descriptor_a *ctx, unsigned int alg)
{
    unsigned int st;
    (void) info(alg, AI_DLEN);
    st = cr_ctx_new(ctx, BLK$K_HASH, &k_hash_lay);
    if ($VMS_STATUS_SUCCESS(st)) restart(ctx, alg);
    return st;
}

/*
* Function: hash_free
*
* Description: Ends the digest ctx: wiped, given back to the crypto zone, ctx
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
void hash_free(struct dsc$descriptor_a *ctx)
{
    cr_ctx_free(ctx, BLK$K_HASH);
}

/*
* Function: hash_copy
*
* Description: Copies the state of the digest src into the digest dst - what
*              has been absorbed: the variables, the state words, the waiting
*              part of a block. Both must be digests of the same algorithm
*              (hmac.c keeps the keyed state of its digests this way).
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void hash_copy(const struct dsc$descriptor_a *dst, const struct dsc$descriptor_a *src)
{
    unsigned int f;
    PROGRAM_ERROR_IF(cr_q(cr_fld(dst, BLK$K_HASH, HF_VARS), HV_ALG) != cr_q(cr_fld(src, BLK$K_HASH, HF_VARS), HV_ALG),
                     "hash_copy between digests of different algorithms");
    for (f = HF_VARS; f <= HF_BUF; f++) cr_assign(cr_fld(dst, BLK$K_HASH, f), cr_fld(src, BLK$K_HASH, f));
}

/*
* Function: hash_scrub
*
* Description: Wipes the working arrays of the digest ctx - the schedules and
*              the output - which may hold values derived from a key (hmac.c,
*              after the padded keys).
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
void hash_scrub(const struct dsc$descriptor_a *ctx)
{
    cr_wipe(cr_fld(ctx, BLK$K_HASH, HF_W32));
    cr_wipe(cr_fld(ctx, BLK$K_HASH, HF_W64));
    cr_wipe(cr_fld(ctx, BLK$K_HASH, HF_OUT));
}

/*
* Function: compress
*
* Description: One compression of the full block in the digest's buffer, by the
*              algorithm the context holds.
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
static void compress(const struct dsc$descriptor_a *ctx)
{
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_HASH, HF_VARS), HV_ALG);
    const struct dsc$descriptor_a *buf = cr_fld(ctx, BLK$K_HASH, HF_BUF);
    if (alg == HASH$K_MD4) {
        md4_block(cr_fld(ctx, BLK$K_HASH, HF_S32), buf, cr_fld(ctx, BLK$K_HASH, HF_W32));
    } else if (alg == HASH$K_MD5) {
        md5_block(cr_fld(ctx, BLK$K_HASH, HF_S32), buf, cr_fld(ctx, BLK$K_HASH, HF_W32));
    } else if (alg == HASH$K_SHA1) {
        sha1_block(cr_fld(ctx, BLK$K_HASH, HF_S32), buf, cr_fld(ctx, BLK$K_HASH, HF_W32));
    } else if (alg == HASH$K_SHA224 || alg == HASH$K_SHA256) {
        sha256_block(cr_fld(ctx, BLK$K_HASH, HF_S32), buf, cr_fld(ctx, BLK$K_HASH, HF_W32));
    } else {
        PROGRAM_ERROR_IF(alg != HASH$K_SHA384 && alg != HASH$K_SHA512 && alg != HASH$K_SHA512_224 &&
                             alg != HASH$K_SHA512_256, "digest context with no algorithm");
        sha512_block(cr_fld(ctx, BLK$K_HASH, HF_S64), buf, cr_fld(ctx, BLK$K_HASH, HF_W64));
    }
}

/*
* Function: count
*
* Description: Adds n bytes to the message length in v (HV_LEN, HV_LENHI), as a
*              128-bit number. SHA-1, SHA-224 and SHA-256 define messages of
*              fewer than 2^64 bits, SHA-384 and SHA-512 of fewer than 2^128
*              bits (FIPS 180-4, 1); a longer one has no digest, and asking for
*              one is a program error. It cannot be reached by data: 2^61 bytes
*              take centuries to hash, and every input the client hashes is
*              bounded far below that (threat model, T02). MD4 and MD5 take the
*              length modulo 2^64 bits and have no limit.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       n          uint64_t            -               IN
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
static void count(const struct dsc$descriptor_a *v, unsigned int alg, uint64_t n)
{
    uint64_t lo = cr_q(v, HV_LEN) + n;
    uint64_t hi = cr_q(v, HV_LENHI) + (lo < n ? 1u : 0u);       /* the carry of the low half */
    /* the length in bits must fit the padding's field: with 8 bytes the
     * message has fewer than 2^64 bits, so at most 2^61 - 1 bytes; with 16
     * fewer than 2^128 bits, so the high half of the byte count stays at
     * most 2^61 - 1 (UINT64_MAX >> 3 is 2^61 - 1) */
    PROGRAM_ERROR_IF(!info(alg, AI_WRAPS) && info(alg, AI_LFIELD) == 8 && (hi != 0 || lo > (UINT64_MAX >> 3)),
                     "message longer than the hash algorithm defines");
    PROGRAM_ERROR_IF(!info(alg, AI_WRAPS) && info(alg, AI_LFIELD) == 16 && hi > (UINT64_MAX >> 3),
                     "message longer than the hash algorithm defines");
    cr_qs(v, HV_LEN, lo);
    cr_qs(v, HV_LENHI, hi);
}

/*
* Function: hash_add
*
* Description: Adds the bytes of data to the digest ctx: copied into the buffer
*              array as far as the block allows, the block compressed when it
*              is full; a partial block waits for the next call. data may have
*              any length, 0 included.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void hash_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_HASH, HF_VARS);
    const struct dsc$descriptor_a *buf = cr_fld(ctx, BLK$K_HASH, HF_BUF);
    unsigned int alg = (unsigned int) cr_q(v, HV_ALG);
    size_t bl = info(alg, AI_BLEN), n, k;
    uint64_t len = cr_dspan(data, 0, 0), off = 0;
    count(v, alg, len);
    while (off < len) {
        n = (size_t) cr_q(v, HV_N);
        k = bl - n;
        if ((uint64_t) k > len - off) k = (size_t) (len - off);
        cr_in(buf, n, data, off, k);
        n += k;
        off += k;
        if (n == bl) {
            compress(ctx);
            n = 0;
        }
        cr_qs(v, HV_N, n);
    }
}

/*
* Function: hash_add_dx
*
* Description: Adds the bytes of the string s to the digest ctx - hash_add for
*              a 32-bit string, through a 64-bit view of it.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void hash_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    struct dsc64$descriptor v;
    dsc64_of(&v, s);
    hash_add(ctx, &v);
}

/*
* Function: finish
*
* Description: The padding (one 1 bit, zeros, the length in bits; RFC 1320
*              3.1-3.2, RFC 1321 3.1-3.2, FIPS 180-4 5.1) and the last block or
*              two, then the state into the output array as the digest:
*              little-endian words for MD4 and MD5, big-endian for SHA, as many
*              words as the digest has (SHA-224 leaves out the last of its
*              eight words, SHA-384 the last two).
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
static void finish(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *v = cr_fld(ctx, BLK$K_HASH, HF_VARS);
    const struct dsc$descriptor_a *buf = cr_fld(ctx, BLK$K_HASH, HF_BUF);
    const struct dsc$descriptor_a *out = cr_fld(ctx, BLK$K_HASH, HF_OUT);
    const struct dsc$descriptor_a *s32 = cr_fld(ctx, BLK$K_HASH, HF_S32);
    const struct dsc$descriptor_a *s64 = cr_fld(ctx, BLK$K_HASH, HF_S64);
    unsigned int alg = (unsigned int) cr_q(v, HV_ALG);
    size_t bl = info(alg, AI_BLEN), lf = info(alg, AI_LFIELD);
    size_t room = bl - lf;                          /* where the length starts */
    size_t n = (size_t) cr_q(v, HV_N), i;
    /* the length in bits: the byte count times 8, carried into the high half */
    uint64_t bits_lo = cr_q(v, HV_LEN) << 3;
    uint64_t bits_hi = (cr_q(v, HV_LENHI) << 3) | (cr_q(v, HV_LEN) >> 61);
    cr_bs(buf, n, 0x80);                            /* the 1 bit, then zeros  */
    n++;
    if (n > room) {
        /* no room left for the length in this block: it goes into one more */
        for (i = n; i < bl; i++) cr_bs(buf, i, 0);
        compress(ctx);
        n = 0;
    }
    for (i = n; i < room; i++) cr_bs(buf, i, 0);
    if (lf == 16) {
        cr_sbe64(buf, room, bits_hi);
        cr_sbe64(buf, room + 8, bits_lo);
    } else if (info(alg, AI_BIG)) {
        cr_sbe64(buf, room, bits_lo);
    } else {
        cr_sle64(buf, room, bits_lo);
    }
    compress(ctx);
    /* whole state words out, as many as cover the digest: SHA-512/224 needs
     * four quadwords for its 28 bytes, of which hash_end copies the first 28 */
    for (i = 0; i < (info(alg, AI_DLEN) + (info(alg, AI_WIDE) ? 7u : 3u)) / (info(alg, AI_WIDE) ? 8u : 4u); i++) {
        if (info(alg, AI_WIDE)) {
            cr_sbe64(out, 8 * i, cr_q(s64, i));
        } else if (info(alg, AI_BIG)) {
            cr_sbe32(out, 4 * i, cr_l(s32, i));
        } else {
            cr_sle32(out, 4 * i, cr_l(s32, i));
        }
    }
}

/*
* Function: hash_end
*
* Description: Finishes the digest ctx and stores it into digest, which must
*              have exactly the algorithm's digest length: a string of another
*              length is the caller's mistake (it sized it for another
*              algorithm), a program error, not something to cut or pad. Then
*              the context starts again (restart), which wipes what it absorbed
*              and the digest it held.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
void hash_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *digest)
{
    DSC_IN(digest);
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_HASH, HF_VARS), HV_ALG);
    size_t dl = info(alg, AI_DLEN);
    struct dsc64$descriptor d64;
    PROGRAM_ERROR_IF(digest->dsc$w_length != dl, "digest string not of the algorithm's digest length");
    finish(ctx);
    dsc64_of(&d64, digest);
    cr_out(&d64, 0, cr_fld(ctx, BLK$K_HASH, HF_OUT), 0, dl);
    restart(ctx, alg);
}

/*
* Function: hash_digest
*
* Description: The digest of data under alg, into digest (hash_end says what
*              length it must have), in one call, with a context of its own
*              that is freed before it returns. SS$_NORMAL, or the zone's
*              failure - digest is then untouched.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       alg        unsigned int        -               IN
*       data       dsc64$descriptor *  const           IN
*       digest     dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or
*               digest are not a valid descriptor.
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
unsigned int hash_digest(unsigned int alg, const struct dsc64$descriptor *data, struct dsc$descriptor *digest)
{
    DSC64_IN(data);
    DSC_IN(digest);
    CR$CONTEXT(h);
    unsigned int st = hash_new(&h, alg);
    if ($VMS_STATUS_SUCCESS(st)) {
        hash_add(&h, data);
        hash_end(&h, digest);
        hash_free(&h);
    }
    return st;
}
