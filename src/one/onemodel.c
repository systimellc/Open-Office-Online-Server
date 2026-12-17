/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onemodel.c - build the OneNote object model (onemodel.h) from the raw
 * [MS-ONESTORE] reader (onestore.c).
 *
 * The build is two phases, both over the caller's vmsrt zone. Phase one walks
 * the store once and collects three tables: the revision's global id table
 * (CompactID index -> GUID), every object (its identity, type, decoded text,
 * picture reference, ink span, position and the identities it references), and
 * the file-data map (GUID -> embedded blob). Phase two starts at each page
 * object and follows those references into a one_node tree. The split is why a
 * page can be assembled even though its child objects are written before it:
 * everything is in hand before the tree is walked.
 *
 * Why identities are resolved as objects are found, not later. A reference is a
 * CompactID, meaningful only through the global id table of the revision it is
 * in; that table is rebuilt at each GlobalIdTableStart. Resolving an object's
 * own id and the ids it points at while that table is current is what keeps a
 * multi-revision file correct - do it afterwards and the table has moved on.
 *
 * Which revision of a page is read. An object space (a page, or the section)
 * keeps a list of revision manifests, and not all of them are the page as it
 * is now: some are the page's history, filed under another context, and some
 * were replaced by a later one. The format's rule ([MS-ONESTORE] 2.1.12) is
 * that the LAST manifest or role declaration in the list that claims the
 * default context with revision role 1 names the current revision; and a
 * revision may depend on an earlier one (ridDependent), in which case it is
 * that revision's objects with its own declarations laid over them (2.1.9).
 * So each revision manifest list is read twice: a scan that finds the current
 * revision and marks its dependency chain "live", then the content walk,
 * which takes only the live manifests, oldest first, and lets a later
 * declaration of an object replace an earlier one. Everything else in the
 * list - history, superseded revisions - is not read at all. This is what
 * makes a revision appended by the writer (onerev.c) the page a reopen shows.
 *
 * No C library, vmsrt throughout: copies and compares are mem_move / mem_eq /
 * mem_fill (LIB$MOVC5), memory is zalloc from the zone, text is a STR$
 * descriptor. Big structures are never assigned or zero-initialised with "={0}"
 * (the compiler would emit memcpy/memset); they are zalloc'd and mem_fill'd.
 */
#include "onemodel.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "onerev.h"   /* the revision writer one_doc_save drives */
#include "onepkg.h"   /* the server packaging, read into the same model */

/* OneNote object types and the properties we read ([MS-ONE] 2.2 / 2.3). */
#define JCID_PAGE         0x0006000Bu
#define JCID_TITLE        0x0006002Cu
#define JCID_OUTLINE      0x0006000Cu
#define JCID_OUTLINE_ELEM 0x0006000Du
#define JCID_RICH_TEXT    0x0006000Eu
#define JCID_IMAGE        0x00060011u
#define JCID_INK          0x00060014u
#define JCID_INK_STROKE   0x00020047u   /* one stroke of ink (onemodel.h, one_stroke) */
#define JCID_INK_PEN      0x00120048u   /*   the properties it refers to: the pen      */
#define JCID_PAGE_META    0x00020030u   /* jcidPageMetaData: a page's listing entry */
/* A section's own objects, which say which pages it has and in which order:
 * the section node's children are page series, and a page series names the
 * object spaces of its pages, in the order the section lists them ([MS-ONE]
 * 2.2: jcidSectionNode, jcidPageSeriesNode, ChildGraphSpaceElementNodes). A
 * file SharePoint keeps also holds the spaces of pages that are no longer in
 * the section - deleted, moved, or left from an earlier state of it - which
 * no current page series names (section_pages). */
#define JCID_SECTION      0x00060007u   /* jcidSectionNode                    */
#define JCID_PAGE_SERIES  0x00060008u   /* jcidPageSeriesNode                 */
#define JCID_SECTION_META 0x00020031u   /* jcidSectionMetaData: its colour    */
#define PRID_TEXT_UNICODE 0x1C001C22u   /* RichEditTextUnicode (UTF-16)       */
#define PRID_TEXT_ASCII   0x1C003498u   /* TextExtendedAscii (one byte a char) */
#define PRID_TEXT_RUN_IDX 0x1C001E12u   /* TextRunIndex: run boundaries (CPs) */
#define PRID_CACHED_TITLE 0x1C001CF3u   /* CachedTitleString (UTF-16), page metadata */
#define PRID_ENTITY_GUID  0x1C001C30u   /* NotebookManagementEntityGuid (16 bytes)   */
#define PRID_POS_X        0x14001C14u   /* OffsetFromParentHoriz, half-inches */
#define PRID_POS_Y        0x14001C15u   /* OffsetFromParentVert,  half-inches */
#define PRID_WIDTH        0x14001C1Bu   /* LayoutMaxWidth,        half-inches */
#define PRID_HEIGHT       0x14001C1Cu   /* LayoutMaxHeight,       half-inches */
#define PRID_MARGIN_X     0x14001D0Fu   /* PageMarginOriginX, half-inches ([MS-ONE] 2.3.59) */
#define PRID_MARGIN_Y     0x14001D10u   /* PageMarginOriginY, half-inches ([MS-ONE] 2.3.60) */
#define PRID_PAGE_LEVEL   0x14001DFFu   /* PageLevel: 1 a page, 2 its subpage, 3 that one's
                                         * (a page's metadata) */
#define PRID_SECTION_COLOUR 0x14001CBEu /* the section's colour, a COLORREF (0x00BBGGRR) -
                                         * in its jcidSectionMetaData; read from real
                                         * sections, which OneNote Online draws in it */
/* Ink. [MS-ONE] does not describe these: the ids and what they hold were
 * read from real sections and checked against OneNote Online's drawing of
 * the same page (onemodel.h, one_stroke). */
#define PRID_INK_PATH     0x1C00340Bu   /* a stroke's path (one_stroke says how it reads) */
#define PRID_INK_DIMS     0x1C00340Au   /* the path's dimensions, 32 bytes each           */
#define PRID_INK_WIDTH    0x1400340Cu   /* pen tip width,  HIMETRIC (float)               */
#define PRID_INK_HEIGHT   0x1400340Du   /* pen tip height, HIMETRIC (float)               */
#define PRID_INK_COLOUR   0x1400340Fu   /* pen colour, a COLORREF                          */
#define PRID_INK_TIP      0x0C003412u   /* pen tip: 0 round, 1 rectangle                   */
#define PRID_INK_TRANSP   0x0C003414u   /* transparency, 0 opaque .. 255                   */
#define PRID_INK_SCALE_X  0x14001C46u   /* an ink container's scale in x (float)           */
#define PRID_INK_SCALE_Y  0x14001C47u   /*   ... and in y                                  */
#define PRID_FDO_GUID     0x1C00343Eu   /* FileDataObject_GUID: a file data
                                         * object's identity in the server
                                         * packaging ([MS-ONESTORE] 2.7.6)  */

/* an object identity: its GUID and n (an ExtendedGUID, [MS-ONESTORE] 2.5.1) */
typedef struct { uint8_t guid[16]; uint32_t n; } eguid;
typedef struct { uint32_t index; uint8_t guid[16]; } gident;
/* a file data object's bytes, by its GUID. In a desktop file blob is a
 * FileDataStoreObject, whose file follows a 36-byte header; in the server
 * packaging the bytes are an Object Data BLOB, held as a view (bytes): of
 * the image, or of a block of the zone put together from fragments
 * (onepkg.h) - raw is set and blob is not used. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    uint8_t  guid[16];
    one_fcr  blob;
    unsigned char raw;
    struct dsc64$descriptor bytes;
} filedata;
#define filedata_BID BLK$K_FILEDATA

/* a build-time object: everything phase one learns about one object */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    eguid    key;
    uint32_t jcid;
    /* decoded UTF-8: a 64-bit string in the document's zone (LIB$GET_VM_64).
     * 64-bit because a run's text has no length limit of its own - a
     * paragraph pasted from a long document is one run - and a 32-bit
     * descriptor would hold 65535 bytes of it and no more (onemodel.h) */
    struct dsc64$descriptor text;
    unsigned char text_unicode;   /* text came from RichEditTextUnicode, which
                                   * wins over TextExtendedAscii ([MS-ONE]
                                   * 2.2.23) in whichever order they come */
    uint8_t  img[16];
    int      has_img;
    size_t   ink_off;             /* a stroke's path: its place in the image ... */
    size_t   ink_len;             /*   ... and its length; has_ink says if any    */
    int      has_ink;
    /* ink besides the path (onemodel.h, one_stroke): what a pen object says
     * of the pen and of the path's dimensions, what a container says of its
     * scale; ink_has says which of them the file gave (INK_HAS_*) */
    float    ink_w, ink_h;        /* tip size, HIMETRIC                          */
    uint32_t ink_colour;          /* a COLORREF                                  */
    uint8_t  ink_transp, ink_tip;
    float    ink_sx, ink_sy;      /* a container's scale                         */
    uint8_t  ink_ndim;            /* the path's dimensions ...                   */
    uint8_t  ink_ix, ink_iy;      /*   ... which of them are X and Y ...         */
    double   ink_ux, ink_uy;      /*   ... and HIMETRIC per unit of each         */
    unsigned ink_has;
    one_rect margin;              /* a page's PageMarginOriginX/Y, in .x/.y      */
    one_rect pos;
    eguid   *kids;
    size_t   nkids;
    /* the object spaces it references (its OSIDs, or the package's Cell
     * IDs), in their order: a page series' pages */
    eguid   *spaces;
    size_t   nspaces;
    uint32_t level;               /* a page's metadata: PageLevel, 0 = not given */
    uint32_t colour;              /* a section's metadata: its colour ...       */
    int      has_colour;          /*   ... if it gives one                       */
    /* where the object comes from - carried to the node for the revision
     * writer (see one_node in onemodel.h for what each is for) */
    uint32_t space;               /* 1-based index of its object space, 0 = none */
    one_fcr  group;               /* the object group list that declares it     */
    size_t   decl_off;            /* its declaration FileNode ...               */
    uint16_t decl_id;             /*   ... and that node's FileNodeID           */
    one_fcr  pset;                /* its property set                           */
    /* byte offsets of editable property values in the source image (0 = the
     * property was absent) */
    uint32_t src_text_off, src_text_len;
    unsigned char src_text_ascii; /* that value is TextExtendedAscii (one byte
                                   * a character), not RichEditTextUnicode   */
    uint32_t src_pos_off[4];      /* x, y, w, h floats */
    uint32_t run_max;             /* largest TextRunIndex position, 0 = one run */
    /* page metadata only (jcidPageMetaData): the cached title's value bytes
     * and the GUID that names the page across object spaces */
    uint32_t meta_title_off, meta_title_len;
    uint8_t  entity[16];
    int      has_entity;
} bobj;
#define bobj_BID BLK$K_BOBJ

/* bobj.ink_has: which of the ink values the file gave */
#define INK_HAS_W      0x01u
#define INK_HAS_H      0x02u
#define INK_HAS_COLOUR 0x04u
#define INK_HAS_TRANSP 0x08u
#define INK_HAS_TIP    0x10u
#define INK_HAS_SX     0x20u
#define INK_HAS_SY     0x40u
#define INK_HAS_DIMS   0x80u

/* A page metadata object, kept for the save. OneNote does not read a page's
 * title for its page list from the title's text: it keeps a copy - the
 * CachedTitleString - in a jcidPageMetaData object, and it keeps that object
 * twice: once in the page's own object space (a root object of the page) and
 * once in the SECTION's object space, hung off the page series, so the list
 * of pages can be shown without opening any page. The two are different
 * objects; what ties them to each other, and to the page, is that they carry
 * the same NotebookManagementEntityGuid. A title edit has to update both
 * copies, or the page would open with one title and be listed under another. */
typedef struct {
    uint32_t space;               /* 1-based object space index                 */
    eguid    key;                 /* the object's identity: in the packaging it
                                   * is how the writer finds the object, and in
                                   * either form it tells one queued object
                                   * from another                               */
    one_fcr  group;               /* as for a node: where it is declared ...    */
    size_t   decl_off;
    uint16_t decl_id;
    one_fcr  pset;
    uint32_t title_off, title_len;/* CachedTitleString value bytes (0 = absent) */
    uint8_t  entity[16];
    int      has_entity;
} bmeta;

/* A revision manifest as the scan of a revision manifest list sees it: its
 * identity, the revision it depends on (all zero = none) and whether it is
 * part of the current revision's dependency chain. */
typedef struct { uint8_t rid[20]; uint8_t dep[20]; unsigned char live; } brev;

/* An object space's current revision - what the writer needs to append the
 * next one: the revision manifest list, the current revision's id (the new
 * revision's dependency) and its root objects, each as the 24 bytes of a
 * RootObjectReference3FND (oidRoot 20, RootRole 4). */
typedef struct {
    one_fcr  revlist;
    uint8_t  rid[20];
    uint8_t  roots[ONE_REV_ROOTS_MAX][24];
    uint32_t nroots;
    eguid    osid;           /* the space's identity, as an object that
                              * references the space names it              */
    int      has_osid;
} bspace;

typedef struct {
    unsigned int    zone;
    const onestore *s;
    gident  *gid;  size_t ngid, capgid;
    bobj    *objs; size_t nobj, capobj;
    /* an index of objs by identity (obj_index): open addressing, each entry
     * an index into objs plus 1 (0 = free), at most half full; the objects
     * from nhashed on are not in it yet */
    size_t  *hix;  size_t caphix, nhashed;
    filedata *fd;  size_t nfd, capfd;
    /* the revision manifest list being read (scratch, reused per list) */
    brev    *revs; size_t nrev, caprev;
    uint8_t  active[20];      /* rid last named for (default context, role 1) */
    int      has_active;
    size_t   revk;            /* manifests passed so far in the content walk  */
    int      skip;            /* inside a manifest that is not live           */
    /* every object space read, kept for the document */
    bspace  *spaces; size_t nspace, capspace;
    uint32_t space;           /* 1-based index of the space being read, 0 outside one */
    one_fcr  group;           /* the object group list being read (cb 0 outside one)  */
    size_t   last_revref;     /* fnd_off of the one revision-manifest-list reference
                               * of the current object space that counts (its last) */
    eguid    osml_osid;       /* the identity of the object space whose manifest
                               * list is being walked (its reference names it)    */
    int      has_osml_osid;
    int depth;
    int oom;          /* sticky: a zalloc failed, the parse is abandoned */
    one_doc_info info;   /* what the reading met (one_doc_info_get)      */
} builder;

struct one_doc {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    unsigned int zone;
    one_node   **pages;
    size_t       npage;
    struct dsc64$descriptor src;  /* the borrowed source image, a view (save
                                   * copies it and appends; node offsets are
                                   * offsets into it)                        */
    bspace        *spaces;   /* the object spaces, indexed by node->src_space-1 */
    size_t         nspace;
    bmeta         *metas;    /* every page metadata object (cached titles)      */
    size_t         nmeta;
    unsigned char *levels;   /* each page's level, 1 a page, 2 and 3 subpages   */
    uint32_t       colour;   /* the section's colour, ONE_NO_COLOUR if none     */
    one_doc_info   info;     /* what the reading met                            */
};
#define one_doc_BID BLK$K_ONE_DOC

/* ---- small readers (explicit byte loops, like the rest of the tree) ------ */

/*
* Function: rd32
*
* Description: The little-endian 32-bit number at p, read a byte at a time.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}
/*
* Function: rd64
*
* Description: The little-endian 64-bit number at p, read a byte at a time.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t rd64(const uint8_t *p) { return (uint64_t) rd32(p) | ((uint64_t) rd32(p + 4) << 32); }
/*
* Function: rd_f32
*
* Description: The little-endian IEEE single at p, copied byte by byte into a
*              float (the file's order is the machine's on every target this is
*              built for).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static float    rd_f32(const uint8_t *p) { float f; mem_move(&f, p, 4); return f; }

/* ---- identity resolution and the object table --------------------------- */

/*
* Function: resolve_cid
*
* Description: a CompactID (n in the low 8 bits, table index in the high 24)
*              through the current global id table ([MS-ONESTORE] 2.2.2)
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  const           IN
*       cid        uint32_t   -               IN
*       out        eguid *    -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int resolve_cid(const builder *b, uint32_t cid, eguid *out)
{
    uint32_t n = cid & 0xFF, idx = cid >> 8, i;
    for (i = 0; i < b->ngid; i++)
        if (b->gid[i].index == idx) { mem_move(out->guid, b->gid[i].guid, 16); out->n = n; return 1; }
    return 0;
}

/*
* Function: key_hash
*
* Description: The hash of an object identity for the builder's index (FNV-1a
*              over the GUID's 16 bytes and the number's four, byte by byte).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       k          eguid *   const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the object index is hashed)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t key_hash(const eguid *k)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < 16; i++) { h ^= k->guid[i]; h *= 16777619u; }
    for (i = 0; i < 4; i++) { h ^= (uint8_t) (k->n >> (8u * i)); h *= 16777619u; }
    return (size_t) h;
}

/*
* Function: hix_put
*
* Description: Enter object i of the builder into its index. An identity
*              already there keeps its entry: the first object of an identity
*              is the one a look-up finds, as when the table was searched from
*              its start.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       i          size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the object index is hashed)
*
* Copyright: (C) Bruli, 2026
*
*/
static void hix_put(builder *b, size_t i)
{
    const eguid *k = &b->objs[i].key;
    size_t m = b->caphix - 1, h;
    for (h = key_hash(k) & m; b->hix[h]; h = (h + 1) & m) {
        const bobj *o = &b->objs[b->hix[h] - 1];
        if (o->key.n == k->n && mem_eq(o->key.guid, k->guid, 16)) return;
    }
    b->hix[h] = i + 1;
}

/*
* Function: obj_index
*
* Description: The index of the object with the id k (GUID and number) in the
*              builder's table of objects, or (size_t) -1 if it is not there.
*
*              Why an index. A section from SharePoint can hold tens of
*              thousands of objects (one of 23 MB: 78 000), and the build looks
*              an identity up for every object declared and every reference
*              followed. A search of the table from its start made that
*              quadratic - 20 seconds to open that section, nearly all of it
*              here. The index is a hash table kept beside the table: objects
*              are only ever added at its end, and a slot keeps its identity
*              (claim_slot sets it, and a slot reused for a later declaration
*              is reused for the same identity), so the index is brought up to
*              date at each look-up by entering the objects added since the
*              last one, and rebuilt when it would be more than half full. If
*              memory for it runs out the build is failing anyway (b->oom).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       k          eguid *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Hashed: no longer a search from the start
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t obj_index(builder *b, const eguid *k)
{
    size_t m, h;
    if (b->nhashed < b->nobj) {
        if ((b->nobj + 1u) * 2u > b->caphix) {
            size_t nc = b->caphix ? b->caphix : 4096u, *nh;
            while ((b->nobj + 1u) * 2u > nc) nc *= 2u;
            nh = (size_t *) zalloc(b->zone, nc * sizeof(size_t));
            if (!nh) { b->oom = 1; return (size_t) -1; }
            mem_fill(nh, 0, nc * sizeof(size_t));
            if (b->hix) zfree(b->zone, b->hix);
            b->hix = nh;
            b->caphix = nc;
            b->nhashed = 0;          /* every object entered again, in order */
        }
        for (; b->nhashed < b->nobj; b->nhashed++) hix_put(b, b->nhashed);
    }
    if (!b->caphix) return (size_t) -1;
    m = b->caphix - 1;
    for (h = key_hash(k) & m; b->hix[h]; h = (h + 1) & m) {
        size_t i = b->hix[h] - 1;
        if (b->objs[i].key.n == k->n && mem_eq(b->objs[i].key.guid, k->guid, 16)) return i;
    }
    return (size_t) -1;
}

/*
* Function: obj_slot
*
* Description: A fresh object slot of the builder b, zeroed and with a valid
*              empty text descriptor; the table grows by doubling. NULL on OOM
*              (b->oom set).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Empty 64-bit text descriptor in a new slot
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*
* Copyright: (C) Bruli, 2026
*
*/
static bobj *obj_slot(builder *b)
{
    if (b->nobj == b->capobj) {
        size_t nc = b->capobj ? b->capobj * 2 : 1024;
        bobj *na = (bobj *) zalloc(b->zone, nc * sizeof(bobj));
        if (!na) { b->oom = 1; return (bobj *) 0; }
        if (b->objs) { mem_move(na, b->objs, b->nobj * sizeof(bobj)); zfree(b->zone, b->objs); }
        b->objs = na;
        b->capobj = nc;
    }
    {
        bobj *o = &b->objs[b->nobj++];
        mem_fill(o, 0, sizeof *o);
        blk_init(&o->blk, bobj_BID, sizeof *o);
        /* zero bytes are not an empty 64-bit descriptor (its two marks):
         * the text is made a valid empty one before anything can read it */
        dsc64_init(&o->text);
        return o;
    }
}

/* ---- embedded files ----------------------------------------------------- */

/*
* Function: find_fd
*
* Description: The file data entry of builder b whose GUID is guid (an embedded
*              file a picture or file node refers to), or NULL if there is
*              none.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       b          builder *    const           IN
*       guid       uint8_t[16]  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static const filedata *find_fd(const builder *b, const uint8_t guid[16])
{
    size_t i;
    for (i = 0; i < b->nfd; i++) if (mem_eq(b->fd[i].guid, guid, 16)) return &b->fd[i];
    return (const filedata *) 0;
}

/*
* Function: filedata_bytes
*
* Description: the bytes of the file data entry fd: in a desktop file the
*              FileData inside a FileDataStoreObject - a 36-byte header
*              (guidHeader 16 + cbLength 8 + unused 4 + reserved 8) then
*              cbLength bytes ([MS-ONESTORE] 2.6.13); in the server packaging
*              (raw) the Object Data BLOB as it is. 1 with a view of the bytes
*              in the borrowed image (out) and their MIME type; 0 if the object
*              does not lie inside the image.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          onestore *          const           IN
*       fd         filedata *          const           IN
*       out        dsc64$descriptor *  -               OUT
*       mime       dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore or fd is not a valid filedata.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Raw bytes (server packaging)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int filedata_bytes(const onestore *s, const filedata *fd, struct dsc64$descriptor *out,
                          const struct dsc$descriptor **mime)
{
    BLK_IN(s, onestore);
    BLK_IN(fd, filedata);
    /* the MIME type is one of three constants, handed out by address */
    static const $DESCRIPTOR(k_png, "image/png");
    static const $DESCRIPTOR(k_jpeg, "image/jpeg");
    static const $DESCRIPTOR(k_bytes, "application/octet-stream");
    /* FileDataStoreObject.guidHeader, {BDE316E7-2665-4511-A4C4-8D4D0B7A9EAC}
     * ([MS-ONESTORE] 2.6.13), as its bytes are stored */
    static const uint8_t fdso[16] = { 0xE7,0x16,0xE3,0xBD, 0x65,0x26, 0x11,0x45, 0xA4,0xC4,
                                      0x8D,0x4D,0x0B,0x7A,0x9E,0xAC };
    uint64_t cb;
    const uint8_t *p;
    /* made here, whatever the way: the caller's descriptor is an output */
    dsc64_init(out);
    if (fd->raw) {
        /* the server packaging's BLOB "transmits the data of the file data
         * object" ([MS-ONESTORE] 2.7.6): the file itself - unless a writer
         * sent the whole FileDataStoreObject, which its header GUID then
         * begins; its FileData is taken, as from a desktop file. Without
         * this a picture sent that way would be "bytes of no kind shown"
         * and left out of the page. */
        const uint8_t *b = (const uint8_t *) fd->bytes.dsc64$pq_pointer;
        uint64_t n = b ? fd->bytes.dsc64$q_length : 0;
        if (n >= 36 && mem_eq(b, fdso, 16) && rd64(b + 16) <= n - 36) dsc64_part(out, &fd->bytes, 36, rd64(b + 16));
        else dsc64_part(out, &fd->bytes, 0, n);
    } else {
        size_t off = (size_t) fd->blob.stp;
        /* compared as "what is left", so neither sum can wrap: cbLength is
         * a 64-bit number from the file, and "off + 36 + cb" would let a
         * huge one come out small */
        if (off > one_len(s) || one_len(s) - off < 36) return 0;
        cb = rd64(one_bytes(s) + off + 16);
        if (cb > one_len(s) - off - 36) return 0;
        /* the picture as a part of the image's descriptor: a view, no copy */
        dsc64_part(out, &s->file, off + 36, cb);
    }
    p = (const uint8_t *) out->dsc64$pq_pointer;
    cb = p ? out->dsc64$q_length : 0;
    *mime = (cb >= 4 && p[0] == 0x89 && p[1] == 'P') ? &k_png
          : (cb >= 3 && p[0] == 0xFF && p[1] == 0xD8) ? &k_jpeg : &k_bytes;
    return 1;
}

/*
* Function: parse_ifndf
*
* Description: "<ifndf>{GUID}" (UTF-16) -> the 16 raw GUID bytes in the on-disk
*              order the file-data map uses (first three groups little-endian).
*              No libc: the prefix and the hex are matched byte by byte.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       value      dsc64$descriptor *  const           IN
*       out        uint8_t[16]         -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_ifndf(const struct dsc64$descriptor *value, uint8_t out[16])
{
    DSC64_IN(value);
    static const $DESCRIPTOR(pfx, "<ifndf>{");
    /* the value's bytes, read in this function only, every index against len */
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    size_t i;
    uint8_t tmp[16];
    unsigned hi = 0, byte = 0, hexn = 0;
    if (len < 18) return 0;
    /* len >= 18 (above) covers the prefix's eight UTF-16 units */
    for (i = 0; i < pfx.dsc$w_length; i++) {
        unsigned c = (unsigned) data[i * 2] | ((unsigned) data[i * 2 + 1] << 8);
        if (c != (unsigned char) pfx.dsc$a_pointer[i]) return 0;
    }
    for (i = 8; i * 2 + 1 < len; i++) {
        unsigned c = (unsigned) data[i * 2] | ((unsigned) data[i * 2 + 1] << 8);
        int v;
        if (c == '}') break;
        if (c == '-') continue;
        if (c >= '0' && c <= '9') v = (int) (c - '0');
        else if (c >= 'A' && c <= 'F') v = (int) (c - 'A' + 10);
        else if (c >= 'a' && c <= 'f') v = (int) (c - 'a' + 10);
        else return 0;
        byte = (byte << 4) | (unsigned) v;
        if (++hi == 2) { if (hexn < 16) tmp[hexn++] = (uint8_t) byte; hi = 0; byte = 0; }
    }
    if (hexn != 16) return 0;
    /* text order to disk order: the first three groups of a GUID are stored
     * little-endian (a 32-bit and two 16-bit numbers), so their bytes swap
     * ends; the last eight bytes are stored as written and are copied */
    out[0] = tmp[3]; out[1] = tmp[2]; out[2] = tmp[1]; out[3] = tmp[0];
    out[4] = tmp[5]; out[5] = tmp[4];
    out[6] = tmp[7]; out[7] = tmp[6];
    mem_move(out + 8, tmp + 8, 8);
    return 1;
}

/*
* Function: u16_next
*
* Description: The next code point of a UTF-16LE string at *i (advanced past
*              it). A high surrogate followed by a low one is one code point
*              above U+FFFF - an emoji, a rare CJK character - and must leave
*              as ONE four-byte UTF-8 sequence: encoding the two halves
*              separately gives bytes no UTF-8 decoder accepts. A surrogate
*              without its partner is not a character at all and is read as
*              U+FFFD, the replacement character.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       value      dsc64$descriptor *  const           IN
*       i          size_t *            -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned u16_next(const struct dsc64$descriptor *value, size_t *i)
{
    DSC64_IN(value);
    /* the caller's loop keeps *i + 1 inside the value; the second unit of a
     * pair is tested against the length here */
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = (size_t) value->dsc64$q_length;
    unsigned c = (unsigned) data[*i] | ((unsigned) data[*i + 1] << 8);
    *i += 2;
    if (c >= 0xD800 && c <= 0xDBFF && *i + 1 < len) {
        unsigned lo = (unsigned) data[*i] | ((unsigned) data[*i + 1] << 8);
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
            *i += 2;
            return 0x10000u + ((c - 0xD800u) << 10) + (lo - 0xDC00u);
        }
    }
    if (c >= 0xD800 && c <= 0xDFFF) return 0xFFFDu;
    return c;
}

/*
* Function: set_text
*
* Description: Decodes a RichEditTextUnicode value (UTF-16LE) into a new 64-bit
*              UTF-8 string of the zone (dsc64_get1), of exactly the length the
*              first pass counted, and makes it the object's text. A run's text
*              has no length limit of its own, so neither has this string. Out
*              of memory: b->oom is set and the object keeps the text it had.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       o          bobj *              -               IN/OUT
*       value      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if o is not a
*               valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Text as a 64-bit string (no 65535-byte limit)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_text(builder *b, bobj *o, const struct dsc64$descriptor *value)
{
    BLK_IN(o, bobj);
    DSC64_IN(value);
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0;
    uint64_t out = 0, p = 0;
    size_t i;
    struct dsc64$descriptor text;
    uint8_t *buf;
    /* pass one: the length of the UTF-8, counted in 64 bits - a run has no
     * length limit of its own, and its UTF-8 is up to one and a half times
     * as long as its UTF-16 */
    for (i = 0; i + 1 < len; ) {
        unsigned c = u16_next(value, &i);
        out += c < 0x80 ? 1u : c < 0x800 ? 2u : c < 0x10000 ? 3u : 4u;
    }
    if (out == 0) return;
    /* a new string each time: an object whose text property is met again
     * (a later revision) gets the new value, and the earlier block stays in
     * the zone - a node may already show it, and the zone takes it back with
     * the document */
    dsc64_init(&text);
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&text, out, b->zone))) { b->oom = 1; return; }
    /* pass two writes exactly what pass one counted: p stays below the
     * length that was allocated, which every store tests once more */
    buf = (uint8_t *) text.dsc64$pq_pointer;
    for (i = 0; i + 1 < len; ) {
        unsigned c = u16_next(value, &i);
        uint8_t u[4];
        unsigned k, n;
        if (c < 0x80) { u[0] = (uint8_t) c; n = 1; }
        else if (c < 0x800) { u[0] = (uint8_t) (0xC0 | (c >> 6)); u[1] = (uint8_t) (0x80 | (c & 0x3F)); n = 2; }
        else if (c < 0x10000) {
            u[0] = (uint8_t) (0xE0 | (c >> 12)); u[1] = (uint8_t) (0x80 | ((c >> 6) & 0x3F));
            u[2] = (uint8_t) (0x80 | (c & 0x3F)); n = 3;
        } else {
            u[0] = (uint8_t) (0xF0 | (c >> 18)); u[1] = (uint8_t) (0x80 | ((c >> 12) & 0x3F));
            u[2] = (uint8_t) (0x80 | ((c >> 6) & 0x3F)); u[3] = (uint8_t) (0x80 | (c & 0x3F)); n = 4;
        }
        if (n > out - p) { dsc64_free1(&text, b->zone); b->oom = 1; return; }
        for (k = 0; k < n; k++) buf[p++] = u[k];
    }
    /* the object takes the string over: the descriptor is copied (24 bytes -
     * below the size at which a compiler calls memcpy for an assignment) */
    o->text = text;
}

/* Windows-1252 0x80-0x9F, the bytes where it differs from Latin-1; the five
 * it leaves undefined are read as U+FFFD, and 0xA0-0xFF are Latin-1, the
 * code point equal to the byte. Read by set_text_ascii, written by
 * enc_w1252: one table, so that what is written is read back as it was. */
static const uint16_t W1252[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178 };

/*
* Function: set_text_ascii
*
* Description: Decodes a TextExtendedAscii value ([MS-ONE] 2.2.89: the text as
*              an "extended ASCII" string, one byte a character) into a new
*              64-bit UTF-8 string of the zone and makes it the object's text,
*              as set_text does for RichEditTextUnicode. OneNote writes it for
*              a run whose text needs no more - most runs of a notebook in a
*              Western language (in a notebook from SharePoint 2019, nine runs
*              in ten), and a page made in a browser ("No title", a date);
*              bytes from 0x80 on are read as Windows-1252, the code page of
*              the Western languages - for the others the program writes
*              Unicode. Out of memory: b->oom is set and the object keeps the
*              text it had.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       o          bobj *              -               IN/OUT
*       value      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if o is not a
*               valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (pages made in a browser)
*   2026-12-08  Bruli       Claude       The code page table shared with enc_w1252
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_text_ascii(builder *b, bobj *o, const struct dsc64$descriptor *value)
{
    BLK_IN(o, bobj);
    DSC64_IN(value);
    const uint16_t *w1252 = W1252;
    const uint8_t *in = (const uint8_t *) value->dsc64$pq_pointer;
    uint64_t len = in ? value->dsc64$q_length : 0, out = 0, p = 0, i;
    struct dsc64$descriptor text;
    uint8_t *buf;
    /* pass one: the length of the UTF-8 (at most three bytes a byte) */
    for (i = 0; i < len; i++) {
        unsigned c = in[i] < 0x80 ? in[i] : in[i] < 0xA0 ? w1252[in[i] - 0x80] : in[i];
        out += c < 0x80 ? 1u : c < 0x800 ? 2u : 3u;
    }
    if (out == 0) return;
    dsc64_init(&text);
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&text, out, b->zone))) { b->oom = 1; return; }
    /* pass two writes exactly what pass one counted; every store is tested
     * against the length that was allocated */
    buf = (uint8_t *) text.dsc64$pq_pointer;
    for (i = 0; i < len; i++) {
        unsigned c = in[i] < 0x80 ? in[i] : in[i] < 0xA0 ? w1252[in[i] - 0x80] : in[i];
        uint8_t u[3];
        unsigned k, n;
        if (c < 0x80) { u[0] = (uint8_t) c; n = 1; }
        else if (c < 0x800) { u[0] = (uint8_t) (0xC0 | (c >> 6)); u[1] = (uint8_t) (0x80 | (c & 0x3F)); n = 2; }
        else {
            u[0] = (uint8_t) (0xE0 | (c >> 12)); u[1] = (uint8_t) (0x80 | ((c >> 6) & 0x3F));
            u[2] = (uint8_t) (0x80 | (c & 0x3F)); n = 3;
        }
        if (n > out - p) { dsc64_free1(&text, b->zone); b->oom = 1; return; }
        for (k = 0; k < n; k++) buf[p++] = u[k];
    }
    o->text = text;
}

/* ---- phase one: collect the tables -------------------------------------- */
typedef struct { builder *b; bobj *o; } capctx;

/*
* Function: ink_dims
*
* Description: Reads the description of a stroke path's dimensions (the value
*              of PRID_INK_DIMS, v) into the pen object o: how many dimensions
*              a path has, which of them are X and Y, and how many HIMETRIC one
*              unit of each is. An entry is 32 bytes, laid out as Ink
*              Serialized Format describes a packet property: the GUID of the
*              property, its least and greatest value (4 bytes each), its unit
*              (4 bytes: 1 inch, 2 centimetre) and the resolution, units of the
*              path to one of those (a float). Every real file says X and Y in
*              centimetres at 1000 - HIMETRIC itself. A description that is not
*              a whole number of entries, or names no X or no Y, leaves the pen
*              with no dimensions (ink_ndim 0): its strokes are then not drawn
*              rather than drawn from a guess.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       o          bobj *              -               IN/OUT
*       v          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if o is not a
*               valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_dims(bobj *o, const struct dsc64$descriptor *v)
{
    BLK_IN(o, bobj);
    DSC64_IN(v);
    const uint8_t *d = (const uint8_t *) v->dsc64$pq_pointer;
    size_t len = d ? (size_t) v->dsc64$q_length : 0;
    /* GUID_X {598A6A8F-52C0-4BA0-93AF-AF357411A561} and GUID_Y
     * {B53F9F75-04E0-4498-A7EE-C30DBB5A9011} of Ink Serialized Format, in
     * the byte order a GUID is stored in */
    static const uint8_t gx[16] = { 0x8F, 0x6A, 0x8A, 0x59, 0xC0, 0x52, 0xA0, 0x4B,
                                    0x93, 0xAF, 0xAF, 0x35, 0x74, 0x11, 0xA5, 0x61 };
    static const uint8_t gy[16] = { 0x75, 0x9F, 0x3F, 0xB5, 0xE0, 0x04, 0x98, 0x44,
                                    0xA7, 0xEE, 0xC3, 0x0D, 0xBB, 0x5A, 0x90, 0x11 };
    size_t n = len / 32u, i;
    int ix = -1, iy = -1;
    o->ink_has |= INK_HAS_DIMS;
    o->ink_ndim = 0;
    if (!d || n == 0 || n > 255u || len % 32u != 0) return;
    for (i = 0; i < n; i++) {
        const uint8_t *e = d + i * 32u;
        uint32_t unit = rd32(e + 24);
        float res = rd_f32(e + 28);
        /* HIMETRIC to one unit of the path: 2540 to the inch, 1000 to the
         * centimetre, over the resolution; any other unit (or a resolution
         * that is not a positive number - a NaN fails the test) is taken
         * as HIMETRIC already */
        double per = 1.0;
        if (res > 0.0f && unit == 1u) per = 2540.0 / (double) res;
        else if (res > 0.0f && unit == 2u) per = 1000.0 / (double) res;
        if (ix < 0 && mem_eq(e, gx, 16)) { ix = (int) i; o->ink_ux = per; }
        else if (iy < 0 && mem_eq(e, gy, 16)) { iy = (int) i; o->ink_uy = per; }
    }
    if (ix < 0 || iy < 0) return;
    o->ink_ndim = (uint8_t) n;
    o->ink_ix = (uint8_t) ix;
    o->ink_iy = (uint8_t) iy;
}

/*
* Function: cap_cb
*
* Description: The property callback of an object's property set: keeps what
*              the model needs of each property in the object o - the text
*              (RichEditTextUnicode), the position and size, the picture's file
*              name, a page's margin, a stroke's path and pen, an ink
*              container's scale, the largest TextRunIndex, the title - and,
*              for the writer, the offsets in the image of the values an edit
*              may replace. Always 1: every property is visited.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       prid       uint32_t            -               IN
*       type       uint8_t             -               IN
*       value      dsc64$descriptor *  const           IN
*       at         size_t              -               IN
*       user       void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       FileDataObject_GUID (server packaging)
*   2026-12-06  Bruli       Claude       Ink (path, pen, scale) and the page margin
*   2026-12-06  Bruli       Claude       A page's level and a section's colour
*   2026-12-08  Bruli       Claude       A TextExtendedAscii value recorded for the writer too
*
* Copyright: (C) Bruli, 2026
*
*/
static int cap_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    capctx *c = (capctx *) user;
    /* the value's bytes for the few fixed-size reads below, each guarded by
     * a test of len */
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    /* the value's byte offset in the source image, for the writer: where
     * this property's bytes live (and which span save replaces in its copy
     * of the property set). The parser says it (at); it is not worked out
     * from two addresses - an empty value has no address to subtract. */
    uint32_t off = (uint32_t) at;
    if (prid == PRID_TEXT_UNICODE && type == ONE_PT_LEN_DATA) {
        c->o->text_unicode = 1;
        set_text(c->b, c->o, value);
        c->o->src_text_off = off;
        c->o->src_text_len = (uint32_t) len;
        c->o->src_text_ascii = 0;
    }
    else if (prid == PRID_TEXT_ASCII && type == ONE_PT_LEN_DATA) {
        /* the text only where RichEditTextUnicode is not (that one sets
         * text_unicode, and replaces what this set if it comes later). An
         * edit replaces this value with one-byte text again (enc_w1252):
         * src_text_ascii says which of the two the recorded value is */
        if (!c->o->text_unicode) {
            set_text_ascii(c->b, c->o, value);
            c->o->src_text_off = off;
            c->o->src_text_len = (uint32_t) len;
            c->o->src_text_ascii = 1;
        }
    }
    else if (prid == PRID_CACHED_TITLE && type == ONE_PT_LEN_DATA) {
        c->o->meta_title_off = off;
        c->o->meta_title_len = (uint32_t) len;
    }
    else if (prid == PRID_ENTITY_GUID && type == ONE_PT_LEN_DATA && len == 16) {
        mem_move(c->o->entity, data, 16);
        c->o->has_entity = 1;
    }
    else if (prid == PRID_TEXT_RUN_IDX && type == ONE_PT_LEN_DATA) {
        /* TextRunIndex ([MS-ONE] 2.2.76): 32-bit character positions where
         * text runs end, ascending, each at most the string's length. Only
         * the largest matters here - the shortest the text may become while
         * every run still begins inside it. Taken as a maximum, not as "the
         * last element", so a file that breaks the ordering rule cannot make
         * the limit too small. */
        size_t i;
        for (i = 0; i + 4 <= len; i += 4) {
            uint32_t cp = rd32(data + i);
            if (cp > c->o->run_max) c->o->run_max = cp;
        }
    }
    else if (prid == PRID_FDO_GUID && type == ONE_PT_LEN_DATA && len == 16) {
        /* the server packaging names a file data object's bytes by this GUID
         * (one_pkg_object.blob is registered under it); a desktop file names
         * them with an <ifndf>{GUID} string on its declaration instead */
        mem_move(c->o->img, data, 16);
        c->o->has_img = 1;
    }
    else if (prid == PRID_INK_PATH && type == ONE_PT_LEN_DATA) {
        c->o->ink_off = at;
        c->o->ink_len = len;
        c->o->has_ink = 1;
    }
    else if (prid == PRID_INK_DIMS && type == ONE_PT_LEN_DATA) ink_dims(c->o, value);
    else if (type == ONE_PT_LEN_DATA && !c->o->has_img && parse_ifndf(value, c->o->img)) c->o->has_img = 1;
    else if (type == ONE_PT_1BYTE && len == 1) {
        if (prid == PRID_INK_TIP) { c->o->ink_tip = data[0]; c->o->ink_has |= INK_HAS_TIP; }
        else if (prid == PRID_INK_TRANSP) { c->o->ink_transp = data[0]; c->o->ink_has |= INK_HAS_TRANSP; }
    }
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_PAGE_LEVEL) c->o->level = rd32(data);
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_SECTION_COLOUR) {
        c->o->colour = rd32(data);
        c->o->has_colour = 1;
    }
    else if (type == ONE_PT_4BYTES && len == 4) {
        float f = rd_f32(data);
        if (prid == PRID_POS_X) { c->o->pos.x = f; c->o->pos.has_x = 1; c->o->src_pos_off[0] = off; }
        else if (prid == PRID_POS_Y) { c->o->pos.y = f; c->o->pos.has_y = 1; c->o->src_pos_off[1] = off; }
        else if (prid == PRID_WIDTH) { c->o->pos.w = f; c->o->pos.has_w = 1; c->o->src_pos_off[2] = off; }
        else if (prid == PRID_HEIGHT) { c->o->pos.h = f; c->o->pos.has_h = 1; c->o->src_pos_off[3] = off; }
        else if (prid == PRID_MARGIN_X) { c->o->margin.x = f; c->o->margin.has_x = 1; }
        else if (prid == PRID_MARGIN_Y) { c->o->margin.y = f; c->o->margin.has_y = 1; }
        else if (prid == PRID_INK_WIDTH) { c->o->ink_w = f; c->o->ink_has |= INK_HAS_W; }
        else if (prid == PRID_INK_HEIGHT) { c->o->ink_h = f; c->o->ink_has |= INK_HAS_H; }
        else if (prid == PRID_INK_COLOUR) { c->o->ink_colour = rd32(data); c->o->ink_has |= INK_HAS_COLOUR; }
        else if (prid == PRID_INK_SCALE_X) { c->o->ink_sx = f; c->o->ink_has |= INK_HAS_SX; }
        else if (prid == PRID_INK_SCALE_Y) { c->o->ink_sy = f; c->o->ink_has |= INK_HAS_SY; }
    }
    return 1;
}

/*
* Function: claim_slot
*
* Description: The slot for a declaration of the object `key`: a new one, or -
*              when the same object space already declared this identity - the
*              existing one, emptied. NULL if the declaration is to be ignored
*              or memory ran out.
*
*              Why a later declaration replaces an earlier one. Within one
*              space the content walk passes only the live manifests, the
*              dependency first and the revision built on it after: the later
*              declaration is the newer state of the object, and "the
*              dependency's objects except where this manifest declares them"
*              ([MS-ONESTORE] 2.1.9) is exactly replace-on-redeclare. The slot
*              is reused rather than a new one added so the object keeps its
*              position in the table, which is what orders the pages.
*
*              Why only within one space. Identities are per object space; two
*              spaces declaring the same one are two objects that happen to
*              share an id (a page and a copy of it), and neither is a newer
*              state of the other. The table is keyed by identity alone, so the
*              first keeps the slot, as before.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       key        eguid *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Emptied slot's text is a valid empty string
*   2026-12-08  Bruli       Claude       The slot gets its identity here (the object index)
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*
* Copyright: (C) Bruli, 2026
*
*/
static bobj *claim_slot(builder *b, const eguid *key)
{
    size_t i = obj_index(b, key);
    bobj *o;
    if (i == (size_t) -1) {
        /* a new slot has its identity from the start: obj_index enters it
         * into the index at the next look-up */
        o = obj_slot(b);
        if (o) mem_move(&o->key, key, sizeof o->key);
        return o;
    }
    o = &b->objs[i];
    if (!b->space || o->space != b->space) return (bobj *) 0;
    if (o->kids) zfree(b->zone, o->kids);
    if (o->spaces) zfree(b->zone, o->spaces);
    mem_fill(o, 0, sizeof *o);
    blk_init(&o->blk, bobj_BID, sizeof *o);
    /* as in obj_slot: zero bytes are not an empty 64-bit descriptor, and a
     * redeclared object without a text property would otherwise carry them
     * into its node (new_node copies text) */
    dsc64_init(&o->text);
    mem_move(&o->key, key, sizeof o->key);
    return o;
}

/*
* Function: take_object
*
* Description: record an object declaration: resolve its identity, read its
*              property set into a slot, note where it was declared (for the
*              writer), and resolve the ids it references into kids and the
*              object spaces it references into spaces
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       b          builder *       -               IN/OUT
*       node       one_filenode *  const           IN
*       oidc       uint32_t        -               IN
*       jcid       uint32_t        -               IN
*       pset       one_fcr         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       The object spaces it references kept
*
* Copyright: (C) Bruli, 2026
*
*/
static void take_object(builder *b, const one_filenode *node, uint32_t oidc, uint32_t jcid, one_fcr pset)
{
    eguid key;
    bobj *o;
    capctx cx;
    uint32_t cids[2048];
    size_t cc = 0, m, k;
    if (!resolve_cid(b, oidc, &key)) return;
    o = claim_slot(b, &key);
    if (!o) return;
    o->key = key;
    o->jcid = jcid;
    o->space = b->space;
    o->group = b->group;
    o->decl_off = node->fnd_off - 4;      /* the node begins at its 4-byte header */
    o->decl_id = node->id;
    o->pset = pset;
    cx.b = b; cx.o = o;
    one_propset_parse(b->s, pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
    /* the object spaces it references - a page series names its pages so
     * (section_pages); resolved through the same id table as its objects */
    if (one_propset_osids(b->s, pset, cids, 2048, &cc, (const struct dsc$descriptor **) 0)) {
        m = cc < 2048 ? cc : 2048;
        if (m) {
            o->spaces = (eguid *) zalloc(b->zone, m * sizeof(eguid));
            if (!o->spaces) { b->oom = 1; return; }
            for (k = 0; k < m; k++) {
                eguid g;
                if (resolve_cid(b, cids[k], &g)) mem_move(&o->spaces[o->nspaces++], &g, sizeof g);
            }
        }
    }
    if (!one_propset_oids(b->s, pset, cids, 2048, &cc, (const struct dsc$descriptor **) 0)) return;
    m = cc < 2048 ? cc : 2048;
    if (!m) return;
    o->kids = (eguid *) zalloc(b->zone, m * sizeof(eguid));
    if (!o->kids) { b->oom = 1; return; }
    for (k = 0; k < m; k++) { eguid g; if (resolve_cid(b, cids[k], &g)) o->kids[o->nkids++] = g; }
}

/* ---- revisions: which manifests of a list are the current page ----------- */

/*
* Function: is_zero20
*
* Description: 1 if the 20 bytes at p are all zero (an id that names nothing);
*              else 0.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_zero20(const uint8_t *p)
{
    size_t i;
    for (i = 0; i < 20; i++) if (p[i]) return 0;
    return 1;
}

/*
* Function: is_rev_start
*
* Description: Is this FileNode the start of a revision manifest? The three
*              forms ([MS-ONESTORE] 2.5.6-2.5.8) all begin rid (20),
*              ridDependent (20); Start4 - the .onetoc2 form - then has an
*              8-byte creation time before the role.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       id         uint16_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_rev_start(uint16_t id)
{
    return id == ONE_FND_REVISION_MANIFEST_START_4 || id == ONE_FND_REVISION_MANIFEST_START_6 ||
           id == ONE_FND_REVISION_MANIFEST_START_7;
}

/*
* Function: revscan_cb
*
* Description: The scan of one revision manifest list: every manifest's
*              identity and dependency, in order, and the revision that ends up
*              holding (default context, role 1). A pair is claimed by a
*              manifest start - Start4 and Start6 have no context field and
*              mean the default one, Start7 names its context - or, afterwards,
*              by a RevisionRoleDeclarationFND / RevisionRoleAndContext-
*              DeclarationFND that reassigns it; whichever comes LAST in the
*              list holds the pair ([MS-ONESTORE] 2.1.12), so each claim simply
*              overwrites `active`.
*
*              Every start node gets a record, even a malformed one (left all
*              zero, which can never be live): the content walk identifies
*              manifests by counting start nodes, so the two walks must count
*              the same nodes.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       node       one_filenode *  const           IN
*       user       void *          -               IN/OUT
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
static int revscan_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    builder *b = (builder *) user;
    const uint8_t *f = one_bytes(s) + node->fnd_off;

    if (is_rev_start(node->id)) {
        size_t role_off = node->id == ONE_FND_REVISION_MANIFEST_START_4 ? 48u : 40u;
        size_t need = node->id == ONE_FND_REVISION_MANIFEST_START_4 ? 54u
                    : node->id == ONE_FND_REVISION_MANIFEST_START_6 ? 46u : 66u;
        brev *r;
        if (b->nrev == b->caprev) {
            size_t nc = b->caprev ? b->caprev * 2 : 64;
            brev *na = (brev *) zalloc(b->zone, nc * sizeof(brev));
            if (!na) { b->oom = 1; return 0; }
            if (b->revs) { mem_move(na, b->revs, b->nrev * sizeof(brev)); zfree(b->zone, b->revs); }
            b->revs = na;
            b->caprev = nc;
        }
        r = &b->revs[b->nrev++];
        mem_fill(r, 0, sizeof *r);
        if (node->fnd_len >= need) {
            mem_move(r->rid, f, 20);
            mem_move(r->dep, f + 20, 20);
            /* role 1 in the default context: for Start7 the context (the 20
             * bytes after odcsDefault) must be the null ExtendedGUID */
            if (rd32(f + role_off) == 1 &&
                (node->id != ONE_FND_REVISION_MANIFEST_START_7 || is_zero20(f + 46))) {
                mem_move(b->active, r->rid, 20);
                b->has_active = 1;
            }
        }
    } else if (node->id == ONE_FND_REVISION_ROLE_DECL) {
        /* rid (20), RevisionRole (4): the default context */
        if (node->fnd_len >= 24 && rd32(f + 20) == 1) { mem_move(b->active, f, 20); b->has_active = 1; }
    } else if (node->id == ONE_FND_REVISION_ROLE_CONTEXT_DECL) {
        /* rid (20), RevisionRole (4), gctxid (20) */
        if (node->fnd_len >= 44 && rd32(f + 20) == 1 && is_zero20(f + 24)) {
            mem_move(b->active, f, 20); b->has_active = 1;
        }
    }
    return 1;
}

static int build_cb(const onestore *s, const one_filenode *node, void *user);

/*
* Function: new_space
*
* Description: A new, empty entry in the table of object spaces; NULL (and oom
*              set) if the zone has no room. The entry's index + 1 is the
*              space's number in the objects read from it (bobj.space).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New: taken out of take_revlist
*
* Copyright: (C) Bruli, 2026
*
*/
static bspace *new_space(builder *b)
{
    bspace *sp;
    if (b->nspace == b->capspace) {
        size_t nc = b->capspace ? b->capspace * 2 : 64;
        bspace *na = (bspace *) zalloc(b->zone, nc * sizeof(bspace));
        if (!na) { b->oom = 1; return (bspace *) 0; }
        if (b->spaces) { mem_move(na, b->spaces, b->nspace * sizeof(bspace)); zfree(b->zone, b->spaces); }
        b->spaces = na;
        b->capspace = nc;
    }
    sp = &b->spaces[b->nspace++];
    mem_fill(sp, 0, sizeof *sp);
    return sp;
}

/*
* Function: take_revlist
*
* Description: Read one revision manifest list: find the current revision, then
*              walk the content of it and of the revisions it depends on.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               OUT
*       list       one_fcr    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Space entry through new_space
*   2026-12-06  Bruli       Claude       The space keeps its identity
*
* Copyright: (C) Bruli, 2026
*
*/
static void take_revlist(builder *b, one_fcr list)
{
    size_t cur = (size_t) -1, i;
    bspace *sp;

    b->nrev = 0;
    b->has_active = 0;
    onestore_walk(b->s, list, revscan_cb, b, (const struct dsc$descriptor **) 0);
    if (b->oom || !b->nrev) return;

    /* the manifest that `active` names; a rid is unique in its list, the
     * search runs from the end only so that a file breaking that rule gets
     * the later one. A list in which nothing claims (default, role 1) - not
     * seen in a real file - falls back to its first manifest, which is what
     * this reader showed before it knew about roles. */
    if (b->has_active)
        for (i = b->nrev; i-- > 0; )
            if (mem_eq(b->revs[i].rid, b->active, 20)) { cur = i; break; }
    if (cur == (size_t) -1) cur = 0;

    sp = new_space(b);
    if (!sp) return;
    sp->revlist = list;
    mem_move(sp->rid, b->revs[cur].rid, 20);
    if (b->has_osml_osid) {
        mem_move(&sp->osid, &b->osml_osid, sizeof sp->osid);
        sp->has_osid = 1;
    }

    /* the dependency chain: ridDependent "MUST be" the rid of an EARLIER
     * manifest of the same list ([MS-ONESTORE] 2.5.7), so the search for it
     * only looks below cur - which also means the chain cannot loop, each
     * step moving strictly towards the start of the list */
    for (;;) {
        size_t j = cur;
        b->revs[cur].live = 1;
        if (is_zero20(b->revs[cur].dep)) break;
        while (j-- > 0)
            if (mem_eq(b->revs[j].rid, b->revs[cur].dep, 20)) break;
        if (j == (size_t) -1) break;       /* dependency not in the list: take what there is */
        cur = j;
    }

    b->space = (uint32_t) b->nspace;       /* 1-based: the space just added */
    b->revk = 0;
    b->skip = 0;
    b->depth++;
    onestore_walk(b->s, list, build_cb, b, (const struct dsc$descriptor **) 0);
    b->depth--;
    b->space = 0;
    b->skip = 0;
}

/*
* Function: revref_cb
*
* Description: remembers the last RevisionManifestListReferenceFND of an object
*              space manifest list
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       node       one_filenode *  const           IN
*       user       void *          -               IN/OUT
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
static int revref_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    (void) s;
    if (node->id == ONE_FND_REVISION_MANIFEST_LIST_REF) ((builder *) user)->last_revref = node->fnd_off;
    return 1;
}

/*
* Function: build_cb
*
* Description: The file node callback of the walk through the section: follows
*              the object spaces into the last revision manifest list of each,
*              enters the manifests that are live (revision semantics: the
*              default context's chain), records the root objects, object
*              groups and object declarations - each with what the writer needs
*              to redeclare it - and the file-data objects of pictures. Nodes
*              of manifests that are not live are passed over. 1 to go on, 0 to
*              stop (out of memory).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       node       one_filenode *  const           IN
*       user       void *          -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Read-only object declarations read too
*   2026-12-06  Bruli       Claude       An object space's identity noted
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int build_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    builder *b = (builder *) user;
    const uint8_t *d = one_bytes(s);

    /* Manifest boundaries, while a revision manifest list is being read. The
     * k-th start node is the k-th record of the scan; everything from a
     * manifest that is not live up to its end is passed over - its nodes are
     * not looked at and its object groups are not entered. (These node kinds
     * occur only in a revision manifest list, never inside a group, so the
     * test needs no notion of nesting depth.) */
    if (b->space) {
        if (is_rev_start(node->id)) {
            size_t k = b->revk++;
            b->skip = !(k < b->nrev && b->revs[k].live);
            return 1;
        }
        if (node->id == ONE_FND_REVISION_MANIFEST_END) { b->skip = 0; return 1; }
        if (b->skip) return 1;
    }

    switch (node->id) {
    case ONE_FND_ROOT_OBJECT_REFERENCE_3:
        /* a root object of a live manifest: oidRoot (20) + RootRole (4). Kept
         * per role, a later manifest of the chain replacing an earlier one's
         * root for the same role - the same layering as for objects. The
         * writer repeats them in the manifest it appends. */
        if (b->space && node->fnd_len >= 24) {
            bspace *sp = &b->spaces[b->space - 1];
            uint32_t i, role = rd32(d + node->fnd_off + 20);
            for (i = 0; i < sp->nroots; i++)
                if (rd32(sp->roots[i] + 20) == role) break;
            if (i < ONE_REV_ROOTS_MAX) {
                mem_move(sp->roots[i], d + node->fnd_off, 24);
                if (i == sp->nroots) sp->nroots++;
            }
        }
        break;
    case 0x021: case 0x022:            /* GlobalIdTableStart - a new revision table */
        b->ngid = 0;
        break;
    case 0x024:                        /* GlobalIdTableEntryFNDX: index (4) + guid (16) */
        if (node->fnd_len >= 20 && b->ngid < b->capgid) {
            b->gid[b->ngid].index = rd32(d + node->fnd_off);
            mem_move(b->gid[b->ngid].guid, d + node->fnd_off + 4, 16);
            b->ngid++;
        }
        break;
    case 0x094: {                      /* FileDataStoreObjectReference: blob ref + guidReference */
        size_t used = 0;
        one_fcr blob = one_fnd_ref(s, node, &used);
        if (used + 16 <= node->fnd_len && b->nfd < b->capfd) {
            blk_init(&b->fd[b->nfd].blk, filedata_BID, sizeof b->fd[b->nfd]);
            mem_move(b->fd[b->nfd].guid, d + node->fnd_off + used, 16);
            b->fd[b->nfd].blob = blob;
            b->fd[b->nfd].raw = 0;
            dsc64_init(&b->fd[b->nfd].bytes);
            b->nfd++;
        }
        break;
    }
    /* object declarations; 0x0C4/0x0C5 are the read-only forms
     * (ReadOnlyObjectDeclaration2(Large)RefCountFND, [MS-ONESTORE] 2.5.29
     * and 2.5.30): the 0x0A4/0x0A5 node followed by an MD5 of the object's
     * data, which is not needed to read it. OneNote declares shared,
     * unchanging objects so - a paragraph's style, the pen of a stroke of
     * ink - and a desktop section's ink has no colour without them. They
     * stay out of the writer's reach: decl_rewritable takes the two plain
     * forms only. */
    case 0x0A4: case 0x0A5: case 0x02D: case 0x02E: case 0x0C4: case 0x0C5: {
        size_t used = 0;
        one_fcr pset = one_fnd_ref(s, node, &used);
        if (used + 8 <= node->fnd_len)
            take_object(b, node, rd32(d + node->fnd_off + used), rd32(d + node->fnd_off + used + 4), pset);
        break;
    }
    case 0x072: case 0x073: {          /* ObjectDeclarationFileData3(Large)RefCountFND */
        size_t p = node->fnd_off, end = node->fnd_off + node->fnd_len, crefsz = node->id == 0x072 ? 1 : 4;
        if (p + 8 + crefsz + 4 <= end) {
            uint32_t oidc = rd32(d + p), jcid = rd32(d + p + 4), cch;
            eguid key;
            p += 8 + crefsz;
            cch = rd32(d + p); p += 4;
            if (p + (size_t) cch * 2 <= end && resolve_cid(b, oidc, &key)) {
                bobj *o = claim_slot(b, &key);
                if (o) {
                    uint8_t g[16];
                    /* space is recorded so a later revision of the same page
                     * can replace this declaration; group and decl_off stay
                     * zero - a file-data object has no property set to edit */
                    o->key = key; o->jcid = jcid; o->space = b->space;
                    struct dsc64$descriptor name;
                    /* the name as a part of the image; p + cch * 2 <= end was
                     * checked above, and dsc64_part clamps besides */
                    dsc64_part(&name, &s->file, p, (uint64_t) cch * 2);
                    if (parse_ifndf(&name, g)) { mem_move(o->img, g, 16); o->has_img = 1; }
                }
            }
        }
        break;
    }
    default: break;
    }
    if (node->base_type == 2 && b->depth < 24) {
        one_fcr child = one_fnd_ref(s, node, (size_t *) 0);
        if (one_fcr_is_real(s, child)) {
            if (node->id == ONE_FND_REVISION_MANIFEST_LIST_REF) {
                /* An object space's revisions. An object space manifest list
                 * may hold several of these references; all but the last are
                 * to be ignored ([MS-ONESTORE] 3.3) - the earlier ones are
                 * lists the space no longer uses. */
                if (node->fnd_off == b->last_revref) take_revlist(b, child);
            } else if (node->id == ONE_FND_OBJECT_SPACE_MANIFEST_LIST_REF) {
                /* an object space: find its last revision-manifest-list
                 * reference first, so the walk knows which one to enter. The
                 * reference also names the space (gosid, an ExtendedGUID
                 * after the list's reference, [MS-ONESTORE] 2.5.2): the
                 * identity a page series uses for its pages */
                size_t prev = b->last_revref, used = 0;
                (void) one_fnd_ref(s, node, &used);
                b->has_osml_osid = 0;
                if (used + 20 <= node->fnd_len) {
                    mem_move(b->osml_osid.guid, one_bytes(s) + node->fnd_off + used, 16);
                    b->osml_osid.n = rd32(one_bytes(s) + node->fnd_off + used + 16);
                    b->has_osml_osid = 1;
                }
                b->last_revref = 0;
                onestore_walk(s, child, revref_cb, b, (const struct dsc$descriptor **) 0);
                b->depth++;
                onestore_walk(s, child, build_cb, b, (const struct dsc$descriptor **) 0);
                b->depth--;
                b->last_revref = prev;
            } else if (node->id == ONE_FND_OBJECT_GROUP_LIST_REF) {
                /* an object group: remember which, so each object declared
                 * in it knows the group the writer must copy the id table
                 * from when it redeclares the object */
                one_fcr prev = b->group;
                b->group = child;
                b->depth++;
                onestore_walk(s, child, build_cb, b, (const struct dsc$descriptor **) 0);
                b->depth--;
                b->group = prev;
            } else {
                b->depth++;
                onestore_walk(s, child, build_cb, b, (const struct dsc$descriptor **) 0);
                b->depth--;
            }
        }
    }
    return 1;
}

/* ---- the server packaging ([MS-ONESTORE] 2.8): onepkg.c's sink ------------ *
 * onepkg.c reads the package and hands on, space by space, each object of
 * the current state: its identity, JCID, property set and references. These
 * two functions take them into the same table the revision store's walk
 * fills, so phase two - and so the HTML - is the same for both forms. What
 * they leave empty is what only the revision writer uses (the group, the
 * declaration node, a space's revision list): a section read from a package
 * is shown, and an edit of it is refused as not rewritable, which is true -
 * the writer appends revisions to a revision store, not to a package. */

/*
* Function: pkg_space
*
* Description: onepkg's "an object space begins": a new entry in the table of
*              spaces, whose number the objects that follow carry - so that a
*              later revision's declaration replaces an earlier one only within
*              the space (claim_slot).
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
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       The space keeps its identity
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_space(void *user, const one_xguid *osid)
{
    builder *b = (builder *) user;
    bspace *sp = new_space(b);
    if (!sp) return 0;
    mem_move(sp->osid.guid, osid->guid, 16);
    sp->osid.n = osid->n;
    sp->has_osid = 1;
    b->space = (uint32_t) b->nspace;
    return 1;
}

/*
* Function: pkg_object
*
* Description: onepkg's object: into its slot (claim_slot, as a declaration of
*              the revision store), its properties taken by the same capture as
*              there, its references as its children in their order, and the
*              object spaces it references. A file data object's bytes are
*              registered under its FileDataObject_GUID, as raw bytes: that is
*              the GUID the capture sets as the object's picture, so the
*              picture is found the way it is for a desktop file. Returns 0
*              only when memory ran out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       user       void *            -               IN/OUT
*       po         one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if po is not a
*               valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Bytes as a view; a picture without its GUID
*   2026-12-06  Bruli       Claude       The object spaces it references kept
*   2026-12-08  Bruli       Claude       Marked as declared in a package (ONE_DECL_PKG)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_object(void *user, const one_pkg_object *po)
{
    BLK_IN(po, one_pkg_object);
    builder *b = (builder *) user;
    eguid key;
    bobj *o;
    capctx cx;
    size_t k;
    mem_move(key.guid, po->key.guid, 16);
    key.n = po->key.n;
    o = claim_slot(b, &key);
    if (!o) return !b->oom;               /* another space's identity: kept as it is */
    o->key = key;
    o->jcid = po->jcid;
    o->space = b->space;
    o->pset = po->pset;
    /* declared in the package: no FileNode and no object group list says
     * where - the space's identity and the object's do, and the writer
     * (one_pkg_append) finds the declaration from them (onemodel.h,
     * ONE_DECL_PKG) */
    o->decl_id = ONE_DECL_PKG;
    cx.b = b;
    cx.o = o;
    one_propset_parse(b->s, po->pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
    if (po->nrefs) {
        o->kids = (eguid *) zalloc(b->zone, po->nrefs * sizeof(eguid));
        if (!o->kids) { b->oom = 1; return 0; }
        for (k = 0; k < po->nrefs; k++) {
            mem_move(o->kids[k].guid, po->refs[k].guid, 16);
            o->kids[k].n = po->refs[k].n;
        }
        o->nkids = po->nrefs;
    }
    if (po->nspaces) {
        o->spaces = (eguid *) zalloc(b->zone, po->nspaces * sizeof(eguid));
        if (!o->spaces) { b->oom = 1; return 0; }
        for (k = 0; k < po->nspaces; k++) {
            mem_move(o->spaces[k].guid, po->spaces[k].guid, 16);
            o->spaces[k].n = po->spaces[k].n;
        }
        o->nspaces = po->nspaces;
    }
    if (po->blob.dsc64$q_length && b->nfd < b->capfd) {
        if (!o->has_img) {
            /* no FileDataObject_GUID to file the bytes under (the property
             * is left out for an invalid file data object, [MS-ONESTORE]
             * 2.7.6 - but the bytes are there): the object's own identity
             * is used, its number mixed into the last four bytes - a key of
             * this document's, which no <ifndf> reference can name */
            mem_move(o->img, key.guid, 16);
            o->img[12] ^= (uint8_t) key.n;
            o->img[13] ^= (uint8_t) (key.n >> 8);
            o->img[14] ^= (uint8_t) (key.n >> 16);
            o->img[15] ^= (uint8_t) (key.n >> 24);
            o->has_img = 1;
        }
        blk_init(&b->fd[b->nfd].blk, filedata_BID, sizeof b->fd[b->nfd]);
        mem_move(b->fd[b->nfd].guid, o->img, 16);
        b->fd[b->nfd].blob.stp = 0;
        b->fd[b->nfd].blob.cb = 0;
        b->fd[b->nfd].raw = 1;
        dsc64_part(&b->fd[b->nfd].bytes, &po->blob, 0, po->blob.dsc64$q_length);
        b->nfd++;
    }
    return !b->oom;
}

/* ---- phase two: the node tree ------------------------------------------- */

/*
* Function: map_kind
*
* Description: The kind of node (ONE_*) for an object of the JCID jcid;
*              ONE_UNKNOWN for a JCID this model does not use.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       jcid       uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static one_kind map_kind(uint32_t jcid)
{
    switch (jcid) {
    case JCID_PAGE:         return ONE_PAGE;
    case JCID_TITLE:        return ONE_TITLE;
    case JCID_OUTLINE:      return ONE_OUTLINE;
    case JCID_OUTLINE_ELEM: return ONE_OUTLINE_ELEMENT;
    case JCID_RICH_TEXT:    return ONE_RICH_TEXT;
    case JCID_IMAGE:        return ONE_IMAGE;
    case JCID_INK:          return ONE_INK;
    case JCID_INK_STROKE:   return ONE_INK_STROKE;
    default:                return ONE_UNKNOWN;
    }
}

/*
* Function: new_node
*
* Description: A node of the model for the object o, in the builder's zone:
*              kind, position, text and ids, and where in the source image its
*              declaration and its editable values are (for one_doc_save).
*              NULL, and the builder marked out of memory, if there is no
*              memory.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       o          bobj *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Text is 64-bit
*   2026-12-08  Bruli       Claude       src_text_ascii carried over
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *new_node(builder *b, bobj *o)
{
    BLK_IN(o, bobj);
    one_node *n = (one_node *) zalloc(b->zone, sizeof *n);
    if (!n) { b->oom = 1; return (one_node *) 0; }
    mem_fill(n, 0, sizeof *n);
    blk_init(&n->blk, one_node_BID, sizeof *n);
    /* the three 64-bit strings of a node are valid, empty descriptors from
     * the start (zero bytes are not: the 64-bit form has its two marks) */
    dsc64_init(&n->image);
    dsc64_init(&n->ink);
    dsc64_init(&n->edit_text);
    n->kind = map_kind(o->jcid);
    n->pos = o->pos;
    n->text = o->text;
    n->jcid = o->jcid;
    mem_move(n->oid_guid, o->key.guid, 16);
    n->oid_n = o->key.n;
    /* writer bookkeeping: where this object was declared and where its
     * editable values live in the source image, so one_doc_save can redeclare
     * it with those values replaced */
    n->src_space = o->space;
    n->src_group = o->group;
    n->src_decl_off = o->decl_off;
    n->src_decl_id = o->decl_id;
    n->src_pset = o->pset;
    n->src_text_off = o->src_text_off;
    n->src_text_len = o->src_text_len;
    n->src_text_ascii = o->src_text_ascii;
    mem_move(n->src_pos_off, o->src_pos_off, sizeof n->src_pos_off);
    n->src_run_max = o->run_max;
    return n;
}

/*
* Function: append_child
*
* Description: Appends child as the last child of parent.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       parent     one_node *  -               IN/OUT
*       child      one_node *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void append_child(one_node *parent, one_node *child)
{
    if (!parent->first_child) parent->first_child = child;
    else parent->last_child->next = child;
    parent->last_child = child;
}

/*
* Function: ink_number
*
* Description: The next number of the stroke path (onemodel.h, one_stroke) at
*              byte *at of path: seven bits a byte, the lowest first, the top
*              bit saying that another byte follows; of the whole, the lowest
*              bit is the sign (set: negative) and the rest the magnitude. 1
*              with *v and *at moved past it, or 0 if the path ends inside the
*              number or it runs past 64 bits (damage).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc64$descriptor *  const           IN
*       at         size_t *            -               IN/OUT
*       v          int64_t *           -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_number(const struct dsc64$descriptor *path, size_t *at, int64_t *v)
{
    DSC64_IN(path);
    const uint8_t *p = (const uint8_t *) path->dsc64$pq_pointer;
    size_t len = p ? (size_t) path->dsc64$q_length : 0;
    uint64_t u = 0;
    unsigned shift = 0;
    while (*at < len) {
        uint8_t c = p[*at];
        (*at)++;
        u |= (uint64_t) (c & 0x7Fu) << shift;
        if (!(c & 0x80u)) {
            /* u >> 1 is below 2^63: its negation is an int64_t too */
            *v = (u & 1u) ? -(int64_t) (u >> 1) : (int64_t) (u >> 1);
            return 1;
        }
        shift += 7;
        if (shift > 63) return 0;
    }
    return 0;
}

/*
* Function: ink_coord
*
* Description: A coordinate in HIMETRIC as a whole number, rounded, and held to
*              +-10^9 (ten kilometres: anything further is a damaged file, and
*              the bound keeps every sum the renderer makes inside 32 bits).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          double    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*
* Copyright: (C) Bruli, 2026
*
*/
static int32_t ink_coord(double v)
{
    if (!(v < 1e9)) return v != v ? 0 : 1000000000;   /* a NaN is no place: 0 */
    if (!(v > -1e9)) return -1000000000;
    return (int32_t) (v < 0.0 ? v - 0.5 : v + 0.5);
}

/*
* Function: ink_stroke
*
* Description: Fills in the stroke of node n from the stroke object o
*              (onemodel.h, one_stroke): the pen from the properties object o
*              refers to - colour, tip, transparency, and how the path's
*              dimensions read - and the points from the path, which n->ink
*              already views. A stroke whose path is absent or does not decode
*              is left with no points (counted in strokes_none): it is not
*              drawn, and the rest of the page is.
*
*              Why the values are bounded as they are read. The path comes from
*              a file: its first number says how many follow, and the points
*              are sums of differences. The count may not exceed the bytes
*              (each number is at least one), so the points' memory is at most
*              eight times the path; a difference beyond 2^40 is damage (2^40
*              HIMETRIC is eleven thousand kilometres); and a sum is held to
*              +-2^40, so no addition can overflow.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          builder *   -               IN/OUT
*       o          bobj *      const           IN
*       n          one_node *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_stroke(builder *b, const bobj *o, one_node *n)
{
    BLK_IN(o, bobj);
    const int64_t lim = (int64_t) 1 << 40;
    one_stroke *st = &n->stroke;
    const bobj *pen = (const bobj *) 0;
    size_t len = n->ink.dsc64$pq_pointer ? (size_t) n->ink.dsc64$q_length : 0, at = 0, k, i, points;
    unsigned ndim = 2, ix = 0, iy = 1, d;
    double ux = 1.0, uy = 1.0;
    int64_t count;
    int32_t *xy;
    b->info.strokes++;
    for (k = 0; k < o->nkids; k++) {
        size_t ci = obj_index(b, &o->kids[k]);
        if (ci != (size_t) -1 && b->objs[ci].jcid == JCID_INK_PEN) {
            pen = &b->objs[ci];
            break;
        }
    }
    /* a pen the file does not describe: black, round, 2 px wide (53
     * HIMETRIC) - the stroke is seen, and no colour is guessed */
    st->width = st->height = 53.0f;
    if (pen) {
        if (pen->ink_has & INK_HAS_W) st->width = pen->ink_w;
        if (pen->ink_has & INK_HAS_H) st->height = pen->ink_h;
        if (pen->ink_has & INK_HAS_COLOUR) st->colour = pen->ink_colour;
        if (pen->ink_has & INK_HAS_TRANSP) st->transparency = pen->ink_transp;
        if (pen->ink_has & INK_HAS_TIP) st->tip = pen->ink_tip;
        if (pen->ink_has & INK_HAS_DIMS) {
            ndim = pen->ink_ndim;
            ix = pen->ink_ix;
            iy = pen->ink_iy;
            ux = pen->ink_ux;
            uy = pen->ink_uy;
        }
    }
    if (ndim == 0 || !ink_number(&n->ink, &at, &count) || count <= 0 || (uint64_t) count > len ||
        (uint64_t) count % ndim != 0 || (uint64_t) count / ndim > 0x7FFFFFFFu)
        goto none;
    points = (size_t) ((uint64_t) count / ndim);
    xy = (int32_t *) zalloc(b->zone, points * 2u * sizeof *xy);
    if (!xy) {
        b->oom = 1;
        return;
    }
    for (d = 0; d < ndim; d++) {
        int64_t acc = 0, v;
        for (i = 0; i < points; i++) {
            if (!ink_number(&n->ink, &at, &v) || v > lim || v < -lim) {
                zfree(b->zone, xy);
                goto none;
            }
            acc += v;
            if (acc > lim) acc = lim;
            else if (acc < -lim) acc = -lim;
            if (d == ix) xy[2 * i] = ink_coord((double) acc * ux);
            else if (d == iy) xy[2 * i + 1] = ink_coord((double) acc * uy);
        }
    }
    st->min_x = st->max_x = xy[0];
    st->min_y = st->max_y = xy[1];
    for (i = 1; i < points; i++) {
        if (xy[2 * i] < st->min_x) st->min_x = xy[2 * i];
        if (xy[2 * i] > st->max_x) st->max_x = xy[2 * i];
        if (xy[2 * i + 1] < st->min_y) st->min_y = xy[2 * i + 1];
        if (xy[2 * i + 1] > st->max_y) st->max_y = xy[2 * i + 1];
    }
    st->xy = xy;
    st->n = (uint32_t) points;
    return;
none:
    b->info.strokes_none++;
}

/*
* Function: build_node
*
* Description: The node of the object with the id k and the nodes of its
*              children, built depth first (at most 64 levels; an object
*              already on the path or not found gives NULL, so a cycle in the
*              file ends). An image node gets the bytes of its first file-data
*              child and no children of its own; a stroke its points and pen
*              (ink_stroke), and no children either; an ink container its
*              scale, a page its margin.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       b          builder *        -               IN/OUT
*       key        eguid *          const           IN
*       seen       unsigned char *  -               IN/OUT
*       depth      int              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Pictures counted (one_doc_info)
*   2026-12-06  Bruli       Claude       Ink strokes decoded; the page margin
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *build_node(builder *b, const eguid *key, unsigned char *seen, int depth)
{
    size_t i = obj_index(b, key);
    bobj *o;
    one_node *n;
    if (i == (size_t) -1 || seen[i] || depth > 64) return (one_node *) 0;
    seen[i] = 1;
    o = &b->objs[i];
    n = new_node(b, o);
    if (!n) return (one_node *) 0;

    if (n->kind == ONE_IMAGE) {
        /* an image node references the picture twice (full + optimised copy);
         * take the first file-data child and attach its bytes, do not recurse */
        static const $DESCRIPTOR(k_other, "application/octet-stream");
        size_t k;
        int had = 0;
        b->info.pictures++;
        for (k = 0; k < o->nkids; k++) {
            size_t ci = obj_index(b, &o->kids[k]);
            if (ci != (size_t) -1 && b->objs[ci].has_img) {
                const filedata *fd = find_fd(b, b->objs[ci].img);
                if (fd) {
                    const struct dsc$descriptor *mime = (const struct dsc$descriptor *) 0;
                    struct dsc64$descriptor bytes;
                    if (filedata_bytes(b->s, fd, &bytes, &mime) && bytes.dsc64$q_length) {
                        dsc64_part(&n->image, &bytes, 0, bytes.dsc64$q_length);
                        n->image_mime = mime;
                        had = 1;
                        if (str$compare_eql(mime, &k_other) != 0) b->info.pictures_shown++;
                        else {
                            /* the first bytes of the first one, for the log:
                             * what kind of file it is, or what wraps it */
                            b->info.pictures_other++;
                            if (!b->info.other_len) {
                                uint64_t m = bytes.dsc64$q_length < 8 ? bytes.dsc64$q_length : 8;
                                mem_move(b->info.other_head, bytes.dsc64$pq_pointer, (size_t) m);
                                b->info.other_len = (unsigned) m;
                            }
                        }
                    }
                }
                break;
            }
        }
        if (!had) b->info.pictures_none++;
        return n;
    }
    if (n->kind == ONE_INK_STROKE) {
        /* the path as stored, and decoded; the pen it refers to is read
         * through the reference and made no node - the strokes of a page
         * share pens, and a node is made once (seen) */
        if (o->has_ink) dsc64_part(&n->ink, &b->s->file, o->ink_off, o->ink_len);
        ink_stroke(b, o, n);
        return n;
    }
    if (n->kind == ONE_INK) {
        n->ink_sx = (o->ink_has & INK_HAS_SX) ? o->ink_sx : 1.0f;
        n->ink_sy = (o->ink_has & INK_HAS_SY) ? o->ink_sy : 1.0f;
    }
    if (n->kind == ONE_PAGE) mem_move(&n->margin, &o->margin, sizeof n->margin);
    {
        size_t k;
        for (k = 0; k < o->nkids; k++) {
            one_node *c = build_node(b, &o->kids[k], seen, depth + 1);
            if (c) append_child(n, c);
        }
    }
    return n;
}

/*
* Function: section_pages
*
* Description: The section's pages as OneNote lists them, as indexes into the
*              object table (into out, at most max): the current section node's
*              children are its page series, in order, and each series names
*              the object spaces of its pages (its OSIDs, or the package's Cell
*              IDs), in order; a page is the page object of such a space. A
*              space that no current series names gives no page: SharePoint's
*              file of a section still holds the spaces of pages that were
*              deleted or moved, and of earlier states of the section, which
*              OneNote and OneNote Online do not list. Each page's level - the
*              PageLevel of the page metadata in its space, 1 if it gives none,
*              at most 3 - goes to doc's levels (max of them allocated; the
*              levels are numbers kept with the document, hence the document
*              and not a byte array is passed). The number of pages; 0 if the
*              file has no section node with series that name a space that was
*              read (the caller then lists every page object, in the order of
*              the table, as this reader did before).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       out        size_t *   -               OUT
*       doc        one_doc *  -               OUT
*       max        size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (only the pages the section lists)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t section_pages(builder *b, size_t *out, one_doc *doc, size_t max)
{
    size_t sec = (size_t) -1, i, k, m, n = 0;
    size_t *page_of;
    unsigned char *level_of, *taken;
    /* the section node of the current state: a later revision's
     * declaration has already replaced an earlier one's (claim_slot) */
    for (i = 0; i < b->nobj; i++)
        if (b->objs[i].jcid == JCID_SECTION && b->objs[i].nkids) { sec = i; break; }
    if (sec == (size_t) -1 || !b->nspace) return 0;
    /* per space: its page object and its page's level (spaces are 1-based) */
    page_of = (size_t *) zalloc(b->zone, (b->nspace + 1) * sizeof(size_t));
    level_of = (unsigned char *) zalloc(b->zone, b->nspace + 1);
    taken = (unsigned char *) zalloc(b->zone, b->nobj ? b->nobj : 1);
    if (!page_of || !level_of || !taken) {
        b->oom = 1;
        if (page_of) zfree(b->zone, page_of);
        if (level_of) zfree(b->zone, level_of);
        if (taken) zfree(b->zone, taken);
        return 0;
    }
    for (k = 0; k <= b->nspace; k++) { page_of[k] = (size_t) -1; level_of[k] = 1; }
    mem_fill(taken, 0, b->nobj ? b->nobj : 1);
    for (i = 0; i < b->nobj; i++) {
        const bobj *o = &b->objs[i];
        if (!o->space || o->space > b->nspace) continue;
        if (o->jcid == JCID_PAGE && page_of[o->space] == (size_t) -1) page_of[o->space] = i;
        /* OneNote has three levels: a page, its subpage, and that one's */
        if (o->jcid == JCID_PAGE_META && o->level)
            level_of[o->space] = (unsigned char) (o->level > 3 ? 3 : o->level);
    }
    for (k = 0; k < b->objs[sec].nkids && n < max; k++) {
        size_t ser = obj_index(b, &b->objs[sec].kids[k]);
        if (ser == (size_t) -1 || b->objs[ser].jcid != JCID_PAGE_SERIES) continue;
        for (m = 0; m < b->objs[ser].nspaces && n < max; m++) {
            const eguid *want = &b->objs[ser].spaces[m];
            size_t sp;
            for (sp = 0; sp < b->nspace; sp++)
                if (b->spaces[sp].has_osid && b->spaces[sp].osid.n == want->n &&
                    mem_eq(b->spaces[sp].osid.guid, want->guid, 16))
                    break;
            if (sp == b->nspace) continue;               /* a space the file does not hold */
            i = page_of[sp + 1];
            if (i == (size_t) -1 || taken[i]) continue;
            taken[i] = 1;
            doc->levels[n] = level_of[sp + 1];
            out[n++] = i;
        }
    }
    zfree(b->zone, taken);
    zfree(b->zone, level_of);
    zfree(b->zone, page_of);
    return n;
}

/* ---- the public call ---------------------------------------------------- */

/*
* Function: one_doc_open
*
* Description: Parses the section image file into a page tree in zone
*              (onemodel.h). The image is borrowed and must outlive the
*              document: picture and ink payloads are views into it. The
*              document, or NULL with a short reason in *why (why may be NULL).
*              Both forms of a section are read: the revision store a desktop
*              program writes (onestore) and the server packaging SharePoint
*              keeps (onepkg) - into the same table, so phase two is one.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       The server packaging (onepkg)
*   2026-12-06  Bruli       Claude       Only the pages the section lists; levels, colour
*   2026-12-08  Bruli       Claude       The object index given back
*   2026-12-12  Bruli       Claude       A cobalt answer read as the packaging is (one_pkg_read_cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
one_doc *one_doc_open(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    builder b;
    onestore s;
    one_doc *doc;
    unsigned char *seen;
    size_t i, np;
    int packaged, cobalt;

    mem_fill(&b, 0, sizeof b);
    b.zone = zone;
    if (!file) { ONE_WHY(why, "no image"); return (one_doc *) 0; }
    /* the server packaging is read by onepkg, which has no header to
     * validate in onestore's sense; the store is then only the image, for
     * the property sets and pictures that point into it. A cobalt answer
     * (MS-FSSHTTPB, onepkg.h) holds the same data elements in another
     * envelope, and is that form for everything after its reading. */
    cobalt = one_cobalt_is(file);
    packaged = cobalt || one_pkg_is(file);
    if (packaged) onestore_view(&s, file);
    else if (!onestore_open(&s, file, why)) return (one_doc *) 0;
    b.s = &s;
    b.capgid = 16384;
    b.capfd = 8192;
    b.gid = (gident *) zalloc(zone, b.capgid * sizeof(gident));
    b.fd = (filedata *) zalloc(zone, b.capfd * sizeof(filedata));
    if (!b.gid || !b.fd) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }

    if (packaged) {
        static const one_pkg_sink sink = { pkg_space, pkg_object };
        int read = cobalt ? one_pkg_read_cobalt(zone, file, &sink, &b, &b.info.pkg, why)
                          : one_pkg_read(zone, file, &sink, &b, &b.info.pkg, why);
        b.info.packaged = 1;
        b.info.cobalt = cobalt;
        b.space = 0;
        if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
        if (!read) return (one_doc *) 0;
    } else {
        onestore_walk(&s, s.root_list, build_cb, &b, (const struct dsc$descriptor **) 0);
    }
    if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }

    /* phase two: one tree per page object, each with its own visited set */
    np = 0;
    for (i = 0; i < b.nobj; i++) if (b.objs[i].jcid == JCID_PAGE) np++;
    doc = (one_doc *) zalloc(zone, sizeof *doc);
    seen = (unsigned char *) zalloc(zone, b.nobj ? b.nobj : 1);
    if (!doc || !seen) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
    mem_fill(doc, 0, sizeof *doc);
    blk_init(&doc->blk, one_doc_BID, sizeof *doc);
    doc->zone = zone;
    doc->npage = 0;
    /* borrowed; must outlive the document, as the image/ink views and the
     * writer both read it. A view of the same memory, so the caller's
     * descriptor itself need not live on. */
    dsc64_part(&doc->src, file, 0, file->dsc64$q_length);
    doc->spaces = b.spaces;   /* kept: save needs each space's current revision */
    doc->nspace = b.nspace;
    /* the page metadata objects, in their current state (a later live
     * revision's declaration has already replaced an earlier one's): not part
     * of any page tree, but save must find them when a title changes */
    {
        size_t nm = 0, k = 0;
        for (i = 0; i < b.nobj; i++) if (b.objs[i].jcid == JCID_PAGE_META) nm++;
        if (nm) {
            doc->metas = (bmeta *) zalloc(zone, nm * sizeof(bmeta));
            if (!doc->metas) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
            for (i = 0; i < b.nobj; i++) {
                const bobj *o = &b.objs[i];
                bmeta *m;
                if (o->jcid != JCID_PAGE_META) continue;
                m = &doc->metas[k++];
                mem_fill(m, 0, sizeof *m);
                m->space = o->space;
                mem_move(&m->key, &o->key, sizeof m->key);
                m->group = o->group;
                m->decl_off = o->decl_off;
                m->decl_id = o->decl_id;
                m->pset = o->pset;
                m->title_off = o->meta_title_off;
                m->title_len = o->meta_title_len;
                mem_move(m->entity, o->entity, 16);
                m->has_entity = o->has_entity;
            }
            doc->nmeta = nm;
        }
    }
    doc->pages = np ? (one_node **) zalloc(zone, np * sizeof(one_node *)) : (one_node **) 0;
    doc->levels = np ? (unsigned char *) zalloc(zone, np) : (unsigned char *) 0;
    if (np && (!doc->pages || !doc->levels)) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
    {
        /* the pages the section lists, in its order (section_pages); a file
         * without the section's own objects gives every page object, in the
         * order of the table */
        size_t *which = np ? (size_t *) zalloc(zone, np * sizeof(size_t)) : (size_t *) 0;
        size_t nw = 0, k;
        if (np && !which) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
        if (np) nw = section_pages(&b, which, doc, np);
        if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
        if (!nw)
            for (i = 0; i < b.nobj; i++)
                if (b.objs[i].jcid == JCID_PAGE) { doc->levels[nw] = 1; which[nw++] = i; }
        for (k = 0; k < nw; k++) {
            mem_fill(seen, 0, b.nobj);
            {
                one_node *pg = build_node(&b, &b.objs[which[k]].key, seen, 0);
                if (pg) {
                    doc->levels[doc->npage] = doc->levels[k];
                    doc->pages[doc->npage++] = pg;
                }
            }
        }
        if (which) zfree(zone, which);
    }
    if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
    /* the section's colour, from its metadata (the first that gives one) */
    doc->colour = ONE_NO_COLOUR;
    for (i = 0; i < b.nobj; i++)
        if (b.objs[i].jcid == JCID_SECTION_META && b.objs[i].has_colour) { doc->colour = b.objs[i].colour; break; }
    mem_move(&doc->info, &b.info, sizeof b.info);

    /* the build tables were scratch; the tree and its text/picture spans do not
     * point into them, so give them back to the zone now */
    zfree(zone, seen);
    for (i = 0; i < b.nobj; i++) {
        if (b.objs[i].kids) zfree(zone, b.objs[i].kids);
        if (b.objs[i].spaces) zfree(zone, b.objs[i].spaces);
    }
    zfree(zone, b.objs);
    if (b.hix) zfree(zone, b.hix);
    zfree(zone, b.fd);
    zfree(zone, b.gid);
    if (b.revs) zfree(zone, b.revs);
    return doc;
}

/*
* Function: one_doc_page_count
*
* Description: The section's pages, in notebook order. Each returned node has
*              kind ONE_PAGE; its subtree is the page's positioned content.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_doc_page_count(const one_doc *doc) { return doc ? doc->npage : 0; }

/*
* Function: one_doc_page
*
* Description: The section's pages, in notebook order. Each returned node has
*              kind ONE_PAGE; its subtree is the page's positioned content.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       i          size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
one_node *one_doc_page(const one_doc *doc, size_t i)
{
    return (doc && i < doc->npage) ? doc->pages[i] : (one_node *) 0;
}

/*
* Function: one_doc_page_level
*
* Description: The level of page i of the section: 1 a page, 2 a subpage of the
*              page before it, 3 a subpage of that one - as the page's metadata
*              gives it (PageLevel); 1 for a page beyond the last.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       i          size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (subpages)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned one_doc_page_level(const one_doc *doc, size_t i)
{
    return (doc && i < doc->npage && doc->levels && doc->levels[i]) ? doc->levels[i] : 1u;
}

/*
* Function: one_doc_colour
*
* Description: The section's colour as its metadata gives it, a COLORREF
*              (0x00BBGGRR); ONE_NO_COLOUR if it gives none, or "none".
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the section's colour)
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t one_doc_colour(const one_doc *doc)
{
    return doc ? doc->colour : ONE_NO_COLOUR;
}

/*
* Function: one_doc_section_name
*
* Description: The section's display name, if the file carries one, else NULL
*              (callers fall back to the file name).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor *one_doc_section_name(const one_doc *doc)
{
    (void) doc;
    return (const struct dsc$descriptor *) 0;
}

/*
* Function: one_doc_info_get
*
* Description: What the reading of doc met (onemodel.h, one_doc_info): copied
*              to out; all zero for no document.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       doc        one_doc *       const           IN
*       out        one_doc_info *  -               OUT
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
void one_doc_info_get(const one_doc *doc, one_doc_info *out)
{
    if (doc) mem_move(out, &doc->info, sizeof *out);
    else mem_fill(out, 0, sizeof *out);
}

/* ---- pass three: editing ------------------------------------------------ */

/*
* Function: u8_next
*
* Description: The next code point of a UTF-8 string at *i (advanced past it).
*              A byte that does not start a complete sequence - a stray
*              continuation byte, a sequence cut off by the end, a value past
*              U+10FFFF or in the surrogate range - is consumed alone and read
*              as U+FFFD, so the encoder below always terminates and never
*              writes half a character.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       text       dsc64$descriptor *  const           IN
*       i          uint64_t *          -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Reads 64-bit data
*   2026-12-13  Bruli       Claude       Its check of text strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned u8_next(const struct dsc64$descriptor *text, uint64_t *i)
{
    DSC64_IN(text);
    /* unsigned bytes: lead bytes are compared with values above 0x7F */
    const uint8_t *u = (const uint8_t *) text->dsc64$pq_pointer;
    uint64_t len = u ? text->dsc64$q_length : 0;
    unsigned c = u[*i], cp;
    if (c < 0x80) { *i += 1; return c; }
    if ((c & 0xE0) == 0xC0 && *i + 1 < len && (u[*i + 1] & 0xC0) == 0x80) {
        cp = ((c & 0x1F) << 6) | (u[*i + 1] & 0x3F);
        *i += 2;
        return cp;
    }
    if ((c & 0xF0) == 0xE0 && *i + 2 < len && (u[*i + 1] & 0xC0) == 0x80 && (u[*i + 2] & 0xC0) == 0x80) {
        cp = ((c & 0x0F) << 12) | ((u[*i + 1] & 0x3F) << 6) | (u[*i + 2] & 0x3F);
        *i += 3;
        return (cp >= 0xD800 && cp <= 0xDFFF) ? 0xFFFDu : cp;
    }
    if ((c & 0xF8) == 0xF0 && *i + 3 < len && (u[*i + 1] & 0xC0) == 0x80 && (u[*i + 2] & 0xC0) == 0x80 &&
        (u[*i + 3] & 0xC0) == 0x80) {
        cp = ((c & 0x07) << 18) | ((u[*i + 1] & 0x3F) << 12) | ((u[*i + 2] & 0x3F) << 6) | (u[*i + 3] & 0x3F);
        *i += 4;
        return (cp < 0x10000 || cp > 0x10FFFF) ? 0xFFFDu : cp;
    }
    *i += 1;
    return 0xFFFDu;
}

/*
* Function: enc_utf16le
*
* Description: Encodes the UTF-8 data s into UTF-16LE in the zone, optionally
*              with a trailing NUL unit (OneNote's RichEditTextUnicode keeps
*              one). A code point above U+FFFF becomes a surrogate pair, the
*              inverse of the decoder in set_text, so text read from a page and
*              written back is the same text. The result goes into out: a
*              64-bit string of exactly the encoded length, from LIB$GET_VM_64
*              in the zone (dsc64_get1); every store is checked against that
*              length. 1, or 0 on OOM with out empty. A text that encodes to
*              nothing (empty, no terminator) leaves out empty and returns 1.
*
* Parameters:
*
*       Parameter     Datatype            const/volatile  Input/Output/Both
*       zone          unsigned int        -               IN
*       s             dsc64$descriptor *  const           IN
*       trailing_nul  int                 -               IN
*       out           dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Takes 64-bit data; stores checked
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int enc_utf16le(unsigned int zone, const struct dsc64$descriptor *s, int trailing_nul,
                       struct dsc64$descriptor *out)
{
    DSC64_IN(s);
    uint64_t i = 0, units = 0, p = 0, len = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    uint8_t *buf;
    dsc64_init(out);
    /* pass one: count UTF-16 units, in 64 bits as the text's length is */
    while (i < len) units += u8_next(s, &i) > 0xFFFF ? 2u : 1u;
    if (trailing_nul) units++;
    if (!units) return 1;
    /* the byte count is twice the units: no wrap for any length a 64-bit
     * descriptor can describe in this address space */
    if (units > UINT64_MAX / 2) return 0;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(out, units * 2, zone))) return 0;
    /* the new string's bytes, written in this function only; p ends at
     * exactly units * 2, the length that was allocated (pass one counted
     * what pass two writes), and every store tests that once more */
    buf = (uint8_t *) out->dsc64$pq_pointer;
    /* pass two: write each code point little-endian, as one unit or a pair */
    i = 0;
    while (i < len) {
        unsigned cp = u8_next(s, &i);
        if (cp > 0xFFFF) {
            unsigned v = cp - 0x10000u, hi = 0xD800u + (v >> 10), lo = 0xDC00u + (v & 0x3FF);
            if (units * 2 - p < 4) { dsc64_free1(out, zone); return 0; }
            buf[p++] = (uint8_t) (hi & 0xFF); buf[p++] = (uint8_t) (hi >> 8);
            buf[p++] = (uint8_t) (lo & 0xFF); buf[p++] = (uint8_t) (lo >> 8);
        } else {
            if (units * 2 - p < 2) { dsc64_free1(out, zone); return 0; }
            buf[p++] = (uint8_t) (cp & 0xFF);
            buf[p++] = (uint8_t) (cp >> 8);
        }
    }
    if (trailing_nul) {
        if (units * 2 - p < 2) { dsc64_free1(out, zone); return 0; }
        buf[p++] = 0;
        buf[p++] = 0;
    }
    return 1;
}

/*
* Function: w1252_byte
*
* Description: The Windows-1252 byte of the code point cp, as set_text_ascii
*              reads the byte back: below 0x80 and from 0xA0 to 0xFF the byte
*              is the code point, from 0x80 to 0x9F it is the byte whose entry
*              in W1252 is cp. -1 for a code point the code page does not have,
*              and for those no byte is read as: U+0080-U+009F (the bytes there
*              are read through the table) and U+FFFD (the five undefined bytes
*              are read as it, so it does not say which byte it was).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       cp         unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (one-byte text is edited)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w1252_byte(unsigned cp)
{
    unsigned k;
    if (cp < 0x80u || (cp >= 0xA0u && cp <= 0xFFu)) return (int) cp;
    if (cp == 0xFFFDu) return -1;
    for (k = 0; k < 32u; k++)
        if (W1252[k] == cp) return (int) (0x80u + k);
    return -1;
}

/*
* Function: enc_w1252
*
* Description: Encodes the UTF-8 data s into Windows-1252 in the zone, one byte
*              a character, optionally with a trailing NUL byte - the text of a
*              TextExtendedAscii value, the inverse of set_text_ascii. The
*              result goes into out, a 64-bit string of exactly its length from
*              LIB$GET_VM_64 in the zone (dsc64_get1); every store is checked
*              against that length. 1 (a text that encodes to nothing leaves
*              out empty); 0 with out empty if a character is not in the code
*              page (*bad set to 1) or memory ran out (*bad 0).
*
* Parameters:
*
*       Parameter     Datatype            const/volatile  Input/Output/Both
*       zone          unsigned int        -               IN
*       s             dsc64$descriptor *  const           IN
*       trailing_nul  int                 -               IN
*       out           dsc64$descriptor *  -               OUT
*       bad           int *               -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (one-byte text is edited)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int enc_w1252(unsigned int zone, const struct dsc64$descriptor *s, int trailing_nul,
                     struct dsc64$descriptor *out, int *bad)
{
    DSC64_IN(s);
    uint64_t i = 0, n = 0, p = 0, len = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    uint8_t *buf;
    dsc64_init(out);
    *bad = 0;
    /* pass one: every character must have its byte; one byte each */
    while (i < len) {
        if (w1252_byte(u8_next(s, &i)) < 0) { *bad = 1; return 0; }
        n++;
    }
    if (trailing_nul) n++;
    if (!n) return 1;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(out, n, zone))) return 0;
    /* pass two writes what pass one counted (the new string's bytes, written
     * in this function only), each store tested against the length */
    buf = (uint8_t *) out->dsc64$pq_pointer;
    i = 0;
    while (i < len) {
        int b = w1252_byte(u8_next(s, &i));
        if (b < 0 || p >= n) { dsc64_free1(out, zone); return 0; }
        buf[p++] = (uint8_t) b;
    }
    if (trailing_nul) {
        if (p >= n) { dsc64_free1(out, zone); return 0; }
        buf[p++] = 0;
    }
    return 1;
}

/*
* Function: set_text_utf8
*
* Description: Makes a copy of the UTF-8 data s in the zone (a 64-bit string,
*              dsc64_get1) the node's text, so that a re-render after an edit
*              shows the new text. The text the node showed before is not
*              freed: another node may show the same block, and the zone takes
*              it back with the document. 1, or 0 on OOM with the node
*              unchanged.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       n          one_node *          -               OUT
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       64-bit text; returns whether it worked
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_text_utf8(unsigned int zone, one_node *n, const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    struct dsc64$descriptor text;
    uint64_t len = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    dsc64_init(&text);
    /* the node's text is a string of the document's zone (the document owns
     * it, and it goes with the zone), so the bytes are copied out of the
     * caller's data into a block of exactly its length. The text it shows
     * now is not freed: another node made from the same object may show the
     * same block, and the zone takes it back with the document. */
    if (len) {
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(&text, len, zone))) return 0;
        if (!dsc64_put(&text, 0, s)) { dsc64_free1(&text, zone); return 0; }
    }
    n->text = text;
    return 1;
}

/*
* Function: node_rewritable
*
* Description: Can the revision writer redeclare this node's object? It must
*              have been read from a revision (a space), out of an object group
*              (whose id table the new group copies), by one of the two plain
*              declaration kinds - the read-only kinds carry a hash of the data
*              and are not rewritten. Objects of a .onetoc2 fail this (declared
*              inline, no group), which is intended: this model edits sections.
*              An object read from the server packaging (ONE_DECL_PKG) has no
*              group list or FileNode: its space and its property set are what
*              the packaging writer needs (it finds the declaration by the
*              space's and the object's identities).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Packaged objects are rewritable
*
* Copyright: (C) Bruli, 2026
*
*/
static int node_rewritable(const one_node *n)
{
    if (n->src_decl_id == ONE_DECL_PKG) return n->src_space != 0 && n->src_pset.cb != 0;
    return n->src_space != 0 && n->src_group.cb != 0 && n->src_decl_off != 0 && n->src_pset.cb != 0 &&
           (n->src_decl_id == ONE_FND_OBJECT_DECL_2_REFCOUNT ||
            n->src_decl_id == ONE_FND_OBJECT_DECL_2_LARGE_REFCOUNT);
}

/*
* Function: one_node_editable
*
* Description: 1 if the text of node n can be set: a ONE_RICH_TEXT run that has
*              a text value (RichEditTextUnicode or TextExtendedAscii) and an
*              object the writer can declare again (node_rewritable) - the
*              conditions one_node_set_text checks before anything else, so
*              that what the view offers for editing is what a save can carry.
*              (A text may still be refused when it is given: a character
*              Windows-1252 lacks in a one-byte run, a text that ends before
*              the run's last formatting boundary.)
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_node_editable(const one_node *n)
{
    return n && n->kind == ONE_RICH_TEXT && n->src_text_off != 0 && node_rewritable(n);
}

/*
* Function: one_node_set_text
*
* Description: Sets a ONE_RICH_TEXT node's text: UTF-8 in, as 64-bit data - a
*              run has no length limit of its own, so neither has the new text;
*              stored as the run stores its text - UTF-16LE in
*              RichEditTextUnicode, Windows-1252 in TextExtendedAscii - with
*              the trailing NUL if the source run had one. Updates the node's
*              text so a re-render shows the change, and records the pending
*              bytes for the save. Returns ONE_S_OK; ONE_E_BADARG for a null or
*              wrong-kind node or text containing a line feed or NUL anywhere
*              (a run is one paragraph: [MS-ONE] 2.2.23 forbids the line feed,
*              and a NUL would end the string early); ONE_E_UNSUPPORTED if the
*              object has no text property to replace, is not rewritable, the
*              text would end before its last run boundary, or a run of
*              one-byte text is given a character Windows-1252 does not have;
*              ONE_E_NOMEM. On any failure the node is unchanged.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           -               IN/OUT
*       node       one_node *          -               IN/OUT
*       utf8       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if utf8 is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Text as 64-bit data (no 65535-byte limit)
*   2026-12-08  Bruli       Claude       One-byte text (TextExtendedAscii) edited as one-byte text
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_node_set_text(one_doc *doc, one_node *node, const struct dsc64$descriptor *utf8)
{
    DSC64_IN_OPT(utf8);
    int src_has_nul;
    struct dsc64$descriptor enc;    /* the new text as UTF-16LE: zone memory */
    uint8_t tail[2];
    const uint8_t *u;
    uint64_t units, i, len;
    if (!doc || !node || !utf8) return ONE_E_BADARG;
    u = (const uint8_t *) utf8->dsc64$pq_pointer;
    len = u ? utf8->dsc64$q_length : 0;
    if (node->kind != ONE_RICH_TEXT) return ONE_E_BADARG;
    /* a run is one paragraph: RichEditTextUnicode "MUST NOT contain" a line
     * feed ([MS-ONE] 2.2.23), and a NUL inside would end the string for every
     * reader that stops at the terminator */
    for (i = 0; i < len; i++)
        if (u[i] == '\n' || u[i] == 0) return ONE_E_BADARG;
    /* there must be a text value to replace, in an object that can be
     * redeclared; adding the property to an object without one is not written */
    if (!node->src_text_off || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
    /* the new text in the form of the value it replaces - UTF-16LE for
     * RichEditTextUnicode, Windows-1252 for TextExtendedAscii: replacing the
     * one property with the other would change the set's property ids, and a
     * save replaces values only - keeping the source run's terminator
     * convention: OneNote stores the string with a trailing NUL (one unit,
     * one byte), and a run that had one gets one again. (The run's last bytes
     * are read through dsc64_get, which checks the offset against the source
     * image.) */
    if (node->src_text_ascii) {
        int bad;
        src_has_nul = node->src_text_len >= 1 &&
                      dsc64_get(tail, 1, &doc->src, (uint64_t) node->src_text_off + node->src_text_len - 1) &&
                      tail[0] == 0;
        if (!enc_w1252(doc->zone, utf8, src_has_nul, &enc, &bad)) return bad ? ONE_E_UNSUPPORTED : ONE_E_NOMEM;
        units = enc.dsc64$q_length - (src_has_nul ? 1u : 0u);
    } else {
        src_has_nul = node->src_text_len >= 2 &&
                      dsc64_get(tail, 2, &doc->src, (uint64_t) node->src_text_off + node->src_text_len - 2) &&
                      tail[0] == 0 && tail[1] == 0;
        if (!enc_utf16le(doc->zone, utf8, src_has_nul, &enc)) return ONE_E_NOMEM;
        units = enc.dsc64$q_length / 2 - (src_has_nul ? 1u : 0u);
    }
    /* Text runs. TextRunIndex holds the character positions where formatting
     * runs end, each "from zero through the length of the string" ([MS-ONE]
     * 2.2.76). Replacing the text leaves that table as it is, which is valid
     * as long as the new string is at least as long as the last boundary -
     * the runs then cover the new text at their old positions. A shorter
     * string would leave a boundary past its end; fixing that means dropping
     * runs, and with them entries of TextRunFormatting and the references and
     * reference counts behind those. That is not written yet, so the edit is
     * refused here rather than saved as a paragraph OneNote may reject.
     * (units: the characters of the new text, counted above - UTF-16 units,
     * or bytes of one-byte text, which is what the run index counts in.) */
    if (node->src_run_max > units) { dsc64_free1(&enc, doc->zone); return ONE_E_UNSUPPORTED; }
    /* the read view (UTF-8) is made first, so that a failure leaves the node
     * as it was: the text it shows and the text it saves never disagree */
    if (!set_text_utf8(doc->zone, node, utf8)) { dsc64_free1(&enc, doc->zone); return ONE_E_NOMEM; }
    /* an earlier edit of the same node is replaced: its text goes back to
     * the zone before the new one takes its place (edit_text is this
     * node's own, made by enc_utf16le for it alone) */
    dsc64_free1(&node->edit_text, doc->zone);
    /* the node takes the string over: the descriptor is copied (24 bytes -
     * below the size at which a compiler calls memcpy for an assignment),
     * and enc is not freed here */
    node->edit_text = enc;
    node->edits |= ONE_EDIT_TEXT;
    return ONE_S_OK;
}

/*
* Function: one_node_move
*
* Description: Move / resize a node on the page, in half-inches. Returns
*              ONE_S_OK, or ONE_E_UNSUPPORTED - with the node unchanged - when
*              the object does not carry both values being set (has_x/has_y,
*              has_w/has_h) or is not rewritable: giving an object a property
*              it lacks is not written yet.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       node       one_node *  -               IN/OUT
*       x          float       -               IN
*       y          float       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       The unit named: half-inches ([MS-ONE] 2.3)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_node_move(one_node *node, float x, float y)
{
    if (!node) return ONE_E_BADARG;
    /* both offsets must already be properties of the object: save replaces
     * values, it does not add a property (see onemodel.h) */
    if (!node->src_pos_off[0] || !node->src_pos_off[1] || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
    node->pos.x = x; node->pos.has_x = 1;
    node->pos.y = y; node->pos.has_y = 1;
    node->edits |= ONE_EDIT_X | ONE_EDIT_Y;
    return ONE_S_OK;
}

/*
* Function: one_node_resize
*
* Description: as one_node_move, for width and height: both must already be
*              properties of the object, because save replaces values and does
*              not add any
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       node       one_node *  -               IN/OUT
*       w          float       -               IN
*       h          float       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_node_resize(one_node *node, float w, float h)
{
    if (!node) return ONE_E_BADARG;
    if (!node->src_pos_off[2] || !node->src_pos_off[3] || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
    node->pos.w = w; node->pos.has_w = 1;
    node->pos.h = h; node->pos.has_h = 1;
    node->edits |= ONE_EDIT_W | ONE_EDIT_H;
    return ONE_S_OK;
}

/* ---- pass three: saving -------------------------------------------------- */

/*
* Function: wr32
*
* Description: Stores v at p as four bytes, little-endian.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       p          uint8_t *  -               OUT
*       v          uint32_t   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); p[2] = (uint8_t) (v >> 16); p[3] = (uint8_t) (v >> 24);
}

/*
* Function: decl_rewritable
*
* Description: the same test as node_rewritable, for an object described by its
*              declaration fields rather than by a node
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       space      uint32_t  -               IN
*       group      one_fcr   -               IN
*       decl_off   size_t    -               IN
*       decl_id    uint16_t  -               IN
*       pset       one_fcr   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Packaged objects are rewritable
*
* Copyright: (C) Bruli, 2026
*
*/
static int decl_rewritable(uint32_t space, one_fcr group, size_t decl_off, uint16_t decl_id, one_fcr pset)
{
    /* the same test as node_rewritable, packaged objects included */
    if (decl_id == ONE_DECL_PKG) return space != 0 && pset.cb != 0;
    return space != 0 && group.cb != 0 && decl_off != 0 && pset.cb != 0 &&
           (decl_id == ONE_FND_OBJECT_DECL_2_REFCOUNT || decl_id == ONE_FND_OBJECT_DECL_2_LARGE_REFCOUNT);
}

/*
* Function: gather_edits
*
* Description: the edited nodes of a subtree: counted when v is NULL, else
*              stored
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       n          one_node *   -               IN/OUT
*       v          one_node **  -               IN/OUT
*       k          size_t *     -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void gather_edits(one_node *n, one_node **v, size_t *k)
{
    one_node *c;
    if (!n) return;
    if (n->edits) { if (v) v[*k] = n; (*k)++; }
    for (c = n->first_child; c; c = c->next) gather_edits(c, v, k);
}

/*
* Function: first_text
*
* Description: The run that holds a page's title: the first rich text below the
*              page's title node (jcidTitleNode's first outline is the title
*              line; the date and time lines follow in a second outline). NULL
*              if the page has no title node or the title has no text run.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       n          one_node *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *first_text(one_node *n)
{
    one_node *c, *r;
    if (!n) return (one_node *) 0;
    if (n->kind == ONE_RICH_TEXT) return n;
    for (c = n->first_child; c; c = c->next)
        if ((r = first_text(c)) != (one_node *) 0) return r;
    return (one_node *) 0;
}

/*
* Function: title_run
*
* Description: the page's title run, found through the page's ONE_TITLE child;
*              a page without a title node has none
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       page       one_node *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *title_run(one_node *page)
{
    one_node *c;
    if (!page) return (one_node *) 0;
    for (c = page->first_child; c; c = c->next)
        if (c->kind == ONE_TITLE) return first_text(c);
    return (one_node *) 0;
}

/*
* Function: rewrite_pset
*
* Description: Build the property set an edited object gets in the new
*              revision: a copy of the set `pset` with the edited values
*              replaced. text_off/text_len is the length-prefixed value to
*              replace with newtext, a 64-bit descriptor (text_off 0 = no text
*              change); n, if not NULL, is the node whose edited position and
*              size floats are to be stored as well. 1 with the new set in out
*              - a 64-bit string of its exact length from LIB$GET_VM_64 in the
*              document's zone, which the caller frees with dsc64_free1 - or 0
*              with out empty and *st and *why set.
*
*              pad8: the set is padded with zeros to a multiple of 8, as the
*              revision store requires ([MS-ONESTORE] 2.6.1). The server
*              packaging keeps a set at its exact length - a file from
*              SharePoint has sets of 26 and 294 bytes - so a set for it is not
*              padded (any padding the source set had is left out too:
*              one_propset_extent finds where the content ends).
*
*              Why a splice works. A PropertySet has no offset table and no
*              total length - it is a count, the property ids, then the values
*              back to back, each value sized by its own type ([MS-ONESTORE]
*              2.6.7). So replacing one length- prefixed value is: everything
*              before its 4-byte length, the new length, the new bytes,
*              everything after the old bytes - nothing else in the set refers
*              to a position. The reference streams in front (OIDs, OSIDs,
*              ContextIDs) are copied unchanged, so the object still references
*              exactly the objects it did, in the same order, which is what
*              lets the writer keep the declaration's flags and every reference
*              count as they are.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           -               IN/OUT
*       s          onestore *          const           IN
*       pset       one_fcr             -               IN
*       text_off   uint32_t            -               IN
*       text_len   uint32_t            -               IN
*       newtext    dsc64$descriptor *  const           IN
*       n          one_node *          const           IN
*       pad8       int                 -               IN
*       out        dsc64$descriptor *  -               OUT
*       st         unsigned int *      -               OUT
*       why        dsc$descriptor **   const           IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if newtext is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-08  Bruli       Claude       pad8: the packaging's sets are not padded
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rewrite_pset(one_doc *doc, const onestore *s, one_fcr pset,
                        uint32_t text_off, uint32_t text_len, const struct dsc64$descriptor *newtext,
                        const one_node *n, int pad8, struct dsc64$descriptor *out,
                        unsigned int *st, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    DSC64_IN(newtext);
    size_t base = (size_t) pset.stp, content = 0, toff = 0, told = 0, tnew = 0, newlen, padded;
    struct dsc64$descriptor part;   /* a piece of the source set, or of out */
    uint8_t num[4];
    int k, ok = 1;

    dsc64_init(out);
    /* where the set's content ends and its padding begins; refuses a set
     * whose tail is not padding, i.e. one this code does not fully understand */
    if (!one_propset_extent(s, pset, &content, why)) { *st = ONE_E_CORRUPT; return 0; }

    if (text_off) {
        /* the recorded span must be a length-prefixed value inside this set:
         * its 4-byte length sits right before it and says the same length
         * (read through dsc64_get, which checks the offset against the image) */
        if (text_off < base + 4 || text_off - base > content ||
            text_len > content - (text_off - base) ||
            !dsc64_get(num, 4, &doc->src, (uint64_t) text_off - 4) || rd32(num) != text_len) {
            ONE_WHY(why, "text value is not where the object's property set has it");
            *st = ONE_E_CORRUPT; return 0;
        }
        toff = text_off - base;
        told = text_len;
        tnew = (size_t) newtext->dsc64$q_length;
    }
    newlen = content - told + tnew;
    /* "The total size ... MUST be a multiple of 8" ([MS-ONESTORE] 2.6.1): up
     * to 7 zero bytes of padding, recomputed for the new length - in the
     * revision store; the packaging stores the set as it is (pad8 0) */
    padded = pad8 ? (newlen + 7u) & ~(size_t) 7u : newlen;
    if (padded > 0x7FFFFFFFu) { ONE_WHY(why, "property set too large"); *st = ONE_E_UNSUPPORTED; return 0; }
    if (!padded || !$VMS_STATUS_SUCCESS(dsc64_get1(out, padded, doc->zone))) {
        ONE_WHY(why, "out of memory"); *st = ONE_E_NOMEM; return 0;
    }

    /* The new set is put together from pieces of the source set (parts of
     * the image's descriptor, which dsc64_part clamps to the image) and the
     * new text, each stored with dsc64_put, which refuses a piece that does
     * not lie inside the new set. By the arithmetic above every piece fits;
     * "ok" records that the checked routines agree. */
    if (text_off) {
        dsc64_part(&part, &doc->src, base, toff - 4);
        ok &= dsc64_put(out, 0, &part);
        wr32(num, (uint32_t) tnew);
        dsc64_view(&part, num, 4);
        ok &= dsc64_put(out, toff - 4, &part);
        ok &= dsc64_put(out, toff, newtext);
        dsc64_part(&part, &doc->src, base + toff + told, content - toff - told);
        ok &= dsc64_put(out, toff + tnew, &part);
    } else {
        dsc64_part(&part, &doc->src, base, content);
        ok &= dsc64_put(out, 0, &part);
    }
    /* the padding: the tail of the new set, as a part of it, set to zero */
    dsc64_part(&part, out, newlen, padded - newlen);
    dsc64_fill(&part, 0);

    /* position and size: 4-byte floats, overwritten in the copy. A float
     * that lies after the replaced text has moved by the length difference.
     * The float's bytes are stored as the machine holds them, which is the
     * file's order (little-endian IEEE) on every target this builds for -
     * the same assumption rd_f32 makes when reading them. */
    for (k = 0; n && k < 4; k++) {
        size_t off;
        const float *val = k == 0 ? &n->pos.x : k == 1 ? &n->pos.y : k == 2 ? &n->pos.w : &n->pos.h;
        if (!(n->edits & (ONE_EDIT_X << k))) continue;
        if (n->src_pos_off[k] < base || n->src_pos_off[k] - base > content ||
            content - (n->src_pos_off[k] - base) < 4) {
            ONE_WHY(why, "position value is not where the object's property set has it");
            dsc64_free1(out, doc->zone);
            *st = ONE_E_CORRUPT; return 0;
        }
        off = n->src_pos_off[k] - base;
        if (text_off && off >= toff) off = off - told + tnew;
        dsc64_view(&part, val, 4);
        ok &= dsc64_put(out, off, &part);
    }
    if (!ok) {
        ONE_WHY(why, "internal: a piece of the new property set did not fit it");
        dsc64_free1(out, doc->zone);
        *st = ONE_E_CORRUPT; return 0;
    }
    return 1;
}

typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    uint32_t space;
    eguid    key;                   /* the object's identity                */
    one_fcr  group;
    size_t   decl_off;
    one_fcr  old;                   /* its current property set             */
    struct dsc64$descriptor pset;   /* the new property set: zone memory */
} pend;
#define pend_BID BLK$K_PEND

/*
* Function: queue_title_metas
*
* Description: Queue the cached-title updates a title edit implies: the page
*              metadata object of the page's own space, and every page metadata
*              object elsewhere (the section's space) that carries the same
*              entity GUID - see bmeta. `run` is the page's edited title run.
*              Returns ONE_S_OK or a failure of rewrite_pset.
*
*              A metadata object that cannot be rewritten (no CachedTitleString
*              property, a read-only declaration) is left as it is, without
*              failing the save: the cached title is a copy for display, and a
*              stale copy is a smaller harm than refusing to save the user's
*              edit. An emptied title is not copied either - for a page without
*              a title OneNote derives the listed name from the page's content
*              by rules of its own, so the old cached name is left for it to
*              replace.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       doc        one_doc *          -               IN/OUT
*       s          onestore *         const           IN
*       run        one_node *         const           IN
*       pq         pend *             -               IN/OUT
*       npq        size_t *           -               IN/OUT
*       why        dsc$descriptor **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Queued objects told apart by identity; the old set kept
*   2026-12-08  Bruli       Claude       A one-byte title's cached copies written as UTF-16
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int queue_title_metas(one_doc *doc, const onestore *s, const one_node *run,
                                      pend *pq, size_t *npq, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    const bmeta *own = (const bmeta *) 0;
    size_t i, j, body;
    uint8_t two[2];                 /* a string's last UTF-16 unit, read out */
    unsigned int st = ONE_S_OK;
    struct dsc64$descriptor u16;    /* the new title as UTF-16: a view of the
                                     * run's pending bytes, or - for one-byte
                                     * text - a string of its own (made) */
    int made = 0;

    /* The cached title is UTF-16 (CachedTitleString) whatever the run keeps.
     * A run of Unicode text has the new title's UTF-16 pending already,
     * without its terminator unit here (set_text never lets a NUL into the
     * text itself, so a trailing zero unit is the terminator); for a run of
     * one-byte text it is made from the run's new text (its UTF-8 read view,
     * which set_text replaced). */
    if (run->src_text_ascii) {
        if (!enc_utf16le(doc->zone, &run->text, 0, &u16)) { ONE_WHY(why, "out of memory"); return ONE_E_NOMEM; }
        made = 1;
        body = (size_t) u16.dsc64$q_length;
    } else {
        body = (size_t) run->edit_text.dsc64$q_length;
        if (body >= 2 && dsc64_get(two, 2, &run->edit_text, body - 2) && two[0] == 0 && two[1] == 0) body -= 2;
        dsc64_part(&u16, &run->edit_text, 0, body);
    }
    if (!body) { if (made) dsc64_free1(&u16, doc->zone); return ONE_S_OK; }

    for (i = 0; i < doc->nmeta; i++)
        if (doc->metas[i].space == run->src_space) { own = &doc->metas[i]; break; }

    for (i = 0; i < doc->nmeta; i++) {
        const bmeta *m = &doc->metas[i];
        struct dsc64$descriptor text, ps, piece;
        uint32_t tlen;
        int nul, ok;
        if (m != own && !(own && own->has_entity && m->has_entity && mem_eq(m->entity, own->entity, 16))) continue;
        if (!m->title_off || !decl_rewritable(m->space, m->group, m->decl_off, m->decl_id, m->pset)) continue;
        /* already queued? The same object in the same space: its identity
         * says so in either form (in the packaging every decl_off is 0) */
        for (j = 0; j < *npq; j++)
            if (pq[j].space == m->space && pq[j].key.n == m->key.n && mem_eq(pq[j].key.guid, m->key.guid, 16)) break;
        if (j < *npq) continue;

        /* keep this copy's own terminator convention */
        nul = m->title_len >= 2 &&
              dsc64_get(two, 2, &doc->src, (uint64_t) m->title_off + m->title_len - 2) &&
              two[0] == 0 && two[1] == 0;
        tlen = (uint32_t) body + (nul ? 2u : 0u);
        /* this copy's title: the run's text without its terminator, and a
         * terminator of its own if the copy had one - built in a 64-bit
         * string of exactly that length */
        dsc64_init(&text);
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(&text, tlen, doc->zone))) {
            if (made) dsc64_free1(&u16, doc->zone);
            ONE_WHY(why, "out of memory");
            return ONE_E_NOMEM;
        }
        dsc64_part(&piece, &u16, 0, body);
        ok = dsc64_put(&text, 0, &piece);
        if (nul) {
            two[0] = 0; two[1] = 0;
            dsc64_view(&piece, two, 2);
            ok &= dsc64_put(&text, body, &piece);
        }
        ok = ok && rewrite_pset(doc, s, m->pset, m->title_off, m->title_len, &text,
                                (const one_node *) 0, !doc->info.packaged, &ps, &st, why);
        dsc64_free1(&text, doc->zone);
        if (!ok) {
            if (made) dsc64_free1(&u16, doc->zone);
            return st != ONE_S_OK ? st : ONE_E_CORRUPT;
        }
        blk_init(&pq[*npq].blk, pend_BID, sizeof pq[*npq]);
        pq[*npq].space    = m->space;
        mem_move(&pq[*npq].key, &m->key, sizeof pq[*npq].key);
        pq[*npq].group    = m->group;
        pq[*npq].decl_off = m->decl_off;
        pq[*npq].old      = m->pset;
        pq[*npq].pset     = ps;
        (*npq)++;
    }
    if (made) dsc64_free1(&u16, doc->zone);
    return ONE_S_OK;
}

/*
* Function: one_doc_save
*
* Description: Write the (edited) document to a [MS-ONESTORE] image: out
*              receives it as a 64-bit string allocated in the document's zone
*              with LIB$GET_VM_64 (dsc64_get1), which goes back with
*              dsc64_free1(out, zone) or with the zone; out is emptied first
*              and stays empty on failure. With no recorded edit the image is a
*              byte copy of the source. Otherwise it is the source with one new
*              revision per edited page, in the source's own form - appended to
*              the revision store (one_rev_append), or written into the server
*              packaging as SharePoint keeps a page's changes (one_pkg_append)
*              - and rnd supplies the random bytes for the new GUIDs (pass
*              plat_random; it may be NULL only when nothing was edited).
*
*              Returns ONE_S_OK, or one of the failures of one_rev_append
*              (onerev.h) or one_pkg_append (onepkg.h) with a reason in *why;
*              on failure nothing is returned. The document itself still
*              describes the SOURCE image afterwards - its nodes keep their
*              recorded edits and their offsets into the old bytes - so to go
*              on editing, open the saved image as a new document.
*
*              Not verified: that OneNote accepts the result. The image is read
*              back by this reader and its checksums are the ones real files
*              carry, but no OneNote was available to open it; test on a copy
*              of a notebook.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           -               IN/OUT
*       rnd        one_rand_fn         -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       A packaged section saved in the packaging
*   2026-12-11  Bruli       Claude       The two writers are two branches; no jump over the second one
*   2026-12-12  Bruli       Claude       A section read through cobalt refused: its saving is Put Changes
*   2026-12-12  Bruli       Claude       A section read through cobalt saved by a Put Changes request
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_doc_save(one_doc *doc, one_rand_fn rnd, struct dsc64$descriptor *out,
                          const struct dsc$descriptor **why)
{
    onestore s;
    one_node **ed = (one_node **) 0;
    pend *pq = (pend *) 0;
    one_rev_obj *objs = (one_rev_obj *) 0;
    one_rev_space *sps = (one_rev_space *) 0;
    one_pkg_edit *pe = (one_pkg_edit *) 0;
    size_t i, k, ned = 0, npq = 0, nfill = 0, nsp = 0;
    unsigned int st = ONE_S_OK;

    if (!doc || !out) return ONE_E_BADARG;
    dsc64_init(out);
    if (!doc->src.dsc64$pq_pointer || !doc->src.dsc64$q_length) { ONE_WHY(why, "no source image"); return ONE_E_BADARG; }

    for (i = 0; i < doc->npage; i++) gather_edits(doc->pages[i], (one_node **) 0, &ned);
    if (!ned) {
        /* nothing changed: the saved image is the source, byte for byte. No
         * revision is appended for a save that changes nothing - a new
         * transaction would tell every client its cached copy is stale. */
        /* nothing was edited: a copy of the source, in a string of its size */
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(out, doc->src.dsc64$q_length, doc->zone))) {
            ONE_WHY(why, "out of memory");
            return ONE_E_NOMEM;
        }
        if (!dsc64_put(out, 0, &doc->src)) { dsc64_free1(out, doc->zone); return ONE_E_CORRUPT; }
        return ONE_S_OK;
    }
    if (!rnd) { ONE_WHY(why, "edits need a random source for new GUIDs"); return ONE_E_BADARG; }
    /* the property sets are parsed through a onestore over the image: the
     * revision store's opened, the packaging's a view (it has no revision
     * store header to open - one_doc_open reads it the same way) */
    if (doc->info.packaged) onestore_view(&s, &doc->src);
    else if (!onestore_open(&s, &doc->src, why)) return ONE_E_CORRUPT;

    /* every edited node becomes one redeclared object, and a title edit may
     * add each page metadata object once: ned + nmeta bounds the queue */
    ed   = (one_node **) zalloc(doc->zone, ned * sizeof *ed);
    pq   = (pend *) zalloc(doc->zone, (ned + doc->nmeta) * sizeof *pq);
    objs = (one_rev_obj *) zalloc(doc->zone, (ned + doc->nmeta) * sizeof *objs);
    /* at most one entry per space that exists; fewer if some have no edits */
    sps  = (one_rev_space *) zalloc(doc->zone, (doc->nspace ? doc->nspace : 1) * sizeof *sps);
    if (!ed || !pq || !objs || !sps) { st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done; }
    k = 0;
    for (i = 0; i < doc->npage; i++) gather_edits(doc->pages[i], ed, &k);

    /* the edit calls only record what can be saved; check again all the same,
     * since the fields are public and a caller may have set them by hand */
    for (k = 0; k < ned; k++) {
        const one_node *n = ed[k];
        if (!node_rewritable(n) || n->src_space > doc->nspace ||
            ((n->edits & ONE_EDIT_TEXT) && (!n->src_text_off || !n->edit_text.dsc64$pq_pointer)) ||
            ((n->edits & ONE_EDIT_X) && !n->src_pos_off[0]) || ((n->edits & ONE_EDIT_Y) && !n->src_pos_off[1]) ||
            ((n->edits & ONE_EDIT_W) && !n->src_pos_off[2]) || ((n->edits & ONE_EDIT_H) && !n->src_pos_off[3])) {
            st = ONE_E_UNSUPPORTED;
            ONE_WHY(why, "an edit adds a property or changes an object that cannot be rewritten");
            goto done;
        }
    }

    /* the new property set of every edited node */
    for (k = 0; k < ned; k++) {
        const one_node *n = ed[k];
        int text = (n->edits & ONE_EDIT_TEXT) != 0;
        struct dsc64$descriptor ps;
        if (!rewrite_pset(doc, &s, n->src_pset, text ? n->src_text_off : 0, n->src_text_len,
                          &n->edit_text, n, !doc->info.packaged, &ps, &st, why))
            goto done;
        blk_init(&pq[npq].blk, pend_BID, sizeof pq[npq]);
        pq[npq].space    = n->src_space;
        mem_move(pq[npq].key.guid, n->oid_guid, 16);
        pq[npq].key.n    = n->oid_n;
        pq[npq].group    = n->src_group;
        pq[npq].decl_off = n->src_decl_off;
        pq[npq].old      = n->src_pset;
        pq[npq].pset     = ps;
        npq++;
    }
    /* and, where a page's title run was edited, its cached titles */
    for (i = 0; i < doc->npage; i++) {
        const one_node *run = title_run(doc->pages[i]);
        if (!run || !(run->edits & ONE_EDIT_TEXT)) continue;
        st = queue_title_metas(doc, &s, run, pq, &npq, why);
        if (st != ONE_S_OK) goto done;
    }

    if (doc->info.packaged) {
        /* the packaging writer: each queued object by its space's identity
         * and its own, with the set it had and the set it gets */
        pe = (one_pkg_edit *) zalloc(doc->zone, npq * sizeof *pe);
        if (!pe) { st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done; }
        mem_fill(pe, 0, npq * sizeof *pe);
        for (k = 0; k < npq; k++) {
            const bspace *bs;
            if (!pq[k].space || pq[k].space > doc->nspace || !doc->spaces[pq[k].space - 1].has_osid) {
                st = ONE_E_CORRUPT;
                ONE_WHY(why, "internal: an edited object's space has no identity");
                goto done;
            }
            bs = &doc->spaces[pq[k].space - 1];
            blk_init(&pe[k].blk, one_pkg_edit_BID, sizeof pe[k]);
            mem_move(pe[k].osid.guid, bs->osid.guid, 16);
            pe[k].osid.n = bs->osid.n;
            mem_move(pe[k].key.guid, pq[k].key.guid, 16);
            pe[k].key.n = pq[k].key.n;
            pe[k].pset_old = pq[k].old;
            /* a view: pq keeps the string and frees it at "done" */
            dsc64_part(&pe[k].pset, &pq[k].pset, 0, pq[k].pset.dsc64$q_length);
        }
        /* a section read from a cobalt answer has no file to write back: it
         * is saved as OneNote Online saves one, by a Put Changes of only the
         * new parts (onepkg.h, "saving through cobalt"), and out is that
         * request; a packaged file gets its new image */
        st = doc->info.cobalt ? one_pkg_put_changes(doc->zone, &doc->src, pe, npq, rnd, out, why)
                              : one_pkg_append(doc->zone, &doc->src, pe, npq, rnd, out, why);
    } else {
        /* One revision per object space that has something queued. The objects
         * of a space are laid out next to each other in objs, so each space's
         * entry for the writer is a plain sub-array. */
        for (i = 1; i <= doc->nspace; i++) {
            const bspace *bs = &doc->spaces[i - 1];
            size_t first = nfill;
            for (k = 0; k < npq; k++) {
                if (pq[k].space != i) continue;
                blk_init(&objs[nfill].blk, one_rev_obj_BID, sizeof objs[nfill]);
                objs[nfill].decl_off = pq[k].decl_off;
                objs[nfill].group    = pq[k].group;
                /* the writer reads the set through a view; pq keeps the string
                 * and frees it at "done" */
                dsc64_part(&objs[nfill].pset, &pq[k].pset, 0, pq[k].pset.dsc64$q_length);
                nfill++;
            }
            if (nfill == first) continue;                  /* nothing in this space */
            mem_fill(&sps[nsp], 0, sizeof sps[nsp]);
            sps[nsp].revlist = bs->revlist;
            mem_move(sps[nsp].rid_cur, bs->rid, 20);
            mem_move(sps[nsp].roots, bs->roots, sizeof bs->roots);
            sps[nsp].nroots  = bs->nroots;
            sps[nsp].objs    = &objs[first];
            sps[nsp].nobjs   = nfill - first;
            nsp++;
        }

        st = one_rev_append(doc->zone, &s, sps, nsp, rnd, out, why);
    }
done:
    /* the new property sets were copied into the image (or never used) */
    if (pq) for (k = 0; k < npq; k++) dsc64_free1(&pq[k].pset, doc->zone);
    if (ed) zfree(doc->zone, ed);
    if (pq) zfree(doc->zone, pq);
    if (objs) zfree(doc->zone, objs);
    if (sps) zfree(doc->zone, sps);
    if (pe) zfree(doc->zone, pe);
    return st;
}
