/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_page_test.c - a new page through cobalt (onepkg.c, one_pkg_new_page):
 * the Put Changes request that adds one to a section.
 *
 * Checked here, on the request itself, made from a section's cobalt answer
 * (--in, as one_pack.cobalt_answer writes it):
 *   1. it is made, and begins as a request does - versions 12 and 11, the
 *      request's signature - and its sub-request is a Put Changes (type 5)
 *      whose expected storage index is the answer's (not null) and whose
 *      flags are a save's, D and G (no A: the file exists);
 *   2. the same random bytes and arguments give the same request, byte for
 *      byte, and another title another one;
 *   3. what it must refuse: a title of an odd number of bytes, a title of
 *      more than 255 characters, no random bytes, no cobalt answer - each
 *      with a reason and nothing returned.
 * What is inside - the page and the section's new revision - is checked by
 * one_page_check.py on the request this test writes (--out): it applies the
 * request as a host does and reads what the host then holds. What neither
 * can check is SharePoint itself.
 *
 * Libc harness; the writer it drives is pure vmsrt.
 *   ./one_page_test --in answer.bin --out request.bin [--title "Title"]
 * The title is given in UTF-8 (ASCII and two-byte characters) and written
 * to the request in UTF-16LE.
 */
#include "onepkg.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* xorshift64*, as in one_new_test: repeatable GUIDs */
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

/* who adds the page (--author, UTF-16LE: the title's author) */
static uint8_t g_author[512];
static size_t g_author_len;

/* the request for title, from a fresh random state */
static unsigned int make(const struct dsc64$descriptor *answer, const uint8_t *title, size_t len, one_rand_fn rnd,
                         struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    /* a seed of its own: one_new_test's would give this request the GUID of
     * a section that test made, and a check that adds a page to that section
     * would see the new parts collide with its own (real GUIDs are random) */
    rng_state = 0xD1B54A32D192ED03ull;
    /* 2026-12-13 12:00 UTC as a FILETIME */
    return one_pkg_new_page(0, answer, rnd, T64(title, len), T64(g_author, g_author_len), 134416368000000000ull, out,
                            why);
}

int main(int argc, char **argv)
{
    static const uint8_t head[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
    const char *inpath = NULL, *outpath = NULL, *ztitle = "Neue Seite \xC3\xA4", *zauthor = "Test Author";
    uint8_t title[600], other[64], *ans = NULL;
    size_t tlen, olen, i, alen = 0;
    struct dsc64$descriptor answer, req, again, alt, none, bad;
    const struct dsc$descriptor *why = NULL;
    const uint8_t *b;
    unsigned int st;
    long len;
    FILE *f;
    int a;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--in") && a + 1 < argc) inpath = argv[++a];
        else if (!strcmp(argv[a], "--out") && a + 1 < argc) outpath = argv[++a];
        else if (!strcmp(argv[a], "--title") && a + 1 < argc) ztitle = argv[++a];
        else if (!strcmp(argv[a], "--author") && a + 1 < argc) zauthor = argv[++a];
    }
    printf("== a new page through cobalt (one_pkg_new_page)\n");
    if (!inpath || !(f = fopen(inpath, "rb"))) { printf("  FAIL no section's cobalt answer (--in)\n"); return 1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len > 0) ans = (uint8_t *) malloc((size_t) len);
    if (ans) alen = fread(ans, 1, (size_t) len, f);
    fclose(f);
    if (!ans || alen != (size_t) len) { printf("  FAIL cannot read %s\n", inpath); return 1; }
    dsc64_view(&answer, ans, alen);
    tlen = utf16(ztitle, title, sizeof title);
    olen = utf16("Another", other, sizeof other);
    g_author_len = utf16(zauthor, g_author, sizeof g_author);
    if (!tlen && *ztitle) { printf("  FAIL the title is not UTF-8 of one and two byte characters\n"); return 1; }

    st = make(&answer, title, tlen, test_rnd, &req, &why);
    b = (const uint8_t *) req.dsc64$pq_pointer;
    if (st != ONE_S_OK) printf("       why: %.*s\n", why ? (int) why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    CHECK(st == ONE_S_OK && req.dsc64$q_length > 400 && !memcmp(b, head, sizeof head),
          "the request is made, and begins as a request does (versions 12 and 11, the request's signature)");
    /* after the head (50 bytes): the sub-request's start, as in
     * one_new_test - id 1, type 5 (Put Changes), priority 0 - then the Put
     * Changes header (32-bit, type 0x5A): the new storage index (17 bytes,
     * the request's GUID), the expected one (the answer's: not null), and
     * the flags, the last byte of that header */
    if (st == ONE_S_OK) {
        static const uint8_t sub[7] = { 0x16, 0x02, 0x06, 0x00, 0x03, 0x0B, 0x00 };
        uint32_t v = req.dsc64$q_length > 80 ? (uint32_t) b[57] | ((uint32_t) b[58] << 8) | ((uint32_t) b[59] << 16) |
                                                   ((uint32_t) b[60] << 24) : 0u;
        size_t plen = (size_t) (v >> 17);
        int ok = req.dsc64$q_length > 80 && !memcmp(b + 50, sub, sizeof sub) && (v & 3u) == 2u &&
                 ((v >> 3) & 0x3FFFu) == 0x5Au && plen > 18 && 61 + plen < req.dsc64$q_length;
        CHECK(ok && (b[61] & 7u) == 4u && b[78] != 0x00 && b[61 + plen - 1] == 0x48,
              "... one Put Changes sub-request: a storage index of its own, the answer's as the expected one, flags D "
              "and G (0x48), a save's");
    }
    st = make(&answer, title, tlen, test_rnd, &again, &why);
    CHECK(st == ONE_S_OK && again.dsc64$q_length == req.dsc64$q_length &&
          !memcmp(again.dsc64$pq_pointer, req.dsc64$pq_pointer, (size_t) req.dsc64$q_length),
          "the same random bytes, section, title and time give the same request, byte for byte");
    st = make(&answer, other, olen, test_rnd, &alt, &why);
    i = alt.dsc64$q_length < req.dsc64$q_length ? (size_t) alt.dsc64$q_length : (size_t) req.dsc64$q_length;
    CHECK(st == ONE_S_OK && (alt.dsc64$q_length != req.dsc64$q_length ||
                             memcmp(alt.dsc64$pq_pointer, req.dsc64$pq_pointer, i) != 0),
          "another title gives another request");

    why = NULL;
    st = make(&answer, title, 3, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "a title of an odd number of bytes (no UTF-16): refused, with a reason, nothing returned");
    {
        uint8_t big[512];
        for (i = 0; i < sizeof big; i++) big[i] = (uint8_t) (i & 1u ? 0 : 'x');
        why = NULL;
        st = make(&answer, big, sizeof big, test_rnd, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a title of 256 characters: refused, with a reason, nothing returned");
    }
    {
        /* an author's name: of an odd number of bytes, or of 256 characters */
        size_t keep = g_author_len;
        g_author_len = 3;
        why = NULL;
        st = make(&answer, title, tlen, test_rnd, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "an author's name of an odd number of bytes: refused, with a reason, nothing returned");
        for (i = 0; i < 512; i++) g_author[i] = (uint8_t) (i & 1u ? 0 : 'y');
        g_author_len = 512;
        why = NULL;
        st = make(&answer, title, tlen, test_rnd, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "an author's name of 256 characters: refused, with a reason, nothing returned");
        g_author_len = utf16(zauthor, g_author, sizeof g_author);
        (void) keep;
    }
    why = NULL;
    st = make(&answer, title, tlen, dead_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no random bytes: refused, with a reason, nothing returned");
    dsc64_view(&bad, title, tlen);
    why = NULL;
    st = make(&bad, title, tlen, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "something that is no cobalt answer: refused, with a reason, nothing returned");

    if (outpath && req.dsc64$pq_pointer) {
        f = fopen(outpath, "wb");
        if (f) { fwrite(req.dsc64$pq_pointer, 1, (size_t) req.dsc64$q_length, f); fclose(f); printf("       wrote %s\n", outpath); }
        else { printf("  FAIL cannot write %s\n", outpath); fails++; }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (again.dsc64$pq_pointer) dsc64_free1(&again, 0);
    if (alt.dsc64$pq_pointer) dsc64_free1(&alt, 0);
    free(ans);
    printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
    return fails ? 1 : 0;
}
