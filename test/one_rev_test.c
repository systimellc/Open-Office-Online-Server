/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_rev_test.c - run the structural checks of one_verify.h on a section
 * file. On a file OneNote wrote this is the ground truth for the revision
 * writer: it shows that the transaction CRC, the per-list node counts and the
 * ObjectInfoDependencyOverrides CRC are computed here the way OneNote computes
 * them - every check must pass on an untouched section. On a file our writer
 * produced it shows the same rules still hold. Libc harness.
 *
 *   ./one_rev_test section.one
 */
#include <stdlib.h>
#include "one_verify.h"

int main(int argc, char **argv)
{
    FILE *f; long len; uint8_t *d;
    vstate v;
    int fails;

    if (argc != 2) { fprintf(stderr, "usage: %s <file.one>\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    d = malloc(len > 0 ? (size_t) len : 1);
    if (fread(d, 1, (size_t) len, f) != (size_t) len) return 2;
    fclose(f);

    fails = verify_store(d, (size_t) len, 0, &v);
    printf("lists=%u  object groups=%u  revision manifests=%u (%u with a dependency)\n",
           v.lists, v.groups, v.manifests, v.dependent);
    free(d);
    if (!fails) { printf("ALL STRUCTURE CHECKS PASSED\n"); return 0; }
    printf("%d STRUCTURE CHECKS FAILED\n", fails);
    return 1;
}
