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
 * mldsa.h - ML-DSA (FIPS 204), the module-lattice digital signature
 * algorithm, in its three parameter sets ML-DSA-44, ML-DSA-65 and
 * ML-DSA-87: key generation, signing and verification, pure and with a
 * pre-hash (HashML-DSA), and with the message representative mu computed
 * outside (FIPS 204, 6.2).
 *
 *                  (k, l)   public key   private key   signature   category
 *   ML-DSA-44      (4, 4)      1312         2560          2420          2
 *   ML-DSA-65      (6, 5)      1952         4032          3309          3
 *   ML-DSA-87      (8, 7)      2592         4896          4627          5
 *
 * Where it is used: certificates and CRLs (RFC 9881), CMS signatures for
 * S/MIME, TLS 1.3 authentication; with this library's other projects,
 * wherever a signature must outlast a quantum computer.
 *
 * Randomness comes from the caller (threat model, T18): the 32-byte seed
 * xi of key generation - also the compact form in which to keep a private
 * key, since key generation from it is deterministic - and the 32 bytes
 * rnd of signing. FIPS 204 recommends the "hedged" variant, rnd fresh from
 * the random generator; 32 zero bytes give the deterministic variant
 * (3.4). Either way the signature verifies the same.
 *
 * The context string ctx (0 to 255 bytes) binds a signature to an
 * application: a signature made with one ctx does not verify with another.
 * Pure ML-DSA signs M' = 0 || |ctx| || ctx || M; HashML-DSA signs M' = 1 ||
 * |ctx| || ctx || OID(PH) || PH(M) with PH one of the twelve functions of
 * FIPS 204, 5.4 (HASH$K_SHA224 .. HASH$K_SHA512_256, SHA3$K_224 ..
 * SHA3$K_SHAKE256). With mldsa_sign_mu the caller has computed mu = H(H(pk)
 * || M', 64) itself - in another module, or over a message streamed past
 * it - and passes the 64 bytes.
 *
 * Errors. Verification answers SS$_NORMAL or CR$_BADSIG; a malformed
 * signature - wrong length, a hint out of order or beyond its bound - is a
 * signature that does not verify. A public key of the wrong length is
 * CR$_BADKEY. Program errors: a parameter set that is not one of the
 * three, a ctx longer than 255 bytes, a pre-hash that is not allowed,
 * strings of other lengths than the set's (seed, rnd, keys, signature
 * output, mu). Signing has no data error: it fails only when the crypto
 * zone has no memory. A private key that was changed signs garbage; FIPS
 * 204 defines no check of it.
 *
 * Timing: arithmetic on the private key and the mask y has no branch and
 * no index that depends on it: reductions modulo q by folding 2^23 = 8191,
 * the rounding functions (Power2Round, Decompose) by multiplication and
 * masks. What leaks is what FIPS 204 accepts: how many times the signing
 * loop rejected a candidate, which says nothing of the key.
 */
#ifndef BASE_MLDSA_H
#define BASE_MLDSA_H

#include "dsc.h"
#include "cr.h"

/* the parameter sets */
#define MLDSA$K_44   44
#define MLDSA$K_65   65
#define MLDSA$K_87   87

#define MLDSA_SEED   32     /* bytes of xi                    */
#define MLDSA_RND    32     /* bytes of signing randomness    */
#define MLDSA_MU     64     /* bytes of mu                    */
#define MLDSA_CTXMAX 255    /* the longest context string     */

/* the lengths of the set's public key, private key and signature */
size_t mldsa_pk_len(unsigned int param);
size_t mldsa_sk_len(unsigned int param);
size_t mldsa_sig_len(unsigned int param);

/* A key pair of param from xi (32 bytes): pk and sk of the set's lengths.
 * SS$_NORMAL, or the crypto zone's failure. */
unsigned int mldsa_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                          struct dsc$descriptor *sk);

/* ML-DSA.Sign: the signature of msg under sk and ctx, with rnd (32 bytes),
 * into sig (the set's length). SS$_NORMAL, or the zone's failure. */
unsigned int mldsa_sign(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                        const struct dsc$descriptor *ctx, const struct dsc$descriptor *rnd, struct dsc$descriptor *sig);

/* ML-DSA.Verify: SS$_NORMAL, CR$_BADSIG, CR$_BADKEY, or the zone's
 * failure */
unsigned int mldsa_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                          const struct dsc$descriptor *ctx, const struct dsc$descriptor *sig);

/* HashML-DSA.Sign and .Verify with the pre-hash function ph */
unsigned int mldsa_sign_prehash(unsigned int param, const struct dsc$descriptor *sk,
                                const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                const struct dsc$descriptor *rnd, struct dsc$descriptor *sig);
unsigned int mldsa_verify_prehash(unsigned int param, const struct dsc$descriptor *pk,
                                  const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                  const struct dsc$descriptor *sig);

/* Sign and verify with mu (64 bytes) computed by the caller */
unsigned int mldsa_sign_mu(unsigned int param, const struct dsc$descriptor *sk, const struct dsc$descriptor *mu,
                           const struct dsc$descriptor *rnd, struct dsc$descriptor *sig);
unsigned int mldsa_verify_mu(unsigned int param, const struct dsc$descriptor *pk, const struct dsc$descriptor *mu,
                             const struct dsc$descriptor *sig);

#endif
