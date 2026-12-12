/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onepkg.c - the server packaging of a OneNote section ([MS-ONESTORE] 2.7,
 * 2.8; [MS-FSSHTTPB] 2.2.1). onepkg.h says why it exists and what it hands
 * on; this file is how.
 *
 * The shape of a package, outside in:
 *
 *   header       guidFileType, guidFile, guidLegacyFileVersion,
 *                guidFileFormat (16 bytes each), rgbReserved (4)
 *   packaging    a compound stream object (type 0x7A) whose own data is the
 *                storage index's Extended GUID and the cell schema GUID,
 *                holding
 *   package      a data element package (0x15), holding the data elements:
 *     storage index      cell ID -> cell manifest, revision ID -> revision
 *                        manifest (the "mappings")
 *     storage manifest   which cell is the header and which the root object
 *                        space ("root declares")
 *     cell manifest      an object space's current revision
 *     revision manifest  a revision: the one it builds on (its base), its
 *                        root objects, its object groups
 *     object group       objects: declarations and, in the same order, data
 *     object data BLOB   the bytes of a file data object (a picture)
 *
 * Every part is a stream object: a header that gives a type, whether it is
 * compound, and the length of its own data; a compound one is followed by
 * other stream objects up to an end header of its type. Bits are packed from
 * the least significant up ([MS-FSSHTTPB] 2.2.1.5): in a 16-bit start header
 * bits 0-1 are the header type (0), bit 2 compound, bits 3-8 the type, bits
 * 9-15 the length. The packaging end header shows it: 0x1EB is header type 3
 * (16-bit end) and type 0x7A, which [MS-ONESTORE] 2.8.1 names.
 *
 * How it is read. One pass over the package records where each data element
 * is and reads the two that are tables (storage index, storage manifest).
 * Then the object spaces are read one at a time, starting with the root
 * space: cell manifest -> current revision -> back along the base revisions
 * to the first -> forwards again, object group by object group, handing on
 * each object. A later revision's objects come after an earlier one's, so
 * the model replaces as the revision store's layering would.
 *
 * How it is written: "the writer" below - an edit is saved as a new
 * revision of each edited object space, in data elements of the same kinds,
 * with a new storage index; the rest of the package is copied as it is.
 *
 * Nothing in the package is trusted: a field is read through a cursor that
 * stops at the end of the stream object it belongs to, a stream object's
 * length is checked against the image, nesting is bounded (NEST_MAX), a
 * revision chain is bounded (CHAIN_MAX) and may not repeat a revision, and
 * every count of a variable-width array is checked against the bytes left
 * before a single entry is read (each entry takes at least one byte).
 *
 * No libc string or memory call is used (mem_move / mem_eq / mem_fill,
 * dsc.h), as in the rest of src/one: this object links into the sandboxed
 * worker.
 */
#include "onepkg.h"

/* ---- constants ----------------------------------------------------------- *
 * GUIDs as their bytes are stored: the first three groups little-endian
 * ([MS-DTYP] 2.3.4.2), so the bytes are not the text read left to right. */

/* guidFileType ([MS-ONESTORE] 2.8.1): a section, a table of contents */
static const uint8_t K_TYPE_ONE[16] = {
    0xE4,0x52,0x5C,0x7B, 0x8C,0xD8, 0xA7,0x4D, 0xAE,0xB1, 0x53,0x78,0xD0,0x29,0x96,0xD3 };
static const uint8_t K_TYPE_TOC[16] = {
    0xA1,0x2F,0xFF,0x43, 0xD9,0xEF, 0x76,0x4C, 0x9E,0xE2, 0x10,0xEA,0x57,0x22,0x76,0x5F };
/* guidFileFormat of the packaging, {638DE92F-A6D4-4bc1-9A36-B3FC2511A5B7} */
static const uint8_t K_FORMAT[16] = {
    0x2F,0xE9,0x8D,0x63, 0xD4,0xA6, 0xC1,0x4B, 0x9A,0x36, 0xB3,0xFC,0x25,0x11,0xA5,0xB7 };
/* guidCellSchemaId and the storage manifest's schema GUID (2.7.1, 2.8.1):
 * {1F937CB4-B26F-445F-B9F8-17E20160E461} for .one,
 * {E4DBFD38-E5C7-408B-A8A1-0E7B421E1F5F} for .onetoc2 */
static const uint8_t K_SCHEMA_ONE[16] = {
    0xB4,0x7C,0x93,0x1F, 0x6F,0xB2, 0x5F,0x44, 0xB9,0xF8, 0x17,0xE2,0x01,0x60,0xE4,0x61 };
static const uint8_t K_SCHEMA_TOC[16] = {
    0x38,0xFD,0xDB,0xE4, 0xC7,0xE5, 0x8B,0x40, 0xA8,0xA1, 0x0E,0x7B,0x42,0x1E,0x1F,0x5F };
/* the storage manifest's root declares (2.7.1): {..1A5A319C.., 1} names the
 * header cell, {..84DEFAB9.., 2} the root object space; the same GUID with 1
 * is the default context, as the first half of a cell's identity (2.7.3) */
static const uint8_t K_ROOT_HEADER[16] = {
    0x9C,0x31,0x5A,0x1A, 0x6B,0xC2, 0xAA,0x41, 0xB9,0xC5, 0x9B,0xD8,0xC4,0x4E,0x07,0xD4 };
static const uint8_t K_ROOT_DATA[16] = {
    0xB9,0xFA,0xDE,0x84, 0xA3,0xAA, 0x0D,0x4A, 0xA3,0xA8, 0x52,0x0C,0x77,0xAC,0x70,0x73 };
/* a revision manifest's root declares (2.7.4): {..4A3717F8.., role}; role 1
 * is the content root, role 3 the encryption key root - present only in an
 * encrypted (password-protected) section */
static const uint8_t K_REV_ROOT[16] = {
    0xF8,0x17,0x37,0x4A, 0x14,0x1C, 0xE7,0x49, 0x95,0x26, 0x81,0xD9,0x42,0xDE,0x17,0x41 };
#define ROLE_CONTENT    1u
#define ROLE_ENCRYPTION 3u

#define OFF_FORMAT  0x30u   /* guidFileFormat                                  */
#define PKG_HDR     68u     /* the four GUIDs and rgbReserved: Packaging Start
                             * follows at once                                 */

/* stream object types ([MS-FSSHTTPB] 2.2.1.5.1, 2.2.1.5.2) */
enum {
    SO_DATA_ELEMENT = 0x01, SO_BLOB = 0x02, SO_EXCLUDED = 0x03, SO_BLOB_DECL = 0x05,
    SO_SM_ROOT = 0x07, SO_RM_ROOT = 0x0A, SO_CM_CURRENT = 0x0B, SO_SM_SCHEMA = 0x0C,
    SO_SI_REVISION = 0x0D, SO_SI_CELL = 0x0E, SO_PACKAGE = 0x15, SO_OBJ_DATA = 0x16,
    SO_OBJ_DECL = 0x18, SO_RM_GROUP = 0x19, SO_RM = 0x1A, SO_BLOB_REF = 0x1C,
    SO_DECLS = 0x1D, SO_DATAS = 0x1E, SO_FRAGMENT = 0x6A, SO_PACKAGING = 0x7A
};
/* data element types (2.2.1.12.1) */
enum {
    DE_STORAGE_INDEX = 0x01, DE_STORAGE_MANIFEST = 0x02, DE_CELL_MANIFEST = 0x03,
    DE_REVISION_MANIFEST = 0x04, DE_OBJECT_GROUP = 0x05, DE_FRAGMENT = 0x06, DE_BLOB = 0x0A
};
/* object partitions ([MS-ONESTORE] 2.7.6): the property set, the file data
 * of a file data object, the JCID */
#define PART_DATA 1u
#define PART_FILE 2u
#define PART_JCID 4u
#define JCID_IS_FILE_DATA 0x00080000u   /* JCID.IsFileData (2.6.14)          */

#define NEST_MAX  16u      /* stream objects inside one another; the format
                            * nests four deep (packaging, package, data
                            * element, declarations/data)                    */
#define CHAIN_MAX 4096u    /* revisions one object space may build on        */

/* ---- the reader's state ---------------------------------------------------- *
 * Structures are copied with mem_move, never by assignment: an assignment of
 * a structure is lowered to a memcpy() call at -O0, a C library function the
 * worker must not use (check_calls, wincheck). */

typedef struct { one_xguid a, b; } cellid;   /* Cell ID (2.2.1.10): EXGUID1, EXGUID2 */

/* a data element: its identity, its type, and where its first stream object
 * after its own fields begins */
typedef struct { one_xguid id; uint32_t type; size_t body; } delem;
/* the storage index's mappings: a cell to its cell manifest, a revision to
 * its revision manifest (both by data element identity) */
typedef struct { cellid cell; one_xguid map; unsigned char done; } cmap;
typedef struct { one_xguid rev, map; } rmap;
/* an object group's declarations and data (2.2.1.12.6), paired by position:
 * the i-th datum is the i-th declaration's */
typedef struct {
    unsigned char blob;
    one_xguid key;
    uint64_t  part;
    one_xguid blobid;
    size_t    at, end;           /* its stream object, header included: what
                                  * the writer copies when it redeclares the
                                  * object with this partition unchanged     */
} gdecl;
typedef struct {
    uint32_t  kind;              /* SO_OBJ_DATA, SO_EXCLUDED or SO_BLOB_REF  */
    size_t    at, end;           /* its stream object, header included       */
    size_t    refs;              /* its Extended GUID array (count first)    */
    size_t    cells;             /* its Cell ID array (count first)          */
    size_t    lenat;             /* SO_OBJ_DATA: where the Binary Item's
                                  * length begins - the end of the arrays    */
    size_t    data;              /* SO_OBJ_DATA: its bytes ...               */
    size_t    len;               /*   ... and their length                   */
    one_xguid blob;              /* SO_BLOB_REF: the Object Data BLOB        */
} gdata;
/* an object of the space being read, for the order of the spaces after it:
 * where its references and cell references are (decoded again when needed) */
typedef struct { one_xguid key; size_t refs; size_t cells; } pobj;

typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc64$descriptor file; /* the image: a view of the caller's      */
    const uint8_t *d;            /* its bytes and its length, as onestore's
                                  * one_bytes / one_len give them: every read
                                  * is at an offset checked against n        */
    size_t         n;
    unsigned int   zone;
    const one_pkg_sink *sink;
    void          *user;
    one_xguid si;                /* the storage index Packaging Start names:
                                  * the only one whose mappings count        */
    delem  *el;  size_t nel, capel;
    cmap   *cm;  size_t ncm, capcm;
    rmap   *rm;  size_t nrm, caprm;
    cellid  header_cell, data_cell;
    int     has_header, has_data;
    gdecl  *gd;  size_t ngd, capgd;     /* the object group being read       */
    gdata  *gv;  size_t ngv, capgv;
    one_xguid *xs; size_t capxs;        /* decoded references, scratch       */
    one_xguid *cs; size_t capcs;        /* decoded object spaces referenced,
                                         * scratch: beside xs, as an object
                                         * hands both on at once             */
    pobj   *po;  size_t npo, cappo;     /* the object space being read       */
    one_xguid root;                     /* ... and its content root object   */
    int     has_root;
    cellid *q;   size_t nq, capq;       /* object spaces in reading order    */
    size_t *stk; size_t capstk;         /* the walk that orders them         */
    one_pkg_stats st;                   /* what the read met (onepkg.h)      */
    const struct dsc$descriptor *why;   /* the first reason a step failed    */
} pk;
#define pk_BID BLK$K_PK

/* the first failure's reason is kept: the step that saw the problem knows
 * best what it was, and the steps that fail because of it would only say
 * less */
#define PK_WHY(p, text) \
    do { if (!(p)->why) { static const $DESCRIPTOR(pk_why_text_, text); (p)->why = &pk_why_text_; } } while (0)

/* ---- bounded reads --------------------------------------------------------- */

/* a cursor over [at, end) of the image: every read checks what is left, and
 * a read that does not fit sets bad and reads nothing, so a caller can read
 * a whole structure and test bad once */
typedef struct { size_t at, end; int bad; } cur;

/*
* Function: cur_init
*
* Description: A cursor over the bytes from at up to end, end clamped to the
*              image (so a length from the file cannot widen it).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               OUT
*       at         size_t    -               IN
*       end        size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cur_init(const pk *p, cur *c, size_t at, size_t end)
{
    BLK_IN(p, pk);
    c->end = end < p->n ? end : p->n;
    c->at = at;
    c->bad = at > c->end;
}

/*
* Function: c_le
*
* Description: The next k bytes (at most 8) as a little-endian number, read a
*              byte at a time; 0 and bad set if they are not all there.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*       k          unsigned  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_le(const pk *p, cur *c, unsigned k)
{
    BLK_IN(p, pk);
    uint64_t v = 0;
    unsigned i;
    if (c->bad || c->end - c->at < k) { c->bad = 1; return 0; }
    for (i = 0; i < k; i++) v |= (uint64_t) p->d[c->at + i] << (8u * i);
    c->at += k;
    return v;
}

/*
* Function: c_bytes
*
* Description: Copy the next k bytes to out; out is zeroed and bad set if they
*              are not all there.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          pk *       const           IN
*       c          cur *      -               IN/OUT
*       out        uint8_t *  -               OUT
*       k          size_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_bytes(const pk *p, cur *c, uint8_t *out, size_t k)
{
    BLK_IN(p, pk);
    if (c->bad || c->end - c->at < k) { c->bad = 1; mem_fill(out, 0, k); return; }
    mem_move(out, p->d + c->at, k);
    c->at += k;
}

/*
* Function: c_cu64
*
* Description: A compact unsigned 64-bit integer ([MS-FSSHTTPB] 2.2.1.1). The
*              low bits of the first byte say the width: 0 is the value zero;
*              then a one in bit 0 is 7 bits of value in 1 byte, in bit 1 14
*              bits in 2 bytes, and so on up to bit 6 (49 bits in 7 bytes), the
*              value above the marker; a first byte of 128 is followed by the
*              64-bit value. Bad for any other first byte.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_cu64(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    unsigned b, k;
    if (c->bad || c->at >= c->end) { c->bad = 1; return 0; }
    b = p->d[c->at];
    if (b == 0) { c->at++; return 0; }
    if (b == 0x80u) { c->at++; return c_le(p, c, 8); }
    /* the marker is the lowest set bit; k = its position + 1 bytes, the value
     * the bits above it (k * 8 - k = 7k bits) */
    for (k = 1; k <= 7; k++)
        if (b & (1u << (k - 1))) return c_le(p, c, k) >> k;
    c->bad = 1;                       /* not reached: b != 0 has a set bit   */
    return 0;
}

/*
* Function: c_xguid
*
* Description: An Extended GUID ([MS-FSSHTTPB] 2.2.1.7): a first byte of 0 is
*              the null one; otherwise the number comes first, in one of four
*              widths told apart like a compact integer's - 5 bits (low bits
*              100), 10 bits (100000), 17 bits (1000000) above the marker, or a
*              byte 128 and 32 bits - and the GUID's 16 bytes follow.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         const           IN
*       c          cur *        -               IN/OUT
*       g          one_xguid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_xguid(const pk *p, cur *c, one_xguid *g)
{
    BLK_IN(p, pk);
    unsigned b;
    mem_fill(g, 0, sizeof *g);
    if (c->bad || c->at >= c->end) { c->bad = 1; return; }
    b = p->d[c->at];
    if (b == 0) { c->at++; return; }
    if ((b & 0x07u) == 0x04u)      g->n = (uint32_t) (c_le(p, c, 1) >> 3);
    else if ((b & 0x3Fu) == 0x20u) g->n = (uint32_t) (c_le(p, c, 2) >> 6);
    else if ((b & 0x7Fu) == 0x40u) g->n = (uint32_t) (c_le(p, c, 3) >> 7);
    else if (b == 0x80u)           { c->at++; g->n = (uint32_t) c_le(p, c, 4); }
    else { c->bad = 1; return; }
    c_bytes(p, c, g->guid, 16);
}

/*
* Function: c_serial
*
* Description: Pass over a Serial Number ([MS-FSSHTTPB] 2.2.1.9): one byte 0
*              (null), or a byte 128, a GUID and a 64-bit number. Nothing here
*              needs its value.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_serial(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    unsigned b;
    if (c->bad || c->at >= c->end) { c->bad = 1; return; }
    b = p->d[c->at];
    if (b == 0) { c->at++; return; }
    if (b != 0x80u || c->end - c->at < 25) { c->bad = 1; return; }
    c->at += 25;
}

/*
* Function: c_cell
*
* Description: A Cell ID ([MS-FSSHTTPB] 2.2.1.10): two Extended GUIDs. In this
*              format the first is the context and the second the object space
*              ([MS-ONESTORE] 2.7.3).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*       x          cellid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_cell(const pk *p, cur *c, cellid *x)
{
    BLK_IN(p, pk);
    c_xguid(p, c, &x->a);
    c_xguid(p, c, &x->b);
}

/*
* Function: c_count
*
* Description: The count that begins an array of variable-width entries (an
*              Extended GUID Array, a Cell ID Array): a compact integer, bad if
*              it is larger than the bytes left - every entry takes at least
*              one - so that no count from the file can make a loop run long or
*              an allocation large.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t c_count(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    uint64_t k = c_cu64(p, c);
    if (c->bad || k > (uint64_t) (c->end - c->at)) { c->bad = 1; return 0; }
    return (size_t) k;
}

/*
* Function: xeq
*
* Description: 1 if two Extended GUIDs are the same.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       a          one_xguid *  const           IN
*       b          one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xeq(const one_xguid *a, const one_xguid *b)
{
    return a->n == b->n && mem_eq(a->guid, b->guid, 16);
}

/*
* Function: xis
*
* Description: 1 if g is the number n with the GUID guid (a constant of this
*              format, as the specification writes it: the 16 bytes of a GUID,
*              not a length-bound string).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       g          one_xguid *  const           IN
*       n          uint32_t     -               IN
*       guid       uint8_t *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xis(const one_xguid *g, uint32_t n, const uint8_t *guid)
{
    return g->n == n && mem_eq(g->guid, guid, 16);
}

/*
* Function: xnull
*
* Description: 1 for the null Extended GUID (all zero).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       g          one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xnull(const one_xguid *g)
{
    static const uint8_t zero[16] = { 0 };
    return g->n == 0 && mem_eq(g->guid, zero, 16);
}

/*
* Function: grow
*
* Description: Room for one more element in a table of the zone: the table
*              itself if it has room, else a copy twice as large (the old one
*              given back). NULL if the zone has no more - the table is then
*              unchanged, and the caller fails the read.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       arr        void *    -               IN/OUT
*       cap        size_t *  -               IN/OUT
*       n          size_t    -               IN
*       size       size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*               Can give the memory of arr back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void *grow(const pk *p, void *arr, size_t *cap, size_t n, size_t size)
{
    BLK_IN(p, pk);
    void *na;
    size_t nc;
    if (n < *cap) return arr;
    nc = *cap ? *cap * 2 : 64;
    if (nc > ((size_t) -1) / size) return (void *) 0;
    na = zalloc(p->zone, nc * size);
    if (!na) return (void *) 0;
    if (arr) {
        mem_move(na, arr, n * size);
        zfree(p->zone, arr);
    }
    *cap = nc;
    return na;
}

/* ---- stream objects -------------------------------------------------------- */

/* a stream object header ([MS-FSSHTTPB] 2.2.1.5), decoded */
typedef struct {
    size_t        hdr;          /* where the header itself begins: a stream
                                 * object the writer copies runs from here   */
    uint32_t      type;
    unsigned char end;          /* an end header                             */
    unsigned char compound;     /* a start header of a compound object       */
    size_t        at;           /* after the header: its own data (a start)
                                 * or what follows (an end)                  */
    size_t        len;          /* a start header: its own data's length     */
} soh;

/*
* Function: soh_read
*
* Description: The stream object header at off. The low two bits of its first
*              byte say which of the four it is: 0 a 16-bit start (compound in
*              bit 2, type in 6 bits, length in 7), 2 a 32-bit start (type in
*              14 bits, length in 15 - and 32767 there means a compact integer
*              with the length follows), 1 an 8-bit end (type in 6 bits), 3 a
*              16-bit end (type in 14 bits). 0 if it does not fit in the image,
*              or its own data would not.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       off        size_t    -               IN
*       h          soh *     -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-08  Bruli       Claude       The header's own offset kept (for the writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int soh_read(const pk *p, size_t off, soh *h)
{
    BLK_IN(p, pk);
    cur c;
    uint64_t v, len = 0;
    mem_fill(h, 0, sizeof *h);
    h->hdr = off;
    cur_init(p, &c, off, p->n);
    if (c.bad || c.at >= c.end) return 0;
    switch (p->d[off] & 3u) {
    case 0:
        v = c_le(p, &c, 2);
        h->compound = (unsigned char) ((v >> 2) & 1u);
        h->type = (uint32_t) ((v >> 3) & 0x3Fu);
        len = v >> 9;
        break;
    case 2:
        v = c_le(p, &c, 4);
        h->compound = (unsigned char) ((v >> 2) & 1u);
        h->type = (uint32_t) ((v >> 3) & 0x3FFFu);
        len = v >> 17;
        if (len == 32767u) len = c_cu64(p, &c);
        break;
    case 1:
        v = c_le(p, &c, 1);
        h->end = 1;
        h->type = (uint32_t) (v >> 2);
        break;
    default:
        v = c_le(p, &c, 2);
        h->end = 1;
        h->type = (uint32_t) (v >> 2);
        break;
    }
    if (c.bad) return 0;
    h->at = c.at;
    if (!h->end) {
        /* compared with what is left, so a huge length cannot wrap */
        if (len > (uint64_t) (p->n - c.at)) return 0;
        h->len = (size_t) len;
    }
    return 1;
}

/*
* Function: so_skip
*
* Description: Where the stream object that h begins ends: after its own data
*              for a single one; for a compound one, after the end header of
*              its type, past every object inside it (nested at most NEST_MAX
*              deep). 0 if the end is missing, of another type, or anything
*              inside does not fit.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       h          soh *     const           IN
*       depth      unsigned  -               IN
*       next       size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int so_skip(const pk *p, const soh *h, unsigned depth, size_t *next)
{
    BLK_IN(p, pk);
    size_t pos;
    if (!h->compound) { *next = h->at + h->len; return 1; }
    if (depth >= NEST_MAX) return 0;
    pos = h->at + h->len;
    /* every header is at least one byte, so pos rises with each step and the
     * loop ends at the image's end at the latest */
    for (;;) {
        soh k;
        if (!soh_read(p, pos, &k)) return 0;
        if (k.end) {
            if (k.type != h->type) return 0;
            *next = k.at;
            return 1;
        }
        if (!so_skip(p, &k, depth + 1, &pos)) return 0;
    }
}

/* what so_each calls for each stream object of a sequence: 0 stops it */
typedef int (*so_fn)(pk *p, const soh *h, void *ctx);

/*
* Function: so_each
*
* Description: Call fn for each stream object from pos up to the end header of
*              type end_type - the objects of one level, the ones inside them
*              passed over (fn reads those it wants itself) - and say in after
*              where the sequence ends. 0 if fn says so, or the sequence is
*              malformed (the reason then says so, unless fn gave one).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       pos        size_t    -               IN
*       end_type   uint32_t  -               IN
*       fn         so_fn     -               IN
*       ctx        void *    -               IN/OUT
*       after      size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*               Calls fn, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int so_each(pk *p, size_t pos, uint32_t end_type, so_fn fn, void *ctx, size_t *after)
{
    BLK_IN(p, pk);
    for (;;) {
        soh h;
        if (!soh_read(p, pos, &h)) { PK_WHY(p, "packaging: a stream object is malformed or runs past the file"); return 0; }
        if (h.end) {
            if (h.type != end_type) { PK_WHY(p, "packaging: a stream object ends where another was open"); return 0; }
            if (after) *after = h.at;
            return 1;
        }
        if (fn && !fn(p, &h, ctx)) return 0;
        if (!so_skip(p, &h, 1, &pos)) { PK_WHY(p, "packaging: a compound stream object has no proper end"); return 0; }
    }
}

/* ---- pass one: the data elements and the two tables ------------------------- */

/*
* Function: index_map
*
* Description: One mapping of the storage index ([MS-FSSHTTPB] 2.2.1.12.2): a
*              cell mapping (cell ID, the cell manifest's data element
*              identity) or a revision mapping (revision ID, the revision
*              manifest's) goes into its table; the manifest mapping and
*              anything else is not needed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int index_map(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    (void) ctx;
    cur_init(p, &c, h->at, h->at + h->len);
    if (h->type == SO_SI_CELL) {
        cmap m;
        void *t;
        mem_fill(&m, 0, sizeof m);
        c_cell(p, &c, &m.cell);
        c_xguid(p, &c, &m.map);
        if (c.bad) { PK_WHY(p, "packaging: a cell mapping of the storage index is malformed"); return 0; }
        t = grow(p, p->cm, &p->capcm, p->ncm, sizeof(cmap));
        if (!t) { PK_WHY(p, "out of memory"); return 0; }
        p->cm = (cmap *) t;
        mem_move(&p->cm[p->ncm++], &m, sizeof m);
    } else if (h->type == SO_SI_REVISION) {
        rmap m;
        void *t;
        c_xguid(p, &c, &m.rev);
        c_xguid(p, &c, &m.map);
        if (c.bad) { PK_WHY(p, "packaging: a revision mapping of the storage index is malformed"); return 0; }
        t = grow(p, p->rm, &p->caprm, p->nrm, sizeof(rmap));
        if (!t) { PK_WHY(p, "out of memory"); return 0; }
        p->rm = (rmap *) t;
        mem_move(&p->rm[p->nrm++], &m, sizeof m);
    }
    return 1;
}

/*
* Function: manifest_part
*
* Description: A part of the storage manifest ([MS-FSSHTTPB] 2.2.1.12.3): its
*              schema GUID must be a OneNote section's or table of contents'
*              ([MS-ONESTORE] 2.7.1), and its root declares say which cell is
*              the header and which the root object space.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int manifest_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    (void) ctx;
    cur_init(p, &c, h->at, h->at + h->len);
    if (h->type == SO_SM_SCHEMA) {
        uint8_t g[16];
        c_bytes(p, &c, g, 16);
        if (c.bad || (!mem_eq(g, K_SCHEMA_ONE, 16) && !mem_eq(g, K_SCHEMA_TOC, 16))) {
            PK_WHY(p, "packaging: the storage manifest is not a OneNote one (schema GUID)");
            return 0;
        }
    } else if (h->type == SO_SM_ROOT) {
        one_xguid root;
        cellid cell;
        c_xguid(p, &c, &root);
        c_cell(p, &c, &cell);
        if (c.bad) { PK_WHY(p, "packaging: a root of the storage manifest is malformed"); return 0; }
        if (xis(&root, 1, K_ROOT_HEADER)) { mem_move(&p->header_cell, &cell, sizeof cell); p->has_header = 1; }
        else if (xis(&root, 2, K_ROOT_DATA)) { mem_move(&p->data_cell, &cell, sizeof cell); p->has_data = 1; }
    }
    return 1;
}

/*
* Function: index_elem
*
* Description: One data element of the package: its own fields (identity,
*              serial number, type) are read; a storage index or storage
*              manifest is read at once into the tables, any other element is
*              recorded - identity, type, where its parts begin - to be read
*              when it is needed. A stream object that is no data element is
*              passed over (a package holds none, but nothing depends on it).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-08  Bruli       Claude       Only the storage index Packaging Start names is read
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int index_elem(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    delem e;
    uint64_t t;
    void *a;
    (void) ctx;
    if (h->type != SO_DATA_ELEMENT || !h->compound) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &e.id);
    c_serial(p, &c);
    t = c_cu64(p, &c);
    if (c.bad) { PK_WHY(p, "packaging: a data element's own fields are malformed"); return 0; }
    e.type = t > 0xFFFFu ? 0xFFFFu : (uint32_t) t;
    e.body = h->at + h->len;
    p->st.elements++;
    if (e.type == DE_FRAGMENT) p->st.fragments++;
    /* Only the storage index that Packaging Start names is read. A package
     * may carry another - an earlier index left behind by a writer that
     * appends, as the writer below does not but another may - and its
     * mappings name cell manifests and revisions that are no longer
     * current; read as well, the first of two mappings of a cell would win,
     * whichever index it came from. */
    if (e.type == DE_STORAGE_INDEX) {
        if (!xeq(&e.id, &p->si)) return 1;
        return so_each(p, e.body, SO_DATA_ELEMENT, index_map, (void *) 0, (size_t *) 0);
    }
    if (e.type == DE_STORAGE_MANIFEST)
        return so_each(p, e.body, SO_DATA_ELEMENT, manifest_part, (void *) 0, (size_t *) 0);
    a = grow(p, p->el, &p->capel, p->nel, sizeof(delem));
    if (!a) { PK_WHY(p, "out of memory"); return 0; }
    p->el = (delem *) a;
    mem_move(&p->el[p->nel++], &e, sizeof e);
    return 1;
}

/*
* Function: find_elem
*
* Description: The recorded data element of the given identity and type, or
*              NULL. The type is part of the test so that an identity that
*              names an element of another kind is "not there", not read as
*              something it is not.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         const           IN
*       id         one_xguid *  const           IN
*       type       uint32_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static const delem *find_elem(const pk *p, const one_xguid *id, uint32_t type)
{
    BLK_IN(p, pk);
    size_t i;
    for (i = 0; i < p->nel; i++)
        if (p->el[i].type == type && xeq(&p->el[i].id, id)) return &p->el[i];
    return (const delem *) 0;
}

/* ---- revisions ------------------------------------------------------------- */

/* a revision manifest's head: its identity and the revision it builds on */
typedef struct { one_xguid id, base; int seen; } rhead;

/*
* Function: rev_head_part
*
* Description: The Revision Manifest part of a revision manifest ([MS-FSSHTTPB]
*              2.2.1.12.5): the revision's identity and its base's.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_head_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    rhead *r = (rhead *) ctx;
    cur c;
    if (h->type != SO_RM) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &r->id);
    c_xguid(p, &c, &r->base);
    if (c.bad) { PK_WHY(p, "packaging: a revision manifest is malformed"); return 0; }
    r->seen = 1;
    return 1;
}

/*
* Function: rev_head
*
* Description: Read the head of the revision manifest e into r. 0 if it is
*              malformed or has none.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       e          delem *   const           IN
*       r          rhead *   -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_head(pk *p, const delem *e, rhead *r)
{
    BLK_IN(p, pk);
    mem_fill(r, 0, sizeof *r);
    if (!so_each(p, e->body, SO_DATA_ELEMENT, rev_head_part, r, (size_t *) 0)) return 0;
    if (!r->seen) { PK_WHY(p, "packaging: a revision manifest has no revision"); return 0; }
    return 1;
}

/*
* Function: find_rev
*
* Description: The revision manifest of revision rev: through the storage
*              index's revision mapping; failing that, the manifest whose own
*              head names rev (a package whose index lacks the mapping can
*              still be read). NULL if neither finds one.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         -               IN/OUT
*       rev        one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static const delem *find_rev(pk *p, const one_xguid *rev)
{
    BLK_IN(p, pk);
    size_t i;
    for (i = 0; i < p->nrm; i++)
        if (xeq(&p->rm[i].rev, rev)) {
            const delem *e = find_elem(p, &p->rm[i].map, DE_REVISION_MANIFEST);
            if (e) return e;
        }
    for (i = 0; i < p->nel; i++) {
        rhead r;
        /* a manifest that cannot be read is not the one sought, and its
         * reason is not the read's: the reason is put back */
        const struct dsc$descriptor *keep = p->why;
        if (p->el[i].type != DE_REVISION_MANIFEST) continue;
        if (rev_head(p, &p->el[i], &r) && xeq(&r.id, rev)) { p->why = keep; return &p->el[i]; }
        p->why = keep;
    }
    return (const delem *) 0;
}

/* ---- objects ---------------------------------------------------------------- */

/*
* Function: group_decl
*
* Description: One declaration of an object group ([MS-FSSHTTPB] 2.2.1.12.6.1,
*              .2): an object's identity and partition - and for a BLOB
*              declaration the BLOB's identity, which is read past - into the
*              group's table of declarations.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-08  Bruli       Claude       Its stream object's range kept (for the writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_decl(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    gdecl g;
    void *t;
    (void) ctx;
    if (h->type != SO_OBJ_DECL && h->type != SO_BLOB_DECL) return 1;
    mem_fill(&g, 0, sizeof g);
    /* where the whole declaration lies, for the writer, which copies the
     * declarations of the partitions it leaves as they are byte for byte */
    g.at = h->hdr;
    if (!so_skip(p, h, 1, &g.end)) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &g.key);
    if (h->type == SO_BLOB_DECL) {
        g.blob = 1;
        c_xguid(p, &c, &g.blobid);
    }
    g.part = c_cu64(p, &c);
    /* the size and the two reference counts that follow are not needed: the
     * data says its own size, and its arrays their own counts */
    if (c.bad) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
    t = grow(p, p->gd, &p->capgd, p->ngd, sizeof(gdecl));
    if (!t) { PK_WHY(p, "out of memory"); return 0; }
    p->gd = (gdecl *) t;
    mem_move(&p->gd[p->ngd++], &g, sizeof g);
    return 1;
}

/*
* Function: skip_xguids
*
* Description: Pass over an Extended GUID Array, checking every entry.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void skip_xguids(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    size_t k = c_count(p, c), i;
    for (i = 0; i < k && !c->bad; i++) {
        one_xguid g;
        c_xguid(p, c, &g);
    }
}

/*
* Function: skip_cells
*
* Description: Pass over a Cell ID Array, checking every entry.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      const           IN
*       c          cur *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void skip_cells(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    size_t k = c_count(p, c), i;
    for (i = 0; i < k && !c->bad; i++) {
        cellid x;
        c_cell(p, c, &x);
    }
}

/*
* Function: group_datum
*
* Description: One datum of an object group ([MS-FSSHTTPB] 2.2.1.12.6.4, .5):
*              where its object references and cell references begin, and then
*              its bytes (Object Data), the BLOB it names (Object Data BLOB
*              Reference), or nothing (Excluded Data, whose bytes the package
*              does not carry) - into the group's table of data.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-08  Bruli       Claude       Its stream object's range and the arrays' end kept (for the writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_datum(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    gdata g;
    void *t;
    (void) ctx;
    if (h->type != SO_OBJ_DATA && h->type != SO_EXCLUDED && h->type != SO_BLOB_REF) return 1;
    mem_fill(&g, 0, sizeof g);
    g.kind = h->type;
    /* the whole datum, for the writer (as in group_decl) */
    g.at = h->hdr;
    if (!so_skip(p, h, 1, &g.end)) { PK_WHY(p, "packaging: an object's data is malformed"); return 0; }
    cur_init(p, &c, h->at, h->at + h->len);
    g.refs = c.at;
    skip_xguids(p, &c);
    g.cells = c.at;
    skip_cells(p, &c);
    if (h->type == SO_OBJ_DATA) {
        /* a Binary Item: its length, then its bytes, which must lie within
         * this stream object */
        uint64_t len;
        g.lenat = c.at;
        len = c_cu64(p, &c);
        if (!c.bad && len > (uint64_t) (c.end - c.at)) c.bad = 1;
        g.data = c.at;
        g.len = c.bad ? 0 : (size_t) len;
    } else if (h->type == SO_BLOB_REF) {
        c_xguid(p, &c, &g.blob);
    }
    if (c.bad) { PK_WHY(p, "packaging: an object's data is malformed"); return 0; }
    if (h->type == SO_EXCLUDED) p->st.excluded++;
    t = grow(p, p->gv, &p->capgv, p->ngv, sizeof(gdata));
    if (!t) { PK_WHY(p, "out of memory"); return 0; }
    p->gv = (gdata *) t;
    mem_move(&p->gv[p->ngv++], &g, sizeof g);
    return 1;
}

/*
* Function: group_part
*
* Description: A part of an object group: its declarations and its data are
*              read into the two tables; the hash and the object metadata are
*              not needed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    (void) ctx;
    if (h->type == SO_DECLS && h->compound)
        return so_each(p, h->at + h->len, SO_DECLS, group_decl, (void *) 0, (size_t *) 0);
    if (h->type == SO_DATAS && h->compound)
        return so_each(p, h->at + h->len, SO_DATAS, group_datum, (void *) 0, (size_t *) 0);
    return 1;
}

/*
* Function: blob_part
*
* Description: The Object Data BLOB part of an Object Data BLOB data element
*              ([MS-FSSHTTPB] 2.2.1.12.8): where its bytes are.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Binary Item length stripped (as SharePoint writes it)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int blob_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    one_fcr *f = (one_fcr *) ctx;
    cur c;
    uint64_t k;
    if (h->type != SO_BLOB || h->compound) return 1;
    /* SharePoint writes the bytes as a Binary Item: a compact length, then
     * that many bytes - a section kept by SharePoint 2019 has the length
     * 2,095,720 in front of a JPEG of 2,095,720 bytes, inside a stream
     * object of 2,095,723. The specification's "a byte stream" reads like
     * the bare bytes, so both are taken: the length is stripped when it is
     * exactly what follows it, and otherwise the bytes are the whole. */
    f->stp = (uint64_t) h->at;
    f->cb = (uint64_t) h->len;
    cur_init(p, &c, h->at, h->at + h->len);
    k = c_cu64(p, &c);
    if (!c.bad && k == (uint64_t) (c.end - c.at)) {
        f->stp = (uint64_t) c.at;
        f->cb = k;
    }
    return 1;
}

/* a fragment of a data element ([MS-FSSHTTPB] 2.2.1.12.7) */
typedef struct {
    one_xguid of;                /* the data element it is a piece of       */
    uint64_t  total;             /* that element's size                      */
    uint64_t  start, len;        /* where in it this piece goes, its size    */
    size_t    data;              /* where the piece is in the image          */
    int       seen;
} frag;

/*
* Function: frag_part
*
* Description: The Data Element Fragment part of a fragment data element: the
*              identity of the data element it is a piece of, that element's
*              size, the File Chunk Reference (start and length, two compact
*              integers) of the piece within it, and the piece's bytes, which
*              must be that long and lie within this stream object.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int frag_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    frag *f = (frag *) ctx;
    cur c;
    if (h->type != SO_FRAGMENT || h->compound) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &f->of);
    f->total = c_cu64(p, &c);
    f->start = c_cu64(p, &c);
    f->len = c_cu64(p, &c);
    if (c.bad || f->len > (uint64_t) (c.end - c.at)) { PK_WHY(p, "packaging: a data element fragment is malformed"); return 0; }
    f->data = c.at;
    f->seen = 1;
    return 1;
}

/*
* Function: piece_blob
*
* Description: The bytes of the data element id put together from its
*              fragments, into a block of the zone (found is 0 if the package
*              has no fragment of it). The block is the size the fragments give
*              for the element - which every fragment must give alike, and
*              which cannot be more than the bytes of the image, the pieces
*              being in it - and each piece is put at its place within it; one
*              that would reach past the end refuses the whole. Pieces that do
*              not cover the element leave it incomplete, and it is not used.
*              The block is then read as what was cut up: a whole Object Data
*              BLOB data element (its bytes), an Object Data BLOB stream object
*              (its bytes), or else the bytes themselves. A block in use stays
*              in the zone, as the document's picture.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                -               IN/OUT
*       id         one_xguid *         const           IN
*       out        dsc64$descriptor *  -               OUT
*       found      int *               -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int piece_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *found)
{
    BLK_IN(p, pk);
    uint8_t *buf = (uint8_t *) 0;
    uint64_t total = 0, covered = 0;
    size_t i;
    pk q;
    soh h;
    one_fcr f;
    *found = 0;
    dsc64_init(out);
    for (i = 0; i < p->nel; i++) {
        frag fr;
        if (p->el[i].type != DE_FRAGMENT) continue;
        mem_fill(&fr, 0, sizeof fr);
        if (!so_each(p, p->el[i].body, SO_DATA_ELEMENT, frag_part, &fr, (size_t *) 0)) goto bad;
        /* a piece of id: the fragment names it, or - read the other way -
         * the fragment element carries its identity */
        if (!fr.seen || (!xeq(&fr.of, id) && !xeq(&p->el[i].id, id))) continue;
        *found = 1;
        if (!buf) {
            if (fr.total == 0 || fr.total > (uint64_t) p->n) { PK_WHY(p, "packaging: a fragmented data element has an impossible size"); goto bad; }
            total = fr.total;
            buf = (uint8_t *) zalloc(p->zone, (size_t) total);
            if (!buf) { PK_WHY(p, "out of memory"); return 0; }
            mem_fill(buf, 0, (size_t) total);
        }
        if (fr.total != total || fr.start > total || fr.len > total - fr.start) {
            PK_WHY(p, "packaging: a data element fragment does not fit its element");
            goto bad;
        }
        mem_move(buf + fr.start, p->d + fr.data, (size_t) fr.len);
        covered += fr.len;
    }
    if (!buf) return 1;
    if (covered < total) { zfree(p->zone, buf); return 1; }       /* incomplete: no picture */

    /* the whole, read with a reader of its own over the block */
    mem_fill(&q, 0, sizeof q);
    blk_init(&q.blk, pk_BID, sizeof q);
    q.d = buf;
    q.n = (size_t) total;
    q.zone = p->zone;
    f.stp = 0;
    f.cb = total;
    if (soh_read(&q, 0, &h) && !h.end) {
        if (h.type == SO_DATA_ELEMENT && h.compound) {
            cur c;
            one_xguid eid;
            uint64_t t;
            cur_init(&q, &c, h.at, h.at + h.len);
            c_xguid(&q, &c, &eid);
            c_serial(&q, &c);
            t = c_cu64(&q, &c);
            f.cb = 0;
            if (!c.bad && t == DE_BLOB) so_each(&q, h.at + h.len, SO_DATA_ELEMENT, blob_part, &f, (size_t *) 0);
        } else if (h.type == SO_BLOB && !h.compound) {
            f.stp = (uint64_t) h.at;
            f.cb = (uint64_t) h.len;
        }
    }
    if (!f.cb) { zfree(p->zone, buf); return 1; }
    /* buf is the zone's from here on: the picture is a view of it */
    dsc64_view(out, buf + f.stp, f.cb);
    return 1;
bad:
    if (buf) zfree(p->zone, buf);
    return 0;
}

/*
* Function: find_blob
*
* Description: The bytes of the Object Data BLOB id, as a view: of its data
*              element in the image, or - where the package carries it in Data
*              Element Fragments - of the block piece_blob puts them together
*              in (pieced set). 1 with an empty view if the package has
*              neither; 0 only for a malformed package (the reason is set).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                -               IN/OUT
*       id         one_xguid *         const           IN
*       out        dsc64$descriptor *  -               OUT
*       pieced     int *               -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int find_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *pieced)
{
    BLK_IN(p, pk);
    const delem *b;
    one_fcr f;
    int found = 0;
    dsc64_init(out);
    *pieced = 0;
    if (xnull(id)) return 1;
    b = find_elem(p, id, DE_BLOB);
    if (b) {
        f.stp = 0;
        f.cb = 0;
        if (!so_each(p, b->body, SO_DATA_ELEMENT, blob_part, &f, (size_t *) 0)) return 0;
        if (f.cb) {
            dsc64_part(out, &p->file, f.stp, f.cb);
            return 1;
        }
    }
    if (!piece_blob(p, id, out, &found)) return 0;
    *pieced = found && out->dsc64$q_length != 0;
    return 1;
}

/*
* Function: find_part
*
* Description: The index in the group's tables of the declaration of key in
*              partition part (a BLOB declaration if blob), whose datum is of
*              kind; (size_t) -1 if there is none.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         const           IN
*       key        one_xguid *  const           IN
*       part       uint64_t     -               IN
*       blob       int          -               IN
*       kind       uint32_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_part(const pk *p, const one_xguid *key, uint64_t part, int blob, uint32_t kind)
{
    BLK_IN(p, pk);
    size_t i;
    for (i = 0; i < p->ngd; i++)
        if (p->gd[i].part == part && (int) p->gd[i].blob == blob && p->gv[i].kind == kind &&
            xeq(&p->gd[i].key, key))
            return i;
    return (size_t) -1;
}

/*
* Function: decode_refs
*
* Description: The Extended GUID Array at at, decoded into the scratch table xs
*              with the null entries left out ([MS-ONESTORE] 2.7.8: "ignore
*              nulls"); their number in *count. 0 if the array is malformed or
*              the zone has no room.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       at         size_t    -               IN
*       end        size_t    -               IN
*       count      size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_refs(pk *p, size_t at, size_t end, size_t *count)
{
    BLK_IN(p, pk);
    cur c;
    size_t k, i, m = 0;
    *count = 0;
    cur_init(p, &c, at, end);
    k = c_count(p, &c);
    if (c.bad) return 0;
    if (k > p->capxs) {
        /* sized to the count, which c_count has bounded by the bytes left */
        one_xguid *t = (one_xguid *) zalloc(p->zone, k * sizeof(one_xguid));
        if (!t) { PK_WHY(p, "out of memory"); return 0; }
        if (p->xs) zfree(p->zone, p->xs);
        p->xs = t;
        p->capxs = k;
    }
    for (i = 0; i < k; i++) {
        c_xguid(p, &c, &p->xs[m]);
        if (c.bad) return 0;
        if (!xnull(&p->xs[m])) m++;
    }
    *count = m;
    return 1;
}

/*
* Function: decode_cells
*
* Description: The Cell ID Array at at ([MS-FSSHTTPB] 2.2.1.13), decoded into
*              the scratch table cs: of each Cell ID the object space it names
*              (its second Extended GUID - the identity a space is handed on
*              under, read_cell), with the entries that name no space left out,
*              as null object references are. Their number in *count. 0 if the
*              array is malformed or the zone has no room.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       at         size_t    -               IN
*       end        size_t    -               IN
*       count      size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the pages a page series names)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_cells(pk *p, size_t at, size_t end, size_t *count)
{
    BLK_IN(p, pk);
    cur c;
    size_t k, i, m = 0;
    *count = 0;
    cur_init(p, &c, at, end);
    k = c_count(p, &c);
    if (c.bad) return 0;
    if (k > p->capcs) {
        /* sized to the count, which c_count has bounded by the bytes left */
        one_xguid *t = (one_xguid *) zalloc(p->zone, k * sizeof(one_xguid));
        if (!t) { PK_WHY(p, "out of memory"); return 0; }
        if (p->cs) zfree(p->zone, p->cs);
        p->cs = t;
        p->capcs = k;
    }
    for (i = 0; i < k; i++) {
        cellid x;
        c_cell(p, &c, &x);
        if (c.bad) return 0;
        if (xnull(&x.b)) continue;
        mem_move(&p->cs[m++], &x.b, sizeof x.b);
    }
    *count = m;
    return 1;
}

/*
* Function: enqueue_cell
*
* Description: Put the object space x on the list of spaces to read, unless it
*              is there already (read or waiting) or names no space.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       x          cellid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int enqueue_cell(pk *p, const cellid *x)
{
    BLK_IN(p, pk);
    size_t i;
    void *t;
    if (xnull(&x->b)) return 1;
    for (i = 0; i < p->nq; i++)
        if (xeq(&p->q[i].a, &x->a) && xeq(&p->q[i].b, &x->b)) return 1;
    t = grow(p, p->q, &p->capq, p->nq, sizeof(cellid));
    if (!t) { PK_WHY(p, "out of memory"); return 0; }
    p->q = (cellid *) t;
    mem_move(&p->q[p->nq++], x, sizeof *x);
    return 1;
}

/*
* Function: emit_object
*
* Description: Hand the object of the group's i-th declaration (partition 1,
*              its property set) to the sink: with the JCID from its partition
*              4 twin, the identities it references, and - for a file data
*              object - the bytes of the BLOB its partition 2 declaration names
*              ([MS-ONESTORE] 2.7.6), and the object spaces it references. An
*              object whose JCID is not in the group is passed over: without it
*              the model could not give it a kind. The object is also noted,
*              with where its references are, for the order of the spaces read
*              after this one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       i          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       BLOB by either identity, or from fragments
*   2026-12-06  Bruli       Claude       The object spaces it references handed on
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int emit_object(pk *p, size_t i)
{
    BLK_IN(p, pk);
    const gdecl *dcl = &p->gd[i];
    const gdata *dat = &p->gv[i];
    one_pkg_object o;
    size_t j, nrefs, nspaces, k;
    void *t;

    j = find_part(p, &dcl->key, PART_JCID, 0, SO_OBJ_DATA);
    if (j == (size_t) -1 || p->gv[j].len < 4) return 1;
    mem_fill(&o, 0, sizeof o);
    blk_init(&o.blk, one_pkg_object_BID, sizeof o);
    mem_move(&o.key, &dcl->key, sizeof o.key);
    o.jcid = (uint32_t) p->d[p->gv[j].data] | ((uint32_t) p->d[p->gv[j].data + 1] << 8) |
             ((uint32_t) p->d[p->gv[j].data + 2] << 16) | ((uint32_t) p->d[p->gv[j].data + 3] << 24);
    o.pset.stp = (uint64_t) dat->data;
    o.pset.cb = (uint64_t) dat->len;
    if (!decode_refs(p, dat->refs, dat->cells, &nrefs)) {
        PK_WHY(p, "packaging: an object's references are malformed");
        return 0;
    }
    o.refs = p->xs;
    o.nrefs = nrefs;
    /* the object spaces it references: a page series names its pages so
     * (onemodel.c, which takes a section's pages from them) */
    if (!decode_cells(p, dat->cells, p->n, &nspaces)) {
        PK_WHY(p, "packaging: an object's references are malformed");
        return 0;
    }
    o.spaces = p->cs;
    o.nspaces = nspaces;
    dsc64_init(&o.blob);
    if (o.jcid & JCID_IS_FILE_DATA) {
        p->st.files++;
        k = find_part(p, &dcl->key, PART_FILE, 1, SO_BLOB_REF);
        if (k != (size_t) -1) {
            /* the BLOB the reference names; failing that, the one its
             * declaration names - the two "MUST" be the same, and one that is
             * not carried is looked for under the other */
            /* a picture that cannot be had is a picture not shown, not a
             * section not shown: what a failed look-up gives as a reason is
             * not the read's */
            const struct dsc$descriptor *keep = p->why;
            int pieced = 0;
            if (!find_blob(p, &p->gv[k].blob, &o.blob, &pieced) || !o.blob.dsc64$q_length) {
                p->why = keep;
                if (!find_blob(p, &p->gd[k].blobid, &o.blob, &pieced)) dsc64_init(&o.blob);
            }
            p->why = keep;
            if (o.blob.dsc64$q_length) {
                p->st.files_bytes++;
                if (pieced) p->st.files_pieced++;
            }
        }
    }
    p->st.objects++;
    if (!p->sink->object(p->user, &o)) { PK_WHY(p, "stopped by the reader's caller"); return 0; }

    /* noted for the order of the spaces: a later revision's declaration of
     * the same object replaces the earlier note, as it replaces the object */
    for (k = 0; k < p->npo; k++)
        if (xeq(&p->po[k].key, &dcl->key)) break;
    if (k == p->npo) {
        t = grow(p, p->po, &p->cappo, p->npo, sizeof(pobj));
        if (!t) { PK_WHY(p, "out of memory"); return 0; }
        p->po = (pobj *) t;
        p->npo++;
    }
    mem_move(&p->po[k].key, &dcl->key, sizeof dcl->key);
    p->po[k].refs = dat->refs;
    p->po[k].cells = dat->cells;
    return 1;
}

/*
* Function: read_group
*
* Description: Read the object group e and hand on its objects. Its
*              declarations and its data are two lists in the same order
*              ([MS-FSSHTTPB] 2.2.1.12.6); a group whose lists do not pair up
*              - in number, or a BLOB declaration against an object's data -
*              is refused rather than paired wrongly.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       e          delem *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_group(pk *p, const delem *e)
{
    BLK_IN(p, pk);
    size_t i;
    p->ngd = 0;
    p->ngv = 0;
    if (!so_each(p, e->body, SO_DATA_ELEMENT, group_part, (void *) 0, (size_t *) 0)) return 0;
    if (p->ngd != p->ngv) { PK_WHY(p, "packaging: an object group's declarations and data do not pair up"); return 0; }
    for (i = 0; i < p->ngd; i++)
        if ((p->gd[i].blob != 0) != (p->gv[i].kind == SO_BLOB_REF)) {
            PK_WHY(p, "packaging: an object group's declarations and data do not pair up");
            return 0;
        }
    for (i = 0; i < p->ngd; i++)
        if (!p->gd[i].blob && p->gd[i].part == PART_DATA && p->gv[i].kind == SO_OBJ_DATA)
            if (!emit_object(p, i)) return 0;
    return 1;
}

/*
* Function: rev_body_part
*
* Description: A part of a revision manifest after its head: a root declare
*              (the content root is noted; an encryption key root means the
*              section is password-protected, which is refused by name) or an
*              object group reference, whose group is read at once - so the
*              groups are read in the order the revision lists them.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_body_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    (void) ctx;
    cur_init(p, &c, h->at, h->at + h->len);
    if (h->type == SO_RM_ROOT) {
        one_xguid root, obj;
        c_xguid(p, &c, &root);
        c_xguid(p, &c, &obj);
        if (c.bad) { PK_WHY(p, "packaging: a root of a revision manifest is malformed"); return 0; }
        if (xis(&root, ROLE_ENCRYPTION, K_REV_ROOT)) {
            PK_WHY(p, "the section is password-protected (encrypted), which this reader cannot show");
            return 0;
        }
        if (xis(&root, ROLE_CONTENT, K_REV_ROOT)) { mem_move(&p->root, &obj, sizeof obj); p->has_root = 1; }
    } else if (h->type == SO_RM_GROUP) {
        one_xguid g;
        const delem *e;
        c_xguid(p, &c, &g);
        if (c.bad) { PK_WHY(p, "packaging: an object group reference is malformed"); return 0; }
        /* a group the package does not carry is not read: the objects of the
         * others still are */
        e = find_elem(p, &g, DE_OBJECT_GROUP);
        if (e && !read_group(p, e)) return 0;
    }
    return 1;
}

/*
* Function: cur_part
*
* Description: The Cell Manifest Current Revision part of a cell manifest
*              ([MS-FSSHTTPB] 2.2.1.12.4): the revision the space shows.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cur_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    if (h->type != SO_CM_CURRENT) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, (one_xguid *) ctx);
    if (c.bad) { PK_WHY(p, "packaging: a cell manifest is malformed"); return 0; }
    return 1;
}

/* ---- object spaces ------------------------------------------------------- */

/*
* Function: walk_from
*
* Description: The walk of order_cells from the object start: depth first, each
*              object's cell references put on the list in their order, then
*              its object references walked, the first first. An explicit stack
*              of object indexes, not recursion, so that a deep or cyclic graph
*              from the file cannot exhaust the C stack; seen makes each
*              object's references taken once.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          pk *             -               IN/OUT
*       start      size_t           -               IN
*       seen       unsigned char *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int walk_from(pk *p, size_t start, unsigned char *seen)
{
    BLK_IN(p, pk);
    size_t nstk = 0;
    void *t = grow(p, p->stk, &p->capstk, nstk, sizeof(size_t));
    if (!t) { PK_WHY(p, "out of memory"); return 0; }
    p->stk = (size_t *) t;
    p->stk[nstk++] = start;
    while (nstk) {
        size_t o = p->stk[--nstk], nrefs, r, k, m;
        cur c;
        if (seen[o]) continue;
        seen[o] = 1;
        /* its cell references, in their order (the array was checked when
         * the group was read; a cursor checks it again) */
        cur_init(p, &c, p->po[o].cells, p->n);
        k = c_count(p, &c);
        for (m = 0; m < k && !c.bad; m++) {
            cellid x;
            c_cell(p, &c, &x);
            if (!c.bad && !enqueue_cell(p, &x)) return 0;
        }
        /* its object references, pushed last first so that the first is
         * walked first */
        if (!decode_refs(p, p->po[o].refs, p->n, &nrefs)) continue;
        for (r = nrefs; r-- > 0; ) {
            size_t j;
            for (j = 0; j < p->npo; j++) if (xeq(&p->po[j].key, &p->xs[r])) break;
            if (j == p->npo || seen[j]) continue;
            t = grow(p, p->stk, &p->capstk, nstk, sizeof(size_t));
            if (!t) { PK_WHY(p, "out of memory"); return 0; }
            p->stk = (size_t *) t;
            p->stk[nstk++] = j;
        }
    }
    return 1;
}

/*
* Function: order_cells
*
* Description: After an object space is read, put the spaces its objects
*              reference on the list in the order a reader of the space meets
*              them: from its content root, depth first (for a section: the
*              page series, then each series' pages, in the section's order).
*              Objects that walk does not reach add theirs after, in the order
*              they were declared, so no referenced space is left out.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int order_cells(pk *p)
{
    BLK_IN(p, pk);
    unsigned char *seen;
    size_t i;
    int ok = 1;
    if (!p->npo) return 1;
    seen = (unsigned char *) zalloc(p->zone, p->npo);
    if (!seen) { PK_WHY(p, "out of memory"); return 0; }
    mem_fill(seen, 0, p->npo);
    if (p->has_root)
        for (i = 0; i < p->npo; i++)
            if (xeq(&p->po[i].key, &p->root)) { ok = walk_from(p, i, seen); break; }
    for (i = 0; ok && i < p->npo; i++)
        if (!seen[i]) ok = walk_from(p, i, seen);
    zfree(p->zone, seen);
    return ok;
}

/*
* Function: read_cell
*
* Description: Read the object space x: its cell manifest (through the storage
*              index; the cell of the default context, whatever context the
*              reference names - the other contexts are a page's version
*              history, not what is shown), its current revision, the revisions
*              that one builds on back to the first, and then those revisions'
*              object groups from the first forwards, so that a later
*              declaration of an object comes after the one it replaces. A
*              space the package does not carry, or one already read, is passed
*              over.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       x          cellid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Default context first (SharePoint keeps versions)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_cell(pk *p, const cellid *x)
{
    BLK_IN(p, pk);
    size_t i, k, nchain = 0;
    const delem *cm, **chain;
    one_xguid rev;
    cmap *m = (cmap *) 0;

    /* The cell of the space x names, in the default context. A space has a
     * cell for each context it has revisions in ([MS-ONESTORE] 2.7.3), and
     * SharePoint keeps a page's version history in contexts of their own
     * (a page manifest references them); what a reader is shown is the
     * default context's, as the revision store's walk takes the default
     * context's revision. So whatever context a reference names, the
     * default context's cell of that space is read, and only a space that
     * has none falls back to the cell named (or, failing that, any of its
     * cells). Once a space is read, all its cells count as read. */
    for (i = 0; i < p->ncm; i++)
        if (xis(&p->cm[i].cell.a, 1, K_ROOT_DATA) && xeq(&p->cm[i].cell.b, &x->b)) { m = &p->cm[i]; break; }
    if (!m)
        for (i = 0; i < p->ncm; i++)
            if (xeq(&p->cm[i].cell.a, &x->a) && xeq(&p->cm[i].cell.b, &x->b)) { m = &p->cm[i]; break; }
    if (!m)
        for (i = 0; i < p->ncm; i++)
            if (xeq(&p->cm[i].cell.b, &x->b)) { m = &p->cm[i]; break; }
    if (!m || m->done) return 1;
    for (i = 0; i < p->ncm; i++)
        if (xeq(&p->cm[i].cell.b, &x->b)) p->cm[i].done = 1;
    cm = find_elem(p, &m->map, DE_CELL_MANIFEST);
    if (!cm) return 1;
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cm->body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) return 0;
    if (xnull(&rev)) return 1;                      /* a space with no revision yet */

    /* the chain, newest first; a revision met twice would make it a loop */
    chain = (const delem **) zalloc(p->zone, CHAIN_MAX * sizeof(const delem *));
    if (!chain) { PK_WHY(p, "out of memory"); return 0; }
    while (!xnull(&rev)) {
        rhead h;
        const delem *e = find_rev(p, &rev);
        if (!e) break;                               /* a base not carried: read what there is */
        for (k = 0; k < nchain; k++)
            if (chain[k] == e) { zfree(p->zone, (void *) chain); PK_WHY(p, "packaging: a revision builds on itself"); return 0; }
        if (nchain == CHAIN_MAX) { zfree(p->zone, (void *) chain); PK_WHY(p, "packaging: a revision chain is too long"); return 0; }
        if (!rev_head(p, e, &h)) { zfree(p->zone, (void *) chain); return 0; }
        chain[nchain++] = e;
        mem_move(&rev, &h.base, sizeof rev);
    }

    p->st.spaces++;
    if (!p->sink->space(p->user, &m->cell.b)) {
        zfree(p->zone, (void *) chain);
        PK_WHY(p, "stopped by the reader's caller");
        return 0;
    }
    p->npo = 0;
    p->has_root = 0;
    for (k = nchain; k-- > 0; )
        if (!so_each(p, chain[k]->body, SO_DATA_ELEMENT, rev_body_part, (void *) 0, (size_t *) 0)) {
            zfree(p->zone, (void *) chain);
            return 0;
        }
    zfree(p->zone, (void *) chain);
    return order_cells(p);
}

/* ---- the writer: a new revision in the packaging -------------------------- *
 *
 * What a save writes. For every object space (page) with edits: an object
 * group that declares the changed objects again, with their new property
 * sets; a revision manifest whose base is the space's current revision and
 * whose one object group is that group; a cell manifest that names the new
 * revision as current. Then a new storage index - the old one's mappings,
 * except that each edited space's cell now maps to its new cell manifest,
 * and a mapping for each new revision - and Packaging Start names it.
 * Everything else is copied byte for byte, in its order.
 *
 * Why that shape. It is the shape SharePoint itself keeps a page's changes
 * in - a section copied out of a SharePoint 2019 library shows it: a page's
 * cell manifest names a revision whose manifest names a base revision,
 * declares no root objects (the base chain's first revision does; the
 * reader takes the roots from there) and refers to exactly one object group,
 * which declares only the objects that changed, each as its JCID (partition
 * 4) and its property set (partition 1). A revision is never changed once
 * written ([MS-ONESTORE] 2.1.8, and a client that has synchronised it keeps
 * it), so an edit is a new revision on top, not new bytes in an old one.
 *
 * What is left out of the new package: the old storage index - a reader
 * that walked both would meet two mappings of an edited cell, and which
 * one wins would depend on the reader (onepkg's reader reads only the index
 * Packaging Start names; another may not) - and an old cell manifest that no
 * mapping names any more. The old revisions and their object groups stay:
 * the new revision is built on them. Bytes after Packaging End (a file from
 * SharePoint has zeros there) are not part of the format and are not
 * copied.
 *
 * Identities. The save draws one random GUID and numbers the new parts 1,
 * 2, 3 under it - OneNote names its new parts the same way, one GUID and
 * rising numbers (in the file above, a revision is {e913415f..., 24} and its
 * object group {e913415f..., 25}).
 *
 * Serial numbers. A data element and a storage index mapping carry a serial
 * number - a GUID and a number - where the source's storage index does. A
 * synchronising client uses them to know which parts it has seen already
 * ([MS-FSSHTTPB] 2.2.1.9; its knowledge is a range of numbers under each
 * GUID). The new parts are numbered 1, 2, 3 under a second GUID of the
 * save's own, not "the highest number so far + 1" under the GUID the file
 * uses: the server hands out numbers under its GUID, and a number taken
 * from the file could meanwhile have been given to another change - one
 * under a GUID nobody else uses cannot clash with anything.
 *
 * Encodings: every header and every compact number takes the shortest form
 * that holds its value, as SharePoint writes them (a stream object longer
 * than 32766 bytes, for one, has its length as a three-byte compact number
 * when that is enough).
 *
 * Not verified here: that SharePoint and OneNote accept the result. The
 * image is read back by the reader above; test on a copy of a notebook. */

/* the partitions of one object the writer carries over: [MS-ONESTORE] 2.7.6
 * defines three (1 the property set, 2 the file data, 4 the JCID) */
#define WPART_MAX 4u

/* a stream object of the package as the writer copies it: a data element
 * (type its data element type) or anything else (type 0, which no data
 * element has - copied all the same, since what is not understood is not
 * dropped) */
typedef struct {
    one_xguid     id;
    uint32_t      type;
    size_t        at, end;       /* the whole stream object, headers included */
    unsigned char serial;        /* a data element that carries a serial      */
    unsigned char drop;          /* not copied into the new package           */
} welem;

/* a mapping of the storage index: where it lies, and for a cell mapping its
 * Cell ID (copied as it is) and the cell manifest it names */
typedef struct {
    uint32_t  type;              /* SO_SI_CELL, SO_SI_REVISION or another     */
    size_t    at, end;           /* the stream object, header included        */
    size_t    own, cell_end;     /* SO_SI_CELL: its own data, and where its
                                  * Cell ID ends                              */
    cellid    cell;
    one_xguid map;               /* SO_SI_CELL: the cell manifest it names    */
    size_t    by;                /* SO_SI_CELL: 1 + the edited space whose new
                                  * cell manifest it names instead; 0: copied */
} wmap;

/* one partition of an edited object: its declaration and its datum */
typedef struct {
    uint64_t part;
    size_t   decl_at, decl_end;
    size_t   data_at, data_end;
} wpart;

/* an edited object, as the group that declares it last has it */
typedef struct {
    size_t   sp;                 /* its space (pkw.sp)                        */
    wpart    parts[WPART_MAX];   /* its partitions, in that group's order     */
    size_t   nparts;
    size_t   main;               /* which of them is partition 1              */
    uint64_t nref, ncell;        /* partition 1's two reference counts        */
    size_t   arrays_at, arrays_end; /* its Extended GUID and Cell ID arrays   */
    size_t   pset_at, pset_len;  /* and its property set                      */
    int      found;
} wobj;

/* an object space that gets a new revision */
typedef struct {
    one_xguid osid;
    size_t    map;               /* its cell's mapping (pkw.wm)               */
    one_xguid rev;               /* its current revision: the new one's base  */
    one_xguid cm_old;            /* its current cell manifest                 */
    uint32_t  n_group, n_rid, n_rman, n_cman;   /* its new parts: numbers
                                  * under the save's GUID                     */
} wspace;

typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    pk       p;                  /* the source, parsed as the reader parses it */
    const one_pkg_edit *ed;      /* the edits (the caller's)                   */
    size_t   ned;
    welem   *el;  size_t nel, capel;
    wmap    *wm;  size_t nwm, capwm;
    wspace  *sp;  size_t nsp;
    wobj    *ob;                 /* one per edit, in the edits' order          */
    size_t   pkg_at, pkg_body;   /* the data element package: its start
                                  * header, and where its first element is     */
    uint8_t  schema[16];
    int      serials;            /* the new parts carry serial numbers         */
    uint8_t  gid[16];            /* the save's GUID for identities ...         */
    uint8_t  gser[16];           /* ... and the one for serial numbers         */
    uint32_t n_si;               /* the new storage index's number             */
    uint64_t ser;                /* the last serial number given               */
    struct dsc64$descriptor out; /* the new image, in the writing pass         */
    int      writing;            /* 0 while sizing                             */
    size_t   len;                /* the image so far                           */
    unsigned int st;             /* ONE_S_OK, or the first failure             */
} pkw;
#define pkw_BID BLK$K_PKW

/* the first failure's status and reason are kept (PK_WHY keeps the first
 * reason, so a reason a reading step gave survives the more general one
 * its caller adds) */
#define W_FAIL(w, status, text) \
    do { if ((w)->st == ONE_S_OK) (w)->st = (status); PK_WHY(&(w)->p, text); } while (0)

/*
* Function: w_elem
*
* Description: One stream object of the data element package, for the writer:
*              where it lies, and for a data element its identity, its type and
*              whether it carries a serial number. A data element also goes
*              into the reader's table (find_elem, find_rev). so_each's
*              callback.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_elem(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    welem e;
    void *a;
    mem_fill(&e, 0, sizeof e);
    e.at = h->hdr;
    if (!so_skip(p, h, 1, &e.end)) { PK_WHY(p, "packaging: a compound stream object has no proper end"); return 0; }
    if (h->type == SO_DATA_ELEMENT && h->compound) {
        cur c;
        delem d;
        uint64_t t;
        cur_init(p, &c, h->at, h->at + h->len);
        c_xguid(p, &c, &e.id);
        /* a serial number is one byte 0 (none) or 0x80 and 24 bytes */
        e.serial = (unsigned char) (!c.bad && c.at < c.end && p->d[c.at] == 0x80u);
        c_serial(p, &c);
        t = c_cu64(p, &c);
        if (c.bad) { PK_WHY(p, "packaging: a data element's own fields are malformed"); return 0; }
        e.type = t > 0xFFFFu ? 0xFFFFu : (uint32_t) t;
        if (!e.type) e.type = 0xFFFFu;       /* 0 marks "not a data element" */
        mem_fill(&d, 0, sizeof d);
        mem_move(&d.id, &e.id, sizeof d.id);
        d.type = e.type;
        d.body = h->at + h->len;
        a = grow(p, p->el, &p->capel, p->nel, sizeof(delem));
        if (!a) { PK_WHY(p, "out of memory"); return 0; }
        p->el = (delem *) a;
        mem_move(&p->el[p->nel++], &d, sizeof d);
    }
    a = grow(p, w->el, &w->capel, w->nel, sizeof(welem));
    if (!a) { PK_WHY(p, "out of memory"); return 0; }
    w->el = (welem *) a;
    mem_move(&w->el[w->nel++], &e, sizeof e);
    return 1;
}

/*
* Function: w_map
*
* Description: One mapping of the storage index, for the writer: where it lies
*              and, for a cell mapping, where its Cell ID ends and which cell
*              manifest it names; and into the reader's tables as well
*              (index_map), which find_rev looks revisions up in. so_each's
*              callback.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_map(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    wmap m;
    void *a;
    mem_fill(&m, 0, sizeof m);
    m.type = h->type;
    m.at = h->hdr;
    if (!so_skip(p, h, 1, &m.end)) { PK_WHY(p, "packaging: a mapping of the storage index is malformed"); return 0; }
    if (h->type == SO_SI_CELL) {
        cur c;
        cur_init(p, &c, h->at, h->at + h->len);
        m.own = c.at;
        c_cell(p, &c, &m.cell);
        m.cell_end = c.at;
        c_xguid(p, &c, &m.map);
        if (c.bad) { PK_WHY(p, "packaging: a cell mapping of the storage index is malformed"); return 0; }
    }
    if (!index_map(p, h, (void *) 0)) return 0;
    a = grow(p, w->wm, &w->capwm, w->nwm, sizeof(wmap));
    if (!a) { PK_WHY(p, "out of memory"); return 0; }
    w->wm = (wmap *) a;
    mem_move(&w->wm[w->nwm++], &m, sizeof m);
    return 1;
}

/*
* Function: w_group
*
* Description: Read the object group e of the space sp and note, for each
*              edited object of that space the group declares, its partitions
*              as this group has them. The reader takes an object from every
*              group that declares its property set (partition 1) as object
*              data and holds its JCID (partition 4) too, a later such group
*              replacing an earlier one (read_group, emit_object); the writer
*              notes the same declaration, so what it redeclares is what the
*              reader showed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       sp         size_t    -               IN
*       e          delem *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_group(pkw *w, size_t sp, const delem *e)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    size_t i, j, k;
    p->ngd = 0;
    p->ngv = 0;
    if (!so_each(p, e->body, SO_DATA_ELEMENT, group_part, (void *) 0, (size_t *) 0)) return 0;
    if (p->ngd != p->ngv) { PK_WHY(p, "packaging: an object group's declarations and data do not pair up"); return 0; }
    for (k = 0; k < w->ned; k++) {
        wobj *o = &w->ob[k];
        const one_xguid *key = &w->ed[k].key;
        if (o->sp != sp) continue;
        /* the group's last declaration of the object's property set (the
         * reader hands on each in turn, so the last one is what it showed) */
        for (i = p->ngd; i-- > 0; )
            if (!p->gd[i].blob && p->gd[i].part == PART_DATA && p->gv[i].kind == SO_OBJ_DATA &&
                xeq(&p->gd[i].key, key)) break;
        if (i == (size_t) -1) continue;
        /* without a JCID in the same group the reader passes the object over
         * (emit_object): then this group is not where it came from either */
        j = find_part(p, key, PART_JCID, 0, SO_OBJ_DATA);
        if (j == (size_t) -1 || p->gv[j].len < 4) continue;

        o->nparts = 0;
        o->found = 1;
        for (j = 0; j < p->ngd; j++) {
            wpart *t;
            if (!xeq(&p->gd[j].key, key)) continue;
            if (o->nparts == WPART_MAX) {
                W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: an edited object has more partitions than the writer carries over");
                return 0;
            }
            t = &o->parts[o->nparts];
            t->part = p->gd[j].part;
            t->decl_at = p->gd[j].at;
            t->decl_end = p->gd[j].end;
            t->data_at = p->gv[j].at;
            t->data_end = p->gv[j].end;
            if (j == i) {
                /* partition 1: the declaration's reference counts are kept,
                 * since the new property set references exactly what the old
                 * one did (the model replaces values, not references) - read
                 * here from the declaration itself, past its identity, its
                 * partition and its size */
                soh dh;
                cur c;
                if (!soh_read(p, p->gd[j].at, &dh)) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
                cur_init(p, &c, dh.at, dh.at + dh.len);
                {
                    one_xguid skip;
                    c_xguid(p, &c, &skip);
                }
                (void) c_cu64(p, &c);
                (void) c_cu64(p, &c);
                o->nref = c_cu64(p, &c);
                o->ncell = c_cu64(p, &c);
                if (c.bad) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
                o->main = o->nparts;
                o->arrays_at = p->gv[j].refs;
                o->arrays_end = p->gv[j].lenat;
                o->pset_at = p->gv[j].data;
                o->pset_len = p->gv[j].len;
            }
            o->nparts++;
        }
    }
    return 1;
}

/* what w_rev_part needs: the writer and the space being read */
typedef struct { pkw *w; size_t sp; } wctx;

/*
* Function: w_rev_part
*
* Description: A part of a revision manifest, for the writer: each object group
*              it refers to is read (w_group), as rev_body_part does for the
*              reader. so_each's callback.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       h          soh *     const           IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_rev_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    const wctx *x = (const wctx *) ctx;
    one_xguid g;
    const delem *e;
    cur c;
    if (h->type != SO_RM_GROUP) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &g);
    if (c.bad) { PK_WHY(p, "packaging: an object group reference is malformed"); return 0; }
    /* a group the package does not carry is passed over, as by the reader */
    e = find_elem(p, &g, DE_OBJECT_GROUP);
    return !e || w_group(x->w, x->sp, e);
}

/*
* Function: w_space
*
* Description: Find, for the edited space k, what its new revision builds on:
*              the cell the reader reads (its cell in the default context),
*              that cell's manifest and current revision, and - walking the
*              revision chain from its first revision forwards, as read_cell
*              does - the declaration of each edited object that the reader
*              showed.
*
*              A space without a cell in the default context is refused: the
*              reader then reads another of its cells, chosen by the reference
*              that led to the space, and the writer would have to guess which.
*              Real files give every space such a cell.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       k          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_space(pkw *w, size_t k)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    wspace *s = &w->sp[k];
    const delem *cm, **chain;
    one_xguid rev;
    size_t i, n, nchain = 0;
    wctx x;
    int ok = 1;

    for (i = 0; i < w->nwm; i++)
        if (w->wm[i].type == SO_SI_CELL && xis(&w->wm[i].cell.a, 1, K_ROOT_DATA) && xeq(&w->wm[i].cell.b, &s->osid))
            break;
    if (i == w->nwm) { W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: an edited page has no cell in the default context"); return 0; }
    s->map = i;
    mem_move(&s->cm_old, &w->wm[i].map, sizeof s->cm_old);
    cm = find_elem(p, &s->cm_old, DE_CELL_MANIFEST);
    if (!cm) { W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page's cell manifest is missing"); return 0; }
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cm->body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) return 0;
    if (xnull(&rev)) { W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page has no revision"); return 0; }
    mem_move(&s->rev, &rev, sizeof rev);

    /* the chain, newest first, bounded and without repeats (read_cell) */
    chain = (const delem **) zalloc(p->zone, CHAIN_MAX * sizeof(const delem *));
    if (!chain) { W_FAIL(w, ONE_E_NOMEM, "out of memory"); return 0; }
    while (!xnull(&rev)) {
        rhead h;
        const delem *e = find_rev(p, &rev);
        if (!e) break;
        for (n = 0; n < nchain; n++)
            if (chain[n] == e) { PK_WHY(p, "packaging: a revision builds on itself"); ok = 0; break; }
        if (!ok) break;
        if (nchain == CHAIN_MAX) { PK_WHY(p, "packaging: a revision chain is too long"); ok = 0; break; }
        if (!rev_head(p, e, &h)) { ok = 0; break; }
        chain[nchain++] = e;
        mem_move(&rev, &h.base, sizeof rev);
    }
    if (ok && !nchain) { W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page's current revision is missing"); ok = 0; }
    x.w = w;
    x.sp = k;
    for (n = nchain; ok && n-- > 0; )
        ok = so_each(p, chain[n]->body, SO_DATA_ELEMENT, w_rev_part, &x, (size_t *) 0);
    zfree(p->zone, (void *) chain);
    return ok;
}

/* ---- the writer's encoders ---------------------------------------------------- *
 * Every store goes through w_dx, which in the sizing pass only counts and
 * in the writing pass stores with dsc64_put - checked against the length
 * the sizing pass measured. A failure is sticky (W_FAIL), so the emission
 * below reads as straight-line stores. */

/*
* Function: w_dx
*
* Description: Append a string to the new image (in the sizing pass: count its
*              length). A store the sized image cannot hold means the two
*              passes went different ways, and is refused.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       src        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_dx(pkw *w, const struct dsc64$descriptor *src)
{
    BLK_IN(w, pkw);
    DSC64_IN(src);
    size_t n = src->dsc64$pq_pointer ? (size_t) src->dsc64$q_length : 0;
    if (w->st != ONE_S_OK) return;
    if (w->writing && !dsc64_put(&w->out, (uint64_t) w->len, src)) {
        W_FAIL(w, ONE_E_CORRUPT, "internal: write outside the sized image");
        return;
    }
    w->len += n;
}

/*
* Function: w_bytes
*
* Description: Append n bytes built in a local array (a header, a number, a
*              GUID): the one place in the writer where an address and a length
*              are put together, into a descriptor.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       w          pkw *      -               IN/OUT
*       b          uint8_t *  const           IN
*       n          size_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_bytes(pkw *w, const uint8_t *b, size_t n)
{
    BLK_IN(w, pkw);
    struct dsc64$descriptor v;
    dsc64_view(&v, b, n);
    w_dx(w, &v);
}

/*
* Function: w_src
*
* Description: Append n bytes of the SOURCE image from offset off. dsc64_part
*              clamps to the source, so a piece that is not all there comes out
*              shorter - refused: every piece copied was found by the parse,
*              inside the file.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       off        size_t    -               IN
*       n          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_src(pkw *w, size_t off, size_t n)
{
    BLK_IN(w, pkw);
    struct dsc64$descriptor v;
    dsc64_part(&v, &w->p.file, (uint64_t) off, (uint64_t) n);
    if (v.dsc64$q_length != (uint64_t) n) { W_FAIL(w, ONE_E_CORRUPT, "a copied piece lies outside the source image"); return; }
    w_dx(w, &v);
}

/*
* Function: sz_cu64
*
* Description: The length of v as a compact unsigned 64-bit integer
*              ([MS-FSSHTTPB] 2.2.1.1) in its shortest form: one byte for 0 and
*              for values below 2^7, k bytes for values below 2^(7k) up to k =
*              7, and nine bytes (0x80 and eight bytes) beyond.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t sz_cu64(uint64_t v)
{
    size_t k;
    for (k = 1; k <= 7; k++)
        if (v < ((uint64_t) 1 << (7u * k))) return k;
    return 9;
}

/*
* Function: w_cu64
*
* Description: Append v as a compact unsigned 64-bit integer, in the form
*              sz_cu64 measures. In the k-byte forms the lowest set bit marks
*              the width - bit k-1 - and the value sits above it, which is how
*              c_cu64 reads it back; zero is the single byte 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       v          uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_cu64(pkw *w, uint64_t v)
{
    BLK_IN(w, pkw);
    uint8_t b[9];
    size_t k = sz_cu64(v), i;
    if (k == 9) {
        b[0] = 0x80u;
        for (i = 0; i < 8; i++) b[1 + i] = (uint8_t) (v >> (8u * i));
        w_bytes(w, b, 9);
        return;
    }
    if (v) v = (v << k) | ((uint64_t) 1 << (k - 1));
    for (i = 0; i < k; i++) b[i] = (uint8_t) (v >> (8u * i));
    w_bytes(w, b, k);
}

/*
* Function: sz_xguid
*
* Description: The length of g as an Extended GUID ([MS-FSSHTTPB] 2.2.1.7) in
*              its shortest form: one byte for the null one, else the GUID's 16
*              bytes after a number of 1, 2 or 3 bytes (5, 10 or 17 bits) or,
*              for a larger number, 0x80 and four bytes.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       g          one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t sz_xguid(const one_xguid *g)
{
    if (xnull(g)) return 1;
    if (g->n < 0x20u) return 17;
    if (g->n < 0x400u) return 18;
    if (g->n < 0x20000u) return 19;
    return 21;
}

/*
* Function: w_xguid
*
* Description: Append g as an Extended GUID, in the form sz_xguid measures; the
*              type bits are those c_xguid tells the forms apart by.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       g          one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_xguid(pkw *w, const one_xguid *g)
{
    BLK_IN(w, pkw);
    uint8_t b[5];
    uint32_t v;
    size_t k;
    if (xnull(g)) { b[0] = 0; w_bytes(w, b, 1); return; }
    if (g->n < 0x20u)          { v = (g->n << 3) | 0x04u; k = 1; }
    else if (g->n < 0x400u)    { v = (g->n << 6) | 0x20u; k = 2; }
    else if (g->n < 0x20000u)  { v = (g->n << 7) | 0x40u; k = 3; }
    else {
        b[0] = 0x80u;
        b[1] = (uint8_t) g->n; b[2] = (uint8_t) (g->n >> 8);
        b[3] = (uint8_t) (g->n >> 16); b[4] = (uint8_t) (g->n >> 24);
        w_bytes(w, b, 5);
        w_bytes(w, g->guid, 16);
        return;
    }
    b[0] = (uint8_t) v; b[1] = (uint8_t) (v >> 8); b[2] = (uint8_t) (v >> 16);
    w_bytes(w, b, k);
    w_bytes(w, g->guid, 16);
}

/*
* Function: xg_of
*
* Description: The save's identity number n: its GUID (pkw.gid) and n.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        const           IN
*       x          one_xguid *  -               OUT
*       n          uint32_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xg_of(const pkw *w, one_xguid *x, uint32_t n)
{
    BLK_IN(w, pkw);
    mem_move(x->guid, w->gid, 16);
    x->n = n;
}

/*
* Function: sz_serial
*
* Description: The length of the serial numbers the new parts carry: 25 bytes
*              (0x80, a GUID, a number) where the source's storage index
*              carries one, else the one byte 0 of "none".
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t sz_serial(const pkw *w)
{
    BLK_IN(w, pkw);
    return w->serials ? 25u : 1u;
}

/*
* Function: w_serial
*
* Description: Append the next serial number: the save's serial GUID (pkw.gser)
*              and the next number, or "none" where the source's parts carry
*              none ([MS-FSSHTTPB] 2.2.1.9).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_serial(pkw *w)
{
    BLK_IN(w, pkw);
    uint8_t b[9];
    size_t i;
    if (!w->serials) { b[0] = 0; w_bytes(w, b, 1); return; }
    w->ser++;
    b[0] = 0x80u;
    w_bytes(w, b, 1);
    w_bytes(w, w->gser, 16);
    for (i = 0; i < 8; i++) b[i] = (uint8_t) (w->ser >> (8u * i));
    w_bytes(w, b, 8);
}

/*
* Function: w_start
*
* Description: Append a stream object start header ([MS-FSSHTTPB] 2.2.1.5.1,
*              .2): the 16-bit form where the type fits six bits and the length
*              seven, else the 32-bit form, whose length field holds up to
*              32766 and 32767 means "a compact number with the length
*              follows".
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       type       uint32_t  -               IN
*       compound   int       -               IN
*       len        size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_start(pkw *w, uint32_t type, int compound, size_t len)
{
    BLK_IN(w, pkw);
    uint8_t b[4];
    uint32_t v, c = compound ? 1u : 0u;
    if (type <= 0x3Fu && len <= 127u) {
        v = (c << 2) | (type << 3) | ((uint32_t) len << 9);
        b[0] = (uint8_t) v; b[1] = (uint8_t) (v >> 8);
        w_bytes(w, b, 2);
        return;
    }
    v = 2u | (c << 2) | ((type & 0x3FFFu) << 3) | ((uint32_t) (len < 32767u ? len : 32767u) << 17);
    b[0] = (uint8_t) v; b[1] = (uint8_t) (v >> 8); b[2] = (uint8_t) (v >> 16); b[3] = (uint8_t) (v >> 24);
    w_bytes(w, b, 4);
    if (len >= 32767u) w_cu64(w, (uint64_t) len);
}

/*
* Function: w_end
*
* Description: Append a stream object end header: one byte where the type fits
*              six bits, else two ([MS-FSSHTTPB] 2.2.1.5.3, .4) - the
*              packaging's own end is the two bytes 0x1EB.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       type       uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_end(pkw *w, uint32_t type)
{
    BLK_IN(w, pkw);
    uint8_t b[2];
    uint32_t v;
    if (type <= 0x3Fu) { b[0] = (uint8_t) ((type << 2) | 1u); w_bytes(w, b, 1); return; }
    v = (type << 2) | 3u;
    b[0] = (uint8_t) v; b[1] = (uint8_t) (v >> 8);
    w_bytes(w, b, 2);
}

/*
* Function: w_elem_start
*
* Description: Append the start of a new data element of the given type,
*              numbered n under the save's GUID: its compound header and its
*              own fields - identity, serial number, type ([MS-FSSHTTPB]
*              2.2.1.12.1).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       n          uint32_t  -               IN
*       type       uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_elem_start(pkw *w, uint32_t n, uint32_t type)
{
    BLK_IN(w, pkw);
    one_xguid id;
    xg_of(w, &id, n);
    w_start(w, SO_DATA_ELEMENT, 1, sz_xguid(&id) + sz_serial(w) + sz_cu64(type));
    w_xguid(w, &id);
    w_serial(w);
    w_cu64(w, (uint64_t) type);
}

/*
* Function: w_group_out
*
* Description: Append the new object group of the space k: every edited object
*              of the space with all the partitions it had in the group that
*              declared it last - each copied as it was, except the property
*              set (partition 1), whose declaration gets the new size and whose
*              datum gets the new set behind the object's own Extended GUID and
*              Cell ID arrays, copied as they were ([MS-FSSHTTPB] 2.2.1.12.6).
*              The declarations come first, then the data in the same order:
*              the i-th datum belongs to the i-th declaration.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       k          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_group_out(pkw *w, size_t k)
{
    BLK_IN(w, pkw);
    size_t j, i, plen;
    w_elem_start(w, w->sp[k].n_group, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (j = 0; j < w->ned; j++) {
        const wobj *o = &w->ob[j];
        const one_xguid *key = &w->ed[j].key;
        if (o->sp != k) continue;
        plen = (size_t) w->ed[j].pset.dsc64$q_length;
        for (i = 0; i < o->nparts; i++) {
            const wpart *t = &o->parts[i];
            if (i != o->main) { w_src(w, t->decl_at, t->decl_end - t->decl_at); continue; }
            w_start(w, SO_OBJ_DECL, 0, sz_xguid(key) + sz_cu64(PART_DATA) + sz_cu64(plen) +
                                       sz_cu64(o->nref) + sz_cu64(o->ncell));
            w_xguid(w, key);
            w_cu64(w, PART_DATA);
            w_cu64(w, (uint64_t) plen);
            w_cu64(w, o->nref);
            w_cu64(w, o->ncell);
        }
    }
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (j = 0; j < w->ned; j++) {
        const wobj *o = &w->ob[j];
        if (o->sp != k) continue;
        plen = (size_t) w->ed[j].pset.dsc64$q_length;
        for (i = 0; i < o->nparts; i++) {
            const wpart *t = &o->parts[i];
            if (i != o->main) { w_src(w, t->data_at, t->data_end - t->data_at); continue; }
            w_start(w, SO_OBJ_DATA, 0, (o->arrays_end - o->arrays_at) + sz_cu64(plen) + plen);
            w_src(w, o->arrays_at, o->arrays_end - o->arrays_at);
            w_cu64(w, (uint64_t) plen);
            w_dx(w, &w->ed[j].pset);
        }
    }
    w_end(w, SO_DATAS);
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_emit
*
* Description: Append the whole new image (see "the writer" above for what and
*              why): the source's header, a Packaging Start that names the new
*              storage index, the source's data elements less the dropped ones,
*              the new parts of each edited space - object group, revision
*              manifest, cell manifest - and the new storage index, then the
*              ends of the package and of the packaging. Run twice: once to
*              size the image, once to write it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit(pkw *w)
{
    BLK_IN(w, pkw);
    one_xguid si, x, y;
    size_t i, k;

    w->len = 0;
    w->ser = 0;
    w_src(w, 0, PKG_HDR);
    xg_of(w, &si, w->n_si);
    w_start(w, SO_PACKAGING, 1, sz_xguid(&si) + 16u);
    w_xguid(w, &si);
    w_bytes(w, w->schema, 16);
    /* the package's start header and its reserved byte, as the source has them */
    w_src(w, w->pkg_at, w->pkg_body - w->pkg_at);
    for (i = 0; i < w->nel; i++)
        if (!w->el[i].drop) w_src(w, w->el[i].at, w->el[i].end - w->el[i].at);

    for (k = 0; k < w->nsp; k++) {
        const wspace *s = &w->sp[k];
        w_group_out(w, k);
        /* the revision: its identity and its base, then its one group; no
         * root declares - the base chain's first revision has them */
        xg_of(w, &x, s->n_rid);
        xg_of(w, &y, s->n_group);
        w_elem_start(w, s->n_rman, DE_REVISION_MANIFEST);
        w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s->rev));
        w_xguid(w, &x);
        w_xguid(w, &s->rev);
        w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
        w_xguid(w, &y);
        w_end(w, SO_DATA_ELEMENT);
        /* the cell: the new revision is its current one */
        w_elem_start(w, s->n_cman, DE_CELL_MANIFEST);
        w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
        w_xguid(w, &x);
        w_end(w, SO_DATA_ELEMENT);
    }

    /* the storage index: the old mappings in their order, an edited cell's
     * now naming its new cell manifest (its Cell ID copied as it was), then
     * the new revisions' mappings */
    w_elem_start(w, w->n_si, DE_STORAGE_INDEX);
    for (i = 0; i < w->nwm; i++) {
        const wmap *m = &w->wm[i];
        if (!m->by) { w_src(w, m->at, m->end - m->at); continue; }
        xg_of(w, &x, w->sp[m->by - 1].n_cman);
        w_start(w, SO_SI_CELL, 0, (m->cell_end - m->own) + sz_xguid(&x) + sz_serial(w));
        w_src(w, m->own, m->cell_end - m->own);
        w_xguid(w, &x);
        w_serial(w);
    }
    for (k = 0; k < w->nsp; k++) {
        xg_of(w, &x, w->sp[k].n_rid);
        xg_of(w, &y, w->sp[k].n_rman);
        w_start(w, SO_SI_REVISION, 0, sz_xguid(&x) + sz_xguid(&y) + sz_serial(w));
        w_xguid(w, &x);
        w_xguid(w, &y);
        w_serial(w);
    }
    w_end(w, SO_DATA_ELEMENT);
    w_end(w, SO_PACKAGE);
    w_end(w, SO_PACKAGING);
}

/*
* Function: w_guid
*
* Description: A fresh random GUID from rnd, made a version-4 one (the version
*              nibble is the high nibble of byte 7 and the variant the top bits
*              of byte 8, in the stored byte order) so that it cannot collide
*              with a GUID built from a time or a name. 0 if rnd has no bytes.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       rnd        one_rand_fn  -               IN
*       g          uint8_t[16]  -               OUT
*
* Side effects: Calls rnd, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_guid(one_rand_fn rnd, uint8_t g[16])
{
    struct dsc$descriptor room;     /* the 16 bytes, as the generator takes them */
    mem_fill(g, 0, 16);
    dsc_view(&room, g, 16);
    if (!rnd(&room)) return 0;
    g[7] = (uint8_t) ((g[7] & 0x0Fu) | 0x40u);
    g[8] = (uint8_t) ((g[8] & 0x3Fu) | 0x80u);
    return 1;
}

/* ---- the public calls ------------------------------------------------------ */

/*
* Function: one_pkg_is
*
* Description: 1 if file is in the server packaging: a OneNote guidFileType and
*              the packaging's guidFileFormat ([MS-ONESTORE] 2.8.1). Only the
*              first 64 bytes are looked at; the rest is one_pkg_read's.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_pkg_is(const struct dsc64$descriptor *file)
{
    DSC64_IN_OPT(file);
    const uint8_t *d;
    if (!file || !file->dsc64$pq_pointer || file->dsc64$q_length < PKG_HDR) return 0;
    d = (const uint8_t *) file->dsc64$pq_pointer;
    if (!mem_eq(d, K_TYPE_ONE, 16) && !mem_eq(d, K_TYPE_TOC, 16)) return 0;
    return mem_eq(d + OFF_FORMAT, K_FORMAT, 16);
}

/*
* Function: one_pkg_read
*
* Description: Read the packaged section file and hand its object spaces and
*              objects to sink (onepkg.h says in which order). First the
*              envelope - Packaging Start, whose cell schema must be a OneNote
*              one, and the data element package inside it - and all data
*              elements are recorded; then the spaces are read from the root
*              space on, and last any the storage index has that nothing
*              referenced (the header cell excepted: it holds the file's
*              identity, not content). Returns 1, or 0 with a reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       sink       one_pkg_sink *      const           IN
*       user       void *              -               IN/OUT
*       stats      one_pkg_stats *     -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-08  Bruli       Claude       The named storage index noted for index_elem
*
* Copyright: (C) Bruli, 2026
*
*/
int one_pkg_read(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                 void *user, one_pkg_stats *stats, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pk p;
    soh h;
    cur c;
    one_xguid si;
    uint8_t schema[16];
    size_t pos, i;
    int ok = 0;

    if (!one_pkg_is(file)) { ONE_WHY(why, "not a OneNote file in the server packaging"); return 0; }
    if (!sink || !sink->space || !sink->object) { ONE_WHY(why, "no reader to hand the objects to"); return 0; }
    mem_fill(&p, 0, sizeof p);
    blk_init(&p.blk, pk_BID, sizeof p);
    dsc64_part(&p.file, file, 0, file->dsc64$q_length);
    p.d = (const uint8_t *) p.file.dsc64$pq_pointer;
    /* a size_t holds any length that can be in memory */
    p.n = (size_t) p.file.dsc64$q_length;
    p.zone = zone;
    p.sink = sink;
    p.user = user;

    /* Packaging Start ([MS-ONESTORE] 2.8.1): its own data is the storage
     * index's Extended GUID and the cell schema */
    if (!soh_read(&p, PKG_HDR, &h) || h.end || !h.compound || h.type != SO_PACKAGING) {
        PK_WHY(&p, "packaging: Packaging Start is missing");
        goto done;
    }
    cur_init(&p, &c, h.at, h.at + h.len);
    c_xguid(&p, &c, &si);
    c_bytes(&p, &c, schema, 16);
    if (c.bad) { PK_WHY(&p, "packaging: Packaging Start is malformed"); goto done; }
    mem_move(&p.si, &si, sizeof si);
    if (!mem_eq(schema, K_SCHEMA_ONE, 16) && !mem_eq(schema, K_SCHEMA_TOC, 16)) {
        PK_WHY(&p, "packaging: the cell schema is not a OneNote one");
        goto done;
    }
    /* the data element package: its own data is one reserved byte */
    pos = h.at + h.len;
    if (!soh_read(&p, pos, &h) || h.end || !h.compound || h.type != SO_PACKAGE) {
        PK_WHY(&p, "packaging: the data element package is missing");
        goto done;
    }
    /* the byte belongs to the header's own data (its length is 1); should a
     * writer leave it out of the length, it is still passed over - a 0 can
     * begin no stream object a package holds (a data element's header
     * begins 0x0C) */
    pos = h.at + h.len;
    if (h.len == 0 && pos < p.n && p.d[pos] == 0) pos++;
    if (!so_each(&p, pos, SO_PACKAGE, index_elem, (void *) 0, (size_t *) 0)) goto done;
    if (!p.has_data) { PK_WHY(&p, "packaging: the storage manifest names no root object space"); goto done; }

    /* the header cell holds no content: marked read, so neither the walk nor
     * the sweep below hands it on */
    if (p.has_header)
        for (i = 0; i < p.ncm; i++)
            if (xeq(&p.cm[i].cell.a, &p.header_cell.a) && xeq(&p.cm[i].cell.b, &p.header_cell.b))
                p.cm[i].done = 1;
    if (!enqueue_cell(&p, &p.data_cell)) goto done;
    /* p.nq grows while this runs: a space read adds the ones it references */
    for (i = 0; i < p.nq; i++) {
        cellid x;
        mem_move(&x, &p.q[i], sizeof x);
        if (!read_cell(&p, &x)) goto done;
    }
    for (i = 0; i < p.ncm; i++) {
        cellid x;
        mem_move(&x, &p.cm[i].cell, sizeof x);
        if (!p.cm[i].done && !read_cell(&p, &x)) goto done;
    }
    ok = 1;
done:
    if (p.el) zfree(zone, p.el);
    if (p.cm) zfree(zone, p.cm);
    if (p.rm) zfree(zone, p.rm);
    if (p.gd) zfree(zone, p.gd);
    if (p.gv) zfree(zone, p.gv);
    if (p.xs) zfree(zone, p.xs);
    if (p.cs) zfree(zone, p.cs);
    if (p.po) zfree(zone, p.po);
    if (p.q) zfree(zone, p.q);
    if (p.stk) zfree(zone, p.stk);
    if (stats) mem_move(stats, &p.st, sizeof p.st);
    if (!ok) {
        if (!p.why) PK_WHY(&p, "packaging: the file could not be read");
        if (why) *why = p.why;
    }
    return ok;
}

/*
* Function: one_pkg_append
*
* Description: Write a new image of the packaged section file with the edits
*              saved as one new revision per object space they are in (see "the
*              writer" above, and onepkg.h). out receives the image as a 64-bit
*              string allocated in zone with LIB$GET_VM_64 (dsc64_get1), which
*              goes back with dsc64_free1(out, zone) or with the zone; it is
*              emptied first and stays empty on failure. The source is not
*              changed. Returns ONE_S_OK or a failure with a reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       edits      one_pkg_edit *      const           IN
*       nedits     size_t              -               IN
*       rnd        one_rand_fn         -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_append(unsigned int zone, const struct dsc64$descriptor *file,
                            const one_pkg_edit *edits, size_t nedits, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    soh h;
    cur c;
    one_xguid si;
    const delem *e;
    size_t i, j, k, pos, sized;
    uint32_t n;

    if (!out) { ONE_WHY(why, "no place for the new image"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !edits || !nedits || !rnd) { ONE_WHY(why, "nothing to write, or no random source for new GUIDs"); return ONE_E_BADARG; }
    for (k = 0; k < nedits; k++) DSC64_IN(&edits[k].pset);
    if (!one_pkg_is(file)) { ONE_WHY(why, "not a OneNote file in the server packaging"); return ONE_E_BADARG; }

    mem_fill(&w, 0, sizeof w);
    blk_init(&w.blk, pkw_BID, sizeof w);
    blk_init(&w.p.blk, pk_BID, sizeof w.p);
    dsc64_init(&w.out);
    w.st = ONE_S_OK;
    dsc64_part(&w.p.file, file, 0, file->dsc64$q_length);
    w.p.d = (const uint8_t *) w.p.file.dsc64$pq_pointer;
    w.p.n = (size_t) w.p.file.dsc64$q_length;
    w.p.zone = zone;
    w.ed = edits;
    w.ned = nedits;
    /* one_pkg_is has seen the first 64 bytes: a section's or a table of
     * contents' file type. The writer writes sections. */
    if (!mem_eq(w.p.d, K_TYPE_ONE, 16)) {
        ONE_WHY(why, "only a section is written, not a notebook's table of contents");
        return ONE_E_UNSUPPORTED;
    }

    /* Packaging Start and the data element package, as one_pkg_read finds
     * them; the writer also notes where the package's first element begins */
    if (!soh_read(&w.p, PKG_HDR, &h) || h.end || !h.compound || h.type != SO_PACKAGING) {
        W_FAIL(&w, ONE_E_CORRUPT, "packaging: Packaging Start is missing");
        goto done;
    }
    cur_init(&w.p, &c, h.at, h.at + h.len);
    c_xguid(&w.p, &c, &si);
    c_bytes(&w.p, &c, w.schema, 16);
    if (c.bad) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: Packaging Start is malformed"); goto done; }
    if (!mem_eq(w.schema, K_SCHEMA_ONE, 16)) { W_FAIL(&w, ONE_E_UNSUPPORTED, "packaging: the cell schema is not a section's"); goto done; }
    mem_move(&w.p.si, &si, sizeof si);
    pos = h.at + h.len;
    w.pkg_at = pos;
    if (!soh_read(&w.p, pos, &h) || h.end || !h.compound || h.type != SO_PACKAGE) {
        W_FAIL(&w, ONE_E_CORRUPT, "packaging: the data element package is missing");
        goto done;
    }
    pos = h.at + h.len;
    if (h.len == 0 && pos < w.p.n && w.p.d[pos] == 0) pos++;
    w.pkg_body = pos;
    if (!so_each(&w.p, pos, SO_PACKAGE, w_elem, &w, (size_t *) 0)) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: the package cannot be read"); goto done; }

    /* the storage index Packaging Start names: its mappings are the new
     * index's, it is itself left out - with any copy under the same name */
    e = find_elem(&w.p, &si, DE_STORAGE_INDEX);
    if (!e) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: the storage index Packaging Start names is missing"); goto done; }
    for (i = 0; i < w.nel; i++)
        if (w.el[i].type == DE_STORAGE_INDEX && xeq(&w.el[i].id, &si)) {
            if (!w.el[i].drop) w.serials = w.el[i].serial;   /* the first: the one read */
            w.el[i].drop = 1;
        }
    if (!so_each(&w.p, e->body, SO_DATA_ELEMENT, w_map, &w, (size_t *) 0)) {
        W_FAIL(&w, ONE_E_CORRUPT, "packaging: the storage index cannot be read");
        goto done;
    }

    /* the edited spaces, in the order the edits first name them */
    w.sp = (wspace *) zalloc(zone, nedits * sizeof(wspace));
    w.ob = (wobj *) zalloc(zone, nedits * sizeof(wobj));
    if (!w.sp || !w.ob) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    mem_fill(w.sp, 0, nedits * sizeof(wspace));
    mem_fill(w.ob, 0, nedits * sizeof(wobj));
    for (k = 0; k < nedits; k++) {
        for (j = 0; j < k; j++)
            if (xeq(&edits[j].osid, &edits[k].osid) && xeq(&edits[j].key, &edits[k].key)) {
                W_FAIL(&w, ONE_E_BADARG, "an object is edited twice in one save");
                goto done;
            }
        for (i = 0; i < w.nsp; i++)
            if (xeq(&w.sp[i].osid, &edits[k].osid)) break;
        if (i == w.nsp) mem_move(&w.sp[w.nsp++].osid, &edits[k].osid, sizeof(one_xguid));
        w.ob[k].sp = i;
    }
    for (i = 0; i < w.nsp; i++)
        if (!w_space(&w, i)) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited page cannot be read"); goto done; }
    /* each object must be in its space's current state, and where the reader
     * found it: the property set the model rewrote is the one replaced */
    for (k = 0; k < nedits; k++) {
        const wobj *o = &w.ob[k];
        if (!o->found) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited object is not in its page's current revision"); goto done; }
        if ((uint64_t) o->pset_at != edits[k].pset_old.stp || (uint64_t) o->pset_len != edits[k].pset_old.cb) {
            W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited object is not where the reader found it");
            goto done;
        }
    }

    /* the cells that get new cell manifests, and the old manifests no
     * mapping names any more */
    for (i = 0; i < w.nsp; i++) w.wm[w.sp[i].map].by = i + 1;
    for (i = 0; i < w.nsp; i++) {
        for (k = 0; k < w.nwm; k++)
            if (w.wm[k].type == SO_SI_CELL && !w.wm[k].by && xeq(&w.wm[k].map, &w.sp[i].cm_old)) break;
        if (k < w.nwm) continue;
        for (k = 0; k < w.nel; k++)
            if (w.el[k].type == DE_CELL_MANIFEST && xeq(&w.el[k].id, &w.sp[i].cm_old)) w.el[k].drop = 1;
    }

    /* the save's two GUIDs and the numbers of the new parts */
    if (!w_guid(rnd, w.gid) || !w_guid(rnd, w.gser)) { W_FAIL(&w, ONE_E_BADARG, "no random bytes for a new GUID"); goto done; }
    n = 0;
    for (i = 0; i < w.nsp; i++) {
        w.sp[i].n_group = ++n;
        w.sp[i].n_rid = ++n;
        w.sp[i].n_rman = ++n;
        w.sp[i].n_cman = ++n;
    }
    w.n_si = ++n;

    /* size, allocate, write */
    w.writing = 0;
    w_emit(&w);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    w.writing = 1;
    w_emit(&w);
    if (w.st == ONE_S_OK && w.len != sized) W_FAIL(&w, ONE_E_CORRUPT, "internal: the two passes of the writer disagree");
    if (w.st == ONE_S_OK) {
        /* the string is the caller's now (a descriptor, 24 bytes: moved) */
        mem_move(out, &w.out, sizeof *out);
        dsc64_init(&w.out);
    }
done:
    if (w.out.dsc64$pq_pointer) dsc64_free1(&w.out, zone);
    if (w.p.el) zfree(zone, w.p.el);
    if (w.p.cm) zfree(zone, w.p.cm);
    if (w.p.rm) zfree(zone, w.p.rm);
    if (w.p.gd) zfree(zone, w.p.gd);
    if (w.p.gv) zfree(zone, w.p.gv);
    if (w.el) zfree(zone, w.el);
    if (w.wm) zfree(zone, w.wm);
    if (w.sp) zfree(zone, w.sp);
    if (w.ob) zfree(zone, w.ob);
    if (w.st != ONE_S_OK && why) *why = w.p.why;
    return w.st;
}
