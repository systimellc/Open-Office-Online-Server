/*
 * Copyright (C) Bruli, 2026
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * ea.c - min-entropy estimates of raw noise samples, after NIST SP 800-90B
 * (January 2018), section 6.3: the estimators of the non-IID track that
 * apply to 8-bit samples - the Most Common Value (6.3.1), t-Tuple (6.3.5),
 * Longest Repeated Substring (6.3.6), and the four predictors MultiMCW
 * (6.3.7), Lag (6.3.8), MultiMMC (6.3.9) and LZ78Y (6.3.10). The estimate
 * is the smallest of them.
 *
 *   ea <file>        one sample per byte, as "entropyd --raw" writes them
 *
 * Our own implementation, written from the publication, as everything in
 * this project; for a formal validation NIST's own tool is the reference.
 * Not here: the bitstring estimates of 6.3.2 - 6.3.4 (Collision, Markov,
 * Compression), which SP 800-90B applies to binary data and to the bits of
 * non-binary data for the initial entropy estimate, and the restart tests
 * of 3.1.4.
 *
 * Test code, not product code: it may use the C library and floating point.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *s;
static long L;

/* the upper bound of a proportion p over n trials at 99% (the 2.576 of
 * every estimator) */
static double upper(double p, double n)
{
    double u = p + 2.576 * sqrt(p * (1.0 - p) / (n - 1.0));
    return u > 1.0 ? 1.0 : u;
}

static double mcv(void)
{
    long c[256] = { 0 }, i, m = 0;
    for (i = 0; i < L; i++) c[s[i]]++;
    for (i = 0; i < 256; i++)
        if (c[i] > m) m = c[i];
    return -log2(upper((double) m / L, L));
}

/* t-Tuple and LRS together: the tuples of each length W, as 64-bit rolling
 * hashes sorted; the most common's count and the sum of C(count, 2) */
static int cmp64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
    return x < y ? -1 : x > y;
}

static void tuple_lrs(double *ht, double *hl)
{
    uint64_t *h = malloc(sizeof(uint64_t) * L), *t = malloc(sizeof(uint64_t) * L);
    long W, i, n, run, maxrun;
    double pmax_t = 0, pmax_l = 0, sum, pairs;
    int t_done = 0;
    for (i = 0; i < L; i++) h[i] = 0;
    for (W = 1; W < 200; W++) {
        n = L - W + 1;
        for (i = 0; i < n; i++) {
            h[i] = h[i] * 0x100000001B3ull + (uint64_t) s[i + W - 1] + 1;
            t[i] = h[i];
        }
        qsort(t, (size_t) n, sizeof(uint64_t), cmp64);
        maxrun = 0;
        sum = 0;
        for (i = 0; i < n; i += run) {
            run = 1;
            while (i + run < n && t[i + run] == t[i]) run++;
            if (run > maxrun) maxrun = run;
            sum += (double) run * (run - 1) / 2.0;
        }
        if (!t_done && maxrun >= 35) {
            double p = pow((double) maxrun / n, 1.0 / W);
            if (p > pmax_t) pmax_t = p;
        } else if (!t_done) {
            t_done = 1;                 /* u = W: the LRS starts here */
        }
        if (t_done) {
            if (maxrun < 2) break;      /* past v, the longest repeated length */
            pairs = (double) n * (n - 1) / 2.0;
            double p = pow(sum / pairs, 1.0 / W);
            if (p > pmax_l) pmax_l = p;
        }
    }
    *ht = -log2(upper(pmax_t, L));
    /* no length below 200 whose most common tuple came fewer than 35 times:
     * the LRS estimate does not apply (the t-Tuple estimate is near 0 then) */
    *hl = t_done ? -log2(upper(pmax_l, L)) : 8.0;
    free(h);
    free(t);
}

/* the local predictability of 6.3.7 step 10 (and of the other predictors):
 * the p for which a longest run of r - 1 correct predictions in N is the
 * 99% bound */
static double p_local(long N, long r)
{
    double lo = 0.0, hi = 1.0, p, q, x, v;
    int it, j;
    for (it = 0; it < 100; it++) {
        p = (lo + hi) / 2.0;
        q = 1.0 - p;
        x = 1.0;
        for (j = 0; j < 10; j++) x = 1.0 + q * pow(p, (double) r) * pow(x, (double) r + 1.0);
        v = (1.0 - p * x) / ((r + 1.0 - r * x) * q) / pow(x, (double) N + 1.0);
        if (v > 0.99) lo = p; else hi = p;  /* v falls as p rises */
    }
    return (lo + hi) / 2.0;
}

/* the end of every predictor: global and local predictability */
static double pred_entropy(long N, long correct, long longest)
{
    double pg = (double) correct / N, pgu, pl;
    pgu = correct == 0 ? 1.0 - pow(0.01, 1.0 / N) : upper(pg, N);
    pl = p_local(N, longest + 1);
    double p = pgu > pl ? pgu : pl;
    if (p < 1.0 / 256) p = 1.0 / 256;
    return p >= 1.0 ? 0.0 : -log2(p);
}

/* a scoreboard of subpredictors: the one with the highest score (the
 * latest on a tie) gives the prediction */
static double multimcw(void)
{
    static const long w[4] = { 63, 255, 1023, 4095 };
    long cnt[4][256] = { { 0 } }, last[256], score[4] = { 0 }, i, j, k, winner = 0, N = 0, correct = 0, run = 0, longest = 0;
    int pred[4];
    for (k = 0; k < 256; k++) last[k] = -1;
    for (i = 0; i < L; i++) {
        if (i >= w[0]) {
            for (j = 0; j < 4; j++) {
                long best = -1, bc = 0;
                if (i < w[j]) { pred[j] = -1; continue; }
                for (k = 0; k < 256; k++)
                    if (cnt[j][k] > bc || (cnt[j][k] == bc && bc > 0 && last[k] > last[best])) { bc = cnt[j][k]; best = k; }
                pred[j] = (int) best;
            }
            int p = pred[winner];
            N++;
            if (p == s[i]) { correct++; run++; if (run > longest) longest = run; } else run = 0;
            for (j = 0; j < 4; j++)
                if (pred[j] == s[i]) { score[j]++; if (score[j] >= score[winner]) winner = j; }
        }
        for (j = 0; j < 4; j++) {
            cnt[j][s[i]]++;
            if (i >= w[j]) cnt[j][s[i - w[j]]]--;
        }
        last[s[i]] = i;
    }
    return pred_entropy(N, correct, longest);
}

static double lag(void)
{
    enum { D = 128 };
    long score[D] = { 0 }, i, d, winner = 0, N = 0, correct = 0, run = 0, longest = 0;
    for (i = 1; i < L; i++) {
        long p = s[i - 1 - winner];
        if (winner < i) {
            N++;
            if (p == s[i]) { correct++; run++; if (run > longest) longest = run; } else run = 0;
        }
        for (d = 0; d < D && d < i; d++)
            if (s[i - 1 - d] == s[i]) { score[d]++; if (score[d] >= score[winner]) winner = d; }
    }
    return pred_entropy(N, correct, longest);
}

/* MultiMMC and LZ78Y keep counts of what followed a context of up to 16
 * samples: an open-addressing table of (context, follower) counts and of the
 * best follower per context */

#define TB (1u << 24)
static uint64_t *tk;           /* key: hash of (order, context) */
static uint32_t *tbest_cnt;    /* count of the best follower */
static uint8_t *tbest;         /* the best follower */
static uint64_t *fk;           /* follower table: hash of (order, context, value) */
static uint32_t *fc;
static long ctx_entries[17];

static uint64_t mix(uint64_t x)
{
    x ^= x >> 31; x *= 0x7FB5D329728EA185ull; x ^= x >> 27; x *= 0x81DADEF4BC2DD44Dull; x ^= x >> 33;
    return x | 1;
}

static long slot(uint64_t *keys, uint64_t k, int create, int *found)
{
    uint64_t i = k & (TB - 1);
    while (keys[i] != 0 && keys[i] != k) i = (i + 1) & (TB - 1);
    *found = keys[i] == k;
    if (!*found && create) keys[i] = k;
    return (long) i;
}

static uint64_t ctx_hash(long i, int d)
{
    uint64_t h = 0xCBF29CE484222325ull ^ (uint64_t) d;
    for (int j = 1; j <= d; j++) h = (h ^ s[i - j]) * 0x100000001B3ull;
    return mix(h);
}

/* counts value v after the context of order d ending before i; keeps the best */
static void learn(long i, int d, int v, long maxent)
{
    int f;
    uint64_t ck = ctx_hash(i, d);
    long cs = slot(tk, ck, 0, &f);
    if (!f) {
        if (ctx_entries[d] >= maxent) return;
        cs = slot(tk, ck, 1, &f);
        ctx_entries[d]++;
        tbest_cnt[cs] = 0;
    }
    uint64_t fkk = mix(ck * 0x9E3779B97F4A7C15ull + (uint64_t) v + 1);
    long fs = slot(fk, fkk, 1, &f);
    if (!f) fc[fs] = 0;
    fc[fs]++;
    if (fc[fs] > tbest_cnt[cs] || (fc[fs] == tbest_cnt[cs] && v > tbest[cs])) { tbest_cnt[cs] = fc[fs]; tbest[cs] = (uint8_t) v; }
}

/* the best follower of the context of order d before i: -1 if unknown */
static int predict(long i, int d, uint32_t *count)
{
    int f;
    long cs = slot(tk, ctx_hash(i, d), 0, &f);
    if (!f) return -1;
    *count = tbest_cnt[cs];
    return tbest[cs];
}

static void tables_reset(void)
{
    memset(tk, 0, sizeof(uint64_t) * TB);
    memset(fk, 0, sizeof(uint64_t) * TB);
    memset(ctx_entries, 0, sizeof ctx_entries);
}

static double multimmc(void)
{
    enum { D = 16 };
    long score[D + 1] = { 0 }, i, N = 0, correct = 0, run = 0, longest = 0;
    int winner = 1, d;
    tables_reset();
    for (i = 2; i < L; i++) {
        int pred[D + 1];
        for (d = 1; d <= D; d++) {
            uint32_t c;
            pred[d] = i - d >= 1 ? predict(i, d, &c) : -1;
        }
        if (i >= 3) {
            N++;
            if (pred[winner] == s[i]) { correct++; run++; if (run > longest) longest = run; } else run = 0;
            for (d = 1; d <= D; d++)
                if (pred[d] == s[i]) { score[d]++; if (score[d] >= score[winner]) winner = d; }
        }
        for (d = 1; d <= D && i - d >= 0; d++) learn(i, d, s[i], 100000);
    }
    return pred_entropy(N, correct, longest);
}

static double lz78y(void)
{
    enum { B = 16 };
    long i, N = 0, correct = 0, run = 0, longest = 0, total = 0;
    int d;
    tables_reset();
    for (i = B + 1; i < L; i++) {
        /* learn from the samples before s[i - 1] first, as 6.3.10 orders it */
        for (d = B; d >= 1; d--) {
            int f;
            if (total < 65536 || slot(tk, ctx_hash(i - 1, d), 0, &f) >= 0) {
                long before = ctx_entries[d];
                learn(i - 1, d, s[i - 1], total < 65536 ? 1L << 40 : before);
                if (ctx_entries[d] > before) total++;
            }
        }
        int best = -1;
        uint32_t bc = 0;
        for (d = B; d >= 1; d--) {
            uint32_t c = 0;
            int p = predict(i, d, &c);
            if (p >= 0 && c > bc) { bc = c; best = p; }
        }
        N++;
        if (best == s[i]) { correct++; run++; if (run > longest) longest = run; } else run = 0;
    }
    return pred_entropy(N, correct, longest);
}

int main(int argc, char **argv)
{
    FILE *f;
    double h[7], m;
    const char *names[7] = { "Most Common Value", "t-Tuple", "Longest Repeated Substring", "MultiMCW prediction",
                             "Lag prediction", "MultiMMC prediction", "LZ78Y prediction" };
    int i;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: ea <file of 8-bit samples>\n");
        return 2;
    }
    fseek(f, 0, SEEK_END);
    L = ftell(f);
    fseek(f, 0, SEEK_SET);
    s = malloc((size_t) L);
    if (L < 1000 || fread(s, 1, (size_t) L, f) != (size_t) L) {
        fprintf(stderr, "ea: need at least 1000 samples (SP 800-90B asks for 1,000,000)\n");
        return 2;
    }
    fclose(f);
    tk = calloc(TB, sizeof(uint64_t)); fk = calloc(TB, sizeof(uint64_t));
    tbest_cnt = calloc(TB, sizeof(uint32_t)); tbest = calloc(TB, 1); fc = calloc(TB, sizeof(uint32_t));
    h[0] = mcv();
    tuple_lrs(&h[1], &h[2]);
    h[3] = multimcw();
    h[4] = lag();
    h[5] = multimmc();
    h[6] = lz78y();
    m = 8;
    for (i = 0; i < 7; i++) {
        printf("%-28s %6.3f bits per sample\n", names[i], h[i]);
        if (h[i] < m) m = h[i];
    }
    printf("%-28s %6.3f bits per sample (%ld samples)\n", "min-entropy estimate", m, L);
    return 0;
}
