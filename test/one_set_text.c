/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_set_text.c - change the text of runs of a OneNote section and save it,
 * for trying a saved section in OneNote or on SharePoint by hand. A developer
 * tool, not part of the server.
 *
 *   ./one_set_text in.one out.one OLD NEW [OLD NEW ...]
 *   ./one_set_text in.one --list
 *
 * Each OLD is the whole text of a run (a title, a paragraph); the first run
 * in page order that reads exactly so gets the text NEW, through the model's
 * edit call (one_node_set_text), and the section is saved (one_doc_save) in
 * its own form - a section from SharePoint in the server packaging, one from
 * a folder as a revision store. --list prints the text of every run that can
 * be edited, a line each, with its page and its form. The new GUIDs come from
 * /dev/urandom.
 *
 * Libc harness; the model and the writers it drives are pure vmsrt.
 */
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int urandom(struct dsc$descriptor *out)
{
    FILE *f = fopen("/dev/urandom", "rb");
    size_t n;
    if (!f) return 0;
    n = fread(out->dsc$a_pointer, 1, out->dsc$w_length, f);
    fclose(f);
    return n == out->dsc$w_length;
}

/* the run's text as far as its terminator */
static size_t vis(const one_node *n, const char **p)
{
    size_t m = 0, tl = n->text.dsc64$pq_pointer ? (size_t) n->text.dsc64$q_length : 0;
    const char *t = (const char *) n->text.dsc64$pq_pointer;
    while (m < tl && t[m]) m++;
    *p = t;
    return m;
}

static one_node *find(one_node *n, const char *want, int list, size_t page)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off) {
        const char *t;
        size_t m = vis(n, &t);
        if (list && m)
            printf("page %zu  %-7s  %.*s\n", page + 1, n->src_text_ascii ? "1-byte" : "Unicode", (int) m, t);
        if (want && m == strlen(want) && !memcmp(t, want, m) && !n->edits) return n;
    }
    for (c = n->first_child; c; c = c->next) if ((r = find(c, want, list, page))) return r;
    return NULL;
}

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    struct dsc64$descriptor tv, out;
    const struct dsc$descriptor *err = NULL;
    one_doc *doc;
    FILE *f;
    long n;
    uint8_t *buf;
    size_t i;
    int k, list = argc == 3 && !strcmp(argv[2], "--list");

    if (!list && (argc < 5 || (argc - 3) % 2)) {
        fprintf(stderr, "usage: %s in.one out.one OLD NEW [OLD NEW ...]\n       %s in.one --list\n", argv[0], argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "%s: cannot read\n", argv[1]); return 2; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n > 0 ? (size_t) n : 1);
    if (!buf || fread(buf, 1, (size_t) n, f) != (size_t) n) { fprintf(stderr, "%s: cannot read\n", argv[1]); return 2; }
    fclose(f);
    dsc_view(&zn, "SETTEXT", 7);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    doc = one_doc_open(zone, T64(buf, n), &err);
    if (!doc) { fprintf(stderr, "open: %.*s\n", WHY_ARGS(err)); return 1; }
    if (list) {
        for (i = 0; i < one_doc_page_count(doc); i++) find(one_doc_page(doc, i), NULL, 1, i);
        return 0;
    }
    for (k = 3; k + 1 < argc; k += 2) {
        one_node *r = NULL;
        unsigned int st;
        for (i = 0; i < one_doc_page_count(doc) && !r; i++) r = find(one_doc_page(doc, i), argv[k], 0, i);
        if (!r) { fprintf(stderr, "no run reads \"%s\"\n", argv[k]); return 1; }
        st = one_node_set_text(doc, r, T(&tv, argv[k + 1]));
        if (st != ONE_S_OK) { fprintf(stderr, "\"%s\": the edit is refused (%u)\n", argv[k], st); return 1; }
        printf("page %zu: \"%s\" -> \"%s\"\n", i, argv[k], argv[k + 1]);
    }
    if (one_doc_save(doc, urandom, &out, &err) != ONE_S_OK) { fprintf(stderr, "save: %.*s\n", WHY_ARGS(err)); return 1; }
    f = fopen(argv[2], "wb");
    if (!f || fwrite(out.dsc64$pq_pointer, 1, (size_t) out.dsc64$q_length, f) != (size_t) out.dsc64$q_length) {
        fprintf(stderr, "%s: cannot write\n", argv[2]);
        return 1;
    }
    fclose(f);
    printf("%s: %ld -> %llu bytes\n", argv[2], n, (unsigned long long) out.dsc64$q_length);
    lib$delete_vm_zone(&zone);
    free(buf);
    return 0;
}
