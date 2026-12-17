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
 * hmac.h - HMAC (RFC 2104, FIPS 198-1) over any algorithm of hash.h.
 *
 * Where the client needs it: HMAC-MD5 of NTLMv2 (MS-NLMP 3.3.2), the
 * HMAC-SHA1 and HMAC-SHA384 checksums of Kerberos (RFC 3962, RFC 8009),
 * the TLS 1.2 PRF and the HKDF of TLS 1.3 (RFC 5246, RFC 8446), PBKDF2 of
 * PKCS#12 (RFC 8018), CRAM-MD5 (RFC 2195), and Jet Black's key derivation.
 *
 * A truncated MAC is allowed, because Kerberos sends HMAC-SHA1-96 and
 * HMAC-SHA384-192: the leftmost bytes, as RFC 2104 section 5 says, and not
 * fewer than half the digest nor fewer than 80 bits - the bounds that
 * section gives. A shorter request is a program error.
 *
 * A MAC is compared with dsc_eq_ct (dsc.h), in constant time, never with
 * STR$COMPARE_EQL: a comparison that stops at the first differing byte
 * tells an attacker, by its time, how many leading bytes of a forged MAC
 * were right (threat model, T17).
 */
#ifndef BASE_HMAC_H
#define BASE_HMAC_H

#include "hash.h"

/* A new MAC of alg under key (any length; longer than a block: hashed
 * first, RFC 2104 section 2), described into ctx, which must be empty
 * (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left empty. The
 * key is not kept. */
unsigned int hmac_new(struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *key);

/* adds data to the message; hmac_add_dx for a string */
void hmac_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data);
void hmac_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s);

/* Finishes the MAC into mac, a writable string whose length says how many
 * bytes are wanted: the digest length, or a truncation within RFC 2104's
 * bounds (see above). The context then starts the next message under the
 * same key. */
void hmac_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *mac);

/* wipes the MAC (and the digests it owns), gives it back, empties ctx */
void hmac_free(struct dsc$descriptor_a *ctx);

/* the MAC of data under alg and key in one call: SS$_NORMAL, or the zone's
 * failure (mac untouched) */
unsigned int hmac_digest(unsigned int alg, const struct dsc$descriptor *key, const struct dsc64$descriptor *data,
                         struct dsc$descriptor *mac);

#endif
