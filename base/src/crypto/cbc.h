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
 * cbc.h - two block modes on an AES key (aes.h): CBC (NIST SP 800-38A,
 * 6.2) and CBC with ciphertext stealing in the variant CBC-CS3 (the
 * addendum to SP 800-38A, 2010), which Kerberos calls AES-CTS (RFC 3962,
 * RFC 8009).
 *
 * Where the client needs them: CBC for S/MIME EnvelopedData with AES
 * (RFC 3565) and for PKCS#12 files (PBES2, RFC 8018); CTS for the AES
 * enctypes of Kerberos (krb.h), which use it for every encrypted part of
 * a ticket, an authenticator or a GSS-API message.
 *
 * Neither mode authenticates. A caller that decrypts with them alone
 * decrypts what an attacker may have changed: CBC lets a sender flip
 * chosen bits of the next block, and a padding check whose result can be
 * observed decrypts a whole message (Vaudenay's padding oracle). Kerberos
 * checks a MAC over every message (krb.c does it in the same call), and
 * the client shows S/MIME mail that is encrypted with CBC but not signed
 * as unauthenticated (threat model, T22). The padding of CMS (RFC 5652,
 * 6.3) is removed by the CMS code, in constant time, and a padding that
 * does not check is reported like any other message that cannot be
 * decrypted. (A signature cannot be checked first: in the usual S/MIME
 * message it lies inside the encrypted content.) These routines take and
 * give whole blocks.
 *
 * In place: in and out may be the same string; a string that overlaps the
 * other without starting at the same byte is a program error (cr_dinplace).
 *
 * CBC-CS3 in short, for a message of n blocks whose last block P_n* has d
 * bytes (1 .. 16): CBC over P_1 .. P_(n-1) and P_n* padded with zeros;
 * then the last two ciphertext blocks change places and the one that ends
 * up last is cut to d bytes - C_1 .. C_(n-2), C_n, MSB_d(C_(n-1)). The
 * ciphertext is exactly as long as the plaintext. CS3 swaps the last two
 * blocks even when the last is whole (RFC 3962, 5). A message of exactly
 * one block is plain CBC; shorter than a block there is nothing to steal
 * from.
 *
 * Program errors: an IV of another length than 16, output not of the
 * input's length, CBC plaintext not in whole blocks or empty, CTS
 * plaintext shorter than a block, strings overlapping as above. Data
 * errors (the ciphertext comes from the sender): CR$_BADLEN for CBC
 * ciphertext not in whole blocks or empty and for CTS ciphertext shorter
 * than a block - out is then not written.
 */
#ifndef BASE_CBC_H
#define BASE_CBC_H

#include "aes.h"

/* CBC: in (whole blocks, at least one) into out, of the same length */
void aes_cbc_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                     const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);
unsigned int aes_cbc_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                             const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);

/* CBC-CS3: in (at least one block, any length from there) into out, of the
 * same length */
void aes_cts_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                     const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);
unsigned int aes_cts_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *iv,
                             const struct dsc64$descriptor *in, const struct dsc64$descriptor *out);

#endif
