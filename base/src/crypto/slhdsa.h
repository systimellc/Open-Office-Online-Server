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
 * slhdsa.h - SLH-DSA (FIPS 205), the stateless hash-based digital signature
 * algorithm, in all twelve parameter sets: SHA2 and SHAKE, security
 * categories 1, 3 and 5, each small ("s": short signatures, slow signing)
 * and fast ("f").
 *
 * Why a second signature scheme next to ML-DSA: its security rests on the
 * hash function alone - nothing about lattices - so it stands if ML-DSA
 * should fall (NIST keeps it for that). Its price is size and time:
 *
 *                         n   public key   signature
 *   SLH-DSA-*-128s / f   16       32        7856 / 17088
 *   SLH-DSA-*-192s / f   24       48       16224 / 35664
 *   SLH-DSA-*-256s / f   32       64       29792 / 49856
 *
 * (the private key is 4 n bytes). Signing an "s" set takes seconds, an "f"
 * set a fraction; verification is fast for all.
 *
 * Randomness from the caller (threat model, T18): the 3 n bytes SK.seed ||
 * SK.prf || PK.seed of key generation (FIPS 205, 10.1), and addrnd, n bytes
 * for the hedged variant of signing or an empty string for the
 * deterministic one, which uses PK.seed in its place (10.2.1).
 *
 * Messages, as in mldsa.h: pure SLH-DSA signs M' = 0 || |ctx| || ctx || M,
 * HashSLH-DSA M' = 1 || |ctx| || ctx || OID(PH) || PH(M), PH one of the
 * twelve functions FIPS 205 allows (10.2.2). The internal functions take M'
 * as the caller has formed it - for protocols that define their own
 * encoding, and for the validation vectors.
 *
 * Errors. Verification answers SS$_NORMAL or CR$_BADSIG (a signature of
 * the wrong length included); a public key of the wrong length is
 * CR$_BADKEY. Program errors: a parameter set that is not one of the
 * twelve, a ctx longer than 255 bytes, a pre-hash that is not allowed, an
 * addrnd of another length than 0 or n, key, seed or signature strings of
 * other lengths than the set's.
 *
 * Timing: the private seeds go only through the hash functions; which
 * chains and tree nodes are computed depends on the message digest, which
 * is public.
 */
#ifndef BASE_SLHDSA_H
#define BASE_SLHDSA_H

#include "dsc.h"
#include "cr.h"

/* the parameter sets, in the order of FIPS 205, Table 2 */
enum {
    SLHDSA$K_SHA2_128S = 1,
    SLHDSA$K_SHAKE_128S,
    SLHDSA$K_SHA2_128F,
    SLHDSA$K_SHAKE_128F,
    SLHDSA$K_SHA2_192S,
    SLHDSA$K_SHAKE_192S,
    SLHDSA$K_SHA2_192F,
    SLHDSA$K_SHAKE_192F,
    SLHDSA$K_SHA2_256S,
    SLHDSA$K_SHAKE_256S,
    SLHDSA$K_SHA2_256F,
    SLHDSA$K_SHAKE_256F
};

#define SLHDSA_CTXMAX 255

/* n, and the lengths of the set's public key (2 n), private key (4 n) and
 * signature */
size_t slhdsa_n(unsigned int param);
size_t slhdsa_pk_len(unsigned int param);
size_t slhdsa_sk_len(unsigned int param);
size_t slhdsa_sig_len(unsigned int param);

/* A key pair of param from seed = SK.seed || SK.prf || PK.seed (3 n
 * bytes). SS$_NORMAL, or the crypto zone's failure. */
unsigned int slhdsa_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                           struct dsc$descriptor *sk);

/* slh_sign: the signature of msg under sk and ctx into sig; addrnd n bytes
 * (hedged) or empty (deterministic). SS$_NORMAL, or the zone's failure. */
unsigned int slhdsa_sign(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                         const struct dsc$descriptor *ctx, const struct dsc$descriptor *addrnd,
                         struct dsc$descriptor *sig);

/* slh_verify: SS$_NORMAL, CR$_BADSIG, CR$_BADKEY, or the zone's failure */
unsigned int slhdsa_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                           const struct dsc$descriptor *ctx, const struct dsc$descriptor *sig);

/* hash_slh_sign and hash_slh_verify with the pre-hash function ph */
unsigned int slhdsa_sign_prehash(unsigned int param, const struct dsc$descriptor *sk,
                                 const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                 const struct dsc$descriptor *addrnd, struct dsc$descriptor *sig);
unsigned int slhdsa_verify_prehash(unsigned int param, const struct dsc$descriptor *pk,
                                   const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx,
                                   unsigned int ph, const struct dsc$descriptor *sig);

/* slh_sign_internal and slh_verify_internal on M' as the caller formed it */
unsigned int slhdsa_sign_internal(unsigned int param, const struct dsc$descriptor *sk,
                                  const struct dsc64$descriptor *mprime, const struct dsc$descriptor *addrnd,
                                  struct dsc$descriptor *sig);
unsigned int slhdsa_verify_internal(unsigned int param, const struct dsc$descriptor *pk,
                                    const struct dsc64$descriptor *mprime, const struct dsc$descriptor *sig);

#endif
