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
 * driver.c - a small coverage-guided fuzzing driver (test code)
 *
 * The fuzz targets have the entry point of libFuzzer and run under
 * libFuzzer where it is installed (make fuzz FUZZER=libfuzzer). It often
 * is not: it belongs to clang's run-time libraries, which many systems
 * package separately, and GCC has no counterpart. Fuzzing that needs a
 * tool nobody has installed does not happen, so this file is the part of
 * libFuzzer the targets need, for any GCC or clang:
 *
 *   - coverage: the compiler calls __sanitizer_cov_trace_pc() in every
 *     basic block (-fsanitize-coverage=trace-pc; this file is compiled
 *     without it). Blocks are counted per transition from the block
 *     before, as AFL does, with the counts in buckets - a loop that runs
 *     four times instead of three is new behaviour, which is what gets a
 *     byte-by-byte comparison matched one byte at a time.
 *   - comparisons (-fsanitize-coverage=trace-cmp): how many bits two
 *     compared values differ in is recorded per comparison, so that an
 *     input which comes closer to a constant counts as progress.
 *   - an input that reaches something new joins the corpus and is
 *     mutated in turn; with a directory given, it is also written there.
 *   - an input that ends the process - a sanitizer report, abort() from
 *     a statement of the target or from the runtime's heap check, a time
 *     limit - is written to a file first, and the command that runs it
 *     again is printed.
 *
 * It is no substitute for libFuzzer on a long campaign: no input
 * minimisation, no merging of corpora, no parallel jobs, simpler
 * scheduling. Its command line is a subset of libFuzzer's, so the
 * Makefile runs either the same way:
 *
 *   target [options] [corpus directory | file]...
 *     -runs=N             stop after N inputs
 *     -max_total_time=S   stop after S seconds
 *     -max_len=N          longest input in bytes (default 4096)
 *     -seed=N             seed of the random numbers (default: the clock)
 *     -dict=FILE          one token per line: "text", with \\ \" \xNN
 *     -timeout=S          an input running longer is a finding (default 10)
 *     -artifact_prefix=P  prefix of the files of findings (default "./")
 *   Every file of a directory is a seed; new inputs go to the first one.
 *   A file is run once and nothing else - the way to repeat a finding.
 *   Without -runs and -max_total_time it runs until it is interrupted.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* mem_fill - the tree fills memory with the product's routine, never with
 * memset (check_projects holds it). Its declaration is the product's own,
 * in dsc.h; the definition comes from product.a, which every target links. */
#include "dsc.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
/* optional in a target, as with libFuzzer */
int LLVMFuzzerInitialize(int *argc, char ***argv) __attribute__((weak));
/* present when the program is linked with a sanitizer */
void __sanitizer_set_death_callback(void (*cb)(void)) __attribute__((weak));

/* ---- coverage ----------------------------------------------------------- */
#define MAP_SIZE 65536u                  /* a power of two */
/* aligned: something_new() reads them a machine word at a time */
static unsigned char g_edge[MAP_SIZE] __attribute__((aligned(8)));   /* this input: transitions, counted  */
static unsigned char g_cmp[MAP_SIZE] __attribute__((aligned(8)));    /* this input: comparison distances  */
static unsigned char g_edge_seen[MAP_SIZE];   /* buckets seen for a transition */
static unsigned char g_cmp_seen[MAP_SIZE];
static uintptr_t     g_prev;

/* These run inside every basic block of the code under test: no checks of
 * their own, no coverage of their own. */
#define HOOK __attribute__((no_sanitize("address", "undefined"), noinline))

HOOK void __sanitizer_cov_trace_pc(void)
{
    uintptr_t pc = (uintptr_t) __builtin_return_address(0);
    uintptr_t cur = (pc >> 1) ^ (pc >> 9) ^ (pc >> 17);
    unsigned idx = (unsigned) ((cur ^ g_prev) & (MAP_SIZE - 1));
    if (g_edge[idx] != 255) g_edge[idx]++;
    /* shifted, so that A->B and B->A are two transitions and A->A is one */
    g_prev = (cur & (MAP_SIZE - 1)) >> 1;
}

HOOK static void cmp_seen(uintptr_t pc, uint64_t a, uint64_t b)
{
    unsigned bits = (unsigned) __builtin_popcountll(a ^ b);
    g_cmp[(unsigned) (((pc >> 1) * 67u + bits) & (MAP_SIZE - 1))] = 1;
}
HOOK void __sanitizer_cov_trace_cmp1(uint8_t a, uint8_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_cmp2(uint16_t a, uint16_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_cmp4(uint32_t a, uint32_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_cmp8(uint64_t a, uint64_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_const_cmp1(uint8_t a, uint8_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_const_cmp2(uint16_t a, uint16_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_const_cmp4(uint32_t a, uint32_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_const_cmp8(uint64_t a, uint64_t b) { cmp_seen((uintptr_t) __builtin_return_address(0), a, b); }
HOOK void __sanitizer_cov_trace_cmpf(float a, float b) { (void) a; (void) b; }
HOOK void __sanitizer_cov_trace_cmpd(double a, double b) { (void) a; (void) b; }
/* cases[0]: how many, cases[1]: bits of the value, then the case values */
HOOK void __sanitizer_cov_trace_switch(uint64_t val, void *table)
{
    const uint64_t *cases = (const uint64_t *) table;
    uintptr_t pc = (uintptr_t) __builtin_return_address(0);
    uint64_t i, n = cases[0] > 32 ? 32 : cases[0];
    for (i = 0; i < n; i++) cmp_seen(pc + i, val, cases[2 + i]);
}

/* how often a transition ran, as AFL groups it: 1, 2, 3, 4-7, 8-15, ... */
static unsigned char bucket(unsigned char n)
{
    if (n <= 2) return n;                  /* 0, 1, 2 */
    if (n == 3) return 4;
    if (n <= 7) return 8;
    if (n <= 15) return 16;
    if (n <= 31) return 32;
    if (n <= 127) return 64;
    return 128;
}

/* did the input just run do something no input before it did? Remembers
 * what it did either way. Runs after every input over maps that are
 * nearly all zero: eight bytes at a time, and - like the hooks - without
 * the sanitizers' checks, which cost more here than the input itself. */
__attribute__((no_sanitize("address", "undefined")))
static int something_new(void)
{
    unsigned w, i;
    int found = 0;
    for (w = 0; w < MAP_SIZE; w += 8) {
        uint64_t e, c;
        memcpy(&e, g_edge + w, 8);
        memcpy(&c, g_cmp + w, 8);
        if (e) {
            for (i = w; i < w + 8; i++) {
                unsigned char b;
                if (!g_edge[i]) continue;
                b = bucket(g_edge[i]);
                if (b & (unsigned char) ~g_edge_seen[i]) { g_edge_seen[i] |= b; found = 1; }
            }
        }
        if (c) {
            for (i = w; i < w + 8; i++)
                if (g_cmp[i] && !g_cmp_seen[i]) { g_cmp_seen[i] = 1; found = 1; }
        }
    }
    return found;
}

static unsigned transitions_seen(void)
{
    unsigned i, n = 0;
    for (i = 0; i < MAP_SIZE; i++) n += g_edge_seen[i] != 0;
    return n;
}

/* ---- options and state -------------------------------------------------- */
static uint64_t g_runs_max;
static unsigned g_time_max, g_timeout = 10;
static size_t   g_max_len = 4096;
/* How long an input may be at the moment. Short inputs run fast - the cost
 * of an input is mostly the coverage hook, called in every block of every
 * loop over its bytes - and reach most of a parser; so the search starts
 * with short ones and the limit doubles every LEN_STEP inputs up to
 * -max_len, where the checks that only long inputs reach get their turn. */
#define LEN_START 128u
#define LEN_STEP  20000u
static size_t   g_len_cap = LEN_START;
static uint64_t g_rng;
static const char *g_prefix = "./";
static const char *g_argv0 = "target";
static const char *g_out_dir;           /* new inputs are written here */

typedef struct unit { unsigned char *p; size_t n; } unit;
static unit  *g_corpus;
static size_t g_ncorpus, g_corpus_cap;
static unit  *g_dict;
static size_t g_ndict;

/* the input being run, for the file of a finding */
static const unsigned char *g_cur;
static size_t                g_cur_len;
static volatile sig_atomic_t g_running;
static struct timespec       g_started;
static uint64_t              g_execs;

static uint64_t rnd(void)                /* xorshift64*: fast, good enough */
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 0x2545F4914F6CDD1DULL;
}
static size_t below(size_t n) { return n ? (size_t) (rnd() % n) : 0; }

static double seconds_since(const struct timespec *t)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double) (now.tv_sec - t->tv_sec) + (double) (now.tv_nsec - t->tv_nsec) / 1e9;
}

/* ---- findings ----------------------------------------------------------- */
/* Called on the way down: by the sanitizer run-time before it ends the
 * process, and by the time limit - possibly inside a signal handler, so
 * nothing here allocates or takes a lock (snprintf into a local buffer
 * does neither). */
static void write_finding(const char *kind)
{
    static volatile sig_atomic_t written;
    char path[512], msg[900];
    uint64_t h = 1469598103934665603ULL;         /* FNV-1a of the input */
    size_t i;
    int fd, n;
    if (written || !g_running) return;
    written = 1;
    for (i = 0; i < g_cur_len; i++) h = (h ^ g_cur[i]) * 1099511628211ULL;
    n = snprintf(path, sizeof path, "%s%s-%016llx", g_prefix, kind, (unsigned long long) h);
    if (n <= 0 || (size_t) n >= sizeof path) return;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        size_t off = 0;
        while (off < g_cur_len) {
            ssize_t k = write(fd, g_cur + off, g_cur_len - off);
            if (k <= 0) break;
            off += (size_t) k;
        }
        close(fd);
    }
    n = snprintf(msg, sizeof msg, "\nFUZZ: %s after %llu inputs; the input (%zu bytes) is in %s\n"
                 "FUZZ: to run it again: %s %s\n", kind, (unsigned long long) g_execs, g_cur_len, path,
                 g_argv0, path);
    if (n > 0 && write(2, msg, (size_t) n) < 0) { /* nothing left to do */ }
}

static void on_death(void) { write_finding("crash"); }

static void on_alarm(int sig)
{
    struct timespec now;
    (void) sig;
    if (!g_running) return;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if ((unsigned) (now.tv_sec - g_started.tv_sec) <= g_timeout) return;
    write_finding("timeout");
    _exit(70);
}

/* a signal the sanitizer does not turn into a report of its own (it does
 * for abort() with handle_abort=1 below; this is for a build without one) */
static void on_fatal(int sig)
{
    write_finding("crash");
    signal(sig, SIG_DFL);
    raise(sig);
}

/* abort() is how a target's statement and the runtime's heap check end the
 * process: have the sanitizer report it with a stack trace, like its own
 * findings. Read by the AddressSanitizer run-time at start. */
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "handle_abort=1:abort_on_error=0"; }

/* ---- running one input -------------------------------------------------- */
/* The target gets a malloc block of exactly the input's size, so that
 * AddressSanitizer sees a read past the end of the input. 1 if the input
 * did something new. */
static int run_one(const unsigned char *p, size_t n)
{
    unsigned char *copy = (unsigned char *) malloc(n ? n : 1);
    if (!copy) { fprintf(stderr, "out of memory\n"); exit(2); }
    if (n) memcpy(copy, p, n);
    mem_fill(g_edge, 0, sizeof g_edge);
    mem_fill(g_cmp, 0, sizeof g_cmp);
    g_prev = 0;
    g_cur = copy;
    g_cur_len = n;
    clock_gettime(CLOCK_MONOTONIC, &g_started);
    g_running = 1;
    LLVMFuzzerTestOneInput(copy, n);
    g_running = 0;
    g_execs++;
    free(copy);
    return something_new();
}

/* ---- corpus and dictionary ---------------------------------------------- */
static void corpus_add(const unsigned char *p, size_t n, int save)
{
    if (g_ncorpus == g_corpus_cap) {
        g_corpus_cap = g_corpus_cap ? g_corpus_cap * 2 : 256;
        g_corpus = (unit *) realloc(g_corpus, g_corpus_cap * sizeof *g_corpus);
        if (!g_corpus) { fprintf(stderr, "out of memory\n"); exit(2); }
    }
    g_corpus[g_ncorpus].p = (unsigned char *) malloc(n ? n : 1);
    if (!g_corpus[g_ncorpus].p) { fprintf(stderr, "out of memory\n"); exit(2); }
    if (n) memcpy(g_corpus[g_ncorpus].p, p, n);
    g_corpus[g_ncorpus].n = n;
    g_ncorpus++;
    if (save && g_out_dir) {
        char path[512];
        uint64_t h = 1469598103934665603ULL;
        size_t i;
        FILE *f;
        for (i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
        snprintf(path, sizeof path, "%s/%016llx", g_out_dir, (unsigned long long) h);
        f = fopen(path, "wb");
        if (f) {
            if (n && fwrite(p, 1, n, f) != n) { /* a corpus file is a convenience */ }
            fclose(f);
        }
    }
}

static unsigned char *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    unsigned char *p;
    long len;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) || (len = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    p = (unsigned char *) malloc(len ? (size_t) len : 1);
    if (p && len && fread(p, 1, (size_t) len, f) != (size_t) len) { free(p); p = NULL; }
    fclose(f);
    *n = (size_t) len;
    return p;
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* the format AFL and libFuzzer share: name="token" or "token" per line,
 * '#' starts a comment */
static void read_dict(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[1024];
    if (!f) { fprintf(stderr, "cannot read the dictionary %s\n", path); exit(2); }
    while (fgets(line, sizeof line, f)) {
        char *a = strchr(line, '"'), *z = strrchr(line, '"');
        unsigned char tok[512];
        size_t n = 0;
        char *s;
        if (line[0] == '#' || !a || z == a) continue;
        for (s = a + 1; s < z && n < sizeof tok; s++) {
            if (*s == '\\' && s + 1 < z) {
                s++;
                if (*s == 'x' && s + 2 < z + 1 && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) {
                    tok[n++] = (unsigned char) (hexv(s[1]) * 16 + hexv(s[2]));
                    s += 2;
                } else {
                    tok[n++] = (unsigned char) *s;          /* \\ and \" */
                }
            } else {
                tok[n++] = (unsigned char) *s;
            }
        }
        if (!n) continue;
        g_dict = (unit *) realloc(g_dict, (g_ndict + 1) * sizeof *g_dict);
        if (!g_dict) { fprintf(stderr, "out of memory\n"); exit(2); }
        g_dict[g_ndict].p = (unsigned char *) malloc(n);
        if (!g_dict[g_ndict].p) { fprintf(stderr, "out of memory\n"); exit(2); }
        memcpy(g_dict[g_ndict].p, tok, n);
        g_dict[g_ndict].n = n;
        g_ndict++;
    }
    fclose(f);
}

/* ---- mutation ----------------------------------------------------------- */
/* one change to the n bytes in b (capacity -max_len); the new length, which
 * no insertion takes beyond g_len_cap */
static size_t mutate(unsigned char *b, size_t n)
{
    static const unsigned char special[] = { 0, 1, 0x7F, 0x80, 0xFF, ' ', '/', '\\', '.', '%', '&', '=', '?',
                                             ':', '"', '\n', '\r', '0', '9', 'A', 'z', '{', '[', ',', '+', '-' };
    size_t at, len;
    switch (below(15)) {
    case 0:                                  /* flip a bit */
        if (!n) break;
        b[below(n)] ^= (unsigned char) (1u << below(8));
        break;
    case 1:                                  /* a random byte */
        if (!n) break;
        b[below(n)] = (unsigned char) rnd();
        break;
    case 2:                                  /* a byte that parsers care about */
        if (!n) break;
        b[below(n)] = special[below(sizeof special)];
        break;
    case 3:                                  /* one up or down: digits, lengths */
        if (!n) break;
        b[below(n)] += (rnd() & 1) ? 1 : 255;
        break;
    case 4:                                  /* insert a byte */
        if (n >= g_len_cap) break;
        at = below(n + 1);
        memmove(b + at + 1, b + at, n - at);
        b[at] = (rnd() & 1) ? special[below(sizeof special)] : (unsigned char) rnd();
        n++;
        break;
    case 5:                                  /* insert the same byte many times */
        len = 1 + below(64);
        if (n + len > g_len_cap) break;
        at = below(n + 1);
        memmove(b + at + len, b + at, n - at);
        mem_fill(b + at, (rnd() & 1) ? special[below(sizeof special)] : (unsigned char) rnd(), len);
        n += len;
        break;
    case 6:                                  /* delete a range */
        if (!n) break;
        at = below(n);
        len = 1 + below(n - at);
        memmove(b + at, b + at + len, n - at - len);
        n -= len;
        break;
    case 7:                                  /* repeat a range of the input */
        if (!n) break;
        at = below(n);
        len = 1 + below(n - at);
        if (n + len > g_len_cap) break;
        {
            size_t to = below(n + 1);
            unsigned char tmp[4096];
            if (len > sizeof tmp) len = sizeof tmp;
            memcpy(tmp, b + at, len);
            memmove(b + to + len, b + to, n - to);
            memcpy(b + to, tmp, len);
            n += len;
        }
        break;
    case 8:                                  /* overwrite with another range */
        if (n < 2) break;
        at = below(n);
        len = 1 + below(n - at);
        memmove(b + below(n - len + 1), b + at, len);
        break;
    case 9:                                  /* insert a dictionary token */
    case 10:
        if (!g_ndict) break;
        {
            const unit *t = &g_dict[below(g_ndict)];
            if (n + t->n > g_len_cap) break;
            at = below(n + 1);
            memmove(b + at + t->n, b + at, n - at);
            memcpy(b + at, t->p, t->n);
            n += t->n;
        }
        break;
    case 11:                                 /* overwrite with a dictionary token */
        if (!g_ndict) break;
        {
            const unit *t = &g_dict[below(g_ndict)];
            if (t->n > n) break;
            memcpy(b + below(n - t->n + 1), t->p, t->n);
        }
        break;
    case 12:                                 /* continue with another input's tail */
        if (!g_ncorpus) break;
        {
            const unit *o = &g_corpus[below(g_ncorpus)];
            size_t from;
            if (!o->n) break;
            at = below(n + 1);
            from = below(o->n);
            len = o->n - from;
            if (at + len > g_len_cap) len = g_len_cap - at;
            memcpy(b + at, o->p + from, len);
            n = at + len;
        }
        break;
    case 13:                                 /* a 16- or 32-bit number, both byte orders */
        {
            static const uint32_t num[] = { 0, 1, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000,
                                            0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 4096, 65535, 65536 };
            uint32_t v = num[below(sizeof num / sizeof num[0])];
            size_t w = (rnd() & 1) ? 2 : 4, i;
            if (n < w) break;
            at = below(n - w + 1);
            for (i = 0; i < w; i++)
                b[at + i] = (unsigned char) ((rnd() & 1) ? v >> (8 * (w - 1 - i)) : v >> (8 * i));
        }
        break;
    default:                                 /* cut the input short */
        if (!n) break;
        n = below(n);
        break;
    }
    return n;
}

/* ---- main --------------------------------------------------------------- */
static int is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void status(const char *what, const struct timespec *t0)
{
    double s = seconds_since(t0);
    fprintf(stderr, "#%llu\t%s  transitions: %u  corpus: %zu  inputs/s: %.0f\n", (unsigned long long) g_execs, what,
            transitions_seen(), g_ncorpus, s > 0 ? (double) g_execs / s : 0.0);
}

int main(int argc, char **argv)
{
    struct timespec t0;
    struct itimerval tick;
    unsigned char *work;
    uint64_t seed = 0, next_report = 1024;
    int i, nfiles = 0, have_seed = 0;

    g_argv0 = argv[0];
    if (LLVMFuzzerInitialize) LLVMFuzzerInitialize(&argc, &argv);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "-runs=", 6)) g_runs_max = strtoull(a + 6, NULL, 10);
        else if (!strncmp(a, "-max_total_time=", 16)) g_time_max = (unsigned) strtoul(a + 16, NULL, 10);
        else if (!strncmp(a, "-max_len=", 9)) g_max_len = (size_t) strtoul(a + 9, NULL, 10);
        else if (!strncmp(a, "-seed=", 6)) { seed = strtoull(a + 6, NULL, 10); have_seed = 1; }
        else if (!strncmp(a, "-timeout=", 9)) g_timeout = (unsigned) strtoul(a + 9, NULL, 10);
        else if (!strncmp(a, "-artifact_prefix=", 17)) g_prefix = a + 17;
        else if (!strncmp(a, "-dict=", 6)) read_dict(a + 6);
        else if (a[0] == '-') { fprintf(stderr, "unknown option %s (see the head of test/fuzz/driver.c)\n", a); return 2; }
    }
    if (g_max_len == 0 || g_max_len > (1u << 20)) { fprintf(stderr, "-max_len must be 1..1048576\n"); return 2; }
    if (!have_seed) seed = (uint64_t) time(NULL) ^ ((uint64_t) getpid() << 32);
    g_rng = seed * 0x9E3779B97F4A7C15ULL + 1;
    if (!g_rng) g_rng = 1;

    if (__sanitizer_set_death_callback) __sanitizer_set_death_callback(on_death);
    else { signal(SIGABRT, on_fatal); signal(SIGSEGV, on_fatal); signal(SIGBUS, on_fatal); signal(SIGFPE, on_fatal); }
    signal(SIGALRM, on_alarm);
    mem_fill(&tick, 0, sizeof tick);
    tick.it_interval.tv_sec = tick.it_value.tv_sec = 1;
    setitimer(ITIMER_REAL, &tick, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t0);

    /* files: run each once, and that is all. A name that does not exist
     * yet is a corpus directory to be. */
    for (i = 1; i < argc; i++) {
        size_t n;
        unsigned char *p;
        if (argv[i][0] != '-' && access(argv[i], F_OK) != 0) mkdir(argv[i], 0755);
        if (argv[i][0] == '-' || is_dir(argv[i])) continue;
        p = read_file(argv[i], &n);
        if (!p) { fprintf(stderr, "cannot read %s\n", argv[i]); return 2; }
        fprintf(stderr, "running %s (%zu bytes)\n", argv[i], n);
        run_one(p, n);
        free(p);
        nfiles++;
    }
    if (nfiles) {
        fprintf(stderr, "%d file(s) run: nothing found\n", nfiles);
        return 0;
    }

    /* directories: every file is a seed */
    for (i = 1; i < argc; i++) {
        DIR *d;
        struct dirent *e;
        if (argv[i][0] == '-') continue;
        if (!g_out_dir) g_out_dir = argv[i];
        d = opendir(argv[i]);
        if (!d) { fprintf(stderr, "cannot read the directory %s\n", argv[i]); return 2; }
        while ((e = readdir(d)) != NULL) {
            char path[1024];
            size_t n;
            unsigned char *p;
            if (e->d_name[0] == '.') continue;
            snprintf(path, sizeof path, "%s/%s", argv[i], e->d_name);
            if (is_dir(path) || !(p = read_file(path, &n))) continue;
            if (n > g_max_len) n = g_max_len;
            /* every seed stays: it was put there on purpose */
            run_one(p, n);
            corpus_add(p, n, 0);
            free(p);
        }
        closedir(d);
    }
    if (!g_ncorpus) {                            /* something to start from */
        run_one((const unsigned char *) "", 0);
        corpus_add((const unsigned char *) "", 0, 0);
    }
    fprintf(stderr, "seed %llu, %zu seed inputs, %zu dictionary tokens, inputs up to %zu bytes\n",
            (unsigned long long) seed, g_ncorpus, g_ndict, g_max_len);
    status("seeds", &t0);

    work = (unsigned char *) malloc(g_max_len);
    if (!work) return 2;
    for (;;) {
        const unit *parent;
        size_t n;
        unsigned k, changes;
        if (g_runs_max && g_execs >= g_runs_max) break;
        if (g_time_max && (g_execs & 255) == 0 && seconds_since(&t0) >= g_time_max) break;
        /* half of the time one of the newest inputs: they are where the
         * search has just arrived */
        if (g_ncorpus > 8 && (rnd() & 1)) parent = &g_corpus[g_ncorpus - 1 - below(g_ncorpus / 8 + 1)];
        else parent = &g_corpus[below(g_ncorpus)];
        g_len_cap = (size_t) LEN_START << (g_execs / LEN_STEP > 20 ? 20 : g_execs / LEN_STEP);
        if (g_len_cap > g_max_len) g_len_cap = g_max_len;
        n = parent->n > g_len_cap ? g_len_cap : parent->n;
        if (n) memcpy(work, parent->p, n);
        changes = 1u << below(4);                /* 1, 2, 4 or 8 changes */
        for (k = 0; k < changes; k++) n = mutate(work, n);
        if (run_one(work, n)) corpus_add(work, n, 1);
        if (g_execs >= next_report) {
            status("", &t0);
            next_report *= 2;
        }
    }
    free(work);
    status("done", &t0);
    fprintf(stderr, "nothing found in %llu inputs (%.0f s)\n", (unsigned long long) g_execs, seconds_since(&t0));
    return 0;
}
