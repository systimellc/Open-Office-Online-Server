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
 * krb.c - the encryption types of Kerberos: the AES types (RFC 3961, RFC
 * 3962, RFC 8009) and rc4-hmac (RFC 4757). krb.h says where the client
 * uses them and what each call does.
 *
 * The two families differ in how they derive keys and in what their MAC
 * covers; everything else is shared:
 *
 *                     17, 18 (RFC 3962)             19, 20 (RFC 8009)
 *   derivation        DK: AES of the n-folded label  KDF-HMAC-SHA2 (SP 800-108)
 *   string-to-key     PBKDF2-HMAC-SHA1, then DK      PBKDF2-HMAC-SHA2 over
 *                     with "kerberos"                name || 0 || salt, then
 *                                                    the KDF with "kerberos"
 *   Ke, Ki, Kc        key length each               Ke key length; Ki, Kc as
 *                                                    long as the MAC
 *   MAC               HMAC-SHA1-96 over             HMAC-SHA-256-128 or
 *                     confounder || plaintext       HMAC-SHA-384-192 over
 *                                                    IV || ciphertext
 *
 * DK (RFC 3961, 5.1): DK(key, label) = DR(key, label), random-to-key being
 * the identity for AES; DR = the first k bits of K1 || K2 || ..., K1 =
 * E(key, n-fold(label)), K(i+1) = E(key, Ki), E the type's encryption of
 * one block with a zero IV - AES of that block. n-fold (5.1, after Blumenthal
 * and Bellovin): the label repeated, each copy rotated 13 bits further to
 * the right, to the least common multiple of its length and n bits, and
 * the n-bit pieces added with one's-complement addition. The label of a key
 * usage is the usage as four bytes big-endian and one byte: 0xAA for Ke,
 * 0x55 for Ki, 0x99 for Kc (RFC 3961, 5.3).
 *
 * KDF-HMAC-SHA2 (RFC 8009, 3): the first k bits of HMAC(key, 00000001 ||
 * label || 00 || k), k the number of bits wanted as four bytes big-endian.
 *
 * rc4-hmac (RFC 4757) shares only the interface: its keys are K1 =
 * HMAC-MD5(key, T) and Ksign = HMAC-MD5(key, "signaturekey" with its zero
 * byte), its cipher is RC4 under a key K3 made for each message from the
 * checksum (krb.h), its checksum HMAC-MD5(Ksign, MD5(T || data)) (RFC
 * 4757, 4), T four bytes little-endian. Its functions are the rc4_ ones
 * below; the public calls branch on the type at their start.
 *
 * Splitting a message for CTS. AES-CTS runs over confounder || plaintext,
 * which are two strings, and the ciphertext has the confounder's block in
 * front. For a plaintext longer than one block, CS3 over the whole message
 * equals the first block encrypted alone - C1 = AES(IV xor confounder) -
 * followed by CS3 over the plaintext with C1 as its IV: CBC chains block
 * two to C1 whatever came before, and the swap of CS3 touches only the
 * last two blocks, both of which lie in the plaintext's part when the
 * message has at least three. So the plaintext is encrypted from the
 * caller's string straight into the caller's ciphertext, with no copy of
 * its own. A plaintext of at most one block makes a message of at most two
 * blocks, where the swap reaches the confounder's block; those 17 to 32
 * bytes are put together in the context's array first.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   KF_VARS  quadwords: the encryption type, the key usage
 *   KF_SUB   context descriptors: AES under Ke, HMAC under Ki, HMAC under
 *            Kc, and the base key while the three are derived (an AES key
 *            for DK, an HMAC key for the KDF); empty afterwards; the fifth
 *            empty. rc4-hmac: HMAC-MD5 under K1 for T = 8 when the usage is
 *            9 (else empty), HMAC-MD5 under K1, HMAC-MD5 under Ksign, the
 *            RC4 stream (after the base key, an HMAC-MD5, was used there),
 *            MD5 for the checksums
 *   KF_LBL   bytes: the label of a derivation
 *   KF_FOLD  bytes: the label n-folded, then the blocks K1, K2 of DR
 *   KF_KEY   bytes: a derived key while it is made
 *   KF_MAC   bytes: an HMAC result
 *   KF_KDF   bytes: the fixed parts of the KDF's input: the counter 1 (bytes
 *            0 - 3), the zero byte (4), k (5 - 8)
 *   KF_IV    bytes: the cipher state - zeros
 *   KF_SCR   bytes: confounder and plaintext of a message of at most two
 *            blocks; the confounder when a message is decrypted; for
 *            rc4-hmac a character of the password in UTF-16
 *
 * Derived keys exist outside their AES and HMAC contexts only in KF_KEY,
 * and only during the call that derives them (a shorter key does not
 * overwrite all of a longer one before it, so KF_KEY is wiped once at the
 * end of the derivation); KF_KEY, KF_FOLD, KF_MAC and KF_SCR are wiped
 * before each call returns, KF_LBL - public labels - is not.
 *
 * Conditions in this file are on the encryption type, on lengths and on
 * the label (all public); no branch and no index depends on a key or on
 * the bytes of a message. The one exception is the conversion of an
 * rc4-hmac password from UTF-8, which branches on how many bytes each
 * character takes (krb.h says what that shows).
 */
#include "krb.h"
#include "kdf.h"
#include "cr_int.h"

#define KF_VARS 1
#define KF_SUB  2
#define KF_LBL  3
#define KF_FOLD 4
#define KF_KEY  5
#define KF_MAC  6
#define KF_KDF  7
#define KF_IV   8
#define KF_SCR  9

/* the elements of KF_SUB */
#define KS_E    0
#define KS_I    1
#define KS_C    2
#define KS_BASE 3
#define KS_H    4

#define CONF_AES 16           /* bytes of a confounder: the AES types */
#define CONF_RC4 8            /*                         rc4-hmac      */

static const unsigned int k_krb_layout[] = {
    DSC$K_DTYPE_QU, 2, 0,                     /* KF_VARS */
    DSC$K_DTYPE_DSC, 5, 0,                    /* KF_SUB  */
    DSC$K_DTYPE_BU, 8, 0,                     /* KF_LBL  */
    DSC$K_DTYPE_BU, 16, 0,                    /* KF_FOLD */
    DSC$K_DTYPE_BU, 32, 0,                    /* KF_KEY  */
    DSC$K_DTYPE_BU, HASH_MAX, 0,              /* KF_MAC  */
    DSC$K_DTYPE_BU, 16, 0,                    /* KF_KDF  */
    DSC$K_DTYPE_BU, AES_BLOCK, 0,             /* KF_IV   */
    DSC$K_DTYPE_BU, 2 * AES_BLOCK, 0          /* KF_SCR  */
};
CR$TABLE(k_krb_lay, DSC$K_DTYPE_LU, 4, k_krb_layout);

/* The encryption types, one row of TC_N longwords each: the type, the
 * hash of its HMAC, its key length, its MAC length, the length of Ki and
 * Kc (RFC 3961: the key length; RFC 8009: the MAC length). */
#define TC_ETYPE 0
#define TC_ALG   1
#define TC_KEY   2
#define TC_MAC   3
#define TC_IKEY  4
#define TC_N     5
#define T_ROWS   5
static const unsigned int k_types[T_ROWS * TC_N] = {
    KRB$K_AES128_CTS_HMAC_SHA1_96,    HASH$K_SHA1,   16, 12, 16,
    KRB$K_AES256_CTS_HMAC_SHA1_96,    HASH$K_SHA1,   32, 12, 32,
    KRB$K_AES128_CTS_HMAC_SHA256_128, HASH$K_SHA256, 16, 16, 16,
    KRB$K_AES256_CTS_HMAC_SHA384_192, HASH$K_SHA384, 32, 24, 24,
    KRB$K_RC4_HMAC,                   HASH$K_MD5,    16, 16, 16
};
CR$TABLE(k_types_d, DSC$K_DTYPE_LU, 4, k_types);

/* The constant strings: the names of the RFC 8009 types, each with the zero
 * byte RFC 8009, 4 puts between the name and the salt; the label of
 * string-to-key; rc4-hmac's label of Ksign with its zero byte (RFC 4757,
 * 4: 13 bytes - the zero is the one that ends the string literal). */
#define TX_NAME19    0
#define TX_NAME20    27
#define TX_NAMELEN   27
#define TX_KERBEROS  54
#define TX_KERBLEN   8
#define TX_SIGN      62
#define TX_SIGNLEN   13
static const unsigned char k_text[75] =
    "aes128-cts-hmac-sha256-128\0aes256-cts-hmac-sha384-192\0kerberossignaturekey";
CR$TABLE(k_text_d, DSC$K_DTYPE_BU, 1, k_text);

/* the label bytes of the three keys of a usage (RFC 3961, 5.3) */
#define LBL_KE 0xAAu
#define LBL_KI 0x55u
#define LBL_KC 0x99u

/*
* Function: type_col
*
* Description: Column col of the row of etype in the table of types; an
*              encryption type that is not in it is a program error (krb.h: the
*              parser maps the protocol's numbers). Every row is looked at.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*       col        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int type_col(unsigned int etype, unsigned int col)
{
    size_t r, row = T_ROWS;
    for (r = 0; r < T_ROWS; r++) {
        if (cr_l(&k_types_d, TC_N * r + TC_ETYPE) == etype) row = r;
    }
    PROGRAM_ERROR_IF(row == T_ROWS, "not one of the encryption types of Kerberos here");
    return cr_l(&k_types_d, TC_N * row + col);
}

/*
* Function: krb_key_len
*
* Description: The key length of etype in bytes: 16 or 32.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
size_t krb_key_len(unsigned int etype)
{
    return type_col(etype, TC_KEY);
}

/*
* Function: krb_mac_len
*
* Description: The MAC length of etype in bytes: 12, 16 or 24.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
size_t krb_mac_len(unsigned int etype)
{
    return type_col(etype, TC_MAC);
}

/*
* Function: krb_confounder_len
*
* Description: The confounder's length of etype (krb.h): 8 for rc4-hmac, 16 for
*              the AES types.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t krb_confounder_len(unsigned int etype)
{
    return type_col(etype, TC_ALG) == HASH$K_MD5 ? CONF_RC4 : CONF_AES;
}

/*
* Function: krb_overhead
*
* Description: What encryption under etype adds to a message: the confounder
*              and the MAC.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t krb_overhead(unsigned int etype)
{
    return krb_confounder_len(etype) + krb_mac_len(etype);
}

/*
* Function: is_dk
*
* Description: 1 for the types of RFC 3962 (17, 18), which derive with DK and
*              MAC the plaintext; 0 for those of RFC 8009 (19, 20) - and for
*              rc4-hmac, which the callers tell apart first (is_rc4). The hash
*              of the HMAC tells them apart.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_dk(unsigned int etype)
{
    return type_col(etype, TC_ALG) == HASH$K_SHA1;
}

/*
* Function: is_rc4
*
* Description: 1 for rc4-hmac, whose keys, cipher and MAC differ from the AES
*              types' throughout (RFC 4757).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       etype      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_rc4(unsigned int etype)
{
    return type_col(etype, TC_ALG) == HASH$K_MD5;
}

/*
* Function: etype_of
*
* Description: The encryption type of the Kerberos context ctx (checked).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int etype_of(const struct dsc$descriptor_a *ctx)
{
    return (unsigned int) cr_q(cr_fld(ctx, BLK$K_KRB, KF_VARS), 0);
}

/*
* Function: sub
*
* Description: Context descriptor i of KF_SUB of the Kerberos context ctx:
*              KS_E, KS_I, KS_C or KS_BASE.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_KRB, KF_SUB), i);
}

/*
* Function: fold_bit
*
* Description: Bit t (0 = the first, most significant bit) of the string n-fold
*              adds up: copy r = t / 8l of the l-byte label lbl, rotated 13 r
*              bits to the right, bit p = t mod 8l of that copy. Rotated right
*              by s, a string has at position p the bit that was at p - s
*              (modulo its length).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       lbl        dsc$descriptor_a *  const           IN
*       l          size_t              -               IN
*       t          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int fold_bit(const struct dsc$descriptor_a *lbl, size_t l, size_t t)
{
    size_t lb = 8 * l, r = t / lb, p = t % lb;
    size_t q = (p + lb - (13 * r) % lb) % lb;
    return (cr_b(lbl, q / 8) >> (7 - q % 8)) & 1u;
}

/*
* Function: nfold16
*
* Description: n-fold (RFC 3961, 5.1) of the first l bytes of KF_LBL of ctx to
*              128 bits, into KF_FOLD: the rotated copies run to lcm(8l, 128)
*              bits; each 128-bit piece is added to the sum as a big-endian
*              number, from the last byte, and the carry out of the top byte is
*              added back at the bottom (one's-complement addition). One pass
*              of that end-around carry is enough: the sum of two numbers below
*              2^128, less 2^128, plus 1, is below 2^128 again. The label is
*              public (a key usage, "kerberos"), so the bits are gathered one
*              by one.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       l          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static void nfold16(const struct dsc$descriptor_a *ctx, size_t l)
{
    const struct dsc$descriptor_a *lbl = cr_fld(ctx, BLK$K_KRB, KF_LBL);
    const struct dsc$descriptor_a *fold = cr_fld(ctx, BLK$K_KRB, KF_FOLD);
    size_t a = 8 * l, b = 128, x, total, c, j, i;
    unsigned int v, s, carry;
    PROGRAM_ERROR_IF(l == 0, "n-fold of nothing");
    while (b != 0) {                         /* gcd(8l, 128), Euclid */
        x = a % b;
        a = b;
        b = x;
    }
    total = 8 * l / a * 128;                 /* lcm(8l, 128) bits */
    cr_wipe(fold);
    for (c = 0; c < total / 128; c++) {
        carry = 0;
        for (j = 16; j > 0; j--) {
            v = 0;
            for (i = 0; i < 8; i++) v = (v << 1) | fold_bit(lbl, l, 128 * c + 8 * (j - 1) + i);
            s = cr_b(fold, j - 1) + v + carry;
            cr_bs(fold, j - 1, s & 0xffu);
            carry = s >> 8;
        }
        for (j = 16; j > 0; j--) {
            s = cr_b(fold, j - 1) + carry;
            cr_bs(fold, j - 1, s & 0xffu);
            carry = s >> 8;
        }
    }
}

/*
* Function: set_label
*
* Description: The label of a key of a usage into KF_LBL of ctx: usage as four
*              bytes big-endian, then the byte kind (LBL_KE, LBL_KI, LBL_KC).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       usage      unsigned int        -               IN
*       kind       unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_label(const struct dsc$descriptor_a *ctx, unsigned int usage, unsigned int kind)
{
    const struct dsc$descriptor_a *lbl = cr_fld(ctx, BLK$K_KRB, KF_LBL);
    cr_sbe32(lbl, 0, usage);
    cr_bs(lbl, 4, kind);
}

/*
* Function: derive
*
* Description: n bytes of key material for the first l bytes of KF_LBL of ctx,
*              from the base key in KS_BASE, into KF_KEY: DR of RFC 3961 for
*              the SHA-1 types (n a multiple of 16: each block the AES of the
*              one before, starting from the n-folded label), the KDF of RFC
*              8009 for the others (n at most the digest length: one HMAC, cut
*              to n bytes).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       l          size_t              -               IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static void derive(const struct dsc$descriptor_a *ctx, size_t l, size_t n)
{
    unsigned int etype = etype_of(ctx);
    const struct dsc$descriptor_a *base = sub(ctx, KS_BASE);
    const struct dsc$descriptor_a *key = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    const struct dsc$descriptor_a *fold = cr_fld(ctx, BLK$K_KRB, KF_FOLD);
    const struct dsc$descriptor_a *lbl = cr_fld(ctx, BLK$K_KRB, KF_LBL);
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    const struct dsc$descriptor_a *kdf = cr_fld(ctx, BLK$K_KRB, KF_KDF);
    struct dsc$descriptor fv, mv;
    struct dsc64$descriptor v1, v2, v3;
    size_t off;
    if (is_dk(etype)) {
        PROGRAM_ERROR_IF(n % AES_BLOCK != 0 || n > 32, "DK of a length the AES types do not have");
        nfold16(ctx, l);
        cr_view(&fv, fold, 0, AES_BLOCK);
        for (off = 0; off < n; off += AES_BLOCK) {
            aes_encrypt(base, &fv, &fv);
            cr_copy(key, off, fold, 0, AES_BLOCK);
        }
    } else {
        PROGRAM_ERROR_IF(n > hash_len(type_col(etype, TC_ALG)) || n > 32, "KDF output longer than one HMAC");
        cr_sbe32(kdf, 0, 1);
        cr_bs(kdf, 4, 0);
        cr_sbe32(kdf, 5, (uint32_t) (8 * n));
        cr_view64(&v1, kdf, 0, 4);
        cr_view64(&v2, lbl, 0, l);
        cr_view64(&v3, kdf, 4, 5);
        hmac_add(base, &v1);
        hmac_add(base, &v2);
        hmac_add(base, &v3);
        cr_view(&mv, mac, 0, hash_len(type_col(etype, TC_ALG)));
        hmac_end(base, &mv);
        cr_copy(key, 0, mac, 0, n);
    }
    cr_wipe(fold);
    cr_wipe(mac);
}

/*
* Function: base_make
*
* Description: The base key of a derivation into KS_BASE of ctx, from key: an
*              AES key for DK, an HMAC key of the type's hash for the KDF.
*              SS$_NORMAL, or the zone's failure with KS_BASE empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int base_make(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    unsigned int etype = etype_of(ctx), st;
    if (is_dk(etype)) {
        st = aes_new(sub(ctx, KS_BASE), key);
    } else {
        st = hmac_new(sub(ctx, KS_BASE), type_col(etype, TC_ALG), key);
    }
    return st;
}

/*
* Function: base_end
*
* Description: Ends the base key in KS_BASE of ctx: wiped, given back, the
*              descriptor emptied.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static void base_end(const struct dsc$descriptor_a *ctx)
{
    if (is_dk(etype_of(ctx))) {
        aes_free(sub(ctx, KS_BASE));
    } else {
        hmac_free(sub(ctx, KS_BASE));
    }
}

/*
* Function: free_keys
*
* Description: Frees the keys of a Kerberos context that may be only partly
*              made - a krb_new that ran out of memory half way, the work
*              context of krb_string_to_key - or one krb_new made (krb_free):
*              each key in KF_SUB that exists, as what the type keeps there (an
*              AES key or the base key for the AES types, an HMAC-MD5 key or
*              the RC4 stream for rc4-hmac). The context itself stays (drop,
*              krb_free).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static void free_keys(const struct dsc$descriptor_a *ctx)
{
    if (is_rc4(etype_of(ctx))) {
        if (!cr_ctx_empty(sub(ctx, KS_E))) hmac_free(sub(ctx, KS_E));
        if (!cr_ctx_empty(sub(ctx, KS_BASE))) rc4_free(sub(ctx, KS_BASE));
    } else {
        if (!cr_ctx_empty(sub(ctx, KS_E))) aes_free(sub(ctx, KS_E));
        if (!cr_ctx_empty(sub(ctx, KS_BASE))) base_end(ctx);
    }
    if (!cr_ctx_empty(sub(ctx, KS_I))) hmac_free(sub(ctx, KS_I));
    if (!cr_ctx_empty(sub(ctx, KS_C))) hmac_free(sub(ctx, KS_C));
    if (!cr_ctx_empty(sub(ctx, KS_H))) hash_free(sub(ctx, KS_H));
}

/*
* Function: drop
*
* Description: Ends a Kerberos context that may be only partly made: its keys
*              (free_keys), then the context.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757): the keys freed by free_keys
*
* Copyright: (C) Bruli, 2026
*
*/
static void drop(struct dsc$descriptor_a *ctx)
{
    free_keys(ctx);
    cr_ctx_free(ctx, BLK$K_KRB);
}

/*
* Function: make_keys
*
* Description: Ke, Ki and Kc of usage (RFC 3961, 5.3), derived from key - made
*              the base key in KS_BASE first - into KS_E (an AES key), KS_I and
*              KS_C (HMAC keys of the type's hash). Each derived key is wiped
*              from KF_KEY once its context holds it, the base key is freed at
*              the end. SS$_NORMAL, or the zone's failure; then the keys made
*              so far are left for drop.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*       usage      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int make_keys(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key, unsigned int usage)
{
    DSC_IN(key);
    unsigned int etype = etype_of(ctx), alg = type_col(etype, TC_ALG);
    size_t kl = type_col(etype, TC_KEY), il = type_col(etype, TC_IKEY);
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    struct dsc$descriptor kv;
    unsigned int st = base_make(ctx, key);
    if ($VMS_STATUS_SUCCESS(st)) {
        set_label(ctx, usage, LBL_KE);
        derive(ctx, 5, kl);
        cr_view(&kv, kb, 0, kl);
        st = aes_new(sub(ctx, KS_E), &kv);
        if ($VMS_STATUS_SUCCESS(st)) {
            set_label(ctx, usage, LBL_KI);
            derive(ctx, 5, il);
            cr_view(&kv, kb, 0, il);
            st = hmac_new(sub(ctx, KS_I), alg, &kv);
        }
        if ($VMS_STATUS_SUCCESS(st)) {
            set_label(ctx, usage, LBL_KC);
            derive(ctx, 5, il);
            cr_view(&kv, kb, 0, il);
            st = hmac_new(sub(ctx, KS_C), alg, &kv);
        }
        cr_wipe(kb);
        base_end(ctx);
    }
    return st;
}

/*
* Function: rc4_t
*
* Description: The message type T of RFC 4757 for a key usage of RFC 4120: the
*              same number, except 3 (the AS-REP's encrypted part), which is 8,
*              and 23, which is 13 - as MIT krb5 numbers them (krb.h).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       usage      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t rc4_t(unsigned int usage)
{
    uint32_t t = usage;
    if (usage == 3) t = 8;
    if (usage == 23) t = 13;
    return t;
}

/*
* Function: rc4_k1
*
* Description: K1 = HMAC-MD5(key, T), T four bytes little-endian (RFC 4757, 5),
*              under the base key in KS_BASE, made into an HMAC-MD5 key in
*              slot.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       slot       size_t              -               IN
*       t          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int rc4_k1(const struct dsc$descriptor_a *ctx, size_t slot, uint32_t t)
{
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    const struct dsc$descriptor_a *lbl = cr_fld(ctx, BLK$K_KRB, KF_LBL);
    struct dsc$descriptor kv;
    struct dsc64$descriptor tv;
    unsigned int st;
    cr_sle32(lbl, 0, t);
    cr_view64(&tv, lbl, 0, 4);
    hmac_add(sub(ctx, KS_BASE), &tv);
    cr_view(&kv, kb, 0, 16);
    hmac_end(sub(ctx, KS_BASE), &kv);
    st = hmac_new(sub(ctx, slot), HASH$K_MD5, &kv);
    cr_wipe(kb);
    return st;
}

/*
* Function: rc4_make_keys
*
* Description: The keys of a usage for rc4-hmac (krb.c's context): K1 for T
*              into KS_I, for usage 9 also K1 for T = 8 into KS_E; Ksign =
*              HMAC-MD5(key, "signaturekey" and its zero byte) into KS_C; MD5
*              for the checksums into KS_H; then, the base key given up, the
*              RC4 stream into KS_BASE, keyed with zeros until a message keys
*              it. On a failure KS_BASE is left empty, the others as far as
*              they came (drop).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*       usage      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int rc4_make_keys(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key,
                                  unsigned int usage)
{
    DSC_IN(key);
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    struct dsc$descriptor kv;
    struct dsc64$descriptor sv;
    unsigned int st = hmac_new(sub(ctx, KS_BASE), HASH$K_MD5, key);
    if ($VMS_STATUS_SUCCESS(st)) st = rc4_k1(ctx, KS_I, rc4_t(usage));
    if ($VMS_STATUS_SUCCESS(st) && usage == 9) st = rc4_k1(ctx, KS_E, 8);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view64(&sv, &k_text_d, TX_SIGN, TX_SIGNLEN);
        hmac_add(sub(ctx, KS_BASE), &sv);
        cr_view(&kv, kb, 0, 16);
        hmac_end(sub(ctx, KS_BASE), &kv);
        st = hmac_new(sub(ctx, KS_C), HASH$K_MD5, &kv);
        cr_wipe(kb);
    }
    if ($VMS_STATUS_SUCCESS(st)) st = hash_new(sub(ctx, KS_H), HASH$K_MD5);
    if (!cr_ctx_empty(sub(ctx, KS_BASE))) hmac_free(sub(ctx, KS_BASE));
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view(&kv, kb, 0, 16);
        st = rc4_new(sub(ctx, KS_BASE), &kv);
    }
    return st;
}

/*
* Function: krb_new
*
* Description: The keys of usage under the base key key of etype, in a new
*              context described into ctx (empty before): make_keys for the AES
*              types, rc4_make_keys for rc4-hmac. A key of another length than
*              the type's is a program error. SS$_NORMAL, or the zone's failure
*              - then nothing is left behind and ctx is empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       etype      unsigned int        -               IN
*       key        dsc$descriptor *    const           IN
*       usage      unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int krb_new(struct dsc$descriptor_a *ctx, unsigned int etype, const struct dsc$descriptor *key,
                     unsigned int usage)
{
    DSC_IN(key);
    unsigned int st;
    PROGRAM_ERROR_IF(key->dsc$w_length != krb_key_len(etype), "Kerberos key not of its type's length");
    st = cr_ctx_new(ctx, BLK$K_KRB, &k_krb_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(ctx, BLK$K_KRB, KF_VARS), 0, etype);
        cr_qs(cr_fld(ctx, BLK$K_KRB, KF_VARS), 1, usage);
        if (is_rc4(etype)) {
            st = rc4_make_keys(ctx, key, usage);
        } else {
            st = make_keys(ctx, key, usage);
        }
        if (!$VMS_STATUS_SUCCESS(st)) drop(ctx);
    }
    return st;
}

/*
* Function: aes_string_to_key
*
* Description: The base key of an AES type from a password (RFC 3962, 4; RFC
*              8009, 4): PBKDF2 into KF_KEY of a work context, then DK or the
*              KDF with the label "kerberos"; the key string's length checked
*              by the caller.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       etype       unsigned int      -               IN
*       password    dsc$descriptor *  const           IN
*       salt        dsc$descriptor *  const           IN
*       iterations  unsigned int      -               IN
*       key         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if password,
*               salt or key are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       Split out of krb_string_to_key for rc4-hmac
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int aes_string_to_key(unsigned int etype, const struct dsc$descriptor *password,
                                     const struct dsc$descriptor *salt, unsigned int iterations,
                                     struct dsc$descriptor *key)
{
    DSC_IN(password);
    DSC_IN(salt);
    DSC_IN(key);
    size_t kl = krb_key_len(etype);
    unsigned int alg = type_col(etype, TC_ALG);
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *kb;
    struct dsc$descriptor tk, name;
    struct dsc64$descriptor k64;
    unsigned int st;
    st = cr_ctx_new(&w, BLK$K_KRB, &k_krb_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(&w, BLK$K_KRB, KF_VARS), 0, etype);
        kb = cr_fld(&w, BLK$K_KRB, KF_KEY);
        cr_view(&tk, kb, 0, kl);
        if (is_dk(etype)) {
            st = pbkdf2(HASH$K_SHA1, password, salt, iterations, &tk);
        } else {
            cr_view(&name, &k_text_d, etype == KRB$K_AES128_CTS_HMAC_SHA256_128 ? TX_NAME19 : TX_NAME20, TX_NAMELEN);
            st = pbkdf2_salt2(alg, password, &name, salt, iterations, &tk);
        }
        if ($VMS_STATUS_SUCCESS(st)) st = base_make(&w, &tk);
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_copy(cr_fld(&w, BLK$K_KRB, KF_LBL), 0, &k_text_d, TX_KERBEROS, TX_KERBLEN);
            derive(&w, TX_KERBLEN, kl);
            dsc64_of(&k64, key);
            cr_out(&k64, 0, kb, 0, kl);
            base_end(&w);
        }
        drop(&w);
    }
    return st;
}

/*
* Function: utf8_len
*
* Description: The length of the UTF-8 sequence that starts at off of s, if it
*              is well formed (RFC 3629, 4: no overlong forms, no surrogates,
*              nothing above U+10FFFF, no sequence cut off at the end); 0 if
*              not.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int utf8_len(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    uint64_t n = cr_dspan(s, 0, 0);
    unsigned int b0 = cr_db(s, off), len = 0, lo = 0x80, hi = 0xBF, k, b;
    int ok;
    if (b0 < 0x80) len = 1;
    if (b0 >= 0xC2 && b0 <= 0xDF) len = 2;
    if (b0 >= 0xE0 && b0 <= 0xEF) len = 3;
    if (b0 >= 0xF0 && b0 <= 0xF4) len = 4;
    if (b0 == 0xE0) lo = 0xA0;               /* no overlong 3-byte form    */
    if (b0 == 0xED) hi = 0x9F;               /* no surrogate (D800 .. DFFF) */
    if (b0 == 0xF0) lo = 0x90;               /* no overlong 4-byte form    */
    if (b0 == 0xF4) hi = 0x8F;               /* nothing above 10FFFF       */
    ok = len > 0 && off + len <= n;
    for (k = 1; ok && k < len; k++) {
        b = cr_db(s, off + k);
        ok = k == 1 ? b >= lo && b <= hi : b >= 0x80 && b <= 0xBF;
    }
    return ok ? len : 0;
}

/*
* Function: utf8_cp
*
* Description: The code point of the well-formed UTF-8 sequence of len bytes at
*              off of s (utf8_len said so): the lead byte's payload, then six
*              bits from each continuation byte.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       len        unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t utf8_cp(const struct dsc64$descriptor *s, uint64_t off, unsigned int len)
{
    DSC64_IN(s);
    uint32_t cp = cr_db(s, off) & (len == 1 ? 0x7Fu : 0xFFu >> (len + 1));
    unsigned int k;
    for (k = 1; k < len; k++) cp = (cp << 6) | (cr_db(s, off + k) & 0x3Fu);
    return cp;
}

/*
* Function: rc4_string_to_key
*
* Description: rc4-hmac's key from a password (RFC 4757, 2): MD4 over the
*              password in UTF-16 little-endian - each character from the UTF-8
*              the password comes in, one beyond U+FFFF as a surrogate pair -
*              into key (16 bytes, checked by the caller). SS$_NORMAL;
*              CR$_BADKEY if the password is not valid UTF-8 (key then not
*              written); or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       password   dsc$descriptor *  const           IN
*       key        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if password or
*               key are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int rc4_string_to_key(const struct dsc$descriptor *password, struct dsc$descriptor *key)
{
    DSC_IN(password);
    DSC_IN(key);
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *scr;
    struct dsc64$descriptor pw, uv;
    uint64_t off = 0;
    uint32_t cp;
    unsigned int st, len, u;
    st = cr_ctx_new(&w, BLK$K_KRB, &k_krb_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(cr_fld(&w, BLK$K_KRB, KF_VARS), 0, KRB$K_RC4_HMAC);
        st = hash_new(sub(&w, KS_H), HASH$K_MD4);
    }
    if ($VMS_STATUS_SUCCESS(st)) {
        scr = cr_fld(&w, BLK$K_KRB, KF_SCR);
        dsc64_of(&pw, password);
        while (st == SS$_NORMAL && off < password->dsc$w_length) {
            len = utf8_len(&pw, off);
            if (len == 0) {
                st = CR$_BADKEY;
            } else {
                cp = utf8_cp(&pw, off, len);
                off += len;
                u = 2;
                if (cp > 0xFFFFu) {                      /* a surrogate pair  */
                    cp -= 0x10000u;
                    cr_sle32(scr, 0, (0xD800u | (cp >> 10)) | (0xDC00u | (cp & 0x3FFu)) << 16);
                    u = 4;
                } else {
                    cr_sle32(scr, 0, cp);
                }
                cr_view64(&uv, scr, 0, u);
                hash_add(sub(&w, KS_H), &uv);
            }
        }
        if (st == SS$_NORMAL) hash_end(sub(&w, KS_H), key);
        cr_wipe(scr);
    }
    if (!cr_ctx_empty(&w)) drop(&w);
    return st;
}

/*
* Function: krb_string_to_key
*
* Description: The base key of etype from a password (krb.h): RFC 3962's or RFC
*              8009's with salt and iterations, or RFC 4757's MD4 of the
*              password in UTF-16 for rc4-hmac. A key string of another length
*              than the type's is a program error. SS$_NORMAL, CR$_BADKEY for
*              an rc4-hmac password that is not valid UTF-8, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       etype       unsigned int      -               IN
*       password    dsc$descriptor *  const           IN
*       salt        dsc$descriptor *  const           IN
*       iterations  unsigned int      -               IN
*       key         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if password,
*               salt or key are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int krb_string_to_key(unsigned int etype, const struct dsc$descriptor *password,
                               const struct dsc$descriptor *salt, unsigned int iterations,
                               struct dsc$descriptor *key)
{
    DSC_IN(password);
    DSC_IN(salt);
    DSC_IN(key);
    unsigned int st;
    PROGRAM_ERROR_IF(key->dsc$w_length != krb_key_len(etype), "Kerberos key not of its type's length");
    if (is_rc4(etype)) {
        st = rc4_string_to_key(password, key);
    } else {
        st = aes_string_to_key(etype, password, salt, iterations, key);
    }
    return st;
}

/*
* Function: aes_encrypt_msg
*
* Description: The encryption of the AES types (RFC 3961, 5.3; RFC 8009, 5):
*              AES-CTS over confounder || plaintext, split as krb.c's head
*              says, and the MAC behind; lengths and overlap checked by the
*              caller.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       ctx         dsc$descriptor_a *  const           IN
*       confounder  dsc$descriptor *    const           IN
*       pt          dsc64$descriptor *  const           IN
*       ct          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if confounder,
*               pt or ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       Split out of krb_encrypt for rc4-hmac
*
* Copyright: (C) Bruli, 2026
*
*/
static void aes_encrypt_msg(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *confounder,
                            const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct)
{
    DSC_IN(confounder);
    DSC64_IN(pt);
    DSC64_IN(ct);
    unsigned int etype = etype_of(ctx);
    size_t h = krb_mac_len(etype);
    uint64_t pl = cr_dspan(pt, 0, 0), len = CONF_AES + pl;
    const struct dsc$descriptor_a *scr = cr_fld(ctx, BLK$K_KRB, KF_SCR);
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    const struct dsc$descriptor_a *iv = cr_fld(ctx, BLK$K_KRB, KF_IV);
    struct dsc$descriptor ivd, c1, mv;
    struct dsc64$descriptor cf, body, first, rest, sv, ivv;
    dsc64_of(&cf, confounder);
    cr_view(&ivd, iv, 0, AES_BLOCK);
    cr_view(&mv, mac, 0, h);
    cr_dview64(&body, ct, 0, len);
    if (is_dk(etype)) {
        hmac_add(sub(ctx, KS_I), &cf);
        hmac_add(sub(ctx, KS_I), pt);
        hmac_end(sub(ctx, KS_I), &mv);
    }
    if (pl <= AES_BLOCK) {
        cr_in(scr, 0, &cf, 0, CONF_AES);
        cr_in(scr, CONF_AES, pt, 0, (size_t) pl);
        cr_view64(&sv, scr, 0, (size_t) len);
        aes_cts_encrypt(sub(ctx, KS_E), &ivd, &sv, &body);
    } else {
        cr_dview64(&first, ct, 0, AES_BLOCK);
        aes_cbc_encrypt(sub(ctx, KS_E), &ivd, &cf, &first);
        cr_dview(&c1, ct, 0, AES_BLOCK);
        cr_dview64(&rest, ct, CONF_AES, pl);
        aes_cts_encrypt(sub(ctx, KS_E), &c1, pt, &rest);
    }
    if (!is_dk(etype)) {
        cr_view64(&ivv, iv, 0, AES_BLOCK);
        hmac_add(sub(ctx, KS_I), &ivv);
        hmac_add(sub(ctx, KS_I), &body);
        hmac_end(sub(ctx, KS_I), &mv);
    }
    cr_out(ct, len, mac, 0, h);
    cr_wipe(scr);
    cr_wipe(mac);
}

/*
* Function: rc4_forget
*
* Description: The RC4 stream in KS_BASE keyed with the 16 zero bytes of
*              KF_KEY, so that nothing of a message's K3 stays in the zone
*              after it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rc4_forget(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    struct dsc$descriptor kv;
    cr_wipe(kb);
    cr_view(&kv, kb, 0, 16);
    rc4_rekey(sub(ctx, KS_BASE), &kv);
}

/*
* Function: rc4_encrypt
*
* Description: rc4-hmac encryption (RFC 4757, 5; krb.h): the checksum over
*              confounder and plaintext under K1 into KF_MAC, K3 from it into
*              KF_KEY, the RC4 stream keyed with K3; the checksum, then
*              confounder and plaintext encrypted, into ct. Lengths and overlap
*              checked by the caller.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       ctx         dsc$descriptor_a *  const           IN
*       confounder  dsc$descriptor *    const           IN
*       pt          dsc64$descriptor *  const           IN
*       ct          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if confounder,
*               pt or ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rc4_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *confounder,
                        const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct)
{
    DSC_IN(confounder);
    DSC64_IN(pt);
    DSC64_IN(ct);
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    struct dsc$descriptor mv, kv;
    struct dsc64$descriptor cf, m64, c1, c2;
    dsc64_of(&cf, confounder);
    cr_view(&mv, mac, 0, 16);
    hmac_add(sub(ctx, KS_I), &cf);
    hmac_add(sub(ctx, KS_I), pt);
    hmac_end(sub(ctx, KS_I), &mv);                 /* the checksum */
    cr_view64(&m64, mac, 0, 16);
    hmac_add(sub(ctx, KS_I), &m64);
    cr_view(&kv, kb, 0, 16);
    hmac_end(sub(ctx, KS_I), &kv);                 /* K3           */
    rc4_rekey(sub(ctx, KS_BASE), &kv);
    cr_out(ct, 0, mac, 0, 16);
    cr_dview64(&c1, ct, 16, CONF_RC4);
    rc4_crypt(sub(ctx, KS_BASE), &cf, &c1);
    cr_dview64(&c2, ct, 16 + CONF_RC4, cr_dspan(pt, 0, 0));
    rc4_crypt(sub(ctx, KS_BASE), pt, &c2);
    cr_wipe(mac);
    rc4_forget(ctx);
}

/*
* Function: krb_encrypt
*
* Description: Encrypts pt with confounder into ct (krb.h) after the program
*              errors are checked: the confounder's length, the ciphertext's,
*              pt and ct apart; then the type's encryption.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       ctx         dsc$descriptor_a *  const           IN
*       confounder  dsc$descriptor *    const           IN
*       pt          dsc64$descriptor *  const           IN
*       ct          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if confounder,
*               pt or ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
void krb_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *confounder,
                 const struct dsc64$descriptor *pt, const struct dsc64$descriptor *ct)
{
    DSC_IN(confounder);
    DSC64_IN(pt);
    DSC64_IN(ct);
    unsigned int etype = etype_of(ctx);
    PROGRAM_ERROR_IF(confounder->dsc$w_length != krb_confounder_len(etype), "Kerberos confounder not of its type's length");
    PROGRAM_ERROR_IF(cr_dspan(ct, 0, 0) != cr_dspan(pt, 0, 0) + krb_overhead(etype),
                     "Kerberos ciphertext not of the plaintext's length plus confounder and MAC");
    cr_dapart(pt, ct);
    if (is_rc4(etype)) {
        rc4_encrypt(ctx, confounder, pt, ct);
    } else {
        aes_encrypt_msg(ctx, confounder, pt, ct);
    }
}

/*
* Function: decrypt_body
*
* Description: AES-CTS decryption of the first len bytes of ct under Ke with a
*              zero IV: the confounder into KF_SCR (bytes 0 - 15), the pl bytes
*              of plaintext into pt - through KF_SCR for a plaintext of at most
*              one block, else the first block decrypted alone (CBC) and the
*              rest with C1 as IV (the head of this file says why that is the
*              same). len is at least 16, so the CTS calls cannot fail; if they
*              did, that would be a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*       len        uint64_t            -               IN
*       pl         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct or pt are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*
* Copyright: (C) Bruli, 2026
*
*/
static void decrypt_body(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                         const struct dsc64$descriptor *pt, uint64_t len, uint64_t pl)
{
    DSC64_IN(ct);
    DSC64_IN(pt);
    const struct dsc$descriptor_a *scr = cr_fld(ctx, BLK$K_KRB, KF_SCR);
    struct dsc$descriptor ivd, c1;
    struct dsc64$descriptor body, first, rest, sv;
    unsigned int st;
    cr_view(&ivd, cr_fld(ctx, BLK$K_KRB, KF_IV), 0, AES_BLOCK);
    if (pl <= AES_BLOCK) {
        cr_dview64(&body, ct, 0, len);
        cr_view64(&sv, scr, 0, (size_t) len);
        st = aes_cts_decrypt(sub(ctx, KS_E), &ivd, &body, &sv);
        cr_out(pt, 0, scr, CONF_AES, (size_t) pl);
    } else {
        cr_dview64(&first, ct, 0, AES_BLOCK);
        cr_view64(&sv, scr, 0, CONF_AES);
        st = aes_cbc_decrypt(sub(ctx, KS_E), &ivd, &first, &sv);
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_dview(&c1, ct, 0, AES_BLOCK);
            cr_dview64(&rest, ct, CONF_AES, pl);
            st = aes_cts_decrypt(sub(ctx, KS_E), &c1, &rest, pt);
        }
    }
    PROGRAM_ERROR_IF(!$VMS_STATUS_SUCCESS(st), "CTS refused a length checked before");
}

/*
* Function: aes_decrypt_msg
*
* Description: The decryption of the AES types with the MAC check (krb.h: the
*              SHA-1 types decrypt first, their MAC covering the plaintext; the
*              SHA-2 types check first): 1 if the MAC matched. len is
*              confounder and plaintext, pl the plaintext; lengths and overlap
*              checked by the caller, which zeroes pt on a mismatch.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*       len        uint64_t            -               IN
*       pl         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct or pt are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       Split out of krb_decrypt for rc4-hmac
*
* Copyright: (C) Bruli, 2026
*
*/
static int aes_decrypt_msg(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                           const struct dsc64$descriptor *pt, uint64_t len, uint64_t pl)
{
    DSC64_IN(ct);
    DSC64_IN(pt);
    unsigned int etype = etype_of(ctx);
    size_t h = krb_mac_len(etype);
    const struct dsc$descriptor_a *scr = cr_fld(ctx, BLK$K_KRB, KF_SCR);
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    struct dsc$descriptor mv;
    struct dsc64$descriptor body, got, cf, ivv;
    int ok;
    cr_dview64(&body, ct, 0, len);
    cr_dview64(&got, ct, len, h);
    cr_view(&mv, mac, 0, h);
    if (is_dk(etype)) {
        decrypt_body(ctx, ct, pt, len, pl);
        cr_view64(&cf, scr, 0, CONF_AES);
        hmac_add(sub(ctx, KS_I), &cf);
        hmac_add(sub(ctx, KS_I), pt);
        hmac_end(sub(ctx, KS_I), &mv);
        ok = cr_eq_ct(mac, 0, &got);
    } else {
        cr_view64(&ivv, cr_fld(ctx, BLK$K_KRB, KF_IV), 0, AES_BLOCK);
        hmac_add(sub(ctx, KS_I), &ivv);
        hmac_add(sub(ctx, KS_I), &body);
        hmac_end(sub(ctx, KS_I), &mv);
        ok = cr_eq_ct(mac, 0, &got);
        if (ok) decrypt_body(ctx, ct, pt, len, pl);
    }
    cr_wipe(scr);
    cr_wipe(mac);
    return ok;
}

/*
* Function: rc4_try
*
* Description: One rc4-hmac decryption with the K1 in slot (RFC 4757, 5): K3
*              from the received checksum, confounder (into KF_SCR) and
*              plaintext (into pt) decrypted, the checksum over them computed
*              into KF_MAC and compared in constant time: 1 if it matched. The
*              caller zeroes pt if no attempt did.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       slot       size_t              -               IN
*       ct         dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct or pt are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rc4_try(const struct dsc$descriptor_a *ctx, size_t slot, const struct dsc64$descriptor *ct,
                   const struct dsc64$descriptor *pt)
{
    DSC64_IN(ct);
    DSC64_IN(pt);
    const struct dsc$descriptor_a *scr = cr_fld(ctx, BLK$K_KRB, KF_SCR);
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    const struct dsc$descriptor_a *kb = cr_fld(ctx, BLK$K_KRB, KF_KEY);
    struct dsc$descriptor mv, kv;
    struct dsc64$descriptor got, c1, c2, cf;
    int ok;
    cr_dview64(&got, ct, 0, 16);
    hmac_add(sub(ctx, slot), &got);
    cr_view(&kv, kb, 0, 16);
    hmac_end(sub(ctx, slot), &kv);                 /* K3 */
    rc4_rekey(sub(ctx, KS_BASE), &kv);
    cr_dview64(&c1, ct, 16, CONF_RC4);
    cr_view64(&cf, scr, 0, CONF_RC4);
    rc4_crypt(sub(ctx, KS_BASE), &c1, &cf);
    cr_dview64(&c2, ct, 16 + CONF_RC4, cr_dspan(pt, 0, 0));
    rc4_crypt(sub(ctx, KS_BASE), &c2, pt);
    hmac_add(sub(ctx, slot), &cf);
    hmac_add(sub(ctx, slot), pt);
    cr_view(&mv, mac, 0, 16);
    hmac_end(sub(ctx, slot), &mv);
    ok = cr_eq_ct(mac, 0, &got);
    cr_wipe(scr);
    cr_wipe(mac);
    rc4_forget(ctx);
    return ok;
}

/*
* Function: krb_decrypt
*
* Description: Decrypts ct into pt (krb.h): CR$_BADLEN for a ciphertext shorter
*              than confounder and MAC, before anything is looked at; the
*              plaintext's length and the overlap checked; then the type's
*              decryption with its MAC - for rc4-hmac under usage 9 a second
*              time with T = 8 if the first did not match. pt is zeroed and
*              CR$_BADTAG returned when no MAC matched.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       pt         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct or pt are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int krb_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                         const struct dsc64$descriptor *pt)
{
    DSC64_IN(ct);
    DSC64_IN(pt);
    unsigned int etype = etype_of(ctx), st = CR$_BADLEN;
    size_t over = krb_overhead(etype);
    uint64_t cl = cr_dspan(ct, 0, 0), pl;
    int ok;
    if (cl >= over) {
        pl = cl - over;
        PROGRAM_ERROR_IF(cr_dspan(pt, 0, 0) != pl, "Kerberos plaintext not of the ciphertext's length less confounder and MAC");
        cr_dapart(ct, pt);
        if (is_rc4(etype)) {
            ok = rc4_try(ctx, KS_I, ct, pt);
            if (!ok && cr_q(cr_fld(ctx, BLK$K_KRB, KF_VARS), 1) == 9) ok = rc4_try(ctx, KS_E, ct, pt);
        } else {
            ok = aes_decrypt_msg(ctx, ct, pt, cl - krb_mac_len(etype), pl);
        }
        if (ok) {
            st = SS$_NORMAL;
        } else {
            cr_dfill(pt, 0);
            st = CR$_BADTAG;
        }
    }
    return st;
}

/*
* Function: mac_of
*
* Description: The keyed checksum of data into out, as long as the type's MAC:
*              for the AES types HMAC under Kc (RFC 3961, 5.4; RFC 8009, 5);
*              for rc4-hmac HMAC-MD5(Ksign, MD5(T || data)) (RFC 4757, 4), the
*              MD5 in KF_FOLD.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mac_of(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data, struct dsc$descriptor *out)
{
    DSC64_IN(data);
    DSC_IN(out);
    const struct dsc$descriptor_a *lbl = cr_fld(ctx, BLK$K_KRB, KF_LBL);
    const struct dsc$descriptor_a *fold = cr_fld(ctx, BLK$K_KRB, KF_FOLD);
    struct dsc$descriptor fv;
    struct dsc64$descriptor tv, f64;
    if (is_rc4(etype_of(ctx))) {
        cr_sle32(lbl, 0, rc4_t((unsigned int) cr_q(cr_fld(ctx, BLK$K_KRB, KF_VARS), 1)));
        cr_view64(&tv, lbl, 0, 4);
        hash_add(sub(ctx, KS_H), &tv);
        hash_add(sub(ctx, KS_H), data);
        cr_view(&fv, fold, 0, 16);
        hash_end(sub(ctx, KS_H), &fv);
        cr_view64(&f64, fold, 0, 16);
        hmac_add(sub(ctx, KS_C), &f64);
        hmac_end(sub(ctx, KS_C), out);
        cr_wipe(fold);
    } else {
        hmac_add(sub(ctx, KS_C), data);
        hmac_end(sub(ctx, KS_C), out);
    }
}

/*
* Function: krb_checksum
*
* Description: The keyed checksum of data into cksum (krb.h), which must be as
*              long as the type's MAC (a program error if not): mac_of.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*       cksum      dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or
*               cksum are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
void krb_checksum(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data,
                  struct dsc$descriptor *cksum)
{
    DSC64_IN(data);
    DSC_IN(cksum);
    PROGRAM_ERROR_IF(cksum->dsc$w_length != krb_mac_len(etype_of(ctx)), "Kerberos checksum not of its type's length");
    mac_of(ctx, data, cksum);
}

/*
* Function: krb_verify
*
* Description: Checks the received checksum cksum of data: computed into KF_MAC
*              and compared in constant time. SS$_NORMAL, or CR$_BADTAG if it
*              differs or is not of the type's length (it came from the sender:
*              a data error). The checksum is computed in either case.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*       cksum      dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data or
*               cksum are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int krb_verify(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *data,
                        const struct dsc$descriptor *cksum)
{
    DSC64_IN(data);
    DSC_IN(cksum);
    size_t h = krb_mac_len(etype_of(ctx));
    const struct dsc$descriptor_a *mac = cr_fld(ctx, BLK$K_KRB, KF_MAC);
    struct dsc$descriptor mv;
    struct dsc64$descriptor c64;
    unsigned int st = CR$_BADTAG;
    cr_view(&mv, mac, 0, h);
    mac_of(ctx, data, &mv);
    dsc64_of(&c64, cksum);
    if (cksum->dsc$w_length == h && cr_eq_ct(mac, 0, &c64)) st = SS$_NORMAL;
    cr_wipe(mac);
    return st;
}

/*
* Function: krb_free
*
* Description: Ends the Kerberos context ctx: its keys (free_keys) and then the
*              context wiped, given back to the crypto zone, ctx emptied.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the AES encryption types of Kerberos
*   2026-12-17  Bruli       Claude       rc4-hmac (RFC 4757)
*
* Copyright: (C) Bruli, 2026
*
*/
void krb_free(struct dsc$descriptor_a *ctx)
{
    free_keys(ctx);
    cr_ctx_free(ctx, BLK$K_KRB);
}
