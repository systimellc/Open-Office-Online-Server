/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_edit_test.c - pass three: edit a loaded OneNote section, save it as an
 * appended revision, and check the result three ways:
 *
 *   1. through the reader: the saved image reopens and shows the edits and
 *      nothing else changed;
 *   2. against the format's rules that the reader does not enforce
 *      (one_verify.h: transaction CRCs, per-list node counts, group CRCs,
 *      dependency order) - the rules a stricter reader such as OneNote holds
 *      a file to;
 *   3. against the append-only promise: no byte an earlier transaction wrote
 *      has changed, apart from the four header fields a transaction updates.
 *
 * It then saves again on top of the result (a revision depending on a revision
 * depending on the original), and keeps saving until both the revision
 * manifest list and the transaction log have had to grow a new fragment, so
 * those two rarely taken paths are exercised as well.
 *
 * What it cannot check is OneNote itself. Give a second argument to have the
 * first saved image written to a file, to open in OneNote by hand.
 *
 * Libc harness; the model and writer it drives are pure vmsrt.
 *
 *   ./one_edit_test section.one [saved.one]
 *
 * The section must be the sample "Unknown Register.one" (one page titled
 * "Death Valley"): the test looks for that text.
 */
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "one_verify.h"

static int fails = 0;
#define CHECK(c, msg) do { if (c) printf("  ok   %s\n", msg); \
    else { printf("  FAIL %s\n", msg); fails++; } } while (0)

/* ---- a deterministic "random" source, so a failing run can be repeated ---- *
 * xorshift64*; the writer only needs the GUIDs to differ from one another and
 * from what the file holds, not to be unpredictable. */
static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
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

/* ---- tree helpers --------------------------------------------------------- */

/* visible (NUL-stopped) length of a run's text */
static size_t vis(const one_node *n, const char **p)
{
    size_t m = 0, tl = n->text.dsc64$pq_pointer ? (size_t) n->text.dsc64$q_length : 0;
    const char *t = (const char *) n->text.dsc64$pq_pointer;
    while (m < tl && t[m]) m++;
    *p = t;
    return m;
}

static one_node *find_text(one_node *n, const char *want)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->text.dsc64$q_length) {
        const char *t; size_t m = vis(n, &t), wl = strlen(want);
        if (m == wl && memcmp(t, want, wl) == 0) return n;
    }
    for (c = n->first_child; c; c = c->next) if ((r = find_text(c, want))) return r;
    return NULL;
}

/* the first rich-text run of the first page's title - found by its place,
 * where find_text would need to know the text already */
static one_node *first_run(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT) return n;
    for (c = n->first_child; c; c = c->next) if ((r = first_run(c))) return r;
    return NULL;
}

static one_node *title_of(const one_doc *d)
{
    one_node *c, *page = one_doc_page(d, 0);
    for (c = page ? page->first_child : NULL; c; c = c->next)
        if (c->kind == ONE_TITLE) return first_run(c);
    return NULL;
}

/* first node positioned on the canvas (both offsets present in the file) */
static one_node *find_positioned(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->pos.has_x && n->pos.has_y && n->kind != ONE_PAGE) return n;
    for (c = n->first_child; c; c = c->next) if ((r = find_positioned(c))) return r;
    return NULL;
}

/* first rich-text node without a position (to show a move is refused there) */
static one_node *find_unpositioned(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && !n->pos.has_x) return n;
    for (c = n->first_child; c; c = c->next) if ((r = find_unpositioned(c))) return r;
    return NULL;
}

/* The tree as text, one line per node: kind and text. Positions are left out
 * (a moved node is checked on its own); two trees are "the same but for the
 * edit" when their dumps differ only in the edited line. */
static void dump_tree(const one_node *n, int depth, char *out, size_t cap, size_t *len)
{
    const one_node *c;
    const char *t = "";
    size_t m = 0;
    if (n->kind == ONE_RICH_TEXT && n->text.dsc64$q_length) m = vis(n, &t);
    *len += (size_t) snprintf(out + *len, *len < cap ? cap - *len : 0, "%*s%d:%.*s\n", depth, "", (int) n->kind, (int) m, t);
    if (*len > cap) *len = cap;
    for (c = n->first_child; c; c = c->next) dump_tree(c, depth + 1, out, cap, len);
}

static char *doc_dump(const one_doc *doc)
{
    size_t cap = 1 << 20, len = 0, i;
    char *out = malloc(cap);
    out[0] = 0;
    for (i = 0; i < one_doc_page_count(doc); i++) dump_tree(one_doc_page(doc, i), 0, out, cap - 1, &len);
    out[len] = 0;
    return out;
}

/* replace the first occurrence of `from` in a malloc'd string */
static char *subst(char *s, const char *from, const char *to)
{
    char *p = strstr(s, from), *r;
    if (!p) return s;
    r = malloc(strlen(s) - strlen(from) + strlen(to) + 1);
    memcpy(r, s, (size_t) (p - s));
    strcpy(r + (p - s), to);
    strcat(r, p + strlen(from));
    free(s);
    return r;
}

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    long n; uint8_t *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc(n > 0 ? (size_t) n : 1);
    if (!b || fread(b, 1, (size_t) n, f) != (size_t) n) { free(b); fclose(f); return NULL; }
    fclose(f); *len = (size_t) n; return b;
}

/* Bytes of the old image that the new image changed and that were NOT zero
 * before, outside the header fields a transaction is meant to update. The
 * writer appends into free space, which is zero, so the only such bytes there
 * may be are the eight 0xFF of a nil nextFragment reference, replaced when a
 * full list is chained to a new fragment: the result is 8 per list that grew
 * a fragment. Any other old byte changed is reported as (size_t) -1. */
static size_t overwritten(const uint8_t *old, const uint8_t *now, size_t n)
{
    size_t i, bad = 0;
    for (i = 0; i < n; i++) {
        if (old[i] == now[i] || old[i] == 0) continue;
        if (i >= ONE_HDR_CTRANSACTIONS && i < ONE_HDR_CTRANSACTIONS + 4) continue;
        if (i >= ONE_HDR_CB_EXPECTED && i < ONE_HDR_CB_EXPECTED + 8) continue;
        if (i >= ONE_HDR_GUID_FILEVER && i < ONE_HDR_GUID_FILEVER + 16) continue;
        if (i >= ONE_HDR_N_FILEVER_GEN && i < ONE_HDR_N_FILEVER_GEN + 8) continue;
        if (old[i] != 0xFF) return (size_t) -1;
        bad++;
    }
    return bad % 8 ? (size_t) -1 : bad;
}

/* ---- the set of FileNode header words in an image -------------------------- *
 * A FileNode's first 32 bits say what it is and how it is laid out: node id,
 * size, the two reference formats, the base type. Collecting every distinct
 * word of a file OneNote wrote gives the node shapes OneNote is known to
 * produce (and so to read); the writer's nodes should all be among them. */
typedef struct { uint32_t w[1024]; unsigned n; } hdrset;

static int hdr_cb(const onestore *s, const one_filenode *node, void *user)
{
    hdrset *h = user;
    uint32_t w = v_rd32(one_bytes(s) + node->fnd_off - 4);
    unsigned i;
    for (i = 0; i < h->n; i++) if (h->w[i] == w) break;
    if (i == h->n && h->n < 1024) h->w[h->n++] = w;
    if (node->base_type == 2) {
        one_fcr child = one_fnd_ref(s, node, NULL);
        const struct dsc$descriptor *e = NULL;
        if (one_fcr_is_real(s, child)) onestore_walk(s, child, hdr_cb, h, &e);
    }
    return 1;
}

static void hdr_collect(const uint8_t *d, size_t n, hdrset *h)
{
    onestore s;
    const struct dsc$descriptor *e = NULL;
    h->n = 0;
    if (onestore_open(&s, T64(d, n), &e)) onestore_walk(&s, s.root_list, hdr_cb, h, &e);
}

/* how often an ASCII string occurs in the image as UTF-16LE */
static unsigned count_utf16(const uint8_t *d, size_t n, const char *text)
{
    size_t tl = strlen(text), i, k;
    unsigned hits = 0;
    for (i = 0; i + tl * 2 <= n; i++) {
        for (k = 0; k < tl; k++) if (d[i + 2 * k] != (uint8_t) text[k] || d[i + 2 * k + 1] != 0) break;
        if (k == tl) hits++;
    }
    return hits;
}

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    uint8_t *buf, *saved = NULL, *saved2 = NULL, *image = NULL;
    size_t len, outlen = 0, len2 = 0;
    const struct dsc$descriptor *err = NULL;
    one_doc *doc, *doc2;
    one_node *elem, *title, *plain;
    vstate vs;
    char *before, *after;
    unsigned int st;
    struct dsc64$descriptor tv;             /* the view T() makes of a test text */

    if (argc != 2 && argc != 3) { fprintf(stderr, "usage: %s <file.one> [saved.one]\n", argv[0]); return 2; }
    dsc_view(&zn, "ONEEDIT", 7);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);

    buf = slurp(argv[1], &len);
    if (!buf) { fprintf(stderr, "read %s failed\n", argv[1]); return 2; }

    printf("-- the source file\n");
    CHECK(verify_store(buf, len, 0, &vs) == 0, "source passes every structure check (the checks are right)");

    /* ---- open and edit ------------------------------------------------- */
    printf("-- edit\n");
    doc = one_doc_open(zone, T64(buf, len), &err);
    if (!doc) { fprintf(stderr, "open: %.*s\n", WHY_ARGS(err)); return 1; }
    before = doc_dump(doc);

    title = find_text(one_doc_page(doc, 0), "Death Valley");
    elem  = find_positioned(one_doc_page(doc, 0));
    plain = find_unpositioned(one_doc_page(doc, 0));
    CHECK(title != NULL, "found the title run \"Death Valley\"");
    CHECK(elem != NULL, "found a positioned element to move");
    if (!title || !elem) return 1;

    /* requests that must be refused, leaving the node untouched */
    CHECK(one_node_set_text(doc, title, T(&tv, "two\nlines")) == ONE_E_BADARG && title->edits == 0,
          "text with a line feed is refused (ONE_E_BADARG), node unchanged");
    CHECK(one_node_set_text(doc, elem, T(&tv, "x")) == ONE_E_BADARG, "set_text on a non-text node is refused");
    if (plain)
        CHECK(one_node_move(plain, 1.0f, 1.0f) == ONE_E_UNSUPPORTED && plain->edits == 0 && !plain->pos.has_x,
              "moving an object that has no position is refused (ONE_E_UNSUPPORTED), node unchanged");

    /* a save with nothing edited is the source, byte for byte, and needs no
     * random source */
    st = t_save(doc, NULL, &image, &outlen, &err);
    CHECK(st == ONE_S_OK && outlen == len && image && memcmp(image, buf, len) == 0,
          "save with no edits returns the source unchanged");

    /* the edits: a LONGER title (the case an in-place patch could not do) and
     * a move */
    CHECK(one_node_set_text(doc, title, T(&tv, "Death Valley National Park")) == ONE_S_OK, "longer title recorded");
    CHECK(one_node_move(elem, 3.0f, 5.0f) == ONE_S_OK, "move recorded");

    image = NULL; outlen = 0;
    st = t_save(doc, NULL, &image, &outlen, &err);
    CHECK(st == ONE_E_BADARG && image == NULL, "save of edits without a random source is refused, nothing returned");
    st = t_save(doc, dead_rnd, &image, &outlen, &err);
    CHECK(st == ONE_E_BADARG && image == NULL, "save with a random source that fails is refused, nothing returned");

    st = t_save(doc, test_rnd, &image, &outlen, &err);
    if (st != ONE_S_OK) printf("       save: %.*s\n", WHY_ARGS(err));
    CHECK(st == ONE_S_OK && image != NULL, "save ok");
    if (st != ONE_S_OK) return 1;
    CHECK(outlen > len, "saved image is longer (a revision was appended)");
    printf("       %zu -> %zu bytes (+%zu)\n", len, outlen, outlen - len);

    /* copy the saved image out of the zone before anything else uses it */
    saved = malloc(outlen);
    memcpy(saved, image, outlen);
    if (argc == 3) {
        FILE *f = fopen(argv[2], "wb");
        if (f) { fwrite(saved, 1, outlen, f); fclose(f); printf("       wrote %s\n", argv[2]); }
    }

    /* ---- the saved image, as a file ------------------------------------ */
    printf("-- the saved image: format rules\n");
    CHECK(verify_store(saved, outlen, 0, &vs) == 0, "saved image passes every structure check");
    CHECK(vs.dependent == 2, "two revision manifests name a dependency: the page's and the section's");
    /* the title lives in three places: the title run, the page's cached
     * title, and the section's cached title for the page (see bmeta in
     * onemodel.c) - all three must carry the new text */
    CHECK(count_utf16(buf, len, "Death Valley National Park") == 0 &&
          count_utf16(saved, outlen, "Death Valley National Park") == 3,
          "new title written three times: the run and both cached titles");
    CHECK(v_rd32(saved + ONE_HDR_CTRANSACTIONS) == v_rd32(buf + ONE_HDR_CTRANSACTIONS) + 1,
          "cTransactionsInLog is one more");
    CHECK(v_rd64(saved + ONE_HDR_N_FILEVER_GEN) == v_rd64(buf + ONE_HDR_N_FILEVER_GEN) + 1,
          "nFileVersionGeneration is one more");
    CHECK(memcmp(saved + ONE_HDR_GUID_FILEVER, buf + ONE_HDR_GUID_FILEVER, 16) != 0, "guidFileVersion is new");
    /* 8, not 0: in this file the section's revision manifest list has 5 free
     * bytes, so its manifest goes into a new fragment and the list's nil
     * nextFragment is replaced - the page's list has room and is appended to */
    CHECK(overwritten(buf, saved, len) == 8,
          "append-only: nothing a previous transaction wrote was changed (one full list chained a fragment)");
    CHECK(memcmp(saved + title->src_text_off, buf + title->src_text_off, title->src_text_len) == 0,
          "the old title is still in the file, in the revision the new one depends on");
    {
        /* static: two kilobyte-sized sets are too much for the stack */
        static hdrset ho, hs;
        unsigned i, j, novel = 0;
        hdr_collect(buf, len, &ho);
        hdr_collect(saved, outlen, &hs);
        for (i = 0; i < hs.n; i++) {
            for (j = 0; j < ho.n; j++) if (ho.w[j] == hs.w[i]) break;
            if (j == ho.n) { printf("       header word 0x%08X is not one OneNote wrote\n", hs.w[i]); novel++; }
        }
        CHECK(novel == 0 && hs.n >= ho.n, "every FileNode header word in the saved image is one the source file has");
    }

    /* ---- the saved image, through the reader ---------------------------- */
    printf("-- the saved image: reopened\n");
    doc2 = one_doc_open(zone, T64(saved, outlen), &err);
    CHECK(doc2 != NULL, "saved image reopens");
    if (!doc2) return 1;
    {
        one_node *t2 = find_text(one_doc_page(doc2, 0), "Death Valley National Park");
        one_node *old = find_text(one_doc_page(doc2, 0), "Death Valley");
        one_node *e2 = find_positioned(one_doc_page(doc2, 0));
        CHECK(one_doc_page_count(doc2) == one_doc_page_count(doc), "same number of pages");
        CHECK(t2 != NULL, "title now reads \"Death Valley National Park\"");
        CHECK(old == NULL, "old title \"Death Valley\" is no longer shown");
        CHECK(e2 && fabs(e2->pos.x - 3.0) < 0.001 && fabs(e2->pos.y - 5.0) < 0.001, "element moved to (3.0, 5.0) half-inches");
        after = doc_dump(doc2);
        before = subst(before, ":Death Valley\n", ":Death Valley National Park\n");
        CHECK(strcmp(before, after) == 0, "the rest of the page tree is identical");
    }

    /* ---- a second generation: edit the edited file ----------------------- */
    printf("-- a revision on top of the revision\n");
    {
        one_node *t = find_text(one_doc_page(doc2, 0), "Death Valley National Park");
        one_node *date = find_text(one_doc_page(doc2, 0), "7:01 PM");
        one_doc *doc3;
        /* an en dash and an a-umlaut (two- and three-byte UTF-8) and an emoji
         * (four bytes, a surrogate pair in the file) */
        static const char newtime[] = "19:01 Uhr \xE2\x80\x93 sp\xC3\xA4t \xF0\x9F\x8C\xB5";
        CHECK(t && date, "found the title and the time run in the saved image");
        if (!t || !date) return 1;
        /* shorter this time, and a second object in the same revision; one
         * with a character outside ASCII to cross the UTF-8/UTF-16 boundary */
        CHECK(one_node_set_text(doc2, t, T(&tv, "DV")) == ONE_S_OK, "shorter title recorded");
        CHECK(one_node_set_text(doc2, date, T(&tv, newtime)) == ONE_S_OK, "second run recorded");
        image = NULL;
        st = t_save(doc2, test_rnd, &image, &len2, &err);
        if (st != ONE_S_OK) printf("       save: %.*s\n", WHY_ARGS(err));
        CHECK(st == ONE_S_OK, "second save ok");
        if (st != ONE_S_OK) return 1;
        saved2 = malloc(len2);
        memcpy(saved2, image, len2);
        CHECK(verify_store(saved2, len2, 0, &vs) == 0, "second image passes every structure check");
        CHECK(vs.dependent == 4, "four manifests with a dependency: chains of two in the page and the section");
        CHECK(overwritten(saved, saved2, outlen) == 0, "append-only again (both lists had room this time)");
        doc3 = one_doc_open(zone, T64(saved2, len2), &err);
        CHECK(doc3 != NULL, "second image reopens");
        if (doc3) {
            CHECK(find_text(one_doc_page(doc3, 0), "DV") != NULL, "title now reads \"DV\"");
            CHECK(find_text(one_doc_page(doc3, 0), newtime) != NULL, "time run carries the new text");
            CHECK(find_text(one_doc_page(doc3, 0), "Death Valley National Park") == NULL, "first edit's title is superseded");
            {
                one_node *e3 = find_positioned(one_doc_page(doc3, 0));
                CHECK(e3 && fabs(e3->pos.x - 3.0) < 0.001, "the move from the first revision is inherited");
            }
            after = subst(after, ":Death Valley National Park\n", ":DV\n");
            {
                char line[80];
                snprintf(line, sizeof line, ":%s\n", newtime);
                after = subst(after, ":7:01 PM\n", line);
            }
            {
                char *d3 = doc_dump(doc3);
                CHECK(strcmp(after, d3) == 0, "the rest of the page tree is identical");
                free(d3);
            }
        }
    }

    /* ---- keep saving until the lists have to grow ------------------------ *
     * The revision manifest list's last fragment has room for a few
     * manifests, the transaction log's for a few dozen transactions. Saving
     * well past both shows a new fragment is chained correctly: the image
     * must still verify and still read back, every time. */
    printf("-- many saves (new fragments for the manifest list and the log)\n");
    {
        uint8_t *cur = saved2;
        size_t curlen = len2;
        int i, ok = 1, grew_list = 0;
        unsigned frags0;
        one_txinfo tx;
        onestore s;
        onestore_open(&s, T64(cur, curlen), &err);
        one_txlog_info(&s, &tx);
        frags0 = tx.nfragments;
        for (i = 0; i < 100 && ok; i++) {
            char want[32];
            one_doc *d;
            one_node *t;
            uint8_t *img = NULL, *next;
            size_t nl = 0;
            /* everything the previous round allocated goes back at once */
            lib$reset_vm_zone(&zone);
            d = one_doc_open(zone, T64(cur, curlen), &err);
            char prev[32];
            snprintf(want, sizeof want, "Title %d", i);
            if (i) snprintf(prev, sizeof prev, "Title %d", i - 1);
            else   snprintf(prev, sizeof prev, "DV");
            t = d ? find_text(one_doc_page(d, 0), prev) : NULL;
            if (!t) { printf("       round %d: previous title not found\n", i); ok = 0; break; }
            if (one_node_set_text(d, t, T(&tv, want)) != ONE_S_OK) { ok = 0; break; }
            st = t_save(d, test_rnd, &img, &nl, &err);
            if (st != ONE_S_OK) { printf("       round %d: save: %.*s\n", i, WHY_ARGS(err)); ok = 0; break; }
            {
                /* a list that chained a new fragment replaced one nil
                 * nextFragment (eight 0xFF bytes); two lists grow per save,
                 * so 0, 8 or 16 old bytes may differ and nothing else */
                size_t ov = overwritten(cur, img, curlen);
                if (ov > 16) { printf("       round %d: old bytes overwritten\n", i); ok = 0; }
                else grew_list += (int) (ov / 8);
            }
            next = malloc(nl);
            memcpy(next, img, nl);
            if (cur != saved2) free(cur);
            cur = next; curlen = nl;
            if (i % 10 == 9 || i < 6)
                if (verify_store(cur, curlen, 0, &vs) != 0) { printf("       round %d: structure check failed\n", i); ok = 0; }
        }
        CHECK(ok, "100 further saves, each reopened from the one before");
        CHECK(verify_store(cur, curlen, 0, &vs) == 0, "final image passes every structure check");
        CHECK(vs.dependent == 204, "dependency chains of 102 revisions in each of the two spaces");
        onestore_open(&s, T64(cur, curlen), &err);
        CHECK(one_txlog_info(&s, &tx) && tx.nfragments == frags0 + 1 && tx.crc_bad == 0,
              "the transaction log grew a second fragment and its CRCs carry across it");
        CHECK(grew_list >= 1, "the revision manifest list grew new fragments");
        printf("       %d new manifest-list fragments, %u log fragments, final size %zu\n", grew_list, tx.nfragments, curlen);
        lib$reset_vm_zone(&zone);
        {
            one_doc *d = one_doc_open(zone, T64(cur, curlen), &err);
            CHECK(d && find_text(one_doc_page(d, 0), "Title 99") != NULL, "final image reads back the last title");
            CHECK(d && one_doc_page_count(d) == 1, "still one page");
        }
        if (cur != saved2) free(cur);
    }

    /* ---- a run longer than a 32-bit descriptor holds -------------------- *
     * OneNote keeps a paragraph as one run however long it is. Held in a
     * 32-bit descriptor, a run past 65535 bytes of UTF-8 came out empty;
     * the model's text and the edit API are 64-bit now (onemodel.h). The
     * title gets 200 000 bytes - ASCII, two-, three- and four-byte UTF-8 -
     * is saved, and must read back byte for byte from the saved file. */
    printf("-- a run of 200 000 bytes (past a 32-bit descriptor's 65535)\n");
    {
        static const char piece[] = "Death Valley \xC3\xA4\xE2\x80\x93\xF0\x9F\x8C\xB5 ";  /* 23 bytes */
        size_t want_len = 200000, k, pl = sizeof piece - 1;
        char *big = malloc(want_len + 1);
        one_doc *d, *d2;
        one_node *t, *t2;
        uint8_t *img = NULL, *copy;
        size_t nl = 0;
        struct dsc64$descriptor bigv;
        /* whole pieces only, so no character is cut */
        for (k = 0; k + pl <= want_len; k += pl) memcpy(big + k, piece, pl);
        want_len = k;
        big[want_len] = 0;
        lib$reset_vm_zone(&zone);
        d = one_doc_open(zone, T64(buf, len), &err);
        t = d ? find_text(one_doc_page(d, 0), "Death Valley") : NULL;
        CHECK(t != NULL, "the source's title run, again");
        if (t) {
            /* a line feed far beyond 65535 is still found: the whole text is
             * looked at, not the first 64 KB of it */
            big[150001] = '\n';
            CHECK(one_node_set_text(d, t, T(&tv, big)) == ONE_E_BADARG && t->edits == 0,
                  "a line feed at byte 150001 is refused, node unchanged");
            big[150001] = piece[150001 % pl];
            CHECK(one_node_set_text(d, t, T(&tv, big)) == ONE_S_OK, "a 200 000-byte title recorded");
            CHECK(t->text.dsc64$q_length == want_len && memcmp(t->text.dsc64$pq_pointer, big, want_len) == 0,
                  "the node shows all of it at once (the read view is 64-bit)");
            dsc64_view(&bigv, big, want_len);
            CHECK(dsc64_eq(&t->text, &bigv), "and it is a valid 64-bit string of the zone");
            st = t_save(d, test_rnd, &img, &nl, &err);
            if (st != ONE_S_OK) printf("       save: %.*s\n", WHY_ARGS(err));
            CHECK(st == ONE_S_OK && img, "saved");
            if (st == ONE_S_OK && img) {
                copy = malloc(nl);
                memcpy(copy, img, nl);
                CHECK(verify_store(copy, nl, 0, &vs) == 0, "the saved image passes every structure check");
                lib$reset_vm_zone(&zone);
                d2 = one_doc_open(zone, T64(copy, nl), &err);
                t2 = d2 ? title_of(d2) : NULL;
                {
                    /* read back as every reader sees it: up to the run's
                     * terminating NUL unit, which the file keeps (vis) */
                    const char *rt = NULL;
                    size_t rl = t2 ? vis(t2, &rt) : 0;
                    CHECK(t2 && rl == want_len && memcmp(rt, big, want_len) == 0,
                          "reopened, the title run reads back all 200 000 bytes - not empty, not cut");
                }
                free(copy);
            }
        }
        free(big);
    }

    free(buf); free(saved); free(saved2); free(before); free(after);
    printf("\n%s\n", fails ? "SOME CHECKS FAILED" : "ALL CHECKS PASSED");
    return fails ? 1 : 0;
}
