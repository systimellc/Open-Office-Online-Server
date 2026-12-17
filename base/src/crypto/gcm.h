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
 * gcm.h - AES-GCM (NIST SP 800-38D): authenticated encryption, as TLS 1.2
 * and 1.3 (RFC 5288, RFC 8446), S/MIME AuthEnvelopedData (RFC 5084) and
 * Jet Black's pages use it.
 *
 * One call per message, on purpose. A streaming decryption hands out
 * plaintext before the tag at the end has been checked, and a caller that
 * acts on it - shows it, parses it, writes it - acts on what an attacker
 * may have chosen; that is how EFAIL read encrypted mail (threat model,
 * T22). gcm_open checks the tag over the whole ciphertext first, and only
 * when it matches does it decrypt; when it does not, the output string is
 * zeroed and CR$_BADTAG returned - not one byte of unauthenticated
 * plaintext exists.
 *
 * Program errors: an IV of length 0, a tag length outside 12 .. 16 bytes
 * (SP 800-38D, 5.2.1.2), output not of the input's length, input and
 * output overlapping without being the same string (cr_dinplace), AAD
 * overlapping the output, a message longer than GCM allows (2^32 - 2
 * blocks), a context descriptor gcm_new did not fill. The one data error is
 * a tag that does not match: CR$_BADTAG.
 *
 * An IV must never be used twice under one key: GCM then gives away the
 * authentication key and the xor of the two plaintexts. The caller derives
 * it as its protocol says (TLS: the record sequence number), which this
 * interface cannot check.
 *
 * Timing: GHASH multiplies with shifts and masks only, no table indexed by
 * data (aes.h says why tables leak), or with the processor's carry-less
 * multiplication (PCLMULQDQ), which takes the same time for all operands;
 * the tag is compared in constant time (cr_eq_ct).
 */
#ifndef BASE_GCM_H
#define BASE_GCM_H

#include "aes.h"

/* A new GCM key of 16, 24 or 32 bytes, described into ctx, which must be
 * empty (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left
 * empty. */
unsigned int gcm_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key);

/* Encrypts pt into ct (the same length) under iv, authenticating aad as
 * well, and writes the tag (12 to 16 bytes, as long as the string). */
void gcm_seal(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv, const struct dsc64$descriptor *aad,
              const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct, struct dsc$descriptor *tag);

/* Checks tag over iv, aad and ct; if it matches, decrypts ct into pt (the
 * same length) and returns SS$_NORMAL; if not, zeroes pt and returns
 * CR$_BADTAG. */
unsigned int gcm_open(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                      const struct dsc64$descriptor *aad, const struct dsc64$descriptor *ct,
                      const struct dsc$descriptor *tag, const struct dsc64$descriptor *pt);

/* wipes the key (and its AES key), gives both back, empties ctx */
void gcm_free(struct dsc$descriptor_a *ctx);

#endif
