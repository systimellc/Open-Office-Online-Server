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
 * fuzz.h - what the fuzz targets share (test code; may use the C library)
 *
 * A target is one file with the entry point of libFuzzer,
 *     int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
 * so the same file runs under libFuzzer, AFL++ or the driver that comes
 * with these tests (driver.c) - see the Makefile.
 *
 * A fuzzer alone finds what the sanitizers find: a crash, an overrun of a
 * stack or malloc buffer, undefined behaviour. That is less than it sounds
 * here, for two reasons, and each target does something about both.
 *
 *  1. The product's memory is not malloc memory. Strings and buffers come
 *     from the zones of the runtime, and AddressSanitizer does not watch
 *     those (tdsc.h). So every target uses the runtime's own check
 *     (fz_setup: VRT_VM_CHECK=abort - a block written past its end ends
 *     the process when it or its neighbour is released) and, after each
 *     input, has every zone verified from end to end and counts the blocks
 *     in use (FZ_BEGIN / FZ_END): an input that damages a block is caught
 *     before the next one runs, and one that leaves a block behind has
 *     found a leak, which nothing else would notice.
 *
 *  2. Most of this code cannot crash on bad input - it decides. A URL
 *     parser that accepts what it should refuse is the defect that
 *     matters, and it runs cleanly. So the targets state what must hold
 *     for every input (FZ_REQUIRE): what a function promises in its
 *     header, the same question asked a second way, the answer of a
 *     small independent implementation written for the purpose. An input
 *     that breaks such a statement ends the process like a crash, and the
 *     fuzzer keeps it.
 */
#ifndef WOPI_FUZZ_H
#define WOPI_FUZZ_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tdsc.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* an input for which a statement of the target does not hold */
static inline void fz_fail(const char *file, int line, const char *what)
{
    fprintf(stderr, "\nFUZZ: statement does not hold: %s (%s:%d)\n", what, file, line);
    abort();
}
#define FZ_REQUIRE(cond, what) do { if (!(cond)) fz_fail(__FILE__, __LINE__, what); } while (0)

/* once per process, before the first zone exists: the runtime reads the
 * setting when it creates a zone. A value from outside wins. Not "full",
 * as the unit and end-to-end tests have it: verifying a whole zone at every
 * allocation and release makes an input ten to thirty times slower, and
 * FZ_END verifies all zones once per input - which finds the same damage
 * one input later at the latest, and that input is the one that did it. */
static inline void fz_setup(void)
{
    static int done;
    if (done) return;
    done = 1;
    setenv("VRT_VM_CHECK", "abort", 0);
}

static inline void fz_verify_zones(void)
{
    unsigned int ctx = 0, id = 0;
    while ($VMS_STATUS_SUCCESS(lib$find_vm_zone(&ctx, &id)))
        FZ_REQUIRE($VMS_STATUS_SUCCESS(lib$verify_vm_zone(&id)), "every zone is intact after the input");
}

/* around the work on one input; everything the input made must be freed
 * in between */
#define FZ_BEGIN() unsigned long long fz_blocks_before = (fz_setup(), tzones_in_use(NULL))
#define FZ_END() do { \
        fz_verify_zones(); \
        if (tzones_in_use(NULL) != fz_blocks_before) { \
            fprintf(stderr, "\nFUZZ: the input left memory behind (%llu blocks before, now:)\n", fz_blocks_before); \
            tzones_in_use(stderr); \
            abort(); \
        } \
    } while (0)

/* class S view of the input, or of a part of it. A descriptor holds at
 * most 65,535 bytes; the targets cut longer inputs, as every caller in the
 * product does before it has a descriptor at all. */
static inline struct dsc$descriptor fz_view(const uint8_t *p, size_t n)
{
    struct dsc$descriptor v;
    dsc_view(&v, p, n > DSC_MAX ? DSC_MAX : n);
    return v;
}

static inline int fz_has_byte(const struct dsc$descriptor *d, unsigned char lo, unsigned char hi)
{
    size_t i;
    for (i = 0; i < d->dsc$w_length; i++) {
        unsigned char c = (unsigned char) d->dsc$a_pointer[i];
        if (c >= lo && c <= hi) return 1;
    }
    return 0;
}

static inline int fz_same(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    return a->dsc$w_length == b->dsc$w_length &&
           (a->dsc$w_length == 0 || memcmp(a->dsc$a_pointer, b->dsc$a_pointer, a->dsc$w_length) == 0);
}

/*
 * Well-formed UTF-8, written from the table of the Unicode standard
 * ("Well-Formed UTF-8 Byte Sequences") - by ranges of bytes, where the
 * product's utf8_valid() computes code points. Two ways to the same
 * answer: the targets compare them.
 */
static inline int fz_utf8_ok(const unsigned char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        unsigned char lo = 0x80, hi = 0xBF;
        size_t more;
        if (c <= 0x7F) { i++; continue; }
        else if (c >= 0xC2 && c <= 0xDF) more = 1;
        else if (c == 0xE0) { more = 2; lo = 0xA0; }
        else if (c == 0xED) { more = 2; hi = 0x9F; }
        else if (c >= 0xE1 && c <= 0xEF) more = 2;
        else if (c == 0xF0) { more = 3; lo = 0x90; }
        else if (c == 0xF4) { more = 3; hi = 0x8F; }
        else if (c >= 0xF1 && c <= 0xF3) more = 3;
        else return 0;
        if (n - i <= more) return 0;
        if (p[i + 1] < lo || p[i + 1] > hi) return 0;
        if (more >= 2 && (p[i + 2] < 0x80 || p[i + 2] > 0xBF)) return 0;
        if (more == 3 && (p[i + 3] < 0x80 || p[i + 3] > 0xBF)) return 0;
        i += more + 1;
    }
    return 1;
}

#endif
