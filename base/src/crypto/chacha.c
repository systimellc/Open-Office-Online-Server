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
 * chacha.c - ChaCha20 and Poly1305, and the AEAD of the two (RFC 8439).
 * chacha.h says why there is one call per message.
 *
 * ChaCha20 (2.1 - 2.4). The state is 16 words: the constants
 * "expand 32-byte k", the key (8 words), the block counter, the nonce (3
 * words), each word little-endian. A block is 20 rounds - 10 times a
 * column round and a diagonal round of four quarter rounds each - and the
 * state of before the rounds added word by word; its 64 bytes,
 * little-endian, are the key stream, xored into the message. The rounds
 * work on 16 local words, the compiler's registers: an array on the stack
 * is what the coding standards keep out, not scalars (gcm.c's GHASH
 * multiplies in locals the same way).
 *
 * Poly1305 (2.5). The one-time key is r (clamped: some bits cleared, 2.5)
 * and s. Each 16-byte block of the message, with a 1 bit above its last
 * byte, is added to the accumulator h, and h is multiplied by r modulo
 * p = 2^130 - 5; at the end h is reduced completely, and s added modulo
 * 2^128 is the tag. h and r are held as five limbs of 26 bits, so that the
 * 25 products of a multiplication fit 64 bits; 2^130 = 5 (mod p) folds the
 * high limbs back with a factor 5 (the s1 .. s4 of the multiplication).
 * The final step chooses between h and h - p with a mask, not a branch
 * (the mask behind cr_barrier, so that the optimiser cannot make one).
 * A block shorter than 16 bytes - the last of the message - gets the 1
 * bit right after its last byte (2.5.1). In the AEAD each part is padded
 * with zeros to whole blocks first (2.8), so every block there is full.
 *
 * The AEAD (2.8): the Poly1305 key is the first 32 bytes of block 0 of the
 * nonce (2.6); the message is encrypted from block 1; the tag is over
 *   aad || pad16(aad) || ct || pad16(ct) || len(aad) || len(ct)
 * with the two lengths as 64-bit little-endian numbers.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   CF_KEY   longwords: the key
 *   CF_IN    longwords: the state of the next block, before its rounds
 *   CF_KS    bytes: the key stream of one block (and the Poly1305 key)
 *   CF_POLY  longwords: r (5 limbs), h (5 limbs), s (4 words)
 *   CF_BLK   bytes: one Poly1305 block - a padded last block, the lengths
 *   CF_TAG   bytes: the tag computed for the message
 */
#include "chacha.h"
#include "cr_int.h"

#define CF_KEY  1
#define CF_IN   2
#define CF_KS   3
#define CF_POLY 4
#define CF_BLK  5
#define CF_TAG  6

/* the elements of CF_POLY */
#define PY_R 0
#define PY_H 5
#define PY_S 10

#define CHACHA_BLOCK 64
#define POLY_BLOCK   16
#define LIMB         0x3ffffffu      /* 26 bits */

static const unsigned int k_chacha_layout[] = {
    DSC$K_DTYPE_LU, 8, 0,                     /* CF_KEY  */
    DSC$K_DTYPE_LU, 16, 0,                    /* CF_IN   */
    DSC$K_DTYPE_BU, CHACHA_BLOCK, 0,          /* CF_KS   */
    DSC$K_DTYPE_LU, 14, 0,                    /* CF_POLY */
    DSC$K_DTYPE_BU, POLY_BLOCK, 0,            /* CF_BLK  */
    DSC$K_DTYPE_BU, CHACHA_TAG, 0             /* CF_TAG  */
};
CR$TABLE(k_chacha_lay, DSC$K_DTYPE_LU, 4, k_chacha_layout);

/* "expand 32-byte k" as four little-endian words (2.3) */
#define SIGMA0 0x61707865u
#define SIGMA1 0x3320646eu
#define SIGMA2 0x79622d32u
#define SIGMA3 0x6b206574u

/* one quarter round (2.1) on four local words */
#define QR(a, b, c, d)            \
    do {                          \
        a += b;                   \
        d = cr_rol32(d ^ a, 16);  \
        c += d;                   \
        b = cr_rol32(b ^ c, 12);  \
        a += b;                   \
        d = cr_rol32(d ^ a, 8);   \
        c += d;                   \
        b = cr_rol32(b ^ c, 7);   \
    } while (0)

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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_CHACHA, f);
}

/*
* Function: dle32
*
* Description: The little-endian word at off of the caller's string d, read
*              byte by byte (the string has no alignment).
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t dle32(const struct dsc64$descriptor *d, uint64_t off)
{
    DSC64_IN(d);
    return (uint32_t) cr_db(d, off) | (uint32_t) cr_db(d, off + 1) << 8 | (uint32_t) cr_db(d, off + 2) << 16 |
           (uint32_t) cr_db(d, off + 3) << 24;
}

/*
* Function: set_state
*
* Description: The state of block counter of nonce into CF_IN (2.3): constants,
*              key, counter, nonce.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nonce      dsc$descriptor *    const           IN
*       counter    uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_state(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce, uint32_t counter)
{
    DSC_IN(nonce);
    const struct dsc$descriptor_a *in = fld(ctx, CF_IN), *key = fld(ctx, CF_KEY);
    struct dsc64$descriptor n;
    unsigned int i;
    PROGRAM_ERROR_IF(nonce->dsc$w_length != CHACHA_NONCE, "ChaCha20 nonce not 12 bytes");
    dsc64_of(&n, nonce);
    cr_ls(in, 0, SIGMA0);
    cr_ls(in, 1, SIGMA1);
    cr_ls(in, 2, SIGMA2);
    cr_ls(in, 3, SIGMA3);
    for (i = 0; i < 8; i++) cr_ls(in, 4 + i, cr_l(key, i));
    cr_ls(in, 12, counter);
    for (i = 0; i < 3; i++) cr_ls(in, 13 + i, dle32(&n, 4 * i));
}

/*
* Function: block
*
* Description: One block (2.3): the 20 rounds on CF_IN, the input added, the 64
*              bytes of key stream into CF_KS; the counter in CF_IN then counts
*              on. The caller has made sure it does not wrap (check_blocks).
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void block(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *in = fld(ctx, CF_IN), *ks = fld(ctx, CF_KS);
    uint32_t x0 = cr_l(in, 0), x1 = cr_l(in, 1), x2 = cr_l(in, 2), x3 = cr_l(in, 3);
    uint32_t x4 = cr_l(in, 4), x5 = cr_l(in, 5), x6 = cr_l(in, 6), x7 = cr_l(in, 7);
    uint32_t x8 = cr_l(in, 8), x9 = cr_l(in, 9), x10 = cr_l(in, 10), x11 = cr_l(in, 11);
    uint32_t x12 = cr_l(in, 12), x13 = cr_l(in, 13), x14 = cr_l(in, 14), x15 = cr_l(in, 15);
    unsigned int r;
    for (r = 0; r < 10; r++) {
        QR(x0, x4, x8, x12);                 /* the columns   */
        QR(x1, x5, x9, x13);
        QR(x2, x6, x10, x14);
        QR(x3, x7, x11, x15);
        QR(x0, x5, x10, x15);                /* the diagonals */
        QR(x1, x6, x11, x12);
        QR(x2, x7, x8, x13);
        QR(x3, x4, x9, x14);
    }
    cr_sle32(ks, 0, x0 + cr_l(in, 0));
    cr_sle32(ks, 4, x1 + cr_l(in, 1));
    cr_sle32(ks, 8, x2 + cr_l(in, 2));
    cr_sle32(ks, 12, x3 + cr_l(in, 3));
    cr_sle32(ks, 16, x4 + cr_l(in, 4));
    cr_sle32(ks, 20, x5 + cr_l(in, 5));
    cr_sle32(ks, 24, x6 + cr_l(in, 6));
    cr_sle32(ks, 28, x7 + cr_l(in, 7));
    cr_sle32(ks, 32, x8 + cr_l(in, 8));
    cr_sle32(ks, 36, x9 + cr_l(in, 9));
    cr_sle32(ks, 40, x10 + cr_l(in, 10));
    cr_sle32(ks, 44, x11 + cr_l(in, 11));
    cr_sle32(ks, 48, x12 + cr_l(in, 12));
    cr_sle32(ks, 52, x13 + cr_l(in, 13));
    cr_sle32(ks, 56, x14 + cr_l(in, 14));
    cr_sle32(ks, 60, x15 + cr_l(in, 15));
    cr_ls(in, 12, cr_l(in, 12) + 1u);
}

/*
* Function: check_blocks
*
* Description: A message of len bytes from block counter on must end before the
*              32-bit counter wraps (RFC 8439, 2.4: a block would repeat): a
*              program error if not.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       counter    uint32_t  -               IN
*       len        uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void check_blocks(uint32_t counter, uint64_t len)
{
    uint64_t blocks = (len + CHACHA_BLOCK - 1) / CHACHA_BLOCK;
    PROGRAM_ERROR_IF(blocks > ((uint64_t) 1 << 32) - counter, "ChaCha20 message beyond the end of its block counter");
}

/*
* Function: stream
*
* Description: in xored with the key stream from the state in CF_IN on, into
*              out: the same length, the same string or apart (cr_dinplace) -
*              every byte is read before its own output is written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void stream(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                   const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *ks = fld(ctx, CF_KS);
    uint64_t len = cr_dspan(in, 0, 0), off = 0, k, i;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != len, "ChaCha20 output not of the input's length");
    cr_dinplace(in, out);
    while (off < len) {
        block(ctx);
        k = len - off < CHACHA_BLOCK ? len - off : CHACHA_BLOCK;
        for (i = 0; i < k; i++) cr_dbs(out, off + i, cr_db(in, off + i) ^ cr_b(ks, (size_t) i));
        off += k;
    }
    cr_wipe(ks);
}

/*
* Function: poly_key
*
* Description: The Poly1305 key in bytes 0 .. 31 of CF_KS into CF_POLY (2.5): r
*              clamped and cut into 26-bit limbs, h zero, s as four words.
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_key(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *ks = fld(ctx, CF_KS), *p = fld(ctx, CF_POLY);
    unsigned int i;
    /* clamping (2.5): the top four bits of r's bytes 3, 7, 11, 15 and the
     * bottom two of bytes 4, 8, 12 cleared - here as masks on the limbs,
     * which start at bits 0, 26, 52, 78, 104 */
    cr_ls(p, PY_R + 0, cr_le32(ks, 0) & 0x3ffffffu);
    cr_ls(p, PY_R + 1, (cr_le32(ks, 3) >> 2) & 0x3ffff03u);
    cr_ls(p, PY_R + 2, (cr_le32(ks, 6) >> 4) & 0x3ffc0ffu);
    cr_ls(p, PY_R + 3, (cr_le32(ks, 9) >> 6) & 0x3f03fffu);
    cr_ls(p, PY_R + 4, (cr_le32(ks, 12) >> 8) & 0x00fffffu);
    for (i = 0; i < 5; i++) cr_ls(p, PY_H + i, 0);
    for (i = 0; i < 4; i++) cr_ls(p, PY_S + i, cr_le32(ks, 16 + 4 * i));
}

/*
* Function: poly_block
*
* Description: One block of 16 bytes - the four little-endian words m0 .. m3,
*              and hi the 1 bit above them (1 << 24 in the top limb, or 0 when
*              the caller put it into the block itself) - into h: h = (h +
*              block) * r mod p, with h only partly reduced (below 2^130 plus a
*              little).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          dsc$descriptor_a *  const           IN
*       m0         uint32_t            -               IN
*       m1         uint32_t            -               IN
*       m2         uint32_t            -               IN
*       m3         uint32_t            -               IN
*       hi         uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_block(const struct dsc$descriptor_a *p, uint32_t m0, uint32_t m1, uint32_t m2, uint32_t m3,
                       uint32_t hi)
{
    uint32_t r0 = cr_l(p, PY_R + 0), r1 = cr_l(p, PY_R + 1), r2 = cr_l(p, PY_R + 2);
    uint32_t r3 = cr_l(p, PY_R + 3), r4 = cr_l(p, PY_R + 4);
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = cr_l(p, PY_H + 0), h1 = cr_l(p, PY_H + 1), h2 = cr_l(p, PY_H + 2);
    uint32_t h3 = cr_l(p, PY_H + 3), h4 = cr_l(p, PY_H + 4);
    uint64_t d0, d1, d2, d3, d4;
    uint32_t c;
    h0 += m0 & LIMB;                                      /* the block, as limbs */
    h1 += ((m0 >> 26) | (m1 << 6)) & LIMB;
    h2 += ((m1 >> 20) | (m2 << 12)) & LIMB;
    h3 += ((m2 >> 14) | (m3 << 18)) & LIMB;
    h4 += (m3 >> 8) | hi;
    d0 = (uint64_t) h0 * r0 + (uint64_t) h1 * s4 + (uint64_t) h2 * s3 + (uint64_t) h3 * s2 + (uint64_t) h4 * s1;
    d1 = (uint64_t) h0 * r1 + (uint64_t) h1 * r0 + (uint64_t) h2 * s4 + (uint64_t) h3 * s3 + (uint64_t) h4 * s2;
    d2 = (uint64_t) h0 * r2 + (uint64_t) h1 * r1 + (uint64_t) h2 * r0 + (uint64_t) h3 * s4 + (uint64_t) h4 * s3;
    d3 = (uint64_t) h0 * r3 + (uint64_t) h1 * r2 + (uint64_t) h2 * r1 + (uint64_t) h3 * r0 + (uint64_t) h4 * s4;
    d4 = (uint64_t) h0 * r4 + (uint64_t) h1 * r3 + (uint64_t) h2 * r2 + (uint64_t) h3 * r1 + (uint64_t) h4 * r0;
    c = (uint32_t) (d0 >> 26);                            /* carries, limb to limb */
    h0 = (uint32_t) d0 & LIMB;
    d1 += c;
    c = (uint32_t) (d1 >> 26);
    h1 = (uint32_t) d1 & LIMB;
    d2 += c;
    c = (uint32_t) (d2 >> 26);
    h2 = (uint32_t) d2 & LIMB;
    d3 += c;
    c = (uint32_t) (d3 >> 26);
    h3 = (uint32_t) d3 & LIMB;
    d4 += c;
    c = (uint32_t) (d4 >> 26);
    h4 = (uint32_t) d4 & LIMB;
    h0 += c * 5;                                          /* 2^130 = 5 (mod p) */
    c = h0 >> 26;
    h0 &= LIMB;
    h1 += c;
    cr_ls(p, PY_H + 0, h0);
    cr_ls(p, PY_H + 1, h1);
    cr_ls(p, PY_H + 2, h2);
    cr_ls(p, PY_H + 3, h3);
    cr_ls(p, PY_H + 4, h4);
}

/*
* Function: poly_data
*
* Description: The string data into h, block by block. A last block shorter
*              than 16 bytes goes through CF_BLK: padded with zeros as a full
*              block when pad is 1 (the AEAD, 2.8), or with the 1 bit right
*              behind its bytes when pad is 0 (Poly1305 on its own, 2.5).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*       pad        int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_data(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data, int pad)
{
    DSC64_IN(data);
    const struct dsc$descriptor_a *p = fld(ctx, CF_POLY), *blk = fld(ctx, CF_BLK);
    uint64_t len = cr_dspan(data, 0, 0), off = 0, rest = len % POLY_BLOCK;
    while (off + POLY_BLOCK <= len) {
        poly_block(p, dle32(data, off), dle32(data, off + 4), dle32(data, off + 8), dle32(data, off + 12), 1u << 24);
        off += POLY_BLOCK;
    }
    if (rest > 0) {
        cr_wipe(blk);
        cr_in(blk, 0, data, off, (size_t) rest);
        if (!pad) cr_bs(blk, (size_t) rest, 1);
        poly_block(p, cr_le32(blk, 0), cr_le32(blk, 4), cr_le32(blk, 8), cr_le32(blk, 12), pad ? 1u << 24 : 0);
        cr_wipe(blk);
    }
}

/*
* Function: poly_finish
*
* Description: The tag into CF_TAG (2.5): h reduced completely - h - p taken
*              when it does not borrow, chosen by a mask - and s added modulo
*              2^128.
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void poly_finish(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *p = fld(ctx, CF_POLY), *tag = fld(ctx, CF_TAG);
    uint32_t h0 = cr_l(p, PY_H + 0), h1 = cr_l(p, PY_H + 1), h2 = cr_l(p, PY_H + 2);
    uint32_t h3 = cr_l(p, PY_H + 3), h4 = cr_l(p, PY_H + 4);
    uint32_t g0, g1, g2, g3, g4, c, mask;
    uint64_t f;
    c = h1 >> 26;                                         /* all carries through */
    h1 &= LIMB;
    h2 += c;
    c = h2 >> 26;
    h2 &= LIMB;
    h3 += c;
    c = h3 >> 26;
    h3 &= LIMB;
    h4 += c;
    c = h4 >> 26;
    h4 &= LIMB;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= LIMB;
    h1 += c;
    g0 = h0 + 5;                                          /* g = h + 5 - 2^130 = h - p */
    c = g0 >> 26;
    g0 &= LIMB;
    g1 = h1 + c;
    c = g1 >> 26;
    g1 &= LIMB;
    g2 = h2 + c;
    c = g2 >> 26;
    g2 &= LIMB;
    g3 = h3 + c;
    c = g3 >> 26;
    g3 &= LIMB;
    g4 = h4 + c - (1u << 26);
    mask = (uint32_t) cr_barrier((g4 >> 31) - 1u);        /* all ones when h >= p: take g */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);
    h0 = h0 | (h1 << 26);                                 /* the low 128 bits, as words */
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);
    f = (uint64_t) h0 + cr_l(p, PY_S + 0);                /* + s, mod 2^128 */
    cr_sle32(tag, 0, (uint32_t) f);
    f = (uint64_t) h1 + cr_l(p, PY_S + 1) + (f >> 32);
    cr_sle32(tag, 4, (uint32_t) f);
    f = (uint64_t) h2 + cr_l(p, PY_S + 2) + (f >> 32);
    cr_sle32(tag, 8, (uint32_t) f);
    f = (uint64_t) h3 + cr_l(p, PY_S + 3) + (f >> 32);
    cr_sle32(tag, 12, (uint32_t) f);
}

/*
* Function: aead_tag
*
* Description: The AEAD's Poly1305 over aad, ct and their lengths (2.8) into
*              CF_TAG, with the one-time key of block 0 of the nonce (2.6);
*              CF_IN is then at block 1, where the message's encryption starts.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nonce      dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce, aad
*               or ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void aead_tag(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce,
                     const struct dsc64$descriptor *aad, const struct dsc64$descriptor *ct)
{
    DSC_IN(nonce);
    DSC64_IN(aad);
    DSC64_IN(ct);
    const struct dsc$descriptor_a *blk = fld(ctx, CF_BLK);
    struct dsc64$descriptor lv;
    set_state(ctx, nonce, 0);
    block(ctx);
    poly_key(ctx);
    cr_wipe(fld(ctx, CF_KS));
    poly_data(ctx, aad, 1);
    poly_data(ctx, ct, 1);
    cr_sle64(blk, 0, cr_dspan(aad, 0, 0));
    cr_sle64(blk, 8, cr_dspan(ct, 0, 0));
    cr_view64(&lv, blk, 0, POLY_BLOCK);
    poly_data(ctx, &lv, 1);
    poly_finish(ctx);
    cr_wipe(blk);
}

/*
* Function: check_aead
*
* Description: The program errors of the AEAD (chacha.h): the nonce's, the tag
*              string's and the message's lengths; in and out of the same
*              length and the same string or apart; aad apart from out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       nonce      dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce, aad,
*               in, out or tag are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void check_aead(const struct dsc$descriptor *nonce, const struct dsc64$descriptor *aad,
                       const struct dsc64$descriptor *in, const struct dsc64$descriptor *out,
                       const struct dsc$descriptor *tag)
{
    DSC_IN(nonce);
    DSC64_IN(aad);
    DSC64_IN(in);
    DSC64_IN(out);
    DSC_IN(tag);
    PROGRAM_ERROR_IF(nonce->dsc$w_length != CHACHA_NONCE, "ChaCha20-Poly1305 nonce not 12 bytes");
    PROGRAM_ERROR_IF(tag->dsc$w_length != CHACHA_TAG, "ChaCha20-Poly1305 tag not 16 bytes");
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != cr_dspan(in, 0, 0), "ChaCha20-Poly1305 output not of the input's length");
    check_blocks(1, cr_dspan(in, 0, 0));
    cr_dinplace(in, out);
    cr_dapart(aad, out);
}

/*
* Function: forget
*
* Description: Everything of the message out of the work arrays: the state, the
*              key stream, Poly1305's key and accumulator, the block, the tag.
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
static void forget(const struct dsc$descriptor_a *ctx)
{
    cr_wipe(fld(ctx, CF_IN));
    cr_wipe(fld(ctx, CF_KS));
    cr_wipe(fld(ctx, CF_POLY));
    cr_wipe(fld(ctx, CF_BLK));
    cr_wipe(fld(ctx, CF_TAG));
}

/*
* Function: chacha_new
*
* Description: A new key (chacha.h): the context made, the key's eight little-
*              endian words into CF_KEY.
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int chacha_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    struct dsc64$descriptor k;
    unsigned int st, i;
    PROGRAM_ERROR_IF(key->dsc$w_length != CHACHA_KEY, "ChaCha20 key not 32 bytes");
    st = cr_ctx_new(ctx, BLK$K_CHACHA, &k_chacha_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        dsc64_of(&k, key);
        for (i = 0; i < 8; i++) cr_ls(fld(ctx, CF_KEY), i, dle32(&k, 4 * i));
    }
    return st;
}

/*
* Function: chacha_seal
*
* Description: AEAD_CHACHA20_POLY1305 encryption (chacha.h; RFC 8439, 2.8): pt
*              encrypted from block 1 into ct, then the tag over aad and ct.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nonce      dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce, aad,
*               pt, ct or tag are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
void chacha_seal(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce,
                 const struct dsc64$descriptor *aad, const struct dsc64$descriptor *pt,
                 const struct dsc64$descriptor *ct, struct dsc$descriptor *tag)
{
    DSC_IN(nonce);
    DSC64_IN(aad);
    DSC64_IN(pt);
    DSC64_IN(ct);
    DSC_IN(tag);
    struct dsc64$descriptor t64;
    check_aead(nonce, aad, pt, ct, tag);
    set_state(ctx, nonce, 1);
    stream(ctx, pt, ct);
    aead_tag(ctx, nonce, aad, ct);
    dsc64_of(&t64, tag);
    cr_out(&t64, 0, fld(ctx, CF_TAG), 0, CHACHA_TAG);
    forget(ctx);
}

/*
* Function: chacha_open
*
* Description: AEAD_CHACHA20_POLY1305 decryption (chacha.h): the tag over aad
*              and ct first; only when it matches, in constant time, ct
*              decrypted into pt - else pt zeroed and CR$_BADTAG.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nonce      dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    const           IN
*       pt         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce, aad,
*               ct, tag or pt are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int chacha_open(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce,
                         const struct dsc64$descriptor *aad, const struct dsc64$descriptor *ct,
                         const struct dsc$descriptor *tag, const struct dsc64$descriptor *pt)
{
    DSC_IN(nonce);
    DSC64_IN(aad);
    DSC64_IN(ct);
    DSC_IN(tag);
    DSC64_IN(pt);
    struct dsc64$descriptor t64;
    unsigned int st;
    check_aead(nonce, aad, ct, pt, tag);
    aead_tag(ctx, nonce, aad, ct);
    dsc64_of(&t64, tag);
    if (cr_eq_ct(fld(ctx, CF_TAG), 0, &t64)) {
        stream(ctx, ct, pt);                 /* CF_IN stands at block 1 (aead_tag) */
        st = SS$_NORMAL;
    } else {
        cr_dfill(pt, 0);
        st = CR$_BADTAG;
    }
    forget(ctx);
    return st;
}

/*
* Function: chacha_xor
*
* Description: ChaCha20 on its own (chacha.h; RFC 8439, 2.4).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       nonce      dsc$descriptor *    const           IN
*       counter    uint32_t            -               IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if nonce, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
void chacha_xor(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce, uint32_t counter,
                const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC_IN(nonce);
    DSC64_IN(in);
    DSC64_IN(out);
    check_blocks(counter, cr_dspan(in, 0, 0));
    set_state(ctx, nonce, counter);
    stream(ctx, in, out);
    forget(ctx);
}

/*
* Function: chacha_free
*
* Description: The end of a key (chacha.h): the key and the work arrays wiped,
*              the context given back (cr_ctx_free wipes it again and empties
*              ctx).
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
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
void chacha_free(struct dsc$descriptor_a *ctx)
{
    cr_wipe(fld(ctx, CF_KEY));
    forget(ctx);
    cr_ctx_free(ctx, BLK$K_CHACHA);
}

/*
* Function: poly1305_mac
*
* Description: Poly1305 on its own (chacha.h; RFC 8439, 2.5): a context of its
*              own for the key and the accumulator, given back at the end.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       key        dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key, msg or
*               tag are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: ChaCha20-Poly1305 (RFC 8439)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int poly1305_mac(const struct dsc$descriptor *key, const struct dsc64$descriptor *msg,
                          struct dsc$descriptor *tag)
{
    DSC_IN(key);
    DSC64_IN(msg);
    DSC_IN(tag);
    CR$CONTEXT(w);
    struct dsc64$descriptor k, t64;
    unsigned int st;
    PROGRAM_ERROR_IF(key->dsc$w_length != CHACHA_KEY, "Poly1305 key not 32 bytes");
    PROGRAM_ERROR_IF(tag->dsc$w_length != CHACHA_TAG, "Poly1305 tag not 16 bytes");
    st = cr_ctx_new(&w, BLK$K_CHACHA, &k_chacha_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        dsc64_of(&k, key);
        cr_in(fld(&w, CF_KS), 0, &k, 0, CHACHA_KEY);
        poly_key(&w);
        cr_wipe(fld(&w, CF_KS));
        poly_data(&w, msg, 0);
        poly_finish(&w);
        dsc64_of(&t64, tag);
        cr_out(&t64, 0, fld(&w, CF_TAG), 0, CHACHA_TAG);
        forget(&w);
        cr_ctx_free(&w, BLK$K_CHACHA);
    }
    return st;
}
