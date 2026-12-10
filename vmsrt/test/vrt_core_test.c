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

/* internal helpers under test (src/vrt_int.h) */
void vrt$$move(void *dst, const void *src, size_t n);
void vrt$$fill(void *dst, unsigned char c, size_t n);
int vrt$$movc_asm(void);

#ifdef VRT_WINSIM
int winsim_errors(void);
int winsim_reservations(void);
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
    pattern(a, sizeof a, 5);
    pattern(c, sizeof c, 5);
    d.dsc64$w_mbo = 3;
    CHECK(lib$movc5_64(&s, &fill, &d) == LIB$_INVSTRDES && same(a, c, sizeof a),
          "MOVC5_64 destination without the 64-bit marks -> LIB$_INVSTRDES, nothing written");
    d64(&d, a, 3);
    s.dsc64$l_mbmo = 0;
    CHECK(lib$movc5_64(&s, &fill, &d) == LIB$_INVSTRDES, "MOVC5_64 source without the 64-bit marks -> LIB$_INVSTRDES");
    d64(&s, "xyz", 3);
    d.dsc64$b_class = DSC$K_CLASS_D;
    CHECK(lib$movc5_64(&s, &fill, &d) == LIB$_INVSTRDES && same(a, c, sizeof a),
          "MOVC5_64 class D (no 64-bit dynamic strings) -> LIB$_INVSTRDES");
    d.dsc64$b_class = DSC$K_CLASS_Z;
    CHECK(lib$movc5_64(&s, &fill, &d) == SS$_NORMAL && same(a, "xyz", 3), "MOVC5_64 class Z is read");
    pattern(a, sizeof a, 5);
    CHECK(lib$movc5_64(d64(&s, NULL, 3), &fill, d64(&d, a, 3)) == SS$_ACCVIO, "MOVC5_64 NULL source with length -> SS$_ACCVIO");
    CHECK(lib$movc5_64(d64(&s, "xyz", 3), &fill, d64(&d, NULL, 3)) == SS$_ACCVIO, "MOVC5_64 NULL destination -> SS$_ACCVIO");

    /* ranges past the end of the address space are refused before
     * anything is written (the addresses near the top are never touched:
     * the routine compares them, it does not use them) */
    CHECK(lib$movc5_64(d64(&s, "xyz", 3), &fill, d64(&d, a, UINT64_MAX)) == SS$_ACCVIO && same(a, c, sizeof a),
          "MOVC5_64 destination length beyond the address space -> SS$_ACCVIO, nothing written");
    CHECK(lib$movc5_64(d64(&s, "xyz", 3), &fill, d64(&d, (void *) (UINTPTR_MAX - 7), 16)) == SS$_ACCVIO,
          "MOVC5_64 destination wrapping past the top -> SS$_ACCVIO");
    CHECK(lib$movc5_64(d64(&s, (const void *) (UINTPTR_MAX - 3), 16), &fill, d64(&d, a, 16)) == SS$_ACCVIO &&
          same(a, c, sizeof a), "MOVC5_64 source wrapping past the top -> SS$_ACCVIO, nothing written");
    CHECK(lib$movc5_64(d64(&s, "0123", UINT64_MAX), &fill, d64(&d, a, 4)) == SS$_NORMAL && same(a, "0123", 4) &&
          same(a + 4, c + 4, 60), "MOVC5_64 a source longer than the address space is cut to the destination, as MOVC5 cuts");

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
        /* larger than one MOVC piece: fills are split into 65535-byte calls */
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
    test_str();
    test_movc_fence();
    test_guard(self);
#ifdef VRT_WINSIM
    printf("== Win32 usage\n");
    CHECK(winsim_errors() == 0, "no Win32 call broke a documented rule");
#endif
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
