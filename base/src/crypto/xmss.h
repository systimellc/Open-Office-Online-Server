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
 * xmss.h - XMSS and XMSS^MT (RFC 8391, NIST SP 800-208): the eXtended
 * Merkle Signature Scheme, a single tree and the multi-tree variant.
 * Stateful, as LMS (lms.h): each one-time key signs once, and the private
 * key carries the index of the next one.
 *
 * What for, and the SP 800-208 rule that keys be made and used only in
 * hardware modules that keep the index: as lms.h says. LMS is the simpler
 * of the two and the one most protocols name; XMSS is here for those that
 * name it, and for keys that were made elsewhere.
 *
 * Parameter sets: all of RFC 8391 (SHA-256 and SHAKE128 with n 32, SHA-512
 * and SHAKE256 with n 64) and the additions of SP 800-208 (SHA-256/192 -
 * SHA-256 cut to 24 bytes - and SHAKE256 with n 32 and 24); SP 800-208
 * approves only SHA-256, SHA-256/192 and SHAKE256 with n 32 and 24, which
 * a program that follows it chooses. XMSS$K_<hash>_<h>_<bits>: a tree of
 * height h (10, 16, 20); XMSSMT$K_<hash>_<h>_<d>_<bits>: d layers of trees
 * of height h / d. The value of an XMSS set is its OID (RFC 8391, 5.3 and
 * IANA); an XMSS^MT set's is 0x100 plus its OID, so the two lists, whose
 * OIDs overlap, do not collide.
 *
 * Formats:
 *   public key   OID (4 bytes, big-endian) || root || PUB_SEED - RFC 8391;
 *   signature    idx || r || one WOTS+ signature and authentication path
 *                per layer - RFC 8391; idx 4 bytes for XMSS, ceil(h / 8)
 *                for XMSS^MT;
 *   private key  OID || idx || SK_SEED || SK_PRF || root || PUB_SEED - the
 *                layout of the reference implementation of RFC 8391's
 *                authors; idx as in the signature, the index of the next
 *                one-time key.
 * The WOTS+ private keys come from SK_SEED by PRF_keygen as SP 800-208
 * (section 5) prescribes - which the reference implementation does too; keys of
 * implementations that derive them in the older way verify all the same,
 * but cannot be loaded to sign.
 *
 * The caller's randomness (threat model, T18): the 3 n bytes SK_SEED ||
 * SK_PRF || PUB_SEED of key generation. Signing is deterministic: r =
 * PRF(SK_PRF, idx).
 *
 * Keeping the index is the caller's: xmss_sign advances it in sk before it
 * makes the signature, and on the last one-time key wipes SK_SEED and
 * SK_PRF from sk too. The program must store the new sk where a crash
 * cannot undo it before it releases the signature.
 *
 * Errors. Verification answers SS$_NORMAL or CR$_BADSIG (a signature of
 * the wrong length or with an index beyond the tree included); a public key
 * of the wrong length or of another OID than param's is CR$_BADKEY.
 * xmss_sign answers CR$_KEYUSED when the index has passed the last
 * one-time key, CR$_BADKEY for a private key of another OID. Program
 * errors: a param that is none of the sets, seed, key or signature strings
 * of other lengths than param gives.
 *
 * Cost: as lms.h says, no traversal state between calls: signing computes
 * the tree of each layer anew - 2^(h/d) WOTS+ keys per layer, which suits
 * heights to about 16 per layer.
 */
#ifndef BASE_XMSS_H
#define BASE_XMSS_H

#include "dsc.h"
#include "cr.h"

/* the parameter sets */
enum {
    XMSS$K_SHA2_10_256 = 0x001,
    XMSS$K_SHA2_16_256 = 0x002,
    XMSS$K_SHA2_20_256 = 0x003,
    XMSS$K_SHA2_10_512 = 0x004,
    XMSS$K_SHA2_16_512 = 0x005,
    XMSS$K_SHA2_20_512 = 0x006,
    XMSS$K_SHAKE_10_256 = 0x007,
    XMSS$K_SHAKE_16_256 = 0x008,
    XMSS$K_SHAKE_20_256 = 0x009,
    XMSS$K_SHAKE_10_512 = 0x00a,
    XMSS$K_SHAKE_16_512 = 0x00b,
    XMSS$K_SHAKE_20_512 = 0x00c,
    XMSS$K_SHA2_10_192 = 0x00d,
    XMSS$K_SHA2_16_192 = 0x00e,
    XMSS$K_SHA2_20_192 = 0x00f,
    XMSS$K_SHAKE256_10_256 = 0x010,
    XMSS$K_SHAKE256_16_256 = 0x011,
    XMSS$K_SHAKE256_20_256 = 0x012,
    XMSS$K_SHAKE256_10_192 = 0x013,
    XMSS$K_SHAKE256_16_192 = 0x014,
    XMSS$K_SHAKE256_20_192 = 0x015,
    XMSSMT$K_SHA2_20_2_256 = 0x101,
    XMSSMT$K_SHA2_20_4_256 = 0x102,
    XMSSMT$K_SHA2_40_2_256 = 0x103,
    XMSSMT$K_SHA2_40_4_256 = 0x104,
    XMSSMT$K_SHA2_40_8_256 = 0x105,
    XMSSMT$K_SHA2_60_3_256 = 0x106,
    XMSSMT$K_SHA2_60_6_256 = 0x107,
    XMSSMT$K_SHA2_60_12_256 = 0x108,
    XMSSMT$K_SHA2_20_2_512 = 0x109,
    XMSSMT$K_SHA2_20_4_512 = 0x10a,
    XMSSMT$K_SHA2_40_2_512 = 0x10b,
    XMSSMT$K_SHA2_40_4_512 = 0x10c,
    XMSSMT$K_SHA2_40_8_512 = 0x10d,
    XMSSMT$K_SHA2_60_3_512 = 0x10e,
    XMSSMT$K_SHA2_60_6_512 = 0x10f,
    XMSSMT$K_SHA2_60_12_512 = 0x110,
    XMSSMT$K_SHAKE_20_2_256 = 0x111,
    XMSSMT$K_SHAKE_20_4_256 = 0x112,
    XMSSMT$K_SHAKE_40_2_256 = 0x113,
    XMSSMT$K_SHAKE_40_4_256 = 0x114,
    XMSSMT$K_SHAKE_40_8_256 = 0x115,
    XMSSMT$K_SHAKE_60_3_256 = 0x116,
    XMSSMT$K_SHAKE_60_6_256 = 0x117,
    XMSSMT$K_SHAKE_60_12_256 = 0x118,
    XMSSMT$K_SHAKE_20_2_512 = 0x119,
    XMSSMT$K_SHAKE_20_4_512 = 0x11a,
    XMSSMT$K_SHAKE_40_2_512 = 0x11b,
    XMSSMT$K_SHAKE_40_4_512 = 0x11c,
    XMSSMT$K_SHAKE_40_8_512 = 0x11d,
    XMSSMT$K_SHAKE_60_3_512 = 0x11e,
    XMSSMT$K_SHAKE_60_6_512 = 0x11f,
    XMSSMT$K_SHAKE_60_12_512 = 0x120,
    XMSSMT$K_SHA2_20_2_192 = 0x121,
    XMSSMT$K_SHA2_20_4_192 = 0x122,
    XMSSMT$K_SHA2_40_2_192 = 0x123,
    XMSSMT$K_SHA2_40_4_192 = 0x124,
    XMSSMT$K_SHA2_40_8_192 = 0x125,
    XMSSMT$K_SHA2_60_3_192 = 0x126,
    XMSSMT$K_SHA2_60_6_192 = 0x127,
    XMSSMT$K_SHA2_60_12_192 = 0x128,
    XMSSMT$K_SHAKE256_20_2_256 = 0x129,
    XMSSMT$K_SHAKE256_20_4_256 = 0x12a,
    XMSSMT$K_SHAKE256_40_2_256 = 0x12b,
    XMSSMT$K_SHAKE256_40_4_256 = 0x12c,
    XMSSMT$K_SHAKE256_40_8_256 = 0x12d,
    XMSSMT$K_SHAKE256_60_3_256 = 0x12e,
    XMSSMT$K_SHAKE256_60_6_256 = 0x12f,
    XMSSMT$K_SHAKE256_60_12_256 = 0x130,
    XMSSMT$K_SHAKE256_20_2_192 = 0x131,
    XMSSMT$K_SHAKE256_20_4_192 = 0x132,
    XMSSMT$K_SHAKE256_40_2_192 = 0x133,
    XMSSMT$K_SHAKE256_40_4_192 = 0x134,
    XMSSMT$K_SHAKE256_40_8_192 = 0x135,
    XMSSMT$K_SHAKE256_60_3_192 = 0x136,
    XMSSMT$K_SHAKE256_60_6_192 = 0x137,
    XMSSMT$K_SHAKE256_60_12_192 = 0x138
};

/* n, and the lengths of the public key, private key and signature of
 * param */
size_t xmss_n(unsigned int param);
size_t xmss_pk_len(unsigned int param);
size_t xmss_sk_len(unsigned int param);
size_t xmss_sig_len(unsigned int param);

/* A key pair of param from seed = SK_SEED || SK_PRF || PUB_SEED (3 n bytes,
 * random), the index 0. SS$_NORMAL, or the crypto zone's failure. */
unsigned int xmss_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                         struct dsc$descriptor *sk);

/* The signature of msg under sk into sig, sk's index advanced first (see
 * above). SS$_NORMAL, CR$_KEYUSED, CR$_BADKEY, or the zone's failure. */
unsigned int xmss_sign(unsigned int param, struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                       struct dsc64$descriptor *sig);

/* SS$_NORMAL, CR$_BADSIG, CR$_BADKEY, or the zone's failure */
unsigned int xmss_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                         const struct dsc64$descriptor *sig);

#endif
