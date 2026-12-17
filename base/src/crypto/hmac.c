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
 * hmac.c - HMAC (RFC 2104; FIPS 198-1 is the same construction).
 *
 *   HMAC(K, m) = H((K0 xor opad) || H((K0 xor ipad) || m))
 *
 * K0 is the key padded with zeros to the hash's block length, or the
 * digest of the key padded so, if the key is longer than a block. ipad is
 * the byte 0x36 repeated, opad 0x5c (RFC 2104, section 2).
 *
 * Both padded keys are absorbed once, in hmac_new; the states right after
 * them are kept (two more digests, INNER0 and OUTER0), and every MAC under
 * the key starts from there: every MAC saves the two compressions of the
 * padded keys. For PBKDF2 - thousands of MACs of one short block under one
 * key - that is two compressions per iteration instead of four. The key
 * itself, K0 and the pad are wiped before hmac_new returns; what stays is
 * digest states, which hmac_free wipes.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   MF_VARS  quadwords: the algorithm
 *   MF_SUB   context descriptors: the four digests this context owns -
 *            inner, outer, and their keyed starting states
 *   MF_K0    bytes: K0, only inside hmac_new
 *   MF_PAD   bytes: K0 xor ipad / opad, likewise
 *   MF_IDIG  bytes: the inner digest, inside hmac_end
 *   MF_ODIG  bytes: the outer digest, inside hmac_end
 */
#include "hmac.h"
#include "cr_int.h"

#define MF_VARS 1
#define MF_SUB  2
#define MF_K0   3
#define MF_PAD  4
#define MF_IDIG 5
#define MF_ODIG 6

/* the digests of MF_SUB */
#define MS_INNER  0
#define MS_OUTER  1
#define MS_INNER0 2
#define MS_OUTER0 3

static const unsigned int k_hmac_layout[] = {
    DSC$K_DTYPE_QU, 1, 0,                     /* MF_VARS */
    DSC$K_DTYPE_DSC, 4, 0,                    /* MF_SUB  */
    DSC$K_DTYPE_BU, HASH_BLOCK_MAX, 0,        /* MF_K0   */
    DSC$K_DTYPE_BU, HASH_BLOCK_MAX, 0,        /* MF_PAD  */
    DSC$K_DTYPE_BU, HASH_MAX, 0,              /* MF_IDIG */
    DSC$K_DTYPE_BU, HASH_MAX, 0               /* MF_ODIG */
};
CR$TABLE(k_hmac_lay, DSC$K_DTYPE_LU, 4, k_hmac_layout);

/*
* Function: sub
*
* Description: The descriptor of digest i (MS_...) of the MAC context ctx.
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
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors, no structures
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_HMAC, MF_SUB), i);
}

/*
* Function: hmac_key
*
* Description: Takes the key into the new MAC context ctx: K0 in MF_K0 (the
*              key, or its digest when it is longer than a block, then the
*              zeros the new block holds), the inner digest started with K0 xor
*              ipad and the outer with K0 xor opad, both states kept as the
*              start of every message; then K0, the pad and the schedules the
*              pads went through are wiped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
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
*
* Copyright: (C) Bruli, 2026
*
*/
static void hmac_key(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_HMAC, MF_VARS), 0);
    const struct dsc$descriptor_a *k0 = cr_fld(ctx, BLK$K_HMAC, MF_K0);
    const struct dsc$descriptor_a *pad = cr_fld(ctx, BLK$K_HMAC, MF_PAD);
    size_t bl = hash_block_len(alg), dl = hash_len(alg), i;
    struct dsc$descriptor kv;
    struct dsc64$descriptor pv, k64;
    if (key->dsc$w_length > bl) {
        /* RFC 2104, 2: a key longer than the block is replaced by its digest.
         * For every algorithm of the list the digest is shorter than the block
         * (the closest: SHA-512, 64 bytes against a block of 128), so K0 is that
         * digest followed by zeros. The inner digest does the hashing, and
         * hash_end starts it again after. */
        cr_view(&kv, k0, 0, dl);
        hash_add_dx(sub(ctx, MS_INNER), key);
        hash_end(sub(ctx, MS_INNER), &kv);
    } else {
        dsc64_of(&k64, key);
        cr_in(k0, 0, &k64, 0, key->dsc$w_length);
    }
    cr_view64(&pv, pad, 0, bl);
    for (i = 0; i < bl; i++) cr_bs(pad, i, cr_b(k0, i) ^ 0x36u);
    hash_add(sub(ctx, MS_INNER), &pv);
    for (i = 0; i < bl; i++) cr_bs(pad, i, cr_b(k0, i) ^ 0x5cu);
    hash_add(sub(ctx, MS_OUTER), &pv);
    hash_copy(sub(ctx, MS_INNER0), sub(ctx, MS_INNER));
    hash_copy(sub(ctx, MS_OUTER0), sub(ctx, MS_OUTER));
    cr_wipe(k0);
    cr_wipe(pad);
    hash_scrub(sub(ctx, MS_INNER));
    hash_scrub(sub(ctx, MS_OUTER));
}

/*
* Function: hmac_new
*
* Description: A new MAC of alg under key in the crypto zone, described into
*              ctx, which must be empty: the context, its four digests, the key
*              taken in. SS$_NORMAL, or the zone's failure - then whatever was
*              made is freed again and ctx is empty. An unknown alg is a
*              program error, found before any memory is taken.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       alg        unsigned int        -               IN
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
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int hmac_new(struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    unsigned int st, i;
    (void) hash_len(alg);
    st = cr_ctx_new(ctx, BLK$K_HMAC, &k_hmac_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(ctx, BLK$K_HMAC, MF_VARS), 0, alg);
        for (i = MS_INNER; i <= MS_OUTER0 && $VMS_STATUS_SUCCESS(st); i++) st = hash_new(sub(ctx, i), alg);
        if ($VMS_STATUS_SUCCESS(st)) {
            hmac_key(ctx, key);
        } else {
            hmac_free(ctx);
        }
    }
    return st;
}

/*
* Function: hmac_add
*
* Description: Adds data to the message of the MAC ctx (to its inner digest).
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
void hmac_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    hash_add(sub(ctx, MS_INNER), data);
}

/*
* Function: hmac_add_dx
*
* Description: Adds the string s to the message of the MAC ctx.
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
void hmac_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    hash_add_dx(sub(ctx, MS_INNER), s);
}

/*
* Function: hmac_end
*
* Description: Finishes the MAC ctx into mac: the inner digest (into MF_IDIG),
*              absorbed by the outer one, whose digest (into MF_ODIG) - all of
*              it, or its leftmost bytes when mac is shorter - goes into mac.
*              The length of mac is the caller's request; outside RFC 2104's
*              bounds (longer than the digest, shorter than half of it or than
*              80 bits) it is a program error. Then both digests are brought
*              back to their keyed start for the next message, and the two
*              intermediate digests are wiped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       mac        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if mac is not a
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
void hmac_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *mac)
{
    DSC_IN(mac);
    unsigned int alg = (unsigned int) cr_q(cr_fld(ctx, BLK$K_HMAC, MF_VARS), 0);
    const struct dsc$descriptor_a *idig = cr_fld(ctx, BLK$K_HMAC, MF_IDIG);
    const struct dsc$descriptor_a *odig = cr_fld(ctx, BLK$K_HMAC, MF_ODIG);
    size_t dl = hash_len(alg), n = mac->dsc$w_length;
    struct dsc$descriptor iv, ov;
    struct dsc64$descriptor iv64, m64;
    PROGRAM_ERROR_IF(n > dl || n < 10 || 2 * n < dl, "MAC length outside RFC 2104's bounds for its hash");
    cr_view(&iv, idig, 0, dl);
    hash_end(sub(ctx, MS_INNER), &iv);
    cr_view64(&iv64, idig, 0, dl);
    hash_add(sub(ctx, MS_OUTER), &iv64);
    cr_view(&ov, odig, 0, dl);
    hash_end(sub(ctx, MS_OUTER), &ov);
    /* the leftmost n bytes (RFC 2104, 5) */
    dsc64_of(&m64, mac);
    cr_out(&m64, 0, odig, 0, n);
    /* hash_end has started both digests from nothing; the next message
     * starts from the keyed states instead */
    hash_copy(sub(ctx, MS_INNER), sub(ctx, MS_INNER0));
    hash_copy(sub(ctx, MS_OUTER), sub(ctx, MS_OUTER0));
    cr_wipe(idig);
    cr_wipe(odig);
}

/*
* Function: hmac_free
*
* Description: Ends the MAC ctx: the digests it owns freed (those it has: after
*              a failed hmac_new some may still be empty), then the context
*              wiped, given back to the crypto zone, ctx emptied.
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
void hmac_free(struct dsc$descriptor_a *ctx)
{
    unsigned int i;
    for (i = MS_INNER; i <= MS_OUTER0; i++) {
        if (!cr_ctx_empty(sub(ctx, i))) hash_free(sub(ctx, i));
    }
    cr_ctx_free(ctx, BLK$K_HMAC);
}

/*
* Function: hmac_digest
*
* Description: The MAC of data under alg and key, into mac (hmac_end says what
*              length it may have), in one call, with a context of its own that
*              is freed before it returns. SS$_NORMAL, or the zone's failure -
*              mac is then untouched.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       alg        unsigned int        -               IN
*       key        dsc$descriptor *    const           IN
*       data       dsc64$descriptor *  const           IN
*       mac        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key, data or
*               mac are not a valid descriptor.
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
unsigned int hmac_digest(unsigned int alg, const struct dsc$descriptor *key, const struct dsc64$descriptor *data,
                         struct dsc$descriptor *mac)
{
    DSC_IN(key);
    DSC64_IN(data);
    DSC_IN(mac);
    CR$CONTEXT(m);
    unsigned int st = hmac_new(&m, alg, key);
    if ($VMS_STATUS_SUCCESS(st)) {
        hmac_add(&m, data);
        hmac_end(&m, mac);
        hmac_free(&m);
    }
    return st;
}
