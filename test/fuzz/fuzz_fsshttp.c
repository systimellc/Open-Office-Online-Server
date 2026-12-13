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
 * fuzz_fsshttp.c - the XML of MS-FSSHTTP around a cobalt answer
 * (src/one/fsshttp.c): what a host sends back to a cobalt request, read in
 * the worker before the binary inside goes to one_pkg_read_cobalt.
 *
 * The whole body comes from the host. The scanner walks its tags and
 * attributes, a MIME multipart body is cut at a boundary the body itself
 * names, an xop:Include's href is decoded (entities, %HH escapes) into a
 * buffer of fixed size and compared with each part's Content-ID header, and
 * base64 text is decoded into memory sized by a first pass over it - every
 * one a place to read past the end, loop without end or allocate without
 * bound, which the sanitizers and the zone checks see.
 *
 * The seeds (corpus/fsshttp) are one_pack.fsshttp_answer's answers around a
 * few bytes: the Body element's content, the same in a SOAP envelope, as
 * MIME with the binary in a part of its own, that MIME as a whole message
 * with its own headers first (SharePoint Server 2019's form; and once more
 * with a MIME-Version, a folded Content-Type, a quoted boundary with an
 * escape, padding and a preamble), a SOAP fault, and a sub-response that
 * refuses. The message's headers are read for the boundary their
 * Content-Type names - a quoted string with escapes, copied into a buffer
 * of fixed size. The dictionary holds the names and the delimiters the
 * scanner looks for.
 *
 * What must hold, from fsshttp.h:
 *   fsshttp_is_answer   what it refuses, fsshttp_unwrap refuses too
 *   fsshttp_unwrap      one of four outcomes; the binary only with ONE_S_OK,
 *                       and then not empty and no longer than the body (base64
 *                       is longer than what it encodes, a MIME part a piece of
 *                       the body); an error code only with ONE_E_REJECTED,
 *                       and then of letters and digits, at most 64; a reason
 *                       with every outcome but ONE_S_OK
 * and the zone, deleted after each input, takes everything with it (FZ_END).
 */
#include "fuzz.h"
#include "fsshttp.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    fz_setup();
    {
        FZ_BEGIN();
        unsigned int zone = 0, st;
        struct dsc$descriptor zn;
        const struct dsc$descriptor *why = NULL;
        struct dsc64$descriptor bin;
        $DESCRIPTOR_D(code);
        int answer, plain = 1;
        unsigned short i;
        dsc_view(&zn, "FUZZFSSHTTP", 11);
        lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
        answer = fsshttp_is_answer(T64(data, size));
        st = fsshttp_unwrap(zone, T64(data, size), &bin, &code, &why);
        FZ_REQUIRE(st == ONE_S_OK || st == ONE_E_REJECTED || st == ONE_E_CORRUPT || st == ONE_E_NOMEM,
                   "one of four outcomes");
        FZ_REQUIRE(answer || st == ONE_E_CORRUPT, "what fsshttp_is_answer refuses, fsshttp_unwrap refuses too");
        FZ_REQUIRE(st == ONE_S_OK ? bin.dsc64$pq_pointer && bin.dsc64$q_length > 0 && bin.dsc64$q_length <= size
                                  : !bin.dsc64$pq_pointer && !bin.dsc64$q_length,
                   "the binary only with ONE_S_OK, then not empty and no longer than the body");
        FZ_REQUIRE(st == ONE_S_OK || (why && why->dsc$w_length), "every outcome but ONE_S_OK has a reason");
        for (i = 0; i < code.dsc$w_length; i++) {
            char c = code.dsc$a_pointer[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) plain = 0;
        }
        FZ_REQUIRE(st == ONE_E_REJECTED || !code.dsc$w_length, "an error code only with a refusal");
        FZ_REQUIRE(plain && code.dsc$w_length <= 64, "the error code is letters and digits, at most 64");
        if (st == ONE_S_OK) dsc64_free1(&bin, zone);
        str$free1_dx(&code);
        lib$delete_vm_zone(&zone);
        FZ_END();
    }
    return 0;
}
