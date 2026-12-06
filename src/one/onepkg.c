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
typedef struct { unsigned char blob; one_xguid key; uint64_t part; one_xguid blobid; } gdecl;
typedef struct {
    uint32_t  kind;              /* SO_OBJ_DATA, SO_EXCLUDED or SO_BLOB_REF  */
    size_t    refs;              /* its Extended GUID array (count first)    */
    size_t    cells;             /* its Cell ID array (count first)          */
    size_t    data;              /* SO_OBJ_DATA: its bytes ...               */
    size_t    len;               /*   ... and their length                   */
    one_xguid blob;              /* SO_BLOB_REF: the Object Data BLOB        */
} gdata;
/* an object of the space being read, for the order of the spaces after it:
 * where its references and cell references are (decoded again when needed) */
typedef struct { one_xguid key; size_t refs; size_t cells; } pobj;

typedef struct {
    struct dsc64$descriptor file; /* the image: a view of the caller's      */
    const uint8_t *d;            /* its bytes and its length, as onestore's
                                  * one_bytes / one_len give them: every read
                                  * is at an offset checked against n        */
    size_t         n;
    unsigned int   zone;
    const one_pkg_sink *sink;
    void          *user;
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cur_init(const pk *p, cur *c, size_t at, size_t end)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_le(const pk *p, cur *c, unsigned k)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_bytes(const pk *p, cur *c, uint8_t *out, size_t k)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t c_cu64(const pk *p, cur *c)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_xguid(const pk *p, cur *c, one_xguid *g)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_serial(const pk *p, cur *c)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void c_cell(const pk *p, cur *c, cellid *x)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t c_count(const pk *p, cur *c)
{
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
*   Date        Author      Implementor  What was changed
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
*   Date        Author      Implementor  What was changed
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
*   Date        Author      Implementor  What was changed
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
* Side effects: Can give the memory of arr back (it is empty then).
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void *grow(const pk *p, void *arr, size_t *cap, size_t n, size_t size)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int soh_read(const pk *p, size_t off, soh *h)
{
    cur c;
    uint64_t v, len = 0;
    mem_fill(h, 0, sizeof *h);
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int so_skip(const pk *p, const soh *h, unsigned depth, size_t *next)
{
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
* Side effects: Calls fn, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int so_each(pk *p, size_t pos, uint32_t end_type, so_fn fn, void *ctx, size_t *after)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int index_map(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int manifest_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int index_elem(pk *p, const soh *h, void *ctx)
{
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
    if (e.type == DE_STORAGE_INDEX) return so_each(p, e.body, SO_DATA_ELEMENT, index_map, (void *) 0, (size_t *) 0);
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static const delem *find_elem(const pk *p, const one_xguid *id, uint32_t type)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_head_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_head(pk *p, const delem *e, rhead *r)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static const delem *find_rev(pk *p, const one_xguid *rev)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_decl(pk *p, const soh *h, void *ctx)
{
    cur c;
    gdecl g;
    void *t;
    (void) ctx;
    if (h->type != SO_OBJ_DECL && h->type != SO_BLOB_DECL) return 1;
    mem_fill(&g, 0, sizeof g);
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void skip_xguids(const pk *p, cur *c)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static void skip_cells(const pk *p, cur *c)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_datum(pk *p, const soh *h, void *ctx)
{
    cur c;
    gdata g;
    void *t;
    (void) ctx;
    if (h->type != SO_OBJ_DATA && h->type != SO_EXCLUDED && h->type != SO_BLOB_REF) return 1;
    mem_fill(&g, 0, sizeof g);
    g.kind = h->type;
    cur_init(p, &c, h->at, h->at + h->len);
    g.refs = c.at;
    skip_xguids(p, &c);
    g.cells = c.at;
    skip_cells(p, &c);
    if (h->type == SO_OBJ_DATA) {
        /* a Binary Item: its length, then its bytes, which must lie within
         * this stream object */
        uint64_t len = c_cu64(p, &c);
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int group_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Binary Item length stripped (as SharePoint writes it)
*
* Copyright: (C) Bruli, 2026
*
*/
static int blob_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int frag_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int piece_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *found)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int find_blob(pk *p, const one_xguid *id, struct dsc64$descriptor *out, int *pieced)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t find_part(const pk *p, const one_xguid *key, uint64_t part, int blob, uint32_t kind)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_refs(pk *p, size_t at, size_t end, size_t *count)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (the pages a page series names)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_cells(pk *p, size_t at, size_t end, size_t *count)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int enqueue_cell(pk *p, const cellid *x)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       BLOB by either identity, or from fragments
*   2026-12-06  Bruli       Claude       The object spaces it references handed on
*
* Copyright: (C) Bruli, 2026
*
*/
static int emit_object(pk *p, size_t i)
{
    const gdecl *dcl = &p->gd[i];
    const gdata *dat = &p->gv[i];
    one_pkg_object o;
    size_t j, nrefs, nspaces, k;
    void *t;

    j = find_part(p, &dcl->key, PART_JCID, 0, SO_OBJ_DATA);
    if (j == (size_t) -1 || p->gv[j].len < 4) return 1;
    mem_fill(&o, 0, sizeof o);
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
*       p          pk *      -               OUT
*       e          delem *   const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_group(pk *p, const delem *e)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rev_body_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cur_part(pk *p, const soh *h, void *ctx)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int walk_from(pk *p, size_t start, unsigned char *seen)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*
* Copyright: (C) Bruli, 2026
*
*/
static int order_cells(pk *p)
{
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
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Default context first (SharePoint keeps versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_cell(pk *p, const cellid *x)
{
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
*   Date        Author      Implementor  What was changed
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
*   Date        Author      Implementor  What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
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
