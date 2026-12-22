/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_level_mutate_test.c - robustness of a page's change of level
 * (onepkg.c, one_pkg_page_level: Increase Indent and Decrease Indent of the
 * page list's menu) and of a page taken out of a series it shares
 * (one_pkg_page_out: Delete for a subpage and for a page with subpages)
 * against damaged sections. Either reads what a WOPI
 * host sent - the section's cobalt answer - and writes a request out of
 * what it found there: the series the section node lists, the object
 * spaces and the copies of metadata each series names, property sets at
 * the places the section names, a property's value at the place its set
 * names. All of it is hostile until proven otherwise.
 *
 * Each round changes a few bytes of the answer - set to a random value,
 * one bit flipped, 0xFF or 0 - and asks for one of the section's pages, as
 * the undamaged section names it, a level deeper, a level less deep, or
 * out of its series, in turn. What counts as passing: no crash and no
 * sanitizer report (the harness is built with AddressSanitizer and
 * UndefinedBehaviorSanitizer; either aborts the run). A damaged section may
 * be refused or its page may be changed or taken out - all are fine; a request
 * that was made is given back to the zone. Deterministic: the same seed
 * changes the same bytes, so a failing round can be repeated.
 *
 * Libc harness; the reader and the writer it drives are pure vmsrt.
 *   ./one_level_mutate_test answer.bin [rounds [seed]]
 * answer.bin is a section's cobalt answer (one_pack.cobalt_answer).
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
    int rounds = argc > 2 ? atoi(argv[2]) : 500, r, made = 0, refused = 0;
    size_t len = 0, np, i, at;
    uint8_t *answer, *work;
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor out;
    one_xguid space[PAGES_MAX], node;
    one_doc *doc;

    if (argc < 2) { fprintf(stderr, "usage: %s <answer.bin> [rounds [seed]]\n", argv[0]); return 2; }
    if (argc > 3) rs = strtoull(argv[3], NULL, 0);
    answer = slurp(argv[1], &len);
    if (!answer) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    /* the pages, as the undamaged section names them */
    doc = one_doc_open(0, T64(answer, len), &why);
    np = doc ? one_doc_page_count(doc) : 0;
    if (np > PAGES_MAX) np = PAGES_MAX;
    for (i = 0; i < np; i++) {
        if (!one_doc_page_ids(doc, i, &space[i], &node)) np = 0;
    }
    if (!np) { fprintf(stderr, "%s has no page named by an identity\n", argv[1]); return 2; }
    work = (uint8_t *) malloc(len);
    if (!work) return 2;

    for (r = 0; r < rounds; r++) {
        unsigned n = 1 + rnd32() % 6, j;
        unsigned int st;
        memcpy(work, answer, len);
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
        st = r % 3 == 2 ? one_pkg_page_out(0, T64(work, len), test_rnd, &space[i], 134420688000000000ull, &out, &why)
                        : one_pkg_page_level(0, T64(work, len), test_rnd, &space[i], r % 3 == 0, 134420688000000000ull,
                                             &out, &why);
        if (st == ONE_S_OK) {
            made++;
            dsc64_free1(&out, 0);
        } else {
            refused++;
        }
    }
    printf("%d rounds, the section damaged: a level changed or a page taken out %d, refused %d\n", rounds, made,
           refused);
    free(work);
    free(answer);
    return 0;
}
