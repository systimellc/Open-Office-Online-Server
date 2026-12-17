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
 * mlkem.h - ML-KEM (FIPS 203), the module-lattice key-encapsulation
 * mechanism, in its three parameter sets ML-KEM-512, ML-KEM-768 and
 * ML-KEM-1024.
 *
 * What it is for: two parties agree on a 32-byte shared secret over an
 * open channel, and an attacker with a large quantum computer cannot
 * recover it - unlike (EC)DH. The receiver makes a key pair; the sender
 * encapsulates against the encapsulation key and sends the ciphertext; the
 * receiver decapsulates it into the same secret. TLS 1.3 uses it in hybrid
 * groups with X25519 or an elliptic curve (RFC 10024), CMS for S/MIME in
 * KEMRecipientInfo (RFC 9936).
 *
 *                     k   encaps. key   decaps. key   ciphertext   secret
 *   ML-KEM-512        2       800          1632           768         32
 *   ML-KEM-768        3      1184          2400          1088         32
 *   ML-KEM-1024       4      1568          3168          1568         32
 *
 * Randomness comes from the caller, from the operating system's generator
 * through the platform layer (threat model, T18): the 64-byte seed d || z
 * of key generation and the 32-byte m of encapsulation. FIPS 203 calls the
 * routines that take them ML-KEM.KeyGen_internal and Encaps_internal
 * (6.1, 6.2); with fresh random input they are ML-KEM.KeyGen and Encaps
 * (7.1, 7.2). The seed is also the compact form in which to keep a private
 * key: key generation from it is deterministic.
 *
 * Checks (FIPS 203, 7.2 and 7.3), each a data error, because keys and
 * ciphertexts come from the other party or from storage:
 *   - mlkem_encaps: an encapsulation key of the wrong length, or with a
 *     coefficient not below q (the modulus check) - CR$_BADKEY;
 *   - mlkem_decaps: a ciphertext of the wrong length - CR$_BADLEN; a
 *     decapsulation key of the wrong length, or whose stored hash of the
 *     encapsulation key does not match it (the hash check) - CR$_BADKEY.
 * A ciphertext of the right length that was changed is not an error:
 * decapsulation then returns a pseudo-random secret derived from z and the
 * ciphertext ("implicit rejection", FIPS 203 6.3), which the protocol's
 * next step - a MAC, a Finished message - finds out. No branch and no
 * memory access depends on whether that happened.
 *
 * Program errors: a parameter set that is not one of the three, output
 * strings of other lengths than the set's, a seed of another length than
 * 64, an m of another length than 32.
 *
 * Timing: no branch and no index depends on secret values (the private
 * key, m, the shared secret): reductions modulo q by multiplication and
 * masks instead of division or comparison, the re-encryption compared and
 * the secret chosen with masks. The rejection sampling of the matrix reads
 * a public seed.
 */
#ifndef BASE_MLKEM_H
#define BASE_MLKEM_H

#include "dsc.h"
#include "cr.h"

/* the parameter sets */
#define MLKEM$K_512   512
#define MLKEM$K_768   768
#define MLKEM$K_1024  1024

#define MLKEM_SEED    64     /* bytes of d || z                          */
#define MLKEM_M       32     /* bytes of the encapsulation's randomness  */
#define MLKEM_SS      32     /* bytes of the shared secret               */

/* the lengths of the set's encapsulation key, decapsulation key and
 * ciphertext */
size_t mlkem_ek_len(unsigned int param);
size_t mlkem_dk_len(unsigned int param);
size_t mlkem_ct_len(unsigned int param);

/* A key pair of param from seed (d || z, 64 bytes): ek and dk of the set's
 * lengths. SS$_NORMAL, or the crypto zone's failure. */
unsigned int mlkem_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *ek,
                          struct dsc$descriptor *dk);

/* The shared secret ss (32 bytes) and the ciphertext ct for ek, from m (32
 * random bytes). SS$_NORMAL; CR$_BADKEY for an ek that fails its checks
 * (ct and ss then not written); or the zone's failure. */
unsigned int mlkem_encaps(unsigned int param, const struct dsc$descriptor *ek, const struct dsc$descriptor *m,
                          struct dsc$descriptor *ct, struct dsc$descriptor *ss);

/* The shared secret ss (32 bytes) of ct under dk. SS$_NORMAL; CR$_BADLEN
 * for a ct of the wrong length, CR$_BADKEY for a dk that fails its checks
 * (ss then not written); or the zone's failure. */
unsigned int mlkem_decaps(unsigned int param, const struct dsc$descriptor *dk, const struct dsc$descriptor *ct,
                          struct dsc$descriptor *ss);

#endif
