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
 * rsa.h - RSA (RFC 8017, PKCS #1 v2.2): what certificates, S/MIME and TLS
 * still need of it. Signatures RSASSA-PKCS1-v1_5 and RSASSA-PSS (the CA
 * world signs with the first; S/MIME and TLS 1.3 sign with the second),
 * encryption RSAES-OAEP and RSAES-PKCS1-v1_5 - the last because S/MIME
 * mail is mostly encrypted with it and must be read.
 *
 * Keys. A public key is n and e; a private key adds d and the CRT parts p,
 * q, dp, dq, qinv as PKCS #1's RSAPrivateKey carries them (two primes; a
 * key of more primes is refused by the parser). Each comes as a big-endian
 * byte string, leading zero bytes allowed (DER's INTEGER has them). n has
 * 1024 to 8192 bits: below 1024 a key is not taken at all; that a new
 * signature or a new encryption needs 2048 bits at least is the protocol
 * code's rule - an old key must still open old mail. A private key is
 * checked when it is made: the lengths of p and q add up to n's; p q = n;
 * qinv q = 1 (mod p); p and q are primes as far as Fermat's inverse of a
 * random number tells; and the private operation on a random number,
 * through dp and dq, comes back by e. A key whose parts do not fit
 * together is CR$_BADKEY. d is used only for the implicit rejection below
 * (its key is a hash of d) and is not checked: a wrong d still makes a
 * secret, fixed key of it. p may be the smaller prime.
 *
 * The private operation. The input is blinded (RFC 8017, 5.1.2, note; and
 * draft-irtf-cfrg-rsa-guidance, 6.3): multiplied by r^e, the result by
 * r^-1, with r from the seed rsa_private_new is given; after each use both
 * factors are squared, so that no pair is used twice. The exponentiation
 * is in constant time (bn.h) on top of that. After the operation the
 * result is raised to e and compared with the input: a mismatch means a
 * fault in the machine (the Bellcore attack turns one faulty CRT signature
 * into the factors of n) and ends the process - the result is never given
 * out. A private key context is for one thread at a time: its blinding
 * factors change with every operation.
 *
 * Decryption. RSAES-OAEP's errors are one: CR$_DECRYPT, whatever failed,
 * found in constant time (Manger's attack lives on telling them apart).
 * RSAES-PKCS1-v1_5 decryption never fails for a ciphertext of the right
 * length below n: a ciphertext whose padding is wrong decrypts to a
 * pseudorandom message of a pseudorandom length, made from a hash of d and
 * the ciphertext - the implicit rejection of draft-irtf-cfrg-rsa-guidance
 * (7.2), the same as OpenSSL, NSS and tlslite-ng have, so that Bleichenbacher's
 * oracle finds nothing to ask: the caller cannot tell, and need not, and
 * the content decryption that follows fails as with a wrong key.
 * Decryption writes the message to the front of out, which must have room
 * for the longest message the key can carry, and zeroes the rest - all of
 * out on any failure; rsa_out_len tells the message's length (0 after a
 * failure).
 *
 * Hashes. PKCS #1 v1.5 signatures: SHA-1, SHA-224, SHA-256, SHA-384,
 * SHA-512, SHA-512/224, SHA-512/256 (HASH$K_) and SHA3-224 .. SHA3-512
 * (SHA3$K_); the caller hashes the message, the digest is signed. PSS and
 * OAEP: the hash and MGF1's hash from HASH$K_SHA1 .. HASH$K_SHA512_256.
 * Randomness - PSS's salt, OAEP's seed, PKCS #1 v1.5's padding seed, the
 * blinding seed - comes from the caller (its DRBG, entropyd): this library
 * draws none of its own.
 *
 * Program errors: a hash this file does not take; a digest of another
 * length than its hash's; a signature or ciphertext output not of the
 * modulus's length; a message too long for the key; a PSS salt, an OAEP
 * hash, a key too short for each other; an OAEP seed not of the hash's
 * length, a padding or blinding seed shorter than 32 bytes; an output
 * with less room than the longest message; a private operation on a
 * public key; a fault (above); a context these calls did not make. Data
 * errors: CR$_BADKEY for a key that is no RSA key or whose parts do not
 * fit; CR$_BADSIG for a signature that does not verify, malformed ones and
 * ones of another length included; CR$_BADLEN for a ciphertext of another
 * length than the modulus's; CR$_DECRYPT for a ciphertext not below n, or
 * an OAEP ciphertext that does not decrypt.
 */
#ifndef BASE_RSA_H
#define BASE_RSA_H

#include "cr.h"
#include "hash.h"
#include "sha3.h"

#define RSA_MINBITS  1024
#define RSA_MAXBITS  8192
#define RSA_MAXBYTES (RSA_MAXBITS / 8)
#define RSA_MINSEED  32       /* bytes of a padding or blinding seed */

/* A public key, described into ctx (empty before, CR$CONTEXT): SS$_NORMAL;
 * CR$_BADKEY for an n that is even or of a length outside 1024 .. 8192
 * bits, an e that is even, below 3 or not below n; or the zone's
 * failure. ctx is left empty on any failure. */
unsigned int rsa_public_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                            const struct dsc64$descriptor *e);

/* A private key (above), blinded from seed (at least 32 random bytes):
 * SS$_NORMAL, CR$_BADKEY, or the zone's failure; ctx left empty on any
 * failure. */
unsigned int rsa_private_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                             const struct dsc64$descriptor *e, const struct dsc64$descriptor *d,
                             const struct dsc64$descriptor *p, const struct dsc64$descriptor *q,
                             const struct dsc64$descriptor *dp, const struct dsc64$descriptor *dq,
                             const struct dsc64$descriptor *qinv, const struct dsc64$descriptor *seed);

/* the modulus's length in bytes (k: the length of signatures and
 * ciphertexts) and in bits */
size_t rsa_len(const struct dsc$descriptor_a *ctx);
unsigned int rsa_bits(const struct dsc$descriptor_a *ctx);

/* RSASSA-PKCS1-v1_5 (8.2): the signature of digest (of hash alg) into sig
 * (k bytes); its check. */
unsigned int rsa_pkcs1_sign(const struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *digest,
                            const struct dsc64$descriptor *sig);
unsigned int rsa_pkcs1_verify(const struct dsc$descriptor_a *ctx, unsigned int alg,
                              const struct dsc$descriptor *digest, const struct dsc64$descriptor *sig);

/* RSASSA-PSS (8.1) with MGF1 of mgf: the signature of digest with salt
 * (its length is sLen) into sig; the check with the salt length slen the
 * signature's parameters name. */
unsigned int rsa_pss_sign(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                          const struct dsc$descriptor *digest, const struct dsc64$descriptor *salt,
                          const struct dsc64$descriptor *sig);
unsigned int rsa_pss_verify(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                            const struct dsc$descriptor *digest, size_t slen, const struct dsc64$descriptor *sig);

/* RSAES-OAEP (7.1) with MGF1 of mgf and label: msg encrypted with seed
 * (the hash's length) into ct (k bytes); ct decrypted into out. */
unsigned int rsa_oaep_encrypt(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                              const struct dsc64$descriptor *label, const struct dsc64$descriptor *seed,
                              const struct dsc64$descriptor *msg, const struct dsc64$descriptor *ct);
unsigned int rsa_oaep_decrypt(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                              const struct dsc64$descriptor *label, const struct dsc64$descriptor *ct,
                              const struct dsc64$descriptor *out);

/* RSAES-PKCS1-v1_5 (7.2): msg encrypted into ct, the padding's nonzero
 * bytes from seed; ct decrypted into out with implicit rejection. */
unsigned int rsa_pkcs1_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *seed,
                               const struct dsc64$descriptor *msg, const struct dsc64$descriptor *ct);
unsigned int rsa_pkcs1_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                               const struct dsc64$descriptor *out);

/* the length of the message the last decryption wrote */
size_t rsa_out_len(const struct dsc$descriptor_a *ctx);

/* wipes the key, its numbers and its work arrays, gives the context back,
 * empties ctx */
void rsa_free(struct dsc$descriptor_a *ctx);

#endif
