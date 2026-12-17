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
 * kdf.c - HKDF (RFC 5869), PBKDF2 (RFC 8018, 5.2) and the TLS 1.2 PRF
 * (RFC 5246, 5). kdf.h says where each is used.
 *
 * Each derivation runs in a work context of the crypto zone (cr.h) that
 * holds the HMAC under the derivation's key and every intermediate value;
 * it is made at the start of the call and freed - wiped - before the call
 * returns. Its arrays:
 *
 *   KF_SUB  context descriptors: the HMAC (one)
 *   KF_T    bytes: T(i) of HKDF, T_i of PBKDF2, a block of P_hash
 *   KF_U    bytes: U_j of PBKDF2, A(i) of P_hash
 *   KF_PRK  bytes: the PRK of hkdf
 *   KF_CTR  bytes: the counter: one byte (HKDF), INT(i) (PBKDF2)
 *
 * The functions keep only scalars and descriptors on the stack. Output is
 * written block by block into the caller's string at the running offset,
 * each block cut to what is left; cr_out checks every block against the
 * string's length.
 */
#include "kdf.h"
#include "cr_int.h"

#define KF_SUB 1
#define KF_T   2
#define KF_U   3
#define KF_PRK 4
#define KF_CTR 5

static const unsigned int k_kdf_layout[] = {
    DSC$K_DTYPE_DSC, 1, 0,                    /* KF_SUB */
    DSC$K_DTYPE_BU, HASH_MAX, 0,              /* KF_T   */
    DSC$K_DTYPE_BU, HASH_MAX, 0,              /* KF_U   */
    DSC$K_DTYPE_BU, HASH_MAX, 0,              /* KF_PRK */
    DSC$K_DTYPE_BU, 4, 0                      /* KF_CTR */
};
CR$TABLE(k_kdf_lay, DSC$K_DTYPE_LU, 4, k_kdf_layout);

/*
* Function: kdf_new
*
* Description: The work context of one derivation, described into ctx (empty
*              before), with an HMAC of alg under key in it. SS$_NORMAL, or the
*              zone's failure - then nothing is left behind and ctx is empty.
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
static unsigned int kdf_new(struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    unsigned int st = cr_ctx_new(ctx, BLK$K_KDF, &k_kdf_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        st = hmac_new(cr_sub(cr_fld(ctx, BLK$K_KDF, KF_SUB), 0), alg, key);
        if (!$VMS_STATUS_SUCCESS(st)) cr_ctx_free(ctx, BLK$K_KDF);
    }
    return st;
}

/*
* Function: kdf_free
*
* Description: Ends the work context ctx: its HMAC freed, the context wiped and
*              given back to the crypto zone, ctx emptied.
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
static void kdf_free(struct dsc$descriptor_a *ctx)
{
    hmac_free(cr_sub(cr_fld(ctx, BLK$K_KDF, KF_SUB), 0));
    cr_ctx_free(ctx, BLK$K_KDF);
}

/*
* Function: prf
*
* Description: The HMAC of the work context ctx.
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
static const struct dsc$descriptor_a *prf(const struct dsc$descriptor_a *ctx)
{
    return cr_sub(cr_fld(ctx, BLK$K_KDF, KF_SUB), 0);
}

/*
* Function: hkdf_extract
*
* Description: HKDF-Extract (RFC 5869, 2.2): prk = HMAC-Hash(salt, ikm). prk
*              must have the digest's length exactly.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       alg        unsigned int      -               IN
*       salt       dsc$descriptor *  const           IN
*       ikm        dsc$descriptor *  const           IN
*       prk        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if salt, ikm or
*               prk are not a valid descriptor.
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
unsigned int hkdf_extract(unsigned int alg, const struct dsc$descriptor *salt, const struct dsc$descriptor *ikm,
                          struct dsc$descriptor *prk)
{
    DSC_IN(salt);
    DSC_IN(ikm);
    DSC_IN(prk);
    struct dsc64$descriptor v;
    PROGRAM_ERROR_IF(prk->dsc$w_length != hash_len(alg), "PRK string not of the digest's length");
    dsc64_of(&v, ikm);
    return hmac_digest(alg, salt, &v, prk);
}

/*
* Function: expand
*
* Description: HKDF-Expand (RFC 5869, 2.3) with the HMAC of the work context
*              ctx, which is keyed with the PRK: T(i) = HMAC(PRK, T(i-1) | info
*              |
*              i) for i = 1, 2, ..., each written to okm until okm is full. T(0)
*              is empty, so the first round has no T before info.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       info       dsc$descriptor *    const           IN
*       okm        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if info or okm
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
static void expand(const struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *info,
                   struct dsc$descriptor *okm)
{
    DSC_IN(info);
    DSC_IN(okm);
    const struct dsc$descriptor_a *t = cr_fld(ctx, BLK$K_KDF, KF_T);
    const struct dsc$descriptor_a *c = cr_fld(ctx, BLK$K_KDF, KF_CTR);
    size_t dl = hash_len(alg);
    size_t len = okm->dsc$w_length, off = 0, take;
    unsigned int i = 1;
    struct dsc$descriptor tv;
    struct dsc64$descriptor tv64, cv, o64;
    cr_view(&tv, t, 0, dl);
    cr_view64(&tv64, t, 0, dl);
    cr_view64(&cv, c, 0, 1);
    dsc64_of(&o64, okm);
    while (off < len) {
        if (i > 1) hmac_add(prf(ctx), &tv64);
        hmac_add_dx(prf(ctx), info);
        cr_bs(c, 0, i);                          /* at most 255: the callers checked the length */
        hmac_add(prf(ctx), &cv);
        hmac_end(prf(ctx), &tv);
        take = len - off < dl ? len - off : dl;
        cr_out(&o64, off, t, 0, take);
        off += take;
        i++;
    }
}

/*
* Function: hkdf_expand
*
* Description: HKDF-Expand (RFC 5869, 2.3): okm from prk and info. okm may be 1
*              to 255 digests long and prk must be at least one digest long -
*              the RFC's limits; outside them a program error. SS$_NORMAL, or
*              the zone's failure (okm then holds nothing usable).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       alg        unsigned int      -               IN
*       prk        dsc$descriptor *  const           IN
*       info       dsc$descriptor *  const           IN
*       okm        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prk, info or
*               okm are not a valid descriptor.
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
unsigned int hkdf_expand(unsigned int alg, const struct dsc$descriptor *prk, const struct dsc$descriptor *info,
                         struct dsc$descriptor *okm)
{
    DSC_IN(prk);
    DSC_IN(info);
    DSC_IN(okm);
    size_t dl = hash_len(alg);
    CR$CONTEXT(w);
    unsigned int st;
    PROGRAM_ERROR_IF(prk->dsc$w_length < dl, "PRK shorter than the digest (RFC 5869 2.3)");
    PROGRAM_ERROR_IF(okm->dsc$w_length == 0 || okm->dsc$w_length > 255 * dl, "HKDF output length outside 1 .. 255 digests");
    st = kdf_new(&w, alg, prk);
    if ($VMS_STATUS_SUCCESS(st)) {
        expand(&w, alg, info, okm);
        kdf_free(&w);
    }
    return st;
}

/*
* Function: hkdf
*
* Description: HKDF (RFC 5869, 2): Extract into the work context's PRK array,
*              then Expand from it, so that the PRK never leaves the crypto
*              zone. okm as for hkdf_expand. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       alg        unsigned int      -               IN
*       salt       dsc$descriptor *  const           IN
*       ikm        dsc$descriptor *  const           IN
*       info       dsc$descriptor *  const           IN
*       okm        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if salt, ikm,
*               info or okm are not a valid descriptor.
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
unsigned int hkdf(unsigned int alg, const struct dsc$descriptor *salt, const struct dsc$descriptor *ikm,
                  const struct dsc$descriptor *info, struct dsc$descriptor *okm)
{
    DSC_IN(salt);
    DSC_IN(ikm);
    DSC_IN(info);
    DSC_IN(okm);
    size_t dl = hash_len(alg);
    CR$CONTEXT(w);
    CR$CONTEXT(x);
    struct dsc$descriptor pv;
    struct dsc64$descriptor iv;
    unsigned int st;
    PROGRAM_ERROR_IF(okm->dsc$w_length == 0 || okm->dsc$w_length > 255 * dl, "HKDF output length outside 1 .. 255 digests");
    /* Extract: HMAC keyed with the salt, over the IKM, into the PRK array */
    st = kdf_new(&w, alg, salt);
    if ($VMS_STATUS_SUCCESS(st)) {
        dsc64_of(&iv, ikm);
        hmac_add(prf(&w), &iv);
        cr_view(&pv, cr_fld(&w, BLK$K_KDF, KF_PRK), 0, dl);
        hmac_end(prf(&w), &pv);
        /* Expand: a second work context, its HMAC keyed with the PRK */
        st = kdf_new(&x, alg, &pv);
        if ($VMS_STATUS_SUCCESS(st)) {
            expand(&x, alg, info, okm);
            kdf_free(&x);
        }
        kdf_free(&w);
    }
    return st;
}

/*
* Function: pbkdf2_salt2
*
* Description: PBKDF2 (RFC 8018, 5.2) with HMAC-alg as PRF and the salt S =
*              salt1 || salt2, two strings fed to the HMAC one after the other
*              (RFC 8009 puts the enctype's name and a zero byte in front of
*              Kerberos's salt; this way they are never copied together into
*              one buffer, whose length the salt would decide): for each block
*              i of dk, U_1 = PRF(P, S || INT(i)), U_j = PRF(P, U_{j-1}), T_i =
*              U_1 xor ... xor U_c; dk is T_1 || T_2 || ... cut to its length.
*              The HMAC is keyed once with the password and starts every U_j
*              from its keyed state (hmac.c), two compressions per iteration.
*              No iterations, or no output, is a program error. SS$_NORMAL, or
*              the zone's failure.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       alg         unsigned int      -               IN
*       password    dsc$descriptor *  const           IN
*       salt1       dsc$descriptor *  const           IN
*       salt2       dsc$descriptor *  const           IN
*       iterations  unsigned int      -               IN
*       dk          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if password,
*               salt1, salt2 or dk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*   2026-12-17  Bruli       Claude       The salt as two strings, for Kerberos (RFC 8009)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pbkdf2_salt2(unsigned int alg, const struct dsc$descriptor *password, const struct dsc$descriptor *salt1,
                          const struct dsc$descriptor *salt2, unsigned int iterations, struct dsc$descriptor *dk)
{
    DSC_IN(password);
    DSC_IN(salt1);
    DSC_IN(salt2);
    DSC_IN(dk);
    size_t dl = hash_len(alg);
    size_t len = dk->dsc$w_length, off = 0, take, b;
    uint32_t i = 1;
    unsigned int j;
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *t, *u, *c;
    struct dsc$descriptor uv;
    struct dsc64$descriptor uv64, cv, d64;
    unsigned int st;
    PROGRAM_ERROR_IF(iterations == 0, "PBKDF2 with no iterations");
    PROGRAM_ERROR_IF(len == 0, "PBKDF2 asked for no key");
    st = kdf_new(&w, alg, password);
    if ($VMS_STATUS_SUCCESS(st)) {
        t = cr_fld(&w, BLK$K_KDF, KF_T);
        u = cr_fld(&w, BLK$K_KDF, KF_U);
        c = cr_fld(&w, BLK$K_KDF, KF_CTR);
        cr_view(&uv, u, 0, dl);
        cr_view64(&uv64, u, 0, dl);
        cr_view64(&cv, c, 0, 4);
        dsc64_of(&d64, dk);
        while (off < len) {
            /* U_1 = PRF(P, S || INT(i)), INT(i) the block index big-endian */
            hmac_add_dx(prf(&w), salt1);
            hmac_add_dx(prf(&w), salt2);
            cr_sbe32(c, 0, i);
            hmac_add(prf(&w), &cv);
            hmac_end(prf(&w), &uv);
            cr_copy(t, 0, u, 0, dl);
            for (j = 1; j < iterations; j++) {
                hmac_add(prf(&w), &uv64);
                hmac_end(prf(&w), &uv);
                for (b = 0; b < dl; b++) cr_bs(t, b, cr_b(t, b) ^ cr_b(u, b));
            }
            take = len - off < dl ? len - off : dl;
            cr_out(&d64, off, t, 0, take);
            off += take;
            i++;
        }
        kdf_free(&w);
    }
    return st;
}

/*
* Function: pbkdf2
*
* Description: PBKDF2 (RFC 8018, 5.2) with HMAC-alg as PRF: for each block i of
*              dk, U_1 = PRF(P, S || INT(i)), U_j = PRF(P, U_{j-1}), T_i = U_1
*              xor ... xor U_c; dk is T_1 || T_2 || ... cut to its length. The
*              HMAC is keyed once with the password and starts every U_j from
*              its keyed state (hmac.c), two compressions per iteration. No
*              iterations, or no output, is a program error. SS$_NORMAL, or the
*              zone's failure. pbkdf2_salt2 with nothing in front of the salt.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       alg         unsigned int      -               IN
*       password    dsc$descriptor *  const           IN
*       salt        dsc$descriptor *  const           IN
*       iterations  unsigned int      -               IN
*       dk          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if password,
*               salt or dk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors, no structures
*   2026-12-17  Bruli       Claude       Through pbkdf2_salt2
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pbkdf2(unsigned int alg, const struct dsc$descriptor *password, const struct dsc$descriptor *salt,
                    unsigned int iterations, struct dsc$descriptor *dk)
{
    DSC_IN(password);
    DSC_IN(salt);
    DSC_IN(dk);
    static const struct dsc$descriptor k_none = { 0, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) "" };
    return pbkdf2_salt2(alg, password, &k_none, salt, iterations, dk);
}

/*
* Function: tls12_prf
*
* Description: The PRF of TLS 1.2 (RFC 5246, 5): P_hash(secret, label + seed),
*              A(0) = label + seed, A(i) = HMAC(secret, A(i-1)), and the output
*              HMAC(secret, A(1) + label + seed) || HMAC(secret, A(2) + label +
*              seed) || ... cut to out's length. label and seed are never
*              joined in memory: each HMAC takes them one after the other. Only
*              SHA-256 and SHA-384 are TLS 1.2 PRF hashes; another is a program
*              error, as is no output. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       alg        unsigned int      -               IN
*       secret     dsc$descriptor *  const           IN
*       label      dsc$descriptor *  const           IN
*       seed       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if secret,
*               label, seed or out are not a valid descriptor.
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
unsigned int tls12_prf(unsigned int alg, const struct dsc$descriptor *secret, const struct dsc$descriptor *label,
                       const struct dsc$descriptor *seed, struct dsc$descriptor *out)
{
    DSC_IN(secret);
    DSC_IN(label);
    DSC_IN(seed);
    DSC_IN(out);
    size_t dl, len = out->dsc$w_length, off = 0, take;
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *t, *u;
    struct dsc$descriptor uv, tv;
    struct dsc64$descriptor uv64, o64;
    unsigned int st;
    PROGRAM_ERROR_IF(alg != HASH$K_SHA256 && alg != HASH$K_SHA384, "TLS 1.2 PRF with a hash other than SHA-256 or SHA-384");
    PROGRAM_ERROR_IF(len == 0, "TLS 1.2 PRF asked for no output");
    dl = hash_len(alg);
    st = kdf_new(&w, alg, secret);
    if ($VMS_STATUS_SUCCESS(st)) {
        t = cr_fld(&w, BLK$K_KDF, KF_T);
        u = cr_fld(&w, BLK$K_KDF, KF_U);
        cr_view(&uv, u, 0, dl);
        cr_view64(&uv64, u, 0, dl);
        cr_view(&tv, t, 0, dl);
        dsc64_of(&o64, out);
        /* A(1) = HMAC(secret, label + seed) */
        hmac_add_dx(prf(&w), label);
        hmac_add_dx(prf(&w), seed);
        hmac_end(prf(&w), &uv);
        while (off < len) {
            /* a block of output: HMAC(secret, A(i) + label + seed) */
            hmac_add(prf(&w), &uv64);
            hmac_add_dx(prf(&w), label);
            hmac_add_dx(prf(&w), seed);
            hmac_end(prf(&w), &tv);
            take = len - off < dl ? len - off : dl;
            cr_out(&o64, off, t, 0, take);
            off += take;
            /* A(i+1) = HMAC(secret, A(i)) */
            hmac_add(prf(&w), &uv64);
            hmac_end(prf(&w), &uv);
        }
        kdf_free(&w);
    }
    return st;
}
