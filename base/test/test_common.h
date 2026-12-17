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
 * test_common.h - what the test programs of the base library's
 * cryptography share (crypto_test.c, pqc_test.c): counting the checks,
 * hex, the deterministic piece lengths of split feeds, a program error
 * run in a child that must die of it, and the look at the crypto zone at
 * the end. Test code: it may use the C library for its own bookkeeping.
 * Each program includes it once and sets g_prog to its name.
 */
#ifndef BASE_TEST_COMMON_H
#define BASE_TEST_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>

#include "cr.h"

static const char *g_prog = "test";

/* a C block as the descriptor the routines take - tests only (product code
 * builds views with dsc_view / dsc64_view, which check their arguments) */
#define T64(p, n) (&(struct dsc64$descriptor){ 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, (uint64_t) (n), (char *) (p) })
#define T32(p, n) (&(struct dsc$descriptor){ (unsigned short) (n), DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (p) })

static int g_fail, g_pass;

static inline void ok_st(const char *what, unsigned int st)
{
    if (!$VMS_STATUS_SUCCESS(st)) {
        fprintf(stderr, "%s: %s: status %%X%08X\n", g_prog, what, st);
        exit(2);
    }
}

static inline int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* hex (or "-" for empty) into a malloc'd block (test memory); *n its length */
static inline unsigned char *unhex(const char *s, size_t *n)
{
    size_t len = strcmp(s, "-") == 0 ? 0 : strlen(s) / 2, i;
    unsigned char *b = malloc(len ? len : 1);
    for (i = 0; i < len; i++) b[i] = (unsigned char) (hexval(s[2 * i]) * 16 + hexval(s[2 * i + 1]));
    *n = len;
    return b;
}

static inline void check_hex(const char *what, const unsigned char *got, size_t n, const char *want)
{
    static const char d[] = "0123456789abcdef";
    char *h = malloc(2 * n + 2);
    size_t i;
    for (i = 0; i < n; i++) {
        h[2 * i] = d[got[i] >> 4];
        h[2 * i + 1] = d[got[i] & 15];
    }
    h[2 * n] = 0;
    if (n == 0) strcpy(h, "-");
    if (strcasecmp(h, want) != 0) {      /* the published vectors write their hex in either case */
        g_fail++;
        fprintf(stderr, "FAIL %s\n  got  %.200s\n  want %.200s\n", what, h, want);
    } else {
        g_pass++;
    }
    free(h);
}

static inline void check_true(const char *what, int cond)
{
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        fprintf(stderr, "FAIL %s\n", what);
    }
}

/* xorshift: the piece lengths of the split feeds, the same every run */
static uint64_t g_rng = 0x9e3779b97f4a7c15u;
static inline uint64_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

/* Runs fn in a child; it must die by a signal with one of the texts in want
 * (separated by '|') on its standard error. */
static inline void must_die(const char *what, void (*fn)(void), const char *want)
{
    int p[2], status = 0, found = 0;
    char buf[8192], alt[256], *tok;
    ssize_t got, total = 0;
    pid_t pid;
    fflush(NULL);
    if (pipe(p) != 0) {
        perror("pipe");
        exit(2);
    }
    pid = fork();
    if (pid == 0) {
        dup2(p[1], 2);
        close(p[0]);
        fn();
        _exit(0);                       /* it returned: the fault went through */
    }
    close(p[1]);
    while (total < (ssize_t) sizeof buf - 1 && (got = read(p[0], buf + total, sizeof buf - 1 - total)) > 0) total += got;
    buf[total] = 0;
    close(p[0]);
    waitpid(pid, &status, 0);
    snprintf(alt, sizeof alt, "%s", want);
    for (tok = strtok(alt, "|"); tok; tok = strtok(NULL, "|"))
        if (strstr(buf, tok)) found = 1;
    if (WIFSIGNALED(status) && found) {
        g_pass++;
        printf("  ok   %-52s %s (signal %d)\n", what, want, WTERMSIG(status));
    } else {
        g_fail++;
        fprintf(stderr, "FAIL %s: %s, expected death with \"%s\"; it wrote:\n%s\n", what,
                WIFSIGNALED(status) ? "died" : "returned", want, buf);
    }
}

static inline int all_zero(const unsigned char *p, size_t n)
{
    size_t i;
    int z = 1;
    for (i = 0; i < n; i++) z &= p[i] == 0;
    return z;
}

static inline unsigned int show_line(struct dsc$descriptor *line, void *arg)
{
    char *buf = arg;
    size_t have = strlen(buf), n = line->dsc$w_length;
    if (have + n + 2 < 4096) {
        memcpy(buf + have, line->dsc$a_pointer, n);
        buf[have + n] = '\n';
        buf[have + n + 1] = 0;
    }
    return SS$_NORMAL;
}

/* every context the tests made has been freed (the zone holds no block),
 * no block was ever found damaged, and the zone verifies */
static inline void zone_clean(void)
{
    unsigned int ctx = 0, z = 0;
    int lvl = 1, found = 0;
    char *buf = malloc(4096);
    while ($VMS_STATUS_SUCCESS(lib$find_vm_zone(&ctx, &z)) && z) {
        buf[0] = 0;
        lib$show_vm_zone(&z, &lvl, show_line, buf);
        if (strstr(buf, "\"CRYPTO\"")) {
            found = 1;
            check_true("crypto zone: every context freed (0 blocks in use)", strstr(buf, "in 0 blocks") != NULL);
            check_true("crypto zone: no damaged block detected", strstr(buf, "damaged blocks detected = 0") != NULL);
            check_true("crypto zone: LIB$VERIFY_VM_ZONE", $VMS_STATUS_SUCCESS(lib$verify_vm_zone(&z)));
            printf("%s: the crypto zone after the tests:\n%s", g_prog, buf);
        }
    }
    check_true("crypto zone found", found);
    free(buf);
}

#endif
