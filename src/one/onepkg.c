/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: GPL-3.0-only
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
static const uint8_t K_TYPE_ONE_[16] = {
    0xE4,0x52,0x5C,0x7B, 0x8C,0xD8, 0xA7,0x4D, 0xAE,0xB1, 0x53,0x78,0xD0,0x29,0x96,0xD3 };
static const $BYTES64(K_TYPE_ONE, K_TYPE_ONE_);
static const uint8_t K_TYPE_TOC_[16] = {
    0xA1,0x2F,0xFF,0x43, 0xD9,0xEF, 0x76,0x4C, 0x9E,0xE2, 0x10,0xEA,0x57,0x22,0x76,0x5F };
static const $BYTES64(K_TYPE_TOC, K_TYPE_TOC_);
/* guidFileFormat of the packaging, {638DE92F-A6D4-4bc1-9A36-B3FC2511A5B7} */
static const uint8_t K_FORMAT_[16] = {
    0x2F,0xE9,0x8D,0x63, 0xD4,0xA6, 0xC1,0x4B, 0x9A,0x36, 0xB3,0xFC,0x25,0x11,0xA5,0xB7 };
static const $BYTES64(K_FORMAT, K_FORMAT_);
/* guidCellSchemaId and the storage manifest's schema GUID (2.7.1, 2.8.1):
 * {1F937CB4-B26F-445F-B9F8-17E20160E461} for .one,
 * {E4DBFD38-E5C7-408B-A8A1-0E7B421E1F5F} for .onetoc2 */
static const uint8_t K_SCHEMA_ONE_[16] = {
    0xB4,0x7C,0x93,0x1F, 0x6F,0xB2, 0x5F,0x44, 0xB9,0xF8, 0x17,0xE2,0x01,0x60,0xE4,0x61 };
static const $BYTES64(K_SCHEMA_ONE, K_SCHEMA_ONE_);
static const uint8_t K_SCHEMA_TOC_[16] = {
    0x38,0xFD,0xDB,0xE4, 0xC7,0xE5, 0x8B,0x40, 0xA8,0xA1, 0x0E,0x7B,0x42,0x1E,0x1F,0x5F };
static const $BYTES64(K_SCHEMA_TOC, K_SCHEMA_TOC_);
/* the storage manifest's root declares (2.7.1): {..1A5A319C.., 1} names the
 * header cell, {..84DEFAB9.., 2} the root object space; the same GUID with 1
 * is the default context, as the first half of a cell's identity (2.7.3) */
static const uint8_t K_ROOT_HEADER_[16] = {
    0x9C,0x31,0x5A,0x1A, 0x6B,0xC2, 0xAA,0x41, 0xB9,0xC5, 0x9B,0xD8,0xC4,0x4E,0x07,0xD4 };
static const $BYTES64(K_ROOT_HEADER, K_ROOT_HEADER_);
static const uint8_t K_ROOT_DATA_[16] = {
    0xB9,0xFA,0xDE,0x84, 0xA3,0xAA, 0x0D,0x4A, 0xA3,0xA8, 0x52,0x0C,0x77,0xAC,0x70,0x73 };
static const $BYTES64(K_ROOT_DATA, K_ROOT_DATA_);
/* a revision manifest's root declares (2.7.4): {..4A3717F8.., role}; role 1
 * is the content root, role 3 the encryption key root - present only in an
 * encrypted (password-protected) section */
static const uint8_t K_REV_ROOT_[16] = {
    0xF8,0x17,0x37,0x4A, 0x14,0x1C, 0xE7,0x49, 0x95,0x26, 0x81,0xD9,0x42,0xDE,0x17,0x41 };
static const $BYTES64(K_REV_ROOT, K_REV_ROOT_);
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
static const uint8_t K_RESPONSE_SIG_[8] = { 0x9D, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
static const $BYTES64(K_RESPONSE_SIG, K_RESPONSE_SIG_);
/* ... and of a request */
static const uint8_t K_REQUEST_SIG_[8] = { 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B };
static const $BYTES64(K_REQUEST_SIG, K_REQUEST_SIG_);
/* this client's User Agent GUID, {F6C7E7B4-5B26-4E1B-9C64-3A0D8F2E91A5}, as
 * stored, and its version, 1: the same as in the request the service sends
 * to read a section (src/common/wopi.c, k_cobalt_query) - one client to the
 * host's log. The test host checks that the two agree. */
static const uint8_t K_USER_AGENT_[16] = {
    0xB4,0xE7,0xC7,0xF6, 0x26,0x5B, 0x1B,0x4E, 0x9C,0x64, 0x3A,0x0D,0x8F,0x2E,0x91,0xA5 };
static const $BYTES64(K_USER_AGENT, K_USER_AGENT_);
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
static const uint8_t K_ERR_CELL_[16] = {
    0x56,0xA7,0x66,0x5A, 0xCE,0x87, 0x90,0x42, 0xA3,0x8B, 0xC6,0x1C,0x5B,0xA0,0x5A,0x67 };
static const $BYTES64(K_ERR_CELL, K_ERR_CELL_);
static const uint8_t K_ERR_PROTOCOL_[16] = {
    0xBF,0xAE,0xFE,0x7A, 0x3D,0x03, 0x28,0x48, 0x9C,0x31, 0x39,0x77,0xAF,0xE5,0x82,0x49 };
static const $BYTES64(K_ERR_PROTOCOL, K_ERR_PROTOCOL_);
static const uint8_t K_ERR_WIN32_[16] = {
    0x11,0x90,0xC3,0x32, 0x39,0x6E, 0xC6,0x46, 0xAB,0x78, 0xDB,0x41,0x92,0x9D,0x67,0x9E };
static const $BYTES64(K_ERR_WIN32, K_ERR_WIN32_);
static const uint8_t K_ERR_HRESULT_[16] = {
    0xF2,0xC8,0x54,0x84, 0x01,0xE4, 0x5A,0x40, 0xA1,0x98, 0xA1,0x0B,0x69,0x91,0xB5,0x6E };
static const $BYTES64(K_ERR_HRESULT, K_ERR_HRESULT_);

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
    struct dsc64$descriptor file; /* the image: a view of the caller's; every
                                  * byte read through it (dscacc.h), at an
                                  * offset checked against n first           */
    size_t         n;            /* its length                               */
    unsigned int   zone;
    const one_pkg_sink *sink;
    void          *user;
    one_xguid si;                /* the storage index Packaging Start names:
                                  * the only one whose mappings count        */
    /* the tables: each an array descriptor of the zone, as long as its
     * room, with the count in use beside it - an entry read and written by
     * its index through the descriptor (README, coding standard 21) */
    struct dsc$descriptor_a el;  size_t nel;   /* delem                      */
    struct dsc$descriptor_a cm;  size_t ncm;   /* cmap                       */
    struct dsc$descriptor_a rm;  size_t nrm;   /* rmap                       */
    cellid  header_cell, data_cell;
    int     has_header, has_data;
    struct dsc$descriptor_a gd;  size_t ngd;   /* gdecl: the object group being
                                                * read                       */
    struct dsc$descriptor_a gv;  size_t ngv;   /* gdata                      */
    struct dsc$descriptor_a xs;                /* one_xguid: decoded
                                                * references, scratch        */
    struct dsc$descriptor_a xr;                /* one_xguid: the same with the
                                                * null ones in their places  */
    struct dsc$descriptor_a cs;                /* one_xguid: decoded object
                                                * spaces referenced, scratch:
                                                * beside xs, as an object
                                                * hands both on at once      */
    struct dsc$descriptor_a cx;                /* one_xguid: the context of
                                                * each of cs, as many        */
    struct dsc$descriptor_a po;  size_t npo;   /* pobj: the object space being
                                                * read                       */
    one_xguid root;                     /* ... and its content root object   */
    int     has_root;
    struct dsc$descriptor_a q;   size_t nq;    /* cellid: object spaces in
                                                * reading order              */
    struct dsc$descriptor_a stk;               /* size_t: the walk that orders
                                                * them                       */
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_le(const pk *p, cur *c, unsigned k)
{
    BLK_IN(p, pk);
    uint64_t v = 0;
    if (c->bad || c->end - c->at < k) {
        c->bad = 1;
    } else {
        v = rd_bytes(&p->file, c->at, k);
        c->at += k;
    }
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                const           IN
*       c          cur *               -               IN/OUT
*       out        dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_bytes(const pk *p, cur *c, struct dsc64$descriptor *out)
{
    BLK_IN(p, pk);
    DSC64_IN(out);
    struct dsc64$descriptor part;
    size_t k = (size_t) out->dsc64$q_length;
    if (c->bad || c->end - c->at < k) {
        c->bad = 1;
        dsc64_fill(out, 0);
    } else {
        dsc64_part(&part, &p->file, c->at, k);
        wr_set(out, 0, &part);
        c->at += k;
    }
}

/*
* Function: c_guid
*
* Description: The 16 bytes of a GUID from the cursor into g->guid, through a
*              view of the field (c_bytes): zero, and the cursor bad, where
*              they are not there.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         const           IN
*       c          cur *        -               IN/OUT
*       g          one_xguid *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_guid(const pk *p, cur *c, one_xguid *g)
{
    BLK_IN(p, pk);
    struct dsc64$descriptor v;
    dsc64_view(&v, g->guid, sizeof g->guid);
    c_bytes(p, c, &v);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_cu64(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    unsigned b, k;
    if (c->bad || c->at >= c->end) { c->bad = 1; return 0; }
    b = rd_u8(&p->file, c->at);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    b = rd_u8(&p->file, c->at);
    if (b == 0) { c->at++; return; }
    if ((b & 0x07u) == 0x04u)      g->n = (uint32_t) (c_le(p, c, 1) >> 3);
    else if ((b & 0x3Fu) == 0x20u) g->n = (uint32_t) (c_le(p, c, 2) >> 6);
    else if ((b & 0x7Fu) == 0x40u) g->n = (uint32_t) (c_le(p, c, 3) >> 7);
    else if (b == 0x80u)           { c->at++; g->n = (uint32_t) c_le(p, c, 4); }
    else { c->bad = 1; return; }
    c_guid(p, c, g);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_serial(const pk *p, cur *c)
{
    BLK_IN(p, pk);
    unsigned b;
    if (c->bad || c->at >= c->end) { c->bad = 1; return; }
    b = rd_u8(&p->file, c->at);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xeq(const one_xguid *a, const one_xguid *b)
{
    return a->n == b->n && mem_eq(a->guid, b->guid, sizeof a->guid);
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       g          one_xguid *         const           IN
*       n          uint32_t            -               IN
*       guid       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if guid is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xis(const one_xguid *g, uint32_t n, const struct dsc64$descriptor *guid)
{
    DSC64_IN(guid);
    struct dsc64$descriptor v;
    dsc64_view(&v, g->guid, sizeof g->guid);
    return g->n == n && dsc64_eq(&v, guid);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int xnull(const one_xguid *g)
{
    static const uint8_t zero_[16] = { 0 };
    static const $BYTES64(zero, zero_);
    return xis(g, 0, &zero);
}

/*
* Function: grow
*
* Description: 1 where the table a (an array descriptor of the zone) has room
*              for element n - itself, or after arr_grow made it twice as large
*              (the old one given back); 0 if the zone has no more: the table
*              is then unchanged, and the caller fails the read.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                const           IN
*       a          dsc$descriptor_a *  -               IN/OUT
*       n          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int grow(const pk *p, struct dsc$descriptor_a *a, size_t n)
{
    BLK_IN(p, pk);
    size_t room = arr_count(a);
    return n < room || $VMS_STATUS_SUCCESS(arr_grow(a, room ? room * 2u : 64u, p->zone));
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    switch (rd_u8(&p->file, off) & 3u) {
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
        mem_fill(&m, 0, sizeof m);
        c_cell(p, &c, &m.cell);
        c_xguid(p, &c, &m.map);
        if (c.bad) { PK_WHY(p, "packaging: a cell mapping of the storage index is malformed"); return 0; }
        if (!grow(p, &p->cm, p->ncm)) { PK_WHY(p, "out of memory"); return 0; }
        arr_put(&p->cm, p->ncm++, &m, sizeof m);
    } else if (h->type == SO_SI_REVISION) {
        rmap m;
        c_xguid(p, &c, &m.rev);
        c_xguid(p, &c, &m.map);
        if (c.bad) { PK_WHY(p, "packaging: a revision mapping of the storage index is malformed"); return 0; }
        if (!grow(p, &p->rm, p->nrm)) { PK_WHY(p, "out of memory"); return 0; }
        arr_put(&p->rm, p->nrm++, &m, sizeof m);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
        uint8_t g_[16];
        struct dsc64$descriptor g;
        dsc64_view(&g, g_, sizeof g_);
        c_bytes(p, &c, &g);
        if (c.bad || (!dsc64_eq(&g, &K_SCHEMA_ONE) && !dsc64_eq(&g, &K_SCHEMA_TOC))) {
            PK_WHY(p, "packaging: the storage manifest is not a OneNote one (schema GUID)");
            return 0;
        }
    } else if (h->type == SO_SM_ROOT) {
        one_xguid root;
        cellid cell;
        c_xguid(p, &c, &root);
        c_cell(p, &c, &cell);
        if (c.bad) { PK_WHY(p, "packaging: a root of the storage manifest is malformed"); return 0; }
        if (xis(&root, 1, &K_ROOT_HEADER)) { mem_move(&p->header_cell, &cell, sizeof cell); p->has_header = 1; }
        else if (xis(&root, 2, &K_ROOT_DATA)) { mem_move(&p->data_cell, &cell, sizeof cell); p->has_data = 1; }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    if (!grow(p, &p->el, p->nel)) { PK_WHY(p, "out of memory"); return 0; }
    arr_put(&p->el, p->nel++, &e, sizeof e);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_elem(const pk *p, const one_xguid *id, uint32_t type)
{
    BLK_IN(p, pk);
    size_t i, found = (size_t) -1;
    delem e;
    for (i = 0; found == (size_t) -1 && i < p->nel; i++) {
        arr_get(&e, sizeof e, &p->el, i);
        if (e.type == type && xeq(&e.id, id)) found = i;
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_rev(pk *p, const one_xguid *rev)
{
    BLK_IN(p, pk);
    size_t i, found = (size_t) -1;
    rmap m;
    delem e;
    rhead r;
    for (i = 0; found == (size_t) -1 && i < p->nrm; i++) {
        arr_get(&m, sizeof m, &p->rm, i);
        if (xeq(&m.rev, rev)) found = find_elem(p, &m.map, DE_REVISION_MANIFEST);
    }
    for (i = 0; found == (size_t) -1 && i < p->nel; i++) {
        /* a manifest that cannot be read is not the one sought, and its
         * reason is not the read's: the reason is put back */
        const struct dsc$descriptor *keep = p->why;
        arr_get(&e, sizeof e, &p->el, i);
        if (e.type == DE_REVISION_MANIFEST && rev_head(p, &e, &r) && xeq(&r.id, rev)) found = i;
        p->why = keep;
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_decl(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    gdecl g;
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
    if (!grow(p, &p->gd, p->ngd)) { PK_WHY(p, "out of memory"); return 0; }
    arr_put(&p->gd, p->ngd++, &g, sizeof g);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_datum(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    cur c;
    gdata g;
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
    if (!grow(p, &p->gv, p->ngv)) { PK_WHY(p, "out of memory"); return 0; }
    arr_put(&p->gv, p->ngv++, &g, sizeof g);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int piece_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *found)
{
    BLK_IN(p, pk);
    struct dsc64$descriptor buf, piece;
    uint64_t total = 0, covered = 0;
    size_t i;
    pk q;
    soh h;
    one_fcr f;
    delem e;
    *found = 0;
    dsc64_init(out);
    /* the element is put together in a 64-bit string of the zone, each
     * piece copied into it through the descriptors (wr_set) */
    dsc64_init(&buf);
    for (i = 0; i < p->nel; i++) {
        frag fr;
        arr_get(&e, sizeof e, &p->el, i);
        if (e.type != DE_FRAGMENT) continue;
        mem_fill(&fr, 0, sizeof fr);
        if (!so_each(p, e.body, SO_DATA_ELEMENT, frag_part, &fr, (size_t *) 0)) goto bad;
        /* a piece of id: the fragment names it, or - read the other way -
         * the fragment element carries its identity */
        if (!fr.seen || (!xeq(&fr.of, id) && !xeq(&e.id, id))) continue;
        *found = 1;
        if (!buf.dsc64$pq_pointer) {
            if (fr.total == 0 || fr.total > (uint64_t) p->n) { PK_WHY(p, "packaging: a fragmented data element has an impossible size"); goto bad; }
            total = fr.total;
            if (!$VMS_STATUS_SUCCESS(dsc64_get1(&buf, total, p->zone))) { PK_WHY(p, "out of memory"); return 0; }
            dsc64_fill(&buf, 0);
        }
        if (fr.total != total || fr.start > total || fr.len > total - fr.start) {
            PK_WHY(p, "packaging: a data element fragment does not fit its element");
            goto bad;
        }
        /* frag_part checked that the piece lies inside its stream object */
        dsc64_part(&piece, &p->file, fr.data, fr.len);
        wr_set(&buf, fr.start, &piece);
        covered += fr.len;
    }
    if (!buf.dsc64$pq_pointer) return 1;
    if (covered < total) { dsc64_free1(&buf, p->zone); return 1; }       /* incomplete: no picture */

    /* the whole, read with a reader of its own over the string */
    mem_fill(&q, 0, sizeof q);
    blk_init(&q.blk, pk_BID, sizeof q);
    dsc64_part(&q.file, &buf, 0, total);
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
    if (!f.cb) { dsc64_free1(&buf, p->zone); return 1; }
    /* the string is the zone's from here on: the picture is a part of it */
    dsc64_part(out, &buf, f.stp, f.cb);
    return 1;
bad:
    dsc64_free1(&buf, p->zone);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int find_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *pieced)
{
    BLK_IN(p, pk);
    size_t at;
    delem b;
    one_fcr f;
    int found = 0;
    dsc64_init(out);
    *pieced = 0;
    if (xnull(id)) return 1;
    at = find_elem(p, id, DE_BLOB);
    if (at != (size_t) -1) {
        arr_get(&b, sizeof b, &p->el, at);
        f.stp = 0;
        f.cb = 0;
        if (!so_each(p, b.body, SO_DATA_ELEMENT, blob_part, &f, (size_t *) 0)) return 0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_part(const pk *p, const one_xguid *key, uint64_t part, int blob, uint32_t kind)
{
    BLK_IN(p, pk);
    size_t i, found = (size_t) -1;
    gdecl d;
    gdata v;
    for (i = 0; found == (size_t) -1 && i < p->ngd; i++) {
        arr_get(&d, sizeof d, &p->gd, i);
        arr_get(&v, sizeof v, &p->gv, i);
        if (d.part == part && (int) d.blob == blob && v.kind == kind && xeq(&d.key, key)) found = i;
    }
    return found;
}

/*
* Function: decode_refs
*
* Description: The Extended GUID Array at at, decoded into the scratch table xs
*              with the null entries left out ([MS-ONESTORE] 2.7.8: "ignore
*              nulls"); their number in *count. And into xr as it is, the null
*              entries in their places - what a copy of the object carries on
*              -; their number in *all, where the caller wants it (all not
*              NULL). 0 if the array is malformed or the zone has no room.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       at         size_t    -               IN
*       end        size_t    -               IN
*       count      size_t *  -               OUT
*       all        size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       The array as it is too, null entries in their places (a page copied)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_refs(pk *p, size_t at, size_t end, size_t *count, size_t *all)
{
    BLK_IN(p, pk);
    cur c;
    size_t k, i, m = 0;
    one_xguid x;
    *count = 0;
    cur_init(p, &c, at, end);
    k = c_count(p, &c);
    if (c.bad) return 0;
    /* sized to the count, which c_count has bounded by the bytes left */
    if (k > arr_count(&p->xs)) {
        arr_free1(&p->xs, p->zone);
        arr_free1(&p->xr, p->zone);
        if (!$VMS_STATUS_SUCCESS(arr_get1(&p->xs, sizeof(one_xguid), k, p->zone)) ||
            !$VMS_STATUS_SUCCESS(arr_get1(&p->xr, sizeof(one_xguid), k, p->zone))) {
            PK_WHY(p, "out of memory");
            return 0;
        }
    }
    for (i = 0; i < k; i++) {
        c_xguid(p, &c, &x);
        if (c.bad) return 0;
        /* a null reference is left out of xs, and stands in its place in
         * xr */
        arr_put(&p->xr, i, &x, sizeof x);
        if (!xnull(&x)) arr_put(&p->xs, m++, &x, sizeof x);
    }
    *count = m;
    if (all) *all = k;
    return 1;
}

/*
* Function: decode_cells
*
* Description: The Cell ID Array at at ([MS-FSSHTTPB] 2.2.1.13), decoded into
*              the scratch table cs: of each Cell ID the object space it names
*              (its second Extended GUID - the identity a space is handed on
*              under, read_cell), with the entries that name no space left out,
*              as null object references are. Their number in *count, and in
*              *all (where not NULL) the number of the array's entries, those
*              left out too. 0 if the array is malformed or the zone has no
*              room.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pk *      -               IN/OUT
*       at         size_t    -               IN
*       end        size_t    -               IN
*       count      size_t *  -               OUT
*       all        size_t *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the pages a page series names)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       The number of the array's entries too (*all), the null ones counted
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_cells(pk *p, size_t at, size_t end, size_t *count, size_t *all)
{
    BLK_IN(p, pk);
    cur c;
    size_t k, i, m = 0;
    cellid x;
    *count = 0;
    if (all) *all = 0;
    cur_init(p, &c, at, end);
    k = c_count(p, &c);
    if (c.bad) return 0;
    if (all) *all = k;
    /* sized to the count, which c_count has bounded by the bytes left:
     * the spaces, and the context of each beside them */
    if (k > arr_count(&p->cs)) {
        arr_free1(&p->cs, p->zone);
        arr_free1(&p->cx, p->zone);
        if (!$VMS_STATUS_SUCCESS(arr_get1(&p->cs, sizeof(one_xguid), k, p->zone)) ||
            !$VMS_STATUS_SUCCESS(arr_get1(&p->cx, sizeof(one_xguid), k, p->zone))) {
            PK_WHY(p, "out of memory");
            return 0;
        }
    }
    for (i = 0; i < k; i++) {
        c_cell(p, &c, &x);
        if (c.bad) return 0;
        /* an entry that names no space is left out */
        if (!xnull(&x.b)) {
            arr_put(&p->cx, m, &x.a, sizeof x.a);
            arr_put(&p->cs, m++, &x.b, sizeof x.b);
        }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int enqueue_cell(pk *p, const cellid *x)
{
    BLK_IN(p, pk);
    size_t i;
    cellid y;
    int there = xnull(&x->b);
    /* a cell that names no space, or one queued already, is not queued */
    for (i = 0; !there && i < p->nq; i++) {
        arr_get(&y, sizeof y, &p->q, i);
        there = xeq(&y.a, &x->a) && xeq(&y.b, &x->b);
    }
    if (!there) {
        if (!grow(p, &p->q, p->nq)) { PK_WHY(p, "out of memory"); return 0; }
        arr_put(&p->q, p->nq++, x, sizeof *x);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       Hands on the references with the null ones in their places too
*   2026-12-22  Bruli       Claude       An object's cell references counted with the null ones (ncells)
*
* Copyright: (C) Bruli, 2026
*
*/
static int emit_object(pk *p, size_t i)
{
    BLK_IN(p, pk);
    gdecl dcl, kd;
    gdata dat, jd, kv;
    pobj po;
    one_pkg_object o;
    size_t j, nrefs, nall = 0, nspaces, k;
    int there = 0;
    arr_get(&dcl, sizeof dcl, &p->gd, i);
    arr_get(&dat, sizeof dat, &p->gv, i);

    j = find_part(p, &dcl.key, PART_JCID, 0, SO_OBJ_DATA);
    if (j == (size_t) -1) return 1;
    arr_get(&jd, sizeof jd, &p->gv, j);
    if (jd.len < 4) return 1;
    mem_fill(&o, 0, sizeof o);
    blk_init(&o.blk, one_pkg_object_BID, sizeof o);
    mem_move(&o.key, &dcl.key, sizeof o.key);
    /* the JCID partition's first four bytes, inside its Binary Item */
    o.jcid = rd_le32(&p->file, jd.data);
    o.pset.stp = (uint64_t) dat.data;
    o.pset.cb = (uint64_t) dat.len;
    if (!decode_refs(p, dat.refs, dat.cells, &nrefs, &nall)) {
        PK_WHY(p, "packaging: an object's references are malformed");
        return 0;
    }
    /* the scratch table as long as what it holds now: a view for the
     * callback, which copies what it keeps */
    arr_head(&o.refs, &p->xs, nrefs);
    arr_head(&o.all, &p->xr, nall);
    /* the object spaces it references: a page series names its pages so
     * (onemodel.c, which takes a section's pages from them) */
    if (!decode_cells(p, dat.cells, p->n, &nspaces, &o.ncells)) {
        PK_WHY(p, "packaging: an object's references are malformed");
        return 0;
    }
    arr_head(&o.spaces, &p->cs, nspaces);
    arr_head(&o.ctxs, &p->cx, nspaces);
    dsc64_init(&o.blob);
    if (o.jcid & JCID_IS_FILE_DATA) {
        p->st.files++;
        k = find_part(p, &dcl.key, PART_FILE, 1, SO_BLOB_REF);
        if (k != (size_t) -1) {
            /* the BLOB the reference names; failing that, the one its
             * declaration names - the two "MUST" be the same, and one that is
             * not carried is looked for under the other */
            /* a picture that cannot be had is a picture not shown, not a
             * section not shown: what a failed look-up gives as a reason is
             * not the read's */
            const struct dsc$descriptor *keep = p->why;
            int pieced = 0;
            arr_get(&kd, sizeof kd, &p->gd, k);
            arr_get(&kv, sizeof kv, &p->gv, k);
            if (!find_blob(p, &kv.blob, &o.blob, &pieced) || !o.blob.dsc64$q_length) {
                p->why = keep;
                if (!find_blob(p, &kd.blobid, &o.blob, &pieced)) dsc64_init(&o.blob);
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
    for (k = 0; !there && k < p->npo; k++) {
        arr_get(&po, sizeof po, &p->po, k);
        there = xeq(&po.key, &dcl.key);
    }
    if (there) {
        k--;
    } else {
        if (!grow(p, &p->po, p->npo)) { PK_WHY(p, "out of memory"); return 0; }
        k = p->npo++;
    }
    mem_fill(&po, 0, sizeof po);
    mem_move(&po.key, &dcl.key, sizeof dcl.key);
    po.refs = dat.refs;
    po.cells = dat.cells;
    arr_put(&p->po, k, &po, sizeof po);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_group(pk *p, const delem *e)
{
    BLK_IN(p, pk);
    size_t i;
    gdecl d;
    gdata v;
    int ok;
    p->ngd = 0;
    p->ngv = 0;
    if (!so_each(p, e->body, SO_DATA_ELEMENT, group_part, (void *) 0, (size_t *) 0)) return 0;
    /* the declarations and the data pair up, in number and in kind */
    ok = p->ngd == p->ngv;
    for (i = 0; ok && i < p->ngd; i++) {
        arr_get(&d, sizeof d, &p->gd, i);
        arr_get(&v, sizeof v, &p->gv, i);
        ok = (d.blob != 0) == (v.kind == SO_BLOB_REF);
    }
    if (!ok) { PK_WHY(p, "packaging: an object group's declarations and data do not pair up"); return 0; }
    for (i = 0; ok && i < p->ngd; i++) {
        arr_get(&d, sizeof d, &p->gd, i);
        arr_get(&v, sizeof v, &p->gv, i);
        if (!d.blob && d.part == PART_DATA && v.kind == SO_OBJ_DATA) ok = emit_object(p, i);
    }
    return ok;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
        if (xis(&root, ROLE_ENCRYPTION, &K_REV_ROOT)) {
            PK_WHY(p, "the section is password-protected (encrypted), which this reader cannot show");
            return 0;
        }
        if (xis(&root, ROLE_CONTENT, &K_REV_ROOT)) { mem_move(&p->root, &obj, sizeof obj); p->has_root = 1; }
    } else if (h->type == SO_RM_GROUP) {
        one_xguid g;
        size_t at;
        delem e;
        c_xguid(p, &c, &g);
        if (c.bad) { PK_WHY(p, "packaging: an object group reference is malformed"); return 0; }
        /* a group the package does not carry is not read: the objects of the
         * others still are */
        at = find_elem(p, &g, DE_OBJECT_GROUP);
        if (at != (size_t) -1) {
            arr_get(&e, sizeof e, &p->el, at);
            if (!read_group(p, &e)) return 0;
        }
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       p          pk *                -               IN/OUT
*       start      size_t              -               IN
*       seen       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int walk_from(pk *p, size_t start, const struct dsc$descriptor_a *seen)
{
    BLK_IN(p, pk);
    ARR_IN(seen);
    size_t nstk = 0, j;
    pobj po, other;
    one_xguid x;
    int found;
    if (!grow(p, &p->stk, nstk)) { PK_WHY(p, "out of memory"); return 0; }
    arr_set_sz(&p->stk, nstk++, start);
    while (nstk) {
        size_t o = arr_sz(&p->stk, --nstk), nrefs, r, k, m;
        cur c;
        if (arr_u8(seen, o)) continue;
        arr_set_u8(seen, o, 1);
        arr_get(&po, sizeof po, &p->po, o);
        /* its cell references, in their order (the array was checked when
         * the group was read; a cursor checks it again) */
        cur_init(p, &c, po.cells, p->n);
        k = c_count(p, &c);
        for (m = 0; m < k && !c.bad; m++) {
            cellid x2;
            c_cell(p, &c, &x2);
            if (!c.bad && !enqueue_cell(p, &x2)) return 0;
        }
        /* its object references, pushed last first so that the first is
         * walked first */
        if (!decode_refs(p, po.refs, p->n, &nrefs, (size_t *) 0)) continue;
        for (r = nrefs; r-- > 0; ) {
            arr_get(&x, sizeof x, &p->xs, r);
            found = 0;
            for (j = 0; !found && j < p->npo; j++) {
                arr_get(&other, sizeof other, &p->po, j);
                found = xeq(&other.key, &x);
            }
            /* an object of this space not walked yet */
            if (found && !arr_u8(seen, j - 1u)) {
                if (!grow(p, &p->stk, nstk)) { PK_WHY(p, "out of memory"); return 0; }
                arr_set_sz(&p->stk, nstk++, j - 1u);
            }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int order_cells(pk *p)
{
    BLK_IN(p, pk);
    struct dsc$descriptor_a seen;
    pobj po;
    size_t i;
    int ok = 1, done = 0;
    if (!p->npo) return 1;
    arr_view(&seen, (void *) 0, 1, 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&seen, 1, p->npo, p->zone))) { PK_WHY(p, "out of memory"); return 0; }
    /* the content root first, then whatever no walk has reached */
    for (i = 0; p->has_root && !done && i < p->npo; i++) {
        arr_get(&po, sizeof po, &p->po, i);
        if (xeq(&po.key, &p->root)) {
            ok = walk_from(p, i, &seen);
            done = 1;
        }
    }
    for (i = 0; ok && i < p->npo; i++)
        if (!arr_u8(&seen, i)) ok = walk_from(p, i, &seen);
    arr_free1(&seen, p->zone);
    return ok;
}

/*
* Function: read_revs
*
* Description: Read the cell whose mapping in the storage index is m: its cell
*              manifest, its current revision, the revisions that one builds on
*              back to the first, and then those revisions' object groups from
*              the first forwards, so that a later declaration of an object
*              comes after the one it replaces. Before the objects the reader's
*              caller is told what begins: with no context (ctx NULL) an object
*              space, the cell being its default context's
*              (one_pkg_sink.space); with one, that context of the space
*              (one_pkg_sink.context), whose objects the caller may not want
*              (ONE_CTX_SKIP) - they are not read then. *read is 1 where
*              objects were handed on, 0 where there were none to hand on (no
*              cell manifest, no revision yet) or they were not wanted. 1, or 0
*              with the reason in p.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       p          pk *         -               IN/OUT
*       m          cmap *       const           IN
*       ctx        one_xguid *  const           IN
*       read       int *        -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if p is not a
*               valid pk.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New: out of read_cell, for a space's other contexts (versions)
*   2026-12-22  Bruli       Claude       A space its reader does not want is left unread too (ONE_CTX_SKIP)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_revs(pk *p, const cmap *m, const one_xguid *ctx, int *read)
{
    BLK_IN(p, pk);
    size_t k, nchain = 0, at, cmi;
    struct dsc$descriptor_a chain;
    delem e, cme;
    one_xguid rev;
    int ok = 1, want;

    *read = 0;
    cmi = find_elem(p, &m->map, DE_CELL_MANIFEST);
    if (cmi == (size_t) -1) return 1;
    arr_get(&cme, sizeof cme, &p->el, cmi);
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cme.body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) return 0;
    if (xnull(&rev)) return 1;                      /* a space with no revision yet */

    /* the chain, newest first, as indices of the data elements; a revision
     * met twice would make it a loop */
    arr_view(&chain, (void *) 0, sizeof(size_t), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&chain, sizeof(size_t), CHAIN_MAX, p->zone))) {
        PK_WHY(p, "out of memory");
        return 0;
    }
    while (ok && !xnull(&rev)) {
        rhead h;
        at = find_rev(p, &rev);
        /* a base not carried: read what there is */
        if (at == (size_t) -1) break;
        for (k = 0; ok && k < nchain; k++) {
            if (arr_sz(&chain, k) == at) {
                PK_WHY(p, "packaging: a revision builds on itself");
                ok = 0;
            }
        }
        if (ok && nchain == CHAIN_MAX) {
            PK_WHY(p, "packaging: a revision chain is too long");
            ok = 0;
        }
        if (ok) {
            arr_get(&e, sizeof e, &p->el, at);
            ok = rev_head(p, &e, &h);
        }
        if (ok) {
            arr_set_sz(&chain, nchain++, at);
            mem_move(&rev, &h.base, sizeof rev);
        }
    }
    if (ok) {
        /* what begins: the space, or one of its other contexts - either
         * of which the caller may leave unread (a context is read only
         * where it says so, a space unless it says not) */
        want = ctx ? p->sink->context(p->user, &m->cell.b, ctx) : p->sink->space(p->user, &m->cell.b);
        if (!want) {
            PK_WHY(p, "stopped by the reader's caller");
            ok = 0;
        }
        *read = ok && (ctx ? want == ONE_CTX_READ : want != ONE_CTX_SKIP);
        if (!ctx && *read) p->st.spaces++;
    }
    if (ok && *read) {
        p->npo = 0;
        p->has_root = 0;
        for (k = nchain; ok && k-- > 0; ) {
            arr_get(&e, sizeof e, &p->el, arr_sz(&chain, k));
            ok = so_each(p, e.body, SO_DATA_ELEMENT, rev_body_part, (void *) 0, (size_t *) 0);
        }
    }
    arr_free1(&chain, p->zone);
    return ok;
}

/*
* Function: read_cell
*
* Description: Read the object space x: its cell in the default context,
*              whatever context the reference names - the other contexts are a
*              page's version history, not what is shown - with its revisions'
*              objects (read_revs); then the spaces its objects reference are
*              put in line (order_cells). Then, for a reader that asks for them
*              (one_pkg_sink.context), each of the space's other cells, in the
*              storage index's order. A space the package does not carry, or
*              one already read, is passed over.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       The space's other contexts for a reader that asks (versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_cell(pk *p, const cellid *x)
{
    BLK_IN(p, pk);
    size_t i, mi = (size_t) -1;
    cmap m, y;
    int ok, read = 0;

    /* The cell of the space x names, in the default context. A space has a
     * cell for each context it has revisions in ([MS-ONESTORE] 2.7.3), and
     * SharePoint keeps a page's version history in contexts of their own
     * (a page manifest references them); what a reader is shown is the
     * default context's, as the revision store's walk takes the default
     * context's revision. So whatever context a reference names, the
     * default context's cell of that space is read, and only a space that
     * has none falls back to the cell named (or, failing that, any of its
     * cells). Once a space is read, all its cells count as read. */
    for (i = 0; mi == (size_t) -1 && i < p->ncm; i++) {
        arr_get(&y, sizeof y, &p->cm, i);
        if (xis(&y.cell.a, 1, &K_ROOT_DATA) && xeq(&y.cell.b, &x->b)) mi = i;
    }
    for (i = 0; mi == (size_t) -1 && i < p->ncm; i++) {
        arr_get(&y, sizeof y, &p->cm, i);
        if (xeq(&y.cell.a, &x->a) && xeq(&y.cell.b, &x->b)) mi = i;
    }
    for (i = 0; mi == (size_t) -1 && i < p->ncm; i++) {
        arr_get(&y, sizeof y, &p->cm, i);
        if (xeq(&y.cell.b, &x->b)) mi = i;
    }
    if (mi == (size_t) -1) return 1;
    arr_get(&m, sizeof m, &p->cm, mi);
    if (m.done) return 1;
    for (i = 0; i < p->ncm; i++) {
        arr_get(&y, sizeof y, &p->cm, i);
        if (xeq(&y.cell.b, &x->b)) {
            y.done = 1;
            arr_put(&p->cm, i, &y, sizeof y);
        }
    }
    /* the spaces its objects reference are put in line before another
     * cell's objects are read: read_revs notes a cell's objects in the
     * place of the last one's */
    ok = read_revs(p, &m, (const one_xguid *) 0, &read) && (!read || order_cells(p));
    for (i = 0; ok && p->sink->context && i < p->ncm; i++) {
        arr_get(&y, sizeof y, &p->cm, i);
        if (i != mi && xeq(&y.cell.b, &x->b)) ok = read_revs(p, &y, &y.cell.a, &read);
    }
    return ok;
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
 * The image is read back by the reader above; on a farm, try it on a copy
 * of a notebook first. */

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

/* an object space that gets a new revision - in its cell of the default
 * context, which is what a reader is shown, or, with has_ctx, in its cell
 * of the context ctx (a page's version history is in one of its own) */
typedef struct {
    one_xguid osid;
    one_xguid ctx;               /* has_ctx: the context whose cell it is     */
    int       has_ctx;
    size_t    map;               /* its cell's mapping (pkw.wm)               */
    one_xguid rev;               /* its current revision: the new one's base  */
    one_xguid cm_old;            /* its current cell manifest                 */
    uint32_t  n_group, n_rid, n_rman, n_cman;   /* its new parts: numbers
                                  * under the save's GUID                     */
} wspace;

typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    pk       p;                  /* the source, parsed as the reader parses it */
    /* the tables, each an array descriptor (README, coding standard 21) */
    struct dsc$descriptor_a ed;  /* one_pkg_edit: the edits (a view of the
                                  * caller's array)                            */
    size_t   ned;
    struct dsc$descriptor_a el;  size_t nel;   /* welem                        */
    struct dsc$descriptor_a wm;  size_t nwm;   /* wmap                         */
    struct dsc$descriptor_a sp;  size_t nsp;   /* wspace                       */
    struct dsc$descriptor_a ob;  /* wobj: one per edit, in the edits' order    */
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_elem(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    BLK_IN(w, pkw);
    welem e;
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
        e.serial = (unsigned char) (!c.bad && c.at < c.end && rd_u8(&p->file, c.at) == 0x80u);
        c_serial(p, &c);
        t = c_cu64(p, &c);
        if (c.bad) { PK_WHY(p, "packaging: a data element's own fields are malformed"); return 0; }
        e.type = t > 0xFFFFu ? 0xFFFFu : (uint32_t) t;
        if (!e.type) e.type = 0xFFFFu;       /* 0 marks "not a data element" */
        mem_fill(&d, 0, sizeof d);
        mem_move(&d.id, &e.id, sizeof d.id);
        d.type = e.type;
        d.body = h->at + h->len;
        if (!grow(p, &p->el, p->nel)) { PK_WHY(p, "out of memory"); return 0; }
        arr_put(&p->el, p->nel++, &d, sizeof d);
    }
    if (!grow(p, &w->el, w->nel)) { PK_WHY(p, "out of memory"); return 0; }
    arr_put(&w->el, w->nel++, &e, sizeof e);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_map(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    BLK_IN(w, pkw);
    wmap m;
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
    if (!grow(p, &w->wm, w->nwm)) { PK_WHY(p, "out of memory"); return 0; }
    arr_put(&w->wm, w->nwm++, &m, sizeof m);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_group(pkw *w, size_t sp, const delem *e)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    size_t i, j, k;
    wobj o;
    one_pkg_edit ed;
    gdecl d, dj;
    gdata v, vj;
    wpart t;
    struct dsc$descriptor_a parts;
    int found;
    p->ngd = 0;
    p->ngv = 0;
    if (!so_each(p, e->body, SO_DATA_ELEMENT, group_part, (void *) 0, (size_t *) 0)) return 0;
    if (p->ngd != p->ngv) { PK_WHY(p, "packaging: an object group's declarations and data do not pair up"); return 0; }
    for (k = 0; k < w->ned; k++) {
        /* the object and its edit, copied out; the object put back at the end */
        arr_get(&o, sizeof o, &w->ob, k);
        arr_get(&ed, sizeof ed, &w->ed, k);
        if (o.sp != sp) continue;
        /* the group's last declaration of the object's property set (the
         * reader hands on each in turn, so the last one is what it showed) */
        found = 0;
        for (i = p->ngd; !found && i-- > 0; ) {
            arr_get(&d, sizeof d, &p->gd, i);
            arr_get(&v, sizeof v, &p->gv, i);
            found = !d.blob && d.part == PART_DATA && v.kind == SO_OBJ_DATA && xeq(&d.key, &ed.key);
        }
        if (!found) continue;
        /* without a JCID in the same group the reader passes the object over
         * (emit_object): then this group is not where it came from either */
        j = find_part(p, &ed.key, PART_JCID, 0, SO_OBJ_DATA);
        if (j == (size_t) -1) continue;
        arr_get(&vj, sizeof vj, &p->gv, j);
        if (vj.len < 4) continue;
        o.nparts = 0;
        o.found = 1;
        /* the partitions, into the object's own table through a view of it */
        ARR_OF(parts, o.parts);
        for (j = 0; j < p->ngd; j++) {
            arr_get(&dj, sizeof dj, &p->gd, j);
            if (!xeq(&dj.key, &ed.key)) continue;
            if (o.nparts == WPART_MAX) {
                W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: an edited object has more partitions than the writer carries over");
                return 0;
            }
            arr_get(&vj, sizeof vj, &p->gv, j);
            t.part = dj.part;
            t.decl_at = dj.at;
            t.decl_end = dj.end;
            t.data_at = vj.at;
            t.data_end = vj.end;
            arr_put(&parts, o.nparts, &t, sizeof t);
            if (j == i) {
                /* partition 1: the declaration's reference counts are kept,
                 * since the new property set references exactly what the old
                 * one did (the model replaces values, not references) - read
                 * here from the declaration itself, past its identity, its
                 * partition and its size */
                soh dh;
                cur c;
                one_xguid skip;
                if (!soh_read(p, dj.at, &dh)) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
                cur_init(p, &c, dh.at, dh.at + dh.len);
                c_xguid(p, &c, &skip);
                (void) c_cu64(p, &c);
                (void) c_cu64(p, &c);
                o.nref = c_cu64(p, &c);
                o.ncell = c_cu64(p, &c);
                if (c.bad) { PK_WHY(p, "packaging: an object declaration is malformed"); return 0; }
                o.main = o.nparts;
                o.arrays_at = vj.refs;
                o.arrays_end = vj.lenat;
                o.pset_at = vj.data;
                o.pset_len = vj.len;
            }
            o.nparts++;
        }
        arr_put(&w->ob, k, &o, sizeof o);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_rev_part(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    const wctx *x = (const wctx *) ctx;
    one_xguid g;
    size_t at;
    delem e;
    cur c;
    if (h->type != SO_RM_GROUP) return 1;
    cur_init(p, &c, h->at, h->at + h->len);
    c_xguid(p, &c, &g);
    if (c.bad) { PK_WHY(p, "packaging: an object group reference is malformed"); return 0; }
    /* a group the package does not carry is passed over, as by the reader */
    at = find_elem(p, &g, DE_OBJECT_GROUP);
    if (at != (size_t) -1) arr_get(&e, sizeof e, &p->el, at);
    return at == (size_t) -1 || w_group(x->w, x->sp, &e);
}

/*
* Function: w_space
*
* Description: Find, for the edited space k, what its new revision builds on:
*              the cell the reader reads (its cell in the default context) -
*              or, where the space names a context (wspace.has_ctx), its cell
*              in that one -, that cell's manifest and current revision, and -
*              walking the revision chain from its first revision forwards, as
*              read_cell does - the declaration of each edited object that the
*              reader showed.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       A cell of a context that is named (wspace.has_ctx): a history
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_space(pkw *w, size_t k)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    wspace s;
    wmap m;
    delem cm, e;
    struct dsc$descriptor_a chain;
    one_xguid rev;
    size_t i, n, nchain = 0, at, found = (size_t) -1;
    wctx x;
    int ok = 1;
    arr_get(&s, sizeof s, &w->sp, k);
    for (i = 0; found == (size_t) -1 && i < w->nwm; i++) {
        arr_get(&m, sizeof m, &w->wm, i);
        if (m.type == SO_SI_CELL && xeq(&m.cell.b, &s.osid) &&
            (s.has_ctx ? xeq(&m.cell.a, &s.ctx) : xis(&m.cell.a, 1, &K_ROOT_DATA)))
            found = i;
    }
    if (found == (size_t) -1) {
        /* a cell of a context that was named and is not there: what it
         * held is gone (a history someone took away); the default
         * context's, which every space of a real file has: not a file
         * this writer changes */
        if (s.has_ctx) W_FAIL(w, ONE_E_GONE, "packaging: the space has no cell in the context that is to change");
        else W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: an edited page has no cell in the default context");
        return 0;
    }
    arr_get(&m, sizeof m, &w->wm, found);
    s.map = found;
    mem_move(&s.cm_old, &m.map, sizeof s.cm_old);
    at = find_elem(p, &s.cm_old, DE_CELL_MANIFEST);
    if (at == (size_t) -1) {
        W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page's cell manifest is missing");
        return 0;
    }
    arr_get(&cm, sizeof cm, &p->el, at);
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cm.body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) return 0;
    if (xnull(&rev)) { W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page has no revision"); return 0; }
    mem_move(&s.rev, &rev, sizeof rev);
    arr_put(&w->sp, k, &s, sizeof s);
    /* the chain, newest first, as element indices, bounded and without
     * repeats (read_cell) */
    arr_view(&chain, (void *) 0, sizeof(size_t), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&chain, sizeof(size_t), CHAIN_MAX, p->zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    while (ok && !xnull(&rev)) {
        rhead h;
        at = find_rev(p, &rev);
        if (at == (size_t) -1) break;
        for (n = 0; ok && n < nchain; n++) {
            if (arr_sz(&chain, n) == at) { PK_WHY(p, "packaging: a revision builds on itself"); ok = 0; }
        }
        if (ok && nchain == CHAIN_MAX) { PK_WHY(p, "packaging: a revision chain is too long"); ok = 0; }
        if (ok) {
            arr_get(&e, sizeof e, &p->el, at);
            ok = rev_head(p, &e, &h);
        }
        if (ok) {
            arr_set_sz(&chain, nchain++, at);
            mem_move(&rev, &h.base, sizeof rev);
        }
    }
    if (ok && !nchain) { W_FAIL(w, ONE_E_CORRUPT, "packaging: an edited page's current revision is missing"); ok = 0; }
    x.w = w;
    x.sp = k;
    for (n = nchain; ok && n-- > 0; ) {
        arr_get(&e, sizeof e, &p->el, arr_sz(&chain, n));
        ok = so_each(p, e.body, SO_DATA_ELEMENT, w_rev_part, &x, (size_t *) 0);
    }
    arr_free1(&chain, p->zone);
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
    if (w->writing) {
        /* the image is as large as the sizing pass counted: a write that
         * does not fit is this code's error (README, coding standard 20) */
        int put = dsc64_put(&w->out, (uint64_t) w->len, src);
        PROGRAM_ERROR_IF(!put, "the writer writes outside the image it sized");
    }
    w->len += n;
}

/*
* Function: w_le
*
* Description: The n low bytes (1 to 8) of v, little-endian: built in eight
*              bytes of the stack through their descriptor (wr_bytes) and
*              stored as the part n long (w_dx).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       w          pkw *         -               IN/OUT
*       v          uint64_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_le(pkw *w, uint64_t v, unsigned int n)
{
    BLK_IN(w, pkw);
    uint8_t b_[8];
    struct dsc64$descriptor b, part;
    dsc64_view(&b, b_, sizeof b_);
    wr_bytes(&b, 0, v, n);
    dsc64_part(&part, &b, 0, n);
    w_dx(w, &part);
}

/*
* Function: w_guid16
*
* Description: The 16 bytes of the GUID of g, stored through a view of the
*              field (w_dx).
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
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_guid16(pkw *w, const one_xguid *g)
{
    BLK_IN(w, pkw);
    struct dsc64$descriptor v;
    dsc64_view(&v, g->guid, sizeof g->guid);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_cu64(pkw *w, uint64_t v)
{
    BLK_IN(w, pkw);
    size_t k = sz_cu64(v);
    if (k == 9) {
        /* the marker byte, then the eight bytes of the number */
        w_le(w, 0x80u, 1);
        w_le(w, v, 8);
    } else {
        if (v) v = (v << k) | ((uint64_t) 1 << (k - 1));
        w_le(w, v, (unsigned int) k);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_xguid(pkw *w, const one_xguid *g)
{
    BLK_IN(w, pkw);
    uint32_t v;
    unsigned int k;
    if (xnull(g)) {
        w_le(w, 0, 1);
    } else {
        if (g->n < 0x20u)          { v = (g->n << 3) | 0x04u; k = 1; }
        else if (g->n < 0x400u)    { v = (g->n << 6) | 0x20u; k = 2; }
        else if (g->n < 0x20000u)  { v = (g->n << 7) | 0x40u; k = 3; }
        else                       { v = 0; k = 0; }
        if (k) {
            w_le(w, v, k);
        } else {
            /* the marker byte, then the number in four bytes */
            w_le(w, 0x80u, 1);
            w_le(w, g->n, 4);
        }
        w_guid16(w, g);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xg_of(const pkw *w, one_xguid *x, uint32_t n)
{
    BLK_IN(w, pkw);
    mem_move(x->guid, w->gid, sizeof x->guid);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_serial(pkw *w)
{
    BLK_IN(w, pkw);
    struct dsc64$descriptor g;
    if (!w->serials) {
        w_le(w, 0, 1);
    } else {
        w->ser++;
        w_le(w, 0x80u, 1);
        dsc64_view(&g, w->gser, sizeof w->gser);
        w_dx(w, &g);
        w_le(w, w->ser, 8);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_start(pkw *w, uint32_t type, int compound, size_t len)
{
    BLK_IN(w, pkw);
    uint32_t v, c = compound ? 1u : 0u;
    if (type <= 0x3Fu && len <= 127u) {
        v = (c << 2) | (type << 3) | ((uint32_t) len << 9);
        w_le(w, v, 2);
    } else {
        v = 2u | (c << 2) | ((type & 0x3FFFu) << 3) | ((uint32_t) (len < 32767u ? len : 32767u) << 17);
        w_le(w, v, 4);
        if (len >= 32767u) w_cu64(w, (uint64_t) len);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_end(pkw *w, uint32_t type)
{
    BLK_IN(w, pkw);
    if (type <= 0x3Fu) w_le(w, (type << 2) | 1u, 1);
    else w_le(w, (type << 2) | 3u, 2);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_group_out(pkw *w, size_t k)
{
    BLK_IN(w, pkw);
    size_t j, i, plen;
    wspace s;
    wobj o;
    one_pkg_edit ed;
    wpart t;
    struct dsc$descriptor_a parts;
    arr_get(&s, sizeof s, &w->sp, k);
    w_elem_start(w, s.n_group, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (j = 0; j < w->ned; j++) {
        arr_get(&o, sizeof o, &w->ob, j);
        arr_get(&ed, sizeof ed, &w->ed, j);
        if (o.sp != k) continue;
        plen = (size_t) ed.pset.dsc64$q_length;
        ARR_OF(parts, o.parts);
        for (i = 0; i < o.nparts; i++) {
            arr_get(&t, sizeof t, &parts, i);
            if (i != o.main) {
                w_src(w, t.decl_at, t.decl_end - t.decl_at);
            } else {
                w_start(w, SO_OBJ_DECL, 0, sz_xguid(&ed.key) + sz_cu64(PART_DATA) + sz_cu64(plen) +
                                           sz_cu64(o.nref) + sz_cu64(o.ncell));
                w_xguid(w, &ed.key);
                w_cu64(w, PART_DATA);
                w_cu64(w, (uint64_t) plen);
                w_cu64(w, o.nref);
                w_cu64(w, o.ncell);
            }
        }
    }
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (j = 0; j < w->ned; j++) {
        arr_get(&o, sizeof o, &w->ob, j);
        arr_get(&ed, sizeof ed, &w->ed, j);
        if (o.sp != k) continue;
        plen = (size_t) ed.pset.dsc64$q_length;
        ARR_OF(parts, o.parts);
        for (i = 0; i < o.nparts; i++) {
            arr_get(&t, sizeof t, &parts, i);
            if (i != o.main) {
                w_src(w, t.data_at, t.data_end - t.data_at);
            } else {
                w_start(w, SO_OBJ_DATA, 0, (o.arrays_end - o.arrays_at) + sz_cu64(plen) + plen);
                w_src(w, o.arrays_at, o.arrays_end - o.arrays_at);
                w_cu64(w, (uint64_t) plen);
                w_dx(w, &ed.pset);
            }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit(pkw *w)
{
    BLK_IN(w, pkw);
    one_xguid si, x, y;
    size_t i, k;
    struct dsc64$descriptor schema;
    welem e;
    wspace s, ms;
    wmap m;
    w->len = 0;
    w->ser = 0;
    w_src(w, 0, PKG_HDR);
    xg_of(w, &si, w->n_si);
    w_start(w, SO_PACKAGING, 1, sz_xguid(&si) + 16u);
    w_xguid(w, &si);
    dsc64_view(&schema, w->schema, sizeof w->schema);
    w_dx(w, &schema);
    /* the package's start header and its reserved byte, as the source has them */
    w_src(w, w->pkg_at, w->pkg_body - w->pkg_at);
    for (i = 0; i < w->nel; i++) {
        arr_get(&e, sizeof e, &w->el, i);
        if (!e.drop) w_src(w, e.at, e.end - e.at);
    }
    for (k = 0; k < w->nsp; k++) {
        arr_get(&s, sizeof s, &w->sp, k);
        w_group_out(w, k);
        /* the revision: its identity and its base, then its one group; no
         * root declares - the base chain's first revision has them */
        xg_of(w, &x, s.n_rid);
        xg_of(w, &y, s.n_group);
        w_elem_start(w, s.n_rman, DE_REVISION_MANIFEST);
        w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s.rev));
        w_xguid(w, &x);
        w_xguid(w, &s.rev);
        w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
        w_xguid(w, &y);
        w_end(w, SO_DATA_ELEMENT);
        /* the cell: the new revision is its current one */
        w_elem_start(w, s.n_cman, DE_CELL_MANIFEST);
        w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
        w_xguid(w, &x);
        w_end(w, SO_DATA_ELEMENT);
    }
    /* the storage index: the old mappings in their order, an edited cell's
     * now naming its new cell manifest (its Cell ID copied as it was), then
     * the new revisions' mappings */
    w_elem_start(w, w->n_si, DE_STORAGE_INDEX);
    for (i = 0; i < w->nwm; i++) {
        arr_get(&m, sizeof m, &w->wm, i);
        if (!m.by) {
            w_src(w, m.at, m.end - m.at);
        } else {
            arr_get(&ms, sizeof ms, &w->sp, m.by - 1u);
            xg_of(w, &x, ms.n_cman);
            w_start(w, SO_SI_CELL, 0, (m.cell_end - m.own) + sz_xguid(&x) + sz_serial(w));
            w_src(w, m.own, m.cell_end - m.own);
            w_xguid(w, &x);
            w_serial(w);
        }
    }
    for (k = 0; k < w->nsp; k++) {
        arr_get(&s, sizeof s, &w->sp, k);
        xg_of(w, &x, s.n_rid);
        xg_of(w, &y, s.n_rman);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_put_head(pkw *w, const one_xguid *si, const one_xguid *expected, uint8_t flags)
{
    BLK_IN(w, pkw);
    w_le(w, 12u, 2);                       /* Protocol Version 12 ...          */
    w_le(w, 11u, 2);                       /* ... Minimum Version 11           */
    w_dx(w, &K_REQUEST_SIG);
    w_start(w, SO_REQUEST, 1, 0);
    w_start(w, SO_USER_AGENT, 1, 0);
    w_start(w, SO_UA_GUID, 0, 16);
    w_dx(w, &K_USER_AGENT);
    w_start(w, SO_UA_VERSION, 0, 4);
    w_le(w, USER_AGENT_VERSION, 4);
    w_end(w, SO_USER_AGENT);
    w_start(w, SO_SUBREQUEST, 1, sz_cu64(1u) + sz_cu64(REQ_PUT_CHANGES) + sz_cu64(0u));
    w_cu64(w, 1u);
    w_cu64(w, REQ_PUT_CHANGES);
    w_cu64(w, 0u);
    w_start(w, SO_PUT_CHANGES, 0, sz_xguid(si) + sz_xguid(expected) + 1u);
    w_xguid(w, si);
    w_xguid(w, expected);
    w_le(w, flags, 1);
    w_end(w, SO_SUBREQUEST);
    w_start(w, SO_PACKAGE, 1, 1);
    w_le(w, 0, 1);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_put(pkw *w)
{
    BLK_IN(w, pkw);
    one_xguid si, x, y;
    size_t i, k;
    welem old;
    wspace s, ms;
    wmap m;
    arr_get(&old, sizeof old, &w->el, w->si_el);
    w->len = 0;
    w->ser = 0;
    xg_of(w, &si, w->n_si);
    w_put_head(w, &si, &w->p.si, (uint8_t) PUT_FLAGS);
    for (k = 0; k < w->nsp; k++) {
        arr_get(&s, sizeof s, &w->sp, k);
        w_group_out(w, k);
        xg_of(w, &x, s.n_rid);
        xg_of(w, &y, s.n_group);
        w_elem_start(w, s.n_rman, DE_REVISION_MANIFEST);
        w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s.rev));
        w_xguid(w, &x);
        w_xguid(w, &s.rev);
        w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
        w_xguid(w, &y);
        w_end(w, SO_DATA_ELEMENT);
        w_elem_start(w, s.n_cman, DE_CELL_MANIFEST);
        w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
        w_xguid(w, &x);
        w_end(w, SO_DATA_ELEMENT);
    }
    /* the new storage index: only what changes */
    w_elem_start(w, w->n_si, DE_STORAGE_INDEX);
    for (i = 0; i < w->nwm; i++) {
        arr_get(&m, sizeof m, &w->wm, i);
        if (m.by) {
            arr_get(&ms, sizeof ms, &w->sp, m.by - 1u);
            xg_of(w, &x, ms.n_cman);
            w_start(w, SO_SI_CELL, 0, (m.cell_end - m.own) + sz_xguid(&x) + sz_serial(w));
            w_src(w, m.own, m.cell_end - m.own);
            w_xguid(w, &x);
            w_serial(w);
        }
    }
    for (k = 0; k < w->nsp; k++) {
        arr_get(&s, sizeof s, &w->sp, k);
        xg_of(w, &x, s.n_rid);
        xg_of(w, &y, s.n_rman);
        w_start(w, SO_SI_REVISION, 0, sz_xguid(&x) + sz_xguid(&y) + sz_serial(w));
        w_xguid(w, &x);
        w_xguid(w, &y);
        w_serial(w);
    }
    w_end(w, SO_DATA_ELEMENT);
    /* the expected storage index: the one read, as the host sent it */
    w_src(w, old.at, old.end - old.at);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_sm_schema(pk *p, const soh *h, void *ctx)
{
    BLK_IN(p, pk);
    pkw *w = (pkw *) ctx;
    BLK_IN(w, pkw);
    struct dsc64$descriptor schema;
    cur c;
    if (h->type == SO_SM_SCHEMA) {
        cur_init(p, &c, h->at, h->at + h->len);
        dsc64_view(&schema, w->schema, sizeof w->schema);
        c_bytes(p, &c, &schema);
        if (c.bad || !dsc64_eq(&schema, &K_SCHEMA_ONE)) {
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
*       Parameter         Datatype          const/volatile  Input/Output/Both
*       rnd               one_rand_fn       -               IN
*       uint8_t (*g)[16]  uint8_t (*g)[16]  -               IN
*
* Side effects: Calls rnd, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (packaging writer)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_guid(one_rand_fn rnd, uint8_t (*g)[16])
{
    struct dsc64$descriptor v;
    struct dsc$descriptor room;     /* the 16 bytes, as the generator takes them */
    int ok;
    /* g is one GUID, its 16 bytes the compiler's: a view of them, through
     * which every byte is written */
    dsc64_view(&v, *g, sizeof *g);
    dsc64_fill(&v, 0);
    (void) dsc64_text(&room, &v, 0, sizeof *g);
    ok = rnd(&room);
    if (ok) {
        /* version 4, variant 1 ([RFC 4122] 4.4) */
        wr_u8(&v, 7, (rd_u8(&v, 7) & 0x0Fu) | 0x40u);
        wr_u8(&v, 8, (rd_u8(&v, 8) & 0x3Fu) | 0x80u);
    }
    return ok;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_pkg_is(const struct dsc64$descriptor *file)
{
    DSC64_IN_OPT(file);
    /* the two GUIDs compared through the descriptor (rd_eq: a file too
     * short for one is not this kind) */
    return file && file->dsc64$pq_pointer && file->dsc64$q_length >= PKG_HDR &&
           (rd_eq(file, 0, &K_TYPE_ONE) || rd_eq(file, 0, &K_TYPE_TOC)) && rd_eq(file, OFF_FORMAT, &K_FORMAT);
}

/*
* Function: pk_empty
*
* Description: Makes every table of p an empty array (an array descriptor has
*              its class: zero bytes are not one), so that pk_free can give
*              each back whatever happened before.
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
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pk_empty(pk *p)
{
    BLK_IN(p, pk);
    arr_view(&p->el, (void *) 0, sizeof(delem), 0);
    arr_view(&p->cm, (void *) 0, sizeof(cmap), 0);
    arr_view(&p->rm, (void *) 0, sizeof(rmap), 0);
    arr_view(&p->gd, (void *) 0, sizeof(gdecl), 0);
    arr_view(&p->gv, (void *) 0, sizeof(gdata), 0);
    arr_view(&p->xs, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&p->cs, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&p->cx, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&p->xr, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&p->po, (void *) 0, sizeof(pobj), 0);
    arr_view(&p->q, (void *) 0, sizeof(cellid), 0);
    arr_view(&p->stk, (void *) 0, sizeof(size_t), 0);
}

/*
* Function: pk_free
*
* Description: Gives every table of p back to its zone (arr_free1, which leaves
*              each an empty array).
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
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pk_free(pk *p)
{
    BLK_IN(p, pk);
    arr_free1(&p->el, p->zone);
    arr_free1(&p->cm, p->zone);
    arr_free1(&p->rm, p->zone);
    arr_free1(&p->gd, p->zone);
    arr_free1(&p->gv, p->zone);
    arr_free1(&p->xs, p->zone);
    arr_free1(&p->xr, p->zone);
    arr_free1(&p->cs, p->zone);
    arr_free1(&p->cx, p->zone);
    arr_free1(&p->po, p->zone);
    arr_free1(&p->q, p->zone);
    arr_free1(&p->stk, p->zone);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    /* a size_t holds any length that can be in memory */
    p->n = (size_t) p->file.dsc64$q_length;
    p->zone = zone;
    p->sink = sink;
    p->user = user;
    pk_empty(p);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pk_body(pk *p, size_t pos)
{
    BLK_IN(p, pk);
    size_t i;
    cmap m;
    cellid x;
    int ok;
    if (!so_each(p, pos, SO_PACKAGE, index_elem, (void *) 0, (size_t *) 0)) return 0;
    if (!p->has_data) { PK_WHY(p, "packaging: the storage manifest names no root object space"); return 0; }
    /* the header cell holds no content: marked read, so neither the walk nor
     * the sweep below hands it on */
    for (i = 0; p->has_header && i < p->ncm; i++) {
        arr_get(&m, sizeof m, &p->cm, i);
        if (xeq(&m.cell.a, &p->header_cell.a) && xeq(&m.cell.b, &p->header_cell.b)) {
            m.done = 1;
            arr_put(&p->cm, i, &m, sizeof m);
        }
    }
    ok = enqueue_cell(p, &p->data_cell);
    /* p->nq grows while this runs: a space read adds the ones it references */
    for (i = 0; ok && i < p->nq; i++) {
        arr_get(&x, sizeof x, &p->q, i);
        ok = read_cell(p, &x);
    }
    for (i = 0; ok && i < p->ncm; i++) {
        arr_get(&m, sizeof m, &p->cm, i);
        if (!m.done) ok = read_cell(p, &m.cell);
    }
    return ok;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pk_end(pk *p, int ok, one_pkg_stats *stats, const struct dsc$descriptor **why,
                  const struct dsc$descriptor *dflt)
{
    BLK_IN(p, pk);
    DSC_IN(dflt);
    pk_free(p);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    uint8_t schema_[16];
    struct dsc64$descriptor schema;
    size_t pos;
    int ok = 0;
    dsc64_view(&schema, schema_, sizeof schema_);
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
    c_bytes(&p, &c, &schema);
    if (c.bad) { PK_WHY(&p, "packaging: Packaging Start is malformed"); goto done; }
    mem_move(&p.si, &si, sizeof si);
    if (!dsc64_eq(&schema, &K_SCHEMA_ONE) && !dsc64_eq(&schema, &K_SCHEMA_TOC)) {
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
    if (h.len == 0 && pos < p.n && rd_u8(&p.file, pos) == 0) pos++;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cobalt_error(pk *p, size_t pos, int *kind, uint32_t *code)
{
    BLK_IN(p, pk);
    soh h, k;
    cur c;
    uint8_t g_[16];
    struct dsc64$descriptor g;
    uint32_t want = 0;
    dsc64_view(&g, g_, sizeof g_);
    *kind = CE_OTHER;
    *code = 0;
    if (!soh_read(p, pos, &h) || h.end || !h.compound || h.type != SO_ERROR) {
        PK_WHY(p, "cobalt: the host reported an error, and the error is malformed");
        return 0;
    }
    cur_init(p, &c, h.at, h.at + h.len);
    c_bytes(p, &c, &g);
    if (c.bad) {
        PK_WHY(p, "cobalt: the host reported an error, and the error is malformed");
        return 0;
    }
    if (dsc64_eq(&g, &K_ERR_CELL)) {
        *kind = CE_CELL;
        want = SO_ERR_CELL;
        PK_WHY(p, "cobalt: the host answered with a cell error");
    } else if (dsc64_eq(&g, &K_ERR_PROTOCOL)) {
        *kind = CE_PROTOCOL;
        want = SO_ERR_PROTOCOL;
        PK_WHY(p, "cobalt: the host answered with a protocol error");
    } else if (dsc64_eq(&g, &K_ERR_WIN32)) {
        *kind = CE_WIN32;
        want = SO_ERR_WIN32;
        PK_WHY(p, "cobalt: the host answered with a Windows error");
    } else if (dsc64_eq(&g, &K_ERR_HRESULT)) {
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    if (rd_u8(&p->file, h.at) & 1u) return cobalt_error(p, h.at + h.len, &kind, &code);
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
                if (h.len == 0 && *pkg < p->n && rd_u8(&p->file, *pkg) == 0) (*pkg)++;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_cobalt_is(const struct dsc64$descriptor *file)
{
    DSC64_IN_OPT(file);
    /* its first bytes, read through the descriptor where the file has them
     * at all: no file, or one shorter than that, is no answer */
    return file && file->dsc64$pq_pointer && file->dsc64$q_length >= COBALT_HDR &&
           rd_le16(file, 0) >= 12u && rd_le16(file, 0) <= 14u && rd_le16(file, 2) == 11u &&
           rd_eq(file, 4, &K_RESPONSE_SIG);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    struct dsc64$descriptor schema;
    delem d;
    welem we;
    size_t i, pos, at;

    mem_fill(w, 0, sizeof *w);
    blk_init(&w->blk, pkw_BID, sizeof *w);
    blk_init(&w->p.blk, pk_BID, sizeof w->p);
    dsc64_init(&w->out);
    /* every table an empty array before anything can fail */
    pk_empty(&w->p);
    arr_view(&w->ed, (void *) 0, sizeof(one_pkg_edit), 0);
    arr_view(&w->el, (void *) 0, sizeof(welem), 0);
    arr_view(&w->wm, (void *) 0, sizeof(wmap), 0);
    arr_view(&w->sp, (void *) 0, sizeof(wspace), 0);
    arr_view(&w->ob, (void *) 0, sizeof(wobj), 0);
    w->st = ONE_S_OK;
    dsc64_part(&w->p.file, file, 0, file->dsc64$q_length);
    w->p.n = (size_t) w->p.file.dsc64$q_length;
    w->p.zone = zone;
    w->put = put;
    if (!put) {
        /* one_pkg_is has seen the first 64 bytes: a section's or a table of
         * contents' file type. The writer writes sections. */
        if (!rd_eq(&w->p.file, 0, &K_TYPE_ONE)) {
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
        dsc64_view(&schema, w->schema, sizeof w->schema);
        c_bytes(&w->p, &c, &schema);
        if (c.bad) { W_FAIL(w, ONE_E_CORRUPT, "packaging: Packaging Start is malformed"); return 0; }
        if (!dsc64_eq(&schema, &K_SCHEMA_ONE)) {
            W_FAIL(w, ONE_E_UNSUPPORTED, "packaging: the cell schema is not a section's");
            return 0;
        }
        mem_move(&w->p.si, &si, sizeof si);
        pos = h.at + h.len;
        w->pkg_at = pos;
        if (!soh_read(&w->p, pos, &h) || h.end || !h.compound || h.type != SO_PACKAGE) {
            W_FAIL(w, ONE_E_CORRUPT, "packaging: the data element package is missing");
            return 0;
        }
        pos = h.at + h.len;
        if (h.len == 0 && pos < w->p.n && rd_u8(&w->p.file, pos) == 0) pos++;
    } else {
        /* a cobalt answer: its envelope as the reader takes it apart - the
         * storage index named in the Query Changes answer, the package */
        if (!cobalt_envelope(&w->p, &pos)) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the answer cannot be read"); return 0; }
        mem_move(&si, &w->p.si, sizeof si);
    }
    w->pkg_body = pos;
    if (!so_each(&w->p, pos, SO_PACKAGE, w_elem, w, (size_t *) 0)) {
        W_FAIL(w, ONE_E_CORRUPT, "packaging: the package cannot be read");
        return 0;
    }
    if (put) {
        /* no Packaging Start names the cell schema: every storage manifest
         * of the answer must be a section's, and there must be one */
        for (i = 0; i < w->p.nel; i++) {
            arr_get(&d, sizeof d, &w->p.el, i);
            if (d.type == DE_STORAGE_MANIFEST &&
                !so_each(&w->p, d.body, SO_DATA_ELEMENT, w_sm_schema, w, (size_t *) 0)) {
                W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the storage manifest is not a section's");
                return 0;
            }
        }
        if (!w->n_schema) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the answer holds no storage manifest"); return 0; }
    }

    /* the storage index Packaging Start names: its mappings are the new
     * index's, it is itself left out - with any copy under the same name */
    at = find_elem(&w->p, &si, DE_STORAGE_INDEX);
    if (at == (size_t) -1) {
        W_FAIL(w, ONE_E_CORRUPT, "packaging: the storage index Packaging Start names is missing");
        return 0;
    }
    arr_get(&d, sizeof d, &w->p.el, at);
    w->si_el = w->nel;
    for (i = 0; i < w->nel; i++) {
        arr_get(&we, sizeof we, &w->el, i);
        if (we.type == DE_STORAGE_INDEX && xeq(&we.id, &si)) {
            /* the first: the one read - its serial numbers decide the new
             * parts', and a Put Changes sends it back as the expected index */
            if (w->si_el == w->nel) {
                w->serials = we.serial;
                w->si_el = i;
            }
            we.drop = 1;
            arr_put(&w->el, i, &we, sizeof we);
        }
    }
    if (!so_each(&w->p, d.body, SO_DATA_ELEMENT, w_map, w, (size_t *) 0)) {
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
*       edits      dsc$descriptor_a *  const           IN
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
static unsigned int w_save(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor_a *edits,
                           one_rand_fn rnd, struct dsc64$descriptor *out, const struct dsc$descriptor **why, int put)
{
    DSC64_IN_OPT(file);
    ARR_IN(edits);
    pkw w;
    struct dsc64$descriptor src;
    size_t i, j, k, sized, nedits = arr_count(edits);
    uint32_t n;
    one_pkg_edit ek, ej;
    wspace s;
    wobj o;
    wmap m;
    welem e;
    int named, found;

    if (!out) { ONE_WHY(why, "no place for the new image"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !nedits || !rnd) {
        ONE_WHY(why, "nothing to write, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    for (k = 0; k < nedits; k++) {
        /* each edit checked where it lies, in the caller's table */
        const one_pkg_edit *ep = (const one_pkg_edit *) arr_ref(edits, k, sizeof(one_pkg_edit));
        BLK_IN(ep, one_pkg_edit);
        DSC64_IN(&ep->pset);
    }
    if (put && !one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    if (!put && !one_pkg_is(file)) { ONE_WHY(why, "not a OneNote file in the server packaging"); return ONE_E_BADARG; }

    /* the source as a view of its own, made once file is known not to be
     * null: w_begin takes a descriptor that must be there */
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(&w, zone, &src, put)) goto done;
    mem_move(&w.ed, edits, sizeof w.ed);
    w.ned = nedits;

    /* the edited spaces, in the order the edits first name them (the zone's
     * tables are zero from arr_get1) */
    if (!$VMS_STATUS_SUCCESS(arr_get1(&w.sp, sizeof(wspace), nedits, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&w.ob, sizeof(wobj), nedits, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    for (k = 0; k < nedits; k++) {
        arr_get(&ek, sizeof ek, edits, k);
        for (j = 0; j < k; j++) {
            arr_get(&ej, sizeof ej, edits, j);
            if (xeq(&ej.osid, &ek.osid) && xeq(&ej.key, &ek.key)) {
                W_FAIL(&w, ONE_E_BADARG, "an object is edited twice in one save");
                goto done;
            }
        }
        /* the space of this edit among those named so far, or a new one */
        named = 0;
        for (i = 0; !named && i < w.nsp; i++) {
            arr_get(&s, sizeof s, &w.sp, i);
            named = xeq(&s.osid, &ek.osid);
        }
        if (named) {
            i--;
        } else {
            mem_fill(&s, 0, sizeof s);
            mem_move(&s.osid, &ek.osid, sizeof s.osid);
            i = w.nsp++;
            arr_put(&w.sp, i, &s, sizeof s);
        }
        arr_get(&o, sizeof o, &w.ob, k);
        o.sp = i;
        arr_put(&w.ob, k, &o, sizeof o);
    }
    for (i = 0; i < w.nsp; i++)
        if (!w_space(&w, i)) { W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited page cannot be read"); goto done; }
    /* each object must be in its space's current state, and where the reader
     * found it: the property set the model rewrote is the one replaced */
    for (k = 0; k < nedits; k++) {
        arr_get(&o, sizeof o, &w.ob, k);
        arr_get(&ek, sizeof ek, edits, k);
        if (!o.found) {
            W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited object is not in its page's current revision");
            goto done;
        }
        if ((uint64_t) o.pset_at != ek.pset_old.stp || (uint64_t) o.pset_len != ek.pset_old.cb) {
            W_FAIL(&w, ONE_E_CORRUPT, "packaging: an edited object is not where the reader found it");
            goto done;
        }
    }

    /* the cells that get new cell manifests, and the old manifests no
     * mapping names any more */
    for (i = 0; i < w.nsp; i++) {
        arr_get(&s, sizeof s, &w.sp, i);
        arr_get(&m, sizeof m, &w.wm, s.map);
        m.by = i + 1;
        arr_put(&w.wm, s.map, &m, sizeof m);
    }
    for (i = 0; i < w.nsp; i++) {
        /* a cell that keeps its mapping may still name the old manifest;
         * only where none does is it left out */
        arr_get(&s, sizeof s, &w.sp, i);
        found = 0;
        for (k = 0; !found && k < w.nwm; k++) {
            arr_get(&m, sizeof m, &w.wm, k);
            found = m.type == SO_SI_CELL && !m.by && xeq(&m.map, &s.cm_old);
        }
        for (k = 0; !found && k < w.nel; k++) {
            arr_get(&e, sizeof e, &w.el, k);
            if (e.type == DE_CELL_MANIFEST && xeq(&e.id, &s.cm_old)) {
                e.drop = 1;
                arr_put(&w.el, k, &e, sizeof e);
            }
        }
    }

    /* the save's two GUIDs and the numbers of the new parts */
    if (!w_guid(rnd, &w.gid) || !w_guid(rnd, &w.gser)) {
        W_FAIL(&w, ONE_E_BADARG, "no random bytes for a new GUID");
        goto done;
    }
    n = 0;
    for (i = 0; i < w.nsp; i++) {
        arr_get(&s, sizeof s, &w.sp, i);
        s.n_group = ++n;
        s.n_rid = ++n;
        s.n_rman = ++n;
        s.n_cman = ++n;
        arr_put(&w.sp, i, &s, sizeof s);
    }
    w.n_si = ++n;

    /* size, allocate, write - the packaging, or the Put Changes request */
    w.writing = 0;
    if (put) w_emit_put(&w);
    else w_emit(&w);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    w.writing = 1;
    if (put) w_emit_put(&w);
    else w_emit(&w);
    /* the writing pass wrote what the sizing pass counted: anything else is
     * this code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(w.st == ONE_S_OK && w.len != sized, "the two passes of the writer disagree");
    if (w.st == ONE_S_OK) {
        /* the string is the caller's now (a descriptor, 24 bytes: moved) */
        mem_move(out, &w.out, sizeof *out);
        dsc64_init(&w.out);
    }
done:
    if (w.out.dsc64$pq_pointer) dsc64_free1(&w.out, zone);
    pk_free(&w.p);
    arr_free1(&w.el, zone);
    arr_free1(&w.wm, zone);
    arr_free1(&w.sp, zone);
    arr_free1(&w.ob, zone);
    if (w.st != ONE_S_OK && why) *why = w.p.why;
    return w.st;
}

/*
* Function: one_pkg_append
*
* Description: Write the packaged section file with the edits saved: one new
*              revision per edited page, in one new image (w_save; the comment
*              "the writer" says what and why). onepkg.h says what goes in and
*              out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       edits      dsc$descriptor_a *  const           IN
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
                            const struct dsc$descriptor_a *edits, one_rand_fn rnd,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    ARR_IN(edits);
    return w_save(zone, file, edits, rnd, out, why, 0);
}

/*
* Function: one_pkg_put_changes
*
* Description: The cobalt Put Changes request that saves the edits of a section
*              read from the cobalt answer file: the same new parts as
*              one_pkg_append writes, sent with a storage index of only the
*              mappings that change and the index read as the expected one
*              (w_save, w_emit_put). onepkg.h says what goes in and out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       edits      dsc$descriptor_a *  const           IN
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
                                 const struct dsc$descriptor_a *edits, one_rand_fn rnd,
                                 struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    ARR_IN(edits);
    return w_save(zone, file, edits, rnd, out, why, 1);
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
    } else if (rd_u8(&p.file, h.at) & 1u) {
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
 * The test host applies it as a host does (test/one_pack.py, cobalt_apply)
 * and the section it then holds is read back through cobalt by the reader
 * above. That SharePoint and OneNote for Windows take it is tested on the
 * owner's farm with every sprint (README, "On Windows, with SharePoint"). */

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
static const uint8_t K_HEADER_SPACE_[16] = {     /* {111E4CF3-7FEF-4087-AF6A-B9544ACD334D} */
    0xF3,0x4C,0x1E,0x11, 0xEF,0x7F, 0x87,0x40, 0xAF,0x6A, 0xB9,0x54,0x4A,0xCD,0x33,0x4D };
static const $BYTES64(K_HEADER_SPACE, K_HEADER_SPACE_);
static const uint8_t K_HEADER_OBJECT_[16] = {    /* {B4760B1A-FBDF-4AE3-9D08-53219D8A8D21} */
    0x1A,0x0B,0x76,0xB4, 0xDF,0xFB, 0xE3,0x4A, 0x9D,0x08, 0x53,0x21,0x9D,0x8A,0x8D,0x21 };
static const $BYTES64(K_HEADER_OBJECT, K_HEADER_OBJECT_);
static const uint8_t K_HEADER_REV_XOR_[16] = {   /* {F5367D2F-F167-4830-A9C3-68F8336A2A09} */
    0x2F,0x7D,0x36,0xF5, 0x67,0xF1, 0x30,0x48, 0xA9,0xC3, 0x68,0xF8,0x33,0x6A,0x2A,0x09 };
static const $BYTES64(K_HEADER_REV_XOR, K_HEADER_REV_XOR_);
static const uint8_t K_HEADER_GROUP_XOR_[16] = { /* {26402DF1-68C7-43C0-A37C-04B9100893CE} */
    0xF1,0x2D,0x40,0x26, 0xC7,0x68, 0xC0,0x43, 0xA3,0x7C, 0x04,0xB9,0x10,0x08,0x93,0xCE };
static const $BYTES64(K_HEADER_GROUP_XOR, K_HEADER_GROUP_XOR_);
#define HEADER_GROUP_XOR_N 0x80000000u

/* the numbers of the new parts under the request's GUID */
enum {
    NEW_SPACE = 1, NEW_NODE, NEW_META, NEW_REV, NEW_GROUP, NEW_RMAN, NEW_CMAN,
    NEW_HEADER_RMAN, NEW_HEADER_CMAN, NEW_SMAN, NEW_SI
};

#define NSET_IDS   24u   /* properties of one object, at most: a page node
                          * has 19 where OneNote Online makes it           */
#define NSET_DATA 17024u /* bytes of their values, at most: a paragraph of
                          * a new outline - 16000 bytes of UTF-16 text
                          * (OL_TEXT_MAX) with its null and its length, its
                          * time, its alignment, its run index, the count of
                          * its formats and its note tags: 16539 bytes,
                          * which the assertion below OL_TEXT_MAX adds up
                          * from the limits themselves. (Up to 1.0.1630 it
                          * was 16512: enough until 1.0.1620 gave a text
                          * its tags, 260 bytes more - a paragraph of the
                          * longest text in 64 runs with nine tags then did
                          * not fit, which stopped the worker as a program
                          * error although it was only data.) A page's
                          * title of 255 code units is far less              */
#define NSET_REFS 256u   /* objects, and object spaces, one references: an
                          * outline or a paragraph its children, at most
                          * all of the outline's paragraphs (OL_PARAS_MAX) */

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
    one_xguid blob;              /* a file data object: its BLOB's data      */
    int      has_blob;           /*   element, where it has one              */
} nobj;

/* what a new section's request is made of */
typedef struct {
    nobj      obj[3];            /* the header object, the section node, its
                                  * metadata                                  */
    one_xguid header_rev;        /* the header cell's revision (2.7.2)        */
    one_xguid header_group;      /* ... and its object group                  */
} nsec;

/*
* Function: nobj_at
*
* Description: Element i of objs, a table of new objects of fixed room (a
*              page's, a change's): its address, for the setters that build it
*              in place (arr_ref; an object is some 45 KB, too large to copy
*              out and back).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       objs       dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static nobj *nobj_at(const struct dsc$descriptor_a *objs, size_t i)
{
    return (nobj *) arr_ref(objs, i, sizeof(nobj));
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nset_le(struct dsc$descriptor *room, size_t *at, uint64_t v, size_t n)
{
    DSC_IN(room);
    uint8_t b_[8];
    struct dsc64$descriptor b, part;
    struct dsc$descriptor d;
    int ok = n >= 1u && n <= sizeof b_;
    if (ok) {
        /* the number built through its descriptor (wr_bytes), the part n
         * long stored through room's (dsc_put checks the place) */
        dsc64_view(&b, b_, sizeof b_);
        wr_bytes(&b, 0, v, (unsigned int) n);
        dsc64_part(&part, &b, 0, n);
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&d, &part, 0, n)) && dsc_put(room, *at, &d);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_u32(nobj *o, uint32_t prid, uint32_t v)
{
    uint8_t b_[4];
    struct dsc64$descriptor b;
    struct dsc$descriptor d;
    mem_fill(b_, 0, sizeof b_);
    dsc64_view(&b, b_, sizeof b_);
    wr_le32(&b, 0, v);
    (void) dsc64_text(&d, &b, 0, sizeof b_);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_u64(nobj *o, uint32_t prid, uint64_t v)
{
    uint8_t b_[8];
    struct dsc64$descriptor b;
    struct dsc$descriptor d;
    mem_fill(b_, 0, sizeof b_);
    dsc64_view(&b, b_, sizeof b_);
    wr_le64(&b, 0, v);
    (void) dsc64_text(&d, &b, 0, sizeof b_);
    nset_add(o, prid, &d);
}

/*
* Function: nset_bytes
*
* Description: A property whose value is a run of bytes of its own
*              (prtFourBytesOfLengthFollowedByData, [MS-ONESTORE] 2.6.8): its
*              length, four bytes, then the bytes of v - a GUID, the fixed
*              indents of an outline. The value is built in a field of 4 + 32
*              bytes through its descriptor; a longer v is this code's error
*              (README, coding standard 20): every caller's is one of this
*              file's constants or a GUID.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          nobj *              -               IN/OUT
*       prid       uint32_t            -               IN
*       v          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_bytes(nobj *o, uint32_t prid, const struct dsc64$descriptor *v)
{
    DSC64_IN(v);
    uint8_t b_[4u + 32u];
    struct dsc64$descriptor b;
    struct dsc$descriptor d;
    PROGRAM_ERROR_IF(v->dsc64$q_length > sizeof b_ - 4u, "a fixed property value longer than its field");
    dsc64_view(&b, b_, sizeof b_);
    wr_le32(&b, 0, (uint32_t) v->dsc64$q_length);
    wr_set(&b, 4, v);
    (void) dsc64_text(&d, &b, 0, 4u + (size_t) v->dsc64$q_length);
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
*       Parameter               Datatype                const/volatile  Input/Output/Both
*       o                       nobj *                  -               IN/OUT
*       prid                    uint32_t                -               IN
*       const uint8_t (*g)[16]  const uint8_t (*g)[16]  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_guid(nobj *o, uint32_t prid, const uint8_t (*g)[16])
{
    struct dsc64$descriptor gv;
    dsc64_view(&gv, *g, sizeof *g);
    nset_bytes(o, prid, &gv);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nset_done(nobj *o)
{
    struct dsc$descriptor room, part, ids, data;
    struct dsc$descriptor_a refs, cells;
    one_xguid r;
    cellid c;
    size_t at = 0, i;
    /* what the set says it holds must be what its fields can hold, before
     * any of it is read */
    int ok = !o->full && o->nids <= NSET_IDS && o->ndata <= NSET_DATA && o->nrefs <= NSET_REFS &&
             o->ncells <= NSET_REFS;
    dsc_view(&room, o->set, sizeof o->set);
    dsc_view(&ids, o->ids, sizeof o->ids);
    dsc_view(&data, o->data, sizeof o->data);
    ARR_OF(refs, o->refs);
    ARR_OF(cells, o->cells);
    if (ok) {
        /* OIDs: the count; OsidStreamNotPresent where no space is referenced
         * ([MS-ONESTORE] 2.6.5); then a CompactID per object, in order. In
         * the packaging the references are the Object Data's arrays; the
         * CompactIDs stand where the property set has them, each the
         * referenced identifier's number with GUID index 0 (a packaging has
         * no global identification table to index; the numbers here are
         * small, every new part's being one of this request's own). Every
         * store is checked against the set's field (nset_le, dsc_put),
         * which is sized for the most the counts above allow; every
         * reference is read from its table by index (arr_get). */
        ok = nset_le(&room, &at, (uint64_t) o->nrefs | (o->ncells ? 0u : 0x80000000u), 4);
        for (i = 0; ok && i < o->nrefs; i++) {
            arr_get(&r, sizeof r, &refs, i);
            ok = nset_le(&room, &at, (uint64_t) (r.n & 0xFFu), 4);
        }
        if (ok && o->ncells) {
            /* OSIDs: the count, no extended streams, a CompactID a space */
            ok = nset_le(&room, &at, (uint64_t) o->ncells, 4);
            for (i = 0; ok && i < o->ncells; i++) {
                arr_get(&c, sizeof c, &cells, i);
                ok = nset_le(&room, &at, (uint64_t) (c.b.n & 0xFFu), 4);
            }
        }
        ok = ok && nset_le(&room, &at, (uint64_t) o->nids, 2);
        dsc_part(&part, &ids, 0, 4u * o->nids);
        ok = ok && dsc_put(&room, at, &part);
        at += 4u * o->nids;
        dsc_part(&part, &data, 0, o->ndata);
        ok = ok && dsc_put(&room, at, &part);
        if (ok) o->nset = at + o->ndata;
    }
    return ok;
}

/*
* Function: xg_const
*
* Description: The extended GUID of one of the format's fixed GUIDs (a K_
*              constant, 16 bytes through its descriptor) and the number n.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          one_xguid *         -               OUT
*       k          dsc64$descriptor *  const           IN
*       n          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if k is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xg_const(one_xguid *x, const struct dsc64$descriptor *k, uint32_t n)
{
    DSC64_IN(k);
    rd_get(x->guid, sizeof x->guid, k, 0);
    x->n = n;
}

/*
* Function: w_new_part
*
* Description: One partition of the new object o: its declaration (decl set) -
*              the object's identity, the partition, the length of its bytes
*              and the counts of the references its data's arrays hold
*              ([MS-FSSHTTPB] 2.2.1.12.6.1) - or its data: the Extended GUID
*              Array and the Cell ID Array of what it references (2.2.1.12.6.4,
*              read by index from o's tables), then bytes, with their length. A
*              partition that references nothing (the JCID's, [MS-ONESTORE]
*              2.7.6) has refs set 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       o          nobj *              const           IN
*       decl       int                 -               IN
*       part       uint64_t            -               IN
*       bytes      dsc64$descriptor *  const           IN
*       refs       int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if bytes is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_part(pkw *w, const nobj *o, int decl, uint64_t part, const struct dsc64$descriptor *bytes, int refs)
{
    BLK_IN(w, pkw);
    DSC64_IN(bytes);
    struct dsc$descriptor_a rv, cv;
    one_xguid r;
    cellid c;
    uint64_t len = bytes->dsc64$q_length, nref = refs ? (uint64_t) o->nrefs : 0u;
    uint64_t ncell = refs ? (uint64_t) o->ncells : 0u;
    size_t k, arrays;
    ARR_OF(rv, o->refs);
    ARR_OF(cv, o->cells);
    if (decl) {
        w_start(w, SO_OBJ_DECL, 0, sz_xguid(&o->key) + sz_cu64(part) + sz_cu64(len) + sz_cu64(nref) +
                                   sz_cu64(ncell));
        w_xguid(w, &o->key);
        w_cu64(w, part);
        w_cu64(w, len);
        w_cu64(w, nref);
        w_cu64(w, ncell);
    } else {
        arrays = sz_cu64(nref) + sz_cu64(ncell);
        for (k = 0; k < (size_t) nref; k++) {
            arr_get(&r, sizeof r, &rv, k);
            arrays += sz_xguid(&r);
        }
        for (k = 0; k < (size_t) ncell; k++) {
            arr_get(&c, sizeof c, &cv, k);
            arrays += sz_xguid(&c.a) + sz_xguid(&c.b);
        }
        w_start(w, SO_OBJ_DATA, 0, arrays + sz_cu64(len) + (size_t) len);
        w_cu64(w, nref);
        for (k = 0; k < (size_t) nref; k++) {
            arr_get(&r, sizeof r, &rv, k);
            w_xguid(w, &r);
        }
        w_cu64(w, ncell);
        for (k = 0; k < (size_t) ncell; k++) {
            arr_get(&c, sizeof c, &cv, k);
            w_xguid(w, &c.a);
            w_xguid(w, &c.b);
        }
        w_cu64(w, len);
        w_dx(w, bytes);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_object(pkw *w, const nobj *o, int decl)
{
    BLK_IN(w, pkw);
    uint8_t jcid_[4];
    struct dsc64$descriptor jcid, set, whole;
    /* the JCID's partition first, where the object has one; then the
     * property set's (nset, at most the field: nset_done measured it) */
    if (o->jcid) {
        dsc64_view(&jcid, jcid_, sizeof jcid_);
        wr_le32(&jcid, 0, o->jcid);
        w_new_part(w, o, decl, PART_JCID, &jcid, 0);
    }
    dsc64_view(&whole, o->set, sizeof o->set);
    dsc64_part(&set, &whole, 0, o->nset);
    w_new_part(w, o, decl, PART_DATA, &set, 1);
    if (o->has_blob) {
        /* a file data object's bytes, partition 2: a BLOB declaration that
         * names its Object Data BLOB data element, and a BLOB reference
         * that points at it, neither referencing anything else
         * ([MS-FSSHTTPB] 2.2.1.12.6.2, 2.2.1.12.6.5; the host's answers
         * have their pictures so) */
        if (decl) {
            w_start(w, SO_BLOB_DECL, 0, sz_xguid(&o->key) + sz_xguid(&o->blob) + sz_cu64(PART_FILE) + sz_cu64(0) +
                                        sz_cu64(0));
            w_xguid(w, &o->key);
            w_xguid(w, &o->blob);
            w_cu64(w, PART_FILE);
            w_cu64(w, 0);
            w_cu64(w, 0);
        } else {
            w_start(w, SO_BLOB_REF, 0, sz_cu64(0) + sz_cu64(0) + sz_xguid(&o->blob));
            w_cu64(w, 0);
            w_cu64(w, 0);
            w_xguid(w, &o->blob);
        }
    }
}

/*
* Function: w_new_group
*
* Description: An object group data element ([MS-FSSHTTPB] 2.2.1.12.6) of
*              identity id holding the objects of the array objs: their
*              declarations, then their data (each object used in its place,
*              nobj_at).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       id         one_xguid *         const           IN
*       objs       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_group(pkw *w, const one_xguid *id, const struct dsc$descriptor_a *objs)
{
    BLK_IN(w, pkw);
    ARR_IN(objs);
    size_t i, n = arr_count(objs);
    w_elem_start_id(w, id, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (i = 0; i < n; i++) w_new_object(w, (const nobj *) arr_ref(objs, i, sizeof(nobj)), 1);
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (i = 0; i < n; i++) w_new_object(w, (const nobj *) arr_ref(objs, i, sizeof(nobj)), 0);
    w_end(w, SO_DATAS);
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_new_cell
*
* Description: A cell's revision manifest and cell manifest ([MS-FSSHTTPB]
*              2.2.1.12.5, 2.2.1.12.4): revision rev, built on none, whose root
*              objects are the objects of the array roots - element i as the
*              root of role i + 1 ([MS-ONESTORE] 2.7.4: root {4A3717F8..},
*              role) - and whose one object group is group; then the cell
*              manifest naming rev as the cell's current revision. The
*              manifests are numbered n_rman and n_cman under the request's
*              GUID.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       n_rman     uint32_t            -               IN
*       n_cman     uint32_t            -               IN
*       rev        one_xguid *         const           IN
*       roots      dsc$descriptor_a *  const           IN
*       group      one_xguid *         const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_new_cell(pkw *w, uint32_t n_rman, uint32_t n_cman, const one_xguid *rev,
                       const struct dsc$descriptor_a *roots, const one_xguid *group)
{
    BLK_IN(w, pkw);
    ARR_IN(roots);
    one_xguid none, root;
    const nobj *o;
    size_t i, n = arr_count(roots);
    mem_fill(&none, 0, sizeof none);
    xg_const(&root, &K_REV_ROOT, 0u);
    w_elem_start(w, n_rman, DE_REVISION_MANIFEST);
    w_start(w, SO_RM, 0, sz_xguid(rev) + sz_xguid(&none));
    w_xguid(w, rev);
    w_xguid(w, &none);
    /* the objects in roots are the revision's roots, of roles 1, 2, ... */
    for (i = 0; i < n; i++) {
        o = (const nobj *) arr_ref(roots, i, sizeof(nobj));
        root.n = (uint32_t) i + 1u;
        w_start(w, SO_RM_ROOT, 0, sz_xguid(&root) + sz_xguid(&o->key));
        w_xguid(w, &root);
        w_xguid(w, &o->key);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t w_new_cell_id(pkw *w, const one_xguid *space)
{
    BLK_IN_OPT(w, pkw);
    one_xguid ctx;
    xg_const(&ctx, &K_ROOT_DATA, 1u);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_new(pkw *w, const nsec *s)
{
    BLK_IN(w, pkw);
    one_xguid si, none, space, rev, group, root, header_space, x;
    struct dsc$descriptor_a all, header, roots;
    mem_fill(&none, 0, sizeof none);
    xg_of(w, &si, NEW_SI);
    xg_of(w, &space, NEW_SPACE);
    xg_of(w, &rev, NEW_REV);
    xg_of(w, &group, NEW_GROUP);
    xg_const(&header_space, &K_HEADER_SPACE, 1u);
    /* the three objects: the header cell's (the first), the root object
     * space's (the other two) */
    ARR_OF(all, s->obj);
    arr_head(&header, &all, 1);
    arr_tail(&roots, &all, 1);
    w->len = 0;
    w->ser = 0;
    w_put_head(w, &si, &none, (uint8_t) NEW_FLAGS);

    /* the header cell: its object, its revision, its cell manifest */
    w_new_group(w, &s->header_group, &header);
    w_new_cell(w, NEW_HEADER_RMAN, NEW_HEADER_CMAN, &s->header_rev, &header, &s->header_group);
    /* the root object space: the section node (role 1), its metadata (2) */
    w_new_group(w, &group, &roots);
    w_new_cell(w, NEW_RMAN, NEW_CMAN, &rev, &roots, &group);

    /* the storage manifest: a section's schema, the two roots */
    w_elem_start(w, NEW_SMAN, DE_STORAGE_MANIFEST);
    w_start(w, SO_SM_SCHEMA, 0, 16);
    w_dx(w, &K_SCHEMA_ONE);
    xg_const(&root, &K_ROOT_HEADER, 1u);
    w_start(w, SO_SM_ROOT, 0, sz_xguid(&root) + w_new_cell_id((pkw *) 0, &header_space));
    w_xguid(w, &root);
    (void) w_new_cell_id(w, &header_space);
    xg_const(&root, &K_ROOT_DATA, 2u);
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
    nobj *header, *node, *meta;
    struct dsc$descriptor_a objs;
    struct dsc64$descriptor v, fv, av, rv, gv;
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
    /* the reader's tables empty: nothing reads a file here, but pk_free
     * gives back what pk_empty described */
    pk_empty(&w.p);
    w.st = ONE_S_OK;
    w.put = 1;
    w.serials = 1;
    mem_fill(ancestor, 0, sizeof ancestor);
    if (!w_guid(rnd, &w.gid) || !w_guid(rnd, &w.gser) || !w_guid(rnd, &file) || !w_guid(rnd, &entity)) {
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

    /* the three objects, each by its place in the table */
    ARR_OF(objs, s->obj);
    header = nobj_at(&objs, 0);
    node = nobj_at(&objs, 1);
    meta = nobj_at(&objs, 2);

    /* the header cell's object, and its revision and group (2.7.2) */
    xg_const(&header->key, &K_HEADER_OBJECT, 1u);
    nset_guid(header, PRID_FILE_IDENTITY, &file);
    nset_guid(header, PRID_FILE_ANCESTOR, &ancestor);
    nset_u32(header, PRID_FILE_CODE, FFV_ONE);
    nset_u32(header, PRID_FILE_NAME_CRC, crc);
    /* byte by byte through the views of the five GUIDs */
    dsc64_view(&fv, file, sizeof file);
    dsc64_view(&av, ancestor, sizeof ancestor);
    dsc64_view(&rv, s->header_rev.guid, sizeof s->header_rev.guid);
    dsc64_view(&gv, s->header_group.guid, sizeof s->header_group.guid);
    for (i = 0; i < 16; i++) {
        wr_u8(&rv, i, rd_u8(&fv, i) ^ rd_u8(&av, i) ^ rd_u8(&K_HEADER_REV_XOR, i));
        wr_u8(&gv, i, rd_u8(&rv, i) ^ rd_u8(&K_HEADER_GROUP_XOR, i));
    }
    s->header_rev.n = crc ^ (uint32_t) FFV_ONE;
    s->header_group.n = s->header_rev.n ^ HEADER_GROUP_XOR_N;
    /* the section node and its metadata ([MS-ONE] 2.2.17, 2.2.31) */
    node->jcid = JCID_SECTION_NODE;
    xg_of(&w, &node->key, NEW_NODE);
    nset_guid(node, PRID_ENTITY_GUID, &entity);
    nset_u64(node, PRID_TOPOLOGY_TIME, created);
    meta->jcid = JCID_SECTION_META;
    xg_of(&w, &meta->key, NEW_META);
    nset_u32(meta, PRID_NOTEBOOK_COLOUR, colour);
    nset_u32(meta, PRID_SCHEMA_READ, SCHEMA_REVISION);
    nset_u32(meta, PRID_SCHEMA_WRITE, SCHEMA_REVISION);
    {
        /* fixed sets, far below NSET_IDS and NSET_DATA: one that does not
         * fit is this code's error (README, coding standard 20) */
        int done0 = nset_done(header), done1 = nset_done(node), done2 = nset_done(meta);
        PROGRAM_ERROR_IF(!done0 || !done1 || !done2, "a new section's object does not fit its property set");
    }

    /* size, allocate, write */
    w.writing = 0;
    w_emit_new(&w, s);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    w.writing = 1;
    w_emit_new(&w, s);
    /* the writing pass wrote what the sizing pass counted: anything else is
     * this code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(w.st == ONE_S_OK && w.len != sized, "the two passes of the writer disagree");
    if (w.st == ONE_S_OK) {
        mem_move(out, &w.out, sizeof *out);
        dsc64_init(&w.out);
    }
done:
    if (w.out.dsc64$pq_pointer) dsc64_free1(&w.out, zone);
    pk_free(&w.p);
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          nobj *              -               IN/OUT
*       prid       uint32_t            -               IN
*       keys       dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_refs(nobj *o, uint32_t prid, const struct dsc$descriptor_a *keys)
{
    ARR_IN(keys);
    static const $DESCRIPTOR(k_none, "");
    struct dsc$descriptor_a refs;
    one_xguid k;
    uint32_t type = (prid >> 26) & 0x1Fu;
    size_t i, n = arr_count(keys);
    ARR_OF(refs, o->refs);
    if ((type != 0x8u && type != 0x9u) || (type == 0x8u && n != 1u) || n > NSET_REFS - o->nrefs) {
        o->full = 1;
    } else {
        /* each key copied out of the caller's table and into the object's,
         * both by index through their array descriptors */
        for (i = 0; i < n; i++) {
            arr_get(&k, sizeof k, keys, i);
            arr_put(&refs, o->nrefs++, &k, sizeof k);
        }
        if (type == 0x9u) nset_u32(o, prid, (uint32_t) n);
        else nset_add(o, prid, &k_none);
    }
}

/*
* Function: nset_ref
*
* Description: nset_refs for one object: key as an array of one element.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       o          nobj *       -               IN/OUT
*       prid       uint32_t     -               IN
*       key        one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_ref(nobj *o, uint32_t prid, const one_xguid *key)
{
    struct dsc$descriptor_a one;
    arr_view(&one, key, sizeof *key, 1);
    nset_refs(o, prid, &one);
}

/*
* Function: nset_space
*
* Description: A property that references one object space (an
*              ArrayOfObjectSpaceIDs, type 0xB, of one element): the space's
*              cell (its Cell ID: a space's default context and the space, as
*              OneNote writes such a reference in the packaging) is noted in
*              the set's references to spaces, and the value is their count,
*              four bytes. As nset_refs for what marks the set full.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          nobj *    -               IN/OUT
*       prid       uint32_t  -               IN
*       cell       cellid *  const           IN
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
static void nset_space(nobj *o, uint32_t prid, const cellid *cell)
{
    struct dsc$descriptor_a cells;
    ARR_OF(cells, o->cells);
    if (((prid >> 26) & 0x1Fu) != 0xBu || o->ncells >= NSET_REFS) {
        o->full = 1;
    } else {
        arr_put(&cells, o->ncells++, cell, sizeof *cell);
        nset_u32(o, prid, 1u);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_small(nobj *o, uint32_t prid, uint32_t v)
{
    uint8_t b_[2];
    struct dsc64$descriptor b;
    struct dsc$descriptor d;
    unsigned int n = ((prid >> 26) & 0x1Fu) == 0x3u ? 1u : 2u;
    mem_fill(b_, 0, sizeof b_);
    dsc64_view(&b, b_, sizeof b_);
    wr_bytes(&b, 0, v, n);
    (void) dsc64_text(&d, &b, 0, n);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_ascii(nobj *o, uint32_t prid, const struct dsc$descriptor *ascii)
{
    DSC_IN(ascii);
    uint8_t u_[64];
    struct dsc64$descriptor u, t;
    size_t i, n = ascii->dsc$w_length;
    dsc64_view(&u, u_, sizeof u_);
    if (n > sizeof u_ / 2u) {
        o->full = 1;
    } else {
        /* each character a UTF-16 code unit, through the two views */
        for (i = 0; i < n; i++) wr_le16(&u, 2u * i, ch_at(ascii, i));
        dsc64_part(&t, &u, 0, 2u * n);
        nset_text(o, prid, &t);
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
 *     the author object      where the user who adds the page is known
 *                            (from 1.0): Author, the name; the title's
 *                            paragraph references it as AuthorOriginal and
 *                            AuthorMostRecent, as the model's title does
 *                            ("changes to a page" says what it is)
 *   (The model's page also has a line with the date and time, a version
 *   history context and a revision metadata root; [MS-ONE] makes none of
 *   them necessary - "if present" - and a new page goes without.)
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
 * "the writer" above says why). The result is read back by the reader
 * above, and the tests apply it as a host does; that SharePoint and OneNote
 * for Windows take it is tested on the owner's farm with every sprint
 * (README, "On Windows, with SharePoint"). */

/* properties of a new page, by the names [MS-ONE] 2.1.12 gives them */
#define PRID_ELEMENT_CHILDREN   0x24001C20u   /* ElementChildNodesOf...: section, title, outline */
#define PRID_CONTENT_CHILDREN   0x24001C1Fu   /* ContentChildNodesOf...: page manifest, outline element */
#define PRID_STRUCTURE_CHILDREN 0x24001D5Fu   /* StructureElementChildNodes: a page's title node */
#define PRID_META_ABOVE         0x24003442u   /* MetaDataObjectsAboveGraphSpace */
#define PRID_CHILD_SPACES       0x2C001D63u   /* ChildGraphSpaceElementNodes */
#define PRID_LAST_MODIFIED      0x14001D7Au   /* LastModifiedTime (a Time32) */
#define PRID_AUTHOR             0x1C001D75u   /* Author: a name, UTF-16 with its null */
#define PRID_AUTHOR_FIRST       0x20001D78u   /* AuthorOriginal: an author object */
#define PRID_AUTHOR_LAST        0x20001D79u   /* AuthorMostRecent: an author object */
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
#define PRID_HIDDEN             0x08001E16u   /* Hidden: a hyperlink's field code */
#define PRID_HYPERLINK          0x08001E14u   /* Hyperlink */
#define PRID_HYPERLINK_PROT     0x08001E19u   /* HyperlinkProtected */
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
#define JCID_AUTHOR             0x00120001u   /* jcidReadOnlyPersistablePropertyContainerForAuthor */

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
static const uint8_t K_TITLE_INDENTS_[20] = {
    0x04,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x40,0x3F, 0x00,0x00,0x40,0x3F };
static const $BYTES64(K_TITLE_INDENTS, K_TITLE_INDENTS_);

/* the numbers of the new parts under the request's GUID */
enum {
    PG_SPACE = 1, PG_MANIFEST, PG_META, PG_PAGE, PG_TITLE, PG_OUTLINE, PG_ELEMENT, PG_TEXT, PG_STYLE,
    PG_REV, PG_GROUP, PG_RMAN, PG_CMAN,
    PG_SERIES, PG_ROOT_META, PG_ROOT_GROUP, PG_ROOT_RID, PG_ROOT_RMAN, PG_ROOT_CMAN, PG_SI,
    PG_AUTHOR             /* last: a page without an author numbers the rest as before */
};
#define PG_OBJECTS   8u   /* the page space's objects; the first two its roots */
#define PG_OBJECTS_MAX 9u /* ... and its author object, where it has one    */
#define PG_TITLE_MAX 510u /* bytes of a title: 255 UTF-16 code units        */

/* what a new page's request is made of: the page space's objects, the root
 * space's new ones, and the section node's new property set. It holds a
 * descriptor, so it is a control block (dsc.h, "control blocks"): made in
 * one place, one_pkg_new_page, and checked where it is handed on. */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    nobj      obj[PG_OBJECTS_MAX];   /* manifest, metadata (the roots), page,
                                  * title, outline, element, text, style, and
                                  * the author where there is one             */
    size_t    nobj;              /* PG_OBJECTS, or one more with an author    */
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
        if (xis(&root, r->role, &K_REV_ROOT)) {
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_root_of(pkw *w, const one_xguid *osid, uint32_t role, one_xguid *key)
{
    BLK_IN(w, pkw);
    pk *p = &w->p;
    struct dsc$descriptor_a chain;
    delem cm, e;
    wmap m;
    one_xguid rev;
    rhead h;
    wroot r;
    size_t i, k, at, nchain = 0, found = (size_t) -1;
    int ok = 1;

    /* the space's cell: the first mapping of the default context and osid */
    for (i = 0; found == (size_t) -1 && i < w->nwm; i++) {
        arr_get(&m, sizeof m, &w->wm, i);
        if (m.type == SO_SI_CELL && xis(&m.cell.a, 1, &K_ROOT_DATA) && xeq(&m.cell.b, osid)) found = i;
    }
    if (found == (size_t) -1) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section's root object space has no cell");
        return 0;
    }
    arr_get(&m, sizeof m, &w->wm, found);
    at = find_elem(p, &m.map, DE_CELL_MANIFEST);
    if (at == (size_t) -1) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the root object space's cell manifest is missing");
        return 0;
    }
    arr_get(&cm, sizeof cm, &p->el, at);
    mem_fill(&rev, 0, sizeof rev);
    if (!so_each(p, cm.body, SO_DATA_ELEMENT, cur_part, &rev, (size_t *) 0)) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the root object space's cell manifest cannot be read");
        return 0;
    }

    /* the chain, newest first, as element indices, bounded and without
     * repeats (as w_space) */
    arr_view(&chain, (void *) 0, sizeof(size_t), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&chain, sizeof(size_t), CHAIN_MAX, p->zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    mem_fill(&r, 0, sizeof r);
    r.role = role;
    while (ok && !r.found && !xnull(&rev)) {
        at = find_rev(p, &rev);
        ok = at != (size_t) -1 && nchain < CHAIN_MAX;
        for (k = 0; ok && k < nchain; k++) ok = arr_sz(&chain, k) != at;
        if (ok) {
            arr_set_sz(&chain, nchain++, at);
            arr_get(&e, sizeof e, &p->el, at);
            ok = so_each(p, e.body, SO_DATA_ELEMENT, w_root_part, &r, (size_t *) 0) && rev_head(p, &e, &h);
        }
        if (ok) mem_move(&rev, &h.base, sizeof rev);
    }
    arr_free1(&chain, p->zone);
    if (!r.found) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section's root object space declares no section node");
        return 0;
    }
    mem_move(key, &r.key, sizeof r.key);
    return 1;
}

/* how w_set_children changes a node's ElementChildNodes */
#define KIDS_APPEND 0   /* the new ones after the last                     */
#define KIDS_ALL    1   /* the new ones in place of all of them            */
#define KIDS_ONE    2   /* the new ones in place of the one named (match)  */
#define KIDS_DROP   3   /* those named (wsplit.drop) taken away, the new
                         * ones after the last (ink: onepkg.h, one_pkg_ink) */
#define KIDS_ORDER  4   /* those named (wsplit.drop) moved in the order
                         * (wsplit.order: ONE_ARRANGE_*): onepkg.h,
                         * one_pkg_arrange                                  */

/* where a node's arrays are split for its new children: the objects it
 * references begin at after_count (behind their count); the new ones
 * (kids, an array of them) go in at ins_at, in the place of what lies from
 * there to skip_end (nothing, where skip_end is ins_at: KIDS_APPEND); both
 * arrays, the objects' and the object spaces', end at arrays_end. Made by
 * w_set_children, written by w_redeclared_group. */
typedef struct {
    uint64_t nref;               /* the objects it references, now            */
    size_t   after_count;        /* the first Extended GUID, after the count  */
    size_t   ins_at;             /* where the new ones go                     */
    size_t   skip_end;           /* the end of what they replace              */
    size_t   arrays_end;         /* the end of both arrays                    */
    struct dsc$descriptor_a kids;    /* the new children (one_xguid): a view
                                      * of the caller's table             */
    struct dsc$descriptor_a drop;    /* KIDS_DROP: the children to take
                                      * away (one_xguid), a view of the
                                      * caller's table - read in no other
                                      * mode                              */
    struct dsc$descriptor_a made;    /* KIDS_DROP: the children kept, then
                                      * the new ones; KIDS_ORDER: all of
                                      * them in their new order - zone
                                      * memory, which kids views then; the
                                      * caller made it an empty view and
                                      * gives it back                      */
    unsigned int order;          /* KIDS_ORDER: how (ONE_ARRANGE_*)          */
    int      bare;               /* a node left without children has no list
                                  * of them at all, not a list of none: the
                                  * root of a page's history, as the files
                                  * SharePoint keeps have it (906 histories
                                  * seen: 232 roots without the property,
                                  * none with an empty one)                  */
} wsplit;

/*
* Function: kids_named
*
* Description: 1 if element i of list (one_xguid) is one of named, else 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       named      dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order changed: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
static int kids_named(const struct dsc$descriptor_a *list, size_t i, const struct dsc$descriptor_a *named)
{
    one_xguid g, d;
    size_t j;
    int hit = 0;
    arr_get(&g, sizeof g, list, i);
    for (j = 0; !hit && j < arr_count(named); j++) {
        arr_get(&d, sizeof d, named, j);
        hit = xeq(&g, &d);
    }
    return hit;
}

/*
* Function: kids_swap
*
* Description: Elements i and i + 1 of list (one_xguid) change places.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order changed: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kids_swap(const struct dsc$descriptor_a *list, size_t i)
{
    one_xguid a, b;
    arr_get(&a, sizeof a, list, i);
    arr_get(&b, sizeof b, list, i + 1u);
    arr_put(list, i, &b, sizeof b);
    arr_put(list, i + 1u, &a, sizeof a);
}

/*
* Function: kids_order
*
* Description: The first n elements of list - a node's children in their order,
*              which for a page is the order they lie on one another, the last
*              on top ([MS-ONE] 2.1.12, ElementChildNodes) - with those named
*              moved as OneNote's Arrange moves what is chosen (onepkg.h,
*              one_pkg_arrange): ONE_ARRANGE_FRONT after all the others,
*              ONE_ARRANGE_BACK before them, ONE_ARRANGE_FORWARD each past the
*              next child that is not named, ONE_ARRANGE_BACKWARD each before
*              the one before it that is not named - those named keeping their
*              order among themselves, and so do the others. Every step is a
*              swap of two neighbours, so that nothing is lost or doubled.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc$descriptor_a *  const           IN
*       n          size_t              -               IN
*       named      dsc$descriptor_a *  const           IN
*       how        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order changed: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
static void kids_order(const struct dsc$descriptor_a *list, size_t n, const struct dsc$descriptor_a *named,
                       unsigned int how)
{
    size_t i, j;
    /* forward from the back, backward from the front: a child moved is not
     * met again in the same pass */
    for (i = n; how == ONE_ARRANGE_FORWARD && i > 1u; i--)
        if (kids_named(list, i - 2u, named) && !kids_named(list, i - 1u, named)) kids_swap(list, i - 2u);
    for (i = 1; how == ONE_ARRANGE_BACKWARD && i < n; i++)
        if (kids_named(list, i, named) && !kids_named(list, i - 1u, named)) kids_swap(list, i - 1u);
    /* to the front: each named child, from the back, past every child not
     * named behind it; to the back: from the front, before every one before
     * it */
    for (i = n; how == ONE_ARRANGE_FRONT && i > 0; i--) {
        for (j = i - 1u; j + 1u < n && kids_named(list, j, named) && !kids_named(list, j + 1u, named); j++)
            kids_swap(list, j);
    }
    for (i = 0; how == ONE_ARRANGE_BACK && i < n; i++) {
        for (j = i; j > 0 && kids_named(list, j, named) && !kids_named(list, j - 1u, named); j--)
            kids_swap(list, j - 1u);
    }
}

/*
* Function: w_set_children
*
* Description: The property set of the first edited object (w->ob, element 0)
*              with its children changed: the identities of sp->kids at the end
*              of its ElementChildNodes (0x24001C20, [MS-ONE] 2.1.12: of a
*              section its page series, of a page its outlines and pictures, of
*              an outline its paragraphs) with how KIDS_APPEND, in place of all
*              of them with KIDS_ALL, in place of the one that is match with
*              KIDS_ONE (none: it is taken away); with KIDS_DROP every child
*              that sp->drop names taken away and the new ones after those kept
*              - the kept ones and the new ones become a list of their own
*              (sp->made, zone memory, which sp->kids views afterwards) that
*              takes the place of all of them, as KIDS_ALL does, and a child
*              named that the node does not have is ONE_E_GONE; with KIDS_ORDER
*              all of them in a list of their own in the same way, those that
*              sp->drop names moved in it as sp->order says (kids_order), the
*              same ONE_E_GONE - or that property added where the node has none
*              (a section has no page series by default, [MS-ONE] 2.2.48, and a
*              page with nothing but its title has no element children). The
*              set is read as [MS-ONESTORE] 2.6 lays it out: the stream of
*              object references (OIDs) and, where present, of object spaces
*              and contexts; the count of properties, their IDs, their values.
*              A property's objects are its CompactIDs in OIDs, in the order of
*              the IDs (2.6.1), an ObjectID one, an ArrayOfObjectIDs as many as
*              its value says; so the new references go in where those of
*              ElementChildNodes are, the array's count and the OIDs count
*              change by as many as were added and taken away. The same place
*              in the object's Extended GUID array takes the new children's
*              identities (sp says where; w_redeclared_group writes the
*              arrays). Every other byte is copied as it was. A set with a
*              property that holds properties (types 0x10, 0x11), whose
*              references this does not count, or whose references do not add
*              up, is refused; so is a match that is not a child of the node
*              (the section changed). Where sp->bare is set and the node is
*              left without a child, the property goes whole - its ID and its
*              count -, as the root of a page's history has none when it lists
*              no version. 1 with the new set in pset (zone memory) and the
*              number of objects it references in *nref, or 0 with the reason
*              in w.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       pset       dsc64$descriptor *  -               IN/OUT
*       nref       uint64_t *          -               OUT
*       how        int                 -               IN
*       match      one_xguid *         const           IN
*       sp         wsplit *            -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pset is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       A count of references from the file compared with what is left, then added
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Any node, any number of new children, in place of all or of one (outlines rewritten, things taken away)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       KIDS_DROP: the children named taken away, the new ones after those kept
*   2026-12-21  Bruli       Claude       KIDS_ORDER: the children in a new order (Arrange: kids_order)
*   2026-12-22  Bruli       Claude       A list left empty goes whole where the node has none then (bare)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_set_children(pkw *w, struct dsc64$descriptor *pset, uint64_t *nref, int how, const one_xguid *match,
                          wsplit *sp)
{
    BLK_IN(w, pkw);
    DSC64_IN(pset);
    ARR_IN(&sp->kids);
    const struct dsc64$descriptor *img = &w->p.file;
    struct dsc64$descriptor part;
    wobj o;
    size_t at, end, oids_at, streams_end, prids_at, data_at, off;
    size_t value_at = 0, newlen, put, k, n = arr_count(&sp->kids), kept = 0, dropped = 0, j, prop = 0;
    uint32_t h1, h, id, type, nprops = 0, cnt = 0, oid = 0, refs, first = 0, last = 0, from, to;
    uint64_t vsize, v;
    int found = 0, ok, hit, bare;
    cur c;
    one_xguid g, d;

    /* the object, and where its property set lies in the image (w_space
     * found both; every read below is one the file's numbers place, so
     * through rd_try: a place outside the image is the file's error) */
    arr_get(&o, sizeof o, &w->ob, 0);
    at = o.pset_at;
    end = o.pset_at + o.pset_len;
    /* the streams: OIDs, then OSIDs unless OsidStreamNotPresent, then
     * ContextIDs if the OSIDs header says ExtendedStreamsPresent */
    ok = rd_try(img, at, 4, &v);
    h1 = (uint32_t) v;
    oids_at = at + 4u;
    off = oids_at + 4u * (size_t) (h1 & 0xFFFFFFu);
    if (ok && !(h1 & 0x80000000u)) {
        ok = rd_try(img, off, 4, &v);
        h = (uint32_t) v;
        off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        if (ok && (h & 0x40000000u)) {
            ok = rd_try(img, off, 4, &v);
            h = (uint32_t) v;
            off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        }
    }
    streams_end = off;
    ok = ok && streams_end <= end && rd_try(img, off, 2, &v);
    nprops = (uint32_t) v;
    prids_at = off + 2u;
    data_at = prids_at + 4u * (size_t) nprops;
    off = data_at;
    ok = ok && data_at <= end;
    /* the properties in order: each value's size by its type (2.6.6), and
     * the objects each references */
    for (k = 0; ok && k < nprops; k++) {
        ok = rd_try(img, prids_at + 4u * k, 4, &v);
        id = (uint32_t) v;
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
            ok = ok && rd_try(img, off, 4, &v);
            cnt = (uint32_t) v;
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
            /* its references are the OIDs from first to last (excluded) */
            found = 1;
            prop = k;
            value_at = off;
            first = oid;
            last = oid + refs;
        }
        ok = ok && vsize <= (uint64_t) (end - off);
        if (ok) {
            oid += refs;
            off += (size_t) vsize;
        }
    }
    if (!ok || oid != (h1 & 0xFFFFFFu) || (uint64_t) oid != o.nref || o.ncell != 0) {
        W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the node's property set is not one this writer can extend");
        return 0;
    }
    if (!found) first = last = oid;
    /* the Extended GUID array: its count, then each identity. Which of the
     * children the new ones replace - from from to to (excluded), among the
     * OIDs - and where they are in the array: ins_at before the from-th,
     * skip_end before the to-th */
    from = how == KIDS_APPEND ? last : first;
    to = last;
    /* KIDS_DROP: room for the children that stay and the new ones, which
     * replace them all; KIDS_ORDER for all of them (one more, so that the
     * room is never of none) */
    if (how == KIDS_DROP || how == KIDS_ORDER) {
        ARR_IN(&sp->drop);
        if (!$VMS_STATUS_SUCCESS(arr_get1(&sp->made, sizeof(one_xguid), (size_t) (last - first) + n + 1u, w->p.zone))) {
            W_FAIL(w, ONE_E_NOMEM, "out of memory");
            return 0;
        }
    }
    cur_init(&w->p, &c, o.arrays_at, o.arrays_end);
    sp->nref = c_cu64(&w->p, &c);
    sp->after_count = c.at;
    sp->ins_at = sp->skip_end = c.at;
    if (how == KIDS_ONE) to = from;
    for (k = 0; !c.bad && k < (size_t) sp->nref; k++) {
        /* where this identity begins, as the file has it (its encoding
         * need not be the shortest one, so it is not worked out back from
         * its end) */
        size_t begins = c.at;
        if (k == (size_t) from) sp->ins_at = begins;
        if (k == (size_t) to) sp->skip_end = begins;
        c_xguid(&w->p, &c, &g);
        if (how == KIDS_DROP && k >= first && k < last) {
            /* a child named is counted and left out; the others stay, in
             * their order */
            hit = 0;
            for (j = 0; !hit && j < arr_count(&sp->drop); j++) {
                arr_get(&d, sizeof d, &sp->drop, j);
                hit = xeq(&g, &d);
            }
            if (hit) dropped++;
            else arr_put(&sp->made, kept++, &g, sizeof g);
        }
        if (how == KIDS_ORDER && k >= first && k < last) {
            /* every child, in its place; those named counted */
            for (j = 0; j < arr_count(&sp->drop); j++) {
                arr_get(&d, sizeof d, &sp->drop, j);
                if (xeq(&g, &d)) dropped++;
            }
            arr_put(&sp->made, kept++, &g, sizeof g);
        }
        if (how == KIDS_ONE && to == from && k >= first && k < last && xeq(&g, match)) {
            /* the one to replace: from this one to the next */
            from = (uint32_t) k;
            to = (uint32_t) k + 1u;
            sp->ins_at = begins;
        }
    }
    /* what lies after the last identity, where from or to is the count */
    if ((size_t) from == (size_t) sp->nref) sp->ins_at = c.at;
    if ((size_t) to == (size_t) sp->nref) sp->skip_end = c.at;
    sp->arrays_end = o.arrays_end;
    if (c.bad || sp->nref != o.nref) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the node's references do not match its property set");
        return 0;
    }
    if (how == KIDS_ONE && to == from) {
        W_FAIL(w, ONE_E_GONE, "cobalt: what is to be replaced or taken away is not on the page any more");
        return 0;
    }
    /* KIDS_DROP: each child named found once (the caller named none
     * twice), or the page changed meanwhile; then the new ones after those
     * kept, and that list in the place of all of them */
    if (how == KIDS_DROP && dropped != arr_count(&sp->drop)) {
        W_FAIL(w, ONE_E_GONE, "cobalt: ink to be taken away is not on the page any more");
        return 0;
    }
    /* KIDS_ORDER: each child named found once, then all of them in their
     * new order in the place of all of them */
    if (how == KIDS_ORDER && dropped != arr_count(&sp->drop)) {
        W_FAIL(w, ONE_E_GONE, "cobalt: what is to be arranged is not on the page any more");
        return 0;
    }
    if (how == KIDS_ORDER) {
        kids_order(&sp->made, kept, &sp->drop, sp->order);
        n = kept;
        arr_head(&sp->kids, &sp->made, n);
    }
    if (how == KIDS_DROP) {
        for (j = 0; j < n; j++) {
            arr_get(&g, sizeof g, &sp->kids, j);
            arr_put(&sp->made, kept + j, &g, sizeof g);
        }
        n = kept + n;
        arr_head(&sp->kids, &sp->made, n);
    }

    /* the new set: OIDs with the new CompactIDs in place of from..to, the
     * other streams, the IDs (and the new one at the end where the property
     * was missing), the values (ElementChildNodes' count as it is now, or a
     * new count after the last value), and whatever followed the values.
     * The numbers are written through pset's descriptor (wr_bytes: newlen
     * counts them, so one outside is this code's error), the parts of the
     * old set copied with dsc64_put */
    /* a list that is left empty goes with its ID and its count, where the
     * node is one that has none then (sp->bare) */
    bare = sp->bare && found && (last - first) - (to - from) + (uint32_t) n == 0u;
    newlen = o.pset_len + 4u * n - 4u * (size_t) (to - from) + (found ? 0u : 8u) - (bare ? 8u : 0u);
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(pset, (uint64_t) newlen, w->p.zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    put = 0;
    wr_le32(pset, put, (h1 & 0xFF000000u) | (oid - (to - from) + (uint32_t) n));
    put += 4;
    dsc64_part(&part, img, oids_at, 4u * (uint64_t) from);
    ok = dsc64_put(pset, put, &part);
    put += 4u * (size_t) from;
    for (k = 0; k < n; k++) {
        arr_get(&g, sizeof g, &sp->kids, k);
        wr_le32(pset, put, g.n & 0xFFu);
        put += 4;
    }
    dsc64_part(&part, img, oids_at + 4u * (uint64_t) to, streams_end - oids_at - 4u * (size_t) to);
    ok = ok && dsc64_put(pset, put, &part);
    put += streams_end - oids_at - 4u * (size_t) to;
    wr_le16(pset, put, nprops + (found ? 0u : 1u) - (bare ? 1u : 0u));
    put += 2;
    if (bare) {
        /* the IDs before the list's and those after it */
        dsc64_part(&part, img, prids_at, 4u * (uint64_t) prop);
        ok = ok && dsc64_put(pset, put, &part);
        put += 4u * prop;
        dsc64_part(&part, img, prids_at + 4u * (uint64_t) (prop + 1u), 4u * (uint64_t) (nprops - 1u - prop));
        ok = ok && dsc64_put(pset, put, &part);
        put += 4u * (size_t) (nprops - 1u - prop);
    } else {
        dsc64_part(&part, img, prids_at, 4u * (uint64_t) nprops);
        ok = ok && dsc64_put(pset, put, &part);
        put += 4u * (size_t) nprops;
    }
    if (!found) {
        wr_le32(pset, put, PRID_ELEMENT_CHILDREN);
        put += 4;
        dsc64_part(&part, img, data_at, off - data_at);
        ok = ok && dsc64_put(pset, put, &part);
        put += off - data_at;
        wr_le32(pset, put, (uint32_t) n);
        put += 4;
        value_at = off;
    } else {
        dsc64_part(&part, img, data_at, value_at - data_at);
        ok = ok && dsc64_put(pset, put, &part);
        put += value_at - data_at;
        /* its count as it is now - or, with the list gone, no count */
        if (!bare) {
            wr_le32(pset, put, (last - first) - (to - from) + (uint32_t) n);
            put += 4;
        }
        value_at += 4u;
    }
    dsc64_part(&part, img, value_at, end - value_at);
    ok = ok && dsc64_put(pset, put, &part);
    put += end - value_at;
    /* newlen counted every part above: a part that does not fit, or a
     * different sum, is this code's error (README, coding standard 20) */
    PROGRAM_ERROR_IF(!ok || put != newlen, "the node's new property set does not add up");
    sp->nref = sp->nref - (uint64_t) (to - from) + (uint64_t) n;
    *nref = sp->nref;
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
*              NotebookManagementEntityGuid of the page and of its series.
*              author is the name of the user who adds the page (UTF-16LE
*              without a terminator): where it is not empty, a ninth object of
*              the page space holds it, and the title's paragraph references it
*              as the paragraph's first and last author, as OneNote's own pages
*              do (pg->nobj counts it). The caller refused a title or a name of
*              more than 255 code units, so every set fits (NSET_DATA): one
*              that does not is a program error and stops the process with a
*              report (README, coding standard 20).
*
* Parameters:
*
*       Parameter                    Datatype                     const/volatile  Input/Output/Both
*       w                            pkw *                        const           IN
*       pg                           npage *                      -               IN/OUT
*       title                        dsc64$descriptor *           const           IN
*       author                       dsc64$descriptor *           const           IN
*       created                      uint64_t                     -               IN
*       const uint8_t (*page)[16]    const uint8_t (*page)[16]    -               IN
*       const uint8_t (*series)[16]  const uint8_t (*series)[16]  -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title or
*               author are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or pg is not a valid npage.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       A set that does not fit is a program error (PROGRAM_ERROR_IF); returns nothing
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The title's author: an author object its element references
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_page_objects(const pkw *w, npage *pg, const struct dsc64$descriptor *title,
                           const struct dsc64$descriptor *author, uint64_t created, const uint8_t (*page)[16],
                           const uint8_t (*series)[16])
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    DSC64_IN(title);
    DSC64_IN(author);
    static const $DESCRIPTOR(k_style, "PageTitle");
    static const $DESCRIPTOR(k_font, "Calibri Light");
    struct dsc$descriptor_a all, objs, roots;
    nobj *m;
    one_xguid key, who;
    cellid cell;
    uint64_t secs = created / FT_PER_SECOND;
    uint32_t t32 = secs > FT_TO_1980 && secs - FT_TO_1980 < 0xFFFFFFFFull ? (uint32_t) (secs - FT_TO_1980) : 0u;
    size_t i;
    int named = author->dsc64$q_length > 0;

    mem_fill(pg->obj, 0, sizeof pg->obj);
    mem_fill(pg->root, 0, sizeof pg->root);
    pg->nobj = named ? PG_OBJECTS_MAX : PG_OBJECTS;
    ARR_OF(all, pg->obj);
    arr_head(&objs, &all, pg->nobj);
    ARR_OF(roots, pg->root);
    xg_of(w, &who, PG_AUTHOR);

    /* the page manifest: its one page node */
    m = nobj_at(&objs, 0);
    m->jcid = JCID_PAGE_MANIFEST;
    xg_of(w, &m->key, PG_MANIFEST);
    xg_of(w, &key, PG_PAGE);
    nset_ref(m, PRID_CONTENT_CHILDREN, &key);

    /* the page's metadata, and the same as the section lists it */
    for (i = 0; i < 2u; i++) {
        m = i ? nobj_at(&roots, 1) : nobj_at(&objs, 1);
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
    m = nobj_at(&objs, 2);
    m->jcid = JCID_PAGE_NODE;
    xg_of(w, &m->key, PG_PAGE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_TITLE);
    nset_ref(m, PRID_STRUCTURE_CHILDREN, &key);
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
    m = nobj_at(&objs, 3);
    m->jcid = JCID_TITLE_NODE;
    xg_of(w, &m->key, PG_TITLE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    nset_u32(m, PRID_OFFSET_HORIZ, F32_0);
    nset_u32(m, PRID_OFFSET_VERT, F32_0);
    nset_u32(m, PRID_ALIGN_IN_PARENT, TITLE_ALIGN_NODE);
    nset_u32(m, PRID_ALIGN_SELF, 0u);
    nset_u32(m, PRID_COLLISION_PRIO, 0u);
    xg_of(w, &key, PG_OUTLINE);
    nset_ref(m, PRID_ELEMENT_CHILDREN, &key);

    /* the title's outline */
    m = nobj_at(&objs, 4);
    m->jcid = JCID_OUTLINE;
    xg_of(w, &m->key, PG_OUTLINE);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_ELEMENT);
    nset_ref(m, PRID_ELEMENT_CHILDREN, &key);
    nset_bytes(m, PRID_INDENTS, &K_TITLE_INDENTS);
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
    m = nobj_at(&objs, 5);
    m->jcid = JCID_OUTLINE_ELEMENT;
    xg_of(w, &m->key, PG_ELEMENT);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    nset_u32(m, PRID_CREATION_TIME, t32);
    nset_small(m, PRID_CHILD_LEVEL, 1u);
    xg_of(w, &key, PG_TEXT);
    nset_ref(m, PRID_CONTENT_CHILDREN, &key);
    nset_bool(m, PRID_NOT_SELECTABLE, 1);
    nset_bool(m, PRID_TITLE_TEXT, 1);
    /* who wrote it: the user who adds the page, first and last */
    if (named) {
        nset_ref(m, PRID_AUTHOR_FIRST, &who);
        nset_ref(m, PRID_AUTHOR_LAST, &who);
    }

    /* the title's text and its style */
    m = nobj_at(&objs, 6);
    m->jcid = JCID_RICH_TEXT;
    xg_of(w, &m->key, PG_TEXT);
    nset_u32(m, PRID_LAST_MODIFIED, t32);
    xg_of(w, &key, PG_STYLE);
    nset_ref(m, PRID_PARA_STYLE, &key);
    nset_bool(m, PRID_TITLE_TEXT, 1);
    nset_text(m, PRID_RICH_TEXT, title);

    m = nobj_at(&objs, 7);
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

    /* the author: the user's name, as OneNote's author objects hold it */
    if (named) {
        m = nobj_at(&objs, PG_OBJECTS);
        m->jcid = JCID_AUTHOR;
        mem_move(&m->key, &who, sizeof m->key);
        nset_text(m, PRID_AUTHOR, author);
    }

    /* the page series: the page's space, as a Cell ID of its default
     * context and itself, and the page's metadata as the section lists it */
    m = nobj_at(&roots, 0);
    m->jcid = JCID_PAGE_SERIES;
    xg_of(w, &m->key, PG_SERIES);
    xg_const(&cell.a, &K_ROOT_DATA, 1u);
    xg_of(w, &cell.b, PG_SPACE);
    nset_space(m, PRID_CHILD_SPACES, &cell);
    nset_guid(m, PRID_ENTITY_GUID, series);
    nset_u64(m, PRID_TOPOLOGY_TIME, created);
    xg_of(w, &key, PG_ROOT_META);
    nset_ref(m, PRID_META_ABOVE, &key);

    for (i = 0; i < pg->nobj; i++) {
        int done = nset_done(nobj_at(&objs, i));
        PROGRAM_ERROR_IF(!done, "a new page's object does not fit its property set");
    }
    for (i = 0; i < 2u; i++) {
        int done = nset_done(nobj_at(&roots, i));
        PROGRAM_ERROR_IF(!done, "a new page's series or metadata does not fit its property set");
    }
}

/*
* Function: w_redeclared_group
*
* Description: An object group that declares the first edited object (w->ob,
*              element 0) again and adds new objects ([MS-FSSHTTPB] 2.2.1.12.6;
*              [MS-ONESTORE] 2.7.6): the object's other partitions copied as
*              the group that declared it last has them, its property set the
*              new one (pset), its arrays those of sp - its new children's
*              identities at their place among the objects it references
*              (w_set_children), the spaces as they were - and its declaration
*              counting them (nref); then the new objects of the array objs
*              (w_new_object), their declarations after its declaration and
*              their data after its data, in the same order (as the packaging
*              matches them). The group's identity is gid. The root space's
*              group of a new page (the section node with its new page series),
*              the page space's group of a new outline or picture (the page
*              node with its new child) and of a rewritten outline (the outline
*              with its new paragraphs) are all such a group.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       gid        one_xguid *         const           IN
*       pset       dsc64$descriptor *  const           IN
*       nref       uint64_t            -               IN
*       sp         wsplit *            const           IN
*       objs       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pset is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt), as w_page_root
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Any redeclared node with any new objects (w_page_root's and a new outline's group in one)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_redeclared_group(pkw *w, const one_xguid *gid, const struct dsc64$descriptor *pset, uint64_t nref,
                               const wsplit *sp, const struct dsc$descriptor_a *objs)
{
    BLK_IN(w, pkw);
    DSC64_IN(pset);
    ARR_IN(objs);
    struct dsc$descriptor_a parts;
    one_pkg_edit e;
    wobj o;
    wpart t;
    one_xguid g;
    size_t i, k, n = arr_count(objs), nkids = arr_count(&sp->kids), plen = (size_t) pset->dsc64$q_length;
    size_t arrays = sz_cu64(sp->nref) + (sp->arrays_end - sp->after_count) - (sp->skip_end - sp->ins_at);

    /* the object and its edit, copied out of their tables; its partitions
     * read by index from the copy */
    arr_get(&o, sizeof o, &w->ob, 0);
    arr_get(&e, sizeof e, &w->ed, 0);
    ARR_OF(parts, o.parts);
    for (k = 0; k < nkids; k++) {
        arr_get(&g, sizeof g, &sp->kids, k);
        arrays += sz_xguid(&g);
    }
    w_elem_start_id(w, gid, DE_OBJECT_GROUP);
    w_start(w, SO_DECLS, 1, 0);
    for (i = 0; i < o.nparts; i++) {
        arr_get(&t, sizeof t, &parts, i);
        if (i != o.main) {
            w_src(w, t.decl_at, t.decl_end - t.decl_at);
        } else {
            w_start(w, SO_OBJ_DECL, 0, sz_xguid(&e.key) + sz_cu64(PART_DATA) + sz_cu64(plen) + sz_cu64(nref) +
                                       sz_cu64(o.ncell));
            w_xguid(w, &e.key);
            w_cu64(w, PART_DATA);
            w_cu64(w, (uint64_t) plen);
            w_cu64(w, nref);
            w_cu64(w, o.ncell);
        }
    }
    for (i = 0; i < n; i++) w_new_object(w, nobj_at(objs, i), 1);
    w_end(w, SO_DECLS);
    w_start(w, SO_DATAS, 1, 0);
    for (i = 0; i < o.nparts; i++) {
        arr_get(&t, sizeof t, &parts, i);
        if (i != o.main) {
            w_src(w, t.data_at, t.data_end - t.data_at);
        } else {
            w_start(w, SO_OBJ_DATA, 0, arrays + sz_cu64(plen) + plen);
            w_cu64(w, sp->nref);
            w_src(w, sp->after_count, sp->ins_at - sp->after_count);
            for (k = 0; k < nkids; k++) {
                arr_get(&g, sizeof g, &sp->kids, k);
                w_xguid(w, &g);
            }
            w_src(w, sp->skip_end, sp->arrays_end - sp->skip_end);
            w_cu64(w, (uint64_t) plen);
            w_dx(w, pset);
        }
    }
    for (i = 0; i < n; i++) w_new_object(w, nobj_at(objs, i), 0);
    w_end(w, SO_DATAS);
    w_end(w, SO_DATA_ELEMENT);
}


/* ---- a page copied into a section ---------------------------------------------
 *
 * Move/copy of the page list's menu (onepkg.h, one_pkg_copy_page): the
 * request that adds a page to a section as a new page is added - a new page
 * space, and in the section's root space the section node again with one
 * more page series (w_emit_page) - whose page node and everything below it
 * are the objects of a page of another section, or of the same one.
 *
 * What is taken over, and how. The page's objects are read from the source
 * as any reader reads them (one_pkg_read: the current state of the page's
 * space), and of them those the page node reaches through its references,
 * so that what earlier revisions left behind is not copied. Each is declared
 * in the new space with its JCID and its property set, byte for byte: a set
 * names what it references only by place ([MS-ONESTORE] 2.7.8: in the
 * packaging the identities are the arrays of the object's data), so the
 * same bytes serve under other identities. The identities are new ones - the
 * request's GUID and a number each -, and the references are written anew
 * with them, a null one where the source has a null one or names an object
 * it does not have. New, because this server's reader keys a section's
 * objects by identity alone (onemodel.c, claim_slot): a copy with the
 * identities of its page, in the page's own section, would not be shown.
 *
 * A file data object - a picture's file, an embedded file's - gets a new
 * FileDataObject_GUID in a property set of its own, and its bytes go as an
 * Object Data BLOB named by that GUID, numbered 1, which is where OneNote
 * for Windows looks for them (w_image): a data element named as the
 * source's would be one the section may already hold. The files' GUIDs are
 * one random GUID with its first field counted up from file to file, so
 * that a page of hundreds of pictures asks for no more random bytes than a
 * page of one (the worker has as many as the service hands it).
 *
 * What is made new: the page manifest and the page's metadata, as for a new
 * page (w_page_objects - the manifest names the page node, which keeps the
 * number a new page's node has), with the title the caller gives, at the
 * level of a page, and with a NotebookManagementEntityGuid of its own - or,
 * where the page is moved, the one it had. Not taken over: the page's
 * version history, which is its own.
 *
 * Bounds: CP_OBJECTS_MAX objects in the source page's space - a page of
 * SharePoint's can hold more than ten thousand, with what its earlier
 * revisions left behind, so each is found by its identity through an index
 * (cp_find), not by a search -; a page with more is not copied, and neither
 * is one of whose objects any references an object space. */
#define CP_OBJECTS_MAX 262144u
#define CP_OBJ         64u    /* the copied objects' numbers under the request's
                               * GUID from here on, past a new page's own
                               * (PG_*); the page node is PG_PAGE             */

/* an object of the source page's space */
typedef struct {
    one_xguid key;               /* its identity in the source                */
    uint32_t  jcid;
    size_t    pset_at, pset_len; /* its property set in the source image      */
    size_t    refs_at, nrefs;    /* what it references: nrefs of the copy's
                                  * references from refs_at on, the null ones
                                  * among them - the source's identities until
                                  * cp_take has written the new ones           */
    size_t    ncells;            /* its references to object spaces, the null
                                  * ones too: its property set counts them    */
    size_t    blob;              /* a file data object's bytes: their place
                                  * and 1 among the copy's views of such
                                  * bytes (ncopy.blobs); 0 where it has none  */
    int       take;              /* reached from the page node: copied        */
    uint32_t  n;                 /* ... as the request's GUID and this number */
    int       has_file;          /* a file data object that is copied with
                                  * its bytes: file names their BLOB, and its
                                  * property set, with the new GUID, is the
                                  * pset_len bytes at set_at of the copy's
                                  * sets                                      */
    one_xguid file;
    size_t    set_at;
} cobj;

/* what a copy reads of its source, and makes of it. It is handed to the
 * reader's callbacks and holds descriptors: a control block (dsc.h). */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    unsigned int zone;
    struct dsc64$descriptor src; /* the source image, a view                  */
    one_xguid space;             /* the source page's object space ...        */
    int       in_space;          /* ... whose objects the reader is handing on */
    struct dsc$descriptor_a objs; size_t nobj;   /* cobj                      */
    struct dsc$descriptor_a hix;                 /* size_t: the objects by
                                                  * identity, a hash table -
                                                  * an object's place and 1,
                                                  * or 0 for a free entry
                                                  * (cp_find, cp_enter)       */
    struct dsc$descriptor_a refs; size_t nref;   /* one_xguid                 */
    struct dsc$descriptor_a sets; size_t nset;   /* bytes: file data objects'
                                                  * own property sets         */
    struct dsc$descriptor_a blobs; size_t nblob; /* dsc64 descriptors: the
                                                  * files' bytes, each a view
                                                  * of the source image or of
                                                  * the reader's block of the
                                                  * zone (onepkg.h: it lives
                                                  * as long as the zone)      */
    int       oom;               /* the zone had no room                      */
    int       many;              /* more objects than CP_OBJECTS_MAX          */
} ncopy;
#define ncopy_BID BLK$K_NCOPY

/*
* Function: w_copy_object
*
* Description: A copied object's declarations or data in an object group, as
*              w_new_object writes a new object's: with decl the declarations -
*              partition 4, its JCID, and partition 1, its property set, with
*              how many objects it references -, else the data: the JCID, then
*              its references - the new identities cp_take wrote, null ones as
*              they stand - and the property set, the source's bytes or, for a
*              file data object that is copied with its bytes, its own with the
*              new GUID. Such an object's partition 2 declares and references
*              its BLOB. The object's identity is the request's GUID and its
*              number.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       cp         ncopy *   const           IN
*       c          cobj *    const           IN
*       decl       int       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or cp is not a valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_copy_object(pkw *w, const ncopy *cp, const cobj *c, int decl)
{
    BLK_IN(w, pkw);
    BLK_IN(cp, ncopy);
    uint8_t jcid_[4];
    struct dsc64$descriptor jcid, set, sets;
    one_xguid key, r;
    size_t k, arrays;
    xg_of(w, &key, c->n);
    dsc64_view(&jcid, jcid_, sizeof jcid_);
    wr_le32(&jcid, 0, c->jcid);
    if (c->has_file) {
        arr_bytes(&sets, &cp->sets);
        dsc64_part(&set, &sets, c->set_at, c->pset_len);
    } else {
        dsc64_part(&set, &cp->src, c->pset_at, c->pset_len);
    }
    if (decl) {
        w_start(w, SO_OBJ_DECL, 0, sz_xguid(&key) + sz_cu64(PART_JCID) + sz_cu64(4) + sz_cu64(0) + sz_cu64(0));
        w_xguid(w, &key);
        w_cu64(w, PART_JCID);
        w_cu64(w, 4);
        w_cu64(w, 0);
        w_cu64(w, 0);
        w_start(w, SO_OBJ_DECL, 0, sz_xguid(&key) + sz_cu64(PART_DATA) + sz_cu64(c->pset_len) + sz_cu64(c->nrefs) +
                                   sz_cu64(0));
        w_xguid(w, &key);
        w_cu64(w, PART_DATA);
        w_cu64(w, (uint64_t) c->pset_len);
        w_cu64(w, (uint64_t) c->nrefs);
        w_cu64(w, 0);
    } else {
        w_start(w, SO_OBJ_DATA, 0, sz_cu64(0) + sz_cu64(0) + sz_cu64(4) + 4u);
        w_cu64(w, 0);
        w_cu64(w, 0);
        w_cu64(w, 4);
        w_dx(w, &jcid);
        arrays = sz_cu64(c->nrefs) + sz_cu64(0);
        for (k = 0; k < c->nrefs; k++) {
            arr_get(&r, sizeof r, &cp->refs, c->refs_at + k);
            arrays += sz_xguid(&r);
        }
        w_start(w, SO_OBJ_DATA, 0, arrays + sz_cu64(c->pset_len) + c->pset_len);
        w_cu64(w, (uint64_t) c->nrefs);
        for (k = 0; k < c->nrefs; k++) {
            arr_get(&r, sizeof r, &cp->refs, c->refs_at + k);
            w_xguid(w, &r);
        }
        w_cu64(w, 0);
        w_cu64(w, (uint64_t) c->pset_len);
        w_dx(w, &set);
    }
    if (c->has_file && decl) {
        w_start(w, SO_BLOB_DECL, 0, sz_xguid(&key) + sz_xguid(&c->file) + sz_cu64(PART_FILE) + sz_cu64(0) + sz_cu64(0));
        w_xguid(w, &key);
        w_xguid(w, &c->file);
        w_cu64(w, PART_FILE);
        w_cu64(w, 0);
        w_cu64(w, 0);
    } else if (c->has_file) {
        w_start(w, SO_BLOB_REF, 0, sz_cu64(0) + sz_cu64(0) + sz_xguid(&c->file));
        w_cu64(w, 0);
        w_cu64(w, 0);
        w_xguid(w, &c->file);
    }
}

/*
* Function: w_copy_group
*
* Description: The object group of a copied page's space, under the identity
*              id: the two objects that are made new for it - heads: the page
*              manifest and the page's metadata, the revision's roots - and
*              then every object of the source that is copied (cobj.take), in
*              the source's order; the declarations first, then the data in the
*              same order, as the packaging matches them (w_new_group).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       id         one_xguid *         const           IN
*       heads      dsc$descriptor_a *  const           IN
*       cp         ncopy *             const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or cp is not a valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_copy_group(pkw *w, const one_xguid *id, const struct dsc$descriptor_a *heads, const ncopy *cp)
{
    BLK_IN(w, pkw);
    BLK_IN(cp, ncopy);
    ARR_IN(heads);
    BLK_IN(cp, ncopy);
    size_t i, n = arr_count(heads);
    int decl;
    cobj c;
    w_elem_start_id(w, id, DE_OBJECT_GROUP);
    for (decl = 1; decl >= 0; decl--) {
        w_start(w, decl ? SO_DECLS : SO_DATAS, 1, 0);
        for (i = 0; i < n; i++) w_new_object(w, (const nobj *) arr_ref(heads, i, sizeof(nobj)), decl);
        for (i = 0; i < cp->nobj; i++) {
            arr_get(&c, sizeof c, &cp->objs, i);
            if (c.take) w_copy_object(w, cp, &c, decl);
        }
        w_end(w, decl ? SO_DECLS : SO_DATAS);
    }
    w_end(w, SO_DATA_ELEMENT);
}

/*
* Function: w_copy_blobs
*
* Description: The bytes of the files a copied page holds - its pictures', its
*              embedded files' -, each an Object Data BLOB data element
*              ([MS-FSSHTTPB] 2.2.1.12.8) named as its file data object names
*              it: its bytes in a stream object of their own, behind their
*              length, as the host's answers carry them (w_emit_change).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       w          pkw *     -               IN/OUT
*       cp         ncopy *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or cp is not a valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_copy_blobs(pkw *w, const ncopy *cp)
{
    BLK_IN(w, pkw);
    BLK_IN(cp, ncopy);
    struct dsc64$descriptor bytes;
    size_t i;
    uint64_t n;
    cobj c;
    for (i = 0; i < cp->nobj; i++) {
        arr_get(&c, sizeof c, &cp->objs, i);
        if (c.take && c.has_file) {
            /* has_file is set for an object with bytes only (cp_take) */
            arr_get(&bytes, sizeof bytes, &cp->blobs, c.blob - 1u);
            n = bytes.dsc64$q_length;
            w_elem_start_id(w, &c.file, DE_BLOB);
            w_start(w, SO_BLOB, 0, sz_cu64(n) + (size_t) n);
            w_cu64(w, n);
            w_dx(w, &bytes);
            w_end(w, SO_DATA_ELEMENT);
        }
    }
}

/*
* Function: w_emit_page
*
* Description: The new page's Put Changes request (the comment "a new page
*              through cobalt" says what it adds; w_emit_put has the reasons
*              for the shape). Sizes when w->writing is 0, writes when 1. The
*              head (the new storage index, the expected one: the answer's, and
*              the flags of a save); the root space's object group
*              (w_redeclared_group), revision manifest - on its current
*              revision, no root declares - and cell manifest; the page space's
*              object group, revision manifest - no base, the manifest and the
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
*       cp         ncopy *   const           IN
*       sp         wsplit *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw, pg is not a valid npage or cp is not a valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       As many objects as the page has (its author object)
*   2026-12-22  Bruli       Claude       A copied page: its objects in the place of a new page's, and its files
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_page(pkw *w, const npage *pg, const ncopy *cp, const wsplit *sp)
{
    BLK_IN(w, pkw);
    BLK_IN(pg, npage);
    BLK_IN_OPT(cp, ncopy);
    struct dsc$descriptor_a all, objs, roots, page_roots;
    welem old;
    wspace s;
    wmap m;
    one_xguid si, ser, x, y, g, space, rev, group;

    /* the storage index read, the root space and its cell's mapping,
     * copied out of their tables; the page's objects as views - as many as
     * it has (w_page_objects: with an author, one more) */
    arr_get(&old, sizeof old, &w->el, w->si_el);
    arr_get(&s, sizeof s, &w->sp, 0);
    arr_get(&m, sizeof m, &w->wm, s.map);
    ARR_OF(all, pg->obj);
    arr_head(&objs, &all, pg->nobj);
    ARR_OF(roots, pg->root);
    arr_head(&page_roots, &objs, 2);
    w->len = 0;
    w->ser = 0;
    xg_of(w, &si, PG_SI);
    xg_of(w, &ser, PG_SERIES);
    xg_of(w, &space, PG_SPACE);
    xg_of(w, &rev, PG_REV);
    xg_of(w, &group, PG_GROUP);
    w_put_head(w, &si, &w->p.si, (uint8_t) PUT_FLAGS);
    /* a copied page's files first, as a change's picture goes first */
    if (cp) w_copy_blobs(w, cp);

    /* the root space: its group, a revision on its current one, its cell */
    xg_of(w, &g, PG_ROOT_GROUP);
    w_redeclared_group(w, &g, &pg->pset, pg->nref, sp, &roots);
    xg_of(w, &x, PG_ROOT_RID);
    xg_of(w, &y, PG_ROOT_GROUP);
    w_elem_start(w, PG_ROOT_RMAN, DE_REVISION_MANIFEST);
    w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s.rev));
    w_xguid(w, &x);
    w_xguid(w, &s.rev);
    w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
    w_xguid(w, &y);
    w_end(w, SO_DATA_ELEMENT);
    w_elem_start(w, PG_ROOT_CMAN, DE_CELL_MANIFEST);
    w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
    w_xguid(w, &x);
    w_end(w, SO_DATA_ELEMENT);

    /* the page space: its group - a new page's own objects, or of them the
     * two roots and then the objects of the page that is copied -, its
     * first revision with the two roots, its cell */
    if (cp) w_copy_group(w, &group, &page_roots, cp);
    else w_new_group(w, &group, &objs);
    w_new_cell(w, PG_RMAN, PG_CMAN, &rev, &page_roots, &group);

    /* the new storage index: only what changes */
    w_elem_start(w, PG_SI, DE_STORAGE_INDEX);
    xg_of(w, &x, PG_ROOT_CMAN);
    w_start(w, SO_SI_CELL, 0, (m.cell_end - m.own) + sz_xguid(&x) + sz_serial(w));
    w_src(w, m.own, m.cell_end - m.own);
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
    w_src(w, old.at, old.end - old.at);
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
*              (w_space); its new property set is made (w_set_children), the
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
*       author     dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file, title
*               or author are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       npage is a control block (it holds a descriptor): its head made and given back
*   2026-12-18  Bruli       Claude       The section node extended by w_set_children; its group by w_redeclared_group
*   2026-12-20  Bruli       Claude       The title's author: the user (Who wrote a paragraph)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_new_page(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                              const struct dsc64$descriptor *title, const struct dsc64$descriptor *author,
                              uint64_t created, struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    DSC64_IN(title);
    DSC64_IN(author);
    pkw w;
    one_pkg_edit pe;
    struct dsc64$descriptor src;
    npage *pg = (npage *) 0;
    wsplit sp;
    wspace s;
    wobj o;
    delem d;
    one_xguid section, ser;
    uint8_t page[16], series[16];
    size_t i, sized;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd) { ONE_WHY(why, "no section, or no random source for new GUIDs"); return ONE_E_BADARG; }
    if ((title->dsc64$q_length & 1u) || title->dsc64$q_length > PG_TITLE_MAX) {
        ONE_WHY(why, "a title of an odd number of bytes, or longer than 255 characters");
        return ONE_E_BADARG;
    }
    if ((author->dsc64$q_length & 1u) || author->dsc64$q_length > ONE_AUTHOR_MAX) {
        ONE_WHY(why, "an author's name of an odd number of bytes, or longer than 255 characters");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    /* the answer as a view of its own (as w_save) */
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(&w, zone, &src, 1)) goto done;
    /* the root object space: the storage manifest's data root (2.7.1) */
    for (i = 0; i < w.p.nel; i++) {
        arr_get(&d, sizeof d, &w.p.el, i);
        if (d.type == DE_STORAGE_MANIFEST &&
            !so_each(&w.p, d.body, SO_DATA_ELEMENT, manifest_part, (void *) 0, (size_t *) 0)) {
            W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the storage manifest cannot be read");
            goto done;
        }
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
    /* the one edit as an array of one element (a view of pe, which lives
     * until the request is written) */
    arr_view(&w.ed, &pe, sizeof pe, 1);
    w.ned = 1;
    if (!$VMS_STATUS_SUCCESS(arr_get1(&w.sp, sizeof(wspace), 1, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&w.ob, sizeof(wobj), 1, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    pg = (npage *) zalloc(zone, sizeof(npage));
    if (!pg) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    mem_fill(pg, 0, sizeof(npage));
    blk_init(&pg->blk, npage_BID, sizeof *pg);
    dsc64_init(&pg->pset);
    mem_fill(&s, 0, sizeof s);
    mem_move(&s.osid, &w.p.data_cell.b, sizeof s.osid);
    arr_put(&w.sp, 0, &s, sizeof s);
    w.nsp = 1;
    if (!w_space(&w, 0)) {
        W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section's root object space cannot be read");
        goto done;
    }
    arr_get(&o, sizeof o, &w.ob, 0);
    if (!o.found) {
        W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section node is not in its space's current revision");
        goto done;
    }
    /* the request's GUIDs: its parts', its serial numbers', the page's and
     * its series' NotebookManagementEntityGuid */
    if (!w_guid(rnd, &w.gid) || !w_guid(rnd, &w.gser) || !w_guid(rnd, &page) || !w_guid(rnd, &series)) {
        W_FAIL(&w, ONE_E_BADARG, "no random bytes for a new GUID");
        goto done;
    }
    /* the new series after the section's: its identity lives as long as
     * the split that points at it (sp.kids), until the request is written */
    xg_of(&w, &ser, PG_SERIES);
    arr_view(&sp.kids, &ser, sizeof ser, 1);
    if (!w_set_children(&w, &pg->pset, &pg->nref, KIDS_APPEND, (const one_xguid *) 0, &sp)) goto done;
    w_page_objects(&w, pg, title, author, created, &page, &series);
    /* size, allocate, write */
    w.writing = 0;
    w_emit_page(&w, pg, (const ncopy *) 0, &sp);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    w.writing = 1;
    w_emit_page(&w, pg, (const ncopy *) 0, &sp);
    /* the writing pass wrote what the sizing pass counted: anything else is
     * this code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(w.st == ONE_S_OK && w.len != sized, "the two passes of the writer disagree");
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
    pk_free(&w.p);
    arr_free1(&w.el, zone);
    arr_free1(&w.wm, zone);
    arr_free1(&w.sp, zone);
    arr_free1(&w.ob, zone);
    if (w.st != ONE_S_OK && why) *why = w.p.why;
    return w.st;
}

/* ---- changes to a page, through cobalt -------------------------------------------
 *
 * What the editing view changes on a page (onepkg.h, "changes to a page
 * through cobalt"), each as a Put Changes on the section's file
 * ([MS-FSSHTTPB] 2.2.2.1.4), built on the section as the host's Query
 * Changes answer gives it, with that answer's storage index as the expected
 * one - as a save and a new page (w_emit_put, w_emit_page): a section that
 * changed meanwhile is refused with coherency failure and read again, never
 * overwritten. Each request adds one revision of the page's object space on
 * its current one ([MS-ONE] 2.1.10), with one node of that space declared
 * again - its children changed, every other property and reference as it
 * was (w_set_children) - and the new objects (w_redeclared_group):
 *
 *   a new outline        the page node, its ElementChildNodesOfPage with the
 *                        new outline at the end - or that property added,
 *                        where the page had nothing but its title;
 *   a rewritten outline  the outline node, its ElementChildNodesOfOutline the
 *                        new list of its paragraphs (the page is not touched:
 *                        it references the outline, whose identity stays);
 *   a new picture        the page node with the picture at the end;
 *   something removed    the page node without it (no new objects).
 *
 * The objects of an outline ([MS-ONE] 2.2.20-2.2.25, 2.2.43, 2.2.44 give the
 * rules; sections OneNote wrote, read by this reader, are the model):
 *
 *   jcidOutlineNode         (a new outline only) LastModifiedTime;
 *                           ElementChildNodesOfOutline: its paragraphs of
 *                           level 1; OffsetFromParentHoriz/Vert: where it
 *                           stands, from the page's corner, in half-inch
 *                           increments (2.3.18, 2.3.19); LayoutMaxWidth: how
 *                           wide it may grow before its text wraps (2.3.21);
 *                           RgOutlineIndentDistance, OutlineElementChildLevel,
 *                           BodyTextAlignment and LayoutAlignmentSelf with the
 *                           values of the model's body outlines (4 levels:
 *                           0.5, 0, 0.75, 0.75; level 1; 0; 9 - left, from the
 *                           margin);
 *   jcidOutlineElementNode  per paragraph: LastModifiedTime, CreationTimeStamp,
 *                           OutlineElementChildLevel 1 (the model's: a level
 *                           relative to the parent), ContentChildNodes: its
 *                           content - a new text, or the content kept;
 *                           ElementChildNodes: the paragraphs one level
 *                           deeper that follow it, where there are any;
 *                           ListNodes: its list item, where it has one;
 *                           AuthorOriginal and AuthorMostRecent: who wrote
 *                           it first and who changed it last - see "Who
 *                           wrote a paragraph" below;
 *   jcidRichTextOENode      per new text: LastModifiedTime, ParagraphStyle,
 *                           RichEditTextUnicode - the text, with the
 *                           terminating null OneNote writes - and, where its
 *                           runs differ in look, TextRunIndex (where each run
 *                           but the last ends, 2.2.76) and TextRunFormatting
 *                           (each run's formatting, one more than the index
 *                           has: 2.2.77);
 *   jcidParagraphStyleObject  one per paragraph style used: the style as
 *                           OneNote writes it in every section seen - its id,
 *                           font, size, colour, italic where the style is, no
 *                           bold, underline, strike, highlight, sub- or
 *                           superscript, no spacing; and for the headings and
 *                           the citation the next paragraph's style, "p"
 *                           (NextStyle, 2.2.92) - the table K_STYLES;
 *   jcidParagraphStyleObjectForText  one per format a run uses (2.2.43; the
 *                           same JCID): what the run sets - bold, italic,
 *                           underline, strike, super- or subscript, font,
 *                           size, colour, highlight - and for a run of no
 *                           look of its own, beside runs that have one, bold,
 *                           italic and underline set to false;
 *   jcidNumberListNode      one per kind of list used (2.2.25): a bullet -
 *                           the format "•" (U+2022) in ListFont Calibri,
 *                           ListMSAAIndex 1, 11 points, as OneNote writes its
 *                           first bullet - or a number - the format U+FFFD
 *                           (the number), 0 (decimal, MSONFC), "." in Font
 *                           Calibri, 11 points, neither bold nor italic, as
 *                           OneNote writes "1." (the format is a count, then
 *                           the characters, each 16 bits).
 *
 * Shared objects. A style, a format and a list item are each written once
 * and referenced by every paragraph or run that uses it - as OneNote's own
 * sections do with a page's styles: an object may be referenced from more
 * than one place ([MS-ONESTORE] 2.1.5, the object graph). What a paragraph
 * the editor did not change holds - its text with its runs, a picture, a
 * table, a tag - stays in its content object, which is kept by its
 * identity; only its element is new, so that the tree of levels can be
 * built anew. What its element held is carried over to the new one: when
 * it was made and changed, and by whom.
 *
 * Who wrote a paragraph. OneNote keeps it on the paragraph's element - not
 * on its text - as two references to an author object: AuthorOriginal, who
 * wrote the paragraph, and AuthorMostRecent, who changed it last; with
 * CreationTimeStamp and LastModifiedTime beside them ([MS-ONE] 2.2.21;
 * every element of the sections OneNote wrote has all four). The author
 * object is jcidReadOnlyPersistablePropertyContainerForAuthor (0x00120001)
 * with one property, Author: the name, UTF-16 with its terminating null
 * ("Jane Doe" as 18 bytes: 8 characters and the null) - one object
 * referenced by every paragraph that person wrote on the page, and OneNote
 * shows the name, or its initials, beside the paragraph. A paragraph with
 * no author is shown as written by "Unknown": every paragraph this writer
 * made before 1.0.1430, and every paragraph of an outline it rewrote - the
 * kept ones too, because their new elements carried nothing of the old.
 * Now (ch_who reads the old elements, ch_outline writes the new):
 *
 *   a kept paragraph    its element's four values as they were - nobody
 *                       changed it;
 *   a changed one       who wrote it first and when as they were, the user
 *                       as who changed it last, now (the editor names the
 *                       element its text came from: one_para.element);
 *   a new one           the user as both, now;
 *
 * a paragraph split in two on the page naming its element twice: both halves
 * take what the element holds, the kept half as a kept paragraph, the
 * changed half as a changed one (who wrote the paragraph wrote both); and
 * the user being the author object of the page whose name is the user's,
 * where the page has one, or a new one. Where the user's name is not known
 * (the host sent none), nothing is said of the user: a changed paragraph
 * keeps who wrote it, and a new one has no author, as before.
 *
 * A picture ([MS-ONE] 2.2.24 jcidImageNode, 2.2.40 jcidPictureContainer14),
 * from 1.0.1510 as OneNote inserts one: a paragraph of an outline, its
 * element written by the user as any new paragraph's, its content the
 * picture - 2383 of the 2407 pictures of the sections seen are so; the 24
 * on the page itself (the page's own children, with an offset of their
 * own and no author, as a page's background is) are not made any more:
 *
 *   jcidImageNode           LastModifiedTime; LayoutMaxWidth/Height: the
 *                           size it is shown at (no offset: its outline has
 *                           the place);
 *                           PictureWidth/Height: its own size (half-inch
 *                           increments at 96 pixels an inch - the model's
 *                           3264-pixel picture has 68); PictureContainer: the
 *                           file; WebPictureContainer14: the web version, for
 *                           a picture of more than 1024 pixels (2.2.24: "MUST
 *                           be generated ... if the image is larger than 1024
 *                           pixels");
 *   jcidPictureContainer14  per file: a file data object (JCID.IsFileData) -
 *                           FileDataObject_GUID, a new GUID, and the file's
 *                           extension with its dot and a 16-bit null
 *                           (".png"; [MS-ONESTORE] 2.7.6, the packaging's
 *                           form of a file data object), its bytes in a BLOB
 *                           partition: a declaration naming the BLOB, a datum
 *                           referencing it, and the bytes in an Object Data
 *                           BLOB data element of their own ([MS-FSSHTTPB]
 *                           2.2.1.12.8), as the host's answers carry them -
 *                           that data element's Extended GUID the file's
 *                           GUID, numbered 1. Every file data object of the
 *                           sections seen (3543 of them, OneNote's and its
 *                           host's) is so - the BLOB named by the file's
 *                           GUID, the extension ending in a null -, and
 *                           OneNote for Windows finds a picture's bytes only
 *                           so: it showed the pictures of 1.0.1220 to
 *                           1.0.1540 - BLOBs numbered under the request's
 *                           GUID, the extension without its null - as a box
 *                           with a red cross, where this server's own view,
 *                           which follows the declaration, showed them.
 *
 * A table ([MS-ONE] 2.2.27 to 2.2.29), from 1.0.1500, as OneNote for
 * Windows writes one (every table of the sections seen, 1646 of them, has
 * these properties, in this order but for the last two):
 *
 *   jcidOutlineElementNode  the paragraph: as a text's, its content the table;
 *   jcidTableNode           LastModifiedTime; RowCount; ColumnCount;
 *                           TableBordersVisible; TableColumnWidths (a count of
 *                           columns in one byte, then each width, a float in
 *                           half-inches); TableColumnsLocked (the count, then a
 *                           bit a column, set where its width is fixed - none
 *                           here: OneNote widens such a column to what it
 *                           holds); ElementChildNodes: the rows;
 *   jcidTableRowNode        LastModifiedTime; ElementChildNodes: its cells;
 *   jcidTableCellNode       LastModifiedTime; ElementChildNodes: the elements
 *                           of the paragraphs right in it, which hold those
 *                           below them as an outline's do;
 *                           RgOutlineIndentDistance, BodyTextAlignment,
 *                           OutlineElementChildLevel 1, EnforceOutlineStructure
 *                           - a cell is laid out as an outline is, with the
 *                           indents of the model's body outlines (17110 of
 *                           17850 cells seen have them, the rest only a few
 *                           of the three bytes of no meaning different).
 *
 * A new table's columns are as wide as the editor makes them; OneNote's own
 * new ones are 1.031 half-inches. A table kept by its identity is left as it
 * is, cells and all; one whose text changed is written anew.
 *
 * What the model's objects also have and new ones go without: a text's
 * language (RichEditTextLangID: a reader takes the user's), its alignment
 * (ParagraphAlignment: left by default), properties of the model's pictures
 * [MS-ONE] does not describe; a picture put on the page itself (a new
 * picture) has no author, as it has no element.
 *
 * Every new part is numbered under the request's own GUID (as a save's,
 * "the writer" above says why): the revision, the group, the manifests, the
 * storage index and the BLOBs first (CH_*), then the objects from CH_OBJ on,
 * each the next number. A new object's references are CompactIDs whose
 * number is the identity's lowest eight bits (nset_done), so the numbers
 * stay below 256: CH_CAP objects at most in one request. The result is
 * read back by the reader above, and the tests apply it as a host does; that
 * SharePoint and OneNote for Windows take it is tested on the owner's farm
 * with every sprint (README, "On Windows, with SharePoint"). */

#define OL_PARAS_MAX 200u       /* paragraphs of one outline               */
#define OL_TEXT_MAX  16000u     /* bytes of one paragraph's UTF-16 text     */
#define OL_RUNS_MAX  64u        /* runs of one paragraph                    */
#define OL_FMTS_MAX  48u        /* formats of one outline                   */
/* What spec_check lets through must fit a new object's property set
 * (NSET_DATA: ch_outline stops the process where a set is full, as that is
 * then this code's error, not the data's). The largest set is a text's:
 * its text with its length and its null; LastModifiedTime; the three
 * values of an alignment (1 + 4 + 4); the three of the room around its
 * lines, four bytes each; TextRunIndex with its length, an end
 * for every run but the last; the count of TextRunFormatting; NoteTagStates
 * - a count, an ID, and per tag a count of four, four IDs and ten bytes of
 * values. Added up by the compiler from the limits, so that a limit raised
 * without NSET_DATA does not build. */
_Static_assert(NSET_DATA >= (4u + OL_TEXT_MAX + 2u) + 4u + 9u + 4u * ONE_SPACE_COUNT +
                            (4u + 4u * (OL_RUNS_MAX - 1u)) + 4u + (8u + 28u * ONE_TAGS_MAX),
               "a paragraph of the longest text, the most runs and the most tags must fit a property set");
#define OL_POS_MAX   1000.0f    /* half-inches: where on a page, at most     */
#define OL_WIDTH_MIN 1.0f       /* ... and how wide an outline may grow      */
#define OL_WIDTH_MAX 100.0f
#define PIC_SIZE_MIN 0.1f       /* half-inches: a picture's sizes            */
#define PIC_SIZE_MAX 1000.0f
#define PRID_BODY_ALIGN   0x0C001C13u   /* BodyTextAlignment                  */
#define PRID_PARA_ALIGN   0x0C003477u   /* ParagraphAlignment                 */
#define PRID_NOTE_TAGS    0x40003489u   /* NoteTagStates: an array of sets    */
#define PRID_TAG_STATE    0x44000811u   /* ... the ID each set comes under    */
#define PRID_TAG_DEF      0x20003488u   /* NoteTagDefinitionOid               */
#define PRID_TAG_CREATED  0x1400346Eu   /* NoteTagCreated                     */
#define PRID_TAG_DONE_AT  0x1400346Fu   /* NoteTagCompleted                   */
#define PRID_TAG_STATUS   0x10003470u   /* ActionItemStatus                   */
#define JCID_TAG_DEF      0x00120043u   /* jcidNoteTagSharedDefinitionContainer */
#define PRID_TAG_TYPE     0x10003463u   /* ActionItemType                     */
#define PRID_TAG_SHAPE    0x10003464u   /* NoteTagShape                       */
#define PRID_TAG_HIGH     0x14003465u   /* NoteTagHighlightColor              */
#define PRID_TAG_PROPS    0x14003467u   /* NoteTagPropertyStatus: what of the
                                         * definition counts (TAG_PROPS_*)    */
#define PRID_TAG_LABEL    0x1C003468u   /* NoteTagLabel                       */
#define PRID_TAG_VERSION  0x0C003473u   /* ActionItemSchemaVersion: 0         */
#define TAG_PROPS_LABEL   0x01u         /* hasLabel                           */
#define TAG_PROPS_HIGH    0x04u         /* hasHighlightColor                  */
#define TAG_PROPS_ICON    0x08u         /* hasIcon                            */
#define PRID_WIDTH_MAX    0x14001C1Bu   /* LayoutMaxWidth                     */
#define PRID_NEXT_STYLE   0x1C00348Au   /* NextStyle                          */
#define PRID_RUN_INDEX    0x1C001E12u   /* TextRunIndex                       */
#define PRID_RUN_FORMATS  0x24001E13u   /* TextRunFormatting                  */
#define PRID_LIST_NODES   0x24001C26u   /* ListNodes                          */
#define PRID_LIST_FORMAT  0x1C001C1Au   /* NumberListFormat                   */
#define PRID_LIST_FONT    0x1C001C52u   /* ListFont                           */
#define PRID_LIST_MSAA    0x10001D0Eu   /* ListMSAAIndex                      */
#define PRID_PIC_WIDTH    0x140034CDu   /* PictureWidth                       */
#define PRID_PIC_HEIGHT   0x140034CEu   /* PictureHeight                      */
#define PRID_PIC_FILE     0x20001C3Fu   /* PictureContainer                   */
#define PRID_PIC_WEB      0x200034C8u   /* WebPictureContainer14              */
#define PRID_FDO_GUID     0x1C00343Eu   /* FileDataObject_GUID                */
#define PRID_FDO_EXT      0x1C003424u   /* the file's extension               */
#define JCID_IMAGE        0x00060011u   /* jcidImageNode                      */
#define JCID_TABLE        0x00060022u   /* jcidTableNode                      */
#define JCID_TABLE_ROW    0x00060023u   /* jcidTableRowNode                   */
#define JCID_TABLE_CELL   0x00060024u   /* jcidTableCellNode                  */
#define PRID_TABLE_ROWS   0x14001D57u   /* RowCount                           */
#define PRID_TABLE_COLS   0x14001D58u   /* ColumnCount                        */
#define PRID_TABLE_BORDERS 0x08001D5Eu  /* TableBordersVisible                */
#define PRID_TABLE_WIDTHS 0x1C001D66u   /* TableColumnWidths                  */
#define PRID_TABLE_LOCKED 0x1C001D7Du   /* TableColumnsLocked                 */
#define JCID_LIST         0x00060012u   /* jcidNumberListNode                 */
#define JCID_PICTURE_FILE 0x00080039u   /* jcidPictureContainer14             */
#define BODY_ALIGN_SELF   9u            /* the model's body outlines' LayoutAlignmentSelf */
#define TEXT_POINTS2      22u           /* 11 points, in half-points          */
#define LIST_MSAA_BULLET  1u            /* the model's first bullet           */

/* RgOutlineIndentDistance of the model's body outlines: 4 levels, 0.5 0 0.75
 * 0.75 (the model has three bytes of no meaning after the count; zeros here,
 * as the title's) */
static const uint8_t K_BODY_INDENTS_[20] = {
    0x04,0x00,0x00,0x00, 0x00,0x00,0x00,0x3F, 0x00,0x00,0x00,0x00, 0x00,0x00,0x40,0x3F, 0x00,0x00,0x40,0x3F };
static const $BYTES64(K_BODY_INDENTS, K_BODY_INDENTS_);

/* NumberListFormat of a bullet and of a number: the count of characters,
 * then the characters (16 bits each, little-endian) - as OneNote writes "•"
 * and "1." */
static const uint8_t K_LIST_BULLET_[4] = { 0x01,0x00, 0x22,0x20 };
static const $BYTES64(K_LIST_BULLET, K_LIST_BULLET_);
static const uint8_t K_LIST_NUMBER_[8] = { 0x03,0x00, 0xFD,0xFF, 0x00,0x00, 0x2E,0x00 };
static const $BYTES64(K_LIST_NUMBER, K_LIST_NUMBER_);

/* The paragraph styles, in the order of one_para.style (ONE_STYLE_*), as
 * OneNote writes them in every section of the model notebooks: the id, the
 * font, the size (half-points), the colour (a COLORREF, 0x00BBGGRR;
 * COLOUR_AUTO: automatic), italic, and whether the next paragraph is "p".
 * The names are descriptors of their own, as every string here. */
static const $DESCRIPTOR(k_sid_p, "p");
static const $DESCRIPTOR(k_sid_h1, "h1");
static const $DESCRIPTOR(k_sid_h2, "h2");
static const $DESCRIPTOR(k_sid_h3, "h3");
static const $DESCRIPTOR(k_sid_h4, "h4");
static const $DESCRIPTOR(k_sid_h5, "h5");
static const $DESCRIPTOR(k_sid_h6, "h6");
static const $DESCRIPTOR(k_sid_title, "PageTitle");
static const $DESCRIPTOR(k_sid_cite, "cite");
static const $DESCRIPTOR(k_sid_quote, "blockquote");
static const $DESCRIPTOR(k_sid_code, "code");
static const $DESCRIPTOR(k_font_calibri, "Calibri");
static const $DESCRIPTOR(k_font_light, "Calibri Light");
static const $DESCRIPTOR(k_font_consolas, "Consolas");
typedef struct {
    const struct dsc$descriptor *id;
    const struct dsc$descriptor *font;
    uint32_t    size2;
    uint32_t    colour;
    int         italic;
    int         next_p;
} wstyle;
static const wstyle K_STYLES_[ONE_STYLE_COUNT] = {
    { &k_sid_p,     &k_font_calibri,  22u, COLOUR_AUTO, 0, 0 },
    { &k_sid_h1,    &k_font_calibri,  32u, 0x00794E1Eu, 0, 1 },
    { &k_sid_h2,    &k_font_calibri,  28u, 0x00B5752Eu, 0, 1 },
    { &k_sid_h3,    &k_font_calibri,  24u, 0x00D59B5Bu, 0, 1 },
    { &k_sid_h4,    &k_font_calibri,  24u, 0x00D59B5Bu, 1, 1 },
    { &k_sid_h5,    &k_font_calibri,  22u, 0x00B5752Eu, 0, 1 },
    { &k_sid_h6,    &k_font_calibri,  22u, 0x00B5752Eu, 1, 1 },
    { &k_sid_title, &k_font_light,    40u, COLOUR_AUTO, 0, 0 },
    { &k_sid_cite,  &k_font_calibri,  18u, 0x00595959u, 0, 1 },
    { &k_sid_quote, &k_font_calibri,  22u, 0x00595959u, 1, 0 },
    { &k_sid_code,  &k_font_consolas, 22u, COLOUR_AUTO, 0, 0 },
};
static const $ARRAY(K_STYLES, K_STYLES_);

/* the numbers of the new parts under the request's GUID (the comment
 * above): the revision, the group, the manifests, the storage index; the
 * objects from CH_OBJ on. CH_BLOB and CH_BLOB2 numbered a picture's two
 * BLOBs up to 1.0.1540; a BLOB is named by its file's GUID now (w_image),
 * and the two numbers stay unused, so that the objects' numbers - and how
 * many objects a request holds, CH_CAP - stay what they were */
enum { CH_REV = 1, CH_GROUP, CH_RMAN, CH_CMAN, CH_SI, CH_BLOB, CH_BLOB2, CH_OBJ };
#define CH_CAP (256u - CH_OBJ)   /* objects of one request, at most          */
/* ... and of the parts of a second object space a change writes with the
 * first (nchange.also: a page's own metadata, where its level changes with
 * the section's list): past every object's number, which stays below 256 */
enum { CH_REV2 = 256, CH_GROUP2, CH_RMAN2, CH_CMAN2 };

/* what a change to a page's space is made of: the new objects (obj, nobj of
 * cap made, in the order they are numbered), the redeclared node's new
 * property set and how many objects it references, its new children (kids),
 * the files of a picture (blob, nblob) and the number the next object
 * takes. It holds descriptors, so it is a control block (dsc.h, "control
 * blocks"): made in one place, ch_begin, and checked where it is handed on. */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor_a obj; /* zone memory: nobj elements, as many as
                                  * spec_need counted (its count)            */
    size_t    nobj;              /* ... of which made so far                  */
    struct dsc64$descriptor pset;    /* the node's new set ...               */
    uint64_t  nref;              /* ... and how many objects it references    */
    struct dsc$descriptor_a kids;    /* zone memory: its new children
                                      * (one_xguid)                          */
    size_t    nkids;
    struct dsc64$descriptor pic, web; /* a picture's files: views of the
                                       * caller's (nblob: 1, pic; 2, both) */
    size_t    nblob;
    one_xguid pic_id, web_id;    /* ... their BLOBs' identities: each its
                                  * file's GUID, numbered 1 (w_image)        */
    uint32_t  next;              /* the number of the next new object         */
    /* who writes (an outline's change, "Who wrote a paragraph"): */
    struct dsc$descriptor_a old;     /* zone memory: per paragraph of the
                                      * spec, what its element held (olde,
                                      * ch_who); empty for other changes     */
    struct dsc64$descriptor name;    /* the user's name (a view of the
                                      * caller's; empty: not known)          */
    one_xguid author;            /* the author object of that name ...       */
    int       has_author;        /* ... found on the page (ch_who) or made
                                  * (ch_outline): its identity is set         */
    struct dsc$descriptor_a also;    /* zone memory: nobj elements - objects
                                      * of a second object space, declared
                                      * anew in a revision of that space
                                      * (w->sp, element 1: ch_also), written
                                      * in the same request; empty for a
                                      * change of one space                  */
    size_t    nalso;
    struct dsc$descriptor_a tags;    /* zone memory: per definition of a note
                                      * tag the spec names, its object on the
                                      * page (wtag) - found there (ch_who) or
                                      * made (ch_outline)                    */
} nchange;
#define nchange_BID BLK$K_NCHANGE

/* A definition of a note tag on the page: its object, where there is one
 * (found) */
typedef struct {
    uint32_t  found;
    one_xguid key;
} wtag;

/* What a paragraph's element held, as the section has it (ch_who): when it
 * was made and last changed (Time32, as LastModifiedTime holds it), by whom
 * (the author objects it references) - each where it was there. Plain
 * numbers and identities, no descriptor. */
typedef struct {
    uint32_t  found;             /* the element was found in the page's space */
    uint32_t  has_created, has_modified, has_first, has_last;
    uint32_t  created, modified;
    one_xguid first, last;       /* AuthorOriginal, AuthorMostRecent          */
} olde;

/* ch_who's reading of the page's space, handed to the reader's sink: what
 * is sought - the elements the spec's paragraphs name, an author object of
 * the user's name - and what was found, and the state of the walk through
 * one object's property set. It holds descriptors, so it is a control
 * block (dsc.h, "control blocks"): made in ch_who, checked in each callback
 * it is handed to. */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    onestore  st;                /* a view of the answer: the property sets   */
    one_xguid space;             /* the page's object space                   */
    int       in_space;          /* the objects handed on now are its         */
    const one_outline_spec *spec;    /* whose paragraphs' elements are sought */
    struct dsc$descriptor_a old;     /* olde per paragraph (the change's)     */
    struct dsc$descriptor name;      /* the name sought, as Author holds it:
                                      * UTF-16LE and its null; empty: none   */
    one_xguid author;            /* an author object of that name ...        */
    int       has_author;        /* ... where the space has one               */
    const one_pkg_object *obj;   /* the object whose set is walked ...        */
    size_t    ri;                /* ... the references taken so far           */
    olde      cur;               /* ... what it holds of an element           */
    int       named;             /* ... an author object of the name sought   */
    struct dsc$descriptor_a tags;    /* wtag per definition the spec names (the
                                      * change's)                            */
    uint32_t  shape, highlight;  /* ... a tag's definition: its shape and     */
    struct dsc64$descriptor label;   /* colour, its label with its null (a view
                                      * of the answer)                       */
} chwho;
#define chwho_BID BLK$K_CHWHO

/*
* Function: f32_bits
*
* Description: The bits of the IEEE 754 single-precision number f, as a
*              property's four bytes hold them (little-endian, put_le): taken
*              from its memory byte for byte (mem_move), not by a cast of
*              pointers.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       f          float     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (a new outline through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t f32_bits(float f)
{
    uint32_t bits = 0;
    mem_move(&bits, &f, sizeof bits);
    return bits;
}

/*
* Function: t32_of
*
* Description: The Time32 of the FILETIME ft - seconds since 1980-01-01 UTC, as
*              LastModifiedTime and CreationTimeStamp hold it ([MS-ONE] 2.3.1)
*              -; 0 for a time before 1980 or after 2116, which a Time32 cannot
*              hold.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ft         uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t t32_of(uint64_t ft)
{
    uint64_t secs = ft / FT_PER_SECOND;
    return secs > FT_TO_1980 && secs - FT_TO_1980 < 0xFFFFFFFFull ? (uint32_t) (secs - FT_TO_1980) : 0u;
}

/*
* Function: who_prop
*
* Description: One property of the object whose set ch_who walks (the walk's
*              callback, one_propset_walk): its references counted, as the walk
*              reports them in the order of the object's OIDs - one for an
*              ObjectID, the count of an array -, so that the i-th is the i-th
*              of the object's references ([MS-ONESTORE] 2.6.1); of an element
*              the two authors it references and its two times taken into
*              c->cur; of an author object whether its name is the one sought
*              (c->named); of a tag's definition its shape, colour and label.
*              Always 1: the walk goes on.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       prid       uint32_t            -               IN
*       type       uint8_t             -               IN
*       data       dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       user       void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the properties of an old element or an author object)
*   2026-12-22  Bruli       Claude       A note tag's definition
*
* Copyright: (C) Bruli, 2026
*
*/
static int who_prop(uint32_t prid, uint8_t type, const struct dsc64$descriptor *data, size_t at, void *user)
{
    DSC64_IN(data);
    chwho *c = (chwho *) user;
    BLK_IN(c, chwho);
    /* a property inside another counts its references the same way */
    unsigned int t = type & ~ONE_PT_NESTED;
    size_t nrefs = arr_count(&c->obj->refs);
    uint64_t len = data->dsc64$q_length;
    struct dsc64$descriptor sought;
    one_xguid ref;
    (void) at;
    if (t == ONE_PT_OBJECTID) {
        /* the reference this property makes is the next of the object's */
        if (c->ri < nrefs && (prid == PRID_AUTHOR_FIRST || prid == PRID_AUTHOR_LAST)) {
            arr_get(&ref, sizeof ref, &c->obj->refs, c->ri);
            if (prid == PRID_AUTHOR_FIRST) {
                mem_move(&c->cur.first, &ref, sizeof ref);
                c->cur.has_first = 1;
            } else {
                mem_move(&c->cur.last, &ref, sizeof ref);
                c->cur.has_last = 1;
            }
        }
        c->ri++;
    } else if (t == ONE_PT_ARRAY_OID) {
        c->ri += len >= 4u ? rd_le32(data, 0) : 0u;
    } else if (t == ONE_PT_4BYTES && len == 4u && prid == PRID_CREATION_TIME) {
        c->cur.created = rd_le32(data, 0);
        c->cur.has_created = 1;
    } else if (t == ONE_PT_4BYTES && len == 4u && prid == PRID_LAST_MODIFIED) {
        c->cur.modified = rd_le32(data, 0);
        c->cur.has_modified = 1;
    } else if (t == ONE_PT_LEN_DATA && prid == PRID_AUTHOR) {
        dsc64_of(&sought, &c->name);
        c->named = dsc64_eq(data, &sought);
    } else if (t == ONE_PT_2BYTES && len == 2u && prid == PRID_TAG_SHAPE) {
        c->shape = rd_le16(data, 0);
    } else if (t == ONE_PT_4BYTES && len == 4u && prid == PRID_TAG_HIGH) {
        c->highlight = rd_le32(data, 0);
    } else if (t == ONE_PT_LEN_DATA && prid == PRID_TAG_LABEL) {
        dsc64_part(&c->label, data, 0, len);
    }
    return 1;
}

/*
* Function: who_space
*
* Description: The reader's call for each object space (one_pkg_sink.space):
*              whether the objects that follow are the page's. 1: go on.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (which object space the reader is in)
*
* Copyright: (C) Bruli, 2026
*
*/
static int who_space(void *user, const one_xguid *osid)
{
    chwho *c = (chwho *) user;
    BLK_IN(c, chwho);
    c->in_space = xeq(osid, &c->space);
    return 1;
}

/*
* Function: who_tag
*
* Description: The definition of a note tag obj on the page compared with those
*              the spec names (one_tagdef), for ch_who: one named by its
*              identity is there then; one named by what it is - label, shape
*              and colour - is this one where they are the same, and the first
*              such one is taken: a page keeps one definition for all its
*              paragraphs with a tag, not one for each time it was given. A
*              colour with a high byte is none ("automatic").
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          chwho *           -               IN/OUT
*       obj        one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid chwho or obj is not a valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static void who_tag(chwho *c, const one_pkg_object *obj)
{
    BLK_IN(c, chwho);
    BLK_IN(obj, one_pkg_object);
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor want, have;
    one_tagdef d;
    wtag g;
    uint64_t len;
    size_t i;
    int same;
    c->obj = obj;
    c->ri = 0;
    c->shape = 0;
    c->highlight = ONE_FMT_COLOUR_NONE;
    dsc64_init(&c->label);
    if (one_propset_walk(&c->st, obj->pset, who_prop, c, &why)) {
        if (c->highlight > 0x00FFFFFFu) c->highlight = ONE_FMT_COLOUR_NONE;
        /* the label without the null it ends with */
        len = c->label.dsc64$pq_pointer ? c->label.dsc64$q_length : 0;
        if (len >= 2u && !(len & 1u) && rd_le16(&c->label, len - 2u) == 0u) len -= 2u;
        for (i = 0; i < arr_count(&c->tags); i++) {
            arr_get(&d, sizeof d, &c->spec->tagdefs, i);
            arr_get(&g, sizeof g, &c->tags, i);
            if (d.known) {
                same = xeq(&d.key, &obj->key);
            } else {
                same = !g.found && d.shape == c->shape && d.highlight == c->highlight && d.label_len == len;
                if (same) {
                    dsc64_part(&want, &c->spec->text, d.label_at, d.label_len);
                    dsc64_part(&have, &c->label, 0, len);
                    same = dsc64_eq(&want, &have);
                }
            }
            if (same) {
                g.found = 1;
                mem_move(&g.key, &obj->key, sizeof g.key);
                arr_put(&c->tags, i, &g, sizeof g);
            }
        }
    }
}

/*
* Function: who_object
*
* Description: The reader's call for each object (one_pkg_sink.object): of the
*              page's space, an element that one of the spec's paragraphs names
*              (one_para.element) has its set walked (who_prop) and what it
*              holds kept for every paragraph that names it (the two halves of
*              a paragraph split on the page) - a later declaration of it,
*              which the reader hands on after the earlier ones, in its place;
*              an author object has its name compared with the user's, and the
*              first of that name is the one the change references. An element
*              whose references do not add up to those its set counts - the
*              reader leaves null references out - keeps its times but not its
*              authors, which could not be told apart. A note tag's definition
*              is compared with those the spec names (who_tag). 1: go on.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       obj        one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if obj is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (an old element's authors and times, the user's author object)
*   2026-12-22  Bruli       Claude       A note tag's definition (who_tag)
*
* Copyright: (C) Bruli, 2026
*
*/
static int who_object(void *user, const one_pkg_object *obj)
{
    BLK_IN(obj, one_pkg_object);
    chwho *c = (chwho *) user;
    BLK_IN(c, chwho);
    const struct dsc$descriptor *why = NULL;
    size_t i, hits = 0;
    one_para p;
    /* every paragraph that names the element takes what it holds: a
     * paragraph split in two on the page names it twice (the browser copies
     * the paragraph's attributes, its identity among them, to the new half),
     * and the kept half must not lose its authors to the changed one */
    if (c->in_space && obj->jcid == JCID_OUTLINE_ELEMENT) {
        for (i = 0; i < arr_count(&c->spec->paras); i++) {
            arr_get(&p, sizeof p, &c->spec->paras, i);
            if (xeq(&p.element, &obj->key)) hits++;
        }
    }
    if (hits) {
        mem_fill(&c->cur, 0, sizeof c->cur);
        c->obj = obj;
        c->ri = 0;
        if (one_propset_walk(&c->st, obj->pset, who_prop, c, &why)) {
            if (c->ri != arr_count(&obj->refs)) {
                c->cur.has_first = 0;
                c->cur.has_last = 0;
            }
            c->cur.found = 1;
            for (i = 0; i < arr_count(&c->spec->paras); i++) {
                arr_get(&p, sizeof p, &c->spec->paras, i);
                if (xeq(&p.element, &obj->key)) arr_put(&c->old, i, &c->cur, sizeof c->cur);
            }
        }
    } else if (c->in_space && obj->jcid == JCID_AUTHOR && c->name.dsc$w_length && !c->has_author) {
        c->obj = obj;
        c->ri = 0;
        c->named = 0;
        if (one_propset_walk(&c->st, obj->pset, who_prop, c, &why) && c->named) {
            mem_move(&c->author, &obj->key, sizeof c->author);
            c->has_author = 1;
        }
    } else if (c->in_space && obj->jcid == JCID_TAG_DEF && arr_count(&c->tags)) {
        who_tag(c, obj);
    }
    return 1;
}

/*
* Function: ch_who
*
* Description: Who wrote the paragraphs a change keeps or changes, and who the
*              user is on the page ("Who wrote a paragraph" says why): the
*              answer file read once more, through the reader (as the model is
*              read), and of the page's object space space each element the
*              spec's paragraphs name - what it held, into ch->old, one olde
*              per paragraph - and an author object whose name is name
*              (UTF-16LE, empty: not known), into ch->author where there is
*              one; and of the definitions of note tags the spec names which
*              the page has, into ch->tags, one wtag per definition. ch->name
*              gets name; ch_outline writes from all this. A paragraph whose
*              element is not found counts as new. 1, or 0 with the reason in w
*              (no memory, an answer that cannot be read, a definition named by
*              its identity that the page has not).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       file       dsc64$descriptor *  const           IN
*       space      one_xguid *         const           IN
*       spec       one_outline_spec *  const           IN
*       name       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file or name
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw, ch is not a valid nchange or spec is not a valid
*               one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who wrote the paragraphs a change rewrites)
*   2026-12-22  Bruli       Claude       The definitions of note tags the page has
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_who(pkw *w, nchange *ch, const struct dsc64$descriptor *file, const one_xguid *space,
                  const one_outline_spec *spec, const struct dsc64$descriptor *name)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    DSC64_IN(file);
    BLK_IN(spec, one_outline_spec);
    DSC64_IN(name);
    static const uint8_t k_nul[2] = { 0, 0 };
    unsigned int zone = w->p.zone;
    uint8_t sought_[ONE_AUTHOR_MAX + 2u];
    struct dsc$descriptor sought, chars, nul;
    const struct dsc$descriptor *why = NULL;
    one_pkg_sink sink = { who_space, who_object, NULL };
    chwho *c;
    one_tagdef d;
    wtag g;
    size_t i, ntag = arr_count(&spec->tagdefs);
    int ok, gone = 0;

    dsc64_part(&ch->name, name, 0, name->dsc64$q_length);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&ch->old, sizeof(olde), arr_count(&spec->paras), zone)) ||
        (ntag && !$VMS_STATUS_SUCCESS(arr_get1(&ch->tags, sizeof(wtag), ntag, zone)))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    c = (chwho *) zalloc(zone, sizeof(chwho));
    if (!c) { W_FAIL(w, ONE_E_NOMEM, "out of memory"); return 0; }
    mem_fill(c, 0, sizeof(chwho));
    blk_init(&c->blk, chwho_BID, sizeof *c);
    onestore_view(&c->st, file);
    mem_move(&c->space, space, sizeof c->space);
    c->spec = spec;
    mem_move(&c->old, &ch->old, sizeof c->old);
    mem_move(&c->tags, &ch->tags, sizeof c->tags);
    dsc64_init(&c->label);
    /* the name as Author holds it: the characters and their null (the
     * caller refused a name longer than ONE_AUTHOR_MAX) */
    dsc_view(&sought, sought_, 0);
    if (name->dsc64$q_length) {
        dsc_view(&nul, k_nul, sizeof k_nul);
        dsc_view(&sought, sought_, sizeof sought_);
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&chars, name, 0, name->dsc64$q_length)) && dsc_put(&sought, 0, &chars) &&
             dsc_put(&sought, chars.dsc$w_length, &nul);
        PROGRAM_ERROR_IF(!ok, "ch_who: a name the caller let through does not fit");
        dsc_view(&sought, sought_, (size_t) name->dsc64$q_length + 2u);
    }
    mem_move(&c->name, &sought, sizeof c->name);
    ok = one_pkg_read_cobalt(zone, file, &sink, c, (one_pkg_stats *) 0, &why);
    if (ok && c->has_author) {
        mem_move(&ch->author, &c->author, sizeof ch->author);
        ch->has_author = 1;
    }
    /* no block any more, before its memory goes back (dsc.h) */
    mem_fill(&c->blk, 0, sizeof c->blk);
    zfree(zone, c);
    if (!ok) W_FAIL(w, ONE_E_CORRUPT, "cobalt: the page's paragraphs cannot be read for their authors");
    /* a tag of the page's named by its identity must be there still */
    for (i = 0; ok && !gone && i < ntag; i++) {
        arr_get(&d, sizeof d, &spec->tagdefs, i);
        arr_get(&g, sizeof g, &ch->tags, i);
        gone = d.known && !g.found;
    }
    if (gone) W_FAIL(w, ONE_E_GONE, "a note tag's definition is not on the page any more");
    return ok && !gone;
}

/*
* Function: ch_new
*
* Description: The next new object of the change ch, emptied, with the JCID
*              jcid and the next number under the request's GUID as its
*              identity. The caller counted what it needs (spec_need) and
*              refused a change that needs more than one request numbers, so
*              one more object than ch has room for is a program error: it
*              stops the process with a report (PROGRAM_ERROR_IF), it is not
*              handled (README, coding standard 20).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       w          pkw *      const           IN
*       ch         nchange *  -               IN/OUT
*       jcid       uint32_t   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       More objects than counted is a program error (PROGRAM_ERROR_IF), not a refusal
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static nobj *ch_new(const pkw *w, nchange *ch, uint32_t jcid)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    nobj *m;
    PROGRAM_ERROR_IF(ch->nobj >= arr_count(&ch->obj) || ch->next > 255u,
                     "a change makes more objects than spec_need counted");
    m = nobj_at(&ch->obj, ch->nobj++);
    mem_fill(m, 0, sizeof *m);
    m->jcid = jcid;
    xg_of(w, &m->key, ch->next++);
    return m;
}

/*
* Function: nset_raw
*
* Description: A property of o of type 0x7 (a length, then the bytes) whose
*              bytes are those of value, without a terminator: a list's format,
*              a file's extension, a run index.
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
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_raw(nobj *o, uint32_t prid, const struct dsc$descriptor *value)
{
    DSC_IN(value);
    static const $DESCRIPTOR(k_none, "");
    struct dsc$descriptor data;
    size_t at;
    /* as nset_text: the ID with no bytes of its own, then the length and
     * the bytes, each store checked against the values' field */
    nset_add(o, prid, &k_none);
    at = o->ndata;
    dsc_view(&data, o->data, sizeof o->data);
    if (o->full || !nset_le(&data, &at, (uint64_t) value->dsc$w_length, 4) || !dsc_put(&data, at, value)) o->full = 1;
    else o->ndata = at + value->dsc$w_length;
}

/*
* Function: w_style_object
*
* Description: The paragraph style object of style k (K_STYLES; the comment
*              "changes to a page" says what it holds), as a new object of ch.
*              Its identity in *key.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        const           IN
*       ch         nchange *    -               IN/OUT
*       k          uint32_t     -               IN
*       key        one_xguid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (styles of paragraphs through cobalt)
*   2026-12-18  Bruli       Claude       Cannot fail any more: a full change is a program error (ch_new)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_style_object(const pkw *w, nchange *ch, uint32_t k, one_xguid *key)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    wstyle st;
    nobj *m = ch_new(w, ch, JCID_PARA_STYLE);
    arr_get(&st, sizeof st, &K_STYLES, k);
    if (st.next_p) nset_ascii(m, PRID_NEXT_STYLE, &k_sid_p);
    nset_ascii(m, PRID_STYLE_ID, st.id);
    nset_bool(m, PRID_BOLD, 0);
    nset_bool(m, PRID_ITALIC, st.italic);
    nset_bool(m, PRID_UNDERLINE, 0);
    nset_u32(m, PRID_FONT_COLOUR, st.colour);
    nset_u32(m, PRID_SPACE_BEFORE, 0u);
    nset_u32(m, PRID_SPACE_AFTER, 0u);
    nset_u32(m, PRID_LINE_SPACING, 0u);
    nset_bool(m, PRID_STRIKE, 0);
    nset_u32(m, PRID_HIGHLIGHT, COLOUR_AUTO);
    nset_bool(m, PRID_SUBSCRIPT, 0);
    nset_bool(m, PRID_SUPERSCRIPT, 0);
    nset_ascii(m, PRID_FONT, st.font);
    nset_small(m, PRID_FONT_SIZE, st.size2);
    mem_move(key, &m->key, sizeof *key);
}

/*
* Function: fmt_font
*
* Description: The font's name of f, as a view of its field: up to its first
*              zero (the field is padded with zeros; spec_check makes sure the
*              name before them is printable ASCII). Empty: the style's font.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  -               OUT
*       f          one_fmt *         const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fmt_font(struct dsc$descriptor *name, const one_fmt *f)
{
    struct dsc64$descriptor field;
    size_t n = 0;
    dsc64_view(&field, f->font, sizeof f->font);
    while (n < sizeof f->font && rd_u8(&field, n) != 0u) n++;
    dsc_view(name, f->font, n);
}

/*
* Function: fmt_plain
*
* Description: 1 if f gives a run no look of its own: no flag, no colour, no
*              highlight, no size, no font.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       f          one_fmt *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (formatting of runs through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int fmt_plain(const one_fmt *f)
{
    struct dsc$descriptor font;
    fmt_font(&font, f);
    return f->flags == 0 && f->colour == ONE_FMT_COLOUR_NONE && f->highlight == ONE_FMT_COLOUR_NONE &&
           f->size2 == 0 && font.dsc$w_length == 0;
}

/*
* Function: w_fmt_object
*
* Description: The run format object of f (jcidParagraphStyleObjectForText; the
*              comment "changes to a page" says what it holds), as a new object
*              of ch: each flag f sets as true - a link's as Hyperlink and
*              HyperlinkProtected, hidden text as Hidden -, its font, size,
*              colour and highlight where it gives them; for a plain format
*              bold, italic and underline false - a run of no look of its own
*              beside runs that have one. Its identity in *key.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        const           IN
*       ch         nchange *    -               IN/OUT
*       f          one_fmt *    const           IN
*       key        one_xguid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (formatting of runs through cobalt)
*   2026-12-18  Bruli       Claude       Cannot fail any more: a full change is a program error (ch_new)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A link's runs: Hyperlink, HyperlinkProtected; its field code Hidden
*   2026-12-21  Bruli       Claude       An address typed as text: a link that is not protected
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_fmt_object(const pkw *w, nchange *ch, const one_fmt *f, one_xguid *key)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    nobj *m = ch_new(w, ch, JCID_PARA_STYLE);
    struct dsc$descriptor font;
    if (fmt_plain(f)) {
        nset_bool(m, PRID_BOLD, 0);
        nset_bool(m, PRID_ITALIC, 0);
        nset_bool(m, PRID_UNDERLINE, 0);
    } else {
        if (f->flags & ONE_FMT_BOLD) nset_bool(m, PRID_BOLD, 1);
        if (f->flags & ONE_FMT_ITALIC) nset_bool(m, PRID_ITALIC, 1);
        if (f->flags & ONE_FMT_UNDERLINE) nset_bool(m, PRID_UNDERLINE, 1);
        if (f->flags & ONE_FMT_STRIKE) nset_bool(m, PRID_STRIKE, 1);
        if (f->flags & ONE_FMT_SUPER) nset_bool(m, PRID_SUPERSCRIPT, 1);
        if (f->flags & ONE_FMT_SUB) nset_bool(m, PRID_SUBSCRIPT, 1);
        /* a hyperlink as OneNote writes one (onepkg.h, ONE_FMT_LINK): its
         * field code hidden, it and the text it shows a link, protected; an
         * address typed as text a link that is not protected */
        if (f->flags & ONE_FMT_HIDDEN) nset_bool(m, PRID_HIDDEN, 1);
        if (f->flags & ONE_FMT_LINK) nset_bool(m, PRID_HYPERLINK, 1);
        if (f->flags & ONE_FMT_LINK) nset_bool(m, PRID_HYPERLINK_PROT, !(f->flags & ONE_FMT_ADDRESS));
        /* the name up to its first zero (spec_check made sure that it is
         * printable ASCII) */
        fmt_font(&font, f);
        if (font.dsc$w_length) nset_ascii(m, PRID_FONT, &font);
        if (f->size2) nset_small(m, PRID_FONT_SIZE, f->size2);
        if (f->colour != ONE_FMT_COLOUR_NONE) nset_u32(m, PRID_FONT_COLOUR, f->colour);
        if (f->highlight != ONE_FMT_COLOUR_NONE) nset_u32(m, PRID_HIGHLIGHT, f->highlight);
    }
    mem_move(key, &m->key, sizeof *key);
}

/*
* Function: w_list_object
*
* Description: The list item of kind (ONE_LIST_BULLET or ONE_LIST_NUMBER; the
*              comment "changes to a page" says what it holds), as a new object
*              of ch. Its identity in *key.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        const           IN
*       ch         nchange *    -               IN/OUT
*       kind       uint32_t     -               IN
*       key        one_xguid *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (lists through cobalt)
*   2026-12-18  Bruli       Claude       Cannot fail any more: a full change is a program error (ch_new)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_list_object(const pkw *w, nchange *ch, uint32_t kind, one_xguid *key)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    nobj *m = ch_new(w, ch, JCID_LIST);
    if (kind == ONE_LIST_BULLET) {
        /* a bullet: ListFont, never Font ([MS-ONE] 2.2.25: exactly one of
         * the two, and ListFont for a bullet) */
        nset_bytes(m, PRID_LIST_FORMAT, &K_LIST_BULLET);
        nset_ascii(m, PRID_LIST_FONT, &k_font_calibri);
        nset_small(m, PRID_LIST_MSAA, LIST_MSAA_BULLET);
        nset_small(m, PRID_FONT_SIZE, TEXT_POINTS2);
    } else {
        nset_bytes(m, PRID_LIST_FORMAT, &K_LIST_NUMBER);
        nset_ascii(m, PRID_FONT, &k_font_calibri);
        nset_small(m, PRID_FONT_SIZE, TEXT_POINTS2);
        nset_bool(m, PRID_BOLD, 0);
        nset_bool(m, PRID_ITALIC, 0);
    }
    mem_move(key, &m->key, sizeof *key);
}

/*
* Function: w_tag_object
*
* Description: The definition of a note tag d (one_tagdef, named by what it is)
*              as a new object of ch: as OneNote writes one - its version, its
*              number among the user's tags, its shape, what of it counts (a
*              label, a drawing where it has a shape, a colour where it has
*              one: [MS-ONE] NoteTagPropertyStatus), its label with its null
*              and, where it has one, its colour. Its identity in *key. The
*              label is a view of the spec's text.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               const           IN
*       ch         nchange *           -               IN/OUT
*       spec       one_outline_spec *  const           IN
*       d          one_tagdef *        const           IN
*       key        one_xguid *         -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw, ch is not a valid nchange or spec is not a valid
*               one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_tag_object(const pkw *w, nchange *ch, const one_outline_spec *spec, const one_tagdef *d, one_xguid *key)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    BLK_IN(spec, one_outline_spec);
    struct dsc64$descriptor label;
    nobj *m = ch_new(w, ch, JCID_TAG_DEF);
    nset_small(m, PRID_TAG_VERSION, 0u);
    nset_small(m, PRID_TAG_TYPE, d->type);
    nset_small(m, PRID_TAG_SHAPE, d->shape);
    nset_u32(m, PRID_TAG_PROPS, TAG_PROPS_LABEL | (d->shape ? TAG_PROPS_ICON : 0u) |
                                (d->highlight != ONE_FMT_COLOUR_NONE ? TAG_PROPS_HIGH : 0u));
    if (d->highlight != ONE_FMT_COLOUR_NONE) nset_u32(m, PRID_TAG_HIGH, d->highlight);
    dsc64_part(&label, &spec->text, d->label_at, d->label_len);
    nset_text(m, PRID_TAG_LABEL, &label);
    mem_move(key, &m->key, sizeof *key);
}

/*
* Function: nset_tags
*
* Description: The note tags of paragraph p of spec on its new text or table o
*              (NoteTagStates, [MS-ONESTORE] 2.6.9: their count, the ID each
*              set comes under, then a set each - the reference of the
*              definition, when it was put there, when it was done, whether it
*              is - as OneNote writes one): nothing where it has none. ch->tags
*              has each definition's object by now; t32 is the time of the
*              request, for a tag put there or done now. Each reference goes
*              among o's in this property's place, as nset_refs puts them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          nobj *              -               IN/OUT
*       ch         nchange *           const           IN
*       spec       one_outline_spec *  const           IN
*       p          one_para *          const           IN
*       t32        uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if ch is not a
*               valid nchange or spec is not a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nset_tags(nobj *o, const nchange *ch, const one_outline_spec *spec, const one_para *p, uint32_t t32)
{
    BLK_IN(ch, nchange);
    BLK_IN(spec, one_outline_spec);
    uint8_t sets_[8u + 28u * ONE_TAGS_MAX];
    struct dsc$descriptor room, d;
    struct dsc$descriptor_a refs;
    one_tag_ref g;
    wtag def;
    size_t at = 0;
    uint32_t i;
    int ok = 1;
    dsc_view(&room, sets_, sizeof sets_);
    ARR_OF(refs, o->refs);
    if (p->ntags) ok = nset_le(&room, &at, p->ntags, 4) && nset_le(&room, &at, PRID_TAG_STATE, 4);
    for (i = 0; ok && i < p->ntags; i++) {
        arr_get(&g, sizeof g, &spec->tags, p->tag_at + i);
        arr_get(&def, sizeof def, &ch->tags, g.def);
        PROGRAM_ERROR_IF(!def.found, "a note tag whose definition was not made");
        ok = o->nrefs < NSET_REFS && nset_le(&room, &at, 4u, 2) && nset_le(&room, &at, PRID_TAG_DEF, 4) &&
             nset_le(&room, &at, PRID_TAG_CREATED, 4) && nset_le(&room, &at, PRID_TAG_DONE_AT, 4) &&
             nset_le(&room, &at, PRID_TAG_STATUS, 4) && nset_le(&room, &at, g.created ? g.created : t32, 4) &&
             nset_le(&room, &at, !g.done ? 0u : g.completed ? g.completed : t32, 4) && nset_le(&room, &at, g.done, 2);
        if (ok) arr_put(&refs, o->nrefs++, &def.key, sizeof def.key);
    }
    /* what spec_check let through fits (ONE_TAGS_MAX) */
    if (!ok) {
        o->full = 1;
    } else if (p->ntags) {
        dsc_part(&d, &room, 0, at);
        nset_add(o, PRID_NOTE_TAGS, &d);
    }
}

/*
* Function: spec_tables
*
* Description: 1 if every new table of the outline spec keeps the rules of
*              one_para (onepkg.h): of 1 to ONE_TABLE_ROWS_MAX rows and 1 to
*              ONE_TABLE_COLS_MAX columns, its borders 0 or 1, no text, its
*              columns' widths inside the spec's widths, each from
*              ONE_TABLE_WIDTH_MIN to OL_WIDTH_MAX half-inches; followed at
*              once by the paragraphs of its cells - each naming it, in the
*              cell the paragraph before it is in or in the next one - until
*              every cell has had one; no table in a cell, and no cell's
*              paragraph anywhere else. A kept table is a paragraph as any
*              other. 0 otherwise.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-22  Bruli       Claude       A cell's paragraph of any level
*
* Copyright: (C) Bruli, 2026
*
*/
static int spec_tables(const one_outline_spec *spec)
{
    BLK_IN(spec, one_outline_spec);
    one_para p;
    float wv;
    size_t i, k, npara = arr_count(&spec->paras), nwidth = arr_count(&spec->widths), table = 0, ncells = 0;
    size_t started = 0;
    int ok = 1, open = 0;
    for (i = 0; ok && i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        if (p.in_table) {
            /* a cell's paragraph: of the table being read, in the cell the
             * one before it is in, or in the next one */
            ok = open && p.in_table == table + 1u && !p.rows && !p.cols &&
                 ((started && p.cell + 1u == started) || (p.cell == started && started < ncells));
            if (ok && p.cell == started) started++;
        } else {
            /* the table before, where there was one, had all its cells */
            ok = !open || started == ncells;
            open = p.rows != 0 || p.cols != 0;
            if (ok && open) {
                ok = !p.keep && p.rows >= 1u && p.rows <= ONE_TABLE_ROWS_MAX && p.cols >= 1u &&
                     p.cols <= ONE_TABLE_COLS_MAX && p.borders <= 1u && p.text_len == 0 && p.width_at <= nwidth &&
                     p.cols <= nwidth - p.width_at;
                for (k = 0; ok && k < p.cols; k++) {
                    arr_get(&wv, sizeof wv, &spec->widths, p.width_at + k);
                    ok = wv >= ONE_TABLE_WIDTH_MIN && wv <= OL_WIDTH_MAX;
                }
                table = i;
                ncells = (size_t) p.rows * p.cols;
                started = 0;
            }
        }
    }
    return ok && (!open || started == ncells);
}

/*
* Function: spec_tags
*
* Description: 1 if the note tags of the outline spec keep the rules of
*              one_para, one_tagdef and one_tag_ref (onepkg.h): at most
*              ONE_TAGDEFS_MAX definitions, each named by an identity or by a
*              label of an even number of bytes, 2 to ONE_TAG_LABEL_MAX, inside
*              the spec's text, a shape and a number of [MS-ONE]'s ranges and a
*              colour or none; each paragraph with at most ONE_TAGS_MAX of
*              them, inside the spec's tags, a new text or a new table; each
*              tag of a definition the spec has, done or not, and no definition
*              twice on one paragraph; and no definition that is on none: it
*              would be an object nothing refers to. 0 otherwise.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static int spec_tags(const one_outline_spec *spec)
{
    BLK_IN(spec, one_outline_spec);
    unsigned char used_[ONE_TAGDEFS_MAX], here_[ONE_TAGDEFS_MAX];
    struct dsc$descriptor_a used, here;
    one_para p;
    one_tagdef d;
    one_tag_ref g;
    uint64_t tlen = spec->text.dsc64$pq_pointer ? spec->text.dsc64$q_length : 0;
    size_t i, k, ndef = arr_count(&spec->tagdefs), ntag = arr_count(&spec->tags);
    int ok = ndef <= ONE_TAGDEFS_MAX;
    mem_fill(used_, 0, sizeof used_);
    ARR_OF(used, used_);
    ARR_OF(here, here_);
    for (i = 0; ok && i < ndef; i++) {
        arr_get(&d, sizeof d, &spec->tagdefs, i);
        ok = d.known == 1u || (d.known == 0u && d.label_len >= 2u && d.label_len <= ONE_TAG_LABEL_MAX &&
                               !(d.label_len & 1u) && d.label_at <= tlen && d.label_len <= tlen - d.label_at &&
                               d.shape <= ONE_TAG_SHAPE_MAX && d.type <= ONE_TAG_TYPE_MAX &&
                               (d.highlight == ONE_FMT_COLOUR_NONE || d.highlight <= 0x00FFFFFFu));
    }
    for (i = 0; ok && i < arr_count(&spec->paras); i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        ok = !p.ntags ||
             (p.ntags <= ONE_TAGS_MAX && !p.keep && !p.pic && p.tag_at <= ntag && p.ntags <= ntag - p.tag_at);
        mem_fill(here_, 0, sizeof here_);
        for (k = 0; ok && k < p.ntags; k++) {
            arr_get(&g, sizeof g, &spec->tags, p.tag_at + k);
            ok = g.def < ndef && g.done <= 1u && !arr_u8(&here, g.def);
            if (ok) {
                arr_set_u8(&here, g.def, 1u);
                arr_set_u8(&used, g.def, 1u);
            }
        }
    }
    for (i = 0; ok && i < ndef; i++) ok = arr_u8(&used, i) != 0;
    return ok;
}

/*
* Function: link_text
*
* Description: 1 if f is the format of a part of a hyperlink with a field code
*              - the field code or the text the link shows -, not of an address
*              typed as text (onepkg.h, ONE_FMT_LINK), else 0.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       f          one_fmt *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (addresses typed as text)
*
* Copyright: (C) Bruli, 2026
*
*/
static int link_text(const one_fmt *f)
{
    return (f->flags & (ONE_FMT_LINK | ONE_FMT_ADDRESS)) == ONE_FMT_LINK;
}

/*
* Function: spec_link_ok
*
* Description: 1 if run k of paragraph p of spec, which begins at the UTF-16
*              code unit start of the paragraph's text, is no part of a
*              hyperlink or a part as OneNote writes one (onepkg.h,
*              ONE_FMT_LINK): a field code - a run of hidden text that begins
*              with U+FDDF and HYPERLINK and a space, followed by a run of link
*              text -, link text after a field code or after link text, or an
*              address typed as text - else 0. The run's format is known to be
*              one of the spec's (spec_check checked it before).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*       p          one_para *          const           IN
*       k          uint32_t            -               IN
*       start      uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (hyperlinks)
*   2026-12-21  Bruli       Claude       Link text only after its field code; an address typed as text
*
* Copyright: (C) Bruli, 2026
*
*/
static int spec_link_ok(const one_outline_spec *spec, const one_para *p, uint32_t k, uint64_t start)
{
    BLK_IN(spec, one_outline_spec);
    /* the field code's first eleven code units: U+FDDF, the name, a space */
    static const $DESCRIPTOR(k_name, "HYPERLINK ");
    one_run r, next;
    one_fmt f, g;
    uint64_t at = p->text_at + 2u * start;
    unsigned i;
    int ok = 1;
    arr_get(&r, sizeof r, &spec->runs, p->run_at + k);
    arr_get(&f, sizeof f, &spec->fmts, r.fmt);
    if (f.flags & ONE_FMT_HIDDEN) {
        /* the code units read through the text's descriptor (rd_le16); a
         * run shorter than the field's head is none */
        ok = (uint64_t) r.end >= start + 1u + k_name.dsc$w_length && rd_le16(&spec->text, at) == 0xFDDFu;
        for (i = 0; ok && i < k_name.dsc$w_length; i++)
            ok = rd_le16(&spec->text, at + 2u + 2u * i) == ch_at(&k_name, i);
        /* the text it is the field code of: the next run, a link not hidden */
        ok = ok && k + 1u < p->nruns;
        if (ok) {
            arr_get(&next, sizeof next, &spec->runs, p->run_at + k + 1u);
            ok = next.fmt < arr_count(&spec->fmts);
        }
        if (ok) {
            arr_get(&g, sizeof g, &spec->fmts, next.fmt);
            ok = link_text(&g) && !(g.flags & ONE_FMT_HIDDEN);
        }
    } else if (link_text(&f)) {
        /* the run before it, checked already: its field code, or link text
         * of the same link */
        ok = k > 0;
        if (ok) {
            arr_get(&next, sizeof next, &spec->runs, p->run_at + k - 1u);
            arr_get(&g, sizeof g, &spec->fmts, next.fmt);
            ok = link_text(&g);
        }
    }
    return ok;
}

/*
* Function: spec_check
*
* Description: 1 if the outline spec keeps the rules one_pkg_put_outline names
*              (onepkg.h): at least one paragraph and at most OL_PARAS_MAX;
*              each of a level from 1 to ONE_LEVEL_MAX, of a known style and
*              list, aligned and given room around its lines only where it is a
*              new text, each such length a length (ONE_SPACE_MAX_BITS); a
*              paragraph not kept with its text inside the spec's text, of an
*              even number of bytes, at most OL_TEXT_MAX, and its runs inside
*              the spec's runs
*              - at most OL_RUNS_MAX, none for an empty paragraph, else ending
*              in ascending order at the text's end, each naming one of the
*              spec's formats; each format with its known flags only, a size
*              from 2 to 400 half-points or none, a font's name of printable
*              ASCII padded with zeros; at most OL_FMTS_MAX formats; each new
*              table as spec_tables says; at most one new picture, of sizes
*              from PIC_SIZE_MIN to PIC_SIZE_MAX and no text, and the spec's
*              file a PNG or JPEG where there is one - none where there is not.
*              0 otherwise, with the reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A cell's paragraph steps from its cell's; new tables checked (spec_tables)
*   2026-12-21  Bruli       Claude       A new picture: one at most, its sizes, the spec's file
*   2026-12-21  Bruli       Claude       Hidden text only as a link's field code, a link's text after it
*   2026-12-21  Bruli       Claude       An address typed as text (ONE_FMT_ADDRESS)
*   2026-12-22  Bruli       Claude       A paragraph's alignment
*   2026-12-22  Bruli       Claude       Note tags (spec_tags)
*   2026-12-22  Bruli       Claude       A paragraph several levels below the one before it
*   2026-12-22  Bruli       Claude       The room around a new text's lines: of a text only, each a length
*
* Copyright: (C) Bruli, 2026
*
*/
static int spec_check(const one_outline_spec *spec, const struct dsc$descriptor **why)
{
    BLK_IN(spec, one_outline_spec);
    ARR_IN(&spec->widths);
    DSC64_IN_OPT(&spec->pic);
    DSC64_IN_OPT(&spec->web);
    DSC_IN(&spec->ext);
    static const $DESCRIPTOR(k_png, ".png");
    static const $DESCRIPTOR(k_jpg, ".jpg");
    uint32_t npic = 0;
    ARR_IN(&spec->paras);
    ARR_IN(&spec->runs);
    ARR_IN(&spec->fmts);
    ARR_IN(&spec->tagdefs);
    ARR_IN(&spec->tags);
    struct dsc$descriptor font;
    struct dsc64$descriptor field;
    one_fmt f;
    one_para p;
    one_run r;
    uint64_t tlen = spec->text.dsc64$pq_pointer ? spec->text.dsc64$q_length : 0;
    size_t i, k, j, npara = arr_count(&spec->paras), nrun = arr_count(&spec->runs), nfmt = arr_count(&spec->fmts);
    int ok = npara >= 1u && npara <= OL_PARAS_MAX && nfmt <= OL_FMTS_MAX;

    if (!ok) { ONE_WHY(why, "no paragraphs, more than 200, or more than 48 formats"); return 0; }
    for (k = 0; ok && k < nfmt; k++) {
        arr_get(&f, sizeof f, &spec->fmts, k);
        /* hidden text only as a link's field code, and an address typed as
         * text a link that is not one (onepkg.h, ONE_FMT_LINK) */
        ok = (f.flags & ~ONE_FMT_ALL) == 0 && (f.size2 == 0 || (f.size2 >= 2u && f.size2 <= 400u)) &&
             (!(f.flags & (ONE_FMT_HIDDEN | ONE_FMT_ADDRESS)) || (f.flags & ONE_FMT_LINK)) &&
             (f.flags & (ONE_FMT_HIDDEN | ONE_FMT_ADDRESS)) != (ONE_FMT_HIDDEN | ONE_FMT_ADDRESS);
        /* the name: printable ASCII up to its first zero (fmt_font), then
         * zeros to the end of the field */
        fmt_font(&font, &f);
        dsc64_view(&field, f.font, sizeof f.font);
        for (j = 0; ok && j < font.dsc$w_length; j++) ok = ch_at(&font, j) >= 0x20u && ch_at(&font, j) < 0x7Fu;
        for (j = font.dsc$w_length; ok && j < sizeof f.font; j++) ok = rd_u8(&field, j) == 0u;
    }
    if (!ok) {
        ONE_WHY(why, "a format with an unknown flag, a size out of range, or a font name that is not ASCII");
        return 0;
    }
    for (i = 0; ok && i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        ok = p.level >= 1u && p.level <= ONE_LEVEL_MAX &&
             p.style < ONE_STYLE_COUNT && p.list <= ONE_LIST_NUMBER && p.keep <= 1u && p.pic <= 1u &&
             (p.align == ONE_ALIGN_LEFT || (p.align <= ONE_ALIGN_RIGHT && !p.keep && !p.rows && !p.pic));
        /* room around its lines: a new text's, each given length a length */
        ok = ok && p.has_space < (1u << ONE_SPACE_COUNT) && (!p.has_space || (!p.keep && !p.rows && !p.pic)) &&
             (!(p.has_space & (1u << ONE_SPACE_BEFORE)) || p.space_before <= ONE_SPACE_MAX_BITS) &&
             (!(p.has_space & (1u << ONE_SPACE_AFTER)) || p.space_after <= ONE_SPACE_MAX_BITS) &&
             (!(p.has_space & (1u << ONE_SPACE_LINE)) || p.space_line <= ONE_SPACE_MAX_BITS);
        /* a new picture: no text, no table, its sizes in bounds (a NaN fails
         * every test) */
        ok = ok && (!p.pic || (!p.keep && !p.rows && !p.cols && p.text_len == 0 && p.nruns == 0 &&
                               p.pic_w >= PIC_SIZE_MIN && p.pic_w <= PIC_SIZE_MAX && p.pic_h >= PIC_SIZE_MIN &&
                               p.pic_h <= PIC_SIZE_MAX && p.nat_w >= PIC_SIZE_MIN && p.nat_w <= PIC_SIZE_MAX &&
                               p.nat_h >= PIC_SIZE_MIN && p.nat_h <= PIC_SIZE_MAX));
        npic += p.pic;
        if (ok && !p.keep) {
            uint64_t units = p.text_len / 2u, last = 0;
            ok = !(p.text_len & 1u) && p.text_len <= OL_TEXT_MAX && p.text_at <= tlen &&
                 p.text_len <= tlen - p.text_at && p.nruns <= OL_RUNS_MAX && p.run_at <= nrun &&
                 p.nruns <= nrun - p.run_at && (units == 0 ? p.nruns == 0 : p.nruns >= 1u);
            for (k = 0; ok && k < p.nruns; k++) {
                arr_get(&r, sizeof r, &spec->runs, p.run_at + k);
                ok = r.fmt < nfmt && (uint64_t) r.end > last && (uint64_t) r.end <= units &&
                     spec_link_ok(spec, &p, k, last);
                last = r.end;
            }
            ok = ok && last == units;
        }
    }
    if (!ok) {
        ONE_WHY(why, "a paragraph of a wrong level, style, list or alignment, or whose text, runs or links do not "
                     "add up");
        return 0;
    }
    if (!spec_tags(spec)) {
        ONE_WHY(why, "a note tag of a wrong label, shape or number, on a paragraph kept, or whose definition is not "
                     "named");
        return 0;
    }
    if (!spec_tables(spec)) {
        ONE_WHY(why, "a table of a wrong size or column width, or whose cells' paragraphs do not follow it in order");
        return 0;
    }
    /* the picture: one paragraph has it, and it is a PNG or a JPEG - or
     * none has one, and there is none */
    if (npic > 1u || (npic && !(spec->pic.dsc64$pq_pointer && spec->pic.dsc64$q_length &&
                                (str$compare_eql(&spec->ext, &k_png) == 0 || str$compare_eql(&spec->ext, &k_jpg) == 0))) ||
        (!npic && spec->pic.dsc64$pq_pointer && spec->pic.dsc64$q_length)) {
        ONE_WHY(why, "more than one new picture, or no file for it, or one that is neither PNG nor JPEG");
        return 0;
    }
    return 1;
}

/*
* Function: spec_parent
*
* Description: The parent of paragraph i of spec in the outline's tree: the
*              last paragraph before it of a lower level - in the outline or,
*              for a cell's paragraph, in its cell -, as its place in the
*              spec's; the number of paragraphs for one that is the outline's
*              own child, and one more than that for one that is its cell's
*              (ch_table finds them by it).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*       i          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New: out of ch_outline (levels that step more than one)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t spec_parent(const one_outline_spec *spec, size_t i)
{
    BLK_IN(spec, one_outline_spec);
    one_para p, q;
    size_t j = i, npara = arr_count(&spec->paras), parent;
    int found = 0, here = 1;
    arr_get(&p, sizeof p, &spec->paras, i);
    while (here && !found && j > 0) {
        j--;
        arr_get(&q, sizeof q, &spec->paras, j);
        if (q.in_table == p.in_table && q.cell == p.cell) found = q.level < p.level;
        else here = !p.in_table;    /* the cell began after q; an outline's go on past a table's */
    }
    parent = p.in_table ? npara + 1u : npara;
    return found ? j : parent;
}

/*
* Function: spec_formatted
*
* Description: 1 if paragraph p of spec needs its runs written - more than one
*              run, or one with a look of its own (fmt_plain) - so that its
*              text gets TextRunFormatting; 0 for a paragraph whose text has
*              its style's look throughout, or that is kept.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*       p          one_para *          const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (formatting of runs through cobalt)
*   2026-12-18  Bruli       Claude       One return (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int spec_formatted(const one_outline_spec *spec, const one_para *p)
{
    BLK_IN(spec, one_outline_spec);
    one_run r;
    one_fmt f;
    int formatted = !p->keep && p->nruns != 0;
    /* a kept content is not written at all; an empty text has no run; one
     * run in the plain format is the style's look */
    if (formatted && p->nruns == 1u) {
        arr_get(&r, sizeof r, &spec->runs, p->run_at);
        arr_get(&f, sizeof f, &spec->fmts, r.fmt);
        formatted = !fmt_plain(&f);
    }
    return formatted;
}

static int w_image(pkw *w, nchange *ch, one_rand_fn rnd, const one_para *p, const struct dsc$descriptor *ext,
                   uint64_t created);

/*
* Function: ch_table
*
* Description: The properties of the new table of paragraph i of spec in ch
*              ("tables": as OneNote for Windows writes one), whose objects
*              ch_outline made after the paragraph's element (elem: each
*              paragraph's element's place in ch->obj): the table, then each
*              row followed by its cells. The table its size, its borders, its
*              columns' widths (TableColumnWidths: their count in a byte, then
*              a float each) and that none is locked (TableColumnsLocked: the
*              count, then a bit a column), its rows; a row its cells; a cell
*              the elements of the paragraphs right in it (parent: npara + 1,
*              the cell, for those; refs is room for the references, at least
*              as many as there are paragraphs) and the layout of an outline.
*              t32 the time (Time32). spec_check let only what fits through.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ch         nchange *           -               IN/OUT
*       spec       one_outline_spec *  const           IN
*       i          size_t              -               IN
*       elem       dsc$descriptor_a *  const           IN
*       parent     dsc$descriptor_a *  const           IN
*       refs       dsc$descriptor_a *  const           IN
*       t32        uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if ch is not a
*               valid nchange or spec is not a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (tables)
*   2026-12-22  Bruli       Claude       Its note tags
*
* Copyright: (C) Bruli, 2026
*
*/
static void ch_table(nchange *ch, const one_outline_spec *spec, size_t i, const struct dsc$descriptor_a *elem,
                     const struct dsc$descriptor_a *parent, const struct dsc$descriptor_a *refs, uint32_t t32)
{
    BLK_IN(ch, nchange);
    BLK_IN(spec, one_outline_spec);
    uint8_t widths_[1u + 4u * ONE_TABLE_COLS_MAX], locked_[1u + (ONE_TABLE_COLS_MAX + 7u) / 8u];
    struct dsc64$descriptor wv, lv;
    struct dsc$descriptor d;
    struct dsc$descriptor_a head;
    one_para p, q;
    float f;
    size_t at, r, c, k, n, rowat, npara = arr_count(&spec->paras);
    nobj *t, *m;

    arr_get(&p, sizeof p, &spec->paras, i);
    at = arr_sz(elem, i) + 1u;
    t = nobj_at(&ch->obj, at);
    nset_u32(t, PRID_LAST_MODIFIED, t32);
    nset_tags(t, ch, spec, &p, t32);
    nset_u32(t, PRID_TABLE_ROWS, p.rows);
    nset_u32(t, PRID_TABLE_COLS, p.cols);
    nset_bool(t, PRID_TABLE_BORDERS, p.borders != 0u);
    mem_fill(widths_, 0, sizeof widths_);
    mem_fill(locked_, 0, sizeof locked_);
    dsc64_view(&wv, widths_, sizeof widths_);
    dsc64_view(&lv, locked_, sizeof locked_);
    wr_u8(&wv, 0, (uint8_t) p.cols);
    for (c = 0; c < p.cols; c++) {
        arr_get(&f, sizeof f, &spec->widths, p.width_at + c);
        wr_le32(&wv, 1u + 4u * c, f32_bits(f));
    }
    (void) dsc64_text(&d, &wv, 0, 1u + 4u * p.cols);
    nset_raw(t, PRID_TABLE_WIDTHS, &d);
    wr_u8(&lv, 0, (uint8_t) p.cols);
    (void) dsc64_text(&d, &lv, 0, 1u + (p.cols + 7u) / 8u);
    nset_raw(t, PRID_TABLE_LOCKED, &d);
    /* the rows: each after the row before and its cells */
    for (r = 0; r < p.rows; r++)
        arr_put(refs, r, &nobj_at(&ch->obj, at + 1u + r * (1u + p.cols))->key, sizeof(one_xguid));
    arr_head(&head, refs, p.rows);
    nset_refs(t, PRID_ELEMENT_CHILDREN, &head);
    for (r = 0; r < p.rows; r++) {
        rowat = at + 1u + r * (1u + p.cols);
        m = nobj_at(&ch->obj, rowat);
        nset_u32(m, PRID_LAST_MODIFIED, t32);
        for (c = 0; c < p.cols; c++) arr_put(refs, c, &nobj_at(&ch->obj, rowat + 1u + c)->key, sizeof(one_xguid));
        arr_head(&head, refs, p.cols);
        nset_refs(m, PRID_ELEMENT_CHILDREN, &head);
        for (c = 0; c < p.cols; c++) {
            m = nobj_at(&ch->obj, rowat + 1u + c);
            nset_u32(m, PRID_LAST_MODIFIED, t32);
            /* the paragraphs that are its own children, in their order */
            n = 0;
            for (k = i + 1u; k < npara; k++) {
                arr_get(&q, sizeof q, &spec->paras, k);
                if (q.in_table == i + 1u && q.cell == r * p.cols + c && arr_sz(parent, k) == npara + 1u)
                    arr_put(refs, n++, &nobj_at(&ch->obj, arr_sz(elem, k))->key, sizeof(one_xguid));
            }
            arr_head(&head, refs, n);
            nset_refs(m, PRID_ELEMENT_CHILDREN, &head);
            nset_bytes(m, PRID_INDENTS, &K_BODY_INDENTS);
            nset_small(m, PRID_BODY_ALIGN, 0u);
            nset_small(m, PRID_CHILD_LEVEL, 1u);
            nset_bool(m, PRID_ENFORCE_STRUCTURE, 1);
        }
    }
}

/*
* Function: ch_outline
*
* Description: The objects of the outline spec in ch (the comment "changes to a
*              page" lists them): first, for a new outline (fresh 1), the
*              outline at x, y growing to width; then a style for each style a
*              new text uses, a format for each format a formatted run uses, a
*              list item for each kind of list; then for each paragraph its
*              element and, unless its content is kept, its text - before them,
*              the user's author object where the page has none of the user's
*              name (ch_who found what it has); each element with who wrote it
*              and when ("Who wrote a paragraph"). A new table's paragraph has
*              its table, rows and cells after its element (ch_table,
*              "tables"); a new picture's its picture and the picture's files
*              (w_image, GUIDs from rnd), the files' data ch's BLOBs. Levels
*              make the tree (spec_parent), and each element says how many it
*              stands below its parent. The outline's own children go to
*              ch->kids: the new outline references them, a rewritten one gets
*              them by w_set_children. made gets each paragraph's content after
*              the change (as many as it has room for; an empty array: none).
*              The texts are UTF-16LE; created a FILETIME (t32_of). 1, or 0
*              with the reason in w (no memory). What spec_check let through
*              fits by design (NSET_DATA, NSET_REFS, spec_need): a set that
*              does not fit, as an object more than counted (ch_new), is a
*              program error and stops the process with a report.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       rnd        one_rand_fn         -               IN
*       spec       one_outline_spec *  const           IN
*       fresh      int                 -               IN
*       x          float               -               IN
*       y          float               -               IN
*       width      float               -               IN
*       created    uint64_t            -               IN
*       made       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw, ch is not a valid nchange or spec is not a valid
*               one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines through cobalt: new and rewritten, with formats, styles, lists and levels)
*   2026-12-18  Bruli       Claude       ch_begin's one-child table freed before the paragraphs' table replaces it
*   2026-12-18  Bruli       Claude       A set that does not fit is a program error (PROGRAM_ERROR_IF)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Each paragraph's authors and times on its element (Who wrote a paragraph)
*   2026-12-21  Bruli       Claude       New tables: table, rows and cells (ch_table); cells' own levels
*   2026-12-21  Bruli       Claude       A new picture paragraph: its picture and files (w_image)
*   2026-12-22  Bruli       Claude       A paragraph's alignment
*   2026-12-22  Bruli       Claude       Note tags: their definitions (w_tag_object), each paragraph's (nset_tags)
*   2026-12-22  Bruli       Claude       A paragraph several levels below its parent (OutlineElementChildLevel)
*   2026-12-22  Bruli       Claude       A new text's room around its lines (ParagraphSpaceBefore, -After, line)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_outline(pkw *w, nchange *ch, one_rand_fn rnd, const one_outline_spec *spec, int fresh, float x, float y,
                      float width, uint64_t created, const struct dsc$descriptor_a *made)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    BLK_IN(spec, one_outline_spec);
    ARR_IN(made);
    unsigned int zone = w->p.zone;
    one_xguid styles_[ONE_STYLE_COUNT], fmts_[OL_FMTS_MAX], lists_[3], key, ref;
    unsigned char style_made_[ONE_STYLE_COUNT], fmt_made_[OL_FMTS_MAX], list_made_[3];
    struct dsc$descriptor_a styles, fmts, lists, style_made, fmt_made, list_made;
    struct dsc$descriptor_a parent, elem, refs, head;
    uint8_t ends_[4u * OL_RUNS_MAX];
    struct dsc64$descriptor ends_v, text;
    struct dsc$descriptor ends;
    one_para p, up;
    uint32_t step;
    one_run r;
    one_fmt f;
    olde o;
    wtag g;
    one_tagdef def;
    size_t i, k, j, n, outline_at = 0, nkids = 0, npara = arr_count(&spec->paras);
    uint32_t t32 = t32_of(created);
    nobj *m, *t;
    int ok = 1;

    /* the fixed tables of this call, each as an array descriptor of its
     * storage: every element read and written by index through it */
    mem_fill(style_made_, 0, sizeof style_made_);
    mem_fill(fmt_made_, 0, sizeof fmt_made_);
    mem_fill(list_made_, 0, sizeof list_made_);
    ARR_OF(styles, styles_);
    ARR_OF(fmts, fmts_);
    ARR_OF(lists, lists_);
    ARR_OF(style_made, style_made_);
    ARR_OF(fmt_made, fmt_made_);
    ARR_OF(list_made, list_made_);
    dsc64_view(&ends_v, ends_, sizeof ends_);
    arr_view(&parent, (void *) 0, sizeof(size_t), 0);
    arr_view(&elem, (void *) 0, sizeof(size_t), 0);
    arr_view(&refs, (void *) 0, sizeof(one_xguid), 0);

    /* each paragraph's parent (npara: the outline) and its element's place
     * in ch->obj; the references a node is given, as many as there are
     * paragraphs or runs at most. ch_begin gave ch->kids room for one
     * child: it goes back to the zone before the room for every paragraph
     * takes its place */
    arr_free1(&ch->kids, zone);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&parent, sizeof(size_t), npara, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&elem, sizeof(size_t), npara, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&refs, sizeof(one_xguid), npara + OL_RUNS_MAX, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&ch->kids, sizeof(one_xguid), npara, zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        ok = 0;
    }

    /* the tree of levels (spec_parent) */
    for (i = 0; ok && i < npara; i++) arr_set_sz(&parent, i, spec_parent(spec, i));
    /* the outline first, where it is new: its children are set below */
    if (ok && fresh) {
        outline_at = ch->nobj;
        (void) ch_new(w, ch, JCID_OUTLINE);
    }

    /* what the paragraphs share: their styles, the formats of their runs,
     * their kinds of list - each once */
    for (i = 0; ok && i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        if (!p.keep && !p.rows && !p.pic && !arr_u8(&style_made, p.style)) {
            w_style_object(w, ch, p.style, &key);
            arr_put(&styles, p.style, &key, sizeof key);
            arr_set_u8(&style_made, p.style, 1u);
        }
        if (p.list && !arr_u8(&list_made, p.list)) {
            w_list_object(w, ch, p.list, &key);
            arr_put(&lists, p.list, &key, sizeof key);
            arr_set_u8(&list_made, p.list, 1u);
        }
        for (k = 0; spec_formatted(spec, &p) && k < p.nruns; k++) {
            arr_get(&r, sizeof r, &spec->runs, p.run_at + k);
            if (!arr_u8(&fmt_made, r.fmt)) {
                arr_get(&f, sizeof f, &spec->fmts, r.fmt);
                w_fmt_object(w, ch, &f, &key);
                arr_put(&fmts, r.fmt, &key, sizeof key);
                arr_set_u8(&fmt_made, r.fmt, 1u);
            }
        }
    }

    /* the definitions of note tags the page has none of (ch_who), each
     * once: every one the spec names is on one of its paragraphs
     * (spec_tags) */
    for (i = 0; ok && i < arr_count(&ch->tags); i++) {
        arr_get(&g, sizeof g, &ch->tags, i);
        if (!g.found) {
            arr_get(&def, sizeof def, &spec->tagdefs, i);
            w_tag_object(w, ch, spec, &def, &g.key);
            g.found = 1;
            arr_put(&ch->tags, i, &g, sizeof g);
        }
    }

    /* the user, where the name is known: the page's author object of that
     * name (ch_who), or a new one ("Who wrote a paragraph") */
    if (ok && ch->name.dsc64$q_length && !ch->has_author) {
        m = ch_new(w, ch, JCID_AUTHOR);
        nset_text(m, PRID_AUTHOR, &ch->name);
        mem_move(&ch->author, &m->key, sizeof ch->author);
        ch->has_author = 1;
    }

    /* the paragraphs: each element, numbered first, then its text - or its
     * table, then each row followed by its cells (ch_table sets them) */
    for (i = 0; ok && i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        arr_set_sz(&elem, i, ch->nobj);
        (void) ch_new(w, ch, JCID_OUTLINE_ELEMENT);
        if (!p.keep && p.rows) {
            (void) ch_new(w, ch, JCID_TABLE);
            for (k = 0; k < p.rows; k++) {
                (void) ch_new(w, ch, JCID_TABLE_ROW);
                for (j = 0; j < p.cols; j++) (void) ch_new(w, ch, JCID_TABLE_CELL);
            }
        } else if (!p.keep && p.pic) {
            ok = w_image(w, ch, rnd, &p, &spec->ext, created);
        } else if (!p.keep) {
            t = ch_new(w, ch, JCID_RICH_TEXT);
            nset_u32(t, PRID_LAST_MODIFIED, t32);
            arr_get(&key, sizeof key, &styles, p.style);
            nset_ref(t, PRID_PARA_STYLE, &key);
            if (p.align != ONE_ALIGN_LEFT) {
                /* as OneNote writes one that is not at the left: the text's
                 * alignment, and the layout's twice - 1 left, 2 centre, 3
                 * right there ([MS-ONE] 2.3.2) */
                nset_small(t, PRID_PARA_ALIGN, p.align);
                nset_u32(t, PRID_ALIGN_IN_PARENT, p.align + 1u);
                nset_u32(t, PRID_ALIGN_SELF, p.align + 1u);
            }
            /* the room around its lines, as the text it stands for had it:
             * a float is four bytes, and they go as they came */
            if (p.has_space & (1u << ONE_SPACE_BEFORE)) nset_u32(t, PRID_SPACE_BEFORE, p.space_before);
            if (p.has_space & (1u << ONE_SPACE_AFTER)) nset_u32(t, PRID_SPACE_AFTER, p.space_after);
            if (p.has_space & (1u << ONE_SPACE_LINE)) nset_u32(t, PRID_LINE_SPACING, p.space_line);
            dsc64_part(&text, &spec->text, p.text_at, p.text_len);
            nset_text(t, PRID_RICH_TEXT, &text);
            if (spec_formatted(spec, &p)) {
                /* where each run but the last ends, 32 bits each; then each
                 * run's format */
                for (k = 0; k < p.nruns; k++) {
                    arr_get(&r, sizeof r, &spec->runs, p.run_at + k);
                    if (k + 1u < p.nruns) wr_le32(&ends_v, 4u * k, r.end);
                    arr_get(&ref, sizeof ref, &fmts, r.fmt);
                    arr_put(&refs, k, &ref, sizeof ref);
                }
                if (p.nruns > 1u) {
                    (void) dsc64_text(&ends, &ends_v, 0, 4u * (p.nruns - 1u));
                    nset_raw(t, PRID_RUN_INDEX, &ends);
                }
                arr_head(&head, &refs, p.nruns);
                nset_refs(t, PRID_RUN_FORMATS, &head);
            }
            nset_tags(t, ch, spec, &p, t32);
        }
    }

    /* each element's properties, now that every element has its identity:
     * its content, its children (the paragraphs whose parent it is), its
     * list item */
    for (i = 0; ok && i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        /* what the paragraph's old element held (ch_who): nothing for a new
         * paragraph, and for one whose element was not found */
        mem_fill(&o, 0, sizeof o);
        if (i < arr_count(&ch->old)) arr_get(&o, sizeof o, &ch->old, i);
        n = 0;
        m = nobj_at(&ch->obj, arr_sz(&elem, i));
        /* when: a kept paragraph was changed when it was, any paragraph
         * that was there was made when it was; anything else is now */
        nset_u32(m, PRID_LAST_MODIFIED, p.keep && o.has_modified ? o.modified : t32);
        nset_u32(m, PRID_CREATION_TIME, o.has_created ? o.created : t32);
        /* how many levels below its parent: one nearly always; an outline
         * and a cell are of level 0 */
        step = p.level;
        if (arr_sz(&parent, i) < npara) {
            arr_get(&up, sizeof up, &spec->paras, arr_sz(&parent, i));
            step -= up.level;
        }
        nset_small(m, PRID_CHILD_LEVEL, step);
        if (p.keep) mem_move(&key, &p.content, sizeof key);
        else mem_move(&key, &nobj_at(&ch->obj, arr_sz(&elem, i) + 1u)->key, sizeof key);
        nset_ref(m, PRID_CONTENT_CHILDREN, &key);
        /* its content after the change, for the editor (made) */
        if (i < arr_count(made)) arr_put(made, i, &key, sizeof key);
        for (k = i + 1u; k < npara; k++)
            if (arr_sz(&parent, k) == i) arr_put(&refs, n++, &nobj_at(&ch->obj, arr_sz(&elem, k))->key, sizeof ref);
        if (n) {
            arr_head(&head, &refs, n);
            nset_refs(m, PRID_ELEMENT_CHILDREN, &head);
        }
        if (p.list) {
            arr_get(&key, sizeof key, &lists, p.list);
            nset_ref(m, PRID_LIST_NODES, &key);
        }
        if (!p.keep && p.rows) ch_table(ch, spec, i, &elem, &parent, &refs, t32);
        /* by whom ("Who wrote a paragraph"): who wrote it first stays who
         * did - the user only for a paragraph that is new; who changed it
         * last stays for a kept one and is the user for any other - none
         * where it is not known (an old element without it, a user without
         * a name) */
        if (o.has_first) nset_ref(m, PRID_AUTHOR_FIRST, &o.first);
        else if (!p.keep && !o.found && ch->has_author) nset_ref(m, PRID_AUTHOR_FIRST, &ch->author);
        if (p.keep && o.has_last) nset_ref(m, PRID_AUTHOR_LAST, &o.last);
        else if (!p.keep && ch->has_author) nset_ref(m, PRID_AUTHOR_LAST, &ch->author);
        if (arr_sz(&parent, i) == npara) arr_put(&ch->kids, nkids++, &m->key, sizeof m->key);
    }
    ch->nkids = nkids;

    /* the new outline: where it stands, how wide it grows, its paragraphs */
    if (ok && fresh) {
        m = nobj_at(&ch->obj, outline_at);
        nset_u32(m, PRID_LAST_MODIFIED, t32);
        arr_head(&head, &ch->kids, nkids);
        nset_refs(m, PRID_ELEMENT_CHILDREN, &head);
        nset_small(m, PRID_CHILD_LEVEL, 1u);
        nset_small(m, PRID_BODY_ALIGN, 0u);
        nset_u32(m, PRID_OFFSET_HORIZ, f32_bits(x));
        nset_u32(m, PRID_OFFSET_VERT, f32_bits(y));
        nset_u32(m, PRID_WIDTH_MAX, f32_bits(width));
        nset_u32(m, PRID_ALIGN_SELF, BODY_ALIGN_SELF);
        nset_bytes(m, PRID_INDENTS, &K_BODY_INDENTS);
        /* the page gets the outline itself as its new child */
        arr_put(&ch->kids, 0, &m->key, sizeof m->key);
        ch->nkids = 1;
    }
    /* each set finished: spec_check's limits make every one fit */
    for (i = 0; ok && i < ch->nobj; i++) {
        int done = nset_done(nobj_at(&ch->obj, i));
        PROGRAM_ERROR_IF(!done, "a new outline's object does not fit its property set");
    }
    arr_free1(&parent, zone);
    arr_free1(&elem, zone);
    arr_free1(&refs, zone);
    return ok;
}

/*
* Function: w_file
*
* Description: File i of the picture of ch (0 its file, 1 its web version) as a
*              new file data object: a new GUID from rnd, the extension ext
*              (UTF-16, without a null) ended by a null, and its BLOB, whose
*              data element is named by that GUID, numbered 1 (ch's pic_id or
*              web_id, which w_emit_change writes it under) - where OneNote
*              looks for a file's bytes (the comment "changes to a page"). The
*              object, or NULL with the reason in w (no random bytes).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       rnd        one_rand_fn         -               IN
*       i          size_t              -               IN
*       ext        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New: out of w_image (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static nobj *w_file(pkw *w, nchange *ch, one_rand_fn rnd, size_t i, const struct dsc64$descriptor *ext)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    DSC64_IN(ext);
    uint8_t g[16];
    nobj *f = ch_new(w, ch, JCID_PICTURE_FILE);
    one_xguid id;
    int ok = w_guid(rnd, &g);
    if (ok) {
        nset_guid(f, PRID_FDO_GUID, &g);
        nset_text(f, PRID_FDO_EXT, ext);
        mem_move(id.guid, g, sizeof id.guid);
        id.n = 1;
        f->blob = id;
        f->has_blob = 1;
        if (i == 0) ch->pic_id = id;
        else ch->web_id = id;
    } else {
        W_FAIL(w, ONE_E_BADARG, "no random bytes for a new GUID");
    }
    return ok ? f : (nobj *) 0;
}

/*
* Function: w_image
*
* Description: The objects of the new picture of paragraph p in ch (the comment
*              "changes to a page" lists them), after the paragraph's element:
*              the picture node, shown p's pic_w by pic_h, of the size nat_w by
*              nat_h - no offset: its outline has the place -, and a file data
*              object for each of ch's files (w_file) - the picture's, and its
*              web version where there is one -, their extension ext (its first
*              eight characters). created a FILETIME (t32_of). 1, or 0 with the
*              reason in w (no random bytes). Its sets are small and fixed: one
*              that does not fit is a program error and stops the process with
*              a report.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          pkw *             -               IN/OUT
*       ch         nchange *         -               IN/OUT
*       rnd        one_rand_fn       -               IN
*       p          one_para *        const           IN
*       ext        dsc$descriptor *  const           IN
*       created    uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (taken out of ch_picture: a picture in an outline)
*   2026-12-21  Bruli       Claude       A file's BLOB named by its GUID, numbered 1; the extension with its null
*   2026-12-22  Bruli       Claude       Its files by w_file
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_image(pkw *w, nchange *ch, one_rand_fn rnd, const one_para *p, const struct dsc$descriptor *ext,
                   uint64_t created)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    DSC_IN(ext);
    uint8_t e16_[16];
    struct dsc64$descriptor e16, e;
    size_t i, at = ch->nobj, n = ext->dsc$w_length < sizeof e16_ / 2u ? ext->dsc$w_length : sizeof e16_ / 2u;
    nobj *m = ch_new(w, ch, JCID_IMAGE), *f;
    int ok = 1;

    /* the extension in UTF-16, each character a code unit through the two
     * views; nset_text stores it with the 16-bit null every file data
     * object of OneNote's ends its extension with (".png\0") */
    dsc64_view(&e16, e16_, sizeof e16_);
    for (i = 0; i < n; i++) wr_le16(&e16, 2u * i, ch_at(ext, i));
    dsc64_part(&e, &e16, 0, 2u * n);
    nset_u32(m, PRID_LAST_MODIFIED, t32_of(created));
    nset_u32(m, PRID_WIDTH_MAX, f32_bits(p->pic_w));
    nset_u32(m, PRID_MAX_HEIGHT, f32_bits(p->pic_h));
    nset_u32(m, PRID_PIC_WIDTH, f32_bits(p->nat_w));
    nset_u32(m, PRID_PIC_HEIGHT, f32_bits(p->nat_h));
    /* the picture's node again by its place: ch->obj is not moved by ch_new,
     * and the place says so of itself */
    for (i = 0; ok && i < ch->nblob; i++) {
        f = w_file(w, ch, rnd, i, &e);
        ok = f != (nobj *) 0;
        if (ok) nset_ref(nobj_at(&ch->obj, at), i == 0 ? PRID_PIC_FILE : PRID_PIC_WEB, &f->key);
    }
    return ok;
}

/*
* Function: w_emit_change
*
* Description: The change's Put Changes request (the comment "changes to a
*              page" says what it adds; w_emit_put has the reasons for the
*              shape). Sizes when w->writing is 0, writes when 1. The head (the
*              new storage index, the expected one: the answer's, and the flags
*              of a save); a picture's files, each an Object Data BLOB data
*              element ([MS-FSSHTTPB] 2.2.1.12.8: its bytes in a stream object
*              of their own, behind their length, as the host's answers carry
*              them); the page space's object group (w_redeclared_group: the
*              changed node again, with its new children, and the new objects),
*              revision manifest - on its current revision, no root declared -
*              and cell manifest; where the change has objects of a second
*              space (ch->also), that space's group of them, declared anew,
*              with a revision on its current one and its cell manifest; the
*              new storage index with only what changes: the page cell's
*              mapping (its Cell ID copied, its new cell manifest) and the
*              revision's, and the same of the second space; then the expected
*              storage index as the host sent it.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       w          pkw *      -               IN/OUT
*       ch         nchange *  const           IN
*       sp         wsplit *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (a new outline through cobalt)
*   2026-12-18  Bruli       Claude       Any change to a page's space; a picture's files
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A picture's BLOBs written under their files' GUIDs (w_image)
*   2026-12-22  Bruli       Claude       A second space's revision in the same request (nchange.also)
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_emit_change(pkw *w, const nchange *ch, const wsplit *sp)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    struct dsc$descriptor_a made, also;
    const struct dsc64$descriptor *b;
    welem old;
    wspace s, s2;
    wmap m, m2;
    one_xguid si, x, y, x2, y2;
    size_t i;
    uint64_t n;

    /* the storage index read, the page's space and its cell's mapping,
     * copied out of their tables; the objects made so far as a view - and
     * the same of the second space, where the change has one (ch_also) */
    arr_get(&old, sizeof old, &w->el, w->si_el);
    arr_get(&s, sizeof s, &w->sp, 0);
    arr_get(&m, sizeof m, &w->wm, s.map);
    arr_head(&made, &ch->obj, ch->nobj);
    arr_head(&also, &ch->also, ch->nalso);
    mem_fill(&s2, 0, sizeof s2);
    mem_fill(&m2, 0, sizeof m2);
    if (ch->nalso) {
        arr_get(&s2, sizeof s2, &w->sp, 1);
        arr_get(&m2, sizeof m2, &w->wm, s2.map);
    }
    w->len = 0;
    w->ser = 0;
    xg_of(w, &si, CH_SI);
    w_put_head(w, &si, &w->p.si, (uint8_t) PUT_FLAGS);
    /* a picture's files: the picture, then its web version where it has
     * one - each data element named as its file data object names it
     * (w_image: the file's GUID, numbered 1) */
    for (i = 0; i < ch->nblob; i++) {
        b = i == 0 ? &ch->pic : &ch->web;
        n = b->dsc64$q_length;
        w_elem_start_id(w, i == 0 ? &ch->pic_id : &ch->web_id, DE_BLOB);
        w_start(w, SO_BLOB, 0, sz_cu64(n) + (size_t) n);
        w_cu64(w, n);
        w_dx(w, b);
        w_end(w, SO_DATA_ELEMENT);
    }
    /* the page space: its group, a revision on its current one, its cell */
    xg_of(w, &y, CH_GROUP);
    w_redeclared_group(w, &y, &ch->pset, ch->nref, sp, &made);
    xg_of(w, &x, CH_REV);
    w_elem_start(w, CH_RMAN, DE_REVISION_MANIFEST);
    w_start(w, SO_RM, 0, sz_xguid(&x) + sz_xguid(&s.rev));
    w_xguid(w, &x);
    w_xguid(w, &s.rev);
    w_start(w, SO_RM_GROUP, 0, sz_xguid(&y));
    w_xguid(w, &y);
    w_end(w, SO_DATA_ELEMENT);
    w_elem_start(w, CH_CMAN, DE_CELL_MANIFEST);
    w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x));
    w_xguid(w, &x);
    w_end(w, SO_DATA_ELEMENT);
    /* the second space: a group of the objects declared anew in it, a
     * revision on its current one, its cell */
    xg_of(w, &y2, CH_GROUP2);
    xg_of(w, &x2, CH_REV2);
    if (ch->nalso) {
        w_new_group(w, &y2, &also);
        w_elem_start(w, CH_RMAN2, DE_REVISION_MANIFEST);
        w_start(w, SO_RM, 0, sz_xguid(&x2) + sz_xguid(&s2.rev));
        w_xguid(w, &x2);
        w_xguid(w, &s2.rev);
        w_start(w, SO_RM_GROUP, 0, sz_xguid(&y2));
        w_xguid(w, &y2);
        w_end(w, SO_DATA_ELEMENT);
        w_elem_start(w, CH_CMAN2, DE_CELL_MANIFEST);
        w_start(w, SO_CM_CURRENT, 0, sz_xguid(&x2));
        w_xguid(w, &x2);
        w_end(w, SO_DATA_ELEMENT);
    }
    /* the new storage index: only what changes */
    w_elem_start(w, CH_SI, DE_STORAGE_INDEX);
    xg_of(w, &y, CH_CMAN);
    w_start(w, SO_SI_CELL, 0, (m.cell_end - m.own) + sz_xguid(&y) + sz_serial(w));
    w_src(w, m.own, m.cell_end - m.own);
    w_xguid(w, &y);
    w_serial(w);
    if (ch->nalso) {
        xg_of(w, &y, CH_CMAN2);
        w_start(w, SO_SI_CELL, 0, (m2.cell_end - m2.own) + sz_xguid(&y) + sz_serial(w));
        w_src(w, m2.own, m2.cell_end - m2.own);
        w_xguid(w, &y);
        w_serial(w);
    }
    xg_of(w, &y, CH_RMAN);
    w_start(w, SO_SI_REVISION, 0, sz_xguid(&x) + sz_xguid(&y) + sz_serial(w));
    w_xguid(w, &x);
    w_xguid(w, &y);
    w_serial(w);
    if (ch->nalso) {
        xg_of(w, &y, CH_RMAN2);
        w_start(w, SO_SI_REVISION, 0, sz_xguid(&x2) + sz_xguid(&y) + sz_serial(w));
        w_xguid(w, &x2);
        w_xguid(w, &y);
        w_serial(w);
    }
    w_end(w, SO_DATA_ELEMENT);
    /* the expected storage index: the one read, as the host sent it */
    w_src(w, old.at, old.end - old.at);
    w_end(w, SO_PACKAGE);
    w_end(w, SO_REQUEST);
}

/*
* Function: ch_begin_in
*
* Description: The start of every change to a cell of a page's space - its cell
*              in the context ctx, or, with ctx NULL, in the default context,
*              which is the page a reader is shown: the cobalt answer file read
*              as a save reads it (w_begin, as a view of its own); the node key
*              - the page node, an outline, the root of the page's history -
*              found in the current revision of that cell as an edited object
*              is (w_space: element 0 of w->ob); the request's GUIDs drawn from
*              rnd; ch made, with room for cap new objects. 1, or 0 with the
*              reason in w (ONE_E_GONE where the node or the cell is not there:
*              someone took it away meanwhile). Whatever is allocated is freed
*              by ch_end, also after a failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               OUT
*       pe         one_pkg_edit *      -               OUT
*       ch         nchange **          -               OUT
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       ctx        one_xguid *         const           IN
*       space      one_xguid *         const           IN
*       key        one_xguid *         const           IN
*       cap        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The paragraphs' old elements and the user's name made ready (authors)
*   2026-12-22  Bruli       Claude       The change's table of note tags begins empty
*   2026-12-22  Bruli       Claude       Renamed from ch_begin: the cell's context as a parameter (a history)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_begin_in(pkw *w, one_pkg_edit *pe, nchange **ch, unsigned int zone,
                       const struct dsc64$descriptor *file, one_rand_fn rnd, const one_xguid *ctx,
                       const one_xguid *space, const one_xguid *key, size_t cap)
{
    DSC64_IN(file);
    struct dsc64$descriptor src;
    nchange *c;
    wspace s;
    wobj o;

    *ch = (nchange *) 0;
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(w, zone, &src, 1)) return 0;
    mem_fill(pe, 0, sizeof *pe);
    blk_init(&pe->blk, one_pkg_edit_BID, sizeof *pe);
    mem_move(&pe->osid, space, sizeof pe->osid);
    mem_move(&pe->key, key, sizeof pe->key);
    dsc64_init(&pe->pset);
    /* the one edit as an array of one element (a view of the caller's pe,
     * which lives until ch_end) */
    arr_view(&w->ed, pe, sizeof *pe, 1);
    w->ned = 1;
    c = (nchange *) zalloc(zone, sizeof(nchange));
    if (!c) { W_FAIL(w, ONE_E_NOMEM, "out of memory"); return 0; }
    /* every table of the change empty before anything else can fail: ch_end
     * gives back each */
    mem_fill(c, 0, sizeof(nchange));
    blk_init(&c->blk, nchange_BID, sizeof *c);
    dsc64_init(&c->pset);
    dsc64_init(&c->pic);
    dsc64_init(&c->web);
    arr_view(&c->obj, (void *) 0, sizeof(nobj), 0);
    arr_view(&c->kids, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&c->old, (void *) 0, sizeof(olde), 0);
    arr_view(&c->also, (void *) 0, sizeof(nobj), 0);
    arr_view(&c->tags, (void *) 0, sizeof(wtag), 0);
    dsc64_init(&c->name);
    c->next = CH_OBJ;
    *ch = c;
    /* the objects, as many as the caller counted; a change of one child
     * needs room for that one in ch->kids at least (a picture's node, a new
     * outline; ch_outline makes its own) */
    if (!$VMS_STATUS_SUCCESS(arr_get1(&w->sp, sizeof(wspace), 1, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&w->ob, sizeof(wobj), 1, zone)) ||
        (cap && !$VMS_STATUS_SUCCESS(arr_get1(&c->obj, sizeof(nobj), cap, zone))) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&c->kids, sizeof(one_xguid), 1, zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    mem_fill(&s, 0, sizeof s);
    mem_move(&s.osid, space, sizeof s.osid);
    if (ctx) {
        mem_move(&s.ctx, ctx, sizeof s.ctx);
        s.has_ctx = 1;
    }
    arr_put(&w->sp, 0, &s, sizeof s);
    w->nsp = 1;
    if (!w_space(w, 0)) { W_FAIL(w, ONE_E_CORRUPT, "cobalt: the page's object space cannot be read"); return 0; }
    arr_get(&o, sizeof o, &w->ob, 0);
    if (!o.found) {
        W_FAIL(w, ONE_E_GONE, "cobalt: the page or outline is not in its space's current revision");
        return 0;
    }
    /* the request's GUIDs: its parts', its serial numbers' */
    if (!w_guid(rnd, &w->gid) || !w_guid(rnd, &w->gser)) {
        W_FAIL(w, ONE_E_BADARG, "no random bytes for a new GUID");
        return 0;
    }
    return 1;
}

/*
* Function: ch_begin
*
* Description: The start of a change to a page as a reader is shown it: its
*              space's cell in the default context (ch_begin_in, which says
*              what is found and made).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               OUT
*       pe         one_pkg_edit *      -               OUT
*       ch         nchange **          -               OUT
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       key        one_xguid *         const           IN
*       cap        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New: what it did is ch_begin_in's, which takes the cell's context
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_begin(pkw *w, one_pkg_edit *pe, nchange **ch, unsigned int zone, const struct dsc64$descriptor *file,
                    one_rand_fn rnd, const one_xguid *space, const one_xguid *key, size_t cap)
{
    DSC64_IN(file);
    return ch_begin_in(w, pe, ch, zone, file, rnd, (const one_xguid *) 0, space, key, cap);
}

/*
* Function: ch_finish
*
* Description: The change's request, once its objects and the node's new
*              property set are made: sized (w_emit_change with w->writing 0),
*              allocated in the zone, written; the two passes must agree. The
*              request handed to out; 1, or 0 with the reason in w.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           const           IN
*       sp         wsplit *            const           IN
*       out        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_finish(pkw *w, const nchange *ch, const wsplit *sp, struct dsc64$descriptor *out)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    size_t sized;
    w->writing = 0;
    w_emit_change(w, ch, sp);
    if (w->st != ONE_S_OK) return 0;
    sized = w->len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w->out, (uint64_t) sized, w->p.zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    w->writing = 1;
    w_emit_change(w, ch, sp);
    /* the writing pass wrote what the sizing pass counted: anything else is
     * this code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(w->st == ONE_S_OK && w->len != sized, "the two passes of the writer disagree");
    if (w->st != ONE_S_OK) return 0;
    mem_move(out, &w->out, sizeof *out);
    dsc64_init(&w->out);
    return 1;
}

/*
* Function: ch_end
*
* Description: What a change allocated, given back to the zone - its objects,
*              children and new property set, ch itself (its block cleared
*              first, dsc.h), and the reader's tables - after a success or a
*              failure alike; the status, with the reason in *why where it is a
*              failure. Success is a request (onepkg.h): a step that stopped
*              without saying why is a failure all the same, never an empty
*              success.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       out        dsc64$descriptor *  const           IN
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*               Can give the memory of ch back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-20  Bruli       Claude       Frees what was read of the old elements (authors)
*   2026-12-22  Bruli       Claude       Gives the table of note tags back
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int ch_end(pkw *w, nchange *ch, const struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    BLK_IN(w, pkw);
    BLK_IN_OPT(ch, nchange);
    DSC64_IN(out);
    unsigned int zone = w->p.zone;
    if (w->st == ONE_S_OK && !out->dsc64$pq_pointer) W_FAIL(w, ONE_E_CORRUPT, "cobalt: the section cannot be read");
    if (w->out.dsc64$pq_pointer) dsc64_free1(&w->out, zone);
    if (ch) {
        BLK_IN(ch, nchange);
        if (ch->pset.dsc64$pq_pointer) dsc64_free1(&ch->pset, zone);
        arr_free1(&ch->obj, zone);
        arr_free1(&ch->kids, zone);
        arr_free1(&ch->old, zone);
        arr_free1(&ch->also, zone);
        arr_free1(&ch->tags, zone);
        /* no block any more, before its memory goes back (dsc.h) */
        mem_fill(&ch->blk, 0, sizeof ch->blk);
        zfree(zone, ch);
    }
    pk_free(&w->p);
    arr_free1(&w->el, zone);
    arr_free1(&w->wm, zone);
    arr_free1(&w->sp, zone);
    arr_free1(&w->ob, zone);
    if (w->st != ONE_S_OK && why) *why = w->p.why;
    return w->st;
}

/*
* Function: spec_need
*
* Description: How many new objects the outline spec makes (ch_outline): the
*              outline where it is new (fresh), a style per style its new texts
*              use, a format per format its formatted runs use, a list item per
*              kind of list, an element per paragraph and a text per paragraph
*              not kept; an author object where the user's name is known
*              (named), and a definition for each note tag the spec names by
*              what it is - both counted whether or not the page has them
*              already, which is not known before the section is read.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_outline_spec *  const           IN
*       fresh      int                 -               IN
*       named      int                 -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Room for the user's author object
*   2026-12-21  Bruli       Claude       A new table counted: its element, table, rows and cells
*   2026-12-21  Bruli       Claude       A new picture counted: element, picture, its files
*   2026-12-22  Bruli       Claude       Definitions of note tags counted
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t spec_need(const one_outline_spec *spec, int fresh, int named)
{
    BLK_IN(spec, one_outline_spec);
    unsigned char style_[ONE_STYLE_COUNT], fmt_[OL_FMTS_MAX], list_[3];
    struct dsc$descriptor_a style, fmt, list;
    one_para p;
    one_run r;
    one_tagdef d;
    size_t i, k, n = (fresh ? 1u : 0u) + (named ? 1u : 0u), npara = arr_count(&spec->paras);

    mem_fill(style_, 0, sizeof style_);
    mem_fill(fmt_, 0, sizeof fmt_);
    mem_fill(list_, 0, sizeof list_);
    ARR_OF(style, style_);
    ARR_OF(fmt, fmt_);
    ARR_OF(list, list_);
    /* a definition of a note tag named by what it is may be a new object */
    for (i = 0; i < arr_count(&spec->tagdefs); i++) {
        arr_get(&d, sizeof d, &spec->tagdefs, i);
        n += d.known ? 0u : 1u;
    }
    for (i = 0; i < npara; i++) {
        arr_get(&p, sizeof p, &spec->paras, i);
        /* the element; a text, a table with its rows and cells, or a
         * picture with its file data objects (its file's, its web
         * version's) */
        n += p.keep ? 1u : p.rows ? 2u + (size_t) p.rows * (1u + p.cols) :
             p.pic ? 3u + (spec->web.dsc64$pq_pointer && spec->web.dsc64$q_length ? 1u : 0u) : 2u;
        if (!p.keep && !p.rows && !p.pic && !arr_u8(&style, p.style)) {
            arr_set_u8(&style, p.style, 1u);
            n++;
        }
        if (p.list && !arr_u8(&list, p.list)) {
            arr_set_u8(&list, p.list, 1u);
            n++;
        }
        for (k = 0; spec_formatted(spec, &p) && k < p.nruns; k++) {
            arr_get(&r, sizeof r, &spec->runs, p.run_at + k);
            if (!arr_u8(&fmt, r.fmt)) {
                arr_set_u8(&fmt, r.fmt, 1u);
                n++;
            }
        }
    }
    return n;
}

/*
* Function: one_pkg_put_outline
*
* Description: The Put Changes request putting an outline on a page of the
*              section read from the cobalt answer file (onepkg.h says what
*              goes in and out; the comment "changes to a page" what the
*              request adds and why): a new one, or one of the page's with new
*              paragraphs. The arguments and the spec are checked first
*              (spec_check), and the new parts counted against what one request
*              numbers (spec_need, CH_CAP); then the section read and the node
*              found (ch_begin: the page node for a new outline, the outline
*              for a rewritten one) - with a new picture's files as the
*              request's BLOBs -, who wrote its paragraphs and who the user is
*              on the page read (ch_who), the objects made (ch_outline), the
*              node's new property set (w_set_children: the new outline after
*              the page's children, or the outline's paragraphs in place of its
*              own), the request written (ch_finish).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       outline    one_xguid *         const           IN
*       x          float               -               IN
*       y          float               -               IN
*       width      float               -               IN
*       spec       one_outline_spec *  const           IN
*       author     dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       made       dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file or
*               author are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_outline_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines through cobalt: text dropped or typed on a page, paragraphs rewritten with formats, styles, lists and levels)
*   2026-12-20  Bruli       Claude       Who wrote each paragraph kept; the paragraphs' new identities handed back
*   2026-12-21  Bruli       Claude       A new picture's files as the request's BLOBs
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_put_outline(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, const one_xguid *outline,
                                 float x, float y, float width, const one_outline_spec *spec,
                                 const struct dsc64$descriptor *author, uint64_t created,
                                 const struct dsc$descriptor_a *made, struct dsc64$descriptor *out,
                                 const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    BLK_IN(spec, one_outline_spec);
    DSC64_IN(author);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;
    struct dsc$descriptor_a none;
    int fresh = outline == (const one_xguid *) 0, begun;
    size_t need;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !page) {
        ONE_WHY(why, "no section, no page, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    /* where and how wide: on the page, in bounds (a NaN fails every test) */
    if (fresh && !(x >= 0.0f && x <= OL_POS_MAX && y >= 0.0f && y <= OL_POS_MAX && width >= OL_WIDTH_MIN &&
                   width <= OL_WIDTH_MAX)) {
        ONE_WHY(why, "a place or a width off the page");
        return ONE_E_BADARG;
    }
    if (!spec_check(spec, why)) return ONE_E_BADARG;
    if ((author->dsc64$q_length & 1u) || author->dsc64$q_length > ONE_AUTHOR_MAX) {
        ONE_WHY(why, "an author's name of an odd number of bytes, or longer than 255 characters");
        return ONE_E_BADARG;
    }
    /* the table of new identities: the caller's, or none (an empty one).
     * Its form is the caller's code, not data: a table of other elements,
     * or with less room than the spec the caller made has paragraphs, is a
     * program error, as an illegal descriptor is */
    arr_view(&none, (void *) 0, sizeof(one_xguid), 0);
    if (made) {
        ARR_IN(made);
        PROGRAM_ERROR_IF(made->dsc$w_length != sizeof(one_xguid) || arr_count(made) < arr_count(&spec->paras),
                         "one_pkg_put_outline: a table of new identities not of identities, or too short");
    }
    need = spec_need(spec, fresh, author->dsc64$q_length > 0);
    if (need > CH_CAP) { ONE_WHY(why, "the change has more new parts than one request numbers"); return ONE_E_BADARG; }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }

    mem_fill(&sp, 0, sizeof sp);
    begun = ch_begin(&w, &pe, &ch, zone, file, rnd, space, fresh ? page : outline, need);
    if (begun) {
        /* a new picture's files, which go into the request as they are:
         * views of the spec's (spec_check: there is one where a paragraph
         * has the picture) */
        if (spec->pic.dsc64$pq_pointer && spec->pic.dsc64$q_length) {
            dsc64_part(&ch->pic, &spec->pic, 0, spec->pic.dsc64$q_length);
            ch->nblob = 1;
        }
        if (ch->nblob && spec->web.dsc64$pq_pointer && spec->web.dsc64$q_length) {
            dsc64_part(&ch->web, &spec->web, 0, spec->web.dsc64$q_length);
            ch->nblob = 2;
        }
    }
    if (begun && ch_who(&w, ch, file, space, spec, author) &&
        ch_outline(&w, ch, rnd, spec, fresh, x, y, width, created, made ? made : &none)) {
        arr_head(&sp.kids, &ch->kids, ch->nkids);
        if (w_set_children(&w, &ch->pset, &ch->nref, fresh ? KIDS_APPEND : KIDS_ALL, (const one_xguid *) 0, &sp))
            ch_finish(&w, ch, &sp, out);
    }
    return ch_end(&w, ch, out, why);
}

/*
* Function: one_pkg_new_outline
*
* Description: one_pkg_put_outline for a new outline of plain text (onepkg.h):
*              the text cut into paragraphs at each line feed (a code unit
*              0x000A at an even offset), each of level 1 in the style Normal,
*              one run in the one plain format - the spec made in zone memory
*              and given back after the request is written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       x          float               -               IN
*       y          float               -               IN
*       width      float               -               IN
*       text       dsc64$descriptor *  const           IN
*       author     dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file, text
*               or author are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (a new outline through cobalt: text dropped or typed on a page)
*   2026-12-18  Bruli       Claude       Through one_pkg_put_outline
*   2026-12-20  Bruli       Claude       The paragraphs' author: the user (Who wrote a paragraph)
*   2026-12-21  Bruli       Claude       The spec's widths: none (no table)
*   2026-12-21  Bruli       Claude       The spec's picture: none
*   2026-12-22  Bruli       Claude       Its spec has no note tags (empty tables)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_new_outline(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, float x, float y, float width,
                                 const struct dsc64$descriptor *text, const struct dsc64$descriptor *author,
                                 uint64_t created, struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    DSC64_IN(text);
    DSC64_IN(author);
    one_outline_spec spec;
    struct dsc$descriptor_a paras, runs;
    one_para p;
    one_run r;
    one_fmt plain;
    uint64_t at, from = 0, len = text->dsc64$q_length;
    size_t npara = 1, i = 0;
    unsigned int st;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (len & 1u) { ONE_WHY(why, "a text of an odd number of bytes is not UTF-16"); return ONE_E_BADARG; }
    /* a paragraph more for each line feed (U+000A, a whole code unit) */
    for (at = 0; at < len && npara <= OL_PARAS_MAX; at += 2u)
        if (rd_le16(text, at) == 0x000Au) npara++;
    if (npara > OL_PARAS_MAX) { ONE_WHY(why, "more than 200 paragraphs"); return ONE_E_BADARG; }
    arr_view(&paras, (void *) 0, sizeof(one_para), 0);
    arr_view(&runs, (void *) 0, sizeof(one_run), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&paras, sizeof(one_para), npara, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&runs, sizeof(one_run), npara, zone))) {
        arr_free1(&paras, zone);
        arr_free1(&runs, zone);
        ONE_WHY(why, "out of memory");
        return ONE_E_NOMEM;
    }
    mem_fill(&plain, 0, sizeof plain);
    plain.colour = ONE_FMT_COLOUR_NONE;
    plain.highlight = ONE_FMT_COLOUR_NONE;
    /* each paragraph: the text up to the next line feed, one run of it */
    for (at = 0; at <= len && i < npara; at += 2u) {
        if (at == len || rd_le16(text, at) == 0x000Au) {
            mem_fill(&p, 0, sizeof p);
            p.level = 1u;
            p.style = ONE_STYLE_P;
            p.text_at = from;
            p.text_len = at - from;
            p.run_at = (uint32_t) i;
            p.nruns = p.text_len ? 1u : 0u;
            arr_put(&paras, i, &p, sizeof p);
            r.end = (uint32_t) (p.text_len / 2u);
            r.fmt = 0;
            arr_put(&runs, i, &r, sizeof r);
            from = at + 2u;
            i++;
        }
    }
    mem_fill(&spec, 0, sizeof spec);
    blk_init(&spec.blk, one_outline_spec_BID, sizeof spec);
    dsc64_part(&spec.text, text, 0, len);
    mem_move(&spec.paras, &paras, sizeof spec.paras);
    mem_move(&spec.runs, &runs, sizeof spec.runs);
    arr_view(&spec.fmts, &plain, sizeof plain, 1);
    arr_view(&spec.widths, (void *) 0, sizeof(float), 0);
    arr_view(&spec.tagdefs, (void *) 0, sizeof(one_tagdef), 0);
    arr_view(&spec.tags, (void *) 0, sizeof(one_tag_ref), 0);
    dsc64_init(&spec.pic);
    dsc64_init(&spec.web);
    (void) dsc_view(&spec.ext, (const void *) 0, 0);
    st = one_pkg_put_outline(zone, file, rnd, space, page, (const one_xguid *) 0, x, y, width, &spec, author, created,
                             (const struct dsc$descriptor_a *) 0, out, why);
    mem_fill(&spec.blk, 0, sizeof spec.blk);
    arr_free1(&paras, zone);
    arr_free1(&runs, zone);
    return st;
}

/*
* Function: one_pkg_new_picture
*
* Description: The Put Changes request putting a picture on a page of the
*              section read from the cobalt answer file as OneNote inserts one
*              (onepkg.h says what goes in and out; the comment "changes to a
*              page" what the request adds and why): one_pkg_put_outline with a
*              new outline at x, y as wide as the picture (within OL_WIDTH_MIN
*              and OL_WIDTH_MAX), its one paragraph the picture (one_para.pic)
*              - the spec made here, on the stack, its files views of pic and
*              web, which go into the request as they are.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       x          float               -               IN
*       y          float               -               IN
*       w          float               -               IN
*       h          float               -               IN
*       nat_w      float               -               IN
*       nat_h      float               -               IN
*       pic        dsc64$descriptor *  const           IN
*       ext        dsc$descriptor *    const           IN
*       web        dsc64$descriptor *  const           IN
*       author     dsc64$descriptor *  const           IN
*       created    uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file, pic,
*               ext, web or author are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (pictures dropped on a page, through cobalt)
*   2026-12-21  Bruli       Claude       As OneNote inserts one: in a new outline, by the user (author)
*   2026-12-22  Bruli       Claude       Its spec has no note tags (empty tables)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_new_picture(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                 const one_xguid *space, const one_xguid *page, float x, float y, float w,
                                 float h, float nat_w, float nat_h, const struct dsc64$descriptor *pic,
                                 const struct dsc$descriptor *ext, const struct dsc64$descriptor *web,
                                 const struct dsc64$descriptor *author, uint64_t created,
                                 struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    DSC64_IN(pic);
    DSC_IN(ext);
    DSC64_IN(web);
    DSC64_IN(author);
    one_outline_spec spec;
    one_para p;
    unsigned int st;
    /* the outline as wide as the picture, within what an outline may be
     * (a NaN takes the narrowest: spec_check refuses its size anyway) */
    float width = w > OL_WIDTH_MAX ? OL_WIDTH_MAX : w >= OL_WIDTH_MIN ? w : OL_WIDTH_MIN;

    /* out only written, as by every writer here: what the caller passes is
     * made empty first, not checked - a descriptor it has just declared to
     * be given the request is not one yet (one_pkg_put_outline does the
     * same; doing it here too says so to whoever reads this function, and
     * the request is empty whatever is refused below) */
    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    mem_fill(&p, 0, sizeof p);
    p.level = 1u;
    p.pic = 1u;
    p.pic_w = w;
    p.pic_h = h;
    p.nat_w = nat_w;
    p.nat_h = nat_h;
    mem_fill(&spec, 0, sizeof spec);
    blk_init(&spec.blk, one_outline_spec_BID, sizeof spec);
    dsc64_init(&spec.text);
    arr_view(&spec.paras, &p, sizeof p, 1);
    arr_view(&spec.runs, (void *) 0, sizeof(one_run), 0);
    arr_view(&spec.fmts, (void *) 0, sizeof(one_fmt), 0);
    arr_view(&spec.widths, (void *) 0, sizeof(float), 0);
    arr_view(&spec.tagdefs, (void *) 0, sizeof(one_tagdef), 0);
    arr_view(&spec.tags, (void *) 0, sizeof(one_tag_ref), 0);
    dsc64_init(&spec.pic);
    dsc64_init(&spec.web);
    if (pic->dsc64$pq_pointer) dsc64_part(&spec.pic, pic, 0, pic->dsc64$q_length);
    if (web->dsc64$pq_pointer) dsc64_part(&spec.web, web, 0, web->dsc64$q_length);
    mem_move(&spec.ext, ext, sizeof spec.ext);
    st = one_pkg_put_outline(zone, file, rnd, space, page, (const one_xguid *) 0, x, y, width, &spec, author, created,
                             (const struct dsc$descriptor_a *) 0, out, why);
    mem_fill(&spec.blk, 0, sizeof spec.blk);
    return st;
}

/*
* Function: one_pkg_remove
*
* Description: The Put Changes request taking child off a page of the section
*              read from the cobalt answer file (onepkg.h): the section read
*              and the page node found (ch_begin), its new property set without
*              the child (w_set_children, KIDS_ONE with no new child:
*              ONE_E_GONE where it is not one of the page's), the request
*              written (ch_finish) - the page node again, no new object. The
*              child's own objects stay in the section's earlier revisions; the
*              page no longer references them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       child      one_xguid *         const           IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (outlines and pictures taken off a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_remove(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                            const one_xguid *space, const one_xguid *page, const one_xguid *child,
                            struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !page || !child) {
        ONE_WHY(why, "no section, no page, nothing to take away, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    if (ch_begin(&w, &pe, &ch, zone, file, rnd, space, page, 0u)) {
        /* nothing in the place of what is taken away */
        arr_head(&sp.kids, &ch->kids, 0);
        if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_ONE, child, &sp)) ch_finish(&w, ch, &sp, out);
    }
    return ch_end(&w, ch, out, why);
}

/*
* Function: one_pkg_remove_version
*
* Description: The Put Changes request that takes a version off a page's
*              history, in the section read from the cobalt answer file
*              (onepkg.h): the history's cell - the context hctx of the page's
*              space - read and its root found (ch_begin_in), the root's new
*              property set without the version's proxy (w_set_children,
*              KIDS_ONE with no new child: ONE_E_GONE where the root does not
*              list it; a root left without a version has no list at all,
*              wsplit.bare), the request written (ch_finish) - the root again,
*              no new object. The proxy and the version's own cell stay in the
*              section, listed by nothing.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       hctx       one_xguid *         const           IN
*       root       one_xguid *         const           IN
*       proxy      one_xguid *         const           IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a version of a page deleted)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_remove_version(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                    const one_xguid *space, const one_xguid *hctx, const one_xguid *root,
                                    const one_xguid *proxy, struct dsc64$descriptor *out,
                                    const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !hctx || !root || !proxy) {
        ONE_WHY(why, "no section, no page, no history, no version, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    sp.bare = 1;
    if (ch_begin_in(&w, &pe, &ch, zone, file, rnd, hctx, space, root, 0u)) {
        /* nothing in the place of what is taken away */
        arr_head(&sp.kids, &ch->kids, 0);
        if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_ONE, proxy, &sp)) ch_finish(&w, ch, &sp, out);
    }
    return ch_end(&w, ch, out, why);
}

/*
* Function: w_set_place
*
* Description: The property set of the first edited object (w->ob, element 0)
*              with its place changed: OffsetFromParentHoriz (0x14001C14) and
*              OffsetFromParentVert (0x14001C15, [MS-ONE] 2.3.18, 2.3.19:
*              half-inches from the parent's corner, a 32-bit float each) set
*              to x and y - or added at the end of the set where the node has
*              none (no place reads as 0, the page's corner). The set is read
*              as w_set_children reads it ([MS-ONESTORE] 2.6), and its
*              references are left as they are: the node keeps every object it
*              references, so sp says that its arrays are copied whole (no new
*              child, nothing replaced). A place that is not four bytes, a set
*              with a property that holds properties, or one whose references
*              do not add up, is refused. 1 with the new set in pset (zone
*              memory) and the number of objects it references in *nref, or 0
*              with the reason in w.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       pset       dsc64$descriptor *  -               IN/OUT
*       nref       uint64_t *          -               OUT
*       sp         wsplit *            -               IN/OUT
*       x          float               -               IN
*       y          float               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pset is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (outlines and pictures moved on a page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_set_place(pkw *w, struct dsc64$descriptor *pset, uint64_t *nref, wsplit *sp, float x, float y)
{
    BLK_IN(w, pkw);
    DSC64_IN(pset);
    ARR_IN(&sp->kids);
    const struct dsc64$descriptor *img = &w->p.file;
    struct dsc64$descriptor part;
    wobj o;
    size_t at, end, off, oids_at, streams_end, prids_at, data_at, hx_at = 0, vy_at = 0, newlen, put, k;
    uint32_t h1, h, id, type, nprops = 0, cnt, oid = 0, refs, added;
    uint64_t vsize, v;
    int ok, has_x = 0, has_y = 0;
    cur c;

    /* the object, its property set in the image, its streams and its
     * properties - as w_set_children reads them, every read through rd_try
     * (a place outside the image is the file's error) */
    arr_get(&o, sizeof o, &w->ob, 0);
    at = o.pset_at;
    end = o.pset_at + o.pset_len;
    ok = rd_try(img, at, 4, &v);
    h1 = (uint32_t) v;
    oids_at = at + 4u;
    off = oids_at + 4u * (size_t) (h1 & 0xFFFFFFu);
    if (ok && !(h1 & 0x80000000u)) {
        ok = rd_try(img, off, 4, &v);
        h = (uint32_t) v;
        off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        if (ok && (h & 0x40000000u)) {
            ok = rd_try(img, off, 4, &v);
            h = (uint32_t) v;
            off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        }
    }
    streams_end = off;
    ok = ok && streams_end <= end && rd_try(img, off, 2, &v);
    nprops = (uint32_t) v;
    prids_at = off + 2u;
    data_at = prids_at + 4u * (size_t) nprops;
    off = data_at;
    ok = ok && data_at <= end;
    for (k = 0; ok && k < nprops; k++) {
        ok = rd_try(img, prids_at + 4u * k, 4, &v);
        id = (uint32_t) v;
        type = (id >> 26) & 0x1Fu;
        vsize = 0;
        refs = 0;
        if (type == 0x3u) vsize = 1;
        else if (type == 0x4u) vsize = 2;
        else if (type == 0x5u) vsize = 4;
        else if (type == 0x6u) vsize = 8;
        else if (type == 0x8u) refs = 1;
        else if (type == 0x7u || type == 0x9u || type == 0xBu || type == 0xDu) {
            ok = ok && rd_try(img, off, 4, &v);
            cnt = (uint32_t) v;
            vsize = type == 0x7u ? 4u + (uint64_t) cnt : 4u;
            if (type == 0x9u) refs = cnt;
        } else if (type != 0x1u && type != 0x2u && type != 0xAu && type != 0xCu) {
            ok = 0;
        }
        ok = ok && refs <= (h1 & 0xFFFFFFu) - oid;
        /* the place: four bytes each, or this writer does not know it */
        if (ok && (id & 0x7FFFFFFFu) == PRID_OFFSET_HORIZ) {
            ok = vsize == 4u;
            has_x = 1;
            hx_at = off;
        }
        if (ok && (id & 0x7FFFFFFFu) == PRID_OFFSET_VERT) {
            ok = vsize == 4u;
            has_y = 1;
            vy_at = off;
        }
        ok = ok && vsize <= (uint64_t) (end - off);
        if (ok) {
            oid += refs;
            off += (size_t) vsize;
        }
    }
    if (!ok || oid != (h1 & 0xFFFFFFu) || (uint64_t) oid != o.nref || o.ncell != 0) {
        W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the node's property set is not one this writer can move");
        return 0;
    }
    /* its arrays copied whole: past their count, nothing put in, nothing
     * skipped (w_redeclared_group) */
    cur_init(&w->p, &c, o.arrays_at, o.arrays_end);
    sp->nref = c_cu64(&w->p, &c);
    sp->after_count = c.at;
    sp->ins_at = sp->skip_end = o.arrays_end;
    sp->arrays_end = o.arrays_end;
    if (c.bad || sp->nref != o.nref) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the node's references do not match its property set");
        return 0;
    }

    /* the new set: the streams as they are, the count of properties with
     * those added, the IDs and the IDs added, the values and the values
     * added, whatever followed the values; then the place written over
     * the two values where the node had them. Numbers through pset's
     * descriptor (wr_le*: newlen counts them), the parts copied with
     * dsc64_put */
    added = (has_x ? 0u : 1u) + (has_y ? 0u : 1u);
    newlen = o.pset_len + 8u * (size_t) added;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(pset, (uint64_t) newlen, w->p.zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    put = 0;
    dsc64_part(&part, img, at, streams_end - at);
    ok = dsc64_put(pset, put, &part);
    put += streams_end - at;
    wr_le16(pset, put, nprops + added);
    put += 2;
    dsc64_part(&part, img, prids_at, 4u * (uint64_t) nprops);
    ok = ok && dsc64_put(pset, put, &part);
    put += 4u * (size_t) nprops;
    if (!has_x) {
        wr_le32(pset, put, PRID_OFFSET_HORIZ);
        put += 4;
    }
    if (!has_y) {
        wr_le32(pset, put, PRID_OFFSET_VERT);
        put += 4;
    }
    dsc64_part(&part, img, data_at, off - data_at);
    ok = ok && dsc64_put(pset, put, &part);
    /* where the values the node had are now: as far in as before, and as
     * many IDs further as were added */
    if (has_x) wr_le32(pset, hx_at - at + 4u * (size_t) added, f32_bits(x));
    if (has_y) wr_le32(pset, vy_at - at + 4u * (size_t) added, f32_bits(y));
    put += off - data_at;
    if (!has_x) {
        wr_le32(pset, put, f32_bits(x));
        put += 4;
    }
    if (!has_y) {
        wr_le32(pset, put, f32_bits(y));
        put += 4;
    }
    dsc64_part(&part, img, off, end - off);
    ok = ok && dsc64_put(pset, put, &part);
    put += end - off;
    PROGRAM_ERROR_IF(!ok || put != newlen, "the node's new property set does not add up");
    *nref = sp->nref;
    return 1;
}

/*
* Function: one_pkg_move
*
* Description: The Put Changes request moving child - an outline or a picture
*              of a page, a node of the page's object space - to x, y
*              half-inches from the page's corner (onepkg.h): the section read
*              and the child's node found (ch_begin), its property set with the
*              new place (w_set_place), the request written (ch_finish) - the
*              child's node again, no new object, every reference and every
*              other property as it was.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       child      one_xguid *         const           IN
*       x          float               -               IN
*       y          float               -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (outlines and pictures moved on a page)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_move(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                          const one_xguid *space, const one_xguid *child, float x, float y,
                          struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !child) {
        ONE_WHY(why, "no section, nothing to move, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    /* on the page, as a new outline's place is (a NaN fails both tests) */
    if (!(x >= 0.0f && x <= OL_POS_MAX && y >= 0.0f && y <= OL_POS_MAX)) {
        ONE_WHY(why, "a place off the page");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    if (ch_begin(&w, &pe, &ch, zone, file, rnd, space, child, 0u)) {
        arr_head(&sp.kids, &ch->kids, 0);
        if (w_set_place(&w, &ch->pset, &ch->nref, &sp, x, y)) ch_finish(&w, ch, &sp, out);
    }
    return ch_end(&w, ch, out, why);
}

/* ---- a picture's files written anew, through cobalt ---------------------------
 *
 * The repair of a picture whose files OneNote for Windows does not find
 * (onepkg.h, one_pkg_refile): the picture's node declared again with the same
 * property set, byte for byte, but with two new file data objects in the
 * place of the two it references, each with its BLOB as OneNote writes one
 * (w_file) - the bytes those the section holds. New objects rather than the
 * old ones changed: OneNote keeps what it could not find under the old
 * file's GUID, and a file under a GUID of its own is one it asks for. */

/* what is read of the picture before: the reader's sink of two passes over
 * the section, the first for the objects the picture references, the second
 * for those. It holds descriptors, so it is a control block (dsc.h, "control
 * blocks"): made in ch_files, checked in each callback it is handed to. */
#define CHFILES_MAX 2u
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    onestore  st;                /* a view of the answer: the property sets   */
    one_xguid space, pic;        /* the page's object space, the picture      */
    int       in_space;          /* the objects handed on now are its         */
    int       second;            /* the second pass                           */
    size_t    nref;              /* how many objects the picture references   */
    one_xguid ref_[CHFILES_MAX];
    struct dsc64$descriptor file, web;  /* the files' bytes, in that order    */
    struct dsc64$descriptor ext; /* the first one's extension: a view of the
                                  * answer, UTF-16 as the file has it         */
    int       first;             /* the set walked now is the first file's    */
} chfiles;
#define chfiles_BID BLK$K_CHFILES

/*
* Function: files_prop
*
* Description: One property of a picture's first file data object (the walk's
*              callback, one_propset_parse): its extension kept in c->ext.
*              Always 1: the walk goes on.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       prid       uint32_t            -               IN
*       type       uint8_t             -               IN
*       data       dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       user       void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static int files_prop(uint32_t prid, uint8_t type, const struct dsc64$descriptor *data, size_t at, void *user)
{
    DSC64_IN(data);
    chfiles *c = (chfiles *) user;
    BLK_IN(c, chfiles);
    (void) at;
    if (prid == PRID_FDO_EXT && type == ONE_PT_LEN_DATA) dsc64_part(&c->ext, data, 0, data->dsc64$q_length);
    return 1;
}

/*
* Function: files_space
*
* Description: The reader's call where an object space begins
*              (one_pkg_sink.space): whether it is the page's. 1: go on.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static int files_space(void *user, const one_xguid *osid)
{
    chfiles *c = (chfiles *) user;
    BLK_IN(c, chfiles);
    c->in_space = xeq(osid, &c->space);
    return 1;
}

/*
* Function: files_object
*
* Description: The reader's call for each object (one_pkg_sink.object): in the
*              first pass the picture's own references, as many as there is
*              room for and their number; in the second the bytes of each file
*              data object among them, and the extension of the first. A later
*              declaration, which the reader hands on after the earlier ones,
*              in the place of an earlier one. 1: go on.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       obj        one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if obj is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static int files_object(void *user, const one_pkg_object *obj)
{
    BLK_IN(obj, one_pkg_object);
    chfiles *c = (chfiles *) user;
    BLK_IN(c, chfiles);
    struct dsc$descriptor_a refs;
    const struct dsc$descriptor *why = NULL;
    one_xguid g;
    size_t i;
    ARR_OF(refs, c->ref_);
    if (c->in_space && !c->second && obj->jcid == JCID_IMAGE && xeq(&obj->key, &c->pic)) {
        c->nref = arr_count(&obj->refs);
        for (i = 0; i < c->nref && i < CHFILES_MAX; i++) {
            arr_get(&g, sizeof g, &obj->refs, i);
            arr_put(&refs, i, &g, sizeof g);
        }
    } else if (c->in_space && c->second && obj->jcid == JCID_PICTURE_FILE) {
        for (i = 0; i < c->nref; i++) {
            arr_get(&g, sizeof g, &refs, i);
            if (xeq(&g, &obj->key)) {
                dsc64_part(i == 0 ? &c->file : &c->web, &obj->blob, 0, obj->blob.dsc64$q_length);
                if (i == 0) (void) one_propset_parse(&c->st, obj->pset, files_prop, c, &why);
            }
        }
    }
    return 1;
}

/*
* Function: ch_files
*
* Description: The files of the picture pic of the page's object space, read
*              from the cobalt answer file: their bytes in ch (pic, web and
*              nblob, as w_emit_change writes a picture's) and the extension of
*              the first in ext, without the null it may end with. 1, or 0 with
*              the reason in w: a picture that references no file or more than
*              two objects, or one whose bytes or extension the section does
*              not have, is none this writes anew.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       file       dsc64$descriptor *  const           IN
*       space      one_xguid *         const           IN
*       pic        one_xguid *         const           IN
*       ext        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_files(pkw *w, nchange *ch, const struct dsc64$descriptor *file, const one_xguid *space,
                    const one_xguid *pic, struct dsc64$descriptor *ext)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    DSC64_IN(file);
    one_pkg_sink sink = { files_space, files_object, NULL };
    const struct dsc$descriptor *why = NULL;
    chfiles c;
    uint64_t n;
    int ok;

    dsc64_init(ext);
    mem_fill(&c, 0, sizeof c);
    blk_init(&c.blk, chfiles_BID, sizeof c);
    onestore_view(&c.st, file);
    mem_move(&c.space, space, sizeof c.space);
    mem_move(&c.pic, pic, sizeof c.pic);
    dsc64_init(&c.file);
    dsc64_init(&c.web);
    dsc64_init(&c.ext);
    ok = one_pkg_read_cobalt(w->p.zone, file, &sink, &c, (one_pkg_stats *) 0, &why);
    if (ok && c.nref >= 1u && c.nref <= CHFILES_MAX) {
        c.second = 1;
        ok = one_pkg_read_cobalt(w->p.zone, file, &sink, &c, (one_pkg_stats *) 0, &why);
    }
    if (!ok) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the page's pictures cannot be read");
    } else {
        /* the extension's characters: whole ones, without a null at the end */
        n = c.ext.dsc64$q_length & ~(uint64_t) 1u;
        if (n && rd_le16(&c.ext, n - 2u) == 0u) n -= 2u;
        ok = c.nref >= 1u && c.nref <= CHFILES_MAX && c.file.dsc64$q_length && (c.nref < 2u || c.web.dsc64$q_length) &&
             n >= 4u && n <= 16u;
        if (ok) {
            dsc64_part(ext, &c.ext, 0, n);
            dsc64_part(&ch->pic, &c.file, 0, c.file.dsc64$q_length);
            if (c.nref == 2u) dsc64_part(&ch->web, &c.web, 0, c.web.dsc64$q_length);
            ch->nblob = c.nref;
        } else {
            W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: a picture without its files in the section, or with more than two");
        }
    }
    /* no block any more, before its memory goes back (dsc.h) */
    mem_fill(&c.blk, 0, sizeof c.blk);
    return ok;
}

/*
* Function: w_refile
*
* Description: The picture's node (w->ob, element 0) with new files: its
*              property set copied as it is into ch's pset, the new file data
*              objects made (w_file, as many as it references), and sp saying
*              that their identities stand in its arrays where those of the old
*              ones stood (w_redeclared_group). 1, or 0 with the reason in w: a
*              node that references anything else, or an object space, is none
*              this writes anew.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       rnd        one_rand_fn         -               IN
*       ext        dsc64$descriptor *  const           IN
*       sp         wsplit *            -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a picture's files written anew)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w_refile(pkw *w, nchange *ch, one_rand_fn rnd, const struct dsc64$descriptor *ext, wsplit *sp)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    DSC64_IN(ext);
    struct dsc64$descriptor part;
    const nobj *f;
    one_xguid g;
    size_t i;
    wobj o;
    cur c;
    int ok, done;

    arr_get(&o, sizeof o, &w->ob, 0);
    if (o.nref != ch->nblob || o.ncell != 0) {
        W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: the picture's references are not its files alone");
        return 0;
    }
    /* its references, all of which the new ones replace */
    cur_init(&w->p, &c, o.arrays_at, o.arrays_end);
    sp->nref = c_cu64(&w->p, &c);
    sp->after_count = sp->ins_at = c.at;
    for (i = 0; i < ch->nblob && !c.bad; i++) c_xguid(&w->p, &c, &g);
    sp->skip_end = c.at;
    sp->arrays_end = o.arrays_end;
    if (c.bad || sp->nref != o.nref) {
        W_FAIL(w, ONE_E_CORRUPT, "cobalt: the picture's references do not match its property set");
        return 0;
    }
    arr_free1(&ch->kids, w->p.zone);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&ch->kids, sizeof(one_xguid), ch->nblob, w->p.zone)) ||
        !$VMS_STATUS_SUCCESS(dsc64_get1(&ch->pset, (uint64_t) o.pset_len, w->p.zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        return 0;
    }
    dsc64_part(&part, &w->p.file, o.pset_at, o.pset_len);
    done = dsc64_put(&ch->pset, 0, &part);
    PROGRAM_ERROR_IF(!done, "a picture's property set does not fit its copy");
    ch->nref = o.nref;
    for (i = 0, ok = 1; ok && i < ch->nblob; i++) {
        f = w_file(w, ch, rnd, i, ext);
        ok = f != (const nobj *) 0;
        if (ok) {
            arr_put(&ch->kids, i, &f->key, sizeof f->key);
            done = nset_done(nobj_at(&ch->obj, i));
            PROGRAM_ERROR_IF(!done, "a picture's file does not fit its property set");
        }
    }
    arr_head(&sp->kids, &ch->kids, ch->nblob);
    return ok;
}

/*
* Function: one_pkg_refile
*
* Description: The Put Changes request writing the files of the picture pic
*              anew (onepkg.h; the comment "a picture's files written anew"):
*              the section read and the picture's node found (ch_begin), its
*              files' bytes read (ch_files), the node with new files made
*              (w_refile), the request written (ch_finish).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       pic        one_xguid *         const           IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (pictures of 1.0.1220 to 1.0.1540 repaired)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_refile(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                            const one_xguid *space, const one_xguid *pic, struct dsc64$descriptor *out,
                            const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    struct dsc64$descriptor ext;
    wsplit sp;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !pic) {
        ONE_WHY(why, "no section, no picture, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    if (ch_begin(&w, &pe, &ch, zone, file, rnd, space, pic, CHFILES_MAX) &&
        ch_files(&w, ch, file, space, pic, &ext) && w_refile(&w, ch, rnd, &ext, &sp))
        ch_finish(&w, ch, &sp, out);
    return ch_end(&w, ch, out, why);
}

/* ---- ink on a page, through cobalt -------------------------------------------
 *
 * What the editing view draws, erases and moves (onepkg.h, "ink on a page"),
 * as one request on the page's space like every change above: the page node
 * declared again with its new children (w_set_children, KIDS_DROP: the
 * containers taken away left out, the new ones after those kept) and the new
 * objects. [MS-ONE] does not describe ink; what is written here is what
 * OneNote for Windows wrote for each stroke drawn with its pens and
 * highlighters in the sections read (onemodel.h, one_stroke, says how the
 * reader found it) - a container a stroke, four objects:
 *
 *   ink container (0x00060014)  OffsetFromParentHoriz and -Vert 0 (the
 *                               page's corner: the points are on the page),
 *                               its scale in x and y 1 (0x14001C46,
 *                               0x14001C47), and a reference to its ink data
 *                               (0x20003415);
 *   ink data (0x0002003B)       the strokes, an array of references
 *                               (0x24003416): the one stroke;
 *   stroke (0x00020047)         two small numbers OneNote writes on every
 *                               stroke - 2 (0x0C00341C) and 0 (0x1000341B),
 *                               whose meaning is not known -, the path
 *                               (0x1C00340B, ink_path_bytes) and a reference
 *                               to its pen (0x20003409);
 *   pen (0x00120048)            a Boolean OneNote sets on every pen
 *                               (0x08003410), the tip where it is a
 *                               rectangle (0x0C003412), the raster operation
 *                               (0x0C003413: 0, or 9 for a highlighter), the
 *                               transparency where there is one (0x0C003414),
 *                               the tip's width and height in HIMETRIC
 *                               (0x1400340C, 0x1400340D, 32-bit floats), the
 *                               colour (0x1400340F) and the path's two
 *                               dimensions (0x1C00340A: X and Y, centimetres
 *                               at a resolution of 1000 - HIMETRIC - as every
 *                               pen read has them). A pen is read-only
 *                               (its JCID says so) and is shared: one per pen
 *                               the request's strokes use, referenced by each
 *                               of them, as OneNote shares its pens.
 *
 * OneNote keeps no author and no time on ink, so neither does this. Each
 * request makes at most ONE_INK_PENS_MAX pens and ONE_INK_STROKES_MAX
 * strokes - 160 objects, below CH_CAP. */

#define JCID_INK_BOX       0x00060014u   /* an ink container                  */
#define JCID_INK_DATA      0x0002003Bu   /* the strokes of a container        */
#define JCID_INK_STROKE    0x00020047u   /* one stroke                        */
#define JCID_INK_PEN       0x00120048u   /* its pen                           */
#define PRID_INK_SCALE_X   0x14001C46u   /* a container's scale in x (float)  */
#define PRID_INK_SCALE_Y   0x14001C47u   /*   ... and in y                    */
#define PRID_INK_OF_BOX    0x20003415u   /* the container's ink data          */
#define PRID_INK_STROKES   0x24003416u   /* the ink data's strokes            */
#define PRID_INK_STROKE_A  0x0C00341Cu   /* on every stroke: 2                */
#define PRID_INK_STROKE_B  0x1000341Bu   /* on every stroke: 0                */
#define PRID_INK_PATH      0x1C00340Bu   /* a stroke's path                   */
#define PRID_INK_PEN       0x20003409u   /* a stroke's pen                    */
#define PRID_INK_PEN_FLAG  0x08003410u   /* on every pen: true                */
#define PRID_INK_TIP       0x0C003412u   /* 1: a rectangle                    */
#define PRID_INK_ROP       0x0C003413u   /* the raster operation              */
#define PRID_INK_TRANSP    0x0C003414u   /* the transparency                  */
#define PRID_INK_WIDTH     0x1400340Cu   /* the tip's width, HIMETRIC         */
#define PRID_INK_HEIGHT    0x1400340Du   /*   ... and height                  */
#define PRID_INK_COLOUR    0x1400340Fu   /* a COLORREF                        */
#define PRID_INK_DIMS      0x1C00340Au   /* the path's dimensions             */
#define INK_STROKE_A       2u
#define INK_STROKE_B       0u
#define INK_PATH_MAX       (NSET_DATA - 64u)   /* a path's bytes, at most: what
                                                * a stroke's set holds beside
                                                * its other three values. The
                                                * longest path ink_check lets
                                                * through fits: a difference
                                                * of two coordinates is at
                                                * most ONE_INK_COORD_MAX,
                                                * four bytes, so 2000 points
                                                * take 16003 bytes at most   */

/* the path's dimensions as every pen OneNote wrote has them: X
 * {598A6A8F-52C0-4BA0-93AF-AF357411A561} and Y
 * {B53F9F75-04E0-4498-A7EE-C30DBB5A9011}, each from INT32_MIN to INT32_MAX,
 * in centimetres (unit 2) at a resolution of 1000 (the 32-bit float 1000.0):
 * the GUID as stored, then the four numbers little-endian */
static const uint8_t K_INK_DIMS_[64] = {
    0x8F,0x6A,0x8A,0x59, 0xC0,0x52, 0xA0,0x4B, 0x93,0xAF, 0xAF,0x35,0x74,0x11,0xA5,0x61,
    0x00,0x00,0x00,0x80, 0xFF,0xFF,0xFF,0x7F, 0x02,0x00,0x00,0x00, 0x00,0x00,0x7A,0x44,
    0x75,0x9F,0x3F,0xB5, 0xE0,0x04, 0x98,0x44, 0xA7,0xEE, 0xC3,0x0D,0xBB,0x5A,0x90,0x11,
    0x00,0x00,0x00,0x80, 0xFF,0xFF,0xFF,0x7F, 0x02,0x00,0x00,0x00, 0x00,0x00,0x7A,0x44 };
static const $BYTES64(K_INK_DIMS, K_INK_DIMS_);

/*
* Function: ink_number
*
* Description: Appends the number v to the path in room at *at, as a path holds
*              its numbers (onemodel.h, one_stroke): its sign in the lowest bit
*              (set: negative) and its magnitude in the bits above, seven bits
*              a byte, the lowest first, the top bit of each byte saying that
*              another follows. *at is moved past it. 1, or 0 where room has no
*              space for it (nothing is written then past room's end: every
*              byte goes through its descriptor).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       room       dsc64$descriptor *  const           IN
*       at         size_t *            -               IN/OUT
*       v          int64_t             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (ink drawn on a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_number(const struct dsc64$descriptor *room, size_t *at, int64_t v)
{
    DSC64_IN(room);
    /* the magnitude of a value of a path is at most twice the page's
     * width (a difference of two coordinates), far from INT64_MIN */
    uint64_t u = v < 0 ? (((uint64_t) (-v)) << 1) | 1u : ((uint64_t) v) << 1;
    size_t n = *at;
    int fits = 1;
    while (fits && u >= 0x80u) {
        fits = (uint64_t) n < room->dsc64$q_length;
        if (fits) wr_u8(room, n++, (unsigned int) ((u & 0x7Fu) | 0x80u));
        u >>= 7;
    }
    fits = fits && (uint64_t) n < room->dsc64$q_length;
    if (fits) wr_u8(room, n++, (unsigned int) u);
    *at = n;
    return fits;
}

/*
* Function: ink_path_bytes
*
* Description: The path of stroke s of spec in room, as OneNote writes it
*              (onemodel.h, one_stroke): the count of the numbers that follow
*              - two a point -, then the x of every point, then the y of every
*              point, each the difference from the one before it (the first
*              from 0), each written by ink_number. Its length in *len. 1, or 0
*              where room is too small for it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       spec       one_ink_spec *      const           IN
*       s          one_ink_stroke *    const           IN
*       room       dsc64$descriptor *  const           IN
*       len        size_t *            -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if room is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_ink_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (ink drawn on a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_path_bytes(const one_ink_spec *spec, const one_ink_stroke *s, const struct dsc64$descriptor *room,
                          size_t *len)
{
    BLK_IN(spec, one_ink_spec);
    DSC64_IN(room);
    size_t at = 0, i, d;
    int64_t prev, v;
    int ok = ink_number(room, &at, 2 * (int64_t) s->npoints);
    /* the x of every point, then the y of every point */
    for (d = 0; ok && d < 2u; d++) {
        prev = 0;
        for (i = 0; ok && i < s->npoints; i++) {
            v = (int64_t) arr_int(&spec->points, (size_t) s->point_at + 2u * i + d);
            ok = ink_number(room, &at, v - prev);
            prev = v;
        }
    }
    *len = at;
    return ok;
}

/*
* Function: ink_check
*
* Description: Whether spec asks for what one request may do (onepkg.h,
*              one_pkg_ink): something to do; at most ONE_INK_DROPS_MAX
*              containers to take away, none named twice; at most
*              ONE_INK_PENS_MAX pens, each a pen - a colour of 24 bits, the
*              tip's sides from ONE_PEN_SIZE_MIN to ONE_PEN_SIZE_MAX, the tip 0
*              or 1, a transparency of a byte, the raster operation
*              ONE_ROP_COPY or ONE_ROP_MASK; at most ONE_INK_STROKES_MAX
*              strokes, each with a pen of the spec and 1 to ONE_INK_POINTS_MAX
*              points that lie within the spec's points, each point from 0 to
*              ONE_INK_COORD_MAX. ONE_S_OK, or ONE_E_BADARG with the reason in
*              *why.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       spec       one_ink_spec *     const           IN
*       why        dsc$descriptor **  const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_ink_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (ink drawn on a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int ink_check(const one_ink_spec *spec, const struct dsc$descriptor **why)
{
    BLK_IN(spec, one_ink_spec);
    size_t ndrop = arr_count(&spec->drop), npen = arr_count(&spec->pens), nst = arr_count(&spec->strokes);
    size_t npts = arr_count(&spec->points), i, j;
    one_xguid a, b;
    one_pen p;
    one_ink_stroke s;
    /* which rule failed: 0 none, then in the order of the checks */
    int bad = ndrop + nst > 0 && ndrop <= ONE_INK_DROPS_MAX && npen <= ONE_INK_PENS_MAX &&
              nst <= ONE_INK_STROKES_MAX ? 0 : 1;
    for (i = 0; !bad && i < ndrop; i++) {
        arr_get(&a, sizeof a, &spec->drop, i);
        for (j = i + 1u; !bad && j < ndrop; j++) {
            arr_get(&b, sizeof b, &spec->drop, j);
            if (xeq(&a, &b)) bad = 2;
        }
    }
    for (i = 0; !bad && i < npen; i++) {
        arr_get(&p, sizeof p, &spec->pens, i);
        /* the sides as written, a NaN failing both tests */
        if (!(p.colour <= 0xFFFFFFu && p.width >= ONE_PEN_SIZE_MIN && p.width <= ONE_PEN_SIZE_MAX &&
              p.height >= ONE_PEN_SIZE_MIN && p.height <= ONE_PEN_SIZE_MAX && p.tip <= 1u && p.transparency <= 255u &&
              (p.rop == ONE_ROP_COPY || p.rop == ONE_ROP_MASK)))
            bad = 3;
    }
    for (i = 0; !bad && i < nst; i++) {
        arr_get(&s, sizeof s, &spec->strokes, i);
        /* its points within the table: compared without a sum that could
         * wrap */
        if (!(s.pen < npen && s.npoints >= 1u && s.npoints <= ONE_INK_POINTS_MAX && (size_t) s.point_at <= npts &&
              2u * (size_t) s.npoints <= npts - (size_t) s.point_at))
            bad = 4;
        for (j = 0; !bad && j < 2u * (size_t) s.npoints; j++) {
            int v = arr_int(&spec->points, (size_t) s.point_at + j);
            if (!(v >= 0 && v <= ONE_INK_COORD_MAX)) bad = 4;
        }
    }
    if (bad == 1) ONE_WHY(why, "nothing to do, or more containers, pens or strokes than one request takes");
    if (bad == 2) ONE_WHY(why, "a container named twice");
    if (bad == 3) ONE_WHY(why, "a pen whose values are out of bounds");
    if (bad == 4) ONE_WHY(why, "a stroke with no point or too many, a point off the page, or a pen the request has not");
    return bad ? ONE_E_BADARG : ONE_S_OK;
}

/*
* Function: ch_ink
*
* Description: The objects of spec's strokes in ch (the comment "ink on a page"
*              lists them): a pen for each pen of the spec that a stroke uses,
*              then for each stroke its stroke object, its ink data and its
*              container, whose identity goes to ch->kids - the page's new
*              children, in the strokes' order - and to made (where not NULL).
*              1, or 0 with the reason in w (no memory). Every set fits by
*              design - a path of what ink_check lets through fits
*              INK_PATH_MAX, the others are small and fixed -: one that does
*              not is a program error and stops the process with a report.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          pkw *               -               IN/OUT
*       ch         nchange *           -               IN/OUT
*       spec       one_ink_spec *      const           IN
*       made       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw, ch is not a valid nchange or spec is not a valid
*               one_ink_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (ink drawn on a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_ink(pkw *w, nchange *ch, const one_ink_spec *spec, const struct dsc$descriptor_a *made)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    BLK_IN(spec, one_ink_spec);
    unsigned int zone = w->p.zone;
    size_t npen = arr_count(&spec->pens), nst = arr_count(&spec->strokes), i, len = 0;
    one_xguid pen_key_[ONE_INK_PENS_MAX], stroke_key;
    uint8_t used_[ONE_INK_PENS_MAX];
    struct dsc$descriptor_a pen_key, used, one_stroke;
    struct dsc64$descriptor room;
    struct dsc$descriptor path;
    one_pen p;
    one_ink_stroke s;
    nobj *m;
    int ok = 1, fits;

    arr_view(&pen_key, pen_key_, sizeof pen_key_[0], ONE_INK_PENS_MAX);
    arr_view(&used, used_, 1, ONE_INK_PENS_MAX);
    mem_fill(used_, 0, sizeof used_);
    dsc64_init(&room);
    /* the new children: a container a stroke (ch_begin gave room for one) */
    arr_free1(&ch->kids, zone);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&ch->kids, sizeof(one_xguid), nst ? nst : 1u, zone)) ||
        !$VMS_STATUS_SUCCESS(dsc64_get1(&room, INK_PATH_MAX, zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        ok = 0;
    }
    /* the pens the strokes use, each once, in the spec's order */
    for (i = 0; ok && i < nst; i++) {
        arr_get(&s, sizeof s, &spec->strokes, i);
        arr_set_u8(&used, s.pen, 1u);
    }
    for (i = 0; ok && i < npen; i++) {
        if (arr_u8(&used, i)) {
            arr_get(&p, sizeof p, &spec->pens, i);
            m = ch_new(w, ch, JCID_INK_PEN);
            nset_bool(m, PRID_INK_PEN_FLAG, 1);
            if (p.tip) nset_small(m, PRID_INK_TIP, p.tip);
            nset_small(m, PRID_INK_ROP, p.rop);
            if (p.transparency) nset_small(m, PRID_INK_TRANSP, p.transparency);
            nset_u32(m, PRID_INK_WIDTH, f32_bits(p.width));
            nset_u32(m, PRID_INK_HEIGHT, f32_bits(p.height));
            nset_u32(m, PRID_INK_COLOUR, p.colour);
            (void) dsc64_text(&path, &K_INK_DIMS, 0, K_INK_DIMS.dsc64$q_length);
            nset_raw(m, PRID_INK_DIMS, &path);
            arr_put(&pen_key, i, &m->key, sizeof m->key);
        }
    }
    /* each stroke: its stroke, the ink data that lists it, its container */
    for (i = 0; ok && i < nst; i++) {
        arr_get(&s, sizeof s, &spec->strokes, i);
        fits = ink_path_bytes(spec, &s, &room, &len);
        PROGRAM_ERROR_IF(!fits, "a stroke's path does not fit INK_PATH_MAX, which ink_check's bounds promise");
        m = ch_new(w, ch, JCID_INK_STROKE);
        nset_small(m, PRID_INK_STROKE_A, INK_STROKE_A);
        nset_small(m, PRID_INK_STROKE_B, INK_STROKE_B);
        (void) dsc64_text(&path, &room, 0, len);
        nset_raw(m, PRID_INK_PATH, &path);
        arr_get(&stroke_key, sizeof stroke_key, &pen_key, s.pen);
        nset_ref(m, PRID_INK_PEN, &stroke_key);
        mem_move(&stroke_key, &m->key, sizeof stroke_key);
        m = ch_new(w, ch, JCID_INK_DATA);
        arr_view(&one_stroke, &stroke_key, sizeof stroke_key, 1);
        nset_refs(m, PRID_INK_STROKES, &one_stroke);
        mem_move(&stroke_key, &m->key, sizeof stroke_key);
        m = ch_new(w, ch, JCID_INK_BOX);
        nset_u32(m, PRID_OFFSET_HORIZ, F32_0);
        nset_u32(m, PRID_OFFSET_VERT, F32_0);
        nset_u32(m, PRID_INK_SCALE_X, F32_1);
        nset_u32(m, PRID_INK_SCALE_Y, F32_1);
        nset_ref(m, PRID_INK_OF_BOX, &stroke_key);
        arr_put(&ch->kids, i, &m->key, sizeof m->key);
        if (made) arr_put(made, i, &m->key, sizeof m->key);
    }
    if (ok) ch->nkids = nst;
    if (room.dsc64$pq_pointer) dsc64_free1(&room, zone);
    for (i = 0; ok && i < ch->nobj; i++) {
        int done = nset_done(nobj_at(&ch->obj, i));
        PROGRAM_ERROR_IF(!done, "an ink object does not fit its property set");
    }
    return ok;
}

/*
* Function: one_pkg_ink
*
* Description: The Put Changes request doing spec on a page of the section read
*              from the cobalt answer file (onepkg.h, "ink on a page"): spec
*              checked (ink_check); the section read and the page node found
*              (ch_begin) with room for a pen a pen and three objects a stroke;
*              the new objects made (ch_ink); the page's new property set with
*              the containers named taken away and the new ones after those
*              kept (w_set_children, KIDS_DROP: ONE_E_GONE where one named is
*              not on the page); the request written (ch_finish). The
*              containers taken away keep their objects in the section's
*              earlier revisions; the page no longer references them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       spec       one_ink_spec *      const           IN
*       created    uint64_t            -               IN
*       made       dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if spec is not
*               a valid one_ink_spec.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (ink drawn, erased and moved on a page, through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_ink(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                         const one_xguid *space, const one_xguid *page, const one_ink_spec *spec, uint64_t created,
                         const struct dsc$descriptor_a *made, struct dsc64$descriptor *out,
                         const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    BLK_IN(spec, one_ink_spec);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;
    unsigned int st;
    size_t npen = arr_count(&spec->pens), nst = arr_count(&spec->strokes);

    (void) created;
    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !page) {
        ONE_WHY(why, "no section, no page, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    PROGRAM_ERROR_IF(made && arr_count(made) < nst, "one_pkg_ink: a table of the new containers too short");
    st = ink_check(spec, why);
    if (st != ONE_S_OK) return st;
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    arr_view(&sp.made, (void *) 0, sizeof(one_xguid), 0);
    if (ch_begin(&w, &pe, &ch, zone, file, rnd, space, page, npen + 3u * nst) && ch_ink(&w, ch, spec, made)) {
        arr_head(&sp.kids, &ch->kids, ch->nkids);
        arr_head(&sp.drop, &spec->drop, arr_count(&spec->drop));
        if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_DROP, (const one_xguid *) 0, &sp))
            ch_finish(&w, ch, &sp, out);
    }
    arr_free1(&sp.made, zone);
    return ch_end(&w, ch, out, why);
}

/* ---- the order of what lies on a page: Arrange ------------------------------
 *
 * What lies on a page lies in the order of the page node's children
 * ([MS-ONE] 2.1.12, ElementChildNodes), each on top of those before it: ink
 * drawn later lies on text drawn earlier. OneNote's Arrange - Bring Forward,
 * Bring to Front, Send Backward, Send to Back - changes that order for what
 * is chosen. One request: the page node declared again with its children
 * in their new order (w_set_children, KIDS_ORDER; kids_order says how each
 * way moves them), no new object. */

/*
* Function: one_pkg_arrange
*
* Description: The Put Changes request moving children - an outline, a picture,
*              an ink container of the page - in the order of the page's
*              children as how says (onepkg.h): the children checked (one to
*              ONE_INK_DROPS_MAX, none twice, a way that is one of
*              ONE_ARRANGE_*), the section read and the page node found
*              (ch_begin), its new property set with its children in their new
*              order (w_set_children, KIDS_ORDER: ONE_E_GONE where one named is
*              not on the page), the request written (ch_finish).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       children   dsc$descriptor_a *  const           IN
*       how        unsigned int        -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the order of what lies on a page: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_arrange(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                             const one_xguid *space, const one_xguid *page, const struct dsc$descriptor_a *children,
                             unsigned int how, struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    pkw w;
    one_pkg_edit pe;
    nchange *ch = (nchange *) 0;
    wsplit sp;
    size_t n = arr_count(children), i, j;
    one_xguid a, b;
    int twice = 0;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space || !page) {
        ONE_WHY(why, "no section, no page, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    for (i = 0; i < n; i++) {
        arr_get(&a, sizeof a, children, i);
        for (j = i + 1u; j < n; j++) {
            arr_get(&b, sizeof b, children, j);
            twice = twice || xeq(&a, &b);
        }
    }
    if (n == 0 || n > ONE_INK_DROPS_MAX || twice || how > ONE_ARRANGE_BACK) {
        ONE_WHY(why, "nothing to arrange, too much, something named twice, or no way of arranging");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    mem_fill(&sp, 0, sizeof sp);
    arr_view(&sp.made, (void *) 0, sizeof(one_xguid), 0);
    sp.order = how;
    if (ch_begin(&w, &pe, &ch, zone, file, rnd, space, page, 0u)) {
        arr_head(&sp.kids, &ch->kids, 0);
        arr_head(&sp.drop, children, n);
        if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_ORDER, (const one_xguid *) 0, &sp))
            ch_finish(&w, ch, &sp, out);
    }
    arr_free1(&sp.made, zone);
    return ch_end(&w, ch, out, why);
}

/* ---- a page copied into a section: the source read, the request made --------
 *
 * (The comment "a page copied into a section", above w_copy_object, says
 * what the request holds and why.) */

/*
* Function: pset_value
*
* Description: Where the value of the property prid lies in the property set
*              set ([MS-ONESTORE] 2.6.1: its streams, then the count of its
*              properties, their IDs and their values in the IDs' order): its
*              first byte in *at, its length in *len - of a value with a length
*              in front the bytes behind the length. 1, or 0 where the set has
*              no such property, the property has no bytes of its own (a
*              boolean, a reference), or the set is not one this writer follows
*              (a property that holds properties, a value past the set's end).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       set        dsc64$descriptor *  const           IN
*       prid       uint32_t            -               IN
*       at         size_t *            -               OUT
*       len        uint64_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if set is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pset_value(const struct dsc64$descriptor *set, uint32_t prid, size_t *at, uint64_t *len)
{
    DSC64_IN(set);
    size_t end = (size_t) set->dsc64$q_length, off, prids_at, k;
    uint32_t h, id, type, nprops = 0;
    uint64_t vsize, v = 0;
    int ok, found = 0;
    /* the streams: OIDs, then OSIDs unless OsidStreamNotPresent, then
     * ContextIDs if the OSIDs' header says ExtendedStreamsPresent - every
     * read through rd_try: a place outside the set is the file's error */
    ok = rd_try(set, 0, 4, &v);
    h = (uint32_t) v;
    off = 4u + 4u * (size_t) (h & 0xFFFFFFu);
    if (ok && !(h & 0x80000000u)) {
        ok = rd_try(set, off, 4, &v);
        h = (uint32_t) v;
        off += 4u + 4u * (size_t) (h & 0xFFFFFFu);
        if (ok && (h & 0x40000000u)) {
            ok = rd_try(set, off, 4, &v);
            off += 4u + 4u * (size_t) ((uint32_t) v & 0xFFFFFFu);
        }
    }
    ok = ok && rd_try(set, off, 2, &v);
    nprops = (uint32_t) v;
    prids_at = off + 2u;
    off = prids_at + 4u * (size_t) nprops;
    ok = ok && off <= end;
    for (k = 0; ok && !found && k < nprops; k++) {
        ok = rd_try(set, prids_at + 4u * k, 4, &v);
        id = (uint32_t) v;
        type = (id >> 26) & 0x1Fu;
        vsize = 0;
        if (type == 0x3u) vsize = 1;
        else if (type == 0x4u) vsize = 2;
        else if (type == 0x5u) vsize = 4;
        else if (type == 0x6u) vsize = 8;
        else if (type == 0x7u || type == 0x9u || type == 0xBu || type == 0xDu) {
            ok = ok && rd_try(set, off, 4, &v);
            vsize = type == 0x7u ? 4u + (uint64_t) (uint32_t) v : 4u;
        } else if (type != 0x1u && type != 0x2u && type != 0x8u && type != 0xAu && type != 0xCu) {
            ok = 0;
        }
        ok = ok && vsize <= (uint64_t) (end - off);
        if (ok && (id & 0x7FFFFFFFu) == (prid & 0x7FFFFFFFu) && vsize) {
            found = 1;
            *at = type == 0x7u ? off + 4u : off;
            *len = type == 0x7u ? vsize - 4u : vsize;
        }
        if (ok) off += (size_t) vsize;
    }
    return ok && found;
}

/*
* Function: cp_room
*
* Description: 1 if the table a of the copy cp, used elements of which are in
*              use, has room for need more - made larger where it has not. 0 if
*              the zone has none (cp->oom is set).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       cp         ncopy *             -               IN/OUT
*       a          dsc$descriptor_a *  -               IN/OUT
*       used       size_t              -               IN
*       need       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if cp is not a
*               valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cp_room(ncopy *cp, struct dsc$descriptor_a *a, size_t used, size_t need)
{
    BLK_IN(cp, ncopy);
    size_t room = arr_count(a), want = used + need;
    int ok = want <= room ||
             $VMS_STATUS_SUCCESS(arr_grow(a, want > room * 2u ? (want > 64u ? want : 64u) : room * 2u, cp->zone));
    if (!ok) cp->oom = 1;
    return ok;
}

/*
* Function: cp_hash
*
* Description: The hash of an object's identity for a copy's index (FNV-1a over
*              the GUID's 16 bytes and the number's four, byte by byte - as the
*              model's index hashes one, onemodel.c, key_hash).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       k          one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t cp_hash(const one_xguid *k)
{
    uint32_t h = 2166136261u;
    struct dsc64$descriptor g;
    size_t i;
    /* the GUID's bytes, read through a view of the field */
    dsc64_view(&g, k->guid, sizeof k->guid);
    for (i = 0; i < sizeof k->guid; i++) { h ^= rd_u8(&g, i); h *= 16777619u; }
    for (i = 0; i < 4; i++) { h ^= (uint8_t) (k->n >> (8u * i)); h *= 16777619u; }
    return (size_t) h;
}

/*
* Function: cp_find
*
* Description: Which of the objects the copy cp has read has the identity key:
*              its index, or cp->nobj where none has - looked up in the copy's
*              hash table (cp->hix), from the entry the identity's hash names
*              to the first free one.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       cp         ncopy *      const           IN
*       key        one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if cp is not a
*               valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t cp_find(const ncopy *cp, const one_xguid *key)
{
    BLK_IN(cp, ncopy);
    size_t room = arr_count(&cp->hix), m = room - 1u, h, at, found = cp->nobj;
    cobj c;
    /* an empty table (room 0) has no entry to begin at */
    for (h = cp_hash(key) & m; room && found == cp->nobj && (at = arr_sz(&cp->hix, h)) != 0; h = (h + 1u) & m) {
        arr_get(&c, sizeof c, &cp->objs, at - 1u);
        if (xeq(&c.key, key)) found = at - 1u;
    }
    return found;
}

/*
* Function: cp_enter
*
* Description: Enters object i of the copy cp, the one added last, into its
*              index. The table is kept at most half full, so that a look-up
*              ends at a free entry soon: where one more object would fill it
*              further, a table twice as large takes its place and every object
*              is entered again. 1; 0 if the zone had no room for the table
*              (cp->oom is set).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       cp         ncopy *   -               IN/OUT
*       i          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if cp is not a
*               valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cp_enter(ncopy *cp, size_t i)
{
    BLK_IN(cp, ncopy);
    size_t room = arr_count(&cp->hix), k = i, m, h;
    cobj c;
    int ok = 1;
    if ((cp->nobj + 1u) * 2u > room) {
        /* a new table, all free (arr_get1 zeroes it), for every object */
        room = room ? room * 2u : 1024u;
        arr_free1(&cp->hix, cp->zone);
        ok = $VMS_STATUS_SUCCESS(arr_get1(&cp->hix, sizeof(size_t), room, cp->zone));
        if (!ok) cp->oom = 1;
        k = 0;
    }
    m = room - 1u;
    for (; ok && k < cp->nobj; k++) {
        arr_get(&c, sizeof c, &cp->objs, k);
        for (h = cp_hash(&c.key) & m; arr_sz(&cp->hix, h) != 0; h = (h + 1u) & m) { }
        arr_set_sz(&cp->hix, h, k + 1u);
    }
    return ok;
}

/*
* Function: cp_space
*
* Description: The reader's call for each object space (one_pkg_sink.space),
*              for a copy: the source page's space is read (ONE_CTX_READ), and
*              no other (ONE_CTX_SKIP) - a section of a hundred pages is not
*              read through for one of them.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cp_space(void *user, const one_xguid *osid)
{
    ncopy *cp = (ncopy *) user;
    BLK_IN(cp, ncopy);
    cp->in_space = xeq(osid, &cp->space);
    return cp->in_space ? ONE_CTX_READ : ONE_CTX_SKIP;
}

/*
* Function: cp_object
*
* Description: The reader's call for each object (one_pkg_sink.object), for a
*              copy: an object of the source page's space is noted - its
*              identity, its JCID, where its property set lies in the source,
*              what it references (every entry, the null ones too: its property
*              set counts them all), how many object spaces, and a file data
*              object's bytes. A later declaration of an identity takes the
*              place of the earlier one, as it is the newer state of the
*              object. Past CP_OBJECTS_MAX objects none is noted any more
*              (cp->many). 1: go on - also where the zone had no room, which
*              cp->oom says.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       o          one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cp_object(void *user, const one_pkg_object *o)
{
    BLK_IN(o, one_pkg_object);
    ncopy *cp = (ncopy *) user;
    BLK_IN(cp, ncopy);
    size_t at, k, n = arr_count(&o->all);
    struct dsc64$descriptor bytes;
    one_xguid r;
    cobj c;
    int take = cp->in_space && !cp->oom && !cp->many, fresh = 0;
    if (take) {
        at = cp_find(cp, &o->key);
        fresh = at == cp->nobj;
        if (fresh && cp->nobj == CP_OBJECTS_MAX) cp->many = 1;
        take = !cp->many && cp_room(cp, &cp->refs, cp->nref, n) && (!fresh || cp_room(cp, &cp->objs, cp->nobj, 1)) &&
               (!o->blob.dsc64$q_length || cp_room(cp, &cp->blobs, cp->nblob, 1));
    }
    if (take) {
        mem_fill(&c, 0, sizeof c);
        mem_move(&c.key, &o->key, sizeof c.key);
        c.jcid = o->jcid;
        c.pset_at = (size_t) o->pset.stp;
        c.pset_len = (size_t) o->pset.cb;
        c.refs_at = cp->nref;
        c.nrefs = n;
        for (k = 0; k < n; k++) {
            arr_get(&r, sizeof r, &o->all, k);
            arr_put(&cp->refs, cp->nref++, &r, sizeof r);
        }
        c.ncells = o->ncells;
        if (o->blob.dsc64$q_length) {
            dsc64_part(&bytes, &o->blob, 0, o->blob.dsc64$q_length);
            arr_put(&cp->blobs, cp->nblob, &bytes, sizeof bytes);
            c.blob = ++cp->nblob;
        }
        arr_put(&cp->objs, at, &c, sizeof c);
        /* a new object is one more, and enters the index (which says
         * itself, in cp->oom, that it had no room) */
        if (fresh) {
            cp->nobj++;
            (void) cp_enter(cp, at);
        }
    }
    return 1;
}

/*
* Function: cp_take
*
* Description: Makes the copy of what cp has read: marks the page node page and
*              every object it reaches through its references as copied
*              (cobj.take), gives each its number under the request's GUID -
*              the page node PG_PAGE, the number a new page's node has, so that
*              the page manifest names it; the others from CP_OBJ on, in the
*              source's order -, writes their references anew with those
*              identities (a null one for one the source does not have), and
*              gives each file data object that has bytes a GUID of its own -
*              one random GUID, its first field counted up from file to file:
*              its BLOB is named by it, and its property set is the source's
*              with that GUID (a set without the property stays as it is). 1;
*              or 0 with the reason in w: ONE_E_GONE where the page node is not
*              in the source, ONE_E_UNSUPPORTED where an object that would be
*              copied references an object space.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       cp         ncopy *      -               IN/OUT
*       rnd        one_rand_fn  -               IN
*       page       one_xguid *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or cp is not a valid ncopy.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cp_take(pkw *w, ncopy *cp, one_rand_fn rnd, const one_xguid *page)
{
    BLK_IN(w, pkw);
    BLK_IN(cp, ncopy);
    struct dsc$descriptor_a todo;
    struct dsc64$descriptor sets, set, own, guid;
    uint8_t g[16];
    one_xguid r, none;
    cobj c, d;
    size_t start = cp_find(cp, page), top = 0, i, j, k, at = 0;
    uint64_t len = 0;
    uint32_t next = CP_OBJ, nfile = 0, first = 0;
    int ok;

    mem_fill(&none, 0, sizeof none);
    mem_fill(&c, 0, sizeof c);
    mem_fill(g, 0, sizeof g);
    arr_view(&todo, (void *) 0, sizeof(size_t), 0);
    if (start < cp->nobj) arr_get(&c, sizeof c, &cp->objs, start);
    ok = start < cp->nobj && c.jcid == JCID_PAGE_NODE;
    if (!ok) W_FAIL(w, ONE_E_GONE, "cobalt: the page to copy is not in its section any more");
    if (ok && !$VMS_STATUS_SUCCESS(arr_get1(&todo, sizeof(size_t), cp->nobj, cp->zone))) {
        W_FAIL(w, ONE_E_NOMEM, "out of memory");
        ok = 0;
    }
    if (ok) {
        /* what the page node reaches: each object once on the list */
        c.take = 1;
        arr_put(&cp->objs, start, &c, sizeof c);
        arr_set_sz(&todo, top++, start);
        while (top) {
            i = arr_sz(&todo, --top);
            arr_get(&c, sizeof c, &cp->objs, i);
            for (k = 0; k < c.nrefs; k++) {
                arr_get(&r, sizeof r, &cp->refs, c.refs_at + k);
                j = xnull(&r) ? cp->nobj : cp_find(cp, &r);
                if (j < cp->nobj) {
                    arr_get(&d, sizeof d, &cp->objs, j);
                    if (!d.take) {
                        d.take = 1;
                        arr_put(&cp->objs, j, &d, sizeof d);
                        arr_set_sz(&todo, top++, j);
                    }
                }
            }
        }
        arr_free1(&todo, cp->zone);
    }
    /* their numbers; none of them may reference an object space */
    for (i = 0; ok && i < cp->nobj; i++) {
        arr_get(&c, sizeof c, &cp->objs, i);
        if (c.take && c.ncells) {
            W_FAIL(w, ONE_E_UNSUPPORTED, "cobalt: an object of the page references an object space, which is not copied");
            ok = 0;
        } else if (c.take) {
            c.n = i == start ? (uint32_t) PG_PAGE : next++;
            arr_put(&cp->objs, i, &c, sizeof c);
        }
    }
    /* the references anew, and the files' own GUIDs and property sets */
    for (i = 0; ok && i < cp->nobj; i++) {
        arr_get(&c, sizeof c, &cp->objs, i);
        for (k = 0; c.take && k < c.nrefs; k++) {
            arr_get(&r, sizeof r, &cp->refs, c.refs_at + k);
            j = xnull(&r) ? cp->nobj : cp_find(cp, &r);
            mem_move(&r, &none, sizeof r);
            if (j < cp->nobj) {
                arr_get(&d, sizeof d, &cp->objs, j);
                if (d.take) xg_of(w, &r, d.n);
            }
            arr_put(&cp->refs, c.refs_at + k, &r, sizeof r);
        }
        if (c.take && (c.jcid & JCID_IS_FILE_DATA) && c.blob) {
            /* the files' GUIDs: one random GUID, its first field counted
             * up from file to file - each as unique as it, and a page of
             * many files needs no more random bytes than a page of one */
            if (!nfile && !w_guid(rnd, &g)) {
                W_FAIL(w, ONE_E_BADARG, "no random bytes for a new GUID");
                ok = 0;
            } else if (!cp_room(cp, &cp->sets, cp->nset, c.pset_len)) {
                W_FAIL(w, ONE_E_NOMEM, "out of memory");
                ok = 0;
            } else {
                dsc64_view(&guid, g, sizeof g);
                if (!nfile) first = rd_le32(&guid, 0);
                wr_le32(&guid, 0, first + nfile);
                nfile++;
                mem_move(c.file.guid, g, sizeof c.file.guid);
                c.file.n = 1u;
                c.has_file = 1;
                c.set_at = cp->nset;
                cp->nset += c.pset_len;
                arr_bytes(&sets, &cp->sets);
                dsc64_part(&own, &sets, c.set_at, c.pset_len);
                dsc64_part(&set, &cp->src, c.pset_at, c.pset_len);
                wr_set(&own, 0, &set);
                if (pset_value(&own, PRID_FDO_GUID, &at, &len) && len == sizeof g) wr_set(&own, at, &guid);
                arr_put(&cp->objs, i, &c, sizeof c);
            }
        }
    }
    return ok;
}

/*
* Function: one_pkg_copy_page
*
* Description: The Put Changes request that adds to the section read from the
*              cobalt answer file a page with the content of the page of source
*              whose object space is space and whose page node is page
*              (onepkg.h says what goes in and out; the comment "a page copied
*              into a section" what the request holds and why). The answer is
*              read as for a new page, the section node found and extended by a
*              page series (w_set_children); the source read (one_pkg_read,
*              cp_object), what the page node reaches made the copy (cp_take);
*              the page manifest, the page's metadata and its series made as a
*              new page's are (w_page_objects) - with the entity GUID the
*              source's metadata has where keep is set and it has one -; the
*              request sized, allocated in zone and written (w_emit_page).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       source     dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       page       one_xguid *         const           IN
*       title      dsc64$descriptor *  const           IN
*       keep       int                 -               IN
*       created    uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file, source
*               or title are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_copy_page(unsigned int zone, const struct dsc64$descriptor *file,
                               const struct dsc64$descriptor *source, one_rand_fn rnd, const one_xguid *space,
                               const one_xguid *page, const struct dsc64$descriptor *title, int keep, uint64_t created,
                               struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    DSC64_IN_OPT(source);
    DSC64_IN(title);
    static const one_pkg_sink sink = { cp_space, cp_object, NULL };
    pkw w;
    one_pkg_edit pe;
    struct dsc64$descriptor src, none, set;
    const struct dsc$descriptor *sw = NULL;
    npage *pg = (npage *) 0;
    ncopy *cp = (ncopy *) 0;
    wsplit sp;
    wspace s;
    wobj o;
    delem d;
    cobj c;
    one_xguid section, ser;
    uint8_t pguid[16], series[16];
    size_t i, sized, at = 0;
    uint64_t len = 0;
    int read;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !source || !rnd || !space || !page) {
        ONE_WHY(why, "no section, no page to copy, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if ((title->dsc64$q_length & 1u) || title->dsc64$q_length > PG_TITLE_MAX) {
        ONE_WHY(why, "a title of an odd number of bytes, or longer than 255 characters");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    dsc64_init(&none);
    /* the answer as a view of its own (as w_save) */
    dsc64_part(&src, file, 0, file->dsc64$q_length);
    if (!w_begin(&w, zone, &src, 1)) goto done;
    /* the root object space: the storage manifest's data root (2.7.1) */
    for (i = 0; i < w.p.nel; i++) {
        arr_get(&d, sizeof d, &w.p.el, i);
        if (d.type == DE_STORAGE_MANIFEST &&
            !so_each(&w.p, d.body, SO_DATA_ELEMENT, manifest_part, (void *) 0, (size_t *) 0)) {
            W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the storage manifest cannot be read");
            goto done;
        }
    }
    if (!w.p.has_data) { W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the answer names no root object space"); goto done; }
    /* the section node: the root space's content root ([MS-ONE] 2.1.14) */
    if (!w_root_of(&w, &w.p.data_cell.b, ROLE_CONTENT, &section)) goto done;
    mem_fill(&pe, 0, sizeof pe);
    blk_init(&pe.blk, one_pkg_edit_BID, sizeof pe);
    mem_move(&pe.osid, &w.p.data_cell.b, sizeof pe.osid);
    mem_move(&pe.key, &section, sizeof pe.key);
    dsc64_init(&pe.pset);
    /* the one edit as an array of one element (a view of pe, which lives
     * until the request is written) */
    arr_view(&w.ed, &pe, sizeof pe, 1);
    w.ned = 1;
    if (!$VMS_STATUS_SUCCESS(arr_get1(&w.sp, sizeof(wspace), 1, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&w.ob, sizeof(wobj), 1, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    pg = (npage *) zalloc(zone, sizeof(npage));
    cp = (ncopy *) zalloc(zone, sizeof(ncopy));
    if (!pg || !cp) { W_FAIL(&w, ONE_E_NOMEM, "out of memory"); goto done; }
    mem_fill(pg, 0, sizeof(npage));
    blk_init(&pg->blk, npage_BID, sizeof *pg);
    dsc64_init(&pg->pset);
    mem_fill(cp, 0, sizeof(ncopy));
    blk_init(&cp->blk, ncopy_BID, sizeof *cp);
    cp->zone = zone;
    dsc64_part(&cp->src, source, 0, source->dsc64$q_length);
    mem_move(&cp->space, space, sizeof cp->space);
    arr_view(&cp->objs, (void *) 0, sizeof(cobj), 0);
    arr_view(&cp->hix, (void *) 0, sizeof(size_t), 0);
    arr_view(&cp->refs, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&cp->sets, (void *) 0, 1, 0);
    arr_view(&cp->blobs, (void *) 0, sizeof(struct dsc64$descriptor), 0);
    mem_fill(&s, 0, sizeof s);
    mem_move(&s.osid, &w.p.data_cell.b, sizeof s.osid);
    arr_put(&w.sp, 0, &s, sizeof s);
    w.nsp = 1;
    if (!w_space(&w, 0)) {
        W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section's root object space cannot be read");
        goto done;
    }
    arr_get(&o, sizeof o, &w.ob, 0);
    if (!o.found) {
        W_FAIL(&w, ONE_E_CORRUPT, "cobalt: the section node is not in its space's current revision");
        goto done;
    }
    /* the request's GUIDs: its parts', its serial numbers', the page's and
     * its series' NotebookManagementEntityGuid */
    if (!w_guid(rnd, &w.gid) || !w_guid(rnd, &w.gser) || !w_guid(rnd, &pguid) || !w_guid(rnd, &series)) {
        W_FAIL(&w, ONE_E_BADARG, "no random bytes for a new GUID");
        goto done;
    }
    /* the source: the objects of the page's space, as a reader gets them */
    read = one_cobalt_is(source) ? one_pkg_read_cobalt(zone, source, &sink, cp, (one_pkg_stats *) 0, &sw)
                                 : one_pkg_read(zone, source, &sink, cp, (one_pkg_stats *) 0, &sw);
    if (cp->oom) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    if (!read) {
        W_FAIL(&w, ONE_E_CORRUPT, "the section the page is copied from cannot be read");
        goto done;
    }
    if (cp->many) {
        W_FAIL(&w, ONE_E_UNSUPPORTED, "the page has more objects than this server copies");
        goto done;
    }
    if (!cp_take(&w, cp, rnd, page)) goto done;
    /* a page that is moved keeps the GUID its metadata names it by */
    for (i = 0; keep && i < cp->nobj; i++) {
        arr_get(&c, sizeof c, &cp->objs, i);
        dsc64_part(&set, &cp->src, c.pset_at, c.pset_len);
        if (c.jcid == JCID_PAGE_META && pset_value(&set, PRID_ENTITY_GUID, &at, &len) && len == sizeof pguid) {
            rd_get(pguid, sizeof pguid, &set, at);
            keep = 0;
        }
    }
    /* the new series after the section's: its identity lives as long as
     * the split that points at it (sp.kids), until the request is written */
    xg_of(&w, &ser, PG_SERIES);
    arr_view(&sp.kids, &ser, sizeof ser, 1);
    if (!w_set_children(&w, &pg->pset, &pg->nref, KIDS_APPEND, (const one_xguid *) 0, &sp)) goto done;
    w_page_objects(&w, pg, title, &none, created, &pguid, &series);
    /* size, allocate, write */
    w.writing = 0;
    w_emit_page(&w, pg, cp, &sp);
    if (w.st != ONE_S_OK) goto done;
    sized = w.len;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&w.out, (uint64_t) sized, zone))) {
        W_FAIL(&w, ONE_E_NOMEM, "out of memory");
        goto done;
    }
    w.writing = 1;
    w_emit_page(&w, pg, cp, &sp);
    /* the writing pass wrote what the sizing pass counted: anything else is
     * this code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(w.st == ONE_S_OK && w.len != sized, "the two passes of the writer disagree");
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
    if (cp) {
        arr_free1(&cp->objs, zone);
        arr_free1(&cp->hix, zone);
        arr_free1(&cp->refs, zone);
        arr_free1(&cp->sets, zone);
        arr_free1(&cp->blobs, zone);
        mem_fill(&cp->blk, 0, sizeof cp->blk);
        zfree(zone, cp);
    }
    pk_free(&w.p);
    arr_free1(&w.el, zone);
    arr_free1(&w.wm, zone);
    arr_free1(&w.sp, zone);
    arr_free1(&w.ob, zone);
    if (w.st != ONE_S_OK && why) *why = w.p.why;
    return w.st;
}

/* ---- a page made a subpage, or a subpage a page ---------------------------------
 *
 * Increase Indent and Decrease Indent of the page list's menu (onepkg.h,
 * one_pkg_page_level). What a subpage is, in the sections SharePoint keeps
 * (110 seen, 458 page series their section nodes list): a page series is a
 * page with its subpages ([MS-ONE] 2.2.48) - every series that is listed
 * begins with a page of level 1, and the pages after it in the series have
 * the levels 2 and 3. A page's level is the PageLevel of its metadata, which
 * is kept twice: in the page's own object space, and in the section's root
 * space as an object its series references (MetaDataObjectsAboveGraphSpace)
 * - a copy of a page is one with the page's
 * NotebookManagementEntityGuid, not the one at the page's place: a series
 * can list more copies than pages. Of the 851 pages 71 have more than one
 * copy in their series - where OneNote wrote a new one, the one before it
 * stays listed, before the new one or after it - and 9 series list a copy
 * of a page they do not name (any more). Every copy a page's series lists of
 * the page says the page's level, for all pages seen.
 *
 * So a level is changed in the page's own metadata and in every copy of it
 * its series lists, in one request - whichever of the copies a reader
 * takes, it reads the page's level. (A copy is the page's by its GUID:
 * where another page of the series has the same one, nothing is changed.)
 * And where a page crosses between the levels 1 and 2 the series change
 * with it:
 *
 *   2 <-> 3   the page stays where it is, a subpage of its series: the two
 *             metadata objects again, each with the new level - a save of
 *             two property sets (one_pkg_put_changes);
 *   1 -> 2    the page, which heads a series, becomes a subpage of the page
 *             before it: the series before takes the pages and the copies
 *             of the page's series after its own, the section node lists
 *             the page's series no more;
 *   2 -> 1    the page becomes a page of its own: its series ends before
 *             it, a new series holds it and the pages after it, with every
 *             copy of theirs - a copy of no page that goes stays where it
 *             is -, and the section node lists the new series after the
 *             old one.
 *
 * Only the page named changes its level; the pages after it keep theirs.
 * A change that would leave a page more than one level below the page
 * before it is refused - a list no reader expects: a subpage of level 2
 * goes deeper only below another subpage, and becomes a page of its own
 * only if the page after it is not of level 3. The view offers a change by
 * the same rule (onemodel.c, one_doc_page_may_level), from the levels it
 * has; what decides is what is read here, of the section as the host has
 * it now.
 *
 * How it is written. A series node references object spaces, which no
 * rewriting of a property set in place does here (w_set_children refuses
 * such a node): a series that changes is declared again as a new object is
 * (nobj), under its own identity, with the properties a series has - the
 * spaces, its NotebookManagementEntityGuid, the time it was made, the
 * copies; a LastModifiedTime, where it has one, is the time of the change. A series
 * with a property this does not know is refused. The section's copy of the
 * page's metadata is declared again the same way, its property set the old
 * one with the new level in it; the page's own metadata likewise, in a
 * revision of the page's space that the same request carries (nchange.also,
 * w_emit_change). The section node is the node the change rewrites
 * (w_set_children). A series the section lists no more stays in the file,
 * as a deleted page's does. */
#define LV_PAGES_MAX   NSET_REFS   /* pages of one series, and copies it lists  */
#define LV_SERIES_MAX  4096u       /* page series a section's root space holds  */
#define LV_META_MAX    16384u      /* ... and copies of pages' metadata         */
#define LV_COPIES_MAX  16u         /* copies of one page's metadata its series
                                    * lists (5 at most in the sections seen)   */
#define PRID_LAST_MODIFIED_SERIES 0x14001D7Au   /* a series' LastModifiedTime    */

/* a page series as the root space declares it: where its property set is,
 * the object spaces it names (cells: nc of them from cells_at on) and the
 * copies of metadata it lists (refs: nm from metas_at on) */
typedef struct {
    one_xguid key;
    size_t    pset_at, pset_len;
    size_t    cells_at, nc;
    size_t    metas_at, nm;
} lseries;

/* a metadata object: its identity, where its property set is, how many
 * objects and spaces it references (a metadata object references none),
 * and - once it is looked for (lv_copies) - where in the image the value
 * of its PageLevel is */
typedef struct {
    one_xguid key;
    size_t    pset_at, pset_len;
    size_t    nrefs, ncells;
    size_t    level_at;
} lmeta;

/* a page that leaves its series for a new one, by the
 * NotebookManagementEntityGuid of its metadata, and whether a copy of that
 * metadata was found to go with it */
typedef struct {
    uint8_t g[16];
    int     seen;
} lent;

/* what a change of a page's level reads of its section. Handed to the
 * reader's callbacks, and it holds descriptors: a control block (dsc.h) */
typedef struct {
    blk_head  blk;               /* block id, length (dsc.h, "control blocks") */
    unsigned int zone;
    struct dsc64$descriptor src; /* the cobalt answer, a view                  */
    one_xguid root;              /* the section's root object space: the first
                                  * the reader hands on (has_root)             */
    int       has_root;
    one_xguid page;              /* the page's object space                    */
    int       in_root;           /* the reader is handing on the root space's  */
    size_t    in_page;           /* ... or the space of page in_page - 1 of
                                  * the page's series; 0: neither              */
    int       rooted;            /* the root space is read: the series is known */
    one_xguid section;           /* the section node ...                       */
    int       has_section;
    struct dsc$descriptor_a kids; size_t nkid;     /* one_xguid: ... and the
                                                    * series it lists          */
    struct dsc$descriptor_a ser; size_t nser;      /* lseries                  */
    struct dsc$descriptor_a cells; size_t ncell;   /* one_xguid: the spaces
                                                    * the series name          */
    struct dsc$descriptor_a refs; size_t nref;     /* one_xguid: the copies
                                                    * the series list          */
    struct dsc$descriptor_a metas; size_t nmeta;   /* lmeta: the root space's
                                                    * metadata objects         */
    size_t    r;                 /* the page's series: its place in ser ...    */
    size_t    at;                /* ... and the page's place in the series     */
    int       found;             /* a listed series names the page             */
    struct dsc$descriptor_a pages;                 /* lmeta: the own metadata
                                                    * of each page of the
                                                    * series (pset_len 0: not
                                                    * met)                     */
    int       oom;               /* the zone had no room                       */
    int       many;              /* more than this reads                       */
    /* what the request is made of - tables of the zone, not of the stack:
     * together they are more than a page of it, and for a frame that
     * large the compiler puts a call of the stack probe into the Windows
     * object, which this source does not have (test/os_calls.txt) */
    struct dsc$descriptor_a keys;                  /* one_xguid: the copies a
                                                    * series written anew
                                                    * lists (LV_PAGES_MAX)     */
    struct dsc$descriptor_a ents;                  /* lent: the pages that go
                                                    * to a new series
                                                    * (LV_PAGES_MAX)           */
    struct dsc$descriptor_a cps;                   /* lmeta: the copies of the
                                                    * page's metadata
                                                    * (LV_COPIES_MAX)          */
    struct dsc$descriptor_a edits;                 /* one_pkg_edit: a save of
                                                    * those and of the page's
                                                    * own (one more)           */
} nlevel;
#define nlevel_BID BLK$K_NLEVEL

/*
* Function: lv_room
*
* Description: 1 if the table a of the level change lv, used elements of which
*              are in use, has room for need more - made larger where it has
*              not. 0 if the zone has none (lv->oom is set).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       lv         nlevel *            -               IN/OUT
*       a          dsc$descriptor_a *  -               IN/OUT
*       used       size_t              -               IN
*       need       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_room(nlevel *lv, struct dsc$descriptor_a *a, size_t used, size_t need)
{
    BLK_IN(lv, nlevel);
    size_t room = arr_count(a), want = used + need;
    int ok = want <= room ||
             $VMS_STATUS_SUCCESS(arr_grow(a, want > room * 2u ? (want > 64u ? want : 64u) : room * 2u, lv->zone));
    if (!ok) lv->oom = 1;
    return ok;
}

/*
* Function: lv_series_of
*
* Description: The root space is read: finds, among the series the section node
*              lists, the one that names the page's object space - lv->r, the
*              page's place in it lv->at, lv->found - and makes the table of
*              that series' pages, one entry a page, none met yet. A series the
*              section node lists and the root space does not declare is passed
*              over.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lv         nlevel *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static void lv_series_of(nlevel *lv)
{
    BLK_IN(lv, nlevel);
    size_t k, j, c;
    one_xguid kid, sp;
    lseries s;
    lmeta none;
    lv->rooted = 1;
    for (k = 0; !lv->found && k < lv->nkid; k++) {
        arr_get(&kid, sizeof kid, &lv->kids, k);
        for (j = 0; !lv->found && j < lv->nser; j++) {
            arr_get(&s, sizeof s, &lv->ser, j);
            for (c = 0; xeq(&s.key, &kid) && !lv->found && c < s.nc; c++) {
                arr_get(&sp, sizeof sp, &lv->cells, s.cells_at + c);
                if (xeq(&sp, &lv->page)) {
                    lv->r = j;
                    lv->at = c;
                    lv->found = 1;
                }
            }
        }
    }
    if (lv->found) {
        arr_get(&s, sizeof s, &lv->ser, lv->r);
        mem_fill(&none, 0, sizeof none);
        if ($VMS_STATUS_SUCCESS(arr_get1(&lv->pages, sizeof(lmeta), s.nc, lv->zone))) {
            for (c = 0; c < s.nc; c++) arr_put(&lv->pages, c, &none, sizeof none);
        } else {
            lv->oom = 1;
        }
    }
}

/*
* Function: lv_space
*
* Description: The reader's call for each object space (one_pkg_sink.space),
*              for a change of a page's level: the section's root space - the
*              first space the reader hands on - is read, and of the others
*              those the page's series names, known once the root space is read
*              (lv_series_of), each for its page's own metadata; every other
*              space is passed over (ONE_CTX_SKIP).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_space(void *user, const one_xguid *osid)
{
    nlevel *lv = (nlevel *) user;
    BLK_IN(lv, nlevel);
    size_t c;
    one_xguid sp;
    lseries s;
    lv->in_page = 0;
    /* the root space is the first the reader hands on (pk_body: the
     * storage manifest's data root); a package that begins otherwise has
     * no section node there, and nothing is found */
    if (!lv->has_root) {
        mem_move(&lv->root, osid, sizeof lv->root);
        lv->has_root = 1;
    }
    lv->in_root = xeq(osid, &lv->root);
    if (!lv->in_root && !lv->rooted) lv_series_of(lv);
    if (!lv->in_root && lv->found && !lv->oom) {
        arr_get(&s, sizeof s, &lv->ser, lv->r);
        for (c = 0; !lv->in_page && c < s.nc; c++) {
            arr_get(&sp, sizeof sp, &lv->cells, s.cells_at + c);
            if (xeq(&sp, osid)) lv->in_page = c + 1u;
        }
    }
    return lv->in_root || lv->in_page ? ONE_CTX_READ : ONE_CTX_SKIP;
}

/*
* Function: lv_object
*
* Description: The reader's call for each object (one_pkg_sink.object), for a
*              change of a page's level. In the root space: the section node
*              and the series it lists, each series with the spaces it names
*              and the copies it lists, and every metadata object; a later
*              declaration of a series or a metadata object takes the place of
*              the earlier one. In the space of a page of the page's series:
*              the page's own metadata (the last one declared). More than
*              LV_SERIES_MAX series, LV_META_MAX metadata objects or
*              LV_PAGES_MAX pages or copies in a series: lv->many. 1: go on -
*              also where the zone had no room, which lv->oom says.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       o          one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_object(void *user, const one_pkg_object *o)
{
    BLK_IN(o, one_pkg_object);
    nlevel *lv = (nlevel *) user;
    BLK_IN(lv, nlevel);
    size_t k, at, n = arr_count(&o->refs), nc = arr_count(&o->spaces);
    one_xguid x;
    lseries s;
    lmeta m;
    int ok = !lv->oom && !lv->many;

    mem_fill(&m, 0, sizeof m);
    mem_move(&m.key, &o->key, sizeof m.key);
    m.pset_at = (size_t) o->pset.stp;
    m.pset_len = (size_t) o->pset.cb;
    m.nrefs = arr_count(&o->all);
    m.ncells = o->ncells;
    if (ok && lv->in_root && o->jcid == JCID_SECTION_NODE) {
        /* the section node: the series it lists, in the section's order */
        mem_move(&lv->section, &o->key, sizeof lv->section);
        lv->has_section = 1;
        lv->nkid = 0;
        if (n > LV_SERIES_MAX) lv->many = 1;
        for (k = 0; !lv->many && k < n && lv_room(lv, &lv->kids, lv->nkid, 1); k++) {
            arr_get(&x, sizeof x, &o->refs, k);
            arr_put(&lv->kids, lv->nkid++, &x, sizeof x);
        }
    } else if (ok && lv->in_root && o->jcid == JCID_PAGE_SERIES) {
        at = lv->nser;
        for (k = 0; at == lv->nser && k < lv->nser; k++) {
            arr_get(&s, sizeof s, &lv->ser, k);
            if (xeq(&s.key, &o->key)) at = k;
        }
        if (nc > LV_PAGES_MAX || n > LV_PAGES_MAX || (at == lv->nser && lv->nser == LV_SERIES_MAX)) lv->many = 1;
        if (!lv->many && lv_room(lv, &lv->cells, lv->ncell, nc) && lv_room(lv, &lv->refs, lv->nref, n) &&
            (at < lv->nser || lv_room(lv, &lv->ser, lv->nser, 1))) {
            mem_fill(&s, 0, sizeof s);
            mem_move(&s.key, &o->key, sizeof s.key);
            s.pset_at = m.pset_at;
            s.pset_len = m.pset_len;
            s.cells_at = lv->ncell;
            s.nc = nc;
            for (k = 0; k < nc; k++) {
                arr_get(&x, sizeof x, &o->spaces, k);
                arr_put(&lv->cells, lv->ncell++, &x, sizeof x);
            }
            s.metas_at = lv->nref;
            s.nm = n;
            for (k = 0; k < n; k++) {
                arr_get(&x, sizeof x, &o->refs, k);
                arr_put(&lv->refs, lv->nref++, &x, sizeof x);
            }
            arr_put(&lv->ser, at, &s, sizeof s);
            if (at == lv->nser) lv->nser++;
        }
    } else if (ok && lv->in_root && o->jcid == JCID_PAGE_META) {
        lmeta was;
        at = lv->nmeta;
        for (k = 0; at == lv->nmeta && k < lv->nmeta; k++) {
            arr_get(&was, sizeof was, &lv->metas, k);
            if (xeq(&was.key, &o->key)) at = k;
        }
        if (at == lv->nmeta && lv->nmeta == LV_META_MAX) lv->many = 1;
        if (!lv->many && (at < lv->nmeta || lv_room(lv, &lv->metas, lv->nmeta, 1))) {
            arr_put(&lv->metas, at, &m, sizeof m);
            if (at == lv->nmeta) lv->nmeta++;
        }
    } else if (ok && lv->in_page && o->jcid == JCID_PAGE_META) {
        arr_put(&lv->pages, lv->in_page - 1u, &m, sizeof m);
    }
    return 1;
}

/*
* Function: lv_meta
*
* Description: What a metadata object of the section says of its page: of the
*              property set at at..at+len of the cobalt answer the
*              NotebookManagementEntityGuid into *entity and the PageLevel into
*              *level, with where the level's four bytes lie in the set
*              (*level_at, from the set's start). 1, or 0 where the set has not
*              both, each of its size.
*
* Parameters:
*
*       Parameter              Datatype               const/volatile  Input/Output/Both
*       lv                     nlevel *               const           IN
*       m                      lmeta *                const           IN
*       uint8_t (*entity)[16]  uint8_t (*entity)[16]  -               IN
*       level                  uint32_t *             -               OUT
*       level_at               size_t *               -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_meta(const nlevel *lv, const lmeta *m, uint8_t (*entity)[16], uint32_t *level, size_t *level_at)
{
    BLK_IN(lv, nlevel);
    struct dsc64$descriptor set;
    size_t at = 0;
    uint64_t len = 0;
    int ok = m->pset_len != 0;
    if (ok) {
        dsc64_part(&set, &lv->src, m->pset_at, m->pset_len);
        ok = pset_value(&set, PRID_ENTITY_GUID, &at, &len) && len == sizeof *entity;
        if (ok) rd_get(*entity, sizeof *entity, &set, at);
        ok = ok && pset_value(&set, PRID_PAGE_LEVEL, &at, &len) && len == 4u;
        if (ok) {
            *level = rd_le32(&set, at);
            *level_at = at;
        }
    }
    return ok;
}

/*
* Function: lv_find
*
* Description: The metadata object of the section's root space whose identity
*              is key, as the level change lv read it, into *m. 1, or 0 where
*              the root space declares no such metadata object.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       lv         nlevel *     const           IN
*       key        one_xguid *  const           IN
*       m          lmeta *      -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_find(const nlevel *lv, const one_xguid *key, lmeta *m)
{
    BLK_IN(lv, nlevel);
    size_t j;
    lmeta x;
    int found = 0;
    for (j = 0; !found && j < lv->nmeta; j++) {
        arr_get(&x, sizeof x, &lv->metas, j);
        if (xeq(&x.key, key)) {
            mem_move(m, &x, sizeof *m);
            found = 1;
        }
    }
    return found;
}

/*
* Function: lv_copies
*
* Description: Adds to the table cps (lmeta elements, *n of them in use) the
*              copies the series s lists of the page whose
*              NotebookManagementEntityGuid is entity: every metadata object
*              among the series' copies that has that GUID and a PageLevel,
*              each once, with where its level is in the image (level_at). A
*              series can list several (see the comment above): each is written
*              with the new level. *odd is set where one of them references an
*              object or a space - a metadata object references none, and it is
*              declared again as one that does not. 1, or 0 where the table has
*              no room for one more.
*
* Parameters:
*
*       Parameter                    Datatype                     const/volatile  Input/Output/Both
*       lv                           nlevel *                     const           IN
*       s                            lseries *                    const           IN
*       const uint8_t (*entity)[16]  const uint8_t (*entity)[16]  -               IN
*       cps                          dsc$descriptor_a *           -               IN/OUT
*       n                            size_t *                     -               IN/OUT
*       odd                          int *                        -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_copies(const nlevel *lv, const lseries *s, const uint8_t (*entity)[16], struct dsc$descriptor_a *cps,
                     size_t *n, int *odd)
{
    BLK_IN(lv, nlevel);
    ARR_IN(cps);
    size_t k, j, la = 0;
    uint8_t e[16];
    uint32_t level = 0;
    one_xguid ref;
    lmeta m, have;
    int ok = 1, listed;
    for (k = 0; ok && k < s->nm; k++) {
        arr_get(&ref, sizeof ref, &lv->refs, s->metas_at + k);
        if (lv_find(lv, &ref, &m) && lv_meta(lv, &m, &e, &level, &la) && mem_eq(e, *entity, sizeof e)) {
            /* a copy the list names twice is one object: once */
            listed = 0;
            for (j = 0; j < *n; j++) {
                arr_get(&have, sizeof have, cps, j);
                if (xeq(&have.key, &m.key)) listed = 1;
            }
            if (m.nrefs || m.ncells) *odd = 1;
            ok = listed || *n < arr_count(cps);
            if (ok && !listed) {
                m.level_at = la;
                arr_put(cps, (*n)++, &m, sizeof m);
            }
        }
    }
    return ok;
}

/*
* Function: nobj_raw
*
* Description: Makes *o an object that is declared with a property set as it
*              stands: the JCID jcid, the identity key, the bytes of set - a
*              whole ObjectSpaceObjectPropSet that references nothing -, with
*              the four bytes at patch_at of it set to value (a metadata object
*              with another level). 1, or 0 where the set does not fit an
*              object's room.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          nobj *              -               IN/OUT
*       jcid       uint32_t            -               IN
*       key        one_xguid *         const           IN
*       set        dsc64$descriptor *  const           IN
*       patch_at   size_t              -               IN
*       value      uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if set is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nobj_raw(nobj *o, uint32_t jcid, const one_xguid *key, const struct dsc64$descriptor *set, size_t patch_at,
                    uint32_t value)
{
    DSC64_IN(set);
    struct dsc64$descriptor room;
    /* the object's room for a property set, and the set's length */
    size_t most = sizeof o->set, n = (size_t) set->dsc64$q_length;
    int ok = n <= most && patch_at + 4u <= n;
    mem_fill(o, 0, sizeof *o);
    o->jcid = jcid;
    mem_move(&o->key, key, sizeof o->key);
    if (ok) {
        dsc64_view(&room, o->set, sizeof o->set);
        wr_set(&room, 0, set);
        wr_le32(&room, patch_at, value);
        o->nset = (size_t) set->dsc64$q_length;
    }
    return ok;
}

/*
* Function: lv_series
*
* Description: Makes *o a page series declared anew: the identity key, the
*              object spaces cells[from..to) of the level change's table as
*              Cell IDs of the default context, the
*              NotebookManagementEntityGuid entity, the time made (a FILETIME)
*              as its TopologyCreationTimeStamp - the one it had, for a series
*              that is declared again under its identity - and, with t32 not 0,
*              t32 as its LastModifiedTime, and the copies keys (an array of
*              identities). 1, or 0 where it does not fit an object's room.
*
* Parameters:
*
*       Parameter                    Datatype                     const/volatile  Input/Output/Both
*       o                            nobj *                       -               OUT
*       lv                           nlevel *                     const           IN
*       key                          one_xguid *                  const           IN
*       from                         size_t                       -               IN
*       to                           size_t                       -               IN
*       const uint8_t (*entity)[16]  const uint8_t (*entity)[16]  -               IN
*       made                         uint64_t                     -               IN
*       t32                          uint32_t                     -               IN
*       keys                         dsc$descriptor_a *           const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lv_series(nobj *o, const nlevel *lv, const one_xguid *key, size_t from, size_t to,
                     const uint8_t (*entity)[16], uint64_t made, uint32_t t32, const struct dsc$descriptor_a *keys)
{
    BLK_IN(lv, nlevel);
    ARR_IN(keys);
    struct dsc$descriptor_a cells;
    cellid cell;
    size_t k;
    mem_fill(o, 0, sizeof *o);
    o->jcid = JCID_PAGE_SERIES;
    mem_move(&o->key, key, sizeof o->key);
    /* the spaces: one property that counts them all (nset_space counts one) */
    ARR_OF(cells, o->cells);
    if (to - from > NSET_REFS) {
        o->full = 1;
    } else {
        for (k = from; k < to; k++) {
            xg_const(&cell.a, &K_ROOT_DATA, 1u);
            arr_get(&cell.b, sizeof cell.b, &lv->cells, k);
            arr_put(&cells, o->ncells++, &cell, sizeof cell);
        }
        nset_u32(o, PRID_CHILD_SPACES, (uint32_t) (to - from));
    }
    nset_guid(o, PRID_ENTITY_GUID, entity);
    nset_u64(o, PRID_TOPOLOGY_TIME, made);
    if (t32) nset_u32(o, PRID_LAST_MODIFIED_SERIES, t32);
    nset_refs(o, PRID_META_ABOVE, keys);
    return nset_done(o);
}

/*
* Function: lv_open
*
* Description: What a change of a page's place among its section's page series
*              reads of the section (a change of its level, a page taken out of
*              a series of several): makes the control block *plv in zone, its
*              tables with their room, reads the cobalt answer file (lv_space,
*              lv_object) and finds the series that names the page whose object
*              space is space. ONE_S_OK with the series found (lv->r, lv->at);
*              ONE_E_NOMEM, ONE_E_CORRUPT, ONE_E_UNSUPPORTED (more series or
*              pages than this follows) or ONE_E_GONE (no series the section
*              lists names the page) with the reason in *why. *plv is given
*              back with lv_close in each case; it is NULL only where the zone
*              had no room for the block itself.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       space      one_xguid *         const           IN
*       plv        nlevel **           -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (taken out of one_pkg_page_level, for a page out of a series too)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int lv_open(unsigned int zone, const struct dsc64$descriptor *file, const one_xguid *space,
                            nlevel **plv, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    static const one_pkg_sink sink = { lv_space, lv_object, NULL };
    static const $DESCRIPTOR(y_mem, "out of memory");
    static const $DESCRIPTOR(y_many, "the section has more page series, or the series more pages, than this writer "
                                     "follows");
    static const $DESCRIPTOR(y_gone, "cobalt: no page series the section lists names the page any more");
    const struct dsc$descriptor *sw = NULL;
    unsigned int st = ONE_S_OK;
    nlevel *lv = (nlevel *) zalloc(zone, sizeof(nlevel));
    *plv = lv;
    if (!lv) {
        if (why) *why = &y_mem;
        return ONE_E_NOMEM;
    }
    mem_fill(lv, 0, sizeof(nlevel));
    blk_init(&lv->blk, nlevel_BID, sizeof *lv);
    lv->zone = zone;
    dsc64_part(&lv->src, file, 0, file->dsc64$q_length);
    mem_move(&lv->page, space, sizeof lv->page);
    arr_view(&lv->kids, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&lv->ser, (void *) 0, sizeof(lseries), 0);
    arr_view(&lv->cells, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&lv->refs, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&lv->metas, (void *) 0, sizeof(lmeta), 0);
    arr_view(&lv->pages, (void *) 0, sizeof(lmeta), 0);
    arr_view(&lv->keys, (void *) 0, sizeof(one_xguid), 0);
    arr_view(&lv->ents, (void *) 0, sizeof(lent), 0);
    arr_view(&lv->cps, (void *) 0, sizeof(lmeta), 0);
    arr_view(&lv->edits, (void *) 0, sizeof(one_pkg_edit), 0);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&lv->keys, sizeof(one_xguid), LV_PAGES_MAX, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&lv->ents, sizeof(lent), LV_PAGES_MAX, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&lv->cps, sizeof(lmeta), LV_COPIES_MAX, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&lv->edits, sizeof(one_pkg_edit), LV_COPIES_MAX + 1u, zone))) {
        st = ONE_E_NOMEM;
        if (why) *why = &y_mem;
    }
    /* the section: its root space, and the pages of the page's series */
    if (st == ONE_S_OK && !one_pkg_read_cobalt(zone, file, &sink, lv, (one_pkg_stats *) 0, &sw)) {
        st = ONE_E_CORRUPT;
        ONE_WHY(why, "cobalt: the section cannot be read");
        if (sw && why) *why = sw;
    }
    if (st == ONE_S_OK && !lv->rooted) lv_series_of(lv);
    if (st == ONE_S_OK && lv->oom) { st = ONE_E_NOMEM; if (why) *why = &y_mem; }
    if (st == ONE_S_OK && lv->many) { st = ONE_E_UNSUPPORTED; if (why) *why = &y_many; }
    if (st == ONE_S_OK && (!lv->has_section || !lv->found)) { st = ONE_E_GONE; if (why) *why = &y_gone; }
    return st;
}

/*
* Function: lv_close
*
* Description: Gives back what lv_open made: the tables of the control block lv
*              and the block itself, to the zone it names.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lv         nlevel *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if lv is not a
*               valid nlevel.
*               Can give the memory of lv back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (taken out of one_pkg_page_level, for a page out of a series too)
*
* Copyright: (C) Bruli, 2026
*
*/
static void lv_close(nlevel *lv)
{
    BLK_IN(lv, nlevel);
    unsigned int zone = lv->zone;
    arr_free1(&lv->kids, zone);
    arr_free1(&lv->ser, zone);
    arr_free1(&lv->cells, zone);
    arr_free1(&lv->refs, zone);
    arr_free1(&lv->metas, zone);
    arr_free1(&lv->pages, zone);
    arr_free1(&lv->keys, zone);
    arr_free1(&lv->ents, zone);
    arr_free1(&lv->cps, zone);
    arr_free1(&lv->edits, zone);
    /* no block any more, before its memory goes back (dsc.h) */
    mem_fill(&lv->blk, 0, sizeof lv->blk);
    zfree(zone, lv);
}

/*
* Function: ch_also
*
* Description: Gives the change ch a second object space, space, whose current
*              revision the request builds on too (w->sp, element 1: w_space
*              finds its cell and that revision), with room for cap objects
*              that are declared anew in it (ch->also; w_emit_change writes
*              them). 1, or 0 with the reason in w.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       w          pkw *        -               IN/OUT
*       ch         nchange *    -               IN/OUT
*       space      one_xguid *  const           IN
*       cap        size_t       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if w is not a
*               valid pkw or ch is not a valid nchange.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ch_also(pkw *w, nchange *ch, const one_xguid *space, size_t cap)
{
    BLK_IN(w, pkw);
    BLK_IN(ch, nchange);
    wspace s;
    int ok = $VMS_STATUS_SUCCESS(arr_grow(&w->sp, 2u, w->p.zone)) &&
             $VMS_STATUS_SUCCESS(arr_get1(&ch->also, sizeof(nobj), cap, w->p.zone));
    if (!ok) W_FAIL(w, ONE_E_NOMEM, "out of memory");
    if (ok) {
        mem_fill(&s, 0, sizeof s);
        mem_move(&s.osid, space, sizeof s.osid);
        arr_put(&w->sp, 1, &s, sizeof s);
        w->nsp = 2;
        ok = w_space(w, 1);
        if (!ok) W_FAIL(w, ONE_E_CORRUPT, "cobalt: the page's object space cannot be read");
    }
    return ok;
}

/*
* Function: one_pkg_page_level
*
* Description: The Put Changes request that makes the page whose object space
*              is space a level deeper (deeper) or a level less deep, in the
*              section read from the cobalt answer file (onepkg.h; the comment
*              "a page made a subpage, or a subpage a page" says what is
*              written and why). The section's root space and the own metadata
*              of the pages of the page's series are read (lv_space,
*              lv_object); the page's level and where it stands in its series
*              say which of the three changes it is, and the copies of its
*              metadata its series lists are found (lv_copies). Between the
*              levels 2 and 3: the copies and the page's own metadata saved
*              with the new level (one_pkg_put_changes). Between 1 and 2: the
*              section node's list (w_set_children), the series that change and
*              the copies declared anew (lv_series, nobj_raw), and the page's
*              own metadata in a revision of its space (ch_also).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       deeper     int                 -               IN
*       now        uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_page_level(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                                const one_xguid *space, int deeper, uint64_t now, struct dsc64$descriptor *out,
                                const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    static const $DESCRIPTOR(y_mem, "out of memory");
    static const $DESCRIPTOR(y_many, "the two series have more pages, or list more copies, than this writer "
                                     "follows");
    static const $DESCRIPTOR(y_meta, "the page's metadata, or the section's copy of it, does not say the page's "
                                     "level where this writer changes it");
    static const $DESCRIPTOR(y_copies, "the section lists more copies of the page's metadata than this writer "
                                       "follows");
    static const $DESCRIPTOR(y_twice, "another page of the series, or a copy the series before it lists, has the "
                                      "page's GUID: whose level a copy says cannot be told");
    static const $DESCRIPTOR(y_place, "the page does not stand in its series where a page of its level stands: "
                                      "its level is not changed");
    static const $DESCRIPTOR(y_end, "the page is at the level asked for already, or cannot go further");
    static const $DESCRIPTOR(y_first, "the section's first page has no page before it to be a subpage of");
    static const $DESCRIPTOR(y_below, "the page after it would be two levels below it");
    static const $DESCRIPTOR(y_above, "the page would be two levels below the page before it");
    nlevel *lv = (nlevel *) 0;
    nchange *ch = (nchange *) 0;
    pkw w;
    one_pkg_edit pe;
    struct dsc$descriptor_a edits, keys, two, cps, ents;
    struct dsc64$descriptor set, sset, pm, pp;
    one_xguid two_[2], ref, have, newkey;
    lseries s, sa;
    lmeta pb, pn, cp;
    lent e;
    wsplit sp;
    uint8_t ent[16], sent[16], nent[16], cent[16];
    uint32_t level = 0, nlev = 0, to = 0, t32;
    uint64_t secs = now / FT_PER_SECOND, len = 0, made = now;
    size_t lat = 0, nlat = 0, k, j, kpos, at = 0, nk = 0, tail = 0, from, ncp = 0, before = 0, total = 0, off = 0, ne = 0;
    unsigned int st = ONE_S_OK;
    int merge = 0, split = 0, had_lm, odd = 0, hit;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space) {
        ONE_WHY(why, "no section, no page, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    t32 = secs > FT_TO_1980 && secs - FT_TO_1980 < 0xFFFFFFFFull ? (uint32_t) (secs - FT_TO_1980) : 0u;
    dsc64_init(&pm);
    dsc64_init(&pp);
    mem_fill(&sp, 0, sizeof sp);
    mem_fill(&s, 0, sizeof s);
    mem_fill(&sa, 0, sizeof sa);
    mem_fill(&pb, 0, sizeof pb);
    /* the section: its series, and the pages of the page's series */
    st = lv_open(zone, file, space, &lv, why);
    if (!lv) return st;
    arr_head(&cps, &lv->cps, st == ONE_S_OK ? LV_COPIES_MAX : 0u);
    arr_head(&ents, &lv->ents, st == ONE_S_OK ? LV_PAGES_MAX : 0u);
    if (st == ONE_S_OK) {
        /* the page's series and its own metadata, which references
         * nothing */
        arr_get(&s, sizeof s, &lv->ser, lv->r);
        at = lv->at;
        arr_get(&pb, sizeof pb, &lv->pages, at);
        if (!lv_meta(lv, &pb, &ent, &level, &lat) || pb.nrefs || pb.ncells) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        }
    }
    if (st == ONE_S_OK) {
        /* which change: by the page's level and where it stands. A page of
         * level 1 heads its series, a subpage does not */
        if ((level == 1u) != (at == 0u)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_place;
        } else if (deeper ? level >= 3u : level <= 1u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_end;
        } else {
            to = deeper ? level + 1u : level - 1u;
            merge = deeper && level == 1u;
            split = !deeper && level == 2u;
        }
    }
    /* where the series the page heads stands in the section's list, and
     * the series before it, which takes its pages */
    kpos = lv->nkid;
    for (k = 0; st == ONE_S_OK && kpos == lv->nkid && k < lv->nkid; k++) {
        arr_get(&ref, sizeof ref, &lv->kids, k);
        if (xeq(&ref, &s.key)) kpos = k;
    }
    if (st == ONE_S_OK && merge) {
        from = lv->nser;
        if (kpos > 0u && kpos < lv->nkid) {
            arr_get(&ref, sizeof ref, &lv->kids, kpos - 1u);
            for (j = 0; from == lv->nser && j < lv->nser; j++) {
                arr_get(&sa, sizeof sa, &lv->ser, j);
                if (xeq(&sa.key, &ref)) from = j;
            }
        }
        if (from == lv->nser) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = kpos == 0u ? &y_first : &y_place;
        } else if (sa.nc + s.nc > LV_PAGES_MAX || sa.nm + s.nm > LV_PAGES_MAX) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_many;
        }
    }
    if (st == ONE_S_OK && deeper && level == 2u) {
        /* a subpage goes a level deeper below a subpage only: not two
         * levels below the page before it, which is a page of its series
         * (a subpage does not head one) */
        arr_get(&pn, sizeof pn, &lv->pages, at - 1u);
        if (!lv_meta(lv, &pn, &nent, &nlev, &nlat)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        } else if (nlev < 2u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_above;
        }
    }
    if (st == ONE_S_OK && split && at + 1u < s.nc) {
        /* the page after it stays its subpage: not two levels below */
        arr_get(&pn, sizeof pn, &lv->pages, at + 1u);
        if (!lv_meta(lv, &pn, &nent, &nlev, &nlat)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        } else if (nlev > 2u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_below;
        }
    }
    /* The copies of the page's metadata are found by the page's GUID, so
     * they are the page's only where nothing else has that GUID: no other
     * page of its series - their own metadata is read - and, where the
     * series before takes the page, no copy that series lists (its pages
     * are not read; neither OneNote's way of parting a series nor this
     * one's leaves a page's copy behind in the series before). Two pages
     * under one GUID are not what a section has; where it is so, nothing
     * is changed */
    for (j = 0; st == ONE_S_OK && j < s.nc; j++) {
        arr_get(&pn, sizeof pn, &lv->pages, j);
        if (j != at && lv_meta(lv, &pn, &nent, &nlev, &nlat) && mem_eq(nent, ent, sizeof ent)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_twice;
        }
    }
    if (st == ONE_S_OK && merge && (!lv_copies(lv, &sa, &ent, &cps, &before, &odd) || before)) {
        st = ONE_E_UNSUPPORTED;
        if (why) *why = &y_twice;
    }
    if (st == ONE_S_OK) {
        /* the copies its own series lists: one at least. Each is written
         * with the new level; each references nothing */
        odd = 0;
        if (!lv_copies(lv, &s, &ent, &cps, &ncp, &odd)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_copies;
        } else if (!ncp || odd) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        }
    }

    if (st == ONE_S_OK && !merge && !split) {
        /* between the levels 2 and 3: the copies and the page's own
         * metadata saved with the new level, nothing else - each its
         * property set with four bytes changed, which references what it
         * did. The copies' sets one after the other in one piece of memory */
        for (k = 0; k < ncp; k++) {
            arr_get(&cp, sizeof cp, &cps, k);
            total += cp.pset_len;
        }
        dsc64_part(&sset, &lv->src, pb.pset_at, pb.pset_len);
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(&pm, total, zone)) ||
            !$VMS_STATUS_SUCCESS(dsc64_get1(&pp, sset.dsc64$q_length, zone))) {
            st = ONE_E_NOMEM;
            if (why) *why = &y_mem;
        } else {
            wr_set(&pp, 0, &sset);
            wr_le32(&pp, lat, to);
            arr_head(&edits, &lv->edits, ncp + 1u);
            for (k = 0; k <= ncp; k++) {
                one_pkg_edit *ed = (one_pkg_edit *) arr_ref(&edits, k, sizeof(one_pkg_edit));
                mem_fill(ed, 0, sizeof *ed);
                blk_init(&ed->blk, one_pkg_edit_BID, sizeof *ed);
                if (k < ncp) {
                    arr_get(&cp, sizeof cp, &cps, k);
                    dsc64_part(&set, &lv->src, cp.pset_at, cp.pset_len);
                    wr_set(&pm, off, &set);
                    wr_le32(&pm, off + cp.level_at, to);
                    mem_move(&ed->osid, &lv->root, sizeof ed->osid);
                    mem_move(&ed->key, &cp.key, sizeof ed->key);
                    ed->pset_old.stp = (uint64_t) cp.pset_at;
                    ed->pset_old.cb = (uint64_t) cp.pset_len;
                    dsc64_part(&ed->pset, &pm, off, cp.pset_len);
                    off += cp.pset_len;
                } else {
                    mem_move(&ed->osid, &lv->page, sizeof ed->osid);
                    mem_move(&ed->key, &pb.key, sizeof ed->key);
                    ed->pset_old.stp = (uint64_t) pb.pset_at;
                    ed->pset_old.cb = (uint64_t) pb.pset_len;
                    dsc64_part(&ed->pset, &pp, 0, pp.dsc64$q_length);
                }
            }
            st = one_pkg_put_changes(zone, file, &edits, rnd, out, why);
        }
    } else if (st == ONE_S_OK) {
        /* between the levels 1 and 2: the section node, the series, the
         * copies - in the root space - and the page's own metadata in its
         * space, one request */
        arr_head(&keys, &lv->keys, LV_PAGES_MAX);
        ARR_OF(two, two_);
        dsc64_part(&sset, &lv->src, s.pset_at, s.pset_len);
        if (ch_begin(&w, &pe, &ch, zone, file, rnd, &lv->root, &lv->section, 2u + ncp) &&
            ch_also(&w, ch, &lv->page, 1u)) {
            int ok;
            nobj *o0 = nobj_at(&ch->obj, 0), *o1 = nobj_at(&ch->obj, 1);
            nobj *oa = nobj_at(&ch->also, 0);
            if (merge) {
                /* the series before: its pages and copies, then those of
                 * the page's series - the spaces put together at the end
                 * of the table, which lv_series reads a stretch of; a
                 * copy both list is listed once */
                dsc64_part(&set, &lv->src, sa.pset_at, sa.pset_len);
                had_lm = pset_value(&set, PRID_LAST_MODIFIED_SERIES, &nlat, &len);
                /* the series keeps the time it was made: listing a page
                 * more does not make it anew (in the sections seen, 55 of
                 * the 64 series of several pages are older than one of
                 * their pages' copies) */
                if (pset_value(&set, PRID_TOPOLOGY_TIME, &nlat, &len) && len == 8u) made = rd_le64(&set, nlat);
                ok = pset_value(&set, PRID_ENTITY_GUID, &nlat, &len) && len == sizeof sent &&
                     lv_room(lv, &lv->cells, lv->ncell, sa.nc + s.nc);
                if (ok) rd_get(sent, sizeof sent, &set, nlat);
                from = lv->ncell;
                for (k = 0; ok && k < sa.nc + s.nc; k++) {
                    arr_get(&ref, sizeof ref, &lv->cells, k < sa.nc ? sa.cells_at + k : s.cells_at + (k - sa.nc));
                    arr_put(&lv->cells, lv->ncell++, &ref, sizeof ref);
                }
                for (k = 0; ok && k < sa.nm + s.nm; k++) {
                    arr_get(&ref, sizeof ref, &lv->refs, k < sa.nm ? sa.metas_at + k : s.metas_at + (k - sa.nm));
                    hit = 0;
                    for (j = 0; j < nk; j++) {
                        arr_get(&have, sizeof have, &keys, j);
                        if (xeq(&have, &ref)) hit = 1;
                    }
                    if (!hit) arr_put(&keys, nk++, &ref, sizeof ref);
                }
                arr_head(&keys, &keys, nk);
                ok = ok && lv_series(o0, lv, &sa.key, from, lv->ncell, &sent, made, had_lm ? t32 : 0u, &keys);
                ch->nobj = 1;
                /* the section node without the page's series */
                arr_head(&sp.kids, &two, 0);
            } else {
                /* the page's series up to the page, and a new one from the
                 * page on. Every copy of a page that goes - found by the
                 * page's own NotebookManagementEntityGuid - goes with it,
                 * in the order the copies have; one that is no such
                 * page's stays where it is */
                had_lm = pset_value(&sset, PRID_LAST_MODIFIED_SERIES, &nlat, &len);
                /* the page's series keeps the time it was made; the new
                 * one is made now */
                if (pset_value(&sset, PRID_TOPOLOGY_TIME, &nlat, &len) && len == 8u) made = rd_le64(&sset, nlat);
                ok = pset_value(&sset, PRID_ENTITY_GUID, &nlat, &len) && len == sizeof sent && w_guid(rnd, &nent);
                if (ok) rd_get(sent, sizeof sent, &sset, nlat);
                xg_of(&w, &newkey, ch->next++);
                for (j = at; ok && j < s.nc; j++) {
                    arr_get(&pn, sizeof pn, &lv->pages, j);
                    mem_fill(&e, 0, sizeof e);
                    ok = lv_meta(lv, &pn, &e.g, &nlev, &nlat);
                    if (ok) arr_put(&ents, ne++, &e, sizeof e);
                }
                /* a page that stays under the GUID of one that goes: whose
                 * copies go could not be told */
                for (j = 0; ok && j < at; j++) {
                    arr_get(&pn, sizeof pn, &lv->pages, j);
                    if (lv_meta(lv, &pn, &cent, &nlev, &nlat)) {
                        for (k = 0; k < ne; k++) {
                            arr_get(&e, sizeof e, &ents, k);
                            if (mem_eq(e.g, cent, sizeof cent)) ok = 0;
                        }
                    }
                }
                for (k = 0; ok && k < s.nm; k++) {
                    arr_get(&ref, sizeof ref, &lv->refs, s.metas_at + k);
                    hit = 0;
                    if (lv_find(lv, &ref, &cp) && lv_meta(lv, &cp, &cent, &nlev, &nlat)) {
                        for (j = 0; j < ne; j++) {
                            arr_get(&e, sizeof e, &ents, j);
                            if (mem_eq(e.g, cent, sizeof cent)) {
                                hit = 1;
                                e.seen = 1;
                                arr_put(&ents, j, &e, sizeof e);
                            }
                        }
                    }
                    if (hit) {
                        /* with the new series: after the copies the table
                         * holds, where lv_series reads a stretch too */
                        ok = lv_room(lv, &lv->refs, lv->nref, 1);
                        if (ok) arr_put(&lv->refs, lv->nref++, &ref, sizeof ref);
                        if (ok) tail++;
                    } else {
                        arr_put(&keys, nk++, &ref, sizeof ref);
                    }
                }
                /* every page that goes has a copy that goes with it */
                for (j = 0; ok && j < ne; j++) {
                    arr_get(&e, sizeof e, &ents, j);
                    ok = e.seen;
                }
                arr_head(&keys, &keys, nk);
                ok = ok && lv_series(o0, lv, &s.key, s.cells_at, s.cells_at + at, &sent, made, had_lm ? t32 : 0u, &keys);
                arr_tail(&keys, &lv->refs, lv->nref - tail);
                arr_head(&keys, &keys, tail);
                ok = ok && lv_series(o1, lv, &newkey, s.cells_at + at, s.cells_at + s.nc, &nent, now, had_lm ? t32 : 0u,
                                     &keys);
                ch->nobj = 2;
                /* the section node: the new series after the page's */
                arr_put(&two, 0, &s.key, sizeof s.key);
                arr_put(&two, 1, &newkey, sizeof newkey);
                arr_head(&sp.kids, &two, 2);
            }
            /* every copy of the page's metadata with the new level, after
             * the series; the page's own in its space */
            for (k = 0; ok && k < ncp; k++) {
                arr_get(&cp, sizeof cp, &cps, k);
                dsc64_part(&set, &lv->src, cp.pset_at, cp.pset_len);
                ok = nobj_raw(nobj_at(&ch->obj, ch->nobj), JCID_PAGE_META, &cp.key, &set, cp.level_at, to);
                if (ok) ch->nobj++;
            }
            dsc64_part(&set, &lv->src, pb.pset_at, pb.pset_len);
            ok = ok && nobj_raw(oa, JCID_PAGE_META, &pb.key, &set, lat, to);
            ch->nalso = 1;
            if (!ok && lv->oom) {
                W_FAIL(&w, ONE_E_NOMEM, "out of memory");
            } else if (!ok) {
                W_FAIL(&w, ONE_E_UNSUPPORTED, "a page series of the section is not one this writer declares anew");
            } else if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_ONE, &s.key, &sp)) {
                ch_finish(&w, ch, &sp, out);
            }
        }
        st = ch_end(&w, ch, out, why);
    }
    if (pm.dsc64$pq_pointer) dsc64_free1(&pm, zone);
    if (pp.dsc64$pq_pointer) dsc64_free1(&pp, zone);
    lv_close(lv);
    return st;
}

/* ---- a page taken out of a page series of several ------------------------------
 *
 * Delete in the page list's menu, for a page that shares its page series: a
 * subpage, or a page that has subpages (onepkg.h, one_pkg_page_out). A page
 * that is alone in its series goes with the series, off the section node's
 * list (one_pkg_remove on that node); here the series stays and is declared
 * anew without the page - as a change of a page's level declares one anew
 * (above), from what the same reading gives (lv_open).
 *
 * No other page's level changes, so what is left must be a list a reader
 * expects by itself - every series beginning at level 1, no page more than
 * one level below the page before it, as in all 458 series seen:
 *
 *   a subpage    its series again, without the page's object space and
 *                without every copy of its metadata the series lists (found
 *                by the page's NotebookManagementEntityGuid). Refused where
 *                the page after it would then stand two levels below the
 *                page before it;
 *   a page with  the pages after it keep their levels and so become the
 *   subpages     subpages of the page before it: the series before takes
 *                them, with the copies of both but the page's, and the
 *                section node lists the page's series no more. Refused for
 *                the section's first page, whose subpages have no page
 *                before them.
 *
 * The page's own object space stays in the file, listed by nothing, as a
 * deleted page's does in the sections SharePoint keeps. A series keeps the
 * time it was made; its LastModifiedTime, where it has one, is the time of
 * the change. The section node is declared again in either case - with the
 * list it had where the series stays -, as the node whose revision the
 * request is built on (ch_begin). */

/*
* Function: one_pkg_page_out
*
* Description: The Put Changes request that takes the page whose object space
*              is space out of a page series that names several pages, in the
*              section read from the cobalt answer file (onepkg.h; the comment
*              above says what is written and why). The section's root space
*              and the own metadata of the pages of the page's series are read
*              (lv_open); where the page stands in its series says which of the
*              two changes it is. A subpage: its series declared anew without
*              it and without the copies of its metadata (lv_series), the
*              section node again with its list (w_set_children). A page with
*              subpages: the series before declared anew with the pages after
*              the page and the copies of both but the page's, the section node
*              without the page's series.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       rnd        one_rand_fn         -               IN
*       space      one_xguid *         const           IN
*       now        uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page out of a series of several)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_pkg_page_out(unsigned int zone, const struct dsc64$descriptor *file, one_rand_fn rnd,
                              const one_xguid *space, uint64_t now, struct dsc64$descriptor *out,
                              const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    static const $DESCRIPTOR(y_many, "the two series have more pages, or list more copies, than this writer "
                                     "follows");
    static const $DESCRIPTOR(y_meta, "the page's metadata does not say its GUID and its level");
    static const $DESCRIPTOR(y_alone, "the page is alone in its page series: the series goes with it, off the "
                                      "section's list");
    static const $DESCRIPTOR(y_place, "the page, or the page after it, does not stand in its series where a page "
                                      "of its level stands");
    static const $DESCRIPTOR(y_twice, "another page of the series has the page's GUID: which copies of metadata "
                                      "are the page's cannot be told");
    static const $DESCRIPTOR(y_below, "the page after it would be two levels below the page before it");
    static const $DESCRIPTOR(y_first, "the section's first page has subpages: no page is before them to be "
                                      "subpages of");
    nlevel *lv = (nlevel *) 0;
    nchange *ch = (nchange *) 0;
    pkw w;
    one_pkg_edit pe;
    struct dsc$descriptor_a keys, one;
    struct dsc64$descriptor set;
    one_xguid one_[1], ref, have;
    lseries s, sa, keep;
    lmeta pb, pn, cp;
    wsplit sp;
    uint8_t ent[16], sent[16], oent[16];
    uint32_t level = 0, plev = 0, nlev = 0, t32;
    uint64_t secs = now / FT_PER_SECOND, len = 0, made = now;
    size_t lat = 0, nlat = 0, k, j, kpos, at = 0, nk = 0, from = 0;
    unsigned int st = ONE_S_OK;
    int head = 0, had_lm, hit, ok;

    if (!out) { ONE_WHY(why, "no place for the request"); return ONE_E_BADARG; }
    dsc64_init(out);
    if (!file || !rnd || !space) {
        ONE_WHY(why, "no section, no page, or no random source for new GUIDs");
        return ONE_E_BADARG;
    }
    if (!one_cobalt_is(file)) { ONE_WHY(why, "not an answer of MS-FSSHTTPB (cobalt)"); return ONE_E_BADARG; }
    t32 = secs > FT_TO_1980 && secs - FT_TO_1980 < 0xFFFFFFFFull ? (uint32_t) (secs - FT_TO_1980) : 0u;
    mem_fill(&sp, 0, sizeof sp);
    mem_fill(&s, 0, sizeof s);
    mem_fill(&sa, 0, sizeof sa);
    mem_fill(&pb, 0, sizeof pb);
    /* the section: its series, and the pages of the page's series */
    st = lv_open(zone, file, space, &lv, why);
    if (!lv) return st;
    if (st == ONE_S_OK) {
        /* the page's series, and its own metadata for its GUID and level */
        arr_get(&s, sizeof s, &lv->ser, lv->r);
        at = lv->at;
        arr_get(&pb, sizeof pb, &lv->pages, at);
        head = at == 0u;
        if (s.nc < 2u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_alone;
        } else if (!lv_meta(lv, &pb, &ent, &level, &lat)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        } else if ((level == 1u) != head) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_place;
        }
    }
    /* the copies of the page's metadata are found by the page's GUID: they
     * are the page's only where no other page of the series has it */
    for (j = 0; st == ONE_S_OK && j < s.nc; j++) {
        arr_get(&pn, sizeof pn, &lv->pages, j);
        if (j != at && lv_meta(lv, &pn, &oent, &nlev, &nlat) && mem_eq(oent, ent, sizeof ent)) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_twice;
        }
    }
    if (st == ONE_S_OK && !head && at + 1u < s.nc) {
        /* a subpage: the page after it stands behind the page before it
         * then - not two levels below that one */
        arr_get(&pn, sizeof pn, &lv->pages, at - 1u);
        ok = lv_meta(lv, &pn, &oent, &plev, &nlat);
        arr_get(&pn, sizeof pn, &lv->pages, at + 1u);
        ok = ok && lv_meta(lv, &pn, &oent, &nlev, &nlat);
        if (!ok) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_meta;
        } else if (nlev > plev + 1u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_below;
        }
    }
    if (st == ONE_S_OK && head) {
        /* a page with subpages: the page after it is its subpage, of level
         * 2, and the series before it - there is one - takes the subpages */
        arr_get(&pn, sizeof pn, &lv->pages, 1u);
        kpos = lv->nkid;
        for (k = 0; kpos == lv->nkid && k < lv->nkid; k++) {
            arr_get(&ref, sizeof ref, &lv->kids, k);
            if (xeq(&ref, &s.key)) kpos = k;
        }
        from = lv->nser;
        if (kpos > 0u && kpos < lv->nkid) {
            arr_get(&ref, sizeof ref, &lv->kids, kpos - 1u);
            for (j = 0; from == lv->nser && j < lv->nser; j++) {
                arr_get(&sa, sizeof sa, &lv->ser, j);
                if (xeq(&sa.key, &ref)) from = j;
            }
        }
        if (!lv_meta(lv, &pn, &oent, &nlev, &nlat) || nlev != 2u) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_place;
        } else if (from == lv->nser) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = kpos == 0u ? &y_first : &y_place;
        } else if (sa.nc + s.nc > LV_PAGES_MAX || sa.nm + s.nm > LV_PAGES_MAX) {
            st = ONE_E_UNSUPPORTED;
            if (why) *why = &y_many;
        }
    }

    if (st == ONE_S_OK) {
        /* the series that is declared anew: the page's own without the
         * page, or the one before it with the pages after the page */
        mem_move(&keep, head ? &sa : &s, sizeof keep);
        arr_head(&keys, &lv->keys, LV_PAGES_MAX);
        ARR_OF(one, one_);
        if (ch_begin(&w, &pe, &ch, zone, file, rnd, &lv->root, &lv->section, 1u)) {
            nobj *o0 = nobj_at(&ch->obj, 0);
            dsc64_part(&set, &lv->src, keep.pset_at, keep.pset_len);
            had_lm = pset_value(&set, PRID_LAST_MODIFIED_SERIES, &nlat, &len);
            /* it keeps the time it was made (as where a level changes) */
            if (pset_value(&set, PRID_TOPOLOGY_TIME, &nlat, &len) && len == 8u) made = rd_le64(&set, nlat);
            ok = pset_value(&set, PRID_ENTITY_GUID, &nlat, &len) && len == sizeof sent &&
                 lv_room(lv, &lv->cells, lv->ncell, sa.nc + s.nc);
            if (ok) rd_get(sent, sizeof sent, &set, nlat);
            /* its object spaces, put together at the end of the table,
             * which lv_series reads a stretch of: those of the series
             * before, where that one takes the rest, and the page's series'
             * but the page's own */
            from = lv->ncell;
            for (k = 0; ok && head && k < sa.nc; k++) {
                arr_get(&ref, sizeof ref, &lv->cells, sa.cells_at + k);
                arr_put(&lv->cells, lv->ncell++, &ref, sizeof ref);
            }
            for (k = 0; ok && k < s.nc; k++) {
                arr_get(&ref, sizeof ref, &lv->cells, s.cells_at + k);
                if (k != at) arr_put(&lv->cells, lv->ncell++, &ref, sizeof ref);
            }
            /* its copies likewise, each once - but those of the page's
             * metadata: every copy the page's series lists under the
             * page's GUID */
            for (k = 0; ok && k < (head ? sa.nm : 0u) + s.nm; k++) {
                size_t ns = head ? sa.nm : 0u;
                arr_get(&ref, sizeof ref, &lv->refs, k < ns ? sa.metas_at + k : s.metas_at + (k - ns));
                hit = k >= ns && lv_find(lv, &ref, &cp) && lv_meta(lv, &cp, &oent, &nlev, &nlat) &&
                      mem_eq(oent, ent, sizeof ent);
                for (j = 0; j < nk; j++) {
                    arr_get(&have, sizeof have, &keys, j);
                    if (xeq(&have, &ref)) hit = 1;
                }
                if (!hit) arr_put(&keys, nk++, &ref, sizeof ref);
            }
            arr_head(&keys, &keys, nk);
            ok = ok && lv_series(o0, lv, &keep.key, from, lv->ncell, &sent, made, had_lm ? t32 : 0u, &keys);
            ch->nobj = 1;
            /* the section node: without the page's series where the series
             * before took its pages, else with the list it had */
            arr_put(&one, 0, &s.key, sizeof s.key);
            arr_head(&sp.kids, &one, head ? 0u : 1u);
            if (!ok && lv->oom) {
                W_FAIL(&w, ONE_E_NOMEM, "out of memory");
            } else if (!ok) {
                W_FAIL(&w, ONE_E_UNSUPPORTED, "a page series of the section is not one this writer declares anew");
            } else if (w_set_children(&w, &ch->pset, &ch->nref, KIDS_ONE, &s.key, &sp)) {
                ch_finish(&w, ch, &sp, out);
            }
        }
        st = ch_end(&w, ch, out, why);
    }
    lv_close(lv);
    return st;
}
