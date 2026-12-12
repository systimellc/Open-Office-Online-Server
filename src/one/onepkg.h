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
 * declares it. The pointers live until the callback returns. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    one_xguid        key;    /* the object's identity                        */
    uint32_t         jcid;   /* its JCID ([MS-ONESTORE] 2.6.14)              */
    one_fcr          pset;   /* its ObjectSpaceObjectPropSet in the image    */
    const one_xguid *refs;   /* the objects it references, in the order of
                              * its OIDs stream; null entries left out        */
    size_t           nrefs;
    const one_xguid *spaces; /* the object spaces it references (its Cell
                              * ID array, the space of each - a page series
                              * names its pages so), in their order; entries
                              * that name no space left out                 */
    size_t           nspaces;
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
 * caller"). */
typedef struct {
    int (*space)(void *user, const one_xguid *osid);
    int (*object)(void *user, const one_pkg_object *obj);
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
 * nedits edits saved: one new revision per object space they name, all in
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
                            const one_pkg_edit *edits, size_t nedits, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why);

#endif /* WOPI_ONEPKG_H */
