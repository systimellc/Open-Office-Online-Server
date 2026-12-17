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
 * aes.h - the AES block cipher (FIPS 197), encryption and decryption, with
 * 128-, 192- and 256-bit keys, in constant time.
 *
 * Why no tables. The usual fast AES looks up its S-box (or four combined
 * tables of 1 KB each) with an index made of key and data bytes. Which
 * cache lines those lookups touch depends on the key, and the time they
 * take shows it: key recovery by cache timing has been shown across
 * processes and over a network. Here nothing is looked up by a secret: the
 * S-box is computed as FIPS 197, 5.1.1 defines it - the multiplicative
 * inverse in GF(2^8), then an affine map - with boolean operations only,
 * the same ones whatever the bytes are (threat model, T17).
 *
 * How. The state is "bitsliced": eight 64-bit words, word j holding bit j
 * of 64 bytes - four blocks of 16 at once. One AND of two words is 64 bit
 * multiplications in parallel, so the inverse of all 64 bytes costs four
 * multiplications and seven squarings in GF(2^8), done on the eight words.
 * ShiftRows and MixColumns become shifts and masks of those words. aes.c
 * shows each step next to its definition in FIPS 197.
 *
 * Decryption (FIPS 197, 5.3) is for CBC and CTS (cbc.h), which S/MIME and
 * Kerberos use; GCM needs none, as it runs the forward cipher both ways
 * (SP 800-38D). The inverse S-box is computed the same way as the S-box -
 * the inverse affine map, then the inverse in GF(2^8) - and InvMixColumns
 * is MixColumns after one more multiplication, so decryption looks nothing
 * up either.
 *
 * Where the processor has AES instructions (cr.h), they encrypt and decrypt
 * instead of the bitsliced code, from the same key schedule; the bitsliced
 * code stays as the reference they are tested against and as the fallback.
 *
 * Program errors: a key of another length than 16, 24 or 32 bytes, a block
 * of another length than 16, a context descriptor aes_new did not fill. AES
 * has no data error.
 */
#ifndef BASE_AES_H
#define BASE_AES_H

#include <stdint.h>

#include "dsc.h"
#include "cr.h"

#define AES_BLOCK 16          /* bytes of a block                              */
#define AES_BATCH 4           /* blocks encrypted together (64 bytes: 64 lanes) */

/* A new key of 16, 24 or 32 bytes, described into ctx, which must be empty
 * (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left empty. */
unsigned int aes_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key);

/* encrypts one block: in and out are 16 bytes (they may be the same string) */
void aes_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *in, struct dsc$descriptor *out);

/* decrypts one block: in and out are 16 bytes (they may be the same string) */
void aes_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *in, struct dsc$descriptor *out);

/* wipes the key, gives it back to the crypto zone, empties ctx */
void aes_free(struct dsc$descriptor_a *ctx);

#endif
