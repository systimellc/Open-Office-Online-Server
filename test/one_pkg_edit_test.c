/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_pkg_edit_test.c - pass three for the server packaging: edit a section
 * kept in SharePoint's form, save it (one_doc_save, which hands a packaged
 * section to one_pkg_append), and check the result:
 *
 *   1. through the reader: the saved image reopens and shows the edits and
 *      nothing else changed - the whole page tree is compared;
 *   2. its envelope: the source's header comes first, the image ends with
 *      the package's and the packaging's end headers and nothing after them;
 *   3. again on top: ROUNDS saves, each a revision built on the one before,
 *      each reopened and checked;
 *   4. two pages in one save: two new revisions in one image;
 *   5. what the writer must refuse, called directly: an object that is not
 *      where the reader found it, an object named twice, a space the
 *      package does not have, no random bytes.
 *
 * What the file must look like inside - every old data element kept byte for
 * byte, the storage index the same but for the edited cells, each new
 * revision built on the old current one - is checked by one_pkg_check.py on
 * the image this test writes (--out). What neither can check is SharePoint
 * and OneNote themselves: test the written image on a copy of a notebook.
 *
 * Libc harness; the model and the writer it drives are pure vmsrt.
 *
 *   ./one_pkg_edit_test section.one [--out saved.one] [--copies N] [--rounds N]
 *
 * The section is any packaged section with a run of text - a title, a
 * paragraph, or both (one_pack.py --sample's, or a section from SharePoint);
 * one without is SKIPPED. Runs of one-byte text (TextExtendedAscii) are
 * written back in Windows-1252, and one is given a character outside it,
 * which must be refused. --copies N: the new title must be written N times - the run
 * and the page metadata copies that carry a cached title (3 in a section
 * OneNote wrote: the run, the page's metadata, the section's metadata for the
 * page). --rounds N: N saves on top of each other instead of 25.
 */
#include "onemodel.h"
#include "onepkg.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(c, msg) do { if (c) printf("  ok   %s\n", msg); \
    else { printf("  FAIL %s\n", msg); fails++; } } while (0)

static int ROUNDS = 25;                 /* --rounds N */

/* xorshift64*, as in one_edit_test: repeatable GUIDs */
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

/* ---- tree helpers ---------------------------------------------------------- */

static size_t vis(const one_node *n, const char **p)
{
    size_t m = 0, tl = n->text.dsc64$pq_pointer ? (size_t) n->text.dsc64$q_length : 0;
    const char *t = (const char *) n->text.dsc64$pq_pointer;
    while (m < tl && t[m]) m++;
    *p = t;
    return m;
}

static char *text_of(const one_node *n)
{
    const char *t;
    size_t m = vis(n, &t);
    char *r = malloc(m + 1);
    memcpy(r, t, m);
    r[m] = 0;
    return r;
}

/* the first rich-text run under n */
static one_node *first_run(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT) return n;
    for (c = n->first_child; c; c = c->next) if ((r = first_run(c))) return r;
    return NULL;
}

static one_node *title_of(one_node *page)
{
    one_node *c;
    for (c = page ? page->first_child : NULL; c; c = c->next)
        if (c->kind == ONE_TITLE) return first_run(c);
    return NULL;
}

/* the first run under n, outside the title, whose text the writer can
 * replace (src_text_off: RichEditTextUnicode or TextExtendedAscii) and is
 * not empty */
static one_node *editable_run(one_node *n, const one_node *skip)
{
    one_node *c, *r;
    if (!n || n == skip) return NULL;
    if (n->kind == ONE_TITLE) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off) {
        const char *t;
        if (vis(n, &t)) return n;
    }
    for (c = n->first_child; c; c = c->next) if ((r = editable_run(c, skip))) return r;
    return NULL;
}

/* a run of one-byte text (TextExtendedAscii), if any */
static one_node *ascii_run(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off && n->src_text_ascii) return n;
    for (c = n->first_child; c; c = c->next) if ((r = ascii_run(c))) return r;
    return NULL;
}

/* the title run of page i, if the writer can replace its text and it is
 * not empty */
static one_node *utitle(const one_doc *d, size_t i)
{
    one_node *t = title_of(one_doc_page(d, i));
    const char *x;
    return t && t->src_text_off && vis(t, &x) ? t : NULL;
}

/* the run the rounds edit: the paragraph on page pi, or the title on it */
static one_node *target(const one_doc *d, size_t pi, int is_para)
{
    if (!d || pi >= one_doc_page_count(d)) return NULL;
    return is_para ? editable_run(one_doc_page(d, pi), title_of(one_doc_page(d, pi))) : utitle(d, pi);
}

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
    size_t cap = 4u << 20, len = 0, i;
    char *out = malloc(cap);
    out[0] = 0;
    for (i = 0; i < one_doc_page_count(doc); i++) {
        len += (size_t) snprintf(out + len, cap - len, "page %zu level %u\n", i, one_doc_page_level(doc, i));
        dump_tree(one_doc_page(doc, i), 0, out, cap - 1, &len);
    }
    out[len] = 0;
    return out;
}

/* how many lines of two dumps differ (dumps of trees of the same shape:
 * line for line; a different number of lines counts as many) */
static size_t lines_differing(const char *a, const char *b)
{
    size_t n = 0;
    while (*a || *b) {
        const char *ea = strchr(a, '\n'), *eb = strchr(b, '\n');
        size_t la = ea ? (size_t) (ea - a) : strlen(a), lb = eb ? (size_t) (eb - b) : strlen(b);
        if (la != lb || memcmp(a, b, la)) n++;
        a += la + (ea ? 1 : 0);
        b += lb + (eb ? 1 : 0);
    }
    return n;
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

/* how often an ASCII string occurs in the image as it is (one-byte text) */
static unsigned count_bytes(const uint8_t *d, size_t n, const char *text)
{
    size_t tl = strlen(text), i;
    unsigned hits = 0;
    for (i = 0; i + tl <= n; i++) if (!memcmp(d + i, text, tl)) hits++;
    return hits;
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

/* ---- the objects as the reader hands them on (for the direct calls) ------ */

typedef struct { one_xguid osid, key; one_fcr pset; } seen;
typedef struct { seen *v; size_t n, cap; one_xguid cur, want; } seenset;

static int s_space(void *u, const one_xguid *osid) { seenset *s = u; s->cur = *osid; return 1; }
/* the object sought (want), each time the reader hands it on; a later
 * declaration of it in the same space replaces the earlier (searched from
 * the end: it comes again within its own space, which is at the end) */
static int s_object(void *u, const one_pkg_object *o)
{
    seenset *s = u;
    size_t i;
    if (memcmp(&o->key, &s->want, sizeof o->key)) return 1;
    for (i = s->n; i-- > 0; ) {
        if (memcmp(&s->v[i].osid, &s->cur, sizeof s->cur)) { i = (size_t) -1; break; }
        if (!memcmp(&s->v[i].key, &o->key, sizeof o->key)) break;
    }
    if (i == (size_t) -1) {
        if (s->n == s->cap) {
            s->cap = s->cap ? s->cap * 2 : 4096;
            s->v = realloc(s->v, s->cap * sizeof *s->v);
        }
        i = s->n++;
    }
    s->v[i].osid = s->cur;
    s->v[i].key = o->key;
    s->v[i].pset = o->pset;
    return 1;
}

static const seen *seen_of(const seenset *s, const one_node *n)
{
    size_t i;
    for (i = s->n; i-- > 0; )
        if (s->v[i].key.n == n->oid_n && !memcmp(s->v[i].key.guid, n->oid_guid, 16)) return &s->v[i];
    return NULL;
}

/* save, copy the image out of the zone (malloc), and reopen it in a fresh
 * zone: the saved bytes must outlive the document they came from */
static uint8_t *save_copy(one_doc *doc, size_t *len, unsigned int *st)
{
    const struct dsc$descriptor *err = NULL;
    uint8_t *image = NULL, *copy;
    *st = t_save(doc, test_rnd, &image, len, &err);
    if (*st != ONE_S_OK) { printf("       save: %.*s\n", WHY_ARGS(err)); return NULL; }
    copy = malloc(*len);
    memcpy(copy, image, *len);
    return copy;
}

static unsigned int new_zone(const char *name)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    dsc_view(&zn, name, strlen(name));
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    return zone;
}

int main(int argc, char **argv)
{
    const char *in = NULL, *outpath = NULL;
    int copies = -1, i, k;
    size_t ti = 0, pi = 0, np;              /* the pages of the title and the paragraph */
    unsigned int zone, st;
    uint8_t *buf, *saved, *cur;
    size_t len, slen, clen;
    const struct dsc$descriptor *err = NULL;
    one_doc *doc, *doc2;
    one_node *title = NULL, *para = NULL, *asc, *any;
    char *before, *after, *expect, *t_old, *p_old, *a_old = NULL, t_new[4096], p_new[4096], a_new[4096];
    struct dsc64$descriptor tv;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--out") && i + 1 < argc) outpath = argv[++i];
        else if (!strcmp(argv[i], "--copies") && i + 1 < argc) copies = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--rounds") && i + 1 < argc) ROUNDS = atoi(argv[++i]);
        else if (!in) in = argv[i];
        else { in = NULL; break; }
    }
    if (!in) { fprintf(stderr, "usage: %s section.one [--out saved.one] [--copies N] [--rounds N]\n", argv[0]); return 2; }
    buf = slurp(in, &len);
    if (!buf) { fprintf(stderr, "read %s failed\n", in); return 2; }
    if (!one_pkg_is(T64(buf, len))) { fprintf(stderr, "%s: not a section in the server packaging\n", in); return 2; }

    /* ---- open and edit ---------------------------------------------------- */
    printf("-- edit\n");
    zone = new_zone("PKGEDIT");
    doc = one_doc_open(zone, T64(buf, len), &err);
    if (!doc) { fprintf(stderr, "open: %.*s\n", WHY_ARGS(err)); return 1; }
    np = one_doc_page_count(doc);
    /* a title and a paragraph whose text the writer can replace, each on
     * the first page that has one (a page of ink and pictures has no
     * paragraph) */
    for (ti = 0; ti < np && !title; ti++) title = utitle(doc, ti);
    ti--;
    for (pi = 0; pi < np && !para; pi++) para = editable_run(one_doc_page(doc, pi), title_of(one_doc_page(doc, pi)));
    pi--;
    if (!title && !para) {
        printf("       SKIPPED: no run of text to edit\n");
        free(buf);
        return 0;
    }
    before = doc_dump(doc);
    any = title ? title : para;
    CHECK(any->src_decl_id == ONE_DECL_PKG && (!para || para->src_decl_id == ONE_DECL_PKG),
          "the runs are marked as declared in the package");
    t_old = title ? text_of(title) : strdup("");
    p_old = para ? text_of(para) : strdup("");
    printf("       title \"%.60s\", paragraph \"%.60s\"\n", t_old, p_old);

    CHECK(one_node_set_text(doc, any, T(&tv, "two\nlines")) == ONE_E_BADARG && any->edits == 0,
          "text with a line feed is refused, node unchanged");
    for (k = 0, asc = NULL; (size_t) k < np && !asc; k++) asc = ascii_run(one_doc_page(doc, (size_t) k));
    if (asc)
        CHECK(one_node_set_text(doc, asc, T(&tv, "Kanji \xE6\x97\xA5")) == ONE_E_UNSUPPORTED && asc->edits == 0,
              "a run of one-byte text given a character Windows-1252 lacks is refused, node unchanged");

    {
        uint8_t *image = NULL;
        size_t outlen = 0;
        st = t_save(doc, NULL, &image, &outlen, &err);
        CHECK(st == ONE_S_OK && outlen == len && image && memcmp(image, buf, len) == 0,
              "save with no edits returns the source unchanged");
    }

    snprintf(t_new, sizeof t_new, "%s (edited)", t_old);
    /* with characters from beyond ASCII that Windows-1252 has, so that a run
     * of one-byte text is written with its code page */
    snprintf(p_new, sizeof p_new, "%s Saved by the packaging writer: K\xC3\xA4se f\xC3\xBCr 5 \xE2\x82\xAC.", p_old);
    if (title) CHECK(one_node_set_text(doc, title, T(&tv, t_new)) == ONE_S_OK, "longer title recorded");
    if (para) CHECK(one_node_set_text(doc, para, T(&tv, p_new)) == ONE_S_OK, "longer paragraph recorded");
    /* and a run of one-byte text, if there is one besides those two: written
     * back in Windows-1252, read back as the same text */
    if (asc && asc != para && asc != title) {
        a_old = text_of(asc);
        if (*a_old) {
            snprintf(a_new, sizeof a_new, "%s Edited: K\xC3\xA4se f\xC3\xBCr 5 \xE2\x82\xAC.", a_old);
            CHECK(one_node_set_text(doc, asc, T(&tv, a_new)) == ONE_S_OK, "a run of one-byte text recorded");
        } else {
            free(a_old);
            a_old = NULL;
        }
    }
    {
        uint8_t *image = NULL;
        size_t outlen = 0;
        st = t_save(doc, NULL, &image, &outlen, &err);
        CHECK(st == ONE_E_BADARG && !image, "save of edits without a random source is refused");
        st = t_save(doc, dead_rnd, &image, &outlen, &err);
        CHECK(st == ONE_E_BADARG && !image, "save with a random source that fails is refused");
    }
    saved = save_copy(doc, &slen, &st);
    CHECK(st == ONE_S_OK && saved, "saved");
    if (!saved) return 1;
    printf("       %zu -> %zu bytes\n", len, slen);
    if (outpath) {
        FILE *f = fopen(outpath, "wb");
        if (f) { fwrite(saved, 1, slen, f); fclose(f); printf("       wrote %s\n", outpath); }
    }

    /* ---- the envelope ---------------------------------------------------- */
    printf("-- the saved image\n");
    CHECK(one_pkg_is(T64(saved, slen)), "it is a section in the server packaging");
    CHECK(slen > 68 && !memcmp(saved, buf, 68), "it begins with the source's header (file type, identity, format)");
    CHECK(slen >= 3 && saved[slen - 3] == 0x55 && saved[slen - 2] == 0xEB && saved[slen - 1] == 0x01,
          "it ends with the package's end (0x55) and Packaging End (0x1EB), nothing after them");
    if (title) {
        /* the title as UTF-16 text: only a title of ASCII can be counted so */
        /* the run in its own form, the cached copies as UTF-16 */
        unsigned n_old = count_utf16(buf, len, t_new) + count_bytes(buf, len, t_new);
        unsigned n = count_utf16(saved, slen, t_new) + count_bytes(saved, slen, t_new);
        printf("       the new title is written %u times%s\n", n, title->src_text_ascii ? " (the run as one-byte text)" : "");
        CHECK(n_old == 0, "the new title is not in the source");
        if (copies >= 0) CHECK(n == (unsigned) copies, "the new title is written as often as asked (--copies)");
    }

    /* ---- through the reader ------------------------------------------------ */
    printf("-- reopened\n");
    doc2 = one_doc_open(new_zone("PKGEDIT2"), T64(saved, slen), &err);
    CHECK(doc2 != NULL, "the saved image opens");
    if (!doc2) { printf("       open: %.*s\n", WHY_ARGS(err)); return 1; }
    after = doc_dump(doc2);
    /* what it must read: the tree as edited in memory (set_text changed the
     * edited runs' text there and nothing else - checked first: as many
     * lines differ from the tree as read as there were runs edited) */
    expect = doc_dump(doc);
    CHECK(lines_differing(before, expect) == (size_t) ((title != NULL) + (para != NULL) + (a_old != NULL)),
          "in memory, the edits changed the edited runs and nothing else");
    CHECK(strcmp(after, expect) == 0, "every page reads as edited: the edited runs changed, nothing else");
    if (strcmp(after, expect)) printf("---- expected\n%s---- got\n%s", expect, after);
    {
        one_doc_info info;
        one_doc_info_get(doc2, &info);
        CHECK(info.packaged, "it is read as a packaged section");
    }

    /* ---- again and again on top -------------------------------------------- */
    printf("-- %d saves, each on the one before\n", ROUNDS);
    cur = saved;
    clen = slen;
    {
        int ok_all = 1;
        size_t first = slen, tp = para ? pi : ti;
        const char *base = para ? p_new : t_new;
        for (k = 0; k < ROUNDS && ok_all; k++) {
            /* two zones a round, given back at its end: a section of many
             * megabytes saved 25 times would otherwise hold every copy */
            unsigned int z1 = new_zone("PKGROUND"), z2 = new_zone("PKGROUND2");
            one_doc *d = one_doc_open(z1, T64(cur, clen), &err);
            one_node *r;
            char want[4200];
            uint8_t *next;
            size_t nlen;
            if (!d) { printf("       round %d: open: %.*s\n", k, WHY_ARGS(err)); ok_all = 0; break; }
            r = target(d, tp, para != NULL);
            snprintf(want, sizeof want, "%s Round %d.", base, k + 1);
            if (!r || one_node_set_text(d, r, T(&tv, want)) != ONE_S_OK) { printf("       round %d: edit\n", k); ok_all = 0; break; }
            next = save_copy(d, &nlen, &st);
            if (!next) { ok_all = 0; break; }
            d = one_doc_open(z2, T64(next, nlen), &err);
            r = target(d, tp, para != NULL);
            if (!r) { printf("       round %d: reopen: %.*s\n", k, WHY_ARGS(err)); ok_all = 0; free(next); break; }
            {
                char *got = text_of(r);
                if (strcmp(got, want)) { printf("       round %d: reads \"%s\"\n", k, got); ok_all = 0; }
                free(got);
            }
            if (cur != saved) free(cur);
            cur = next;
            clen = nlen;
            lib$delete_vm_zone(&z1);
            lib$delete_vm_zone(&z2);
        }
        if (cur != saved) free(cur);
        CHECK(ok_all, "every round reopens and shows its own edit");
        printf("       %zu -> %zu bytes after %d more saves\n", first, clen, ROUNDS);
        /* each save adds what it changes, and leaves out the storage index and
         * the cell manifest it replaces: the file grows by about the size of
         * the edited objects, not by a copy of the page */
        CHECK(clen <= first + (size_t) ROUNDS * (strlen(base) * 2 + 8192), "the file grows by the edits, not by copies");
    }

    /* ---- two pages in one save --------------------------------------------- */
    {
        size_t a0, a1;
        one_doc *d = one_doc_open(new_zone("PKGTWO"), T64(buf, len), &err);
        one_node *t0 = NULL, *t1 = NULL;
        printf("-- two pages in one save\n");
        for (a0 = 0; a0 < np && !(t0 = utitle(d, a0)); a0++) ;
        for (a1 = a0 + 1; a1 < np && !(t1 = utitle(d, a1)); a1++) ;
        if (t0 && t1) {
            char *a = text_of(t0), *b = text_of(t1), na[4200], nb[4200];
            uint8_t *img;
            size_t ilen;
            snprintf(na, sizeof na, "%s A", a);
            snprintf(nb, sizeof nb, "%s B", b);
            CHECK(one_node_set_text(d, t0, T(&tv, na)) == ONE_S_OK && one_node_set_text(d, t1, T(&tv, nb)) == ONE_S_OK,
                  "both titles recorded");
            img = save_copy(d, &ilen, &st);
            CHECK(img != NULL, "saved");
            if (img) {
                one_doc *e = one_doc_open(new_zone("PKGTWO2"), T64(img, ilen), &err);
                char *x = e && utitle(e, a0) ? text_of(utitle(e, a0)) : strdup("");
                char *y = e && utitle(e, a1) ? text_of(utitle(e, a1)) : strdup("");
                CHECK(e && !strcmp(x, na) && !strcmp(y, nb), "both pages show their new titles");
                free(x); free(y); free(img);
            }
            free(a); free(b);
        } else
            printf("       SKIPPED: fewer than two pages with a title to edit\n");
    }

    /* ---- what the writer refuses ------------------------------------------- */
    printf("-- refusals (one_pkg_append called directly)\n");
    {
        static seenset ss;
        one_pkg_sink sink = { s_space, s_object, NULL };
        one_doc *d = one_doc_open(new_zone("PKGREFUSE"), T64(buf, len), &err);
        one_node *t = d ? (title ? utitle(d, ti) : target(d, pi, 1)) : NULL;
        const seen *sv;
        one_pkg_edit e[2];
        struct dsc64$descriptor out;
        unsigned int z = new_zone("PKGREFUSE2");
        static const uint8_t set[] = { 0x00, 0x00, 0x00, 0x80, 0x00, 0x00 };   /* an empty property set */

        ss.n = 0;
        if (t) {
            mem_fill(&ss.want, 0, sizeof ss.want);
            memcpy(ss.want.guid, t->oid_guid, 16);
            ss.want.n = t->oid_n;
        }
        CHECK(one_pkg_read(z, T64(buf, len), &sink, &ss, NULL, &err), "the reader hands the objects on");
        sv = t ? seen_of(&ss, t) : NULL;
        CHECK(sv != NULL, "the edited run's object is among them");
        if (sv) {
            /* the space of the run's own page: its last declaration (the
             * reader gives a page's objects after its space; a page with a
             * copy of the object elsewhere has it in each space - the one
             * the run came from is the one with its property set) */
            size_t q;
            for (q = ss.n; q-- > 0; )
                if (ss.v[q].key.n == t->oid_n && !memcmp(ss.v[q].key.guid, t->oid_guid, 16) &&
                    ss.v[q].pset.stp == t->src_pset.stp) { sv = &ss.v[q]; break; }
        }
        if (sv) {
            mem_fill(e, 0, sizeof e);
            blk_init(&e[0].blk, one_pkg_edit_BID, sizeof e[0]);
            e[0].osid = sv->osid;
            e[0].key = sv->key;
            e[0].pset_old = sv->pset;
            dsc64_view(&e[0].pset, set, sizeof set);
            st = one_pkg_append(z, T64(buf, len), TA(e, 1), test_rnd, &out, &err);
            CHECK(st == ONE_S_OK && out.dsc64$q_length > 0, "the object as the reader found it: written");
            e[0].pset_old.stp += 1;
            st = one_pkg_append(z, T64(buf, len), TA(e, 1), test_rnd, &out, &err);
            CHECK(st == ONE_E_CORRUPT && !out.dsc64$pq_pointer, "an object not where the reader found it: refused");
            e[0].pset_old.stp -= 1;
            e[1] = e[0];
            st = one_pkg_append(z, T64(buf, len), TA(e, 2), test_rnd, &out, &err);
            CHECK(st == ONE_E_BADARG, "an object named twice: refused");
            e[1].osid.n ^= 0x5A5A;
            st = one_pkg_append(z, T64(buf, len), TA(e + 1, 1), test_rnd, &out, &err);
            CHECK(st == ONE_E_UNSUPPORTED, "a space the package has no cell for: refused");
            st = one_pkg_append(z, T64(buf, len), TA(e, 1), dead_rnd, &out, &err);
            CHECK(st == ONE_E_BADARG && !out.dsc64$pq_pointer, "no random bytes: refused, nothing returned");
            st = one_pkg_append(z, T64(buf, 200), TA(e, 1), test_rnd, &out, &err);
            CHECK(st == ONE_E_CORRUPT, "a package cut short: refused");
        }
        free(ss.v);
    }

    free(buf); free(saved); free(before); free(after); free(expect); free(t_old); free(p_old); free(a_old);
    printf(fails ? "\n%d CHECK(S) FAILED\n" : "\nALL CHECKS PASSED\n", fails);
    return fails ? 1 : 0;
}
