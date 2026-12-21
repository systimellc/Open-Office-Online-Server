/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_model_test.c - developer check for onemodel.c: build the model from a
 * .one with one_doc_open (over a real vmsrt zone) and dump the page tree.
 * Linux test tool; uses libc for file I/O and printf, vmsrt for the zone.
 */
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>

static const char *KIND[] = {
    "PAGE", "TITLE", "OUTLINE", "OUTLINE_ELEMENT", "RICH_TEXT", "IMAGE", "INK", "INK_STROKE", "TABLE", "TABLE_ROW", "TABLE_CELL", "UNKNOWN"
};
/* one name a kind: a kind added to onemodel.h without one here stops the build */
_Static_assert(sizeof KIND / sizeof KIND[0] == ONE_UNKNOWN + 1, "KIND names every one_kind");

static void dump(const one_node *n, int depth)
{
    int i;
    for (i = 0; i < depth; i++) printf("  ");
    printf("%s", KIND[n->kind]);
    if (n->kind == ONE_UNKNOWN) printf("(jcid=0x%08X)", n->jcid);
    if (n->pos.has_x || n->pos.has_y) printf(" @(%.2f,%.2f)", (double) n->pos.x, (double) n->pos.y);
    if (n->kind == ONE_PAGE && (n->margin.has_x || n->margin.has_y))
        printf(" margin(%.2f,%.2f)", (double) n->margin.x, (double) n->margin.y);
    if (n->kind == ONE_RICH_TEXT && n->text.dsc64$q_length)
        printf(" \"%.*s\"", (int) n->text.dsc64$q_length, (const char *) n->text.dsc64$pq_pointer);
    if (n->kind == ONE_IMAGE) printf(" image=%llu bytes %.*s",
        (unsigned long long) n->image.dsc64$q_length, WHY_ARGS(n->image_mime));
    if (n->kind == ONE_INK) printf(" scale(%.2f,%.2f)", (double) n->ink_sx, (double) n->ink_sy);
    if (n->kind == ONE_INK_STROKE)
        printf(" %u points (%d,%d)-(%d,%d) colour %06X pen %.0fx%.0f transparency %u tip %u", n->stroke.n,
               n->stroke.min_x, n->stroke.min_y, n->stroke.max_x, n->stroke.max_y, n->stroke.colour,
               (double) n->stroke.width, (double) n->stroke.height, n->stroke.transparency, n->stroke.tip);
    printf("\n");
    {
        const one_node *c;
        for (c = n->first_child; c; c = c->next) dump(c, depth + 1);
    }
}

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    FILE *f;
    long len;
    uint8_t *buf;
    const struct dsc$descriptor *err = NULL;
    one_doc *doc;
    size_t i;

    if (argc != 2) { fprintf(stderr, "usage: %s <file.one>\n", argv[0]); return 2; }
    dsc_view(&zn, "OM", 2);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);

    f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (uint8_t *) malloc(len > 0 ? (size_t) len : 1);
    if (fread(buf, 1, (size_t) len, f) != (size_t) len) { fprintf(stderr, "read\n"); return 2; }
    fclose(f);

    doc = one_doc_open(zone, T64(buf, (size_t) len), &err);
    if (!doc) { fprintf(stderr, "one_doc_open: %.*s\n", WHY_ARGS(err)); return 1; }
    printf("pages: %zu\n", one_doc_page_count(doc));
    for (i = 0; i < one_doc_page_count(doc); i++) {
        printf("=== page %zu ===\n", i);
        dump(one_doc_page(doc, i), 0);
    }
    free(buf);
    return 0;
}
