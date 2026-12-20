/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_outline_test.c - a new outline on a page through cobalt (onepkg.c,
 * one_pkg_new_outline): the Put Changes request that adds text typed on an
 * empty place of a page, or dropped onto it.
 *
 * Checked here, on the request itself, made from a section's cobalt answer
 * (--in, as one_pack.cobalt_answer writes it) for the page --page (from 1),
 * whose identities the model gives (one_doc_page_ids):
 *   1. it is made, and begins as a request does - versions 12 and 11, the
 *      request's signature - and its sub-request is a Put Changes whose
 *      expected storage index is the answer's (not null) and whose flags are
 *      a save's, D and G;
 *   2. the same random bytes and arguments give the same request, byte for
 *      byte, and another text another one;
 *   3. what it must refuse - each with a reason and nothing returned: a
 *      text of an odd number of bytes, more new paragraphs than one request
 *      numbers (123: each takes an element and a text, the outline, its
 *      style and the user's author object one each, and a request has
 *      room for 248 new objects), a paragraph of 8001 characters, a place
 *      off the page, a width of 0, no random bytes, something that is no
 *      cobalt answer.
 * What is inside - the page's new revision and the outline - is checked by
 * one_outline_check.py on the request this test writes (--out): it applies
 * the request as a host does and reads what the host then holds. What
 * neither can check is SharePoint itself.
 *
 * Libc harness; the writer it drives is pure vmsrt.
 *   ./one_outline_test --in answer.bin --out request.bin [--page 1] [--text "a|b"]
 * The text is given in UTF-8 (ASCII and two-byte characters), "|" between
 * paragraphs, and written to the request in UTF-16LE.
 */
#include "onepkg.h"
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* xorshift64*, as in one_page_test: repeatable GUIDs */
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

/* UTF-8 (one and two byte sequences) to UTF-16LE, "|" to a line feed; 0 for
 * anything else */
static size_t utf16(const char *z, uint8_t *out, size_t cap)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *) z;
    while (*p) {
        unsigned c;
        if (*p == '|') { c = 0x0Au; p++; }
        else if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { c = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu); p += 2; }
        else return 0;
        if (n + 2 > cap) return 0;
        out[n++] = (uint8_t) c;
        out[n++] = (uint8_t) (c >> 8);
    }
    return n;
}

static one_xguid g_space, g_page;

/* the request for text at (x, y), width w, from a fresh random state */
static unsigned int make(const struct dsc64$descriptor *answer, const uint8_t *text, size_t len, float x, float y,
                         float w, one_rand_fn rnd, struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    /* a seed of its own: one_new_test's would give the request the GUID of the
     * section that test made, and the new parts would collide with that
     * section's own (real GUIDs are random) */
    rng_state = 0xBF58476D1CE4E5B9ull;
    /* 2026-12-18 12:00 UTC as a FILETIME */
    /* "Test Author" as the writer takes a name: UTF-16LE, no null */
    static const uint8_t author[] = { 'T', 0, 'e', 0, 's', 0, 't', 0, ' ', 0, 'A', 0, 'u', 0, 't', 0, 'h', 0, 'o', 0,
                                      'r', 0 };
    return one_pkg_new_outline(0, answer, rnd, &g_space, &g_page, x, y, w, T64(text, len), T64(author, sizeof author),
                               134420688000000000ull, out, why);
}

int main(int argc, char **argv)
{
    static const uint8_t head[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
    const char *inpath = NULL, *outpath = NULL, *ztext = "Dropped text \xC3\xA4|second line||after an empty one";
    static uint8_t text[2 * 70000], other[64];
    uint8_t *ans = NULL;
    size_t tlen, olen, i, alen = 0;
    unsigned long pageno = 1;
    struct dsc64$descriptor answer, req, again, alt, none, bad;
    const struct dsc$descriptor *why = NULL;
    const uint8_t *b;
    unsigned int st, zone = 0;
    struct dsc$descriptor zn;
    one_doc *doc;
    long len;
    FILE *f;
    int a;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--in") && a + 1 < argc) inpath = argv[++a];
        else if (!strcmp(argv[a], "--out") && a + 1 < argc) outpath = argv[++a];
        else if (!strcmp(argv[a], "--page") && a + 1 < argc) pageno = strtoul(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--text") && a + 1 < argc) ztext = argv[++a];
    }
    printf("== a new outline on a page through cobalt (one_pkg_new_outline)\n");
    if (!inpath || !(f = fopen(inpath, "rb"))) { printf("  FAIL no section's cobalt answer (--in)\n"); return 1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len > 0) ans = (uint8_t *) malloc((size_t) len);
    if (ans) alen = fread(ans, 1, (size_t) len, f);
    fclose(f);
    if (!ans || alen != (size_t) len) { printf("  FAIL cannot read %s\n", inpath); return 1; }
    dsc64_view(&answer, ans, alen);
    dsc_view(&zn, "OUTLINE", 7);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    doc = one_doc_open(zone, &answer, &why);
    CHECK(doc && pageno >= 1 && one_doc_page_ids(doc, pageno - 1, &g_space, &g_page),
          "the model gives the page's object space and page node (one_doc_page_ids)");
    if (!doc || pageno < 1 || !one_doc_page_ids(doc, pageno - 1, &g_space, &g_page)) return 1;
    tlen = utf16(ztext, text, sizeof text);
    olen = utf16("Other", other, sizeof other);
    if (!tlen && *ztext) { printf("  FAIL the text is not UTF-8 of one and two byte characters\n"); return 1; }

    st = make(&answer, text, tlen, 2.0f, 6.0f, 12.0f, test_rnd, &req, &why);
    b = (const uint8_t *) req.dsc64$pq_pointer;
    if (st != ONE_S_OK) printf("       why: %.*s\n", why ? (int) why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    CHECK(st == ONE_S_OK && req.dsc64$q_length > 400 && !memcmp(b, head, sizeof head),
          "the request is made, and begins as a request does (versions 12 and 11, the request's signature)");
    /* the sub-request and the Put Changes header, as one_page_test reads
     * them: id 1, type 5; the new storage index, the expected one (not
     * null), the flags D and G */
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
    st = make(&answer, text, tlen, 2.0f, 6.0f, 12.0f, test_rnd, &again, &why);
    CHECK(st == ONE_S_OK && again.dsc64$q_length == req.dsc64$q_length &&
          !memcmp(again.dsc64$pq_pointer, req.dsc64$pq_pointer, (size_t) req.dsc64$q_length),
          "the same random bytes, section, place, text and time give the same request, byte for byte");
    st = make(&answer, other, olen, 2.0f, 6.0f, 12.0f, test_rnd, &alt, &why);
    i = alt.dsc64$q_length < req.dsc64$q_length ? (size_t) alt.dsc64$q_length : (size_t) req.dsc64$q_length;
    CHECK(st == ONE_S_OK && (alt.dsc64$q_length != req.dsc64$q_length ||
                             memcmp(alt.dsc64$pq_pointer, req.dsc64$pq_pointer, i) != 0),
          "another text gives another request");
    if (alt.dsc64$pq_pointer) dsc64_free1(&alt, 0);
    {
        /* 122 paragraphs of 8000 characters each: the most one request
         * takes (the outline, the style, the author, an element and a text
         * each: 247 new objects - one more paragraph needs two) */
        static uint8_t most[2 * (124 * 8001) + 16];
        size_t n = 0, p, c;
        for (p = 0; p < 122; p++) {
            for (c = 0; c < 8000; c++) { most[n++] = (uint8_t) ('a' + (c % 26)); most[n++] = 0; }
            if (p < 121) { most[n++] = 0x0A; most[n++] = 0; }
        }
        st = make(&answer, most, n, 0.0f, 0.0f, 100.0f, test_rnd, &alt, &why);
        CHECK(st == ONE_S_OK && alt.dsc64$q_length > 122u * 16000u,
              "122 paragraphs of 8000 characters each, at the page's corner, 100 wide: made");
        if (alt.dsc64$pq_pointer) dsc64_free1(&alt, 0);
        /* one paragraph more */
        for (c = 0; c < 2; c++) { most[n++] = c ? 0 : 0x0A; }
        most[n++] = 'x'; most[n++] = 0;
        why = NULL;
        st = make(&answer, most, n, 0.0f, 0.0f, 12.0f, test_rnd, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "123 new paragraphs - more new objects than one request numbers: refused, with a reason, nothing "
              "returned");
        for (c = 0; c < 8001; c++) { most[2 * c] = 'y'; most[2 * c + 1] = 0; }
        why = NULL;
        st = make(&answer, most, 2 * 8001, 0.0f, 0.0f, 12.0f, test_rnd, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a paragraph of 8001 characters: refused, with a reason, nothing returned");
    }
    why = NULL;
    st = make(&answer, text, 3, 2.0f, 6.0f, 12.0f, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "a text of an odd number of bytes (no UTF-16): refused, with a reason, nothing returned");
    why = NULL;
    st = make(&answer, text, tlen, -1.0f, 6.0f, 12.0f, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a place left of the page: refused, with a reason");
    why = NULL;
    st = make(&answer, text, tlen, 2.0f, 1001.0f, 12.0f, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a place 1001 half-inches down: refused, with a reason");
    why = NULL;
    st = make(&answer, text, tlen, 2.0f, 6.0f, 0.0f, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a width of 0: refused, with a reason");
    why = NULL;
    st = make(&answer, text, tlen, 2.0f, 6.0f, 12.0f, dead_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no random bytes: refused, with a reason, nothing returned");
    dsc64_view(&bad, text, tlen);
    why = NULL;
    st = make(&bad, text, tlen, 2.0f, 6.0f, 12.0f, test_rnd, &none, &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
          "something that is no cobalt answer: refused, with a reason, nothing returned");

    if (outpath && req.dsc64$pq_pointer) {
        f = fopen(outpath, "wb");
        if (f) { fwrite(req.dsc64$pq_pointer, 1, (size_t) req.dsc64$q_length, f); fclose(f); printf("       wrote %s\n", outpath); }
        else { printf("  FAIL cannot write %s\n", outpath); fails++; }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (again.dsc64$pq_pointer) dsc64_free1(&again, 0);
    free(ans);
    printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
    return fails ? 1 : 0;
}
