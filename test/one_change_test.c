/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_change_test.c - the requests that change a page through cobalt
 * (onepkg.c, "changes to a page"; onepkg.h): made from a section's cobalt
 * answer (--in, as one_pack.cobalt_answer writes it) for its page --page
 * (from 1), whose identities the model gives (one_doc_page_ids), and
 * written to --out for one_change_check.py, which applies the request as a
 * host does and reads what the host then holds with the server's own view.
 * One change a run (--op):
 *
 *   rich     a new outline with what a paragraph can have: a heading, runs
 *            bold, italic and coloured, highlighted, of another font and
 *            size and struck through, superscript; bullets and numbers;
 *            three levels; an empty paragraph (one_pkg_put_outline);
 *   rewrite  the page's last outline with its first paragraph kept and the
 *            others replaced: a heading and a bullet with a bold run;
 *   rewrite-first  the page's first outline - the sample's own, a text and
 *            a picture - with its text replaced by one with a bold word
 *            and its picture kept;
 *   picture  a picture at 3, 20 half-inches, shown 4 by 2, of the size 8 by
 *            4, with a web version (one_pkg_new_picture: in an outline of
 *            its own, as OneNote inserts one) - the picture's file 120000
 *            bytes, longer than a stream object's short header holds;
 *   picture-in  the page's last outline rewritten: its first paragraph
 *            kept, a new picture after it (a PNG of one pixel, shown 2 by
 *            1, no web version), a new paragraph after that;
 *   refile   the files of the page's last picture written anew, wherever
 *            it is on the page (one_pkg_refile);
 *   remove   the page's last child taken off it (one_pkg_remove);
 *   move     the page's last child (the picture of op picture) to 6, 2
 *            half-inches (one_pkg_move);
 *   move-outline  the page's last outline to 5, 30 half-inches;
 *   ink      the page's last ink container (the sample's, four strokes)
 *            taken away and three strokes drawn, each in a container of its
 *            own: a line with a pen, a highlighter's stroke, a dot with the
 *            line's pen (one_pkg_ink);
 *   ink-move the page's last ink container (the dot's, after op ink) taken
 *            away and its stroke put on again 2 cm to the right - as the
 *            editing page moves a stroke;
 *   arrange  every ink container of the page sent to the back, under its
 *            title and outlines (one_pkg_arrange, ONE_ARRANGE_BACK);
 *   table    a new outline at 2, 30 half-inches with a paragraph, a table of
 *            two rows of three cells (spec_table) and a paragraph after it;
 *   table-keep  that outline (the page's last) rewritten: its first
 *            paragraph changed, the table kept by its identity, the last
 *            paragraph kept;
 *   link     the page's last outline rewritten: its first paragraph kept,
 *            then "Mail: " and a link to mailto:martin@example.com showing
 *            the address, " (work)" after it, then a paragraph with a link
 *            to javascript:alert(1) showing "click" - each link as OneNote
 *            writes one: its field code hidden, its text a link run -, then
 *            "See " and an address typed as text, http://example.org/page,
 *            its last word bold, " too" after it: link runs of the other
 *            form, no field code;
 *   align    a new outline at 2, 40 half-inches: a paragraph at the left, one
 *            centred, one at the right, the second a heading;
 *   unpage   the page taken out of the section: the page series that names
 *            it - the model says which, and that it names this page alone
 *            (one_doc_page_series) - off the section node;
 *   space    a new outline at 2, 45 half-inches: a paragraph without room
 *            around its lines, one with all three lengths (0.416667
 *            half-inches before and after, a line of the next float above
 *            it - told apart only by their last bit), one with the space
 *            after it alone;
 *   tags     a new outline at 2, 50 half-inches with note tags: a To Do, one
 *            done with a star beside it, a marked paragraph (a tag with a
 *            colour and no drawing), a table with a tag whose cell has one;
 *   tags-rewrite  that outline (the page's last) rewritten: its first
 *            paragraph's text changed and its To Do ticked, named by the
 *            identity the page has it under, the next one kept, a new To Do
 *            and a new tag named by what they are - the first of them the
 *            page's own definition;
 *   nested   the outline of the sample's --nested rewritten as the editing
 *            page does it: "Below it" with a new text, the three others kept,
 *            each at the level the view shows it at;
 *   longest  a new outline at 2, 60 half-inches whose one paragraph is the
 *            most a change may say of one: 8000 code units in 64 runs, an
 *            alignment and nine note tags - what must fit a new object's
 *            property set (onepkg.c, NSET_DATA);
 *   settext  the paragraph "Mail: ..." of op link given the text "E-Mail:
 *            ..." and "(at work)" as a text alone (one_node_set_text), its
 *            formatting runs following it (runs_moved).
 *
 * For every op it checks first what must be refused, each with a reason and
 * nothing returned: for rich, a spec with a paragraph of level 0 and one of
 * level 10, a run that does not end at its text's
 * end, an unknown style, a format with an unknown flag, a font name that is
 * not ASCII, more than 48 formats; for picture, a place off the page, no
 * picture, an extension that is neither PNG nor JPEG; for remove, a child
 * that is not on the page; for a move, a node not in the page's space and a
 * place off the page; for ink, nothing to do, 49 strokes, a container named
 * twice, a point off the page, a pen too thin, a raster operation that is
 * neither a pen's nor a highlighter's, a stroke whose pen the request has
 * not, a stroke of 2001 points, and a container that is not on the page;
 * and that the longest path one is let through fits its object; for
 * align, a kept paragraph with an alignment and an alignment that is none;
 * for unpage, what is no child of the section node (the page node itself);
 * for space, a length that is none (a negative one), a kept paragraph with
 * room and a length the spec does not say it gives;
 * for tags, a definition with no label, one of a shape that is none, one on
 * no paragraph, one twice on a paragraph, ten on one, a tag on a kept
 * paragraph; for tags-rewrite, a definition the page has not; for arrange,
 * nothing to arrange, a child named twice, a way of arranging
 * that is none, and a child that is not on the page; for table, a table of
 * no row, a column too narrow, a cell left without a paragraph, a table in
 * a cell, and a cell's paragraph after the table has ended; for
 * picture-in, two new pictures, a picture paragraph without a file, a
 * file without a picture paragraph, and a picture of size 0; for link,
 * hidden text that is no link, a field code without U+FDDF, a field code
 * with no link text after it, and one followed by text that is no link,
 * link text with no field code before it, and an address that is no link;
 * for settext, a field code changed, one taken away with its link, text
 * put before a field code the paragraph begins with, and a text shorter
 * than a character a run; for refile, a node that is not there and one that
 * is no picture - and, of settext, what a text's runs become where one is
 * replaced as a whole, put in between two runs, or changed twice.
 * And that the same random bytes give the same request, byte for byte.
 *
 * Libc harness; the writer it drives is pure vmsrt.
 *   ./one_change_test --in answer.bin --out request.bin --op rich [--page 1]
 */
#include "onepkg.h"
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* xorshift64*, as in one_page_test: repeatable GUIDs, a seed of its own
 * (one_new_test's or one_outline_test's would give this request the GUID of
 * the section or the outline those tests made) */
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

static int fails;
#define CHECK(cond, what) do { if (cond) printf("  ok   %s\n", what); else { printf("  FAIL %s\n", what); fails++; } } while (0)
#define CREATED 134420688000000000ull   /* 2026-12-18 12:00 UTC as a FILETIME */
/* an hour later: when the rewrite is made, so that one_change_check.py can
 * tell a paragraph that kept its times from one that has the change's */
#define LATER   (CREATED + 36000000000ull)

static one_xguid g_space, g_page;

/* a random source that has nothing to give */
static int dead_rnd(struct dsc$descriptor *out) { (void) out; return 0; }

/* who makes the change (--author, UTF-16LE: OneNote shows it beside the
 * paragraphs the change writes) */
static uint8_t g_author[512];
static size_t g_author_len;
#define AUTHOR T64(g_author, g_author_len)

/* a 1 x 1 PNG, the colour of the editor's frame: the web version */
static const uint8_t K_PNG[69] = {
    0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x01,0x00,
    0x00,0x00,0x01,0x08,0x02,0x00,0x00,0x00,0x90,0x77,0x53,0xDE,0x00,0x00,0x00,0x0C,0x49,0x44,0x41,0x54,0x78,
    0x9C,0x63,0x28,0x97,0x5C,0x05,0x00,0x02,0x45,0x01,0x3B,0x5D,0xBB,0x1D,0x03,0x00,0x00,0x00,0x00,0x49,0x45,
    0x4E,0x44,0xAE,0x42,0x60,0x82 };

/* ---- building an outline spec ------------------------------------------- */
#define MAXP 16
#define MAXR 80
static one_para  g_paras[MAXP];
static one_run   g_runs[MAXR];
static one_fmt   g_fmts[64];
static uint8_t   g_text[20000];
static float     g_widths[16];
static one_tagdef  g_tagdefs[40];
static one_tag_ref g_tags[32];
static size_t    g_np, g_nr, g_nf, g_tl, g_nw, g_nd, g_nt;

static void spec_reset(void)
{
    g_np = g_nr = g_nf = g_tl = g_nw = g_nd = g_nt = 0;
    mem_fill(g_paras, 0, sizeof g_paras);
}

/* the definition of a note tag by what it is (onepkg.h, one_tagdef): its
 * number for tag() */
static uint32_t tagdef(const char *label, uint32_t shape, uint32_t type, uint32_t highlight)
{
    one_tagdef *d = &g_tagdefs[g_nd];
    size_t i, n = strlen(label);
    mem_fill(d, 0, sizeof *d);
    d->shape = shape;
    d->type = type;
    d->highlight = highlight;
    d->label_at = g_tl;
    d->label_len = 2u * n;
    for (i = 0; i < n; i++) { g_text[g_tl++] = (uint8_t) label[i]; g_text[g_tl++] = 0; }
    return (uint32_t) g_nd++;
}

/* ... and by the identity the page has it under */
static uint32_t tagdef_known(const one_xguid *key)
{
    one_tagdef *d = &g_tagdefs[g_nd];
    mem_fill(d, 0, sizeof *d);
    d->known = 1;
    d->key = *key;
    return (uint32_t) g_nd++;
}

/* a note tag of paragraph p, after those it has */
static void tag(one_para *p, uint32_t def, uint32_t done, uint32_t created, uint32_t completed)
{
    one_tag_ref *g = &g_tags[g_nt];
    if (!p->ntags) p->tag_at = (uint32_t) g_nt;
    g->def = def;
    g->done = done;
    g->created = created;
    g->completed = completed;
    g_nt++;
    p->ntags++;
}

static uint32_t fmt(uint32_t flags, uint32_t colour, uint32_t highlight, uint32_t size2, const char *font)
{
    one_fmt *f = &g_fmts[g_nf];
    mem_fill(f, 0, sizeof *f);
    f->flags = flags;
    f->colour = colour;
    f->highlight = highlight;
    f->size2 = size2;
    if (font) mem_move(f->font, font, strlen(font) < ONE_FMT_FONT_MAX ? strlen(font) : ONE_FMT_FONT_MAX - 1);
    return (uint32_t) g_nf++;
}

/* a paragraph of level, style and list; its runs added by run() */
static one_para *para(uint32_t level, uint32_t style, uint32_t list)
{
    one_para *p = &g_paras[g_np++];
    p->level = level;
    p->style = style;
    p->list = list;
    p->text_at = g_tl;
    p->run_at = (uint32_t) g_nr;
    return p;
}

/* a run of ASCII text in format f, at the end of paragraph p */
static void run(one_para *p, const char *z, uint32_t f)
{
    size_t i, n = strlen(z);
    for (i = 0; i < n; i++) { g_text[g_tl++] = (uint8_t) z[i]; g_text[g_tl++] = 0; }
    p->text_len += 2u * n;
    g_runs[g_nr].end = (uint32_t) (p->text_len / 2u);
    g_runs[g_nr].fmt = f;
    g_nr++;
    p->nruns++;
}

/* a hyperlink's field code as OneNote writes one (onepkg.h, ONE_FMT_LINK):
 * U+FDDF, then HYPERLINK "url", in format f, at the end of paragraph p */
static void run_field(one_para *p, const char *url, uint32_t f)
{
    char z[160];
    size_t i, n;
    snprintf(z, sizeof z, "HYPERLINK \"%s\"", url);
    n = strlen(z);
    g_text[g_tl++] = 0xDF; g_text[g_tl++] = 0xFD;
    for (i = 0; i < n; i++) { g_text[g_tl++] = (uint8_t) z[i]; g_text[g_tl++] = 0; }
    p->text_len += 2u * (n + 1u);
    g_runs[g_nr].end = (uint32_t) (p->text_len / 2u);
    g_runs[g_nr].fmt = f;
    g_nr++;
    p->nruns++;
}

static void spec_of(one_outline_spec *s)
{
    mem_fill(s, 0, sizeof *s);
    blk_init(&s->blk, one_outline_spec_BID, sizeof *s);
    dsc64_view(&s->text, g_text, g_tl);
    s->paras = *TA(g_paras, g_np);
    s->runs = *TA(g_runs, g_nr);
    s->fmts = *TA(g_fmts, g_nf);
    s->widths = *TA(g_widths, g_nw);
    s->tagdefs = *TA(g_tagdefs, g_nd);
    s->tags = *TA(g_tags, g_nt);
    dsc64_init(&s->pic);
    dsc64_init(&s->web);
    (void) dsc_view(&s->ext, (const void *) 0, 0);
}

/* the spec of op table (the head comment): a paragraph, a table of two rows
 * of three cells - each cell's text its row and column, the middle one of
 * the second row with a second paragraph a level deeper, the last cell
 * empty -, a paragraph after it */
static void spec_table(void)
{
    uint32_t plain, r, c;
    one_para *p, *t;
    char z[8];
    spec_reset();
    plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
    p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
    run(p, "Above the table", plain);
    t = para(1, ONE_STYLE_P, ONE_LIST_NONE);
    t->rows = 2;
    t->cols = 3;
    t->borders = 1;
    t->width_at = (uint32_t) g_nw;
    g_widths[g_nw++] = 1.031f;
    g_widths[g_nw++] = 3.0f;
    g_widths[g_nw++] = 2.5f;
    for (r = 0; r < 2; r++)
        for (c = 0; c < 3; c++) {
            p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
            p->in_table = 2;
            p->cell = r * 3u + c;
            z[0] = 'R'; z[1] = (char) ('1' + r); z[2] = ' '; z[3] = 'C'; z[4] = (char) ('1' + c); z[5] = 0;
            if (r * 3u + c != 5u) run(p, z, plain);
            if (r * 3u + c == 4u) {
                p = para(2, ONE_STYLE_P, ONE_LIST_BULLET);
                p->in_table = 2;
                p->cell = 4;
                run(p, "nested", plain);
            }
        }
    p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
    run(p, "Below the table", plain);
}

/* the spec of op rich (the head comment) */
static void spec_rich(void)
{
    uint32_t plain, bold, red, mark, mono, sup;
    one_para *p;
    spec_reset();
    plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
    bold = fmt(ONE_FMT_BOLD, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
    red = fmt(ONE_FMT_ITALIC, 0x000000FFu, ONE_FMT_COLOUR_NONE, 0, NULL);
    mark = fmt(0, ONE_FMT_COLOUR_NONE, 0x0000FFFFu, 0, NULL);
    mono = fmt(ONE_FMT_STRIKE, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 24u, "Courier New");
    sup = fmt(ONE_FMT_SUPER, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
    p = para(1, ONE_STYLE_H1, ONE_LIST_NONE);
    run(p, "Heading", plain);
    p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
    run(p, "Bold", bold);
    run(p, " and ", plain);
    run(p, "italic red", red);
    p = para(1, ONE_STYLE_P, ONE_LIST_BULLET);
    run(p, "First bullet", plain);
    p = para(2, ONE_STYLE_P, ONE_LIST_BULLET);
    run(p, "Nested ", plain);
    run(p, "marked", mark);
    p = para(3, ONE_STYLE_P, ONE_LIST_NONE);
    run(p, "Third level", plain);
    p = para(1, ONE_STYLE_P, ONE_LIST_NUMBER);
    run(p, "One", plain);
    p = para(1, ONE_STYLE_P, ONE_LIST_NUMBER);
    run(p, "Two", plain);
    p = para(1, ONE_STYLE_CODE, ONE_LIST_NONE);
    run(p, "struck", mono);
    p = para(1, ONE_STYLE_P, ONE_LIST_NONE);              /* an empty one */
    p = para(2, ONE_STYLE_H2, ONE_LIST_NONE);
    run(p, "E=mc", plain);
    run(p, "2", sup);
    (void) p;
}

static void write_out(const char *path, const struct dsc64$descriptor *req)
{
    FILE *f;
    if (!path || !req->dsc64$pq_pointer) return;
    f = fopen(path, "wb");
    if (f) { fwrite(req->dsc64$pq_pointer, 1, (size_t) req->dsc64$q_length, f); fclose(f); printf("       wrote %s\n", path); }
    else { printf("  FAIL cannot write %s\n", path); fails++; }
}

/* the page's last child of kind k (any kind where k is ONE_UNKNOWN) */
static const one_node *last_child(const one_node *page, one_kind k)
{
    const one_node *c, *last = NULL;
    for (c = page->first_child; c; c = c->next)
        if (c->kind != ONE_TITLE && (k == ONE_UNKNOWN || c->kind == k)) last = c;
    return last;
}

static void key_of(const one_node *n, one_xguid *x)
{
    mem_move(x->guid, n->oid_guid, 16);
    x->n = n->oid_n;
}

/* an ink change (op ink, ink-move): its containers to take away, pens,
 * strokes and points, and the spec that views them */
static one_xguid g_drops[4];
static one_pen g_pens[4];
static one_ink_stroke g_strokes[64];
static int32_t g_points[2 * 4200];
static size_t g_ndrop, g_npen, g_nst, g_npt;
static void ink_reset(void) { g_ndrop = g_npen = g_nst = g_npt = 0; }
static uint32_t ink_pen(uint32_t colour, float w, float h, uint32_t tip, uint32_t transp, uint32_t rop)
{
    one_pen *p = &g_pens[g_npen];
    p->colour = colour; p->width = w; p->height = h; p->tip = tip; p->transparency = transp; p->rop = rop;
    return (uint32_t) g_npen++;
}
static void ink_stroke(uint32_t pen, const int32_t *xy, size_t n)
{
    one_ink_stroke *st = &g_strokes[g_nst++];
    st->pen = pen;
    st->point_at = (uint32_t) (2 * g_npt);
    st->npoints = (uint32_t) n;
    mem_move(&g_points[2 * g_npt], xy, 2 * n * sizeof(int32_t));
    g_npt += n;
}
static void ink_spec_of(one_ink_spec *s)
{
    mem_fill(s, 0, sizeof *s);
    blk_init(&s->blk, one_ink_spec_BID, sizeof *s);
    arr_view(&s->drop, g_drops, sizeof g_drops[0], g_ndrop);
    arr_view(&s->pens, g_pens, sizeof g_pens[0], g_npen);
    arr_view(&s->strokes, g_strokes, sizeof g_strokes[0], g_nst);
    arr_view(&s->points, g_points, sizeof g_points[0], 2 * g_npt);
}
/* the three strokes of op ink, with the sample's container taken away */
static void ink_three(const one_xguid *box)
{
    static const int32_t line[] = { 2540, 12700, 5080, 13970, 7620, 12700 };
    static const int32_t mark[] = { 2540, 15240, 10160, 15240 };
    static const int32_t dot[] = { 12700, 15240 };
    uint32_t pen, hl;
    ink_reset();
    g_drops[g_ndrop++] = *box;
    pen = ink_pen(0x00402010u, 50.0f, 50.0f, 0, 0, ONE_ROP_COPY);
    hl = ink_pen(0x0020F3FAu, 500.0f, 70.0f, 1, 127, ONE_ROP_MASK);
    ink_stroke(pen, line, 3);
    ink_stroke(hl, mark, 2);
    ink_stroke(pen, dot, 1);
}
/* an ink spec refused: with a reason, nothing returned */
static void ink_refused(const struct dsc64$descriptor *answer, unsigned int want, const char *what)
{
    one_ink_spec s;
    struct dsc64$descriptor none;
    const struct dsc$descriptor *why = NULL;
    unsigned int st;
    ink_spec_of(&s);
    rng_state = 0x1B873593CC9E2D51ull;
    st = one_pkg_ink(0, answer, test_rnd, &g_space, &g_page, &s, CREATED, NULL, &none, &why);
    CHECK(st == want && why && !none.dsc64$pq_pointer, what);
}

/* a spec refused: with a reason, nothing returned */
static void refused(const struct dsc64$descriptor *answer, const char *what)
{
    one_outline_spec s;
    struct dsc64$descriptor none;
    const struct dsc$descriptor *why = NULL;
    unsigned int st;
    spec_of(&s);
    rng_state = 0x94D049BB133111EBull;
    st = one_pkg_put_outline(0, answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 6.0f, 12.0f, &s, AUTHOR, CREATED, NULL, &none,
                             &why);
    CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, what);
}

/* the text node under n that reads exactly z (UTF-8, up to its null), or
 * NULL */
static one_node *text_node(one_node *n, const char *z)
{
    one_node *c, *r = NULL;
    size_t len = strlen(z), have = n->text.dsc64$pq_pointer ? (size_t) n->text.dsc64$q_length : 0;
    if (n->kind == ONE_RICH_TEXT && have >= len && !memcmp(n->text.dsc64$pq_pointer, z, len) &&
        (have == len || !n->text.dsc64$pq_pointer[len])) r = n;
    for (c = n->first_child; c && !r; c = c->next) r = text_node(c, z);
    return r;
}

/* the last picture under n, or NULL */
static const one_node *last_image(const one_node *n)
{
    const one_node *c, *r = n->kind == ONE_IMAGE ? n : NULL, *x;
    for (c = n->first_child; c; c = c->next) if ((x = last_image(c))) r = x;
    return r;
}

/* 1 if n has four runs that end at a, b, c and d - the last one's end may
 * count the text's null */
static int ends_are(const one_node *n, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const one_run *r = (const one_run *) n->runs.dsc$a_pointer;
    return n->nruns == 4 && r[0].end == a && r[1].end == b && r[2].end == c && (r[3].end == d || r[3].end == d + 1u);
}

int main(int argc, char **argv)
{
    const char *inpath = NULL, *outpath = NULL, *op = "rich", *author = "Test Author", *frompath = NULL;
    const char *ztitle = "";
    uint8_t *ans = NULL, *from = NULL;
    size_t alen = 0, flen = 0, i;
    unsigned long verno = 0;
    int keep = 0, back = 0;
    unsigned long pageno = 1;
    struct dsc64$descriptor answer, source, req, again, none, tv;
    const struct dsc$descriptor *why = NULL;
    unsigned int st, zone = 0;
    struct dsc$descriptor zn;
    one_outline_spec s;
    const one_node *page;
    one_doc *doc;
    long len;
    FILE *f;
    int a;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--in") && a + 1 < argc) inpath = argv[++a];
        else if (!strcmp(argv[a], "--out") && a + 1 < argc) outpath = argv[++a];
        else if (!strcmp(argv[a], "--page") && a + 1 < argc) pageno = strtoul(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--op") && a + 1 < argc) op = argv[++a];
        else if (!strcmp(argv[a], "--author") && a + 1 < argc) author = argv[++a];
        else if (!strcmp(argv[a], "--from") && a + 1 < argc) frompath = argv[++a];
        else if (!strcmp(argv[a], "--title") && a + 1 < argc) ztitle = argv[++a];
        else if (!strcmp(argv[a], "--keep")) keep = 1;
        else if (!strcmp(argv[a], "--version") && a + 1 < argc) verno = strtoul(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--back")) back = 1;
    }
    /* the name, ASCII, as the writer takes it: UTF-16LE, no null */
    for (g_author_len = 0; author[g_author_len / 2] && g_author_len + 2 <= sizeof g_author; g_author_len += 2) {
        g_author[g_author_len] = (uint8_t) author[g_author_len / 2];
        g_author[g_author_len + 1] = 0;
    }
    printf("== a change to a page through cobalt: %s\n", op);
    if (!inpath || !(f = fopen(inpath, "rb"))) { printf("  FAIL no section's cobalt answer (--in)\n"); return 1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len > 0) ans = (uint8_t *) malloc((size_t) len);
    if (ans) alen = fread(ans, 1, (size_t) len, f);
    fclose(f);
    if (!ans || alen != (size_t) len) { printf("  FAIL cannot read %s\n", inpath); return 1; }
    dsc64_view(&answer, ans, alen);
    /* --from: the section a page is copied from (--op copy), packaged or as
     * a cobalt answer - the page asked for is then a page of that section;
     * without it the page is copied within the section itself */
    dsc64_view(&source, ans, alen);
    if (frompath) {
        if (!(f = fopen(frompath, "rb"))) { printf("  FAIL cannot open %s (--from)\n", frompath); return 1; }
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0) from = (uint8_t *) malloc((size_t) len);
        if (from) flen = fread(from, 1, (size_t) len, f);
        fclose(f);
        if (!from || flen != (size_t) len) { printf("  FAIL cannot read %s\n", frompath); return 1; }
        dsc64_view(&source, from, flen);
    }
    dsc_view(&zn, "CHANGE", 6);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    doc = one_doc_open(zone, &source, &why);
    CHECK(doc && pageno >= 1 && one_doc_page_ids(doc, pageno - 1, &g_space, &g_page),
          "the model gives the page's object space and page node (one_doc_page_ids)");
    if (!doc || pageno < 1 || !one_doc_page_ids(doc, pageno - 1, &g_space, &g_page)) return 1;
    page = one_doc_page(doc, pageno - 1);
    dsc64_init(&req);
    dsc64_init(&again);

    if (!strcmp(op, "rich")) {
        /* what must be refused */
        spec_rich(); g_paras[0].level = 0;
        refused(&answer, "a paragraph of level 0: refused, with a reason, nothing returned");
        spec_rich(); g_paras[4].level = ONE_LEVEL_MAX + 1u;
        refused(&answer, "a level deeper than a change can say: refused, with a reason");
        spec_rich(); g_runs[0].end = 3;
        refused(&answer, "a run that does not end at its text's end: refused, with a reason");
        spec_rich(); g_paras[1].style = ONE_STYLE_COUNT;
        refused(&answer, "an unknown style: refused, with a reason");
        spec_rich(); g_fmts[1].flags = 0x200u;
        refused(&answer, "a format with an unknown flag: refused, with a reason");
        spec_rich(); g_fmts[4].font[0] = 0xC3; g_fmts[4].font[1] = 0xA4;
        refused(&answer, "a font name that is not ASCII: refused, with a reason");
        spec_rich();
        while (g_nf < 49) fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        refused(&answer, "49 formats: refused, with a reason");
        /* the request, twice */
        spec_rich();
        spec_of(&s);
        rng_state = 0x94D049BB133111EBull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 20.0f, 14.0f, &s, AUTHOR, CREATED, NULL, &req,
                                 &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 400, "a new outline with styles, runs, lists and levels: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x94D049BB133111EBull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 20.0f, 14.0f, &s, AUTHOR, CREATED, NULL,
                                 &again, &why);
    } else if (!strcmp(op, "rewrite")) {
        /* the last outline: its first paragraph kept, its second with a new
         * text (its element named: it keeps who wrote it first), a third
         * one new - and the content of each after the change handed back */
        const one_node *ol = last_child(page, ONE_OUTLINE), *el, *c;
        one_xguid okey, keep, keep_el, second_el, made_[3];
        struct dsc$descriptor_a made;
        uint32_t plain, bold;
        one_para *p;
        int have = 0, seconds = 0;
        CHECK(ol != NULL, "the page has an outline to rewrite");
        if (!ol) return 1;
        key_of(ol, &okey);
        for (el = ol->first_child; el && seconds < 2; el = el->next)
            if (el->kind == ONE_OUTLINE_ELEMENT)
                for (c = el->first_child; c && seconds < 2; c = c->next)
                    if (c->kind == ONE_RICH_TEXT) {
                        if (!have) { key_of(c, &keep); key_of(el, &keep_el); have = 1; }
                        else key_of(el, &second_el);
                        seconds++;
                    }
        CHECK(have && seconds == 2, "its first paragraph has a text to keep, its second one to change");
        if (!have || seconds < 2) return 1;
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        bold = fmt(ONE_FMT_BOLD, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = keep;
        p->element = keep_el;
        p = para(1, ONE_STYLE_H2, ONE_LIST_NONE);
        run(p, "Rewritten", plain);
        p->element = second_el;
        p = para(2, ONE_STYLE_P, ONE_LIST_BULLET);
        run(p, "kept above, ", plain);
        run(p, "new", bold);
        run(p, " below", plain);
        spec_of(&s);
        arr_view(&made, made_, sizeof made_[0], 3);
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s,
                                 T64(g_author, 3), LATER, NULL, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "an author's name of an odd number of bytes: refused, with a reason");
        mem_fill(made_, 0, sizeof made_);
        rng_state = 0xD6E8FEB86659FD93ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 &made, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "the outline rewritten, its first paragraph kept: made");
        CHECK(!memcmp(&made_[0], &keep, sizeof keep) && made_[1].n && made_[2].n &&
                  memcmp(&made_[1], &made_[2], sizeof keep) && memcmp(&made_[1], &keep, sizeof keep),
              "the content of each paragraph after the change handed back: the kept one's own, two new ones");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0xD6E8FEB86659FD93ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER, NULL,
                                 &again, &why);
        /* an outline that is not on the page */
        okey.n ^= 0x5A5Au;
        rng_state = 0xD6E8FEB86659FD93ull;
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED, NULL,
                                 &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "an outline that is not in the page's space: refused as gone, with a reason");
    } else if (!strcmp(op, "rewrite-first")) {
        /* the sample's own outline: its text replaced (its element named),
         * its picture kept (its element named) - the sample's paragraphs
         * have no authors: none is made up for them */
        const one_node *ol = NULL, *el, *c;
        one_xguid okey, pic, pic_el, text_el;
        uint32_t plain, bold;
        one_para *p;
        int have = 0, texted = 0;
        for (c = page->first_child; c && !ol; c = c->next)
            if (c->kind == ONE_OUTLINE) ol = c;
        CHECK(ol != NULL, "the page has a first outline");
        if (!ol) return 1;
        key_of(ol, &okey);
        for (el = ol->first_child; el; el = el->next)
            if (el->kind == ONE_OUTLINE_ELEMENT)
                for (c = el->first_child; c; c = c->next) {
                    if (c->kind == ONE_IMAGE && !have) { key_of(c, &pic); key_of(el, &pic_el); have = 1; }
                    if (c->kind == ONE_RICH_TEXT && !texted) { key_of(el, &text_el); texted = 1; }
                }
        CHECK(have && texted, "it holds a picture to keep and a text to replace");
        if (!have || !texted) return 1;
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        bold = fmt(ONE_FMT_BOLD, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Text", bold);
        run(p, " of the second revision, which replaces the first.", plain);
        p->element = text_el;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = pic;
        p->element = pic_el;
        spec_of(&s);
        rng_state = 0x8EBC6AF09C88C6E3ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED, NULL, &req,
                                 &why);
        CHECK(st == ONE_S_OK, "the sample's outline rewritten, its picture kept: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x8EBC6AF09C88C6E3ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED, NULL,
                                 &again, &why);
    } else if (!strcmp(op, "picture")) {
        static uint8_t big[120000];
        static const $DESCRIPTOR(k_png, ".png");
        static const $DESCRIPTOR(k_gif, ".gif");
        struct dsc64$descriptor pic, web, empty;
        mem_move(big, K_PNG, 8);                      /* a PNG's signature, then a pattern */
        for (i = 8; i < sizeof big; i++) big[i] = (uint8_t) (i * 7u + (i >> 9));
        dsc64_view(&pic, big, sizeof big);
        dsc64_view(&web, K_PNG, sizeof K_PNG);
        dsc64_init(&empty);
        why = NULL;
        st = one_pkg_new_picture(0, &answer, test_rnd, &g_space, &g_page, -1.0f, 20.0f, 4.0f, 2.0f, 8.0f, 4.0f, &pic,
                                 &k_png, &web, AUTHOR, CREATED, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a picture left of the page: refused, with a reason");
        why = NULL;
        st = one_pkg_new_picture(0, &answer, test_rnd, &g_space, &g_page, 3.0f, 20.0f, 4.0f, 2.0f, 8.0f, 4.0f, &empty,
                                 &k_png, &web, AUTHOR, CREATED, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no picture: refused, with a reason");
        why = NULL;
        st = one_pkg_new_picture(0, &answer, test_rnd, &g_space, &g_page, 3.0f, 20.0f, 4.0f, 2.0f, 8.0f, 4.0f, &pic,
                                 &k_gif, &web, AUTHOR, CREATED, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a GIF: refused, with a reason");
        rng_state = 0xA0761D6478BD642Full;
        st = one_pkg_new_picture(0, &answer, test_rnd, &g_space, &g_page, 3.0f, 20.0f, 4.0f, 2.0f, 8.0f, 4.0f, &pic,
                                 &k_png, &web, AUTHOR, CREATED, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > sizeof big, "a picture of 120000 bytes with a web version: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0xA0761D6478BD642Full;
        st = one_pkg_new_picture(0, &answer, test_rnd, &g_space, &g_page, 3.0f, 20.0f, 4.0f, 2.0f, 8.0f, 4.0f, &pic,
                                 &k_png, &web, AUTHOR, CREATED, &again, &why);
    } else if (!strcmp(op, "picture-in")) {
        /* the last outline: its first paragraph kept, a picture after it,
         * a new paragraph after that */
        static const $DESCRIPTOR(k_png, ".png");
        const one_node *ol = last_child(page, ONE_OUTLINE), *el, *c;
        one_xguid okey, keep, keep_el, made_[3];
        struct dsc$descriptor_a made;
        uint32_t plain;
        one_para *p;
        int have = 0;
        CHECK(ol != NULL, "the page has an outline to put a picture in");
        if (!ol) return 1;
        key_of(ol, &okey);
        for (el = ol->first_child; el && !have; el = el->next)
            for (c = el->kind == ONE_OUTLINE_ELEMENT ? el->first_child : NULL; c && !have; c = c->next)
                if (c->kind == ONE_RICH_TEXT) { key_of(c, &keep); key_of(el, &keep_el); have = 1; }
        CHECK(have, "its first paragraph has a text to keep");
        if (!have) return 1;
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = keep;
        p->element = keep_el;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->pic = 1;
        p->pic_w = 2.0f;
        p->pic_h = 1.0f;
        p->nat_w = 0.1f;
        p->nat_h = 0.1f;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Below the picture", plain);
        /* what must be refused: the spec's picture set on each try */
        spec_of(&s);
        dsc64_view(&s.pic, K_PNG, sizeof K_PNG);
        mem_move(&s.ext, &k_png, sizeof s.ext);
        g_paras[2].pic = 1; g_paras[2].pic_w = 2.0f; g_paras[2].pic_h = 1.0f; g_paras[2].nat_w = 0.1f;
        g_paras[2].nat_h = 0.1f; g_paras[2].text_len = 0; g_paras[2].nruns = 0;
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED,
                                 NULL, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "two new pictures: refused, with a reason");
        g_paras[2].pic = 0; g_paras[2].text_len = 34; g_paras[2].nruns = 1;
        dsc64_init(&s.pic);
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED,
                                 NULL, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a picture paragraph without a file: refused");
        dsc64_view(&s.pic, K_PNG, sizeof K_PNG);
        g_paras[1].pic = 0;
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED,
                                 NULL, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a file without a picture paragraph: refused");
        g_paras[1].pic = 1;
        g_paras[1].pic_w = 0.0f;
        why = NULL;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, CREATED,
                                 NULL, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a picture shown 0 wide: refused, with a reason");
        g_paras[1].pic_w = 2.0f;
        arr_view(&made, made_, sizeof made_[0], 3);
        mem_fill(made_, 0, sizeof made_);
        rng_state = 0x5DEECE66D1F2E3A4ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 &made, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "a picture put in the outline after its first paragraph: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        CHECK(!memcmp(&made_[0], &keep, sizeof keep) && made_[1].n && made_[2].n &&
                  memcmp(&made_[1], &made_[2], sizeof keep),
              "the content of each paragraph handed back: the kept text's own, the picture's, the new text's");
        rng_state = 0x5DEECE66D1F2E3A4ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 NULL, &again, &why);
    } else if (!strcmp(op, "link")) {
        /* the last outline: its first paragraph kept, two paragraphs with
         * links after it (the head comment) */
        const one_node *ol = last_child(page, ONE_OUTLINE), *el, *c;
        one_xguid okey, keep, keep_el;
        uint32_t plain, field, link, hidden_only, address, bold;
        one_para *p;
        int have = 0;
        CHECK(ol != NULL, "the page has an outline to put links in");
        if (!ol) return 1;
        key_of(ol, &okey);
        for (el = ol->first_child; el && !have; el = el->next)
            for (c = el->kind == ONE_OUTLINE_ELEMENT ? el->first_child : NULL; c && !have; c = c->next)
                if (c->kind == ONE_RICH_TEXT) { key_of(c, &keep); key_of(el, &keep_el); have = 1; }
        CHECK(have, "its first paragraph has a text to keep");
        if (!have) return 1;
        /* what must be refused, each on a spec of its own */
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        hidden_only = fmt(ONE_FMT_HIDDEN, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        link = fmt(ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run_field(p, "https://example.com/", hidden_only);
        run(p, "example", link);
        refused(&answer, "hidden text that is no link: refused, with a reason");
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        field = fmt(ONE_FMT_HIDDEN | ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        link = fmt(ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "HYPERLINK \"https://example.com/\"", field);
        run(p, "example", link);
        refused(&answer, "a field code without U+FDDF: refused, with a reason");
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        field = fmt(ONE_FMT_HIDDEN | ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Mail: ", plain);
        run_field(p, "mailto:a@example.com", field);
        refused(&answer, "a field code with no link text after it: refused, with a reason");
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        field = fmt(ONE_FMT_HIDDEN | ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run_field(p, "mailto:a@example.com", field);
        run(p, "a@example.com", plain);
        refused(&answer, "a field code followed by text that is no link: refused, with a reason");
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        link = fmt(ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "See ", plain);
        run(p, "example", link);
        refused(&answer, "link text with no field code before it: refused, with a reason");
        spec_reset();
        address = fmt(ONE_FMT_ADDRESS, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "http://example.org/", address);
        refused(&answer, "an address that is no link: refused, with a reason");
        /* the request */
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        field = fmt(ONE_FMT_HIDDEN | ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        link = fmt(ONE_FMT_LINK, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = keep;
        p->element = keep_el;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Mail: ", plain);
        run_field(p, "mailto:martin@example.com", field);
        run(p, "martin@example.com", link);
        run(p, " (work)", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run_field(p, "javascript:alert(1)", field);
        run(p, "click", link);
        address = fmt(ONE_FMT_LINK | ONE_FMT_ADDRESS, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        bold = fmt(ONE_FMT_LINK | ONE_FMT_ADDRESS | ONE_FMT_BOLD, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "See ", plain);
        run(p, "http://example.org/", address);
        run(p, "page", bold);
        run(p, " too", plain);
        spec_of(&s);
        rng_state = 0x2545F4914F6CDD1Dull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 NULL, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "the outline rewritten with two links and an address: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x2545F4914F6CDD1Dull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 NULL, &again, &why);
        (void) plain;
    } else if (!strcmp(op, "align")) {
        uint32_t plain, k;
        one_para *p;
        /* what must be refused, each on a spec of its own: an alignment
         * that is none; one of a content kept, which keeps its own */
        for (k = 0; k < 2u; k++) {
            spec_reset();
            plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
            p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
            if (k == 0u) run(p, "Askew", plain);
            else p->keep = 1;
            p->align = k == 0u ? ONE_ALIGN_RIGHT + 1u : ONE_ALIGN_CENTRE;
            refused(&answer, k == 0u ? "an alignment that is none: refused, with a reason"
                                     : "a kept paragraph with an alignment: refused, with a reason");
        }
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "At the left", plain);
        p = para(1, ONE_STYLE_H1, ONE_LIST_NONE);
        p->align = ONE_ALIGN_CENTRE;
        run(p, "In the middle", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->align = ONE_ALIGN_RIGHT;
        run(p, "At the right", plain);
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0x9FB21C651E98DF25ull;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 40.0f, 14.0f, &s, AUTHOR,
                                     CREATED, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "a new outline of three alignments: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "space")) {
        uint32_t plain, k;
        one_para *p;
        /* what must be refused, each on a spec of its own: a length that is
         * none (-1.0f: its sign bit makes its bits larger than any
         * length's); room for a content kept, which keeps its own; a bit of
         * has_space that names no length */
        for (k = 0; k < 3u; k++) {
            spec_reset();
            plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
            p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
            if (k == 1u) p->keep = 1;
            else run(p, "Askew", plain);
            p->has_space = k == 2u ? 1u << ONE_SPACE_COUNT : 1u << ONE_SPACE_AFTER;
            p->space_after = k == 0u ? 0xBF800000u : 0x3ED55555u;
            refused(&answer, k == 0u ? "room around a paragraph that is no length: refused, with a reason"
                             : k == 1u ? "a kept paragraph with room around it: refused, with a reason"
                                       : "room of a kind there is not: refused, with a reason");
        }
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Close", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->has_space = 7u;
        p->space_before = 0x3ED55555u;
        p->space_after = 0x3ED55555u;
        p->space_line = 0x3ED55556u;
        run(p, "Roomy", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->has_space = 1u << ONE_SPACE_AFTER;
        p->space_after = 0x3E555555u;
        run(p, "Room after", plain);
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0x5851F42D4C957F2Dull;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 45.0f, 14.0f, &s, AUTHOR,
                                     CREATED, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "a new outline with room around two of its paragraphs: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "tags")) {
        uint32_t plain, k, j, todo, star, mark;
        one_para *p;
        for (k = 0; k < 6u; k++) {
            static const char *const words[6] = { "a definition with no label", "a definition of a shape that is none",
                                                  "a definition no paragraph has", "a tag twice on one paragraph",
                                                  "ten tags on one paragraph", "a tag on a kept paragraph" };
            char say[80], name[3] = { 'T', 'A', 0 };
            spec_reset();
            plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
            todo = tagdef(k == 0u ? "" : "To Do", k == 1u ? ONE_TAG_SHAPE_MAX + 1u : 3u, 0u, ONE_FMT_COLOUR_NONE);
            for (j = 0; k == 4u && j < 9u; j++, name[1]++) (void) tagdef(name, 13u, 1u, ONE_FMT_COLOUR_NONE);
            p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
            if (k == 5u) p->keep = 1;
            else run(p, "Tagged", plain);
            if (k != 2u) tag(p, todo, 0u, 0u, 0u);
            if (k == 3u) tag(p, todo, 1u, 0u, 0u);
            for (j = 1; k == 4u && j < 10u; j++) tag(p, j, 1u, 0u, 0u);
            snprintf(say, sizeof say, "%s: refused, with a reason", words[k]);
            refused(&answer, say);
        }
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        todo = tagdef("To Do", 3u, 0u, ONE_FMT_COLOUR_NONE);
        star = tagdef("Important", 13u, 1u, ONE_FMT_COLOUR_NONE);
        mark = tagdef("Remember for later", 0u, 3u, 0x0000FFFFu);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        tag(p, todo, 0u, 0u, 7u);          /* not done: when it was does not count */
        run(p, "Buy milk", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_BULLET);
        tag(p, todo, 1u, 1000u, 0u);       /* put there then, done now */
        tag(p, star, 1u, 2000u, 2000u);
        run(p, "Pay the bill", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        tag(p, mark, 1u, 0u, 0u);
        run(p, "Look here again", plain);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->rows = 1;
        p->cols = 1;
        p->width_at = (uint32_t) g_nw;
        g_widths[g_nw++] = 3.0f;
        tag(p, star, 1u, 3000u, 3000u);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->in_table = 4;
        tag(p, todo, 0u, 4000u, 0u);
        run(p, "In a cell", plain);
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0xA0761D6478BD642Full;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 50.0f, 14.0f, &s, AUTHOR,
                                     CREATED, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "a new outline with note tags: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "longest")) {
        static char piece[126];
        uint32_t plain, bold, k;
        char name[3] = { 'T', 'A', 0 };
        one_para *p;
        mem_fill(piece, 'x', 125);
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        bold = fmt(ONE_FMT_BOLD, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        for (k = 0; k < ONE_TAGS_MAX; k++, name[1]++) (void) tagdef(name, 13u + k, k, ONE_FMT_COLOUR_NONE);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->align = ONE_ALIGN_CENTRE;
        for (k = 0; k < ONE_TAGS_MAX; k++) tag(p, k, 1u, 0u, 0u);
        for (k = 0; k < 64u; k++) run(p, piece, (k & 1u) ? bold : plain);
        CHECK(p->text_len == 16000u && p->nruns == 64u, "a paragraph of 8000 code units in 64 runs");
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0x1D8E4E27C47D124Full;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 60.0f, 14.0f, &s, AUTHOR,
                                     CREATED, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 16000u, "the longest paragraph, centred, with nine tags: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "tags-rewrite")) {
        const one_node *ol = last_child(page, ONE_OUTLINE), *first, *second;
        one_xguid okey, el1, el2, keep, away;
        one_tag g;
        uint32_t plain, todo, known, idea, k;
        one_para *p;
        first = ol ? ol->first_child : NULL;
        second = first ? first->next : NULL;
        CHECK(second && first->first_child && first->first_child->kind == ONE_RICH_TEXT && first->first_child->ntags == 1u &&
                  !first->first_child->tags_odd && second->first_child && second->first_child->ntags == 2u,
              "the outline of op tags: a tag on its first paragraph, two on its second");
        if (!second || !first->first_child || !first->first_child->ntags) return 1;
        key_of(ol, &okey);
        key_of(first, &el1);
        key_of(second, &el2);
        key_of(second->first_child, &keep);
        arr_get(&g, sizeof g, &first->first_child->tags, 0);
        CHECK(g.shape == 3u && !g.done && g.created && !g.completed,
              "the first a To Do that is not done");
        for (k = 0; k < 2u; k++) {
            /* first a definition the page has not */
            away = g.def;
            away.n += 1000u;
            spec_reset();
            plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
            known = tagdef_known(k == 0u ? &away : &g.def);
            p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
            tag(p, known, 1u, g.created, 0u);
            run(p, "Buy bread", plain);
            p->element = el1;
            if (k == 0u) {
                spec_of(&s);
                why = NULL;
                st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR,
                                         LATER, NULL, &none, &why);
                CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
                      "a tag's definition the page has not: gone, with a reason");
            }
        }
        todo = tagdef("To Do", 3u, 0u, ONE_FMT_COLOUR_NONE);
        idea = tagdef("Idea", 21u, 10u, ONE_FMT_COLOUR_NONE);
        p = para(1, ONE_STYLE_P, ONE_LIST_BULLET);
        p->keep = 1;
        p->content = keep;
        p->element = el2;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        tag(p, todo, 0u, 0u, 0u);
        tag(p, idea, 1u, 0u, 0u);
        run(p, "And butter", plain);
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0xE7037ED1A0B428DBull;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR,
                                     LATER, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "the outline rewritten, its first To Do ticked: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "nested")) {
        /* the four paragraphs in the order of the model, which is the
         * page's, each with its element */
        static const char *const texts[4] = { "Parent", "Two levels below", "Below it", "After it" };
        static const uint32_t levels[4] = { 1u, 3u, 2u, 1u };
        const one_node *ol = last_child(page, ONE_OUTLINE), *el[4] = { 0, 0, 0, 0 }, *c;
        one_xguid okey;
        uint32_t plain, k;
        one_para *p;
        CHECK(ol && ol->first_child, "the page has the outline of --nested");
        if (!ol || !ol->first_child) return 1;
        key_of(ol, &okey);
        el[0] = ol->first_child;
        el[3] = el[0]->next;
        for (c = el[0]->first_child, k = 1; c; c = c->next)
            if (c->kind == ONE_OUTLINE_ELEMENT && k < 3u) el[k++] = c;
        CHECK(el[1] && el[2] && el[3] && el[0]->first_child->kind == ONE_RICH_TEXT && el[0]->step == 1u && el[1]->step == 2u &&
                  el[2]->step == 1u, "the parent's own text before the elements below it, one of them two levels in");
        if (!el[1] || !el[2] || !el[3]) return 1;
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        for (k = 0; k < 4u; k++) {
            p = para(levels[k], ONE_STYLE_P, ONE_LIST_NONE);
            key_of(el[k], &p->element);
            if (k == 2u) {
                run(p, "Right below it", plain);
            } else {
                p->keep = 1;
                CHECK(text_node(one_doc_page(doc, pageno - 1), texts[k]) != NULL, texts[k]);
                key_of(text_node(one_doc_page(doc, pageno - 1), texts[k]), &p->content);
            }
        }
        spec_of(&s);
        for (k = 0; k < 2u; k++) {
            rng_state = 0x589965CC75374CC3ull;
            st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR,
                                     LATER, NULL, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 200, "the outline rewritten, one paragraph changed: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "settext")) {
        /* the texts as the editing page sends them: a field code with its
         * U+FDDF (EF B7 9F in UTF-8), the runs' ends counted in UTF-16 */
#define MAIL "\xEF\xB7\x9FHYPERLINK \"mailto:martin@example.com\"martin@example.com"
#define CLICK "\xEF\xB7\x9FHYPERLINK \"javascript:alert(1)\"click"
        one_node *mail = text_node(one_doc_page(doc, pageno - 1), "Mail: " MAIL " (work)");
        one_node *click = text_node(one_doc_page(doc, pageno - 1), CLICK);
        one_node *see = text_node(one_doc_page(doc, pageno - 1), "See http://example.org/page too");
        CHECK(mail && click && see, "the paragraphs of op link are there");
        if (!mail || !click || !see) return 1;
        CHECK(ends_are(mail, 6, 44, 62, 69) && ends_are(see, 4, 23, 27, 31), "their runs as they were written");
        CHECK(one_node_set_text(doc, mail, T(&tv, "Mail: \xEF\xB7\x9FHYPERLINK \"mailto:x@example.com\""
                                                  "martin@example.com (work)")) == ONE_E_UNSUPPORTED,
              "a field code changed: refused");
        CHECK(one_node_set_text(doc, mail, T(&tv, "Mail:  (work), by post")) == ONE_E_UNSUPPORTED,
              "a link taken away with its field code: refused");
        CHECK(one_node_set_text(doc, click, T(&tv, "Do " CLICK)) == ONE_E_UNSUPPORTED,
              "text put before a field code the paragraph begins with: refused");
        CHECK(one_node_set_text(doc, see, T(&tv, "abc")) == ONE_E_UNSUPPORTED,
              "three characters for four runs: refused");
        CHECK(ends_are(mail, 6, 44, 62, 69) && !mail->edits && !see->edits, "a text refused changes nothing");
        CHECK(one_node_set_text(doc, see, T(&tv, "Look at http://example.org/page too")) == ONE_S_OK &&
              ends_are(see, 8, 27, 31, 35), "text changed before the runs: their ends move with it");
        CHECK(one_node_set_text(doc, see, T(&tv, "Look at http://example.org/a/page too")) == ONE_S_OK &&
              ends_are(see, 8, 29, 33, 37), "changed again: text where two runs meet belongs to the one before");
        CHECK(one_node_set_text(doc, see, T(&tv, "Entirely another text")) == ONE_S_OK &&
              ends_are(see, 8, 19, 20, 21), "all of it replaced: every run keeps a character, none ends past the text");
        CHECK(one_node_set_text(doc, see, T(&tv, "See http://example.org/page too")) == ONE_S_OK, "and put back");
        see->edits = 0;    /* the request saves the other paragraph alone */
        CHECK(one_node_set_text(doc, mail, T(&tv, "E-Mail: " MAIL " (at work)")) == ONE_S_OK &&
              ends_are(mail, 8, 46, 64, 74), "text before a link and after it at once: the field code and the link text moved");
        rng_state = 0x4CF5AD432745937Full;
        st = one_doc_save(doc, test_rnd, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "saved as a request: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x4CF5AD432745937Full;
        st = one_doc_save(doc, test_rnd, &again, &why);
#undef MAIL
#undef CLICK
    } else if (!strcmp(op, "refile")) {
        const one_node *img = last_image(page), *ol = last_child(page, ONE_OUTLINE);
        one_xguid key, nowhere;
        CHECK(img != NULL, "the page has a picture");
        if (!img) return 1;
        printf("       its files %s\n", img->image_lost ? "in the form OneNote for Windows does not find"
                                                          : "as OneNote writes them");
        key_of(img, &key);
        mem_move(&nowhere, &key, sizeof nowhere);
        nowhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_refile(0, &answer, test_rnd, &g_space, &nowhere, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer, "a picture that is not there: refused as gone");
        if (ol) {
            key_of(ol, &nowhere);
            why = NULL;
            st = one_pkg_refile(0, &answer, test_rnd, &g_space, &nowhere, &none, &why);
            CHECK(st == ONE_E_UNSUPPORTED && why && !none.dsc64$pq_pointer, "an outline: refused, with a reason");
        }
        rng_state = 0x3C6EF372FE94F82Bull;
        st = one_pkg_refile(0, &answer, test_rnd, &g_space, &key, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > img->image.dsc64$q_length,
              "its files written anew, their bytes in the request: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x3C6EF372FE94F82Bull;
        st = one_pkg_refile(0, &answer, test_rnd, &g_space, &key, &again, &why);
    } else if (!strcmp(op, "remove")) {
        const one_node *last = last_child(page, ONE_UNKNOWN);
        one_xguid child, nowhere;
        CHECK(last != NULL, "the page has something to take away");
        if (!last) return 1;
        key_of(last, &child);
        mem_move(&nowhere, &child, sizeof nowhere);
        nowhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_remove(0, &answer, test_rnd, &g_space, &g_page, &nowhere, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "something that is not on the page: refused as gone, with a reason");
        rng_state = 0xE7037ED1A0B428DBull;
        st = one_pkg_remove(0, &answer, test_rnd, &g_space, &g_page, &child, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "the page's last child taken away: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0xE7037ED1A0B428DBull;
        st = one_pkg_remove(0, &answer, test_rnd, &g_space, &g_page, &child, &again, &why);
    } else if (!strcmp(op, "move") || !strcmp(op, "move-outline")) {
        /* the page's last child (a picture, after op picture) or its last
         * outline, to a place of its own */
        const one_node *what = last_child(page, !strcmp(op, "move") ? ONE_UNKNOWN : ONE_OUTLINE);
        float x = !strcmp(op, "move") ? 6.0f : 5.0f, y = !strcmp(op, "move") ? 2.0f : 30.0f;
        uint64_t seed;
        one_xguid child, nowhere;
        CHECK(what != NULL, "the page has something to move");
        if (!what) return 1;
        key_of(what, &child);
        mem_move(&nowhere, &child, sizeof nowhere);
        nowhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_move(0, &answer, test_rnd, &g_space, &nowhere, x, y, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "something that is not in the page's space: refused as gone, with a reason");
        why = NULL;
        st = one_pkg_move(0, &answer, test_rnd, &g_space, &child, -0.5f, y, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a place left of the page: refused, with a reason");
        why = NULL;
        st = one_pkg_move(0, &answer, test_rnd, &g_space, &child, x, 1001.0f, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "a place far below the page: refused, with a reason");
        /* a seed for each of the two ops: the second is made on the
         * section the first made, and a request of the same GUIDs would
         * name the storage index the section has already */
        seed = !strcmp(op, "move") ? 0x9E3779B97F4A7C15ull : 0xC2B2AE3D27D4EB4Full;
        rng_state = seed;
        st = one_pkg_move(0, &answer, test_rnd, &g_space, &child, x, y, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "moved: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = seed;
        st = one_pkg_move(0, &answer, test_rnd, &g_space, &child, x, y, &again, &why);
    } else if (!strcmp(op, "ink") || !strcmp(op, "ink-move")) {
        const one_node *box = last_child(page, ONE_INK);
        one_xguid key, made_[3];
        struct dsc$descriptor_a made;
        one_ink_spec is;
        uint64_t seed = !strcmp(op, "ink") ? 0x2127599BF4325C37ull : 0x880355F21E6D1965ull;
        CHECK(box != NULL, "the page has an ink container to take away");
        if (!box) return 1;
        key_of(box, &key);
        if (!strcmp(op, "ink")) {
            static int32_t far_[2 * 2001], wide_[2 * 2000];
            static const int32_t off[] = { 1270001, 100 };
            ink_reset();
            ink_refused(&answer, ONE_E_BADARG, "nothing to do: refused, with a reason");
            ink_three(&key);
            while (g_nst < 49) ink_stroke(0, &g_points[0], 1);
            ink_refused(&answer, ONE_E_BADARG, "49 strokes: refused, with a reason");
            ink_three(&key);
            g_drops[g_ndrop++] = key;
            ink_refused(&answer, ONE_E_BADARG, "a container named twice: refused, with a reason");
            ink_three(&key);
            ink_stroke(0, off, 1);
            ink_refused(&answer, ONE_E_BADARG, "a point off the page: refused, with a reason");
            ink_three(&key);
            g_pens[0].width = 0.5f;
            ink_refused(&answer, ONE_E_BADARG, "a pen thinner than a HIMETRIC: refused, with a reason");
            ink_three(&key);
            g_pens[1].rop = 13u;
            ink_refused(&answer, ONE_E_BADARG, "a raster operation neither a pen's nor a highlighter's: refused");
            ink_three(&key);
            g_strokes[2].pen = 5u;
            ink_refused(&answer, ONE_E_BADARG, "a stroke whose pen the request has not: refused, with a reason");
            ink_three(&key);
            for (i = 0; i < 2001; i++) { far_[2 * i] = (int32_t) (i % 100); far_[2 * i + 1] = 100; }
            ink_stroke(0, far_, 2001);
            ink_refused(&answer, ONE_E_BADARG, "a stroke of 2001 points: refused, with a reason");
            /* the longest path the writer takes - 2000 points, every
             * difference the page's width, four bytes each - fits its
             * object (onepkg.c, INK_PATH_MAX): made */
            ink_three(&key);
            for (i = 0; i < 2000; i++) {
                wide_[2 * i] = (i & 1) ? 1270000 : 0;
                wide_[2 * i + 1] = (i & 1) ? 0 : 1270000;
            }
            ink_stroke(0, wide_, 2000);
            {
                one_ink_spec ws;
                struct dsc64$descriptor wreq;
                ink_spec_of(&ws);
                rng_state = 0x1B873593CC9E2D51ull;
                why = NULL;
                st = one_pkg_ink(0, &answer, test_rnd, &g_space, &g_page, &ws, CREATED, NULL, &wreq, &why);
                CHECK(st == ONE_S_OK && wreq.dsc64$q_length > 16000,
                      "the longest path the writer takes (2000 points, each step the page's width): made");
                if (wreq.dsc64$pq_pointer) dsc64_free1(&wreq, 0);
            }
            ink_three(&key);
            g_drops[0].n ^= 0x5A5Au;
            ink_refused(&answer, ONE_E_GONE, "a container that is not on the page: refused as gone, with a reason");
            ink_three(&key);
        } else {
            /* the dot's stroke, 2 cm to the right, with its pen: the
             * editing page moves a stroke so */
            static const int32_t dot[] = { 14700, 15240 };
            ink_reset();
            g_drops[g_ndrop++] = key;
            ink_stroke(ink_pen(0x00402010u, 50.0f, 50.0f, 0, 0, ONE_ROP_COPY), dot, 1);
        }
        ink_spec_of(&is);
        arr_view(&made, made_, sizeof made_[0], g_nst);
        mem_fill(made_, 0, sizeof made_);
        rng_state = seed;
        st = one_pkg_ink(0, &answer, test_rnd, &g_space, &g_page, &is, CREATED, &made, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100,
              !strcmp(op, "ink") ? "the sample's ink taken away, three strokes drawn: made"
                                 : "the dot's container taken away, its stroke put on again: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        CHECK(made_[0].n && (g_nst < 2 || (made_[1].n && memcmp(&made_[0], &made_[1], sizeof made_[0]))) &&
                  (g_nst < 3 || (made_[2].n && memcmp(&made_[1], &made_[2], sizeof made_[0]))),
              "the identity of each new container handed back, each its own");
        rng_state = seed;
        st = one_pkg_ink(0, &answer, test_rnd, &g_space, &g_page, &is, CREATED, NULL, &again, &why);
    } else if (!strcmp(op, "table")) {
        one_xguid made_[16];
        struct dsc$descriptor_a made;
        spec_table(); g_paras[1].rows = 0;
        refused(&answer, "a table of no row: refused, with a reason");
        spec_table(); g_widths[1] = 0.1f;
        refused(&answer, "a column narrower than a quarter of a half-inch: refused, with a reason");
        spec_table(); g_paras[8].cell = 4;
        refused(&answer, "the last cell left without a paragraph: refused, with a reason");
        spec_table(); g_paras[3].rows = 1; g_paras[3].cols = 1;
        refused(&answer, "a table in a cell: refused, with a reason");
        spec_table(); g_paras[9].in_table = 2; g_paras[9].cell = 0;
        refused(&answer, "a cell's paragraph after the table has ended: refused, with a reason");
        spec_table();
        spec_of(&s);
        arr_view(&made, made_, sizeof made_[0], g_np);
        mem_fill(made_, 0, sizeof made_);
        rng_state = 0x7FB5D329728EA185ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 30.0f, 14.0f, &s, AUTHOR, CREATED,
                                 &made, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 400, "a new outline with a table of two rows of three cells: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        CHECK(made_[1].n && made_[9].n && memcmp(&made_[1], &made_[2], sizeof made_[0]),
              "the content of each paragraph handed back: the table's, each cell paragraph's");
        rng_state = 0x7FB5D329728EA185ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, NULL, 2.0f, 30.0f, 14.0f, &s, AUTHOR, CREATED,
                                 NULL, &again, &why);
    } else if (!strcmp(op, "table-keep")) {
        /* the outline of op table: its first paragraph's text changed, its
         * table and its last paragraph kept by their identities */
        const one_node *ol = last_child(page, ONE_OUTLINE), *el, *c;
        one_xguid okey, first, first_el, table, table_el, last, last_el;
        uint32_t plain;
        one_para *p;
        int n = 0;
        CHECK(ol != NULL, "the page has the outline of the table");
        if (!ol) return 1;
        key_of(ol, &okey);
        for (el = ol->first_child; el; el = el->next)
            for (c = el->kind == ONE_OUTLINE_ELEMENT ? el->first_child : NULL; c; c = c->next) {
                if (c->kind == ONE_RICH_TEXT && n == 0) { key_of(c, &first); key_of(el, &first_el); n++; }
                else if (c->kind == ONE_TABLE && n == 1) { key_of(c, &table); key_of(el, &table_el); n++; }
                else if (c->kind == ONE_RICH_TEXT && n == 2) { key_of(c, &last); key_of(el, &last_el); n++; }
            }
        CHECK(n == 3, "its paragraphs: a text, the table, a text");
        if (n != 3) return 1;
        spec_reset();
        plain = fmt(0, ONE_FMT_COLOUR_NONE, ONE_FMT_COLOUR_NONE, 0, NULL);
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        run(p, "Above the kept table", plain);
        p->element = first_el;
        p->content = first;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = table;
        p->element = table_el;
        p = para(1, ONE_STYLE_P, ONE_LIST_NONE);
        p->keep = 1;
        p->content = last;
        p->element = last_el;
        spec_of(&s);
        rng_state = 0x2E4AB8F1C3D59607ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 NULL, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "the outline rewritten, its table kept: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x2E4AB8F1C3D59607ull;
        st = one_pkg_put_outline(0, &answer, test_rnd, &g_space, &g_page, &okey, 0.0f, 0.0f, 0.0f, &s, AUTHOR, LATER,
                                 NULL, &again, &why);
    } else if (!strcmp(op, "arrange")) {
        /* every ink container of the page to the back: under the title
         * and the outlines, which come before the ink among the page's
         * children as OneNote and the editing page add them */
        one_xguid kids_[8], twice_[2], wrong_[8];
        struct dsc$descriptor_a kids, twice, wrong;
        const one_node *c;
        size_t nk = 0;
        for (c = page->first_child; c; c = c->next)
            if (c->kind == ONE_INK && nk < 8) key_of(c, &kids_[nk++]);
        CHECK(nk >= 2, "the page has ink containers to arrange");
        if (nk < 2) return 1;
        arr_view(&kids, kids_, sizeof kids_[0], nk);
        arr_view(&kids, kids_, sizeof kids_[0], 0);
        why = NULL;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &kids, ONE_ARRANGE_BACK, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "nothing to arrange: refused, with a reason");
        twice_[0] = kids_[0];
        twice_[1] = kids_[0];
        arr_view(&twice, twice_, sizeof twice_[0], 2);
        why = NULL;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &twice, ONE_ARRANGE_BACK, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a child named twice: refused, with a reason");
        arr_view(&kids, kids_, sizeof kids_[0], nk);
        why = NULL;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &kids, ONE_ARRANGE_BACK + 1u, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a way of arranging that is none: refused, with a reason");
        mem_move(wrong_, kids_, nk * sizeof kids_[0]);
        wrong_[nk - 1].n ^= 0x5A5Au;
        arr_view(&wrong, wrong_, sizeof wrong_[0], nk);
        why = NULL;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &wrong, ONE_ARRANGE_BACK, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "a child that is not on the page: refused as gone, with a reason");
        rng_state = 0x165667B19E3779F9ull;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &kids, ONE_ARRANGE_BACK, &req, &why);
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "the page's ink sent to the back: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
        rng_state = 0x165667B19E3779F9ull;
        st = one_pkg_arrange(0, &answer, test_rnd, &g_space, &g_page, &kids, ONE_ARRANGE_BACK, &again, &why);
    } else if (!strcmp(op, "unpage")) {
        one_xguid sspace, section, series;
        struct dsc64$descriptor none;
        uint32_t named, k;
        dsc64_init(&none);
        /* the sample's two pages are named by one series, the page a
         * request added by a series of its own (one_pkg_new_page) */
        CHECK(one_doc_page_series(doc, 0, &sspace, &section, &series) == 2u &&
              one_doc_page_series(doc, one_doc_page_count(doc), &sspace, &section, &series) == 0u,
              "the model says that the first page shares its series with another, and nothing of a page that is none");
        named = one_doc_page_series(doc, pageno - 1, &sspace, &section, &series);
        CHECK(named == 1u, "the model says where the page is listed: its series names it alone (one_doc_page_series)");
        if (named != 1u) { free(ans); return 1; }
        CHECK(memcmp(&sspace, &g_space, sizeof sspace) != 0,
              "the section node lives in a space of its own, not in the page's");
        /* the page node is no child of the section node: nothing made */
        why = NULL;
        st = one_pkg_remove(0, &answer, test_rnd, &sspace, &section, &g_page, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "what the section node does not list: refused as gone, with a reason");
        for (k = 0; k < 2u; k++) {
            rng_state = 0x27D4EB2F165667C5ull;
            st = one_pkg_remove(0, &answer, test_rnd, &sspace, &section, &series, k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "the page's series off the section node: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "list")) {
        /* the section's pages as the model has them, a line each - its
         * level, the series that lists it and how many pages that names -
         * for the checks that read a section back (one_level_check.py);
         * no request */
        size_t k, np = one_doc_page_count(doc);
        for (k = 0; k < np; k++) {
            one_xguid sspace, section, series;
            uint32_t named = one_doc_page_series(doc, k, &sspace, &section, &series);
            size_t b;
            printf("  page %zu level %u series ", k + 1, one_doc_page_level(doc, k));
            for (b = 0; named && b < sizeof series.guid; b++) printf("%02x", series.guid[b]);
            printf(".%u of %u\n", named ? series.n : 0u, named);
        }
        free(ans);
        free(from);
        return 0;
    } else if (!strcmp(op, "newpage")) {
        /* a page added at the section's end (one_pkg_new_page), titled
         * --title: for the checks that need a section of several pages
         * with their metadata, as a host has them */
        static uint8_t title[512];
        size_t tlen, k;
        for (tlen = 0; ztitle[tlen / 2] && tlen + 2 <= sizeof title; tlen += 2) {
            title[tlen] = (uint8_t) ztitle[tlen / 2];
            title[tlen + 1] = 0;
        }
        for (k = 0; k < 2u; k++) {
            /* the seed with the section's size in it: each page is added
             * to the section the request before left (real GUIDs are
             * random) */
            rng_state = 0xBB67AE8584CAA73Bull ^ (uint64_t) alen;
            st = one_pkg_new_page(0, &answer, test_rnd, T64(title, tlen), T64(g_author, g_author_len), CREATED,
                                  k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 400, "a page added at the section's end: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "level")) {
        /* the page a level deeper, or with --back a level less deep
         * (one_pkg_page_level) */
        struct dsc64$descriptor none;
        one_xguid elsewhere;
        size_t k;
        dsc64_init(&none);
        mem_move(&elsewhere, &g_space, sizeof elsewhere);
        elsewhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_page_level(0, &answer, test_rnd, &elsewhere, !back, CREATED, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "an object space no series of the section names: refused as gone, with a reason");
        why = NULL;
        st = one_pkg_page_level(0, &answer, dead_rnd, &g_space, !back, CREATED, &none, &why);
        CHECK(st != ONE_S_OK && why && !none.dsc64$pq_pointer, "no random bytes: nothing made, with a reason");
        for (k = 0; k < 2u; k++) {
            rng_state = 0x3C6EF372FE94F82Bull ^ ((uint64_t) alen << 8) ^ (uint64_t) back;
            why = NULL;
            st = one_pkg_page_level(0, &answer, test_rnd, &g_space, !back, CREATED, k == 0u ? &req : &again, &why);
        }
        /* a level that cannot change is this test's answer too: the
         * caller says what it expects (one_level_check.py) */
        printf("  level status %u%s%.*s\n", st, why && st != ONE_S_OK ? ": " : "",
               why && st != ONE_S_OK ? why->dsc$w_length : 0, why && st != ONE_S_OK ? why->dsc$a_pointer : "");
        if (st != ONE_S_OK) {
            CHECK(!req.dsc64$pq_pointer && !again.dsc64$pq_pointer, "refused: nothing made");
            free(ans);
            free(from);
            printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
            return fails ? 1 : 0;
        }
        CHECK(req.dsc64$q_length > 100, "the page's level changed: made");
    } else if (!strcmp(op, "pageout")) {
        /* the page out of a page series it shares with others
         * (one_pkg_page_out): a subpage, or a page with subpages */
        struct dsc64$descriptor none;
        one_xguid elsewhere;
        size_t k;
        dsc64_init(&none);
        mem_move(&elsewhere, &g_space, sizeof elsewhere);
        elsewhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_page_out(0, &answer, test_rnd, &elsewhere, CREATED, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "an object space no series of the section names: refused as gone, with a reason");
        why = NULL;
        st = one_pkg_page_out(0, &answer, dead_rnd, &g_space, CREATED, &none, &why);
        CHECK(st != ONE_S_OK && why && !none.dsc64$pq_pointer, "no random bytes: nothing made, with a reason");
        for (k = 0; k < 2u; k++) {
            rng_state = 0xA54FF53A5F1D36F1ull ^ ((uint64_t) alen << 8);
            why = NULL;
            st = one_pkg_page_out(0, &answer, test_rnd, &g_space, CREATED, k == 0u ? &req : &again, &why);
        }
        /* a page that cannot go so is this test's answer too: the caller
         * says what it expects (one_pageout_check.py) */
        printf("  pageout status %u%s%.*s\n", st, why && st != ONE_S_OK ? ": " : "",
               why && st != ONE_S_OK ? why->dsc$w_length : 0, why && st != ONE_S_OK ? why->dsc$a_pointer : "");
        if (st != ONE_S_OK) {
            CHECK(!req.dsc64$pq_pointer && !again.dsc64$pq_pointer, "refused: nothing made");
            free(ans);
            free(from);
            printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
            return fails ? 1 : 0;
        }
        CHECK(req.dsc64$q_length > 100, "the page out of its series: made");
    } else if (!strcmp(op, "unversion")) {
        /* a version of the page taken off the page's history
         * (one_pkg_remove_version): --version k, 0 the newest, as the model
         * lists them */
        one_xguid vspace, hctx, root, proxy, other;
        struct dsc64$descriptor none;
        size_t k;
        dsc64_init(&none);
        CHECK(one_doc_version_ids(doc, pageno - 1, verno, &vspace, &hctx, &root, &proxy) &&
              !one_doc_version_ids(doc, pageno - 1, one_doc_version_count(doc, pageno - 1), &vspace, &hctx, &root,
                                   &other),
              "the model says what lists the version - the history's context, its root, the version's proxy - and "
              "nothing of a version that is none (one_doc_version_ids)");
        if (!one_doc_version_ids(doc, pageno - 1, verno, &vspace, &hctx, &root, &proxy)) { free(ans); return 1; }
        CHECK(!memcmp(&vspace, &g_space, sizeof vspace) && memcmp(&hctx, &g_space, sizeof hctx) != 0 &&
              memcmp(&root, &g_page, sizeof root) != 0,
              "the history is in the page's own object space, in a context of its own, under a root that is not "
              "the page node");
        /* what the root does not list, and a context the space has no cell
         * in: nothing made */
        mem_move(&other, &proxy, sizeof other);
        other.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_remove_version(0, &answer, test_rnd, &vspace, &hctx, &root, &other, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "a proxy the history's root does not list: refused as gone, with a reason");
        mem_move(&other, &hctx, sizeof other);
        other.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_remove_version(0, &answer, test_rnd, &vspace, &other, &root, &proxy, &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "a context the page's space has no cell in: refused as gone, with a reason");
        why = NULL;
        st = one_pkg_remove_version(0, &answer, dead_rnd, &vspace, &hctx, &root, &proxy, &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no random bytes: refused, with a reason");
        for (k = 0; k < 2u; k++) {
            /* the seed with the section's size in it: a second version is
             * taken off the section the first request left, and the same
             * random bytes would give that request the GUID - and its new
             * storage index the identity - of the first (real GUIDs are
             * random) */
            rng_state = 0x6A09E667F3BCC908ull ^ (uint64_t) alen;
            st = one_pkg_remove_version(0, &answer, test_rnd, &vspace, &hctx, &root, &proxy, k == 0u ? &req : &again,
                                        &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 100, "the version's proxy off the history's root: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else if (!strcmp(op, "copy")) {
        /* a page of --from (or of the section itself) added to the section
         * as a page of its own, its content the source page's
         * (one_pkg_copy_page); --keep: with the source page's entity GUID,
         * as a page that is moved */
        static uint8_t title[1200], junk[256];
        struct dsc64$descriptor none, bad;
        one_xguid elsewhere;
        size_t tlen, k;
        uint32_t r;
        dsc64_init(&none);
        /* the title, ASCII, as the writer takes it: UTF-16LE, no null */
        for (tlen = 0; ztitle[tlen / 2] && tlen + 2 <= 600; tlen += 2) {
            title[tlen] = (uint8_t) ztitle[tlen / 2];
            title[tlen + 1] = 0;
        }
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &source, test_rnd, &g_space, &g_page, T64(title, 3), keep, CREATED, &none,
                               &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a title of an odd number of bytes: refused, with a reason");
        for (k = 0; k < sizeof title; k++) title[k] = (uint8_t) (k & 1u ? 0 : 'x');
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &source, test_rnd, &g_space, &g_page, T64(title, 512), keep, CREATED, &none,
                               &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a title of more than 255 characters: refused, with a reason");
        for (tlen = 0; ztitle[tlen / 2] && tlen + 2 <= 600; tlen += 2) {
            title[tlen] = (uint8_t) ztitle[tlen / 2];
            title[tlen + 1] = 0;
        }
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &source, dead_rnd, &g_space, &g_page, T64(title, tlen), keep, CREATED,
                               &none, &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer, "no random bytes: refused, with a reason");
        /* what is no section: 256 bytes of a pattern - as the target, which
         * must be a cobalt answer, and as the source */
        r = 0x9E3779B9u;
        for (k = 0; k < sizeof junk; k++) {
            r = r * 1664525u + 1013904223u;
            junk[k] = (uint8_t) (r >> 24);
        }
        dsc64_view(&bad, junk, sizeof junk);
        why = NULL;
        st = one_pkg_copy_page(0, &bad, &source, test_rnd, &g_space, &g_page, T64(title, tlen), keep, CREATED, &none,
                               &why);
        CHECK(st == ONE_E_BADARG && why && !none.dsc64$pq_pointer,
              "a target that is no cobalt answer: refused, with a reason");
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &bad, test_rnd, &g_space, &g_page, T64(title, tlen), keep, CREATED, &none,
                               &why);
        CHECK(st == ONE_E_CORRUPT && why && !none.dsc64$pq_pointer,
              "a source that is no section: refused as unreadable, with a reason");
        /* a page node the source's page space does not hold, and a page
         * space the source does not hold */
        mem_move(&elsewhere, &g_page, sizeof elsewhere);
        elsewhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &source, test_rnd, &g_space, &elsewhere, T64(title, tlen), keep, CREATED,
                               &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "a page node that is not in the source's page space: refused as gone, with a reason");
        mem_move(&elsewhere, &g_space, sizeof elsewhere);
        elsewhere.n ^= 0x5A5Au;
        why = NULL;
        st = one_pkg_copy_page(0, &answer, &source, test_rnd, &elsewhere, &g_page, T64(title, tlen), keep, CREATED,
                               &none, &why);
        CHECK(st == ONE_E_GONE && why && !none.dsc64$pq_pointer,
              "an object space the source does not have: refused as gone, with a reason");
        for (k = 0; k < 2u; k++) {
            /* a seed no other operation here has: the request's GUID would
             * else be one a section of the checks already holds objects
             * under (real GUIDs are random) */
            rng_state = 0x1F83D9ABFB41BD6Bull;
            st = one_pkg_copy_page(0, &answer, &source, test_rnd, &g_space, &g_page, T64(title, tlen), keep, CREATED,
                                   k == 0u ? &req : &again, &why);
        }
        CHECK(st == ONE_S_OK && req.dsc64$q_length > 400, "the page copied into the section: made");
        if (st != ONE_S_OK) printf("       %.*s\n", why ? why->dsc$w_length : 0, why ? why->dsc$a_pointer : "");
    } else {
        printf("  FAIL unknown --op %s\n", op);
        return 1;
    }
    CHECK(req.dsc64$pq_pointer && again.dsc64$q_length == req.dsc64$q_length &&
          !memcmp(again.dsc64$pq_pointer, req.dsc64$pq_pointer, (size_t) req.dsc64$q_length),
          "the same random bytes and arguments give the same request, byte for byte");
    write_out(outpath, &req);
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (again.dsc64$pq_pointer) dsc64_free1(&again, 0);
    free(ans);
    free(from);
    printf(fails ? "%d check(s) FAILED\n" : "ALL CHECKS PASSED\n", fails);
    return fails ? 1 : 0;
}
