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
 * tdsc.h - descriptor shorthands for the Linux test harness only
 *
 * Test code may use C strings and the C library; these helpers turn C
 * strings into STR$ operations. Nothing in src/ includes this file.
 */
#ifndef WOPI_TDSC_H
#define WOPI_TDSC_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dsc.h"
#include <lib$routines.h>
#include <vrt$routines.h>

/* A C block as the descriptor the product's routines take - 64-bit for
 * data (T64), 32-bit for a string of bytes (T32). A compound literal: it
 * lives until the end of the enclosing block, which covers the call it is
 * written in. Tests only; product code builds its views with dsc_view /
 * dsc64_view, which check their arguments. */
#define T64(p, n) (&(struct dsc64$descriptor){ 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, (uint64_t) (n), (char *) (p) })
/* n elements of a C array from p on as an array descriptor (README, coding
 * standard 21: what the product takes for a table) */
#ifndef TA
#define TA(p, n) (&(struct dsc$descriptor_a){ (unsigned short) sizeof *(p), DSC$K_DTYPE_Z, DSC$K_CLASS_A, \
                                              (char *) (p), 0, 0, { 0 }, 1, (unsigned int) ((n) * sizeof *(p)) })
#endif
#define T32(p, n) (&(struct dsc$descriptor){ (unsigned short) (n), DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (p) })
/* what a 64-bit string holds, as the tests compare it with memcmp */
#define D64P(d) ((const unsigned char *) (d).dsc64$pq_pointer)
#define D64N(d) ((size_t) (d).dsc64$q_length)

/* class S view of a C string */
static inline struct dsc$descriptor tv(const char *z)
{
    struct dsc$descriptor v;
    dsc_view(&v, z, strlen(z));
    return v;
}
static inline int tset(struct dsc$descriptor *d, const char *z)
{
    struct dsc$descriptor v = tv(z);
    return $VMS_STATUS_SUCCESS(str$copy_dx(d, &v));
}
static inline int tadd(struct dsc$descriptor *d, const char *z)
{
    struct dsc$descriptor v = tv(z);
    return $VMS_STATUS_SUCCESS(str$append(d, &v));
}
static inline int tadd_c(struct dsc$descriptor *d, char c)
{
    struct dsc$descriptor v;
    dsc_view(&v, &c, 1);
    return $VMS_STATUS_SUCCESS(str$append(d, &v));
}
static inline int tis(const struct dsc$descriptor *d, const char *z)
{
    struct dsc$descriptor v = tv(z);
    return str$compare_eql(d, &v) == 0;
}
#define TSET_DX(d, s) $VMS_STATUS_SUCCESS(str$copy_dx((d), (s)))
#define TADD_DX(d, s) $VMS_STATUS_SUCCESS(str$append((d), (s)))

/* malloc'd NUL-terminated copy */
static inline char *tz(const struct dsc$descriptor *d)
{
    char *r = (char *) malloc((size_t) d->dsc$w_length + 1);
    if (!r) return NULL;
    memcpy(r, d->dsc$a_pointer, d->dsc$w_length);
    r[d->dsc$w_length] = 0;
    return r;
}

/*
 * What is still allocated in the zones of the runtime: the blocks in use,
 * summed over all zones; with a stream, also one line per zone that holds
 * any.
 *
 * This is the leak check of the product code, and the only one it has. The
 * product takes no memory from malloc: dynamic strings live in the
 * runtime's string zone, everything else comes from a zone through
 * zalloc(), and a zone is a set of mapped pages. LeakSanitizer follows
 * malloc. It never sees a block of a zone, so it reports nothing however
 * much of them is lost - what it does check here is the memory of the test
 * harness itself (posix_plat.c, the test programs). The zones keep count
 * of their blocks (VRT$ZONE_STATS), so the tests ask them: once a program
 * has given back everything it took, the count is zero.
 *
 * The same blindness holds for AddressSanitizer: it puts no red zones
 * around a block of a zone and does not notice when one is overrun or
 * used after it was freed. For writes past the end the runtime has its own
 * check - every block ends in a trailer that is verified when the block
 * or a neighbour is freed - and the tests run with VRT_VM_CHECK=full,abort
 * (set by unit.c and e2e.py), which verifies the whole zone at every
 * allocation and release and ends the process at the first damaged block;
 * the fuzz targets verify all zones after every input instead (fuzz.h). Reads past the
 * end of a block and uses after its release are found by neither.
 */
struct tzone_title { char text[200]; };
static inline unsigned int tzone_title_cb(struct dsc$descriptor *line, void *arg)
{
    /* the first line LIB$SHOW_VM_ZONE writes names the zone */
    struct tzone_title *t = (struct tzone_title *) arg;
    if (!t->text[0])
        snprintf(t->text, sizeof t->text, "%.*s", (int) line->dsc$w_length, line->dsc$a_pointer);
    return SS$_NORMAL;
}
static inline unsigned long long tzones_in_use(FILE *report)
{
    unsigned int ctx = 0, id = 0;
    unsigned long long total = 0;
    while ($VMS_STATUS_SUCCESS(lib$find_vm_zone(&ctx, &id))) {
        uint64_t bytes = 0, blocks = 0;
        if (!$VMS_STATUS_SUCCESS(vrt$zone_stats(&id, NULL, &bytes, &blocks)) || !blocks) continue;
        total += blocks;
        if (report) {
            struct tzone_title t;
            int level = 0;
            t.text[0] = 0;
            lib$show_vm_zone(&id, &level, tzone_title_cb, &t);
            fprintf(report, "  %s: %llu blocks, %llu bytes in use\n", t.text,
                    (unsigned long long) blocks, (unsigned long long) bytes);
        }
    }
    return total;
}

#endif
