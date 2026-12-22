/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onepkg.h - reader and writer for the server packaging of a OneNote
 * section ([MS-ONESTORE] 2.7 and 2.8, over [MS-FSSHTTPB] 2.2.1).
 *
 * Why a second container reader. A section has two forms on disk. The one
 * the desktop program writes into a folder is the revision store that
 * onestore.c walks: a 1024-byte header, then lists of FileNodes. A section
 * kept by a server that speaks [MS-FSSHTTP] - SharePoint, OneDrive - is kept
 * in the "alternative packaging" instead: the same objects, but carried as
 * the data elements of the File Synchronization via SOAP over HTTP protocol
 * - storage index, storage manifest, cell manifests, revision manifests,
 * object groups - inside one envelope. SharePoint hands that form out
 * unchanged (WOPI GetFile), so a WOPI server for SharePoint has to read it.
 *
 * Why it sits below the model and beside onestore, not inside either. The
 * two forms differ only in the container; the objects in them are the same
 * objects with the same property sets ([MS-ONESTORE] 2.7.6: the object data
 * "MUST be an ObjectSpaceObjectPropSet", the structure of 2.6.1). So this
 * reader does for the package what onestore's walk does for the revision
 * store - it finds the object spaces, the current revision of each, and the
 * objects of that revision - and hands each object to the model as an
 * identity, a JCID, the place of its property set in the image and the
 * identities it references. The model (onemodel.c) parses the property set
 * with the same code as for a desktop file and builds the same tree, so the
 * HTML of a page cannot depend on where the section was kept.
 *
 * What differs, and is resolved here. In the revision store an object's
 * references are CompactIDs, turned into identities by a global id table. In
 * the package there is no such table: each object's data carries the list
 * of identities it references, in the order of the CompactIDs in its OIDs
 * stream ([MS-ONESTORE] 2.7.8, the mapping table), and that list is what is
 * handed on. A picture's bytes are not in a file data store but in an Object
 * Data BLOB data element, and are handed on as its place in the image.
 *
 * Why it allocates, unlike onestore. The package names its parts by
 * Extended GUIDs that are looked up in tables (cells, revisions, data
 * elements), and an object's references are a list of identities that must
 * be decoded from a variable-width form. Those tables come from the vmsrt
 * zone the caller passes (the model's), and are given back before the call
 * returns. The input is still never trusted: every field is read through a
 * cursor that is checked against the image's length, every stream object's
 * length is checked against what is left, and nesting and revision chains
 * are bounded - a crafted file makes the call fail with a reason, never read
 * out of bounds or loop.
 */
#ifndef WOPI_ONEPKG_H
#define WOPI_ONEPKG_H

#include <stddef.h>
#include <stdint.h>
#include "onestore.h"   /* one_fcr, ONE_WHY, dsc.h */
#include "wopiblk.h"   /* the server's control block ids */

/* An Extended GUID ([MS-FSSHTTPB] 2.2.1.7): a GUID, as its 16 bytes are
 * stored (the first three groups little-endian, [MS-DTYP]), and a number.
 * The same pair as the revision store's ExtendedGUID ([MS-ONESTORE] 2.2.1),
 * and the identities of both forms are the same values - which is what lets
 * the model treat an object read from either alike. All zero is the null
 * Extended GUID. */
typedef struct {
    uint8_t  guid[16];
    uint32_t n;
} one_xguid;

/* One object of the current state of an object space, as the package
 * declares it. The two arrays are views of the reader's tables and live
 * until the callback returns. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    one_xguid        key;    /* the object's identity                        */
    uint32_t         jcid;   /* its JCID ([MS-ONESTORE] 2.6.14)              */
    one_fcr          pset;   /* its ObjectSpaceObjectPropSet in the image    */
    struct dsc$descriptor_a refs;   /* one_xguid elements: the objects it
                              * references, in the order of its OIDs stream;
                              * null entries left out                        */
    struct dsc$descriptor_a all;    /* one_xguid elements: the same with the
                              * null entries in their places - as many as
                              * the object's property set counts, which is
                              * what a copy of the object has to carry
                              * (from 1.0.1700)                              */
    struct dsc$descriptor_a spaces; /* one_xguid elements: the object spaces
                              * it references (its Cell ID array, the space
                              * of each - a page series names its pages so),
                              * in their order; entries that name no space
                              * left out                                     */
    struct dsc$descriptor_a ctxs;   /* one_xguid elements, one for each of
                              * spaces: the context its cell is in - the
                              * default one for a page a series names, a
                              * version's own for the page a version proxy
                              * names (from 1.0.1690)                        */
    size_t           ncells; /* how many references to object spaces its
                              * data holds, those that name none too: what
                              * its property set counts (from 1.0.1700)      */
    struct dsc64$descriptor blob; /* a file data object (JCID.IsFileData):
                              * a view of the file's bytes - in the image,
                              * or, where the package carries them in
                              * fragments, in a block of the zone put
                              * together from them, which lives as long as
                              * the zone; empty when there are none          */
} one_pkg_object;
#define one_pkg_object_BID BLK$K_ONE_PKG_OBJ

/* What a read met, for the log: a package that reads but shows less than it
 * holds (a picture without its bytes) says here where the bytes went. */
typedef struct {
    unsigned long elements;      /* data elements in the package             */
    unsigned long fragments;     /*   of which Data Element Fragments         */
    unsigned long spaces;        /* object spaces handed on                  */
    unsigned long objects;       /* objects handed on                        */
    unsigned long excluded;      /* object data the package leaves out       */
    unsigned long files;         /* file data objects (pictures, files)      */
    unsigned long files_bytes;   /*   with their bytes found                 */
    unsigned long files_pieced;  /*   of these, put together from fragments  */
} one_pkg_stats;

/* What the reader calls. space: an object space begins, named by its
 * identity; the objects that follow, up to the next call of space, are its
 * current state, a later revision's declaration of an identity coming after
 * - and replacing - an earlier one's. object: one object. Either returns 0 to
 * stop the read (one_pkg_read then fails with "stopped by the reader's
 * caller"). space may also return ONE_CTX_SKIP (from 1.0.1700): the space's
 * objects are not read and not handed on - for a reader that wants one
 * space of many. The spaces only a skipped space references are then met
 * in the package's order, after the others, not in the section's.
 *
 * context (from 1.0.1690; may be NULL): a space has a cell for each context
 * it has revisions in, and what is shown is the default context's - that is
 * what space begins. The others are a page's version history ([MS-ONE]
 * 2.1.8: the history's own context, which lists the versions, and a context
 * for each version). A reader that gives context is asked, after a space's
 * own objects, for each of its other cells - the space and the cell's
 * context - whether it wants that cell's objects: ONE_CTX_READ, and they
 * follow, up to the next call of space or context; ONE_CTX_SKIP, and they
 * are not read; 0 stops the read. Their identities are the context's own:
 * a version's page has the identities of the page it is a version of. */
#define ONE_CTX_READ 1
#define ONE_CTX_SKIP 2
typedef struct {
    int (*space)(void *user, const one_xguid *osid);
    int (*object)(void *user, const one_pkg_object *obj);
    int (*context)(void *user, const one_xguid *osid, const one_xguid *ctx);
} one_pkg_sink;

/* 1 if the image (a 64-bit descriptor, dsc.h) is a section or a table of
 * contents in the server packaging: the guidFileType of .one or .onetoc2
 * followed, at 0x30, by the packaging's guidFileFormat ([MS-ONESTORE]
 * 2.8.1). Looks at those 64 bytes only. */
int one_pkg_is(const struct dsc64$descriptor *file);

/* Read a packaged section, handing its object spaces and their objects to
 * sink, and counting in *stats (may be NULL) what it met. The root object space comes first, then the spaces it references,
 * in the order the objects of the spaces already read reference them (for a
 * section: its pages in the section's order), then any space no object
 * references. Scratch tables come from zone and are given back before the
 * call returns; the image is borrowed and the pset/blob references point
 * into it. Returns 1, or 0 with a short reason in *why (see ONE_WHY; why may
 * be NULL). */
int one_pkg_read(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                 void *user, one_pkg_stats *stats, const struct dsc$descriptor **why);

/* ---- a section read through cobalt -------------------------------------------
 *
 * SharePoint also gives a section out through MS-FSSHTTP, as OneNote Online
 * reads it: MS-WOPI's ExecuteCellStorageRequest (X-WOPI-Override: COBALT)
 * with a binary Query Changes request of [MS-FSSHTTPB] for the whole
 * storage. Its answer holds the same data elements as the packaging, in a
 * response's envelope instead of Packaging Start (onepkg.c, "a cobalt
 * answer", has the layout and the reasons). */

/* 1 if the image begins as an MS-FSSHTTPB response does: Protocol Version 12
 * to 14, Minimum Version 11, the response's signature. Looks at those 12
 * bytes only. */
int one_cobalt_is(const struct dsc64$descriptor *file);

/* Read a section from the answer of a cobalt Query Changes, as one_pkg_read
 * reads the packaging, with the same order, memory and borrowing. The answer
 * must report no error and hold one Query Changes answer that is not partial
 * (a part of a section is never shown as the whole). Returns 1, or 0 with a
 * short reason in *why - "cobalt: ..." where the envelope was at fault. */
int one_pkg_read_cobalt(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                        void *user, one_pkg_stats *stats, const struct dsc$descriptor **why);

/* ---- writing ---------------------------------------------------------------
 *
 * An edit of a packaged section is saved the way SharePoint keeps a page's
 * changes: a new revision of each edited object space, built on its current
 * revision and declaring only the objects that changed, a cell manifest that
 * makes it current, and a new storage index that Packaging Start names.
 * Every other data element is copied as it is (onepkg.c, "the writer", has
 * the details and the reasons). */

/* One object to declare again with a new property set. osid and key name it
 * as the reader handed it on (the space's identity in one_pkg_sink.space,
 * the object's in one_pkg_object.key); pset_old is the one_pkg_object.pset
 * the reader gave for it - the writer finds the object again on its own and
 * refuses the save if the two disagree, so a property set rewritten from one
 * declaration never replaces another. pset is the new ObjectSpaceObjectPropSet
 * ([MS-ONESTORE] 2.6.1), stored as it is: the packaging keeps a set at its
 * exact length, with no padding to a multiple of 8 (a file from SharePoint
 * has sets of 26 and 294 bytes). It must reference the same objects, in the
 * same order, as the old set: the object's Extended GUID array, Cell ID
 * array and reference counts are carried over unchanged. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    one_xguid osid;
    one_xguid key;
    one_fcr   pset_old;
    struct dsc64$descriptor pset;   /* a view; copied into the new image     */
} one_pkg_edit;
#define one_pkg_edit_BID BLK$K_ONE_PKG_EDIT

/* Write the section image file (a .one in the server packaging) with the
 * edits saved (an array descriptor of one_pkg_edit elements, at least one):
 * one new revision per object space they name, all in
 * one new image. out receives it as a 64-bit string allocated in zone with
 * LIB$GET_VM_64 (dsc64_get1; dsc64_free1(out, zone) or the zone gives it
 * back); out is emptied first and stays empty on failure. rnd supplies the
 * random bytes of the save's two new GUIDs (plat_random in the server).
 * Scratch tables come from zone and are given back before the call returns.
 *
 * Returns ONE_S_OK, or - with nothing returned and a reason in *why -
 *   ONE_E_BADARG       a null argument, no edits, an object named twice, or
 *                      rnd had no bytes;
 *   ONE_E_UNSUPPORTED  a table of contents (.onetoc2), an edited space with
 *                      no cell in the default context, an object with more
 *                      partitions than the writer carries over;
 *   ONE_E_CORRUPT      the package cannot be read, or an object is not where
 *                      pset_old says;
 *   ONE_E_NOMEM        the zone cannot hold the new image.
 *
 * Not verified here: that SharePoint and OneNote accept the result. It is
 * read back by one_pkg_read; test on a copy of a notebook. */
unsigned int one_pkg_append(unsigned int zone, const struct dsc64$descriptor *file,
                            const struct dsc$descriptor_a *edits, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* ---- saving through cobalt ---------------------------------------------------
 *
 * A section read from a cobalt answer is saved as OneNote Online saves one:
 * a Put Changes request ([MS-FSSHTTPB] 2.2.2.1.4) that hands the host only
 * what the save adds - per edited page the object group, revision manifest
 * and cell manifest one_pkg_append writes too, a storage index of only the
 * mappings that change - and, as the expected storage index, the one the
 * answer named, so that the host refuses the change (coherency failure)
 * where the section changed after it was read (onepkg.c, w_emit_put, has the
 * layout and the reasons). */

/* The Put Changes request saving the edits of the section read from
 * the cobalt answer file, in out (allocated as one_pkg_append's image is);
 * edits, rnd, the returns and the failures as for one_pkg_append, the
 * answer's envelope as one_pkg_read_cobalt reads it, and ONE_E_UNSUPPORTED
 * also for an answer whose storage manifest is not a section's. */
unsigned int one_pkg_put_changes(unsigned int zone, const struct dsc64$descriptor *file,
                                 const struct dsc$descriptor_a *edits, one_rand_fn rnd,
                                 struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* What the host answered to that request: ONE_S_OK if it holds the one Put
 * Changes Response asked for (the change is applied); ONE_E_COHERENCY for
 * Cell Error 12 (the section changed after it was read - read it again and
 * redo the edits); ONE_E_REJECTED for any other error the host reports; and
 * ONE_E_CORRUPT for an answer that cannot be read. On an error, *why names
 * its kind and *code holds its code (0 if none). Allocates nothing. */
unsigned int one_cobalt_put_result(const struct dsc64$descriptor *file, uint32_t *code,
                                   const struct dsc$descriptor **why);

/* ---- a new section through cobalt ----------------------------------------------
 *
 * A notebook gets a section as a new file in its folder, made through cobalt
 * (MS-WOPI's ExecuteCellStorageRelativeRequest): a Put Changes that carries
 * the new file's whole storage - the header cell ([MS-ONESTORE] 2.7.2) and
 * a root object space holding a jcidSectionNode and a jcidSectionMetaData,
 * with no page ([MS-ONE] 2.1.14, 2.2.48: a section has no page series by
 * default). No expected storage index, and flag A (Imply Null Expected if
 * No Mapping): a file already there under the name is not overwritten - the
 * host answers coherency failure (onepkg.c has the layout and the reasons).
 * The answer is read by one_cobalt_put_result. */

/* The request making a new section whose file name (with its extension, in
 * UTF-16LE, without a terminating null) is name, made at the FILETIME
 * created, of colour colour (a COLORREF, 0x00BBGGRR), its GUIDs from rnd;
 * in out, allocated from zone (dsc64_free1(out, zone)). ONE_S_OK;
 * ONE_E_BADARG (no name, a name of an odd number of bytes, no random bytes);
 * ONE_E_NOMEM. */
unsigned int one_pkg_new_section(unsigned int zone, one_rand_fn rnd, const struct dsc64$descriptor *name,
                                 uint64_t created, uint32_t colour, struct dsc64$descriptor *out,
                                 const struct dsc$descriptor **why);

/* ---- a new page through cobalt ------------------------------------------------
 *
 * A section gets a page as OneNote Online's "+ Page" adds one: a Put Changes
 * on the section's file, built on the section as the host's Query Changes
 * answer gives it, with that answer's storage index as the expected one - a
 * section changed meanwhile is refused (coherency failure) and read again,
 * as a save is. It adds a page object space - page manifest, page
 * metadata, page node, title node with its outline, paragraph, text and
 * style - and, in a new revision of the section's root object space, a page
 * series for it at the end of the section node's list, and the page's
 * metadata as the section lists it (onepkg.c has the layout and the
 * reasons). The answer is read by one_cobalt_put_result. */

/* The request adding a page at the end of the section read from the cobalt
 * answer file: its title is title (UTF-16LE, without a terminating null, at
 * most 255 code units, may be empty), the user who adds it author (as for
 * one_pkg_put_outline: the title's author, as OneNote records it), it was
 * made at the FILETIME created, its GUIDs come from rnd; in out, allocated
 * from zone (dsc64_free1(out, zone)). ONE_S_OK; ONE_E_BADARG (no answer, a
 * title or an author's name of an odd number of bytes or too long, no random
 * bytes); ONE_E_CORRUPT (an answer that cannot be read as a section: no root
 * object space, no section node); ONE_E_UNSUPPORTED (a section node whose
 * property set this writer cannot extend); ONE_E_NOMEM. */
unsigned int one_pkg_new_page(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                              const struct dsc64$descriptor *title, const struct dsc64$descriptor *author,
                              uint64_t created, struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* ---- changes to a page through cobalt ------------------------------------------
 *
 * What the editing view changes on a page, as OneNote makes such changes: a
 * Put Changes on the section's file, built on the section as the host's
 * Query Changes answer gives it, with that answer's storage index as the
 * expected one - a section changed meanwhile is refused (coherency failure)
 * and read again, as a save is. Each adds a new revision of the page's object
 * space with the node it changes declared again and the new objects
 * (onepkg.c, "changes to a page", has the layouts and the reasons):
 *
 *   a new outline       text typed on an empty place of the page, or dropped
 *                       onto it: the page node with one more child, the
 *                       outline, its paragraphs and what they need;
 *   a rewritten outline its paragraphs as the editor has them now - their
 *                       text, the formatting of its runs, their style, list
 *                       and level: the outline with new children; paragraphs
 *                       the editor did not change keep their content as it is;
 *   a new picture       a picture dropped onto the page or inserted: as
 *                       OneNote inserts one, a paragraph of an outline - a
 *                       new one, or the outline the caret is in - whose
 *                       content is the picture with its file data;
 *   something removed   an outline or a picture taken off the page: the page
 *                       node without it.
 *
 * The answer to each is read by one_cobalt_put_result. */

/* the formatting of a run of text (one_fmt.flags). OneNote writes a
 * hyperlink in one of two forms (of the 46141 texts of the sections seen
 * 1427 have the first, 1165 the second, 9 of them both):
 *   a text that leads elsewhere: a run of hidden text that is the link's
 *     field code - U+FDDF, then HYPERLINK "<address>" ([MS-ONE] Hidden,
 *     Hyperlink, HyperlinkProtected true) -, then the runs of the text the
 *     link shows (Hyperlink and HyperlinkProtected true): ONE_FMT_HIDDEN |
 *     ONE_FMT_LINK, then ONE_FMT_LINK;
 *   an address typed as text, which OneNote makes a link of by itself: the
 *     address alone, no field code (Hyperlink true, HyperlinkProtected
 *     false): ONE_FMT_LINK | ONE_FMT_ADDRESS.
 * Hidden text is only ever a field code here (spec_link_ok; onehtml.c,
 * text_simple). */
#define ONE_FMT_BOLD      0x01u
#define ONE_FMT_ITALIC    0x02u
#define ONE_FMT_UNDERLINE 0x04u
#define ONE_FMT_STRIKE    0x08u
#define ONE_FMT_SUPER     0x10u
#define ONE_FMT_SUB       0x20u
#define ONE_FMT_HIDDEN    0x40u
#define ONE_FMT_LINK      0x80u
#define ONE_FMT_ADDRESS   0x100u
#define ONE_FMT_ALL       0x1FFu
#define ONE_FMT_FONT_MAX  32u          /* bytes of a font's name, at most     */
#define ONE_FMT_COLOUR_NONE 0xFFFFFFFFu  /* colour: the style's; highlight: none */

/* How a run of text looks where it differs from its paragraph's style: the
 * flags set (ONE_FMT_*), a colour and a highlight (COLORREF, 0x00BBGGRR, or
 * ONE_FMT_COLOUR_NONE), a size in half-points (0: the style's) and a font's
 * name in ASCII, padded with zeros (empty: the style's). Plain numbers and
 * bytes - no descriptor: an array of them is passed in one_outline_spec, as
 * an array descriptor. */
typedef struct {
    uint32_t flags;
    uint32_t colour;
    uint32_t highlight;
    uint32_t size2;
    uint8_t  font[ONE_FMT_FONT_MAX];
} one_fmt;

/* A run of a paragraph's text: where it ends, in UTF-16 code units from the
 * paragraph's start, and its formatting (an index into the spec's fmts). */
typedef struct {
    uint32_t end;
    uint32_t fmt;
} one_run;

/* the paragraph styles OneNote offers (one_para.style), in the order of its
 * style gallery: Normal, Heading 1 to 6, Page Title, Citation, Quote, Code */
enum {
    ONE_STYLE_P = 0, ONE_STYLE_H1, ONE_STYLE_H2, ONE_STYLE_H3, ONE_STYLE_H4, ONE_STYLE_H5, ONE_STYLE_H6,
    ONE_STYLE_TITLE, ONE_STYLE_CITE, ONE_STYLE_QUOTE, ONE_STYLE_CODE, ONE_STYLE_COUNT
};
/* a paragraph's list (one_para.list) */
enum { ONE_LIST_NONE = 0, ONE_LIST_BULLET, ONE_LIST_NUMBER };
/* a paragraph's alignment (one_para.align), in [MS-ONE]'s own numbers
 * (ParagraphAlignment): at the outline's left edge, in its middle, at its
 * right edge */
enum { ONE_ALIGN_LEFT = 0, ONE_ALIGN_CENTRE, ONE_ALIGN_RIGHT };
/* the room around a paragraph's lines (one_para.space, one_node.para_space),
 * each a float of half-inches in [MS-ONE]: before the paragraph, after it
 * (ParagraphSpaceBefore, ParagraphSpaceAfter - of two paragraphs that follow
 * each other OneNote shows the larger of the first one's "after" and the
 * second one's "before", not their sum), and the height of a line, which
 * the file calls ParagraphLineSpacingExact and OneNote's dialog "Line
 * spacing at least" */
enum { ONE_SPACE_BEFORE = 0, ONE_SPACE_AFTER, ONE_SPACE_LINE, ONE_SPACE_COUNT };
/* such a float is taken as a length if its bits are at most these: 100
 * half-inches. Read as an unsigned number, the bits of a float that is not
 * negative and no NaN are in the order of the floats, so one comparison
 * refuses a negative one (its sign bit makes it larger), an infinity, a NaN
 * and anything beyond every page. */
#define ONE_SPACE_MAX_BITS 0x42C80000u
#define ONE_LEVEL_MAX 9u     /* how deep paragraphs nest in an outline       */

/* One paragraph of an outline as the editor has it: its level (1 at the
 * outline's edge, one more for each step in, at most ONE_LEVEL_MAX; a
 * paragraph may stand several levels below the one before it, as in
 * OneNote), style and list; either its
 * content kept (keep set: content is the identity of the paragraph's
 * content as the section holds it - a text, a picture, a table - left as it
 * is) or its text - text_len bytes of UTF-16LE at text_at in the spec's
 * text, without a terminating null - and its runs, nruns of the spec's runs
 * from run_at on (none for an empty paragraph; one for text of one look).
 * element is the identity of the paragraph's element in the outline as the
 * section holds it now - for a kept paragraph, and for one whose text the
 * editor changed - or null for a paragraph that is new: who wrote the
 * paragraph first and when ([MS-ONE] AuthorOriginal, CreationTimeStamp)
 * is taken from it, and for a kept one also who changed it last and when
 * (AuthorMostRecent, LastModifiedTime). */
typedef struct {
    uint32_t  level;
    uint32_t  style;
    uint32_t  list;
    uint32_t  keep;
    one_xguid content;
    one_xguid element;
    uint64_t  text_at, text_len;
    uint32_t  run_at, nruns;
    /* A table ([MS-ONE] 2.2: jcidTableNode, jcidTableRowNode,
     * jcidTableCellNode), from 1.0.1500. A paragraph whose content is a new
     * table has rows set (1 to ONE_TABLE_ROWS_MAX) and cols (1 to
     * ONE_TABLE_COLS_MAX), its borders shown or not (borders 1 or 0) and
     * each column's width at width_at in the spec's widths (half-inches,
     * ONE_TABLE_WIDTH_MIN to OL_WIDTH_MAX); its text is empty. The paragraphs
     * of its cells follow it at once, cell by cell, row by row: each with
     * in_table the table's paragraph's place in paras plus 1 and cell the
     * cell's number from 0 (row times cols plus column), every cell with
     * one paragraph at least - their levels are the
     * cell's own, as an outline's are. A cell's paragraph is text or a
     * picture, new, changed or kept, never a table. 0 in all of these: a
     * paragraph of the outline itself, or a kept table (keep, its content
     * the table's identity). */
    uint32_t  rows, cols, borders, width_at;
    uint32_t  in_table, cell;
    /* A new picture (from 1.0.1510): pic 1, the paragraph's content the
     * spec's picture (its file, web version and extension: one_outline_spec),
     * shown pic_w by pic_h, of the size nat_w by nat_h (half-inches, each
     * PIC_SIZE_MIN to PIC_SIZE_MAX: 0.1 to 1000); no text. At most one such
     * paragraph a spec - in the outline or in a new table's cell. */
    uint32_t  pic;
    float     pic_w, pic_h, nat_w, nat_h;
    /* The alignment of a paragraph's new text (from 1.0.1610), ONE_ALIGN_*;
     * ONE_ALIGN_LEFT for any other paragraph: a kept content keeps its own. */
    uint32_t  align;
    /* The note tags of a paragraph's new text or new table (from 1.0.1620):
     * ntags of the spec's tags from tag_at on, at most ONE_TAGS_MAX; none
     * for any other paragraph: a kept content keeps its own. */
    uint32_t  tag_at, ntags;
    /* The room around the lines of a paragraph's new text (from 1.0.1670):
     * space_before, space_after and space_line hold the 32 bits of each
     * float where its bit of has_space is set (1 << ONE_SPACE_BEFORE, ...),
     * each at most ONE_SPACE_MAX_BITS - the paragraph that was rewritten
     * had them, and the new text has them again. None (has_space 0) for
     * any other paragraph: a kept content keeps its own. */
    uint32_t  has_space;
    uint32_t  space_before, space_after, space_line;
} one_para;

/* A note tag ([MS-ONE]: NoteTagStates of the text it is on, which reference
 * a jcidNoteTagSharedDefinitionContainer). Its definition - what every
 * paragraph with the tag shares - as a spec names it: known 1, one that the
 * page has, by its identity key; known 0, by what it is - its label
 * (label_len bytes of UTF-16LE at label_at in the spec's text, 2 to
 * ONE_TAG_LABEL_MAX), its shape (NoteTagShape: 0 none, to ONE_TAG_SHAPE_MAX),
 * its number among the user's tags (ActionItemType, at most
 * ONE_TAG_TYPE_MAX) and the colour it marks the paragraph's text with
 * (COLORREF, or ONE_FMT_COLOUR_NONE). The writer takes a definition of that
 * label, shape and colour that the page has, and adds one where it has
 * none. */
#define ONE_TAGS_MAX       9u    /* tags of one paragraph ([MS-ONE] NoteTagStates) */
#define ONE_TAGDEFS_MAX    32u   /* definitions one request names, at most         */
#define ONE_TAG_LABEL_MAX  510u  /* bytes of a label, at most: 255 code units      */
#define ONE_TAG_SHAPE_MAX  143u
#define ONE_TAG_TYPE_MAX   99u
typedef struct {
    uint32_t  known;
    one_xguid key;
    uint32_t  shape, type, highlight;
    uint64_t  label_at, label_len;
} one_tagdef;

/* One tag of a paragraph: its definition (an index into the spec's
 * tagdefs); whether it is done (1: a check box ticked; every tag that is no
 * check box says 1 too, as OneNote writes one); when it was put there and
 * when it was done, each a Time32 (seconds since 1980-01-01 UTC), 0 for the
 * time of the request - completed is not used where done is 0. */
typedef struct {
    uint32_t def;
    uint32_t done;
    uint32_t created, completed;
} one_tag_ref;

/* a new table, at most (one_para): one request numbers 256 objects in all,
 * and each cell is a cell object and at least an element and a text */
#define ONE_TABLE_ROWS_MAX  32u
#define ONE_TABLE_COLS_MAX  16u
#define ONE_TABLE_WIDTH_MIN 0.25f    /* half-inches: a column's width, at least */

/* bytes of an author's name, at most: 255 UTF-16 code units (one_pkg_put_outline) */
#define ONE_AUTHOR_MAX 510u

/* An outline as the editor has it: its paragraphs in order, their text one
 * after another, their runs, the formats the runs name, the widths of its
 * new tables' columns, its paragraphs' tags and their definitions. It holds descriptors, so it is a control block
 * (dsc.h, "control blocks"); the arrays are array descriptors of the
 * caller's memory, each as long as what it holds (arr_head of a larger
 * table), read by index through them. */
typedef struct {
    blk_head  blk;                /* block id, length (dsc.h, "control blocks") */
    struct dsc64$descriptor text; /* the paragraphs' UTF-16LE text             */
    struct dsc$descriptor_a paras;  /* one_para elements                      */
    struct dsc$descriptor_a runs;   /* one_run elements                       */
    struct dsc$descriptor_a fmts;   /* one_fmt elements                       */
    struct dsc$descriptor_a widths; /* float elements: columns, half-inches   */
    struct dsc$descriptor_a tagdefs; /* one_tagdef elements                   */
    struct dsc$descriptor_a tags;   /* one_tag_ref elements                   */
    struct dsc64$descriptor pic;    /* the new picture's file (one_para.pic):
                                     * a PNG or JPEG; empty for none          */
    struct dsc64$descriptor web;    /* its web version, for a picture of more
                                     * than 1024 pixels ([MS-ONE] 2.2.24);
                                     * empty for none                        */
    struct dsc$descriptor   ext;    /* the file's extension: ".png", ".jpg"  */
} one_outline_spec;
#define one_outline_spec_BID BLK$K_ONE_OUTLINE_SPEC

/* The request putting the outline spec on the page whose object space is
 * space and whose page node is page (their identities as the reader handed
 * them on: one_pkg_sink.space, one_pkg_object.key), in the section read
 * from the cobalt answer file. outline NULL: a new outline at x, y from the
 * page's corner, growing to width before its text wraps (half-inch
 * increments, as [MS-ONE] keeps them: at most 1000 from the corner, 1 to 100
 * wide). outline the identity of an outline of the page: that outline with
 * the spec's paragraphs in place of its own (x, y and width are not used).
 * At most 200 paragraphs (a table's cells' counted), each at most 8000 code
 * units in at most 64 runs, at most 48 formats; a kept content must be one
 * of the outline's own (the caller has checked that in the section the
 * request is built on). A new table is written as OneNote for Windows
 * writes one (onepkg.c, "tables"): its paragraph's element holds the table,
 * the table its rows, a row its cells, a cell the elements of its
 * paragraphs. author
 * is the name of the user who makes the change (UTF-16LE without a
 * terminating null, at most ONE_AUTHOR_MAX bytes; empty: not known), whom
 * OneNote shows beside each paragraph the change writes or changes, as it
 * does for its own users. made, where not NULL, gets for each paragraph the
 * identity of its content after the change - a kept one's own, a new text's
 * - so that an editor can keep it next time: a table of one_xguid with at
 * least as many elements as the spec has paragraphs (another table is a
 * program error, which stops the process with a report). Made at the
 * FILETIME created, GUIDs from rnd;
 * in out, allocated from zone (dsc64_free1(out, zone)). ONE_S_OK;
 * ONE_E_BADARG (no answer, a place or width out of bounds, a spec that
 * breaks the rules above, an author's name too long or of an odd number of
 * bytes, more new parts than one request numbers, no random bytes); ONE_E_CORRUPT (an answer that cannot
 * be read); ONE_E_GONE (the page or the outline is not in its space's
 * current revision); ONE_E_UNSUPPORTED (a node whose property set this
 * writer cannot extend); ONE_E_NOMEM. */
unsigned int one_pkg_put_outline(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, const one_xguid *outline,
                                 float x, float y, float width, const one_outline_spec *spec,
                                 const struct dsc64$descriptor *author, uint64_t created,
                                 const struct dsc$descriptor_a *made, struct dsc64$descriptor *out,
                                 const struct dsc$descriptor **why);

/* one_pkg_put_outline for a new outline of plain text: text UTF-16LE without
 * a terminating null, its paragraphs separated by a line feed (U+000A), each
 * in the style Normal - at most 200 paragraphs of at most 8000 code units;
 * author as there. */
unsigned int one_pkg_new_outline(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, float x, float y, float width,
                                 const struct dsc64$descriptor *text, const struct dsc64$descriptor *author,
                                 uint64_t created, struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* The request putting a picture on the page (space, page as above) as
 * OneNote inserts one (from 1.0.1510): a new outline at x, y, as wide as
 * the picture, whose one paragraph is the picture - written by author, as
 * for one_pkg_put_outline, so that OneNote shows who put it there -,
 * shown w wide and h high, its own size nat_w by nat_h (half-inch
 * increments: at most 1000 from the corner, each size 0.1 to 1000): its
 * file pic, a PNG or JPEG (ext ".png" or ".jpg"), and - for a picture wider
 * or higher than 1024 pixels, which [MS-ONE] 2.2.24 asks a web version of -
 * web, that version (an empty descriptor: none). Made at created, GUIDs
 * from rnd; in out, from zone. ONE_S_OK; ONE_E_BADARG (no answer, a place or
 * size out of bounds, an empty picture, an extension that is neither,
 * an author's name as one_pkg_put_outline refuses it, no random bytes);
 * ONE_E_CORRUPT; ONE_E_GONE (the page is not there); ONE_E_UNSUPPORTED;
 * ONE_E_NOMEM. */
unsigned int one_pkg_new_picture(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, float x, float y, float w,
                                 float h, float nat_w, float nat_h, const struct dsc64$descriptor *pic,
                                 const struct dsc$descriptor *ext, const struct dsc64$descriptor *web,
                                 const struct dsc64$descriptor *author, uint64_t created,
                                 struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* The request that takes a page out of a page series that names several
 * pages (from 1.0.1730: Delete of the page list's menu for a subpage and
 * for a page that has subpages), in the section read from the cobalt answer
 * file: the page whose object space is space. A subpage goes out of its
 * series, which is declared anew without it and without the copies of its
 * metadata. A page with subpages goes, and the pages after it - which keep
 * their levels - go to the series before it, as subpages of the page before:
 * that series is declared anew with them, and the section lists the page's
 * series no more. No other page's level is changed, so what would leave a
 * page two levels below the page before it is refused, and so is the
 * section's first page where it has subpages. The page's object space
 * stays in the file, and nothing lists it. A page that is alone in its
 * series is not this one's: its series goes off the section node
 * (one_pkg_remove on that node). now: a FILETIME, the time of the change.
 * ONE_S_OK; ONE_E_BADARG; ONE_E_GONE (no series the section lists names the
 * page); ONE_E_UNSUPPORTED (the page is alone in its series, it does not
 * stand in the series where a page of its level stands, the page after it
 * would be two levels below the page before it, the section's first page
 * has subpages, the page's metadata does not say its GUID, another page of
 * the series has that GUID, or a series is not one this writer declares
 * anew); ONE_E_CORRUPT; ONE_E_NOMEM. */
unsigned int one_pkg_page_out(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                              const one_xguid *space, uint64_t now, struct dsc64$descriptor *out,
                              const struct dsc$descriptor **why);

/* The request that makes a page of the section read from the cobalt answer
 * file a level deeper (deeper not 0: Increase Indent of the page list's
 * menu) or a level less deep (Decrease Indent), from 1.0.1720: the page
 * whose object space is space. A page of level 1 becomes a subpage of the
 * page before it, level 2 - its page series goes into the series before -;
 * a subpage of level 2 becomes level 3, or a page of its own, which then
 * heads a new series with the pages that follow it; one of level 3 becomes
 * level 2. Only the page named changes its level. The level is written
 * wherever a section keeps it: in the page's own metadata and in every
 * copy of it the page's series lists (a series can list several), in one
 * request. now: a FILETIME, the time of the change - of a series that is
 * new; one declared again keeps the time it was made, and has now as its
 * LastModifiedTime where it has one. No change leaves a page more than one
 * level below the page before it. ONE_S_OK; ONE_E_BADARG; ONE_E_GONE (no
 * series the section lists names the page); ONE_E_UNSUPPORTED (the page is
 * at the end of the levels already, it does not stand in its series where
 * a page of its level stands - the section's first page cannot become a
 * subpage -, it or the page after it would be two levels below the page
 * before, the section does not keep the level where this writes it, or
 * another page of the series has the page's GUID, by which its copies are
 * found);
 * ONE_E_CORRUPT; ONE_E_NOMEM. */
unsigned int one_pkg_page_level(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                const one_xguid *space, int deeper, uint64_t now, struct dsc64$descriptor *out,
                                const struct dsc$descriptor **why);

/* The request that takes a version off the history of a page of the
 * section read from the cobalt answer file (from 1.0.1710: Delete on a
 * version's bar): proxy, the version's proxy, off the list of root, the
 * history's root, in the cell of the context hctx of the page's object
 * space space - the four as the model names them (onemodel.h,
 * one_doc_version_ids). The page itself, in its space's cell of the default
 * context, is not touched. The proxy and the version's own cell stay in
 * the section, listed by nothing, as they do in the sections SharePoint
 * keeps (of 2498 versions' cells seen, 313 are listed by no history any
 * more); a history left without a version has a root without the list, as
 * those sections have it. ONE_S_OK; ONE_E_BADARG; ONE_E_GONE (the history
 * does not list the version any more, or the page has no history);
 * ONE_E_CORRUPT; ONE_E_UNSUPPORTED (a root this writer cannot rewrite);
 * ONE_E_NOMEM. */
unsigned int one_pkg_remove_version(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                    const one_xguid *space, const one_xguid *hctx, const one_xguid *root,
                                    const one_xguid *proxy, struct dsc64$descriptor *out,
                                    const struct dsc$descriptor **why);

/* The request that adds to the section read from the cobalt answer file a
 * page with the content of a page of source - a cobalt answer or a packaged
 * section, the same section or another (from 1.0.1700: Move/copy of the
 * page list's menu): the page whose object space is space and whose page
 * node is page (one_doc_page_ids, of source). The new page is the section's
 * last, a page of its own (not a subpage), with title as its cached title
 * (UTF-16LE, at most 255 characters) and without the source page's
 * versions; with keep it has the NotebookManagementEntityGuid of the source
 * page - for a page that is moved and then taken out of its section -, else
 * a new one. created: a FILETIME, the page's place in time among the
 * section's. ONE_S_OK; ONE_E_BADARG; ONE_E_CORRUPT (either section cannot be
 * read); ONE_E_GONE (the page is not in source); ONE_E_UNSUPPORTED (a page
 * of more than 262144 objects, or one that references an object space);
 * ONE_E_NOMEM. */
unsigned int one_pkg_copy_page(unsigned int zone, const struct dsc64$descriptor *file,
                               const struct dsc64$descriptor *source, one_rand_fn rnd, const one_xguid *space,
                               const one_xguid *page, const struct dsc64$descriptor *title, int keep, uint64_t created,
                               struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* The request taking child - an outline or a picture of the page (space,
 * page as above) - off the page. ONE_S_OK; ONE_E_BADARG; ONE_E_CORRUPT;
 * ONE_E_GONE (the page is not there, or child is not on it);
 * ONE_E_UNSUPPORTED; ONE_E_NOMEM. */
unsigned int one_pkg_remove(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                            const one_xguid *space, const one_xguid *page, const one_xguid *child,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* The request moving child - an outline or a picture on a page, a node of
 * the page's object space (space as above) - to x, y half-inches from the
 * page's corner: the child's node declared again with OffsetFromParentHoriz
 * and OffsetFromParentVert set to those, every other byte of it as it was.
 * The caller makes sure child is one of the page's (the model, as for a
 * rewritten outline). ONE_S_OK; ONE_E_BADARG (no answer, a place off the
 * page, no random bytes); ONE_E_CORRUPT; ONE_E_GONE (child is not in the
 * space's current revision); ONE_E_UNSUPPORTED (a node whose place is not
 * two 32-bit floats); ONE_E_NOMEM. */
unsigned int one_pkg_move(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                          const one_xguid *space, const one_xguid *child, float x, float y,
                          struct dsc64$descriptor *out, const struct dsc$descriptor **why);

/* ---- ink on a page, through cobalt -----------------------------------------
 *
 * What the editing view draws, erases and moves on a page (web/onenote.js,
 * the Draw tab), as OneNote for Windows writes ink (onepkg.c, "ink on a
 * page", has the objects): each stroke in an ink container of its own on
 * the page, at the page's corner - its points are on the page -, holding
 * an ink data object that lists the one stroke, which references its pen.
 * A stroke erased, cut by an eraser or moved is its container taken off
 * the page and, where anything of it is left, that put on again as new
 * strokes - so one request draws, erases and moves alike: the containers
 * it takes away and the strokes it adds, in one revision of the page.
 *
 * A pen (one_pen): its colour, a COLORREF (0x00BBGGRR); the size of its
 * tip in HIMETRIC (0.01 mm), width and height; its tip, 0 round (a pen) or
 * 1 a rectangle (a highlighter); its transparency, 0 opaque to 255; and
 * how it is laid on the page, ONE_ROP_COPY or ONE_ROP_MASK (a highlighter:
 * the colours under it shine through, onemodel.h, one_stroke). Plain
 * numbers: a table of them is passed as an array descriptor. */
#define ONE_ROP_COPY 0u          /* a pen: its colour over what is there      */
#define ONE_ROP_MASK 9u          /* a highlighter: [MS-ONE] keeps the raster
                                  * operation MaskPen (R2_MASKPEN, 9)          */
#define ONE_INK_STROKES_MAX 48u  /* strokes one request adds, at most         */
#define ONE_INK_PENS_MAX    16u  /* pens one request makes, at most           */
#define ONE_INK_DROPS_MAX   256u /* containers one request takes away, at most */
#define ONE_INK_POINTS_MAX  2000u    /* points of one stroke, at most         */
#define ONE_INK_COORD_MAX   1270000  /* HIMETRIC from the page's corner, at
                                      * most: 1000 half-inches, as far as a
                                      * page's outline may stand              */
#define ONE_PEN_SIZE_MIN    1.0f     /* HIMETRIC: a tip's sides, at least ... */
#define ONE_PEN_SIZE_MAX    5000.0f  /* ... and at most (5 cm)                */
typedef struct {
    uint32_t colour;
    float    width, height;
    uint32_t tip;
    uint32_t transparency;
    uint32_t rop;
} one_pen;

/* One stroke: the index of its pen among the spec's pens; its points,
 * npoints of them, as pairs of the spec's points from point_at on (x, then
 * y, of the first point at point_at and point_at + 1), each in HIMETRIC
 * from the page's corner. Plain numbers. */
typedef struct {
    uint32_t pen;
    uint32_t point_at;
    uint32_t npoints;
} one_ink_stroke;

/* What one request does with a page's ink: the containers it takes away
 * (drop, one_xguid: ink containers of the page, each named once), the pens
 * the new strokes use (pens, one_pen), the new strokes (strokes,
 * one_ink_stroke) and their points (points, int32_t). It holds
 * descriptors, so it is a control block (dsc.h, "control blocks"); each
 * array a view of the caller's table, as long as what it holds. */
typedef struct {
    blk_head  blk;                    /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor_a drop;     /* one_xguid elements                    */
    struct dsc$descriptor_a pens;     /* one_pen elements                      */
    struct dsc$descriptor_a strokes;  /* one_ink_stroke elements               */
    struct dsc$descriptor_a points;   /* int32_t elements                      */
} one_ink_spec;
#define one_ink_spec_BID BLK$K_ONE_INK_SPEC

/* The request doing spec on the page (space, page as for an outline), in
 * the section read from the cobalt answer file: every container spec drops
 * taken off the page, every stroke put on it in a container of its own,
 * after what the page has. made, where not NULL, gets the identity of each
 * new container, in the order of the strokes - a table of one_xguid with at
 * least as many elements as the spec has strokes (another table is a
 * program error, which stops the process with a report). Made at the
 * FILETIME created (not used yet: OneNote keeps no time on ink), GUIDs from
 * rnd; in out, allocated from zone (dsc64_free1(out, zone)). ONE_S_OK;
 * ONE_E_BADARG (no answer, nothing to do, more than the limits above, a
 * container named twice, a stroke with no point, a point off the page, a
 * pen that is no pen of the spec or whose values are out of bounds, a path
 * too long for its object, no random bytes); ONE_E_CORRUPT (an answer that
 * cannot be read); ONE_E_GONE (the page, or a container to take away, is
 * not in its space's current revision); ONE_E_UNSUPPORTED (a page node
 * whose property set this writer cannot change); ONE_E_NOMEM. */
unsigned int one_pkg_ink(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                         const one_xguid *space, const one_xguid *page, const one_ink_spec *spec, uint64_t created,
                         const struct dsc$descriptor_a *made, struct dsc64$descriptor *out,
                         const struct dsc$descriptor **why);

/* The request writing the files of the picture pic - an image node of the
 * page's space, wherever it is on the page - anew, from the bytes the
 * section holds, as OneNote for Windows finds them (onepkg.c, "changes to a
 * page": the BLOB named by the file's GUID, the extension with its null):
 * the repair of a picture written by this server from 1.0.1220 to 1.0.1540
 * (onemodel.h, image_lost), which OneNote shows as a red cross. The picture
 * itself - its place, its size, its time and who put it there - stays as it
 * is. GUIDs from rnd; in out, allocated from zone. ONE_S_OK; ONE_E_BADARG;
 * ONE_E_CORRUPT; ONE_E_GONE (pic is not in the space's current revision);
 * ONE_E_UNSUPPORTED (it references something other than one file or two,
 * or their bytes are not in the section); ONE_E_NOMEM. */
unsigned int one_pkg_refile(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                            const one_xguid *space, const one_xguid *pic, struct dsc64$descriptor *out,
                            const struct dsc$descriptor **why);

/* ---- the order of what lies on a page: Arrange ------------------------------
 *
 * What lies on a page lies in the order of the page's children, each on
 * top of those before it ([MS-ONE] 2.1.12); OneNote's Arrange moves what is
 * chosen in that order (onepkg.c, kids_order): */
#define ONE_ARRANGE_FRONT    0u  /* Bring to Front: after all the others      */
#define ONE_ARRANGE_FORWARD  1u  /* Bring Forward: past the next one          */
#define ONE_ARRANGE_BACKWARD 2u  /* Send Backward: before the one before      */
#define ONE_ARRANGE_BACK     3u  /* Send to Back: before all the others       */

/* The request moving children (one_xguid: outlines, pictures, ink
 * containers of the page, at most ONE_INK_DROPS_MAX, none twice) in the
 * order of the page's children as how says (ONE_ARRANGE_*), on the page
 * (space, page as for an outline) of the section read from the cobalt
 * answer file. GUIDs from rnd; in out, allocated from zone. ONE_S_OK;
 * ONE_E_BADARG; ONE_E_CORRUPT; ONE_E_GONE (the page, or one named, is not
 * in its space's current revision); ONE_E_UNSUPPORTED; ONE_E_NOMEM. */
unsigned int one_pkg_arrange(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                             const one_xguid *space, const one_xguid *page, const struct dsc$descriptor_a *children,
                             unsigned int how, struct dsc64$descriptor *out, const struct dsc$descriptor **why);

#endif /* WOPI_ONEPKG_H */
