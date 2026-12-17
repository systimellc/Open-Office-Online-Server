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
#include "wopiblk.h"   /* the server's control block ids */
#include "onerev.h"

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
    SO_SI_REVISION = 0x0D, SO_SI_CELL = 0x0E, SO_SI_MANIFEST = 0x11, SO_PACKAGE = 0x15, SO_OBJ_DATA = 0x16,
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

/* ---- cobalt (MS-FSSHTTPB requests and responses; "a cobalt answer" below has
 * the layouts) */

/* stream object types of a response and of a request ([MS-FSSHTTPB]
 * 2.2.1.5.2) */
enum {
    SO_RESPONSE = 0x062, SO_SUBRESPONSE = 0x041, SO_QC_RESPONSE = 0x05F, SO_ERROR = 0x04D,
    SO_ERR_CELL = 0x066, SO_ERR_PROTOCOL = 0x04B, SO_ERR_WIN32 = 0x049, SO_ERR_HRESULT = 0x052,
    SO_PUT_RESPONSE = 0x087,
    SO_REQUEST = 0x040, SO_USER_AGENT = 0x05D, SO_UA_GUID = 0x055, SO_UA_VERSION = 0x04F,
    SO_SUBREQUEST = 0x042, SO_PUT_CHANGES = 0x05A
};
#define COBALT_HDR     12u   /* the two versions and the signature            */
#define REQ_QUERY_CHANGES 2u /* Request Type of a Query Changes (2.2.1.6)     */
#define REQ_PUT_CHANGES   5u /* ... and of a Put Changes                       */

/* the signature of a response, as its eight bytes are stored (little-endian) */
static const uint8_t K_RESPONSE_SIG[8] = { 0x9D, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
/* ... and of a request */
static const uint8_t K_REQUEST_SIG[8] = { 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
/* this client's User Agent GUID, {F6C7E7B4-5B26-4E1B-9C64-3A0D8F2E91A5}, as
 * stored, and its version, 1: the same as in the request the service sends
 * to read a section (src/common/wopi.c, k_cobalt_query) - one client to the
 * host's log. The test host checks that the two agree. */
static const uint8_t K_USER_AGENT[16] = {
    0xB4,0xE7,0xC7,0xF6, 0x26,0x5B, 0x1B,0x4E, 0x9C,0x64, 0x3A,0x0D,0x8F,0x2E,0x91,0xA5 };
#define USER_AGENT_VERSION 1u
/* The flags of a Put Changes ([MS-FSSHTTPB] 2.2.2.1.4, bit 0 first): those of
 * the specification's own example request (4.3) - D, Favor Coherency Failure
 * Over Not Found: should a data element the change builds on be gone, the
 * host reports a coherency failure, which the service answers by reading the
 * section again, rather than "not found"; and G, Return Complete Knowledge If
 * Possible, which a host ignores. Not A (Imply Null Expected if No Mapping):
 * the request names an expected storage index. Not H (Last Writer Wins On
 * Next Change): a change made after this one is checked as this one is. */
#define PUT_FLAGS 0x48u
/* Error Type GUIDs of a Response Error (2.2.3.2), as stored */
static const uint8_t K_ERR_CELL[16] = {
    0x56,0xA7,0x66,0x5A, 0xCE,0x87, 0x90,0x42, 0xA3,0x8B, 0xC6,0x1C,0x5B,0xA0,0x5A,0x67 };
static const uint8_t K_ERR_PROTOCOL[16] = {
    0xBF,0xAE,0xFE,0x7A, 0x3D,0x03, 0x28,0x48, 0x9C,0x31, 0x39,0x77,0xAF,0xE5,0x82,0x49 };
static const uint8_t K_ERR_WIN32[16] = {
    0x11,0x90,0xC3,0x32, 0x39,0x6E, 0xC6,0x46, 0xAB,0x78, 0xDB,0x41,0x92,0x9D,0x67,0x9E };
static const uint8_t K_ERR_HRESULT[16] = {
    0xF2,0xC8,0x54,0x84, 0x01,0xE4, 0x5A,0x40, 0xA1,0x98, 0xA1,0x0B,0x69,0x91,0xB5,0x6E };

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

/* the envelope of a cobalt answer: the writer reads the same answer as the
 * reader ("a cobalt answer", below) */
static int cobalt_envelope(pk *p, size_t *pkg);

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
    unsigned n_schema;           /* put: the storage manifests' schema GUIDs
                                  * seen (w_sm_schema)                         */
    int      serials;            /* the new parts carry serial numbers         */
    uint8_t  gid[16];            /* the save's GUID for identities ...         */
    uint8_t  gser[16];           /* ... and the one for serial numbers         */
    uint32_t n_si;               /* the new storage index's number             */
    uint64_t ser;                /* the last serial number given               */
    struct dsc64$descriptor out; /* the new image, in the writing pass         */
    int      put;                /* write a cobalt Put Changes request, not a
                                  * packaging (one_pkg_put_changes)            */
    size_t   si_el;              /* put: the storage index read, in el - sent
                                  * back as the expected storage index         */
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
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of w strict: NULL passed it, and no caller hands it one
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
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of w strict: NULL passed it, and no caller hands it one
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
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of w strict: NULL passed it, and no caller hands it one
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
* Function: w_elem_start_id
*
* Description: The start of a data element ([MS-FSSHTTPB] 2.2.1.12.1) whose
*              identity is id: its header, the identity, a serial number (where
*              the new parts carry them) and its type. Its stream objects
*              follow; w_end(w, SO_DATA_ELEMENT) ends it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       id         one_xguid *  const           IN
*       type       uint32_t     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: out of w_elem_start, for an identity not numbered under the GUID
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_elem_start_id(pkw *w, const one_xguid *id, uint32_t type)
{
    BLK_IN(w, pkw);
    w_start(w, SO_DATA_ELEMENT, 1, sz_xguid(id) + sz_serial(w) + sz_cu64(type));
    w_xguid(w, id);
    w_serial(w);
    w_cu64(w, (uint64_t) type);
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
    w_elem_start_id(w, &id, type);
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
* Function: w_put_head
*
* Description: The head of a Put Changes request ([MS-FSSHTTPB] 2.2.2): the two
*              versions (12, 11) and the request's signature; Request Start;
*              this client's User Agent (its GUID and version, the same as in
*              the request that reads a section, wopi.c); one sub-request (id
*              1, Put Changes, priority 0) whose Put Changes names the storage
*              index si of the package, the expected storage index expected
*              (null: none) and the flags; and the start of the data element
*              package with its reserved byte, written as the specification's
*              example has them (a cobalt answer's own start is not this
*              request's). The package's elements follow, then w_end of the
*              package and of the request.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       si         one_xguid *  const           IN
*       expected   one_xguid *  const           IN
*       flags      uint8_t      -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: out of w_emit_put, for a new section's request too
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_put_head(pkw *w, const one_xguid *si, const one_xguid *expected, uint8_t flags)
{
    BLK_IN(w, pkw);
    static const uint8_t versions[4] = { 12, 0, 11, 0 };   /* Protocol Version 12, Minimum 11 */
    uint8_t ver[4], zero = 0;
    ver[0] = (uint8_t) USER_AGENT_VERSION;
    ver[1] = ver[2] = ver[3] = 0;
    w_bytes(w, versions, 4);
    w_bytes(w, K_REQUEST_SIG, 8);
    w_start(w, SO_REQUEST, 1, 0);
    w_start(w, SO_USER_AGENT, 1, 0);
    w_start(w, SO_UA_GUID, 0, 16);
    w_bytes(w, K_USER_AGENT, 16);
    w_start(w, SO_UA_VERSION, 0, 4);
    w_bytes(w, ver, 4);
    w_end(w, SO_USER_AGENT);
    w_start(w, SO_SUBREQUEST, 1, sz_cu64(1u) + sz_cu64(REQ_PUT_CHANGES) + sz_cu64(0u));
    w_cu64(w, 1u);
    w_cu64(w, REQ_PUT_CHANGES);
    w_cu64(w, 0u);
    w_start(w, SO_PUT_CHANGES, 0, sz_xguid(si) + sz_xguid(expected) + 1u);
    w_xguid(w, si);
    w_xguid(w, expected);
    w_bytes(w, &flags, 1);
    w_end(w, SO_SUBREQUEST);
    w_start(w, SO_PACKAGE, 1, 1);
    w_bytes(w, &zero, 1);
}

/*
* Function: w_emit_put
*
* Description: The writer's other output, for a section read from a cobalt
*              answer: the Put Changes request ([MS-FSSHTTPB] 2.2.2.1.4) that
*              hands the host only what the save adds - in the shape of the
*              specification's example (4.3), which sends the data elements of
*              its change and a storage index with only the mappings that
*              change. Sizes when w->writing is 0, writes when 1, as w_emit.
*
*              The request: the two versions and the signature; Request Start;
*              the User Agent (this client's GUID and version, as the service's
*              read request has them); one sub-request - Request ID 1, Put
*              Changes, priority 0 - whose Put Changes names the new storage
*              index, the expected one and PUT_FLAGS; the data element package;
*              Request End. The package: per edited space its object group,
*              revision manifest and cell manifest, as w_emit writes them; the
*              new storage index, holding only the edited cells' mappings (each
*              now naming its new cell manifest, its Cell ID copied as it was)
*              and the new revisions' mappings; and the storage index the
*              answer named, copied as the host gave it.
*
*              Why that index goes back. It is the Expected Storage Index: the
*              host compares it with its own and answers coherency failure
*              (Cell Error 12) where they do not match - where the section
*              changed after it was read, by a OneNote user syncing it or
*              another server's save. A Put Changes without one (the example
*              names none) would let this save's cell mappings replace
*              revisions made meanwhile, and their changes would be gone from
*              the page. The specification says the expected index must be in
*              the package (else Cell Error 16): it is, byte for byte what the
*              host sent. On coherency failure the service reads the section
*              again and redoes the edits on what it then is (app.c).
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
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_put(pkw *w)
{
    BLK_IN(w, pkw);
    one_xguid si, x, y;
    size_t i, k;
    const welem *old = &w->el[w->si_el];

    w->len = 0;
    w->ser = 0;
    xg_of(w, &si, w->n_si);
    w_put_head(w, &si, &w->p.si, (uint8_t) PUT_FLAGS);
    for (k = 0; k < w->nsp; k++) {
        const wspace *s = &w->sp[k];
        w_group_out(w, k);
        xg_of(w, &x, s->n_rid);
        xg_of(w, &y, s->n_group);
        w_elem_start(w, s->n_rman, DE_REVISION_MANIFEST);
        w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s->rev));
        w_xguid(w, &x);
        w_xguid(w, &s->rev);
        w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
        w_xguid(w, &y);
        w_end(w, SO_DATA_ELEMENT);
        w_elem_start(w, s->n_cman, DE_CELL_MANIFEST);
        w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
        w_xguid(w, &x);
        w_end(w, SO_DATA_ELEMENT);
    }
    /* the new storage index: only what changes */
    w_elem_start(w, w->n_si, DE_STORAGE_INDEX);
    for (i = 0; i < w->nwm; i++) {
        const wmap *m = &w->wm[i];
        if (m->by) {
            xg_of(w, &x, w->sp[m->by - 1].n_cman);
            w_start(w, SO_SI_CELL, 0, (m->cell_end - m->own) + sz_xguid(&x) + sz_serial(w));
            w_src(w, m->own, m->cell_end - m->own);
            w_xguid(w, &x);
            w_serial(w);
        }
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
    /* the expected storage index: the one read, as the host sent it */
    w_src(w, old->at, old->end - old->at);
    w_end(w, SO_PACKAGE);
    w_end(w, SO_REQUEST);
}

/*
* Function: w_sm_schema
*
* Description: A part of a storage manifest, for the writer of a section read
*              from a cobalt answer (which has no Packaging Start to name the
*              cell schema): its schema GUID, if this part is it, goes to
*              w->schema and is counted; one that is not a section's ends the
*              walk with a reason - a notebook's table of contents is not
*              written here.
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
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_sm_schema(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    cur c;
    if (h->type == SO_SM_SCHEMA) {
        cur_init(p, &c, h->at, h->at + h->len);
        c_bytes(p, &c, w->schema, 16);
        if (c.bad || !mem_eq(w->schema, K_SCHEMA_ONE, 16)) {
            PK_WHY(p, "cobalt: the storage manifest is not a section's (schema GUID)");
            return 0;
        }
        w->n_schema++;
    }
    return 1;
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
* Function: pk_begin
*
* Description: The reader's state for one read of file: its block, a view of
*              the image, the zone its tables come from, and the sink the
*              objects go to (null where nothing of a section is read: the
*              answer to a Put Changes, one_cobalt_put_result). Everything else
*              starts at zero. Both forms read here - the packaging and a
*              cobalt answer - begin so.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                -               OUT
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       sink       one_pkg_sink *      const           IN
*       user       void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of one_pkg_read for the cobalt answer
*   2026-12-12  Bruli       Claude       The sink may be null (the answer to a Put Changes)
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static void pk_begin(pk *p, unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                     void *user)
{
    DSC64_IN(file);
    mem_fill(p, 0, sizeof *p);
    blk_init(&p->blk, pk_BID, sizeof *p);
    dsc64_part(&p->file, file, 0, file->dsc64$q_length);
    p->d = (const uint8_t *) p->file.dsc64$pq_pointer;
    /* a size_t holds any length that can be in memory */
    p->n = (size_t) p->file.dsc64$q_length;
    p->zone = zone;
    p->sink = sink;
    p->user = user;
}

/*
* Function: pk_body
*
* Description: The part of a read that does not depend on the envelope: the
*              data element package whose first element is at pos is gone
*              through - every data element recorded, the mappings of the
*              storage index p->si names read, the storage manifest checked to
*              be a OneNote one - and then the object spaces are read from the
*              root space on, and last any the storage index has that nothing
*              referenced (the header cell excepted: it holds the file's
*              identity, not content). p->si must be set before. Returns 1, or
*              0 with the reason in p->why.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       pos        size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of one_pkg_read for the cobalt answer
*
* Copyright: (C) Bruli, 2026
*
*/
static int pk_body(pk *p, size_t pos)
{
    BLK_IN(p, pk);
    size_t i;
    if (!so_each(p, pos, SO_PACKAGE, index_elem, (void *) 0, (size_t *) 0)) return 0;
    if (!p->has_data) { PK_WHY(p, "packaging: the storage manifest names no root object space"); return 0; }

    /* the header cell holds no content: marked read, so neither the walk nor
     * the sweep below hands it on */
    if (p->has_header)
        for (i = 0; i < p->ncm; i++)
            if (xeq(&p->cm[i].cell.a, &p->header_cell.a) && xeq(&p->cm[i].cell.b, &p->header_cell.b))
                p->cm[i].done = 1;
    if (!enqueue_cell(p, &p->data_cell)) return 0;
    /* p->nq grows while this runs: a space read adds the ones it references */
    for (i = 0; i < p->nq; i++) {
        cellid x;
        mem_move(&x, &p->q[i], sizeof x);
        if (!read_cell(p, &x)) return 0;
    }
    for (i = 0; i < p->ncm; i++) {
        cellid x;
        mem_move(&x, &p->cm[i].cell, sizeof x);
        if (!p->cm[i].done && !read_cell(p, &x)) return 0;
    }
    return 1;
}

/*
* Function: pk_end
*
* Description: Ends a read: gives the tables back to the zone, hands what the
*              read met to stats (if not null) and, when it failed, the reason
*              to *why - the first step's that failed, or dflt if no step named
*              one. Returns ok.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       p          pk *               -               IN/OUT
*       ok         int                -               IN
*       stats      one_pkg_stats *    -               OUT
*       why        dsc$descriptor **  const           OUT
*       dflt       dsc$descriptor *   const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dflt is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of one_pkg_read for the cobalt answer
*
* Copyright: (C) Bruli, 2026
*
*/
static int pk_end(pk *p, int ok, one_pkg_stats *stats, const struct dsc$descriptor **why,
                  const struct dsc$descriptor *dflt)
{
    BLK_IN(p, pk);
    DSC_IN(dflt);
    if (p->el) zfree(p->zone, p->el);
    if (p->cm) zfree(p->zone, p->cm);
    if (p->rm) zfree(p->zone, p->rm);
    if (p->gd) zfree(p->zone, p->gd);
    if (p->gv) zfree(p->zone, p->gv);
    if (p->xs) zfree(p->zone, p->xs);
    if (p->cs) zfree(p->zone, p->cs);
    if (p->po) zfree(p->zone, p->po);
    if (p->q) zfree(p->zone, p->q);
    if (p->stk) zfree(p->zone, p->stk);
    if (stats) mem_move(stats, &p->st, sizeof p->st);
    if (!ok) {
        if (!p->why) p->why = dflt;
        if (why) *why = p->why;
    }
    return ok;
}

/*
* Function: one_pkg_read
*
* Description: Read the packaged section file and hand its object spaces and
*              objects to sink (onepkg.h says in which order). First the
*              envelope - Packaging Start, whose cell schema must be a OneNote
*              one, and the data element package inside it - then the rest as
*              pk_body reads it. Returns 1, or 0 with a reason in *why.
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
*   2026-12-12  Bruli       Claude       Its body shared with the cobalt answer (pk_begin, pk_body, pk_end)
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int one_pkg_read(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                 void *user, one_pkg_stats *stats, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    static const $DESCRIPTOR(d_failed, "packaging: the file could not be read");
    pk p;
    soh h;
    cur c;
    one_xguid si;
    uint8_t schema[16];
    size_t pos;
    int ok = 0;

    if (!one_pkg_is(file)) { ONE_WHY(why, "not a OneNote file in the server packaging"); return 0; }
    if (!sink || !sink->space || !sink->object) { ONE_WHY(why, "no reader to hand the objects to"); return 0; }
    pk_begin(&p, zone, file, sink, user);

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
    ok = pk_body(&p, pos);
done:
    return pk_end(&p, ok, stats, why, &d_failed);
}

/* ---- a cobalt answer: the section through MS-FSSHTTP ------------------------ *
 *
 * What it is. MS-WOPI's ExecuteCellStorageRequest (a POST to the file with
 * X-WOPI-Override: COBALT) carries a request of the File Synchronization via
 * SOAP over HTTP protocol: MS-FSSHTTP's Body element, in which a Cell
 * sub-request holds the binary request of [MS-FSSHTTPB] 2.2.2; the answer's
 * Body element holds the binary response of 2.2.3. The XML is put around
 * the binary by the service (wopi.c, wopi_cobalt_body) and taken off the
 * answer by the worker (fsshttp.c) before the answer comes here - this file
 * reads the binary alone. The
 * service asks one Query Changes (2.2.2.1.3) for the whole storage - no cell
 * to scope it to, an empty knowledge (the client has nothing yet), the
 * storage manifest and the cell changes included (wopi.c,
 * wopi_cobalt_query). The answer carries, in its data element package, the
 * data elements the packaging carries - storage index, storage manifest,
 * cell manifests, revision manifests, object groups, blobs - and, in the
 * sub-response, the Extended GUID of the storage index that counts, which
 * the packaging names in Packaging Start. So it is read like the packaging,
 * with the envelope of a response around the same package (pk_body).
 *
 * The envelope (2.2.3). Protocol Version (2 bytes, 12 to 14), Minimum
 * Version (2 bytes, 11), Signature (8 bytes, 0x9B069439F329CF9D - the
 * request's ends in C instead), Response Start (a 32-bit header, type
 * 0x062, compound, whose own byte has Status in bit 0); then a Response
 * Error if Status is set, else an optional Data Element Package and the
 * sub-responses; Response End (a 16-bit end, 0x062). A sub-response
 * (2.2.3.1): Sub-response Start (32-bit, 0x041, compound; own data the
 * Request ID and the Request Type as compact integers and a byte with
 * Status in bit 0), a Response Error or the data of its type, Sub-response
 * End (16-bit, 0x041). The data of a Query Changes (2.2.3.1.2): Query
 * Changes Response (32-bit, 0x05F; own data the storage index's Extended
 * GUID and a byte with Partial in bit 0), then Knowledge and, optionally, a
 * File Hash - both passed over.
 *
 * Why a partial answer is refused. A host may send part of the changes and
 * expect the client to ask again with the knowledge it got (Partial set).
 * That is a second round the service does not make yet, and part of a
 * section read as if it were the whole would show pages without what they
 * hold. Refused, the service reads the section by GetFile instead (app.c,
 * nb_section) - the answer is never taken for more than it is.
 */

/* the kinds of a Response Error, as cobalt_error tells them apart */
enum { CE_NONE = 0, CE_CELL, CE_PROTOCOL, CE_WIN32, CE_HRESULT, CE_OTHER };
#define CELL_COHERENCY 12u   /* Cell Error 12: coherency failure ([MS-FSSHTTPB]
                              * 2.2.2.1.4: the expected storage index does not
                              * match the host's)                            */

/*
* Function: cobalt_error
*
* Description: The Response Error at pos (a whole answer's, or a
*              sub-response's): its kind, by its Error Type GUID, goes to *kind
*              and a reason naming it to p->why; its code - the 4 bytes of the
*              stream object that follows the error's start and belongs to its
*              kind (Cell Error 0x066, Protocol 0x04B, Win32 0x049, HRESULT
*              0x052) - to *code, 0 if there is none to read. The reason is a
*              constant text, so it does not carry the code: a caller that acts
*              on the code (coherency failure, CELL_COHERENCY) or logs it takes
*              it from *code. Returns 0 always, so that a caller can return it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       p          pk *        -               IN/OUT
*       pos        size_t      -               IN
*       kind       int *       -               OUT
*       code       uint32_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-12  Bruli       Claude       The error's kind and code handed back (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cobalt_error(pk *p, size_t pos, int *kind, uint32_t *code)
{
    BLK_IN(p, pk);
    soh h, k;
    cur c;
    uint8_t g[16];
    uint32_t want = 0;
    *kind = CE_OTHER;
    *code = 0;
    if (!soh_read(p, pos, &h) || h.end || !h.compound || h.type != SO_ERROR) {
        PK_WHY(p, "cobalt: the host reported an error, and the error is malformed");
        return 0;
    }
    cur_init(p, &c, h.at, h.at + h.len);
    c_bytes(p, &c, g, 16);
    if (c.bad) {
        PK_WHY(p, "cobalt: the host reported an error, and the error is malformed");
        return 0;
    }
    if (mem_eq(g, K_ERR_CELL, 16)) {
        *kind = CE_CELL;
        want = SO_ERR_CELL;
        PK_WHY(p, "cobalt: the host answered with a cell error");
    } else if (mem_eq(g, K_ERR_PROTOCOL, 16)) {
        *kind = CE_PROTOCOL;
        want = SO_ERR_PROTOCOL;
        PK_WHY(p, "cobalt: the host answered with a protocol error");
    } else if (mem_eq(g, K_ERR_WIN32, 16)) {
        *kind = CE_WIN32;
        want = SO_ERR_WIN32;
        PK_WHY(p, "cobalt: the host answered with a Windows error");
    } else if (mem_eq(g, K_ERR_HRESULT, 16)) {
        *kind = CE_HRESULT;
        want = SO_ERR_HRESULT;
        PK_WHY(p, "cobalt: the host answered with an HRESULT error");
    } else {
        PK_WHY(p, "cobalt: the host answered with an error of a kind not known");
    }
    /* the code: in the object of the error's kind right after its start */
    if (want && soh_read(p, h.at + h.len, &k) && !k.end && k.type == want) {
        cur_init(p, &c, k.at, k.at + k.len);
        *code = (uint32_t) c_le(p, &c, 4);
        if (c.bad) *code = 0;
    }
    return 0;
}

/*
* Function: cobalt_envelope
*
* Description: The envelope of an answer to the Query Changes the service sends
*              (the comment above says what it is): it must report no error,
*              hold a data element package and exactly one sub-response -
*              Request ID 1, a Query Changes, not reporting an error and not
*              partial - which names the storage index. The storage index goes
*              to p->si and where the package's first element begins to *pkg.
*              Shared by the reader (one_pkg_read_cobalt) and the writer
*              (one_pkg_put_changes), which read the same answer. Returns 1, or
*              0 with the reason in p->why.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       pkg        size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of one_pkg_read_cobalt for the writer
*
* Copyright: (C) Bruli, 2026
*
*/
static int cobalt_envelope(pk *p, size_t *pkg)
{
    BLK_IN(p, pk);
    soh h;
    cur c;
    size_t pos, next;
    uint64_t id, type;
    uint32_t code;
    unsigned subs = 0;
    int have_si = 0, flags, kind, more = 1;

    *pkg = 0;
    /* Response Start: its own byte, Status in bit 0; with it set, the rest
     * of the answer is the error */
    if (!soh_read(p, COBALT_HDR, &h) || h.end || !h.compound || h.type != SO_RESPONSE || h.len < 1) {
        PK_WHY(p, "cobalt: Response Start is missing");
        return 0;
    }
    if (p->d[h.at] & 1u) return cobalt_error(p, h.at + h.len, &kind, &code);
    pos = h.at + h.len;
    /* what follows, to Response End: the data element package (its place
     * kept; read once the storage index is known), the sub-responses */
    while (more) {
        if (!soh_read(p, pos, &h)) {
            PK_WHY(p, "cobalt: a stream object is malformed or runs past the answer");
            return 0;
        }
        if (h.end) {
            if (h.type != SO_RESPONSE) {
                PK_WHY(p, "cobalt: the answer ends where another object was open");
                return 0;
            }
            more = 0;
        } else {
            if (h.type == SO_PACKAGE && h.compound && !*pkg) {
                /* its own reserved byte passed over, as in one_pkg_read */
                *pkg = h.at + h.len;
                if (h.len == 0 && *pkg < p->n && p->d[*pkg] == 0) (*pkg)++;
            } else if (h.type == SO_SUBRESPONSE && h.compound) {
                soh q;
                one_xguid si;
                subs++;
                cur_init(p, &c, h.at, h.at + h.len);
                id = c_cu64(p, &c);
                type = c_cu64(p, &c);
                flags = (int) c_le(p, &c, 1);
                if (c.bad) {
                    PK_WHY(p, "cobalt: a sub-response's own fields are malformed");
                    return 0;
                }
                if (id != 1u || type != REQ_QUERY_CHANGES) {
                    PK_WHY(p, "cobalt: a sub-response answers a request the service did not make");
                    return 0;
                }
                if (flags & 1) return cobalt_error(p, h.at + h.len, &kind, &code);
                /* its first object: the Query Changes Response */
                if (!soh_read(p, h.at + h.len, &q) || q.end || q.type != SO_QC_RESPONSE) {
                    PK_WHY(p, "cobalt: the Query Changes answer is missing");
                    return 0;
                }
                cur_init(p, &c, q.at, q.at + q.len);
                c_xguid(p, &c, &si);
                flags = (int) c_le(p, &c, 1);
                if (c.bad) {
                    PK_WHY(p, "cobalt: the Query Changes answer is malformed");
                    return 0;
                }
                if (flags & 1) {
                    PK_WHY(p, "cobalt: the host sent part of the section (a partial answer)");
                    return 0;
                }
                mem_move(&p->si, &si, sizeof si);
                have_si = 1;
            }
            /* anything else a response may carry is passed over, a compound
             * object with all it holds */
            if (!so_skip(p, &h, 1, &next)) {
                PK_WHY(p, "cobalt: a compound stream object has no proper end");
                return 0;
            }
            pos = next;
        }
    }
    if (subs != 1u || !have_si) {
        PK_WHY(p, "cobalt: the answer does not hold the one Query Changes answer asked for");
        return 0;
    }
    if (!*pkg) {
        PK_WHY(p, "cobalt: the answer holds no data elements");
        return 0;
    }
    return 1;
}

/*
* Function: one_cobalt_is
*
* Description: 1 if file begins as an answer of [MS-FSSHTTPB] 2.2.3 does: a
*              Protocol Version of 12 to 14, a Minimum Version of 11 and the
*              response's signature. Only those 12 bytes are looked at; the
*              rest is one_pkg_read_cobalt's.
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
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-13  Bruli       Claude       One return; its first bytes through dsc64_get, not through the pointer
*
* Copyright: (C) Bruli, 2026
*
*/
int one_cobalt_is(const struct dsc64$descriptor *file)
{
    DSC64_IN_OPT(file);
    uint8_t d[COBALT_HDR];
    unsigned ver, min;
    int is = 0;
    /* its first bytes, taken out through dsc64_get - which has them or has
     * not: no file, or one shorter than that, is no answer. Read byte by
     * byte: the image need not be aligned (dsc.h) */
    if (file && dsc64_get(d, sizeof d, file, 0)) {
        ver = (unsigned) d[0] | ((unsigned) d[1] << 8);
        min = (unsigned) d[2] | ((unsigned) d[3] << 8);
        is = ver >= 12u && ver <= 14u && min == 11u && mem_eq(d + 4, K_RESPONSE_SIG, 8);
    }
    return is;
}

/*
* Function: one_pkg_read_cobalt
*
* Description: Read a section from the answer of a cobalt Query Changes (the
*              comment above says what it is) and hand its object spaces and
*              objects to sink, as one_pkg_read does for the packaging. The
*              envelope is gone through first (cobalt_envelope): the answer
*              must not report an error, must hold a data element package and
*              exactly one sub-response - the Query Changes the service asked,
*              Request ID 1, not reporting an error and not partial - which
*              names the storage index. Then the package is read as the
*              packaging's is (pk_body). Returns 1, or 0 with a reason in *why.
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
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-12  Bruli       Claude       Its envelope read by cobalt_envelope, shared with the writer
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int one_pkg_read_cobalt(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_sink *sink,
                        void *user, one_pkg_stats *stats, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    static const $DESCRIPTOR(d_failed, "cobalt: the answer could not be read");
    pk p;
    size_t pkg;
    int ok;

    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return 0; }
    if (!sink || !sink->space || !sink->object) { ONE_WHY(why, "no reader to hand the objects to"); return 0; }
    pk_begin(&p, zone, file, sink, user);
    ok = cobalt_envelope(&p, &pkg) && pk_body(&p, pkg);
    return pk_end(&p, ok, stats, why, &d_failed);
}

/*
* Function: w_begin
*
* Description: The writer's first step, the same for every output: w is made
*              (its head, its source as a view of file) and the source read -
*              the packaging (Packaging Start, whose cell schema must be a
*              section's, and its package) or, put set, a cobalt answer (its
*              envelope as cobalt_envelope takes it apart; its storage
*              manifests must be a section's); every data element noted
*              (w_elem); the storage index the source names found, its mappings
*              read (w_map), and it and any copy under its name marked to be
*              left out - the first of them is the one read, whose serial
*              numbers decide the new parts' and which a Put Changes sends back
*              as the expected storage index. Returns 1, or 0 with the failure
*              in w (W_FAIL).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               OUT
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       put        int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: out of w_save, for a new page's request too
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_begin(pkw *w, unsigned int zone, const struct dsc64$descriptor *file, int put)
{
    DSC64_IN(file);
    soh h;
    cur c;
    one_xguid si;
    const delem *e;
    size_t i, pos;

    mem_fill(w, 0, sizeof *w);
    blk_init(&w->blk, pkw_BID, sizeof *w);
    blk_init(&w->p.blk, pk_BID, sizeof w->p);
    dsc64_init(&w->out);
    w->st = ONE_S_OK;
    dsc64_part(&w->p.file, file, 0, file->dsc64$q_length);
    w->p.d = (const uint8_t *) w->p.file.dsc64$pq_pointer;
    w->p.n = (size_t) w->p.file.dsc64$q_length;
    w->p.zone = zone;
    w->put = put;
    if (!put) {
        /* one_pkg_is has seen the first 64 bytes: a section's or a table of
         * contents' file type. The writer writes sections. */
        if (!mem_eq(w->p.d, K_TYPE_ONE, 16)) {
            W_FAIL(w, ONE_E_UNSUPPORTED, "only a section is written, not a notebook's table of contents");
            return 0;
        }
        /* Packaging Start and the data element package, as one_pkg_read
         * finds them; the writer also notes where the package's first
         * element begins */
        if (!soh_read(&w->p, PKG_HDR, &h) || h.end || !h.compound || h.type != SO_PACKAGING) {
            W_FAIL(w, ONE_E_CORRUPT, "packaging: Packaging Start is missing");
            return 0;
        }
        cur_init(&w->p, &c, h.at, h.at + h.len);
        c_xguid(&w->p, &c, &si);
        c_bytes(&w->p, &c, w->schema, 16);
        if (c.bad) { W_FAIL(w, ONE_E_CORRUPT, "packaging: Packaging Start is malformed"); return 0; }
        if (!mem_eq(w->schema, K_SCHEMA_ONE, 16)) { W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: the cell schema is not a section's"); return 0; }
        mem_move(&w->p.si, &si, sizeof si);
        pos = h.at + h.len;
        w->pkg_at = pos;
        if (!soh_read(&w->p, pos, &h) || h.end || !h.compound || h.type != SO_PACKAGE) {
            W_FAIL(w, ONE_E_CORRUPT, "packaging: the data element package is missing");
            return 0;
        }
        pos = h.at + h.len;
        if (h.len == 0 && pos < w->p.n && w->p.d[pos] == 0) pos++;
    } else {
        /* a cobalt answer: its envelope as the reader takes it apart - the
         * storage index named in the Query Changes answer, the package */
        if (!cobalt_envelope(&w->p, &pos)) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the answer cannot be read"); return 0; }
        mem_move(&si, &w->p.si, sizeof si);
    }
    w->pkg_body = pos;
    if (!so_each(&w->p, pos, SO_PACKAGE, w_elem, w, (size_t *) 0)) { W_FAIL(w, ONE_E_CORRUPT, "packaging: the package cannot be read"); return 0; }
    if (put) {
        /* no Packaging Start names the cell schema: every storage manifest
         * of the answer must be a section's, and there must be one */
        for (i = 0; i < w->p.nel; i++)
            if (w->p.el[i].type == DE_STORAGE_MANIFEST &&
                !so_each(&w->p, w->p.el[i].body, SO_DATA_ELEMENT, w_sm_schema, w, (size_t *) 0)) {
                W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the storage manifest is not a section's");
                return 0;
            }
        if (!w->n_schema) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the answer holds no storage manifest"); return 0; }
    }

    /* the storage index Packaging Start names: its mappings are the new
     * index's, it is itself left out - with any copy under the same name */
    e = find_elem(&w->p, &si, DE_STORAGE_INDEX);
    if (!e) { W_FAIL(w, ONE_E_CORRUPT, "packaging: the storage index Packaging Start names is missing"); return 0; }
    w->si_el = w->nel;
    for (i = 0; i < w->nel; i++)
        if (w->el[i].type == DE_STORAGE_INDEX && xeq(&w->el[i].id, &si)) {
            /* the first: the one read - its serial numbers decide the new
             * parts', and a Put Changes sends it back as the expected index */
            if (w->si_el == w->nel) {
                w->serials = w->el[i].serial;
                w->si_el = i;
            }
            w->el[i].drop = 1;
        }
    if (!so_each(&w->p, e->body, SO_DATA_ELEMENT, w_map, w, (size_t *) 0)) {
        W_FAIL(w, ONE_E_CORRUPT, "packaging: the storage index cannot be read");
        return 0;
    }
    return 1;
}

/*
* Function: w_save
*
* Description: The writer's work for both outputs. The source is read - the
*              packaging (Packaging Start, whose cell schema must be a
*              section's, and its package) or, put set, a cobalt answer (its
*              envelope as cobalt_envelope takes it apart; its storage
*              manifests must be a section's) - then every data element is
*              noted, the storage index read, each edited object found in its
*              page's current revision where the reader found it, the new parts
*              numbered under the save's GUID; then the output is sized,
*              allocated in zone and written: the new packaging image (w_emit)
*              or the Put Changes request (w_emit_put). Returns ONE_S_OK with
*              the output in out, or a failure with a reason in *why and
*              nothing returned (onepkg.h lists them).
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
*       put        int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer), as one_pkg_append
*   2026-12-12  Bruli       Claude       Shared with one_pkg_put_changes: a cobalt answer in, a request out
*   2026-12-13  Bruli       Claude       Its first step out to w_begin, shared with a new page's request
*   2026-12-13  Bruli       Claude       Its searches end by their conditions: no break, no continue
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int w_save(unsigned int zone, const struct dsc64$descriptor *file, const one_pkg_edit *edits,
                           size_t nedits, one_rand_fn rnd, struct dsc64$descriptor *out,
                           const struct dsc$descriptor **why, int put)
{
    DSC64_IN_OPT(file);
    pkw w;
    struct dsc64$descriptor src;
    size_t i, j, k, sized;
    uint32_t n;

    if (!out) { ONE_WHY(why, "no place for the new image"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !edits || !nedits || !rnd) { ONE_WHY(why, "nothing to write, or no random source for new GUIDs"); return ONE_E_BADARG; }
    for (k = 0; k < nedits; k++) DSC64_IN(&edits[k].pset);
    if (put && !one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    if (!put && !one_pkg_is(file)) { ONE_WHY(why, "not a OneNote file in the server packaging"); return ONE_E_BADARG; }

    /* the source as a view of its own, made once file is known not to be
     * null: w_begin takes a descriptor that must be there */
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(&w, zone, &src, put)) goto done;
    w.ed = edits;
    w.ned = nedits;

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
        /* the space of this edit among those named so far, or a new one */
        i = 0;
        while (i < w.nsp && !xeq(&w.sp[i].osid, &edits[k].osid)) i++;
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
        /* a cell that keeps its mapping may still name the old manifest;
         * only where none does is it left out */
        k = 0;
        while (k < w.nwm && !(w.wm[k].type == SO_SI_CELL && !w.wm[k].by && xeq(&w.wm[k].map, &w.sp[i].cm_old))) k++;
        if (k == w.nwm)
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

    /* size, allocate, write - the packaging, or the Put Changes request */
    w.writing = 0;
    if (put) w_emit_put(&w);
    else w_emit(&w);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    w.writing = 1;
    if (put) w_emit_put(&w);
    else w_emit(&w);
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

/*
* Function: one_pkg_append
*
* Description: Write the packaged section file with the nedits edits saved: one
*              new revision per edited page, in one new image (w_save; the
*              comment "the writer" says what and why). onepkg.h says what goes
*              in and out.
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
*   2026-12-12  Bruli       Claude       Its work moved to w_save, shared with one_pkg_put_changes
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_append(unsigned int zone, const struct dsc64$descriptor *file,
                            const one_pkg_edit *edits, size_t nedits, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    return w_save(zone, file, edits, nedits, rnd, out, why, 0);
}

/*
* Function: one_pkg_put_changes
*
* Description: The cobalt Put Changes request that saves the nedits edits of a
*              section read from the cobalt answer file: the same new parts as
*              one_pkg_append writes, sent with a storage index of only the
*              mappings that change and the index read as the expected one
*              (w_save, w_emit_put). onepkg.h says what goes in and out.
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
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_put_changes(unsigned int zone, const struct dsc64$descriptor *file,
                                 const one_pkg_edit *edits, size_t nedits, one_rand_fn rnd,
                                 struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    return w_save(zone, file, edits, nedits, rnd, out, why, 1);
}

/*
* Function: one_cobalt_put_result
*
* Description: What the host answered to a Put Changes (one_pkg_put_changes):
*              the answer's envelope ([MS-FSSHTTPB] 2.2.3) must hold exactly
*              one sub-response - Request ID 1, a Put Changes - and that must
*              hold a Put Changes Response (0x087): then the change was
*              applied, and ONE_S_OK. An error the answer or the sub-response
*              reports is ONE_E_COHERENCY if it is Cell Error 12 - the section
*              changed after it was read; the caller reads it again and redoes
*              the edits
*              - and ONE_E_REJECTED otherwise; either way the reason names the
*              error's kind and *code holds its code (0 if it has none). An
*              answer that cannot be read is ONE_E_CORRUPT. Its Applied Storage
*              Index, Data Elements Added and Resultant Knowledge are not read:
*              the service keeps no copy of the section to bring up to date -
*              the next view reads the section again.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       code       uint32_t *          -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_cobalt_put_result(const struct dsc64$descriptor *file, uint32_t *code,
                                   const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    static const $DESCRIPTOR(d_failed, "cobalt: the answer to the change could not be read");
    pk p;
    soh h, q;
    cur c;
    size_t pos = 0, next = 0;
    uint64_t id, type;
    unsigned subs = 0, applied = 0;
    unsigned int st = ONE_E_CORRUPT;
    int flags, kind = CE_NONE, more = 1;

    if (!code) { ONE_WHY(why, "no place for the error's code"); return ONE_E_BADARG; }
    *code = 0;
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_CORRUPT; }
    /* no sink: nothing of the section is read, only the envelope */
    pk_begin(&p, 0, file, (const one_pkg_sink *) 0, (void *) 0);
    if (!soh_read(&p, COBALT_HDR, &h) || h.end || !h.compound || h.type != SO_RESPONSE || h.len < 1) {
        PK_WHY(&p, "cobalt: Response Start is missing");
        more = 0;
    } else if (p.d[h.at] & 1u) {
        (void) cobalt_error(&p, h.at + h.len, &kind, code);
        more = 0;
    } else {
        pos = h.at + h.len;
    }
    while (more) {
        if (!soh_read(&p, pos, &h)) {
            PK_WHY(&p, "cobalt: a stream object is malformed or runs past the answer");
            more = 0;
        } else if (h.end) {
            if (h.type != SO_RESPONSE) PK_WHY(&p, "cobalt: the answer ends where another object was open");
            else if (subs != 1u || !applied) PK_WHY(&p, "cobalt: the answer does not hold the one Put Changes answer asked for");
            else st = ONE_S_OK;
            more = 0;
        } else {
            if (h.type == SO_SUBRESPONSE && h.compound) {
                subs++;
                cur_init(&p, &c, h.at, h.at + h.len);
                id = c_cu64(&p, &c);
                type = c_cu64(&p, &c);
                flags = (int) c_le(&p, &c, 1);
                if (c.bad) {
                    PK_WHY(&p, "cobalt: a sub-response's own fields are malformed");
                    more = 0;
                } else if (id != 1u || type != REQ_PUT_CHANGES) {
                    PK_WHY(&p, "cobalt: a sub-response answers a request the service did not make");
                    more = 0;
                } else if (flags & 1) {
                    (void) cobalt_error(&p, h.at + h.len, &kind, code);
                    more = 0;
                } else if (soh_read(&p, h.at + h.len, &q) && !q.end && q.type == SO_PUT_RESPONSE) {
                    applied = 1;
                }
            }
            if (more && !so_skip(&p, &h, 1, &next)) {
                PK_WHY(&p, "cobalt: a compound stream object has no proper end");
                more = 0;
            }
            pos = next;
        }
    }
    /* an error the host reported: coherency failure, or another refusal */
    if (kind != CE_NONE) st = kind == CE_CELL && *code == CELL_COHERENCY ? ONE_E_COHERENCY : ONE_E_REJECTED;
    (void) pk_end(&p, st == ONE_S_OK, (one_pkg_stats *) 0, why, &d_failed);
    return st;
}

/* ---- a new section through cobalt ------------------------------------------ *
 *
 * What it is. A notebook gets a section as a new file in its folder: the
 * file is made through cobalt - MS-WOPI's ExecuteCellStorageRelativeRequest,
 * whose X-WOPI-RelativeTarget names a file "relative to the current file or
 * folder" (a sibling of a file, a child of a folder) - and the body is a Put
 * Changes that carries the whole storage of the new file, built here from
 * nothing (one_pkg_new_section).
 *
 * What a new section holds, and why no more. [MS-ONE] 2.1.14: the root
 * object space of a section has two root objects, a jcidSectionNode (the
 * content root, role 1) and a jcidSectionMetaData (the metadata root, role
 * 2). The section node's child nodes - its page series - are optional: "By
 * default, a section does not contain a page series" (2.2.48). So a new
 * section is that object space with those two objects and no page; a page
 * is added later, as a change of its own.
 *   jcidSectionNode (2.2.17): NotebookManagementEntityGuid (2.2.58, a GUID
 *     of the section's own, which a reader SHOULD ignore) and
 *     TopologyCreationTimeStamp (2.3.32: a FILETIME, MUST be set - when the
 *     section was made).
 *   jcidSectionMetaData (2.2.31): SchemaRevisionInOrderToRead and
 *     SchemaRevisionInOrderToWrite (2.3.69, 2.3.97: both MUST be 0x28) and
 *     NotebookColor (MUST be set; a COLORREF, 0x00BBGGRR). SectionDisplayName
 *     is left out: without it the section is called by its file name
 *     (2.2.91).
 * The property IDs are those of [MS-ONE] 2.1.12. Two are not in that table -
 * SchemaRevisionInOrderToWrite and NotebookColor - and are the IDs that
 * sections from SharePoint have in this object, with these values
 * (0x1400348B holding 0x28, 0x14001CBE a colour; onemodel.c reads the colour
 * so).
 *
 * The storage around it ([MS-ONESTORE] 2.7). The storage manifest (2.7.1):
 * the schema GUID of a .one, and two roots - {1A5A319C..}, 1 naming the
 * header cell, and {84DEFAB9..}, 2 naming the root object space's cell, the
 * default context {84DEFAB9..}, 1 with the space's identity. The header
 * cell (2.7.2) carries the fields of a revision store file's header that a
 * reader needs: one object, {B4760B1A..}, 1, of one partition (its property
 * set, no JCID - the table of 2.7.2 lists that one partition), holding
 *   FileIdentityGuid                  Header.guidFile: a new GUID;
 *   FileAncestorIdentityGuid          Header.guidAncestor: the guidFile of
 *                                     the table of contents in the same
 *                                     folder, or zero - which "does not
 *                                     reference a table of contents file"
 *                                     (2.3.1); zero here;
 *   FileLastCodeVersionThatWroteToIt  0x2A, the one value 2.3.1 allows for
 *                                     a .one;
 *   FileNameCRC                       Header.crcName: the CRC of the file
 *                                     name - with its extension and a
 *                                     terminating null character, in
 *                                     UTF-16 - by the .one CRC (one_crc32).
 *                                     A section from SharePoint has exactly
 *                                     this value for its name.
 * Its revision and its object group are derived as 2.7.2 says: the revision
 * is {guidFile, crcName} XOR {guidAncestor, ffv} XOR {F5367D2F.., 0}
 * (SHOULD), the object group that revision XOR {26402DF1.., 0x80000000}
 * (MUST) - a section from SharePoint has both so (another, written by a
 * newer OneNote, derives them otherwise). Each cell then has a cell
 * manifest naming its revision, and each revision a revision manifest
 * naming its root objects and its object group.
 *
 * The request ([MS-FSSHTTPB] 2.2.2). As a save's (w_put_head): one Put
 * Changes, and a package holding every data element above and a storage
 * index that maps all of it - the storage manifest, the two cells to their
 * cell manifests, the two revisions to their revision manifests. There is
 * no expected storage index (null), and the flags have A, Imply Null
 * Expected if No Mapping: the host applies the change only where a key has
 * no mapping yet, so a file that already exists under the name is never
 * overwritten - the host answers coherency failure instead (2.2.2.1.4). D
 * and G as in a save (PUT_FLAGS). Data elements and mappings carry serial
 * numbers under a GUID of the request's own, as the specification's example
 * Put Changes ([MS-FSSHTTPD] 3.1) has them.
 *
 * Identities: one GUID of the request's, numbered (NEW_* below).
 *
 * Not verified here: that SharePoint and OneNote accept the result. The test
 * host applies it as a host does (test/one_pack.py, cobalt_apply) and the
 * section it then holds is read back through cobalt by the reader above. */

/* the property IDs of a new section's objects ([MS-ONESTORE] 2.7.2;
 * [MS-ONE] 2.1.12, and see above for the two that table does not list) */
#define PRID_FILE_IDENTITY   0x1C001D94u   /* FileIdentityGuid                 */
#define PRID_FILE_ANCESTOR   0x1C001D95u   /* FileAncestorIdentityGuid         */
#define PRID_FILE_CODE       0x14001D99u   /* FileLastCodeVersionThatWroteToIt */
#define PRID_FILE_NAME_CRC   0x14001D93u   /* FileNameCRC                      */
#define PRID_ENTITY_GUID     0x1C001C30u   /* NotebookManagementEntityGuid     */
#define PRID_TOPOLOGY_TIME   0x18001C65u   /* TopologyCreationTimeStamp        */
#define PRID_SCHEMA_READ     0x14001D82u   /* SchemaRevisionInOrderToRead      */
#define PRID_SCHEMA_WRITE    0x1400348Bu   /* SchemaRevisionInOrderToWrite     */
#define PRID_NOTEBOOK_COLOUR 0x14001CBEu   /* NotebookColor                    */
#define JCID_SECTION_NODE    0x00060007u   /* jcidSectionNode                  */
#define JCID_SECTION_META    0x00020031u   /* jcidSectionMetaData              */
#define FFV_ONE              0x2Au         /* ffvLastCodeThatWroteToThisFile   */
#define SCHEMA_REVISION      0x28u         /* both schema revisions            */
#define ROLE_METADATA        2u            /* a revision's metadata root (2.1.14) */
#define NEW_FLAGS            (PUT_FLAGS | 0x01u)   /* and A, Imply Null Expected */

/* GUIDs of the header cell (2.7.1, 2.7.2), as stored */
static const uint8_t K_HEADER_SPACE[16] = {     /* {111E4CF3-7FEF-4087-AF6A-B9544ACD334D} */
    0xF3,0x4C,0x1E,0x11, 0xEF,0x7F, 0x87,0x40, 0xAF,0x6A, 0xB9,0x54,0x4A,0xCD,0x33,0x4D };
static const uint8_t K_HEADER_OBJECT[16] = {    /* {B4760B1A-FBDF-4AE3-9D08-53219D8A8D21} */
    0x1A,0x0B,0x76,0xB4, 0xDF,0xFB, 0xE3,0x4A, 0x9D,0x08, 0x53,0x21,0x9D,0x8A,0x8D,0x21 };
static const uint8_t K_HEADER_REV_XOR[16] = {   /* {F5367D2F-F167-4830-A9C3-68F8336A2A09} */
    0x2F,0x7D,0x36,0xF5, 0x67,0xF1, 0x30,0x48, 0xA9,0xC3, 0x68,0xF8,0x33,0x6A,0x2A,0x09 };
static const uint8_t K_HEADER_GROUP_XOR[16] = { /* {26402DF1-68C7-43C0-A37C-04B9100893CE} */
    0xF1,0x2D,0x40,0x26, 0xC7,0x68, 0xC0,0x43, 0xA3,0x7C, 0x04,0xB9,0x10,0x08,0x93,0xCE };
#define HEADER_GROUP_XOR_N 0x80000000u

/* the numbers of the new parts under the request's GUID */
enum {
    NEW_SPACE = 1, NEW_NODE, NEW_META, NEW_REV, NEW_GROUP, NEW_RMAN, NEW_CMAN,
    NEW_HEADER_RMAN, NEW_HEADER_CMAN, NEW_SMAN, NEW_SI
};

#define NSET_IDS   24u   /* properties of one object, at most: a page node
                          * has 19 where OneNote Online makes it           */
#define NSET_DATA 640u   /* bytes of their values, at most: a page's title
                          * of 255 UTF-16 code units with its null         */
#define NSET_REFS  4u    /* objects, and object spaces, one references     */

/* the property set of a new object as it is built: the IDs and the values,
 * each in its own buffer, joined when it is done ([MS-ONESTORE] 2.6.7: the
 * count, the IDs, the values in the IDs' order); and what it references -
 * objects (refs) and object spaces (cells), each in the order of the
 * properties that reference them, which is the order [MS-ONESTORE] 2.6.1
 * matches them in. In the packaging an object's references are the two
 * arrays of its Object Data ([MS-ONESTORE] 2.7.6: "identifiers of the
 * referenced objects", "of the referenced object spaces" - a space as a
 * Cell ID of its default context and itself, as OneNote writes it). */
typedef struct {
    uint32_t jcid;               /* its JCID; 0: none (the header object)    */
    one_xguid key;
    uint8_t  ids[4u * NSET_IDS];
    size_t   nids;
    uint8_t  data[NSET_DATA];
    size_t   ndata;
    one_xguid refs[NSET_REFS];   /* the objects it references                */
    size_t   nrefs;
    cellid   cells[NSET_REFS];   /* the object spaces it references          */
    size_t   ncells;
    int      full;               /* a value or a reference did not fit       */
    uint8_t  set[8u + 8u * NSET_REFS + 2u + 4u * NSET_IDS + NSET_DATA];
    size_t   nset;               /* the joined ObjectSpaceObjectPropSet      */
} nobj;

/* what a new section's request is made of */
typedef struct {
    nobj      obj[3];            /* the header object, the section node, its
                                  * metadata                                  */
    one_xguid header_rev;        /* the header cell's revision (2.7.2)        */
    one_xguid header_group;      /* ... and its object group                  */
} nsec;

/*
* Function: put_le
*
* Description: v as n bytes, least significant first, at p - one byte at a
*              time, so that p needs no alignment.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  -               OUT
*       v          uint64_t   -               IN
*       n          size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void put_le(uint8_t *p, uint64_t v, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) p[i] = (uint8_t) (v >> (8u * i));
}

/*
* Function: nset_le
*
* Description: v as n bytes (at most 8), least significant first, stored at
*              place *at of room, and *at moved past them; 0 - nothing stored,
*              *at as it was - if room has no such place (dsc_put checks it
*              against the field). The stores of a property set go through
*              here: where the set's own counts say a value fits, the field it
*              goes into is still asked.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       room       dsc$descriptor *  -               IN/OUT
*       at         size_t *          -               IN/OUT
*       v          uint64_t          -               IN
*       n          size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a number into a field of a property set through dsc_put
*
* Copyright: (C) Bruli, 2026
*
*/
static int nset_le(struct dsc$descriptor *room, size_t *at, uint64_t v, size_t n)
{
    DSC_IN(room);
    uint8_t b[8];
    struct dsc$descriptor d;
    int ok = n <= sizeof b;
    if (ok) {
        put_le(b, v, n);
        dsc_view(&d, b, n);
        ok = dsc_put(room, *at, &d);
    }
    if (ok) *at += n;
    return ok;
}

/*
* Function: nset_add
*
* Description: One property of the set being built: its ID, and its value, a
*              descriptor (an empty one for a property whose value is in its
*              ID). Both are stored through routines that check the place
*              against the field (nset_le, dsc_put): an ID or a value the
*              fields cannot hold marks the set full; nset_done refuses it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       o          nobj *            -               IN/OUT
*       prid       uint32_t          -               IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       The ID and the value stored through checked routines (nset_le, dsc_put)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_add(nobj *o, uint32_t prid, const struct dsc$descriptor *value)
{
    DSC_IN(value);
    struct dsc$descriptor ids, data;
    size_t at = 4u * o->nids;
    dsc_view(&ids, o->ids, sizeof o->ids);
    dsc_view(&data, o->data, sizeof o->data);
    /* the ID and the value, each stored through a routine that checks the
     * place against its field: one that has none marks the set full */
    if (o->full || !nset_le(&ids, &at, prid, 4) || !dsc_put(&data, o->ndata, value)) {
        o->full = 1;
    } else {
        o->nids++;
        o->ndata += value->dsc$w_length;
    }
}

/*
* Function: nset_u32
*
* Description: A property of four bytes (PropertyID.type 0x05, [MS-ONESTORE]
*              2.6.6): v, least significant byte first.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       v          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_u32(nobj *o, uint32_t prid, uint32_t v)
{
    uint8_t b[4];
    struct dsc$descriptor d;
    put_le(b, v, 4);
    dsc_view(&d, b, sizeof b);
    nset_add(o, prid, &d);
}

/*
* Function: nset_u64
*
* Description: A property of eight bytes (PropertyID.type 0x06): v, least
*              significant byte first - a FILETIME, for one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       v          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_u64(nobj *o, uint32_t prid, uint64_t v)
{
    uint8_t b[8];
    struct dsc$descriptor d;
    put_le(b, v, 8);
    dsc_view(&d, b, sizeof b);
    nset_add(o, prid, &d);
}

/*
* Function: nset_guid
*
* Description: A property of a GUID (PropertyID.type 0x07, four bytes of length
*              followed by the data): 16, then the GUID as stored.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       o          nobj *     -               IN/OUT
*       prid       uint32_t   -               IN
*       g          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_guid(nobj *o, uint32_t prid, const uint8_t *g)
{
    uint8_t b[20];
    struct dsc$descriptor d;
    put_le(b, 16u, 4);
    mem_move(b + 4, g, 16);
    dsc_view(&d, b, sizeof b);
    nset_add(o, prid, &d);
}

/*
* Function: nset_done
*
* Description: The set joined into an ObjectSpaceObjectPropSet ([MS-ONESTORE]
*              2.6.1): its stream of object references - their count, with
*              OsidStreamNotPresent set where it references no object space,
*              and a CompactID each - and, where it references spaces, their
*              stream; then the PropertySet (2.6.7): the count of properties,
*              their IDs, their values. Not padded: the packaging keeps a set
*              at its exact length (onemodel.c says how SharePoint's are). The
*              set's counts are checked against its fields first, and every
*              store against the set's own field. 1, or 0 for a set marked full
*              or one that does not fit.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       The objects and object spaces it references (a new page)
*   2026-12-13  Bruli       Claude       Every store checked against the set (nset_le, dsc_put); the counts first
*
* Copyright: (C) Bruli, 2026
*
*/
static int nset_done(nobj *o)
{
    struct dsc$descriptor room, part;
    size_t at = 0, i;
    /* what the set says it holds must be what its fields can hold, before
     * any of it is read */
    int ok = !o->full && o->nids <= NSET_IDS && o->ndata <= NSET_DATA && o->nrefs <= NSET_REFS &&
             o->ncells <= NSET_REFS;
    dsc_view(&room, o->set, sizeof o->set);
    if (ok) {
        /* OIDs: the count; OsidStreamNotPresent where no space is referenced
         * ([MS-ONESTORE] 2.6.5); then a CompactID per object, in order. In
         * the packaging the references are the Object Data's arrays; the
         * CompactIDs stand where the property set has them, each the
         * referenced identifier's number with GUID index 0 (a packaging has
         * no global identification table to index; the numbers here are
         * small, every new part's being one of this request's own). Every
         * store is checked against the set's field (nset_le, dsc_put),
         * which is sized for the most the counts above allow. */
        ok = nset_le(&room, &at, (uint64_t) o->nrefs | (o->ncells ? 0u : 0x80000000u), 4);
        for (i = 0; ok && i < o->nrefs; i++) ok = nset_le(&room, &at, (uint64_t) (o->refs[i].n & 0xFFu), 4);
        if (ok && o->ncells) {
            /* OSIDs: the count, no extended streams, a CompactID a space */
            ok = nset_le(&room, &at, (uint64_t) o->ncells, 4);
            for (i = 0; ok && i < o->ncells; i++) ok = nset_le(&room, &at, (uint64_t) (o->cells[i].b.n & 0xFFu), 4);
        }
        ok = ok && nset_le(&room, &at, (uint64_t) o->nids, 2);
        dsc_view(&part, o->ids, 4u * o->nids);
        ok = ok && dsc_put(&room, at, &part);
        at += 4u * o->nids;
        dsc_view(&part, o->data, o->ndata);
        ok = ok && dsc_put(&room, at, &part);
        if (ok) o->nset = at + o->ndata;
    }
    return ok;
}

/*
* Function: w_new_object
*
* Description: An object's declarations or data in an object group
*              ([MS-FSSHTTPB] 2.2.1.12.6; [MS-ONESTORE] 2.7.6): with decl, the
*              Object Declarations - partition 4 (the JCID, four bytes), where
*              the object has one, then partition 1 (its property set), each
*              with the number of objects and cells its data references - none
*              for the JCID; without decl, the Object Data of the same
*              partitions in the same order: the array of the objects
*              referenced, the array of the object spaces referenced (as Cell
*              IDs), and the bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       o          nobj *    const           IN
*       decl       int       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       The objects and object spaces it references (a new page)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_object(pkw *w, const nobj *o, int decl)
{
    BLK_IN(w, pkw);
    uint8_t jcid[4];
    const uint8_t *bytes[2];
    uint64_t part[2], len[2], nref[2], ncell[2];
    size_t i, k, arrays, n = 0;
    put_le(jcid, o->jcid, 4);
    if (o->jcid) {
        /* the JCID's partition references nothing ([MS-ONESTORE] 2.7.6) */
        part[n] = PART_JCID; len[n] = 4u; bytes[n] = jcid; nref[n] = 0; ncell[n] = 0; n++;
    }
    part[n] = PART_DATA; len[n] = (uint64_t) o->nset; bytes[n] = o->set;
    nref[n] = (uint64_t) o->nrefs; ncell[n] = (uint64_t) o->ncells; n++;
    for (i = 0; i < n; i++) {
        if (decl) {
            /* the declaration counts the references its data's arrays hold
             * ([MS-FSSHTTPB] 2.2.1.12.6.1) */
            w_start(w, SO_OBJ_DECL, 0, sz_xguid(&o->key) + sz_cu64(part[i]) + sz_cu64(len[i]) + sz_cu64(nref[i]) +
                                       sz_cu64(ncell[i]));
            w_xguid(w, &o->key);
            w_cu64(w, part[i]);
            w_cu64(w, len[i]);
            w_cu64(w, nref[i]);
            w_cu64(w, ncell[i]);
        } else {
            /* the data: the Extended GUID Array and the Cell ID Array of what
             * it references (2.2.1.12.6.4), then the bytes, with their length */
            arrays = sz_cu64(nref[i]) + sz_cu64(ncell[i]);
            for (k = 0; k < (size_t) nref[i]; k++) arrays += sz_xguid(&o->refs[k]);
            for (k = 0; k < (size_t) ncell[i]; k++) arrays += sz_xguid(&o->cells[k].a) + sz_xguid(&o->cells[k].b);
            w_start(w, SO_OBJ_DATA, 0, arrays + sz_cu64(len[i]) + (size_t) len[i]);
            w_cu64(w, nref[i]);
            for (k = 0; k < (size_t) nref[i]; k++) w_xguid(w, &o->refs[k]);
            w_cu64(w, ncell[i]);
            for (k = 0; k < (size_t) ncell[i]; k++) {
                w_xguid(w, &o->cells[k].a);
                w_xguid(w, &o->cells[k].b);
            }
            w_cu64(w, len[i]);
            w_bytes(w, bytes[i], (size_t) len[i]);
        }
    }
}

/*
* Function: w_new_group
*
* Description: An object group data element ([MS-FSSHTTPB] 2.2.1.12.6) of
*              identity id holding the n objects o: their declarations, then
*              their data.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       id         one_xguid *  const           IN
*       o          nobj *       const           IN
*       n          size_t       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_group(pkw *w, const one_xguid *id, const nobj *o, size_t n)
{
    BLK_IN(w, pkw);
    size_t i;
    w_elem_start_id(w, id, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (i = 0; i < n; i++) w_new_object(w, &o[i], 1);
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (i = 0; i < n; i++) w_new_object(w, &o[i], 0);
    w_end(w, SO_DATAS);
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_new_cell
*
* Description: A cell's revision manifest and cell manifest ([MS-FSSHTTPB]
*              2.2.1.12.5, 2.2.1.12.4): revision rev, built on none, whose root
*              objects are the n objects o - o[i] as the root of role i + 1
*              ([MS-ONESTORE] 2.7.4: root {4A3717F8..}, role) - and whose one
*              object group is group; then the cell manifest naming rev as the
*              cell's current revision. The manifests are numbered n_rman and
*              n_cman under the request's GUID.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       n_rman     uint32_t     -               IN
*       n_cman     uint32_t     -               IN
*       rev        one_xguid *  const           IN
*       o          nobj *       const           IN
*       n          size_t       -               IN
*       group      one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_cell(pkw *w, uint32_t n_rman, uint32_t n_cman, const one_xguid *rev, const nobj *o, size_t n,
                       const one_xguid *group)
{
    BLK_IN(w, pkw);
    one_xguid none, root;
    size_t i;
    mem_fill(&none, 0, sizeof none);
    mem_move(root.guid, K_REV_ROOT, 16);
    w_elem_start(w, n_rman, DE_REVISION_MANIFEST);
    w_start(w, SO_RM, 0, sz_xguid(rev) + sz_xguid(&none));
    w_xguid(w, rev);
    w_xguid(w, &none);
    for (i = 0; i < n; i++) {
        root.n = (uint32_t) i + 1u;
        w_start(w, SO_RM_ROOT, 0, sz_xguid(&root) + sz_xguid(&o[i].key));
        w_xguid(w, &root);
        w_xguid(w, &o[i].key);
    }
    w_start(w, SO_RM_GROUP, 0, sz_xguid(group));
    w_xguid(w, group);
    w_end(w, SO_DATA_ELEMENT);
    w_elem_start(w, n_cman, DE_CELL_MANIFEST);
    w_start(w, SO_CM_CURRENT, 0, sz_xguid(rev));
    w_xguid(w, rev);
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_new_cell_id
*
* Description: A Cell ID ([MS-FSSHTTPB] 2.2.1.10) of the default context
*              {84DEFAB9..}, 1 and the object space space ([MS-ONESTORE] 2.7.1,
*              2.7.3): its two Extended GUIDs, written (with w) or measured
*              (without: the return is its size either way).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       space      one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of w strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t w_new_cell_id(pkw *w, const one_xguid *space)
{
    BLK_IN_OPT(w, pkw);
    one_xguid ctx;
    mem_move(ctx.guid, K_ROOT_DATA, 16);
    ctx.n = 1u;
    if (w) {
        BLK_IN(w, pkw);
        w_xguid(w, &ctx);
        w_xguid(w, space);
    }
    return sz_xguid(&ctx) + sz_xguid(space);
}

/*
* Function: w_emit_new
*
* Description: The Put Changes request that makes the section s
*              (one_pkg_new_section; the design comment above has the parts and
*              the reasons): the head with no expected storage index and
*              NEW_FLAGS; the header cell's object group, revision manifest and
*              cell manifest; the root object space's; the storage manifest;
*              and the storage index mapping all of it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       s          nsec *    const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_new(pkw *w, const nsec *s)
{
    BLK_IN(w, pkw);
    one_xguid si, none, space, rev, group, root, header_space, x;
    mem_fill(&none, 0, sizeof none);
    xg_of(w, &si, NEW_SI);
    xg_of(w, &space, NEW_SPACE);
    xg_of(w, &rev, NEW_REV);
    xg_of(w, &group, NEW_GROUP);
    mem_move(header_space.guid, K_HEADER_SPACE, 16);
    header_space.n = 1u;

    w->len = 0;
    w->ser = 0;
    w_put_head(w, &si, &none, (uint8_t) NEW_FLAGS);
    /* the header cell: its object, its revision, its cell manifest */
    w_new_group(w, &s->header_group, &s->obj[0], 1);
    w_new_cell(w, NEW_HEADER_RMAN, NEW_HEADER_CMAN, &s->header_rev, &s->obj[0], 1, &s->header_group);
    /* the root object space: the section node (role 1), its metadata (2) */
    w_new_group(w, &group, &s->obj[1], 2);
    w_new_cell(w, NEW_RMAN, NEW_CMAN, &rev, &s->obj[1], 2, &group);
    /* the storage manifest: a section's schema, the two roots */
    w_elem_start(w, NEW_SMAN, DE_STORAGE_MANIFEST);
    w_start(w, SO_SM_SCHEMA, 0, 16);
    w_bytes(w, K_SCHEMA_ONE, 16);
    mem_move(root.guid, K_ROOT_HEADER, 16);
    root.n = 1u;
    w_start(w, SO_SM_ROOT, 0, sz_xguid(&root) + w_new_cell_id((pkw *) 0, &header_space));
    w_xguid(w, &root);
    (void) w_new_cell_id(w, &header_space);
    mem_move(root.guid, K_ROOT_DATA, 16);
    root.n = 2u;
    w_start(w, SO_SM_ROOT, 0, sz_xguid(&root) + w_new_cell_id((pkw *) 0, &space));
    w_xguid(w, &root);
    (void) w_new_cell_id(w, &space);
    w_end(w, SO_DATA_ELEMENT);
    /* the storage index: the manifest, the two cells, the two revisions */
    w_elem_start(w, NEW_SI, DE_STORAGE_INDEX);
    xg_of(w, &x, NEW_SMAN);
    w_start(w, SO_SI_MANIFEST, 0, sz_xguid(&x) + sz_serial(w));
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, NEW_HEADER_CMAN);
    w_start(w, SO_SI_CELL, 0, w_new_cell_id((pkw *) 0, &header_space) + sz_xguid(&x) + sz_serial(w));
    (void) w_new_cell_id(w, &header_space);
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, NEW_CMAN);
    w_start(w, SO_SI_CELL, 0, w_new_cell_id((pkw *) 0, &space) + sz_xguid(&x) + sz_serial(w));
    (void) w_new_cell_id(w, &space);
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, NEW_HEADER_RMAN);
    w_start(w, SO_SI_REVISION, 0, sz_xguid(&s->header_rev) + sz_xguid(&x) + sz_serial(w));
    w_xguid(w, &s->header_rev);
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, NEW_RMAN);
    w_start(w, SO_SI_REVISION, 0, sz_xguid(&rev) + sz_xguid(&x) + sz_serial(w));
    w_xguid(w, &rev);
    w_xguid(w, &x);
    w_serial(w);
    w_end(w, SO_DATA_ELEMENT);
    w_end(w, SO_PACKAGE);
    w_end(w, SO_REQUEST);
}

/*
* Function: one_pkg_new_section
*
* Description: The cobalt Put Changes request that makes a new, empty section
*              (onepkg.h; the design comment above has its parts and the
*              reasons): name is its file name with the extension, in UTF-16LE
*              without a terminating null (its CRC is Header.crcName), created
*              the FILETIME it is made at, colour its NotebookColor (a
*              COLORREF). Four GUIDs come from rnd: the request's identities,
*              its serial numbers, Header.guidFile and the section's
*              NotebookManagementEntityGuid. The request goes to out, allocated
*              from zone (dsc64_free1(out, zone)). Returns ONE_S_OK;
*              ONE_E_BADARG for no name, a name of an odd number of bytes, or
*              no random bytes; ONE_E_NOMEM.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       rnd        one_rand_fn         -               IN
*       name       dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       colour     uint32_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       Its three objects from the zone, not the stack (their builder grew)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_new_section(unsigned int zone, one_rand_fn rnd, const struct dsc64$descriptor *name,
                                 uint64_t created, uint32_t colour, struct dsc64$descriptor *out,
                                 const struct dsc$descriptor **why)
{
    DSC64_IN(name);
    static const uint8_t nul[2] = { 0, 0 };
    pkw w;
    nsec *s;
    struct dsc64$descriptor v;
    uint8_t file[16], ancestor[16], entity[16];
    uint32_t crc, reg;
    size_t i, sized;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!name->dsc64$q_length || (name->dsc64$q_length & 1u) || !rnd) {
        ONE_WHY(why, "no file name (UTF-16), or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    mem_fill(&w, 0, sizeof w);
    blk_init(&w.blk, pkw_BID, sizeof w);
    blk_init(&w.p.blk, pk_BID, sizeof w.p);
    dsc64_init(&w.out);
    dsc64_init(&w.p.file);
    w.p.zone = zone;
    w.st = ONE_S_OK;
    w.put = 1;
    w.serials = 1;
    mem_fill(ancestor, 0, sizeof ancestor);
    if (!w_guid(rnd, w.gid) || !w_guid(rnd, w.gser) || !w_guid(rnd, file) || !w_guid(rnd, entity)) {
        ONE_WHY(why, "no random bytes for a new GUID");
        return ONE_E_BADARG;
    }
    /* the three objects from the zone, not the stack: a block of some
     * kilobytes on the stack would have the compiler probe it page by page
     * (___chkstk_ms on Windows), a call nothing else needs */
    s = (nsec *) zalloc(zone, sizeof(nsec));
    if (!s) { ONE_WHY(why, "out of memory"); return ONE_E_NOMEM; }
    mem_fill(s, 0, sizeof *s);
    /* Header.crcName: the name and a null character, by the .one CRC */
    reg = one_crc32_run(ONE_CRC32_INIT, name);
    dsc64_view(&v, nul, sizeof nul);
    crc = ONE_CRC32_FINAL(one_crc32_run(reg, &v));

    /* the header cell's object, and its revision and group (2.7.2) */
    mem_move(s->obj[0].key.guid, K_HEADER_OBJECT, 16);
    s->obj[0].key.n = 1u;
    nset_guid(&s->obj[0], PRID_FILE_IDENTITY, file);
    nset_guid(&s->obj[0], PRID_FILE_ANCESTOR, ancestor);
    nset_u32(&s->obj[0], PRID_FILE_CODE, FFV_ONE);
    nset_u32(&s->obj[0], PRID_FILE_NAME_CRC, crc);
    for (i = 0; i < 16; i++) {
        s->header_rev.guid[i] = (uint8_t) (file[i] ^ ancestor[i] ^ K_HEADER_REV_XOR[i]);
        s->header_group.guid[i] = (uint8_t) (s->header_rev.guid[i] ^ K_HEADER_GROUP_XOR[i]);
    }
    s->header_rev.n = crc ^ (uint32_t) FFV_ONE;
    s->header_group.n = s->header_rev.n ^ HEADER_GROUP_XOR_N;
    /* the section node and its metadata ([MS-ONE] 2.2.17, 2.2.31) */
    s->obj[1].jcid = JCID_SECTION_NODE;
    xg_of(&w, &s->obj[1].key, NEW_NODE);
    nset_guid(&s->obj[1], PRID_ENTITY_GUID, entity);
    nset_u64(&s->obj[1], PRID_TOPOLOGY_TIME, created);
    s->obj[2].jcid = JCID_SECTION_META;
    xg_of(&w, &s->obj[2].key, NEW_META);
    nset_u32(&s->obj[2], PRID_NOTEBOOK_COLOUR, colour);
    nset_u32(&s->obj[2], PRID_SCHEMA_READ, SCHEMA_REVISION);
    nset_u32(&s->obj[2], PRID_SCHEMA_WRITE, SCHEMA_REVISION);
    if (!nset_done(&s->obj[0]) || !nset_done(&s->obj[1]) || !nset_done(&s->obj[2])) {
        W_FAIL(&w, ONE_E_CORRUPT, "internal: a new object's properties do not fit");
        goto done;
    }

    /* size, allocate, write */
    w.writing = 0;
    w_emit_new(&w, s);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    w.writing = 1;
    w_emit_new(&w, s);
    if (w.st == ONE_S_OK && w.len != sized) W_FAIL(&w, ONE_E_CORRUPT, "internal: the two passes of the writer disagree");
    if (w.st == ONE_S_OK) {
        mem_move(out, &w.out, sizeof *out);
        dsc64_init(&w.out);
    }
done:
    if (w.out.dsc64$pq_pointer) dsc64_free1(&w.out, zone);
    zfree(zone, s);
    mem_fill(file, 0, sizeof file);
    mem_fill(entity, 0, sizeof entity);
    if (w.st != ONE_S_OK && why) *why = w.p.why;
    return w.st;
}

/*
* Function: nset_refs
*
* Description: A property that references objects (an ObjectID, type 0x8, or an
*              ArrayOfObjectIDs, type 0x9 - [MS-ONESTORE] 2.6.6): the objects
*              keys (n of them; an ObjectID takes exactly one) are noted in the
*              set's references, in this property's place among them, and an
*              array's value is their count, four bytes. References past
*              NSET_REFS, or a type that references no object, mark the set
*              full; nset_done refuses it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       o          nobj *       -               IN/OUT
*       prid       uint32_t     -               IN
*       keys       one_xguid *  const           IN
*       n          size_t       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_refs(nobj *o, uint32_t prid, const one_xguid *keys, size_t n)
{
    static const $DESCRIPTOR(k_none, "");
    uint32_t type = (prid >> 26) & 0x1Fu;
    size_t i;
    if ((type != 0x8u && type != 0x9u) || (type == 0x8u && n != 1u) || n > NSET_REFS - o->nrefs) {
        o->full = 1;
    } else {
        for (i = 0; i < n; i++) mem_move(&o->refs[o->nrefs++], &keys[i], sizeof keys[i]);
        if (type == 0x9u) nset_u32(o, prid, (uint32_t) n);
        else nset_add(o, prid, &k_none);
    }
}

/*
* Function: nset_spaces
*
* Description: A property that references object spaces (an
*              ArrayOfObjectSpaceIDs, type 0xB): the spaces cells (n Cell IDs:
*              a space's default context and the space, as OneNote writes such
*              a reference in the packaging) are noted in the set's references
*              to spaces, and the value is their count, four bytes. As
*              nset_refs for what marks the set full.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       cells      cellid *  const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_spaces(nobj *o, uint32_t prid, const cellid *cells, size_t n)
{
    size_t i;
    if (((prid >> 26) & 0x1Fu) != 0xBu || n > NSET_REFS - o->ncells) {
        o->full = 1;
    } else {
        for (i = 0; i < n; i++) mem_move(&o->cells[o->ncells++], &cells[i], sizeof cells[i]);
        nset_u32(o, prid, (uint32_t) n);
    }
}

/*
* Function: nset_bool
*
* Description: A Boolean property (type 0x2): its value is the ID's top bit
*              ([MS-ONESTORE] 2.6.6, boolValue), and it has no bytes of its
*              own.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       v          int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_bool(nobj *o, uint32_t prid, int v)
{
    static const $DESCRIPTOR(k_none, "");
    nset_add(o, (prid & 0x7FFFFFFFu) | (v ? 0x80000000u : 0u), &k_none);
}

/*
* Function: nset_small
*
* Description: A property of one or two bytes (types 0x3 and 0x4): v, least
*              significant byte first, in as many bytes as the ID's type says.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       v          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_small(nobj *o, uint32_t prid, uint32_t v)
{
    uint8_t b[2];
    struct dsc$descriptor d;
    size_t n = ((prid >> 26) & 0x1Fu) == 0x3u ? 1u : 2u;
    put_le(b, v, n);
    dsc_view(&d, b, n);
    nset_add(o, prid, &d);
}

/*
* Function: nset_text
*
* Description: A string property (type 0x7) whose value is text: UTF-16LE text
*              (an even number of bytes, without a terminator) stored as
*              OneNote stores such a string - its length in four bytes, the
*              text, and one 16-bit null, which the length counts (a page
*              OneNote Online made: an empty CachedTitleString is two bytes,
*              both zero). Text the buffers cannot hold marks the set full.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          nobj *              -               IN/OUT
*       prid       uint32_t            -               IN
*       text       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its stores checked against the field; an odd number of bytes refused
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_text(nobj *o, uint32_t prid, const struct dsc64$descriptor *text)
{
    DSC64_IN(text);
    static const $DESCRIPTOR(k_none, "");
    static const uint8_t k_nul[2] = { 0, 0 };
    struct dsc$descriptor data, chars, nul;
    size_t n = (size_t) text->dsc64$q_length, at;
    /* the ID, with no bytes of its own, through nset_add; then the value,
     * stored here: its length (the terminator counted), the text, the
     * terminator - each store checked against the values' field (nset_le,
     * dsc_put). A text of an odd number of bytes is not UTF-16, and one
     * that is no string (dsc64_text) does not fit anyway. */
    nset_add(o, prid, &k_none);
    at = o->ndata;
    dsc_view(&data, o->data, sizeof o->data);
    dsc_view(&nul, k_nul, sizeof k_nul);
    if (o->full || (n & 1u) || !$VMS_STATUS_SUCCESS(dsc64_text(&chars, text, 0, n)) || chars.dsc$w_length != n ||
        !nset_le(&data, &at, (uint64_t) n + 2u, 4) || !dsc_put(&data, at, &chars) || !dsc_put(&data, at + n, &nul)) {
        o->full = 1;
    } else {
        o->ndata = at + n + 2u;
    }
}

/*
* Function: nset_ascii
*
* Description: A string property (type 0x7) from an ASCII constant, stored as
*              nset_text stores text: each character as a UTF-16 code unit, and
*              the terminator. For the style and font names of a new page.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       o          nobj *            -               IN/OUT
*       prid       uint32_t          -               IN
*       ascii      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ascii is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       The status of the view asked: no view, no property
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_ascii(nobj *o, uint32_t prid, const struct dsc$descriptor *ascii)
{
    DSC_IN(ascii);
    uint8_t u[64];
    struct dsc64$descriptor t;
    size_t i, n = ascii->dsc$w_length;
    if (n > sizeof u / 2u) {
        o->full = 1;
    } else {
        for (i = 0; i < n; i++) {
            u[2u * i] = (uint8_t) ascii->dsc$a_pointer[i];
            u[2u * i + 1u] = 0;
        }
        if ($VMS_STATUS_SUCCESS(dsc64_view(&t, u, 2u * n))) nset_text(o, prid, &t);
        else o->full = 1;
    }
}

/* ---- a new page through cobalt -------------------------------------------------
 *
 * OneNote Online's "+ Page", as a Put Changes on the section's file
 * ([MS-FSSHTTPB] 2.2.2.1.4), built on the section as the host's Query Changes
 * answer gives it, and with that answer's storage index as the expected one -
 * as a save (w_emit_put): a section changed meanwhile is refused with
 * coherency failure, never overwritten. What it adds, as OneNote lays a page
 * out (a section read from SharePoint, whose second page OneNote Online made,
 * is the model; [MS-ONE] gives the rules):
 *
 *   a new page object space (PageObjectSpace, [MS-ONE] 2.1.10) - its cell is
 *   its default context and itself, as every page's - whose one revision
 *   declares the roots: the page manifest (content, role 1) and the page's
 *   metadata (role 2). Its objects:
 *     jcidPageManifestNode   ContentChildNodesOfPageManifest: the page node
 *                            (2.2.47: "MUST be set ... exactly one element")
 *     jcidPageMetaData       CachedTitleString (the title), the page's
 *                            NotebookManagementEntityGuid, PageLevel 1 (a
 *                            page, not a subpage), both schema revisions, the
 *                            TopologyCreationTimeStamp
 *     jcidPageNode           LastModifiedTime, StructureElementChildNodes
 *                            (the title node), and the page's layout as
 *                            OneNote Online writes it: its size, margins and
 *                            their origin, portrait, collisions resolved,
 *                            left to right
 *     jcidTitleNode          at the page's origin, its one outline
 *     jcidOutlineNode        the title's outline, as OneNote Online's:
 *                            title text, not selectable, its structure kept
 *     jcidOutlineElementNode the title's paragraph
 *     jcidRichTextOENode     the title's text (RichEditTextUnicode, with the
 *                            terminating null OneNote writes), its
 *                            ParagraphStyle
 *     jcidParagraphStyleObject  "PageTitle": Calibri Light, 20 points - the
 *                            title style of the model
 *   (The model's page also has a line with the date and time, a version
 *   history context, a revision metadata root and authors; [MS-ONE] makes
 *   none of them necessary - "if present" - and a new page goes without.)
 *
 *   in the section's root object space, a new revision on its current one:
 *     the section node again, its ElementChildNodesOfSection with one more
 *     page series at the end ([MS-ONE] 2.2.48: each "MUST reference a
 *     jcidPageSeriesNode") - a page series is a page with its subpages, and
 *     OneNote gives each page of a section its own (the model: two pages,
 *     two series); every other property and reference as it was;
 *     a new jcidPageSeriesNode: ChildGraphSpaceElementNodes, the new page's
 *     space; MetaDataObjectsAboveGraphSpace, the page's metadata as the
 *     section lists it (2.2.18); its own NotebookManagementEntityGuid and
 *     TopologyCreationTimeStamp;
 *     that jcidPageMetaData: as the page's own, under an identity of the
 *     root space - the model has the same GUID in both.
 *
 * Every new part is numbered under the request's own GUID (as a save's,
 * "the writer" above says why). Not verified here: that SharePoint and
 * OneNote take the result; it is read back by the reader above, and the
 * tests apply it as a host does. */

/* properties of a new page, by the names [MS-ONE] 2.1.12 gives them */
#define PRID_ELEMENT_CHILDREN   0x24001C20u   /* ElementChildNodesOf...: section, title, outline */
#define PRID_CONTENT_CHILDREN   0x24001C1Fu   /* ContentChildNodesOf...: page manifest, outline element */
#define PRID_STRUCTURE_CHILDREN 0x24001D5Fu   /* StructureElementChildNodes: a page's title node */
#define PRID_META_ABOVE         0x24003442u   /* MetaDataObjectsAboveGraphSpace */
#define PRID_CHILD_SPACES       0x2C001D63u   /* ChildGraphSpaceElementNodes */
#define PRID_LAST_MODIFIED      0x14001D7Au   /* LastModifiedTime (a Time32) */
#define PRID_CACHED_TITLE       0x1C001CF3u   /* CachedTitleString */
#define PRID_PAGE_LEVEL         0x14001DFFu   /* PageLevel */
#define PRID_PAGE_WIDTH         0x14001C01u   /* PageWidth */
#define PRID_PAGE_HEIGHT        0x14001C02u   /* PageHeight */
#define PRID_MARGIN_TOP         0x14001C4Cu   /* PageMarginTop */
#define PRID_MARGIN_BOTTOM      0x14001C4Du   /* PageMarginBottom */
#define PRID_MARGIN_LEFT        0x14001C4Eu   /* PageMarginLeft */
#define PRID_MARGIN_RIGHT       0x14001C4Fu   /* PageMarginRight */
#define PRID_MARGIN_ORIGIN_X    0x14001D0Fu   /* PageMarginOriginX */
#define PRID_MARGIN_ORIGIN_Y    0x14001D10u   /* PageMarginOriginY */
#define PRID_RESOLVE_COLLISIONS 0x08001CDCu   /* LayoutResolveChildCollisions */
#define PRID_PORTRAIT           0x08001C8Eu   /* PortraitPage */
#define PRID_EDIT_ROOT_RTL      0x08001C92u   /* EditRootRTL */
#define PRID_OFFSET_HORIZ       0x14001C14u   /* OffsetFromParentHoriz */
#define PRID_OFFSET_VERT        0x14001C15u   /* OffsetFromParentVert */
#define PRID_ALIGN_IN_PARENT    0x14001C3Eu   /* LayoutAlignmentInParent */
#define PRID_ALIGN_SELF         0x14001C84u   /* LayoutAlignmentSelf */
#define PRID_COLLISION_PRIO     0x14001CF1u   /* LayoutCollisionPriority */
#define PRID_INDENTS            0x1C001C12u   /* RgOutlineIndentDistance */
#define PRID_CHILD_LEVEL        0x0C001C03u   /* OutlineElementChildLevel (one byte) */
#define PRID_MAX_HEIGHT         0x14001C1Cu   /* LayoutMaxHeight */
#define PRID_MIN_WIDTH          0x14001CECu   /* LayoutMinimumOutlineWidth */
#define PRID_NOT_MOVABLE        0x08001CF9u   /* DescendantsCannotBeMoved */
#define PRID_NOT_SELECTABLE     0x08001CB2u   /* CannotBeSelected */
#define PRID_TITLE_TEXT         0x08001CB4u   /* IsTitleText */
#define PRID_ENFORCE_STRUCTURE  0x08001C91u   /* EnforceOutlineStructure */
#define PRID_TIGHT              0x08001CFFu   /* LayoutTightAlignment */
#define PRID_CREATION_TIME      0x14001D09u   /* CreationTimeStamp (a Time32) */
#define PRID_PARA_STYLE         0x2000342Cu   /* ParagraphStyle */
#define PRID_RICH_TEXT          0x1C001C22u   /* RichEditTextUnicode */
#define PRID_STYLE_ID           0x1C00345Au   /* ParagraphStyleId */
#define PRID_BOLD               0x08001C04u   /* Bold */
#define PRID_ITALIC             0x08001C05u   /* Italic */
#define PRID_UNDERLINE          0x08001C06u   /* Underline */
#define PRID_STRIKE             0x08001C07u   /* Strikethrough */
#define PRID_SUPERSCRIPT        0x08001C08u   /* Superscript */
#define PRID_SUBSCRIPT          0x08001C09u   /* Subscript */
#define PRID_FONT               0x1C001C0Au   /* Font */
#define PRID_FONT_SIZE          0x10001C0Bu   /* FontSize, in half-points */
#define PRID_FONT_COLOUR        0x14001C0Cu   /* FontColor */
#define PRID_HIGHLIGHT          0x14001C0Du   /* Highlight */
#define PRID_SPACE_BEFORE       0x1400342Eu   /* ParagraphSpaceBefore */
#define PRID_SPACE_AFTER        0x1400342Fu   /* ParagraphSpaceAfter */
#define PRID_LINE_SPACING       0x14003430u   /* ParagraphLineSpacingExact */
#define JCID_PAGE_SERIES        0x00060008u   /* jcidPageSeriesNode */
#define JCID_PAGE_MANIFEST      0x00060037u   /* jcidPageManifestNode */
#define JCID_PAGE_META          0x00020030u   /* jcidPageMetaData */
#define JCID_PAGE_NODE          0x0006000Bu   /* jcidPageNode */
#define JCID_TITLE_NODE         0x0006002Cu   /* jcidTitleNode */
#define JCID_OUTLINE            0x0006000Cu   /* jcidOutlineNode */
#define JCID_OUTLINE_ELEMENT    0x0006000Du   /* jcidOutlineElementNode */
#define JCID_RICH_TEXT          0x0006000Eu   /* jcidRichTextOENode */
#define JCID_PARA_STYLE         0x0012004Du   /* jcidParagraphStyleObject */

/* values of the model's page (floats as their bits, little-endian IEEE 754) */
#define F32_0             0x00000000u
#define F32_0_4           0x3ECCCCCDu   /* PageMarginOriginY */
#define F32_0_6           0x3F19999Au   /* the title outline's LayoutMaxHeight */
#define F32_1             0x3F800000u   /* top and bottom margins, PageMarginOriginX */
#define F32_2             0x40000000u   /* left and right margins */
#define F32_4_5           0x40900000u   /* the title outline's LayoutMinimumOutlineWidth */
#define F32_PAGE_WIDTH    0x41A78D50u
#define F32_PAGE_HEIGHT   0x41AE0000u
#define TITLE_ALIGN_NODE  0x0009000Cu   /* the title node's LayoutAlignmentInParent */
#define TITLE_ALIGN_SELF  0x0000000Cu   /* the title outline's LayoutAlignmentSelf */
#define COLOUR_AUTO       0xFF000000u   /* FontColor and Highlight: none set */
#define TITLE_POINTS2     40u           /* 20 points, in half-points */
#define PAGE_LEVEL_TOP    1u            /* PageLevel: a page, not a subpage */
/* the seconds from 1601-01-01 (a FILETIME's start) to 1980-01-01 (a Time32's,
 * [MS-ONE] 2.3.1), and the FILETIME's units in a second */
#define FT_TO_1980        11960006400ull
#define FT_PER_SECOND     10000000ull

/* RgOutlineIndentDistance of the model's title outline: its 20 bytes */
static const uint8_t K_TITLE_INDENTS[20] = {
    0x04,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x40,0x3F, 0x00,0x00,0x40,0x3F };

/* the numbers of the new parts under the request's GUID */
enum {
    PG_SPACE = 1, PG_MANIFEST, PG_META, PG_PAGE, PG_TITLE, PG_OUTLINE, PG_ELEMENT, PG_TEXT, PG_STYLE,
    PG_REV, PG_GROUP, PG_RMAN, PG_CMAN,
    PG_SERIES, PG_ROOT_META, PG_ROOT_GROUP, PG_ROOT_RID, PG_ROOT_RMAN, PG_ROOT_CMAN, PG_SI
};
#define PG_OBJECTS   8u   /* the page space's objects; the first two its roots */
#define PG_TITLE_MAX 510u /* bytes of a title: 255 UTF-16 code units        */

/* what a new page's request is made of: the page space's objects, the root
 * space's new ones, and the section node's new property set. It holds a
 * descriptor, so it is a control block (dsc.h, "control blocks"): made in
 * one place, one_pkg_new_page, and checked where it is handed on. */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    nobj      obj[PG_OBJECTS];   /* manifest, metadata (the roots), page,
                                  * title, outline, element, text, style       */
    nobj      root[2];           /* the page series, the page's metadata      */
    struct dsc64$descriptor pset;    /* the section node's new set ...       */
    uint64_t  nref;              /* ... and how many objects it references    */
} npage;
#define npage_BID BLK$K_NPAGE

/* what w_root_part looks for: the role, and what it found */
typedef struct { uint32_t role; one_xguid key; int found; } wroot;

/*
* Function: w_root_part
*
* Description: A part of a revision manifest: a root declare of the role sought
*              ([MS-ONESTORE] 2.7.4: {4A3717F8-1C14-49E7-9526-81D942DE1741} and
*              the role) is taken, unless one was found already - the chain is
*              walked from the current revision back, and the newest
*              declaration is the one in force. so_each's callback.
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
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_root_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    wroot *r = (wroot *) ctx;
    one_xguid root, obj;
    cur c;
    if (h->type == SO_RM_ROOT && !r->found) {
        cur_init(p, &c, h->at, h->at + h->len);
        c_xguid(p, &c, &root);
        c_xguid(p, &c, &obj);
        if (c.bad) { PK_WHY(p, "packaging: a root of a revision manifest is malformed"); return 0; }
        if (xis(&root, r->role, K_REV_ROOT)) {
            mem_move(&r->key, &obj, sizeof obj);
            r->found = 1;
        }
    }
    return 1;
}

/*
* Function: w_root_of
*
* Description: The object that is the root of role role of the object space
*              osid: its cell in the default context (the reader's), that
*              cell's current revision, and back along the revision chain -
*              bounded by CHAIN_MAX, no revision twice - to the newest root
*              declare of that role. 1 with the object's identity in *key, or 0
*              with the reason in w (W_FAIL).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       osid       one_xguid *  const           IN
*       role       uint32_t     -               IN
*       key        one_xguid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       The search for the cell ends by its condition, not by a break
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_root_of(pkw *w, const one_xguid *osid, uint32_t role, one_xguid *key)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    const delem *cm, *e, **chain;
    one_xguid rev;
    rhead h;
    wroot r;
    size_t i, k, nchain = 0;
    int ok = 1;

    /* the space's cell: the first mapping of the default context and osid */
    i = 0;
    while (i < w->nwm &&
           !(w->wm[i].type == SO_SI_CELL && xis(&w->wm[i].cell.a, 1, K_ROOT_DATA) && xeq(&w->wm[i].cell.b, osid)))
        i++;
    if (i == w->nwm) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section's root object space has no cell"); return 0; }
    cm = find_elem(p, &w->wm[i].map, DE_CELL_MANIFEST);
    if (!cm) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the root object space's cell manifest is missing"); return 0; }
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cm->body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the root object space's cell manifest cannot be read");
        return 0;
    }
    /* the chain, newest first, bounded and without repeats (as w_space) */
    chain = (const delem **) zalloc(p->zone, CHAIN_MAX * sizeof(const delem *));
    if (!chain) { W_FAIL(w, ONE_E_NOMEM, "out of memory"); return 0; }
    mem_fill(&r, 0, sizeof r);
    r.role = role;
    while (ok && !r.found && !xnull(&rev)) {
        e = find_rev(p, &rev);
        ok = e && nchain < CHAIN_MAX;
        for (k = 0; ok && k < nchain; k++) ok = chain[k] != e;
        if (ok) {
            chain[nchain++] = e;
            ok = so_each(p, e->body, SO_DATA_ELEMENT, w_root_part, &r, (size_t *) 0) && rev_head(p, e, &h);
        }
        if (ok) mem_move(&rev, &h.base, sizeof rev);
    }
    zfree(p->zone, (void *) chain);
    if (!r.found) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section's root object space declares no section node"); return 0; }
    mem_move(key, &r.key, sizeof r.key);
    return 1;
}

/* where the section node's arrays are split for the new page series: the
 * objects it references begin at after_count (behind their count), the new
 * one goes in at ins_at - after the last of its ElementChildNodesOfSection -
 * and both arrays, the objects' and the object spaces', end at arrays_end */
typedef struct {
    uint64_t nref;               /* the objects it references, now            */
    size_t   after_count;        /* the first Extended GUID, after the count  */
    size_t   ins_at;             /* where the new one goes                    */
    size_t   arrays_end;         /* the end of both arrays                    */
} wsplit;

/*
* Function: w_page_section
*
* Description: The section node's property set with one more page series, the
*              new one, ser, at the end of its ElementChildNodesOfSection - or
*              that property added, with the one series, where the node has
*              none (a section has no page series by default, [MS-ONE] 2.2.48;
*              a new section's node has none). The set is read as [MS-ONESTORE]
*              2.6 lays it out: the stream of object references (OIDs) and,
*              where present, of object spaces and contexts; the count of
*              properties, their IDs, their values. A property's objects are
*              its CompactIDs in OIDs, in the order of the IDs (2.6.1), an
*              ObjectID one, an ArrayOfObjectIDs as many as its value says; so
*              the new reference goes in after those of ElementChildNodes, the
*              array's count grows by one, and the OIDs count too. The same
*              place in the object's Extended GUID array takes the new series'
*              identity (sp says where; w_page_root writes the arrays). Every
*              other byte is copied as it was. A set with a property that holds
*              properties (types 0x10, 0x11), whose references this does not
*              count, or whose references do not add up, is refused. 1 with the
*              new set in pg->pset (zone memory), or 0 with the reason in w.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       pg         npage *      -               IN/OUT
*       ser        one_xguid *  const           IN
*       sp         wsplit *     -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or pg is not a valid npage.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       A count of references from the file compared with what is left, then added
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_page_section(pkw *w, npage *pg, const one_xguid *ser, wsplit *sp)
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    const wobj *o = &w->ob[0];
    const struct dsc64$descriptor *img = &w->p.file;
    struct dsc64$descriptor part;
    uint8_t b[4];
    size_t at = o->pset_at, end = o->pset_at + o->pset_len, oids_at, streams_end, prids_at, data_at, off;
    size_t value_at = 0, newlen, put, k;
    uint32_t h1, h, id, type, nprops = 0, cnt = 0, oid = 0, ins = 0, refs;
    uint64_t vsize;
    int found = 0, ok;
    cur c;
    one_xguid g;

    /* the streams: OIDs, then OSIDs unless OsidStreamNotPresent, then
     * ContextIDs if the OSIDs header says ExtendedStreamsPresent */
    ok = dsc64_get(b, 4, img, at);
    h1 = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
    oids_at = at + 4u;
    off = oids_at + 4u * (size_t) (h1 & 0xFFFFFFu);
    if (ok && !(h1 & 0x80000000u)) {
        ok = dsc64_get(b, 4, img, off);
        h = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
        off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        if (ok && (h & 0x40000000u)) {
            ok = dsc64_get(b, 4, img, off);
            h = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
            off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        }
    }
    streams_end = off;
    ok = ok && streams_end <= end && dsc64_get(b, 2, img, off);
    nprops = (uint32_t) b[0] | ((uint32_t) b[1] << 8);
    prids_at = off + 2u;
    data_at = prids_at + 4u * (size_t) nprops;
    off = data_at;
    ok = ok && data_at <= end;
    /* the properties in order: each value's size by its type (2.6.6), and
     * the objects each references */
    for (k = 0; ok && k < nprops; k++) {
        ok = dsc64_get(b, 4, img, prids_at + 4u * k);
        id = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
        type = (id >> 26) & 0x1Fu;
        vsize = 0;
        refs = 0;
        if (type == 0x3u) vsize = 1;
        else if (type == 0x4u) vsize = 2;
        else if (type == 0x5u) vsize = 4;
        else if (type == 0x6u) vsize = 8;
        else if (type == 0x8u) refs = 1;
        else if (type == 0x7u || type == 0x9u || type == 0xBu || type == 0xDu) {
            /* a length, or a count of references, in four bytes */
            ok = ok && dsc64_get(b, 4, img, off);
            cnt = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
            vsize = type == 0x7u ? 4u + (uint64_t) cnt : 4u;
            if (type == 0x9u) refs = cnt;
        } else if (type != 0x1u && type != 0x2u && type != 0xAu && type != 0xCu) {
            ok = 0;
        }
        /* what the properties reference adds up to the OIDs' count and no
         * more: a count from the file is compared with what is left of that
         * count before it is added - the sum of two such counts could wrap,
         * and a sum that wrapped could pass for the right one below */
        ok = ok && refs <= (h1 & 0xFFFFFFu) - oid;
        if (ok && (id & 0x7FFFFFFFu) == PRID_ELEMENT_CHILDREN) {
            found = 1;
            value_at = off;
            ins = oid + refs;
        }
        ok = ok && vsize <= (uint64_t) (end - off);
        if (ok) {
            oid += refs;
            off += (size_t) vsize;
        }
    }
    if (!ok || oid != (h1 & 0xFFFFFFu) || (uint64_t) oid != o->nref || o->ncell != 0) {
        W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the section node's property set is not one this writer can extend");
        return 0;
    }
    if (!found) ins = oid;

    /* the new set: OIDs with the new CompactID at ins, the other streams,
     * the IDs (and the new one at the end where the property was missing),
     * the values (the count of ElementChildNodes one more, or the new count
     * of 1 after the last value), and whatever followed the values */
    newlen = o->pset_len + 4u + (found ? 0u : 8u);
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&pg->pset, (uint64_t) newlen, w->p.zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    put = 0;
    put_le(b, (uint64_t) ((h1 & 0xFF000000u) | (oid + 1u)), 4);
    ok = $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 4)) && dsc64_put(&pg->pset, put, &part);
    put += 4;
    dsc64_part(&part, img, oids_at, 4u * (uint64_t) ins);
    ok = ok && dsc64_put(&pg->pset, put, &part);
    put += 4u * (size_t) ins;
    put_le(b, (uint64_t) (ser->n & 0xFFu), 4);
    ok = ok && $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 4)) && dsc64_put(&pg->pset, put, &part);
    put += 4;
    dsc64_part(&part, img, oids_at + 4u * (uint64_t) ins, streams_end - oids_at - 4u * (size_t) ins);
    ok = ok && dsc64_put(&pg->pset, put, &part);
    put += streams_end - oids_at - 4u * (size_t) ins;
    put_le(b, (uint64_t) (nprops + (found ? 0u : 1u)), 2);
    ok = ok && $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 2)) && dsc64_put(&pg->pset, put, &part);
    put += 2;
    dsc64_part(&part, img, prids_at, 4u * (uint64_t) nprops);
    ok = ok && dsc64_put(&pg->pset, put, &part);
    put += 4u * (size_t) nprops;
    if (!found) {
        put_le(b, PRID_ELEMENT_CHILDREN, 4);
        ok = ok && $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 4)) && dsc64_put(&pg->pset, put, &part);
        put += 4;
        dsc64_part(&part, img, data_at, off - data_at);
        ok = ok && dsc64_put(&pg->pset, put, &part);
        put += off - data_at;
        put_le(b, 1u, 4);
        ok = ok && $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 4)) && dsc64_put(&pg->pset, put, &part);
        put += 4;
        value_at = off;
    } else {
        dsc64_part(&part, img, data_at, value_at - data_at);
        ok = ok && dsc64_put(&pg->pset, put, &part);
        put += value_at - data_at;
        ok = ok && dsc64_get(b, 4, img, value_at);
        cnt = (uint32_t) b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
        put_le(b, (uint64_t) cnt + 1u, 4);
        ok = ok && $VMS_STATUS_SUCCESS(dsc64_view(&part, b, 4)) && dsc64_put(&pg->pset, put, &part);
        put += 4;
        value_at += 4u;
    }
    dsc64_part(&part, img, value_at, end - value_at);
    ok = ok && dsc64_put(&pg->pset, put, &part);
    put += end - value_at;
    if (!ok || put != newlen) {
        W_FAIL(w, ONE_E_CORRUPT, "internal: the section node's new property set does not add up");
        return 0;
    }

    /* the Extended GUID array: its count, then each identity; the new one
     * goes before the ins-th (after the last, when ins is the count) */
    cur_init(&w->p, &c, o->arrays_at, o->arrays_end);
    sp->nref = c_cu64(&w->p, &c);
    sp->after_count = c.at;
    sp->ins_at = c.at;
    for (k = 0; !c.bad && k < (size_t) sp->nref; k++) {
        c_xguid(&w->p, &c, &g);
        if (k + 1u == (size_t) ins) sp->ins_at = c.at;
    }
    sp->arrays_end = o->arrays_end;
    if (c.bad || sp->nref != o->nref) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section node's references do not match its property set");
        return 0;
    }
    sp->nref++;
    pg->nref = sp->nref;
    return 1;
}

/*
* Function: w_page_objects
*
* Description: The new page's objects (the comment "a new page through cobalt"
*              lists them and their properties): the page space's eight in
*              pg->obj - the manifest and the metadata first, as the revision's
*              roots of role 1 and 2 - and the root space's page series and
*              page metadata in pg->root. title is the title in UTF-16LE
*              without a terminator; created a FILETIME, from which the Time32
*              of LastModifiedTime and CreationTimeStamp is taken (seconds
*              since 1980, [MS-ONE] 2.3.1); page and series are the
*              NotebookManagementEntityGuid of the page and of its series. 1,
*              or 0 where a set did not fit (nset_done).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               const           IN
*       pg         npage *             -               IN/OUT
*       title      dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       page       uint8_t *           const           IN
*       series     uint8_t *           const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or pg is not a valid npage.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_page_objects(const pkw *w, npage *pg, const struct dsc64$descriptor *title, uint64_t created,
                          const uint8_t *page, const uint8_t *series)
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    DSC64_IN(title);
    static const $DESCRIPTOR(k_style, "PageTitle");
    static const $DESCRIPTOR(k_font, "Calibri Light");
    nobj *m;
    one_xguid key;
    cellid cell;
    uint64_t secs = created / FT_PER_SECOND;
    uint32_t t32 = secs > FT_TO_1980 && secs - FT_TO_1980 < 0xFFFFFFFFull ? (uint32_t) (secs - FT_TO_1980) : 0u;
    size_t i;
    int ok = 1;

    for (i = 0; i < PG_OBJECTS; i++) mem_fill(&pg->obj[i], 0, sizeof pg->obj[i]);
    for (i = 0; i < 2u; i++) mem_fill(&pg->root[i], 0, sizeof pg->root[i]);

    /* the page manifest: its one page node */
    m = &pg->obj[0];
    m->jcid = JCID_PAGE_MANIFEST;
    xg_of(w, &m->key, PG_MANIFEST);
    xg_of(w, &key, PG_PAGE);
    nset_refs(m, PRID_CONTENT_CHILDREN, &key, 1);

    /* the page's metadata, and the same as the section lists it */
    for (i = 0; i < 2u; i++) {
        m = i ? &pg->root[1] : &pg->obj[1];
        m->jcid = JCID_PAGE_META;
        xg_of(w, &m->key, i ? PG_ROOT_META : PG_META);
        nset_text(m, PRID_CACHED_TITLE, title);
        nset_guid(m, PRID_ENTITY_GUID, page);
        nset_u32(m, PRID_PAGE_LEVEL, PAGE_LEVEL_TOP);
        nset_u32(m, PRID_SCHEMA_READ, SCHEMA_REVISION);
        nset_u32(m, PRID_SCHEMA_WRITE, SCHEMA_REVISION);
        nset_u64(m, PRID_TOPOLOGY_TIME, created);
    }

    /* the page node: its title node, its layout */
    m = &pg->obj[2];
    m->jcid = JCID_PAGE_NODE;
    xg_of(w, &m->key, PG_PAGE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_TITLE);
    nset_refs(m, PRID_STRUCTURE_CHILDREN, &key, 1);
    nset_bool(m, PRID_RESOLVE_COLLISIONS, 1);
    nset_bool(m, PRID_PORTRAIT, 1);
    nset_u32(m, PRID_MARGIN_TOP, F32_1);
    nset_u32(m, PRID_MARGIN_BOTTOM, F32_1);
    nset_u32(m, PRID_MARGIN_LEFT, F32_2);
    nset_u32(m, PRID_MARGIN_RIGHT, F32_2);
    nset_u32(m, PRID_PAGE_WIDTH, F32_PAGE_WIDTH);
    nset_u32(m, PRID_PAGE_HEIGHT, F32_PAGE_HEIGHT);
    nset_bool(m, PRID_EDIT_ROOT_RTL, 0);
    nset_u32(m, PRID_MARGIN_ORIGIN_X, F32_1);
    nset_u32(m, PRID_MARGIN_ORIGIN_Y, F32_0_4);

    /* the title node, at the page's origin, and its outline */
    m = &pg->obj[3];
    m->jcid = JCID_TITLE_NODE;
    xg_of(w, &m->key, PG_TITLE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    nset_u32(m, PRID_OFFSET_HORIZ, F32_0);
    nset_u32(m, PRID_OFFSET_VERT, F32_0);
    nset_u32(m, PRID_ALIGN_IN_PARENT, TITLE_ALIGN_NODE);
    nset_u32(m, PRID_ALIGN_SELF, 0u);
    nset_u32(m, PRID_COLLISION_PRIO, 0u);
    xg_of(w, &key, PG_OUTLINE);
    nset_refs(m, PRID_ELEMENT_CHILDREN, &key, 1);

    /* the title's outline */
    m = &pg->obj[4];
    m->jcid = JCID_OUTLINE;
    xg_of(w, &m->key, PG_OUTLINE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_ELEMENT);
    nset_refs(m, PRID_ELEMENT_CHILDREN, &key, 1);
    {
        uint8_t v[4u + sizeof K_TITLE_INDENTS];
        struct dsc$descriptor d;
        put_le(v, sizeof K_TITLE_INDENTS, 4);
        mem_move(v + 4, K_TITLE_INDENTS, sizeof K_TITLE_INDENTS);
        dsc_view(&d, v, sizeof v);
        nset_add(m, PRID_INDENTS, &d);
    }
    nset_small(m, PRID_CHILD_LEVEL, 1u);
    nset_u32(m, PRID_MAX_HEIGHT, F32_0_6);
    nset_bool(m, PRID_NOT_MOVABLE, 1);
    nset_bool(m, PRID_NOT_SELECTABLE, 1);
    nset_bool(m, PRID_TITLE_TEXT, 1);
    nset_bool(m, PRID_ENFORCE_STRUCTURE, 1);
    nset_u32(m, PRID_MIN_WIDTH, F32_4_5);
    nset_bool(m, PRID_TIGHT, 1);
    nset_u32(m, PRID_ALIGN_IN_PARENT, 0u);
    nset_u32(m, PRID_ALIGN_SELF, TITLE_ALIGN_SELF);

    /* the title's paragraph */
    m = &pg->obj[5];
    m->jcid = JCID_OUTLINE_ELEMENT;
    xg_of(w, &m->key, PG_ELEMENT);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    nset_u32(m, PRID_CREATION_TIME, t32);
    nset_small(m, PRID_CHILD_LEVEL, 1u);
    xg_of(w, &key, PG_TEXT);
    nset_refs(m, PRID_CONTENT_CHILDREN, &key, 1);
    nset_bool(m, PRID_NOT_SELECTABLE, 1);
    nset_bool(m, PRID_TITLE_TEXT, 1);

    /* the title's text and its style */
    m = &pg->obj[6];
    m->jcid = JCID_RICH_TEXT;
    xg_of(w, &m->key, PG_TEXT);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_STYLE);
    nset_refs(m, PRID_PARA_STYLE, &key, 1);
    nset_bool(m, PRID_TITLE_TEXT, 1);
    nset_text(m, PRID_RICH_TEXT, title);

    m = &pg->obj[7];
    m->jcid = JCID_PARA_STYLE;
    xg_of(w, &m->key, PG_STYLE);
    nset_ascii(m, PRID_STYLE_ID, &k_style);
    nset_bool(m, PRID_BOLD, 0);
    nset_bool(m, PRID_ITALIC, 0);
    nset_bool(m, PRID_UNDERLINE, 0);
    nset_u32(m, PRID_FONT_COLOUR, COLOUR_AUTO);
    nset_u32(m, PRID_SPACE_BEFORE, 0u);
    nset_u32(m, PRID_SPACE_AFTER, 0u);
    nset_u32(m, PRID_LINE_SPACING, 0u);
    nset_bool(m, PRID_STRIKE, 0);
    nset_u32(m, PRID_HIGHLIGHT, COLOUR_AUTO);
    nset_bool(m, PRID_SUBSCRIPT, 0);
    nset_bool(m, PRID_SUPERSCRIPT, 0);
    nset_ascii(m, PRID_FONT, &k_font);
    nset_small(m, PRID_FONT_SIZE, TITLE_POINTS2);

    /* the page series: the page's space, as a Cell ID of its default
     * context and itself, and the page's metadata as the section lists it */
    m = &pg->root[0];
    m->jcid = JCID_PAGE_SERIES;
    xg_of(w, &m->key, PG_SERIES);
    mem_move(cell.a.guid, K_ROOT_DATA, 16);
    cell.a.n = 1u;
    xg_of(w, &cell.b, PG_SPACE);
    nset_spaces(m, PRID_CHILD_SPACES, &cell, 1);
    nset_guid(m, PRID_ENTITY_GUID, series);
    nset_u64(m, PRID_TOPOLOGY_TIME, created);
    xg_of(w, &key, PG_ROOT_META);
    nset_refs(m, PRID_META_ABOVE, &key, 1);

    for (i = 0; i < PG_OBJECTS; i++) ok = nset_done(&pg->obj[i]) && ok;
    for (i = 0; i < 2u; i++) ok = nset_done(&pg->root[i]) && ok;
    return ok;
}

/*
* Function: w_page_root
*
* Description: The root space's new object group: the section node declared
*              again - its other partitions copied as the group that declared
*              it last has them, its property set the new one (pg->pset), its
*              arrays those of sp (the new series' identity at its place among
*              the objects referenced, the spaces as they were) and its
*              declaration counting them - then the page series and the page's
*              metadata as new objects (w_new_object).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       pg         npage *      const           IN
*       sp         wsplit *     const           IN
*       ser        one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or pg is not a valid npage.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_page_root(pkw *w, const npage *pg, const wsplit *sp, const one_xguid *ser)
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    const wobj *o = &w->ob[0];
    const one_xguid *key = &w->ed[0].key;
    size_t i, plen = (size_t) pg->pset.dsc64$q_length;
    size_t arrays = sz_cu64(sp->nref) + (sp->arrays_end - sp->after_count) + sz_xguid(ser);
    one_xguid g;

    xg_of(w, &g, PG_ROOT_GROUP);
    w_elem_start_id(w, &g, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (i = 0; i < o->nparts; i++) {
        const wpart *t = &o->parts[i];
        if (i != o->main) {
            w_src(w, t->decl_at, t->decl_end - t->decl_at);
        } else {
            w_start(w, SO_OBJ_DECL, 0, sz_xguid(key) + sz_cu64(PART_DATA) + sz_cu64(plen) + sz_cu64(pg->nref) +
                                       sz_cu64(o->ncell));
            w_xguid(w, key);
            w_cu64(w, PART_DATA);
            w_cu64(w, (uint64_t) plen);
            w_cu64(w, pg->nref);
            w_cu64(w, o->ncell);
        }
    }
    for (i = 0; i < 2u; i++) w_new_object(w, &pg->root[i], 1);
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (i = 0; i < o->nparts; i++) {
        const wpart *t = &o->parts[i];
        if (i != o->main) {
            w_src(w, t->data_at, t->data_end - t->data_at);
        } else {
            w_start(w, SO_OBJ_DATA, 0, arrays + sz_cu64(plen) + plen);
            w_cu64(w, sp->nref);
            w_src(w, sp->after_count, sp->ins_at - sp->after_count);
            w_xguid(w, ser);
            w_src(w, sp->ins_at, sp->arrays_end - sp->ins_at);
            w_cu64(w, (uint64_t) plen);
            w_dx(w, &pg->pset);
        }
    }
    for (i = 0; i < 2u; i++) w_new_object(w, &pg->root[i], 0);
    w_end(w, SO_DATAS);
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_emit_page
*
* Description: The new page's Put Changes request (the comment "a new page
*              through cobalt" says what it adds; w_emit_put has the reasons
*              for the shape). Sizes when w->writing is 0, writes when 1. The
*              head (the new storage index, the expected one: the answer's, and
*              the flags of a save); the root space's object group
*              (w_page_root), revision manifest - on its current revision, no
*              root declares - and cell manifest; the page space's object
*              group, revision manifest - no base, the manifest and the
*              metadata declared roots of role 1 and 2 (w_new_cell) - and cell
*              manifest; the new storage index with only what changes: the root
*              cell's mapping (its Cell ID copied, its new cell manifest), the
*              page cell's, the two revisions'; then the expected storage index
*              as the host sent it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       pg         npage *   const           IN
*       sp         wsplit *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or pg is not a valid npage.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_page(pkw *w, const npage *pg, const wsplit *sp)
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    const welem *old = &w->el[w->si_el];
    const wmap *m = &w->wm[w->sp[0].map];
    one_xguid si, ser, x, y, space, rev, group;

    w->len = 0;
    w->ser = 0;
    xg_of(w, &si, PG_SI);
    xg_of(w, &ser, PG_SERIES);
    xg_of(w, &space, PG_SPACE);
    xg_of(w, &rev, PG_REV);
    xg_of(w, &group, PG_GROUP);
    w_put_head(w, &si, &w->p.si, (uint8_t) PUT_FLAGS);

    /* the root space: its group, a revision on its current one, its cell */
    w_page_root(w, pg, sp, &ser);
    xg_of(w, &x, PG_ROOT_RID);
    xg_of(w, &y, PG_ROOT_GROUP);
    w_elem_start(w, PG_ROOT_RMAN, DE_REVISION_MANIFEST);
    w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&w->sp[0].rev));
    w_xguid(w, &x);
    w_xguid(w, &w->sp[0].rev);
    w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
    w_xguid(w, &y);
    w_end(w, SO_DATA_ELEMENT);
    w_elem_start(w, PG_ROOT_CMAN, DE_CELL_MANIFEST);
    w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
    w_xguid(w, &x);
    w_end(w, SO_DATA_ELEMENT);

    /* the page space: its group, its first revision with the two roots,
     * its cell */
    w_new_group(w, &group, pg->obj, PG_OBJECTS);
    w_new_cell(w, PG_RMAN, PG_CMAN, &rev, pg->obj, 2, &group);

    /* the new storage index: only what changes */
    w_elem_start(w, PG_SI, DE_STORAGE_INDEX);
    xg_of(w, &x, PG_ROOT_CMAN);
    w_start(w, SO_SI_CELL, 0, (m->cell_end - m->own) + sz_xguid(&x) + sz_serial(w));
    w_src(w, m->own, m->cell_end - m->own);
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, PG_CMAN);
    w_start(w, SO_SI_CELL, 0, w_new_cell_id((pkw *) 0, &space) + sz_xguid(&x) + sz_serial(w));
    (void) w_new_cell_id(w, &space);
    w_xguid(w, &x);
    w_serial(w);
    xg_of(w, &x, PG_ROOT_RID);
    xg_of(w, &y, PG_ROOT_RMAN);
    w_start(w, SO_SI_REVISION, 0, sz_xguid(&x) + sz_xguid(&y) + sz_serial(w));
    w_xguid(w, &x);
    w_xguid(w, &y);
    w_serial(w);
    xg_of(w, &y, PG_RMAN);
    w_start(w, SO_SI_REVISION, 0, sz_xguid(&rev) + sz_xguid(&y) + sz_serial(w));
    w_xguid(w, &rev);
    w_xguid(w, &y);
    w_serial(w);
    w_end(w, SO_DATA_ELEMENT);
    /* the expected storage index: the one read, as the host sent it */
    w_src(w, old->at, old->end - old->at);
    w_end(w, SO_PACKAGE);
    w_end(w, SO_REQUEST);
}

/*
* Function: one_pkg_new_page
*
* Description: The Put Changes request adding a page, titled title, at the end
*              of the section read from the cobalt answer file (onepkg.h says
*              what goes in and out; the comment "a new page through cobalt"
*              what the request adds and why). The answer is read as a save
*              reads it (w_begin); the storage manifest's data root names the
*              root object space, its content root the section node, which is
*              found in the space's current revision as an edited object is
*              (w_space); its new property set is made (w_page_section), the
*              page's objects (w_page_objects); the request sized, allocated in
*              zone and written (w_emit_page).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       title      dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file or
*               title are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       npage is a control block (it holds a descriptor): its head made and given back
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_new_page(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                              const struct dsc64$descriptor *title, uint64_t created,
                              struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    DSC64_IN(title);
    pkw w;
    one_pkg_edit pe;
    struct dsc64$descriptor src;
    npage *pg = (npage *) 0;
    wsplit sp;
    one_xguid section;
    uint8_t page[16], series[16];
    size_t i, sized;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd) { ONE_WHY(why, "no section, or no random source for new GUIDs"); return ONE_E_BADARG; }
    if ((title->dsc64$q_length & 1u) || title->dsc64$q_length > PG_TITLE_MAX) {
        ONE_WHY(why, "a title of an odd number of bytes, or longer than 255 characters");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }

    /* the answer as a view of its own (as w_save) */
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(&w, zone, &src, 1)) goto done;
    /* the root object space: the storage manifest's data root (2.7.1) */
    for (i = 0; i < w.p.nel; i++)
        if (w.p.el[i].type == DE_STORAGE_MANIFEST &&
            !so_each(&w.p, w.p.el[i].body, SO_DATA_ELEMENT, manifest_part, (void *) 0, (size_t *) 0)) {
            W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the storage manifest cannot be read");
            goto done;
        }
    if (!w.p.has_data) { W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the answer names no root object space"); goto done; }
    /* the section node: the root space's content root ([MS-ONE] 2.1.14),
     * found in the space's current revision as an edited object is */
    if (!w_root_of(&w, &w.p.data_cell.b, ROLE_CONTENT, &section)) goto done;
    mem_fill(&pe, 0, sizeof pe);
    blk_init(&pe.blk, one_pkg_edit_BID, sizeof pe);
    mem_move(&pe.osid, &w.p.data_cell.b, sizeof pe.osid);
    mem_move(&pe.key, &section, sizeof pe.key);
    dsc64_init(&pe.pset);
    w.ed = &pe;
    w.ned = 1;
    w.sp = (wspace *) zalloc(zone, sizeof(wspace));
    w.ob = (wobj *) zalloc(zone, sizeof(wobj));
    pg = (npage *) zalloc(zone, sizeof(npage));
    if (!w.sp || !w.ob || !pg) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    mem_fill(w.sp, 0, sizeof(wspace));
    mem_fill(w.ob, 0, sizeof(wobj));
    mem_fill(pg, 0, sizeof(npage));
    blk_init(&pg->blk, npage_BID, sizeof *pg);
    dsc64_init(&pg->pset);
    mem_move(&w.sp[0].osid, &w.p.data_cell.b, sizeof w.sp[0].osid);
    w.nsp = 1;
    w.ob[0].sp = 0;
    if (!w_space(&w, 0)) { W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section's root object space cannot be read"); goto done; }
    if (!w.ob[0].found) { W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section node is not in its space's current revision"); goto done; }

    /* the request's GUIDs: its parts', its serial numbers', the page's and
     * its series' NotebookManagementEntityGuid */
    if (!w_guid(rnd, w.gid) || !w_guid(rnd, w.gser) || !w_guid(rnd, page) || !w_guid(rnd, series)) {
        W_FAIL(&w, ONE_E_BADARG, "no random bytes for a new GUID");
        goto done;
    }
    {
        one_xguid ser;
        xg_of(&w, &ser, PG_SERIES);
        if (!w_page_section(&w, pg, &ser, &sp)) goto done;
    }
    if (!w_page_objects(&w, pg, title, created, page, series)) {
        W_FAIL(&w, ONE_E_BADARG, "the new page's objects do not fit (a title too long)");
        goto done;
    }

    /* size, allocate, write */
    w.writing = 0;
    w_emit_page(&w, pg, &sp);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    w.writing = 1;
    w_emit_page(&w, pg, &sp);
    if (w.st == ONE_S_OK && w.len != sized) W_FAIL(&w, ONE_E_CORRUPT, "internal: the two passes of the writer disagree");
    if (w.st == ONE_S_OK) {
        mem_move(out, &w.out, sizeof *out);
        dsc64_init(&w.out);
    }
done:
    /* success is a request (onepkg.h): a step that stopped without saying
     * why is a failure all the same, never an empty success */
    if (w.st == ONE_S_OK && !out->dsc64$pq_pointer) W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section cannot be read");
    if (w.out.dsc64$pq_pointer) dsc64_free1(&w.out, zone);
    if (pg) {
        if (pg->pset.dsc64$pq_pointer) dsc64_free1(&pg->pset, zone);
        /* no block any more, before its memory goes back (dsc.h) */
        mem_fill(&pg->blk, 0, sizeof pg->blk);
        zfree(zone, pg);
    }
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
