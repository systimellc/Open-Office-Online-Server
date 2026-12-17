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
 * drbg.c - Hash_DRBG (SP 800-90A Rev. 1, 10.1.1). drbg.h says what it is
 * for and who supplies the entropy.
 *
 * The state is V and C, seedlen bits each (440 for SHA-224, SHA-256,
 * SHA-512/224 and SHA-512/256; 888 for SHA-384 and SHA-512), and the
 * reseed counter. Numbers of seedlen
 * bits are byte strings, big-endian; additions are modulo 2^seedlen, byte
 * by byte from the right with the carry - no branch on their values.
 *
 * The context (cr.h), made by drbg_new and freed - wiped - by drbg_free:
 *
 *   GF_VARS   quadwords: the algorithm, seedlen in bytes, the digest
 *             length, the reseed counter, the reseed interval
 *   GF_SUB    context descriptors: the digest
 *   GF_V, GF_C  bytes: the state
 *   GF_W      bytes: a number to add to V (w, H); the data of Hashgen
 *   GF_T      bytes: Hash_df's output being built
 *   GF_H      bytes: one digest
 *   GF_HEAD   bytes: a byte of domain or counter, and the four bytes of
 *             no_of_bits
 */
#include "drbg.h"
#include "cr_int.h"

#define GF_VARS 1
#define GF_SUB  2
#define GF_V    3
#define GF_C    4
#define GF_W    5
#define GF_T    6
#define GF_H    7
#define GF_HEAD 8

#define GV_ALG  0
#define GV_SEED 1           /* seedlen in bytes: 55 or 111 */
#define GV_OUT  2           /* the digest length */
#define GV_CNT  3           /* the reseed counter */
#define GV_INT  4           /* the reseed interval */

#define SEEDMAX 111

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 5, 0,             /* GF_VARS */
    DSC$K_DTYPE_DSC, 1, 0,            /* GF_SUB  */
    DSC$K_DTYPE_BU, SEEDMAX, 0,       /* GF_V    */
    DSC$K_DTYPE_BU, SEEDMAX, 0,       /* GF_C    */
    DSC$K_DTYPE_BU, SEEDMAX, 0,       /* GF_W    */
    DSC$K_DTYPE_BU, SEEDMAX + 64, 0,  /* GF_T    */
    DSC$K_DTYPE_BU, 64, 0,            /* GF_H    */
    DSC$K_DTYPE_BU, 5, 0              /* GF_HEAD */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/*
* Function: seed_len
*
* Description: seedlen of Hash_DRBG over alg in bytes (SP 800-90A, Table 2):
*              111 (888 bits) for SHA-384 and SHA-512, 55 (440 bits) for the
*              others of the list; an algorithm outside the list is a program
*              error.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t seed_len(unsigned int alg)
{
    PROGRAM_ERROR_IF(alg != HASH$K_SHA224 && alg != HASH$K_SHA256 && alg != HASH$K_SHA384 && alg != HASH$K_SHA512 &&
                         alg != HASH$K_SHA512_224 && alg != HASH$K_SHA512_256,
                     "not a hash function of Hash_DRBG");
    return alg == HASH$K_SHA384 || alg == HASH$K_SHA512 ? 111u : 55u;
}

/*
* Function: drbg_strength
*
* Description: The security strength in bytes (SP 800-90A, Table 2): 24 for
*              SHA-224 and SHA-512/224, 32 for the others.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t drbg_strength(unsigned int alg)
{
    (void) seed_len(alg);
    return alg == HASH$K_SHA224 || alg == HASH$K_SHA512_224 ? 24u : 32u;
}

/*
* Function: fld
*
* Description: The array f (GF_...) of the context ctx.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_DRBG, f);
}

/*
* Function: dig
*
* Description: The digest of the context.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *dig(const struct dsc$descriptor_a *ctx)
{
    return cr_sub(cr_fld(ctx, BLK$K_DRBG, GF_SUB), 0);
}

/*
* Function: gv
*
* Description: Variable v (GV_...) of the context.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t gv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, GF_VARS), v);
}

/*
* Function: add_arr
*
* Description: len bytes of the array a from off added to the digest.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       len        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_arr(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a, size_t off, size_t len)
{
    struct dsc64$descriptor v;
    cr_view64(&v, a, off, len);
    hash_add(dig(ctx), &v);
}

/*
* Function: end_hash
*
* Description: Ends the digest into GF_H.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void end_hash(const struct dsc$descriptor_a *ctx)
{
    struct dsc$descriptor d;
    cr_view(&d, fld(ctx, GF_H), 0, gv(ctx, GV_OUT));
    hash_end(dig(ctx), &d);
}

/*
* Function: add_into
*
* Description: The first n bytes of the array b added to the seedlen-byte
*              number of the array a, modulo 2^seedlen, aligned at the right
*              end (b's last byte to a's last), with the carry; b may be
*              shorter than a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       b          dsc$descriptor_a *  const           IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_into(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a,
                     const struct dsc$descriptor_a *b, size_t n)
{
    size_t sl = gv(ctx, GV_SEED), i;
    uint32_t carry = 0, x;
    for (i = 0; i < sl; i++) {
        x = cr_b(a, sl - 1 - i) + carry + (i < n ? cr_b(b, n - 1 - i) : 0u);
        cr_bs(a, sl - 1 - i, x & 0xFFu);
        carry = x >> 8;
    }
}

/*
* Function: add_num
*
* Description: The number c (up to 64 bits) added to the seedlen-byte number of
*              the array a, modulo 2^seedlen.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       c          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_num(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a, uint64_t c)
{
    size_t sl = gv(ctx, GV_SEED), i;
    uint64_t carry = c, x;
    for (i = 0; i < sl; i++) {
        x = cr_b(a, sl - 1 - i) + (carry & 0xFFu);
        cr_bs(a, sl - 1 - i, x & 0xFFu);
        carry = (carry >> 8) + (x >> 8);
    }
}

/*
* Function: hash_df
*
* Description: Hash_df (SP 800-90A, 10.3.1) into the seedlen bytes of out:
*              Hash(counter || no_of_bits || input) for counter = 1, 2, ...
*              until seedlen bytes, no_of_bits = 8 seedlen as four bytes big-
*              endian. The input is a leading byte when lead is below 256, then
*              the seedlen bytes of the array pre when pre_on is 1, then the
*              strings s1, s2 and s3 (any may be empty).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       lead       uint32_t            -               IN
*       pre_on     int                 -               IN
*       pre        dsc$descriptor_a *  const           IN
*       s1         dsc64$descriptor *  const           IN
*       s2         dsc64$descriptor *  const           IN
*       s3         dsc64$descriptor *  const           IN
*       out        dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s1, s2 or s3
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void hash_df(const struct dsc$descriptor_a *ctx, uint32_t lead, int pre_on, const struct dsc$descriptor_a *pre,
                    const struct dsc64$descriptor *s1, const struct dsc64$descriptor *s2,
                    const struct dsc64$descriptor *s3, const struct dsc$descriptor_a *out)
{
    DSC64_IN(s1);
    DSC64_IN(s2);
    DSC64_IN(s3);
    const struct dsc$descriptor_a *hd = fld(ctx, GF_HEAD), *t = fld(ctx, GF_T);
    size_t sl = gv(ctx, GV_SEED), ol = gv(ctx, GV_OUT), done = 0;
    uint32_t counter = 1;
    cr_sbe32(hd, 1, (uint32_t) (8 * sl));
    while (done < sl) {
        cr_bs(hd, 0, counter);
        add_arr(ctx, hd, 0, 5);
        if (lead < 256) {
            cr_bs(hd, 0, lead);
            add_arr(ctx, hd, 0, 1);
        }
        if (pre_on) add_arr(ctx, pre, 0, sl);
        hash_add(dig(ctx), s1);
        hash_add(dig(ctx), s2);
        hash_add(dig(ctx), s3);
        end_hash(ctx);
        cr_copy(t, done, fld(ctx, GF_H), 0, ol);
        done += ol;
        counter++;
    }
    cr_copy(out, 0, t, 0, sl);
}

/*
* Function: new_c
*
* Description: C = Hash_df(0x00 || V, seedlen) and the reseed counter 1 - the
*              end of instantiate and reseed (SP 800-90A, 10.1.1.2 and
*              10.1.1.3), V just set.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
static void new_c(const struct dsc$descriptor_a *ctx)
{
    struct dsc64$descriptor e;
    cr_view64(&e, fld(ctx, GF_H), 0, 0);
    hash_df(ctx, 0x00, 1, fld(ctx, GF_V), &e, &e, &e, fld(ctx, GF_C));
    cr_qs(fld(ctx, GF_VARS), GV_CNT, 1);
}

/*
* Function: drbg_free
*
* Description: Frees the context ctx, which may be only partly made: its digest
*              if it exists, then the context - wiped, given back, ctx emptied.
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
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
void drbg_free(struct dsc$descriptor_a *ctx)
{
    if (!cr_ctx_empty(dig(ctx))) hash_free(dig(ctx));
    cr_ctx_free(ctx, BLK$K_DRBG);
}

/*
* Function: drbg_new
*
* Description: Instantiate (SP 800-90A, 10.1.1.2): V = Hash_df(entropy || nonce
*              || perso, seedlen), C from V. Entropy shorter than the strength,
*              a nonce shorter than half of it, an interval of 0 or above 2^48
*              and inputs of 2^32 bytes or more are program errors. SS$_NORMAL,
*              or the zone's failure - then ctx is left empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       alg        unsigned int        -               IN
*       entropy    dsc64$descriptor *  const           IN
*       nonce      dsc64$descriptor *  const           IN
*       perso      dsc64$descriptor *  const           IN
*       interval   uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if entropy,
*               nonce or perso are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int drbg_new(struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc64$descriptor *entropy,
                      const struct dsc64$descriptor *nonce, const struct dsc64$descriptor *perso, uint64_t interval)
{
    DSC64_IN(entropy);
    DSC64_IN(nonce);
    DSC64_IN(perso);
    size_t sl = seed_len(alg), strength = drbg_strength(alg);
    unsigned int st;
    PROGRAM_ERROR_IF(cr_dspan(entropy, 0, 0) < strength || cr_dspan(nonce, 0, 0) < strength / 2,
                     "Hash_DRBG entropy or nonce shorter than the security strength asks");
    PROGRAM_ERROR_IF(cr_dspan(entropy, 0, 0) >= 0x100000000ull || cr_dspan(nonce, 0, 0) >= 0x100000000ull ||
                         cr_dspan(perso, 0, 0) >= 0x100000000ull,
                     "Hash_DRBG input of 2^32 bytes or more");
    PROGRAM_ERROR_IF(interval == 0 || interval > DRBG_MAXINTVL, "Hash_DRBG reseed interval outside 1 .. 2^48");
    st = cr_ctx_new(ctx, BLK$K_DRBG, &k_layout_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(fld(ctx, GF_VARS), GV_ALG, alg);
        cr_qs(fld(ctx, GF_VARS), GV_SEED, sl);
        cr_qs(fld(ctx, GF_VARS), GV_OUT, hash_len(alg));
        cr_qs(fld(ctx, GF_VARS), GV_INT, interval);
        st = hash_new(dig(ctx), alg);
        if ($VMS_STATUS_SUCCESS(st)) {
            hash_df(ctx, 256, 0, fld(ctx, GF_V), entropy, nonce, perso, fld(ctx, GF_V));
            new_c(ctx);
        } else {
            drbg_free(ctx);
        }
    }
    return st;
}

/*
* Function: drbg_reseed
*
* Description: Reseed (SP 800-90A, 10.1.1.3): V = Hash_df(0x01 || V || entropy
*              || addin, seedlen), C from V, the counter back to 1. Entropy
*              shorter than the strength and inputs of 2^32 bytes or more are
*              program errors.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       entropy    dsc64$descriptor *  const           IN
*       addin      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if entropy or
*               addin are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
void drbg_reseed(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *entropy,
                 const struct dsc64$descriptor *addin)
{
    DSC64_IN(entropy);
    DSC64_IN(addin);
    struct dsc64$descriptor e;
    PROGRAM_ERROR_IF(cr_dspan(entropy, 0, 0) < drbg_strength((unsigned int) gv(ctx, GV_ALG)),
                     "Hash_DRBG reseed entropy shorter than the security strength");
    PROGRAM_ERROR_IF(cr_dspan(entropy, 0, 0) >= 0x100000000ull || cr_dspan(addin, 0, 0) >= 0x100000000ull,
                     "Hash_DRBG input of 2^32 bytes or more");
    cr_view64(&e, fld(ctx, GF_H), 0, 0);
    hash_df(ctx, 0x01, 1, fld(ctx, GF_V), entropy, addin, &e, fld(ctx, GF_W));
    cr_copy(fld(ctx, GF_V), 0, fld(ctx, GF_W), 0, gv(ctx, GV_SEED));
    new_c(ctx);
}

/*
* Function: drbg_generate
*
* Description: Generate (SP 800-90A, 10.1.1.4): CR$_RESEED, out untouched, once
*              the counter has passed the interval. Otherwise: with addin, w =
*              Hash(0x02 || V || addin) and V += w; Hashgen - Hash(data), data
*              = V, V + 1, ... - into out; H = Hash(0x03 || V); V += H + C +
*              counter; counter + 1. A request of 0 or more than 65536 bytes,
*              and addin of 2^32 bytes or more, are program errors. SS$_NORMAL.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*       addin      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or addin
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: Hash_DRBG (SP 800-90A)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int drbg_generate(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out,
                           const struct dsc64$descriptor *addin)
{
    DSC64_IN(out);
    DSC64_IN(addin);
    const struct dsc$descriptor_a *v = fld(ctx, GF_V), *w = fld(ctx, GF_W), *h = fld(ctx, GF_H), *hd = fld(ctx, GF_HEAD);
    uint64_t n = cr_dspan(out, 0, 0), done = 0, take;
    size_t sl = gv(ctx, GV_SEED), ol = gv(ctx, GV_OUT);
    unsigned int st = SS$_NORMAL;
    PROGRAM_ERROR_IF(n == 0 || n > DRBG_MAXREQ, "Hash_DRBG request of 0 or more than 65536 bytes");
    PROGRAM_ERROR_IF(cr_dspan(addin, 0, 0) >= 0x100000000ull, "Hash_DRBG input of 2^32 bytes or more");
    if (gv(ctx, GV_CNT) > gv(ctx, GV_INT)) st = CR$_RESEED;
    if (st == SS$_NORMAL) {
        if (cr_dspan(addin, 0, 0) > 0) {
            cr_bs(hd, 0, 0x02);
            add_arr(ctx, hd, 0, 1);
            add_arr(ctx, v, 0, sl);
            hash_add(dig(ctx), addin);
            end_hash(ctx);
            add_into(ctx, v, h, ol);
        }
        cr_copy(w, 0, v, 0, sl);
        while (done < n) {
            add_arr(ctx, w, 0, sl);
            end_hash(ctx);
            take = n - done < ol ? n - done : ol;
            cr_out(out, done, h, 0, take);
            done += take;
            add_num(ctx, w, 1);
        }
        cr_bs(hd, 0, 0x03);
        add_arr(ctx, hd, 0, 1);
        add_arr(ctx, v, 0, sl);
        end_hash(ctx);
        add_into(ctx, v, h, ol);
        add_into(ctx, v, fld(ctx, GF_C), sl);
        add_num(ctx, v, gv(ctx, GV_CNT));
        cr_qs(fld(ctx, GF_VARS), GV_CNT, gv(ctx, GV_CNT) + 1);
        cr_wipe(w);
        cr_wipe(h);
    }
    return st;
}
