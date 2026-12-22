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
 * Why text, pictures and ink are all 64-bit descriptors. A picture is
 * megabytes, and so can an ink path be, so those are DSC64$ descriptors
 * (the OpenVMS 64-bit form, dsc64_view) viewing straight into the borrowed
 * file image, copied nowhere. A text run is usually short, but nothing in the format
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
#include "wopiblk.h"   /* the server's control block ids */

/* The kinds of node in a page tree ([MS-ONE] 2.2). The set is deliberately
 * small - the shapes a reading view and an editor actually act on. A table
 * is a paragraph's content (ONE_TABLE), its rows (ONE_TABLE_ROW) and their
 * cells (ONE_TABLE_CELL), each cell holding elements as an outline does. Ink
 * is a container (ONE_INK) whose strokes (ONE_INK_STROKE) are decoded into
 * points a renderer can draw (one_stroke). */
typedef enum {
    ONE_PAGE,              /* a page (jcidPageNode)                         */
    ONE_TITLE,             /* the page title block (jcidTitleNode)          */
    ONE_OUTLINE,           /* a positioned text container (jcidOutlineNode) */
    ONE_OUTLINE_ELEMENT,   /* one item within an outline                    */
    ONE_RICH_TEXT,         /* a run of text (jcidRichTextOENode)            */
    ONE_IMAGE,             /* an embedded picture (jcidImageNode)           */
    ONE_INK,               /* an ink container (jcidInkContainer)           */
    ONE_INK_STROKE,        /* one stroke of ink, decoded (one_stroke)       */
    ONE_TABLE,             /* a table (jcidTableNode)                      */
    ONE_TABLE_ROW,         /* one of its rows (jcidTableRowNode)           */
    ONE_TABLE_CELL,        /* one of a row's cells (jcidTableCellNode)     */
    ONE_UNKNOWN            /* a recognised object with no model mapping yet  */
} one_kind;

/* Position and size on the page ([MS-ONE] 2.3: OffsetFromParentHoriz/Vert,
 * LayoutMaxWidth/Height), as the file holds them: in half-inch increments,
 * 48 CSS pixels each. The has_* flags say which were actually present, so a
 * writer can leave absent ones absent rather than inventing zeros - and so
 * the renderer can tell "at 0" from "unset". */
typedef struct {
    float x, y, w, h;
    unsigned char has_x, has_y, has_w, has_h;
} one_rect;

/* One stroke of ink, as a renderer draws it (a ONE_INK_STROKE node).
 *
 * Where it comes from. [MS-ONE] does not describe ink; what is here was
 * read from real sections (written by OneNote and kept by SharePoint) and
 * checked against the same page as OneNote Online draws it, where every
 * stroke lands within a pixel of where this puts it. A stroke object
 * (JCID 0x00020047) holds the path; it refers to a properties object
 * (0x00120048) with the pen - colour, tip size, transparency - and the
 * description of the path's dimensions (X, Y, and sometimes pressure: the
 * GUID, range, unit and resolution of each, as Ink Serialized Format
 * describes a packet property). Strokes are listed by an ink data object
 * (0x0002003B), which an ink container (0x00060014) refers to.
 *
 * The path. A run of variable-length numbers (7 bits a byte, low first, the
 * top bit saying another byte follows), each signed by its lowest bit (set:
 * negative) with the magnitude in the rest. The first is how many numbers
 * follow; then come all the values of the first dimension, then all of the
 * second, and so on, each value the difference from the one before it (the
 * first from 0). The X and Y found that way, in the dimension's unit, are
 * kept here converted to HIMETRIC (0.01 mm, 2540 to the inch): the unit of
 * every real file seen (centimetres at a resolution of 1000), and the one
 * the pen size is given in too.
 *
 * The page. A stroke's points are relative to its container's offset on
 * the page - not to an outline, and not to the margin the title begins at.
 * In the real files the container sits at offset 0, and OneNote Online
 * draws the points at exactly those coordinates from the page's corner. */
typedef struct {
    struct dsc$descriptor_a xy; /* int32_t elements, the points: x0, y0, x1,
                             * y1, ... (HIMETRIC); from the document's zone  */
    uint32_t n;             /* how many points; 0 = nothing to draw (no path,
                             * or one this reader could not decode)           */
    int32_t  min_x, min_y, max_x, max_y;  /* the points' bounding box        */
    uint32_t colour;        /* the pen's colour, a COLORREF (0x00BBGGRR)      */
    float    width, height; /* the pen tip's size (HIMETRIC)                  */
    uint8_t  transparency;  /* 0 opaque ... 255 invisible (a highlighter: 127) */
    uint8_t  tip;           /* 0 round (a pen), 1 rectangle (a highlighter)   */
    uint8_t  rop;           /* how it is laid on the page: 0 its colour over
                             * what is there; 9 MaskPen (R2_MASKPEN), what
                             * OneNote for Windows writes for a highlighter -
                             * each channel the lesser of the pen's and the
                             * page's, so that text and pictures shine
                             * through and two highlighters mix (yellow over
                             * blue is green) */
} one_stroke;

/* A tag of a paragraph, a picture or a table (one_node.tags; [MS-ONE]
 * NoteTagStates): the identity of its definition, what of that the view
 * draws - its shape (NoteTagShape: 0 none, 1 to 143) and the colour it marks
 * the text with (a COLORREF, ONE_FMT_COLOUR_NONE: none) -, whether it is
 * done (a check box ticked; every other tag says so too), when it was put
 * there and when it was done (Time32: seconds since 1980-01-01 UTC, 0 not
 * done). Plain numbers. */
typedef struct {
    one_xguid def;
    uint32_t  shape, highlight;
    uint32_t  done, created, completed;
} one_tag;

/* A tag's definition (jcidNoteTagSharedDefinitionContainer), which the
 * paragraphs of one page share: its identity, the page's object space
 * (one_node.src_space), its label (UTF-8, a string of the document's zone),
 * its shape, its number among the user's tags (ActionItemType) and its
 * colour. It holds a descriptor, so it is a control block (dsc.h, "control
 * blocks"). */
typedef struct {
    blk_head  blk;                /* block id, length (dsc.h, "control blocks") */
    one_xguid key;
    uint32_t  space;
    uint32_t  shape, type, highlight;
    struct dsc64$descriptor label;
} one_note_tag;
#define one_note_tag_BID BLK$K_ONE_NOTE_TAG

/* One node of the document tree. The per-kind fields are only meaningful for
 * the matching kind (text for ONE_RICH_TEXT; image_* for ONE_IMAGE); the rest
 * are zero. Children hang off first_child and run through next, in document
 * order - an element's own content before the elements below it, which its
 * object names the other way round (onemodel.c, build_node). oid_* is the
 * object's [MS-ONESTORE] identity, carried so pass three can rewrite exactly
 * this object. Pointers are into the document's zone and
 * live until that zone is reset or freed. */
typedef struct one_node one_node;
struct one_node {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    one_kind   kind;
    one_rect   pos;

    struct dsc64$descriptor text;   /* ONE_RICH_TEXT: its UTF-8, a 64-bit string
                                     * in the document's zone (dsc64_get1); an
                                     * empty, valid descriptor for other kinds */

    struct dsc64$descriptor image;      /* ONE_IMAGE: the picture bytes (64-bit) */
    const struct dsc$descriptor *image_mime; /* a constant: "image/jpeg", "image/png", ... */
    uint32_t image_lost;                /* ONE_IMAGE: 1 where a file of its is
                                         * written so that OneNote for Windows
                                         * does not find it - as this server
                                         * did from 1.0.1220 to 1.0.1540: an
                                         * extension without its null (onepkg.c,
                                         * "changes to a page")              */

    struct dsc64$descriptor ink;        /* ONE_INK_STROKE: the path as stored
                                         * (one_stroke says how it reads),
                                         * kept for a writer               */
    one_stroke stroke;                  /* ONE_INK_STROKE: the stroke decoded */
    float ink_sx, ink_sy;               /* ONE_INK: the container's scale in
                                         * x and y (1 when the file gives
                                         * none - all real files say 1)     */
    /* ONE_TABLE ([MS-ONE] 2.2.27): its rows and columns (RowCount,
     * ColumnCount, 0 where the file gives none), whether its borders are
     * shown (TableBordersVisible; 1 where it does not say), and its columns'
     * widths and which are locked as the file holds them - TableColumnWidths,
     * a count of columns in one byte and then each width, a float in
     * half-inches; TableColumnsLocked, the count and then a bit a column -,
     * views of the image (empty where absent). ONE_TABLE_CELL: its shading
     * (CellShadingColor, a COLORREF), has_shade whether it has one. */
    uint32_t tbl_rows, tbl_cols, tbl_borders;
    struct dsc64$descriptor tbl_widths, tbl_locked;
    uint32_t shade, has_shade;
    one_rect margin;                    /* ONE_PAGE: PageMarginOriginX/Y
                                         * ([MS-ONE] 2.3.59/60) in .x/.y -
                                         * where the title block begins     */

    /* How a paragraph looks ([MS-ONE] 2.2.25, 2.2.43, 2.2.44, 2.2.76,
     * 2.2.77), as its objects say:
     *   ONE_RICH_TEXT: its paragraph style - which of OneNote's (style,
     *     ONE_STYLE_*; ONE_STYLE_P where it is none of them or there is
     *     none) and what that style object sets (pstyle; has_pstyle 0 where
     *     the text names no style that was read) -, and its runs where they
     *     differ in look: nruns of them, each ending (element i of runs:
     *     its end, in UTF-16
     *     code units of the text) where the next begins, the last at the
     *     text's end, each with what its format object sets (run_fmts[i],
     *     runs[i].fmt being i). nruns 0: the text has its style's look
     *     throughout - or its runs did not add up (a run index that does
     *     not match its formats, a run past the text's end), and the text
     *     is shown in its style rather than formatted wrongly.
     *   ONE_RICH_TEXT, ONE_IMAGE: where it stands in its outline - align,
     *     ONE_ALIGN_* (left where the file says nothing).
     *   ONE_RICH_TEXT: the room around its lines ([MS-ONE]
     *     ParagraphSpaceBefore, ParagraphSpaceAfter and
     *     ParagraphLineSpacingExact, each a float of half-inches) -
     *     para_space_before, para_space_after and para_space_line, the
     *     32 bits of each as the file has them, so that they go back into
     *     a section bit for bit; para_space_has says which the file gives
     *     (1 << ONE_SPACE_BEFORE, ...). A value
     *     is as its bits are: it may be no length at all (a NaN, a
     *     negative one), and who shows or writes it checks
     *     (ONE_SPACE_MAX_BITS).
     *   ONE_OUTLINE_ELEMENT: how many levels it stands below its parent -
     *     step, 1 nearly always ([MS-ONE] OutlineElementChildLevel) -; its
     *     list item - list ONE_LIST_BULLET (with the
     *     bullet's UTF-16 code unit in list_char) or ONE_LIST_NUMBER, or
     *     ONE_LIST_NONE. */
    uint32_t style;
    one_fmt  pstyle;
    uint32_t has_pstyle;
    uint32_t nruns;
    struct dsc$descriptor_a runs;       /* one_run elements, nruns of them,
                                         * zone memory                      */
    struct dsc$descriptor_a run_fmts;   /* one_fmt elements, nruns of them,
                                         * zone memory                      */
    uint32_t align;
    uint32_t para_space_has;
    uint32_t para_space_before, para_space_after, para_space_line;
    uint32_t step;
    uint32_t list;
    uint32_t list_char;

    /* ONE_RICH_TEXT, ONE_IMAGE, ONE_TABLE: its note tags, ntags of them, in
     * the file's order. tags_odd: it has something this reader does not
     * read whole - a tag with more to it than one_tag holds (a task's due
     * date), one whose definition is not there, another set of properties
     * inside its own: it is shown without that, and not written anew
     * (onehtml.c, outline_simple). */
    uint32_t ntags, tags_odd;
    struct dsc$descriptor_a tags;       /* one_tag elements, zone memory    */

    /* Who wrote a paragraph (onepkg.c, "Who wrote a paragraph"), as its
     * element says - ONE_OUTLINE_ELEMENT: author, the name of who changed it
     * last (AuthorMostRecent) or else of who wrote it (AuthorOriginal),
     * UTF-8, a string of the document's zone shared with the author object
     * - empty where the element names neither; modified, when it was
     * changed (LastModifiedTime, Time32: seconds since 1980-01-01 UTC),
     * has_modified whether it says. What OneNote shows beside a paragraph,
     * and the view shows the same (onehtml.c, para_open). */
    struct dsc64$descriptor author;
    uint32_t modified, has_modified;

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
     *                  kinds are rewritable, not the read-only ones); for an
     *                  object read from the server packaging src_decl_id is
     *                  ONE_DECL_PKG and src_group / src_decl_off are 0 - the
     *                  packaging writer finds the declaration by the space's
     *                  identity and the object's (oid_guid, oid_n);
     *   - src_pset     its property set, which save copies with the edited
     *                  values replaced;
     *   - src_text_off / src_text_len  the text value's bytes inside that
     *                  set (0 = the run has no text property): its
     *                  RichEditTextUnicode, or - src_text_ascii set - its
     *                  TextExtendedAscii, one byte a character, which an
     *                  edit replaces with one-byte text again;
     *   - src_pos_x/y/w/h  the four position/size floats inside it (0 =
     *                  absent);
     *   - src_ridx_off / src_ridx_len  the object's TextRunIndex ([MS-ONE]
     *                  2.2.76): where each formatting run but the last ends,
     *                  32-bit character positions (0: a single run) - an
     *                  edit of the text moves them with it (runs_moved).
     * The edits bitmask records which values a mutation changed, edit_text
     * holds the pending UTF-16LE bytes for a text change and edit_runs the
     * run ends that go with it. These are internal to the model and the
     * writer; a reader ignores them. */
    uint32_t src_space;
    one_fcr  src_group;
    size_t   src_decl_off;
    uint16_t src_decl_id;
    one_fcr  src_pset;
    uint32_t src_text_off, src_text_len;   /* the text value's bytes          */
    unsigned char src_text_ascii;          /*   ... TextExtendedAscii         */
    uint32_t src_pos_x, src_pos_y;         /* offsets of the x, y, w, h floats */
    uint32_t src_pos_w, src_pos_h;         /*   (four fields, not an array)    */
    uint32_t src_ridx_off, src_ridx_len;   /* the run index's bytes           */
    struct dsc64$descriptor edit_text;     /* pending UTF-16LE, when EDIT_TEXT:
                                            * a 64-bit string in the document's
                                            * zone (LIB$GET_VM_64)            */
    struct dsc64$descriptor edit_runs;     /* pending run index, when
                                            * EDIT_RUNS: as edit_text         */
    unsigned int   edits;                  /* ONE_EDIT_* bitmask              */
};
#define one_node_BID BLK$K_ONE_NODE

/* one_node.src_decl_id of an object read from the server packaging, which
 * has no FileNode. A FileNodeID is ten bits ([MS-ONESTORE] 2.4.3), so this
 * value can never be one. */
#define ONE_DECL_PKG 0xFFFFu

/* Which value a mutation changed (one_node.edits). */
#define ONE_EDIT_TEXT 0x01u
#define ONE_EDIT_X    0x02u
#define ONE_EDIT_Y    0x04u
#define ONE_EDIT_W    0x08u
#define ONE_EDIT_H    0x10u
#define ONE_EDIT_RUNS 0x20u    /* with ONE_EDIT_TEXT only                     */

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

/* The section's pages, in the order the section lists them: the pages its
 * page series name (a file that SharePoint keeps also holds pages that were
 * deleted or moved; they are not listed). Each returned node has kind
 * ONE_PAGE; its subtree is the page's positioned content. */
size_t    one_doc_page_count(const one_doc *);
one_node *one_doc_page(const one_doc *, size_t i);

/* The identities something is added to page i under (one_pkg_new_outline):
 * the page's object space and its page node, as the section holds them. 1,
 * or 0 - with nothing set - where the page is not there or the section was
 * not read from the server packaging or a cobalt answer. */
int one_doc_page_ids(const one_doc *doc, size_t i, one_xguid *space, one_xguid *node);

/* Where page i is listed: the section node, the object space it lives in
 * and the page series - a child of the section node - that names the page.
 * Returns how many pages that series names: 1 where the page is alone in
 * it, and taking the series away (one_pkg_remove on the section node) takes
 * this page out of the section and no other; more where the page shares its
 * series with subpages, or is one. 0 - with nothing set - where the page is
 * not there, the section was not read from the server packaging or a cobalt
 * answer, or the file has no section node that lists its pages. */
uint32_t one_doc_page_series(const one_doc *doc, size_t i, one_xguid *space, one_xguid *section, one_xguid *series);

/* Whether the section node's list of page series can be written anew (from
 * 1.0.1720): not where the node itself references an object space, which
 * the writer does not write (onepkg.c, w_set_children) - 2 of the 110
 * sections seen. What takes a series off that list or puts one on it is
 * refused there: a page taken out of the section, a page made a subpage or
 * a page of its own again. 0 also for a section that was not read from the
 * server packaging or a cobalt answer, and one without a section node. */
int one_doc_section_lists(const one_doc *doc);

/* Whether page i may be taken out of the section - Delete of the page
 * list's menu - as the writer does it (from 1.0.1730; before, only a page
 * that is alone in its page series): in a section of more than one page
 * whose section node can be written anew (one_doc_section_lists), a page
 * alone in its series; a subpage, unless the page after it would be left
 * two levels below the page before it; a page with subpages that is not
 * the section's first - its subpages keep their levels and become those of
 * the page before it (onepkg.h, one_pkg_page_out). 0 where the page is not
 * there or no page series is known for it. */
int one_doc_page_may_leave(const one_doc *doc, size_t i);

/* Whether page i may be made a level deeper (deeper not 0: Increase Indent
 * of the page list's menu) or a level less deep (Decrease Indent), from
 * 1.0.1720 - by the rule the writer follows (onepkg.h, one_pkg_page_level):
 * a page that is not the section's first becomes a subpage; a subpage of
 * level 2 goes to level 3 below another subpage, and becomes a page of its
 * own unless the page after it is its subpage of level 3; one of level 3
 * goes back to 2. 0 where the page is not there or no page series is known
 * for it (as one_doc_page_series), and where the series the change would
 * write anew does not have a NotebookManagementEntityGuid and a copy of the
 * metadata of each of its pages - every series of a section SharePoint
 * keeps has them -, or where the change is between the levels 1 and 2 and
 * the section node itself references an object space (2 of the 110
 * sections seen): the writer does not write such a node anew. */
int one_doc_page_may_level(const one_doc *doc, size_t i, int deeper);

/* A page's versions, as its history lists them ([MS-ONE] 2.1.8; from
 * 1.0.1690) - of a section read from the server packaging or a cobalt
 * answer: SharePoint keeps a page's earlier states in contexts of the
 * page's object space, and Office Online Server lists them under the page.
 * How many page i has, and version k of it - 0 the newest: when it was made
 * (a FILETIME, 100 ns since 1601 UTC), who made it (the name, UTF-8, a view
 * that lives as long as the document; empty where the history does not
 * say) and where its page is: the page's object space and the version's
 * context. 1, or 0 with nothing set where there is no such version. */
size_t one_doc_version_count(const one_doc *doc, size_t i);
int    one_doc_version(const one_doc *doc, size_t i, size_t k, uint64_t *when, struct dsc64$descriptor *who,
                       one_xguid *space, one_xguid *ctx);

/* What lists version k of page i (from 1.0.1710), for the writer that takes
 * the version off the list (onepkg.h, one_pkg_remove_version): the page's
 * object space, the context the page's history is in, the history's root -
 * which has the same identity in every page's history - and, a child of
 * that root, the version's proxy. 1, or 0 with nothing set where there is
 * no such version. */
int    one_doc_version_ids(const one_doc *doc, size_t i, size_t k, one_xguid *space, one_xguid *hctx, one_xguid *root,
                           one_xguid *proxy);

/* One version of a page as a document of its own: the cell of the context
 * ctx in the object space space, as one_doc_version names them, with the
 * version's page as its one page (no page where the file has no such
 * cell). A version's page has the identities of the page it is a version
 * of, which is why it is not a page of the section's document. Borrowing
 * and failure as one_doc_open; a section in the revision store form is
 * refused. */
one_doc *one_doc_open_version(unsigned int zone, const struct dsc64$descriptor *file, const one_xguid *space,
                              const one_xguid *ctx, const struct dsc$descriptor **why);

/* The definitions of note tags the section holds, of every page - a page's
 * are those of its object space (one_note_tag.space: its node's src_space) -:
 * how many, and definition i into *tag; 0 where there is no such one. */
size_t one_doc_tag_count(const one_doc *);
int    one_doc_tag(const one_doc *, size_t i, one_note_tag *tag);

/* The level of page i: 1 a page, 2 a subpage of the page before it, 3 a
 * subpage of that one ([MS-ONE] PageLevel, in the page's metadata). */
unsigned  one_doc_page_level(const one_doc *, size_t i);

/* The section's colour, a COLORREF (0x00BBGGRR) as its metadata keeps it
 * (jcidSectionMetaData); ONE_NO_COLOUR when it has none. OneNote Online draws
 * the section's tab and lists in it (app.c maps it to its palette). */
#define ONE_NO_COLOUR 0xFFFFFFFFu
uint32_t  one_doc_colour(const one_doc *);

/* The section's display name, if the file carries one, else NULL (callers fall
 * back to the file name). */
const struct dsc$descriptor *one_doc_section_name(const one_doc *);

/* What the reading met, for a log line - above all where a picture went that
 * the page does not show. A section that opens but shows less than it holds
 * says nothing by itself; these numbers are what tells "the reader did not
 * find the bytes" from "the bytes are of a kind not shown". */
typedef struct {
    int           packaged;        /* read from the server packaging, or from
                                    * a cobalt answer (the same data elements) */
    int           cobalt;          /*   of these, from a cobalt answer         */
    one_pkg_stats pkg;             /* what onepkg met (packaged only)        */
    unsigned long pictures;        /* picture objects on the pages           */
    unsigned long pictures_shown;  /*   with bytes of a kind shown (PNG, JPEG) */
    unsigned long pictures_other;  /*   with bytes of another kind           */
    unsigned long pictures_none;   /*   with no bytes found                  */
    uint8_t       other_head[8];   /* the first bytes of the first "other"   */
    unsigned      other_len;       /*   (how many of them there are)         */
    unsigned long strokes;         /* ink strokes on the pages               */
    unsigned long strokes_none;    /*   whose path could not be decoded      */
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
 * A section read from the server packaging (SharePoint's form, onepkg.h) is
 * saved in that form: the same new revision per page, written as the data
 * elements SharePoint keeps a page's changes in - object group, revision
 * manifest on the current revision, cell manifest - with a new storage index
 * that names them (one_pkg_append). The other data elements are copied as
 * they are.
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
 *   - the text of a rich-text run, to any length - in Unicode text any
 *     character, in one-byte text those of Windows-1252. Its formatting
 *     runs follow the text (onemodel.c, runs_moved); as a save adds and
 *     removes no object, each run keeps a character at least, and a
 *     hyperlink's field code stays as it is;
 *   - position and size, where the object carries them.
 * Adding a property an object lacks, and adding or removing objects, are not
 * written yet; those requests are refused when they are made
 * (ONE_E_UNSUPPORTED), so a recorded edit is always one the save can carry. */

/* Set a ONE_RICH_TEXT node's text (UTF-8 in, as 64-bit data: a run has no
 * length limit of its own, so neither has its new text). It is stored as
 * the run stores its text: UTF-16LE for RichEditTextUnicode, Windows-1252
 * for TextExtendedAscii (most runs of a Western notebook), each with the
 * trailing NUL if the source run had one. Updates the node's text so a
 * re-render shows the change, and records the pending bytes for the save.
 * Returns ONE_S_OK; ONE_E_BADARG for a null or wrong-kind node or text
 * containing a line feed or NUL (a run is one paragraph: [MS-ONE] 2.2.23
 * forbids the line feed, and a NUL would end the string early);
 * ONE_E_UNSUPPORTED if the object has no text property to replace, is not
 * rewritable, its formatting runs cannot follow the text, or a run of
 * one-byte text is given a character Windows-1252 does not have (that
 * needs the run turned into Unicode text, which is not written yet);
 * ONE_E_NOMEM. On any failure the node is unchanged. */
unsigned int one_node_set_text(one_doc *doc, one_node *node, const struct dsc64$descriptor *utf8);

/* 1 if the text of node n can be set (one_node_set_text): a ONE_RICH_TEXT
 * run with a text value to replace, in an object the writer can declare
 * again. The view marks such runs (onehtml.c), and the editor only offers
 * what this says can be saved. */
int one_node_editable(const one_node *n);

/* Move / resize a node on the page, in half-inch units. Returns ONE_S_OK, or
 * ONE_E_UNSUPPORTED - with the node unchanged - when the object does not
 * carry both values being set (has_x/has_y, has_w/has_h) or is not
 * rewritable: giving an object a property it lacks is not written yet. */
unsigned int one_node_move(one_node *node, float x, float y);
unsigned int one_node_resize(one_node *node, float w, float h);

/* Write the (edited) document to a [MS-ONESTORE] image: out receives it as a
 * 64-bit string allocated in the document's zone with LIB$GET_VM_64
 * (dsc64_get1), which goes back with dsc64_free1(out, zone) or with the
 * zone; out is emptied first and stays empty on failure. With no recorded edit the
 * image is a byte copy of the source. Otherwise it is the source with one new
 * revision per edited page, in the source's form (the revision store or the
 * server packaging), and rnd supplies the random bytes for the new GUIDs
 * (pass plat_random; it may be NULL only when nothing was edited). A section
 * read from a cobalt answer (info.cobalt) has no file to write back: out is
 * then the cobalt Put Changes request that saves the edits (onepkg.h,
 * one_pkg_put_changes) - with no edit, a byte copy of the answer as above.
 *
 * Returns ONE_S_OK, or one of the failures of one_rev_append (onerev.h) or,
 * for a packaged section, of one_pkg_append - for one read from a cobalt
 * answer, of one_pkg_put_changes - (onepkg.h) with a reason in *why; on
 * failure nothing is returned. The document itself still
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
