/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onestore.h - reader for the OneNote revision-store container ([MS-ONESTORE]).
 *
 * Why this layer exists on its own. A .one (or .onetoc2) file is two formats
 * stacked: an OUTER container - the "revision store" - that chops the file
 * into chunks and threads them into lists ([MS-ONESTORE]), and an INNER
 * object model - pages, outlines, rich text - encoded in the property sets
 * those chunks hold ([MS-ONE]). The two are specified separately and change
 * independently, so we read them in two layers. This file is the outer one:
 * it turns the byte image into a walk over FileNodes and the objects they
 * declare, and knows nothing about what a page or a paragraph is. onemodel.*
 * (the [MS-ONE] layer) sits on top and gives meaning to the property sets
 * this layer hands it.
 *
 * Why clean-room from the spec. There is no open-source library we can take
 * for this (the one commercial engine, Aspose.Note, is closed and its API
 * docs are only a blueprint), so every byte here is written from Microsoft's
 * Open Specifications [MS-ONESTORE]/[MS-ONE] (Open Specification Promise),
 * with the MPL-2.0 Rust projects (onenote.rs, one2html) consulted only where
 * the spec is thin. That keeps the result free software, and it is why the
 * read side was built so a write side could grow on it: the structures
 * parsed here are the ones the revision writer (onerev.*) emits, and the
 * constants and the node decoder it needs are exported from this header.
 *
 * Why it never allocates and never trusts a length. The input is a document
 * supplied by a WOPI host - hostile until proven otherwise - and this code is
 * meant to run inside the same sandboxed worker as LibreOffice (one process,
 * low integrity, killed on timeout). So the reader works entirely over the
 * caller's read-only byte image: it holds offsets into it, copies nothing,
 * allocates nothing, and bounds-checks every field against the image length
 * before it reads. A corrupt or crafted file makes a walk stop with an error,
 * never an out-of-bounds read. All multi-byte integers are little-endian and
 * every structure is byte-aligned ([MS-ONESTORE] 2.1).
 */
#ifndef WOPI_ONESTORE_H
#define WOPI_ONESTORE_H

#include <stddef.h>
#include <stdint.h>
#include "dsc.h"     /* descriptors: reasons (ONE_WHY) are strings like any other */
#include "dscacc.h"  /* every read of the image through its descriptor */
#include "wopiblk.h"   /* the server's control block ids */

/* A file chunk reference ([MS-ONESTORE] 2.2.4), normalised to 64-bit. The
 * on-disk forms differ in width and may be "compressed" (stored >> 3); the
 * reader widens them all to this so the rest of the code need not care which
 * form a given FileNode used. stp is the byte offset of the chunk, cb its
 * length. Two offsets are sentinels, never real locations:
 *   - fcrZero: stp == 0 and cb == 0  -> "there is nothing here";
 *   - fcrNil:  stp is all ones        -> "end of a chain / not present".
 * one_fcr_is_real() rejects both, plus anything that runs past the image. */
typedef struct {
    uint64_t stp;      /* start, in bytes from the beginning of the file */
    uint64_t cb;       /* count of bytes */
} one_fcr;

/* The container, after onestore_open() has validated the header. Everything
 * is a view into the caller's image; nothing here owns memory.
 *
 * The image is kept as what it was passed as: a 64-bit descriptor (dsc.h,
 * "data past 65535 bytes" - a section file is megabytes). Every function of
 * this library takes the container, or a descriptor, and never an address
 * with a length beside it; a reader reaches the bytes through the
 * descriptor itself (file), with the accessors of dscacc.h, at offsets it
 * has checked against one_len() - no address of the image is taken out of
 * it (README, coding standard 21). */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc64$descriptor file;  /* the whole file image (a view: borrowed) */
    int            is_toc;         /* 1 for .onetoc2, 0 for a .one section   */
    uint8_t        guid_file[16];  /* Header.guidFile - this file's identity */
    one_fcr        root_list;      /* Header.fcrFileNodeListRoot (2.1.14)    */
    one_fcr        free_list;      /* Header.fcrFreeChunkList                */
    one_fcr        transact_log;   /* Header.fcrTransactionLog               */
    one_fcr        hashed_list;    /* Header.fcrHashedChunkList (optional)   */
} onestore;
#define onestore_BID BLK$K_ONESTORE

/* A decoded FileNode header ([MS-ONESTORE] 2.4.3). The 32-bit on-disk header
 * packs six fields; we unpack them so callers read fields, not bit masks.
 * base_type says whether fnd references other data:
 *   0 - no reference (fnd is inline data or empty);
 *   1 - fnd's reference points to data interpreted by this node;
 *   2 - fnd's reference points to a FileNodeListFragment (a sub-list).
 * fnd_off/fnd_len bound the fnd data that follows the 4-byte header, so a
 * caller decoding a specific FND type stays inside this node. */
typedef struct {
    uint16_t id;          /* FileNodeID (10 bits) - the FND type, ONE_FND_*  */
    uint16_t size;        /* total node size in bytes, header included       */
    uint8_t  base_type;   /* 0, 1 or 2 as above                              */
    uint8_t  stp_format;  /* width/compression of a referenced stp (2 bits)  */
    uint8_t  cb_format;   /* width/compression of a referenced cb  (2 bits)  */
    size_t   fnd_off;     /* offset in the image of the fnd data             */
    size_t   fnd_len;     /* its length (node size minus the 4-byte header)  */
} one_filenode;

/* Status of the calls that can fail for more than one reason (the model's edit
 * and save calls, the revision writer). OpenVMS convention: the low bit set
 * means success, so "if (!(st & 1))" tests for any failure. They live in this,
 * the lowest header, because both layers above (onemodel, onerev) return them
 * and neither includes the other. */
#define ONE_S_OK           1u   /* SS$_NORMAL                                  */
#define ONE_E_UNSUPPORTED  2u   /* a valid request this writer cannot save yet */
#define ONE_E_BADARG       4u   /* a null or wrong-kind argument               */
#define ONE_E_NOMEM        6u   /* the zone is exhausted                       */
#define ONE_E_CORRUPT      8u   /* the image contradicts itself; nothing written */
#define ONE_E_COHERENCY   10u   /* cobalt: the host's section changed since it was
                                 * read (cell error 12); read it again and redo */
#define ONE_E_REJECTED    12u   /* cobalt: the host refused the change, for another
                                 * reason (the reason names the error)          */
#define ONE_E_GONE        14u   /* what a change is for - a page, an outline, a
                                 * paragraph - is not in the section any more
                                 * (someone else took it away meanwhile)        */

/* Why a call failed. The reason is not copied into a buffer the caller
 * sizes: every reason is a constant string, so a call that can fail takes
 * the address of a pointer (why) and, on failure, points it at the constant
 * - a descriptor, like every string here. Nothing is allocated (the reader
 * has no zone), nothing can be truncated, and there is no buffer length to
 * get wrong. why may be NULL when the caller does not want the reason; on
 * success *why is left as it was, so set it to NULL first to tell "no
 * reason given".
 *
 * ONE_WHY reports the reason at the place of the failure. The text stays
 * where it is checked - which keeps a check and its message from drifting
 * apart - and becomes a static const $DESCRIPTOR in that block. */
#define ONE_WHY(why, text) \
    do { static const $DESCRIPTOR(one_why_text_, text); if (why) *(why) = &one_why_text_; } while (0)

/* A source of random bytes: fills the block that out describes (a view of
 * the caller's memory), all of it, and returns non-zero, or returns 0 if it
 * has none to give. The revision writer needs fresh GUIDs (a revision
 * id, an object group id, the header's guidFileVersion) and this library has
 * no operating system underneath it, so the caller hands the generator in.
 * The signature is plat_random's (plat.h), so the server passes that function
 * as it is; a test passes its own. */
typedef int (*one_rand_fn)(struct dsc$descriptor *out);

/* FileNodeListFragment geometry ([MS-ONESTORE] 2.4.1 / 2.4.2). A fragment is a
 * 16-byte header (magic, FileNodeListID, nFragmentSequence), the FileNodes,
 * optional zero padding, a 12-byte nextFragment reference and an 8-byte
 * footer. They are public because the writer (onerev.c) lays out new
 * fragments with the same numbers the reader checks - one definition, so the
 * two cannot disagree about where nextFragment sits. */
#define ONE_FRAG_MAGIC  ((uint64_t) 0xA4567AB1F5F7F4C4ull)  /* FileNodeListHeader.uintMagic */
#define ONE_FRAG_FOOTER ((uint64_t) 0x8BC215C38233BA4Bull)  /* FileNodeListFragment.footer  */
#define ONE_FRAG_HDR    16u   /* FileNodeListHeader                        */
#define ONE_FRAG_NEXT   12u   /* nextFragment (FileChunkReference64x32)    */
#define ONE_FRAG_FOOT   8u    /* footer                                    */
#define ONE_FRAG_MIN    (ONE_FRAG_HDR + ONE_FRAG_NEXT + ONE_FRAG_FOOT)  /* smallest legal fragment */

/* The FileNodeID values the reader and the writer act on ([MS-ONESTORE] 2.4.3
 * / 2.5). The list is deliberately partial: only the nodes that shape the
 * walk from the root to the objects, and the ones a new revision is built
 * from, are named here; property-level detail belongs to the [MS-ONE] layer.
 * 0x0FF (ChunkTerminatorFND) ends a fragment early. */
enum {
    ONE_FND_OBJECT_SPACE_MANIFEST_ROOT       = 0x004,
    ONE_FND_OBJECT_SPACE_MANIFEST_LIST_REF   = 0x008,
    ONE_FND_OBJECT_SPACE_MANIFEST_LIST_START = 0x00C,
    ONE_FND_REVISION_MANIFEST_LIST_REF       = 0x010,
    ONE_FND_REVISION_MANIFEST_LIST_START     = 0x014,
    ONE_FND_REVISION_MANIFEST_START_4        = 0x01B,
    ONE_FND_REVISION_MANIFEST_END            = 0x01C,
    ONE_FND_REVISION_MANIFEST_START_6        = 0x01E,
    ONE_FND_REVISION_MANIFEST_START_7        = 0x01F,
    ONE_FND_GLOBAL_ID_TABLE_START            = 0x021,   /* .onetoc2 form       */
    ONE_FND_GLOBAL_ID_TABLE_START_2          = 0x022,   /* .one form, no data  */
    ONE_FND_GLOBAL_ID_TABLE_ENTRY            = 0x024,   /* index (4) + GUID (16) */
    ONE_FND_GLOBAL_ID_TABLE_END              = 0x028,
    ONE_FND_ROOT_OBJECT_REFERENCE_3          = 0x05A,   /* oidRoot (20) + RootRole (4) */
    ONE_FND_REVISION_ROLE_DECL               = 0x05C,   /* rid (20) + role (4)  */
    ONE_FND_REVISION_ROLE_CONTEXT_DECL       = 0x05D,   /* rid, role, gctxid (20) */
    ONE_FND_OBJECT_DECL_FILE_DATA_3          = 0x072,
    ONE_FND_OBJECT_DECL_FILE_DATA_3_LARGE    = 0x073,
    ONE_FND_OBJECT_INFO_DEP_OVERRIDES        = 0x084,
    ONE_FND_DATA_SIGNATURE_GROUP_DEF         = 0x08C,   /* DataSignatureGroup (20) */
    ONE_FND_OBJECT_DECL_2_REFCOUNT           = 0x0A4,   /* ref, body (9), cRef (1) */
    ONE_FND_OBJECT_DECL_2_LARGE_REFCOUNT     = 0x0A5,   /* ref, body (9), cRef (4) */
    ONE_FND_OBJECT_GROUP_LIST_REF            = 0x0B0,
    ONE_FND_OBJECT_GROUP_START               = 0x0B4,
    ONE_FND_OBJECT_GROUP_END                 = 0x0B8,
    ONE_FND_FILE_DATA_STORE_LIST_REF         = 0x090,
    ONE_FND_FILE_DATA_STORE_OBJECT_REF       = 0x094,
    ONE_FND_OBJECT_DECL_2_REFCOUNT_X         = 0x02D,
    ONE_FND_OBJECT_DECL_2_REFCOUNT_2_X       = 0x02E,
    ONE_FND_CHUNK_TERMINATOR                 = 0x0FF
};

/* 1 if fcr names a real chunk that lies wholly inside the image s; 0 for the
 * fcrZero / fcrNil sentinels and for anything that would run off the end. */
int one_fcr_is_real(const onestore *s, one_fcr fcr);

/* Validate the 1024-byte header and fill *s to view the image - a 64-bit
 * descriptor (dsc.h), of which *s keeps a view. The image's memory is
 * borrowed, not copied, and must outlive *s; the descriptor need not. Returns 1 on success.
 * On failure returns 0 and points *why at a short reason (why may be NULL:
 * see ONE_WHY). It fails rather than guessing when the file is too
 * short, the guidFileType is neither .one nor .onetoc2, or the root file node
 * list does not begin with a valid fragment - the last being the real test
 * that the header offsets were read correctly. */
int onestore_open(onestore *s, const struct dsc64$descriptor *file, const struct dsc$descriptor **why);

/* A store that is only a view of the image, with no header read: for a
 * section in the server packaging (onepkg.h), whose structure another reader
 * walks, while its property sets - the same structures as here - are parsed
 * by this library's calls (one_propset_parse), which need nothing but the
 * image. The root list and the other header references stay fcrZero, so a
 * walk of such a store finds nothing. */
void onestore_view(onestore *s, const struct dsc64$descriptor *file);

/*
* Function: one_len
*
* Description: The length of the container's image - 0 for an image without
*              memory. The bytes themselves are read through s->file, with the
*              accessors of dscacc.h, at offsets checked against this length.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t one_len(const onestore *s)
{
    BLK_IN(s, onestore);
    return s->file.dsc64$pq_pointer ? (size_t) s->file.dsc64$q_length : 0;
}

/* Walk one file node list, fragment by fragment ([MS-ONESTORE] 2.4), calling
 * cb for every FileNode in reading order. first is the fcr of the list's
 * first fragment (e.g. s->root_list). The walk follows each fragment's
 * nextFragment link, stops at a ChunkTerminatorFND or an exhausted fragment,
 * and refuses to visit a fragment twice (a crafted loop) or more than a hard
 * cap of fragments. cb returns 0 to stop the walk early (and onestore_walk
 * then returns 0). user is passed through untouched. Returns 1 if the whole
 * list was walked, 0 if cb stopped it or a structural error was hit (*why is
 * set in the latter case). */
typedef int (*one_node_cb)(const onestore *s, const one_filenode *node, void *user);
int onestore_walk(const onestore *s, one_fcr first, one_node_cb cb, void *user,
                  const struct dsc$descriptor **why);

/* Decode the FileNode whose 4-byte header is at off, inside a fragment whose
 * node area (everything before nextFragment) ends at area_end. Returns 1 and
 * fills *node, or 0 if fewer than 4 bytes remain or the node's size would
 * carry it past the area - a corrupt node, never an out-of-bounds read. This
 * is the walk's own decoder, exported because the writer has to find the END
 * of a list (the place a new node goes), and that needs each node's position
 * and its fragment's bounds, which a callback from onestore_walk does not
 * carry. */
int one_node_decode(const onestore *s, size_t off, size_t area_end, one_filenode *node);

/* Decode the FileNodeChunkReference that begins a node's fnd ([MS-ONESTORE]
 * 2.2.4.2). The reference's width and whether it is "compressed" (stored
 * >> 3) are not in the reference itself - they are in the FileNode header
 * (stp_format / cb_format), which is why this takes the whole node. It is
 * how a base-type-2 node (a sub-list reference) names its child list, and
 * how an object-declaration node names the property set it declares.
 *
 * Returns the reference widened to a one_fcr; the sentinels come back as
 * fcrNil/fcrZero so one_fcr_is_real() rejects them. *consumed, if not NULL,
 * receives the number of fnd bytes the reference occupied, so the caller can
 * read the fields that follow it (an oid, a jcid). On a short fnd it returns
 * a zero reference and sets *consumed to 0. */
one_fcr one_fnd_ref(const onestore *s, const one_filenode *node, size_t *consumed);

/* ---- property sets ([MS-ONESTORE] 2.6) --------------------------------- *
 * An object's data is an ObjectSpaceObjectPropSet: three streams of
 * references (to objects, object spaces and contexts) followed by a
 * PropertySet - a count, then that many PropertyIDs, then the values packed
 * in the same order ([MS-ONESTORE] 2.6.1/2.6.7). There is no offset table:
 * the value of property i can only be found by sizing every value before it,
 * which is why the whole set is parsed in one sweep and handed to a callback
 * rather than offering random access.
 *
 * A PropertyID packs the property's id (26 bits) and a 5-bit type that fixes
 * how big its value is and where it lives ([MS-ONESTORE] 2.6.6). The parser
 * sizes all 17 types - including the two recursive ones (a nested PropertySet
 * and an array of them) - so it stays aligned even through properties it does
 * not care about. The callback is invoked only for the types that carry
 * inline bytes a reader would want (one/two/four/eight-byte values and the
 * length-prefixed blobs, types 0x3..0x7); the reference types (ObjectID and
 * the arrays) advance the position but are resolved by a higher layer, so
 * they are skipped here. type is the raw 5-bit value; data is a view of the
 * value's bytes in the borrowed image - a 64-bit descriptor, because a
 * length-prefixed value (a picture, a long text) can pass 65535 bytes - and
 * "at" is the value's byte offset in the image, for a caller that records
 * where a value lives (the writer); an empty value has an offset but no
 * bytes. Returning 0 from the callback stops the sweep. */
typedef int (*one_prop_cb)(uint32_t prid, uint8_t type, const struct dsc64$descriptor *data, size_t at, void *user);
int one_propset_parse(const onestore *s, one_fcr pset, one_prop_cb cb, void *user,
                      const struct dsc$descriptor **why);

/* The same sweep with the callback invoked for every property but the two
 * that hold properties (0x10, 0x11, whose properties are reported in
 * turn): a boolean (no bytes: its value is the ID's top bit) and a single
 * reference with an empty value, an array of references with its four-byte
 * count as its value. A property inside another comes with ONE_PT_NESTED
 * added to its type. What a property references is known only by counting
 * the references of the properties before it ([MS-ONESTORE] 2.6.1: the OIDs
 * stream has them in that order), which this makes possible. */
#define ONE_PT_NESTED 0x40u
int one_propset_walk(const onestore *s, one_fcr pset, one_prop_cb cb, void *user, const struct dsc$descriptor **why);

/* The number of bytes of pset that are CONTENT - the reference streams and the
 * PropertySet - as opposed to the trailing padding. [MS-ONESTORE] 2.6.1 pads a
 * property set to a multiple of 8 bytes with up to 7 zero bytes, and the size
 * a FileNode records includes that padding (real files store it only where
 * the size is kept in units of 8; with a byte-exact size OneNote writes none).
 * Nothing in the structure says where the content stops, so it can only be
 * found by sizing every value - the same sweep one_propset_parse does. The
 * writer needs it to copy a property set with one value replaced: what
 * follows the replaced value is content up to this point, and the padding is
 * recomputed for the new length rather than copied. Returns 1 and the length
 * through *content, or 0 with *why set if the set is malformed or the bytes
 * left over after the content are more than padding can be (over 7, or not
 * zero) - a sign the sweep lost alignment, in which case rewriting the set
 * would write garbage. */
int one_propset_extent(const onestore *s, one_fcr pset, size_t *content,
                       const struct dsc$descriptor **why);

/* Return the object references an object makes - the CompactIDs of its OIDs
 * stream ([MS-ONESTORE] 2.6.2), in order. This stream is the full set of
 * objects that this object's ObjectID / ArrayOfObjectIDs properties point at,
 * so it is how the tree is walked: a page's references are its title and
 * outlines, an outline's are its elements, an element's are its rich text.
 * The raw 4-byte CompactID values are written to out, an array descriptor of
 * 32-bit elements (as many as it has); *count gets how many the stream held
 * (which may exceed out's count - then only that many were stored). A
 * CompactID resolves to an object identity through the revision's global id
 * table (n = low 8 bits, guidIndex = high 24). Returns 1, or 0 with
 * *why set on a malformed stream. */
int one_propset_oids(const onestore *s, one_fcr pset, const struct dsc$descriptor_a *out,
                     size_t *count, const struct dsc$descriptor **why);

/* The same for the object spaces an object references - the CompactIDs of
 * its OSIDs stream, which follows the OIDs stream unless that stream's header
 * says OsidStreamNotPresent ([MS-ONESTORE] 2.6.2). A page series names the
 * object spaces of its pages so, in the order the section shows them; a
 * CompactID resolves to the space's identity through the global id table, as
 * an object's does. *count is 0 when the object has no such stream. */
int one_propset_osids(const onestore *s, one_fcr pset, const struct dsc$descriptor_a *out,
                      size_t *count, const struct dsc$descriptor **why);

/* PropertyID.type values ([MS-ONESTORE] 2.6.6) that carry inline data. */
enum {
    ONE_PT_NO_DATA   = 0x1,
    ONE_PT_BOOL      = 0x2,
    ONE_PT_1BYTE     = 0x3,
    ONE_PT_2BYTES    = 0x4,
    ONE_PT_4BYTES    = 0x5,
    ONE_PT_8BYTES    = 0x6,
    ONE_PT_LEN_DATA  = 0x7,   /* 4-byte length then that many bytes (prtFourBytesOfLengthFollowedByData) */
    ONE_PT_OBJECTID  = 0x8,
    ONE_PT_ARRAY_OID = 0x9,
    ONE_PT_OSID      = 0xA,
    ONE_PT_ARRAY_OSID= 0xB,
    ONE_PT_CONTEXTID = 0xC,
    ONE_PT_ARRAY_CTX = 0xD,
    ONE_PT_ARRAY_PROPVALS = 0x10,
    ONE_PT_PROPSET   = 0x11
};

#endif /* WOPI_ONESTORE_H */
