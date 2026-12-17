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
 * kdf.h - key derivation: HKDF (RFC 5869), PBKDF2 (RFC 8018, section 5.2)
 * and the PRF of TLS 1.2 (RFC 5246, section 5), all built on HMAC.
 *
 * Where the client needs them: HKDF for the key schedule of TLS 1.3
 * (RFC 8446, section 7.1, through HKDF-Expand-Label on top of hkdf_expand)
 * and for Jet Black's keys; PBKDF2 for PKCS#12 files (RFC 7292 with PBES2,
 * RFC 8018) and the password-wrapped cache key; the TLS 1.2 PRF for the
 * master secret, the key block and the Finished messages of TLS 1.2.
 *
 * Every routine writes the key material into a writable string whose
 * length says how much is wanted, and returns SS$_NORMAL or the crypto
 * zone's failure (no memory for the work block; the output is then
 * incomplete and must not be used). Lengths outside what the standards
 * define - more than 255 digests of HKDF output, a PRK shorter than the
 * digest, no iterations, nothing asked for - are program errors.
 *
 * Inputs from outside are checked by their parsers before they come here:
 * an iteration count read from a PKCS#12 file can be anything a sender
 * wrote, and a count that would keep the client busy for hours is a data
 * error there (threat model, T02), not a reason for this routine to refuse.
 */
#ifndef BASE_KDF_H
#define BASE_KDF_H

#include "hmac.h"

/* HKDF-Extract: prk = HMAC-Hash(salt, ikm); prk has exactly the digest's
 * length. An empty salt is the same as no salt (RFC 5869 2.2: HashLen zero
 * bytes, which HMAC pads to the same K0). */
unsigned int hkdf_extract(unsigned int alg, const struct dsc$descriptor *salt, const struct dsc$descriptor *ikm,
                          struct dsc$descriptor *prk);

/* HKDF-Expand: okm (1 to 255 digests long) from prk (at least a digest
 * long) and info */
unsigned int hkdf_expand(unsigned int alg, const struct dsc$descriptor *prk, const struct dsc$descriptor *info,
                         struct dsc$descriptor *okm);

/* HKDF: Extract, then Expand, the PRK only in the work block */
unsigned int hkdf(unsigned int alg, const struct dsc$descriptor *salt, const struct dsc$descriptor *ikm,
                  const struct dsc$descriptor *info, struct dsc$descriptor *okm);

/* PBKDF2 with HMAC-alg as PRF: dk from password, salt and the iteration
 * count (at least 1) */
unsigned int pbkdf2(unsigned int alg, const struct dsc$descriptor *password, const struct dsc$descriptor *salt,
                    unsigned int iterations, struct dsc$descriptor *dk);

/* PRF(secret, label, seed) of TLS 1.2 = P_hash(secret, label + seed), hash
 * HASH$K_SHA256 (RFC 5246) or HASH$K_SHA384 (the SHA-384 suites, RFC 5289) */
unsigned int tls12_prf(unsigned int alg, const struct dsc$descriptor *secret, const struct dsc$descriptor *label,
                       const struct dsc$descriptor *seed, struct dsc$descriptor *out);

#endif
