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
 * fuzz_cobalt.c - a OneNote section read through cobalt: the host's answer to
 * the Query Changes the service sends (MS-FSSHTTPB 2.2.3; src/one/onepkg.c,
 * one_pkg_read_cobalt) and the page tree built from it (onemodel.c)
 *
 * The answer comes from the host, as a GetFile's bytes do, and is taken
 * apart by the stream object headers, compact integers and Extended GUIDs
 * in it: a response envelope, sub-responses, errors, and inside it the same
 * data element package as the packaging - every length and count there a way
 * to read past the end, loop or allocate without bound, which the sanitizers
 * and the zone checks see.
 *
 * The input is what follows the answer's first 12 bytes (Protocol Version 12,
 * Minimum Version 11, the response's signature); the target puts them in
 * front, so that every input reaches the stream objects. The seeds
 * (corpus/cobalt) are one_pack.cobalt_answer's answers made from one_pack's
 * own sample, their first 12 bytes cut off: a whole one, one from the sample
 * in fragments, a partial one, one reporting a cell error.
 *
 * What must hold, from onepkg.h and onemodel.h:
 *   one_pkg_read_cobalt  a refusal has a reason; an object space is begun
 *                        before its first object; a property set lies inside
 *                        the image; what it counts adds up
 *   one_doc_open         opens what the reader read, and says it came from a
 *                        cobalt answer; every picture is counted once
 *   one_doc_save         of a section read so, with a run given a text of its
 *                        own, is the Put Changes request that saves it - it
 *                        begins as a request does (versions 12 and 11, the
 *                        request's signature) - or a refusal with a reason and
 *                        nothing returned
 *   one_cobalt_put_result of the same bytes, read as the answer to a Put
 *                        Changes: one of its four outcomes, a reason with
 *                        every one but ONE_S_OK
 *   one_pkg_new_page     of the same bytes, read as a section to add a page
 *                        to: the request - beginning as a request does - or
 *                        a refusal with a reason and nothing returned (the
 *                        writer takes the section node's property set and
 *                        references apart, from the host's bytes)
 * and the zone, deleted after each input, takes everything with it (FZ_END).
 * The seeds include answers to a Put Changes (one_pack.cobalt_put_answer):
 * one that applied the change, one reporting coherency failure.
 */
#include "fuzz.h"
#include "onepkg.h"
#include "onemodel.h"

typedef struct { size_t n; unsigned long spaces, objects; } seen_t;

static int t_space(void *user, const one_xguid *osid)
{
    (void) osid;
    ((seen_t *) user)->spaces++;
    return 1;
}

static int t_object(void *user, const one_pkg_object *o)
{
    seen_t *s = (seen_t *) user;
    FZ_REQUIRE(s->spaces > 0, "an object space is begun before its first object");
    FZ_REQUIRE(o->pset.stp <= s->n && o->pset.cb <= s->n - o->pset.stp, "a property set lies inside the image");
    s->objects++;
    return 1;
}

/* the first run whose text the writer could replace, in page order */
static one_node *first_editable(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off) return n;
    for (c = n->first_child; c; c = c->next) if ((r = first_editable(c))) return r;
    return NULL;
}

/* random bytes for a save: the same every run, so a finding repeats */
static int fz_rnd(struct dsc$descriptor *out)
{
    size_t i;
    for (i = 0; i < out->dsc$w_length; i++) out->dsc$a_pointer[i] = (char) (0x3C ^ (i * 41));
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* Protocol Version 12, Minimum Version 11, Signature 0x9B069439F329CF9D */
    static const uint8_t head[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9D, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
    size_t n = sizeof head + size;
    uint8_t *img = malloc(n);
    fz_setup();
    if (!img) return 0;
    memcpy(img, head, sizeof head);
    if (size) memcpy(img + sizeof head, data, size);
    {
        FZ_BEGIN();
        unsigned int zone = 0;
        struct dsc$descriptor zn;
        const struct dsc$descriptor *why = NULL;
        one_pkg_sink sink = { t_space, t_object };
        one_pkg_stats st;
        one_doc_info info;
        seen_t s;
        one_doc *doc;
        int ok;
        dsc_view(&zn, "FUZZCOBALT", 10);
        lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
        mem_fill(&s, 0, sizeof s);
        s.n = n;
        FZ_REQUIRE(one_cobalt_is(T64(img, n)), "the image begins as an answer");
        ok = one_pkg_read_cobalt(zone, T64(img, n), &sink, &s, &st, &why);
        FZ_REQUIRE(ok || (why && why->dsc$w_length), "a refusal has a reason");
        FZ_REQUIRE(st.spaces == s.spaces && st.objects == s.objects, "the counts are what the sink was given");
        FZ_REQUIRE(st.fragments <= st.elements && st.files_bytes <= st.files && st.files_pieced <= st.files_bytes,
                   "the counts add up");
        why = NULL;
        doc = one_doc_open(zone, T64(img, n), &why);
        FZ_REQUIRE(!ok || doc, "what the reader read, the model opens");
        if (doc) {
            static const char text[] = "A text the fuzz target writes.";
            one_node *run = NULL;
            size_t i;
            one_doc_info_get(doc, &info);
            FZ_REQUIRE(info.packaged && info.cobalt, "the model says the section came from a cobalt answer");
            FZ_REQUIRE(info.pictures == info.pictures_shown + info.pictures_other + info.pictures_none,
                       "every picture is counted once");
            for (i = 0; i < one_doc_page_count(doc) && !run; i++) run = first_editable(one_doc_page(doc, i));
            if (run && one_node_set_text(doc, run, T64(text, sizeof text - 1)) == ONE_S_OK) {
                /* Protocol Version 12, Minimum Version 11, the request's
                 * signature 0x9B069439F329CF9C */
                static const uint8_t req[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3,
                                                 0x39, 0x94, 0x06, 0x9B };
                struct dsc64$descriptor out;
                unsigned int sst;
                why = NULL;
                sst = one_doc_save(doc, fz_rnd, &out, &why);
                FZ_REQUIRE(sst == ONE_S_OK ? out.dsc64$pq_pointer && out.dsc64$q_length > sizeof req &&
                                                 mem_eq(out.dsc64$pq_pointer, req, sizeof req)
                                           : why && why->dsc$w_length && !out.dsc64$pq_pointer,
                           "a section read through cobalt is saved as a Put Changes request, or refused with a "
                           "reason and nothing returned");
            }
        }
        {
            /* the request's versions and signature, as above */
            static const uint8_t req[12] = { 0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3,
                                             0x39, 0x94, 0x06, 0x9B };
            static const uint8_t title[8] = { 'P', 0, 'a', 0, 'g', 0, 'e', 0 };
            static const uint8_t author[6] = { 'M', 0, 'e', 0, '!', 0 };
            struct dsc64$descriptor page;
            unsigned int nst;
            why = NULL;
            nst = one_pkg_new_page(zone, T64(img, n), fz_rnd, T64(title, sizeof title), T64(author, sizeof author),
                                   134416368000000000ull, &page, &why);
            FZ_REQUIRE(nst == ONE_S_OK ? page.dsc64$pq_pointer && page.dsc64$q_length > sizeof req &&
                                             mem_eq(page.dsc64$pq_pointer, req, sizeof req)
                                       : why && why->dsc$w_length && !page.dsc64$pq_pointer,
                       "a section read through cobalt gets a new page's Put Changes request, or a refusal with a "
                       "reason and nothing returned");
        }
        {
            uint32_t code = 0;
            unsigned int pst;
            why = NULL;
            pst = one_cobalt_put_result(T64(img, n), &code, &why);
            FZ_REQUIRE(pst == ONE_S_OK || pst == ONE_E_COHERENCY || pst == ONE_E_REJECTED || pst == ONE_E_CORRUPT,
                       "the answer to a change has one of four outcomes");
            FZ_REQUIRE(pst == ONE_S_OK || (why && why->dsc$w_length), "every outcome but applied has a reason");
        }
        lib$delete_vm_zone(&zone);
        FZ_END();
    }
    free(img);
    return 0;
}
