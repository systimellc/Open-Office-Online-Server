/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_html.c - render OneNote sections to an HTML reading view, to prove
 * pass one end to end (positioned text + embedded images).
 *
 * This harness renders the one_doc tree that onemodel.c builds - it does NOT
 * walk the store itself. onemodel is the single source of truth for what a
 * page contains and where: it has already resolved identities through the
 * revision's global id table, kept the current revision of every object,
 * attached each picture's bytes, and laid the objects out as a tree of
 * positioned nodes. So this file only has to turn that tree into HTML:
 * one_doc_open() over a vmsrt zone, then for each page walk its node tree.
 *
 * Why a page is absolutely positioned. OneNote is a canvas measured in
 * half-inches ([MS-ONE] 2.3): a page's top-level elements each carry an offset
 * (OffsetFromParentHoriz/Vert) and a size, so they are placed, not reflowed.
 * Each page child becomes an absolutely-positioned box at its scaled offset;
 * the picture's display size rides on the image node itself.
 *
 * A harness: libc and malloc are used to read the file and emit HTML. The
 * model it drives (onemodel.c, onestore.c) is pure vmsrt - zone memory, STR$
 * text, DSC64$ picture views, no libc - which is what moves into the worker.
 *
 *   cc -I ../src/common -I ../src/one -I ../base/src/common -I ../base/vmsrt/include \
 *      -o one_html one_html.c ../src/one/onestore.c ../src/one/onemodel.c \
 *      ../base/src/common/dsc.c ../base/vmsrt/src/{movc,vm_zone,descrip,str}.c
 *   ./one_html section.one [more.one ...] > notebook.html
 * (or: make -C test build/one_html)
 */
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CM_PX 48.0             /* px per half-inch: 96 dpi / 2 ([MS-ONE] 2.3's unit) */
#define MAX_ITEMS 2048

/* one rendered thing in document order: a text run or a picture */
typedef struct {
    int           is_img;
    const char   *text;   size_t tlen;      /* ONE_RICH_TEXT (not NUL-ended) */
    const uint8_t *img;    size_t imgn;      /* ONE_IMAGE bytes (DSC64$ view) */
    const struct dsc$descriptor *mime;   /* a constant of the model, or NULL */
    double        w, h;                      /* picture display size, half-inches */
} item;

/* Display length of a text run. OneNote's RichEditTextUnicode keeps a trailing
 * NUL terminator (and some runs are a lone NUL), so the model's descriptor
 * length counts it - faithful bytes for the pass-three writer, but not for a
 * reader. The view stops at the first NUL, as a C-string view would, then
 * trims trailing blanks/newlines. A run that is empty after this renders
 * nothing (and, being dropped in collect(), never becomes the page title). */
static size_t vlen(const char *s, size_t n)
{
    size_t m = 0;
    while (m < n && s[m]) m++;
    while (m && (s[m - 1] == ' ' || s[m - 1] == '\n' || s[m - 1] == '\r')) m--;
    return m;
}

static void esc(FILE *f, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '&') fputs("&amp;", f);
        else if (c == '<') fputs("&lt;", f);
        else if (c == '>') fputs("&gt;", f);
        else fputc(c, f);
    }
}

static void b64(FILE *f, const uint8_t *p, size_t n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i;
    for (i = 0; i + 3 <= n; i += 3) {
        uint32_t v = ((uint32_t) p[i] << 16) | ((uint32_t) p[i + 1] << 8) | p[i + 2];
        fputc(t[(v >> 18) & 63], f); fputc(t[(v >> 12) & 63], f);
        fputc(t[(v >> 6) & 63], f);  fputc(t[v & 63], f);
    }
    if (n - i == 1) { uint32_t v = (uint32_t) p[i] << 16;
        fputc(t[(v >> 18) & 63], f); fputc(t[(v >> 12) & 63], f); fputs("==", f); }
    else if (n - i == 2) { uint32_t v = ((uint32_t) p[i] << 16) | ((uint32_t) p[i + 1] << 8);
        fputc(t[(v >> 18) & 63], f); fputc(t[(v >> 12) & 63], f); fputc(t[(v >> 6) & 63], f); fputc('=', f); }
}

/* Does this subtree hold ink? This harness does not draw it (the worker's
 * view does, onehtml.c); it notes its presence on the page rather than
 * dropping it silently. */
static int has_ink(const one_node *n)
{
    const one_node *c;
    if (!n) return 0;
    if (n->kind == ONE_INK_STROKE && n->stroke.n) return 1;
    for (c = n->first_child; c; c = c->next) if (has_ink(c)) return 1;
    return 0;
}

/* Gather the text runs and pictures in one element's subtree, in document
 * order. onemodel has already deduped an image node's full/optimised copies
 * (an image node has no children), so a plain recursive walk is enough. */
static void collect(const one_node *n, item *items, size_t *ni)
{
    const one_node *c;
    if (!n || *ni >= MAX_ITEMS) return;
    if (n->kind == ONE_RICH_TEXT && n->text.dsc64$q_length) {
        /* store the display length (NUL-stopped, trimmed); drop runs that are
         * empty once trimmed, so they neither emit a box nor claim the title */
        size_t m = vlen((const char *) n->text.dsc64$pq_pointer, (size_t) n->text.dsc64$q_length);
        if (m) {
            items[*ni].is_img = 0;
            items[*ni].text = (const char *) n->text.dsc64$pq_pointer;
            items[*ni].tlen = m;
            (*ni)++;
        }
    } else if (n->kind == ONE_IMAGE && n->image.dsc64$q_length) {
        items[*ni].is_img = 1;
        items[*ni].img = (const uint8_t *) n->image.dsc64$pq_pointer;
        items[*ni].imgn = (size_t) n->image.dsc64$q_length;
        items[*ni].mime = n->image_mime;
        items[*ni].w = n->pos.has_w ? n->pos.w : 0;
        items[*ni].h = n->pos.has_h ? n->pos.h : 0;
        (*ni)++;
    }
    for (c = n->first_child; c; c = c->next) collect(c, items, ni);
}

static void render_page(const one_node *page)
{
    const one_node *el;
    double maxbottom = 0;
    int title_emitted = 0;

    printf("<div class=\"page\">\n");
    /* each top-level page element is placed at its own (x, y); its subtree's
     * runs and pictures stack inside that box, matching OneNote's layout
     * rather than being reflowed into one column */
    for (el = page->first_child; el; el = el->next) {
        item items[MAX_ITEMS];
        size_t ni = 0, j;
        double X, Y, elh = 0;
        if (el->kind == ONE_INK) continue;         /* noted once, below */
        collect(el, items, &ni);
        if (ni == 0) continue;
        X = (el->pos.has_x ? el->pos.x : 0) * CM_PX;
        Y = (el->pos.has_y ? el->pos.y : 0) * CM_PX;
        printf("  <div class=\"el\" style=\"left:%.1fpx;top:%.1fpx%s%.1fpx\">\n", X, Y,
               el->pos.has_w ? ";width:" : ";max-width:",
               el->pos.has_w ? el->pos.w * CM_PX : 640.0);
        for (j = 0; j < ni; j++) {
            if (items[j].is_img) {
                fputs("    <img alt=\"\"", stdout);
                if (items[j].w > 0)
                    printf(" style=\"width:%.1fpx;height:%.1fpx\"", items[j].w * CM_PX, items[j].h * CM_PX);
                printf(" src=\"data:%.*s;base64,", WHY_ARGS(items[j].mime));
                b64(stdout, items[j].img, items[j].imgn);
                fputs("\">\n", stdout);
                if (items[j].h * CM_PX > elh) elh = items[j].h * CM_PX;
            } else {
                /* tlen is already the trimmed display length (see collect) */
                /* first run on the page is the title, the rest are body runs -
                 * the same heuristic the reading view has shown all along */
                fputs(title_emitted ? "    <div class=\"run\">" : "    <div class=\"title\">", stdout);
                esc(stdout, items[j].text, items[j].tlen);
                fputs("</div>\n", stdout);
                title_emitted = 1;
                elh += 26;
            }
        }
        fputs("  </div>\n", stdout);
        if (Y + elh > maxbottom) maxbottom = Y + elh;
    }
    if (has_ink(page))
        fputs("  <div class=\"inknote\">\xe2\x9c\x8e ink annotations on this page are not shown yet</div>\n", stdout);
    printf("  <div style=\"height:%.0fpx\"></div>\n</div>\n", maxbottom + 20);
}

static void base_title(const char *path, char *out, size_t cap)
{
    const char *p = strrchr(path, '/');
    size_t n;
    p = p ? p + 1 : path;
    n = strlen(p);
    if (n > 4 && strcmp(p + n - 4, ".one") == 0) n -= 4;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
}

static void render_section(unsigned int zone, const char *path)
{
    FILE *f = fopen(path, "rb");
    long len;
    uint8_t *buf;
    const struct dsc$descriptor *err = NULL;
    char title[256];
    one_doc *doc;
    size_t i;

    if (!f) { fprintf(stderr, "open %s failed\n", path); return; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (uint8_t *) malloc(len > 0 ? (size_t) len : 1);
    if (!buf || fread(buf, 1, (size_t) len, f) != (size_t) len) { fclose(f); free(buf); return; }
    fclose(f);

    doc = one_doc_open(zone, T64(buf, (size_t) len), &err);
    if (!doc) { fprintf(stderr, "%s: %.*s\n", path, WHY_ARGS(err)); free(buf); return; }

    base_title(path, title, sizeof title);
    printf("<section class=\"nb-section\">\n<h1>");
    esc(stdout, title, strlen(title));
    printf("</h1>\n");
    for (i = 0; i < one_doc_page_count(doc); i++)
        render_page(one_doc_page(doc, i));
    printf("</section>\n");

    /* the picture/ink views point into buf, so it must outlive rendering;
     * freed now that the section is written */
    free(buf);
}

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    int a;

    if (argc < 2) { fprintf(stderr, "usage: %s <file.one> [more.one ...] > out.html\n", argv[0]); return 2; }
    dsc_view(&zn, "ONEHTML", 7);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);

    fputs("<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n"
          "<style>body{font:15px/1.4 'Segoe UI',system-ui,-apple-system,sans-serif;margin:1.5rem auto;max-width:1100px;padding:0 1rem;color:#202020}"
          "h1{color:#006d75;border-bottom:2px solid #008c95;padding-bottom:.2rem;margin:2rem 0 1rem}"
          ".page{position:relative;background:#fff;border:1px solid #e8e8e8;margin:0 0 2rem;overflow:hidden}"
          ".el{position:absolute}"
          ".el .title{font-size:1.7rem;color:#1a1a1a;white-space:nowrap}"
          ".el .run{color:#333;white-space:pre-wrap}"
          ".el img{display:block}"
          ".inknote{position:absolute;right:8px;bottom:6px;font-size:.75rem;color:#999;font-style:italic}</style></head><body>\n", stdout);

    for (a = 1; a < argc; a++) {
        render_section(zone, argv[a]);
        /* reclaim the whole model between files: one zone, reset each time */
        lib$reset_vm_zone(&zone);
    }

    printf("</body></html>\n");
    return 0;
}
