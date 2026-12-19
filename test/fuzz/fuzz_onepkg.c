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
 * fuzz_onepkg.c - OneNote sections in the server packaging (src/one/onepkg.c)
 * and the page tree built from them (onemodel.c)
 *
 * A section kept by SharePoint is read as SharePoint hands it out, and it is
 * the host's file: input like any other. The reader of the packaging takes
 * it apart by lengths, counts and identities that are all in the file, so
 * every one of them is a way to read past the end, loop, or allocate without
 * bound - which the sanitizers and the zone checks see.
 *
 * The input is what follows the packaging's 68-byte header. The target puts
 * the header in front - a section's guidFileType and the packaging's
 * guidFileFormat - so that no input is refused at its first bytes and each
 * one reaches the stream objects. The seed (corpus/onepkg) is one_pack.py's
 * own sample, its header cut off.
 *
 * What must hold, from onepkg.h and onemodel.h:
 *
 *   one_pkg_read   an object space is begun before its first object; a
 *                  property set lies inside the image; a BLOB is a view of
 *                  the image, or one put together from its fragments - and
 *                  then no larger than the image; no object has more
 *                  references than the image has bytes, and none of them is
 *                  null (nulls are left out); a refusal has a reason; what
 *                  it counts adds up
 *   one_doc_open   opens what one_pkg_read read (with no limit on the zone,
 *                  only a refusal of the reader stops it); the page tree is
 *                  finite, a picture is a view as a BLOB is, and every
 *                  picture is counted once, as shown, of another kind, or
 *                  without bytes; a stroke of ink has no more points than
 *                  its path has bytes, each inside the stroke's box and
 *                  within the bound the model holds them to, and every
 *                  stroke is counted once
 *   one_doc_save   (onepkg.c's writer) the first run of Unicode text, given a
 *                  text of its own, is saved or refused with a reason; what
 *                  is saved, the model opens again, and the run reads the
 *                  new text
 *
 * and the zone, deleted after each input, takes everything with it while the
 * other zones keep what they had (FZ_END).
 */
#include "fuzz.h"
#include "onepkg.h"
#include "onemodel.h"

/* what the sink saw, for the statements about it */
typedef struct { const uint8_t *img; size_t n; unsigned long spaces, objects; } seen_t;

/* a view of the image, or - a block put together from its fragments - no
 * larger than it */
static int fits(const struct dsc64$descriptor *v, const uint8_t *img, size_t n)
{
    const uint8_t *p = (const uint8_t *) v->dsc64$pq_pointer;
    uint64_t len = v->dsc64$q_length;
    if (!len) return 1;
    if (p >= img && p <= img + n) return len <= (uint64_t) (img + n - p);
    return len <= n;
}

static int t_space(void *user, const one_xguid *osid)
{
    (void) osid;
    ((seen_t *) user)->spaces++;
    return 1;
}

static int t_object(void *user, const one_pkg_object *o)
{
    static const uint8_t zero[16];
    seen_t *s = (seen_t *) user;
    size_t i, nrefs = arr_count(&o->refs);
    one_xguid r;
    FZ_REQUIRE(s->spaces > 0, "an object space is begun before its first object");
    FZ_REQUIRE(o->pset.stp <= s->n && o->pset.cb <= s->n - o->pset.stp, "a property set lies inside the image");
    FZ_REQUIRE(fits(&o->blob, s->img, s->n), "a BLOB is a view of the image, or no larger than it");
    FZ_REQUIRE(nrefs <= s->n, "no object has more references than the image has bytes");
    for (i = 0; i < nrefs; i++) {
        arr_get(&r, sizeof r, &o->refs, i);
        FZ_REQUIRE(r.n || memcmp(r.guid, zero, 16), "null references are left out");
    }
    s->objects++;
    return 1;
}

/* the first run whose text the writer can replace, in page order */
static one_node *first_editable(one_node *n)
{
    one_node *c, *r;
    if (!n) return NULL;
    if (n->kind == ONE_RICH_TEXT && n->src_text_off) return n;
    for (c = n->first_child; c; c = c->next) if ((r = first_editable(c))) return r;
    return NULL;
}

/* random bytes for the writer's GUIDs: the same every run, so a finding
 * repeats */
static int fz_rnd(struct dsc$descriptor *out)
{
    size_t i;
    for (i = 0; i < out->dsc$w_length; i++) out->dsc$a_pointer[i] = (char) (0x5A ^ (i * 37));
    return 1;
}

static size_t walk(const one_node *n, const uint8_t *img, size_t len, int depth, unsigned long *strokes)
{
    const one_node *c;
    size_t k = 1;
    FZ_REQUIRE(depth < 100, "the page tree is finite (build_node stops at 64)");
    FZ_REQUIRE(fits(&n->image, img, len), "a picture is a view of the image, or no larger than it");
    if (n->kind == ONE_INK_STROKE) {
        const one_stroke *st = &n->stroke;
        uint32_t i;
        (*strokes)++;
        FZ_REQUIRE(fits(&n->ink, img, len), "a stroke's path is a view of the image");
        FZ_REQUIRE(st->n <= n->ink.dsc64$q_length, "a stroke has no more points than its path has bytes");
        FZ_REQUIRE(!st->n || arr_count(&st->xy) >= 2u * st->n, "a stroke with points has them");
        for (i = 0; i < st->n; i++) {
            int32_t x = arr_int(&st->xy, 2u * i), y = arr_int(&st->xy, 2u * i + 1u);
            FZ_REQUIRE(x >= st->min_x && x <= st->max_x && y >= st->min_y && y <= st->max_y,
                       "every point of a stroke is inside its box");
            FZ_REQUIRE(x >= -1000000000 && x <= 1000000000 && y >= -1000000000 && y <= 1000000000,
                       "a point is held to +-10^9 HIMETRIC (ink_coord)");
        }
        FZ_REQUIRE(!n->first_child, "a stroke has no children (its pen is not a node)");
    }
    for (c = n->first_child; c; c = c->next) k += walk(c, img, len, depth + 1, strokes);
    return k;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* guidFileType of a section, guidFile, guidLegacyFileVersion, the
     * packaging's guidFileFormat, rgbReserved ([MS-ONESTORE] 2.8.1) */
    static const uint8_t head[68] = {
        0xE4,0x52,0x5C,0x7B, 0x8C,0xD8, 0xA7,0x4D, 0xAE,0xB1, 0x53,0x78,0xD0,0x29,0x96,0xD3,
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
        0x2F,0xE9,0x8D,0x63, 0xD4,0xA6, 0xC1,0x4B, 0x9A,0x36, 0xB3,0xFC,0x25,0x11,0xA5,0xB7,
        0,0,0,0 };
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
        seen_t s;
        one_doc *doc;
        int ok;
        dsc_view(&zn, "FUZZONEPKG", 10);
        lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
        one_pkg_stats st;
        one_doc_info info;
        mem_fill(&s, 0, sizeof s);
        s.img = img;
        s.n = n;
        FZ_REQUIRE(one_pkg_is(T64(img, n)), "the image is in the packaging");
        ok = one_pkg_read(zone, T64(img, n), &sink, &s, &st, &why);
        FZ_REQUIRE(ok || (why && why->dsc$w_length), "a refusal has a reason");
        FZ_REQUIRE(st.spaces == s.spaces && st.objects == s.objects, "the counts are what the sink was given");
        FZ_REQUIRE(st.fragments <= st.elements && st.files_bytes <= st.files && st.files_pieced <= st.files_bytes,
                   "the counts add up");
        why = NULL;
        doc = one_doc_open(zone, T64(img, n), &why);
        FZ_REQUIRE(!ok || doc, "what the reader read, the model opens");
        if (doc) {
            size_t i, nodes = 0;
            unsigned long strokes = 0;
            for (i = 0; i < one_doc_page_count(doc); i++) nodes += walk(one_doc_page(doc, i), img, n, 0, &strokes);
            FZ_REQUIRE(nodes >= one_doc_page_count(doc), "every page is a node");
            one_doc_info_get(doc, &info);
            FZ_REQUIRE(info.packaged && info.pictures == info.pictures_shown + info.pictures_other +
                       info.pictures_none, "every picture is counted once");
            FZ_REQUIRE(info.strokes == strokes && info.strokes_none <= info.strokes,
                       "every stroke is counted once, and those not drawn among them");
        }
        if (doc) {
            /* the writer: one run given a text of its own, saved, reopened */
            static const char text[] = "A text the fuzz target writes, longer than most runs it finds there.";
            one_node *run = NULL;
            size_t i;
            for (i = 0; i < one_doc_page_count(doc) && !run; i++) run = first_editable(one_doc_page(doc, i));
            if (run && one_node_set_text(doc, run, T64(text, sizeof text - 1)) == ONE_S_OK) {
                struct dsc64$descriptor out;
                unsigned int sst;
                why = NULL;
                sst = one_doc_save(doc, fz_rnd, &out, &why);
                FZ_REQUIRE(sst == ONE_S_OK || (why && why->dsc$w_length && !out.dsc64$pq_pointer),
                           "a save is written, or refused with a reason and nothing returned");
                if (sst == ONE_S_OK) {
                    one_doc *again = one_doc_open(zone, &out, &why);
                    one_node *r2 = NULL;
                    FZ_REQUIRE(again != NULL, "what the writer wrote, the model opens");
                    for (i = 0; again && i < one_doc_page_count(again) && !r2; i++) r2 = first_editable(one_doc_page(again, i));
                    FZ_REQUIRE(r2 && r2->text.dsc64$q_length >= sizeof text - 1 &&
                               !memcmp(r2->text.dsc64$pq_pointer, text, sizeof text - 1),
                               "and the edited run reads the new text");
                }
            }
        }
        lib$delete_vm_zone(&zone);
        FZ_END();
    }
    free(img);
    return 0;
}
