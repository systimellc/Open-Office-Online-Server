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
 * krb.h - the encryption types of Kerberos a Windows domain controller
 * hands out: the AES types aes128-cts-hmac-sha1-96 and
 * aes256-cts-hmac-sha1-96 (RFC 3962, on the simplified profile of RFC
 * 3961), aes128-cts-hmac-sha256-128 and aes256-cts-hmac-sha384-192 (RFC
 * 8009), and rc4-hmac (RFC 4757), which older domain controllers and
 * accounts without AES keys still use: the key from a password, the keys
 * of a key usage, encryption with integrity, and keyed checksums.
 *
 * rc4-hmac is deprecated (RFC 8429): its key is the NT hash of the password
 * - MD4, unsalted, the same as NTLM's - and RC4 is broken (rc4.h). It is
 * here so that the client can log on where nothing better is offered; the
 * protocol code asks for the AES types first.
 *
 * Where the client needs them: logging on to Exchange with Kerberos
 * (SPNEGO over HTTP, inside TLS), where the client asks the domain
 * controller for a ticket, decrypts the reply with the key of the user's
 * password, and sends an authenticator encrypted under the session key;
 * the GSS-API messages of RFC 4121 for the same session; checksums over
 * the authenticator and the PAC. The protocol itself (ASN.1, the messages,
 * the clock) is not here: these routines take and give bytes.
 *
 * A key usage (RFC 4120, 7.5.1: 1 for the AS-REQ timestamp, 3 for the
 * AS-REP, 11 for the authenticator of an AP-REQ, ...) selects three keys
 * derived from the base key - Ke for encryption, Ki for integrity, Kc for
 * checksums - so that a message encrypted for one purpose cannot be
 * replayed as another. krb_new derives them once; a context then encrypts,
 * decrypts and checksums any number of messages of that usage.
 *
 * Encryption (RFC 3961, 5.3; RFC 8009, 5): a 16-byte random confounder in
 * front of the plaintext, both encrypted with AES-CTS under Ke (cbc.h),
 * and a MAC under Ki behind - over confounder and plaintext for the SHA-1
 * types, over the IV and the ciphertext for the SHA-2 types:
 *
 *     ciphertext = AES-CTS(Ke, confounder || plaintext) || MAC
 *
 * so it is 16 + MAC length bytes longer than the plaintext (krb_overhead).
 *
 * rc4-hmac (RFC 4757, 5) has no derived keys but K1 = HMAC-MD5(key, T), T
 * the key usage as RFC 4757 numbers the messages, 4 bytes little-endian;
 * an 8-byte confounder; the MAC in front:
 *
 *     checksum   = HMAC-MD5(K1, confounder || plaintext)
 *     K3         = HMAC-MD5(K1, checksum)
 *     ciphertext = checksum || RC4(K3, confounder || plaintext)
 *
 * T is the usage of RFC 4120 except where RFC 4757 numbers a message
 * otherwise: 3 (the AS-REP's encrypted part) is 8, and 23 is 13 (both as
 * MIT krb5 has them). Decryption under usage 9 (the TGS-REP's encrypted
 * part, under a subkey) accepts T = 8 as well, which Windows domain
 * controllers use there (RFC 4757, 3).
 * The confounder comes from the caller - from the operating system's
 * random generator through the platform layer - because the tests need
 * fixed ones and this library takes no randomness of its own. A confounder
 * that is not random leaks nothing of the key, but it lets two equal
 * plaintexts encrypt to equal ciphertexts. The IV (the "cipher state" of
 * RFC 3961) is zero: the messages of the client are not chained.
 *
 * Decryption checks the MAC as part of the call and gives out no plaintext
 * unless it matched: the SHA-2 types check before they decrypt, the SHA-1
 * types and rc4-hmac - whose MAC covers the plaintext - decrypt into the
 * output and zero it again when the MAC does not match (as gcm.h, threat
 * model T22).
 * MACs and checksums are compared in constant time.
 *
 * The password. A string-to-key iteration count comes from the KDC
 * (s2kparams, RFC 3962, 4; zero there means 2^32); the parser maps it and
 * refuses a count that would keep the client busy for minutes, as a data
 * error (threat model, T02). Here a count of 0 is a program error, as in
 * PBKDF2. The salt is the KDC's too (by default the realm and the
 * principal's name, RFC 4120, 4). rc4-hmac's key is MD4 of the password in
 * UTF-16, little-endian (RFC 4757, 2): the password comes as UTF-8 and is
 * converted, characters beyond U+FFFF as surrogate pairs, as Windows has
 * them; a password that is not valid UTF-8 (RFC 3629: no overlong forms,
 * no surrogates, nothing above U+10FFFF) is a data error, CR$_BADKEY. It
 * takes neither salt nor count: they are not looked at. The conversion's
 * time depends on the password's length and on which of its characters
 * take more than one byte - as the time of any hash of it depends on its
 * length; it runs once, when the user logs on.
 *
 * Program errors: an encryption type other than the five below (the
 * parser maps the numbers of the protocol and treats an unknown one as a
 * data error), a key of another length than the type's, a confounder of
 * another length than the type's, output of another length than the call needs,
 * a checksum string of another length than the type's MAC (krb_checksum),
 * plaintext and ciphertext overlapping (cr_dapart), a context krb_new did
 * not fill. Data errors: CR$_BADLEN for a ciphertext shorter than
 * confounder and MAC; CR$_BADTAG for a MAC or a checksum that does not
 * match, a checksum of another length included; CR$_BADKEY for an
 * rc4-hmac password that is not valid UTF-8.
 */
#ifndef BASE_KRB_H
#define BASE_KRB_H

#include "cbc.h"
#include "hmac.h"
#include "rc4.h"

/* the encryption types, by their numbers in the protocol (IANA, "Kerberos
 * Encryption Type Numbers") */
#define KRB$K_AES128_CTS_HMAC_SHA1_96      17
#define KRB$K_AES256_CTS_HMAC_SHA1_96      18
#define KRB$K_AES128_CTS_HMAC_SHA256_128   19
#define KRB$K_AES256_CTS_HMAC_SHA384_192   20
#define KRB$K_RC4_HMAC                     23

/* the key length (16 or 32), the MAC length (12, 16 or 24) and the
 * confounder length (16, or 8 for rc4-hmac) of a type, and what
 * encryption adds to a message: confounder and MAC */
size_t krb_key_len(unsigned int etype);
size_t krb_mac_len(unsigned int etype);
size_t krb_confounder_len(unsigned int etype);
size_t krb_overhead(unsigned int etype);

/* The base key of etype from a password, the salt and the iteration count
 * (RFC 3962, 4; RFC 8009, 4; RFC 4757, 2: no salt, no count) into key, as
 * long as the type's key: SS$_NORMAL; CR$_BADKEY for an rc4-hmac password
 * that is not valid UTF-8; or the crypto zone's failure (key then
 * incomplete). */
unsigned int krb_string_to_key(unsigned int etype, const struct dsc$descriptor *password,
                               const struct dsc$descriptor *salt, unsigned int iterations,
                               struct dsc$descriptor *key);

/* The keys of a key usage, derived from the base key, described into ctx,
 * which must be empty (CR$CONTEXT): SS$_NORMAL, or the zone's failure with
 * ctx left empty. */
unsigned int krb_new(struct dsc$descriptor_a *ctx, unsigned int etype, const struct dsc$descriptor *key,
                     unsigned int usage);

/* Encrypts pt with the confounder (krb_confounder_len bytes) into ct,
 * which must be krb_overhead bytes longer than pt and apart from it. */
void krb_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *confounder,
                 const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct);

/* Decrypts ct into pt, which must be krb_overhead bytes shorter than ct
 * and apart from it: SS$_NORMAL; CR$_BADLEN if ct is too short for
 * confounder and MAC (pt not written, its length not looked at);
 * CR$_BADTAG if the MAC does not match (pt zeroed). */
unsigned int krb_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                         const struct dsc64$descriptor *pt);

/* The keyed checksum of data (RFC 3961, 5.4; RFC 8009, 5) into cksum, as
 * long as the type's MAC; krb_verify compares one received in constant
 * time: SS$_NORMAL or CR$_BADTAG. */
void krb_checksum(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data,
                  struct dsc$descriptor *cksum);
unsigned int krb_verify(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data,
                        const struct dsc$descriptor *cksum);

/* wipes the three keys, gives them and the context back, empties ctx */
void krb_free(struct dsc$descriptor_a *ctx);

#endif
