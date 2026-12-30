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
 * farm_test.c (TEST ONLY) - the farm with several nodes in one process,
 * each with its own circuits on a loopback port: the crypto against the
 * published test vectors, forming, locks across nodes, value blocks,
 * blocking ASTs, a node that crashes, the quorum hang, a partition and
 * CLUEXIT, joining and leaving with the votes balanced, a wrong password,
 * the remastering of a resource to the node that uses it, and the state
 * of the process's own node as a program asks for it (VRT$FARM_STATE).
 * The farm's times are shortened (TIMVCFAIL 2 s, RECNXINTERVAL 1 s).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include "vrt_farm.h"
#include "descrip.h"
#include "ssdef.h"
#include "vrt$routines.h"
#include "vrt_int.h"      /* vrt$$fill: VMSRT's fill, not the C library's memset */

static int g_checks, g_fails, g_verbose;
#define CHECK(c, msg) do { g_checks++; if (c) printf("  ok   %s\n", msg); \
    else { g_fails++; printf("  FAIL %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

#define PWD "Test_Password$1"
static const char *g_pwd = PWD;     /* the password the nodes start with */

static unsigned int g_port;
static int g_no_msg;                /* a node is started without a message routine */

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static uint64_t now_ms(void)
{
    return vrt$$mono_ms();
}

/* ---- the crypto against RFC 8439, FIPS 180-2, RFC 4231, RFC 5869 ------- */
static int hex(const char *h, unsigned char *out)
{
    int n = 0;
    while (h[0] && h[1]) {
        unsigned int v;
        if (h[0] == ' ' || h[0] == ':') { h++; continue; }
        sscanf(h, "%2x", &v);
        out[n++] = (unsigned char) v;
        h += 2;
    }
    return n;
}

static void test_crypto(void)
{
    unsigned char k[64], n[12], m[256], c[256], t[16], e[256], o[64];
    vrt$$sha256 s;
    int ml, el;
    printf("== crypto: published test vectors\n");
    vrt$$sha256_init(&s);
    vrt$$sha256_add(&s, "abc", 3);
    vrt$$sha256_end(&s, o);
    hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", e);
    CHECK(memcmp(o, e, 32) == 0, "SHA-256(\"abc\") (FIPS 180-2)");
    vrt$$sha256_init(&s);
    vrt$$sha256_add(&s, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56);
    vrt$$sha256_end(&s, o);
    hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", e);
    CHECK(memcmp(o, e, 32) == 0, "SHA-256 of the 56-byte message (two blocks)");
    vrt$$fill(k, 0x0b, 20);
    vrt$$hmac_sha256(k, 20, "Hi There", 8, o);
    hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", e);
    CHECK(memcmp(o, e, 32) == 0, "HMAC-SHA-256 (RFC 4231 case 1)");
    {
        unsigned char ikm[22], salt[13], info[10], okm[42];
        vrt$$fill(ikm, 0x0b, 22);
        hex("000102030405060708090a0b0c", salt);
        hex("f0f1f2f3f4f5f6f7f8f9", info);
        vrt$$hkdf_sha256(ikm, 22, salt, 13, info, 10, okm, 42);
        hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", e);
        CHECK(memcmp(okm, e, 42) == 0, "HKDF-SHA-256 (RFC 5869 case 1)");
    }
    /* RFC 8439 2.8.2: the AEAD */
    hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", k);
    hex("070000004041424344454647", n);
    {
        static const char pt[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
                                 "for the future, sunscreen would be it.";
        unsigned char aad[12], back[256];
        ml = (int) sizeof pt - 1;
        hex("50515253c0c1c2c3c4c5c6c7", aad);
        vrt$$aead_seal(k, n, aad, 12, (const unsigned char *) pt, c, (size_t) ml, t);
        el = hex("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b"
                 "1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
                 "3ff4def08e4b7a9de576d26586cec64b6116", e);
        CHECK(el == ml && memcmp(c, e, (size_t) ml) == 0, "ChaCha20-Poly1305 ciphertext (RFC 8439 2.8.2)");
        hex("1ae10b594f09e26a7e902ecbd0600691", e);
        CHECK(memcmp(t, e, 16) == 0, "ChaCha20-Poly1305 tag (RFC 8439 2.8.2)");
        CHECK(vrt$$aead_open(k, n, aad, 12, c, back, (size_t) ml, t) && memcmp(back, pt, (size_t) ml) == 0,
              "it opens again");
        c[5] ^= 1;
        CHECK(!vrt$$aead_open(k, n, aad, 12, c, back, (size_t) ml, t), "one bit changed: it does not open");
        c[5] ^= 1;
        aad[0] ^= 1;
        CHECK(!vrt$$aead_open(k, n, aad, 12, c, back, (size_t) ml, t), "the associated data changed: neither");
    }
    /* RFC 8439 2.5.2: Poly1305 */
    hex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", k);
    vrt$$poly1305(k, (const unsigned char *) "Cryptographic Forum Research Group", 34, t);
    hex("a8061dc1305136c6c22b8baf0c0127a9", e);
    CHECK(memcmp(t, e, 16) == 0, "Poly1305 (RFC 8439 2.5.2)");
    (void) m;
}

/* ---- nodes in this process -------------------------------------------- */
typedef struct {
    vrt$$farm *f;
    char       name[16];
    char       addr[40];
    int        cluexit;            /* its CLUEXIT hook was called          */
    int        saved;              /* its save routine was called          */
    int        saved_empty;        /* ... with an empty configuration      */
    int        said_member;        /* its message routine got, byte for byte, the message that it is a member */
    char       cfg[FARM_CFGMAX + 1];
} tnode;

#define NMAX 6
static tnode g_n[NMAX + 1];

static void on_save(const struct dsc$descriptor *d, vms_arg_t prm)
{
    tnode *t = (tnode *) (uintptr_t) prm;
    if (d->dsc$w_length) {
        memcpy(t->cfg, d->dsc$a_pointer, d->dsc$w_length);
        t->cfg[d->dsc$w_length] = 0;
    }
    __atomic_add_fetch(&t->saved, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&t->saved_empty, d->dsc$w_length == 0, __ATOMIC_RELEASE);
}

static void on_msg(const struct dsc$descriptor *d, vms_arg_t prm)
{
    tnode *t = (tnode *) (uintptr_t) prm;
    char want[160];
    /* the message as snprintf wrote it (farm.c, console) */
    int n = snprintf(want, sizeof want, "%%CNXMAN, %s%s", "Now a farm member -- system ", t->name);
    if (d->dsc$w_length == (unsigned short) n && memcmp(d->dsc$a_pointer, want, (size_t) n) == 0)
        __atomic_store_n(&t->said_member, 1, __ATOMIC_RELEASE);
    if (g_verbose) printf("     [%s] %.*s\n", t->name, (int) d->dsc$w_length, d->dsc$a_pointer);
}

static void on_cluexit(vrt$$farm *f)
{
    int i;
    for (i = 1; i <= NMAX; i++)
        if (g_n[i].f == f) g_n[i].cluexit = 1;
}

static void addr_of(int i, char *out)
{
    sprintf(out, "127.0.0.1:%u", g_port + (unsigned int) i);
}

/* a configuration of nodes 1..n with the votes balanced by hand */
static void make_cfg(char *out, int n, unsigned int group)
{
    int i, voters = (n & 1) ? n : n - 1;
    size_t k = (size_t) sprintf(out, "group=%u;expected_votes=%d;recnxinterval=1;timvcfail=200;version=1",
                                group, voters);
    for (i = 1; i <= n; i++) {
        char a[40];
        addr_of(i, a);
        k += (size_t) sprintf(out + k, ";node=%d,N%d,%s,%d", i, i, a, (i == n && !(n & 1)) ? 0 : 1);
    }
}

static unsigned int start(int i, const char *cfg)
{
    tnode *t = &g_n[i];
    unsigned int st;
    vrt$$farm *f;
    sprintf(t->name, "N%d", i);
    addr_of(i, t->addr);
    t->cluexit = t->saved = t->saved_empty = t->said_member = 0;
    st = vrt$$farm_new(&f);
    if (!VRT$OK(st)) return st;
    f->save = on_save;
    f->msg = g_no_msg ? NULL : on_msg;
    f->prm = (vms_arg_t) (uintptr_t) t;
    f->cluexit = on_cluexit;
    t->f = f;
    st = vrt$$farm_run(f, t->name, cfg, strlen(cfg), g_pwd);
    if (!VRT$OK(st)) {
        vrt$$farm_stop_node(f, 1);
        vrt$$farm_free(f);
        t->f = NULL;
    }
    return st;
}

static void stop(int i, int abrupt)
{
    if (!g_n[i].f) return;
    vrt$$farm_stop_node(g_n[i].f, abrupt);
    vrt$$farm_free(g_n[i].f);
    g_n[i].f = NULL;
}

static int state_of(int i, farm_set *members, uint64_t *tn)
{
    int s;
    vrt$$farm *f = g_n[i].f;
    if (!f) return 0;
    vrt$$mutex_lock(&f->m);
    s = f->state;
    if (members) *members = f->members;
    if (tn) *tn = f->tn;
    vrt$$mutex_unlock(&f->m);
    return s;
}

/* all nodes in set s running with exactly the members s, the same transition */
static int formed(farm_set s)
{
    int i;
    uint64_t tn0 = 0;
    for (i = 1; i <= NMAX; i++) {
        farm_set m;
        uint64_t tn;
        if (!(s & FARM_BIT(i))) continue;
        if (state_of(i, &m, &tn) != F_RUNNING || m != s) return 0;
        if (tn0 && tn != tn0) return 0;
        tn0 = tn;
    }
    return 1;
}

static int wait_formed(farm_set s, int ms)
{
    uint64_t end = now_ms() + (uint64_t) ms;
    while (now_ms() < end) {
        if (formed(s)) return 1;
        sleep_ms(50);
    }
    return formed(s);
}

static int wait_state(int i, int state, int ms)
{
    uint64_t end = now_ms() + (uint64_t) ms;
    while (now_ms() < end) {
        if (state_of(i, NULL, NULL) == state) return 1;
        sleep_ms(50);
    }
    return state_of(i, NULL, NULL) == state;
}

static unsigned int votes_of(int i, int node, unsigned int *expected)
{
    unsigned int v;
    vrt$$farm *f = g_n[i].f;
    vrt$$mutex_lock(&f->m);
    v = f->node[node].id ? f->node[node].votes : 99;
    if (expected) *expected = f->expected_votes;
    vrt$$mutex_unlock(&f->m);
    return v;
}

static void cut(int a, int b, int on)
{
    vrt$$farm *fa = g_n[a].f, *fb = g_n[b].f;
    vrt$$mutex_lock(&fa->m);
    if (on) fa->cut |= FARM_BIT(b);
    else fa->cut &= ~FARM_BIT(b);
    vrt$$mutex_unlock(&fa->m);
    vrt$$mutex_lock(&fb->m);
    if (on) fb->cut |= FARM_BIT(a);
    else fb->cut &= ~FARM_BIT(a);
    vrt$$mutex_unlock(&fb->m);
}

/* ---- locks -------------------------------------------------------------- */
typedef struct {
    struct dlm_lksb lksb;
    char            lvb[32];
    volatile int    done;
    volatile int    bast;
} tlock;

/* the flags with release and acquire: what the AST routine's thread wrote
 * into the lock status block is seen once the flag is */
static void t_ast(void *arg)
{
    __atomic_add_fetch(&((tlock *) arg)->done, 1, __ATOMIC_RELEASE);
}

static void t_bast(void *arg)
{
    __atomic_add_fetch(&((tlock *) arg)->bast, 1, __ATOMIC_RELEASE);
}

static int t_wait(volatile int *flag, int ms)
{
    uint64_t end = now_ms() + (uint64_t) ms;
    while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE) && now_ms() < end) sleep_ms(10);
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE) != 0;
}

static int lock(int i, tlock *l, uint32_t mode, uint32_t flags, const char *name)
{
    l->done = 0;
    l->lksb.sb_lvbptr = l->lvb;
    return vrt$$farm_lock(g_n[i].f, mode, &l->lksb, flags, name, (unsigned int) strlen(name), t_ast, l, t_bast);
}

static int unlock(int i, tlock *l, uint32_t flags)
{
    l->done = 0;
    return vrt$$farm_unlock(g_n[i].f, l->lksb.sb_lkid, flags, &l->lksb, l, 1);
}

static unsigned int master_of(const char *name)
{
    int i;
    for (i = 1; i <= NMAX; i++) {
        vrt$$farm *f = g_n[i].f;
        unsigned int k;
        int has = 0;
        if (!f) continue;
        vrt$$mutex_lock(&f->m);
        for (k = 0; k < FARM_HASH && !has; k++) {
            farm_res *r;
            for (r = f->res[k]; r; r = r->hnext)
                if (!r->moved_to && r->nlen == strlen(name) && memcmp(r->name, name, r->nlen) == 0) has = 1;
        }
        vrt$$mutex_unlock(&f->m);
        if (has) return (unsigned int) i;
    }
    return 0;
}

/* ---- the tests -------------------------------------------------------------- */
static void test_form_and_lock(void)
{
    char cfg[2048];
    tlock a, b, c;
    int i;
    printf("== three nodes: forming, locks across nodes, value blocks, blocking ASTs\n");
    make_cfg(cfg, 3, 77);
    for (i = 1; i <= 3; i++) start(i, cfg);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3), 15000), "the three form a farm: one transition, "
          "all members");
    vrt$$fill(&a, 0, sizeof a);
    vrt$$fill(&b, 0, sizeof b);
    vrt$$fill(&c, 0, sizeof c);
    CHECK(lock(1, &a, DLM_LOCK_EX, DLM_LKF_VALBLK, "T:R1") == 0 && t_wait(&a.done, 5000) &&
          a.lksb.sb_status == 0, "N1: EX on R1 granted");
    CHECK(lock(2, &b, DLM_LOCK_EX, DLM_LKF_NOQUEUE, "T:R1") == 0 && t_wait(&b.done, 5000) &&
          b.lksb.sb_status == -EAGAIN, "N2: EX with NOQUEUE on R1: refused (-EAGAIN)");
    CHECK(lock(2, &b, DLM_LOCK_PR, DLM_LKF_VALBLK, "T:R1") == 0, "N2: PR on R1 queued");
    CHECK(t_wait(&a.bast, 5000), "N1: blocking AST for the PR of N2");
    memcpy(a.lvb, "value from N1", 14);
    CHECK(lock(1, &a, DLM_LOCK_NL, DLM_LKF_CONVERT | DLM_LKF_VALBLK, "T:R1") == 0 && t_wait(&a.done, 5000) &&
          a.lksb.sb_status == 0, "N1: converts to NL, writing the value block");
    CHECK(t_wait(&b.done, 5000) && b.lksb.sb_status == 0 && strcmp(b.lvb, "value from N1") == 0,
          "N2: PR granted with N1's value block");
    CHECK(lock(3, &c, DLM_LOCK_PR, DLM_LKF_VALBLK, "T:R1") == 0 && t_wait(&c.done, 5000) &&
          c.lksb.sb_status == 0 && strcmp(c.lvb, "value from N1") == 0, "N3: PR, the same value block");
    CHECK(unlock(2, &b, 0) == 0 && t_wait(&b.done, 5000), "N2 releases");
    CHECK(unlock(3, &c, 0) == 0 && t_wait(&c.done, 5000), "N3 releases");
    CHECK(unlock(1, &a, 0) == 0 && t_wait(&a.done, 5000), "N1 releases");
    sleep_ms(300);
    CHECK(master_of("T:R1") == 0, "the resource is gone everywhere with its last lock");
}

static void test_remaster(void)
{
    tlock a, b, c;
    int i, ok = 1;
    uint64_t end;
    printf("== remastering: the resource moves to the node that uses it\n");
    vrt$$fill(&a, 0, sizeof a);
    vrt$$fill(&b, 0, sizeof b);
    vrt$$fill(&c, 0, sizeof c);
    CHECK(lock(1, &a, DLM_LOCK_NL, DLM_LKF_VALBLK, "T:RM") == 0 && t_wait(&a.done, 5000) && master_of("T:RM") == 1,
          "N1: NL on RM, N1 masters it");
    CHECK(lock(3, &c, DLM_LOCK_NL, DLM_LKF_VALBLK, "T:RM") == 0 && t_wait(&c.done, 5000), "N3: NL on RM");
    end = now_ms() + 20000;
    for (i = 0; ok && master_of("T:RM") != 3 && now_ms() < end; i++) {
        ok = lock(3, &c, DLM_LOCK_EX, DLM_LKF_CONVERT | DLM_LKF_VALBLK, "T:RM") == 0 && t_wait(&c.done, 5000) &&
             c.lksb.sb_status == 0;
        snprintf(c.lvb, sizeof c.lvb, "written by N3 %d", i);
        ok = ok && lock(3, &c, DLM_LOCK_NL, DLM_LKF_CONVERT | DLM_LKF_VALBLK, "T:RM") == 0 &&
             t_wait(&c.done, 5000) && c.lksb.sb_status == 0;
        sleep_ms(50);
    }
    CHECK(ok, "N3 converts NL - EX - NL again and again, writing the value block");
    CHECK(master_of("T:RM") == 3, "the master moved to N3, which uses the resource");
    {
        char want[32];
        snprintf(want, sizeof want, "written by N3 %d", i - 1);
        CHECK(lock(1, &a, DLM_LOCK_PR, DLM_LKF_CONVERT | DLM_LKF_VALBLK, "T:RM") == 0 && t_wait(&a.done, 5000) &&
              a.lksb.sb_status == 0 && strcmp(a.lvb, want) == 0, "N1 converts its old lock: the newest value block");
        CHECK(lock(2, &b, DLM_LOCK_PR, DLM_LKF_VALBLK, "T:RM") == 0 && t_wait(&b.done, 5000) &&
              b.lksb.sb_status == 0 && strcmp(b.lvb, want) == 0, "N2, new: the same");
    }
    CHECK(unlock(1, &a, 0) == 0 && t_wait(&a.done, 5000), "N1 releases (through the new master)");
    CHECK(unlock(2, &b, 0) == 0 && t_wait(&b.done, 5000), "N2 releases");
    CHECK(unlock(3, &c, 0) == 0 && t_wait(&c.done, 5000), "N3 releases");
    sleep_ms(300);
    CHECK(master_of("T:RM") == 0, "the resource is gone everywhere");
}

static void test_crash(void)
{
    tlock a, b;
    unsigned int m;
    int owner, waiter;
    printf("== a node crashes: its locks go, a value block it held in EX is not valid\n");
    vrt$$fill(&a, 0, sizeof a);
    vrt$$fill(&b, 0, sizeof b);
    /* N1 takes the first lock, so masters the resource; the owner of the
     * EX lock is another node */
    CHECK(lock(1, &a, DLM_LOCK_NL, 0, "T:R2") == 0 && t_wait(&a.done, 5000), "N1: NL on R2 (masters it)");
    m = master_of("T:R2");
    owner = m == 2 ? 3 : 2;          /* not the master, and not N1 */
    waiter = owner == 2 ? 3 : 2;
    {
        tlock e;
        vrt$$fill(&e, 0, sizeof e);
        CHECK(lock(owner, &e, DLM_LOCK_EX, DLM_LKF_VALBLK, "T:R2") == 0 && t_wait(&e.done, 5000) &&
              e.lksb.sb_status == 0, "the owner: EX on R2");
        CHECK(lock(waiter, &b, DLM_LOCK_PR, DLM_LKF_VALBLK, "T:R2") == 0, "another node waits with PR");
        sleep_ms(200);
        CHECK(!b.done, "... and waits");
        stop(owner, 1);
        CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(waiter), 15000), "the farm goes on without the crashed node");
        CHECK(t_wait(&b.done, 10000) && b.lksb.sb_status == 0, "the waiter is granted");
        CHECK(b.lksb.sb_flags & DLM_SBF_VALNOTVALID, "the value block is marked not valid (VALNOTVALID)");
    }
    unlock(waiter, &b, 0);
    t_wait(&b.done, 5000);
    unlock(1, &a, 0);
    t_wait(&a.done, 5000);
    /* the crashed node comes back */
    {
        char cfg[2048];
        make_cfg(cfg, 3, 77);
        start(owner, cfg);
    }
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3), 15000), "it comes back as a member");
}

static void test_quorum_hang(void)
{
    tlock a;
    char cfg[2048];
    printf("== quorum lost: activity blocked until quorum is back\n");
    vrt$$fill(&a, 0, sizeof a);
    stop(2, 1);
    stop(3, 1);
    CHECK(wait_state(1, F_HUNG, 15000), "N1 alone: Quorum lost, blocking activity");
    CHECK(lock(1, &a, DLM_LOCK_EX, 0, "T:R3") == 0, "N1: EX on R3 asked");
    sleep_ms(1000);
    CHECK(!a.done, "... nothing is granted without quorum");
    make_cfg(cfg, 3, 77);
    start(2, cfg);
    CHECK(t_wait(&a.done, 15000) && a.lksb.sb_status == 0, "N2 back: Quorum regained, the lock granted");
    unlock(1, &a, 0);
    t_wait(&a.done, 5000);
    start(3, cfg);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3), 15000), "N3 back");
}

static void test_partition(void)
{
    printf("== a partition: the majority goes on, the node cut off hangs, then CLUEXIT\n");
    cut(3, 1, 1);
    cut(3, 2, 1);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2), 15000), "N1 and N2 remove N3");
    CHECK(wait_state(3, F_HUNG, 15000), "N3 has no quorum: it hangs, as VMS");
    cut(3, 1, 0);
    cut(3, 2, 0);
    {
        uint64_t end = now_ms() + 15000;
        while (!g_n[3].cluexit && now_ms() < end) sleep_ms(50);
    }
    CHECK(g_n[3].cluexit, "the circuits back: N3 hears the farm went on without it - CLUEXIT");
    stop(3, 1);
    {
        char cfg[2048];
        make_cfg(cfg, 3, 77);
        start(3, cfg);
    }
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3), 15000), "restarted, N3 is a member again");
    stop(1, 0);
    stop(2, 0);
    stop(3, 0);
}

static unsigned int dsc_set(struct dsc$descriptor *d, char *buf, unsigned short cap)
{
    d->dsc$w_length = cap;
    d->dsc$b_dtype = DSC$K_DTYPE_T;
    d->dsc$b_class = DSC$K_CLASS_S;
    d->dsc$a_pointer = buf;
    return 0;
}

static void dsc_text(struct dsc$descriptor *d, const char *t)
{
    d->dsc$w_length = (unsigned short) strlen(t);
    d->dsc$b_dtype = DSC$K_DTYPE_T;
    d->dsc$b_class = DSC$K_CLASS_S;
    d->dsc$a_pointer = (char *) t;
}

static unsigned int group_of(const char *cfg)
{
    return (unsigned int) atoi(cfg + 6);
}

/* trims a fixed descriptor's text filled with blanks */
static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
}

static unsigned int do_join(int i, const char *member_addr, unsigned int group, const char *pwd, char *cfg_out)
{
    struct dsc$descriptor dn, da, dm, dp, dc;
    char name[16], addr[40];
    unsigned int st;
    sprintf(name, "N%d", i);
    addr_of(i, addr);
    dsc_text(&dn, name);
    dsc_text(&da, addr);
    dsc_text(&dm, member_addr);
    dsc_text(&dp, pwd);
    vrt$$fill(cfg_out, 0, FARM_CFGMAX + 1);
    dsc_set(&dc, cfg_out, FARM_CFGMAX);
    st = vrt$farm_join(&dn, &da, &dm, group, &dp, &dc);
    cfg_out[FARM_CFGMAX] = 0;
    trim(cfg_out);
    return st;
}

/* The configuration's text taken apart with sscanf and written again with
 * the formats farm.c had: 1 if that is the same text, byte for byte. A
 * number that is not plain decimal - a blank or a sign in front, digits of
 * another base - is read differently or not at all, and the text written
 * again is then another one. */
static int cfg_as_snprintf(const char *cfg)
{
    static char again[FARM_CFGMAX + 1];
    unsigned int group = 0, expected = 0, recnx = 0, timvcfail = 0, version = 0, id = 0, votes = 0;
    char name[64], addr[160];
    const char *p = cfg;
    size_t k;
    int used = 0;
    if (sscanf(p, "group=%u;expected_votes=%u;recnxinterval=%u;timvcfail=%u;version=%u%n", &group, &expected, &recnx,
               &timvcfail, &version, &used) != 5) return 0;
    k = (size_t) snprintf(again, sizeof again, "group=%u;expected_votes=%u;recnxinterval=%u;timvcfail=%u;version=%u",
                          group, expected, recnx, timvcfail, version);
    p += used;
    while (*p && k < sizeof again) {
        used = 0;
        if (sscanf(p, ";node=%u,%63[^,],%159[^,],%u%n", &id, name, addr, &votes, &used) != 4) return 0;
        k += (size_t) snprintf(again + k, sizeof again - k, ";node=%u,%s,%s,%u", id, name, addr, votes);
        p += used;
    }
    return strcmp(again, cfg) == 0;
}

/* ================================================================== */
/* The farm's text - its configuration, its listing, its messages. snprintf
 * wrote them up to the server's 1.0.1910; since then they are put together
 * by VMSRT's own line routines. The nodes of a farm send the configuration
 * to each other and read it again, and a program reads the listing, so
 * each has to be what it was, byte for byte: the oracle is the C library's
 * snprintf with the formats farm.c had. */
/* ---- the process's own node --------------------------------------------- */
static int g_own_lost;              /* its connection manager said "Quorum lost" */

static void on_own_msg(const struct dsc$descriptor *d, vms_arg_t prm)
{
    static const char lost[] = "%CNXMAN, Quorum lost, blocking activity";
    (void) prm;
    if (d->dsc$w_length == sizeof lost - 1 && memcmp(d->dsc$a_pointer, lost, sizeof lost - 1) == 0)
        __atomic_store_n(&g_own_lost, 1, __ATOMIC_RELEASE);
    if (g_verbose) printf("     [own] %.*s\n", (int) d->dsc$w_length, d->dsc$a_pointer);
}

static int wait_own(unsigned int state, int ms)
{
    uint64_t end = now_ms() + (uint64_t) ms;
    while (vrt$farm_state() != state && now_ms() < end) sleep_ms(50);
    return vrt$farm_state() == state;
}

/* The node a program has: started with VRT$FARM_START, the one of the
 * process. It is N1 of three, and the other two are nodes of this test:
 * the state a program is told, step by step - alone without quorum,
 * member, both others gone, one back, stopped. A process has one such
 * node and starts it once, so this is the only test that does. */
static void test_state(void)
{
    struct dsc$descriptor dn, dc, dp;
    char cfg[2048];
    unsigned int st;
    printf("== VRT$FARM_STATE: the state of the process's own node, as a number\n");
    g_pwd = PWD;
    CHECK(vrt$farm_state() == 0 && vrt$farm_state() == 0,
          "a process that is no node of a farm: 0 - and asking does not make it one");
    make_cfg(cfg, 3, 78);
    dsc_text(&dn, "N1");
    dsc_text(&dc, cfg);
    dsc_text(&dp, PWD);
    st = vrt$farm_start(&dn, &dc, &dp, NULL, on_own_msg, 0);
    if (!VRT$OK(st)) printf("     start status 0x%x\n", st);
    CHECK(VRT$OK(st) && vrt$farm_state() == VRT$K_FARM_FORMING,
          "VRT$FARM_START, alone of three: FORMING - it waits to form or join the farm");
    start(2, cfg);
    start(3, cfg);
    CHECK(wait_own(VRT$K_FARM_MEMBER, 15000), "N2 and N3 up: MEMBER");
    CHECK(!__atomic_load_n(&g_own_lost, __ATOMIC_ACQUIRE), "... and no quorum was lost on the way");
    stop(2, 1);
    stop(3, 1);
    CHECK(wait_own(VRT$K_FARM_QUORUM_LOST, 15000), "both gone: QUORUM LOST");
    CHECK(t_wait(&g_own_lost, 5000), "... the state of \"%CNXMAN, Quorum lost, blocking activity\"");
    start(2, cfg);
    CHECK(wait_own(VRT$K_FARM_MEMBER, 15000), "N2 back: MEMBER again - quorum regained");
    st = vrt$farm_stop();
    CHECK(VRT$OK(st) && vrt$farm_state() == VRT$K_FARM_STOPPED, "VRT$FARM_STOP: STOPPED");
    stop(2, 0);
}

static void test_text(void)
{
    /* a node that is configured and not there: an id of two digits, a
     * name that fills its column and an address wider than its column */
    static const char far_name[] = "ABCDEFGHIJKLMNO";
    static const char far_addr[] = "[0000:0000:0000:0000:0000:0000:0000:0001]:65001";
    struct dsc$descriptor qn, qc, qp, qt;
    char cfg[2048], want[4096], view[4096], err[2048], joined[FARM_CFGMAX + 1];
    farm_set three = FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3);
    unsigned int st = 0, group = 4077, started[4] = { 0, 0, 0, 0 };
    uint64_t tn = 0, end;
    size_t k;
    int i, same_view = 0, fds[2], keep, got_line = 0;
    ssize_t r;

    printf("== the farm's text: its configuration, its listing, its messages\n");
    make_cfg(cfg, 3, group);
    k = strlen(cfg);
    snprintf(cfg + k, sizeof cfg - k, ";node=%u,%s,%s,%u", 12u, far_name, far_addr, 0u);
    for (i = 1; i <= 3; i++) vrt$$fill(g_n[i].cfg, 0, sizeof g_n[i].cfg);
    /* A node that does not start - its port taken by another program, say -
     * is said here, with its status: the checks behind it then fail for
     * that reason, and not for one of the text's. */
    for (i = 1; i <= 3; i++) {
        started[i] = start(i, cfg);
        if (!VRT$OK(started[i])) printf("     N%d does not start: status %u (0x%x), address %s\n", i, started[i],
                                        started[i], g_n[i].addr);
    }
    CHECK(VRT$OK(started[1]) && VRT$OK(started[2]) && VRT$OK(started[3]), "three nodes start");
    CHECK(wait_formed(three, 15000), "... and form a farm; a fourth is configured and not there");

    /* ---- a message ---- */
    end = now_ms() + 5000;
    while (now_ms() < end && !__atomic_load_n(&g_n[2].said_member, __ATOMIC_ACQUIRE)) sleep_ms(50);
    CHECK(__atomic_load_n(&g_n[2].said_member, __ATOMIC_ACQUIRE),
          "a message of the connection manager is what snprintf wrote: \"%CNXMAN, Now a farm member -- system N2\"");

    /* ---- the listing, as N3 gives it to who asks from outside ---- */
    dsc_text(&qn, "n3");
    dsc_text(&qc, cfg);
    dsc_text(&qp, g_pwd);
    end = now_ms() + 5000;
    while (now_ms() < end && !same_view) {
        state_of(3, NULL, &tn);
        k = (size_t) snprintf(want, sizeof want,
                              "Farm: node %s, %s, transition %llu, group %u, EXPECTED_VOTES %u, QUORUM %u, votes %u\n",
                              "N3", "MEMBER", (unsigned long long) tn, group, 3u, 2u, 3u);
        for (i = 1; i <= 3; i++)
            k += (size_t) snprintf(want + k, sizeof want - k, "  %2u %-15s %-40s votes %u %-6s %s\n", (unsigned int) i,
                                   g_n[i].name, g_n[i].addr, 1u, "MEMBER", i == 3 ? "this node" : "circuit open");
        snprintf(want + k, sizeof want - k, "  %2u %-15s %-40s votes %u %-6s %s\n", 12u, far_name, far_addr, 0u, "-",
                 "no circuit");
        vrt$$fill(view, 0, sizeof view);
        dsc_set(&qt, view, sizeof view - 1);
        st = vrt$farm_query(&qn, &qc, &qp, &qt);
        trim(view);
        same_view = VRT$OK(st) && strcmp(view, want) == 0;
        if (!same_view) sleep_ms(100);
    }
    if (!same_view && g_verbose) printf("     wanted:\n%s     got:\n%s", want, view);
    CHECK(same_view, "the listing is, byte for byte, what snprintf writes: an id in two columns, a name in 15, "
          "an address in 40 and a wider one not cut");

    /* ---- the configuration a node keeps: it is saved when it changes ----
     * A fourth node joins, the members agree on the new configuration and
     * each is handed its text. The votes are the farm's to balance, so the
     * text is not predicted here: it is taken apart and written again with
     * the formats farm.c had (cfg_as_snprintf). */
    for (i = 1; i <= 4; i++) vrt$$fill(g_n[i].cfg, 0, sizeof g_n[i].cfg);
    st = do_join(4, g_n[1].addr, group, g_pwd, joined);
    end = now_ms() + 5000;
    while (now_ms() < end && !__atomic_load_n(&g_n[1].saved, __ATOMIC_ACQUIRE)) sleep_ms(50);
    snprintf(want, sizeof want, ";node=%u,%s,%s,", 12u, far_name, far_addr);
    CHECK(VRT$OK(st) && __atomic_load_n(&g_n[1].saved, __ATOMIC_ACQUIRE) && cfg_as_snprintf(g_n[1].cfg) &&
          strstr(g_n[1].cfg, ";version=2;") && strstr(g_n[1].cfg, ",N4,") && strstr(g_n[1].cfg, want),
          "the configuration a node saves is, byte for byte, the text snprintf writes for it");
    CHECK(joined[0] && strcmp(joined, g_n[1].cfg) == 0, "... and the one the node that joins is given is the same text");
    for (i = 1; i <= 3; i++) stop(i, 0);

    /* ---- a program without a message routine: the standard error stream ---- */
    fflush(stderr);
    keep = dup(2);
    if (keep >= 0 && pipe(fds) == 0) {
        dup2(fds[1], 2);
        close(fds[1]);
        make_cfg(cfg, 1, group + 1);
        g_no_msg = 1;
        start(1, cfg);
        g_no_msg = 0;
        wait_formed(FARM_BIT(1), 10000);
        sleep_ms(300);                      /* the dispatch thread writes the message */
        stop(1, 0);
        dup2(keep, 2);
        close(keep);
        /* the write ends of the pipe are closed: the read ends at what was written */
        k = 0;
        do {
            r = read(fds[0], err + k, sizeof err - 1 - k);
            if (r > 0) k += (size_t) r;
        } while (r > 0 && k + 1 < sizeof err);
        err[k] = 0;
        close(fds[0]);
        {
            const char *p = strstr(err, "%CNXMAN, Now a farm member -- system N1\n");
            got_line = p != NULL && (p == err || p[-1] == '\n');
        }
        if (!got_line && g_verbose) printf("     on the standard error stream:\n%s", err);
    }
    CHECK(got_line,
          "a node without a message routine writes its message to the standard error stream, a line of its own");
}

static void test_join_leave(void)
{
    struct dsc$descriptor dn, da, dc, dp;
    char cfg[FARM_CFGMAX + 1], pwd[40], c2[FARM_CFGMAX + 1], a1[40];
    unsigned int st, group, e;
    int i;
    printf("== create, join through any member, votes balanced, leave\n");
    dsc_text(&dn, "n1");
    addr_of(1, a1);
    dsc_text(&da, a1);
    vrt$$fill(cfg, 0, sizeof cfg);
    vrt$$fill(pwd, 0, sizeof pwd);
    dsc_set(&dc, cfg, FARM_CFGMAX);
    dsc_set(&dp, pwd, 31);
    st = vrt$farm_create(&dn, &da, &dc, &dp);
    trim(cfg);
    trim(pwd);
    CHECK(VRT$OK(st) && strlen(pwd) == 31 && strstr(cfg, "expected_votes=1;") && strstr(cfg, ",N1,"),
          "VRT$FARM_CREATE: one node, EXPECTED_VOTES 1, a 31-character password");
    /* the configuration's times shortened for the test */
    {
        static const char vms[] = "recnxinterval=20;timvcfail=1600";
        char *p = strstr(cfg, vms), rest[FARM_CFGMAX];
        if (p) {
            strcpy(rest, p + sizeof vms - 1);
            snprintf(p, sizeof cfg - (size_t) (p - cfg), "recnxinterval=1;timvcfail=200%s", rest);
        }
    }
    group = group_of(cfg);
    for (i = 1; i <= NMAX; i++) {
        vrt$$fill(g_n[i].cfg, 0, sizeof g_n[i].cfg);
    }
    /* the password is case-insensitive, as VMS's */
    g_pwd = pwd;
    start(1, cfg);
    CHECK(wait_formed(FARM_BIT(1), 10000), "N1 alone is a farm: one vote, quorum 1");
    {
        char low[40];
        for (i = 0; pwd[i]; i++) low[i] = (char) (pwd[i] >= 'A' && pwd[i] <= 'Z' ? pwd[i] + 32 : pwd[i]);
        low[i] = 0;
        st = do_join(2, a1, group, "WRONGPASSWORD", c2);
        CHECK(st == SS$_NOPRIV, "a wrong password: SS$_NOPRIV");
        st = do_join(2, a1, group + 1 > 4095 ? 1 : group + 1, pwd, c2);
        CHECK(st == SS$_NOPRIV, "a wrong group number: SS$_NOPRIV");
        st = do_join(2, a1, group, low, c2);
        if (!VRT$OK(st)) printf("     join status %u (0x%x)\n", st, st);
    }
    CHECK(VRT$OK(st) && strstr(c2, ",N2,"), "N2 joins through N1 (password in lower case)");
    CHECK(g_n[1].saved && strstr(g_n[1].cfg, ",N2,"), "N1 was told to keep the new configuration");
    start(2, c2);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2), 15000), "N1 and N2 form");
    CHECK(votes_of(1, 1, &e) == 1 && votes_of(1, 2, NULL) == 0 && e == 1,
          "two nodes: N1 votes, N2 does not, EXPECTED_VOTES 1 (two nodes are not a cluster)");
    st = do_join(3, g_n[2].addr, group, pwd, c2);
    CHECK(VRT$OK(st) && strstr(c2, ",N3,"), "N3 joins through N2 - any member, no master");
    start(3, c2);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3), 15000), "three members");
    CHECK(votes_of(1, 1, &e) == 1 && votes_of(1, 2, NULL) == 1 && votes_of(1, 3, NULL) == 1 && e == 3,
          "three nodes: all vote, EXPECTED_VOTES 3");
    {
        struct dsc$descriptor qn, qc, qp, qt;
        char view[8192];
        vrt$$fill(view, 0, sizeof view);
        dsc_text(&qn, "n3");
        dsc_text(&qc, g_n[1].cfg);
        dsc_text(&qp, pwd);
        dsc_set(&qt, view, sizeof view - 1);
        st = vrt$farm_query(&qn, &qc, &qp, &qt);
        CHECK(VRT$OK(st) && strstr(view, "Farm: node N3, MEMBER") && strstr(view, "EXPECTED_VOTES 3, QUORUM 2"),
              "VRT$FARM_QUERY: N3's view of the farm, asked from outside");
        dsc_text(&qp, "WRONG");
        st = vrt$farm_query(&qn, &qc, &qp, &qt);
        CHECK(st == SS$_NOPRIV, "... not without the password");
    }
    st = do_join(4, g_n[3].addr, group, pwd, c2);
    CHECK(VRT$OK(st), "N4 joins");
    start(4, c2);
    CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(2) | FARM_BIT(3) | FARM_BIT(4), 15000), "four members");
    CHECK(votes_of(2, 4, &e) == 0 && e == 3, "four nodes: N4 without a vote, EXPECTED_VOTES 3 (odd)");
    st = do_join(4, g_n[1].addr, group, pwd, c2);
    CHECK(VRT$OK(st), "joining again is no error");
    /* leave while running */
    {
        struct dsc$descriptor dl, dlc;
        dsc_text(&dl, "N2");
        dsc_text(&dlc, g_n[1].cfg);
        dsc_text(&dp, pwd);
        st = vrt$farm_leave(&dl, &dlc, &dp);
        if (!VRT$OK(st)) printf("     leave status 0x%x\n", st);
        CHECK(VRT$OK(st), "VRT$FARM_LEAVE of N2 while it runs");
        {
            uint64_t end = now_ms() + 5000;
            while (!__atomic_load_n(&g_n[2].saved_empty, __ATOMIC_ACQUIRE) && now_ms() < end) sleep_ms(20);
        }
        CHECK(wait_state(2, F_STOPPED, 5000) && g_n[2].saved_empty,
              "N2 stops being a member, its program is told to forget the farm");
        CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(3) | FARM_BIT(4), 15000), "N1, N3, N4 go on");
        CHECK(votes_of(1, 4, &e) == 1 && e == 3 && votes_of(1, 2, NULL) == 99,
              "three nodes again: N4 votes now, N2 is not in the configuration");
        stop(2, 0);
        /* a node gone for good */
        stop(4, 1);
        CHECK(wait_formed(FARM_BIT(1) | FARM_BIT(3), 15000), "N4 crashed: removed from the membership");
        dsc_text(&dl, "N4");
        dsc_text(&dlc, g_n[1].cfg);
        st = vrt$farm_leave(&dl, &dlc, &dp);
        CHECK(VRT$OK(st), "VRT$FARM_LEAVE of N4, which is down, through the others");
        sleep_ms(500);
        CHECK(votes_of(1, 4, NULL) == 99 && votes_of(1, 3, &e) == 0 && e == 1,
              "N1 and N3 remain: N1 votes, N3 does not");
        dsc_text(&dl, "N9");
        dsc_text(&dlc, g_n[1].cfg);
        st = vrt$farm_leave(&dl, &dlc, &dp);
        if (st != SS$_NOSUCHNODE) printf("     leave status 0x%x\n", st);
        CHECK(st == SS$_NOSUCHNODE, "a node that is not in the farm: SS$_NOSUCHNODE");
    }
    stop(1, 0);
    stop(3, 0);
}

int main(int argc, char **argv)
{
    const char *only = NULL;
    int i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) g_verbose = 1;
        else only = argv[i];
    }
    /* The ports of the nodes: by the number of the process, so that two
     * runs at the same time do not meet - and below 32768. From there on
     * Linux takes the ports it gives to outgoing connections
     * (ip_local_port_range), and a node whose port such a connection of
     * any program holds at that moment does not start: seen once, on
     * 2026-12-28, when the ports went up to 60998. */
    g_port = 21000u + (unsigned int) (getpid() % 1400) * 8u;
    setvbuf(stdout, NULL, _IONBF, 0);
#define RUN(n, fn) do { if (!only || strcmp(only, n) == 0) fn(); } while (0)
    RUN("crypto", test_crypto);
    if (!only || strcmp(only, "nodes") == 0) {
        test_form_and_lock();
        test_remaster();
        test_crash();
        test_quorum_hang();
        test_partition();
    }
    RUN("state", test_state);
    RUN("text", test_text);
    RUN("join", test_join_leave);
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
