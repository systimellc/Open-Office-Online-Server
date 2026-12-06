/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onemodel.h - the OneNote object model (pass two).
 *
 * Where this sits. onestore.* is the raw [MS-ONESTORE] layer: a byte image in,
 * a walk over FileNodes and property sets out. It knows nothing of pages or
 * paragraphs. This file is the layer above it: it turns those objects into a
 * tree a program can use - a section holding pages, a page holding positioned
 * outlines and images, an outline holding elements, an element holding rich
 * text. It is what the HTML reading view, the editor and the writer are
 * written against.
 *
 * Why its shape follows Aspose.Note. Aspose.Note is the one mature OneNote
 * library, and its public API documents a clean, proven object model
 * (Document -> Page -> Outline -> OutlineElement -> RichText / Image). We do
 * not use Aspose - it is closed and paid - but we take its documented shape as
 * the blueprint, so this model is familiar and complete, while every line is
 * our own, written from the Microsoft Open Specifications. Mirroring a
 * documented API is not copying an implementation.
 *
 * Why it is a tree of one_node, not a class per type. In C a single tagged
 * node with a kind and a small union of per-kind fields gives the same model
 * as a class hierarchy without the ceremony, and - this matters for pass three
 * - it is trivial to walk, mutate and re-serialise. Each node keeps the
 * object's identity (its ExtendedGUID), which is what lets an edit map back to
 * the exact object to rewrite.
 *
 * Why a vmsrt zone, not the heap. The model is many small nodes with the
 * lifetime of the document, and this runs in the sandboxed worker, which does
 * not touch the C heap (dsc.h): all memory comes from a vmsrt zone, the same
 * way a request or a worker frame gets one. The caller passes the zone in;
 * every node and decoded string is zalloc'd from it, and the whole model is
 * reclaimed when the caller resets or frees that zone - no per-node freeing,
 * and nothing a document allocates can outlive its zone.
 *
 * Why text, pictures and ink are all 64-bit descriptors. A picture or an
 * ink stream is megabytes, so those are DSC64$ descriptors (the OpenVMS
 * 64-bit form, dsc64_view) viewing straight into the borrowed file image,
 * copied nowhere. A text run is usually short, but nothing in the format
 * limits it: OneNote keeps a paragraph as one run however long it is, and
 * a page pasted from a long document has paragraphs of hundreds of
 * kilobytes. Held in a 32-bit descriptor, whose length word ends at 65535
 * bytes, such a run came out empty. So a run's text is a 64-bit string too -
 * UTF-8 that the decoder wrote into the zone with LIB$GET_VM_64
 * (dsc64_get1), and the edit API takes the new text as 64-bit data. Text
 * that goes on to STR$ is cut into pieces that fit (dsc64_text), never
 * truncated by a descriptor's width without the caller knowing.
 */
#ifndef WOPI_ONEMODEL_H
#define WOPI_ONEMODEL_H

#include <stddef.h>
#include <stdint.h>
#include "onestore.h"
#include "onepkg.h"   /* one_pkg_stats, in one_doc_info */
#include "dsc.h"

/* The kinds of node in a page tree ([MS-ONE] 2.2). The set is deliberately
 * small - the shapes a reading view and an editor actually act on. TABLE and
 * INK are modelled so the tree is complete and a writer round-trips them, even
 * though INK's geometry (MC-ISF) is carried opaque for now, not interpreted. */
typedef enum {
    ONE_PAGE,              /* a page (jcidPageNode)                         */
    ONE_TITLE,             /* the page title block (jcidTitleNode)          */
    ONE_OUTLINE,           /* a positioned text container (jcidOutlineNode) */
    ONE_OUTLINE_ELEMENT,   /* one item within an outline                    */
    ONE_RICH_TEXT,         /* a run of text (jcidRichTextOENode)            */
    ONE_IMAGE,             /* an embedded picture (jcidImageNode)           */
    ONE_INK,               /* an ink container (geometry kept opaque)       */
    ONE_TABLE,             /* a table (future)                             */
    ONE_UNKNOWN            /* a recognised object with no model mapping yet  */
} one_kind;

/* Position and size on the page's centimetre canvas ([MS-ONE] 2.3:
 * OffsetFromParentHoriz/Vert and the element dimensions). The has_* flags say
 * which were actually present, so a writer can leave absent ones absent rather
 * than inventing zeros - and so the renderer can tell "at 0" from "unset". */
typedef struct {
    float x, y, w, h;
    unsigned char has_x, has_y, has_w, has_h;
} one_rect;

/* One node of the document tree. The per-kind fields are only meaningful for
 * the matching kind (text for ONE_RICH_TEXT; image_* for ONE_IMAGE); the rest
 * are zero. Children hang off first_child and run through next, in document
 * order. oid_* is the object's [MS-ONESTORE] identity, carried so pass three
 * can rewrite exactly this object. Pointers are into the document's zone and
 * live until that zone is reset or freed. */
typedef struct one_node one_node;
struct one_node {
    one_kind   kind;
    one_rect   pos;

    struct dsc64$descriptor text;   /* ONE_RICH_TEXT: its UTF-8, a 64-bit string
                                     * in the document's zone (dsc64_get1); an
                                     * empty, valid descriptor for other kinds */

    struct dsc64$descriptor image;      /* ONE_IMAGE: the picture bytes (64-bit) */
    const struct dsc$descriptor *image_mime; /* a constant: "image/jpeg", "image/png", ... */

    struct dsc64$descriptor ink;        /* ONE_INK: the raw MC-ISF stream, opaque */

    uint8_t  oid_guid[16];     /* the object's ExtendedGUID (identity)...   */
    uint32_t oid_n;            /*   ...and its n                            */
    uint32_t jcid;             /* the raw JCID, for diagnostics / fallback  */

    one_node *first_child, *last_child, *next;

    /* --- pass three: writer bookkeeping (set by the build, used by save) ---
     * Where this object comes from in the source image, which is everything
     * the revision writer needs to redeclare it with changed data:
     *   - src_space    which object space (page) it belongs to, as a 1-based
     *                  index into the document's table of spaces; 0 for an
     *                  object not read from a revision (not editable);
     *   - src_group    the object group list that declares it - the new
     *                  revision copies that group's global id table;
     *   - src_decl_off / src_decl_id   its declaration FileNode and that
     *                  node's FileNodeID (only the two plain declaration
     *                  kinds are rewritable, not the read-only ones);
     *   - src_pset     its property set, which save copies with the edited
     *                  values replaced;
     *   - src_text_off / src_text_len  the RichEditTextUnicode value bytes
     *                  inside that set (0 = the property is absent);
     *   - src_pos_off  the four position/size floats inside it (0 = absent);
     *   - src_run_max  the largest character position in the object's
     *                  TextRunIndex (0 if it has a single text run): new
     *                  text must not be shorter than this, or a formatting
     *                  run would begin past the end of the string.
     * The edits bitmask records which values a mutation changed, and
     * edit_text holds the pending UTF-16LE bytes for a text change. These are
     * internal to the model and the writer; a reader ignores them. */
    uint32_t src_space;
    one_fcr  src_group;
    size_t   src_decl_off;
    uint16_t src_decl_id;
    one_fcr  src_pset;
    uint32_t src_text_off, src_text_len;   /* RichEditTextUnicode value bytes */
    uint32_t src_pos_off[4];               /* offsets of x, y, w, h floats    */
    uint32_t src_run_max;                  /* last text-run boundary (CP)     */
    struct dsc64$descriptor edit_text;     /* pending UTF-16LE, when EDIT_TEXT:
                                            * a 64-bit string in the document's
                                            * zone (LIB$GET_VM_64)            */
    unsigned int   edits;                  /* ONE_EDIT_* bitmask              */
};

/* Which value a mutation changed (one_node.edits). */
#define ONE_EDIT_TEXT 0x01u
#define ONE_EDIT_X    0x02u
#define ONE_EDIT_Y    0x04u
#define ONE_EDIT_W    0x08u
#define ONE_EDIT_H    0x10u

/* An opaque loaded section (one .one file). Its whole tree lives in the vmsrt
 * zone the caller passes to one_doc_open; the caller reclaims it by resetting
 * or freeing that zone. */
typedef struct one_doc one_doc;

/* Parse a section image into a page tree, allocating from the vmsrt zone. The
 * image is passed as a 64-bit descriptor (dsc.h: a section file is far
 * longer than a string). Its memory is borrowed and must outlive the
 * document, because image and ink node payloads are views into it (no copy
 * of multi-megabyte pictures); the descriptor itself need not. Returns NULL on failure, with a short reason in *why (see
 * ONE_WHY in onestore.h; why may be NULL). Everything
 * allocated comes from zone; there is no per-node free - releasing the zone
 * releases the model. */
one_doc *one_doc_open(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor **why);

/* The section's pages, in notebook order. Each returned node has kind
 * ONE_PAGE; its subtree is the page's positioned content. */
size_t    one_doc_page_count(const one_doc *);
one_node *one_doc_page(const one_doc *, size_t i);

/* The section's display name, if the file carries one, else NULL (callers fall
 * back to the file name). */
const struct dsc$descriptor *one_doc_section_name(const one_doc *);

/* What the reading met, for a log line - above all where a picture went that
 * the page does not show. A section that opens but shows less than it holds
 * says nothing by itself; these numbers are what tells "the reader did not
 * find the bytes" from "the bytes are of a kind not shown". */
typedef struct {
    int           packaged;        /* read from the server packaging         */
    one_pkg_stats pkg;             /* what onepkg met (packaged only)        */
    unsigned long pictures;        /* picture objects on the pages           */
    unsigned long pictures_shown;  /*   with bytes of a kind shown (PNG, JPEG) */
    unsigned long pictures_other;  /*   with bytes of another kind           */
    unsigned long pictures_none;   /*   with no bytes found                  */
    uint8_t       other_head[8];   /* the first bytes of the first "other"   */
    unsigned      other_len;       /*   (how many of them there are)         */
} one_doc_info;
void one_doc_info_get(const one_doc *doc, one_doc_info *out);

/* --- pass three: editing -------------------------------------------------- *
 * The model is edited in place (its nodes live in the document's zone), then
 * one_doc_save writes the edited document to a new [MS-ONESTORE] image.
 *
 * How an edit is saved. The save APPENDS A REVISION: for every page with
 * edits it writes the changed objects' property sets, an object group that
 * redeclares those objects, and a revision manifest that depends on the
 * page's current revision and replaces it as the one readers show - all
 * committed by one transaction (onerev.h has the details and the reasons).
 * Nothing an earlier transaction wrote is changed; the previous state of the
 * page stays in the file as the revision the new one depends on.
 *
 * Why not patch the old bytes, even where the new value has the same length.
 * An earlier increment did that for same-length text and for moves. It kept
 * every structure in place, but it changed the content of a committed
 * revision, which the format forbids ("a revision is immutable",
 * [MS-ONESTORE] 2.1.8), and it left the header's guidFileVersion as it was -
 * the field a client compares to tell whether its cached copy of the section
 * is stale. A file that changed without saying so is worse than a larger
 * file, so every edit now takes the one path.
 *
 * What can be edited. The values of properties an object already has:
 *   - the text of a rich-text run, to any length - except that the new text
 *     may not end before the object's last text-run boundary (a paragraph
 *     with several formatting runs can be changed and extended, but not cut
 *     back into its runs; that needs the run table rewritten, which is the
 *     next increment);
 *   - position and size, where the object carries them.
 * Adding a property an object lacks, and adding or removing objects, are not
 * written yet; those requests are refused when they are made
 * (ONE_E_UNSUPPORTED), so a recorded edit is always one the save can carry. */

/* Set a ONE_RICH_TEXT node's text (UTF-8 in, as 64-bit data: a run has no
 * length limit of its own, so neither has its new text; stored as UTF-16LE,
 * with the trailing NUL unit if the source run had one). Updates the node's
 * text so a re-render shows the change, and records the pending bytes for
 * the save. Returns ONE_S_OK; ONE_E_BADARG for a null or wrong-kind node or text
 * containing a line feed or NUL (a run is one paragraph: [MS-ONE] 2.2.23
 * forbids the line feed, and a NUL would end the string early);
 * ONE_E_UNSUPPORTED if the object has no text property to replace, is not
 * rewritable, or the text would end before its last run boundary;
 * ONE_E_NOMEM. On any failure the node is unchanged. */
unsigned int one_node_set_text(one_doc *doc, one_node *node, const struct dsc64$descriptor *utf8);

/* Move / resize a node on the page's centimetre canvas. Returns ONE_S_OK, or
 * ONE_E_UNSUPPORTED - with the node unchanged - when the object does not
 * carry both values being set (has_x/has_y, has_w/has_h) or is not
 * rewritable: giving an object a property it lacks is not written yet. */
unsigned int one_node_move(one_node *node, float x, float y);
unsigned int one_node_resize(one_node *node, float w, float h);

/* Write the (edited) document to a [MS-ONESTORE] image: out receives it as a
 * 64-bit string allocated in the document's zone with LIB$GET_VM_64
 * (dsc64_get1), which goes back with dsc64_free1(out, zone) or with the
 * zone; out is emptied first and stays empty on failure. With no recorded edit the
 * image is a byte copy of the source. Otherwise it is the source followed by
 * one new revision per edited page, and rnd supplies the random bytes for the
 * new GUIDs (pass plat_random; it may be NULL only when nothing was edited).
 *
 * Returns ONE_S_OK, or one of the failures of one_rev_append (onerev.h) with
 * a reason in *why; on failure nothing is returned. The document itself still
 * describes the SOURCE image afterwards - its nodes keep their recorded edits
 * and their offsets into the old bytes - so to go on editing, open the saved
 * image as a new document.
 *
 * Not verified: that OneNote accepts the result. The image is read back by
 * this reader and its checksums are the ones real files carry, but no OneNote
 * was available to open it; test on a copy of a notebook. */
unsigned int one_doc_save(one_doc *doc, one_rand_fn rnd, struct dsc64$descriptor *out,
                          const struct dsc$descriptor **why);

#endif /* WOPI_ONEMODEL_H */
