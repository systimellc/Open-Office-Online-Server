/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onerev.h - the revision-store WRITE side ([MS-ONESTORE] 2.3/2.4): append a
 * new revision to a .one section, so an edit is saved the way OneNote itself
 * saves - as a new transaction that only adds to the file.
 *
 * Why appending, not rewriting. The spec is strict: "FileNode structures in
 * existing file node lists MUST NOT be modified or removed" ([MS-ONESTORE]
 * 2.3.3), and "a revision is immutable" (2.1.8). A write is a TRANSACTION that
 * only adds - new file node lists, and new FileNodes at the end of existing
 * lists - and then bumps Header.cTransactionsInLog to commit them. A reader
 * takes the number of live FileNodes in each list from that list's last
 * TransactionEntry, so nothing appended exists until the count in the header
 * says so. Editing an object therefore means: write a new property set, a new
 * object group that declares the same object identity with that set, and a
 * new revision manifest that DEPENDS on the current revision and takes over
 * its place - never touching a byte an earlier transaction committed. The old
 * revisions stay in the file, exactly as in a notebook OneNote wrote.
 *
 * Why a dependent revision, not a full copy. A revision manifest may name a
 * dependency (RevisionManifestStart6FND.ridDependent, 2.5.7): the new revision
 * then consists of the dependency's objects, except where the manifest itself
 * declares them (2.1.9). So a text edit costs one small object group holding
 * only the changed objects, not a copy of every object on the page. The price
 * is on the read side: a reader must take the revision the manifest list
 * names last for the default context, then follow its dependency chain -
 * onemodel.c does.
 *
 * What is grounded and what is not. Three things are checked against real
 * section files written by OneNote, with no OneNote in the loop:
 *   - the transaction CRC (one_txlog_info recomputes every sentinel);
 *   - the ObjectInfoDependencyOverrides CRC, which is the same CRC-32 taken
 *     over the reference counts of the objects a group declares, each as four
 *     little-endian bytes (test/one_rev_test.c recomputes every one);
 *   - the node shapes: every FileNode this writer emits has a header word
 *     (node id, size, reference formats, base type) that a node of the same
 *     kind has in those files, as long as the image is under 4 GiB
 *     (test/one_edit_test.c compares the two sets).
 * The appended revision is read back by our own reader. OneNote's ACCEPTANCE
 * of it cannot be checked in this environment and must be tested against a
 * real OneNote, on a copy of a notebook.
 */
#ifndef WOPI_ONEREV_H
#define WOPI_ONEREV_H

#include <stddef.h>
#include <stdint.h>
#include "onestore.h"
#include "wopiblk.h"   /* the server's control block ids */

/* Header field offsets the writer needs that the reader does not read
 * ([MS-ONESTORE] 2.3.1). The four FileChunkReference64x32 offsets are in
 * onestore.c; these are the fields a transaction changes, and the transaction
 * log reference (also a 64x32, but named here for the writer). */
#define ONE_HDR_CTRANSACTIONS   0x60u   /* ULONG  cTransactionsInLog          */
#define ONE_HDR_FCR_TRANSACT    0xA0u   /* FileChunkReference64x32 (stp,cb)   */
#define ONE_HDR_CB_EXPECTED     0xC4u   /* UINT64 cbExpectedFileLength        */
#define ONE_HDR_GUID_FILEVER    0xD4u   /* GUID   guidFileVersion             */
#define ONE_HDR_N_FILEVER_GEN   0xE4u   /* UINT64 nFileVersionGeneration      */

/* The sentinel TransactionEntry.srcID that ends a transaction ([MS-ONESTORE]
 * 2.3.3.2); any other srcID is a FileNodeListID whose switch is that list's
 * new FileNode count. Each entry is two little-endian 32-bit words. */
#define ONE_TX_SENTINEL  0x00000001u
#define ONE_TX_ENTRY_SZ  8u

/* zlib/PNG CRC-32 (reflected, polynomial 0xEDB88320, initial and final value
 * 0xFFFFFFFF). This is the algorithm [MS-ONESTORE] 2.1.2 specifies for .one
 * files, confirmed against real files in two places: a transaction's sentinel
 * carries this CRC taken over every transaction-log entry from the first
 * entry of the log up to (not including) that sentinel, and an
 * ObjectInfoDependencyOverridesFND carries it over its group's reference
 * counts. One-shot over the bytes of data (a 64-bit descriptor: the routine
 * is also used over whole images by the tests). */
uint32_t one_crc32(const struct dsc64$descriptor *data);

/* The same CRC in pieces, for data that is not contiguous (the transaction
 * log's entries run across fragments with a nextFragment reference between
 * them) or that is produced as it is summed (reference counts). Start with
 * ONE_CRC32_INIT, feed bytes through one_crc32_run, and finish with
 * ONE_CRC32_FINAL; one_crc32 is exactly those three steps. */
#define ONE_CRC32_INIT      0xFFFFFFFFu
#define ONE_CRC32_FINAL(r)  ((r) ^ 0xFFFFFFFFu)
uint32_t one_crc32_run(uint32_t reg, const struct dsc64$descriptor *data);

/* The state of the transaction log after its committed transactions - what a
 * new transaction needs to continue it.
 *
 * The log is a chain of TransactionLogFragments ([MS-ONESTORE] 2.3.3.1). Each
 * is a run of 8-byte entries and then a 12-byte nextFragment reference; real
 * fragments are 4 bytes longer than that sum, so the entry capacity is
 * (cb - 12) / 8 rounded down and nextFragment sits right after the last entry
 * slot, not at the very end of the fragment. Only the first
 * Header.cTransactionsInLog transactions are committed; what follows them is
 * free space (zero in every file seen) that the next transaction's entries
 * go into. */
typedef struct {
    uint64_t frag_stp;      /* the fragment that holds the append point       */
    uint32_t frag_cb;       /*   and its size                                 */
    size_t   entries_end;   /* one past the last committed entry: append here */
    size_t   region_end;    /* one past this fragment's last entry slot; its
                             * nextFragment reference is the 12 bytes here    */
    uint32_t ctransactions; /* Header.cTransactionsInLog                      */
    uint32_t crc_reg;       /* the CRC register over every committed entry -
                             * the state a new transaction's CRC continues    */
    uint32_t crc_bad;       /* committed sentinels whose stored CRC is not the
                             * CRC recomputed here (0 in a file we understand) */
    uint32_t max_list_id;   /* the largest FileNodeListID the log names       */
    uint32_t nfragments;    /* fragments the committed entries span           */
    int      ok;
} one_txinfo;

/* Walk the committed transactions of the log, across its fragments, filling
 * *out. Returns 1 on success (out->ok set), 0 if the log is absent, malformed
 * or ends before cTransactionsInLog sentinels were found. A CRC that does not
 * match is counted (crc_bad), not treated as failure: a .onetoc2 file uses a
 * different algorithm ([MS-ONESTORE] 2.1.2), and the caller decides. */
int one_txlog_info(const onestore *s, one_txinfo *out);

/* The number of FileNodes the transaction log commits for the file node list
 * list_id: the switch of the last committed entry that names it. This count
 * leaves out ChunkTerminatorFND nodes (in real files the count of a list that
 * runs over two fragments is its nodes without the terminator between them).
 * Returns 1 and the count,
 * or 0 if the log is unusable or never names the list. */
int one_txlog_count(const onestore *s, uint32_t list_id, uint32_t *count);

/* ---- appending a revision ------------------------------------------------ */

/* One object to redeclare in the new revision. The writer copies the object's
 * current declaration - its identity, type and reference count stay what they
 * are - and points it at pset instead of the property set it has now. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    size_t         decl_off;  /* image offset of the FileNode that declares the
                               * object in the current revision
                               * (ObjectDeclaration2RefCountFND or its Large
                               * form; a read-only declaration carries an MD5
                               * of its data and is refused)                 */
    one_fcr        group;     /* first fragment of the object group list that
                               * holds that node. Its global id table is copied
                               * into the new group, because the CompactIDs in
                               * the declaration and in the property set only
                               * mean something through that table           */
    struct dsc64$descriptor pset;  /* the replacement ObjectSpaceObjectPropSet
                               * (a view; its length is padded to a multiple
                               * of 8)                                       */
} one_rev_obj;
#define one_rev_obj_BID BLK$K_ONE_REV_OBJ

/* The most root objects a revision carries over. A page revision has two or
 * three (content, page metadata, revision metadata - roles 1, 2 and 4). */
#define ONE_REV_ROOTS_MAX 8u

/* One object space (a page, or the section itself) that gets a new revision.
 * Everything here describes the space's CURRENT revision, as the reader found
 * it; the writer turns it into the dependency of the new one. */
typedef struct {
    one_fcr            revlist;      /* first fragment of the space's revision
                                      * manifest list - the list that grows   */
    uint8_t            rid_cur[20];  /* ExtendedGUID of the current revision;
                                      * becomes the new one's ridDependent    */
    uint8_t            roots[ONE_REV_ROOTS_MAX][24];
                                     /* the current revision's root objects as
                                      * RootObjectReference3FND data (oidRoot
                                      * 20 bytes, RootRole 4), repeated in the
                                      * new manifest - see onerev.c for why   */
    uint32_t           nroots;
    const one_rev_obj *objs;         /* the objects this revision redeclares  */
    size_t             nobjs;        /*   (at least one)                      */
} one_rev_space;

/* Append one new revision per listed object space to the section image s.
 * The new image goes into out: a 64-bit string allocated in zone with
 * LIB$GET_VM_64 (dsc64_get1; freed with dsc64_free1(out, zone) or with the
 * zone). out is emptied first and stays empty on failure. The source image
 * is not modified. All spaces are committed by ONE transaction, so a
 * reader sees either every edit or none.
 *
 * Returns ONE_S_OK, or - with nothing returned and a reason in *why -
 *   ONE_E_BADARG       a null argument, no spaces, a space without objects,
 *                      or rnd failed to supply random bytes;
 *   ONE_E_UNSUPPORTED  a .onetoc2 file, a transaction log whose CRCs this
 *                      code cannot reproduce, or a declaration of a kind it
 *                      does not rewrite - the file is fine, the writer is not
 *                      able;
 *   ONE_E_CORRUPT      the image contradicts itself (a list shorter than the
 *                      log says, a declaration that is not where the caller
 *                      said);
 *   ONE_E_NOMEM        the zone cannot hold the new image. */
unsigned int one_rev_append(unsigned int zone, const onestore *s,
                            const one_rev_space *sp, size_t nsp, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why);

#endif /* WOPI_ONEREV_H */
