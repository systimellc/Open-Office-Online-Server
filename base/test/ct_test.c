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
 * ct_test.c - the constant-time claims of the cryptography, checked by
 * Valgrind's memcheck (the method of Adam Langley's ctgrind): the secret
 * inputs - keys, plaintexts, passwords - are marked undefined, and memcheck
 * reports every conditional jump and every memory address that depends on
 * an undefined value. A clean run means no branch and no index of the code
 * that ran depended on a secret.
 *
 *   valgrind --error-exitcode=1 ct_test        (make check-ct)
 *
 * What is checked: ChaCha20-Poly1305 sealing, ChaCha20, Poly1305, RC4's key
 * schedule and stream, rc4-hmac encryption and checksum, and - since the
 * same method applies - AES and AES-GCM on the portable code, AES-CBC
 * encryption, HMAC, SHA-2, SHA-3, and ML-KEM-768's encapsulation (m
 * secret) and decapsulation (the secret key's s and z secret) with a good
 * ciphertext and a forged one, whose implicit rejection must not show in
 * the time; and RSA with a 1024-bit key (d, the inner bytes of p and q,
 * dp, dq, qinv, the blinding seed, the padding seeds and the messages
 * secret): key loading, PKCS #1 v1.5 and PSS signing, PKCS #1 v1.5
 * decryption of a good ciphertext and of one whose implicit rejection must
 * not show, OAEP decryption of a good and a forged one (only the status
 * they return is made defined: it is told by design). The verdict on a
 * key and the fault check of a private operation are told too, at the
 * places rsa.c marks with cr_declassify, which this build
 * (-DCR_CT_CHECK) turns into Valgrind's "defined". What is left out,
 * because it branches on a result that is public by design: the comparison of a tag at the end of an open or a
 * decryption (cr_eq_ct's result decides whether the plaintext is given
 * out; the bytes compared are compared in constant time); rc4-hmac's
 * string-to-key, whose UTF-8 decoding branches on the characters' lengths
 * (krb.h says so); ML-KEM's key generation, whose matrix is sampled by
 * rejection from rho - public, but derived from the secret seed, which
 * memcheck cannot tell apart. The processor's AES
 * instructions are constant time by their specification and are not run
 * here (cr_init with CR$M_PORTABLE).
 *
 * The program does no checks of its own: memcheck is the check. Without
 * Valgrind it runs, and proves nothing. With --control it does one thing
 * only: a branch and an index on a secret, which memcheck must report - the
 * proof that the method sees what it is meant to see (make check-ct runs
 * both and wants the report from the control, none from the test).
 */
#include <valgrind/memcheck.h>

#include "test_common.h"
#include "aes.h"
#include "gcm.h"
#include "cbc.h"
#include "hmac.h"
#include "sha3.h"
#include "chacha.h"
#include "rc4.h"
#include "krb.h"
#include "mlkem.h"
#include "rsa.h"

static unsigned char g_key[32], g_msg[1000], g_out[1100], g_tag[64];
static unsigned char g_seed[64], g_ek[1184], g_dk[2400], g_ct[1088], g_ss[32];

/* an RSA key of 1024 bits (mk_rsa_vectors.py's make_key, seed 7): n, e, d,
 * p, q, dp, dq, qinv - the size keeps Valgrind's run short; the code is
 * the same for every size */
static const char *const k_rsa[8] = {
    /* n */
    "deea09d1f2963929e00a588f61450939ed31e5ca042e52232be947e5b5aadf606c85e7a09d2121426ee7d6430ccb2608"
    "a8c2991d8c5759ae777cb25724a86791916f83efa3530dcbc494ba230f31140b64e39389f2f1b06a67738b97a9e5d5ff"
    "7dac927a9ea1b5948a2763a73eeb6524c9e078cf54d326667789e29a69d9dcb1",
    /* e */
    "010001",
    /* d */
    "0edbf5bddea07c2cc20c1a816b43db74b6aea0f15594436228110fbb7c9fc86e6069902a451322690fe4c923f4d03d67"
    "ae1d33b0f42c15f4b2ef1761c6f6295a1b3654b3d2222a3a1615bfb577b2437fa24b4a75baf30fa21326de1627ee14e3"
    "27b00f37d087c4b0d9c8d96137b3cf61c1236ccd3666f1f6708c6e969b55a309",
    /* p */
    "df27b474402615f619baa4a49f0ac0170928ca2ceca468e9ce6ba18b8ad12fc9a0d4f2e345ffb65d9f9bc6d3adae2c57"
    "eafd6a994409a2329ef50006a43e3769",
    /* q */
    "ffb941d2b225999d15f5b42d2c57fad0d64b960d01374711cc63bbb911eeded90770623545be83c28f87425fb9c25afb"
    "6989b3ac88ec029f9873a6aa03d75a09",
    /* dp */
    "c8cc36716083a4c144d7906cdcfb546ba5ff4124f96edb447f4c94193739121211196cd11adc84e16bcc45359613a2ad"
    "1db318277f7457b1cb1cd40025ec21f9",
    /* dq */
    "17bc574aba34593cc66406f44670681c68379dd6d92d0b50b09af53aa95a759ec95cfa109dc7a02d37eb4312e5880faf"
    "d44ceebb6dfe1204443f3fd1fa074c19",
    /* qinv */
    "abd5346b7071cac23f6abd37f55f345e330100525d4968fedde1fea579b05357e14473bc3612b37708d69d78b494a4e5"
    "0e0f16b14cfd41d33796777c07dc38b4",
};

static void secret(void *p, size_t n)
{
    (void) VALGRIND_MAKE_MEM_UNDEFINED(p, n);
}

/* fresh secrets of known shape (the values do not matter to memcheck, only
 * that they are marked) */
static void fresh(void)
{
    size_t i;
    for (i = 0; i < sizeof g_key; i++) g_key[i] = (unsigned char) (rnd() & 0xff);
    for (i = 0; i < sizeof g_msg; i++) g_msg[i] = (unsigned char) (rnd() & 0xff);
    secret(g_key, sizeof g_key);
    secret(g_msg, sizeof g_msg);
}

/* the output is written from secrets: it is defined again before the next
 * use, as a caller that sends it would make it public */
static void published_out(void)
{
    (void) VALGRIND_MAKE_MEM_DEFINED(g_out, sizeof g_out);
    (void) VALGRIND_MAKE_MEM_DEFINED(g_tag, sizeof g_tag);
}

/* the control: a branch and an index on a secret byte */
static int control(void)
{
    volatile unsigned int x = 0;
    fresh();
    if (g_key[0] > 100) x = 1;
    g_out[g_key[1]] = (unsigned char) x;
    return 0;
}

int main(int argc, char **argv)
{
    CR$CONTEXT(c);
    unsigned int st;
    g_prog = "ct_test";
    if (argc == 2 && strcmp(argv[1], "--control") == 0) return control();
    st = cr_init(CR$M_PORTABLE) ^ SS$_NORMAL;
    printf("ct_test: %s\n", RUNNING_ON_VALGRIND ? "under Valgrind: every secret-dependent branch or index is reported"
                                                : "not under Valgrind: nothing is checked (make check-ct)");

    fresh();                                                            /* ChaCha20-Poly1305 */
    st |= chacha_new(&c, T32(g_key, 32)) ^ SS$_NORMAL;
    chacha_seal(&c, T32("0123456789ab", 12), T64("header", 6), T64(g_msg, 333), T64(g_out, 333), T32(g_tag, 16));
    chacha_xor(&c, T32("0123456789ab", 12), 7, T64(g_msg, 1000), T64(g_out, 1000));
    chacha_free(&c);
    published_out();
    st |= poly1305_mac(T32(g_key, 32), T64(g_msg, 517), T32(g_tag, 16)) ^ SS$_NORMAL;
    published_out();

    fresh();                                                            /* RC4 */
    st |= rc4_new(&c, T32(g_key, 16)) ^ SS$_NORMAL;
    rc4_crypt(&c, T64(g_msg, 1000), T64(g_out, 1000));
    rc4_rekey(&c, T32(g_key, 5));
    rc4_crypt(&c, T64(g_msg, 77), T64(g_out, 77));
    rc4_free(&c);
    published_out();

    fresh();                                                            /* rc4-hmac */
    st |= krb_new(&c, KRB$K_RC4_HMAC, T32(g_key, 16), 7) ^ SS$_NORMAL;
    krb_encrypt(&c, T32(g_key + 16, 8), T64(g_msg, 200), T64(g_out, 224));
    krb_checksum(&c, T64(g_msg, 300), T32(g_tag, 16));
    krb_free(&c);
    published_out();

    fresh();                                                            /* AES, GCM, CBC: portable */
    st |= aes_new(&c, T32(g_key, 32)) ^ SS$_NORMAL;
    aes_encrypt(&c, T32(g_msg, 16), T32(g_out, 16));
    aes_cbc_encrypt(&c, T32("0123456789abcdef", 16), T64(g_msg, 64), T64(g_out, 64));
    aes_free(&c);
    published_out();
    st |= gcm_new(&c, T32(g_key, 16)) ^ SS$_NORMAL;
    gcm_seal(&c, T32("0123456789ab", 12), T64("header", 6), T64(g_msg, 100), T64(g_out, 100), T32(g_tag, 16));
    gcm_free(&c);
    published_out();

    fresh();                                                            /* ML-KEM-768 */
    st |= mlkem_keygen(MLKEM$K_768, T32(g_seed, 64), T32(g_ek, 1184), T32(g_dk, 2400)) ^ SS$_NORMAL;
    st |= mlkem_encaps(MLKEM$K_768, T32(g_ek, 1184), T32(g_key, 32), T32(g_ct, 1088), T32(g_ss, 32)) ^ SS$_NORMAL;
    (void) VALGRIND_MAKE_MEM_DEFINED(g_ct, sizeof g_ct);
    secret(g_dk, 1152);                                                 /* s                        */
    secret(g_dk + 2368, 32);                                            /* z                        */
    st |= mlkem_decaps(MLKEM$K_768, T32(g_dk, 2400), T32(g_ct, 1088), T32(g_ss, 32)) ^ SS$_NORMAL;
    g_ct[500] ^= 1;                                                     /* forged: implicit rejection */
    st |= mlkem_decaps(MLKEM$K_768, T32(g_dk, 2400), T32(g_ct, 1088), T32(g_ss, 32)) ^ SS$_NORMAL;
    (void) VALGRIND_MAKE_MEM_DEFINED(g_ss, sizeof g_ss);

    {                                                                   /* RSA */
        unsigned char *kp[8];
        size_t ln[8], i;
        unsigned int r;
        for (i = 0; i < 8; i++) kp[i] = unhex(k_rsa[i], &ln[i]);
        fresh();
        secret(kp[2], ln[2]);                                           /* d                        */
        secret(kp[3] + 1, ln[3] - 2);                                   /* p, q but their first and */
        secret(kp[4] + 1, ln[4] - 2);                                   /* last bytes: their length */
        for (i = 5; i < 8; i++) secret(kp[i], ln[i]);                   /* and oddness are public   */
        secret(g_seed, 64);
        st |= rsa_private_new(&c, T64(kp[0], ln[0]), T64(kp[1], ln[1]), T64(kp[2], ln[2]), T64(kp[3], ln[3]),
                              T64(kp[4], ln[4]), T64(kp[5], ln[5]), T64(kp[6], ln[6]), T64(kp[7], ln[7]),
                              T64(g_seed, 64)) ^ SS$_NORMAL;
        st |= rsa_pkcs1_sign(&c, HASH$K_SHA256, T32("0123456789abcdef0123456789abcdef", 32), T64(g_out, 128)) ^
              SS$_NORMAL;
        published_out();
        st |= rsa_pss_sign(&c, HASH$K_SHA256, HASH$K_SHA256, T32("0123456789abcdef0123456789abcdef", 32),
                           T64("salt of 16 bytes", 16), T64(g_out, 128)) ^ SS$_NORMAL;
        published_out();
        st |= rsa_pkcs1_encrypt(&c, T64(g_seed, 32), T64(g_msg, 48), T64(g_ct, 128)) ^ SS$_NORMAL;
        (void) VALGRIND_MAKE_MEM_DEFINED(g_ct, 128);
        st |= rsa_pkcs1_decrypt(&c, T64(g_ct, 128), T64(g_out, 117)) ^ SS$_NORMAL;
        g_ct[50] ^= 1;                                                  /* a bad padding: implicit rejection */
        st |= rsa_pkcs1_decrypt(&c, T64(g_ct, 128), T64(g_out, 117)) ^ SS$_NORMAL;
        published_out();
        st |= rsa_oaep_encrypt(&c, HASH$K_SHA256, HASH$K_SHA1, T64("label", 5), T64(g_seed + 32, 32), T64(g_msg, 60),
                               T64(g_ct, 128)) ^ SS$_NORMAL;
        (void) VALGRIND_MAKE_MEM_DEFINED(g_ct, 128);
        r = rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA1, T64("label", 5), T64(g_ct, 128), T64(g_out, 62));
        (void) VALGRIND_MAKE_MEM_DEFINED(&r, sizeof r);                 /* the status is told by design */
        st |= r ^ SS$_NORMAL;
        g_ct[77] ^= 2;                                                  /* a forgery: CR$_DECRYPT */
        r = rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA1, T64("label", 5), T64(g_ct, 128), T64(g_out, 62));
        (void) VALGRIND_MAKE_MEM_DEFINED(&r, sizeof r);
        st |= r ^ CR$_DECRYPT;
        published_out();
        rsa_free(&c);
        for (i = 0; i < 8; i++) free(kp[i]);
    }

    fresh();                                                            /* HMAC, SHA-2, SHA-3 */
    st |= hmac_digest(HASH$K_SHA256, T32(g_key, 32), T64(g_msg, 300), T32(g_tag, 32)) ^ SS$_NORMAL;
    st |= hmac_digest(HASH$K_SHA512, T32(g_key, 32), T64(g_msg, 300), T32(g_tag, 64)) ^ SS$_NORMAL;
    st |= sha3_digest(SHA3$K_256, T64(g_msg, 300), T64(g_tag, 32)) ^ SS$_NORMAL;
    published_out();

    zone_clean();
    printf("ct_test: done%s\n", st == 0 ? "" : " - but a call failed");
    return st == 0 ? 0 : 1;
}
