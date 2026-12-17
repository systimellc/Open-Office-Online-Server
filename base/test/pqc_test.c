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
 * pqc_test.c - tests of the base library's post-quantum cryptography
 * (Linux test build; a plain C harness like crypto_test.c, whose helpers it
 * shares through test_common.h).
 *
 *   pqc_test <vectors>
 *        vectors: the file mk_pqc_vectors.py writes. The post-quantum code
 *        has no processor-specific path, so it runs once.
 *
 * 1. The vector file: NIST's ACVP vectors of ML-KEM, ML-DSA, SLH-DSA and
 *    LMS, the test cases of RFC 8554 and of the SP 800-208 parameter
 *    sets, Botan's XMSS vectors, XMSS^MT vectors of xmss_ref.py, and fresh
 *    keys, ciphertexts and signatures of OpenSSL (mk_pqc_vectors.py says
 *    where each comes from). Keys and signatures are compared byte for
 *    byte where the scheme is deterministic; every signature made is also
 *    verified.
 * 2. The program errors of the interfaces, each in a child that must die
 *    of it (%DSC-F-BUGCHECK).
 * 3. The data errors: for each scheme, every class of damage to a
 *    signature or key - one changed bit in each part, cut or lengthened
 *    strings, another message or context - answered CR$_BADSIG or
 *    CR$_BADKEY; ML-KEM's implicit rejection; the stateful keys used up
 *    (CR$_KEYUSED) and their secrets wiped on the last signature.
 * 4. At the end, the crypto zone: every context freed, no block damaged.
 */
#include "cr.h"
#include "hash.h"
#include "sha3.h"
#include "mlkem.h"
#include "mldsa.h"
#include "slhdsa.h"
#include "lms.h"
#include "xmss.h"
#include "test_common.h"

/* the fields of a vector line, hex decoded on demand */
#define NF 12

static unsigned int num(const char *s)
{
    return (unsigned int) strtoul(s, NULL, 10);
}

/* a longword array descriptor of the n types in t (two per HSS level) */
static struct dsc$descriptor_a *types_of(unsigned int *t, unsigned int n)
{
    static struct dsc$descriptor_a d = { 4, DSC$K_DTYPE_LU, DSC$K_CLASS_A, NULL, 0, 0, { 0 }, 1, 0 };
    d.dsc$a_pointer = (char *) t;
    d.dsc$l_arsize = 4 * n;
    return &d;
}

/* mu of ML-DSA's internal interface, M' as given (FIPS 204, Algorithm 7
 * line 6): SHAKE256(SHAKE256(pk, 64) || M', 64) */
static void dsa_mu(const unsigned char *pk, size_t pn, const unsigned char *m, size_t mn, unsigned char *mu)
{
    unsigned char tr[64];
    CR$CONTEXT(s);
    ok_st("sha3_digest", sha3_digest(SHA3$K_SHAKE256, T64(pk, pn), T64(tr, 64)));
    ok_st("sha3_new", sha3_new(&s, SHA3$K_SHAKE256));
    sha3_add(&s, T64(tr, 64));
    sha3_add(&s, T64(m, mn));
    sha3_squeeze(&s, T64(mu, 64));
    sha3_free(&s);
}

/* ---- 1. the vector file --------------------------------------------------- */

static void vec_kem(char **f, int nf, long line)
{
    char what[96];
    unsigned int p = num(f[1]), st;
    size_t a, b, c, d;
    unsigned char *x, *y, *z, *w, *o1 = malloc(4000), *o2 = malloc(4000);
    snprintf(what, sizeof what, "vector line %ld (%s ML-KEM-%u)", line, f[0], p);
    if (strcmp(f[0], "KG") == 0 && nf == 5) {
        x = unhex(f[2], &a); y = unhex(f[3], &b); z = unhex(f[4], &c);
        ok_st("mlkem_keygen", mlkem_keygen(p, T32(x, a), T32(o1, b), T32(o2, c)));
        check_hex(what, o1, b, f[3]);
        check_hex(what, o2, c, f[4]);
        free(x); free(y); free(z);
    } else if (strcmp(f[0], "KE") == 0 && nf == 6) {
        x = unhex(f[2], &a); y = unhex(f[3], &b); z = unhex(f[4], &c); w = unhex(f[5], &d);
        ok_st("mlkem_encaps", mlkem_encaps(p, T32(x, a), T32(y, b), T32(o1, c), T32(o2, d)));
        check_hex(what, o1, c, f[4]);
        check_hex(what, o2, d, f[5]);
        free(x); free(y); free(z); free(w);
    } else if (strcmp(f[0], "KD") == 0 && nf == 5) {
        x = unhex(f[2], &a); y = unhex(f[3], &b); z = unhex(f[4], &c);
        ok_st("mlkem_decaps", mlkem_decaps(p, T32(x, a), T32(y, b), T32(o1, c)));
        check_hex(what, o1, c, f[4]);
        free(x); free(y); free(z);
    } else if (strcmp(f[0], "KCE") == 0 && nf == 4) {
        x = unhex(f[2], &a);
        mem_fill(o2, 0x5a, 32);
        st = mlkem_encaps(p, T32(x, a), T32(o2, 32), T32(o1, mlkem_ct_len(p)), T32(o1 + 2000, 32));
        check_true(what, num(f[3]) ? st == SS$_NORMAL : st == CR$_BADKEY);
        free(x);
    } else if (strcmp(f[0], "KCD") == 0 && nf == 4) {
        x = unhex(f[2], &a);
        mem_fill(o2, 0, mlkem_ct_len(p));
        st = mlkem_decaps(p, T32(x, a), T32(o2, mlkem_ct_len(p)), T32(o1, 32));
        check_true(what, num(f[3]) ? st == SS$_NORMAL : st == CR$_BADKEY);
        free(x);
    } else if (strcmp(f[0], "KX") == 0 && nf == 6) {
        /* OpenSSL's key from the same seed, its ciphertext decapsulated with ours */
        unsigned char *dk = malloc(mlkem_dk_len(p));
        x = unhex(f[2], &a); y = unhex(f[3], &b); z = unhex(f[4], &c);
        ok_st("mlkem_keygen", mlkem_keygen(p, T32(x, a), T32(o1, b), T32(dk, mlkem_dk_len(p))));
        check_hex(what, o1, b, f[3]);
        ok_st("mlkem_decaps", mlkem_decaps(p, T32(dk, mlkem_dk_len(p)), T32(z, c), T32(o2, 32)));
        check_hex(what, o2, 32, f[5]);
        free(x); free(y); free(z); free(dk);
    } else {
        fprintf(stderr, "pqc_test: line %ld: bad line\n", line);
        exit(2);
    }
    free(o1); free(o2);
}

static void vec_dsa(char **f, int nf, long line)
{
    char what[96];
    unsigned int p = num(f[1]), ph, st;
    size_t a, b, c, d, e, r;
    unsigned char *sk, *pk, *m, *cx, *rnd, *sig, *out = malloc(5000), mu[64];
    snprintf(what, sizeof what, "vector line %ld (%s ML-DSA-%u)", line, f[0], p);
    if (strcmp(f[0], "DKG") == 0 && nf == 5) {
        unsigned char *seed = unhex(f[2], &a), *o2 = malloc(5000);
        pk = unhex(f[3], &b); sk = unhex(f[4], &c);
        ok_st("mldsa_keygen", mldsa_keygen(p, T32(seed, a), T32(out, b), T32(o2, c)));
        check_hex(what, out, b, f[3]);
        check_hex(what, o2, c, f[4]);
        free(seed); free(pk); free(sk); free(o2);
    } else if (strcmp(f[0], "DSG") == 0 && nf == 10) {
        ph = num(f[3]);
        sk = unhex(f[4], &a); pk = unhex(f[5], &b); m = unhex(f[6], &c); cx = unhex(f[7], &d);
        rnd = unhex(f[8], &r); sig = unhex(f[9], &e);
        if (f[2][0] == 'E') {
            st = ph ? mldsa_sign_prehash(p, T32(sk, a), T64(m, c), T32(cx, d), ph, T32(rnd, r), T32(out, e))
                    : mldsa_sign(p, T32(sk, a), T64(m, c), T32(cx, d), T32(rnd, r), T32(out, e));
        } else {
            if (f[2][0] == 'I') dsa_mu(pk, b, m, c, mu); else mem_move(mu, m, 64);
            st = mldsa_sign_mu(p, T32(sk, a), T32(mu, 64), T32(rnd, r), T32(out, e));
        }
        ok_st("mldsa_sign", st);
        check_hex(what, out, e, f[9]);
        if (f[2][0] == 'E') {
            st = ph ? mldsa_verify_prehash(p, T32(pk, b), T64(m, c), T32(cx, d), ph, T32(out, e))
                    : mldsa_verify(p, T32(pk, b), T64(m, c), T32(cx, d), T32(out, e));
        } else {
            st = mldsa_verify_mu(p, T32(pk, b), T32(mu, 64), T32(out, e));
        }
        check_true(what, st == SS$_NORMAL);
        free(sk); free(pk); free(m); free(cx); free(rnd); free(sig);
    } else if (strcmp(f[0], "DSV") == 0 && nf == 9) {
        ph = num(f[3]);
        pk = unhex(f[4], &b); m = unhex(f[5], &c); cx = unhex(f[6], &d); sig = unhex(f[7], &e);
        if (f[2][0] == 'E') {
            st = ph ? mldsa_verify_prehash(p, T32(pk, b), T64(m, c), T32(cx, d), ph, T32(sig, e))
                    : mldsa_verify(p, T32(pk, b), T64(m, c), T32(cx, d), T32(sig, e));
        } else {
            if (f[2][0] == 'I') dsa_mu(pk, b, m, c, mu); else mem_move(mu, m, 64);
            st = mldsa_verify_mu(p, T32(pk, b), T32(mu, 64), T32(sig, e));
        }
        check_true(what, num(f[8]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(pk); free(m); free(cx); free(sig);
    } else if (strcmp(f[0], "DX") == 0 && nf == 7) {
        /* OpenSSL's public key from the same seed, its hedged signature verified */
        unsigned char *seed = unhex(f[2], &a), *k2 = malloc(5000);
        pk = unhex(f[3], &b); m = unhex(f[4], &c); cx = unhex(f[5], &d); sig = unhex(f[6], &e);
        ok_st("mldsa_keygen", mldsa_keygen(p, T32(seed, a), T32(out, b), T32(k2, mldsa_sk_len(p))));
        check_hex(what, out, b, f[3]);
        check_true(what, mldsa_verify(p, T32(pk, b), T64(m, c), T32(cx, d), T32(sig, e)) == SS$_NORMAL);
        free(seed); free(k2); free(pk); free(m); free(cx); free(sig);
    } else {
        fprintf(stderr, "pqc_test: line %ld: bad line\n", line);
        exit(2);
    }
    free(out);
}

static void vec_slh(char **f, int nf, long line)
{
    char what[96];
    unsigned int p = num(f[1]), ph, st;
    size_t a, b, c, d, e, r;
    unsigned char *sk, *pk, *m, *cx, *rnd, *sig, *out;
    snprintf(what, sizeof what, "vector line %ld (%s SLH-DSA set %u)", line, f[0], p);
    if (strcmp(f[0], "SKG") == 0 && nf == 7) {
        unsigned char seed[96], *x;
        size_t n = slhdsa_n(p);
        x = unhex(f[2], &a); mem_move(seed, x, n); free(x);
        x = unhex(f[3], &a); mem_move(seed + n, x, n); free(x);
        x = unhex(f[4], &a); mem_move(seed + 2 * n, x, n); free(x);
        pk = malloc(2 * n); sk = malloc(4 * n);
        ok_st("slhdsa_keygen", slhdsa_keygen(p, T32(seed, 3 * n), T32(pk, 2 * n), T32(sk, 4 * n)));
        check_hex(what, pk, 2 * n, f[5]);
        check_hex(what, sk, 4 * n, f[6]);
        free(pk); free(sk);
    } else if (strcmp(f[0], "SSG") == 0 && nf == 9) {
        ph = num(f[3]);
        rnd = unhex(f[4], &r); sk = unhex(f[5], &a); m = unhex(f[6], &c); cx = unhex(f[7], &d); sig = unhex(f[8], &e);
        out = malloc(e);
        if (f[2][0] == 'E') {
            st = ph ? slhdsa_sign_prehash(p, T32(sk, a), T64(m, c), T32(cx, d), ph, T32(rnd, r), T32(out, e))
                    : slhdsa_sign(p, T32(sk, a), T64(m, c), T32(cx, d), T32(rnd, r), T32(out, e));
        } else {
            st = slhdsa_sign_internal(p, T32(sk, a), T64(m, c), T32(rnd, r), T32(out, e));
        }
        ok_st("slhdsa_sign", st);
        check_hex(what, out, e, f[8]);
        pk = sk + 2 * slhdsa_n(p);           /* PK.seed || PK.root, the end of the private key */
        if (f[2][0] == 'E') {
            st = ph ? slhdsa_verify_prehash(p, T32(pk, 2 * slhdsa_n(p)), T64(m, c), T32(cx, d), ph, T32(out, e))
                    : slhdsa_verify(p, T32(pk, 2 * slhdsa_n(p)), T64(m, c), T32(cx, d), T32(out, e));
        } else {
            st = slhdsa_verify_internal(p, T32(pk, 2 * slhdsa_n(p)), T64(m, c), T32(out, e));
        }
        check_true(what, st == SS$_NORMAL);
        free(rnd); free(sk); free(m); free(cx); free(sig); free(out);
    } else if (strcmp(f[0], "SSV") == 0 && nf == 9) {
        ph = num(f[3]);
        pk = unhex(f[4], &b); m = unhex(f[5], &c); cx = unhex(f[6], &d); sig = unhex(f[7], &e);
        if (f[2][0] == 'E') {
            st = ph ? slhdsa_verify_prehash(p, T32(pk, b), T64(m, c), T32(cx, d), ph, T32(sig, e))
                    : slhdsa_verify(p, T32(pk, b), T64(m, c), T32(cx, d), T32(sig, e));
        } else {
            st = slhdsa_verify_internal(p, T32(pk, b), T64(m, c), T32(sig, e));
        }
        check_true(what, num(f[8]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(pk); free(m); free(cx); free(sig);
    } else {
        fprintf(stderr, "pqc_test: line %ld: bad line\n", line);
        exit(2);
    }
}

static void vec_hbs(char **f, int nf, long line)
{
    char what[96];
    unsigned int t[2], st;
    size_t a, b, c, d, e;
    unsigned char *pk, *m, *sig, *x, *y, *out, *sk;
    snprintf(what, sizeof what, "vector line %ld (%s)", line, f[0]);
    if ((strcmp(f[0], "LV") == 0 || strcmp(f[0], "HV") == 0) && nf == 5) {
        pk = unhex(f[1], &a); m = unhex(f[2], &b); sig = unhex(f[3], &c);
        st = f[0][0] == 'L' ? lms_verify(T32(pk, a), T64(m, b), T64(sig, c)) : hss_verify(T32(pk, a), T64(m, b), T64(sig, c));
        check_true(what, num(f[4]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(pk); free(m); free(sig);
    } else if (strcmp(f[0], "LKG") == 0 && nf == 6) {
        /* an LMS key: HSS with one level, its public key behind the level count */
        t[0] = num(f[1]); t[1] = num(f[2]);
        x = unhex(f[3], &a); y = unhex(f[4], &b); pk = unhex(f[5], &c);
        unsigned char seed[48];
        mem_move(seed, x, a); mem_move(seed + a, y, 16);
        out = malloc(hss_pk_len(types_of(t, 2))); sk = malloc(hss_sk_len(types_of(t, 2)));
        ok_st("hss_keygen", hss_keygen(types_of(t, 2), T32(seed, a + 16), T32(out, hss_pk_len(types_of(t, 2))),
                                       T32(sk, hss_sk_len(types_of(t, 2)))));
        check_hex(what, out + 4, c, f[5]);
        free(x); free(y); free(pk); free(out); free(sk);
    } else if (strcmp(f[0], "LSG") == 0 && nf == 9) {
        /* the key of the test case, its counter set to q, the signature byte for byte */
        unsigned int q = num(f[3]);
        size_t kl;
        t[0] = num(f[1]); t[1] = num(f[2]);
        x = unhex(f[4], &a); y = unhex(f[5], &b); pk = unhex(f[6], &c); m = unhex(f[7], &d); sig = unhex(f[8], &e);
        unsigned char seed[48];
        mem_move(seed, x, a); mem_move(seed + a, y, 16);
        kl = hss_sk_len(types_of(t, 2));
        out = malloc(e); sk = malloc(kl);
        unsigned char *pub = malloc(c);
        ok_st("hss_keygen", hss_keygen(types_of(t, 2), T32(seed, a + 16), T32(pub, c), T32(sk, kl)));
        check_hex(what, pub, c, f[6]);
        sk[6] = (unsigned char) (q >> 8); sk[7] = (unsigned char) q;
        ok_st("hss_sign", hss_sign(T32(sk, kl), T64(m, d), T64(out, e)));
        check_hex(what, out, e, f[8]);
        check_true(what, sk[7] == (unsigned char) (q + 1) && hss_verify(T32(pub, c), T64(m, d), T64(out, e)) == SS$_NORMAL);
        free(x); free(y); free(pk); free(m); free(sig); free(out); free(sk); free(pub);
    } else if (strcmp(f[0], "XKG") == 0 && nf == 4) {
        unsigned int p = num(f[1]);
        x = unhex(f[2], &a);
        out = malloc(xmss_pk_len(p)); sk = malloc(xmss_sk_len(p));
        ok_st("xmss_keygen", xmss_keygen(p, T32(x, a), T32(out, xmss_pk_len(p)), T32(sk, xmss_sk_len(p))));
        check_hex(what, out, xmss_pk_len(p), f[3]);
        free(x); free(out); free(sk);
    } else if (strcmp(f[0], "XSG") == 0 && nf == 5) {
        unsigned int p = num(f[1]);
        sk = unhex(f[2], &a); m = unhex(f[3], &b); sig = unhex(f[4], &c);
        out = malloc(c);
        unsigned char *pub = malloc(xmss_pk_len(p)), n = (unsigned char) xmss_n(p);
        size_t ib = a - 4 - 4 * n;
        /* the public key from the private one: OID, root, PUB_SEED */
        mem_move(pub, sk, 4); mem_move(pub + 4, sk + 4 + ib + 2 * n, 2u * n);
        ok_st("xmss_sign", xmss_sign(p, T32(sk, a), T64(m, b), T64(out, c)));
        check_hex(what, out, c, f[4]);
        check_true(what, xmss_verify(p, T32(pub, xmss_pk_len(p)), T64(m, b), T64(out, c)) == SS$_NORMAL);
        free(sk); free(m); free(sig); free(out); free(pub);
    } else if (strcmp(f[0], "XSV") == 0 && nf == 6) {
        unsigned int p = num(f[1]);
        pk = unhex(f[2], &a); m = unhex(f[3], &b); sig = unhex(f[4], &c);
        st = xmss_verify(p, T32(pk, a), T64(m, b), T64(sig, c));
        check_true(what, num(f[5]) ? st == SS$_NORMAL : st == CR$_BADSIG);
        free(pk); free(m); free(sig);
    } else {
        fprintf(stderr, "pqc_test: line %ld: bad line\n", line);
        exit(2);
    }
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
        if (f[0][0] == 'K') {
            vec_kem(f, nf, lines);
        } else if (f[0][0] == 'D') {
            vec_dsa(f, nf, lines);
        } else if (f[0][0] == 'S') {
            vec_slh(f, nf, lines);
        } else {
            vec_hbs(f, nf, lines);
        }
    }
    free(line);
    fclose(fp);
    printf("pqc_test: %ld vectors\n", lines);
}

/* ---- 2. program errors -------------------------------------------------- */

static unsigned char g_buf[8][70000];

static void sha3_end_on_shake(void)
{
    CR$CONTEXT(s);
    sha3_new(&s, SHA3$K_SHAKE128);
    sha3_end(&s, T32(g_buf[0], 32));
}

static void sha3_squeeze_on_sha3(void)
{
    CR$CONTEXT(s);
    sha3_new(&s, SHA3$K_256);
    sha3_squeeze(&s, T64(g_buf[0], 32));
}

static void sha3_unknown(void)
{
    CR$CONTEXT(s);
    sha3_new(&s, 99);
}

static void mlkem_bad_param(void)
{
    mlkem_keygen(700, T32(g_buf[0], 64), T32(g_buf[1], 1184), T32(g_buf[2], 2400));
}

static void mlkem_short_seed(void)
{
    mlkem_keygen(MLKEM$K_768, T32(g_buf[0], 32), T32(g_buf[1], 1184), T32(g_buf[2], 2400));
}

static void mlkem_short_ss(void)
{
    mlkem_decaps(MLKEM$K_768, T32(g_buf[0], 2400), T32(g_buf[1], 1088), T32(g_buf[2], 16));
}

static void mldsa_long_ctx(void)
{
    mldsa_sign(MLDSA$K_44, T32(g_buf[0], mldsa_sk_len(MLDSA$K_44)), T64(g_buf[1], 10), T32(g_buf[2], 256),
               T32(g_buf[3], 32), T32(g_buf[4], mldsa_sig_len(MLDSA$K_44)));
}

static void mldsa_bad_prehash(void)
{
    mldsa_sign_prehash(MLDSA$K_44, T32(g_buf[0], mldsa_sk_len(MLDSA$K_44)), T64(g_buf[1], 10), T32(g_buf[2], 0),
                       HASH$K_MD5, T32(g_buf[3], 32), T32(g_buf[4], mldsa_sig_len(MLDSA$K_44)));
}

static void mldsa_short_sig(void)
{
    mldsa_sign(MLDSA$K_65, T32(g_buf[0], mldsa_sk_len(MLDSA$K_65)), T64(g_buf[1], 10), T32(g_buf[2], 0),
               T32(g_buf[3], 32), T32(g_buf[4], mldsa_sig_len(MLDSA$K_65) - 1));
}

static void slhdsa_bad_addrnd(void)
{
    slhdsa_sign(SLHDSA$K_SHAKE_128F, T32(g_buf[0], 64), T64(g_buf[1], 10), T32(g_buf[2], 0), T32(g_buf[3], 5),
                T32(g_buf[4], slhdsa_sig_len(SLHDSA$K_SHAKE_128F)));
}

static void slhdsa_bad_param(void)
{
    slhdsa_keygen(13, T32(g_buf[0], 48), T32(g_buf[1], 32), T32(g_buf[2], 64));
}

static void slhdsa_overlap(void)
{
    /* the signature written over the private key */
    slhdsa_sign(SLHDSA$K_SHA2_128F, T32(g_buf[0], 64), T64(g_buf[1], 10), T32(g_buf[2], 0), T32(g_buf[3], 0),
                T32(g_buf[0], slhdsa_sig_len(SLHDSA$K_SHA2_128F)));
}

static void hss_odd_types(void)
{
    unsigned int t[3] = { LMS$K_SHA256_M32_H5, LMOTS$K_SHA256_N32_W8, LMS$K_SHA256_M32_H5 };
    (void) hss_sk_len(types_of(t, 3));
}

static void hss_mixed_hash(void)
{
    unsigned int t[2] = { LMS$K_SHA256_M32_H5, LMOTS$K_SHAKE_N32_W8 };
    (void) hss_pk_len(types_of(t, 2));
}

static void hss_nine_levels(void)
{
    unsigned int t[18], i;
    for (i = 0; i < 9; i++) {
        t[2 * i] = LMS$K_SHA256_M32_H5;
        t[2 * i + 1] = LMOTS$K_SHA256_N32_W8;
    }
    (void) hss_sig_len(types_of(t, 18));
}

static void hss_wrong_sig_length(void)
{
    unsigned int t[2] = { LMS$K_SHA256_M24_H5, LMOTS$K_SHA256_N24_W8 };
    size_t kl = hss_sk_len(types_of(t, 2)), pl = hss_pk_len(types_of(t, 2));
    hss_keygen(types_of(t, 2), T32(g_buf[0], 40), T32(g_buf[1], pl), T32(g_buf[2], kl));
    hss_sign(T32(g_buf[2], kl), T64(g_buf[3], 10), T64(g_buf[4], hss_sig_len(types_of(t, 2)) + 1));
}

static void xmss_bad_param(void)
{
    (void) xmss_sig_len(0x16);
}

static void xmss_wrong_sk_length(void)
{
    xmss_sign(XMSS$K_SHA2_10_256, T32(g_buf[0], xmss_sk_len(XMSS$K_SHA2_10_256) - 1), T64(g_buf[1], 10),
              T64(g_buf[2], xmss_sig_len(XMSS$K_SHA2_10_256)));
}

static void before_init(void)
{
    CR$CONTEXT(s);
    sha3_new(&s, SHA3$K_256);
}

static void program_errors(void)
{
    printf("pqc_test: program errors\n");
    must_die("SHA-3: sha3_end on a SHAKE sponge", sha3_end_on_shake, "%DSC-F-BUGCHECK");
    must_die("SHA-3: sha3_squeeze on a SHA-3 sponge", sha3_squeeze_on_sha3, "%DSC-F-BUGCHECK");
    must_die("SHA-3: unknown function", sha3_unknown, "%DSC-F-BUGCHECK");
    must_die("ML-KEM: unknown parameter set", mlkem_bad_param, "%DSC-F-BUGCHECK");
    must_die("ML-KEM: seed of 32 bytes", mlkem_short_seed, "%DSC-F-BUGCHECK");
    must_die("ML-KEM: shared secret string of 16 bytes", mlkem_short_ss, "%DSC-F-BUGCHECK");
    must_die("ML-DSA: context of 256 bytes", mldsa_long_ctx, "%DSC-F-BUGCHECK");
    must_die("ML-DSA: MD5 as pre-hash", mldsa_bad_prehash, "%DSC-F-BUGCHECK");
    must_die("ML-DSA: signature string one byte short", mldsa_short_sig, "%DSC-F-BUGCHECK");
    must_die("SLH-DSA: addrnd of 5 bytes", slhdsa_bad_addrnd, "%DSC-F-BUGCHECK");
    must_die("SLH-DSA: unknown parameter set", slhdsa_bad_param, "%DSC-F-BUGCHECK");
    must_die("SLH-DSA: signature over the private key", slhdsa_overlap, "%DSC-F-BUGCHECK");
    must_die("HSS: an odd number of types", hss_odd_types, "%DSC-F-BUGCHECK");
    must_die("HSS: LMS and LM-OTS of two hashes", hss_mixed_hash, "%DSC-F-BUGCHECK");
    must_die("HSS: nine levels", hss_nine_levels, "%DSC-F-BUGCHECK");
    must_die("HSS: signature string of another length", hss_wrong_sig_length, "%DSC-F-BUGCHECK");
    must_die("XMSS: unknown parameter set", xmss_bad_param, "%DSC-F-BUGCHECK");
    must_die("XMSS: private key string one byte short", xmss_wrong_sk_length, "%DSC-F-BUGCHECK");
}

/* ---- 3. data errors ------------------------------------------------------ */

/* Flips one bit in each of the bytes at the offsets in at (sorted, up to the
 * string's end) of sig in turn; every changed signature must give bad. */
typedef unsigned int (*verify_fn)(const unsigned char *sig, size_t n);

static int each_part_rejected(unsigned char *sig, size_t n, verify_fn v, unsigned int bad)
{
    size_t step = n / 23 + 1, i;
    int all = v(sig, n) == SS$_NORMAL;
    for (i = 0; i < n; i += step) {
        sig[i] ^= (unsigned char) (1u << (i % 8));
        all &= v(sig, n) == bad;
        sig[i] ^= (unsigned char) (1u << (i % 8));
    }
    sig[n - 1] ^= 0x80;                              /* the last byte, always */
    all &= v(sig, n) == bad;
    sig[n - 1] ^= 0x80;
    all &= v(sig, n - 1) == bad && v(sig, n + 1) == bad && v(sig, 0) == bad;
    return all && v(sig, n) == SS$_NORMAL;
}

static unsigned char g_pk[4000], g_msg[64], g_ctx[8];
static size_t g_pkn;
static unsigned int g_param;

static unsigned int v_mldsa(const unsigned char *s, size_t n)
{
    return mldsa_verify(g_param, T32(g_pk, g_pkn), T64(g_msg, 64), T32(g_ctx, 8), T32(s, n));
}

static unsigned int v_slhdsa(const unsigned char *s, size_t n)
{
    return slhdsa_verify(g_param, T32(g_pk, g_pkn), T64(g_msg, 64), T32(g_ctx, 8), T32(s, n));
}

static unsigned int v_hss(const unsigned char *s, size_t n)
{
    return hss_verify(T32(g_pk, g_pkn), T64(g_msg, 64), T64(s, n));
}

static unsigned int v_xmss(const unsigned char *s, size_t n)
{
    return xmss_verify(g_param, T32(g_pk, g_pkn), T64(g_msg, 64), T64(s, n));
}

static void data_errors(void)
{
    unsigned char seed[96], *sk = malloc(5000), *sig = malloc(60000), *ct = malloc(2000), ss[32], ss2[32];
    unsigned int t[6], st, i;
    size_t kl, sl, pl;
    int all;
    printf("pqc_test: data errors\n");
    for (i = 0; i < sizeof seed; i++) seed[i] = (unsigned char) (i * 13 + 7);
    for (i = 0; i < sizeof g_msg; i++) g_msg[i] = (unsigned char) (i ^ 0x33);
    for (i = 0; i < sizeof g_ctx; i++) g_ctx[i] = (unsigned char) i;

    /* ML-KEM: a changed ciphertext decapsulates to another secret (implicit rejection), status normal;
     * a ciphertext of the wrong length and an ek with a coefficient of q are data errors */
    ok_st("mlkem_keygen", mlkem_keygen(MLKEM$K_768, T32(seed, 64), T32(g_pk, 1184), T32(sk, 2400)));
    ok_st("mlkem_encaps", mlkem_encaps(MLKEM$K_768, T32(g_pk, 1184), T32(seed + 64, 32), T32(ct, 1088), T32(ss, 32)));
    ok_st("mlkem_decaps", mlkem_decaps(MLKEM$K_768, T32(sk, 2400), T32(ct, 1088), T32(ss2, 32)));
    all = memcmp(ss, ss2, 32) == 0;
    ct[500] ^= 4;
    all &= mlkem_decaps(MLKEM$K_768, T32(sk, 2400), T32(ct, 1088), T32(ss2, 32)) == SS$_NORMAL && memcmp(ss, ss2, 32) != 0;
    ct[500] ^= 4;
    check_true("ML-KEM: changed ciphertext -> another secret (implicit rejection)", all);
    check_true("ML-KEM: ciphertext of 1087 bytes -> CR$_BADLEN",
               mlkem_decaps(MLKEM$K_768, T32(sk, 2400), T32(ct, 1087), T32(ss2, 32)) == CR$_BADLEN);
    g_pk[0] = 0x01; g_pk[1] = 0xFD;                     /* the first coefficient 3329 = q */
    check_true("ML-KEM: encapsulation key with a coefficient of q -> CR$_BADKEY",
               mlkem_encaps(MLKEM$K_768, T32(g_pk, 1184), T32(seed, 32), T32(ct, 1088), T32(ss, 32)) == CR$_BADKEY);
    sk[1500] ^= 1;                                      /* inside the copy of ek, so H(ek) no longer matches */
    check_true("ML-KEM: decapsulation key whose hash does not match -> CR$_BADKEY",
               mlkem_decaps(MLKEM$K_768, T32(sk, 2400), T32(ct, 1088), T32(ss2, 32)) == CR$_BADKEY);

    /* ML-DSA */
    g_param = MLDSA$K_44;
    g_pkn = mldsa_pk_len(g_param);
    sl = mldsa_sig_len(g_param);
    ok_st("mldsa_keygen", mldsa_keygen(g_param, T32(seed, 32), T32(g_pk, g_pkn), T32(sk, mldsa_sk_len(g_param))));
    ok_st("mldsa_sign", mldsa_sign(g_param, T32(sk, mldsa_sk_len(g_param)), T64(g_msg, 64), T32(g_ctx, 8),
                                   T32(seed, 32), T32(sig, sl)));
    check_true("ML-DSA: each part of the signature changed, cut, lengthened -> CR$_BADSIG",
               each_part_rejected(sig, sl, v_mldsa, CR$_BADSIG));
    check_true("ML-DSA: another context -> CR$_BADSIG",
               mldsa_verify(g_param, T32(g_pk, g_pkn), T64(g_msg, 64), T32(g_ctx, 7), T32(sig, sl)) == CR$_BADSIG);
    check_true("ML-DSA: public key of the wrong length -> CR$_BADKEY",
               mldsa_verify(g_param, T32(g_pk, g_pkn - 1), T64(g_msg, 64), T32(g_ctx, 8), T32(sig, sl)) == CR$_BADKEY);

    /* SLH-DSA */
    g_param = SLHDSA$K_SHAKE_128F;
    g_pkn = 32;
    sl = slhdsa_sig_len(g_param);
    ok_st("slhdsa_keygen", slhdsa_keygen(g_param, T32(seed, 48), T32(g_pk, 32), T32(sk, 64)));
    ok_st("slhdsa_sign", slhdsa_sign(g_param, T32(sk, 64), T64(g_msg, 64), T32(g_ctx, 8), T32(seed, 0), T32(sig, sl)));
    check_true("SLH-DSA: each part of the signature changed, cut, lengthened -> CR$_BADSIG",
               each_part_rejected(sig, sl, v_slhdsa, CR$_BADSIG));
    check_true("SLH-DSA: the message as pre-hashed -> CR$_BADSIG",
               slhdsa_verify_prehash(g_param, T32(g_pk, 32), T64(g_msg, 64), T32(g_ctx, 8), HASH$K_SHA256, T32(sig, sl)) ==
                   CR$_BADSIG);
    check_true("SLH-DSA: public key of the wrong length -> CR$_BADKEY",
               slhdsa_verify(g_param, T32(g_pk, 31), T64(g_msg, 64), T32(g_ctx, 8), T32(sig, sl)) == CR$_BADKEY);

    /* HSS, two levels of height 5: signatures checked, damaged, the key used up */
    t[0] = LMS$K_SHA256_M24_H5; t[1] = LMOTS$K_SHA256_N24_W4; t[2] = LMS$K_SHA256_M24_H5; t[3] = LMOTS$K_SHA256_N24_W8;
    kl = hss_sk_len(types_of(t, 4)); pl = hss_pk_len(types_of(t, 4)); sl = hss_sig_len(types_of(t, 4));
    g_pkn = pl;
    ok_st("hss_keygen", hss_keygen(types_of(t, 4), T32(seed, 40), T32(g_pk, pl), T32(sk, kl)));
    ok_st("hss_sign", hss_sign(T32(sk, kl), T64(g_msg, 64), T64(sig, sl)));
    check_true("HSS: each part of the signature changed, cut, lengthened -> CR$_BADSIG",
               each_part_rejected(sig, sl, v_hss, CR$_BADSIG));
    g_pk[3] = 3;
    check_true("HSS: public key of another L -> CR$_BADSIG", v_hss(sig, sl) == CR$_BADSIG);
    g_pk[3] = 9;
    check_true("HSS: public key with L 9 -> CR$_BADKEY", v_hss(sig, sl) == CR$_BADKEY);
    g_pk[3] = 2;
    check_true("HSS: public key of the wrong length -> CR$_BADKEY",
               hss_verify(T32(g_pk, pl - 1), T64(g_msg, 64), T64(sig, sl)) == CR$_BADKEY);
    sk[6] = 3; sk[7] = 0xDE;                            /* counter 990: leaf 30 above, leaf 30 below; then 991, 992 */
    all = 1;
    for (i = 0; i < 3; i++) {
        all &= hss_sign(T32(sk, kl), T64(g_msg, 64), T64(sig, sl)) == SS$_NORMAL && v_hss(sig, sl) == SS$_NORMAL;
    }
    check_true("HSS: signatures across a change of the lower tree verify", all);
    sk[6] = 3; sk[7] = 0xFF;                            /* 1023: the last one-time key */
    st = hss_sign(T32(sk, kl), T64(g_msg, 64), T64(sig, sl));
    all = st == SS$_NORMAL && v_hss(sig, sl) == SS$_NORMAL && sk[6] == 4 && sk[7] == 0;
    for (i = 0; i < 24; i++) all &= sk[12 + 16 + i] == 0;   /* SEED wiped */
    check_true("HSS: the last signature verifies, SEED wiped from the key", all);
    check_true("HSS: key used up -> CR$_KEYUSED", hss_sign(T32(sk, kl), T64(g_msg, 64), T64(sig, sl)) == CR$_KEYUSED);
    sk[11] = 3;
    check_true("HSS: private key of another L -> CR$_BADKEY",
               hss_sign(T32(sk, kl), T64(g_msg, 64), T64(sig, sl)) == CR$_BADKEY);

    /* XMSS^MT with trees of height 5: the same */
    g_param = XMSSMT$K_SHA2_20_4_192;
    g_pkn = xmss_pk_len(g_param);
    kl = xmss_sk_len(g_param);
    sl = xmss_sig_len(g_param);
    ok_st("xmss_keygen", xmss_keygen(g_param, T32(seed, 72), T32(g_pk, g_pkn), T32(sk, kl)));
    ok_st("xmss_sign", xmss_sign(g_param, T32(sk, kl), T64(g_msg, 64), T64(sig, sl)));
    check_true("XMSS^MT: each part of the signature changed, cut, lengthened -> CR$_BADSIG",
               each_part_rejected(sig, sl, v_xmss, CR$_BADSIG));
    sig[0] = 0x10;                                      /* index 2^20 */
    check_true("XMSS^MT: index beyond the tree -> CR$_BADSIG", v_xmss(sig, sl) == CR$_BADSIG);
    check_true("XMSS^MT: public key of another set -> CR$_BADKEY",
               xmss_verify(XMSSMT$K_SHA2_20_2_192, T32(g_pk, g_pkn), T64(g_msg, 64), T64(sig, sl)) == CR$_BADKEY);
    sk[4] = 0x0F; sk[5] = 0xFF; sk[6] = 0xFF;          /* index 2^20 - 1: the last one-time key */
    st = xmss_sign(g_param, T32(sk, kl), T64(g_msg, 64), T64(sig, sl));
    all = st == SS$_NORMAL && v_xmss(sig, sl) == SS$_NORMAL && sk[4] == 0x10 && sk[5] == 0 && sk[6] == 0;
    for (i = 0; i < 48; i++) all &= sk[7 + i] == 0;     /* SK_SEED and SK_PRF wiped */
    check_true("XMSS^MT: the last signature verifies, SK_SEED and SK_PRF wiped", all);
    check_true("XMSS^MT: key used up -> CR$_KEYUSED",
               xmss_sign(g_param, T32(sk, kl), T64(g_msg, 64), T64(sig, sl)) == CR$_KEYUSED);
    sk[3] = 0x21;
    check_true("XMSS^MT: private key of another set -> CR$_BADKEY",
               xmss_sign(g_param, T32(sk, kl), T64(g_msg, 64), T64(sig, sl)) == CR$_BADKEY);
    free(sk); free(sig); free(ct);
}

int main(int argc, char **argv)
{
    g_prog = "pqc_test";
    if (argc != 2) {
        fprintf(stderr, "usage: pqc_test <vectors>\n");
        return 2;
    }
    must_die("cryptography used before cr_init", before_init, "%DSC-F-BUGCHECK");
    ok_st("cr_init", cr_init(0));
    vectors(argv[1]);
    program_errors();
    data_errors();
    zone_clean();
    printf("pqc_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
