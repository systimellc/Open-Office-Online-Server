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
 * vrt_core_test.c - portable tests for the VMSRT core: LIB$MOVC3/MOVC5,
 * zones, descriptors and STR$.
 *
 * The same file runs
 *   - on Linux                       (make test, test/vrt_core_test)
 *   - on Linux against the Win32
 *     emulation in test/winsim/      (make test, test/vrt_core_test_winsim)
 *   - on Windows                     (CMakeLists.txt, ctest)
 * so it uses nothing but standard C, plus CreateThread or pthread_create
 * for the one concurrency test, and a child process (fork, or the test
 * started again by itself with CreateProcess) for the guard pages, whose
 * test ends a process. Linux-only behaviour (fault handling,
 * /proc/self/maps, ASTs, $ENQ, $CMKRNL) is covered by test/vrt_test.c.
 *
 * The expected results are computed by obviously correct reference code
 * in this file (a copy through a separate buffer, byte loops), never by
 * the routines under test.
 */
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
/* the guard pages' test: a child process that faults. The emulated
 * Windows build runs on Linux, and makes its children as Linux does. */
#if !defined(_WIN32) || defined(VRT_WINSIM)
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#define PROBE_FORK 1
#endif

#include "descrip.h"
#include "ssdef.h"
#include "libdef.h"
#include "libvmdef.h"
#include "strdef.h"
#include "lib$routines.h"
#include "str$routines.h"
#include "vrt$routines.h"

/* internal helpers under test: the byte moves, and the lines VMSRT says
 * itself (test_lines) */
#include "vrt_int.h"

#ifdef VRT_WINSIM
int winsim_errors(void);
int winsim_reservations(void);
void winsim_std_keep(char *buf, size_t cap);
size_t winsim_std_taken(int *stream);
void winsim_std_none(int none);
void winsim_std_chunk(DWORD most);
#endif

/* live Win32 reservations: lets the emulated run check that deleting a
 * zone or freeing pages gives every reservation back (0 elsewhere) */
#ifdef VRT_WINSIM
#define RES() winsim_reservations()
#else
#define RES() 0
#endif

static int g_checks, g_fails;
#define CHECK(c, msg) do { g_checks++; if (c) printf("  ok   %s\n", msg); \
    else { g_fails++; printf("  FAIL %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

/* reference helpers: deliberately the simplest possible loops */
static int same(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *) a, *q = (const unsigned char *) b;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != q[i]) return 0;
    return 1;
}

static int all_bytes(const void *a, unsigned char c, size_t n)
{
    const unsigned char *p = (const unsigned char *) a;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != c) return 0;
    return 1;
}

static void ref_copy(unsigned char *d, const unsigned char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) d[i] = s[i];
}

static void pattern(unsigned char *b, size_t n, unsigned seed)
{
    size_t i;
    for (i = 0; i < n; i++) b[i] = (unsigned char) (i * 131u + seed * 7u + (i >> 8));
}

static size_t clen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/* ================================================================== */
static void test_movc(void)
{
    unsigned char a[64], b[64];
    unsigned short len, dl;
    char fill = '*';
    unsigned int st;

    printf("== LIB$MOVC3 / LIB$MOVC5\n");
    pattern(a, sizeof a, 1);
    pattern(b, sizeof b, 2);
    len = 20;
    CHECK(lib$movc3(&len, a, b) == SS$_NORMAL && same(a, b, 20), "MOVC3 copies length bytes");
    {
        unsigned char c[64];
        pattern(c, sizeof c, 2);
        CHECK(same(b + 20, c + 20, 44), "MOVC3 leaves the bytes behind the copy alone");
    }
    len = 0;
    CHECK(lib$movc3(&len, NULL, NULL) == SS$_NORMAL, "MOVC3 length 0: nothing to touch");
    CHECK(lib$movc3(NULL, a, b) == LIB$_WRONUMARG, "MOVC3 missing length -> LIB$_WRONUMARG");
    len = 1;
    CHECK(lib$movc3(&len, NULL, b) == SS$_ACCVIO, "MOVC3 NULL source -> SS$_ACCVIO");

    /* MOVC5: shorter source is filled up, longer source is cut */
    pattern(a, sizeof a, 3);
    len = 5;
    dl = 12;
    st = lib$movc5(&len, "ABCDE", &fill, &dl, a);
    CHECK(st == SS$_NORMAL && same(a, "ABCDE*******", 12), "MOVC5 copies, then fills the rest");
    {
        unsigned char c[64];
        pattern(c, sizeof c, 3);
        CHECK(same(a + 12, c + 12, 52), "MOVC5 writes exactly destination-length bytes");
    }
    len = 10;
    dl = 4;
    lib$movc5(&len, "0123456789", &fill, &dl, a);
    CHECK(same(a, "0123E*******", 12), "MOVC5 longer source is truncated, nothing filled");
    len = 0;
    dl = 8;
    lib$movc5(&len, NULL, &fill, &dl, a);
    CHECK(all_bytes(a, '*', 8), "MOVC5 source length 0 = pure fill (source may be NULL)");
    len = 3;
    dl = 0;
    CHECK(lib$movc5(&len, "xyz", &fill, &dl, NULL) == SS$_NORMAL, "MOVC5 destination length 0");
    CHECK(lib$movc5(&len, "xyz", NULL, &dl, a) == LIB$_WRONUMARG, "MOVC5 missing fill argument");
    dl = 3;
    CHECK(lib$movc5(&len, NULL, &fill, &dl, a) == SS$_ACCVIO, "MOVC5 NULL source with length");

    /* Overlap, exhaustively for small cases: every source offset, every
     * destination offset, a set of source and destination lengths. The
     * expected result is computed as the VAX defines it: the whole source
     * is read first (into tmp), then the destination is written. */
    {
        static const unsigned short lens[] = { 0, 1, 2, 3, 7, 15, 16, 17, 31 };
        unsigned char buf[96], ref[96], tmp[96];
        int so, d_o, i, j, bad = 0, cases = 0;
        for (so = 0; so <= 32; so++)
            for (d_o = 0; d_o <= 32; d_o++)
                for (i = 0; i < (int) (sizeof lens / sizeof lens[0]); i++)
                    for (j = 0; j < (int) (sizeof lens / sizeof lens[0]); j++) {
                        unsigned short sl = lens[i], dlen = lens[j];
                        size_t n = sl < dlen ? sl : dlen, k;
                        pattern(buf, sizeof buf, (unsigned) (so + d_o + i + j));
                        ref_copy(ref, buf, sizeof buf);
                        ref_copy(tmp, buf + so, sl);
                        for (k = 0; k < n; k++) ref[d_o + k] = tmp[k];
                        for (; k < dlen; k++) ref[d_o + k] = (unsigned char) '#';
                        lib$movc5(&sl, buf + so, "#", &dlen, buf + d_o);
                        if (!same(buf, ref, sizeof buf)) bad++;
                        cases++;
                    }
        printf("       %d overlap cases\n", cases);
        CHECK(bad == 0, "MOVC5 overlapping source and destination, both directions");
        bad = 0;
        for (so = 0; so <= 32; so++)
            for (d_o = 0; d_o <= 32; d_o++) {
                unsigned short l3 = 31;
                pattern(buf, sizeof buf, (unsigned) (so * 33 + d_o));
                ref_copy(ref, buf, sizeof buf);
                ref_copy(tmp, buf + so, l3);
                ref_copy(ref + d_o, tmp, l3);
                lib$movc3(&l3, buf + so, buf + d_o);
                if (!same(buf, ref, sizeof buf)) bad++;
            }
        CHECK(bad == 0, "MOVC3 overlapping source and destination, both directions");
    }
    {
        /* the largest length a word can hold */
        unsigned char *x = (unsigned char *) malloc(70000), *y = (unsigned char *) malloc(70000);
        unsigned short big = 65535;
        if (x && y) {
            unsigned char after;
            pattern(x, 70000, 9);
            pattern(y, 70000, 4);
            after = y[65535];
            lib$movc3(&big, x, y);
            CHECK(same(x, y, 65535) && y[65535] == after, "MOVC3 with length 65535, exact end");
        }
        free(x);
        free(y);
    }
}

/* a class S 64-bit descriptor of n bytes at p */
static struct dsc64$descriptor *d64(struct dsc64$descriptor *d, const void *p, uint64_t n)
{
    d->dsc64$w_mbo = 1;
    d->dsc64$b_dtype = DSC$K_DTYPE_T;
    d->dsc64$b_class = DSC$K_CLASS_S;
    d->dsc64$l_mbmo = -1;
    d->dsc64$q_length = n;
    d->dsc64$pq_pointer = (char *) p;
    return d;
}

/* LIB$MOVC5_64: MOVC5 for data of any length, source and destination as
 * 64-bit descriptors. The expected result is computed with the test's own
 * byte loops as the VAX defines MOVC5: the whole source is read first
 * (into tmp), then the destination is written, the copied part first and
 * the fill behind it. */
static void test_movc5_64(void)
{
    unsigned char a[64], c[64];
    struct dsc64$descriptor s, d;
    char fill = '*';

    printf("== LIB$MOVC5_64\n");
    pattern(a, sizeof a, 3);
    CHECK(lib$movc5_64(d64(&s, "ABCDE", 5), &fill, d64(&d, a, 12)) == SS$_NORMAL && same(a, "ABCDE*******", 12),
          "MOVC5_64 copies, then fills the rest");
    pattern(c, sizeof c, 3);
    CHECK(same(a + 12, c + 12, 52), "MOVC5_64 writes exactly the destination descriptor's length");
    lib$movc5_64(d64(&s, "0123456789", 10), &fill, d64(&d, a, 4));
    CHECK(same(a, "0123E*******", 12), "MOVC5_64 longer source is cut, nothing filled");
    fill = 0;
    CHECK(lib$movc5_64(d64(&s, NULL, 0), &fill, d64(&d, a, 8)) == SS$_NORMAL && all_bytes(a, 0, 8) && a[8] == '*',
          "MOVC5_64 source of length 0, fill 0: zeroes exactly the destination (its address may be NULL)");

    /* arguments and descriptors */
    fill = '*';
    CHECK(lib$movc5_64(d64(&s, "xyz", 3), &fill, d64(&d, NULL, 0)) == SS$_NORMAL, "MOVC5_64 destination length 0");
    d64(&s, "xyz", 3);
    d64(&d, a, 3);
    CHECK(lib$movc5_64(&s, NULL, &d) == LIB$_WRONUMARG && lib$movc5_64(NULL, &fill, &d) == LIB$_WRONUMARG &&
          lib$movc5_64(&s, &fill, NULL) == LIB$_WRONUMARG, "MOVC5_64 missing argument -> LIB$_WRONUMARG");
    d64(&s, "xyz", 3);
    d64(&d, a, 3);
    d.dsc64$b_class = DSC$K_CLASS_Z;
    CHECK(lib$movc5_64(&s, &fill, &d) == SS$_NORMAL && same(a, "xyz", 3), "MOVC5_64 class Z is read");
    /* A descriptor that is there but is no 64-bit string descriptor - no
     * marks, another class, a length without a pointer, a range past the
     * end of the address space - is a program error: it ends the process
     * (test_program_errors). An address LIB$MOVC3 or LIB$MOVC5 is given is
     * an argument, and still answered with a status (test_movc). */

    /* overlap beyond a word, both directions, around the old piece size of
     * 65535: equal lengths (a move), a longer destination (move + fill), a
     * longer source (cut) */
    {
        static const long shifts[] = { 1, -1, 7, -7, 65535, -65535, 65536, -65536, 70001, -70001 };
        static const long extra[][2] = { { 0, 0 }, { 0, 5003 }, { 5003, 0 } };
        const size_t n = 300000, span = n + 5003 + 2 * 70001 + 16;
        unsigned char *buf = (unsigned char *) malloc(span), *ref = (unsigned char *) malloc(span);
        unsigned char *tmp = (unsigned char *) malloc(n + 5003);
        int i, j, bad = 0;
        if (!buf || !ref || !tmp) {
            CHECK(0, "test buffers");
        } else {
            for (i = 0; i < (int) (sizeof shifts / sizeof shifts[0]); i++)
                for (j = 0; j < 3; j++) {
                    size_t so = 70001 + 8, d_o = (size_t) ((long) so + shifts[i]), k;
                    size_t sln = n + (size_t) extra[j][0], dln = n + (size_t) extra[j][1];
                    size_t m = sln < dln ? sln : dln;
                    pattern(buf, span, (unsigned) (i * 3 + j));
                    ref_copy(ref, buf, span);
                    ref_copy(tmp, buf + so, m);
                    for (k = 0; k < m; k++) ref[d_o + k] = tmp[k];
                    for (; k < dln; k++) ref[d_o + k] = (unsigned char) '#';
                    lib$movc5_64(d64(&s, buf + so, sln), "#", d64(&d, buf + d_o, dln));
                    if (!same(buf, ref, span)) {
                        printf("       shift %ld, lengths %zu/%zu differ\n", shifts[i], sln, dln);
                        bad++;
                    }
                }
            CHECK(bad == 0, "MOVC5_64 300000-byte overlapping moves with fill and cut, both directions");
        }
        free(buf);
        free(ref);
        free(tmp);
    }
}

/* What vrt$$movc_asm must answer in this build, worked out here a second
 * time (movc.c: MOVC_X64) from how this file is compiled - the library and
 * its test are built with the same compiler and the same options. Both
 * ways of moving leave the same bytes, so a build that had lost the block
 * instructions without anyone noticing would pass every other check. */
#if defined(VRT_MOVC_PORTABLE) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define EXPECT_BLOCKS 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define EXPECT_BLOCKS 0
#endif
#endif
#ifndef EXPECT_BLOCKS
#if defined(__x86_64__) && !defined(__ILP32__) && (defined(__GNUC__) || defined(__clang__))
#define EXPECT_BLOCKS 1
#else
#define EXPECT_BLOCKS 0
#endif
#endif

/* the processor's direction flag (bit 10 of its flags register) where the
 * compiler has a way to read it, 0 elsewhere */
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define DIRECTION_FLAG() ((int) ((__builtin_ia32_readeflags_u64() >> 10) & 1))
#else
#define DIRECTION_FLAG() 0
#endif

/* LIB$MOVC5_64 moves and fills in one of several ways (movc.c, move_fill):
 * the highest byte first when the destination begins inside the source;
 * otherwise the lowest byte first - by the processor's block instruction
 * when the block has 32 bytes or more and lies 64 bytes or more from its
 * source, by a loop when not; and the same choice of instruction or loop
 * for the fill. The checks below go through every one of these ways and
 * across both limits. The expected bytes are worked out as the VAX defines
 * MOVC5: the whole source is read first (into tmp), then the destination
 * is written, the copied part first and the fill behind it. */
static void test_movc_ways(void)
{
    printf("== the ways LIB$MOVC5_64 moves and fills\n");
    printf("       long blocks in this build: %s\n", vrt$$movc_asm() ? "REP MOVSB / REP STOSB" : "C loops");
    CHECK(vrt$$movc_asm() == EXPECT_BLOCKS,
          EXPECT_BLOCKS ? "this build has the processor's block instructions"
                        : "this build has the C loops alone (no x86-64 inline assembler, or a sanitizer)");
    {
        /* every distance from 72 bytes below the source to 72 above it,
         * every length from 0 to 80, no fill, a short one and a long one;
         * and the same moves through LIB$MOVC3 */
        enum { REACH = 72, MAXN = 80, MAXPAD = 40, SPAN = 2 * REACH + MAXN + MAXPAD + 16 };
        static const unsigned short pads[] = { 0, 5, MAXPAD };
        unsigned char buf[SPAN], ref[SPAN], tmp[MAXN];
        int dist, n, p, bad5 = 0, bad3 = 0, cases = 0;
        for (dist = -REACH; dist <= REACH; dist++)
            for (n = 0; n <= MAXN; n++) {
                const size_t so = REACH + 8, d_o = (size_t) ((int) so + dist);
                unsigned short sl = (unsigned short) n;
                size_t k;
                for (p = 0; p < 3; p++) {
                    unsigned short dl = (unsigned short) (n + pads[p]);
                    char fill = (char) (0xA0 + p);
                    pattern(buf, sizeof buf, (unsigned) (dist * 7 + n * 3 + p));
                    ref_copy(ref, buf, sizeof buf);
                    ref_copy(tmp, buf + so, sl);
                    for (k = 0; k < sl; k++) ref[d_o + k] = tmp[k];
                    for (; k < dl; k++) ref[d_o + k] = (unsigned char) fill;
                    if (lib$movc5(&sl, buf + so, &fill, &dl, buf + d_o) != SS$_NORMAL || !same(buf, ref, sizeof buf))
                        bad5++;
                    cases++;
                }
                pattern(buf, sizeof buf, (unsigned) (dist * 5 + n));
                ref_copy(ref, buf, sizeof buf);
                ref_copy(tmp, buf + so, sl);
                ref_copy(ref + d_o, tmp, sl);
                if (lib$movc3(&sl, buf + so, buf + d_o) != SS$_NORMAL || !same(buf, ref, sizeof buf)) bad3++;
                cases++;
            }
        printf("       %d cases\n", cases);
        CHECK(bad5 == 0, "MOVC5 at every distance from -72 to +72 bytes, lengths 0 to 80, with and without fill");
        CHECK(bad3 == 0, "MOVC3 at every distance from -72 to +72 bytes, lengths 0 to 80");
    }
    {
        /* the fill byte is the caller's: every value a byte can hold, in
         * fills on both sides of the limit and in a long one */
        static const unsigned short dls[] = { 3 + 31, 3 + 32, 3 + 33, 3 + 300 };
        unsigned char buf[400], ref[400];
        int c, j, bad = 0;
        for (c = 0; c < 256; c++)
            for (j = 0; j < 4; j++) {
                unsigned short sl = 3, dl = dls[j];
                char fill = (char) c;
                size_t k;
                pattern(buf, sizeof buf, (unsigned) c);
                ref_copy(ref, buf, sizeof buf);
                ref_copy(ref + 40, (const unsigned char *) "abc", 3);
                for (k = 3; k < dl; k++) ref[40 + k] = (unsigned char) c;
                if (lib$movc5(&sl, "abc", &fill, &dl, buf + 40) != SS$_NORMAL || !same(buf, ref, sizeof buf)) bad++;
            }
        CHECK(bad == 0, "MOVC5 fills with the byte it is given: all 256 values, fills of 31, 32, 33 and 300 bytes");
    }
    {
        /* longer blocks, where the processor changes its own way of moving
         * (above 128 bytes, at 512), at the distances that decide: next to
         * each other, 63, 64 and 65 bytes apart, touching, and far apart;
         * without a fill and with one */
        static const size_t lens[] = { 127, 128, 129, 511, 512, 513, 4095, 4096, 4097, 65535, 65536, 70000 };
        enum { MAXL = 70000, APART = 5000, PAD = 33 };
        const size_t span = (size_t) MAXL * 3 + PAD + 64, so = MAXL + 16;
        unsigned char *buf = (unsigned char *) malloc(span), *ref = (unsigned char *) malloc(span);
        unsigned char *tmp = (unsigned char *) malloc(MAXL);
        struct dsc64$descriptor s, d;
        int i, j, p, bad = 0;
        if (!buf || !ref || !tmp) {
            CHECK(0, "test buffers");
        } else {
            for (i = 0; i < (int) (sizeof lens / sizeof lens[0]); i++) {
                const long len = (long) lens[i];
                const long dists[] = { 1, -1, 63, -63, 64, -64, 65, -65, len, -len, APART, -APART };
                for (j = 0; j < (int) (sizeof dists / sizeof dists[0]); j++)
                    for (p = 0; p < 2; p++) {
                        const size_t d_o = (size_t) ((long) so + dists[j]), dln = lens[i] + (p ? PAD : 0);
                        size_t k;
                        pattern(buf, span, (unsigned) (i * 31 + j * 2 + p));
                        ref_copy(ref, buf, span);
                        ref_copy(tmp, buf + so, lens[i]);
                        for (k = 0; k < lens[i]; k++) ref[d_o + k] = tmp[k];
                        for (; k < dln; k++) ref[d_o + k] = (unsigned char) '#';
                        if (lib$movc5_64(d64(&s, buf + so, lens[i]), "#", d64(&d, buf + d_o, dln)) != SS$_NORMAL ||
                            !same(buf, ref, span)) {
                            printf("       length %zu, distance %ld, fill %d differ\n", lens[i], dists[j], p ? PAD : 0);
                            bad++;
                        }
                    }
            }
            CHECK(bad == 0,
                  "MOVC5_64 blocks of 127 to 70000 bytes at distances 1, 63, 64, 65, touching and far, both ways");
        }
        free(buf);
        free(ref);
        free(tmp);
    }
    {
        /* every alignment of source and of destination within 16 bytes:
         * blocks moved and filled by the block instructions, which see to
         * alignment themselves */
        static const unsigned short lens[] = { 32, 33, 63, 64, 65, 100, 129, 257 };
        unsigned char buf[2048], ref[2048];
        int sa, da, j, bad = 0;
        for (sa = 0; sa < 16; sa++)
            for (da = 0; da < 16; da++)
                for (j = 0; j < (int) (sizeof lens / sizeof lens[0]); j++) {
                    const size_t so = 64 + (size_t) sa, d_o = 1024 + (size_t) da;
                    unsigned short sl = lens[j], dl = (unsigned short) (lens[j] + 37);
                    char fill = '.';
                    size_t k;
                    pattern(buf, sizeof buf, (unsigned) (sa * 16 + da + j));
                    ref_copy(ref, buf, sizeof buf);
                    for (k = 0; k < sl; k++) ref[d_o + k] = buf[so + k];
                    for (; k < dl; k++) ref[d_o + k] = (unsigned char) '.';
                    if (lib$movc5(&sl, buf + so, &fill, &dl, buf + d_o) != SS$_NORMAL || !same(buf, ref, sizeof buf))
                        bad++;
                }
        CHECK(bad == 0, "MOVC5 at all 256 alignments of source and destination, 32 to 257 bytes and a fill of 37");
    }
    {
        /* both calling conventions want the direction flag clear on return;
         * VMSRT never sets it (movc.c says why the downward move is a loop) */
        unsigned char buf[600];
        unsigned short sl = 200, dl = 300;
        char fill = ' ';
        int df;
        pattern(buf, sizeof buf, 5);
        lib$movc5(&sl, buf + 300, &fill, &dl, buf);        /* a block moved upward in addresses, a fill */
        df = DIRECTION_FLAG();
        sl = dl = 200;
        lib$movc5(&sl, buf, &fill, &dl, buf + 7);          /* the highest byte first */
        df |= DIRECTION_FLAG();
        CHECK(df == 0, "the processor's direction flag is clear after moves in both orders and a fill");
    }
}

/* the internal helpers are one LIB$MOVC5_64 call each; the shifts around
 * 65535 stay, where pieces in the wrong order showed when the helpers still
 * cut the work into LIB$MOVC5 calls */
static void test_move_big(void)
{
    static const long shifts[] = { 1, -1, 7, -7, 65535, -65535, 65536, -65536, 70001, -70001 };
    const size_t n = 300000, span = n + 2 * 70001 + 16;
    unsigned char *buf = (unsigned char *) malloc(span), *ref = (unsigned char *) malloc(span);
    unsigned char *tmp = (unsigned char *) malloc(n);
    int i, bad = 0;

    printf("== vrt$$move / vrt$$fill beyond 65535 bytes\n");
    if (!buf || !ref || !tmp) {
        CHECK(0, "test buffers");
        free(buf);
        free(ref);
        free(tmp);
        return;
    }
    for (i = 0; i < (int) (sizeof shifts / sizeof shifts[0]); i++) {
        size_t so = 70001 + 8, d_o = (size_t) ((long) so + shifts[i]);
        pattern(buf, span, (unsigned) i);
        ref_copy(ref, buf, span);
        ref_copy(tmp, buf + so, n);
        ref_copy(ref + d_o, tmp, n);
        vrt$$move(buf + d_o, buf + so, n);
        if (!same(buf, ref, span)) {
            printf("       shift %ld differs\n", shifts[i]);
            bad++;
        }
    }
    CHECK(bad == 0, "300000-byte overlapping moves, shifts around the 65535 piece size");
    pattern(buf, span, 77);
    ref_copy(ref, buf, span);
    vrt$$fill(buf + 3, 0xA5, 200000);
    CHECK(all_bytes(buf + 3, 0xA5, 200000) && same(buf, ref, 3) &&
          same(buf + 200003, ref + 200003, span - 200003), "200000-byte fill, exact bounds");
    free(buf);
    free(ref);
    free(tmp);
}

/* ================================================================== */
#define SHOWBUF 4096
static unsigned int collect_line(struct dsc$descriptor *d, void *arg)
{
    char *buf = (char *) arg;
    size_t have = clen(buf), i;
    if (have + d->dsc$w_length + 2 < SHOWBUF) {
        for (i = 0; i < d->dsc$w_length; i++) buf[have + i] = d->dsc$a_pointer[i];
        buf[have + d->dsc$w_length] = '\n';
        buf[have + d->dsc$w_length + 1] = '\0';
    }
    return SS$_NORMAL;
}

static int contains(const char *s, const char *w)
{
    size_t n = clen(w), m = clen(s), i;
    for (i = 0; i + n <= m; i++)
        if (same(s + i, w, n)) return 1;
    return 0;
}

static void test_zones(void)
{
    unsigned int zid = 0, st, z2;
    int alg = LIB$K_VM_FIRST_FIT, n, i, r0;
    unsigned int ext = 8, flags = LIB$M_VM_GET_FILL0;
    void *p[400];
    int sz[400];
    uint64_t mapped, inuse, blocks;
    static char show[SHOWBUF];
    $DESCRIPTOR(name, "CORE$TEST");

    printf("== LIB$ zones\n");
    st = lib$create_vm_zone(&zid, &alg, NULL, &flags, &ext, NULL, NULL, NULL,
                            NULL, NULL, &name, NULL, NULL);
    CHECK(st == SS$_NORMAL && zid > 0, "LIB$CREATE_VM_ZONE first fit, named");
    srand(7);
    for (i = 0; i < 400; i++) {
        sz[i] = 1 + rand() % 5000;
        if (lib$get_vm(&sz[i], &p[i], &zid) != SS$_NORMAL) break;
        vrt$$fill(p[i], (unsigned char) i, (size_t) sz[i]);
    }
    CHECK(i == 400, "400 LIB$GET_VM of random size");
    for (i = 0; i < 400; i += 2) lib$free_vm(&sz[i], &p[i], &zid);
    CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "LIB$VERIFY_VM_ZONE after freeing half");
    for (i = 1; i < 400; i += 2)
        if (!all_bytes(p[i], (unsigned char) i, (size_t) sz[i])) break;
    CHECK(i >= 400, "remaining blocks keep their contents");
    for (i = 1; i < 400; i += 2) lib$free_vm(&sz[i], &p[i], &zid);
    vrt$zone_stats(&zid, &mapped, &inuse, &blocks);
    CHECK(inuse == 0 && blocks == 0 && mapped > 0, "all freed, areas remain mapped");

    n = 100;
    lib$get_vm(&n, &p[0], &zid);
    CHECK(all_bytes(p[0], 0, 100), "LIB$M_VM_GET_FILL0 clears memory");
    CHECK(lib$free_vm(&n, &p[0], &zid) == SS$_NORMAL, "free");
    CHECK(lib$free_vm(&n, &p[0], &zid) == LIB$_MEMALRFRE, "double free detected");
    {
        static char local[64];
        void *lp = local + 16;
        CHECK(lib$free_vm(&n, &lp, &zid) == LIB$_BADBLOADR, "foreign address rejected");
    }
    CHECK(vrt$zone_check_nx(&zid) == SS$_NORMAL,
          "VRT$ZONE_CHECK_NX: areas read/write, no execute, guard behind each");

    {
        int k = 40;
        char *x;
        lib$get_vm(&k, &x, &zid);
        CHECK(vrt$vm_check(&x, &zid) == SS$_NORMAL, "VRT$VM_CHECK: fresh block intact");
        /* XOR, not a constant: the trailer is keyed with a random secret,
         * so a fixed byte value would already be there in 1 run out of 256 */
        x[40] = (char) (x[40] ^ 0x5A);
        CHECK(vrt$vm_check(&x, &zid) == LIB$_BADTAGVAL, "1-byte overrun detected (trailer)");
        CHECK(lib$free_vm(&k, &x, &zid) == LIB$_BADTAGVAL, "LIB$FREE_VM refuses damaged block");
        show[0] = 0;
        lib$show_vm_zone(&zid, (int[]) { 3 }, collect_line, show);
        CHECK(contains(show, "DAMAGED block"), "LIB$SHOW_VM_ZONE lists the damaged block");
        lib$reset_vm_zone(&zid);
        CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "zone clean after LIB$RESET_VM_ZONE");
    }
    {
        /* larger than a 16-bit length counts (65535 bytes): the fill is one
         * call all the same, with a 64-bit descriptor (movc.c, vrt$$fill) */
        unsigned int fz;
        unsigned int f1 = LIB$M_VM_GET_FILL1;
        int big = 300000, r0 = RES();
        char *q;
        lib$create_vm_zone(&fz, &alg, NULL, &f1, NULL, NULL, NULL, NULL, NULL, NULL,
                           NULL, NULL, NULL);
        CHECK(lib$get_vm(&big, &q, &fz) == SS$_NORMAL && all_bytes(q, 0xFF, 300000),
              "300000-byte block with LIB$M_VM_GET_FILL1");
        CHECK(vrt$zone_check_nx(&fz) == SS$_NORMAL, "large area also no execute, guarded");
        CHECK(lib$free_vm(&big, &q, &fz) == SS$_NORMAL && lib$delete_vm_zone(&fz) == SS$_NORMAL,
              "free and delete");
        CHECK(RES() == r0, "deleting the zone released all its memory (control and areas)");
    }
    show[0] = 0;
    lib$show_vm_zone(&zid, (int[]) { 2 }, collect_line, show);
    CHECK(contains(show, "CORE$TEST") && contains(show, "no execute"),
          "LIB$SHOW_VM_ZONE via action routine");

    alg = LIB$K_VM_QUICK_FIT;
    n = 16;
    r0 = RES();
    st = lib$create_vm_zone(&z2, &alg, &n, NULL, NULL, NULL, NULL, NULL, NULL,
                            NULL, NULL, NULL, NULL);
    for (i = 0; i < 200; i++) { sz[i] = 1 + i % 200; lib$get_vm(&sz[i], &p[i], &z2); }
    for (i = 0; i < 200; i++) lib$free_vm(&sz[i], &p[i], &z2);
    for (i = 0; i < 200; i++) lib$get_vm(&sz[i], &p[i], &z2);
    CHECK(st == SS$_NORMAL && lib$verify_vm_zone(&z2) == SS$_NORMAL,
          "QUICK_FIT with lookaside lists consistent");
    lib$delete_vm_zone(&z2);
    CHECK(RES() == r0, "QUICK_FIT zone deleted with its blocks still allocated: all released");

    CHECK(lib$delete_vm_zone(&zid) == SS$_NORMAL &&
          lib$verify_vm_zone(&zid) == LIB$_BADZONE, "LIB$DELETE_VM_ZONE");
    {
        unsigned int np = 3;
        void *pg = NULL;
        int r0 = RES();
        CHECK(lib$get_vm_page(&np, &pg) == SS$_NORMAL && pg &&
              all_bytes(pg, 0, 3 * 512) &&
              lib$free_vm_page(&np, &pg) == SS$_NORMAL, "LIB$GET_VM_PAGE / FREE_VM_PAGE");
        /* 3 pagelets = 1536 bytes, one page; 20 pagelets need more pages.
         * (2 pagelets would also round to one page and be accepted.) */
        CHECK(lib$get_vm_page(&np, &pg) == SS$_NORMAL &&
              (np = 20, lib$free_vm_page(&np, &pg) == LIB$_BADBLOADR) &&
              (np = 3, lib$free_vm_page(&np, &pg) == SS$_NORMAL),
              "LIB$FREE_VM_PAGE with a different number of pages refused");
        CHECK(RES() == r0, "LIB$FREE_VM_PAGE released the pages");
    }
}

/* ================================================================== */
/* The lists of a zone, damaged: every entry is examined before it is used
 * (vm_zone.c, fnode_ok, la_ok, neighbours_ok). The tests write into the
 * headers of blocks the way an overflow of the block in front would, so
 * they know the layout of a block in a zone of the default alignment: the
 * header is 32 bytes in front of the address a caller holds; its first
 * word is the size, with the flags in the low four bits (1: in use, 2: the
 * block in front is in use); zone and magic follow; then two words - of a
 * free block the links (next, previous), of a parked one the link and the
 * keyed sum. A free block ends with its keyed sum and its size. */
#define T_HDR     32u               /* the header in front of a caller's bytes  */
#define T_TAIL    16u               /* header and trailer make a block 48 longer */
#define T_BLOCK   112u              /* the block of a request of 64 bytes        */
#define T_INUSE   ((uintptr_t) 1)
#define T_PINUSE  ((uintptr_t) 2)
#define T_PARKED  ((uintptr_t) 4)

static char *blk_of(void *p)
{
    return (char *) p - T_HDR;
}

static uintptr_t word_at(const char *at)
{
    uintptr_t v;
    vrt$$move(&v, at, sizeof v);
    return v;
}

static void word_to(char *at, uintptr_t v)
{
    vrt$$move(at, &v, sizeof v);
}

static size_t blk_size(const char *b)
{
    return (size_t) (word_at(b) & ~(uintptr_t) 15);
}

/* Memory outside every zone that a link written over could point to: two
 * addresses in it, aligned as blocks are, so that they pass the first
 * question asked of a link and it is the second that refuses them. */
static char g_outside[192];

static char *outside(int k)
{
    char *p = (char *) (((uintptr_t) g_outside + 15u) & ~(uintptr_t) 15);
    return p + 80 * k;
}

static int outside_whole(void)
{
    return all_bytes(g_outside, 0xA5, sizeof g_outside);
}

/* a first-fit zone with four blocks of 64 bytes, one behind the other */
static unsigned int zone_of_four(char **p)
{
    unsigned int z = 0;
    int ff = LIB$K_VM_FIRST_FIT, n = 64, i;
    lib$create_vm_zone(&z, &ff, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    for (i = 0; i < 4; i++) {
        p[i] = NULL;
        lib$get_vm(&n, &p[i], &z);
    }
    return z;
}

static void test_zone_lists(void)
{
    static char show[SHOWBUF];
    unsigned int z, zq = 0, fz = 0;
    int ff = LIB$K_VM_FIRST_FIT, qf = LIB$K_VM_QUICK_FIT, qarg = 8, n = 64, big = 128, wide = 96, rest_n, i;
    unsigned int fill1 = LIB$M_VM_FREE_FILL1;
    char *p[4], *q = NULL, *b1, *b2, *rem, *end, *fake, *named, *x = NULL, *y = NULL;
    uintptr_t next0, prev0, head0, w16, w24, foot0, sum_free;
    uint64_t mapped, inuse, blocks;
    size_t rest;

    printf("== the lists of a zone, damaged\n");
    vrt$$fill(g_outside, 0xA5, sizeof g_outside);

    /* ---- the links of a free block, written over ---------------------- */
    z = zone_of_four(p);
    lib$free_vm(&n, &p[1], &z);                 /* p[1]: the head of the free list */
    b1 = blk_of(p[1]);
    rem = blk_of(p[3]) + T_BLOCK;               /* the rest of the area, free      */
    next0 = word_at(b1 + 16);
    prev0 = word_at(b1 + 24);
    CHECK(blk_size(b1) == T_BLOCK && next0 == (uintptr_t) rem && prev0 == 0 &&
          lib$verify_vm_zone(&z) == SS$_NORMAL,
          "a block given back is the head of the free list, before the rest of the area");
    /* what the classic attack writes: taken out of the list as it stands,
     * the block stores each of the two addresses through the other */
    word_to(b1 + 16, (uintptr_t) outside(0));
    word_to(b1 + 24, (uintptr_t) outside(1));
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL && outside_whole(),
          "LIB$GET_VM: links of a free block written over -> LIB$_BADTAGVAL, nothing stored where they point");
    CHECK(lib$free_vm(&n, &p[0], &z) == LIB$_BADTAGVAL && outside_whole(),
          "LIB$FREE_VM of the block in front: not merged with it -> LIB$_BADTAGVAL");
    CHECK(vrt$vm_check(&p[0], &z) == LIB$_BADTAGVAL, "VRT$VM_CHECK of the block in front finds it");
    CHECK(lib$verify_vm_zone(&z) == LIB$_BADZONE && outside_whole(),
          "LIB$VERIFY_VM_ZONE -> LIB$_BADZONE: no link read from an entry that did not pass");
    show[0] = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 3 }, collect_line, show) == SS$_NORMAL && !contains(show, "Free block"),
          "LIB$SHOW_VM_ZONE lists no entry from the damaged one on");
    /* links that stay inside the zone are not believed for that */
    word_to(b1 + 16, next0);
    word_to(b1 + 24, (uintptr_t) rem);          /* a free block, which does not name b1 as its next */
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a link to a free block of the zone that does not link back -> LIB$_BADTAGVAL");
    word_to(b1 + 24, prev0);
    word_to(b1 + 16, (uintptr_t) blk_of(p[2])); /* a block of the zone, in use */
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a link to a block of the zone that is in use -> LIB$_BADTAGVAL");
    word_to(b1 + 16, (uintptr_t) blk_of(p[2]) + 4u);
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a link to an address in the zone that no block can have: refused unread -> LIB$_BADTAGVAL");
    /* 16: aligned, and not mapped - a walk that reads through it faults */
    word_to(b1 + 16, 16);
    show[0] = 0;
    CHECK(lib$verify_vm_zone(&z) == LIB$_BADZONE &&
          lib$show_vm_zone(&z, (int[]) { 3 }, collect_line, show) == SS$_NORMAL &&
          lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a link to memory that is not mapped: verifier, listing and LIB$GET_VM do not read through it");
    word_to(b1 + 16, next0);
    q = NULL;
    CHECK(lib$verify_vm_zone(&z) == SS$_NORMAL && lib$get_vm(&n, &q, &z) == SS$_NORMAL && q == p[1],
          "refusing changed nothing: with the links put back the zone verifies and the block is handed out");
    lib$delete_vm_zone(&z);

    /* ---- its size, written over ---------------------------------------- */
    /* No address has to be known for this one: a larger size, the same
     * number where the footer of a block of that size would lie, and behind
     * it what a parked block's header begins with (a block nobody examines
     * as a neighbour: nothing merges with it) - all of it in the bytes of
     * the block behind, which belong to a caller. */
    z = zone_of_four(p);
    lib$free_vm(&n, &p[1], &z);
    b1 = blk_of(p[1]);
    head0 = word_at(b1);
    word_to(b1, (uintptr_t) (T_BLOCK + 64u) | T_PINUSE);
    word_to(b1 + T_BLOCK + 64u - sizeof(uintptr_t), (uintptr_t) (T_BLOCK + 64u));
    word_to(b1 + T_BLOCK + 64u, (uintptr_t) T_BLOCK | T_INUSE | T_PARKED);
    CHECK(lib$get_vm(&big, &q, &z) == LIB$_BADTAGVAL && lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a free block's size written over, with the footer to match: not believed (keyed sum) -> LIB$_BADTAGVAL");
    CHECK(lib$verify_vm_zone(&z) == LIB$_BADZONE, "LIB$VERIFY_VM_ZONE finds the size");
    word_to(b1, head0);
    CHECK(lib$verify_vm_zone(&z) == SS$_NORMAL, "with the size put back the zone verifies");

    /* ---- a free block somebody built ------------------------------------ */
    /* in the bytes of p[0], complete: header, zone and magic, a sum taken
     * from a real free block, a footer - and linked in as the node in front
     * of the list's head, which is made to name it */
    fake = p[0];
    word_to(fake, (uintptr_t) 48u | T_PINUSE);
    vrt$$move(fake + 8, b1 + 8, 8);                        /* zone and magic      */
    word_to(fake + 16, (uintptr_t) b1);                    /* its next: the head  */
    word_to(fake + 24, 0);
    vrt$$move(fake + 32, b1 + T_BLOCK - 16u, 8);           /* a real block's sum  */
    word_to(fake + 40, 48u);
    word_to(b1 + 24, (uintptr_t) fake);
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL && word_at(fake + 16) == (uintptr_t) b1,
          "a free block built in a caller's bytes, named as a neighbour: no node (keyed sum) -> LIB$_BADTAGVAL");
    word_to(b1 + 24, 0);

    /* ---- the footer of the free block in front -------------------------- */
    b2 = blk_of(p[2]);
    foot0 = word_at(b2 - sizeof(uintptr_t));
    word_to(b2 - sizeof(uintptr_t), (uintptr_t) 0 - 64u);
    CHECK(foot0 == T_BLOCK && vrt$vm_check(&p[2], &z) == LIB$_BADTAGVAL &&
          lib$free_vm(&n, &p[2], &z) == LIB$_BADTAGVAL,
          "a footer whose size wraps around to an address behind the block -> LIB$_BADTAGVAL, no fault");
    word_to(b2 - sizeof(uintptr_t), 48u);
    CHECK(lib$free_vm(&n, &p[2], &z) == LIB$_BADTAGVAL,
          "a footer that leads into the middle of the free block -> LIB$_BADTAGVAL");
    word_to(b2 - sizeof(uintptr_t), foot0);
    CHECK(lib$free_vm(&n, &p[2], &z) == SS$_NORMAL && lib$verify_vm_zone(&z) == SS$_NORMAL,
          "with the footer put back the block is freed and merged, and the zone verifies");

    /* ---- the sum of a block that was merged away ------------------------- */
    /* p[1] and p[2] are one free block now. Its header written back to the
     * size p[1] had alone would find p[1]'s old footer still in place, and
     * behind it the header p[2] had (made to say "parked" here, so that it
     * passes as a neighbour) - and must not find p[1]'s old sum. */
    head0 = word_at(b1);
    word_to(b1, (uintptr_t) T_BLOCK | T_PINUSE);
    word_to(b2, (uintptr_t) T_BLOCK | T_INUSE | T_PARKED);
    CHECK((head0 & ~(uintptr_t) 15) == 2u * T_BLOCK && word_at(b1 + T_BLOCK - sizeof(uintptr_t)) == T_BLOCK &&
          word_at(b1 + T_BLOCK - 16u) == 0 && lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL,
          "a merged block's header written back to its old size: the old sum is gone -> LIB$_BADTAGVAL");
    word_to(b1, head0);
    CHECK(lib$verify_vm_zone(&z) == SS$_NORMAL, "with the header put back the zone verifies");
    lib$delete_vm_zone(&z);

    /* ---- a block in use whose header says the block in front is free ---- */
    /* The flag is not in the header's checksum (the block in front changes
     * it), so an overflow of p[0] can clear it in p[1], put a size where the
     * footer would be and build the "free block" of that size in its own
     * bytes, with a node in front of it that names it. */
    z = zone_of_four(p);
    b1 = blk_of(p[1]);
    fake = b1 - 48u;                            /* inside p[0], 32 bytes in  */
    named = p[0];                               /* the node made to name it  */
    word_to(named + 16, (uintptr_t) fake);
    word_to(fake, (uintptr_t) 48u | T_PINUSE);
    vrt$$move(fake + 8, b1 + 8, 8);
    word_to(fake + 16, 0);
    word_to(fake + 24, (uintptr_t) named);
    word_to(fake + 32, (uintptr_t) 0x1122334455667788ULL);
    word_to(fake + 40, 48u);                    /* the footer in front of b1 */
    word_to(b1, word_at(b1) & ~T_PINUSE);
    CHECK(lib$free_vm(&n, &p[1], &z) == LIB$_BADTAGVAL && word_at(named + 16) == (uintptr_t) fake,
          "a block in use made to say the block in front is free, and one built there: not merged with it");
    lib$delete_vm_zone(&z);

    /* ---- an exact fit in front of damage -------------------------------- */
    /* The block behind the free one has a header that says "free", with
     * links to anywhere. The free block is examined with its neighbours
     * before it is taken; taken first and put back, it was merged with the
     * block that had just failed. */
    z = zone_of_four(p);
    lib$free_vm(&n, &p[1], &z);
    b2 = blk_of(p[2]);
    head0 = word_at(b2);
    w16 = word_at(b2 + 16);
    w24 = word_at(b2 + 24);
    word_to(b2, (uintptr_t) T_BLOCK);
    word_to(b2 + 16, (uintptr_t) outside(0));
    word_to(b2 + 24, (uintptr_t) outside(1));
    vrt$zone_stats(&z, &mapped, &inuse, &blocks);
    CHECK(lib$get_vm(&n, &q, &z) == LIB$_BADTAGVAL && outside_whole(),
          "an exact fit in front of a header written over to say \"free\": not handed out, nothing merged");
    word_to(b2, head0);
    word_to(b2 + 16, w16);
    word_to(b2 + 24, w24);
    {
        uint64_t m2, i2, k2;
        q = NULL;
        vrt$zone_stats(&z, &m2, &i2, &k2);
        CHECK(k2 == blocks && i2 == inuse && lib$verify_vm_zone(&z) == SS$_NORMAL &&
              lib$get_vm(&n, &q, &z) == SS$_NORMAL && q == p[1],
              "the free list is as it was: with the header put back the zone verifies and the block is handed out");
    }
    lib$delete_vm_zone(&z);

    /* ---- the end of an area ---------------------------------------------- */
    /* A block that takes all that is left of the area ends at the header
     * that ends the area - which an overflow of that block reaches. */
    z = 0;
    lib$create_vm_zone(&z, &ff, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    lib$get_vm(&n, &p[0], &z);
    rem = blk_of(p[0]) + T_BLOCK;
    rest = blk_size(rem);
    end = rem + rest;
    rest_n = (int) (rest - T_HDR - T_TAIL);
    q = NULL;
    CHECK(lib$get_vm(&rest_n, &q, &z) == SS$_NORMAL && q == rem + T_HDR && blk_size(rem) == rest &&
          (word_at(end) & 15u) == (T_INUSE | T_PINUSE) && blk_size(end) == 0,
          "a block that takes the rest of its area ends at the header that ends the area");
    word_to(end, 0);                            /* "free" */
    word_to(end + 16, (uintptr_t) outside(0));
    word_to(end + 24, (uintptr_t) outside(1));
    CHECK(vrt$vm_check(&q, &z) == LIB$_BADTAGVAL && lib$free_vm(&rest_n, &q, &z) == LIB$_BADTAGVAL &&
          outside_whole(),
          "the end of an area written over to say \"free\": the last block is not merged with it");
    lib$delete_vm_zone(&z);

    /* ---- a sum does not outlive its free block --------------------------- */
    z = 0;
    lib$create_vm_zone(&z, &ff, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    lib$get_vm(&wide, &p[0], &z);               /* 96 bytes: a block of 144          */
    lib$get_vm(&n, &p[1], &z);                  /* keeps it apart from the area's rest */
    lib$free_vm(&wide, &p[0], &z);
    b1 = blk_of(p[0]);
    sum_free = word_at(b1 + 144u - 16u);
    q = NULL;
    /* 64 bytes need 112 of the 144; the 32 left are no block: all of it */
    CHECK(lib$get_vm(&n, &q, &z) == SS$_NORMAL && q == p[0] && blk_size(b1) == 144u &&
          sum_free != 0 && word_at(b1 + 144u - 16u) == 0,
          "a free block handed out whole leaves no sum behind that could vouch for it again");
    lib$delete_vm_zone(&z);

    /* ---- blocks given back in every order -------------------------------- */
    z = zone_of_four(p);
    lib$free_vm(&n, &p[1], &z);
    lib$free_vm(&n, &p[3], &z);                 /* merges with the rest behind it       */
    lib$free_vm(&n, &p[2], &z);                 /* merges in front and behind           */
    i = lib$verify_vm_zone(&z) == SS$_NORMAL;
    lib$free_vm(&n, &p[0], &z);                 /* merges with all of it                */
    vrt$zone_stats(&z, &mapped, &inuse, &blocks);
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 3 }, collect_line, show);
    q = NULL;
    CHECK(i && lib$verify_vm_zone(&z) == SS$_NORMAL && blocks == 0 && contains(show, "Free block") &&
          lib$get_vm(&n, &q, &z) == SS$_NORMAL && q == p[0],
          "blocks given back in any order merge into one free block that passes, and is listed");
    lib$delete_vm_zone(&z);

    /* ---- the free fill is whole ------------------------------------------- */
    lib$create_vm_zone(&fz, &ff, NULL, &fill1, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    lib$get_vm(&n, &p[0], &fz);
    lib$get_vm(&n, &p[1], &fz);
    vrt$$fill(p[0], 0x11, 64);
    lib$free_vm(&n, &p[0], &fz);
    CHECK(all_bytes(p[0], 0xFF, 64) && lib$verify_vm_zone(&fz) == SS$_NORMAL,
          "LIB$M_VM_FREE_FILL1: every byte the caller had is filled - sum and footer lie behind them");
    lib$delete_vm_zone(&fz);

    /* ---- a parked block --------------------------------------------------- */
    lib$create_vm_zone(&zq, &qf, &qarg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    lib$get_vm(&n, &x, &zq);
    lib$get_vm(&n, &p[1], &zq);                 /* behind x in memory, stays in use     */
    lib$get_vm(&n, &p[0], &zq);
    lib$free_vm(&n, &p[0], &zq);
    lib$free_vm(&n, &x, &zq);                   /* x: the head of its lookaside list, p[0] behind it */
    b1 = blk_of(x);
    head0 = word_at(b1);
    w16 = word_at(b1 + 16);
    CHECK(w16 == (uintptr_t) blk_of(p[0]) && (head0 & (T_INUSE | T_PARKED)) == (T_INUSE | T_PARKED) &&
          lib$verify_vm_zone(&zq) == SS$_NORMAL,
          "a block given back to a lookaside list: parked, linked to the one parked before it");
    word_to(b1 + 16, 16);
    CHECK(lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL && lib$verify_vm_zone(&zq) == LIB$_BADZONE,
          "a parked block whose link was written over is not taken -> LIB$_BADTAGVAL; the verifier, no fault");
    word_to(b1 + 16, w16);
    word_to(b1, head0 + 16u);
    CHECK(lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL,
          "a parked block whose size was written over is not taken -> LIB$_BADTAGVAL");
    word_to(b1, head0);
    b1[8] = (char) (b1[8] ^ 1);
    CHECK(lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL,
          "a parked block that names another zone is not taken -> LIB$_BADTAGVAL");
    b1[8] = (char) (b1[8] ^ 1);
    /* the block behind x in memory is p[1], in use: with its trailer hit,
     * x lies next to damage and stays where it is */
    p[1][64] = (char) (p[1][64] ^ 0x5A);
    CHECK(p[1] == x + T_BLOCK && lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL && word_at(b1) == head0,
          "a parked block in front of a damaged one is not taken: examined where it lies");
    p[1][64] = (char) (p[1][64] ^ 0x5A);
    y = NULL;
    CHECK(lib$verify_vm_zone(&zq) == SS$_NORMAL && lib$get_vm(&n, &y, &zq) == SS$_NORMAL && y == x &&
          lib$get_vm(&n, &y, &zq) == SS$_NORMAL && y == p[0],
          "put back as it was, the block is taken, and the one behind it after it");
    lib$delete_vm_zone(&zq);
}

/* ================================================================== */
/* The number of dimensions of an array descriptor. OpenVMS names no limit
 * but the one the field has: DSC$B_DIMCT is a byte, so a descriptor has 1
 * to 255 dimensions. VMSRT took 31 at most up to the server's 1.0.1930 -
 * one fewer than OpenVMS BASIC allows an array, and what it did not take
 * ended the process as a program error. */
#define T_DIMS 255
typedef DSC$DESCRIPTOR_A_TYPE(T_DIMS) dsc_a255;

/* An array of n dimensions with 12 elements: every dimension is (1:1) but
 * the first, the middle and the last one, which are (0:1), (-1:1) and
 * (5:6). sub is the element (i, j, k) in those three. */
static void dims_bounds(unsigned int n, int *lb, int *ub)
{
    unsigned int k;
    for (k = 0; k < n; k++) lb[k] = ub[k] = 1;
    lb[0] = 0;
    lb[n / 2] = -1;
    lb[n - 1] = 5;
    ub[n - 1] = 6;
}

static void dims_sub(unsigned int n, int *sub, int i, int j, int k)
{
    unsigned int d;
    for (d = 0; d < n; d++) sub[d] = 1;
    sub[0] = i;
    sub[n / 2] = j;
    sub[n - 1] = k;
}

/* where (i, j, k) lies when the last subscript varies fastest, and when
 * the first one does */
static int dims_row(int i, int j, int k) { return (i * 3 + (j + 1)) * 2 + (k - 5); }
static int dims_col(int i, int j, int k) { return i + 2 * ((j + 1) + 3 * (k - 5)); }

typedef struct {
    int seen[16];
    int n;
} dims_walk;

static unsigned int dims_cb(char *element, const int *subscripts, void *arg)
{
    dims_walk *w = (dims_walk *) arg;
    int v;
    (void) subscripts;
    vrt$$move(&v, element, sizeof v);
    if (w->n < 16) w->seen[w->n] = v;
    w->n++;
    return SS$_NORMAL;
}

static void array_of(unsigned int n)
{
    static dsc_a255 a, f, s;
    static int lb[T_DIMS + 1], ub[T_DIMS + 1], sub[T_DIMS + 1], lo[T_DIMS + 1], hi[T_DIMS + 1], step[T_DIMS + 1];
    int data[12], fdat[12], i, j, k, l = 0, u = 0, ordered = 1, copied = 1;
    struct dsc$descriptor_a *dyn = NULL;
    char *at = NULL;
    uint64_t cnt = 0;
    dims_walk w;
    char text[160];
    unsigned int d;

    for (i = 0; i < 12; i++) { data[i] = 100 + i; fdat[i] = 0; }
    dims_bounds(n, lb, ub);
    snprintf(text, sizeof text, "an array of %u dimensions: made, counted, its last and its middle bounds read", n);
    CHECK(vrt$array_init(&a, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) data, n, lb, ub, 0) == SS$_NORMAL &&
          a.dsc$b_dimct == n && a.dsc$l_arsize == sizeof data &&
          vrt$array_count(&a, &cnt) == SS$_NORMAL && cnt == 12 &&
          vrt$array_bounds(&a, n, &l, &u) == SS$_NORMAL && l == 5 && u == 6 &&
          vrt$array_bounds(&a, n / 2 + 1, &l, &u) == SS$_NORMAL && l == -1 && u == 1 &&
          vrt$array_bounds(&a, n + 1, &l, &u) == SS$_BADPARAM, text);

    dims_sub(n, sub, 0, 1, 6);
    i = vrt$array_elem(&a, sub, &at) == SS$_NORMAL && at == (char *) &data[dims_row(0, 1, 6)];
    sub[n / 2] = 2;
    snprintf(text, sizeof text, "%u dimensions: an element by its subscripts; a subscript out of its bounds refused", n);
    CHECK(i && vrt$array_elem(&a, sub, &at) == SS$_BADPARAM, text);

    w.n = 0;
    j = vrt$array_iterate(&a, dims_cb, &w) == SS$_NORMAL && w.n == 12;
    for (i = 0; j && i < 12; i++) ordered = ordered && w.seen[i] == 100 + i;
    snprintf(text, sizeof text, "%u dimensions: every element visited once, the last subscript fastest", n);
    CHECK(j && ordered, text);

    /* the same elements stored by columns, filled from the first by their
     * subscripts */
    j = vrt$array_init(&f, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) fdat, n, lb, ub, 1) == SS$_NORMAL &&
        vrt$array_copy(&f, &a) == SS$_NORMAL;
    for (i = 0; i <= 1; i++)
        for (l = -1; l <= 1; l++)
            for (k = 5; k <= 6; k++) copied = copied && fdat[dims_col(i, l, k)] == data[dims_row(i, l, k)];
    dims_sub(n, sub, 0, 1, 6);
    snprintf(text, sizeof text, "%u dimensions: copied into an array stored by columns, element for element", n);
    CHECK(j && copied && vrt$array_elem(&f, sub, &at) == SS$_NORMAL && at == (char *) &fdat[dims_col(0, 1, 6)], text);

    /* a section: every second element of the middle dimension */
    for (d = 0; d < n; d++) { lo[d] = lb[d]; hi[d] = ub[d]; step[d] = 1; }
    step[n / 2] = 2;
    dims_sub(n, sub, 1, 0, 6);                  /* its second element there is the array's (.., 1, ..) */
    snprintf(text, sizeof text, "%u dimensions: a section with a step, its elements at the array's", n);
    CHECK(vrt$array_section(&s, &a, lo, hi, step) == SS$_NORMAL && s.dsc$b_class == DSC$K_CLASS_NCA &&
          s.dsc$b_dimct == n && vrt$array_count(&s, &cnt) == SS$_NORMAL && cnt == 8 &&
          vrt$array_elem(&s, sub, &at) == SS$_NORMAL && at == (char *) &data[dims_row(1, 1, 6)], text);

    snprintf(text, sizeof text, "%u dimensions: descriptor and data from a zone, and given back", n);
    CHECK(vrt$array_alloc(NULL, DSC$K_DTYPE_L, 4, n, lb, ub, 0, &dyn) == SS$_NORMAL && dyn &&
          dyn->dsc$b_dimct == n && dyn->dsc$l_arsize == sizeof data &&
          vrt$array_count(dyn, &cnt) == SS$_NORMAL && cnt == 12 &&
          vrt$array_free(NULL, dyn) == SS$_NORMAL, text);
}

static void test_array_dimensions(void)
{
    static dsc_a255 a;
    static int lb[T_DIMS + 2], ub[T_DIMS + 2];
    int data[12];

    printf("== array descriptors: 1 to 255 dimensions, as on OpenVMS\n");
    /* the limit the routines size by, under VMSRT's name for it: what a
     * program that declares the largest descriptor writes */
    CHECK(VRT$K_MAX_DIMCT == T_DIMS && sizeof(DSC$DESCRIPTOR_A_TYPE(VRT$K_MAX_DIMCT)) == sizeof a,
          "VRT$K_MAX_DIMCT (vrt$routines.h) is the 255 dimensions a descriptor's byte can say");
    array_of(32);               /* what OpenVMS BASIC allows an array */
    array_of(T_DIMS);           /* all the descriptor's byte holds    */
    dims_bounds(T_DIMS + 1, lb, ub);
    vrt$$fill(&a, 0x5A, sizeof a);
    CHECK(vrt$array_init(&a, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) data, T_DIMS + 1, lb, ub, 0) == SS$_BADPARAM &&
          vrt$array_init(&a, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) data, 0, lb, ub, 0) == SS$_BADPARAM &&
          all_bytes(&a, 0x5A, sizeof a),
          "VRT$ARRAY_INIT: 256 dimensions and none are refused (SS$_BADPARAM), nothing written");
}

/* ================================================================== */
/* What VMSRT's core says, it puts together itself (VMSRT 0.5.1): a line of
 * fixed size, its numbers formed by VMSRT, handed to the system as it
 * stands - no printf, no stream of the C library, no getenv. This is the
 * part of the tests every platform runs, and the Windows side of it
 * (against test/winsim on Linux: the standard handles, WriteFile,
 * GetEnvironmentVariableA). The Linux build has more in vrt_test.c
 * (test_lines there: children with an environment of their own, the
 * kernel's table of mappings). The oracle is the C library's snprintf with
 * the formats VMSRT used before: the test may call it, the library may
 * not. */

static int same_text(const char *a, const char *b)
{
    size_t n = clen(a);
    return n == clen(b) && same(a, b, n);
}

static int line_is(const vrt$$line *l, const char *want)
{
    size_t k = clen(want);
    return l->n == k && same(l->b, want, k);
}

/* line number n (0: the first) of the collected output, without its end */
static const char *nth_line(const char *buf, int n, char *out, size_t len)
{
    size_t i = 0, k = 0;
    while (n > 0 && buf[i]) {
        if (buf[i] == '\n') n--;
        i++;
    }
    while (buf[i] && buf[i] != '\n' && k + 1 < len) out[k++] = buf[i++];
    out[k] = 0;
    return out;
}

/* the first line of the collected output that begins with prefix */
static const char *line_with(const char *buf, const char *prefix, char *out, size_t len)
{
    size_t k = clen(prefix);
    int i = 0, found = 0;
    while (!found && nth_line(buf, i, out, len)[0]) {
        found = clen(out) >= k && same(out, prefix, k);
        i++;
    }
    if (!found) out[0] = 0;
    return out;
}

/* What stands in s behind head, "0x" and upper-case hexadecimal digits -
 * or NULL if s does not begin so: for a line with an address the test
 * cannot know. */
static const char *behind_hex(const char *s, const char *head)
{
    size_t h = clen(head), i;
    if (clen(s) < h + 3 || !same(s, head, h) || s[h] != '0' || s[h + 1] != 'x') return NULL;
    i = h + 2;
    while ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'A' && s[i] <= 'F')) i++;
    return i > h + 2 ? s + i : NULL;
}

/* what stands in s behind lead and a decimal number, or NULL */
static const char *behind_dec(const char *s, const char *lead)
{
    size_t k = clen(lead), i;
    if (!s || clen(s) < k + 1 || !same(s, lead, k)) return NULL;
    i = k;
    while (s[i] >= '0' && s[i] <= '9') i++;
    return i > k ? s + i : NULL;
}

/* an action routine that refuses the line number g_refuse_at */
static unsigned int g_refuse_at, g_lines_seen;
static unsigned int refuse_line(struct dsc$descriptor *d, void *arg)
{
    (void) d;
    (void) arg;
    return ++g_lines_seen == g_refuse_at ? LIB$_INVARG : SS$_NORMAL;
}

/* a variable of the environment set, or with a NULL value removed - by the
 * call of the platform, as a program would set it */
static void env_set(const char *name, const char *value)
{
#ifdef _WIN32
    SetEnvironmentVariableA(name, value);
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

/* whether a zone made now checks every block on every call - what
 * VRT_VM_CHECK=full asks for, and what the fifth line of its listing says */
static int zone_checks_fully(void)
{
    static char show[SHOWBUF];
    char line[512];
    unsigned int z = 0;
    int alg = LIB$K_VM_FIRST_FIT, full;
    lib$create_vm_zone(&z, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 1 }, collect_line, show);
    full = contains(nth_line(show, 4, line, sizeof line), " (full check on every call)");
    lib$delete_vm_zone(&z);
    return full;
}

#ifdef PROBE_FORK
/* A block overrun in a zone made under VRT_VM_CHECK=abort, in a child: 1 if
 * the child ended by abort and what it wrote to its standard error stream
 * is the one line of the message, with the address of the block the caller
 * holds and the line end of the platform (under winsim the Windows
 * branch's: CR LF, through the emulated WriteFile). */
static int abort_line_ok(void)
{
    int fds[2], status = 0;
    char report[1024];
    const char *rest;
    size_t n = 0;
    ssize_t got = 1;
    pid_t pid;
#ifdef _WIN32
    const char *tail = " damaged\r\n";
#else
    const char *tail = " damaged\n";
#endif
    fflush(stdout);
    if (pipe(fds) != 0) return 0;
    pid = fork();
    if (pid == 0) {
        $DESCRIPTOR(name, "ABORT$ZONE");
        unsigned int z = 0;
        int alg = LIB$K_VM_FIRST_FIT, k = 40;
        void *x = NULL;
        struct rlimit none;                 /* no core file for an end that is the test's own */
        none.rlim_cur = 0;
        none.rlim_max = 0;
        setrlimit(RLIMIT_CORE, &none);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        env_set("VRT_VM_CHECK", "abort");
        lib$create_vm_zone(&z, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &name, NULL, NULL);
        lib$get_vm(&k, &x, &z);
        ((char *) x)[40] ^= 0x5A;                          /* one byte behind the block */
        lib$free_vm(&k, &x, &z);
        _exit(0);                                          /* it went on: the test fails */
    }
    close(fds[1]);
    while (got > 0 && n + 1 < sizeof report) {
        got = read(fds[0], report + n, sizeof report - 1 - n);
        if (got > 0) n += (size_t) got;
    }
    report[n] = 0;
    close(fds[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    rest = behind_hex(report, "%VRT-F-BADTAGVAL, zone \"ABORT$ZONE\": trailer of block ");
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && rest && same_text(rest, tail);
}
#endif

static void test_lines(void)
{
    static char show[SHOWBUF];
    vrt$$line l;
    char line[512], want[512], before[128];
    const char *rest;
    unsigned int z = 0, zq = 0, st;
    int alg = LIB$K_VM_FIRST_FIT, arg = -5, n = 100, i, had;
    unsigned int flags = LIB$M_VM_GET_FILL0 | LIB$M_VM_FREE_FILL0, ext = 8;
    uint64_t mapped = 0, inuse = 0, blocks = 0;
    void *p = NULL, *q = NULL;
    $DESCRIPTOR(name, "CORE$LINES");

    printf("== what VMSRT says, it puts together itself\n");

    /* ---- the line: text, numbers, its end ---- */
    l.n = 0;
    vrt$$line_text(&l, "a");
    vrt$$line_num(&l, 0, 10);
    CHECK(line_is(&l, "a0"), "a line: text, and 0 in decimal");
    l.n = 0;
    vrt$$line_num(&l, 18446744073709551615ULL, 10);
    CHECK(line_is(&l, "18446744073709551615"), "the largest 64-bit number in decimal");
    l.n = 0;
    vrt$$line_num(&l, 0, 16);
    vrt$$line_text(&l, " ");
    vrt$$line_num(&l, 0xDEADBEEFCAFEF00DULL, 16);
    CHECK(line_is(&l, "0x0 0xDEADBEEFCAFEF00D"), "hexadecimal: 0x, upper case, no leading zeros");
    l.n = 0;
    vrt$$line_hex(&l, 0xA, 2);
    vrt$$line_text(&l, " ");
    vrt$$line_hex(&l, 0x1234, 2);
    vrt$$line_text(&l, " ");
    vrt$$line_hex(&l, 0, 0);
    CHECK(line_is(&l, "0A 1234 0"), "hexadecimal digits alone: at least as many as asked for, at least one");
    l.n = 0;
    vrt$$line_hex(&l, 1, 100);
    CHECK(line_is(&l, "000000000000000000000001"),
          "more digits asked for than there is room: as many as a number can have");
    l.n = 0;
    for (i = 0; i < 40; i++) vrt$$line_text(&l, "0123456789");
    CHECK(l.n == sizeof l.b, "a line that is too long is cut at its size");
    vrt$$line_num(&l, 12345, 10);
    vrt$$line_hex(&l, 0xFF, 2);
    vrt$$line_text(&l, "more");
    CHECK(l.n == sizeof l.b && l.b[sizeof l.b - 1] == '3', "... and nothing is written behind it");

    /* ---- what the cluster's sources put together with the same routines:
     * the names of resources (lower-case digits), the columns of the
     * farm's listing, a text of several lines in a caller's buffer. The
     * oracle is snprintf with the formats those sources had. ---- */
    {
        static const uint64_t v[] = { 0, 9, 0xA, 0xABCDEF, 0xFFFFFFFFull, 0x100000000ull, 0xcbf29ce484222325ull,
                                      0xFFFFFFFFFFFFFFFFull };
        int same_x = 1, same_016 = 1;
        for (i = 0; i < (int) (sizeof v / sizeof v[0]); i++) {
            l.n = 0;
            vrt$$line_hex_lower(&l, v[i], 1);
            snprintf(want, sizeof want, "%llx", (unsigned long long) v[i]);
            if (!line_is(&l, want)) same_x = 0;
            l.n = 0;
            vrt$$line_hex_lower(&l, v[i], 16);
            snprintf(want, sizeof want, "%016llx", (unsigned long long) v[i]);
            if (!line_is(&l, want)) same_016 = 0;
        }
        CHECK(same_x, "hexadecimal in lower case: what printf writes for %x");
        CHECK(same_016, "... and with sixteen digits what it writes for %016llx");
    }
    l.n = 0;
    vrt$$line_bytes(&l, "counted text", 7);
    vrt$$line_bytes(&l, "", 0);
    CHECK(line_is(&l, "counted"), "a text with a length: that many bytes of it, and none for a length of 0");
    {
        static const char *const field[] = { "", "N1", "exactly15bytes!", "sixteen bytes!!!",
                "a name far wider than its column" };
        int same_pad = 1;
        for (i = 0; i < (int) (sizeof field / sizeof field[0]); i++) {
            size_t at;
            l.n = 0;
            vrt$$line_text(&l, "  ");
            at = l.n;
            vrt$$line_text(&l, field[i]);
            vrt$$line_pad(&l, at, 15);
            vrt$$line_text(&l, "|");
            snprintf(want, sizeof want, "  %-15s|", field[i]);
            if (!line_is(&l, want)) same_pad = 0;
        }
        CHECK(same_pad, "a column: what printf writes for %-15s - blanks up to its width, a wider field not cut");
    }
    l.n = 0;
    for (i = 0; i < 38; i++) vrt$$line_text(&l, "0123456789");
    vrt$$line_pad(&l, l.n, 40);
    CHECK(l.n == sizeof l.b && l.b[380] == ' ' && l.b[sizeof l.b - 1] == ' ',
          "the blanks of a column end where the line ends");
    {
        char out[16];
        int fits;
        l.n = 0;
        vrt$$line_text(&l, "fifteen bytes!!");
        vrt$$fill(out, '#', sizeof out);
        fits = vrt$$line_put(&l, out, sizeof out);
        CHECK(fits == 1 && same(out, "fifteen bytes!!", 16),
              "a line as a string in a buffer it just fits: its bytes and a NUL");
        vrt$$line_text(&l, "!");
        vrt$$fill(out, '#', sizeof out);
        fits = vrt$$line_put(&l, out, sizeof out);
        CHECK(fits == 0 && out[0] == 0 && out[1] == '#',
              "one byte more: not put at all - the buffer holds the empty string, never a cut text");
        vrt$$fill(out, '#', sizeof out);
        fits = vrt$$line_put(&l, out, 0);
        CHECK(fits == 0 && out[0] == '#', "a buffer of no bytes is not written to");
        l.n = 0;
        fits = vrt$$line_put(&l, out, 1);
        CHECK(fits == 1 && out[0] == 0 && out[1] == '#', "an empty line fits a buffer of one byte");
    }

#ifdef VRT_WINSIM
    /* ---- Windows: the line to a standard handle, by WriteFile ---- */
    {
        static char kept[1024];
        int stream = 0;
        size_t k;
        l.n = 0;
        vrt$$line_text(&l, "to the stream");
        winsim_std_keep(kept, sizeof kept);
        vrt$$line_write(&l, 2);
        k = winsim_std_taken(&stream);
        CHECK(k == 15 && same(kept, "to the stream\r\n", 15) && stream == 2,
              "Windows: a line to the standard error stream, with CR LF, and nothing else");
        winsim_std_keep(kept, sizeof kept);
        vrt$$line_write(&l, 1);
        k = winsim_std_taken(&stream);
        CHECK(k == 15 && same(kept, "to the stream\r\n", 15) && stream == 1, "Windows: ... and to the standard output");
        winsim_std_keep(kept, sizeof kept);
        vrt$$line_write(&l, 7);
        vrt$$line_write(&l, 0);
        vrt$$line_write(&l, -1);
        CHECK(winsim_std_taken(&stream) == 0 && stream == 0,
              "Windows: any other number is no stream - nothing is written");
        winsim_std_none(1);
        vrt$$line_write(&l, 2);
        vrt$$line_write(&l, 1);
        winsim_std_none(0);
        CHECK(winsim_std_taken(&stream) == 0 && stream == 0,
              "Windows: a process without standard streams (a service) writes nothing, and goes on");
        winsim_std_chunk(4);
        vrt$$line_write(&l, 2);
        winsim_std_chunk(0);
        k = winsim_std_taken(&stream);
        CHECK(k == 15 && same(kept, "to the stream\r\n", 15),
              "Windows: a stream that takes four bytes at a time gets the whole line");
        l.n = 0;
        for (i = 0; i < 40; i++) vrt$$line_text(&l, "0123456789");
        winsim_std_keep(kept, sizeof kept);
        vrt$$line_write(&l, 2);
        k = winsim_std_taken(&stream);
        CHECK(k == sizeof l.b + 2 && kept[k - 3] == '3' && kept[k - 2] == '\r' && kept[k - 1] == '\n',
              "Windows: a full line goes out whole, with its line end behind it");
        winsim_std_keep(NULL, 0);
    }
#elif defined(_WIN32)
    l.n = 0;
    vrt$$line_text(&l, "to no stream");
    vrt$$line_write(&l, 7);
    CHECK(1, "Windows: a line to a number that is no stream - the call returns");
#endif

    /* ---- LIB$SHOW_VM_ZONE, line by line ---- */
    st = lib$create_vm_zone(&z, &alg, &arg, &flags, &ext, NULL, NULL, NULL, NULL, NULL, &name, NULL, NULL);
    CHECK(st == SS$_NORMAL, "a zone: first fit with argument -5, two fill flags, 8 pagelets");
    lib$get_vm(&n, &p, &z);
    vrt$zone_stats(&z, &mapped, &inuse, &blocks);
    show[0] = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 1 }, collect_line, show) == SS$_NORMAL, "LIB$SHOW_VM_ZONE, detail 1");
    snprintf(want, sizeof want, "Zone Id = %u, Zone name = \"%s\" (kernel name %s)", z, "CORE$LINES", "VMS:CORE_LINES");
    CHECK(same_text(nth_line(show, 0, line, sizeof line), want), "line 1: id, name, kernel name");
    snprintf(want, sizeof want, "  Algorithm = LIB$K_VM_%s (argument %d), flags = %%X%02X, alignment = %u",
             "FIRST_FIT", -5, flags, 16u);
    CHECK(same_text(nth_line(show, 1, line, sizeof line), want),
          "line 2: algorithm, a negative argument, flags as %X0A, alignment");
    snprintf(want, sizeof want, "  Extend = %u pagelets, initial = %u, page limit = %u, protection = RW, no execute",
             8u, 0u, 0u);
    CHECK(same_text(nth_line(show, 2, line, sizeof line), want), "line 3: the sizes in pagelets");
    snprintf(want, sizeof want, "  Bytes mapped = %llu, in use = %llu in %llu blocks, gets = %llu, frees = %llu",
             (unsigned long long) mapped, (unsigned long long) inuse, (unsigned long long) blocks, 1ULL, 0ULL);
    CHECK(same_text(nth_line(show, 3, line, sizeof line), want), "line 4: bytes and blocks as VRT$ZONE_STATS has them");
    nth_line(show, 4, line, sizeof line);
    CHECK(contains(line, "  Block header ") && contains(line, " bytes, trailer 16 bytes, damaged blocks detected = 0"),
          "line 5: header, trailer, no damage");
    CHECK(nth_line(show, 5, line, sizeof line)[0] == 0, "detail 1 of a sound zone is these five lines");
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 0 }, collect_line, show);
    CHECK(nth_line(show, 0, line, sizeof line)[0] == 'Z' && nth_line(show, 1, line, sizeof line)[0] == 0,
          "detail 0 is the first line alone");
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 2 }, collect_line, show);
    snprintf(want, sizeof want, ", %llu bytes + guard page", (unsigned long long) mapped);
    rest = behind_hex(line_with(show, "  Area ", line, sizeof line), "  Area ");
    CHECK(rest && same_text(rest, want),
          "detail 2: the area, its address as 0x and upper-case hexadecimal digits, its length");
    lib$get_vm(&n, &q, &z);
    lib$free_vm(&n, &p, &z);                  /* a free block in front of one in use */
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 3 }, collect_line, show);
    rest = behind_dec(behind_hex(line_with(show, "  Free block ", line, sizeof line), "  Free block "), ", ");
    CHECK(rest && same_text(rest, " bytes"), "detail 3: a free block, its address and its size");
    ((char *) q)[n] ^= 0x5A;                  /* one byte behind the block in use */
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 1 }, collect_line, show);
    snprintf(want, sizeof want, "  DAMAGED block 0x%llX: trailer overwritten", (unsigned long long) (uintptr_t) q);
    CHECK(same_text(line_with(show, "  DAMAGED block ", line, sizeof line), want),
          "a damaged block: the address the caller holds, and what was overwritten");
    ((char *) q)[n] ^= 0x5A;
    lib$free_vm(&n, &q, &z);
    /* a zone made without a name is called by its number */
    lib$create_vm_zone(&zq, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    show[0] = 0;
    lib$show_vm_zone(&zq, (int[]) { 0 }, collect_line, show);
    snprintf(want, sizeof want, "Zone Id = %u, Zone name = \"ZONE_%u\" (kernel name VMS:ZONE_%u)", zq, zq, zq);
    CHECK(same_text(nth_line(show, 0, line, sizeof line), want), "a zone without a name is ZONE_<its number>");
    lib$delete_vm_zone(&zq);

    /* ---- the action routine's answer ---- */
    g_refuse_at = 2;
    g_lines_seen = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 3 }, refuse_line, NULL) == LIB$_INVARG && g_lines_seen == 2,
          "an action routine that refuses the second line: its status is returned, and it is given no third");
    g_refuse_at = 0;
    g_lines_seen = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 1 }, refuse_line, NULL) == SS$_NORMAL && g_lines_seen == 5,
          "one that takes every line: SS$_NORMAL, five lines");
    lib$delete_vm_zone(&z);

    /* ---- the environment, read without getenv ---- */
    /* what the test was started with is put back at the end: the tests
     * behind this one run as they were asked to */
    {
        const char *e = getenv("VRT_VM_CHECK");
        size_t k = e ? clen(e) : 0;
        had = e != NULL && k < sizeof before;
        for (i = 0; had && (size_t) i <= k; i++) before[i] = e[i];
    }
    env_set("VRT_VM_CHECK", NULL);
    CHECK(!zone_checks_fully(), "without VRT_VM_CHECK a zone checks a block when it is freed, not all on every call");
    env_set("VRT_VM_CHECK", "full");
    CHECK(zone_checks_fully(), "VRT_VM_CHECK=full is found in the environment");
    env_set("VRT_VM_CHECK", "abort,full");
    CHECK(zone_checks_fully(), "... and as one word of two");
    env_set("VRT_VM_CHECK", "");
    CHECK(!zone_checks_fully(), "an empty value is no setting");
    /* 63 bytes fit the room VMSRT has for a setting, 64 do not: what does
     * not fit is no setting, and nothing of it is looked at */
    {
        char longv[65];
        longv[0] = 'f';
        longv[1] = 'u';
        longv[2] = 'l';
        longv[3] = 'l';
        for (i = 4; i < 64; i++) longv[i] = ',';
        longv[63] = 0;
        env_set("VRT_VM_CHECK", longv);
        CHECK(zone_checks_fully(), "a value of 63 bytes is still read");
        longv[63] = ',';
        longv[64] = 0;
        env_set("VRT_VM_CHECK", longv);
        CHECK(!zone_checks_fully(), "a value that does not fit VMSRT's room for a setting is none");
    }
    env_set("VRT_VM_CHECK", NULL);
    /* names that only begin or end like it are other variables */
    env_set("VRT_VM_CHECK_X", "full");
    env_set("XVRT_VM_CHECK", "full");
    env_set("VRT_VM_CHEC", "full");
    CHECK(!zone_checks_fully(), "a variable whose name only begins or ends like it is not taken for it");
    env_set("VRT_VM_CHECK_X", NULL);
    env_set("XVRT_VM_CHECK", NULL);
    env_set("VRT_VM_CHEC", NULL);
#ifdef PROBE_FORK
    CHECK(abort_line_ok(), "VRT_VM_CHECK=abort: an overrun ends the process, with one line that names zone and block");
#endif

    /* ---- a value and a number from the environment (vrt$$env_value,
     * vrt$$env_number): the settings of the cluster's sources too ---- */
    {
        char out[8];
        uint64_t v = 77;
        env_set("VRT_TEST_VALUE", NULL);
        vrt$$fill(out, '#', sizeof out);
        CHECK(vrt$$env_value("VRT_TEST_VALUE", out, sizeof out) == 0 && out[0] == 0,
              "no such variable: 0, and the empty string");
        env_set("VRT_TEST_VALUE", "seven77");
        CHECK(vrt$$env_value("VRT_TEST_VALUE", out, sizeof out) == 1 && same(out, "seven77", 8),
              "a value that just fits its room: 1, the value and its NUL");
        env_set("VRT_TEST_VALUE", "eight888");
        vrt$$fill(out, '#', sizeof out);
        CHECK(vrt$$env_value("VRT_TEST_VALUE", out, sizeof out) == -1 && out[0] == 0,
              "one byte more: -1, told apart from no variable, and nothing of the value");
        env_set("VRT_TEST_VALUE", "0");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 10, &v) == 1 && v == 0, "a number: 0");
        env_set("VRT_TEST_VALUE", "1000000");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 1000000, &v) == 1 && v == 1000000, "... the largest that is allowed");
        v = 77;
        env_set("VRT_TEST_VALUE", "1000001");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 1000000, &v) == 0 && v == 77,
              "... one more: no number, and what was there is left");
        env_set("VRT_TEST_VALUE", "18446744073709551615");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 0xFFFFFFFFFFFFFFFFull, &v) == 1 && v == 0xFFFFFFFFFFFFFFFFull,
              "... the largest of 64 bits");
        v = 77;
        env_set("VRT_TEST_VALUE", "18446744073709551616");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 0xFFFFFFFFFFFFFFFFull, &v) == 0 && v == 77,
              "... one more does not wrap");
        env_set("VRT_TEST_VALUE", "007");
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 10, &v) == 1 && v == 7, "... zeros in front");
        {
            static const char *const no[] = { "", " 5", "5 ", "+5", "-5", "5x", "x", "0x10", "5.0", "1e3",
                                              "000000000000000000000005" };
            int none = 1;
            for (i = 0; i < (int) (sizeof no / sizeof no[0]); i++) {
                v = 77;
                env_set("VRT_TEST_VALUE", no[i]);
                if (vrt$$env_number("VRT_TEST_VALUE", 0xFFFFFFFFFFFFFFFFull, &v) != 0 || v != 77) none = 0;
            }
            CHECK(none, "no number: empty, a blank, a sign, a letter, a point, 24 digits - each leaves what was there");
        }
        v = 77;
        env_set("VRT_TEST_VALUE", NULL);
        CHECK(vrt$$env_number("VRT_TEST_VALUE", 10, &v) == 0 && v == 77, "no such variable: no number");
    }
    if (had) env_set("VRT_VM_CHECK", before);
}

/* ================================================================== */
/*
 * What the STR$ routines and vmsrt's own byte routines answer, case by case.
 *
 * Written when these routines were brought to one exit and to loops that
 * end by their condition (the product's README, "Coding standards", rule
 * 17): a form that reads differently has to answer the same. Planting a
 * mistake in each routine showed which answers no test asked for - the
 * order of a comparison, the place of an empty substring, a pattern with
 * something left over, a refusal with its status.
 *
 * The answers asked for are the ones of the OpenVMS RTL String Manipulation
 * (STR$) Manual, not the ones the routines happened to give: where the two
 * differed - the strings of no length in STR$FIND_FIRST_NOT_IN_SET and
 * STR$POSITION, the alternate success of a range that is none or of a
 * length that is too long, what STR$REPLACE copies for such a range, the
 * length STR$TRIM reports for a string that was cut - the routines were
 * changed. A check that follows the manual says "manual:" in its text; one
 * that pins what the manual leaves open says "VMSRT's choice".
 */
static void test_str_answers(void)
{
    static char big[40000];
    $DESCRIPTOR_D(d);
    $DESCRIPTOR(keep, "keep");
    $DESCRIPTOR(hello, "Hello");
    $DESCRIPTOR(empty, "");
    $DESCRIPTOR(abc, "abc");
    $DESCRIPTOR(abd, "abd");
    $DESCRIPTOR(ab, "ab");
    $DESCRIPTOR(ba, "ba");
    $DESCRIPTOR(a1, "a");
    $DESCRIPTOR(a_blank, "a  ");
    $DESCRIPTOR(upper, "ABC");
    $DESCRIPTOR(digits, "0123456789");
    $DESCRIPTOR(mixed, "12ab34");
    struct dsc$descriptor b40 = { 40000, DSC$K_DTYPE_T, DSC$K_CLASS_S, big };
    struct dsc$descriptor bad = { 3, DSC$K_DTYPE_T, 99, "abc" };            /* no such class */
    struct dsc$descriptor fake = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_D, "abc" }; /* class D, not STR$'s block */
    struct dsc$descriptor vsnull = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_VS, NULL };
    int from, n;
    char *was;

    printf("== STR$ and the byte routines: what they answer\n");
    for (n = 0; n < 40000; n++) big[n] = 'x';

    /* comparisons: the first place that differs decides, and it decides
     * the sign; a shorter string counts as padded with blanks */
    CHECK(str$compare(&abc, &abd) == -1 && str$compare(&abd, &abc) == 1 && str$compare(&abc, &abc) == 0,
          "COMPARE: -1, 1 and 0");
    CHECK(str$compare(&ba, &ab) == 1 && str$compare(&ab, &ba) == -1,
          "COMPARE: the first difference decides, not a later one");
    CHECK(str$compare(&a_blank, &a1) == 0 && str$compare(&a1, &a_blank) == 0 && str$compare(&ab, &a1) == 1,
          "COMPARE: the shorter string is padded with blanks");
    CHECK(str$case_blind_compare(&upper, &abd) == -1 && str$case_blind_compare(&abd, &upper) == 1 &&
          str$case_blind_compare(&upper, &abc) == 0, "CASE_BLIND_COMPARE: -1, 1 and 0");
    CHECK(vrt$$bcmp("abc", "abd", 3) == -1 && vrt$$bcmp("abd", "abc", 3) == 1 && vrt$$bcmp("abc", "abd", 2) == 0 &&
          vrt$$bcmp("ba", "ab", 2) == 1 && vrt$$bcmp("\x80", "\x7F", 1) == 1 && vrt$$bcmp("x", "y", 0) == 0,
          "vrt$$bcmp: -1, 1 and 0, by the first byte that differs, bytes unsigned");
    CHECK(vrt$$contains("hello", "") == 1 && vrt$$contains("hello", "ell") == 1 && vrt$$contains("hello", "lo") == 1 &&
          vrt$$contains("hello", "hello") == 1 && vrt$$contains("hello", "elx") == 0 &&
          vrt$$contains("hello", "hellos") == 0 && vrt$$contains("", "a") == 0 && vrt$$contains("", "") == 1,
          "vrt$$contains: at the start, in the middle, at the end, not at all, the empty string");

    /* searches */
    from = 3;
    CHECK(str$position(&hello, &empty, NULL) == 1 && str$position(&hello, &empty, &from) == 3 &&
          str$position(&abc, &abd, NULL) == 0 && str$position(&empty, &abc, NULL) == 0,
          "POSITION: the empty string is where the search begins; what is not there is 0");
    from = 10;
    CHECK(str$position(&hello, &empty, &from) == 6 && str$position(&empty, &empty, NULL) == 1 &&
          str$position(&empty, &empty, &from) == 1,
          "POSITION, manual: an empty substring is at min(start, length + 1)");
    from = 5;
    CHECK(str$position(&hello, &empty, &from) == 5, "POSITION: an empty substring at the last character is there");
    from = 6;
    CHECK(str$position(&hello, &empty, &from) == 6, "POSITION: an empty substring behind the last character is there");
    from = 3;
    CHECK(str$position(&mixed, &ab, NULL) == 3 && str$position(&mixed, &ab, &from) == 3,
          "POSITION: found from the first character on, and from the place where it is");
    from = 4;
    CHECK(str$position(&mixed, &ab, &from) == 0, "POSITION: what lies in front of the start position is not found");
    from = 0;
    CHECK(str$position(&mixed, &ab, &from) == 3, "POSITION: a start position of 0 is taken as 1 (VMSRT's choice)");
    from = -7;
    CHECK(str$position(&mixed, &ab, &from) == 3, "POSITION: a start position below 0 is taken as 1 (VMSRT's choice)");
    from = 99;
    CHECK(str$position(&mixed, &ab, &from) == 0,
          "POSITION: with a start position behind the string nothing is found (VMSRT's choice)");
    CHECK(str$find_first_not_in_set(&mixed, &digits) == 3 && str$find_first_not_in_set(&digits, &digits) == 0,
          "FIND_FIRST_NOT_IN_SET: the first character outside the set, 0 if there is none");
    CHECK(str$find_first_not_in_set(&mixed, &empty) == 0 && str$find_first_not_in_set(&empty, &digits) == 1,
          "FIND_FIRST_NOT_IN_SET, manual: 0 for a set of no characters, 1 for a string of none");
    CHECK(str$find_first_not_in_set(&empty, &empty) == 0,
          "FIND_FIRST_NOT_IN_SET: both empty is 0 (the manual does not say; the empty set is asked first)");
    CHECK(str$find_first_in_set(&mixed, &ab) == 3 && str$find_first_in_set(&digits, &ab) == 0,
          "FIND_FIRST_IN_SET: the first character of the set, 0 if there is none");
    CHECK(str$find_first_in_set(&empty, &ab) == 0 && str$find_first_in_set(&mixed, &empty) == 0,
          "FIND_FIRST_IN_SET, manual: 0 if the string or the set has no characters");

    /* patterns: all of the candidate and all of the pattern */
    CHECK(str$match_wild(&ab, &abc) == STR$_NOMATCH && str$match_wild(&abc, &ab) == STR$_NOMATCH &&
          str$match_wild(&abc, &abd) == STR$_NOMATCH && str$match_wild(&a1, &empty) == STR$_NOMATCH,
          "MATCH_WILD: pattern left over, candidate left over, a character that differs");
    {
        $DESCRIPTOR(ab_star, "ab*");
        $DESCRIPTOR(a_pct_c, "a%c");
        $DESCRIPTOR(star, "*");
        $DESCRIPTOR(star_abd, "*abd");
        $DESCRIPTOR(abcabd, "abcabd");
        $DESCRIPTOR(star_x_star, "*x*");
        CHECK(str$match_wild(&abc, &ab_star) == STR$_MATCH && str$match_wild(&ab, &ab_star) == STR$_MATCH &&
              str$match_wild(&abc, &a_pct_c) == STR$_MATCH && str$match_wild(&ab, &a_pct_c) == STR$_NOMATCH &&
              str$match_wild(&abc, &star) == STR$_MATCH && str$match_wild(&empty, &star) == STR$_MATCH &&
              str$match_wild(&empty, &empty) == STR$_MATCH,
              "MATCH_WILD: * for any run, also none; % for one character");
        CHECK(str$match_wild(&abcabd, &star_abd) == STR$_MATCH && str$match_wild(&abcabd, &star_x_star) == STR$_NOMATCH,
              "MATCH_WILD: a star is come back to; without one there is no second try");
    }

    /* upper case: a-z, and the accented letters of the DEC Multinational
     * set - not the characters between and around them */
    {
        static const unsigned char in[] = { 'a', 'z', '`', '{', 0xDF, 0xE0, 0xEF, 0xF0, 0xF1, 0xFD, 0xFE };
        static const unsigned char up[] = { 'A', 'Z', '`', '{', 0xDF, 0xC0, 0xCF, 0xF0, 0xD1, 0xDD, 0xFE };
        struct dsc$descriptor src = { sizeof in, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) in };
        CHECK(str$upcase(&d, &src) == SS$_NORMAL && d.dsc$w_length == sizeof up &&
              same(d.dsc$a_pointer, (const char *) up, sizeof up),
              "UPCASE: a-z and E0-EF, F1-FD go up by 32; what stands around them stays");
    }

    /* statuses that say something about the result */
    from = 2;
    n = -1;
    str$copy_dx(&d, &keep);
    CHECK(str$len_extr(&d, &hello, &from, &n) == STR$_NEGSTRLEN && d.dsc$w_length == 0,
          "LEN_EXTR, manual: a negative length gives the null string and STR$_NEGSTRLEN");
    {
        /* the substring routines: what the manual says of positions that
         * are outside the string and of ranges that are none */
        int a, b;
        a = 2; b = 3;
        CHECK(str$len_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 3 && same(d.dsc$a_pointer, "ell", 3),
              "LEN_EXTR: three characters from the second");
        a = 4; b = 9;
        CHECK(str$len_extr(&d, &hello, &a, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 2 &&
              same(d.dsc$a_pointer, "lo", 2), "LEN_EXTR, manual: a length too long takes what is there, STR$_ILLSTRSPE");
        a = -1; b = 3;
        CHECK(str$len_extr(&d, &hello, &a, &b) == STR$_ILLSTRPOS && d.dsc$w_length == 3 &&
              same(d.dsc$a_pointer, "Hel", 3),
              "LEN_EXTR, manual: a start below 1 is 1 - the length counts from there, STR$_ILLSTRPOS");
        a = 2; b = 0;
        CHECK(str$len_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 0,
              "LEN_EXTR: a length of 0 is the null string and SS$_NORMAL");
        a = 9; b = 2;
        CHECK(str$len_extr(&d, &hello, &a, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 0,
              "LEN_EXTR, manual: a start behind the string gives the null string (its status is VMSRT's choice)");
        a = 9; b = 0;
        CHECK(str$len_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 0,
              "LEN_EXTR: no length behind the string is the null string and SS$_NORMAL (VMSRT's choice)");
        a = -3; b = 99;
        CHECK(str$len_extr(&d, &hello, &a, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 5,
              "LEN_EXTR: a start below 1 and a length too long - STR$_ILLSTRSPE comes first (VMSRT's choice)");
        a = 1; b = 5;
        CHECK(str$len_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 5,
              "LEN_EXTR: the whole string is inside the string - SS$_NORMAL");
        CHECK(str$pos_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 5,
              "POS_EXTR: the whole string is inside the string - SS$_NORMAL");
        CHECK(str$left(&d, &hello, &b) == SS$_NORMAL && d.dsc$w_length == 5,
              "LEFT: the whole string is inside the string - SS$_NORMAL");
        a = 5; b = 1;
        CHECK(str$len_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 1 && same(d.dsc$a_pointer, "o", 1),
              "LEN_EXTR: one character, the last");
        a = 3; b = 3;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 1 && same(d.dsc$a_pointer, "l", 1),
              "POS_EXTR: start and end at the same place is one character");
        a = 0; b = 3;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == STR$_ILLSTRPOS && d.dsc$w_length == 3 &&
              same(d.dsc$a_pointer, "Hel", 3), "POS_EXTR, manual: a start below 1 is 1, STR$_ILLSTRPOS");
        a = 2; b = 4;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == SS$_NORMAL && d.dsc$w_length == 3 && same(d.dsc$a_pointer, "ell", 3),
              "POS_EXTR: from the second to the fourth character");
        a = 4; b = 2;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 0,
              "POS_EXTR, manual: an end in front of the start is STR$_ILLSTRSPE (the null string: VMSRT's choice)");
        a = 0; b = 99;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == STR$_ILLSTRPOS && d.dsc$w_length == 5,
              "POS_EXTR, manual: positions outside the string are replaced, STR$_ILLSTRPOS");
        a = 7; b = 9;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == STR$_ILLSTRPOS && d.dsc$w_length == 0,
              "POS_EXTR, manual: a start behind the string gives the null string (its status is VMSRT's choice)");
        a = 0; b = -2;
        CHECK(str$pos_extr(&d, &hello, &a, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 0,
              "POS_EXTR: a start below 1 and an end in front of it - STR$_ILLSTRSPE comes first (VMSRT's choice)");
        b = 3;
        CHECK(str$left(&d, &hello, &b) == SS$_NORMAL && d.dsc$w_length == 3 && same(d.dsc$a_pointer, "Hel", 3),
              "LEFT: up to the third character");
        b = 0;
        CHECK(str$left(&d, &hello, &b) == STR$_ILLSTRSPE && d.dsc$w_length == 0,
              "LEFT: an end in front of the first character, as in POS_EXTR - the null string, STR$_ILLSTRSPE");
        b = 9;
        CHECK(str$left(&d, &hello, &b) == STR$_ILLSTRPOS && d.dsc$w_length == 5,
              "LEFT: an end behind the string is its last character, STR$_ILLSTRPOS");
        a = 6;
        CHECK(str$right(&d, &hello, &a) == SS$_NORMAL && d.dsc$w_length == 0,
              "RIGHT, manual: a start behind the string copies the null string (its status is VMSRT's choice)");
        a = 1;
        CHECK(str$right(&d, &hello, &a) == SS$_NORMAL && d.dsc$w_length == 5,
              "RIGHT, manual: a start below 2 copies the whole string");
        a = 5;
        CHECK(str$right(&d, &hello, &a) == SS$_NORMAL && d.dsc$w_length == 1 && same(d.dsc$a_pointer, "o", 1),
              "RIGHT: from the last character on is the last character");
    }
    {
        /* into the string it comes from: the part is copied before the
         * destination is stored (the WOPI server shortens strings so) */
        $DESCRIPTOR_D(self);
        int a = 1, b = 3;
        CHECK(str$copy_dx(&self, &hello) == SS$_NORMAL && str$len_extr(&self, &self, &a, &b) == SS$_NORMAL &&
              self.dsc$w_length == 3 && same(self.dsc$a_pointer, "Hel", 3),
              "LEN_EXTR of a dynamic string into itself");
        b = 0;
        CHECK(str$len_extr(&self, &self, &a, &b) == SS$_NORMAL && self.dsc$w_length == 0 &&
              self.dsc$a_pointer == NULL,
              "LEN_EXTR, manual: a length of 0 gives the null string - also into the string itself");
        str$free1_dx(&self);
    }
    {
        /* the examples the manual prints for STR$LEFT and STR$RIGHT */
        $DESCRIPTOR(carpet, "MAGIC CARPET");
        $DESCRIPTOR(planets, "BLUE PLANETS ALWAYS HAVE PURPLE PLANTS");
        int a;
        a = 9;
        CHECK(str$left(&d, &carpet, &a) == SS$_NORMAL && d.dsc$w_length == 9 &&
              same(d.dsc$a_pointer, "MAGIC CAR", 9), "LEFT, manual's example: up to position 9 of MAGIC CARPET");
        a = 27;
        CHECK(str$right(&d, &planets, &a) == SS$_NORMAL && d.dsc$w_length == 12 &&
              same(d.dsc$a_pointer, "URPLE PLANTS", 12), "RIGHT, manual's example: from position 27 on");
    }
    {
        /* STR$REPLACE */
        $DESCRIPTOR(abcde, "ABCDE");
        $DESCRIPTOR(xyz, "XYZ");
        $DESCRIPTOR(abcd, "ABCD");
        int a, b;
        a = 2; b = 3;
        CHECK(str$replace(&d, &abcd, &a, &b, &xyz) == SS$_NORMAL && d.dsc$w_length == 5 &&
              same(d.dsc$a_pointer, "AXYZD", 5), "REPLACE, manual's example: 2 to 3 of ABCD by XYZ is AXYZD");
        a = 4; b = 2;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRSPE && d.dsc$w_length == 9 &&
              same(d.dsc$a_pointer, "ABCXYZCDE", 9),
              "REPLACE, manual: with the end in front of the start the part between is copied twice, STR$_ILLSTRSPE");
        a = 0; b = 99;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRPOS && d.dsc$w_length == 3 &&
              same(d.dsc$a_pointer, "XYZ", 3), "REPLACE, manual: positions outside the string are replaced, STR$_ILLSTRPOS");
        a = 3; b = 2;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRSPE && d.dsc$w_length == 8 &&
              same(d.dsc$a_pointer, "ABXYZCDE", 8), "REPLACE: an end right in front of the start puts the string in");
        a = 7; b = 9;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRPOS && d.dsc$w_length == 8 &&
              same(d.dsc$a_pointer, "ABCDEXYZ", 8), "REPLACE: positions behind the string put the string behind it");
        a = 9; b = 3;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRSPE && d.dsc$w_length == 10 &&
              same(d.dsc$a_pointer, "ABCDEXYZDE", 10),
              "REPLACE: a start behind the string and an end inside it - what both cover is there twice");
        a = 1; b = -4;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRSPE && d.dsc$w_length == 8 &&
              same(d.dsc$a_pointer, "XYZABCDE", 8), "REPLACE: an end below 1 keeps the whole string behind the new one");
        a = 2; b = 3;
        CHECK(str$replace(&d, &abcde, &a, &b, &empty) == SS$_NORMAL && d.dsc$w_length == 3 &&
              same(d.dsc$a_pointer, "ADE", 3), "REPLACE: by a string of no length takes the characters out");
        a = 1; b = 5;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == SS$_NORMAL && d.dsc$w_length == 3 &&
              same(d.dsc$a_pointer, "XYZ", 3), "REPLACE: the whole string, SS$_NORMAL");
        a = 5; b = 5;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == SS$_NORMAL && d.dsc$w_length == 7 &&
              same(d.dsc$a_pointer, "ABCDXYZ", 7), "REPLACE: the last character");
        a = 0; b = 2;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRPOS && d.dsc$w_length == 6 &&
              same(d.dsc$a_pointer, "XYZCDE", 6), "REPLACE, manual: a start below 1 is 1, STR$_ILLSTRPOS");
        a = 4; b = 9;
        CHECK(str$replace(&d, &abcde, &a, &b, &xyz) == STR$_ILLSTRPOS && d.dsc$w_length == 6 &&
              same(d.dsc$a_pointer, "ABCXYZ", 6), "REPLACE, manual: an end behind the string is its last character");
    }
    {
        /* STR$TRIM and the length it reports */
        $DESCRIPTOR(padded, "abcde \t ");
        char fix3[3], fix8[8];
        struct dsc$descriptor f3 = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_S, fix3 };
        struct dsc$descriptor f8 = { 8, DSC$K_DTYPE_T, DSC$K_CLASS_S, fix8 };
        unsigned short len = 99;
        CHECK(str$trim(&d, &padded, &len) == SS$_NORMAL && len == 5 && d.dsc$w_length == 5,
              "TRIM: trailing blanks and tabs go; resultant-length is what is left");
        len = 99;
        CHECK(str$trim(&f8, &padded, &len) == SS$_NORMAL && len == 5 && same(fix8, "abcde   ", 8),
              "TRIM, manual: resultant-length does not count the padding of a fixed-length string");
        len = 99;
        CHECK(str$trim(&f3, &padded, &len) == STR$_TRU && len == 3 && same(fix3, "abc", 3),
              "TRIM, manual: for a string that was cut, resultant-length is the destination's size");
    }
    str$copy_dx(&d, &keep);
    CHECK(str$concat(&d, &b40, &b40, NULL) == STR$_STRTOOLON && d.dsc$w_length == 4 && same(d.dsc$a_pointer, "keep", 4),
          "CONCAT: more than a string holds is STR$_STRTOOLON, the destination as it was");

    /* a string of the same length is written into the block that is there */
    str$copy_dx(&d, &abc);
    was = d.dsc$a_pointer;
    CHECK(str$copy_dx(&d, &abd) == SS$_NORMAL && d.dsc$a_pointer == was && d.dsc$w_length == 3 &&
          same(d.dsc$a_pointer, "abd", 3), "COPY_DX of the same length: written in place");

    /* What is no string STR$ reads ends the process (test_program_errors);
     * VRT$STR_CHECK gives the same answer as a status, and ends nothing */
    CHECK(vrt$str_check(&abc) == SS$_NORMAL && vrt$str_check(&d) == SS$_NORMAL && vrt$str_check(&empty) == SS$_NORMAL,
          "VRT$STR_CHECK: a string STR$ reads is SS$_NORMAL");
    CHECK(vrt$str_check(&bad) == STR$_ILLSTRCLA && vrt$str_check(&fake) == LIB$_BADBLOADR &&
          vrt$str_check(&vsnull) == SS$_ACCVIO && vrt$str_check(NULL) == SS$_ACCVIO,
          "VRT$STR_CHECK: what STR$ does not read is its condition - and the process goes on");
    str$free1_dx(&d);
}

static void test_str(void)
{
    char sbuf[8], ov[16];
    struct dsc$descriptor s = { sizeof sbuf, DSC$K_DTYPE_T, DSC$K_CLASS_S, sbuf };
    $DESCRIPTOR_D(d);
    $DESCRIPTOR_D(d2);
    $DESCRIPTOR(hello, "Hello");
    $DESCRIPTOR(world, ", World");
    $DESCRIPTOR(abc, "abc");
    $DESCRIPTOR(abcx, "abc  ");
    $DESCRIPTOR(vowels, "aeiou");
    $DESCRIPTOR(upv, "AEIOU");
    int pos, n;
    char star = '*';

    printf("== STR$ on descriptors\n");
    CHECK(str$copy_dx(&s, &hello) == SS$_NORMAL && same(sbuf, "Hello   ", 8),
          "COPY_DX into CLASS_S pads with blanks (MOVC5 fill)");
    CHECK(str$copy_dx(&s, &world) == SS$_NORMAL && same(sbuf, ", World ", 8), "COPY_DX again");
    {
        $DESCRIPTOR(longer, "0123456789");
        CHECK(str$copy_dx(&s, &longer) == STR$_TRU && same(sbuf, "01234567", 8),
              "CLASS_S truncation -> STR$_TRU");
    }
    CHECK(str$copy_dx(&d, &hello) == SS$_NORMAL && d.dsc$w_length == 5 &&
          same(d.dsc$a_pointer, "Hello", 5), "COPY_DX into CLASS_D allocates");
    CHECK(str$append(&d, &world) == SS$_NORMAL && d.dsc$w_length == 12 &&
          same(d.dsc$a_pointer, "Hello, World", 12), "APPEND");
    CHECK(str$concat(&d2, &hello, &world, &hello, NULL) == SS$_NORMAL &&
          d2.dsc$w_length == 17 && same(d2.dsc$a_pointer, "Hello, WorldHello", 17),
          "CONCAT (NULL-terminated list)");
    pos = str$position(&d, &world, NULL);
    CHECK(pos == 6, "POSITION");
    CHECK(str$find_first_in_set(&hello, &vowels) == 2, "FIND_FIRST_IN_SET");
    CHECK(str$translate(&d2, &hello, &upv, &vowels) == SS$_NORMAL && d2.dsc$w_length == 5 &&
          same(d2.dsc$a_pointer, "HEllO", 5), "TRANSLATE");
    CHECK(str$compare(&abc, &abcx) == 0 && str$compare_eql(&abc, &abcx) == 1,
          "COMPARE (blank padded) vs COMPARE_EQL");
    n = 70000;
    CHECK(str$dupl_char(&d2, &n, &star) == STR$_STRTOOLON, "DUPL_CHAR beyond 65535 -> STR$_STRTOOLON");
    n = 40000;
    CHECK(str$dupl_char(&d2, &n, &star) == SS$_NORMAL && d2.dsc$w_length == 40000 &&
          all_bytes(d2.dsc$a_pointer, '*', 40000), "DUPL_CHAR 40000");

    /* source and destination in the same storage */
    n = 7;
    CHECK(str$right(&d, &d, &n) == SS$_NORMAL && d.dsc$w_length == 6 &&
          same(d.dsc$a_pointer, " World", 6),
          "RIGHT of a dynamic string into itself (SS$_NORMAL, not STR$_ILLSTRPOS)");
    n = 0;
    CHECK(str$right(&d2, &hello, &n) == STR$_ILLSTRPOS && d2.dsc$w_length == 5,
          "RIGHT with start position 0 -> STR$_ILLSTRPOS, whole string");
    {
        struct dsc$descriptor lo = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_S, ov };
        struct dsc$descriptor hi = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_S, ov + 3 };
        ref_copy((unsigned char *) ov, (const unsigned char *) "abcdefghijklmnop", 16);
        CHECK(str$copy_dx(&lo, &hi) == SS$_NORMAL && same(ov, "defghijklmklmnop", 16),
              "COPY_DX, overlapping S descriptors, destination below source");
        ref_copy((unsigned char *) ov, (const unsigned char *) "abcdefghijklmnop", 16);
        CHECK(str$copy_dx(&hi, &lo) == SS$_NORMAL && same(ov, "abcabcdefghijnop", 16),
              "COPY_DX, overlapping S descriptors, destination inside source");
    }
    {
        /* A varying string (class VS) at an odd address - where a VARYING
         * field stands that follows a one-byte field of a record. Its
         * current length is a word, and STR$ reads and writes it as its
         * two bytes (str.c, vs_curlen): never through a pointer to the
         * structure, which would be a word access at an address that is
         * not a word's.
         *
         * The checks here pin down what a program that declared the string
         * relies on: the word in this machine's byte order at the string's
         * address, the text behind it, nothing touched in front of the
         * string or behind its maximum. They cannot tell a word access from
         * two byte accesses - on x86-64 both give the same bytes. That is
         * told by the sanitizer build of this test (Makefile, TESTFLAGS),
         * which ends the test at a load or store through a misaligned
         * pointer. */
        union { unsigned short even; char b[16]; } rec;   /* b even, so b + 1 is odd */
        struct dsc$descriptor vs = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_VS, rec.b + 1 };
        unsigned short cur = 0, len = 0;
        char *ptr = NULL;
        unsigned int st;
        for (n = 0; n < 16; n++) rec.b[n] = '#';
        st = str$copy_dx(&vs, &hello);
        ref_copy((unsigned char *) &cur, (const unsigned char *) rec.b + 1, sizeof cur);
        CHECK(st == SS$_NORMAL && cur == 5 && same(rec.b + 3, "Hello", 5) &&
              rec.b[0] == '#' && all_bytes(rec.b + 8, '#', 8),
              "COPY_DX into a varying string at an odd address");
        st = str$append(&vs, &world);
        ref_copy((unsigned char *) &cur, (const unsigned char *) rec.b + 1, sizeof cur);
        CHECK(st == STR$_TRU && cur == 10 && same(rec.b + 3, "Hello, Wor", 10) &&
              rec.b[0] == '#' && all_bytes(rec.b + 13, '#', 3),
              "APPEND to it: cut at its maximum, nothing written behind");
        CHECK(str$analyze_sdesc(&vs, &len, &ptr) == SS$_NORMAL && len == 10 && ptr == rec.b + 3,
              "ANALYZE_SDESC of it: the current length, the text behind the word");
        /* (A current length beyond the maximum, read, is a program error
         * now - the manual: it must not exceed it - and ends the process:
         * test_program_errors. The first COPY_DX above wrote into a record
         * of '#', a current length of 0x2323: a destination's is written,
         * not read.) */
    }
    str$free1_dx(&d);
    str$free1_dx(&d2);
    CHECK(d.dsc$a_pointer == NULL && d.dsc$w_length == 0, "FREE1_DX");
}

/* ================================================================== */
/* Several threads at once: the first STR$ call of the process creates the
 * string zone (one-time initialisation), and all threads then share zones
 * that are protected by the platform mutex. */
#define NTHREADS 6
#define ROUNDS   2000

static unsigned int g_shared_zone;
static int g_thread_bad;

static void worker_body(int id)
{
    $DESCRIPTOR_D(d);
    $DESCRIPTOR(piece, "VMSRT-");
    int i, n;
    void *b;
    for (i = 0; i < ROUNDS; i++) {
        if ((str$append(&d, &piece) & 1u) == 0) { g_thread_bad = 1; break; }   /* low bit: success */
        if (d.dsc$w_length > 600) str$free1_dx(&d);
        n = 16 + (i * 37 + id) % 900;
        if (lib$get_vm(&n, &b, &g_shared_zone) != SS$_NORMAL) { g_thread_bad = 1; break; }
        vrt$$fill(b, (unsigned char) id, (size_t) n);
        if (!all_bytes(b, (unsigned char) id, (size_t) n)) g_thread_bad = 1;
        lib$free_vm(&n, &b, &g_shared_zone);
    }
    str$free1_dx(&d);
}

#ifdef _WIN32
static DWORD WINAPI worker(LPVOID arg) { worker_body((int) (intptr_t) arg); return 0; }
#else
static void *worker(void *arg) { worker_body((int) (intptr_t) arg); return NULL; }
#endif

static void test_threads(void)
{
    int alg = LIB$K_VM_FIRST_FIT, i, started = 0;
    printf("== threads (one-time init, zone locking)\n");
    lib$create_vm_zone(&g_shared_zone, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                       NULL, NULL, NULL);
    {
#ifdef _WIN32
        HANDLE t[NTHREADS];
        for (i = 0; i < NTHREADS; i++) {
            t[i] = CreateThread(NULL, 0, worker, (LPVOID) (intptr_t) (i + 1), 0, NULL);
            if (t[i]) started++;
        }
        for (i = 0; i < NTHREADS; i++)
            if (t[i]) {
                WaitForSingleObject(t[i], INFINITE);
                CloseHandle(t[i]);
            }
#else
        pthread_t t[NTHREADS];
        int ok[NTHREADS];
        for (i = 0; i < NTHREADS; i++) {
            ok[i] = pthread_create(&t[i], NULL, worker, (void *) (intptr_t) (i + 1)) == 0;
            started += ok[i];
        }
        for (i = 0; i < NTHREADS; i++)
            if (ok[i]) pthread_join(t[i], NULL);
#endif
    }
    CHECK(started == NTHREADS && !g_thread_bad, "6 threads x 2000 rounds of STR$ and LIB$GET_VM");
    CHECK(lib$verify_vm_zone(&g_shared_zone) == SS$_NORMAL, "shared zone consistent afterwards");
    {
        uint64_t mapped, inuse, blocks;
        vrt$zone_stats(&g_shared_zone, &mapped, &inuse, &blocks);
        CHECK(blocks == 0 && inuse == 0, "every block of every thread was freed");
    }
    CHECK(lib$delete_vm_zone(&g_shared_zone) == SS$_NORMAL, "delete shared zone");
}

/* the program's own path, for the children of the guard test on Windows */
#if defined(_WIN32) && !defined(VRT_WINSIM)
#define MAX_SELF MAX_PATH
#else
#define MAX_SELF 1
#endif

/* ================================================================== */
/* The guard pages. Every mapping of VMSRT is followed by a page that
 * allows no access, so a write (or read) running past the end of a
 * mapping faults in the MMU at the first byte behind it - and is an
 * ordinary segmentation fault: nothing in VMSRT catches it, the process
 * ends as with any other. A probe therefore runs in a child process:
 * fork, or on Windows this program started again with --guard-probe N.
 * The child takes where the guard must begin from the system's view of
 * its memory (/proc/self/maps, VirtualQuery), not from VMSRT, and runs
 * byte by byte from the start of a block towards it. Its fault hook does
 * not handle the fault: it compares it with that address and lets it go
 * on - on Linux SA_RESETHAND has put the default action back, so the
 * instruction faults again and the kernel ends the child with SIGSEGV;
 * on Windows EXCEPTION_CONTINUE_SEARCH leaves it unhandled, and the
 * process ends with STATUS_ACCESS_VIOLATION. Only a fault somewhere else
 * ends the child with an exit code that says what went wrong. The parent
 * wants exactly the ordinary end of a segmentation fault.
 *
 * probe 0: a block of a zone, written past the end of its area;
 * probe 1: the same, read; probe 2: LIB$GET_VM_PAGE pages, written past
 * the pagelets asked for (and the rest of the page); probe 3: a
 * LIB$MOVC5_64 fill that is one byte too long for a zone's area; probe 4:
 * a LIB$MOVC5_64 move whose source is. In a build with the processor's
 * block instructions it is REP STOSB and REP MOVSB that run into the
 * guard: the fault must be the same one, at the same byte. */
#define PROBES 5
static volatile unsigned char *volatile g_probe_at;   /* where it must fault */
static volatile int g_probe_write;                     /* 1 write, 0 read     */
static volatile unsigned char g_probe_sink;

/* the end of the run of pages that holds p, as the system has it */
static unsigned char *region_end(const void *p)
{
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery(p, &mi, sizeof mi) != sizeof mi || mi.State != MEM_COMMIT) return NULL;
    return (unsigned char *) mi.BaseAddress + mi.RegionSize;
#else
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    unsigned long lo, hi, a = (unsigned long) (uintptr_t) p;
    unsigned char *end = NULL;
    if (!f) return NULL;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) {
            end = (unsigned char *) (uintptr_t) hi;
            break;
        }
    fclose(f);
    return end;
#endif
}

#ifdef PROBE_FORK
static void probe_hook(int sig, siginfo_t *si, void *uc)
{
    (void) uc;
    if (sig != SIGSEGV || !si || si->si_addr != (void *) g_probe_at) _exit(84);
    /* a page that is mapped but allows no access - not a hole in the
     * address space (SEGV_MAPERR) */
    if (si->si_code != SEGV_ACCERR) _exit(85);
    /* returning is not handling it: the action is the default again */
}
#else
static LONG WINAPI probe_hook(EXCEPTION_POINTERS *e)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    if (r->NumberParameters < 2 || r->ExceptionInformation[1] != (ULONG_PTR) g_probe_at)
        TerminateProcess(GetCurrentProcess(), 84);
    /* ExceptionInformation[0]: 0 a read, 1 a write */
    if (r->ExceptionInformation[0] != (ULONG_PTR) (g_probe_write ? 1 : 0))
        TerminateProcess(GetCurrentProcess(), 86);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

/* the child: returns only if something went wrong before the fault */
static int guard_probe(int k)
{
    unsigned char *p = NULL;
    volatile unsigned char *q;
    if (k == 2) {
        unsigned int pagelets = 3;                       /* 1536 bytes */
        if (lib$get_vm_page(&pagelets, &p) != SS$_NORMAL) return 81;
    } else {
        unsigned int zid, ext = 16;
        int alg = LIB$K_VM_FIRST_FIT, n = 100;
        if (lib$create_vm_zone(&zid, &alg, NULL, NULL, &ext, NULL, NULL, NULL, NULL, NULL,
                               NULL, NULL, NULL) != SS$_NORMAL ||
            lib$get_vm(&n, &p, &zid) != SS$_NORMAL)
            return 81;
    }
    g_probe_at = region_end(p);
    if (!g_probe_at) return 82;
    g_probe_write = k != 1 && k != 4;
#ifdef PROBE_FORK
    {
        struct sigaction sa;
        vrt$$fill(&sa, 0, sizeof sa);
        sa.sa_sigaction = probe_hook;
        sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGSEGV, &sa, NULL) != 0) return 83;
    }
#else
    /* no Windows Error Reporting window for a test that crashes on purpose */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!AddVectoredExceptionHandler(1, probe_hook)) return 83;
#endif
    if (k >= 3) {
        /* from the block up to the guard and one byte into it, in one
         * LIB$MOVC5_64 call: the destination of a fill (3), the source of
         * a move to memory that has room for all of it (4) */
        const uint64_t len = (uint64_t) (g_probe_at - p) + 1;
        struct dsc64$descriptor s, d;
        const char fill = 0x5A;
        unsigned char *room = (unsigned char *) malloc((size_t) len);
        if (!room) return 81;
        if (k == 3) lib$movc5_64(d64(&s, NULL, 0), &fill, d64(&d, p, len));
        else lib$movc5_64(d64(&s, p, len), &fill, d64(&d, room, len));
    } else {
        /* through every byte up to the guard - all of them writable - and
         * into its first one */
        for (q = p; q <= g_probe_at; q++) {
            if (g_probe_write) *q = 0x5A;
            else g_probe_sink = *q;
        }
    }
    return 87;                                           /* no fault at all */
}

/* runs probe k in a child; 1 if the child ended by a segmentation fault */
static int run_probe(int k, char *self)
{
#ifdef PROBE_FORK
    int status = 0;
    pid_t pid;
    (void) self;
    fflush(stdout);
    pid = fork();
    if (pid == 0) _exit(guard_probe(k));
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    if (WIFEXITED(status)) printf("       (the child exited with %d)\n", WEXITSTATUS(status));
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
#else
    char cmd[MAX_PATH + 64];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 0;
    if (snprintf(cmd, sizeof cmd, "\"%s\" --guard-probe %d", self, k) >= (int) sizeof cmd) return 0;
    vrt$$fill(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(self, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code != (DWORD) EXCEPTION_ACCESS_VIOLATION) printf("       (the child ended with 0x%lx)\n", (unsigned long) code);
    return code == (DWORD) EXCEPTION_ACCESS_VIOLATION;
#endif
}

/* Moves and fills whose last byte is the last one in front of a guard
 * page. However many bytes a routine moves in one step, nothing behind a
 * range may be read or written; one byte too far is a fault here, and the
 * test ends as a process of the product would. Each case also checks the
 * destination against bytes worked out as MOVC5 is defined. */
static int fenced(unsigned char *dst, size_t dl, const unsigned char *src, size_t sl, unsigned char fill)
{
    const size_t m = sl < dl ? sl : dl;
    unsigned char *tmp = (unsigned char *) malloc(m + 1), *want = (unsigned char *) malloc(dl + 1);
    struct dsc64$descriptor s, d;
    const char f = (char) fill;
    size_t k;
    int ok = 0;
    if (tmp && want) {
        ref_copy(tmp, src, m);
        ref_copy(want, tmp, m);
        for (k = m; k < dl; k++) want[k] = fill;
        ok = lib$movc5_64(d64(&s, src, sl), &f, d64(&d, dst, dl)) == SS$_NORMAL && same(dst, want, dl);
    }
    free(tmp);
    free(want);
    return ok;
}

static void test_movc_fence(void)
{
    static const size_t lens[] = { 1, 2, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257, 1000,
                                   4096, 5000 };
    unsigned int pagelets = 24;                          /* 12288 bytes each */
    unsigned char *a = NULL, *b = NULL, *ea, *eb;
    int i, bad = 0;

    printf("== LIB$MOVC5_64 in front of a guard page\n");
    if (lib$get_vm_page(&pagelets, &a) != SS$_NORMAL || lib$get_vm_page(&pagelets, &b) != SS$_NORMAL ||
        (ea = region_end(a)) == NULL || (eb = region_end(b)) == NULL || ea < a + 12288 || eb < b + 12288) {
        CHECK(0, "two runs of pages, each with its guard behind it");
    } else {
        pattern(a, 12288, 21);
        pattern(b, 12288, 22);
        for (i = 0; i < (int) (sizeof lens / sizeof lens[0]); i++) {
            const size_t n = lens[i];
            /* source and destination both end at their guard */
            if (!fenced(eb - n, n, ea - n, n, 0)) bad++;
            /* the fill behind a move ends at the guard; a fill alone does */
            if (!fenced(eb - n - 40, n + 40, ea - n, n, '+')) bad++;
            if (!fenced(eb - n, n, NULL, 0, '-')) bad++;
            /* within one run of pages: moved up by 3 bytes to end at the
             * guard (the highest byte first, the first byte moved is the
             * last one in front of it), and moved down by 3 and by 100
             * with the source ending there */
            if (!fenced(ea - n, n, ea - n - 3, n, 0)) bad++;
            if (!fenced(ea - n - 3, n, ea - n, n, 0)) bad++;
            if (!fenced(ea - n - 100, n, ea - n, n, 0)) bad++;
        }
        CHECK(bad == 0, "moves and fills of 1 to 5000 bytes that end at the last byte in front of a guard page");
    }
    if (a) lib$free_vm_page(&pagelets, &a);
    if (b) lib$free_vm_page(&pagelets, &b);
}

static void test_guard(char *self)
{
    static const char *const what[PROBES] = {
        ("a write past a zone's area faults at the first byte of its guard page - a protection fault, the "
         "process ends with SIGSEGV / an access violation, nothing catches it"),
        "a read past a zone's area faults there as well: the guard allows no access, not just no writes",
        "a write past the pages of LIB$GET_VM_PAGE faults at their guard page",
        "a LIB$MOVC5_64 fill one byte too long for a zone's area faults at the first byte of its guard page",
        "a LIB$MOVC5_64 move whose source runs one byte past a zone's area faults there, reading"
    };
    int k;
    printf("== guard pages (child processes that fault)\n");
    for (k = 0; k < PROBES; k++) CHECK(run_probe(k, self), what[k]);
}

/* ================================================================== */
/*
 * Program errors: a descriptor that is no string or array the routine
 * takes, a required argument that is missing. They are not answered with a
 * status - they end the process with a report (vrt$routines.h, "program
 * errors"): a first line in the form of an OpenVMS message, the fields of
 * the descriptor, the call stack. Each case runs in a child whose standard
 * error goes into a pipe; it must end by SIGABRT (the POSIX end, and the
 * emulated RaiseFailFastException), and its report must say what is
 * expected. On Windows itself the cases are not run: the child of a
 * fail-fast ends in Windows Error Reporting, whose report this test cannot
 * read - the emulated Windows build runs them on Linux.
 */
#ifdef PROBE_FORK
static int g_case;

static void report_twice(const struct dsc$descriptor *first, const void *d, int bits)
{
    /* a handler that writes the first line and comes back: VMSRT must end
     * the process all the same, and must not write its own report too */
    fprintf(stderr, "HANDLER:%.*s|%d|%s\n", (int) first->dsc$w_length, first->dsc$a_pointer, bits,
            d ? "descriptor" : "none");
}

/* the child: one program error, chosen by g_case; returns only if the
 * process was not ended */
static void program_error(void)
{
    static char body[16] = { 12, 0, 'a', 'b', 'c' };          /* a varying string: current length 12 */
    $DESCRIPTOR_D(d);
    $DESCRIPTOR(abc, "abc");
    $DESCRIPTOR(hello, "Hello");
    struct dsc$descriptor bad = { 3, DSC$K_DTYPE_T, 99, "abc" };
    struct dsc$descriptor fake = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_D, "abc" };
    struct dsc$descriptor vsnull = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_VS, NULL };
    struct dsc$descriptor vslong = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_VS, body };
    struct dsc$descriptor bytes = { 3, DSC$K_DTYPE_BU, DSC$K_CLASS_S, "abc" };
    struct dsc$descriptor nullptr3 = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_S, NULL };
    struct dsc$descriptor_a arr;
    struct dsc64$descriptor s64, d64d;
    char room[8];
    unsigned short n16 = 0;
    char *p16 = NULL;
    int end = 3;
    const char fill = ' ';
    vrt$$fill(&arr, 0, sizeof arr);
    arr.dsc$w_length = 1;
    arr.dsc$b_dtype = DSC$K_DTYPE_T;
    arr.dsc$b_class = DSC$K_CLASS_A;
    arr.dsc$b_dimct = 1;
    arr.dsc$l_arsize = sizeof room;
    arr.dsc$a_pointer = room;
    switch (g_case) {
    case 0:  str$copy_dx(&d, &bad); break;
    case 1:  str$copy_dx(&bad, &abc); break;
    case 2:  str$copy_dx(&d, &fake); break;
    case 3:  str$copy_dx(&d, &vsnull); break;
    case 4:  str$copy_dx(&d, &vslong); break;
    case 5:  str$copy_dx(&d, &bytes); break;
    case 6:  str$copy_dx(&d, &nullptr3); break;
    case 7:  arr.dsc$b_class = DSC$K_CLASS_NCA; str$copy_dx(&d, (struct dsc$descriptor *) &arr); break;
    case 8:  str$copy_dx((struct dsc$descriptor *) &arr, &abc); break;
    case 9:  arr.dsc$w_length = 2; str$copy_dx(&d, (struct dsc$descriptor *) &arr); break;
    case 10: str$left(&d, &hello, NULL); break;
    case 11: str$copy_dx(&d, &hello); d.dsc$w_length = 3; str$free1_dx(&d); break;
    case 12: str$get1_dx(&n16, &abc); break;
    case 13: str$trim(&bad, &hello, &n16); break;
    case 14: d64(&s64, "abc", 3)->dsc64$l_mbmo = 0; str$analyze_sdesc_64(&s64, NULL, NULL, NULL); break;
    case 15: str$analyze_sdesc(&bad, &n16, &p16); break;
    case 16: d64(&d64d, room, 3)->dsc64$w_mbo = 3; lib$movc5_64(d64(&s64, "xyz", 3), &fill, &d64d); break;
    case 17: lib$movc5_64(d64(&s64, NULL, 3), &fill, d64(&d64d, room, 3)); break;
    case 18: lib$movc5_64(d64(&s64, "0123", UINT64_MAX), &fill, d64(&d64d, room, 4)); break;
    case 19: lib$movc5_64(d64(&s64, "xyz", 3), &fill, d64(&d64d, (void *) (UINTPTR_MAX - 7), 16)); break;
    case 20: vrt$set_fatal_handler(report_twice); str$compare(&abc, &bad); break;
    case 21: vrt$array_count(&abc, NULL); break;
    case 22: str$concat(&d, NULL); break;
    case 24: {
        /* with multipliers, so that the array check lets it through to the
         * test of where its data are (a bit field: the byte with the mask) */
        unsigned char fl = DSC$M_FL_COEFF;
        vrt$$move(&arr.dsc$b_aflags, &fl, 1);
        vrt$array_free(NULL, &arr);
        break;
    }
    case 23: str$replace(&d, &hello, &end, NULL, &abc); break;
    case 25: {
        struct dsc$descriptor dnull = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_D, NULL };
        str$copy_dx(&d, &dnull);
        break;
    }
    case 26: {
        uint64_t count = 0;
        arr.dsc$b_dimct = 0;
        vrt$array_count(&arr, &count);
        break;
    }
    default: break;
    }
}

/* runs case k in a child; 1 if it ended by SIGABRT. Its standard error -
 * the report - is in report. */
static int ends_with_report(int k, char *report, size_t room)
{
    int fds[2], status = 0;
    size_t n = 0;
    ssize_t got = 1;
    pid_t pid;
    report[0] = 0;
    if (pipe(fds) != 0) return 0;
    pid = fork();
    if (pid == 0) {
        /* no core file for an end that is the test's own */
        struct rlimit none;
        none.rlim_cur = 0;
        none.rlim_max = 0;
        setrlimit(RLIMIT_CORE, &none);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        g_case = k;
        program_error();
        _exit(0);                                          /* it went on: the test fails */
    }
    close(fds[1]);
    while (got > 0 && n + 1 < room) {
        got = read(fds[0], report + n, room - 1 - n);
        if (got > 0) n += (size_t) got;
    }
    report[n] = 0;
    close(fds[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

/* the report holds each of the texts of want (a list ended by NULL) */
static int says(const char *report, const char *const *want)
{
    int all = 1;
    while (*want && all) all = vrt$$contains(report, *want++);
    return all;
}
#endif

/* the call stack in the default report: Linux its frames; the Windows
 * code (emulated) leaves it to the crash dump and says so */
#ifdef _WIN32
#define K_STACK "-VRT-I-STACK, the call stack is in the crash dump of Windows Error Reporting"
#else
#define K_STACK "-VRT-I-FRAME, #0 "
#endif

static void test_program_errors(void)
{
#ifdef PROBE_FORK
    static const struct {
        const char *what;
        const char *want[4];
    } k_cases[] = {
        { "a class STR$ does not know, as the source",
          { "%STR-F-ILLSTRCLA, illegal string class - STR$COPY_DX: the class is no string class",
            "-VRT-I-FIELDS, length 3, dtype 14, class 99, pointer 0x", K_STACK, NULL } },
        { "a class STR$ does not know, as the destination",
          { "%STR-F-ILLSTRCLA, illegal string class - STR$COPY_DX: the class is no string class", NULL } },
        { "a dynamic string whose pointer is no block of STR$'s",
          { "%LIB-F-BADBLOADR, bad block address - STR$COPY_DX: a dynamic string whose pointer is no block", NULL } },
        { "a varying string without its length word",
          { "%SYSTEM-F-ACCVIO, access violation - STR$COPY_DX: a varying string without its length word", NULL } },
        { "a varying string whose current length is above its maximum (the manual: must not exceed it)",
          { "%LIB-F-INVSTRDES, invalid string descriptor - STR$COPY_DX: a varying string whose current length is above",
            NULL } },
        { "a data type that is not text",
          { "%LIB-F-INVSTRDES, invalid string descriptor - STR$COPY_DX: the data type is not text", "dtype 2,", NULL } },
        { "a length without a pointer",
          { "%SYSTEM-F-ACCVIO, access violation - STR$COPY_DX: a length without a pointer", NULL } },
        { "class NCA: a string class of OpenVMS that VMSRT does not read yet - said so",
          { "%SYSTEM-F-UNSUPPORTED, unsupported operation or function - STR$COPY_DX: class NCA", NULL } },
        { "an array as the destination: not written yet - said so",
          { "%SYSTEM-F-UNSUPPORTED", "STR$COPY_DX: an array as the destination", NULL } },
        { "an array with elements of two bytes as a string",
          { "%LIB-F-INVSTRDES", "one dimension and elements of one byte", NULL } },
        { "a required argument that is missing (the manual signals STR$_WRONUMARG)",
          { "%STR-F-WRONUMARG, wrong number of arguments - STR$LEFT: the end position is missing", NULL } },
        { "STR$FREE1_DX of a dynamic string whose length is not its block's",
          { "%LIB-F-BADBLOSIZ, bad block size - STR$FREE1_DX: a dynamic string whose length is not the size", NULL } },
        { "STR$GET1_DX of a string that is not dynamic",
          { "%STR-F-ILLSTRCLA", "STR$GET1_DX: not a dynamic string (class D)", NULL } },
        { "STR$TRIM into a destination that is no string",
          { "%STR-F-ILLSTRCLA", "STR$TRIM: the class is no string class", NULL } },
        { "STR$ANALYZE_SDESC_64 of memory without the 64-bit marks",
          { "%LIB-F-INVSTRDES", "STR$ANALYZE_SDESC_64: no 64-bit descriptor",
            "-VRT-I-FIELDS, a 64-bit descriptor: mbo 1, mbmo 0x0,", NULL } },
        { "STR$ANALYZE_SDESC of a class STR$ does not know (it answered with a status before)",
          { "%STR-F-ILLSTRCLA", "STR$ANALYZE_SDESC: the class is no string class", NULL } },
        { "LIB$MOVC5_64: a destination without the 64-bit marks",
          { "%LIB-F-INVSTRDES, invalid string descriptor - LIB$MOVC5_64: no 64-bit string descriptor", NULL } },
        { "LIB$MOVC5_64: a source with a length and no pointer",
          { "%SYSTEM-F-ACCVIO", "LIB$MOVC5_64: a length without a pointer", NULL } },
        { "LIB$MOVC5_64: a source longer than the address space (it was cut before)",
          { "%SYSTEM-F-ACCVIO", "LIB$MOVC5_64: a string that would reach past the end of the address space", NULL } },
        { "LIB$MOVC5_64: a destination that wraps past the top",
          { "%SYSTEM-F-ACCVIO", "LIB$MOVC5_64: a string that would reach past", NULL } },
        { "a handler of the program gets the first line and the descriptor; it came back - the process ends anyway, "
          "and VMSRT writes no report of its own",
          { "HANDLER:%STR-F-ILLSTRCLA, illegal string class - STR$COMPARE: the class is no string class|32|descriptor",
            NULL } },
        { "VRT$ARRAY_COUNT of a descriptor that is no array",
          { "%SYSTEM-F-BADPARAM, bad parameter value - VRT$ARRAY_COUNT: the class is no array class", NULL } },
        { "STR$CONCAT without a source",
          { "%STR-F-WRONUMARG", "STR$CONCAT: the destination is missing, or the first source", NULL } },
        { "STR$REPLACE without an end position",
          { "%STR-F-WRONUMARG", "STR$REPLACE: the start or the end position is missing", NULL } },
        { "VRT$ARRAY_FREE of an array that VRT$ARRAY_ALLOC did not make (it answered LIB$_BADBLOADR before)",
          { "%LIB-F-BADBLOADR, bad block address - VRT$ARRAY_FREE: an array that VRT$ARRAY_ALLOC did not make", NULL } },
        { "a dynamic string with a length and no pointer (it was read as the empty string)",
          { "%SYSTEM-F-ACCVIO, access violation - STR$COPY_DX: a length without a pointer", "class 2", NULL } },
        { "an array descriptor of no dimensions",
          { "%SYSTEM-F-BADPARAM, bad parameter value - VRT$ARRAY_COUNT: the number of dimensions is not 1 to 255",
            NULL } },
    };
    char report[8192], text[300];
    size_t k;
    printf("== program errors end the process, with a report\n");
    for (k = 0; k < sizeof k_cases / sizeof k_cases[0]; k++) {
        int ended = ends_with_report((int) k, report, sizeof report);
        int ok = ended && says(report, k_cases[k].want);
        snprintf(text, sizeof text, "%s", k_cases[k].what);
        CHECK(ok, text);
        if (!ok) printf("       (%s; the report: %.300s)\n", ended ? "it ended by SIGABRT" : "it did not end by SIGABRT",
                        report);
    }
    ends_with_report(20, report, sizeof report);
    CHECK(!vrt$$contains(report, "-VRT-I-"), "with a handler set, the default report is not written");
    ends_with_report(10, report, sizeof report);
    CHECK(!vrt$$contains(report, "-VRT-I-FIELDS"), "a missing argument has no descriptor to show");
#else
    printf("== program errors end the process, with a report\n");
    printf("  (not run on Windows itself: the emulated Windows build runs them on Linux)\n");
#endif
}

int main(int argc, char **argv)
{
    char self[MAX_SELF];
    /* a child of test_guard (Windows): run the one probe, nothing else */
    if (argc == 3 && same(argv[1], "--guard-probe", 14) && argv[2][0] >= '0' && argv[2][0] < '0' + PROBES)
        return guard_probe(argv[2][0] - '0');
#if defined(_WIN32) && !defined(VRT_WINSIM)
    if (!GetModuleFileNameA(NULL, self, sizeof self) || GetLastError() == ERROR_INSUFFICIENT_BUFFER) self[0] = 0;
#else
    self[0] = 0;
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef VRT_WINSIM
    printf("(Windows code paths, Win32 emulated by test/winsim)\n");
#endif
    test_threads();             /* first: so STR$ initialises under contention */
    test_movc();
    test_movc5_64();
    test_movc_ways();
    test_move_big();
    test_zones();
    test_zone_lists();
    test_array_dimensions();
    test_lines();
    test_str();
    test_str_answers();
    test_program_errors();
    test_movc_fence();
    test_guard(self);
#ifdef VRT_WINSIM
    printf("== Win32 usage\n");
    CHECK(winsim_errors() == 0, "no Win32 call broke a documented rule");
#endif
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
