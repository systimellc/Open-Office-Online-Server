/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * webfont_test.c - the font reader and the WOFF2 writer (src/common/webfont.c)
 * on font files
 *
 *   ./webfont_test show <font file>
 *       a line for each font of the file: its number, what webfont_face
 *       says of it (weight, italic, symbol, what its maker allows) and its
 *       three names, separated by "|" - or "no font" for one the module
 *       does not give a page
 *   ./webfont_test woff2 <font file> <directory>
 *       the same lines, and each font as <directory>/<number>.woff2
 *       (webfont_check.py reads those back with another program's reader
 *       and compares the tables)
 *   ./webfont_test mutate <font file> [rounds [seed]]
 *       damages a copy of the file a few bytes at a time and has the module
 *       count, read and write every font of each damaged copy. A damaged
 *       font file is data, not an error of the program: it may be refused
 *       or read, and nothing else may happen - the harness is built with
 *       AddressSanitizer and UndefinedBehaviorSanitizer, and a stop of the
 *       process by one of the module's own checks ends the run as well.
 *       Half of the changes fall into the first 2000 bytes, where the
 *       directory is; deterministic by its seed.
 *
 * Libc harness; the module it drives is pure vmsrt.
 */
#include "webfont.h"
#include "one_test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd32(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t) (rs >> 16); }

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

/* the fonts of one file: a line each, and with dir the WOFF2 files; the
 * number of fonts that were written (or could have been) */
static unsigned run(const uint8_t *file, size_t len, const char *dir, int quiet)
{
    static const char *const embed[] = { "nothing", "view", "edit", "?" };
    $DESCRIPTOR_D(family);
    $DESCRIPTOR_D(full);
    $DESCRIPTOR_D(ps);
    unsigned n = webfont_count(T64(file, len)), i, made = 0;
    for (i = 0; i < n; i++) {
        uint32_t look = webfont_face(T64(file, len), i, &family, &full, &ps);
        buf out;
        buf_init(&out, 0, 0);
        if (webfont_woff2(T64(file, len), i, &out)) {
            made++;
            if (dir) {
                char path[1024];
                FILE *f;
                snprintf(path, sizeof path, "%s/%u.woff2", dir, i);
                f = fopen(path, "wb");
                if (!f || fwrite(out.d.dsc64$pq_pointer, 1, (size_t) out.d.dsc64$q_length, f) != out.d.dsc64$q_length) {
                    fprintf(stderr, "cannot write %s\n", path);
                    exit(2);
                }
                fclose(f);
            }
        }
        buf_free(&out);
        if (!quiet && !(look & WEBFONT_IS)) printf("%u no font\n", i);
        else if (!quiet)
            printf("%u weight %u%s%s embed %s|%.*s|%.*s|%.*s\n", i, (unsigned) WEBFONT_WEIGHT(look),
                   (look & WEBFONT_ITALIC) ? " italic" : "", (look & WEBFONT_SYMBOL) ? " symbol" : "",
                   embed[(look & WEBFONT_EMBED) >> 20], (int) family.dsc$w_length, family.dsc$a_pointer,
                   (int) full.dsc$w_length, full.dsc$a_pointer, (int) ps.dsc$w_length, ps.dsc$a_pointer);
    }
    str$free1_dx(&family);
    str$free1_dx(&full);
    str$free1_dx(&ps);
    return made;
}

int main(int argc, char **argv)
{
    size_t len = 0, at;
    uint8_t *file, *work;
    int rounds, r;
    unsigned long made = 0;

    if (argc < 3 || (strcmp(argv[1], "show") && strcmp(argv[1], "woff2") && strcmp(argv[1], "mutate")) ||
        (!strcmp(argv[1], "woff2") && argc < 4)) {
        fprintf(stderr, "usage: %s show <font> | woff2 <font> <directory> | mutate <font> [rounds [seed]]\n", argv[0]);
        return 2;
    }
    file = slurp(argv[2], &len);
    if (!file) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    if (strcmp(argv[1], "mutate")) {
        if (!run(file, len, argv[1][0] == 'w' ? argv[3] : NULL, 0)) printf("no font file\n");
        free(file);
        return 0;
    }
    rounds = argc > 3 ? atoi(argv[3]) : 2000;
    if (argc > 4) rs = strtoull(argv[4], NULL, 0);
    work = (uint8_t *) malloc(len);
    if (!work) return 2;
    for (r = 0; r < rounds; r++) {
        unsigned n = 1 + rnd32() % 6, j;
        memcpy(work, file, len);
        for (j = 0; j < n; j++) {
            at = rnd32() % 2 && len > 2000 ? rnd32() % 2000 : rnd32() % len;
            switch (rnd32() % 4) {
            case 0: work[at] = (uint8_t) rnd32(); break;
            case 1: work[at] ^= (uint8_t) (1u << (rnd32() % 8)); break;
            case 2: work[at] = 0xFF; break;
            default: work[at] = 0; break;
            }
        }
        /* now and then a file cut short as well */
        made += run(work, r % 7 == 3 ? rnd32() % len : len, NULL, 1);
    }
    printf("%d rounds, the font file damaged: %lu fonts still written\n", rounds, made);
    free(work);
    free(file);
    return 0;
}
