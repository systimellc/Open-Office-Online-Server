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
 * sha3.h - SHA-3 (FIPS 202): the hash functions SHA3-224, SHA3-256,
 * SHA3-384 and SHA3-512, and the extendable-output functions SHAKE128 and
 * SHAKE256, all on the permutation Keccak-f[1600].
 *
 * Where they are needed: ML-KEM (FIPS 203) and ML-DSA (FIPS 204) are built
 * on SHA3-256, SHA3-512, SHAKE128 and SHAKE256; the SHAKE sets of SLH-DSA
 * (FIPS 205) on SHAKE256; HashML-DSA and HashSLH-DSA accept the SHA-3
 * functions as pre-hash. They are a hash family in their own right as well.
 *
 * A sponge (FIPS 202, 4): the state is 1600 bits, 25 lanes of 64 bits.
 * Absorbing xors the message into the first "rate" bytes of the state and
 * applies the permutation each time those are full; the end pads the
 * message (a domain byte, zeros, a final bit) and the output is squeezed
 * from the same rate bytes, one permutation per block. SHA-3 squeezes a
 * fixed length; SHAKE squeezes as much as is asked for, in as many calls as
 * the caller likes - each call continues where the last stopped.
 *
 * In this library's model (cr.h): a context is two arrays in the crypto
 * zone - the variables and the 25 lanes - described into the caller's
 * context descriptor; messages come in and digests go out as descriptors.
 *
 * Program errors: an algorithm that is not one of the six, a SHA-3 digest
 * string of another length than the function's, sha3_end on SHAKE or
 * sha3_squeeze on SHA-3, adding message after squeezing has begun (a
 * sponge cannot absorb again without starting over: sha3_reset), a context
 * descriptor sha3_new did not fill. SHA-3 has no data error.
 *
 * Timing: Keccak is xors, ANDs, NOTs and fixed rotations on the 25 lanes;
 * nothing depends on the data but the data itself.
 */
#ifndef BASE_SHA3_H
#define BASE_SHA3_H

#include <stddef.h>
#include <stdint.h>

#include "dsc.h"
#include "cr.h"

/* the functions; numbered apart from hash.h's HASH$K_ ids, so that one
 * number names a pre-hash function of either family (mldsa.h, slhdsa.h) */
enum {
    SHA3$K_224 = 32,
    SHA3$K_256,
    SHA3$K_384,
    SHA3$K_512,
    SHA3$K_SHAKE128,
    SHA3$K_SHAKE256
};

#define SHA3_STATE 200     /* bytes of the Keccak state */

/* the digest length of a SHA-3 function (28 .. 64), 0 for SHAKE (any) */
size_t sha3_len(unsigned int alg);

/* A new sponge of alg, described into ctx, which must be empty
 * (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left empty. */
unsigned int sha3_new(struct dsc$descriptor_a *ctx, unsigned int alg);

/* absorbs data (any length); sha3_add_dx for a string */
void sha3_add(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data);
void sha3_add_dx(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *s);

/* SHA-3: the digest into digest (exactly the function's length), then the
 * sponge starts the next message */
void sha3_end(const struct dsc$descriptor_a *ctx, struct dsc$descriptor *digest);

/* SHAKE: the next out-length bytes of output; the first call ends the
 * message */
void sha3_squeeze(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out);

/* starts a new message: the state wiped */
void sha3_reset(const struct dsc$descriptor_a *ctx);

/* wipes the sponge, gives it back, empties ctx */
void sha3_free(struct dsc$descriptor_a *ctx);

/* the digest (SHA-3: the function's length; SHAKE: out's length) of data in
 * one call: SS$_NORMAL, or the zone's failure (out untouched) */
unsigned int sha3_digest(unsigned int alg, const struct dsc64$descriptor *data, const struct dsc64$descriptor *out);

#endif
