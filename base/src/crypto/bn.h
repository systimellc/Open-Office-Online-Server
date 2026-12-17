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
 * bn.h - numbers modulo m in constant time: the arithmetic under RSA (and,
 * next, under the elliptic curves).
 *
 * A context holds one odd modulus m of at most 8192 bits and a number of
 * registers - numbers below m, named by small integers the caller chooses
 * (0 .. nregs - 1). Numbers come in and go out as big-endian byte strings,
 * the form PKCS #1 and X.509 have them in (I2OSP, OS2IP: RFC 8017, 4).
 * Every register holds its number in normal form; the Montgomery form the
 * multiplications work in stays inside bn.c.
 *
 * Constant time. No branch and no memory index depends on the value of a
 * number: the limbs are added, multiplied and subtracted in full, a
 * comparison or a choice is a mask (behind cr_barrier), an exponent is
 * read four bits at a time at public positions and its window chosen from
 * the table by reading every entry. What the time does depend on is
 * public: the modulus's length, the input's length, the exponent's length
 * in bits as the caller gives it (for a private exponent: the length of
 * the modulus it works under, never the exponent's own). ct_test.c checks
 * it under Valgrind.
 *
 * Program errors: a register outside 0 .. nregs - 1, nregs outside 1 ..
 * 16, an output string not of the modulus's length, an input longer than
 * bn_load_lt takes, a context bn_new did not fill. The one data error is a
 * modulus that cannot be one - even, below 3, longer than 8192 bits:
 * CR$_BADKEY, since it comes with a key.
 */
#ifndef BASE_BN_H
#define BASE_BN_H

#include "cr.h"

#define BN_MAXBITS  8192
#define BN_MAXBYTES (BN_MAXBITS / 8)
#define BN_MAXREGS  16

/* A context for the modulus m (big-endian; leading zero bytes allowed)
 * with nregs registers, all zero, described into ctx, which must be empty
 * (CR$CONTEXT): SS$_NORMAL; CR$_BADKEY for an m that is even, below 3 or
 * longer than 8192 bits; or the zone's failure - ctx then left empty. */
unsigned int bn_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *m, unsigned int nregs);

/* the modulus's length in bits, and in bytes (the length of bn_store's
 * output) */
unsigned int bn_bits(const struct dsc$descriptor_a *ctx);
size_t bn_bytes(const struct dsc$descriptor_a *ctx);

/* register r = x mod m, x of any length (reduced bit by bit, in constant
 * time; slower than bn_load_lt, for a number that may exceed m) */
void bn_load(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *x);

/* register r = x as it is, x of at most bn_bytes bytes: 1 if x is below m,
 * 0 if not - then r holds x, which is not a number modulo m and must not
 * be used */
int bn_load_lt(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *x);

/* register r into out, big-endian, exactly bn_bytes bytes */
void bn_store(const struct dsc$descriptor_a *ctx, unsigned int r, const struct dsc64$descriptor *out);

/* register r = v (a small number below m) */
void bn_set(const struct dsc$descriptor_a *ctx, unsigned int r, uint32_t v);

/* d = a; d = a + b, a - b, a * b (mod m); d may be a or b */
void bn_copy(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a);
void bn_add(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b);
void bn_sub(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b);
void bn_mul(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, unsigned int b);

/* d = a ^ e (mod m), e big-endian of which the low ebits bits count (1 ..
 * 8 * its length); d may be a */
void bn_exp(const struct dsc$descriptor_a *ctx, unsigned int d, unsigned int a, const struct dsc64$descriptor *e,
            unsigned int ebits);

/* 1 if a and b are equal, 1 if a is zero - in constant time */
int bn_eq(const struct dsc$descriptor_a *ctx, unsigned int a, unsigned int b);
int bn_is_zero(const struct dsc$descriptor_a *ctx, unsigned int a);

/* wipes every number, gives the context back, empties ctx */
void bn_free(struct dsc$descriptor_a *ctx);

#endif
