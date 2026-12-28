/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * crypto_test.c - tests of the base library's cryptography (Linux test
 * build; a plain C harness, which may use the C library for its own
 * bookkeeping - but fills memory with mem_fill, never memset).
 *
 *   crypto_test <vectors> [--portable]
 *        vectors: the file mk_crypto_vectors.py writes; --portable: the
 *        portable code even where the processor has AES instructions (the
 *        Makefile runs both paths)
 *
 * 1. The published vectors: RFC 1320, RFC 1321, FIPS 180-4 (digests),
 *    RFC 2202 and RFC 4231 (HMAC), RFC 5869 (HKDF), RFC 6070 (PBKDF2),
 *    FIPS 197 (AES), the GCM specification's test cases 1 and 2.
 * 2. The vector file: thousands of inputs against second implementations,
 *    and the published vectors mk_crypto_vectors.py vendors (Wycheproof,
 *    OpenSSL's, MIT krb5's). Digests, SHA-3 and SHAKE, and MACs are
 *    computed twice - in one call, and fed in pieces of random length
 *    (SHAKE's output squeezed in pieces too); ChaCha20-Poly1305 in place as
 *    well; RC4 in pieces of random length, as one stream. The post-quantum
 *    schemes have their own test, pqc_test.c.
 * 3. The memory rules (cr.h): use after free, double free, a context that
 *    never came from the zone, a context descriptor that is not empty, a
 *    layout whose arrays cannot be one block, an
 *    index outside an array in either dimension, an overrun and a double
 *    free of zone memory - each in a child process that must die by a
 *    signal with the report on its standard error. A child that returns
 *    has let the fault through.
 * 4. The other program errors of the interfaces, the same way.
 * 5. The data error of GCM: a changed ciphertext, AAD, IV or tag gives
 *    CR$_BADTAG, and the plaintext string holds zeros, not one byte of what
 *    was decrypted.
 * 6. At the end, the crypto zone: no context left in it, no block ever
 *    found damaged, and LIB$VERIFY_VM_ZONE content with every block
 *    (test_common.h, which pqc_test.c shares).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>

#include "cr.h"
#include "hash.h"
#include "hmac.h"
#include "kdf.h"
#include "aes.h"
#include "gcm.h"
#include "cbc.h"
#include "krb.h"
#include "sha3.h"
#include "chacha.h"
#include "rc4.h"
#include "cr_int.h"   /* the access primitives, for the index tests */
#include "test_common.h"

static unsigned int alg_id(const char *name)
{
    static const struct { const char *n; unsigned int id; } t[] = {
        { "md4", HASH$K_MD4 }, { "md5", HASH$K_MD5 }, { "sha1", HASH$K_SHA1 }, { "sha224", HASH$K_SHA224 },
        { "sha256", HASH$K_SHA256 }, { "sha384", HASH$K_SHA384 }, { "sha512", HASH$K_SHA512 },
        { "sha512_224", HASH$K_SHA512_224 }, { "sha512_256", HASH$K_SHA512_256 }
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(t[i].n, name) == 0) return t[i].id;
    fprintf(stderr, "crypto_test: unknown algorithm %s\n", name);
    exit(2);
}

/* ---- 1. published vectors ---------------------------------------------- */

/* the digest of m in one call, and fed in random pieces (some empty) */
static void digest_both(unsigned int alg, const unsigned char *m, size_t n, unsigned char *one, unsigned char *split)
{
    CR$CONTEXT(h);
    size_t off = 0, dl = hash_len(alg);
    ok_st("hash_digest", hash_digest(alg, T64(m, n), T32(one, dl)));
    ok_st("hash_new", hash_new(&h, alg));
    while (off < n) {
        size_t k = (size_t) (rnd() % 200);
        if (k > n - off) k = n - off;
        hash_add(&h, T64(m + off, k));
        off += k;
    }
    hash_end(&h, T32(split, dl));
    hash_free(&h);
}

static void kat_hash(unsigned int alg, const char *msg, const char *want)
{
    unsigned char one[HASH_MAX], split[HASH_MAX];
    char what[200];
    digest_both(alg, (const unsigned char *) msg, strlen(msg), one, split);
    snprintf(what, sizeof what, "KAT digest alg %u \"%.40s\"", alg, msg);
    check_hex(what, one, hash_len(alg), want);
    check_hex(what, split, hash_len(alg), want);
}

static void kat_million_a(unsigned int alg, const char *want)
{
    unsigned char a[1000], out[HASH_MAX];
    CR$CONTEXT(h);
    int i;
    mem_fill(a, 'a', sizeof a);
    ok_st("hash_new", hash_new(&h, alg));
    for (i = 0; i < 1000; i++) hash_add(&h, T64(a, sizeof a));
    hash_end(&h, T32(out, hash_len(alg)));
    hash_free(&h);
    check_hex("KAT one million times a", out, hash_len(alg), want);
}

static void kat_hmac(unsigned int alg, const unsigned char *key, size_t kl, const char *msg, size_t tl, const char *want)
{
    unsigned char out[HASH_MAX];
    char what[200];
    ok_st("hmac_digest", hmac_digest(alg, T32(key, kl), T64(msg, strlen(msg)), T32(out, tl)));
    snprintf(what, sizeof what, "KAT HMAC alg %u key %zu bytes \"%.30s\"", alg, kl, msg);
    check_hex(what, out, tl, want);
}

static void kat_aes(const char *key, const char *pt, const char *want)
{
    size_t kn, pn;
    unsigned char *k = unhex(key, &kn), *p = unhex(pt, &pn), out[16];
    CR$CONTEXT(a);
    ok_st("aes_new", aes_new(&a, T32(k, kn)));
    aes_encrypt(&a, T32(p, 16), T32(out, 16));
    aes_free(&a);
    check_hex("KAT AES (FIPS 197)", out, 16, want);
    free(k);
    free(p);
}

/* string-to-key: RFC 3962 appendix B (17, 18) and RFC 8009 appendix A (19, 20),
 * as MIT krb5 carries them in src/lib/crypto/crypto_tests/t_str2key.c */
static const struct krb_s2k_kat { unsigned int etype; const char *pw, *salt; unsigned int it; const char *key; } k_s2k[] = {
    { 17, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 1, "42263c6e89f4fc28b8df68ee09799f15" },
    { 18, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 1, "fe697b52bc0d3ce14432ba036a92e65bbb52280990a2fa27883998d72af30161" },
    { 17, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 2, "c651bf29e2300ac27fa469d693bdda13" },
    { 18, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 2, "a2e16d16b36069c135d5e9d2e25f896102685618b95914b467c67622225824ff" },
    { 17, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 1200, "4c01cd46d632d01e6dbe230a01ed642a" },
    { 18, "70617373776f7264", "415448454e412e4d49542e4544557261656275726e", 1200, "55a6ac740ad17b4846941051e1e8b0a7548d93b0ab30a8bc3ff16280382b8c2a" },
    { 17, "70617373776f7264", "1234567878563412", 5, "e9b23d52273747dd5c35cb55be619d8e" },
    { 18, "70617373776f7264", "1234567878563412", 5, "97a4e786be20d81a382d5ebc96d5909cabcdadc87ca48f574504159f16c36e31" },
    { 17, "58585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858", "706173732070687261736520657175616c7320626c6f636b2073697a65", 1200, "59d1bb789a828b1aa54ef9c2883f69ed" },
    { 18, "58585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858", "706173732070687261736520657175616c7320626c6f636b2073697a65", 1200, "89adee3608db8bc71f1bfbfe459486b05618b70cbae22092534e56c553ba4b34" },
    { 17, "5858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858", "7061737320706872617365206578636565647320626c6f636b2073697a65", 1200, "cb8005dc5f90179a7f02104c0018751d" },
    { 18, "5858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858585858", "7061737320706872617365206578636565647320626c6f636b2073697a65", 1200, "d78c5c9cb872a8c9dad4697f0bb5b2d21496c82beb2caeda2112fceea057401b" },
    { 17, "f09d849e", "4558414d504c452e434f4d7069616e697374", 50, "f149c1f2e154a73452d43e7fe62a56e5" },
    { 18, "f09d849e", "4558414d504c452e434f4d7069616e697374", 50, "4b6d9839f84406df1f09cc166db4b83c571848b784a3d6bdc346589a3e393f9e" },
    { 19, "70617373776f7264", "10df9dd783e5bc8acea1730e74355f61415448454e412e4d49542e4544557261656275726e", 32768, "089bca48b105ea6ea77ca5d2f39dc5e7" },
    { 20, "70617373776f7264", "10df9dd783e5bc8acea1730e74355f61415448454e412e4d49542e4544557261656275726e", 32768, "45bd806dbf6a833a9cffc1c94589a222367a79bc21c413718906e9f578a78467" },
    /* rc4-hmac: the NT hash of "password", which every NTLM text quotes */
    { 23, "70617373776f7264", "", 0, "8846f7eaee8fb117ad06bdd830b7586c" },
};
/* encryption: the RFC 8009 appendix A vectors (19, 20) and MIT's own for 17
 * and 18 (t_decrypt.c); the confounder recovered from each, so that the
 * encryption can be compared byte for byte */
static const struct krb_enc_kat { unsigned int etype, usage; const char *key, *conf, *pt, *ct; } k_enc[] = {
    { 17, 0, "5a5c0f0ba54f3828b2195e66ca24a289", "814fc74e38526a9c5922c0ee1677e36d", "",
      "49ff8e11c173d9583a3254fbe7b1f1df36c538e8416784a1672e6676" },
    { 17, 1, "98450e3f3baa13f5c99beb936981b06f", "ad7323404be6a6050419afeea869e71d", "31",
      "f86742f537b35dc2174a4dbaa920faf9042090b065e1ebb1cad9a65394" },
    { 17, 2, "9062430c8cda3388922e6d6a509f5b7a", "94b491f481485b9a0678cd3c4ea386ad", "392062797465737373",
      "68fb9679601f45c78857b2bf820fd6e53eca8d42fd4b1d7024a09205abb7cd2ec26c355d2f" },
    { 17, 3, "033ee6502c54fd23e27791e987983827", "0f3cd5bca51793d06cf4cbf968ff4c09", "31332062797465732062797465",
      "ec366d0327a933bf49330e650e49bc6b974637fe80bf532fe51795b4809718e6194724db948d1fd637" },
    { 17, 4, "dceeb70b3de76562e689226c76429148", "bd251a0c5c1da48d996e66536ed9d8b8", "333020627974657320627974657320627974657320627974657320627974",
      "c96081032d5d8eeb7e32b4089f789d0faa481dea74c0f97cbf3146ddfcf8e800156ecb532fc203e30ff600b63b350939fece510f02d7ff1e7bac" },
    { 18, 0, "17f275f2954f2ed1f90c377ba7f4d6a369aa0136e0bf0c927ad6133c693759a9", "31f0ae6cf52f6d4546a726fff28cfc2a", "",
      "e5094c55ee7b38262e2b044280b069379a95bf95bd8376fb3281b435" },
    { 18, 1, "b9477e1ff0329c0050e20ce6c72d2dff27e8fe541ab0954429a9cb5b4f7b1e2a", "f0ad2bfa4f8793778c7c696984f26cdf", "31",
      "406150b97aeb76d43b36b62cc1ecdfbe6f40e95755e0beb5c27825f3a4" },
    { 18, 2, "b1ae4cd8462aff1677053cc9279aac30b796fb81ce21474dd3ddbcfea4ec76d7", "99201e21f348a16c5a0b13a70e7ce5b2", "392062797465737373",
      "09957aa25fcaf88f7b39e4406e633012d5fea21853f6478da7065caef41fd454a40824eec5" },
    { 18, 3, "e5a72be9b7926c1225bafef9c1872e7ba4cdb2b17893d84abd90acdd8764d966", "303c559dca743b6a2e4482adf2c4a86c", "31332062797465732062797465",
      "d8f1aafeec84587cc3e700a774e56651a6d693e174ec4473b5e6d96f80297a653fb818ad893e719f96" },
    { 18, 4, "f1c795e9248a09338d82c3f8d5b567040b0110736845041347235b1404231398", "e45ca518b42e266ad98e165e706ffb60", "333020627974657320627974657320627974657320627974657320627974",
      "d1137a4d634cfece924dbc3bf6790648bd5cff7de0e7b99460211d0daef3d79a295c688858f3b34b9cbd6eebae81daf6b734d4d498b6714f1c1d" },
    { 19, 2, "3705d96080c17728a0e800eab6e0d23c", "7e5895eaf2672435bad817f545a37148", "",
      "ef85fb890bb8472f4dab20394dca781dad877eda39d50c870c0d5a0a8e48c718" },
    { 19, 2, "3705d96080c17728a0e800eab6e0d23c", "7bca285e2fd4130fb55b1a5c83bc5b24", "000102030405",
      "84d7f30754ed987bab0bf3506beb09cfb55402cef7e6877ce99e247e52d16ed4421dfdf8976c" },
    { 19, 2, "3705d96080c17728a0e800eab6e0d23c", "56ab21713ff62c0a1457200f6fa9948f", "000102030405060708090a0b0c0d0e0f",
      "3517d640f50ddc8ad3628722b3569d2ae07493fa8263254080ea65c1008e8fc295fb4852e7d83e1e7c48c37eebe6b0d3" },
    { 19, 2, "3705d96080c17728a0e800eab6e0d23c", "a7a4e29a4728ce10664fb64e49ad3fac", "000102030405060708090a0b0c0d0e0f1011121314",
      "720f73b18d9859cd6ccb4346115cd336c70f58edc0c4437c5573544c31c813bce1e6d072c186b39a413c2f92ca9b8334a287ffcbfc" },
    { 20, 2, "6d404d37faf79f9df0d33568d320669800eb4836472ea8a026d16b7182460c52", "f764e9fa15c276478b2c7d0c4e5f58e4", "",
      "41f53fa5bfe7026d91faf9be959195a058707273a96a40f0a01960621ac612748b9bbfbe7eb4ce3c" },
    { 20, 2, "6d404d37faf79f9df0d33568d320669800eb4836472ea8a026d16b7182460c52", "b80d3251c1f6471494256ffe712d0b9a", "000102030405",
      "4ed7b37c2bcac8f74f23c1cf07e62bc7b75fb3f637b9f559c7f664f69eab7b6092237526ea0d1f61cb20d69d10f2" },
    { 20, 2, "6d404d37faf79f9df0d33568d320669800eb4836472ea8a026d16b7182460c52", "53bf8a0d105265d4e276428624ce5e63", "000102030405060708090a0b0c0d0e0f",
      "bc47ffec7998eb91e8115cf8d19dac4bbbe2e163e87dd37f49beca92027764f68cf51f14d798c2273f35df574d1f932e40c4ff255b36a266" },
    { 20, 2, "6d404d37faf79f9df0d33568d320669800eb4836472ea8a026d16b7182460c52", "763e65367e864f02f55153c7e3b58af1", "000102030405060708090a0b0c0d0e0f1011121314",
      "40013e2df58e8751957d2878bcd2d6fe101ccfd556cb1eae79db3c3ee86429f2b2a602ac86fef6ecb647d6295fae077a1feb517508d2c16b4192e01f62" },
};
/* checksums: MIT's t_cksums.c (15, 16) and RFC 8009 appendix A (19, 20) */
static const struct krb_ck_kat { unsigned int etype, usage; const char *key, *data, *ck; } k_ck[] = {
    { 17, 3, "9062430c8cda3388922e6d6a509f5b7a", "6569676874206e696e652074656e20656c6576656e207477656c766520746869727465656e", "01a4b088d45628f6946614e3" },
    { 18, 4, "b1ae4cd8462aff1677053cc9279aac30b796fb81ce21474dd3ddbcfea4ec76d7", "666f75727465656e", "e08739e3279e2903ec8e3836" },
    { 19, 2, "3705d96080c17728a0e800eab6e0d23c", "000102030405060708090a0b0c0d0e0f1011121314", "d78367186643d67b411cba9139fc1dee" },
    { 20, 2, "6d404d37faf79f9df0d33568d320669800eb4836472ea8a026d16b7182460c52", "000102030405060708090a0b0c0d0e0f1011121314", "45ee791567eefca37f4ac1e0222de80d43c3bfa06699672a" },
};

static void kat_aes_dec(const char *key, const char *ct, const char *want)
{
    size_t kn, cn;
    unsigned char *k = unhex(key, &kn), *c = unhex(ct, &cn), out[16];
    CR$CONTEXT(a);
    ok_st("aes_new", aes_new(&a, T32(k, kn)));
    aes_decrypt(&a, T32(c, 16), T32(out, 16));
    aes_free(&a);
    check_hex("KAT AES decryption (FIPS 197)", out, 16, want);
    free(k);
    free(c);
}

/* SP 800-38A F.2.1 - F.2.6: CBC-AES128/192/256, encryption and decryption */
static void kat_cbc(const char *key, const char *want)
{
    static const char *pt = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                            "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
    static const unsigned char iv[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    size_t kn, pn, cn;
    unsigned char *k = unhex(key, &kn), *p = unhex(pt, &pn), *c = unhex(want, &cn), out[64];
    CR$CONTEXT(a);
    ok_st("aes_new", aes_new(&a, T32(k, kn)));
    aes_cbc_encrypt(&a, T32(iv, 16), T64(p, 64), T64(out, 64));
    check_hex("KAT CBC encryption (SP 800-38A F.2)", out, 64, want);
    ok_st("aes_cbc_decrypt", aes_cbc_decrypt(&a, T32(iv, 16), T64(out, 64), T64(out, 64)));
    check_hex("KAT CBC decryption (SP 800-38A F.2), in place", out, 64, pt);
    aes_free(&a);
    free(k); free(p); free(c);
}

static void kat_krb(void)
{
    size_t i, n1, n2, n3, n4, n5;
    unsigned char out[512], back[512];
    char what[100];
    CR$CONTEXT(k);
    for (i = 0; i < sizeof k_s2k / sizeof k_s2k[0]; i++) {
        unsigned char *pw = unhex(k_s2k[i].pw, &n1), *salt = unhex(k_s2k[i].salt, &n2);
        ok_st("krb_string_to_key", krb_string_to_key(k_s2k[i].etype, T32(pw, n1), T32(salt, n2), k_s2k[i].it,
                                                     T32(out, krb_key_len(k_s2k[i].etype))));
        snprintf(what, sizeof what, "KAT Kerberos string-to-key, type %u, %u iterations", k_s2k[i].etype, k_s2k[i].it);
        check_hex(what, out, krb_key_len(k_s2k[i].etype), k_s2k[i].key);
        free(pw); free(salt);
    }
    for (i = 0; i < sizeof k_enc / sizeof k_enc[0]; i++) {
        unsigned char *key = unhex(k_enc[i].key, &n1), *conf = unhex(k_enc[i].conf, &n2);
        unsigned char *pt = unhex(k_enc[i].pt, &n3), *ct = unhex(k_enc[i].ct, &n4);
        ok_st("krb_new", krb_new(&k, k_enc[i].etype, T32(key, n1), k_enc[i].usage));
        krb_encrypt(&k, T32(conf, n2), T64(pt, n3), T64(out, n4));
        snprintf(what, sizeof what, "KAT Kerberos encryption, type %u, %zu bytes", k_enc[i].etype, n3);
        check_hex(what, out, n4, k_enc[i].ct);
        check_true(what, krb_decrypt(&k, T64(ct, n4), T64(back, n3)) == SS$_NORMAL && memcmp(back, pt, n3) == 0);
        krb_free(&k);
        free(key); free(conf); free(pt); free(ct);
    }
    for (i = 0; i < sizeof k_ck / sizeof k_ck[0]; i++) {
        unsigned char *key = unhex(k_ck[i].key, &n1), *data = unhex(k_ck[i].data, &n2), *ck = unhex(k_ck[i].ck, &n5);
        ok_st("krb_new", krb_new(&k, k_ck[i].etype, T32(key, n1), k_ck[i].usage));
        krb_checksum(&k, T64(data, n2), T32(out, n5));
        snprintf(what, sizeof what, "KAT Kerberos checksum, type %u", k_ck[i].etype);
        check_hex(what, out, n5, k_ck[i].ck);
        check_true(what, krb_verify(&k, T64(data, n2), T32(ck, n5)) == SS$_NORMAL);
        krb_free(&k);
        free(key); free(data); free(ck);
    }
}

static void published(void)
{
    unsigned char k[131], out[64];
    CR$CONTEXT(g);
    /* RFC 1320 A.5 */
    kat_hash(HASH$K_MD4, "", "31d6cfe0d16ae931b73c59d7e0c089c0");
    kat_hash(HASH$K_MD4, "abc", "a448017aaf21d8525fc10ae87aa6729d");
    kat_hash(HASH$K_MD4, "message digest", "d9130a8164549fe818874806e1c7014b");
    kat_hash(HASH$K_MD4, "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
             "e33b4ddc9c38f2199c3e7b164fcc0536");
    /* RFC 1321 A.5 */
    kat_hash(HASH$K_MD5, "", "d41d8cd98f00b204e9800998ecf8427e");
    kat_hash(HASH$K_MD5, "abc", "900150983cd24fb0d6963f7d28e17f72");
    kat_hash(HASH$K_MD5, "message digest", "f96b697d7cb7938d525a2f31aaf161d0");
    kat_hash(HASH$K_MD5, "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
             "57edf4a22be3c955ac49da2e2107b67a");
    /* FIPS 180-4 examples */
    kat_hash(HASH$K_SHA1, "abc", "a9993e364706816aba3e25717850c26c9cd0d89d");
    kat_hash(HASH$K_SHA1, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
             "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    kat_hash(HASH$K_SHA224, "abc", "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7");
    kat_hash(HASH$K_SHA256, "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    kat_hash(HASH$K_SHA256, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    kat_hash(HASH$K_SHA384, "abc",
             "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
    kat_hash(HASH$K_SHA512, "abc",
             "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
             "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    kat_million_a(HASH$K_MD5, "7707d6ae4e027c70eea2a935c2296f21");
    kat_million_a(HASH$K_SHA1, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    kat_million_a(HASH$K_SHA256, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    kat_million_a(HASH$K_SHA512, "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                                 "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
    /* RFC 2202 and RFC 4231 */
    mem_fill(k, 0x0b, 20);
    kat_hmac(HASH$K_MD5, k, 16, "Hi There", 16, "9294727a3638bb1c13f48ef8158bfc9d");
    kat_hmac(HASH$K_SHA1, k, 20, "Hi There", 20, "b617318655057264e28bc0b6fb378c8ef146be00");
    kat_hmac(HASH$K_SHA256, k, 20, "Hi There", 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    kat_hmac(HASH$K_SHA512, k, 20, "Hi There", 64,
             "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
             "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854");
    mem_fill(k, 0x0c, 20);
    kat_hmac(HASH$K_SHA256, k, 20, "Test With Truncation", 16, "a3b6167473100ee06e0c796c2955552b");
    mem_fill(k, 0xaa, 131);
    kat_hmac(HASH$K_SHA256, k, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 32,
             "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    /* RFC 5869 A.1: PRK and OKM */
    {
        static const unsigned char salt[13] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        static const unsigned char info[10] = { 0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9 };
        mem_fill(k, 0x0b, 22);
        ok_st("hkdf_extract", hkdf_extract(HASH$K_SHA256, T32(salt, 13), T32(k, 22), T32(out, 32)));
        check_hex("KAT HKDF-Extract (RFC 5869 A.1)", out, 32, "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");
        ok_st("hkdf", hkdf(HASH$K_SHA256, T32(salt, 13), T32(k, 22), T32(info, 10), T32(out, 42)));
        check_hex("KAT HKDF (RFC 5869 A.1)", out, 42,
                  "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    }
    /* RFC 6070: PBKDF2-HMAC-SHA1 */
    ok_st("pbkdf2", pbkdf2(HASH$K_SHA1, T32("password", 8), T32("salt", 4), 1, T32(out, 20)));
    check_hex("KAT PBKDF2 c=1 (RFC 6070)", out, 20, "0c60c80f961f0e71f3a9b524af6012062fe037a6");
    ok_st("pbkdf2", pbkdf2(HASH$K_SHA1, T32("password", 8), T32("salt", 4), 2, T32(out, 20)));
    check_hex("KAT PBKDF2 c=2 (RFC 6070)", out, 20, "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");
    ok_st("pbkdf2", pbkdf2(HASH$K_SHA1, T32("password", 8), T32("salt", 4), 4096, T32(out, 20)));
    check_hex("KAT PBKDF2 c=4096 (RFC 6070)", out, 20, "4b007901b765489abead49d926f721d065a429c1");
    /* FIPS 197 Appendix B and C.1 - C.3 */
    kat_aes("2b7e151628aed2a6abf7158809cf4f3c", "3243f6a8885a308d313198a2e0370734", "3925841d02dc09fbdc118597196a0b32");
    kat_aes("000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a");
    kat_aes("000102030405060708090a0b0c0d0e0f1011121314151617", "00112233445566778899aabbccddeeff",
            "dda97ca4864cdfe06eaf70a0ec0d7191");
    kat_aes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff",
            "8ea2b7ca516745bfeafc49904b496089");
    /* GCM specification (McGrew, Viega), test cases 1 and 2: K = 0, IV = 0 */
    mem_fill(k, 0, 32);
    ok_st("gcm_new", gcm_new(&g, T32(k, 16)));
    gcm_seal(&g, T32(k, 12), T64(k, 0), T64(k, 0), T64(out, 0), T32(out, 16));
    check_hex("KAT GCM test case 1 tag", out, 16, "58e2fccefa7e3061367f1d57a4e7455a");
    gcm_seal(&g, T32(k, 12), T64(k, 0), T64(k + 16, 16), T64(out, 16), T32(out + 16, 16));
    check_hex("KAT GCM test case 2 ciphertext", out, 16, "0388dace60b6a392f328c2b971b2fe78");
    check_hex("KAT GCM test case 2 tag", out + 16, 16, "ab6e47d42cec13bdf53a67b21257bddf");
    gcm_free(&g);
    /* FIPS 197 C.1 - C.3, the inverse cipher */
    kat_aes_dec("000102030405060708090a0b0c0d0e0f", "69c4e0d86a7b0430d8cdb78070b4c55a", "00112233445566778899aabbccddeeff");
    kat_aes_dec("000102030405060708090a0b0c0d0e0f1011121314151617", "dda97ca4864cdfe06eaf70a0ec0d7191",
                "00112233445566778899aabbccddeeff");
    kat_aes_dec("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "8ea2b7ca516745bfeafc49904b496089",
                "00112233445566778899aabbccddeeff");
    kat_cbc("2b7e151628aed2a6abf7158809cf4f3c",
            "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"
            "73bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7");
    kat_cbc("8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b",
            "4f021db243bc633d7178183a9fa071e8b4d9ada9ad7dedf4e5e738763f69145a"
            "571b242012fb7ae07fa9baac3df102e008b0e27988598881d920a9e64f5615cd");
    kat_cbc("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4",
            "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d"
            "39f23369a9d9bacfa530e26304231461b2eb05e2c39be9fcda6c19078c6a9d1b");
    kat_krb();
}

/* ---- 2. vectors of the second implementations --------------------------- */

/* an X line: the SHA-3 digest or SHAKE output of the message in one call, and
 * with the message fed in random pieces (some empty) into a sponge that has
 * served another message before - and for SHAKE squeezed in random pieces */
static void vec_sha3(char **f, long line)
{
    static const struct { const char *n; unsigned int id; } t[] = {
        { "sha3_224", SHA3$K_224 }, { "sha3_256", SHA3$K_256 }, { "sha3_384", SHA3$K_384 },
        { "sha3_512", SHA3$K_512 }, { "shake_128", SHA3$K_SHAKE128 }, { "shake_256", SHA3$K_SHAKE256 }
    };
    size_t mn, on, i, off = 0, q;
    unsigned int fn = 0;
    unsigned char *m = unhex(f[2], &mn), *o = unhex(f[3], &on), *one = malloc(on), *split = malloc(on);
    unsigned char prior[64];
    char what[96];
    CR$CONTEXT(s);
    for (i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(t[i].n, f[1]) == 0) fn = t[i].id;
    if (fn == 0) {
        fprintf(stderr, "crypto_test: unknown function %s\n", f[1]);
        exit(2);
    }
    ok_st("sha3_digest", sha3_digest(fn, T64(m, mn), T64(one, on)));
    ok_st("sha3_new", sha3_new(&s, fn));
    sha3_add(&s, T64("other message", 13));
    if (fn == SHA3$K_SHAKE128 || fn == SHA3$K_SHAKE256) {
        sha3_squeeze(&s, T64(prior, 7));
        sha3_reset(&s);
    } else {
        sha3_end(&s, T32(prior, sha3_len(fn)));
    }
    while (off < mn) {
        q = (size_t) (rnd() % 200);
        if (q > mn - off) q = mn - off;
        sha3_add(&s, T64(m + off, q));
        off += q;
    }
    if (fn == SHA3$K_SHAKE128 || fn == SHA3$K_SHAKE256) {
        for (off = 0; off < on; off += q) {
            q = (size_t) (rnd() % 170);
            if (q > on - off) q = on - off;
            sha3_squeeze(&s, T64(split + off, q));
        }
    } else {
        sha3_end(&s, T32(split, on));
    }
    sha3_free(&s);
    snprintf(what, sizeof what, "vector line %ld (%s, %zu bytes)", line, f[1], mn);
    check_hex(what, one, on, f[3]);
    check_hex(what, split, on, f[3]);
    free(m); free(o); free(one); free(split);
}

static void vec_gcm(char **f, long line)
{
    size_t kn, ivn, an, pn, cn, tn;
    unsigned char *k = unhex(f[1], &kn), *iv = unhex(f[2], &ivn), *aad = unhex(f[3], &an);
    unsigned char *pt = unhex(f[4], &pn), *ct = unhex(f[5], &cn), *tag = unhex(f[6], &tn);
    unsigned char *c2 = malloc(pn + 1), *p2 = malloc(pn + 1), t2[16];
    CR$CONTEXT(g);
    char what[80];
    unsigned int st;
    ok_st("gcm_new", gcm_new(&g, T32(k, kn)));
    gcm_seal(&g, T32(iv, ivn), T64(aad, an), T64(pt, pn), T64(c2, pn), T32(t2, tn));
    snprintf(what, sizeof what, "vector line %ld (GCM seal, key %zu, iv %zu, %zu bytes)", line, kn, ivn, pn);
    check_hex(what, c2, pn, f[5]);
    check_hex(what, t2, tn, f[6]);
    st = gcm_open(&g, T32(iv, ivn), T64(aad, an), T64(ct, cn), T32(tag, tn), T64(p2, cn));
    snprintf(what, sizeof what, "vector line %ld (GCM open)", line);
    check_true(what, st == SS$_NORMAL);
    check_hex(what, p2, cn, f[4]);
    gcm_free(&g);
    free(k); free(iv); free(aad); free(pt); free(ct); free(tag); free(c2); free(p2);
}

/* a mode both ways, out of place and in place: encryption of the plaintext
 * f[3] must give f[4], decryption of f[4] must give f[3] */
static void vec_mode(char **f, long line, int cts)
{
    size_t kn, ivn, pn, cn;
    unsigned char *k = unhex(f[1], &kn), *iv = unhex(f[2], &ivn), *pt = unhex(f[3], &pn), *ct = unhex(f[4], &cn);
    unsigned char *o = malloc(pn + 1);
    CR$CONTEXT(a);
    char what[80];
    unsigned int st;
    ok_st("aes_new", aes_new(&a, T32(k, kn)));
    snprintf(what, sizeof what, "vector line %ld (%s, key %zu, %zu bytes)", line, cts ? "CTS" : "CBC", kn, pn);
    if (cts) aes_cts_encrypt(&a, T32(iv, 16), T64(pt, pn), T64(o, pn));
    else aes_cbc_encrypt(&a, T32(iv, 16), T64(pt, pn), T64(o, pn));
    check_hex(what, o, pn, f[4]);
    memcpy(o, ct, cn);
    st = cts ? aes_cts_decrypt(&a, T32(iv, 16), T64(o, cn), T64(o, cn)) : aes_cbc_decrypt(&a, T32(iv, 16), T64(o, cn), T64(o, cn));
    check_true(what, st == SS$_NORMAL);
    check_hex(what, o, cn, f[3]);                       /* decrypted in place */
    memcpy(o, pt, pn);
    if (cts) aes_cts_encrypt(&a, T32(iv, 16), T64(o, pn), T64(o, pn));
    else aes_cbc_encrypt(&a, T32(iv, 16), T64(o, pn), T64(o, pn));
    check_hex(what, o, pn, f[4]);                       /* encrypted in place */
    aes_free(&a);
    free(k); free(iv); free(pt); free(ct); free(o);
}

static void vec_krb(char **f, long line)
{
    size_t kn, cfn, pn, cn;
    unsigned int et = (unsigned int) strtoul(f[1], NULL, 10), usage = (unsigned int) strtoul(f[3], NULL, 10);
    unsigned char *k = unhex(f[2], &kn), *cf = unhex(f[4], &cfn), *pt = unhex(f[5], &pn), *ct = unhex(f[6], &cn);
    unsigned char *o = malloc(cn + 1), *p2 = malloc(pn + 1);
    CR$CONTEXT(c);
    char what[96];
    ok_st("krb_new", krb_new(&c, et, T32(k, kn), usage));
    snprintf(what, sizeof what, "vector line %ld (Kerberos type %u, usage %u, %zu bytes)", line, et, usage, pn);
    krb_encrypt(&c, T32(cf, cfn), T64(pt, pn), T64(o, cn));
    check_hex(what, o, cn, f[6]);
    check_true(what, krb_decrypt(&c, T64(ct, cn), T64(p2, pn)) == SS$_NORMAL);
    check_hex(what, p2, pn, f[5]);
    krb_free(&c);
    free(k); free(cf); free(pt); free(ct); free(o); free(p2);
}

/* Y <key> <nonce> <aad> <pt> <ct> <tag> <1|0>: sealed into a buffer and in
 * place; opened into a buffer and in place; a forged line must give
 * CR$_BADTAG and zeros */
static void vec_chacha(char **f, long line)
{
    size_t kn, nn, an, pn, cn, tn;
    unsigned char *k = unhex(f[1], &kn), *n = unhex(f[2], &nn), *a = unhex(f[3], &an), *p = unhex(f[4], &pn);
    unsigned char *c = unhex(f[5], &cn), *t = unhex(f[6], &tn), *o = malloc(pn + 1), tag[16];
    int valid = f[7][0] == '1';
    CR$CONTEXT(x);
    char what[96];
    snprintf(what, sizeof what, "vector line %ld (ChaCha20-Poly1305, %zu bytes%s)", line, pn, valid ? "" : ", forged");
    ok_st("chacha_new", chacha_new(&x, T32(k, kn)));
    if (valid) {
        chacha_seal(&x, T32(n, nn), T64(a, an), T64(p, pn), T64(o, pn), T32(tag, 16));
        check_hex(what, o, pn, f[5]);
        check_hex(what, tag, 16, f[6]);
        mem_move(o, p, pn);
        chacha_seal(&x, T32(n, nn), T64(a, an), T64(o, pn), T64(o, pn), T32(tag, 16));      /* in place */
        check_hex(what, o, pn, f[5]);
        check_true(what, chacha_open(&x, T32(n, nn), T64(a, an), T64(c, cn), T32(t, tn), T64(o, pn)) == SS$_NORMAL);
        check_hex(what, o, pn, f[4]);
        check_true(what, chacha_open(&x, T32(n, nn), T64(a, an), T64(c, cn), T32(t, tn), T64(c, cn)) == SS$_NORMAL);
        check_hex(what, c, cn, f[4]);
    } else {
        mem_fill(o, 0x5a, pn);
        check_true(what, chacha_open(&x, T32(n, nn), T64(a, an), T64(c, cn), T32(t, tn), T64(o, pn)) == CR$_BADTAG);
        check_true(what, all_zero(o, pn));
    }
    chacha_free(&x);
    free(k); free(n); free(a); free(p); free(c); free(t); free(o);
}

/* the counter test that must be refused, for must_die */
static char **g_zline;
static void z_refused(void)
{
    size_t kn, nn, mn;
    unsigned char *k = unhex(g_zline[1], &kn), *n = unhex(g_zline[2], &nn), *m = unhex(g_zline[4], &mn);
    CR$CONTEXT(x);
    chacha_new(&x, T32(k, kn));
    chacha_xor(&x, T32(n, nn), (uint32_t) strtoul(g_zline[3], NULL, 10), T64(m, mn), T64(m, mn));
}

/* Z <key> <nonce> <counter> <in> <out>: into a buffer and in place; "!":
 * a message beyond the counter's end, a program error */
static void vec_chacha20(char **f, long line)
{
    size_t kn, nn, mn;
    unsigned char *k = unhex(f[1], &kn), *n = unhex(f[2], &nn), *m = unhex(f[4], &mn), *o = malloc(mn + 1);
    uint32_t ctr = (uint32_t) strtoul(f[3], NULL, 10);
    CR$CONTEXT(x);
    char what[96];
    snprintf(what, sizeof what, "vector line %ld (ChaCha20 from block %u, %zu bytes)", line, ctr, mn);
    if (strcmp(f[5], "!") == 0) {
        g_zline = f;
        must_die(what, z_refused, "%DSC-F-BUGCHECK");
    } else {
        ok_st("chacha_new", chacha_new(&x, T32(k, kn)));
        chacha_xor(&x, T32(n, nn), ctr, T64(m, mn), T64(o, mn));
        check_hex(what, o, mn, f[5]);
        chacha_xor(&x, T32(n, nn), ctr, T64(m, mn), T64(m, mn));
        check_hex(what, m, mn, f[5]);
        chacha_free(&x);
    }
    free(k); free(n); free(m); free(o);
}

/* R <key> <in> <out>: in one call, and in pieces of random length into the
 * same stream, in place */
static void vec_rc4(char **f, long line)
{
    size_t kn, mn, off = 0, q;
    unsigned char *k = unhex(f[1], &kn), *m = unhex(f[2], &mn), *o = malloc(mn + 1);
    CR$CONTEXT(x);
    char what[96];
    snprintf(what, sizeof what, "vector line %ld (RC4, key %zu, %zu bytes)", line, kn, mn);
    ok_st("rc4_new", rc4_new(&x, T32(k, kn)));
    rc4_crypt(&x, T64(m, mn), T64(o, mn));
    check_hex(what, o, mn, f[3]);
    rc4_rekey(&x, T32(k, kn));
    while (off < mn) {
        q = (size_t) (rnd() % 300);
        if (q > mn - off) q = mn - off;
        rc4_crypt(&x, T64(m + off, q), T64(m + off, q));
        off += q;
    }
    check_hex(what, m, mn, f[3]);
    rc4_free(&x);
    free(k); free(m); free(o);
}

static void vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    long lines = 0;
    if (!f) {
        perror(path);
        exit(2);
    }
    while (getline(&line, &cap, f) > 0) {
        char *fld[8], *s = line, what[96];
        int nf = 0;
        unsigned char one[HASH_MAX], split[HASH_MAX];
        lines++;
        while (nf < 8 && (fld[nf] = strtok(nf ? NULL : s, " \n")) != NULL) nf++;
        if (fld[0][0] == 'H' && nf == 4) {
            size_t mn;
            unsigned char *m = unhex(fld[2], &mn);
            unsigned int alg = alg_id(fld[1]);
            digest_both(alg, m, mn, one, split);
            snprintf(what, sizeof what, "vector line %ld (%s, %zu bytes)", lines, fld[1], mn);
            check_hex(what, one, hash_len(alg), fld[3]);
            check_hex(what, split, hash_len(alg), fld[3]);
            free(m);
        } else if (fld[0][0] == 'M' && nf == 5) {
            size_t kn, mn, tn, off = 0;
            unsigned char *k = unhex(fld[2], &kn), *m = unhex(fld[3], &mn), *t = unhex(fld[4], &tn);
            unsigned int alg = alg_id(fld[1]);
            CR$CONTEXT(x);
            ok_st("hmac_digest", hmac_digest(alg, T32(k, kn), T64(m, mn), T32(one, tn)));
            /* the context is used for two messages, to prove that hmac_end
             * starts the next one from the keyed state */
            ok_st("hmac_new", hmac_new(&x, alg, T32(k, kn)));
            hmac_add(&x, T64("other message", 13));
            hmac_end(&x, T32(split, tn));
            while (off < mn) {
                size_t q = (size_t) (rnd() % 150);
                if (q > mn - off) q = mn - off;
                hmac_add(&x, T64(m + off, q));
                off += q;
            }
            hmac_end(&x, T32(split, tn));
            hmac_free(&x);
            snprintf(what, sizeof what, "vector line %ld (HMAC %s, key %zu)", lines, fld[1], kn);
            check_hex(what, one, tn, fld[4]);
            check_hex(what, split, tn, fld[4]);
            free(k); free(m); free(t);
        } else if (fld[0][0] == 'K' && nf == 6) {
            size_t sn, in, fn, on;
            unsigned char *salt = unhex(fld[2], &sn), *ikm = unhex(fld[3], &in), *info = unhex(fld[4], &fn);
            unsigned char *okm = unhex(fld[5], &on), *got = malloc(on), prk[HASH_MAX];
            unsigned int alg = alg_id(fld[1]);
            ok_st("hkdf", hkdf(alg, T32(salt, sn), T32(ikm, in), T32(info, fn), T32(got, on)));
            snprintf(what, sizeof what, "vector line %ld (HKDF %s, %zu bytes)", lines, fld[1], on);
            check_hex(what, got, on, fld[5]);
            ok_st("hkdf_extract", hkdf_extract(alg, T32(salt, sn), T32(ikm, in), T32(prk, hash_len(alg))));
            ok_st("hkdf_expand", hkdf_expand(alg, T32(prk, hash_len(alg)), T32(info, fn), T32(got, on)));
            check_hex(what, got, on, fld[5]);
            free(salt); free(ikm); free(info); free(okm); free(got);
        } else if (fld[0][0] == 'P' && nf == 6) {
            size_t pn, sn, dn;
            unsigned char *pw = unhex(fld[2], &pn), *salt = unhex(fld[3], &sn), *dk = unhex(fld[5], &dn);
            unsigned char *got = malloc(dn);
            ok_st("pbkdf2", pbkdf2(alg_id(fld[1]), T32(pw, pn), T32(salt, sn), (unsigned int) atoi(fld[4]), T32(got, dn)));
            snprintf(what, sizeof what, "vector line %ld (PBKDF2 %s, c=%s)", lines, fld[1], fld[4]);
            check_hex(what, got, dn, fld[5]);
            free(pw); free(salt); free(dk); free(got);
        } else if (fld[0][0] == 'T' && nf == 6) {
            size_t sn, ln, en, on;
            unsigned char *sec = unhex(fld[2], &sn), *lab = unhex(fld[3], &ln), *seed = unhex(fld[4], &en);
            unsigned char *o = unhex(fld[5], &on), *got = malloc(on);
            ok_st("tls12_prf", tls12_prf(alg_id(fld[1]), T32(sec, sn), T32(lab, ln), T32(seed, en), T32(got, on)));
            snprintf(what, sizeof what, "vector line %ld (TLS 1.2 PRF %s, %zu bytes)", lines, fld[1], on);
            check_hex(what, got, on, fld[5]);
            free(sec); free(lab); free(seed); free(o); free(got);
        } else if (fld[0][0] == 'A' && nf == 4) {
            size_t kn, bn;
            unsigned char *k = unhex(fld[1], &kn), *b = unhex(fld[2], &bn), out[16];
            CR$CONTEXT(a);
            ok_st("aes_new", aes_new(&a, T32(k, kn)));
            aes_encrypt(&a, T32(b, 16), T32(out, 16));
            aes_free(&a);
            snprintf(what, sizeof what, "vector line %ld (AES-%zu)", lines, 8 * kn);
            check_hex(what, out, 16, fld[3]);
            free(k); free(b);
        } else if (fld[0][0] == 'X' && nf == 4) {
            vec_sha3(fld, lines);
        } else if (fld[0][0] == 'G' && nf == 7) {
            vec_gcm(fld, lines);
        } else if (fld[0][0] == 'D' && nf == 4) {
            size_t kn, bn;
            unsigned char *k = unhex(fld[1], &kn), *b = unhex(fld[2], &bn), out[16];
            CR$CONTEXT(a);
            ok_st("aes_new", aes_new(&a, T32(k, kn)));
            aes_decrypt(&a, T32(b, 16), T32(out, 16));
            snprintf(what, sizeof what, "vector line %ld (AES-%zu decryption)", lines, 8 * kn);
            check_hex(what, out, 16, fld[3]);
            aes_decrypt(&a, T32(b, 16), T32(b, 16));
            check_hex(what, b, 16, fld[3]);
            aes_free(&a);
            free(k); free(b);
        } else if ((fld[0][0] == 'C' || fld[0][0] == 'S') && nf == 5) {
            vec_mode(fld, lines, fld[0][0] == 'S');
        } else if (fld[0][0] == 'J' && nf == 6) {
            size_t pn, sn;
            unsigned int et = (unsigned int) strtoul(fld[1], NULL, 10);
            unsigned char *pw = unhex(fld[2], &pn), *s = unhex(fld[3], &sn), out[32];
            ok_st("krb_string_to_key", krb_string_to_key(et, T32(pw, pn), T32(s, sn), (unsigned int) strtoul(fld[4], NULL, 10),
                                                         T32(out, krb_key_len(et))));
            snprintf(what, sizeof what, "vector line %ld (Kerberos string-to-key, type %u)", lines, et);
            check_hex(what, out, krb_key_len(et), fld[5]);
            free(pw); free(s);
        } else if (fld[0][0] == 'E' && nf == 7) {
            vec_krb(fld, lines);
        } else if (fld[0][0] == 'Y' && nf == 8) {
            vec_chacha(fld, lines);
        } else if (fld[0][0] == 'Z' && nf == 6) {
            vec_chacha20(fld, lines);
        } else if (fld[0][0] == 'W' && nf == 4) {
            size_t kn, mn;
            unsigned char *k = unhex(fld[1], &kn), *m = unhex(fld[2], &mn), tag[16];
            ok_st("poly1305_mac", poly1305_mac(T32(k, kn), T64(m, mn), T32(tag, 16)));
            snprintf(what, sizeof what, "vector line %ld (Poly1305, %zu bytes)", lines, mn);
            check_hex(what, tag, 16, fld[3]);
            free(k); free(m);
        } else if (fld[0][0] == 'R' && nf == 4) {
            vec_rc4(fld, lines);
        } else if ((fld[0][0] == 'B' || fld[0][0] == 'N') && nf == (fld[0][0] == 'B' ? 6 : 5)) {
            size_t kn, cn, pn;
            unsigned int et = (unsigned int) strtoul(fld[1], NULL, 10);
            unsigned char *k = unhex(fld[2], &kn), *c = unhex(fld[4], &cn);
            unsigned char *p = malloc(cn + 1);
            CR$CONTEXT(x);
            pn = cn >= krb_overhead(et) ? cn - krb_overhead(et) : 0;
            mem_fill(p, 0x5a, pn);
            ok_st("krb_new", krb_new(&x, et, T32(k, kn), (unsigned int) strtoul(fld[3], NULL, 10)));
            snprintf(what, sizeof what, "vector line %ld (Kerberos type %u decryption%s)", lines, et,
                     fld[0][0] == 'N' ? ", forged" : "");
            if (fld[0][0] == 'B') {
                check_true(what, krb_decrypt(&x, T64(c, cn), T64(p, pn)) == SS$_NORMAL);
                check_hex(what, p, pn, fld[5]);
            } else {
                check_true(what, krb_decrypt(&x, T64(c, cn), T64(p, pn)) == CR$_BADTAG && all_zero(p, pn));
            }
            krb_free(&x);
            free(k); free(c); free(p);
        } else if (fld[0][0] == 'U' && nf == 3) {
            size_t pn;
            unsigned int et = (unsigned int) strtoul(fld[1], NULL, 10);
            unsigned char *pw = unhex(fld[2], &pn), out[32];
            snprintf(what, sizeof what, "vector line %ld (Kerberos type %u: a password that is not UTF-8)", lines, et);
            check_true(what, krb_string_to_key(et, T32(pw, pn), T32("", 0), 0, T32(out, krb_key_len(et))) == CR$_BADKEY);
            free(pw);
        } else if (fld[0][0] == 'Q' && nf == 6) {
            size_t kn, mn, cn;
            unsigned int et = (unsigned int) strtoul(fld[1], NULL, 10);
            unsigned char *k = unhex(fld[2], &kn), *m = unhex(fld[4], &mn), *ck = unhex(fld[5], &cn), out[24];
            CR$CONTEXT(c);
            ok_st("krb_new", krb_new(&c, et, T32(k, kn), (unsigned int) strtoul(fld[3], NULL, 10)));
            krb_checksum(&c, T64(m, mn), T32(out, cn));
            snprintf(what, sizeof what, "vector line %ld (Kerberos checksum, type %u)", lines, et);
            check_hex(what, out, cn, fld[5]);
            check_true(what, krb_verify(&c, T64(m, mn), T32(ck, cn)) == SS$_NORMAL);
            krb_free(&c);
            free(k); free(m); free(ck);
        } else {
            fprintf(stderr, "crypto_test: %s:%ld: bad line\n", path, lines);
            exit(2);
        }
    }
    free(line);
    fclose(f);
    printf("crypto_test: %ld vectors of the second implementations\n", lines);
}

/* ---- 3. and 4. program errors -------------------------------------------- */

/* the memory rules */
static void use_after_free_copy(void)
{
    CR$CONTEXT(h);
    struct dsc$descriptor_a copy;
    hash_new(&h, HASH$K_SHA256);
    mem_move(&copy, &h, sizeof copy);         /* a second descriptor of the same context */
    hash_free(&h);
    hash_add(&copy, T64("x", 1));             /* the zone's memory is zeros now: no context */
}
static void use_after_free_owner(void)
{
    CR$CONTEXT(m);
    hmac_new(&m, HASH$K_SHA256, T32("k", 1));
    hmac_free(&m);
    hmac_add(&m, T64("x", 1));                /* m is empty */
}
static void double_free_owner(void)
{
    CR$CONTEXT(a);
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_free(&a);
    aes_free(&a);
}
static void double_free_copy(void)
{
    CR$CONTEXT(g);
    struct dsc$descriptor_a copy;
    gcm_new(&g, T32("0123456789abcdef", 16));
    mem_move(&copy, &g, sizeof copy);
    gcm_free(&g);
    gcm_free(&copy);
}
static void not_from_zone(void)
{
    /* a descriptor of the caller's own memory, dressed as a context */
    static unsigned char mine[512];
    struct dsc$descriptor_a d;
    mem_fill(&d, 0, sizeof d);
    d.dsc$w_length = (unsigned short) CR$K_SLOT;
    d.dsc$b_dtype = DSC$K_DTYPE_DSC;
    d.dsc$b_class = DSC$K_CLASS_A;
    d.dsc$a_pointer = (char *) mine;
    d.dsc$b_dimct = 1;
    d.dsc$l_arsize = 8 * CR$K_SLOT;
    hash_add(&d, T64("x", 1));
}
static void forged_head(void)
{
    /* a copy of a real context's whole block in the caller's memory, and a
     * descriptor of it: the head's check value is the real block's address,
     * not this one's */
    static unsigned char copy[8192] __attribute__((aligned(16)));
    CR$CONTEXT(h);
    struct dsc$descriptor_a d;
    hash_new(&h, HASH$K_SHA256);
    mem_move(copy, h.dsc$a_pointer, 2048);
    mem_move(&d, &h, sizeof d);
    d.dsc$a_pointer = (char *) copy;
    hash_add(&d, T64("x", 1));
}
static void owner_not_empty(void)
{
    struct dsc$descriptor_a d;
    mem_fill(&d, 0xfe, sizeof d);             /* an uninitialised descriptor */
    hash_new(&d, HASH$K_SHA1);
}
/* Layouts whose arrays cannot be one block of the zone (cr_ctx_new). The
 * first is the one a 32-bit size_t gets wrong: 65536 by 65536 quadwords
 * are 2^35 bytes, which is 0 in 32 bits - the size is therefore computed
 * in 64. The second is four matrices of 2^29 bytes: each could be a block,
 * the first three fit together, the fourth does not. */
static void layout_matrix_too_large(void)
{
    static const unsigned int lay[] = { DSC$K_DTYPE_QU, 65536, 65536 };
    CR$TABLE(ld, DSC$K_DTYPE_LU, 4, lay);
    CR$CONTEXT(c);
    (void) cr_ctx_new(&c, BLK$K_HASH, &ld);
}
static void layout_sum_too_large(void)
{
    static const unsigned int lay[] = { DSC$K_DTYPE_QU, 8192, 8192, DSC$K_DTYPE_QU, 8192, 8192,
                                        DSC$K_DTYPE_QU, 8192, 8192, DSC$K_DTYPE_QU, 8192, 8192 };
    CR$TABLE(ld, DSC$K_DTYPE_LU, 4, lay);
    CR$CONTEXT(c);
    (void) cr_ctx_new(&c, BLK$K_HASH, &ld);
}
static void index_outside(void)
{
    static const uint64_t tab[4] = { 1, 2, 3, 4 };
    CR$TABLE(td, DSC$K_DTYPE_QU, 8, tab);
    (void) cr_q(&td, 4);                      /* one past the end */
}
static void index_outside_2d(void)
{
    /* row 0, column 8 of an 8-column matrix: inside the array's bytes (it is
     * row 1, column 0), outside its second dimension */
    static uint64_t m[2][8] __attribute__((aligned(16)));
    cr_dsc_a2 d;
    mem_fill(&d, 0, sizeof d);
    d.dsc$w_length = 8;
    d.dsc$b_dtype = DSC$K_DTYPE_QU;
    d.dsc$b_class = DSC$K_CLASS_A;
    d.dsc$a_pointer = (char *) m;
    *(unsigned char *) &d.dsc$b_aflags = DSC$M_FL_COEFF | DSC$M_FL_BOUNDS;
    d.dsc$b_dimct = 2;
    d.dsc$l_arsize = sizeof m;
    d.dsc$a_a0 = (char *) m;
    d.dsc$l_m[0] = 2;
    d.dsc$l_m[1] = 8;
    d.dsc$bounds[0].dsc$l_u = 1;
    d.dsc$bounds[1].dsc$l_u = 7;
    (void) cr_q2((const struct dsc$descriptor_a *) (const void *) &d, 0, 8);
}
static void zone_overrun(void)
{
    unsigned int zone = 0;
    static const $DESCRIPTOR(zn, "OVERRUN");
    unsigned char *p;
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    p = zalloc(zone, 16);
    p[16] = 1;                                /* one byte past the end: the trailer */
    zfree(zone, p);
}
static void zone_double_free(void)
{
    unsigned int zone = 0;
    static const $DESCRIPTOR(zn, "TWICE");
    void *p;
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    p = zalloc(zone, 16);
    zfree(zone, p);
    zfree(zone, p);
}
static void init_twice(void)
{
    cr_init(0);
}

/* the other program errors */
static void bad_alg(void)
{
    CR$CONTEXT(h);
    hash_new(&h, 99);
}
static void short_digest(void)
{
    unsigned char d[32];
    hash_digest(HASH$K_SHA256, T64("x", 1), T32(d, 31));
}
static void short_mac(void)
{
    unsigned char m[64];
    hmac_digest(HASH$K_SHA256, T32("k", 1), T64("x", 1), T32(m, 15));
}
static void bad_descriptor(void)
{
    struct dsc$descriptor d;
    CR$CONTEXT(h);
    d.dsc$w_length = 3;
    d.dsc$b_dtype = DSC$K_DTYPE_T;
    d.dsc$b_class = 99;
    d.dsc$a_pointer = (char *) "abc";
    hash_new(&h, HASH$K_SHA1);
    hash_add_dx(&h, &d);
}
static void hkdf_too_long(void)
{
    static unsigned char big[255 * 32 + 1];
    hkdf_expand(HASH$K_SHA256, T32(big, 32), T32("", 0), T32(big, sizeof big));
}
static void pbkdf2_no_iterations(void)
{
    unsigned char dk[20];
    pbkdf2(HASH$K_SHA1, T32("p", 1), T32("s", 1), 0, T32(dk, 20));
}
static void prf_md5(void)
{
    unsigned char o[16];
    tls12_prf(HASH$K_MD5, T32("s", 1), T32("l", 1), T32("x", 1), T32(o, 16));
}
static void aes_key_20(void)
{
    CR$CONTEXT(a);
    aes_new(&a, T32("01234567890123456789", 20));
}
static void gcm_short_tag(void)
{
    CR$CONTEXT(g);
    unsigned char c[4], t[8];
    gcm_new(&g, T32("0123456789abcdef", 16));
    gcm_seal(&g, T32("0123456789ab", 12), T64("", 0), T64("abcd", 4), T64(c, 4), T32(t, 8));
}
static void gcm_length_mismatch(void)
{
    CR$CONTEXT(g);
    unsigned char c[3], t[16];
    gcm_new(&g, T32("0123456789abcdef", 16));
    gcm_seal(&g, T32("0123456789ab", 12), T64("", 0), T64("abcd", 4), T64(c, 3), T32(t, 16));
}

static void aes_decrypt_15(void)
{
    CR$CONTEXT(a);
    unsigned char b[16];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_decrypt(&a, T32(b, 15), T32(b, 15));
}
static void cbc_partial_block(void)
{
    CR$CONTEXT(a);
    unsigned char b[17];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cbc_encrypt(&a, T32("0123456789abcdef", 16), T64(b, 17), T64(b, 17));
}
static void cbc_empty(void)
{
    CR$CONTEXT(a);
    unsigned char b[1];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cbc_encrypt(&a, T32("0123456789abcdef", 16), T64(b, 0), T64(b, 0));
}
static void cbc_short_iv(void)
{
    CR$CONTEXT(a);
    unsigned char b[16];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cbc_decrypt(&a, T32("0123456789ab", 12), T64(b, 16), T64(b, 16));
}
static void cbc_length_mismatch(void)
{
    CR$CONTEXT(a);
    unsigned char b[48];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cbc_decrypt(&a, T32("0123456789abcdef", 16), T64(b, 32), T64(b + 32, 16));
}
static void cbc_shifted_overlap(void)
{
    CR$CONTEXT(a);
    static unsigned char b[64];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cbc_decrypt(&a, T32("0123456789abcdef", 16), T64(b, 48), T64(b + 16, 48));
}
static void cts_short(void)
{
    CR$CONTEXT(a);
    unsigned char b[15];
    aes_new(&a, T32("0123456789abcdef", 16));
    aes_cts_encrypt(&a, T32("0123456789abcdef", 16), T64(b, 15), T64(b, 15));
}
static void gcm_shifted_overlap(void)
{
    CR$CONTEXT(g);
    static unsigned char b[80];
    unsigned char tag[16];
    gcm_new(&g, T32("0123456789abcdef", 16));
    gcm_seal(&g, T32("0123456789ab", 12), T64("", 0), T64(b, 64), T64(b + 16, 64), T32(tag, 16));
}
static void gcm_aad_in_output(void)
{
    CR$CONTEXT(g);
    static unsigned char b[80];
    unsigned char tag[16];
    gcm_new(&g, T32("0123456789abcdef", 16));
    gcm_open(&g, T32("0123456789ab", 12), T64(b + 40, 16), T64(b, 64), T32(tag, 16), T64(b, 64));
}
static void krb_rc4_exp(void)
{
    CR$CONTEXT(k);
    krb_new(&k, 24, T32("0123456789abcdef", 16), 1);          /* rc4-hmac-exp: not here */
}
static void krb_rc4_short_confounder(void)
{
    CR$CONTEXT(k);
    unsigned char ct[64];
    krb_new(&k, KRB$K_RC4_HMAC, T32("0123456789abcdef", 16), 1);
    krb_encrypt(&k, T32("0123456789abcdef", 16), T64("abc", 3), T64(ct, 3 + 16 + 16));   /* rc4-hmac's is 8 */
}
static void chacha_key_16(void)
{
    CR$CONTEXT(x);
    chacha_new(&x, T32("0123456789abcdef", 16));
}
static void chacha_nonce_8(void)
{
    CR$CONTEXT(x);
    unsigned char o[4], tag[16];
    chacha_new(&x, T32("0123456789abcdef0123456789abcdef", 32));
    chacha_seal(&x, T32("01234567", 8), T64("", 0), T64("abcd", 4), T64(o, 4), T32(tag, 16));
}
static void chacha_tag_12(void)
{
    CR$CONTEXT(x);
    unsigned char o[4], tag[16];
    chacha_new(&x, T32("0123456789abcdef0123456789abcdef", 32));
    chacha_seal(&x, T32("0123456789ab", 12), T64("", 0), T64("abcd", 4), T64(o, 4), T32(tag, 12));
}
static void chacha_shifted_overlap(void)
{
    CR$CONTEXT(x);
    static unsigned char b[80];
    unsigned char tag[16];
    chacha_new(&x, T32("0123456789abcdef0123456789abcdef", 32));
    chacha_seal(&x, T32("0123456789ab", 12), T64("", 0), T64(b, 64), T64(b + 1, 64), T32(tag, 16));
}
static void chacha_aad_in_output(void)
{
    CR$CONTEXT(x);
    static unsigned char b[80];
    unsigned char tag[16];
    chacha_new(&x, T32("0123456789abcdef0123456789abcdef", 32));
    chacha_seal(&x, T32("0123456789ab", 12), T64(b + 8, 8), T64(b, 32), T64(b, 32), T32(tag, 16));
}
static void chacha_length_mismatch(void)
{
    CR$CONTEXT(x);
    unsigned char o[8], tag[16];
    chacha_new(&x, T32("0123456789abcdef0123456789abcdef", 32));
    chacha_open(&x, T32("0123456789ab", 12), T64("", 0), T64("abcd", 4), T32(tag, 16), T64(o, 5));
}
static void poly1305_key_16(void)
{
    unsigned char tag[16];
    poly1305_mac(T32("0123456789abcdef", 16), T64("abc", 3), T32(tag, 16));
}
static void rc4_key_0(void)
{
    CR$CONTEXT(x);
    rc4_new(&x, T32("", 0));
}
static void rc4_key_257(void)
{
    CR$CONTEXT(x);
    static unsigned char k[257];
    rc4_new(&x, T32(k, 257));
}
static void rc4_shifted_overlap(void)
{
    CR$CONTEXT(x);
    static unsigned char b[80];
    rc4_new(&x, T32("key", 3));
    rc4_crypt(&x, T64(b + 2, 64), T64(b, 64));
}
static void rc4_use_after_free(void)
{
    CR$CONTEXT(x);
    struct dsc$descriptor_a copy;
    unsigned char b[4];
    rc4_new(&x, T32("key", 3));
    mem_move(&copy, &x, sizeof copy);
    rc4_free(&x);
    rc4_crypt(&copy, T64("abcd", 4), T64(b, 4));
}
static void krb_key_32_for_17(void)
{
    CR$CONTEXT(k);
    krb_new(&k, KRB$K_AES128_CTS_HMAC_SHA1_96, T32("0123456789abcdef0123456789abcdef", 32), 1);
}
static void krb_s2k_key_length(void)
{
    unsigned char key[16];
    krb_string_to_key(KRB$K_AES256_CTS_HMAC_SHA1_96, T32("p", 1), T32("s", 1), 1, T32(key, 16));
}
static void krb_short_confounder(void)
{
    CR$CONTEXT(k);
    unsigned char ct[64];
    krb_new(&k, KRB$K_AES128_CTS_HMAC_SHA256_128, T32("0123456789abcdef", 16), 1);
    krb_encrypt(&k, T32("0123456789abcde", 15), T64("abc", 3), T64(ct, 3 + 16 + 16));
}
static void krb_wrong_ct_length(void)
{
    CR$CONTEXT(k);
    unsigned char ct[64];
    krb_new(&k, KRB$K_AES128_CTS_HMAC_SHA1_96, T32("0123456789abcdef", 16), 1);
    krb_encrypt(&k, T32("0123456789abcdef", 16), T64("abc", 3), T64(ct, 3 + 16 + 16));   /* the MAC is 12 */
}
static void krb_overlap(void)
{
    CR$CONTEXT(k);
    static unsigned char buf[128];
    krb_new(&k, KRB$K_AES256_CTS_HMAC_SHA384_192, T32("0123456789abcdef0123456789abcdef", 32), 1);
    krb_encrypt(&k, T32("0123456789abcdef", 16), T64(buf + 16, 40), T64(buf, 40 + 16 + 24));
}
static void krb_checksum_length(void)
{
    CR$CONTEXT(k);
    unsigned char ck[24];
    krb_new(&k, KRB$K_AES256_CTS_HMAC_SHA384_192, T32("0123456789abcdef0123456789abcdef", 32), 1);
    krb_checksum(&k, T64("data", 4), T32(ck, 16));
}
static void krb_use_after_free(void)
{
    CR$CONTEXT(k);
    struct dsc$descriptor_a copy;
    unsigned char ck[12];
    krb_new(&k, KRB$K_AES128_CTS_HMAC_SHA1_96, T32("0123456789abcdef", 16), 1);
    mem_move(&copy, &k, sizeof copy);
    krb_free(&k);
    krb_checksum(&copy, T64("data", 4), T32(ck, 12));
}

static void before_init(void)
{
    CR$CONTEXT(h);
    hash_new(&h, HASH$K_SHA256);
}

static void program_errors(void)
{
    printf("crypto_test: the memory rules (cr.h)\n");
    must_die("use after free, through a copy of the descriptor", use_after_free_copy, "%DSC-F-BUGCHECK");
    must_die("use after free, through the owner's descriptor", use_after_free_owner, "%DSC-F-BUGCHECK");
    must_die("double free, through the owner's descriptor", double_free_owner, "%DSC-F-BUGCHECK");
    must_die("double free, through a copy of the descriptor", double_free_copy, "%DSC-F-BUGCHECK");
    must_die("caller's memory described as a context", not_from_zone, "%DSC-F-BUGCHECK");
    must_die("copy of a real context in caller's memory", forged_head, "%DSC-F-BUGCHECK");
    must_die("context descriptor not empty for _new", owner_not_empty, "%DSC-F-BUGCHECK");
    must_die("layout with a matrix of 2^35 bytes", layout_matrix_too_large, "arrays do not fit a zone block");
    must_die("layout whose arrays fit one by one, not together", layout_sum_too_large, "arrays do not fit a zone block");
    must_die("index one past the end of an array", index_outside, "%DSC-F-BUGCHECK");
    must_die("column outside a matrix, inside its bytes", index_outside_2d, "%DSC-F-BUGCHECK");
    must_die("zone memory overrun by one byte", zone_overrun, "%DSC-F-BUGCHECK|%VRT-F-BADTAGVAL");
    must_die("zone memory freed twice", zone_double_free, "%DSC-F-BUGCHECK|%VRT-F-");
    must_die("cr_init a second time", init_twice, "%DSC-F-BUGCHECK");
    printf("crypto_test: the other program errors\n");
    must_die("unknown hash algorithm", bad_alg, "%DSC-F-BUGCHECK");
    must_die("digest string of the wrong length", short_digest, "%DSC-F-BUGCHECK");
    must_die("MAC truncated below half the digest", short_mac, "%DSC-F-BUGCHECK");
    must_die("invalid descriptor", bad_descriptor, "%DSC-F-BADDSC");
    must_die("HKDF output longer than 255 digests", hkdf_too_long, "%DSC-F-BUGCHECK");
    must_die("PBKDF2 with no iterations", pbkdf2_no_iterations, "%DSC-F-BUGCHECK");
    must_die("TLS 1.2 PRF with MD5", prf_md5, "%DSC-F-BUGCHECK");
    must_die("AES key of 20 bytes", aes_key_20, "%DSC-F-BUGCHECK");
    must_die("GCM tag of 8 bytes", gcm_short_tag, "%DSC-F-BUGCHECK");
    must_die("GCM output of another length", gcm_length_mismatch, "%DSC-F-BUGCHECK");
    must_die("GCM output overlapping the input, shifted", gcm_shifted_overlap, "%DSC-F-BUGCHECK");
    must_die("GCM AAD inside the output", gcm_aad_in_output, "%DSC-F-BUGCHECK");
    must_die("AES block of 15 bytes to decrypt", aes_decrypt_15, "%DSC-F-BUGCHECK");
    must_die("CBC plaintext of 17 bytes", cbc_partial_block, "%DSC-F-BUGCHECK");
    must_die("CBC plaintext of no bytes", cbc_empty, "%DSC-F-BUGCHECK");
    must_die("CBC IV of 12 bytes", cbc_short_iv, "%DSC-F-BUGCHECK");
    must_die("CBC output of another length", cbc_length_mismatch, "%DSC-F-BUGCHECK");
    must_die("CBC output overlapping the input, shifted", cbc_shifted_overlap, "%DSC-F-BUGCHECK");
    must_die("CTS plaintext shorter than a block", cts_short, "%DSC-F-BUGCHECK");
    must_die("Kerberos type 24 (rc4-hmac-exp)", krb_rc4_exp, "%DSC-F-BUGCHECK");
    must_die("rc4-hmac confounder of 16 bytes", krb_rc4_short_confounder, "%DSC-F-BUGCHECK");
    must_die("ChaCha20 key of 16 bytes", chacha_key_16, "%DSC-F-BUGCHECK");
    must_die("ChaCha20-Poly1305 nonce of 8 bytes", chacha_nonce_8, "%DSC-F-BUGCHECK");
    must_die("ChaCha20-Poly1305 tag of 12 bytes", chacha_tag_12, "%DSC-F-BUGCHECK");
    must_die("ChaCha20-Poly1305 output overlapping the input, shifted", chacha_shifted_overlap, "%DSC-F-BUGCHECK");
    must_die("ChaCha20-Poly1305 AAD inside the output", chacha_aad_in_output, "%DSC-F-BUGCHECK");
    must_die("ChaCha20-Poly1305 output of another length", chacha_length_mismatch, "%DSC-F-BUGCHECK");
    must_die("Poly1305 key of 16 bytes", poly1305_key_16, "%DSC-F-BUGCHECK");
    must_die("RC4 key of no bytes", rc4_key_0, "%DSC-F-BUGCHECK");
    must_die("RC4 key of 257 bytes", rc4_key_257, "%DSC-F-BUGCHECK");
    must_die("RC4 output overlapping the input, shifted", rc4_shifted_overlap, "%DSC-F-BUGCHECK");
    must_die("RC4 context used after free (a copy)", rc4_use_after_free, "%DSC-F-BUGCHECK");
    must_die("Kerberos key of 32 bytes for type 17", krb_key_32_for_17, "%DSC-F-BUGCHECK");
    must_die("Kerberos string-to-key into the wrong length", krb_s2k_key_length, "%DSC-F-BUGCHECK");
    must_die("Kerberos confounder of 15 bytes", krb_short_confounder, "%DSC-F-BUGCHECK");
    must_die("Kerberos ciphertext of the wrong length", krb_wrong_ct_length, "%DSC-F-BUGCHECK");
    must_die("Kerberos plaintext inside the ciphertext", krb_overlap, "%DSC-F-BUGCHECK");
    must_die("Kerberos checksum string of the wrong length", krb_checksum_length, "%DSC-F-BUGCHECK");
    must_die("Kerberos context used after free (a copy)", krb_use_after_free, "%DSC-F-BUGCHECK");
}

/* ---- 5. the data error of GCM --------------------------------------------- */

static void forgeries(void)
{
    unsigned char key[32], iv[12], aad[20], pt[100], ct[100], tag[16], out[100];
    CR$CONTEXT(g);
    unsigned int st;
    int i;
    for (i = 0; i < 32; i++) key[i] = (unsigned char) (i * 7 + 1);
    for (i = 0; i < 12; i++) iv[i] = (unsigned char) (i + 100);
    for (i = 0; i < 20; i++) aad[i] = (unsigned char) (i * 3);
    for (i = 0; i < 100; i++) pt[i] = (unsigned char) (255 - i);
    ok_st("gcm_new", gcm_new(&g, T32(key, 32)));
    gcm_seal(&g, T32(iv, 12), T64(aad, 20), T64(pt, 100), T64(ct, 100), T32(tag, 16));
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 100), T32(tag, 16), T64(out, 100));
    check_true("GCM: the sealed message opens", st == SS$_NORMAL && memcmp(out, pt, 100) == 0);
    ct[57] ^= 0x01;
    mem_fill(out, 0xaa, sizeof out);
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 100), T32(tag, 16), T64(out, 100));
    check_true("GCM: one bit of the ciphertext changed -> CR$_BADTAG, plaintext zeros", st == CR$_BADTAG && all_zero(out, 100));
    ct[57] ^= 0x01;
    aad[3] ^= 0x80;
    mem_fill(out, 0xaa, sizeof out);
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 100), T32(tag, 16), T64(out, 100));
    check_true("GCM: one bit of the AAD changed -> CR$_BADTAG, plaintext zeros", st == CR$_BADTAG && all_zero(out, 100));
    aad[3] ^= 0x80;
    iv[11] ^= 0x01;
    mem_fill(out, 0xaa, sizeof out);
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 100), T32(tag, 16), T64(out, 100));
    check_true("GCM: another IV -> CR$_BADTAG, plaintext zeros", st == CR$_BADTAG && all_zero(out, 100));
    iv[11] ^= 0x01;
    tag[15] ^= 0x40;
    mem_fill(out, 0xaa, sizeof out);
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 100), T32(tag, 16), T64(out, 100));
    check_true("GCM: one bit of the tag changed -> CR$_BADTAG, plaintext zeros", st == CR$_BADTAG && all_zero(out, 100));
    tag[15] ^= 0x40;
    mem_fill(out, 0xaa, sizeof out);
    st = gcm_open(&g, T32(iv, 12), T64(aad, 20), T64(ct, 99), T32(tag, 16), T64(out, 99));
    check_true("GCM: ciphertext cut by one byte -> CR$_BADTAG", st == CR$_BADTAG && all_zero(out, 99));
    gcm_free(&g);
}

/* the data errors of CBC, CTS and Kerberos: lengths the modes cannot have,
 * and every single changed byte of a Kerberos message or checksum */
static void mode_data_errors(void)
{
    static const unsigned int types[5] = { 17, 18, 19, 20, 23 };
    static const size_t lens[3] = { 5, 16, 40 };          /* one message of two blocks, one of two exactly, one split */
    unsigned char key[32], buf[128], out[128], ct[128], ck[24];
    CR$CONTEXT(a);
    CR$CONTEXT(k);
    size_t i, j, n, h, cl, b;
    char what[120];
    int all;
    for (i = 0; i < 32; i++) key[i] = (unsigned char) (i * 11 + 3);
    for (i = 0; i < sizeof buf; i++) buf[i] = (unsigned char) (i ^ 0x5a);
    ok_st("aes_new", aes_new(&a, T32(key, 16)));
    mem_fill(out, 0xaa, sizeof out);
    all = 1;
    for (n = 0; n < 50; n++) {
        if (n % 16 != 0 || n == 0) {
            all &= aes_cbc_decrypt(&a, T32(key, 16), T64(buf, n), T64(out, n)) == CR$_BADLEN;
        }
    }
    check_true("CBC: ciphertext not in whole blocks, or empty -> CR$_BADLEN", all);
    all = 1;
    for (n = 0; n < 16; n++) all &= aes_cts_decrypt(&a, T32(key, 16), T64(buf, n), T64(out, n)) == CR$_BADLEN;
    check_true("CTS: ciphertext shorter than a block -> CR$_BADLEN", all);
    for (i = 0; i < 50; i++) all &= out[i] == 0xaa;
    check_true("CBC, CTS: output not written on CR$_BADLEN", all);
    aes_free(&a);
    for (i = 0; i < 5; i++) {
        h = krb_mac_len(types[i]);
        ok_st("krb_new", krb_new(&k, types[i], T32(key, krb_key_len(types[i])), 3));
        check_true("Kerberos: ciphertext shorter than confounder and MAC -> CR$_BADLEN",
                   krb_decrypt(&k, T64(buf, krb_confounder_len(types[i]) + h - 1), T64(out, 0)) == CR$_BADLEN);
        for (j = 0; j < 3; j++) {
            n = lens[j];
            cl = n + krb_overhead(types[i]);
            krb_encrypt(&k, T32(key + 8, krb_confounder_len(types[i])), T64(buf, n), T64(ct, cl));
            all = krb_decrypt(&k, T64(ct, cl), T64(out, n)) == SS$_NORMAL && memcmp(out, buf, n) == 0;
            for (b = 0; b < cl; b++) {
                ct[b] ^= (unsigned char) (1u << (b % 8));       /* one bit of every byte, in turn */
                mem_fill(out, 0xaa, sizeof out);
                all &= krb_decrypt(&k, T64(ct, cl), T64(out, n)) == CR$_BADTAG && all_zero(out, n);
                ct[b] ^= (unsigned char) (1u << (b % 8));
            }
            snprintf(what, sizeof what, "Kerberos type %u, %zu bytes: each byte changed -> CR$_BADTAG, plaintext zeros",
                     types[i], n);
            check_true(what, all);
        }
        krb_checksum(&k, T64(buf, 77), T32(ck, h));
        all = krb_verify(&k, T64(buf, 77), T32(ck, h)) == SS$_NORMAL;
        for (j = 0; j < h; j++) {
            ck[j] ^= 0x10;
            all &= krb_verify(&k, T64(buf, 77), T32(ck, h)) == CR$_BADTAG;
            ck[j] ^= 0x10;
        }
        all &= krb_verify(&k, T64(buf, 76), T32(ck, h)) == CR$_BADTAG;
        all &= krb_verify(&k, T64(buf, 77), T32(ck, h - 1)) == CR$_BADTAG;
        all &= krb_verify(&k, T64(buf, 77), T32(buf, 100)) == CR$_BADTAG;
        check_true("Kerberos checksum: changed, cut, too long, other data -> CR$_BADTAG", all);
        krb_free(&k);
    }
}

int main(int argc, char **argv)
{
    unsigned int flags = 0;
    g_prog = "crypto_test";
    if (argc == 3 && strcmp(argv[2], "--portable") == 0) {
        flags = CR$M_PORTABLE;
    } else if (argc != 2) {
        fprintf(stderr, "usage: crypto_test <vectors> [--portable]\n");
        return 2;
    }
    must_die("cryptography used before cr_init", before_init, "%DSC-F-BUGCHECK");
    ok_st("cr_init", cr_init(flags));
    printf("crypto_test: AES and GHASH on %s\n", cr_hardware() ? "the processor's instructions (AES-NI, PCLMULQDQ)"
                                                                : "the portable code");
    published();
    printf("crypto_test: published vectors: %d checks\n", g_pass);
    vectors(argv[1]);
    program_errors();
    forgeries();
    mode_data_errors();
    zone_clean();
    printf("crypto_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
