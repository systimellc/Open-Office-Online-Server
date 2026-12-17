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
 * rsa_test.c - tests of RSA (rsa.c) and of the arithmetic under it (bn.c)
 * (Linux test build; a plain C harness like crypto_test.c, whose helpers
 * it shares through test_common.h).
 *
 *   rsa_test <vectors>
 *        vectors: the file mk_rsa_vectors.py writes.
 *
 * 1. The vector file: Wycheproof's signatures, ciphertexts and keys up to
 *    8192 bits, tlslite-ng's vectors of the implicit rejection, keys made
 *    by OpenSSL and by mk_rsa_vectors.py with every operation on them,
 *    keys that must be refused, and bn.c's arithmetic against Python's
 *    integers (mk_rsa_vectors.py says where each comes from). Every
 *    signature made is compared byte for byte and verified; every
 *    ciphertext made is compared and decrypted again; a decryption's
 *    output beyond the message must be zero.
 * 2. The program errors of the interfaces, each in a child that must die
 *    of it (%DSC-F-BUGCHECK).
 * 3. The data errors: each class of damage to a signature and a
 *    ciphertext - a changed bit, cut or lengthened strings, a value of n
 *    and above - answered CR$_BADSIG, CR$_BADLEN or CR$_DECRYPT, an OAEP
 *    failure with a zeroed output and a message length of 0; the blinding
 *    over many uses of one key (every signature the same); a public key's
 *    and a refused key's context left empty.
 * 4. At the end, the crypto zone: every context freed, no block damaged.
 */
#include "cr.h"
#include "hash.h"
#include "bn.h"
#include "rsa.h"
#include "test_common.h"

#define NF 10
#define MAXK RSA_MAXBYTES

static struct dsc$descriptor_a g_key;            /* the key of the lines that follow    */
static int g_have;
static unsigned char g_seed[48];                 /* blinding seeds: a counter suffices  */
static unsigned int g_seedno;

static unsigned int num(const char *s)
{
    return (unsigned int) strtoul(s, NULL, 10);
}

/* a fresh blinding seed in g_seed (each key its own); SEED() is its
 * descriptor, made in the caller's expression so that it lives as long as
 * the call it is passed to */
static void new_seed(void)
{
    g_seedno++;
    memset(g_seed, 0x5c, sizeof g_seed);
    memcpy(g_seed, &g_seedno, sizeof g_seedno);
}
#define SEED() (new_seed(), T64(g_seed, sizeof g_seed))

/* a context descriptor as CR$CONTEXT leaves it and _free must leave it */
static int ctx_empty(const struct dsc$descriptor_a *c)
{
    return c->dsc$a_pointer == NULL && c->dsc$l_arsize == 0 && c->dsc$w_length == 0;
}

static void drop_key(void)
{
    if (g_have) rsa_free(&g_key);
    g_have = 0;
}

/* The keys of parts 2 and 3: the first private key of 2048 bits in the
 * vector file (its e, d, p, q, dp, dq, qinv as the file has them) and the
 * first key of 1024 bits, public or private. */
static unsigned char g_part[8][MAXK];
static size_t g_plen[8], g_n1024len;
static unsigned char g_n1024[MAXK], g_e1024[MAXK];
static size_t g_e1024len;
static int g_kept;

static void keep(unsigned char **b, const size_t *ln, int n)
{
    int i;
    if (n == 8 && rsa_bits(&g_key) == 2048 && !g_kept) {
        for (i = 0; i < 8; i++) {
            memcpy(g_part[i], b[i], ln[i]);
            g_plen[i] = ln[i];
        }
        g_kept = 1;
    }
    if (rsa_bits(&g_key) == 1024 && g_n1024len == 0) {
        memcpy(g_n1024, b[0], ln[0]);
        g_n1024len = ln[0];
        memcpy(g_e1024, b[1], ln[1]);
        g_e1024len = ln[1];
    }
}

/* the status a decryption line expects: 0, L, R */
static unsigned int want_st(const char *s)
{
    return s[0] == 'L' ? CR$_BADLEN : s[0] == 'R' ? CR$_DECRYPT : SS$_NORMAL;
}

/* ---- 1. the vector file --------------------------------------------------- */

static void vec_key(char **f, int nf, long line)
{
    char what[96];
    size_t ln[8];
    unsigned char *b[8];
    unsigned int st;
    int i, n = nf - 1;
    snprintf(what, sizeof what, "vector line %ld (%s)", line, f[0]);
    for (i = 0; i < n; i++) b[i] = unhex(f[1 + i], &ln[i]);
    drop_key();
    if (n == 8) {
        st = rsa_private_new(&g_key, T64(b[0], ln[0]), T64(b[1], ln[1]), T64(b[2], ln[2]), T64(b[3], ln[3]),
                             T64(b[4], ln[4]), T64(b[5], ln[5]), T64(b[6], ln[6]), T64(b[7], ln[7]), SEED());
    } else {
        st = rsa_public_new(&g_key, T64(b[0], ln[0]), T64(b[1], ln[1]));
    }
    if (f[0][1] == 'B') {
        check_true(what, st == CR$_BADKEY && ctx_empty(&g_key));
    } else {
        ok_st(what, st);
        g_have = 1;
        keep(b, ln, n);
        check_true(what, rsa_len(&g_key) == ln[0] - (ln[0] > 0 && b[0][0] == 0));
    }
    for (i = 0; i < n; i++) free(b[i]);
}

static void vec_sig(char **f, int nf, long line)
{
    char what[96];
    unsigned char *h, *s, *salt, *o = malloc(MAXK);
    size_t hn, sn, an;
    unsigned int alg = num(f[1]), mgf, st;
    size_t k = rsa_len(&g_key);
    snprintf(what, sizeof what, "vector line %ld (%s)", line, f[0]);
    if (strcmp(f[0], "SV") == 0 && nf == 5) {
        h = unhex(f[2], &hn); s = unhex(f[3], &sn);
        st = rsa_pkcs1_verify(&g_key, alg, T32(h, hn), T64(s, sn));
        check_true(what, num(f[4]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(h); free(s);
    } else if (strcmp(f[0], "SG") == 0 && nf == 4) {
        h = unhex(f[2], &hn);
        ok_st(what, rsa_pkcs1_sign(&g_key, alg, T32(h, hn), T64(o, k)));
        check_hex(what, o, k, f[3]);
        check_true(what, rsa_pkcs1_verify(&g_key, alg, T32(h, hn), T64(o, k)) == SS$_NORMAL);
        free(h);
    } else if (strcmp(f[0], "PV") == 0 && nf == 7) {
        mgf = num(f[2]);
        h = unhex(f[4], &hn); s = unhex(f[5], &sn);
        st = rsa_pss_verify(&g_key, alg, mgf, T32(h, hn), (size_t) strtoul(f[3], NULL, 10), T64(s, sn));
        check_true(what, num(f[6]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(h); free(s);
    } else if (strcmp(f[0], "PG") == 0 && nf == 6) {
        mgf = num(f[2]);
        h = unhex(f[3], &hn); salt = unhex(f[4], &an);
        ok_st(what, rsa_pss_sign(&g_key, alg, mgf, T32(h, hn), T64(salt, an), T64(o, k)));
        check_hex(what, o, k, f[5]);
        check_true(what, rsa_pss_verify(&g_key, alg, mgf, T32(h, hn), an, T64(o, k)) == SS$_NORMAL);
        free(h); free(salt);
    } else {
        fprintf(stderr, "rsa_test: line %ld: bad line\n", line);
        exit(2);
    }
    free(o);
}

/* out (room bytes) after a decryption: the message, then zeros */
static void check_out(const char *what, const unsigned char *o, size_t room, const char *want)
{
    size_t mn;
    unsigned char *m = unhex(want, &mn);
    check_true(what, rsa_out_len(&g_key) == mn);
    check_hex(what, o, mn <= room ? mn : room, want);
    check_true(what, all_zero(o + mn, room - mn));
    free(m);
}

static void vec_enc(char **f, int nf, long line)
{
    char what[96];
    unsigned char *l, *c, *m, *sd, *o = malloc(MAXK + 64);
    size_t ln, cn, mn, sn, room;
    unsigned int alg, mgf, st;
    size_t k = rsa_len(&g_key);
    snprintf(what, sizeof what, "vector line %ld (%s)", line, f[0]);
    if (strcmp(f[0], "OE") == 0 && nf == 7) {
        alg = num(f[1]); mgf = num(f[2]);
        l = unhex(f[3], &ln); sd = unhex(f[4], &sn); m = unhex(f[5], &mn);
        ok_st(what, rsa_oaep_encrypt(&g_key, alg, mgf, T64(l, ln), T64(sd, sn), T64(m, mn), T64(o, k)));
        check_hex(what, o, k, f[6]);
        free(l); free(sd); free(m);
    } else if (strcmp(f[0], "OD") == 0 && nf == 7) {
        alg = num(f[1]); mgf = num(f[2]);
        room = k - 2 * hash_len(alg) - 2 + 7;                    /* more room than needed: zeroed too */
        l = unhex(f[3], &ln); c = unhex(f[4], &cn);
        memset(o, 0xa5, room);
        st = rsa_oaep_decrypt(&g_key, alg, mgf, T64(l, ln), T64(c, cn), T64(o, room));
        check_true(what, st == want_st(f[6]));
        if (st == SS$_NORMAL) check_out(what, o, room, f[5]);
        if (st == CR$_DECRYPT && cn == k) check_true(what, all_zero(o, room) && rsa_out_len(&g_key) == 0);
        free(l); free(c);
    } else if (strcmp(f[0], "EE") == 0 && nf == 4) {
        sd = unhex(f[1], &sn); m = unhex(f[2], &mn);
        ok_st(what, rsa_pkcs1_encrypt(&g_key, T64(sd, sn), T64(m, mn), T64(o, k)));
        check_hex(what, o, k, f[3]);
        free(sd); free(m);
    } else if (strcmp(f[0], "ED") == 0 && nf == 4) {
        room = k - 11;
        c = unhex(f[1], &cn);
        memset(o, 0xa5, room);
        st = rsa_pkcs1_decrypt(&g_key, T64(c, cn), T64(o, room));
        check_true(what, st == want_st(f[3]));
        if (st == SS$_NORMAL) check_out(what, o, room, f[2]);
        free(c);
    } else {
        fprintf(stderr, "rsa_test: line %ld: bad line\n", line);
        exit(2);
    }
    free(o);
}

static void vec_bn(char **f, int nf, long line)
{
    char what[96];
    unsigned char *m, *a, *b, *e, *o = malloc(BN_MAXBYTES);
    size_t mn, an, bn, en;
    unsigned int st;
    CR$CONTEXT(c);
    snprintf(what, sizeof what, "vector line %ld (%s)", line, f[0]);
    m = unhex(f[1], &mn);
    st = bn_new(&c, T64(m, mn), 4);
    if (strcmp(f[0], "BK") == 0 && nf == 2) {
        check_true(what, st == CR$_BADKEY && ctx_empty(&c));
    } else if (strcmp(f[0], "BN") == 0 && nf == 9) {
        ok_st(what, st);
        a = unhex(f[2], &an); b = unhex(f[3], &bn); e = unhex(f[4], &en);
        check_true(what, bn_load_lt(&c, 0, T64(a, an)) && bn_load_lt(&c, 1, T64(b, bn)));
        bn_add(&c, 2, 0, 1);
        bn_store(&c, 2, T64(o, mn));
        check_hex(what, o, mn, f[5]);
        bn_sub(&c, 2, 0, 1);
        bn_store(&c, 2, T64(o, mn));
        check_hex(what, o, mn, f[6]);
        bn_mul(&c, 2, 0, 1);
        bn_store(&c, 2, T64(o, mn));
        check_hex(what, o, mn, f[7]);
        bn_exp(&c, 3, 0, T64(e, en), (unsigned int) (8 * en));
        bn_store(&c, 3, T64(o, mn));
        check_hex(what, o, mn, f[8]);
        bn_copy(&c, 2, 0);
        check_true(what, bn_eq(&c, 2, 0) && bn_is_zero(&c, 2) == all_zero(a, an));
        free(a); free(b); free(e);
    } else if (strcmp(f[0], "BL") == 0 && nf == 4) {
        ok_st(what, st);
        a = unhex(f[2], &an);
        bn_load(&c, 0, T64(a, an));
        bn_store(&c, 0, T64(o, mn));
        check_hex(what, o, mn, f[3]);
        free(a);
    } else {
        fprintf(stderr, "rsa_test: line %ld: bad line\n", line);
        exit(2);
    }
    if (!ctx_empty(&c)) bn_free(&c);
    free(m);
    free(o);
}

static void vectors(const char *path)
{
    FILE *fp = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    long lines = 0;
    if (!fp) {
        perror(path);
        exit(2);
    }
    while (getline(&line, &cap, fp) > 0) {
        char *f[NF];
        int nf = 0;
        lines++;
        while (nf < NF && (f[nf] = strtok(nf ? NULL : line, " \n")) != NULL) nf++;
        if (strcmp(f[0], "K") == 0 || strcmp(f[0], "P") == 0 || strcmp(f[0], "KB") == 0 || strcmp(f[0], "PB") == 0) {
            vec_key(f, nf, lines);
        } else if (f[0][0] == 'B') {
            vec_bn(f, nf, lines);
        } else if (f[0][1] == 'V' || f[0][1] == 'G') {
            vec_sig(f, nf, lines);
        } else {
            vec_enc(f, nf, lines);
        }
    }
    drop_key();
    free(line);
    fclose(fp);
    printf("rsa_test: %ld vectors\n", lines);
}

/* ---- 2. program errors -------------------------------------------------- */

static unsigned char g_buf[6][MAXK + 64];

/* the 2048-bit private key of parts 2 and 3 into ctx */
static void key2048(struct dsc$descriptor_a *ctx)
{
    ok_st("rsa_private_new",
          rsa_private_new(ctx, T64(g_part[0], g_plen[0]), T64(g_part[1], g_plen[1]), T64(g_part[2], g_plen[2]),
                          T64(g_part[3], g_plen[3]), T64(g_part[4], g_plen[4]), T64(g_part[5], g_plen[5]),
                          T64(g_part[6], g_plen[6]), T64(g_part[7], g_plen[7]), SEED()));
}

/* the 2048-bit key's public half into ctx */
static void pub2048(struct dsc$descriptor_a *ctx)
{
    ok_st("rsa_public_new", rsa_public_new(ctx, T64(g_part[0], g_plen[0]), T64(g_part[1], g_plen[1])));
}

static void pe_sign_public(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_pkcs1_sign(&c, HASH$K_SHA256, T32(g_buf[0], 32), T64(g_buf[1], 256));
}

static void pe_md5(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_pkcs1_sign(&c, HASH$K_MD5, T32(g_buf[0], 16), T64(g_buf[1], 256));
}

static void pe_digest_len(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(g_buf[0], 31), T64(g_buf[1], 256));
}

static void pe_sig_len(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_pkcs1_sign(&c, HASH$K_SHA256, T32(g_buf[0], 32), T64(g_buf[1], 255));
}

static void pe_pss_sha3(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_pss_verify(&c, SHA3$K_256, HASH$K_SHA256, T32(g_buf[0], 32), 32, T64(g_buf[1], 256));
}

static void pe_pss_mgf_md5(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_pss_sign(&c, HASH$K_SHA256, HASH$K_MD5, T32(g_buf[0], 32), T64(g_buf[2], 32), T64(g_buf[1], 256));
}

static void pe_pss_salt(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_pss_sign(&c, HASH$K_SHA256, HASH$K_SHA256, T32(g_buf[0], 32), T64(g_buf[2], 256 - 32 - 1),
                 T64(g_buf[1], 256));
}

static void pe_oaep_long(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_oaep_encrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(g_buf[0], 0), T64(g_buf[2], 32),
                     T64(g_buf[3], 256 - 2 * 32 - 1), T64(g_buf[1], 256));
}

static void pe_oaep_seed(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_oaep_encrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(g_buf[0], 0), T64(g_buf[2], 31), T64(g_buf[3], 10),
                     T64(g_buf[1], 256));
}

static void pe_oaep_room(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(g_buf[0], 0), T64(g_buf[1], 256),
                     T64(g_buf[3], 256 - 2 * 32 - 3));
}

static void pe_oaep_short_key(void)
{
    CR$CONTEXT(c);
    ok_st("rsa_public_new", rsa_public_new(&c, T64(g_n1024, g_n1024len), T64(g_e1024, g_e1024len)));
    rsa_oaep_encrypt(&c, HASH$K_SHA512, HASH$K_SHA256, T64(g_buf[0], 0), T64(g_buf[2], 64), T64(g_buf[3], 0),
                     T64(g_buf[1], 128));
}

static void pe_pkcs1_long(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_pkcs1_encrypt(&c, T64(g_buf[2], 32), T64(g_buf[3], 256 - 10), T64(g_buf[1], 256));
}

static void pe_pkcs1_seed(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_pkcs1_encrypt(&c, T64(g_buf[2], 31), T64(g_buf[3], 16), T64(g_buf[1], 256));
}

static void pe_pkcs1_room(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_pkcs1_decrypt(&c, T64(g_buf[1], 256), T64(g_buf[3], 256 - 12));
}

static void pe_blind_seed(void)
{
    CR$CONTEXT(c);
    rsa_private_new(&c, T64(g_part[0], g_plen[0]), T64(g_part[1], g_plen[1]), T64(g_part[2], g_plen[2]),
                    T64(g_part[3], g_plen[3]), T64(g_part[4], g_plen[4]), T64(g_part[5], g_plen[5]),
                    T64(g_part[6], g_plen[6]), T64(g_part[7], g_plen[7]), T64(g_buf[2], 31));
}

static void pe_empty(void)
{
    CR$CONTEXT(c);
    rsa_len(&c);
}

static void pe_after_free(void)
{
    CR$CONTEXT(c);
    key2048(&c);
    rsa_free(&c);
    rsa_pkcs1_sign(&c, HASH$K_SHA256, T32(g_buf[0], 32), T64(g_buf[1], 256));
}

static void pe_free_twice(void)
{
    CR$CONTEXT(c);
    pub2048(&c);
    rsa_free(&c);
    rsa_free(&c);
}

static void pe_bn_nregs(void)
{
    CR$CONTEXT(c);
    bn_new(&c, T64(g_part[0], g_plen[0]), BN_MAXREGS + 1);
}

static void pe_bn_reg(void)
{
    CR$CONTEXT(c);
    ok_st("bn_new", bn_new(&c, T64(g_part[0], g_plen[0]), 4));
    bn_set(&c, 4, 1);
}

static void pe_bn_store(void)
{
    CR$CONTEXT(c);
    ok_st("bn_new", bn_new(&c, T64(g_part[0], g_plen[0]), 4));
    bn_store(&c, 0, T64(g_buf[1], 255));
}

static void pe_bn_load_lt(void)
{
    CR$CONTEXT(c);
    ok_st("bn_new", bn_new(&c, T64(g_part[0], g_plen[0]), 4));
    bn_load_lt(&c, 0, T64(g_buf[1], 257));
}

static void pe_bn_exp(void)
{
    CR$CONTEXT(c);
    ok_st("bn_new", bn_new(&c, T64(g_part[0], g_plen[0]), 4));
    bn_exp(&c, 1, 0, T64(g_buf[1], 4), 33);
}

static void program_errors(void)
{
    printf("rsa_test: program errors\n");
    check_true("a 2048-bit private key and a 1024-bit key in the vectors", g_kept && g_n1024len > 0);
    must_die("RSA: signing with a public key", pe_sign_public, "%DSC-F-BUGCHECK");
    must_die("RSA: PKCS #1 v1.5 signature with MD5", pe_md5, "%DSC-F-BUGCHECK");
    must_die("RSA: digest of 31 bytes for SHA-256", pe_digest_len, "%DSC-F-BUGCHECK");
    must_die("RSA: signature string one byte short", pe_sig_len, "%DSC-F-BUGCHECK");
    must_die("RSA: PSS with SHA3-256", pe_pss_sha3, "%DSC-F-BUGCHECK");
    must_die("RSA: PSS with MGF1 of MD5", pe_pss_mgf_md5, "%DSC-F-BUGCHECK");
    must_die("RSA: PSS salt too long for the key", pe_pss_salt, "%DSC-F-BUGCHECK");
    must_die("RSA: OAEP message one byte too long", pe_oaep_long, "%DSC-F-BUGCHECK");
    must_die("RSA: OAEP seed of 31 bytes for SHA-256", pe_oaep_seed, "%DSC-F-BUGCHECK");
    must_die("RSA: OAEP output with too little room", pe_oaep_room, "%DSC-F-BUGCHECK");
    must_die("RSA: OAEP with SHA-512 on a 1024-bit key", pe_oaep_short_key, "%DSC-F-BUGCHECK");
    must_die("RSA: PKCS #1 v1.5 message one byte too long", pe_pkcs1_long, "%DSC-F-BUGCHECK");
    must_die("RSA: PKCS #1 v1.5 padding seed of 31 bytes", pe_pkcs1_seed, "%DSC-F-BUGCHECK");
    must_die("RSA: PKCS #1 v1.5 output with too little room", pe_pkcs1_room, "%DSC-F-BUGCHECK");
    must_die("RSA: blinding seed of 31 bytes", pe_blind_seed, "%DSC-F-BUGCHECK");
    must_die("RSA: a context rsa_*_new did not make", pe_empty, "%DSC-F-BUGCHECK");
    must_die("RSA: a key used after rsa_free", pe_after_free, "%DSC-F-BUGCHECK");
    must_die("RSA: rsa_free twice", pe_free_twice, "%DSC-F-BUGCHECK");
    must_die("bn: 17 registers", pe_bn_nregs, "%DSC-F-BUGCHECK");
    must_die("bn: register 4 of 4", pe_bn_reg, "%DSC-F-BUGCHECK");
    must_die("bn: output one byte short", pe_bn_store, "%DSC-F-BUGCHECK");
    must_die("bn: bn_load_lt of a longer string", pe_bn_load_lt, "%DSC-F-BUGCHECK");
    must_die("bn: an exponent of more bits than its string", pe_bn_exp, "%DSC-F-BUGCHECK");
}

/* ---- 3. data errors ------------------------------------------------------- */

static void data_errors(void)
{
    unsigned char *h = g_buf[0], *sig = g_buf[1], *x = g_buf[2], *out = g_buf[3], *out2 = g_buf[4];
    size_t k = 256, room = k - 2 * 32 - 2, i, l1;
    int same = 1;
    CR$CONTEXT(c);
    CR$CONTEXT(c2);
    printf("rsa_test: data errors\n");
    key2048(&c);
    key2048(&c2);
    for (i = 0; i < 32; i++) h[i] = (unsigned char) (i * 7 + 1);
    /* PKCS #1 v1.5 signatures */
    ok_st("rsa_pkcs1_sign", rsa_pkcs1_sign(&c, HASH$K_SHA256, T32(h, 32), T64(sig, k)));
    check_true("PKCS #1 v1.5: the signature verifies", rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(sig, k)) == SS$_NORMAL);
    for (i = 0; i < 64; i++) {
        memcpy(x, sig, k);
        x[(i * 37) % k] ^= (unsigned char) (1u << (i % 8));
        same &= rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(x, k)) == CR$_BADSIG;
    }
    check_true("PKCS #1 v1.5: one changed bit in 64 places -> CR$_BADSIG", same);
    x[0] = 0;
    memcpy(x + 1, sig, k);
    check_true("PKCS #1 v1.5: a zero byte in front -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(x, k + 1)) == CR$_BADSIG);
    check_true("PKCS #1 v1.5: one byte short -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(sig, k - 1)) == CR$_BADSIG);
    check_true("PKCS #1 v1.5: n as signature -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(g_part[0] + g_plen[0] - k, k)) == CR$_BADSIG);
    memset(x, 0xff, k);
    check_true("PKCS #1 v1.5: all ones (above n) -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(x, k)) == CR$_BADSIG);
    check_true("PKCS #1 v1.5: the digest under SHA-512/256 -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA512_256, T32(h, 32), T64(sig, k)) == CR$_BADSIG);
    h[5] ^= 1;
    check_true("PKCS #1 v1.5: another digest -> CR$_BADSIG",
               rsa_pkcs1_verify(&c, HASH$K_SHA256, T32(h, 32), T64(sig, k)) == CR$_BADSIG);
    h[5] ^= 1;
    /* the blinding: 40 signatures of one digest, and one of a second key
     * context with another seed, all the same */
    same = 1;
    for (i = 0; i < 40; i++) {
        ok_st("rsa_pkcs1_sign", rsa_pkcs1_sign(&c, HASH$K_SHA256, T32(h, 32), T64(x, k)));
        same &= memcmp(x, sig, k) == 0;
    }
    ok_st("rsa_pkcs1_sign", rsa_pkcs1_sign(&c2, HASH$K_SHA256, T32(h, 32), T64(x, k)));
    same &= memcmp(x, sig, k) == 0;
    check_true("blinding: 40 signatures, another key context and seed: all the same", same);
    /* PSS */
    memset(x, 0x3c, 32);
    ok_st("rsa_pss_sign", rsa_pss_sign(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), T64(x, 32), T64(sig, k)));
    check_true("PSS: the signature verifies",
               rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), 32, T64(sig, k)) == SS$_NORMAL);
    same = 1;
    for (i = 0; i < 64; i++) {
        memcpy(x, sig, k);
        x[(i * 41) % k] ^= (unsigned char) (1u << (i % 8));
        same &= rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), 32, T64(x, k)) == CR$_BADSIG;
    }
    check_true("PSS: one changed bit in 64 places -> CR$_BADSIG", same);
    check_true("PSS: salt length 31 -> CR$_BADSIG",
               rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), 31, T64(sig, k)) == CR$_BADSIG);
    check_true("PSS: MGF1 with SHA-256 -> CR$_BADSIG",
               rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA256, T32(h, 32), 32, T64(sig, k)) == CR$_BADSIG);
    check_true("PSS: a salt longer than the key -> CR$_BADSIG",
               rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), (size_t) 1 << 40, T64(sig, k)) == CR$_BADSIG);
    check_true("PSS: one byte short -> CR$_BADSIG",
               rsa_pss_verify(&c, HASH$K_SHA256, HASH$K_SHA1, T32(h, 32), 32, T64(sig, k - 1)) == CR$_BADSIG);
    /* OAEP */
    memset(x, 0x77, 32);
    memset(out2, 0x42, 100);
    ok_st("rsa_oaep_encrypt", rsa_oaep_encrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 5), T64(x, 32),
                                               T64(out2, 100), T64(sig, k)));
    ok_st("rsa_oaep_decrypt", rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 5), T64(sig, k),
                                               T64(out, room)));
    check_true("OAEP: the message back", rsa_out_len(&c) == 100 && memcmp(out, out2, 100) == 0 &&
                                         all_zero(out + 100, room - 100));
    same = 1;
    for (i = 0; i < 24; i++) {
        memcpy(x, sig, k);
        x[(i * 43) % k] ^= (unsigned char) (1u << (i % 8));
        memset(out, 0xa5, room);
        same &= rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 5), T64(x, k), T64(out, room)) ==
                        CR$_DECRYPT &&
                all_zero(out, room) && rsa_out_len(&c) == 0;
    }
    check_true("OAEP: one changed bit in 24 places -> CR$_DECRYPT, output zero, length 0", same);
    check_true("OAEP: another label -> CR$_DECRYPT",
               rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 4), T64(sig, k), T64(out, room)) ==
                   CR$_DECRYPT);
    check_true("OAEP: one byte short -> CR$_BADLEN",
               rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 5), T64(sig, k - 1), T64(out, room)) ==
                   CR$_BADLEN);
    check_true("OAEP: n -> CR$_DECRYPT",
               rsa_oaep_decrypt(&c, HASH$K_SHA256, HASH$K_SHA256, T64(h, 5), T64(g_part[0] + g_plen[0] - k, k),
                                T64(out, room)) == CR$_DECRYPT);
    /* PKCS #1 v1.5 encryption: no padding error is told */
    memset(x, 0x19, 40);
    ok_st("rsa_pkcs1_encrypt", rsa_pkcs1_encrypt(&c, T64(x, 40), T64(out2, 100), T64(sig, k)));
    ok_st("rsa_pkcs1_decrypt", rsa_pkcs1_decrypt(&c, T64(sig, k), T64(out, k - 11)));
    check_true("PKCS #1 v1.5: the message back", rsa_out_len(&c) == 100 && memcmp(out, out2, 100) == 0);
    sig[100] ^= 4;
    memset(out, 0xa5, k - 11);
    ok_st("rsa_pkcs1_decrypt", rsa_pkcs1_decrypt(&c, T64(sig, k), T64(out, k - 11)));
    l1 = rsa_out_len(&c);
    check_true("PKCS #1 v1.5: a changed ciphertext decrypts (implicit rejection), zeros after the message",
               l1 <= k - 11 && all_zero(out + l1, k - 11 - l1));
    ok_st("rsa_pkcs1_decrypt", rsa_pkcs1_decrypt(&c2, T64(sig, k), T64(out2, k - 11)));
    check_true("PKCS #1 v1.5: the same synthetic message again, from another context",
               rsa_out_len(&c2) == l1 && memcmp(out, out2, k - 11) == 0);
    check_true("PKCS #1 v1.5: one byte long -> CR$_BADLEN",
               rsa_pkcs1_decrypt(&c, T64(x, k + 1), T64(out, k - 11)) == CR$_BADLEN);
    check_true("PKCS #1 v1.5: n -> CR$_DECRYPT",
               rsa_pkcs1_decrypt(&c, T64(g_part[0] + g_plen[0] - k, k), T64(out, k - 11)) == CR$_DECRYPT);
    rsa_free(&c);
    rsa_free(&c2);
    check_true("rsa_free empties the context", ctx_empty(&c) && ctx_empty(&c2));
}

static void before_init(void)
{
    CR$CONTEXT(c);
    rsa_public_new(&c, T64(g_buf[0], 256), T64(g_buf[1], 3));
}

int main(int argc, char **argv)
{
    g_prog = "rsa_test";
    if (argc != 2) {
        fprintf(stderr, "usage: rsa_test <vectors>\n");
        return 2;
    }
    must_die("cryptography used before cr_init", before_init, "%DSC-F-BUGCHECK");
    ok_st("cr_init", cr_init(0));
    cr_ctx_clear(&g_key);
    vectors(argv[1]);
    program_errors();
    data_errors();
    zone_clean();
    printf("rsa_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
