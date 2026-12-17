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
 * lms.h - LMS and HSS (RFC 8554, NIST SP 800-208): the Leighton-Micali
 * hash-based signatures, a single tree (LMS) and the hierarchy of trees
 * (HSS). Stateful: every one-time key may sign once, so the private key
 * carries a counter that each signature advances.
 *
 * What they are for: long-lived signatures whose security rests on the hash
 * function alone - firmware and software images, root keys - where a
 * signer that can keep a counter is the price for small and fast
 * verification. SP 800-208 asks that keys be made and used to sign only
 * inside hardware modules that keep the counter; verification may run
 * anywhere. This module signs as well, for tests, for programs outside
 * that rule, and for signers that keep the counter themselves.
 *
 * The types (RFC 8554, SP 800-208 section 4), each a typecode of the
 * standard:
 *   LM-OTS  LMOTS$K_<hash>_N<n>_W<w>: SHA-256 (n 32), SHA-256/192 (the first
 *           24 bytes of SHA-256), SHAKE256 with 32 or 24 bytes; w 1, 2, 4
 *           or 8 - the larger, the shorter the signature and the slower;
 *   LMS     LMS$K_<hash>_M<m>_H<h>: the same hashes, a tree of 2^h one-time
 *           keys, h 5, 10, 15, 20 or 25.
 * A tree's LMS and LM-OTS types use the same hash and length, and every
 * level of an HSS key the hash of level 0 (SP 800-208, section 4); a key
 * or signature whose types do not is not accepted (below).
 *
 * HSS: L trees (1 to 8), each but the last signing the public key of the
 * one below; 2^(h_0 + ... + h_(L-1)) signatures in all. The public key and
 * signature of HSS with L = 1 are those of LMS behind four bytes (L, and
 * the number of signed public keys, 0): an LMS key pair is made with
 * hss_keygen and one level, and its public key and signatures are the HSS
 * ones without their first four bytes.
 *
 * The types of a key are given as an array of longwords (DSC$K_DTYPE_LU),
 * two per level from the top: the LMS type, then the LM-OTS type. All
 * levels of a key use the same hash and length, as the lower trees' seeds
 * are derived from the upper ones (below).
 *
 * The private key (this module's own format; RFC 8554 has none):
 *   counter   8 bytes, big-endian: the number of the next signature
 *   L         4 bytes, big-endian
 *   types     8 L bytes: the LMS and LM-OTS type of each level, 4 bytes
 *             each, big-endian
 *   SEED      n bytes: the top tree's secret seed
 *   I         16 bytes: the top tree's identifier
 * The one-time keys come from SEED (RFC 8554, Appendix A); the seed and
 * identifier of a lower tree from those of the one above and the leaf that
 * signs it, as the reference implementation of RFC 8554's authors derives
 * them (SEED' = H(I || q || 0xFFFE || 0xFF || SEED), I' the first 16 bytes
 * of H(I || q || 0xFFFF || 0xFF || SEED)); the randomiser C of each
 * one-time signature likewise (H(I || q || 0xFFFD || 0xFF || SEED)) - the
 * published test vectors of SP 800-208's parameter sets use the same
 * derivation, so the signatures can be checked byte for byte.
 *
 * Keeping the counter is the caller's: hss_sign advances it in sk before
 * it makes the signature - and on the last one-time key wipes SEED from sk
 * too - and the program must have stored the new sk where a crash cannot
 * undo it before it releases the signature. Two
 * signatures under one counter value reveal enough of a one-time key to
 * forge.
 *
 * Errors. Verification answers SS$_NORMAL or CR$_BADSIG - a signature of
 * the wrong length, of types that do not match the key's or of a lower
 * level of another hash included; a
 * public key that is malformed (wrong length, unknown types, types of two
 * hashes, L outside 1 .. 8) is CR$_BADKEY. hss_sign answers CR$_KEYUSED
 * when the counter has reached the number of signatures, CR$_BADKEY for a
 * private key that is not well formed - both read from the program's store.
 * Program errors: types, seed and signature strings of another length than
 * the types give, types that are not of the standard or that mix hashes.
 *
 * Signatures are passed with 64-bit descriptors: an HSS signature of eight
 * levels can be longer than the 65535 bytes of a 32-bit one.
 *
 * Cost: signing computes, on each level, the tree whose leaf signs - 2^h
 * one-time public keys, no traversal state kept between calls. That suits
 * the hierarchies SP 800-208 has in mind (trees of height 5 to 15 below
 * each other); a single tree of height 20 or 25 takes minutes to hours per
 * signature, as its key generation does. Verification is a few thousand
 * hash calls for any height.
 */
#ifndef BASE_LMS_H
#define BASE_LMS_H

#include "dsc.h"
#include "cr.h"

/* the LM-OTS types (typecodes of RFC 8554 and SP 800-208) */
enum {
    LMOTS$K_SHA256_N32_W1 = 1,
    LMOTS$K_SHA256_N32_W2,
    LMOTS$K_SHA256_N32_W4,
    LMOTS$K_SHA256_N32_W8,
    LMOTS$K_SHA256_N24_W1,
    LMOTS$K_SHA256_N24_W2,
    LMOTS$K_SHA256_N24_W4,
    LMOTS$K_SHA256_N24_W8,
    LMOTS$K_SHAKE_N32_W1,
    LMOTS$K_SHAKE_N32_W2,
    LMOTS$K_SHAKE_N32_W4,
    LMOTS$K_SHAKE_N32_W8,
    LMOTS$K_SHAKE_N24_W1,
    LMOTS$K_SHAKE_N24_W2,
    LMOTS$K_SHAKE_N24_W4,
    LMOTS$K_SHAKE_N24_W8
};

/* the LMS types */
enum {
    LMS$K_SHA256_M32_H5 = 5,
    LMS$K_SHA256_M32_H10,
    LMS$K_SHA256_M32_H15,
    LMS$K_SHA256_M32_H20,
    LMS$K_SHA256_M32_H25,
    LMS$K_SHA256_M24_H5,
    LMS$K_SHA256_M24_H10,
    LMS$K_SHA256_M24_H15,
    LMS$K_SHA256_M24_H20,
    LMS$K_SHA256_M24_H25,
    LMS$K_SHAKE_M32_H5,
    LMS$K_SHAKE_M32_H10,
    LMS$K_SHAKE_M32_H15,
    LMS$K_SHAKE_M32_H20,
    LMS$K_SHAKE_M32_H25,
    LMS$K_SHAKE_M24_H5,
    LMS$K_SHAKE_M24_H10,
    LMS$K_SHAKE_M24_H15,
    LMS$K_SHAKE_M24_H20,
    LMS$K_SHAKE_M24_H25
};

#define HSS_LMAX 8

/* the lengths of the public key, private key and signature of a key of
 * the types in types (two longwords per level, see above) */
size_t hss_pk_len(const struct dsc$descriptor_a *types);
size_t hss_sk_len(const struct dsc$descriptor_a *types);
size_t hss_sig_len(const struct dsc$descriptor_a *types);

/* A key pair of the types from seed = SEED || I (n + 16 bytes, random),
 * the counter 0. SS$_NORMAL, or the crypto zone's failure. */
unsigned int hss_keygen(const struct dsc$descriptor_a *types, const struct dsc$descriptor *seed,
                        struct dsc$descriptor *pk, struct dsc$descriptor *sk);

/* The signature of msg under sk into sig, sk's counter advanced first (see
 * above). SS$_NORMAL, CR$_KEYUSED, CR$_BADKEY, or the zone's failure. */
unsigned int hss_sign(struct dsc$descriptor *sk, const struct dsc64$descriptor *msg, struct dsc64$descriptor *sig);

/* HSS and LMS verification: SS$_NORMAL, CR$_BADSIG, CR$_BADKEY, or the
 * zone's failure */
unsigned int hss_verify(const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                        const struct dsc64$descriptor *sig);
unsigned int lms_verify(const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                        const struct dsc64$descriptor *sig);

#endif
