/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_crc_test.c - verify one_crc32 + one_txlog_info against a REAL section
 * file's committed transactions: every sentinel's stored CRC must equal the
 * CRC one_txlog_info recomputes over the log entries before it. This is the
 * no-OneNote ground truth for the revision writer's CRC. Libc harness.
 *
 *   ./one_crc_test section.one
 */
#include "onestore.h"
#include "one_test.h"
#include "onerev.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    FILE *f; long len; uint8_t *d;
    onestore s; const struct dsc$descriptor *err = NULL; one_txinfo tx;

    if (argc != 2) { fprintf(stderr, "usage: %s <file.one>\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    d = malloc(len > 0 ? (size_t) len : 1);
    if (fread(d, 1, (size_t) len, f) != (size_t) len) return 2;
    fclose(f);

    if (!onestore_open(&s, T64(d, (size_t) len), &err)) { fprintf(stderr, "open: %.*s\n", WHY_ARGS(err)); return 1; }
    /* one_txlog_info recomputes the running CRC at every committed sentinel,
     * across the log's fragments, and counts the ones that differ */
    if (!one_txlog_info(&s, &tx)) { fprintf(stderr, "no usable transaction log\n"); return 1; }
    printf("transactions=%u  log fragments=%u  append point=%zu  slots end=%zu  largest list id=0x%X\n",
           tx.ctransactions, tx.nfragments, tx.entries_end, tx.region_end, tx.max_list_id);
    printf("%u/%u transaction CRCs reproduced; %u mismatches\n",
           tx.ctransactions - tx.crc_bad, tx.ctransactions, tx.crc_bad);

    /* An independent second opinion where it is cheap: while the log is one
     * fragment its entries are contiguous, so each sentinel can be checked
     * with the one-shot one_crc32 over the bytes from the log's first entry -
     * a different code path from the running register one_txlog_info keeps. */
    if (tx.nfragments == 1) {
        size_t p, first = (size_t) tx.frag_stp;
        unsigned bad = 0, n = 0;
        for (p = first; p < tx.entries_end; p += ONE_TX_ENTRY_SZ) {
            const uint8_t *e = d + p;
            uint32_t src = (uint32_t) e[0] | ((uint32_t) e[1] << 8) | ((uint32_t) e[2] << 16) | ((uint32_t) e[3] << 24);
            uint32_t sw  = (uint32_t) e[4] | ((uint32_t) e[5] << 8) | ((uint32_t) e[6] << 16) | ((uint32_t) e[7] << 24);
            if (src != ONE_TX_SENTINEL) continue;
            n++;
            if (one_crc32(T64(d + first, p - first)) != sw) bad++;
        }
        printf("one-shot recheck: %u sentinels, %u mismatches\n", n, bad);
        if (bad || n != tx.ctransactions) tx.crc_bad += bad ? bad : 1;
    }
    free(d);
    if (tx.crc_bad == 0) { printf("ALL CRCs MATCH\n"); return 0; }
    printf("CRC VERIFICATION FAILED\n");
    return 1;
}
