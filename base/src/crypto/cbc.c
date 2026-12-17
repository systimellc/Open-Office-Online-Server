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
 * cbc.c - CBC (SP 800-38A, 6.2) and CBC-CS3 (the addendum to SP 800-38A)
 * on an AES key. cbc.h says where they are used, why neither
 * authenticates, and what CS3 does with the last two blocks.
 *
 * The work arrays are the AES context's own (aes.c): the chaining value
 * AF_CV - the IV going in, then always the last ciphertext block - the
 * batch AF_IO, and AF_CS for what has to be kept while the caller's
 * strings are overwritten: in place, a decrypted block takes the place of
 * the ciphertext block the next one is chained to. Every routine that has
 * started on a message ends by wiping all three (one that returns
 * CR$_BADLEN has put nothing into them), so no plaintext, IV or key stream
 * stays in the context between calls.
 *
 * The bulk of a message - all of CBC, all but the last two blocks of CTS -
 * runs on the processor's instructions when cr_init chose them
 * (aesx_cbc_encrypt, aesx_cbc_decrypt; decryption four blocks at once),
 * else through the batch of the portable code: decryption four blocks per
 * batch, encryption one, because each block needs the one before. The
 * last two blocks of CTS go through the batch on either path.
 *
 * Every loop is bounded by the message's length; the only conditions are
 * on lengths and positions, which the sender sees anyway, never on the
 * bytes of a block.
 */
#include "cbc.h"
#include "cr_int.h"

/*
* Function: check_args
*
* Description: The program errors every routine of this file checks before it
*              starts: an IV of another length than 16, output not of the
*              input's length, strings that overlap without being the same
*              (cr_dinplace). Returns the input's length.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       iv         dsc$descriptor *    const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t check_args(const struct dsc$descriptor *iv, const struct dsc64$descriptor *in,
                           const struct dsc64$descriptor *out)
{
    DSC_IN(iv);
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t len = cr_dspan(in, 0, 0);
    PROGRAM_ERROR_IF(iv->dsc$w_length != AES_BLOCK, "IV not 16 bytes");
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != len, "output not of the input's length");
    cr_dinplace(in, out);
    return len;
}

/*
* Function: start
*
* Description: The IV into the chaining value of the AES context ctx.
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
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void start(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv)
{
    DSC_IN(iv);
    struct dsc64$descriptor v64;
    dsc64_of(&v64, iv);
    cr_in(aes_chain(ctx), 0, &v64, 0, AES_BLOCK);
}

/*
* Function: finish
*
* Description: Wipes the work arrays of the AES context ctx: the batch, the
*              chaining value, the kept blocks.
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
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void finish(const struct dsc$descriptor_a *ctx)
{
    cr_wipe(aes_batch(ctx));
    cr_wipe(aes_chain(ctx));
    cr_wipe(aes_saved(ctx));
}

/*
* Function: cbc_enc
*
* Description: CBC encryption of in into out (the same length, whole blocks,
*              possibly none; the same string allowed) from the chaining value
*              of ctx, which is left holding the last ciphertext block: C_j =
*              CIPH(P_j xor C_(j-1)). Portable: block by block in lane 0 of the
*              batch - the other three lanes are encrypted as well, and not
*              read. Each block of in is read before its output is written.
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
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void cbc_enc(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                    const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx), *cv = aes_chain(ctx);
    uint64_t len = cr_dspan(in, 0, 0), off;
    unsigned int k;
    if (cr_hardware()) {
        aesx_cbc_encrypt(aes_round_keys(ctx), aes_rounds(ctx), cv, in, out);
    } else {
        for (off = 0; off < len; off += AES_BLOCK) {
            for (k = 0; k < AES_BLOCK; k++) cr_bs(io, k, cr_db(in, off + k) ^ cr_b(cv, k));
            aes_encrypt_batch(ctx);
            cr_out(out, off, io, 0, AES_BLOCK);
            cr_copy(cv, 0, io, 0, AES_BLOCK);
        }
    }
}

/*
* Function: cbc_dec
*
* Description: CBC decryption of in into out (the same length, whole blocks,
*              possibly none; the same string allowed) from the chaining value
*              of ctx, which is left holding the last ciphertext block: P_j =
*              CIPH^-1(C_j) xor C_(j-1). Portable: up to four blocks per batch.
*              The blocks of a batch are kept in AF_CS before anything is
*              written, because in place the output overwrites them, and block
*              j + 1 is chained to C_j; block 0 of a batch is chained to the
*              chaining value, the last block of the batch becomes the next
*              one.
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
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void cbc_dec(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                    const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx), *cv = aes_chain(ctx), *cs = aes_saved(ctx);
    uint64_t len = cr_dspan(in, 0, 0), off = 0;
    size_t n, k;
    if (cr_hardware()) {
        aesx_cbc_decrypt(aes_decrypt_keys(ctx), aes_rounds(ctx), cv, in, out);
    } else {
        while (off < len) {
            n = len - off < AES_BATCH * AES_BLOCK ? (size_t) (len - off) : AES_BATCH * AES_BLOCK;
            cr_in(cs, 0, in, off, n);
            cr_copy(io, 0, cs, 0, n);
            aes_decrypt_batch(ctx);
            for (k = 0; k < n; k++) {
                cr_dbs(out, off + k, cr_b(io, k) ^ (k < AES_BLOCK ? cr_b(cv, k) : cr_b(cs, k - AES_BLOCK)));
            }
            cr_copy(cv, 0, cs, n - AES_BLOCK, AES_BLOCK);
            off += n;
        }
    }
}

/*
* Function: cts_enc_tail
*
* Description: The last two blocks of a CBC-CS3 encryption: P_(n-1) is the 16
*              bytes of in at at, P_n* the d bytes behind them (1 <= d <= 16),
*              the chaining value of ctx is C_(n-2) (or the IV). C_(n-1) =
*              CIPH(P_(n-1) xor C_(n-2)), kept in AF_CS; C_n = CIPH((P_n* ||
*              0^(16-d)) xor C_(n-1)). Out gets C_n at at and the first d bytes
*              of C_(n-1) behind it - the swap of CS3. Both plaintext blocks
*              are read before the first output byte is written, so in and out
*              may be the same string.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       d          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void cts_enc_tail(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                         const struct dsc64$descriptor *out, uint64_t at, unsigned int d)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx), *cv = aes_chain(ctx), *cs = aes_saved(ctx);
    unsigned int k;
    for (k = 0; k < AES_BLOCK; k++) cr_bs(io, k, cr_db(in, at + k) ^ cr_b(cv, k));
    aes_encrypt_batch(ctx);
    cr_copy(cs, 0, io, 0, AES_BLOCK);
    for (k = 0; k < AES_BLOCK; k++) cr_bs(io, k, cr_b(cs, k) ^ (k < d ? cr_db(in, at + AES_BLOCK + k) : 0u));
    aes_encrypt_batch(ctx);
    cr_out(out, at, io, 0, AES_BLOCK);
    cr_out(out, at + AES_BLOCK, cs, 0, d);
}

/*
* Function: cts_dec_tail
*
* Description: The last two blocks of a CBC-CS3 decryption: the 16 bytes of in
*              at at are C_n, the d bytes behind them C_(n-1)* (the first d
*              bytes of C_(n-1)), the chaining value of ctx is C_(n-2) (or the
*              IV). Z = CIPH^-1(C_n) = C_(n-1) xor (P_n* || 0^(16-d)); so the
*              last 16 - d bytes of Z are the rest of C_(n-1), and P_n* is the
*              first d bytes of Z xor C_(n-1)*. Then P_(n-1) = CIPH^-1(C_(n-1))
*              xor C_(n-2). AF_CS holds C_(n-1) (bytes 0 - 15) and P_n* (from
*              byte 16). Out gets P_(n-1) at at and P_n* behind it; all of the
*              ciphertext is read before the first output byte is written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       d          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
static void cts_dec_tail(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
                         const struct dsc64$descriptor *out, uint64_t at, unsigned int d)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *io = aes_batch(ctx), *cv = aes_chain(ctx), *cs = aes_saved(ctx);
    unsigned int k;
    cr_in(io, 0, in, at, AES_BLOCK);
    aes_decrypt_batch(ctx);
    for (k = 0; k < AES_BLOCK; k++) cr_bs(cs, k, k < d ? cr_db(in, at + AES_BLOCK + k) : cr_b(io, k));
    for (k = 0; k < d; k++) cr_bs(cs, AES_BLOCK + k, cr_b(io, k) ^ cr_b(cs, k));
    cr_copy(io, 0, cs, 0, AES_BLOCK);
    aes_decrypt_batch(ctx);
    for (k = 0; k < AES_BLOCK; k++) cr_bs(io, k, cr_b(io, k) ^ cr_b(cv, k));
    cr_out(out, at, io, 0, AES_BLOCK);
    cr_out(out, at + AES_BLOCK, cs, AES_BLOCK, d);
}

/*
* Function: aes_cbc_encrypt
*
* Description: CBC encryption of in into out under the AES key ctx and iv. The
*              plaintext is the caller's: not in whole blocks, or empty, is a
*              program error (cbc.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_cbc_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                     const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC_IN(iv);
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t len = check_args(iv, in, out);
    PROGRAM_ERROR_IF(len == 0 || len % AES_BLOCK != 0, "CBC plaintext not in whole blocks");
    start(ctx, iv);
    cbc_enc(ctx, in, out);
    finish(ctx);
}

/*
* Function: aes_cbc_decrypt
*
* Description: CBC decryption of in into out under the AES key ctx and iv.
*              SS$_NORMAL, or CR$_BADLEN if the ciphertext - from the sender -
*              is not in whole blocks or empty; out is then not written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int aes_cbc_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                             const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC_IN(iv);
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t len = check_args(iv, in, out);
    unsigned int st = CR$_BADLEN;
    if (len != 0 && len % AES_BLOCK == 0) {
        start(ctx, iv);
        cbc_dec(ctx, in, out);
        finish(ctx);
        st = SS$_NORMAL;
    }
    return st;
}

/*
* Function: aes_cts_encrypt
*
* Description: CBC-CS3 encryption of in into out under the AES key ctx and iv
*              (cbc.h): one block is plain CBC; from 17 bytes on, CBC over all
*              but the last two blocks, then cts_enc_tail. A plaintext shorter
*              than a block is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
void aes_cts_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                     const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC_IN(iv);
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t len = check_args(iv, in, out), n, bulk;
    struct dsc64$descriptor bi, bo;
    PROGRAM_ERROR_IF(len < AES_BLOCK, "CTS plaintext shorter than a block");
    start(ctx, iv);
    if (len == AES_BLOCK) {
        cbc_enc(ctx, in, out);
    } else {
        n = (len + AES_BLOCK - 1) / AES_BLOCK;           /* blocks, the last one possibly short */
        bulk = AES_BLOCK * (n - 2);                      /* the blocks before the last two */
        cr_dview64(&bi, in, 0, bulk);
        cr_dview64(&bo, out, 0, bulk);
        cbc_enc(ctx, &bi, &bo);
        cts_enc_tail(ctx, in, out, bulk, (unsigned int) (len - AES_BLOCK * (n - 1)));
    }
    finish(ctx);
}

/*
* Function: aes_cts_decrypt
*
* Description: CBC-CS3 decryption of in into out under the AES key ctx and iv:
*              one block is plain CBC; from 17 bytes on, CBC over all but the
*              last two blocks - which leaves C_(n-2) as the chaining value -
*              then cts_dec_tail. SS$_NORMAL, or CR$_BADLEN if the ciphertext
*              is shorter than a block; out is then not written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       iv         dsc$descriptor *    const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if iv, in or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: CBC and CBC-CS3
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int aes_cts_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                             const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC_IN(iv);
    DSC64_IN(in);
    DSC64_IN(out);
    uint64_t len = check_args(iv, in, out), n, bulk;
    struct dsc64$descriptor bi, bo;
    unsigned int st = CR$_BADLEN;
    if (len >= AES_BLOCK) {
        start(ctx, iv);
        if (len == AES_BLOCK) {
            cbc_dec(ctx, in, out);
        } else {
            n = (len + AES_BLOCK - 1) / AES_BLOCK;
            bulk = AES_BLOCK * (n - 2);
            cr_dview64(&bi, in, 0, bulk);
            cr_dview64(&bo, out, 0, bulk);
            cbc_dec(ctx, &bi, &bo);
            cts_dec_tail(ctx, in, out, bulk, (unsigned int) (len - AES_BLOCK * (n - 1)));
        }
        finish(ctx);
        st = SS$_NORMAL;
    }
    return st;
}
