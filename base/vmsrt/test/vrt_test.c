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
 * vrt_test.c - tests for the VMSRT core (zones, descriptors, STR$, ASTs,
 * $ENQ/$DEQ against the DLM mock, $CMKRNL/$CMEXEC)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <time.h>
#include <grp.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <pthread.h>

#include "descrip.h"
#include "ssdef.h"
#include "libdef.h"
#include "libvmdef.h"
#include "strdef.h"
#include "lckdef.h"
#include "lksbdef.h"
#include "psldef.h"
#include "prvdef.h"
#include "efndef.h"
#include "starlet.h"
#include "lib$routines.h"
#include "str$routines.h"
#include "vrt$routines.h"
#include "vrt_int.h"      /* vrt$$fill: VMSRT's fill, not the C library's memset */

int dlm_mock_resource_count(void);
extern volatile int dlm_mock_lock_delay_ms;
#ifndef VRT_FARM_DLM
/* the mock's alone: what the lock manager was handed (dlm_mock.c) */
extern char dlm_mock_last_name[];
extern unsigned int dlm_mock_last_namelen;
extern char dlm_mock_lockspace[];
extern int dlm_mock_lockspace_asked;
/* the longest name of a lock space (libdlm.h: DLM_LOCKSPACE_LEN) */
#define LOCKSPACE_LEN 64
#endif

/* internal VMSRT routines used to test rules that need an inner mode or a
 * single ACB (src/vrt_int.h) */
typedef struct vrt$$acb vrt$$acb;
unsigned int vrt$$acb_alloc(vrt$$acb **out);
void vrt$$acb_queue(vrt$$acb *a, vrt$ast_rtn rtn, vms_arg_t prm,
                    unsigned int mode, int oneshot);
void vrt$$acb_release(vrt$$acb *a, int cancel);
void vrt$$set_thread_mode(unsigned int mode);

static int g_checks, g_fails;
#define CHECK(c, msg) do { g_checks++; if (c) printf("  ok   %s\n", msg); \
    else { g_fails++; printf("  FAIL %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* ================================================================== */
static sigjmp_buf g_jb;
static void segv_catch(int s) { siglongjmp(g_jb, s); }

#define SHOWBUF 4096
static unsigned int collect_line(struct dsc$descriptor *d, void *arg)
{
    char *buf = (char *) arg;
    size_t have = strlen(buf);
    if (have + d->dsc$w_length + 2 < SHOWBUF) {
        memcpy(buf + have, d->dsc$a_pointer, d->dsc$w_length);
        buf[have + d->dsc$w_length] = '\n';
        buf[have + d->dsc$w_length + 1] = '\0';
    }
    return SS$_NORMAL;
}

/* damaged list links: refused before they are followed */
static void test_zone_links(void)
{
    unsigned int zf = 0, zq = 0;
    int ff = LIB$K_VM_FIRST_FIT, qf = LIB$K_VM_QUICK_FIT, qarg = 8, n = 64;
    void *a, *b, *c, *x, *y;

    printf("== damaged free and lookaside links\n");
    lib$create_vm_zone(&zf, &ff, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                       NULL, NULL, NULL);
    lib$get_vm(&n, &a, &zf);
    lib$get_vm(&n, &b, &zf);
    lib$get_vm(&n, &c, &zf);
    lib$free_vm(&n, &b, &zf);                    /* b: head of the free list */
    *(void **) ((char *) b - 16) = (void *) 16;  /* its "next" link: wild    */
    CHECK(lib$verify_vm_zone(&zf) == LIB$_BADZONE,
          "LIB$VERIFY_VM_ZONE: wild free-list link -> LIB$_BADZONE, no fault");
    lib$delete_vm_zone(&zf);

    lib$create_vm_zone(&zq, &qf, &qarg, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                       NULL, NULL, NULL);
    lib$get_vm(&n, &x, &zq);
    lib$free_vm(&n, &x, &zq);                    /* parked on a lookaside list */
    *(void **) ((char *) x - 16) = (void *) 16;  /* its link: wild             */
    /* the block whose link is wild is not handed out either: its keyed sum
     * holds the link (up to the server's 1.0.1920 it was taken, and the
     * call after it came to the wild address) */
    CHECK(lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL &&
          lib$get_vm(&n, &y, &zq) == LIB$_BADTAGVAL,
          "LIB$GET_VM: wild lookaside link -> LIB$_BADTAGVAL, the block is not taken; no fault");
    lib$delete_vm_zone(&zq);
}

static void test_zones(void)
{
    unsigned int zid = 0, st, ctx = 0, found = 0, z2;
    int alg = LIB$K_VM_FIRST_FIT, n, i;
    unsigned int ext = 8, flags = LIB$M_VM_GET_FILL0;
    void *p[600];
    int sz[600];
    uint64_t mapped, inuse, blocks;
    char show[SHOWBUF] = "";
    $DESCRIPTOR(name, "SYSPACK$WORK");

    printf("== LIB$ zones (mmap, NX)\n");
    st = lib$create_vm_zone(&zid, &alg, NULL, &flags, &ext, NULL, NULL, NULL,
                            NULL, NULL, &name, NULL, NULL);
    CHECK(st == SS$_NORMAL && zid > 0, "LIB$CREATE_VM_ZONE first fit, named");
    srand(42);
    for (i = 0; i < 600; i++) {
        sz[i] = 1 + rand() % 3000;
        st = lib$get_vm(&sz[i], &p[i], &zid);
        if (st != SS$_NORMAL) break;
        vrt$$fill(p[i], i & 0xFF, (size_t) sz[i]);
    }
    CHECK(i == 600, "600 LIB$GET_VM of random size");
    for (i = 0; i < 600; i += 2) lib$free_vm(&sz[i], &p[i], &zid);
    CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "LIB$VERIFY_VM_ZONE after freeing half");
    for (i = 1; i < 600; i += 2) {
        unsigned char *c = (unsigned char *) p[i];
        if (c[0] != (i & 0xFF) || c[sz[i] - 1] != (i & 0xFF)) break;
    }
    CHECK(i >= 600, "remaining blocks keep their contents");
    for (i = 1; i < 600; i += 2) lib$free_vm(&sz[i], &p[i], &zid);
    vrt$zone_stats(&zid, &mapped, &inuse, &blocks);
    CHECK(inuse == 0 && blocks == 0 && mapped > 0, "all freed, areas remain mapped");
    CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "zone consistent after coalescing");
    n = 100;
    lib$get_vm(&n, &p[0], &zid);
    CHECK(((unsigned char *) p[0])[50] == 0, "LIB$M_VM_GET_FILL0 clears memory");
    CHECK(lib$free_vm(&n, &p[0], &zid) == SS$_NORMAL, "free");
    CHECK(lib$free_vm(&n, &p[0], &zid) == LIB$_MEMALRFRE, "double free detected");
    {
        char local[64];
        void *lp = local + 16;
        CHECK(lib$free_vm(&n, &lp, &zid) == LIB$_BADBLOADR, "foreign address rejected");
    }
    lib$get_vm(&n, &p[0], &zid);
    i = 4000;
    CHECK(lib$free_vm(&i, &p[0], &zid) == LIB$_BADBLOSIZ, "wrong size rejected");
    lib$free_vm(&n, &p[0], &zid);

    /* NX: maps entry rw-p, named, and executing in the zone faults */
    CHECK(vrt$zone_check_nx(&zid) == SS$_NORMAL,
          "/proc/self/maps: zone areas rw-p (no x) with name VMS:SYSPACK_WORK");
    {
        FILE *f = fopen("/proc/self/maps", "r");
        char line[512];
        int seen = 0;
        while (f && fgets(line, sizeof line, f))
            if (strstr(line, "VMS:SYSPACK_WORK") && line[strcspn(line, " ") + 3] == '-') {
                if (!seen) printf("       %s", line);
                seen++;
            }
        if (f) fclose(f);
        CHECK(seen > 0, "zone name visible in /proc/self/maps");
    }
    /* VRT$ZONE_CHECK_NX reads the guard from the kernel's table: made
     * writable behind its back, the guard is gone, and the check says so */
    {
        FILE *f = fopen("/proc/self/maps", "r");
        char line[512];
        unsigned long lo = 0, hi = 0, guard = 0;
        long ps = sysconf(_SC_PAGESIZE);
        while (f && fgets(line, sizeof line, f))
            if (strstr(line, "VMS:SYSPACK_WORK") && !strstr(line, ":CTL") &&
                sscanf(line, "%lx-%lx", &lo, &hi) == 2) {
                guard = hi;
                break;
            }
        if (f) fclose(f);
        CHECK(guard && mprotect((void *) guard, (size_t) ps, PROT_READ | PROT_WRITE) == 0 &&
              vrt$zone_check_nx(&zid) == SS$_ABORT,
              "a guard page made writable behind VMSRT's back is found missing by VRT$ZONE_CHECK_NX");
        CHECK(guard && mprotect((void *) guard, (size_t) ps, PROT_NONE) == 0 &&
              vrt$zone_check_nx(&zid) == SS$_NORMAL, "... and passes again once it allows no access");
    }
    lib$get_vm(&n, &p[0], &zid);
    ((unsigned char *) p[0])[0] = 0xC3;              /* x86-64: ret */
    {
        struct sigaction sa, o1, o2;
        int caught;
        vrt$$fill(&sa, 0, sizeof sa);
        sa.sa_handler = segv_catch;
        sigaction(SIGSEGV, &sa, &o1);
        sigaction(SIGBUS, &sa, &o2);
        caught = sigsetjmp(g_jb, 1);
        if (!caught) ((void (*)(void)) p[0])();
        sigaction(SIGSEGV, &o1, NULL);
        sigaction(SIGBUS, &o2, NULL);
        CHECK(caught == SIGSEGV, "jump into zone memory -> SIGSEGV (NX bit)");
    }
    lib$free_vm(&n, &p[0], &zid);

    /* header and trailer around every allocation */
    {
        int k = 40, m = 40, ok;
        char *x, *y, orig40;
        lib$get_vm(&k, &x, &zid);
        lib$get_vm(&m, &y, &zid);
        CHECK(vrt$vm_check(&x, &zid) == SS$_NORMAL, "VRT$VM_CHECK: fresh block intact");
        /* 1 byte too far. XOR, not a constant: the trailer is keyed with a
         * random secret, so any fixed byte value is already there in one
         * run out of 256 - and writing the value that is there is not
         * damage the zone could (or should) see. */
        orig40 = x[40];
        x[40] = (char) (orig40 ^ 0x5A);
        CHECK(vrt$vm_check(&x, &zid) == LIB$_BADTAGVAL, "1-byte overrun detected (trailer)");
        CHECK(lib$free_vm(&k, &x, &zid) == LIB$_BADTAGVAL, "LIB$FREE_VM refuses damaged block");
        CHECK(lib$verify_vm_zone(&zid) == LIB$_BADTAGVAL, "LIB$VERIFY_VM_ZONE reports it");
        /* partial repair: the byte that was hit is put back, but a second
         * trailer byte has been hit as well (again XOR: always a change) */
        x[41] = (char) (x[41] ^ 0x5A);
        x[40] = orig40;
        ok = vrt$vm_check(&x, &zid) == LIB$_BADTAGVAL;
        CHECK(ok, "trailer stays damaged after partial repair");
        {
            char save[48];
            memcpy(save, x - 32, 32);
            ((uint64_t *) (void *) (x - 32))[2] = 4000;   /* forge size   */
            CHECK(vrt$vm_check(&x, &zid) == LIB$_BADTAGVAL, "manipulated header size detected");
            memcpy(x - 32, save, 32);
        }
        CHECK(lib$free_vm(&m, &y, &zid) == SS$_NORMAL, "intact neighbour can be freed");
        show[0] = 0;
        lib$show_vm_zone(&zid, (int[]) { 3 }, collect_line, show);
        CHECK(strstr(show, "DAMAGED block") != NULL && strstr(show, "trailer") != NULL,
              "LIB$SHOW_VM_ZONE lists the damaged block");
        if (!strstr(show, "DAMAGED block")) printf("%.600s\n", show);
        CHECK(lib$free_vm(&k, &x, &zid) == LIB$_BADTAGVAL, "still refused (no silent free)");
        lib$reset_vm_zone(&zid);
        CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "zone clean after LIB$RESET_VM_ZONE");
        {
            int a1 = 100;
            char *q;
            lib$get_vm(&a1, &q, &zid);
            a1 = 99;
            CHECK(lib$free_vm(&a1, &q, &zid) == LIB$_BADBLOSIZ, "free with different size refused");
            a1 = 100;
            lib$free_vm(&a1, &q, &zid);
        }
    }
    show[0] = 0;
    lib$show_vm_zone(&zid, (int[]) { 2 }, collect_line, show);
    CHECK(strstr(show, "SYSPACK$WORK") && strstr(show, "no execute"),
          "LIB$SHOW_VM_ZONE via action routine");

    /* QUICK_FIT, FIXED, FREQ_SIZES */
    alg = LIB$K_VM_QUICK_FIT;
    n = 16;
    st = lib$create_vm_zone(&z2, &alg, &n, NULL, NULL, NULL, NULL, NULL, NULL,
                            NULL, NULL, NULL, NULL);
    for (i = 0; i < 200; i++) { sz[i] = 1 + i % 200; lib$get_vm(&sz[i], &p[i], &z2); }
    for (i = 0; i < 200; i++) lib$free_vm(&sz[i], &p[i], &z2);
    for (i = 0; i < 200; i++) lib$get_vm(&sz[i], &p[i], &z2);
    CHECK(st == SS$_NORMAL && lib$verify_vm_zone(&z2) == SS$_NORMAL,
          "QUICK_FIT with lookaside lists consistent");
    lib$delete_vm_zone(&z2);
    alg = LIB$K_VM_FIXED;
    n = 48;
    lib$create_vm_zone(&z2, &alg, &n, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                       NULL, NULL, NULL);
    i = 64;
    CHECK(lib$get_vm(&i, &p[0], &z2) == LIB$_BADBLOSIZ, "FIXED rejects larger request");
    CHECK(lib$get_vm(&n, &p[0], &z2) == SS$_NORMAL &&
          lib$free_vm(&n, &p[0], &z2) == SS$_NORMAL &&
          lib$get_vm(&n, &p[1], &z2) == SS$_NORMAL && p[0] == p[1],
          "FIXED reuses freed block");
    lib$delete_vm_zone(&z2);
    alg = LIB$K_VM_FIRST_FIT;
    {
        unsigned int lim = 16, fl = LIB$M_VM_NO_EXTEND, init = 16;
        lib$create_vm_zone(&z2, &alg, NULL, &fl, NULL, &init, NULL, NULL, &lim,
                           NULL, NULL, NULL, NULL);
        n = 64 * 1024;
        st = lib$get_vm(&n, &p[0], &z2);
        CHECK(st == LIB$_INSVIRMEM || st == LIB$_PAGLIMEXC, "page limit / no extend enforced");
        lib$delete_vm_zone(&z2);
    }
    while (lib$find_vm_zone(&ctx, &z2) == SS$_NORMAL)
        if (z2 == zid) found = 1;
    CHECK(found, "LIB$FIND_VM_ZONE lists the zone");
    CHECK(lib$reset_vm_zone(&zid) == SS$_NORMAL, "LIB$RESET_VM_ZONE");
    CHECK(lib$delete_vm_zone(&zid) == SS$_NORMAL &&
          lib$verify_vm_zone(&zid) == LIB$_BADZONE, "LIB$DELETE_VM_ZONE");
    {
        unsigned int np = 3;
        void *pg = NULL;
        CHECK(lib$get_vm_page(&np, &pg) == SS$_NORMAL && pg &&
              lib$free_vm_page(&np, &pg) == SS$_NORMAL, "LIB$GET_VM_PAGE / FREE_VM_PAGE");
    }
}

/* ================================================================== */
static unsigned int sum_cb(char *e, const int *sub, void *arg)
{
    (void) sub;
    *(long *) arg += *(int *) e;
    return SS$_NORMAL;
}

/* a callback that gives up: it counts its calls in arg[0] and fails at the
 * call number arg[1] */
static unsigned int stop_cb(char *e, const int *sub, void *arg)
{
    int *count = (int *) arg;
    (void) e;
    (void) sub;
    count[0]++;
    return count[0] == count[1] ? SS$_BADPARAM : SS$_NORMAL;
}

static void test_arrays(void)
{
    int data[3][5], i, j, *e;
    int lb[2] = { 1, 0 }, ub[2] = { 3, 4 }, sub[2];
    DSC$DESCRIPTOR_A_TYPE(2) a, col;
    DSC$DESCRIPTOR_A_TYPE(1) rev;
    struct dsc$descriptor_a *dyn = NULL;
    char *addr;
    uint64_t cnt;
    long sum = 0;
    unsigned int zid = 0;

    printf("== descriptors: CLASS_A / CLASS_NCA arrays\n");
    for (i = 0; i < 3; i++)
        for (j = 0; j < 5; j++) data[i][j] = (i + 1) * 10 + j;
    CHECK(vrt$array_init(&a, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) data, 2,
                         lb, ub, 0) == SS$_NORMAL, "init A(1:3, 0:4) row-major");
    CHECK(a.dsc$l_arsize == 60 && a.dsc$l_m[0] == 3 && a.dsc$l_m[1] == 5 &&
          a.dsc$b_aflags.dsc$v_fl_coeff && a.dsc$b_aflags.dsc$v_fl_bounds,
          "arsize, multipliers, flags");
    sub[0] = 2; sub[1] = 3;
    vrt$array_elem(&a, sub, &addr);
    CHECK(*(int *) addr == 23, "A(2,3) == 23");
    sub[0] = 4;
    CHECK(vrt$array_elem(&a, sub, &addr) == SS$_BADPARAM, "subscript out of bounds");
    vrt$array_iterate(&a, sum_cb, &sum);
    CHECK(sum == 3 * (10 + 11 + 12 + 13 + 14) + 5 * 30, "iterate over all elements");
    {
        /* the callback's failure ends the walk and is its result: no element
         * behind that one is visited, and the status is not turned into
         * success */
        int calls[2] = { 0, 7 }, all[2] = { 0, 0 };
        CHECK(vrt$array_iterate(&a, stop_cb, calls) == SS$_BADPARAM && calls[0] == 7,
              "iterate: the callback's failure ends the walk and is the result");
        CHECK(vrt$array_iterate(&a, stop_cb, all) == SS$_NORMAL && all[0] == 15,
              "iterate: SS$_NORMAL after the last element, each visited once");
    }
    {
        /* packed decimal: the length is in digits, and an element of 5
         * digits takes 3 bytes - two digits a byte, and the sign */
        DSC$DESCRIPTOR_A_TYPE(1) pk;
        char packed[4 * 3];
        int plb[1] = { 1 }, pub[1] = { 4 }, second[1] = { 2 };
        char *at = NULL;
        CHECK(vrt$array_init(&pk, DSC$K_CLASS_A, DSC$K_DTYPE_P, 5, packed, 1, plb, pub, 0) == SS$_NORMAL &&
              pk.dsc$l_arsize == 12 && vrt$array_elem(&pk, second, &at) == SS$_NORMAL && at == packed + 3,
              "packed decimal: an element of 5 digits is 3 bytes");
    }

    /* column 3 of the row-major array: non-contiguous */
    {
        int lo[2] = { 1, 3 }, hi[2] = { 3, 3 };
        CHECK(vrt$array_section(&col, &a, lo, hi, NULL) == SS$_NORMAL &&
              col.dsc$b_class == DSC$K_CLASS_NCA && col.dsc$l_m[0] == 20,
              "section A(1:3, 3) -> NCA with stride 20 bytes");
        sub[0] = 2; sub[1] = 3;
        vrt$array_elem(&col, sub, &addr);
        CHECK(*(int *) addr == 23, "NCA element (2,3) == 23");
    }
    /* row 2 reversed */
    {
        int alb[1] = { 0 }, aub[1] = { 14 }, lo[1] = { 9 }, hi[1] = { 5 }, st[1] = { -1 };
        DSC$DESCRIPTOR_A_TYPE(1) flat;
        vrt$array_init(&flat, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) data, 1,
                       alb, aub, 0);
        vrt$array_section(&rev, &flat, lo, hi, st);
        vrt$array_count(&rev, &cnt);
        sub[0] = 9;
        vrt$array_elem(&rev, sub, &addr);
        e = (int *) addr;
        sub[0] = 13;
        vrt$array_elem(&rev, sub, &addr);
        CHECK(cnt == 5 && *e == 24 && *(int *) addr == 20 && rev.dsc$l_m[0] == -4,
              "reversed section (negative stride)");
    }
    /* copy NCA -> new contiguous array in a zone */
    {
        int clb[1] = { 1 }, cub[1] = { 3 };
        int lo[2] = { 1, 3 }, hi[2] = { 3, 3 };
        vrt$array_section(&col, &a, lo, hi, NULL);
        CHECK(vrt$array_alloc(&zid, DSC$K_DTYPE_L, 4, 1, clb, cub, 0, &dyn) == SS$_NORMAL,
              "VRT$ARRAY_ALLOC in default zone");
        {
            DSC$DESCRIPTOR_A_TYPE(2) view;
            int vlb[2] = { 1, 1 }, vub[2] = { 3, 1 };
            vrt$array_init(&view, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, dyn->dsc$a_pointer,
                           2, vlb, vub, 0);
            CHECK(vrt$array_copy(&view, &col) == SS$_NORMAL, "VRT$ARRAY_COPY NCA -> A");
        }
        e = (int *) dyn->dsc$a_pointer;
        CHECK(e[0] == 13 && e[1] == 23 && e[2] == 33, "copied column 13/23/33");
        CHECK(vrt$array_free(&zid, dyn) == SS$_NORMAL, "VRT$ARRAY_FREE");
    }
    /* overlapping sections: A(2:10) = A(1:9) is an array assignment */
    {
        int v[10], k, ok = 1, alb[1] = { 1 }, aub[1] = { 10 };
        int lo1[1] = { 1 }, hi1[1] = { 9 }, lo2[1] = { 2 }, hi2[1] = { 10 };
        DSC$DESCRIPTOR_A_TYPE(1) all, s1, s2;
        for (k = 0; k < 10; k++) v[k] = k + 1;
        vrt$array_init(&all, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) v, 1, alb, aub, 0);
        vrt$array_section(&s1, &all, lo1, hi1, NULL);
        vrt$array_section(&s2, &all, lo2, hi2, NULL);
        CHECK(vrt$array_copy(&s2, &s1) == SS$_NORMAL, "VRT$ARRAY_COPY of overlapping sections");
        for (k = 1; k < 10; k++) if (v[k] != k) ok = 0;
        CHECK(ok && v[0] == 1, "result as if the source were read first (1,1,2,...,9)");
        {
            int blb[1] = { INT_MIN }, bub[1] = { INT_MAX };
            CHECK(vrt$array_init(&all, DSC$K_CLASS_A, DSC$K_DTYPE_B, 1, (char *) v, 1,
                                 blb, bub, 0) == SS$_BADPARAM,
                  "bounds INT_MIN..INT_MAX refused, no integer overflow");
        }
    }
    /* column-major (FORTRAN order) */
    {
        DSC$DESCRIPTOR_A_TYPE(2) f;
        int flb[2] = { 1, 1 }, fub[2] = { 2, 3 }, fd[6] = { 11, 21, 12, 22, 13, 23 };
        vrt$array_init(&f, DSC$K_CLASS_A, DSC$K_DTYPE_L, 4, (char *) fd, 2, flb, fub, 1);
        sub[0] = 2; sub[1] = 3;
        vrt$array_elem(&f, sub, &addr);
        CHECK(*(int *) addr == 23 && f.dsc$b_aflags.dsc$v_fl_column, "column-major A(2,3)");
    }
}

/* ================================================================== */
static int overrun_ends(int how);       /* below, with the other children */

static void test_str(void)
{
    char sbuf[8];
    struct { unsigned short len; char body[10]; } vs;
    struct dsc$descriptor s = { sizeof sbuf, DSC$K_DTYPE_T, DSC$K_CLASS_S, sbuf };
    struct dsc$descriptor v = { 10, DSC$K_DTYPE_T, DSC$K_CLASS_VS, (char *) &vs };
    $DESCRIPTOR_D(d);
    $DESCRIPTOR_D(d2);
    $DESCRIPTOR(hello, "Hello");
    $DESCRIPTOR(world, ", World");
    $DESCRIPTOR(accented, "fa\xe7" "ade z\xfc" "rich");
    $DESCRIPTOR(pad, "abc   \t ");
    $DESCRIPTOR(csv, "A,B,,D");
    $DESCRIPTOR(comma, ",");
    $DESCRIPTOR(pat, "S*P%CK");
    $DESCRIPTOR(name, "SYSPACK");
    $DESCRIPTOR(abc, "abc");
    $DESCRIPTOR(abcx, "abc  ");
    unsigned short tl;
    int pos, n;
    unsigned int z = 0;
    uint64_t before, after;

    printf("== STR$ on descriptors (S, D, VS)\n");
    CHECK(str$copy_dx(&s, &hello) == SS$_NORMAL && memcmp(sbuf, "Hello   ", 8) == 0,
          "COPY_DX into CLASS_S pads with blanks");
    CHECK(str$copy_dx(&s, &accented) == STR$_TRU, "CLASS_S truncation -> STR$_TRU");
    CHECK(str$copy_dx(&d, &hello) == SS$_NORMAL && d.dsc$w_length == 5 &&
          memcmp(d.dsc$a_pointer, "Hello", 5) == 0, "COPY_DX into CLASS_D allocates");
    CHECK(str$append(&d, &world) == SS$_NORMAL && d.dsc$w_length == 12 &&
          memcmp(d.dsc$a_pointer, "Hello, World", 12) == 0, "APPEND");
    CHECK(str$prefix(&d, &hello) == SS$_NORMAL && d.dsc$w_length == 17, "PREFIX");
    CHECK(str$concat(&d2, &hello, &world, &hello, NULL) == SS$_NORMAL &&
          d2.dsc$w_length == 17, "CONCAT (NULL-terminated list)");
    CHECK(str$copy_dx(&v, &world) == SS$_NORMAL && vs.len == 7, "COPY_DX into CLASS_VS");
    CHECK(str$append(&v, &world) == STR$_TRU && vs.len == 10, "VS truncation at maximum");
    n = 3;
    str$left(&d2, &hello, &n);
    CHECK(d2.dsc$w_length == 3 && memcmp(d2.dsc$a_pointer, "Hel", 3) == 0, "LEFT");
    n = 4;
    str$right(&d2, &hello, &n);
    CHECK(d2.dsc$w_length == 2 && memcmp(d2.dsc$a_pointer, "lo", 2) == 0, "RIGHT");
    {
        int st = 2, en = 99;
        CHECK(str$pos_extr(&d2, &hello, &st, &en) == STR$_ILLSTRPOS &&
              d2.dsc$w_length == 4, "POS_EXTR clamps, STR$_ILLSTRPOS");
    }
    pos = str$position(&d, &world, NULL);
    CHECK(pos == 11, "POSITION");
    str$upcase(&d2, &accented);
    CHECK(d2.dsc$w_length == 13 &&
          memcmp(d2.dsc$a_pointer, "FA\xc7" "ADE Z\xdc" "RICH", 13) == 0,
          "UPCASE incl. accented letters (c cedilla, u diaeresis)");
    {
        struct dsc$descriptor mcs = { 4, DSC$K_DTYPE_T, DSC$K_CLASS_S, "\xf7\xf0\xfe\xfd" };
        str$upcase(&d2, &mcs);
        CHECK(memcmp(d2.dsc$a_pointer, "\xd7\xf0\xfe\xdd", 4) == 0,
              "UPCASE follows the DEC Multinational Character Set (oe, reserved, y)");
    }
    str$trim(&d2, &pad, &tl);
    CHECK(tl == 3, "TRIM blanks and tabs");
    CHECK(str$compare(&abc, &abcx) == 0 && str$compare_eql(&abc, &abcx) == 1,
          "COMPARE (blank padded) vs COMPARE_EQL");
    n = 2;
    str$element(&d2, &n, &comma, &csv);
    CHECK(d2.dsc$w_length == 0, "ELEMENT 2 (empty field)");
    n = 3;
    str$element(&d2, &n, &comma, &csv);
    CHECK(d2.dsc$w_length == 1 && d2.dsc$a_pointer[0] == 'D', "ELEMENT 3");
    n = 5;
    CHECK(str$element(&d2, &n, &comma, &csv) == STR$_NOELEM, "ELEMENT beyond -> STR$_NOELEM");
    CHECK(str$match_wild(&name, &pat) == STR$_MATCH, "MATCH_WILD * and %");
    {
        int st = 2, en = 3;
        $DESCRIPTOR(rep, "ipp");
        str$replace(&d2, &hello, &st, &en, &rep);
        CHECK(d2.dsc$w_length == 6 && memcmp(d2.dsc$a_pointer, "Hipplo", 6) == 0, "REPLACE");
    }
    {
        char c = '*';
        n = 4;
        str$dupl_char(&d2, &n, &c);
        CHECK(d2.dsc$w_length == 4 && memcmp(d2.dsc$a_pointer, "****", 4) == 0, "DUPL_CHAR");
    }
    {
        $DESCRIPTOR(tr, "xy");
        $DESCRIPTOR(m, "lo");
        str$translate(&d2, &hello, &tr, &m);
        CHECK(memcmp(d2.dsc$a_pointer, "Hexxy", 5) == 0, "TRANSLATE");
    }
    {
        unsigned short len;
        char *ptr;
        CHECK(str$analyze_sdesc(&v, &len, &ptr) == SS$_NORMAL && len == 10 &&
              ptr == vs.body, "ANALYZE_SDESC on CLASS_VS");
    }
    /* dynamic strings return their memory to STR$STRING_ZONE */
    {
        unsigned int ctx = 0, id;
        char show[SHOWBUF];
        while (lib$find_vm_zone(&ctx, &id) == SS$_NORMAL) {
            show[0] = 0;
            lib$show_vm_zone(&id, (int[]) { 0 }, collect_line, show);
            if (strstr(show, "STR$STRING_ZONE")) z = id;
        }
    }
    vrt$zone_stats(&z, NULL, &before, NULL);
    str$free1_dx(&d);
    str$free1_dx(&d2);
    vrt$zone_stats(&z, NULL, &after, NULL);
    CHECK(z && after < before && d.dsc$a_pointer == NULL, "FREE1_DX releases zone memory");
    CHECK(vrt$zone_check_nx(&z) == SS$_NORMAL, "STR$STRING_ZONE is NX");
    /* An overrun of a dynamic string by one byte is found by its trailer -
     * and is a program error: the process ends there, with the report of
     * LIB$_BADTAGVAL (vrt$routines.h, "program errors"). In a child each. */
    CHECK(overrun_ends(0), "STR$ checks header/trailer of dynamic strings: an overrun ends the process (BADTAGVAL)");
    CHECK(overrun_ends(1), "STR$FREE1_DX does not free a damaged string: the process ends (BADTAGVAL)");
}

/* ================================================================== */
static volatile int g_ast_count, g_blk_count;
static volatile vms_arg_t g_last_prm;
static volatile int g_ast_in_kernel;

static void ast_rtn(vms_arg_t prm)
{
    g_last_prm = prm;
    g_ast_count++;
}

static struct _lksb g_hold;
static void blk_rtn(vms_arg_t prm)
{
    (void) prm;
    g_blk_count++;
    sys$deq(g_hold.lksb$l_lkid, NULL, 0, 0);       /* give way */
}

static int wait_for(volatile int *v, int val, int ms)
{
    while (ms-- > 0 && *v < val) sleep_ms(1);
    return *v >= val;
}

/* access modes of locks */
static struct _lksb g_xl;
static struct dsc$descriptor g_mres = { 12, DSC$K_DTYPE_T, DSC$K_CLASS_S, "SYSPACK$MODE" };

static int e_enq_mode(void)
{
    return (int) sys$enqw(0, LCK$K_EXMODE, &g_xl, LCK$M_NOQUEUE, &g_mres, 0, NULL, 0,
                          NULL, PSL$C_EXEC, 0);
}

static int e_deqall(void)
{
    return (int) sys$deq(0, NULL, PSL$C_EXEC, LCK$M_DEQALL);
}

/* executive-mode code, acmode = user: a user-mode resource, but a lock of
 * executive mode whose ASTs run in executive mode */
static struct _lksb g_xu;
static volatile int g_xu_mode = -1;
static void xu_ast(vms_arg_t prm)
{
    (void) prm;
    g_xu_mode = (int) vrt$get_mode();
}

static int e_enq_user_res(void)
{
    return (int) sys$enqw(0, LCK$K_EXMODE, &g_xu, LCK$M_NOQUEUE, &g_mres, 0, NULL, 0,
                          NULL, PSL$C_USER, 0);
}

static int e_enq_user_res_nl(void)
{
    return (int) sys$enq(0, LCK$K_NLMODE, &g_xu, 0, &g_mres, 0, xu_ast, 0,
                         NULL, PSL$C_USER, 0);
}

static void test_enq_modes(void)
{
    struct _lksb u, q;
    unsigned int prev = 0, st;
    int before;

    printf("== $ENQ / $DEQ access modes and AST quota\n");
    CHECK(sys$enqw(0, LCK$K_EXMODE, &u, 0, &g_mres, 0, NULL, 0, NULL, 0, 0) == SS$_NORMAL,
          "user-mode EX lock");
    CHECK(sys$cmexec((vrt$cm_rtn) e_enq_mode, NULL) == SS$_NORMAL,
          "executive-mode EX on the same name: a different resource");
    CHECK(sys$deq(g_xl.lksb$l_lkid, NULL, 0, 0) == SS$_IVLOCKID,
          "user mode cannot dequeue the executive-mode lock");
    CHECK(sys$enqw(0, LCK$K_NLMODE, &g_xl, LCK$M_CONVERT, NULL, 0, NULL, 0, NULL, 0, 0)
          == SS$_IVLOCKID, "nor convert it");
    CHECK(sys$cmexec((vrt$cm_rtn) e_enq_user_res, NULL) == SS$_NOTQUEUED,
          "executive mode, acmode user: the user-mode resource (conflicts with EX)");
    CHECK(sys$cmexec((vrt$cm_rtn) e_enq_user_res_nl, NULL) == SS$_NORMAL &&
          wait_for(&g_xu_mode, 0, 2000) && g_xu_mode == PSL$C_EXEC,
          "its completion AST runs in the caller's mode (executive)");
    CHECK(sys$deq(g_xu.lksb$l_lkid, NULL, 0, 0) == SS$_IVLOCKID,
          "the lock belongs to executive mode: user mode cannot dequeue it");
    CHECK(sys$deq(0, NULL, PSL$C_EXEC, LCK$M_DEQALL) == SS$_NORMAL &&
          dlm_mock_resource_count() == 2,
          "DEQALL from user mode leaves both executive-mode locks");
    CHECK(sys$cmexec((vrt$cm_rtn) e_deqall, NULL) == SS$_NORMAL &&
          dlm_mock_resource_count() == 0, "DEQALL in executive mode releases it");

    /* ACBs are allocated by $ENQ: the quota is reported there */
    sys$setast(0);
    vrt$set_astlm(1, &prev);
    sys$dclast(ast_rtn, 0, PSL$C_USER);                 /* uses the quota */
    before = dlm_mock_resource_count();
    st = sys$enq(0, LCK$K_EXMODE, &q, 0, &g_mres, 0, ast_rtn, 1, NULL, 0, 0);
    CHECK(st == SS$_EXQUOTA && dlm_mock_resource_count() == before,
          "$ENQ with AST beyond ASTLM -> SS$_EXQUOTA, nothing queued");
    vrt$set_astlm(prev, NULL);
    sys$setast(1);
    sleep_ms(20);
}

/* ---- completion before dlm_ls_lock() returns ----------------------- */
static struct _lksb g_rl;
static volatile int g_rl_seen;
static volatile unsigned int g_rl_deq;
static void rl_ast(vms_arg_t prm)
{
    unsigned int id = g_rl.lksb$l_lkid;
    (void) prm;
    g_rl_deq = sys$deq(id, NULL, 0, 0);
    g_rl_seen = id ? 1 : 2;
}

/* ---- $DEQ of a request another thread waits for in $ENQW ----------- */
static struct _lksb g_wq;
static struct dsc$descriptor g_wres = { 9, DSC$K_DTYPE_T, DSC$K_CLASS_S, "SYSPACK$W" };
static unsigned int g_wq_st;
static void *enqw_thread(void *a)
{
    (void) a;
    g_wq_st = sys$enqw(0, LCK$K_EXMODE, &g_wq, 0, &g_wres, 0, NULL, 0, NULL, 0, 0);
    return NULL;
}

/* ---- blocking AST held back while converting ----------------------- */
static volatile int g_cv_seq, g_cv_cpl, g_cv_blk;
static void cv_cpl(vms_arg_t prm) { (void) prm; g_cv_cpl = ++g_cv_seq; }
static void cv_blk(vms_arg_t prm) { (void) prm; if (!g_cv_blk) g_cv_blk = ++g_cv_seq; }

static void test_enq_races(void)
{
    struct _lksb h, a, b, c;
    $DESCRIPTOR(rres, "SYSPACK$RACE");
    $DESCRIPTOR(cres, "SYSPACK$CONV");
    unsigned int st;
    int before;

    printf("== $ENQ / $DEQ races and conversions\n");
    before = dlm_mock_resource_count();
    dlm_mock_lock_delay_ms = 100;
    st = sys$enq(0, LCK$K_EXMODE, &g_rl, 0, &rres, 0, rl_ast, 0, NULL, 0, 0);
    dlm_mock_lock_delay_ms = 0;
    CHECK(st == SS$_NORMAL && wait_for(&g_rl_seen, 1, 2000) && g_rl_seen == 1 &&
          g_rl_deq == SS$_NORMAL && dlm_mock_resource_count() == before,
          "completion AST before $ENQ returned: lock id in the LKSB, $DEQ from the AST");

#ifndef __SANITIZE_THREAD__
    {
        /* the lock id is read without synchronisation, hence not under TSan */
        pthread_t t;
        unsigned int id = 0;
        int i;
        sys$enqw(0, LCK$K_EXMODE, &h, 0, &g_wres, 0, NULL, 0, NULL, 0, 0);
        pthread_create(&t, NULL, enqw_thread, NULL);
        for (i = 0; i < 2000 && !(id = *(volatile unsigned int *) &g_wq.lksb$l_lkid); i++)
            sleep_ms(1);
        sleep_ms(20);                           /* the thread waits in $ENQW */
        st = sys$deq(id, NULL, 0, 0);
        pthread_join(t, NULL);
        CHECK(id && st == SS$_NORMAL && g_wq_st == SS$_NORMAL &&
              g_wq.lksb$w_status == SS$_ABORT,
              "$DEQ of a request another thread waits for in $ENQW -> SS$_ABORT there");
        sys$deq(h.lksb$l_lkid, NULL, 0, 0);
    }
#endif

    /* A and B hold PR; A converts to EX (waits for B); C wants EX */
    g_cv_seq = g_cv_cpl = g_cv_blk = 0;
    sys$enqw(0, LCK$K_PRMODE, &a, 0, &cres, 0, NULL, 0, cv_blk, 0, 0);
    sys$enqw(0, LCK$K_PRMODE, &b, 0, &cres, 0, NULL, 0, NULL, 0, 0);
    st = sys$enq(0, LCK$K_EXMODE, &a, LCK$M_CONVERT, NULL, 0, cv_cpl, 0, cv_blk, 0, 0);
    sys$enq(0, LCK$K_EXMODE, &c, 0, &cres, 0, NULL, 0, NULL, 0, 0);
    sleep_ms(50);
    CHECK(st == SS$_NORMAL && g_cv_blk == 0,
          "a converting lock receives no blocking AST");
    sys$deq(b.lksb$l_lkid, NULL, 0, 0);
    CHECK(wait_for(&g_cv_blk, 1, 2000) && g_cv_cpl > 0 && g_cv_cpl < g_cv_blk,
          "after the conversion: completion AST, then the held-back blocking AST");
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    sleep_ms(20);
    sys$deq(c.lksb$l_lkid, NULL, 0, 0);
    CHECK(dlm_mock_resource_count() == before, "all locks of the race tests released");
}

static void test_enq(void)
{
    struct _lksb a, b, c, p, s1, s2;
    $DESCRIPTOR(res, "SYSPACK$CUSTOMER_FILE");
    $DESCRIPTOR(res2, "REC_00042");
    $DESCRIPTOR(toolong, "THIS_RESOURCE_NAME_IS_LONGER_THAN_31");
    unsigned int st, state;
    uint64_t syslck = PRV$M_SYSLCK;

    printf("== $ENQ / $ENQW / $DEQ (libdlm mock)\n");
    st = sys$enqw(1, LCK$K_EXMODE, &a, 0, &res, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL && a.lksb$w_status == SS$_NORMAL && a.lksb$l_lkid != 0,
          "$ENQW EX granted, lock id in LKSB");
    sys$readef(1, &state);
    CHECK(state & 2, "event flag 1 set on completion");
    st = sys$enqw(0, LCK$K_EXMODE, &b, LCK$M_NOQUEUE, &res, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NOTQUEUED && b.lksb$w_status == SS$_NOTQUEUED,
          "second EX with NOQUEUE -> SS$_NOTQUEUED");
    st = sys$enqw(0, LCK$K_CRMODE, &b, LCK$M_NOQUEUE, &res, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NOTQUEUED, "CR is not compatible with EX");
    st = sys$enqw(0, LCK$K_NLMODE, &b, LCK$M_NOQUEUE, &res, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL && b.lksb$w_status == SS$_NORMAL, "NL is compatible with EX");
    sys$deq(b.lksb$l_lkid, NULL, 0, 0);

    /* value block: write on conversion EX -> NL, read with PR */
    memcpy(a.lksb$b_valblk, "SEQ=0000004711..", 16);
    st = sys$enqw(0, LCK$K_NLMODE, &a, LCK$M_CONVERT | LCK$M_VALBLK, NULL, 0,
                  NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL && a.lksb$w_status == SS$_NORMAL, "convert EX -> NL with VALBLK");
    st = sys$enqw(0, LCK$K_PRMODE, &b, LCK$M_VALBLK, &res, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL && memcmp(b.lksb$b_valblk, "SEQ=0000004711..", 16) == 0,
          "PR lock reads the value block");
    sys$deq(b.lksb$l_lkid, NULL, 0, 0);
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);

    /* blocking AST: holder gives way, waiter gets completion AST + EFN */
    g_ast_count = g_blk_count = 0;
    sys$enqw(0, LCK$K_EXMODE, &g_hold, 0, &res2, 0, NULL, 0, blk_rtn, 0, 0);
    st = sys$enq(5, LCK$K_PWMODE, &c, 0, &res2, 0, ast_rtn, 4711, NULL, 0, 0);
    CHECK(st == SS$_NORMAL, "$ENQ PW queued behind EX");
    CHECK(wait_for(&g_blk_count, 1, 2000), "blocking AST delivered to the holder");
    CHECK(wait_for(&g_ast_count, 1, 2000) && g_last_prm == 4711 &&
          c.lksb$w_status == SS$_NORMAL, "completion AST with AST parameter");
    CHECK(sys$waitfr(5) == SS$_NORMAL, "$WAITFR on the request's event flag");
    sys$deq(c.lksb$l_lkid, NULL, 0, 0);

    /* SYNCSTS on a free resource */
    g_ast_count = 0;
    st = sys$enq(0, LCK$K_EXMODE, &c, LCK$M_SYNCSTS, &res2, 0, ast_rtn, 1, NULL, 0, 0);
    sleep_ms(30);
    CHECK(st == SS$_SYNCH && g_ast_count == 0, "LCK$M_SYNCSTS -> SS$_SYNCH, no AST");

    /* cancel a waiting request */
    g_ast_count = 0;
    st = sys$enq(0, LCK$K_EXMODE, &b, 0, &res2, 0, ast_rtn, 2, NULL, 0, 0);
    CHECK(sys$deq(b.lksb$l_lkid, NULL, 0, LCK$M_CANCEL) == SS$_NORMAL, "$DEQ CANCEL");
    CHECK(wait_for(&g_ast_count, 1, 2000) && b.lksb$w_status == SS$_CANCEL,
          "cancelled request: AST with SS$_CANCEL");
    CHECK(sys$deq(c.lksb$l_lkid, NULL, 0, LCK$M_CANCEL) == SS$_CANCELGRANT,
          "CANCEL on granted lock -> SS$_CANCELGRANT");

    /* $DEQ of a waiting request -> SS$_ABORT */
    g_ast_count = 0;
    sys$enq(0, LCK$K_EXMODE, &b, 0, &res2, 0, ast_rtn, 3, NULL, 0, 0);
    CHECK(sys$deq(b.lksb$l_lkid, NULL, 0, 0) == SS$_NORMAL &&
          wait_for(&g_ast_count, 1, 2000) && b.lksb$w_status == SS$_ABORT,
          "$DEQ of waiting request -> AST with SS$_ABORT");
    sys$deq(c.lksb$l_lkid, NULL, 0, 0);

    /* parent / sub-locks */
    sys$enqw(0, LCK$K_EXMODE, &p, 0, &res, 0, NULL, 0, NULL, 0, 0);
    st = sys$enqw(0, LCK$K_EXMODE, &s1, 0, &res2, p.lksb$l_lkid, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL && s1.lksb$w_status == SS$_NORMAL, "sub-lock under parent");
    st = sys$enqw(0, LCK$K_EXMODE, &s2, LCK$M_NOQUEUE, &res2, 0, NULL, 0, NULL, 0, 0);
    CHECK(st == SS$_NORMAL, "same name without parent is a different resource");
    CHECK(sys$deq(p.lksb$l_lkid, NULL, 0, 0) == SS$_SUBLOCKS, "$DEQ parent with sub-locks -> SS$_SUBLOCKS");
    CHECK(sys$deq(p.lksb$l_lkid, NULL, 0, LCK$M_DEQALL) == SS$_NORMAL &&
          sys$deq(s1.lksb$l_lkid, NULL, 0, 0) == SS$_IVLOCKID,
          "DEQALL with parent id removes the sub-locks");
    CHECK(sys$deq(p.lksb$l_lkid, NULL, 0, 0) == SS$_NORMAL, "parent dequeued afterwards");
    sys$deq(s2.lksb$l_lkid, NULL, 0, 0);

    /* argument checks and privileges */
    CHECK(sys$enq(0, LCK$K_EXMODE, &b, 0, &toolong, 0, NULL, 0, NULL, 0, 0) == SS$_IVBUFLEN,
          "resource name > 31 -> SS$_IVBUFLEN");
    CHECK(sys$enq(0, 9, &b, 0, &res, 0, NULL, 0, NULL, 0, 0) == SS$_BADPARAM, "bad mode");
    CHECK(sys$enq(0, LCK$K_EXMODE, &b, LCK$M_CONVERT, NULL, 0, NULL, 0, NULL, 0, 0)
          == SS$_IVLOCKID || b.lksb$l_lkid != 0, "conversion of unknown lock");
    CHECK(sys$enq(0, LCK$K_EXMODE, &b, LCK$M_XVALBLK | LCK$M_VALBLK, &res, 0, NULL, 0,
                  NULL, 0, 0) == SS$_UNSUPPORTED, "XVALBLK -> SS$_UNSUPPORTED (DLM LVB 32 bytes)");
    CHECK(sys$enq(200, LCK$K_EXMODE, &b, 0, &res, 0, NULL, 0, NULL, 0, 0) == SS$_ILLEFC,
          "illegal event flag");
    sys$setprv(0, &syslck, 0, NULL);
    CHECK(sys$enqw(0, LCK$K_EXMODE, &b, LCK$M_SYSTEM, &res, 0, NULL, 0, NULL, 0, 0)
          == SS$_NOPRIV, "LCK$M_SYSTEM without SYSLCK -> SS$_NOPRIV");
    sys$setprv(1, &syslck, 0, NULL);
    CHECK(sys$enqw(0, LCK$K_EXMODE, &b, LCK$M_SYSTEM, &res, 0, NULL, 0, NULL, 0, 0)
          == SS$_NORMAL, "LCK$M_SYSTEM with SYSLCK");
    sys$enqw(0, LCK$K_EXMODE, &c, 0, &res2, 0, NULL, 0, NULL, 0, 0);
    CHECK(sys$deq(0, NULL, 0, LCK$M_DEQALL) == SS$_NORMAL &&
          dlm_mock_resource_count() == 0, "$DEQ DEQALL releases every lock");
    test_enq_modes();
    test_enq_races();
}

/* ================================================================== */
static int k_add3(vms_arg_t a, vms_arg_t b, vms_arg_t c)
{
    return (vrt$get_mode() == PSL$C_KERNEL && vrt$arg_count() == 3) ? (int) (a + b + c) : -1;
}

static int k_nested(void)
{
    unsigned int m1 = vrt$get_mode(), inner;
    inner = sys$cmexec((vrt$cm_rtn) vrt$get_mode, NULL);
    return (m1 == PSL$C_EXEC && inner == PSL$C_EXEC) ? SS$_NORMAL : SS$_ABORT;
}

static int k_exec_then_kernel(void)
{
    return (int) sys$cmkrnl((vrt$cm_rtn) vrt$get_mode, NULL);
}

static int k_accvio(void)
{
    volatile int *p = (volatile int *) 16;
    return *p;
}

static void ast_mark(vms_arg_t prm)
{
    (void) prm;
    g_ast_in_kernel = vrt$get_mode() == PSL$C_USER ? 1 : 2;
}

static int k_dclast(void)
{
    sys$dclast(ast_mark, 0, PSL$C_USER);
    sleep_ms(50);                               /* AST must wait for us */
    return g_ast_in_kernel == 0 ? SS$_NORMAL : SS$_ABORT;
}

__attribute__((no_sanitize("undefined")))
static int k_intdiv(void)
{
    volatile int a = 1, b = 0;
    return a / b;
}

static int k_trap(void)
{
    __builtin_trap();
}

static int k_many(vms_arg_t a1, vms_arg_t a2, vms_arg_t a3, vms_arg_t a4,
                  vms_arg_t a5, vms_arg_t a6, vms_arg_t a7, vms_arg_t a8,
                  vms_arg_t a9, vms_arg_t a10, vms_arg_t a11, vms_arg_t a12)
{
    return (int) (a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12);
}

static void test_cmode(void)
{
    vms_arg_t args[4] = { 3, 10, 20, 12 };
    vms_arg_t many[13] = { 12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    uint64_t ck = PRV$M_CMKRNL | PRV$M_CMEXEC, prev;
    unsigned int st;

    printf("== $CMKRNL / $CMEXEC\n");
    CHECK(vrt$get_mode() == PSL$C_USER, "process starts in user mode");
    CHECK(sys$cmkrnl((vrt$cm_rtn) k_add3, args) == 42, "$CMKRNL passes arguments, runs in kernel");
    CHECK(vrt$get_mode() == PSL$C_USER, "back in user mode");
    CHECK(sys$cmexec((vrt$cm_rtn) k_nested, NULL) == SS$_NORMAL,
          "$CMEXEC runs in executive mode");
    CHECK(sys$cmexec((vrt$cm_rtn) k_exec_then_kernel, NULL) == PSL$C_KERNEL,
          "$CMKRNL from executive mode -> kernel");
    CHECK(sys$cmkrnl((vrt$cm_rtn) k_many, many) == 78, "12 arguments");
    st = sys$cmkrnl((vrt$cm_rtn) k_accvio, NULL);
    {
        int sig = 0;
        void *addr = NULL;
        vrt$last_fault(&sig, &addr);
        CHECK(st == SS$_ACCVIO && sig == SIGSEGV && addr == (void *) 16,
              "access violation in kernel mode -> SS$_ACCVIO, process survives");
    }
    {
        int sig = 0;
        st = sys$cmkrnl((vrt$cm_rtn) k_intdiv, NULL);
        vrt$last_fault(&sig, NULL);
        CHECK(st == SS$_INTDIV && sig == SIGFPE, "integer divide by zero -> SS$_INTDIV");
        CHECK(sys$cmkrnl((vrt$cm_rtn) k_trap, NULL) == SS$_OPCDEC,
              "reserved instruction (ud2) -> SS$_OPCDEC");
    }
    {
        uint64_t sl = PRV$M_SYSLCK, old = 0;
        sys$setprv(0, &sl, 1, NULL);
        CHECK(!(vrt$get_privs(0) & sl) && !(vrt$get_privs(2) & sl),
              "$SETPRV prmflg 1: disabled permanently and currently");
        st = sys$setprv(1, &sl, 0, &old);
        CHECK(st == SS$_NORMAL && (vrt$get_privs(0) & sl) && !(vrt$get_privs(2) & sl) &&
              !(old & sl), "$SETPRV prmflg 0: enabled for the image only");
        sys$setprv(1, &sl, 1, &old);
        CHECK((vrt$get_privs(2) & sl) && !(old & sl),
              "prmflg 1 again: permanent, previous permanent privileges returned");
    }
    g_ast_in_kernel = 0;
    CHECK(sys$cmkrnl((vrt$cm_rtn) k_dclast, NULL) == SS$_NORMAL,
          "user-mode AST held back while in kernel mode");
    CHECK(wait_for(&g_ast_in_kernel, 1, 2000) && g_ast_in_kernel == 1,
          "AST delivered after return, in user mode");
    sys$setprv(0, &ck, 0, &prev);
    CHECK(sys$cmkrnl((vrt$cm_rtn) k_add3, args) == SS$_NOPRIV &&
          sys$cmexec((vrt$cm_rtn) k_nested, NULL) == SS$_NOPRIV,
          "without CMKRNL/CMEXEC -> SS$_NOPRIV");
    sys$setprv(1, &ck, 0, NULL);
    CHECK(sys$cmkrnl((vrt$cm_rtn) k_add3, args) == 42, "privileges re-enabled with $SETPRV");
    {
        vms_arg_t big[2] = { 40, 0 };
        CHECK(sys$cmkrnl((vrt$cm_rtn) k_add3, big) == SS$_BADPARAM, "more than 32 arguments");
    }
}

/* ================================================================== */
static volatile int g_exec_seen, g_user_seen, g_kast_seen, g_kast_during_user;
static void ast_mark(vms_arg_t prm);

static void exec_ast(vms_arg_t prm)
{
    (void) prm;
    g_exec_seen = vrt$get_mode() == PSL$C_EXEC ? 1 : 2;
}

static void user_ast2(vms_arg_t prm)
{
    (void) prm;
    g_user_seen = vrt$get_mode() == PSL$C_USER ? 1 : 2;
}

/* in executive mode: an executive-mode AST arrives, a user-mode one waits */
static int e_ast_modes(void)
{
    sys$dclast(user_ast2, 0, PSL$C_USER);
    sys$dclast(exec_ast, 0, PSL$C_EXEC);
    wait_for(&g_exec_seen, 1, 2000);
    sleep_ms(30);
    return (g_exec_seen == 1 && g_user_seen == 0) ? SS$_NORMAL : SS$_ABORT;
}

static void kast(vms_arg_t prm)
{
    (void) prm;
    g_kast_seen = vrt$get_mode() == PSL$C_KERNEL ? 1 : 2;
}

static int k_decl_kast(void)
{
    return (int) sys$dclast(kast, 0, PSL$C_KERNEL);
}

/* a user-mode AST that waits for a kernel-mode AST: only works if the
 * kernel-mode AST is delivered while the user-mode AST is active */
static void user_waits_for_kast(vms_arg_t prm)
{
    (void) prm;
    sys$cmkrnl((vrt$cm_rtn) k_decl_kast, NULL);
    g_kast_during_user = (wait_for(&g_kast_seen, 1, 2000) && g_kast_seen == 1) ? 1 : 2;
}

static int e_exec_ast_only(void)
{
    g_exec_seen = 0;
    sys$dclast(exec_ast, 0, PSL$C_EXEC);
    return wait_for(&g_exec_seen, 1, 2000) ? SS$_NORMAL : SS$_ABORT;
}

static void test_ast_modes(void)
{
    unsigned int prev = 0, a1, a2, a3;

    printf("== AST access modes and AST quota\n");
    g_exec_seen = g_user_seen = 0;
    CHECK(sys$cmexec((vrt$cm_rtn) e_ast_modes, NULL) == SS$_NORMAL,
          "in executive mode: executive-mode AST delivered, user-mode AST held");
    CHECK(wait_for(&g_user_seen, 1, 2000) && g_user_seen == 1,
          "user-mode AST delivered after return, in user mode");
    g_kast_seen = g_kast_during_user = 0;
    sys$dclast(user_waits_for_kast, 0, PSL$C_USER);
    CHECK(wait_for(&g_kast_during_user, 1, 4000) && g_kast_during_user == 1,
          "kernel-mode AST runs while a user-mode AST is active");
    sys$setast(0);
    CHECK(sys$cmexec((vrt$cm_rtn) e_exec_ast_only, NULL) == SS$_NORMAL,
          "$SETAST(0) in user mode does not hold executive-mode ASTs");
    sys$setast(1);
    g_ast_count = 0;
    g_ast_in_kernel = 0;
    CHECK(sys$dclast(ast_mark, 0, PSL$C_KERNEL) == SS$_NORMAL &&
          wait_for(&g_ast_in_kernel, 1, 2000) && g_ast_in_kernel == 1,
          "$DCLAST for kernel mode from user mode runs as a user-mode AST");
    sleep_ms(10);
    g_ast_count = 0;
    sys$setast(0);
    vrt$set_astlm(2, &prev);
    a1 = sys$dclast(ast_rtn, 1, PSL$C_USER);
    a2 = sys$dclast(ast_rtn, 2, PSL$C_USER);
    a3 = sys$dclast(ast_rtn, 3, PSL$C_USER);
    CHECK(a1 == SS$_NORMAL && a2 == SS$_NORMAL && a3 == SS$_EXQUOTA,
          "ASTLM reached: $DCLAST returns SS$_EXQUOTA, no AST is dropped silently");
    sys$setast(1);
    CHECK(wait_for(&g_ast_count, 2, 2000) && g_ast_count == 2 && g_last_prm == 2,
          "the accepted ASTs are delivered in order");
    vrt$set_astlm(prev, NULL);
}

static void test_ast(void)
{
    unsigned int st;
    printf("== ASTs and event flags\n");
    g_ast_count = 0;
    st = sys$setast(0);
    sys$dclast(ast_rtn, 99, PSL$C_USER);
    sleep_ms(30);
    CHECK(st == SS$_WASSET && g_ast_count == 0, "$SETAST(0) holds ASTs back");
    CHECK(sys$setast(1) == SS$_WASCLR && wait_for(&g_ast_count, 1, 2000) &&
          g_last_prm == 99, "$SETAST(1) delivers the queued AST");
    CHECK(sys$setef(10) == SS$_WASCLR && sys$setef(10) == SS$_WASSET &&
          sys$clref(10) == SS$_WASSET, "$SETEF / $CLREF return previous state");
    sys$setef(33);
    CHECK(sys$wflor(33, 1u << 1) == SS$_NORMAL, "$WFLOR on cluster 1");
    CHECK(sys$setef(70) == SS$_UNASEFC, "common event flag cluster not supported");
}

/*
 * In a child forked before anything has read the privileges: as an
 * unprivileged user, enabling CMKRNL+BUGCHK must give SS$_NOTALLPRIV and
 * enable nothing that is not authorised.
 */
/* ---- ACB queued again while its routine runs (blocking ASTs) ------- */
static vrt$$acb *g_racb;
static volatile int g_rq_calls;
static void rq_rtn(vms_arg_t prm)
{
    (void) prm;
    if (++g_rq_calls == 1) {
        vrt$$acb_queue(g_racb, rq_rtn, 0, PSL$C_USER, 0);
        sleep_ms(20);
    }
}

static void test_acb(void)
{
    printf("== AST control blocks\n");
    CHECK(vrt$$acb_alloc(&g_racb) == SS$_NORMAL, "ACB allocated");
    vrt$$acb_queue(g_racb, rq_rtn, 0, PSL$C_USER, 0);
    vrt$$acb_queue(g_racb, rq_rtn, 0, PSL$C_USER, 0);   /* same AST: once */
    CHECK(wait_for(&g_rq_calls, 2, 2000) && (sleep_ms(50), g_rq_calls == 2),
          "queued twice before delivery: one AST; queued while running: again");
    vrt$$acb_release(g_racb, 0);
}

/*
 * A descriptor that is no string STR$ reads is a program error, and ends
 * the process with a report (vrt$routines.h, "program errors"; the OpenVMS
 * manual signals STR$_ILLSTRCLA). It matters most for the STR$ routines
 * that return a value - none of them has a condition value it returns -
 * which must not come back with an answer: 0 from a comparison would say
 * "equal". Each call therefore runs in a child, which has to end by abort.
 * (The core test, test_program_errors, checks the report of every kind.)
 *
 * which: 0 STR$COMPARE, 1 STR$CASE_BLIND_COMPARE, 2 STR$COMPARE_EQL,
 * 3 STR$POSITION, 4 STR$FIND_FIRST_IN_SET, 5 STR$FIND_FIRST_NOT_IN_SET;
 * the string that cannot be read is the first argument (second == 0) or
 * the second.
 */
static int signalled(int which, const struct dsc$descriptor *unreadable, int second)
{
    static const $DESCRIPTOR(good, "abc");
    const struct dsc$descriptor *a = second ? &good : unreadable, *b = second ? unreadable : &good;
    pid_t pid;
    int status = 0;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        struct rlimit none;                 /* no core file for an end that is the test's own */
        none.rlim_cur = 0;
        none.rlim_max = 0;
        setrlimit(RLIMIT_CORE, &none);
        /* the report goes to stderr; it is expected here */
        if (!freopen("/dev/null", "w", stderr)) _exit(4);
        switch (which) {
        case 0: (void) str$compare(a, b); break;
        case 1: (void) str$case_blind_compare(a, b); break;
        case 2: (void) str$compare_eql(a, b); break;
        case 3: (void) str$position(a, b, NULL); break;
        case 4: (void) str$find_first_in_set(a, b); break;
        default: (void) str$find_first_not_in_set(a, b); break;
        }
        _exit(0);                               /* it answered: the test fails */
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

static void test_str_signals(void)
{
    static const char *const name[] = { "COMPARE", "CASE_BLIND_COMPARE", "COMPARE_EQL", "POSITION",
                                        "FIND_FIRST_IN_SET", "FIND_FIRST_NOT_IN_SET" };
    struct dsc$descriptor bad = { 3, DSC$K_DTYPE_T, 99, "abc" };            /* no such class */
    struct dsc$descriptor fake = { 3, DSC$K_DTYPE_T, DSC$K_CLASS_D, "abc" }; /* class D, not STR$'s block */
    char text[160];
    int which;
    printf("== STR$: a descriptor that is no string ends the process\n");
    for (which = 0; which < 6; which++) {
        snprintf(text, sizeof text, "%s: a class STR$ does not know ends the process, as first and as second string",
                 name[which]);
        CHECK(signalled(which, &bad, 0) && signalled(which, &bad, 1), text);
        snprintf(text, sizeof text, "%s: a dynamic string whose block is not STR$'s ends the process", name[which]);
        CHECK(signalled(which, &fake, 0) && signalled(which, &fake, 1), text);
    }
    CHECK(signalled(0, NULL, 0), "COMPARE: no descriptor at all ends the process");
}

/* A dynamic string overrun by one byte, then STR$APPEND (how 0) or
 * STR$FREE1_DX (how 1), in a child: 1 if the child ended by abort and its
 * report names the damage and the routine. XOR so that the byte always
 * changes (a fixed value matches the keyed trailer 1 run in 256). */
static int overrun_ends(int how)
{
    static const char *const k_want[2] = {
        "%LIB-F-BADTAGVAL, bad tag value - STR$APPEND: a dynamic string whose block is damaged",
        "%LIB-F-BADTAGVAL, bad tag value - STR$FREE1_DX: a dynamic string whose block is damaged",
    };
    int fds[2], status = 0;
    char report[4096];
    size_t n = 0;
    ssize_t got = 1;
    pid_t pid;
    fflush(stdout);
    if (pipe(fds) != 0) return 0;
    pid = fork();
    if (pid == 0) {
        $DESCRIPTOR_D(dd);
        $DESCRIPTOR(hello, "Hello");
        $DESCRIPTOR(world, ", World");
        struct rlimit none;                 /* no core file for an end that is the test's own */
        none.rlim_cur = 0;
        none.rlim_max = 0;
        setrlimit(RLIMIT_CORE, &none);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        str$copy_dx(&dd, &hello);
        dd.dsc$a_pointer[5] = (char) (dd.dsc$a_pointer[5] ^ 0x5A);
        if (how == 0) str$append(&dd, &world);
        else str$free1_dx(&dd);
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
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(report, k_want[how]) != NULL;
}

/* this program again as a child, with one variable of the environment set
 * (value NULL: removed) and the arguments a1 and a2: 1 if it ended with 0 */
static int env_child_ok(const char *self, const char *var, const char *value, const char *a1, const char *a2)
{
    pid_t pid;
    int status = 0;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        if (value) setenv(var, value, 1);
        else unsetenv(var);
        execl(self, self, a1, a2, (char *) NULL);
        _exit(3);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* VRT_ASTLM is read by a fresh process: run ourselves with it. The child
 * says what the limit was before it set its own (--astlm-child <limit>).
 * The number is read by VMSRT itself - digits and nothing else; strtoul,
 * which read it before, also took a blank or a sign in front. */
static void test_astlm_env(const char *self)
{
    printf("== VRT_ASTLM\n");
    CHECK(env_child_ok(self, "VRT_ASTLM", "12x", "--astlm-child", "1024"),
          "malformed VRT_ASTLM is ignored (ASTLM stays 1024, not 0 = unlimited)");
    CHECK(env_child_ok(self, "VRT_ASTLM", NULL, "--astlm-child", "1024"), "without VRT_ASTLM the limit is 1024");
    CHECK(env_child_ok(self, "VRT_ASTLM", "5", "--astlm-child", "5"), "VRT_ASTLM=5 is the limit");
    CHECK(env_child_ok(self, "VRT_ASTLM", "0", "--astlm-child", "0"), "VRT_ASTLM=0 is no limit, when it is asked for");
    CHECK(env_child_ok(self, "VRT_ASTLM", "4294967295", "--astlm-child", "4294967295"), "the largest limit there is");
    CHECK(env_child_ok(self, "VRT_ASTLM", "4294967296", "--astlm-child", "1024"),
          "one more is no limit VMSRT has: ignored");
    CHECK(env_child_ok(self, "VRT_ASTLM", "", "--astlm-child", "1024"), "an empty value is ignored");
    CHECK(env_child_ok(self, "VRT_ASTLM", " 5", "--astlm-child", "1024"), "a blank in front: no number, ignored");
    CHECK(env_child_ok(self, "VRT_ASTLM", "+5", "--astlm-child", "1024"), "a plus sign in front: no number, ignored");
    CHECK(env_child_ok(self, "VRT_ASTLM", "-18446744073709551611", "--astlm-child", "1024"),
          "a minus sign: no number - strtoul made 5 of this one");
    CHECK(env_child_ok(self, "VRT_ASTLM", "000000000000000000000005", "--astlm-child", "1024"),
          "more than 23 digits: no number of VMSRT's, ignored");
}

#ifndef VRT_FARM_DLM
/* ================================================================== */
/* What the lock manager is handed: the name of a resource and the name of
 * the lock space. The DLM mock records both (the farm's lock manager is
 * not asked through it, so these tests are the mock's alone).
 *
 * The names of resources were formed by snprintf up to the server's
 * 1.0.1910 and are put together by VMSRT's own line routines since. The
 * processes of a lock space know a resource by its name, so the name has
 * to be what it was, letter for letter: the oracle is the C library's
 * snprintf with the formats enq.c had. */

/* the hash enq.c puts into the name of a sub-lock: FNV-1a, 64 bits */
static uint64_t name_hash(const char *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    while (n--) {
        h ^= (unsigned char) *p++;
        h *= 0x100000001b3ull;
    }
    return h;
}

static int last_name_is(const char *want, int n)
{
    return n > 0 && dlm_mock_last_namelen == (unsigned int) n && memcmp(dlm_mock_last_name, want, (size_t) n) == 0;
}

static void test_resource_names(void)
{
    $DESCRIPTOR(res, "NAMES$RES");
    $DESCRIPTOR(sub, "NAMES$SUB");
    struct _lksb a, s;
    char want[128], parent[128];
    uint64_t syslck = PRV$M_SYSLCK;
    unsigned int gid = (unsigned int) getgid(), domain = 0xABCDEu, st;
    int n, pn;

    printf("== the names of resources, as the lock manager gets them\n");
    /* by group; the mode is the caller's, user mode (3) */
    st = sys$enqw(0, LCK$K_EXMODE, &a, 0, &res, 0, NULL, 0, NULL, 0, 0);
    pn = snprintf(parent, sizeof parent, "G%x/M%u/NAMES$RES", gid, 3u);
    CHECK(st == SS$_NORMAL && last_name_is(parent, pn), "by group: G<gid>/M<mode>/<name>");
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    /* A sub-lock: the hash of its parent's whole name, in 16 digits. The
     * parent is one whose hash begins with a zero, so that the sixteen
     * digits are seen to be sixteen: the first of the names NAMES$P0,
     * NAMES$P1 ... that has such a hash (one in sixteen has). */
    {
        char pname[32];
        struct dsc$descriptor pres;
        uint64_t h = ~(uint64_t) 0;
        int i;
        for (i = 0; i < 4096 && (h >> 60) != 0; i++) {
            snprintf(pname, sizeof pname, "NAMES$P%d", i);
            pn = snprintf(parent, sizeof parent, "G%x/M%u/%s", gid, 3u, pname);
            h = name_hash(parent, (size_t) pn);
        }
        pres.dsc$w_length = (unsigned short) strlen(pname);
        pres.dsc$b_dtype = DSC$K_DTYPE_T;
        pres.dsc$b_class = DSC$K_CLASS_S;
        pres.dsc$a_pointer = pname;
        st = sys$enqw(0, LCK$K_EXMODE, &a, 0, &pres, 0, NULL, 0, NULL, 0, 0);
        CHECK(st == SS$_NORMAL && last_name_is(parent, pn) && (h >> 60) == 0,
              "a parent whose name's hash begins with a zero");
        st = sys$enqw(0, LCK$K_EXMODE, &s, 0, &sub, a.lksb$l_lkid, NULL, 0, NULL, 0, 0);
        n = snprintf(want, sizeof want, "P%016llx/M%u/NAMES$SUB", (unsigned long long) h, 3u);
        CHECK(st == SS$_NORMAL && last_name_is(want, n) && want[1] == '0',
              "a sub-lock: P<hash of the parent's name, 16 digits>/M<mode>/<name>");
        sys$deq(s.lksb$l_lkid, NULL, 0, 0);
        sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    }
    /* by group, in a resource domain: its number in lower-case hexadecimal */
    st = sys$enqw(0, LCK$K_EXMODE, &a, 0, &res, 0, NULL, 0, NULL, 0, domain);
    n = snprintf(want, sizeof want, "G%x/D%x/M%u/NAMES$RES", gid, domain, 3u);
    CHECK(st == SS$_NORMAL && last_name_is(want, n) && strstr(want, "/Dabcde/"),
          "by group in a resource domain: G<gid>/D<domain>/M<mode>/<name>, the digits in lower case");
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    /* system-wide */
    sys$setprv(1, &syslck, 0, NULL);
    st = sys$enqw(0, LCK$K_EXMODE, &a, LCK$M_SYSTEM, &res, 0, NULL, 0, NULL, 0, 0);
    n = snprintf(want, sizeof want, "S/M%u/NAMES$RES", 3u);
    CHECK(st == SS$_NORMAL && last_name_is(want, n), "system-wide: S/M<mode>/<name>");
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    st = sys$enqw(0, LCK$K_EXMODE, &a, LCK$M_SYSTEM, &res, 0, NULL, 0, NULL, 0, domain);
    n = snprintf(want, sizeof want, "S/D%x/M%u/NAMES$RES", domain, 3u);
    CHECK(st == SS$_NORMAL && last_name_is(want, n), "system-wide in a resource domain: S/D<domain>/M<mode>/<name>");
    sys$deq(a.lksb$l_lkid, NULL, 0, 0);
    sys$setprv(0, &syslck, 0, NULL);
    CHECK(dlm_mock_resource_count() == 0, "... and every one of them is given back");
}

/* the child of test_lockspace_env: its first $ENQ opens the lock space.
 * want is the name the lock manager must have been asked for - or "" if it
 * must not have been asked at all, and $ENQ must answer SS$_NOSUCHDEV. */
static int lockspace_child(const char *want)
{
    $DESCRIPTOR(res, "LS$CHILD");
    struct _lksb a;
    unsigned int st = sys$enqw(0, LCK$K_EXMODE, &a, 0, &res, 0, NULL, 0, NULL, 0, 0);
    if (!want[0]) return (st == SS$_NOSUCHDEV && dlm_mock_lockspace_asked == 0) ? 0 : 1;
    return (st == SS$_NORMAL && dlm_mock_lockspace_asked > 0 && !strcmp(dlm_mock_lockspace, want)) ? 0 : 1;
}

/* VRT_LOCKSPACE is read once, by the first $ENQ of a process */
static void test_lockspace_env(const char *self)
{
    char name[LOCKSPACE_LEN + 2];
    printf("== VRT_LOCKSPACE\n");
    CHECK(env_child_ok(self, "VRT_LOCKSPACE", NULL, "--lockspace-child", "VMSRT"),
          "without VRT_LOCKSPACE the lock space is VMSRT");
    CHECK(env_child_ok(self, "VRT_LOCKSPACE", "", "--lockspace-child", "VMSRT"), "an empty value is none");
    CHECK(env_child_ok(self, "VRT_LOCKSPACE", "MY$SPACE", "--lockspace-child", "MY$SPACE"),
          "VRT_LOCKSPACE names the lock space the lock manager is asked for");
    vrt$$fill(name, 'L', sizeof name);
    name[LOCKSPACE_LEN] = 0;
    CHECK(env_child_ok(self, "VRT_LOCKSPACE", name, "--lockspace-child", name),
          "a name of 64 bytes, the longest a lock space has, is one");
    name[LOCKSPACE_LEN] = 'L';
    name[LOCKSPACE_LEN + 1] = 0;
    CHECK(env_child_ok(self, "VRT_LOCKSPACE", name, "--lockspace-child", ""),
          "a name of 65 bytes: SS$_NOSUCHDEV - never VMSRT's own lock space in its place");
}
#endif


/*
 * $SETPRV and $CMKRNL rules that depend on the mode: as an unprivileged
 * user, with executive mode simulated for this thread
 */
static void test_setprv_rules(void)
{
    pid_t pid;
    int status = 0;

    printf("== $SETPRV / $CMKRNL rules by access mode\n");
    pid = fork();
    if (pid == 0) {
        uint64_t sysprv = PRV$M_SYSPRV, setprv = PRV$M_SETPRV, ck = PRV$M_CMKRNL;
        uint64_t bug = (uint64_t) 1 << PRV$V_BUGCHK, old = 0;
        if (geteuid() == 0 &&
            (setgroups(0, NULL) != 0 || setgid(65534) != 0 || setuid(65534) != 0))
            _exit(3);
        if (vrt$get_privs(1) & (sysprv | setprv | ck | bug)) _exit(4);
        if (sys$setprv(2, &sysprv, 0, NULL) != SS$_IVSTSFLG) _exit(10);
        if (sys$setprv(1, &sysprv, 1, NULL) != SS$_NOTALLPRIV ||
            (vrt$get_privs(2) & sysprv)) _exit(11);
        if (sys$cmexec((vrt$cm_rtn) vrt$get_mode, NULL) != SS$_NOPRIV) _exit(12);
        vrt$$set_thread_mode(PSL$C_EXEC);
        if (sys$setprv(1, &sysprv, 1, NULL) != SS$_NORMAL ||
            !(vrt$get_privs(2) & sysprv) || !(vrt$get_privs(0) & sysprv)) _exit(13);
        if (sys$cmkrnl((vrt$cm_rtn) vrt$get_mode, NULL) != PSL$C_KERNEL) _exit(14);
        if (sys$setprv(1, &setprv, 0, NULL) != SS$_NORMAL) _exit(15);
        vrt$$set_thread_mode(PSL$C_USER);
        if (sys$setprv(1, &ck, 0, &old) != SS$_NORMAL || (old & ck) ||
            !(vrt$get_privs(0) & ck)) _exit(16);
        if (sys$setprv(1, &bug, 1, NULL) != SS$_NOTALLPRIV ||
            (vrt$get_privs(2) & bug)) _exit(17);
        _exit(0);
    }
    waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 4) {
        printf("  --   user holds the privileges under test, check skipped\n");
        return;
    }
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "IVSTSFLG; permanent only if authorised or from exec mode; $CMKRNL from "
          "exec without CMKRNL; enabled SETPRV allows any current privilege");
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0))
        printf("       (child exit %d)\n", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

static void test_notallpriv(void)
{
    pid_t pid;
    int status = 0;

    printf("== $SETPRV for an unprivileged user\n");
    pid = fork();
    if (pid == 0) {
        uint64_t want = PRV$M_CMKRNL | ((uint64_t) 1 << PRV$V_BUGCHK), auth;
        unsigned int st;
        if (geteuid() == 0 &&
            (setgroups(0, NULL) != 0 || setgid(65534) != 0 || setuid(65534) != 0))
            _exit(3);
        auth = vrt$get_privs(1);
        st = sys$setprv(1, &want, 0, NULL);
        if ((want & ~auth) == 0) _exit(4);           /* cannot test here */
        _exit(st == SS$_NOTALLPRIV && (st & 1) &&
              (vrt$get_privs(0) & want & ~auth) == 0 ? 0 : 1);
    }
    waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 4) {
        printf("  --   user is authorised for CMKRNL and BUGCHK, check skipped\n");
        return;
    }
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "not all privileges authorised -> SS$_NOTALLPRIV (a success status)");
}

/* ================================================================== */
/* What VMSRT's core says, it puts together itself - no printf, no stream
 * of the C library, no getenv, no sscanf (VMSRT 0.5.1). The oracle of the
 * tests below is the C library's own snprintf with the format strings
 * VMSRT used before (addresses now in upper case, with 0x): the test may
 * call it, the library may not. The portable part of these tests, and the
 * Windows side of them, is in vrt_core_test.c (test_lines there). */

static int line_is(const vrt$$line *l, const char *want)
{
    size_t k = strlen(want);
    return l->n == k && memcmp(l->b, want, k) == 0;
}

/* line number n (0 = first) of the collected output, without its end */
static const char *nth_line(const char *buf, int n, char *out, size_t len)
{
    const char *p = buf, *e;
    size_t k;
    while (n-- > 0 && p) {
        p = strchr(p, '\n');
        if (p) p++;
    }
    out[0] = 0;
    if (!p || !*p) return out;
    e = strchr(p, '\n');
    k = e ? (size_t) (e - p) : strlen(p);
    if (k >= len) k = len - 1;
    memcpy(out, p, k);
    out[k] = 0;
    return out;
}

/* the first line of the collected output that begins with prefix */
static const char *line_with(const char *buf, const char *prefix, char *out, size_t len)
{
    int i;
    for (i = 0; i < 400; i++) {
        nth_line(buf, i, out, len);
        if (!out[0]) break;
        if (strncmp(out, prefix, strlen(prefix)) == 0) return out;
    }
    out[0] = 0;
    return out;
}

/* an action routine that refuses the line number g_refuse_at */
static unsigned int g_refuse_at, g_lines_seen;
static unsigned int refuse_line(struct dsc$descriptor *d, void *arg)
{
    (void) d;
    (void) arg;
    return ++g_lines_seen == g_refuse_at ? LIB$_INVARG : SS$_NORMAL;
}

/* the child of naming_child_ok: a fresh process, so that the naming is
 * probed with the environment it was started with. want: "memfd" - the
 * zone's memory is a memory file of its name; "none" - it has no name;
 * "any" - whatever the kernel offers. 0 = as wanted. */
static int naming_child(const char *want)
{
    $DESCRIPTOR(name, "NAMING$TEST");
    unsigned int z = 0;
    int alg = LIB$K_VM_FIRST_FIT, n = 100, found = 0;
    void *p = NULL;
    char line[512];
    FILE *f;
    if (lib$create_vm_zone(&z, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &name, NULL, NULL)
        != SS$_NORMAL || lib$get_vm(&n, &p, &z) != SS$_NORMAL) return 2;
    if (vrt$zone_check_nx(&z) != SS$_NORMAL) return 3;
    f = fopen("/proc/self/maps", "r");
    if (!f) return 4;
    while (!found && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && (unsigned long) p >= lo && (unsigned long) p < hi) found = 1;
    }
    fclose(f);
    if (!found) return 5;
    if (!strcmp(want, "memfd")) return strstr(line, "/memfd:VMS:NAMING_TEST") ? 0 : 1;
    if (!strcmp(want, "none")) return strstr(line, "VMS:") ? 1 : 0;
    return 0;
}

/* runs this program again as naming_child with exactly the environment env
 * (and the sanitizer's options, where the parent has them) */
static int naming_child_ok(const char *want, const char *const *env)
{
    char *argv[4], *envp[8], asan[512];
    const char *a = getenv("ASAN_OPTIONS");
    int n = 0, status = 0;
    pid_t pid;
    while (env[n] && n < 6) {
        envp[n] = (char *) env[n];
        n++;
    }
    if (a) {
        snprintf(asan, sizeof asan, "ASAN_OPTIONS=%s", a);
        envp[n++] = asan;
    }
    envp[n] = NULL;
    argv[0] = (char *) "vrt_test";
    argv[1] = (char *) "--naming-child";
    argv[2] = (char *) want;
    argv[3] = NULL;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        execve("/proc/self/exe", argv, envp);
        _exit(9);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* a block overrun in a zone made under VRT_VM_CHECK=abort, in a child: 1
 * if the child ended by abort and its one line on stderr is the message,
 * with the address of the block the caller holds */
static int abort_child_ok(void)
{
    int fds[2], status = 0;
    char report[1024], want[256];
    unsigned long addr = 0;
    size_t n = 0;
    ssize_t got = 1;
    pid_t pid;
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
        setenv("VRT_VM_CHECK", "abort", 1);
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
    if (sscanf(report, "%%VRT-F-BADTAGVAL, zone \"ABORT$ZONE\": trailer of block 0x%lX damaged", &addr) != 1) return 0;
    snprintf(want, sizeof want, "%%VRT-F-BADTAGVAL, zone \"ABORT$ZONE\": trailer of block 0x%lX damaged\n", addr);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strcmp(report, want) == 0 && addr != 0;
}

static void test_lines(void)
{
    vrt$$line l;
    char show[SHOWBUF], line[512], want[512];
    unsigned int z = 0, zq = 0, zf = 0, zx = 0, st;
    int alg = LIB$K_VM_FIRST_FIT, arg = -5, n = 100, i, fds[2];
    unsigned int flags = LIB$M_VM_GET_FILL0 | LIB$M_VM_FREE_FILL0, ext = 8;
    uint64_t mapped, inuse, blocks;
    void *p = NULL, *q = NULL;
    $DESCRIPTOR(name, "SHOW$LINES");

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
    if (pipe(fds) == 0) {
        char back[32];
        ssize_t got;
        l.n = 0;
        vrt$$line_text(&l, "to the pipe");
        vrt$$line_write(&l, fds[1]);
        close(fds[1]);
        got = read(fds[0], back, sizeof back);
        close(fds[0]);
        CHECK(got == 12 && memcmp(back, "to the pipe\n", 12) == 0,
              "a line is written with its line end, and nothing else");
    }
    vrt$$line_write(&l, -1);
    CHECK(1, "a line to a descriptor that is none: the call returns");

    /* ---- LIB$SHOW_VM_ZONE, line by line ---- */
    st = lib$create_vm_zone(&z, &alg, &arg, &flags, &ext, NULL, NULL, NULL, NULL, NULL, &name, NULL, NULL);
    CHECK(st == SS$_NORMAL, "a zone: first fit with argument -5, two fill flags, 8 pagelets");
    lib$get_vm(&n, &p, &z);
    vrt$zone_stats(&z, &mapped, &inuse, &blocks);
    show[0] = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 1 }, collect_line, show) == SS$_NORMAL, "LIB$SHOW_VM_ZONE, detail 1");
    snprintf(want, sizeof want, "Zone Id = %u, Zone name = \"%s\" (kernel name %s)", z, "SHOW$LINES", "VMS:SHOW_LINES");
    CHECK(!strcmp(nth_line(show, 0, line, sizeof line), want), "line 1: id, name, kernel name");
    snprintf(want, sizeof want, "  Algorithm = LIB$K_VM_%s (argument %d), flags = %%X%02X, alignment = %zu",
             "FIRST_FIT", -5, flags, (size_t) 16);
    CHECK(!strcmp(nth_line(show, 1, line, sizeof line), want),
          "line 2: algorithm, a negative argument, flags as %X0A, alignment");
    snprintf(want, sizeof want, "  Extend = %zu pagelets, initial = %zu, page limit = %zu, protection = RW, no execute",
             (size_t) 8, (size_t) 0, (size_t) 0);
    CHECK(!strcmp(nth_line(show, 2, line, sizeof line), want), "line 3: the sizes in pagelets");
    snprintf(want, sizeof want, "  Bytes mapped = %llu, in use = %llu in %llu blocks, gets = %llu, frees = %llu",
             (unsigned long long) mapped, (unsigned long long) inuse, (unsigned long long) blocks, 1ULL, 0ULL);
    CHECK(!strcmp(nth_line(show, 3, line, sizeof line), want), "line 4: bytes and blocks as VRT$ZONE_STATS has them");
    {
        size_t hdr = 0;
        int trailer = 0;
        unsigned long long bad = 99;
        nth_line(show, 4, line, sizeof line);
        i = sscanf(line, "  Block header %zu bytes, trailer %d bytes, damaged blocks detected = %llu",
                   &hdr, &trailer, &bad);
        snprintf(want, sizeof want, "  Block header %zu bytes, trailer %d bytes, damaged blocks detected = %llu",
                 hdr, trailer, bad);
        CHECK(i == 3 && !strcmp(line, want) && hdr >= 16 && trailer == 16 && bad == 0,
              "line 5: header, trailer, no damage");
    }
    CHECK(nth_line(show, 5, line, sizeof line)[0] == 0, "detail 1 of a sound zone is these five lines");
    show[0] = 0;
    lib$show_vm_zone(&z, (int[]) { 0 }, collect_line, show);
    CHECK(nth_line(show, 0, line, sizeof line)[0] == 'Z' && nth_line(show, 1, line, sizeof line)[0] == 0,
          "detail 0 is the first line alone");
    {
        unsigned long a = 0;
        size_t len = 0;
        show[0] = 0;
        lib$show_vm_zone(&z, (int[]) { 2 }, collect_line, show);
        line_with(show, "  Area ", line, sizeof line);
        i = sscanf(line, "  Area 0x%lX, %zu bytes + guard page", &a, &len);
        snprintf(want, sizeof want, "  Area 0x%lX, %zu bytes + guard page", a, len);
        CHECK(i == 2 && !strcmp(line, want) && a != 0 && a % (unsigned long) sysconf(_SC_PAGESIZE) == 0
              && len == mapped, "detail 2: the area, its address in upper-case hexadecimal, its length");
    }
    {
        unsigned long a = 0;
        size_t len = 0;
        lib$get_vm(&n, &q, &z);
        lib$free_vm(&n, &p, &z);              /* a free block in front of one in use */
        show[0] = 0;
        lib$show_vm_zone(&z, (int[]) { 3 }, collect_line, show);
        line_with(show, "  Free block ", line, sizeof line);
        i = sscanf(line, "  Free block 0x%lX, %zu bytes", &a, &len);
        snprintf(want, sizeof want, "  Free block 0x%lX, %zu bytes", a, len);
        CHECK(i == 2 && !strcmp(line, want) && a != 0 && len >= (size_t) n, "detail 3: a free block, address and size");
        ((char *) q)[n] ^= 0x5A;              /* one byte behind the block in use */
        show[0] = 0;
        lib$show_vm_zone(&z, (int[]) { 1 }, collect_line, show);
        snprintf(want, sizeof want, "  DAMAGED block 0x%lX: trailer overwritten", (unsigned long) q);
        CHECK(!strcmp(line_with(show, "  DAMAGED block ", line, sizeof line), want),
              "a damaged block: the address the caller holds, and what was overwritten");
        ((char *) q)[n] ^= 0x5A;
        lib$free_vm(&n, &q, &z);
    }
    {
        int qalg = LIB$K_VM_QUICK_FIT, qarg = 8, small = 24, list = -1;
        size_t bs = 0;
        unsigned long long cnt = 0;
        void *s = NULL;
        lib$create_vm_zone(&zq, &qalg, &qarg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        lib$get_vm(&small, &s, &zq);
        lib$free_vm(&small, &s, &zq);
        show[0] = 0;
        lib$show_vm_zone(&zq, (int[]) { 3 }, collect_line, show);
        line_with(show, "  Lookaside list ", line, sizeof line);
        i = sscanf(line, "  Lookaside list %d: block size %zu, %llu blocks", &list, &bs, &cnt);
        snprintf(want, sizeof want, "  Lookaside list %d: block size %zu, %llu blocks", list, bs, cnt);
        CHECK(i == 3 && !strcmp(line, want) && list >= 0 && bs >= (size_t) small && cnt == 1,
              "detail 3: a lookaside list with the one block that was freed");
        /* that zone was made without a name: it is called by its number */
        snprintf(want, sizeof want, "Zone Id = %u, Zone name = \"ZONE_%u\" (kernel name VMS:ZONE_%u)", zq, zq, zq);
        CHECK(!strcmp(nth_line(show, 0, line, sizeof line), want), "a zone without a name is ZONE_<its number>");
    }

    /* ---- the action routine's answer ---- */
    g_refuse_at = 2;
    g_lines_seen = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 3 }, refuse_line, NULL) == LIB$_INVARG && g_lines_seen == 2,
          "an action routine that refuses the second line: its status is returned, and it is given no third");
    g_refuse_at = 0;
    g_lines_seen = 0;
    CHECK(lib$show_vm_zone(&z, (int[]) { 1 }, refuse_line, NULL) == SS$_NORMAL && g_lines_seen == 5,
          "one that takes every line: SS$_NORMAL, five lines");

    /* ---- without an action routine: the standard output, by the system call ---- */
    fflush(stdout);
    if (pipe(fds) == 0) {
        char back[512];
        ssize_t got = 0;
        int status = 0;
        pid_t pid = fork();
        if (pid == 0) {
            close(fds[0]);
            dup2(fds[1], 1);
            close(fds[1]);
            _exit(lib$show_vm_zone(&z, (int[]) { 0 }, NULL, NULL) == SS$_NORMAL ? 0 : 1);
        }
        close(fds[1]);
        if (pid > 0) {
            got = read(fds[0], back, sizeof back - 1);
            waitpid(pid, &status, 0);
        }
        close(fds[0]);
        if (got < 0) got = 0;
        back[got] = 0;
        snprintf(want, sizeof want, "Zone Id = %u, Zone name = \"SHOW$LINES\" (kernel name VMS:SHOW_LINES)\n", z);
        CHECK(pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strcmp(back, want),
              "without an action routine the line is on the standard output, with its line end");
    }

    /* ---- the environment, read without getenv ---- */
    {
        $DESCRIPTOR(fname, "FULL$CHECK");
        $DESCRIPTOR(xname, "NOT$FULL");
        setenv("VRT_VM_CHECK", "full", 1);
        lib$create_vm_zone(&zf, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &fname, NULL, NULL);
        unsetenv("VRT_VM_CHECK");
        show[0] = 0;
        lib$show_vm_zone(&zf, (int[]) { 1 }, collect_line, show);
        nth_line(show, 4, line, sizeof line);
        CHECK(strlen(line) > 27 && !strcmp(line + strlen(line) - 27, " (full check on every call)"),
              "VRT_VM_CHECK=full is found in the environment");
        /* names that only begin or end like it are other variables */
        setenv("VRT_VM_CHECK_X", "full", 1);
        setenv("XVRT_VM_CHECK", "full", 1);
        setenv("VRT_VM_CHEC", "full", 1);
        lib$create_vm_zone(&zx, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &xname, NULL, NULL);
        unsetenv("VRT_VM_CHECK_X");
        unsetenv("XVRT_VM_CHECK");
        unsetenv("VRT_VM_CHEC");
        show[0] = 0;
        lib$show_vm_zone(&zx, (int[]) { 1 }, collect_line, show);
        CHECK(!strstr(nth_line(show, 4, line, sizeof line), "full check"),
              "a variable whose name only begins or ends like it is not taken for it");
    }
    CHECK(abort_child_ok(), "VRT_VM_CHECK=abort: an overrun ends the process, with one line that names zone and block");
    {
        static const char *const e_memfd[] = { "VRT_ZONE_NAMING=memfd", NULL };
        static const char *const e_none[] = { "VRT_ZONE_NAMING=none", NULL };
        static const char *const e_empty[] = { NULL };
        static const char *const e_near[] = { "VRT_ZONE_NAMING_X=none", "XVRT_ZONE_NAMING=none", "VRT_ZONE_NAMIN=none",
                                              "VRT_ZONE_NAMING=memfd", NULL };
        static const char *const e_first[] = { "VRT_ZONE_NAMING=memfd", "VRT_ZONE_NAMING=none", NULL };
        CHECK(naming_child_ok("memfd", e_memfd),
              "VRT_ZONE_NAMING=memfd in a new process: the zone is a memory file of its name");
        CHECK(naming_child_ok("none", e_none),
              "VRT_ZONE_NAMING=none: the zone's memory has no name, and still passes its check");
        CHECK(naming_child_ok("any", e_empty),
              "a process without that variable (or with no environment at all) names as the kernel allows");
        CHECK(naming_child_ok("memfd", e_near), "the variable is found among others with names like it");
        CHECK(naming_child_ok("memfd", e_first), "of two entries of the name the first one counts, as with getenv");
    }

    /* ---- the kernel's table, when it is longer than one read ---- */
    {
        enum { PAGES = 400 };
        static void *m[PAGES];
        long ps = sysconf(_SC_PAGESIZE);
        size_t total = 0;
        FILE *f = fopen("/proc/self/maps", "r");
        $DESCRIPTOR(lname, "LATE$IN$TABLE");
        unsigned int zl = 0;
        /* single pages of alternating protection do not merge: each is a
         * line of the table of its own */
        for (i = 0; i < PAGES; i++)
            m[i] = mmap(NULL, (size_t) ps, (i & 1) ? PROT_READ : PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        lib$create_vm_zone(&zl, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &lname, NULL, NULL);
        lib$get_vm(&n, &p, &zl);
        if (f) {
            while (fgets(line, sizeof line, f)) total += strlen(line);
            fclose(f);
        }
        CHECK(total > 3 * 4096, "the table of mappings is longer than three reads of VMSRT's");
        CHECK(vrt$zone_check_nx(&zl) == SS$_NORMAL && vrt$zone_check_nx(&z) == SS$_NORMAL,
              "VRT$ZONE_CHECK_NX finds its mappings wherever they stand in it");
        for (i = 0; i < PAGES; i++)
            if (m[i] != MAP_FAILED) munmap(m[i], (size_t) ps);
        lib$free_vm(&n, &p, &zl);
        lib$delete_vm_zone(&zl);
    }
    lib$delete_vm_zone(&zx);
    lib$delete_vm_zone(&zf);
    lib$delete_vm_zone(&zq);
    lib$delete_vm_zone(&z);
}

int main(int argc, char **argv)
{
    /* started again by naming_child_ok, with an environment of its own */
    if (argc == 3 && !strcmp(argv[1], "--naming-child")) return naming_child(argv[2]);
    /* started again by env_child_ok: what the limit of ASTs was before the
     * child set its own, against the limit the parent expects */
    if (argc == 3 && strcmp(argv[1], "--astlm-child") == 0) {
        unsigned int prev = 0;
        vrt$set_astlm(7, &prev);
        return prev == (unsigned int) strtoul(argv[2], NULL, 10) ? 0 : 1;
    }
#ifndef VRT_FARM_DLM
    if (argc == 3 && strcmp(argv[1], "--lockspace-child") == 0) return lockspace_child(argv[2]);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    /* the SYNCSTS window is a timing parameter: under sanitizers the mock
     * DLM can take longer than the default 2 ms to answer */
    setenv("VRT_SYNCSTS_USEC", "50000", 0);
    test_notallpriv();
    test_setprv_rules();
    test_astlm_env(argv[0]);
#ifndef VRT_FARM_DLM
    test_lockspace_env(argv[0]);
#endif
    test_zones();
    test_zone_links();
    test_arrays();
    test_str();
    test_str_signals();
    test_lines();
    test_ast();
    test_acb();
    test_ast_modes();
    test_enq();
#ifndef VRT_FARM_DLM
    test_resource_names();
#endif
    test_cmode();
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
