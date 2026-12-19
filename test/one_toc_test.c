/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_toc_test.c - verify onetoc.c against a real .onetoc2: list the registers
 * (sections) the notebook index names, in order. Libc harness over a vmsrt zone.
 *
 *   ./one_toc_test 'Open Notebook.onetoc2'
 */
#include "onetoc.h"
#include "one_test.h"
#include "lib$routines.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    unsigned int zone = 0;
    struct dsc$descriptor zn;
    FILE *f; long len; uint8_t *buf;
    const struct dsc$descriptor *err = NULL; one_toc *toc; size_t i;

    if (argc != 2) { fprintf(stderr, "usage: %s <file.onetoc2>\n", argv[0]); return 2; }
    dsc_view(&zn, "ONETOC", 6);
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);

    f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(len > 0 ? (size_t) len : 1);
    if (fread(buf, 1, (size_t) len, f) != (size_t) len) return 2;
    fclose(f);

    toc = one_toc_open(zone, T64(buf, (size_t) len), &err);
    if (!toc) { fprintf(stderr, "one_toc_open: %.*s\n", WHY_ARGS(err)); return 1; }

    printf("notebook has %zu register(s):\n", one_toc_count(toc));
    for (i = 0; i < one_toc_count(toc); i++) {
        one_register reg;
        const one_register *r = &reg;
        int j;
        if (!one_toc_reg(toc, i, &reg)) return 1;
        printf("  [%u] name=\"%.*s\"  file=\"%.*s\"  colour=0x%08X  guid=",
               r->order,
               (int) r->name.dsc$w_length, (const char *) r->name.dsc$a_pointer,
               (int) r->filename.dsc$w_length, (const char *) r->filename.dsc$a_pointer,
               r->colour);
        if (r->has_guid) for (j = 0; j < 16; j++) printf("%02X", r->guid[j]); else printf("(none)");
        printf("\n");
    }
    free(buf);
    return one_toc_count(toc) > 0 ? 0 : 1;
}
