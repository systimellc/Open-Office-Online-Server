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
 * hash.h - message digests: MD4, MD5, SHA-1, SHA-224, SHA-256, SHA-384,
 * SHA-512, SHA-512/224 and SHA-512/256, behind one interface.
 *
 * Which algorithm for what. The mail client speaks protocols that fixed
 * their algorithms long ago, so the old ones are here - for those
 * protocols and nothing else:
 *
 *   MD4      the NT hash of a password (MS-NLMP 3.3.1), which NTLMv2 keys
 *            HMAC-MD5 with. Broken for collisions and preimages; here only
 *            because NTLM defines its key that way.
 *   MD5      HMAC-MD5 of NTLMv2 (MS-NLMP 3.3.2), CRAM-MD5 and APOP where a
 *            server offers nothing better. Broken for collisions; HMAC-MD5
 *            is not, which is why NTLMv2 still stands.
 *   SHA-1    certificate fingerprints, signatures on old certificates and
 *            S/MIME messages that must still be checked, PKCS#12 files of
 *            older exporters, HMAC-SHA1 of Kerberos (RFC 3962). Broken for
 *            collisions: never for a new signature.
 *   SHA-224, SHA-256, SHA-384, SHA-512
 *            everything new: TLS 1.2 and 1.3, certificates, CMS, PBKDF2,
 *            HKDF, Jet Black's keys; the SHA-2 sets of SLH-DSA (FIPS 205).
 *   SHA-512/224, SHA-512/256
 *            two of the pre-hash functions FIPS 204 and FIPS 205 allow for
 *            HashML-DSA and HashSLH-DSA (SHA-512 from other initial values,
 *            cut short).
 *
 * One interface for all of them, because the protocols choose the
 * algorithm at run time (a certificate names its signature hash, a TLS
 * cipher suite its PRF hash, a CMS message its digest algorithm): the
 * caller passes the HASH$K_ id it found and does not branch on it.
 *
 * Program errors and data errors (the base's README; README of the WOPI
 * server, coding standard 15). Everything this interface can be given
 * wrongly is a fault of the calling code, not of its input, and ends the
 * process with a report: an algorithm id that is not one of the list, a
 * context descriptor that hash_new did not fill (or that hash_free has
 * emptied), a digest string of the wrong length, an invalid descriptor.
 * The one condition returned is the zone's: no memory for a new context. A digest has
 * no data error: any byte string has one. Mapping an algorithm identifier
 * read from a certificate or a message onto a HASH$K_ id - where an
 * unknown one IS a data error - is the parser's job, which returns a
 * status for it before it calls here.
 *
 * Timing. Every operation on the data is an addition, a rotation or a
 * boolean operation on words; the tables are indexed by the round number,
 * never by data. How long a digest takes depends on the length of the
 * input and nothing else, so hashing a secret (a password, a key in HMAC)
 * shows nothing of it in time (threat model, T17).
 */
#ifndef BASE_HASH_H
#define BASE_HASH_H

#include <stddef.h>
#include <stdint.h>

#include "dsc.h"
#include "cr.h"

/* the algorithms; never 0, so a zeroed field names none */
enum {
    HASH$K_MD4 = 1,
    HASH$K_MD5,
    HASH$K_SHA1,
    HASH$K_SHA224,
    HASH$K_SHA256,
    HASH$K_SHA384,
    HASH$K_SHA512,
    HASH$K_SHA512_224,
    HASH$K_SHA512_256
};

#define HASH_MAX       64    /* the longest digest: SHA-512                 */
#define HASH_BLOCK_MAX 128   /* the longest block: SHA-384 and SHA-512      */

/* the digest length and the block length of an algorithm, in bytes */
size_t hash_len(unsigned int alg);
size_t hash_block_len(unsigned int alg);

/* A new digest of alg, described into the context descriptor ctx, which
 * must be empty (CR$CONTEXT): SS$_NORMAL, or the zone's failure
 * (LIB$_INSVIRMEM) with ctx left empty. */
unsigned int hash_new(struct dsc$descriptor_a *ctx, unsigned int alg);

/* adds data (any length) to the digest; hash_add_dx for a string */
void hash_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data);
void hash_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s);

/* Finishes the digest and stores it into digest, which must be a writable
 * string (class D, or a view of a buffer) of exactly hash_len bytes. The
 * context starts again, empty, for the next message. */
void hash_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *digest);

/* wipes the digest, gives it back to the crypto zone, empties ctx */
void hash_free(struct dsc$descriptor_a *ctx);

/* the digest of data in one call: SS$_NORMAL, or the zone's failure */
unsigned int hash_digest(unsigned int alg, const struct dsc64$descriptor *data, struct dsc$descriptor *digest);

#endif
