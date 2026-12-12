/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_new_test.c - a new section through cobalt (onepkg.c,
 * one_pkg_new_section): the Put Changes request that makes one.
 *
 * Checked here, on the request itself:
 *   1. it is made, and begins as a request does - versions 12 and 11, the
 *      request's signature - and its sub-request is a Put Changes (type 5)
 *      whose expected storage index is null and whose flags have A (Imply
 *      Null Expected if No Mapping), D and G;
 *   2. the same random bytes and arguments give the same request, byte for
 *      byte (nothing else goes into it), and another name another one;
 *   3. what it must refuse: no name, a name of an odd number of bytes, no
 *      random bytes - each with a reason and nothing returned.
 * What is inside - the header cell, the section's two objects, the storage
 * manifest and index - is checked by one_new_check.py on the request this
 * test writes (--out): it applies the request as a host does and reads
 * what the host then holds. What neither can check is SharePoint itself.
 *
 * Libc harness; the writer it drives is pure vmsrt.
 *   ./one_new_test --out request.bin [--name "Name.one"]
 * The name is given in UTF-8 (ASCII and two-byte characters, which is what
 * the test uses) and written to the request in UTF-16LE.
 */
#include "onepkg.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* xorshift64*, as in one_edit_test: repeatable GUIDs */
static uint64_t rng_state;
static int test_rnd(struct dsc$descriptor *out)
{
    uint8_t *b = (uint8_t *) out->dsc$a_pointer;
    size_t i, n = out->dsc$w_length;
    for (i = 0; i < n; i++) {
        rng_state ^= rng_state >> 12; rng_state ^= rng_state << 25; rng_state ^= rng_state >> 27;
        b[i] = (uint8_t) ((rng_state * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return 1;
}
static int dead_rnd(struct dsc$descriptor *out) { (void) out; return 0; }

static int fails;
#define CHECK(cond, what) do { if (cond) printf("  ok   %s\n", what); else { printf("  FAIL %s\n", what); fails++; } } while (0)

/* UTF-8 (one and two byte sequences) to UTF-16LE; 0 for anything else */
static size_t utf16(const char *z, uint8_t *out, size_t cap)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *) z;
    while (*p) {
        unsigned c;
        if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { c = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu); p += 2; }
        else return 0;
        if (n + 2 > cap) return 0;
        out[n++] = (uint8_t) c;
        out[n++] = (uint8_t) (c >> 8);
    }
    return n;
}

/* the request for name, from a fresh random state */
static unsigned int make(const uint8_t *name, size_t len, one_rand_fn rnd, struct dsc64$descriptor *out,
                         const struct dsc$descriptor **why)
{
    rng_state = 0x9E3779B97F4A7C15ull;
    /* 2026-12-12 12:00 UTC as a FILETIME; a colour of OneNote's light blue */
    return one_pkg_new_section(0, rnd, T64(name, len), 134098992000000000ull, 0x00E4A88Au, out, why);
}

int main(int argc, char **argv)
{
    static const uint8_t head[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
    const char *outpath = NULL, *zname = "Neuer Abschnitt \xC3\xA4.one";
    uint8_t name[512], other[512];
    size_t nlen, olen, i;
    struct dsc64$descriptor req, again, alt, none;
    const struct dsc$descriptor *why = NULL;
    const uint8_t *b;
    unsigned int st;
    int a;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--out") && a + 1 < argc) outpath = argv[++a];
        else if (!strcmp(argv[a], "--name") && a + 1 < argc) zname = argv[++a];
    }
    printf("== a new section through cobalt (one_pkg_new_section)\n");
    nlen = utf16(zname, name, sizeof name);
    olen = utf16("Another.one", other, sizeof other);
    if (!nlen) { printf("  FAIL the name is not UTF-8 of one and two byte characters\n"); return 1; }

    st = make(name, nlen, test_rnd, &req, &why);
    b = (const uint8_t *) req.dsc64$pq_pointer;
    CHECK(st == ONE_S_OK && req.dsc64$q_length > 200 && !memcmp(b, head, sizeof head),
          "the request is made, and begins as a request does (versions 12 and 11, the request's signature)");
    /* after the head (50 bytes: versions, signature, Request Start, User
     * Agent): the sub-request's start - a 32-bit header (type 0x42 does not
     * fit the 16-bit form), compound, its three compact numbers: id 1, type 5
     * (Put Changes), priority 0 - as the specification's example writes one;
     * then the Put Changes header (32-bit, type 0x5A, length 19), its storage
     * index (17 bytes: a number under 32 under the request's GUID), the null
     * expected index (one zero byte) and the flags */
    if (st == ONE_S_OK) {
        static const uint8_t sub[11] = { 0x16, 0x02, 0x06, 0x00, 0x03, 0x0B, 0x00, 0xD2, 0x02, 0x26, 0x00 };
        int ok = req.dsc64$q_length > 80 && !memcmp(b + 50, sub, sizeof sub);
        CHECK(ok && (b[61] & 7u) == 4u && b[78] == 0x00 && b[79] == 0x49,
              "... one Put Changes sub-request: a storage index of its own, no expected storage index (null), flags "
              "A, D and G (0x49)");
    }
    st = make(name, nlen, test_rnd, &again, &why);
    CHECK(st == ONE_S_OK && again.dsc64$q_length == req.dsc64$q_length &&
          !memcmp(again.dsc64$pq_pointer, req.dsc64$pq_pointer, (size_t) req.dsc64$q_length),
          "the same random bytes, name, time and colour give the same request, byte for byte");
    st = make(other, olen, test_rnd, &alt, &why);
    i = alt.dsc64$q_length < req.dsc64$q_length ? (size_t) alt.dsc64$q_length : (size_t) req.dsc64$q_length;
    CHECK(st == ONE_S_OK && memcmp(alt.dsc64$pq_pointer, req.dsc64$pq_pointer, i) != 0,
          "another name gives another request (its CRC is in the header cell and in its identities)");

    why = NULL;
    st = make(name, 0, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no name: refused, with a reason, nothing returned");
    why = NULL;
    st = make(name, 3, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "a name of an odd number of bytes (no UTF-16): refused, with a reason, nothing returned");
    why = NULL;
    st = make(name, nlen, dead_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "no random bytes: refused, with a reason, nothing returned");

    if (outpath && req.dsc64$pq_pointer) {
        FILE *f = fopen(outpath, "wb");
        if (f) { fwrite(req.dsc64$pq_pointer, 1, (size_t) req.dsc64$q_length, f); fclose(f); printf("       wrote %s\n", outpath); }
        else { printf("  FAIL cannot write %s\n", outpath); fails++; }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (again.dsc64$pq_pointer) dsc64_free1(&again, 0);
    if (alt.dsc64$pq_pointer) dsc64_free1(&alt, 0);
    printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
    return fails ? 1 : 0;
}
