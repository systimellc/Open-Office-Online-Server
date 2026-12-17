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
 * chacha.h - ChaCha20 and Poly1305 (RFC 8439): the authenticated encryption
 * AEAD_CHACHA20_POLY1305, which TLS 1.2 and 1.3 offer beside AES-GCM (RFC
 * 7905, RFC 8446) and which a server picks when the client says it has no
 * AES instructions; and the two parts on their own, ChaCha20 (2.4) and
 * Poly1305 (2.5), for the test vectors and for protocols that use them
 * apart.
 *
 * One call per message, as AES-GCM (gcm.h says why): chacha_open checks
 * the tag over the whole ciphertext first and decrypts only when it
 * matches; when it does not, the output is zeroed and CR$_BADTAG returned.
 *
 * A nonce must never be used twice under one key: ChaCha20 then gives the
 * xor of the two plaintexts, and the Poly1305 keys of the two messages are
 * the same, which lets an attacker forge tags. The caller derives it as its
 * protocol says (TLS: the record sequence number xored into the static IV),
 * which this interface cannot check.
 *
 * Timing: ChaCha20 is additions, rotations and exclusive ors of 32-bit
 * words, Poly1305 multiplications of 26-bit limbs into 64-bit products and
 * masks; nothing branches on or indexes by key or data, and the tag is
 * compared in constant time (cr_eq_ct). There is no processor-specific
 * path: the portable code is fast enough for a mail client.
 *
 * Program errors: a key of another length than 32 bytes, a nonce of another
 * length than 12, a tag string of another length than 16, output not of the
 * input's length, input and output overlapping without being the same
 * string (cr_dinplace), additional data overlapping the output, a message
 * longer than the 32-bit block counter reaches (ChaCha20 from counter c:
 * (2^32 - c) blocks of 64 bytes; the AEAD starts at 1), a context
 * chacha_new did not fill. The one data error is a tag that does not match:
 * CR$_BADTAG.
 */
#ifndef BASE_CHACHA_H
#define BASE_CHACHA_H

#include "cr.h"

#define CHACHA_KEY   32       /* bytes of a key */
#define CHACHA_NONCE 12       /* bytes of a nonce */
#define CHACHA_TAG   16       /* bytes of a Poly1305 tag */

/* A new ChaCha20 key (32 bytes), described into ctx, which must be empty
 * (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left empty. */
unsigned int chacha_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key);

/* AEAD_CHACHA20_POLY1305 (RFC 8439, 2.8): encrypts pt into ct (the same
 * length, the same string or apart) under nonce, authenticating aad as
 * well, and writes the 16-byte tag. */
void chacha_seal(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce,
                 const struct dsc64$descriptor *aad, const struct dsc64$descriptor *pt,
                 const struct dsc64$descriptor *ct, struct dsc$descriptor *tag);

/* Checks tag over nonce, aad and ct; if it matches, decrypts ct into pt
 * (the same length, the same string or apart) and returns SS$_NORMAL; if
 * not, zeroes pt and returns CR$_BADTAG. */
unsigned int chacha_open(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce,
                         const struct dsc64$descriptor *aad, const struct dsc64$descriptor *ct,
                         const struct dsc$descriptor *tag, const struct dsc64$descriptor *pt);

/* ChaCha20 alone (RFC 8439, 2.4): in xored with the key stream of nonce
 * from block counter on, into out (the same length, the same string or
 * apart). */
void chacha_xor(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *nonce, uint32_t counter,
                const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);

/* wipes the key and the work arrays, gives the context back, empties ctx */
void chacha_free(struct dsc$descriptor_a *ctx);

/* Poly1305 alone (RFC 8439, 2.5): the 16-byte tag of msg under the
 * one-time key (32 bytes: r, then s): SS$_NORMAL, or the zone's failure
 * (tag then not written). A Poly1305 key must never authenticate two
 * messages. */
unsigned int poly1305_mac(const struct dsc$descriptor *key, const struct dsc64$descriptor *msg,
                          struct dsc$descriptor *tag);

#endif
