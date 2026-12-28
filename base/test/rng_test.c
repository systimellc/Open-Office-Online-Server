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
 * rng_test.c - the tests of the base library's random number parts: the
 * Hash_DRBG (drbg.c), the health tests (health.c) and the noise source
 * (noise.c) the entropy daemon is built on.
 *
 *   rng_test <vectors>     the output of mk_rng_vectors.py
 *
 * 1. the DRBG against NIST's ACVP vectors: all six hash functions, with and
 *    without prediction resistance, with reseeds and additional input;
 * 2. what the vectors do not show: the reseed interval and CR$_RESEED, the
 *    strengths, the health tests' cutoffs against SP 800-90B's table, the
 *    start-up test, a stuck source caught by each test, the noise source's
 *    blocks and RDSEED;
 * 3. program errors: each must end the process with a bugcheck;
 * 4. the crypto zone at the end: every context freed, nothing damaged.
 *
 * What the tests cannot show: the entropy of the jitter on a given
 * machine. That is the assessment's (entropyd/README.md, tools/ea.c).
 */
#include "test_common.h"
#include "drbg.h"
#include "health.h"
#include "noise.h"
#include "cr_int.h"        /* cr_ctx_empty */

/* ---- 1. the vectors -------------------------------------------------------- */

static unsigned char g_out[DRBG_MAXREQ];

/* One step of a vector: "R:<entropy>:<addin>" or "G:<entropy>:<addin>". */
static void vec_step(struct dsc$descriptor_a *d, char *step, unsigned int pr, size_t nb)
{
    char *a = step + 2, *b = strchr(a, ':');
    size_t en, an;
    unsigned char *e, *ad;
    *b = 0;
    e = unhex(a, &en);
    ad = unhex(b + 1, &an);
    if (step[0] == 'R') {
        drbg_reseed(d, T64(e, en), T64(ad, an));
    } else if (pr) {
        drbg_reseed(d, T64(e, en), T64(ad, an));      /* SP 800-90A 9.3.1: the addin goes into the reseed */
        ok_st("drbg_generate", drbg_generate(d, T64(g_out, nb), T64(ad, 0)));
    } else {
        ok_st("drbg_generate", drbg_generate(d, T64(g_out, nb), T64(ad, an)));
    }
    free(e);
    free(ad);
}

/* GD <hash> <pr> <bytes> <entropy> <nonce> <perso> <steps> <out> */
static void vec_drbg(char **f, long line)
{
    CR$CONTEXT(d);
    char what[64], *step, *save = NULL;
    unsigned int alg = (unsigned int) atoi(f[1]), pr = (unsigned int) atoi(f[2]);
    size_t nb = (size_t) atol(f[3]), en, nn, pn;
    unsigned char *e = unhex(f[4], &en), *n = unhex(f[5], &nn), *p = unhex(f[6], &pn);
    ok_st("drbg_new", drbg_new(&d, alg, T64(e, en), T64(n, nn), T64(p, pn), 1000));
    for (step = strtok_r(f[7], ",", &save); step; step = strtok_r(NULL, ",", &save)) vec_step(&d, step, pr, nb);
    drbg_free(&d);
    snprintf(what, sizeof what, "Hash_DRBG line %ld (hash %u, pr %u)", line, alg, pr);
    check_hex(what, g_out, nb, f[8]);
    free(e);
    free(n);
    free(p);
}

static void vectors(const char *path)
{
    static char buf[200000];
    char *f[16], *save = NULL;
    long line = 0, done = 0;
    int nf;
    FILE *in = fopen(path, "r");
    if (!in) {
        perror(path);
        exit(2);
    }
    while (fgets(buf, sizeof buf, in)) {
        line++;
        nf = 0;
        for (f[0] = strtok_r(buf, " \n", &save); f[nf] && nf < 15; f[++nf] = strtok_r(NULL, " \n", &save)) {
        }
        if (nf == 9 && strcmp(f[0], "GD") == 0) {
            vec_drbg(f, line);
            done++;
        } else if (nf > 0) {
            fprintf(stderr, "rng_test: %s:%ld: line not understood\n", path, line);
            exit(2);
        }
    }
    fclose(in);
    printf("rng_test: %ld vector lines\n", done);
    check_true("vectors: all 180 ACVP Hash_DRBG lines read", done == 180);
}

/* ---- 2. behaviour the vectors do not show ---------------------------------- */

static unsigned char g_a[256], g_b[256];

static void drbg_behaviour(void)
{
    CR$CONTEXT(d);
    int i, same = 1;
    memset(g_a, 0x11, sizeof g_a);
    check_true("Hash_DRBG: strength of SHA-224 is 24 bytes", drbg_strength(HASH$K_SHA224) == 24);
    check_true("Hash_DRBG: strength of SHA-512/224 is 24 bytes", drbg_strength(HASH$K_SHA512_224) == 24);
    check_true("Hash_DRBG: strength of SHA-256 is 32 bytes", drbg_strength(HASH$K_SHA256) == 32);
    check_true("Hash_DRBG: strength of SHA-512 is 32 bytes", drbg_strength(HASH$K_SHA512) == 32);
    ok_st("drbg_new", drbg_new(&d, HASH$K_SHA512, T64(g_a, 32), T64(g_a, 16), T64(g_a, 0), 3));
    for (i = 0; i < 3; i++) ok_st("drbg_generate within the interval", drbg_generate(&d, T64(g_b, 64), T64(g_a, 0)));
    memset(g_out, 0x5A, 64);
    check_true("Hash_DRBG: the 4th generate of interval 3 asks for a reseed",
               drbg_generate(&d, T64(g_out, 64), T64(g_a, 0)) == CR$_RESEED);
    for (i = 0; i < 64; i++) same &= g_out[i] == 0x5A;
    check_true("Hash_DRBG: CR$_RESEED leaves the output untouched", same);
    drbg_reseed(&d, T64(g_a, 32), T64(g_a, 5));
    check_true("Hash_DRBG: after the reseed it generates again",
               drbg_generate(&d, T64(g_out, 64), T64(g_a, 0)) == SS$_NORMAL);
    check_true("Hash_DRBG: the output after the reseed differs from before", memcmp(g_out, g_b, 64) != 0);
    ok_st("drbg_generate of the maximum", drbg_generate(&d, T64(g_out, DRBG_MAXREQ), T64(g_a, 0)));
    drbg_free(&d);
    check_true("Hash_DRBG: drbg_free empties the context", cr_ctx_empty(&d));
}

/* the cutoffs of hq quarter bits: SP 800-90B's own values where its table
 * has them (4.4.2), C = 1 + ceil(20 / H) for the Repetition Count Test */
static void health_cutoffs(void)
{
    static const unsigned int hq[] = { 2, 4, 8, 16, 32 }, apt[] = { 410, 311, 177, 62, 13 };
    CR$CONTEXT(h);
    char what[96];
    unsigned int i, rct;
    for (i = 0; i < 5; i++) {
        ok_st("health_new", health_new(&h, hq[i]));
        rct = 1 + (80 + hq[i] - 1) / hq[i];
        snprintf(what, sizeof what, "health: H = %u/4 bits: RCT cutoff %u, APT cutoff %u", hq[i], rct, apt[i]);
        check_true(what, health_cutoff(&h, 0) == rct && health_cutoff(&h, 1) == apt[i]);
        health_free(&h);
    }
}

static void health_behaviour(void)
{
    CR$CONTEXT(h);
    unsigned int i, st = 0, at = 0, c;
    ok_st("health_new", health_new(&h, 4));

    /* the start-up test: 1024 samples of a good source */
    for (i = 0; i < HEALTH_STARTUP - 1; i++) st |= health_sample(&h, (unsigned int) (rnd() & 0xFFu)) ^ SS$_NORMAL;
    check_true("health: not ready after 1023 good samples", st == 0 && !health_ready(&h));
    (void) health_sample(&h, (unsigned int) (rnd() & 0xFFu));
    check_true("health: ready after the 1024th", health_ready(&h));

    /* a stuck source: the Repetition Count Test fires at its cutoff (21) */
    c = health_cutoff(&h, 0);
    for (i = 1; i <= c + 5 && at == 0; i++)
        if (health_sample(&h, 0xA5) == CR$_NOISEFAIL) at = i;
    check_true("health: a stuck source fails the Repetition Count Test at the cutoff", at == c || at == c - 1);
    check_true("health: the failure is sticky", health_sample(&h, (unsigned int) (rnd() & 0xFFu)) == CR$_NOISEFAIL);
    check_true("health: not ready after a failure", !health_ready(&h));
    health_restart(&h);
    check_true("health: health_restart forgets the failure", health_sample(&h, 1) == SS$_NORMAL && !health_ready(&h));
    health_free(&h);

    /* a biased source no run gives away: hq 32 (8 bits, APT cutoff 13) and
     * one value every other sample - the Adaptive Proportion Test fires */
    ok_st("health_new", health_new(&h, 32));
    at = 0;
    for (i = 0; i < 64 && at == 0; i++)
        if (health_sample(&h, i % 2 == 0 ? 0x3C : 0x40 + i) == CR$_NOISEFAIL) at = i + 1;
    check_true("health: a biased source fails the Adaptive Proportion Test (13th repeat in the window)", at == 25);
    health_free(&h);
}

static void noise_behaviour(void)
{
    CR$CONTEXT(n);
    unsigned int st;
    ok_st("noise_new", noise_new(&n, 4));
    st = noise_harvest(&n, T64(g_a, NOISE_BLOCK));
    check_true("noise: a conditioned block", st == SS$_NORMAL && !all_zero(g_a, NOISE_BLOCK));
    st = noise_harvest(&n, T64(g_b, NOISE_BLOCK));
    check_true("noise: the next block differs", st == SS$_NORMAL && memcmp(g_a, g_b, NOISE_BLOCK) != 0);
    check_true("noise: at least 1024 + 2 x 576 samples counted (one start-up test)", noise_count(&n, 0) >= 1024 + 2 * 576);
    check_true("noise: no health failure", noise_count(&n, 1) == 0);
    noise_raw(&n, T64(g_a, 256));
    check_true("noise: raw samples are not all one value", memcmp(g_a, g_a + 1, 255) != 0);
    noise_free(&n);
    check_true("noise: noise_free empties the context", cr_ctx_empty(&n));
    check_true("noise: the cycle counter runs", noise_ticks() != noise_ticks());
    if (noise_has_rdseed()) {
        check_true("RDSEED: 256 bytes", noise_rdseed(T64(g_a, 256)) == SS$_NORMAL && !all_zero(g_a, 256));
        check_true("RDSEED: the next 32 differ", noise_rdseed(T64(g_b, 32)) == SS$_NORMAL && memcmp(g_a, g_b, 32) != 0);
    } else {
        printf("rng_test: this processor has no RDSEED - its tests skipped\n");
    }
}

/* ---- 3. program errors ----------------------------------------------------- */

static void drbg_md5(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_MD5, T64(g_a, 32), T64(g_a, 16), T64(g_a, 0), 10);
}

static void drbg_short_entropy(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_SHA512, T64(g_a, 31), T64(g_a, 16), T64(g_a, 0), 10);
}

static void drbg_short_nonce(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_SHA256, T64(g_a, 32), T64(g_a, 15), T64(g_a, 0), 10);
}

static void drbg_interval_0(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_SHA256, T64(g_a, 32), T64(g_a, 16), T64(g_a, 0), 0);
}

static void drbg_big_request(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_SHA256, T64(g_a, 32), T64(g_a, 16), T64(g_a, 0), 10);
    (void) drbg_generate(&d, T64(g_out, 0), T64(g_a, 0));
}

static void drbg_short_reseed(void)
{
    CR$CONTEXT(d);
    (void) drbg_new(&d, HASH$K_SHA224, T64(g_a, 24), T64(g_a, 12), T64(g_a, 0), 10);
    drbg_reseed(&d, T64(g_a, 23), T64(g_a, 0));
}

static void health_hq_33(void)
{
    CR$CONTEXT(h);
    (void) health_new(&h, 33);
}

/* a sample of nine bits: the caller has not cut it to the eight the tests
 * are made for (health_sample) */
static void health_wide_sample(void)
{
    CR$CONTEXT(h);
    if ($VMS_STATUS_SUCCESS(health_new(&h, 4))) (void) health_sample(&h, 0x100);
}

static void health_which_2(void)
{
    CR$CONTEXT(h);
    (void) health_new(&h, 4);
    (void) health_cutoff(&h, 2);
}

static void noise_short_block(void)
{
    CR$CONTEXT(n);
    (void) noise_new(&n, 4);
    (void) noise_harvest(&n, T64(g_a, 32));
}

static void rdseed_odd(void)
{
    (void) noise_rdseed(T64(g_a, 12));
}

static void program_errors(void)
{
    printf("rng_test: program errors\n");
    must_die("Hash_DRBG: MD5", drbg_md5, "%DSC-F-BUGCHECK");
    must_die("Hash_DRBG: entropy below the strength", drbg_short_entropy, "%DSC-F-BUGCHECK");
    must_die("Hash_DRBG: nonce below half the strength", drbg_short_nonce, "%DSC-F-BUGCHECK");
    must_die("Hash_DRBG: reseed interval 0", drbg_interval_0, "%DSC-F-BUGCHECK");
    must_die("Hash_DRBG: request of 0 bytes", drbg_big_request, "%DSC-F-BUGCHECK");
    must_die("Hash_DRBG: reseed entropy below the strength", drbg_short_reseed, "%DSC-F-BUGCHECK");
    must_die("health: 33 quarter bits", health_hq_33, "%DSC-F-BUGCHECK");
    must_die("health: cutoff of a third test", health_which_2, "%DSC-F-BUGCHECK");
    must_die("health: a sample of nine bits", health_wide_sample, "sample of more than eight bits");
    must_die("noise: harvest into 32 bytes", noise_short_block, "%DSC-F-BUGCHECK");
    must_die("RDSEED: 12 bytes", rdseed_odd, "%DSC-F-BUGCHECK");
}

static void before_init(void)
{
    CR$CONTEXT(h);
    (void) health_new(&h, 4);
}

int main(int argc, char **argv)
{
    g_prog = "rng_test";
    if (argc != 2) {
        fprintf(stderr, "usage: rng_test <vectors>\n");
        return 2;
    }
    must_die("random parts used before cr_init", before_init, "%DSC-F-BUGCHECK");
    ok_st("cr_init", cr_init(0));
    vectors(argv[1]);
    drbg_behaviour();
    health_cutoffs();
    health_behaviour();
    noise_behaviour();
    program_errors();
    zone_clean();
    printf("rng_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
