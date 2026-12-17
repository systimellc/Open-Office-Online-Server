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
 * drbg.h - Hash_DRBG (NIST SP 800-90A Rev. 1, 10.1.1): the deterministic
 * random bit generator the entropy daemon serves from, and that a program
 * runs on the seed material the daemon gives it.
 *
 * A DRBG turns a seed of full entropy into as many random bytes as asked,
 * each output unpredictable without the internal state V and C; reseeding
 * mixes fresh entropy in, and after it an attacker who knew the state
 * before learns nothing of what follows (backtracking and prediction
 * resistance, SP 800-90A 8.8). Hash_DRBG rather than HMAC_DRBG or CTR_DRBG:
 * it needs only a hash function, which this library has, and SHA-512 gives
 * it the highest security strength SP 800-90A defines (256 bits).
 *
 * The hash functions: SHA-224, SHA-256, SHA-384, SHA-512, SHA-512/224 and
 * SHA-512/256 (SP 800-90A Table 2; SHA-1 is not offered). Security
 * strength: 192 bits for SHA-224 and SHA-512/224, 256 for the others.
 *
 * Who supplies what (threat model, T18): the entropy input, of at least the
 * security strength, and the nonce, of at least half of it, come from the
 * caller's entropy source - the entropy daemon, or for the daemon itself
 * its conditioned noise. The personalization string and the additional
 * input are optional and need no entropy (a host name, a time, a process
 * id: they separate instances).
 *
 * Prediction resistance (SP 800-90A 9.3.1) is the caller's: drbg_reseed
 * with fresh entropy before each drbg_generate. The daemon does that for
 * every request it serves.
 *
 * Errors. drbg_generate answers CR$_RESEED once the reseed interval given
 * at drbg_new is used up: no output, the caller reseeds - an exhausted
 * state is a condition of the data the DRBG has served, not a fault of the
 * code. Program errors: an algorithm not in the list, entropy or nonce
 * shorter than the strength asks, a reseed interval of 0 or above 2^48, a
 * request of more than 65536 bytes (2^19 bits, SP 800-90A Table 2), inputs
 * longer than 2^32 - 1 bytes.
 *
 * The state lives in the crypto zone like every context (cr.h) and is
 * wiped by drbg_free.
 */
#ifndef BASE_DRBG_H
#define BASE_DRBG_H

#include "dsc.h"
#include "cr.h"
#include "hash.h"

#define DRBG_MAXREQ   65536u                 /* bytes per drbg_generate */
#define DRBG_MAXINTVL 0x1000000000000ull     /* 2^48 generate calls between reseeds */

/* the security strength of Hash_DRBG over alg, in bytes (24 or 32) */
size_t drbg_strength(unsigned int alg);

/* Instantiate (SP 800-90A 10.1.1.2) into ctx, which must be empty:
 * entropy of at least the strength, nonce of at least half of it, perso
 * any length (may be empty); interval: generate calls allowed between
 * reseeds. SS$_NORMAL, or the zone's failure with ctx left empty. */
unsigned int drbg_new(struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc64$descriptor *entropy,
                      const struct dsc64$descriptor *nonce, const struct dsc64$descriptor *perso, uint64_t interval);

/* Reseed (10.1.1.3) with entropy (at least the strength) and additional
 * input (may be empty). */
void drbg_reseed(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *entropy,
                 const struct dsc64$descriptor *addin);

/* Generate (10.1.1.4) out's length of bytes (1 to DRBG_MAXREQ) with
 * additional input addin (may be empty): SS$_NORMAL, or CR$_RESEED with out
 * untouched. */
unsigned int drbg_generate(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out,
                           const struct dsc64$descriptor *addin);

/* wipes the state, gives it back to the crypto zone, empties ctx */
void drbg_free(struct dsc$descriptor_a *ctx);

#endif
