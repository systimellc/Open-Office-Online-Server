/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_mutate_test.c - robustness of the OneNote reader and revision writer
 * against a damaged section: flip bytes in the structural parts of a real
 * file, then open it, edit a text run and save. The document comes from a
 * WOPI host and is hostile until proven otherwise, and the writer - unlike
 * the reader - copies and stores at offsets it took from the file, so this is
 * where a missing bounds check would do damage.
 *
 * What counts as passing: no crash and no sanitizer report (the harness is
 * built with AddressSanitizer and UndefinedBehaviorSanitizer; either aborts
 * the run). A damaged file may be refused at open, at the edit or at the
 * save, or may save - all are fine. When it does save, the result must at
 * least open again without a memory error. Deterministic: the same seed
 * mutates the same bytes, so a failing round can be repeated.
 *
 * A section in the server packaging (onepkg.c; one_pack.py makes one from a
 * desktop file) is mutated anywhere, not only in fragments - it has none, and
 * its structure is spread through the whole file - and every fourth round
 * also cuts it short, since a stream object that runs past the end is the
 * other way such a file goes wrong. It is shown, not saved: the edit of a
 * packaged section is refused (not rewritable), which this test also sees.
 *
 *   ./one_mutate_test section.one [rounds [seed]]
 */
#include "onemodel.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd32(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t) (rs >> 16); }
static int test_rnd(struct dsc$descriptor *out)
{
    uint8_t *b = (uint8_t *) out->dsc$a_pointer;
    size_t i, n = out->dsc$w_length;
    for (i = 0; i < n; i++) b[i] = (uint8_t) rnd32();
    return 1;
}

static one_node *first_text(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off) return n;
    for (c = n->first_child; c; c = c->next) if ((r = first_text(c))) return r;
    return NULL;
}

static uint32_t v32(const uint8_t *p) { return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    FILE *f; long flen; uint8_t *orig, *work;
    size_t len, i;
    int rounds = argc > 2 ? atoi(argv[2]) : 500, r;
    int n_open = 0, n_edit = 0, n_save = 0, n_reopen = 0;
    /* the structural regions: found by scanning for file node list fragments
     * (their magic), plus the header and the transaction log */
    size_t reg[4096][2]; int nreg = 0;
    /* guidFileFormat of the server packaging ([MS-ONESTORE] 2.8.1) */
    static const uint8_t pkg_format[16] = { 0x2F,0xE9,0x8D,0x63, 0xD4,0xA6, 0xC1,0x4B, 0x9A,0x36,
                                            0xB3,0xFC,0x25,0x11,0xA5,0xB7 };
    int packaged;

    if (argc < 2) { fprintf(stderr, "usage: %s <file.one> [rounds [seed]]\n", argv[0]); return 2; }
    if (argc > 3) rs = strtoull(argv[3], NULL, 0) | 1;
    dsc_view(&zn, "ONEMUT", 6);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);

    f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); flen = ftell(f); fseek(f, 0, SEEK_SET);
    len = (size_t) flen;
    orig = malloc(len); work = malloc(len);
    if (fread(orig, 1, len, f) != len) return 2;
    fclose(f);

    packaged = len >= 0x40 && !memcmp(orig + 0x30, pkg_format, 16);
    if (packaged) {
        /* the whole file in 4 KiB regions, so that a round lands in the
         * small structures as often as in a large picture */
        for (i = 0; i < len && nreg < 4096; i += 4096) {
            reg[nreg][0] = i; reg[nreg][1] = len - i < 4096 ? len - i : 4096; nreg++;
        }
        goto mutate;
    }
    reg[nreg][0] = 0; reg[nreg][1] = 1024; nreg++;                       /* header */
    {
        uint64_t stp = (uint64_t) v32(orig + 0xA0) | ((uint64_t) v32(orig + 0xA4) << 32);
        uint32_t cb = v32(orig + 0xA8);
        if (stp < len && cb <= len - stp) { reg[nreg][0] = (size_t) stp; reg[nreg][1] = cb; nreg++; }   /* log */
    }
    for (i = 1024; i + 16 <= len && nreg < 4096; i++) {
        static const uint8_t magic[8] = { 0xC4, 0xF4, 0xF7, 0xF5, 0xB1, 0x7A, 0x56, 0xA4 };
        if (orig[i] == 0xC4 && !memcmp(orig + i, magic, 8)) {
            /* a fragment's length is not in it; 0x700 covers the ones seen,
             * and a little spill into what follows (property sets) is welcome */
            reg[nreg][0] = i; reg[nreg][1] = i + 0x700 <= len ? 0x700 : len - i; nreg++;
        }
    }

mutate:
    for (r = 0; r < rounds; r++) {
        const struct dsc$descriptor *err = NULL;
        size_t use = len;
        one_doc *doc;
        one_node *t;
        uint8_t *img = NULL;
        size_t outlen = 0;
        int k, nmut = 1 + (int) (rnd32() % 4);
        struct dsc64$descriptor tv;

        memcpy(work, orig, len);
        for (k = 0; k < nmut; k++) {
            int g = (int) (rnd32() % (uint32_t) nreg);
            size_t off = reg[g][0] + rnd32() % reg[g][1];
            switch (rnd32() % 4) {
            case 0: work[off] = (uint8_t) rnd32(); break;                 /* any byte      */
            case 1: work[off] ^= (uint8_t) (1u << (rnd32() % 8)); break;  /* one bit       */
            case 2: work[off] = 0xFF; break;                              /* nil-ish       */
            default: work[off] = 0; break;                                /* padding-ish   */
            }
        }

        if (packaged && r % 4 == 3) use = rnd32() % len;                  /* cut short */
        lib$reset_vm_zone(&zone);
        doc = one_doc_open(zone, T64(work, use), &err);
        if (!doc) continue;
        n_open++;
        t = one_doc_page_count(doc) ? first_text(one_doc_page(doc, 0)) : NULL;
        if (!t || one_node_set_text(doc, t, T(&tv, "mutated title text")) != ONE_S_OK) continue;
        n_edit++;
        if (t_save(doc, test_rnd, &img, &outlen, &err) != ONE_S_OK) continue;
        n_save++;
        {
            /* the saved image is in the zone; reopen it from a copy, since
             * the reopen allocates from (and may move within) the same zone */
            uint8_t *copy = malloc(outlen);
            memcpy(copy, img, outlen);
            if (one_doc_open(zone, T64(copy, outlen), &err)) n_reopen++;
            free(copy);
        }
    }
    printf("%d rounds over %d %s regions: opened %d, edited %d, saved %d, reopened %d\n",
           rounds, nreg, packaged ? "packaged" : "structural", n_open, n_edit, n_save, n_reopen);
    printf("NO CRASH, NO SANITIZER REPORT\n");
    free(orig); free(work);
    return 0;
}
