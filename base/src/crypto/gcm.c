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
 * gcm.c - AES-GCM (NIST SP 800-38D, section 7). gcm.h says why there is
 * one call per message and why gcm_open decrypts only after the tag.
 *
 * GCM in the standard's terms (7.1):
 *   H  = CIPH_K(0^128)
 *   J0 = IV || 0^31 || 1                       for a 96-bit IV, else
 *        GHASH_H(IV || 0^(s+64) || [len(IV)]_64)
 *   C  = GCTR_K(inc32(J0), P)
 *   S  = GHASH_H(A || 0^v || C || 0^u || [len(A)]_64 || [len(C)]_64)
 *   T  = MSB_t(GCTR_K(J0, S))
 * GHASH (6.4) is Y_i = (Y_(i-1) xor X_i) * H in GF(2^128); the padding with
 * zeros to whole blocks is done by ghash for each of A, C and the IV.
 *
 * Bit order: GCM numbers the 128 bits of a block from the left, bit 0 the
 * most significant bit of byte 0 (6.3). H and Y are held as two quadwords,
 * the block's bytes 0-7 and 8-15 read big-endian: bit 0 is the top bit of
 * the first, the "rightmost" bit (LSB_1) the bottom bit of the second. The
 * processor path (aes_x64.c) keeps the same two numbers.
 *
 * GCTR and GHASH run on the processor's instructions when cr_init chose
 * them (aesx_gctr, aesx_ghash), else on the portable code below; both
 * paths read and write the caller's strings only through their
 * descriptors, every range checked.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   GF_SUB  context descriptors: the AES key (one)
 *   GF_HY   quadwords: H (high, low), then Y (high, low)
 *   GF_J0   bytes: the pre-counter block J0
 *   GF_CB   bytes: the counter block of the portable GCTR
 *   GF_BLK  bytes: one block of GHASH input, padded with zeros
 *   GF_TAG  bytes: the tag computed for the message
 */
#include "gcm.h"
#include "cr_int.h"

#define GF_SUB 1
#define GF_HY  2
#define GF_J0  3
#define GF_CB  4
#define GF_BLK 5
#define GF_TAG 6

/* the elements of GF_HY */
#define HY_HH 0
#define HY_HL 1
#define HY_YH 2
#define HY_YL 3

static const unsigned int k_gcm_layout[] = {
    DSC$K_DTYPE_DSC, 1, 0,                    /* GF_SUB */
    DSC$K_DTYPE_QU, 4, 0,                     /* GF_HY  */
    DSC$K_DTYPE_BU, 16, 0,                    /* GF_J0  */
    DSC$K_DTYPE_BU, 16, 0,                    /* GF_CB  */
    DSC$K_DTYPE_BU, 16, 0,                    /* GF_BLK */
    DSC$K_DTYPE_BU, 16, 0                     /* GF_TAG */
};
CR$TABLE(k_gcm_lay, DSC$K_DTYPE_LU, 4, k_gcm_layout);

/*
* Function: aes_of
*
* Description: The AES context the GCM context ctx owns.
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
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *aes_of(const struct dsc$descriptor_a *ctx)
{
    return cr_sub(cr_fld(ctx, BLK$K_GCM, GF_SUB), 0);
}

/*
* Function: gf128_mul
*
* Description: Y = Y * H in GF(2^128) on the quadwords of hy (SP 800-38D, 6.3,
*              Algorithm 1): for each bit of Y from the left, Z ^= V where the
*              bit is 1; V = V >> 1, xored with R = 11100001 || 0^120 when the
*              bit shifted out was 1. Both conditions are turned into masks (0
*              or all ones) instead of branches, so the time is the same for
*              every H and Y; the masks pass cr_barrier, so that the optimiser
*              cannot make branches of them again.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       hy         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*   2026-12-17  Bruli       Claude       The masks behind cr_barrier
*
* Copyright: (C) Bruli, 2026
*
*/
static void gf128_mul(const struct dsc$descriptor_a *hy)
{
    uint64_t zh = 0, zl = 0;
    uint64_t vh = cr_q(hy, HY_HH), vl = cr_q(hy, HY_HL);
    uint64_t xh = cr_q(hy, HY_YH), xl = cr_q(hy, HY_YL);
    uint64_t m;
    unsigned int i;
    for (i = 0; i < 128; i++) {
        m = cr_barrier(0u - (xh >> 63));             /* bit i of Y: all ones or 0 */
        zh ^= vh & m;
        zl ^= vl & m;
        xh = (xh << 1) | (xl >> 63);                 /* the next bit to the top   */
        xl <<= 1;
        m = cr_barrier(0u - (vl & 1u));              /* LSB_1(V)                  */
        vl = (vl >> 1) | (vh << 63);
        vh = (vh >> 1) ^ (0xE100000000000000u & m);  /* R                         */
    }
    cr_qs(hy, HY_YH, zh);
    cr_qs(hy, HY_YL, zl);
}

/*
* Function: ghash
*
* Description: GHASH over the bytes of data, padded with zeros to a whole
*              number of blocks (the 0^v, 0^u and 0^s of 7.1), into Y of the
*              context ctx: on the processor's instructions, or block by block
*              with the portable multiplication, each block read from data as
*              two big-endian quadwords (cr_dbe64 pads the last one with
*              zeros). data may be a view of an array of this context (the
*              length block): nothing here writes to the context's byte arrays.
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
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void ghash(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    const struct dsc$descriptor_a *hy = cr_fld(ctx, BLK$K_GCM, GF_HY);
    uint64_t len = cr_dspan(data, 0, 0), off = 0;
    if (cr_hardware()) {
        aesx_ghash(hy, data);
    } else {
        while (off < len) {
            cr_qs(hy, HY_YH, cr_q(hy, HY_YH) ^ cr_dbe64(data, off));
            cr_qs(hy, HY_YL, cr_q(hy, HY_YL) ^ cr_dbe64(data, off + 8 < len ? off + 8 : len));
            gf128_mul(hy);
            off += 16;
        }
    }
}

/*
* Function: ghash_lengths
*
* Description: The last GHASH block of 7.1: [len(A)]_64 || [len(C)]_64, the
*              lengths in bits, big-endian, built in the block array.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alen       uint64_t            -               IN
*       clen       uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void ghash_lengths(const struct dsc$descriptor_a *ctx, uint64_t alen, uint64_t clen)
{
    const struct dsc$descriptor_a *blk = cr_fld(ctx, BLK$K_GCM, GF_BLK);
    struct dsc64$descriptor v;
    cr_sbe64(blk, 0, alen << 3);
    cr_sbe64(blk, 8, clen << 3);
    cr_view64(&v, blk, 0, 16);
    ghash(ctx, &v);
}

/*
* Function: make_j0
*
* Description: J0 from iv (7.1, step 2): IV || 0^31 || 1 for a 12-byte IV; for
*              any other length GHASH_H(IV || 0^(s+64) || [len(IV)]_64), which
*              ghash's padding and one more block give. Y starts from 0 for it
*              and is reset to 0 after.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void make_j0(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv)
{
    DSC_IN(iv);
    const struct dsc$descriptor_a *hy = cr_fld(ctx, BLK$K_GCM, GF_HY);
    const struct dsc$descriptor_a *j0 = cr_fld(ctx, BLK$K_GCM, GF_J0);
    struct dsc64$descriptor v;
    dsc64_of(&v, iv);
    cr_qs(hy, HY_YH, 0);
    cr_qs(hy, HY_YL, 0);
    if (iv->dsc$w_length == 12) {
        cr_wipe(j0);
        cr_in(j0, 0, &v, 0, 12);
        cr_bs(j0, 15, 1);
    } else {
        ghash(ctx, &v);
        ghash_lengths(ctx, 0, iv->dsc$w_length);     /* 0^64 || [len(IV)]_64 */
        cr_sbe64(j0, 0, cr_q(hy, HY_YH));
        cr_sbe64(j0, 8, cr_q(hy, HY_YL));
    }
    cr_qs(hy, HY_YH, 0);
    cr_qs(hy, HY_YL, 0);
}

/*
* Function: gctr
*
* Description: GCTR (6.5) from the counter block inc32(J0): in xored with the
*              key stream into out, which has in's length (checked). On the
*              processor's instructions, or with the portable cipher four
*              counter blocks per batch, the counter's low 32 bits incremented
*              modulo 2^32 (inc32, 6.2); the bytes of a batch not needed at the
*              end of the message are not used. Both strings are touched only
*              through the access primitives, below their common length.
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
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void gctr(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                 const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *aes = aes_of(ctx);
    const struct dsc$descriptor_a *io = aes_batch(aes);
    const struct dsc$descriptor_a *cb = cr_fld(ctx, BLK$K_GCM, GF_CB);
    const struct dsc$descriptor_a *j0 = cr_fld(ctx, BLK$K_GCM, GF_J0);
    uint64_t len = cr_dspan(in, 0, 0), off = 0, k, i;
    unsigned int b;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != len, "GCTR output not of the input's length");
    if (cr_hardware()) {
        aesx_gctr(aes_round_keys(aes), aes_rounds(aes), j0, in, out);
    } else {
        cr_copy(cb, 0, j0, 0, 16);
        cr_sbe32(cb, 12, cr_be32(cb, 12) + 1u);
        while (off < len) {
            for (b = 0; b < AES_BATCH; b++) {
                cr_copy(io, AES_BLOCK * b, cb, 0, AES_BLOCK);
                cr_sbe32(cb, 12, cr_be32(cb, 12) + 1u);
            }
            aes_encrypt_batch(aes);
            k = len - off < AES_BATCH * AES_BLOCK ? len - off : AES_BATCH * AES_BLOCK;
            for (i = 0; i < k; i++) cr_dbs(out, off + i, cr_db(in, off + i) ^ cr_b(io, (size_t) i));
            off += k;
        }
        cr_wipe(io);
        cr_wipe(cb);
    }
}

/*
* Function: tag_of
*
* Description: The tag of a message whose AAD and ciphertext GHASH has taken
*              in: the length block, then T = CIPH_K(J0) xor S (7.1, step 6:
*              GCTR of a single block from J0), all 16 bytes into the tag
*              array.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alen       uint64_t            -               IN
*       clen       uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void tag_of(const struct dsc$descriptor_a *ctx, uint64_t alen, uint64_t clen)
{
    const struct dsc$descriptor_a *aes = aes_of(ctx);
    const struct dsc$descriptor_a *io = aes_batch(aes);
    const struct dsc$descriptor_a *hy = cr_fld(ctx, BLK$K_GCM, GF_HY);
    const struct dsc$descriptor_a *tag = cr_fld(ctx, BLK$K_GCM, GF_TAG);
    ghash_lengths(ctx, alen, clen);
    cr_wipe(io);
    cr_copy(io, 0, cr_fld(ctx, BLK$K_GCM, GF_J0), 0, 16);
    aes_encrypt_batch(aes);
    cr_sbe64(tag, 0, cr_be64(io, 0) ^ cr_q(hy, HY_YH));
    cr_sbe64(tag, 8, cr_be64(io, 8) ^ cr_q(hy, HY_YL));
    cr_wipe(io);
}

/*
* Function: check_lengths
*
* Description: The program errors both directions share: an IV of no bytes, a
*              tag string outside 12 .. 16 bytes, AAD of 2^61 bytes or more
*              (its bit length must fit 64 bits), text longer than 2^32 - 2
*              blocks (SP 800-38D, 5.2.1.1: len(P) <= 2^39 - 256 bits).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       iv         dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       text       dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, aad,
*               text or tag are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void check_lengths(const struct dsc$descriptor *iv, const struct dsc64$descriptor *aad,
                          const struct dsc64$descriptor *text, const struct dsc$descriptor *tag)
{
    DSC_IN(iv);
    DSC64_IN(aad);
    DSC64_IN(text);
    DSC_IN(tag);
    PROGRAM_ERROR_IF(iv->dsc$w_length == 0, "GCM IV of no bytes");
    PROGRAM_ERROR_IF(tag->dsc$w_length < 12 || tag->dsc$w_length > 16, "GCM tag length outside 12 .. 16 bytes");
    PROGRAM_ERROR_IF(cr_dspan(aad, 0, 0) >= ((uint64_t) 1 << 61), "GCM AAD longer than its 64-bit length field");
    PROGRAM_ERROR_IF(cr_dspan(text, 0, 0) > (((uint64_t) 1 << 32) - 2) * 16, "GCM message longer than 2^32 - 2 blocks");
}

/*
* Function: gcm_new
*
* Description: A new GCM key in the crypto zone, described into ctx (empty
*              before): the AES key (aes_new, which refuses a length other than
*              16, 24 or 32 bytes as a program error) and H = CIPH_K(0^128)
*              (7.1, step 1). SS$_NORMAL, or the zone's failure with nothing
*              left behind and ctx empty.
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
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int gcm_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    const struct dsc$descriptor_a *io, *hy;
    unsigned int st = cr_ctx_new(ctx, BLK$K_GCM, &k_gcm_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        st = aes_new(cr_sub(cr_fld(ctx, BLK$K_GCM, GF_SUB), 0), key);
        if ($VMS_STATUS_SUCCESS(st)) {
            io = aes_batch(aes_of(ctx));
            hy = cr_fld(ctx, BLK$K_GCM, GF_HY);
            cr_wipe(io);
            aes_encrypt_batch(aes_of(ctx));
            cr_qs(hy, HY_HH, cr_be64(io, 0));
            cr_qs(hy, HY_HL, cr_be64(io, 8));
            cr_wipe(io);
        } else {
            cr_ctx_free(ctx, BLK$K_GCM);
        }
    }
    return st;
}

/*
* Function: forget
*
* Description: Wipes what one message left in the context ctx: the tag, the
*              block, J0, the counter, Y.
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
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
static void forget(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *hy = cr_fld(ctx, BLK$K_GCM, GF_HY);
    cr_wipe(cr_fld(ctx, BLK$K_GCM, GF_TAG));
    cr_wipe(cr_fld(ctx, BLK$K_GCM, GF_BLK));
    cr_wipe(cr_fld(ctx, BLK$K_GCM, GF_J0));
    cr_wipe(cr_fld(ctx, BLK$K_GCM, GF_CB));
    cr_qs(hy, HY_YH, 0);
    cr_qs(hy, HY_YL, 0);
}

/*
* Function: gcm_seal
*
* Description: Authenticated encryption (7.1): J0 from iv, C = GCTR(inc32(J0),
*              P) into ct, S = GHASH over aad, C and the lengths, the tag
*              MSB_t(CIPH_K(J0) xor S) into tag (t = its length, 12 to 16
*              bytes). ct must have pt's length; it may be the same string (in
*              place), not one shifted against it, and must lie apart from aad
*              (program errors). What the message left in the context is wiped
*              before it returns.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, aad, pt,
*               ct or tag are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*   2026-12-17  Bruli       Claude       Shifted overlap and AAD in the output refused
*
* Copyright: (C) Bruli, 2026
*
*/
void gcm_seal(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv, const struct dsc64$descriptor *aad,
              const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct, struct dsc$descriptor *tag)
{
    DSC_IN(iv);
    DSC64_IN(aad);
    DSC64_IN(pt);
    DSC64_IN(ct);
    DSC_IN(tag);
    struct dsc64$descriptor t64;
    check_lengths(iv, aad, pt, tag);
    PROGRAM_ERROR_IF(cr_dspan(ct, 0, 0) != cr_dspan(pt, 0, 0), "GCM ciphertext not of the plaintext's length");
    cr_dinplace(pt, ct);
    cr_dapart(aad, ct);
    make_j0(ctx, iv);
    gctr(ctx, pt, ct);
    ghash(ctx, aad);
    ghash(ctx, ct);
    tag_of(ctx, cr_dspan(aad, 0, 0), cr_dspan(ct, 0, 0));
    dsc64_of(&t64, tag);
    cr_out(&t64, 0, cr_fld(ctx, BLK$K_GCM, GF_TAG), 0, tag->dsc$w_length);
    forget(ctx);
}

/*
* Function: gcm_open
*
* Description: Authenticated decryption (7.2): J0 from iv, the tag over aad, ct
*              and the lengths computed and compared with tag in constant time
*              (the first t bytes, t = tag's length); only if they are equal is
*              ct decrypted into pt (GCTR from inc32(J0)) and SS$_NORMAL
*              returned. Otherwise pt is filled with zeros and CR$_BADTAG
*              returned - the data error of a forged or damaged message. pt
*              must have ct's length; it may be the same string, not one
*              shifted against it, and must lie apart from aad.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       aad        dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       tag        dsc$descriptor *    const           IN
*       pt         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, aad, ct,
*               tag or pt are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*   2026-12-17  Bruli       Claude       Shifted overlap and AAD in the output refused
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int gcm_open(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                      const struct dsc64$descriptor *aad, const struct dsc64$descriptor *ct,
                      const struct dsc$descriptor *tag, const struct dsc64$descriptor *pt)
{
    DSC_IN(iv);
    DSC64_IN(aad);
    DSC64_IN(ct);
    DSC_IN(tag);
    DSC64_IN(pt);
    struct dsc64$descriptor t64;
    unsigned int st;
    check_lengths(iv, aad, ct, tag);
    PROGRAM_ERROR_IF(cr_dspan(pt, 0, 0) != cr_dspan(ct, 0, 0), "GCM plaintext not of the ciphertext's length");
    cr_dinplace(ct, pt);
    cr_dapart(aad, pt);
    make_j0(ctx, iv);
    ghash(ctx, aad);
    ghash(ctx, ct);
    tag_of(ctx, cr_dspan(aad, 0, 0), cr_dspan(ct, 0, 0));
    dsc64_of(&t64, tag);
    if (cr_eq_ct(cr_fld(ctx, BLK$K_GCM, GF_TAG), 0, &t64)) {
        gctr(ctx, ct, pt);
        st = SS$_NORMAL;
    } else {
        cr_dfill(pt, 0);
        st = CR$_BADTAG;
    }
    forget(ctx);
    return st;
}

/*
* Function: gcm_free
*
* Description: Ends the GCM key ctx: its AES key freed, the context wiped and
*              given back to the crypto zone, ctx emptied (cr.h, ownership).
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
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void gcm_free(struct dsc$descriptor_a *ctx)
{
    aes_free(cr_sub(cr_fld(ctx, BLK$K_GCM, GF_SUB), 0));
    cr_ctx_free(ctx, BLK$K_GCM);
}
