/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_copy_mutate_test.c - robustness of a page's copy (onepkg.c,
 * one_pkg_copy_page: Move/Copy of the page list's menu) against damaged
 * sections. The copy reads two things a WOPI host sent - the section the
 * page is in and the cobalt answer of the section it goes to - and writes
 * a request out of what it found in them: property sets at the places the
 * source names, a property's value at the place the set names, the target's
 * mappings. Either is hostile until proven otherwise.
 *
 * Each round changes a few bytes of the source (even rounds) or of the
 * target (odd rounds) - set to a random value, one bit flipped, 0xFF or 0 -
 * and asks for the copy of one of the source's pages, named as the
 * undamaged source names it. What counts as passing: no crash and no
 * sanitizer report (the harness is built with AddressSanitizer and
 * UndefinedBehaviorSanitizer; either aborts the run). A damaged section may
 * be refused or may be copied - both are fine; a request that was made is
 * given back to the zone. Deterministic: the same seed changes the same
 * bytes, so a failing round can be repeated.
 *
 * Libc harness; the reader and the writer it drives are pure vmsrt.
 *   ./one_copy_mutate_test target-answer.bin source [rounds [seed]]
 * target-answer.bin is a section's cobalt answer (one_pack.cobalt_answer),
 * source a section in the server packaging or its cobalt answer.
 */
#include "onemodel.h"
#include "onepkg.h"
#include "one_test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGES_MAX 64u

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd32(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t) (rs >> 16); }
static int test_rnd(struct dsc$descriptor *out)
{
    uint8_t *b = (uint8_t *) out->dsc$a_pointer;
    size_t i, n = out->dsc$w_length;
    for (i = 0; i < n; i++) b[i] = (uint8_t) rnd32();
    return 1;
}

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long n;
    *len = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) b = (uint8_t *) malloc((size_t) n);
    if (b) *len = fread(b, 1, (size_t) n, f);
    fclose(f);
    return b && *len == (size_t) n ? b : NULL;
}

int main(int argc, char **argv)
{
    static const uint8_t title[8] = { 'C', 0, 'o', 0, 'p', 0, 'y', 0 };
    int rounds = argc > 3 ? atoi(argv[3]) : 500, r, made = 0, refused = 0;
    size_t tlen = 0, slen = 0, np, i;
    uint8_t *target, *source, *work;
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor out;
    one_xguid space[PAGES_MAX], node[PAGES_MAX];
    one_doc *doc;

    if (argc < 3) { fprintf(stderr, "usage: %s <target-answer.bin> <source> [rounds [seed]]\n", argv[0]); return 2; }
    if (argc > 4) rs = strtoull(argv[4], NULL, 0);
    target = slurp(argv[1], &tlen);
    source = slurp(argv[2], &slen);
    if (!target || !source) { fprintf(stderr, "cannot read %s or %s\n", argv[1], argv[2]); return 2; }
    /* the pages, as the undamaged source names them */
    doc = one_doc_open(0, T64(source, slen), &why);
    np = doc ? one_doc_page_count(doc) : 0;
    if (np > PAGES_MAX) np = PAGES_MAX;
    for (i = 0; i < np; i++) {
        if (!one_doc_page_ids(doc, i, &space[i], &node[i])) np = 0;
    }
    if (!np) { fprintf(stderr, "%s has no page named by an identity\n", argv[2]); return 2; }
    work = (uint8_t *) malloc(tlen > slen ? tlen : slen);
    if (!work) return 2;

    for (r = 0; r < rounds; r++) {
        int hit_target = r & 1;
        size_t len = hit_target ? tlen : slen, at;
        unsigned n = 1 + rnd32() % 6, j;
        unsigned int st;
        memcpy(work, hit_target ? target : source, len);
        for (j = 0; j < n; j++) {
            at = rnd32() % len;
            switch (rnd32() % 4) {
            case 0: work[at] = (uint8_t) rnd32(); break;
            case 1: work[at] ^= (uint8_t) (1u << (rnd32() % 8)); break;
            case 2: work[at] = 0xFF; break;
            default: work[at] = 0; break;
            }
        }
        i = rnd32() % np;
        why = NULL;
        st = one_pkg_copy_page(0, hit_target ? T64(work, len) : T64(target, tlen),
                               hit_target ? T64(source, slen) : T64(work, len), test_rnd, &space[i], &node[i],
                               T64(title, sizeof title), r & 2, 134420688000000000ull, &out, &why);
        if (st == ONE_S_OK) {
            made++;
            dsc64_free1(&out, 0);
        } else {
            refused++;
        }
    }
    printf("%d rounds, the source or the target damaged in turn: copied %d, refused %d\n", rounds, made, refused);
    free(work);
    free(source);
    free(target);
    return 0;
}
