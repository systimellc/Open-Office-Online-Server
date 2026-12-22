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
#define PRID_INK_ROP      0x0C003413u   /* raster operation: 9 MaskPen (a highlighter)     */
#define PRID_INK_SCALE_X  0x14001C46u   /* an ink container's scale in x (float)           */
#define PRID_INK_SCALE_Y  0x14001C47u   /*   ... and in y                                  */
#define PRID_FDO_EXT      0x1C003424u   /* ... and its extension, UTF-16       */
#define PRID_FDO_GUID     0x1C00343Eu   /* FileDataObject_GUID: a file data
                                         * object's identity in the server
                                         * packaging ([MS-ONESTORE] 2.7.6)  */
/* How a paragraph looks ([MS-ONE] 2.2.25, 2.2.43, 2.2.44, 2.2.76, 2.2.77):
 * its text references its style and its runs' formats, its element its list
 * item; the objects referenced say what they set. Read by look_cb. */
#define JCID_PARA_STYLE   0x0012004Du   /* jcidParagraphStyleObject(ForText)  */
#define JCID_LIST         0x00060012u   /* jcidNumberListNode                 */
#define JCID_TABLE        0x00060022u   /* jcidTableNode                      */
#define JCID_TABLE_ROW    0x00060023u   /* jcidTableRowNode                   */
#define JCID_TABLE_CELL   0x00060024u   /* jcidTableCellNode                  */
#define PRID_TABLE_ROWS   0x14001D57u   /* RowCount                           */
#define PRID_TABLE_COLS   0x14001D58u   /* ColumnCount                        */
#define PRID_TABLE_BORDERS 0x08001D5Eu  /* TableBordersVisible (a boolean)    */
#define PRID_TABLE_WIDTHS 0x1C001D66u   /* TableColumnWidths                  */
#define PRID_TABLE_LOCKED 0x1C001D7Du   /* TableColumnsLocked                 */
#define PRID_CELL_SHADING 0x14001E26u   /* CellShadingColor (a COLORREF)      */
#define PRID_PARA_STYLE   0x2000342Cu   /* ParagraphStyle (one reference)     */
#define PRID_RUN_FORMATS  0x24001E13u   /* TextRunFormatting (references)     */
#define PRID_LIST_NODES   0x24001C26u   /* ListNodes (references)             */
#define PRID_STYLE_ID     0x1C00345Au   /* ParagraphStyleId (UTF-16)          */
#define PRID_CHILD_LEVEL  0x0C001C03u   /* OutlineElementChildLevel: how many levels an
                                         * element stands below its parent, one byte */
#define PRID_PARA_ALIGN   0x0C003477u   /* ParagraphAlignment: a text's, ONE_ALIGN_*
                                         * in one byte ([MS-ONE] 2.2.23)      */
#define PRID_SPACE_BEFORE 0x1400342Eu   /* ParagraphSpaceBefore, ParagraphSpaceAfter,     */
#define PRID_SPACE_AFTER  0x1400342Fu   /* ParagraphLineSpacingExact: a text's, each a   */
#define PRID_LINE_SPACING 0x14003430u   /* float of half-inches (onepkg.h, ONE_SPACE_*)  */
#define PRID_ALIGN_PARENT 0x14001C3Eu   /* LayoutAlignmentInParent: a picture's in its
                                         * paragraph: its three low bits 1 left, 2
                                         * centre, 3 right ([MS-ONE] 2.3.27, 2.3.2) */
/* A note tag: of the text, picture or table it is on NoteTagStates, an array
 * of property sets, each referencing its definition; and that object
 * ([MS-ONE] NoteTagStates, jcidNoteTagSharedDefinitionContainer) */
#define JCID_TAG_DEF      0x00120043u   /* jcidNoteTagSharedDefinitionContainer */
#define PRID_TAG_DEF      0x20003488u   /* NoteTagDefinitionOid (one reference) */
#define PRID_TAG_CREATED  0x1400346Eu   /* NoteTagCreated (Time32)            */
#define PRID_TAG_DONE_AT  0x1400346Fu   /* NoteTagCompleted (Time32), 0: not  */
#define PRID_TAG_STATUS   0x10003470u   /* ActionItemStatus: bit 0 completed; the
                                         * others are a task's of Outlook     */
#define PRID_TAG_TYPE     0x10003463u   /* ActionItemType: its number         */
#define PRID_TAG_SHAPE    0x10003464u   /* NoteTagShape: its drawing          */
#define PRID_TAG_LABEL    0x1C003468u   /* NoteTagLabel (UTF-16 with a null)  */
#define PRID_TAG_HIGH     0x14003465u   /* NoteTagHighlightColor, a COLORREF  */
#define PRID_LIST_FORMAT  0x1C001C1Au   /* NumberListFormat: a count, then the
                                         * characters, 16 bits each         */
#define PRID_BOLD         0x08001C04u   /* booleans: the ID's top bit is the value */
#define PRID_ITALIC       0x08001C05u
#define PRID_UNDERLINE    0x08001C06u
#define PRID_STRIKE       0x08001C07u
#define PRID_SUPERSCRIPT  0x08001C08u
#define PRID_SUBSCRIPT    0x08001C09u
#define PRID_HIDDEN       0x08001E16u   /* Hidden: a hyperlink's field code     */
#define PRID_HYPERLINK    0x08001E14u   /* Hyperlink: a link's field code and
                                         * the text it shows (onepkg.h,
                                         * ONE_FMT_LINK)                      */
#define PRID_HYPERLINK_PROT 0x08001E19u /* HyperlinkProtected: a link with a
                                         * field code; false: an address
                                         * typed as text (ONE_FMT_ADDRESS)    */
#define PRID_FONT         0x1C001C0Au   /* Font (UTF-16, with a null)          */
#define PRID_FONT_SIZE    0x10001C0Bu   /* FontSize, half-points               */
#define PRID_FONT_COLOUR  0x14001C0Cu   /* FontColor, a COLORREF               */
#define PRID_HIGHLIGHT    0x14001C0Du   /* Highlight, a COLORREF               */
#define COLOUR_SET_MASK   0xFF000000u   /* a COLORREF with a high byte is "automatic"
                                         * (OneNote writes 0xFF000000 so)      */
#define LIST_NUMBER_MARK  0xFFFDu       /* NumberListFormat: the number's place */
/* Who wrote a paragraph (onepkg.c, "Who wrote a paragraph"): its element
 * references an author object as who wrote it first and who changed it
 * last, and says when it was changed; the author object holds the name.
 * Read by look_cb, put on the element's node by look_node. */
#define JCID_AUTHOR       0x00120001u   /* jcidReadOnlyPersistablePropertyContainerForAuthor */
#define PRID_AUTHOR       0x1C001D75u   /* Author: the name, UTF-16 with a null */
#define PRID_AUTHOR_FIRST 0x20001D78u   /* AuthorOriginal (one reference)      */
#define PRID_AUTHOR_LAST  0x20001D79u   /* AuthorMostRecent (one reference)    */
#define PRID_MODIFIED     0x14001D7Au   /* LastModifiedTime (Time32)           */

/* an object identity: its GUID and n (an ExtendedGUID, [MS-ONESTORE] 2.5.1) */
typedef struct { uint8_t guid[16]; uint32_t n; } eguid;

/* A page's version history ([MS-ONE] 2.1.8). The page's object space has,
 * beside its cell in the default context, one in the history's own context:
 * its root is a jcidVersionHistoryContent whose children are the versions,
 * newest first, each a jcidVersionProxy that says when the version was made
 * (a FILETIME: the date Office Online Server lists it under), who made it
 * (AuthorMostRecent, an author object of that context) and which context
 * holds its page (a context of the same space: one entry of the proxy's
 * cells). The objects of that context are not put into the object table:
 * the history's root has the same identity on every page, so the table,
 * which is keyed by identity alone, could hold one history only. They are
 * collected in tables of their own while they come (pkg_history) and made
 * the page's versions when the next cell begins (history_end). */
static const uint8_t HISTORY_CTX_[16] = { 0x7F, 0x49, 0x11, 0x71, 0x6B, 0x1B, 0x09, 0x42,
                                          0x94, 0x91, 0xC9, 0x8B, 0x04, 0xCF, 0x4C, 0x5A };
/* ... {7111497F-1B6B-4209-9491-C98B04CF4C5A}, as its bytes are stored; n 1 */
#define JCID_VERSIONS      0x0006003Cu   /* jcidVersionHistoryContent           */
#define JCID_VERSION       0x0006003Du   /* jcidVersionProxy                    */
#define PRID_VERSION_TIME  0x18001D77u   /* when the version was made, a FILETIME */
#define HISTORY_MAX        1024u         /* versions of one page, at most        */

/* a version proxy as it came: its identity, its author object, the context
 * its page is in (has_ctx 0: it names none of the page's own space) */
typedef struct {
    eguid    key, author, ctx;
    uint64_t when;
    int      has_author, has_ctx;
} hproxy;

/* an author object of a history: its identity, and its name as bytes
 * at..at+len of the builder's names (UTF-8) */
typedef struct {
    eguid  key;
    size_t at, len;
} hauthor;

/* a version of a page, kept with the document: the page's object space (as
 * src_space), the context its page is in, when it was made and who made it
 * - the name as bytes at..at+len of the document's names, len 0: unknown */
typedef struct {
    uint32_t space;
    eguid    ctx;
    uint64_t when;
    size_t   who_at, who_len;
    eguid    root, proxy;        /* what lists it: the history's root and, a
                                  * child of that, the version's proxy - for
                                  * the writer that takes it off the list     */
} bversion;

/* The page series that lists a page (section_pages): its identity, and how
 * many pages it names - a page and those that were made its subpages share
 * one. pages 0: no series is known for the page (a file without the
 * section's own objects). kept: the series has what a change of a page's
 * level writes anew with it (onepkg.c, one_pkg_page_level) - its
 * NotebookManagementEntityGuid, and a copy of the metadata of each of its
 * pages at least, as every series of a section SharePoint keeps has. */
typedef struct {
    eguid    key;
    uint32_t pages;
    uint32_t kept;
} bseries;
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

/* A tag of an object as its property set is walked (look_tag): the reference
 * of its definition (an index among the object's, plus 1) and its state;
 * has says which of the four a tag has were there (TAG_HAS_*) */
typedef struct {
    uint32_t ref, created, completed, done, has;
} btag;
#define TAG_HAS_CREATED 0x01u
#define TAG_HAS_DONE_AT 0x02u
#define TAG_HAS_STATUS  0x04u
#define TAG_HAS_ALL     0x07u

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
    int      ext_open;            /* a file data object: its extension has no
                                   * null (onemodel.h, image_lost)           */
    size_t   ink_off;             /* a stroke's path: its place in the image ... */
    size_t   ink_len;             /*   ... and its length; has_ink says if any    */
    int      has_ink;
    /* ink besides the path (onemodel.h, one_stroke): what a pen object says
     * of the pen and of the path's dimensions, what a container says of its
     * scale; ink_has says which of them the file gave (INK_HAS_*) */
    float    ink_w, ink_h;        /* tip size, HIMETRIC                          */
    uint32_t ink_colour;          /* a COLORREF                                  */
    uint8_t  ink_transp, ink_tip, ink_rop;
    float    ink_sx, ink_sy;      /* a container's scale                         */
    uint8_t  ink_ndim;            /* the path's dimensions ...                   */
    uint8_t  ink_ix, ink_iy;      /*   ... which of them are X and Y ...         */
    double   ink_ux, ink_uy;      /*   ... and HIMETRIC per unit of each         */
    unsigned ink_has;
    one_rect margin;              /* a page's PageMarginOriginX/Y, in .x/.y      */
    /* a table's size, borders and its columns' widths and locks (where in
     * the image: offset and length, 0 for none), a cell's shading - as the
     * node keeps them (onemodel.h) */
    uint32_t tbl_rows, tbl_cols, tbl_borders, has_tbl_borders;
    size_t   tbl_w_off, tbl_w_len, tbl_l_off, tbl_l_len;
    uint32_t shade, has_shade;
    one_rect pos;
    struct dsc$descriptor_a kids;   /* eguid elements, from the zone ...     */
    size_t   nkids;                 /*   ... of which in use                 */
    /* the object spaces it references (its OSIDs, or the package's Cell
     * IDs), in their order: a page series' pages */
    struct dsc$descriptor_a spaces; /* eguid elements, from the zone ...     */
    size_t   nspaces;               /*   ... of which in use                 */
    uint32_t level;               /* a page's metadata: PageLevel, 0 = not given */
    uint32_t colour;              /* a section's metadata: its colour ...       */
    int      has_colour;          /*   ... if it gives one                       */
    /* how it looks (look_cb): the references it has, counted in the order
     * of its properties - which tells which of kids a property means -;
     * where its style, its runs' formats and its list item are among them
     * (an index plus 1; 0: none); where its run index is in the image;
     * and, for a style, a format or a list item, what it sets */
    uint32_t nref_seen;
    uint32_t style_ref;           /* ParagraphStyle                             */
    uint32_t runs_ref, nruns_ref; /* TextRunFormatting: the first, how many     */
    uint32_t list_ref;            /* ListNodes: the first                       */
    uint32_t first_ref, last_ref; /* AuthorOriginal, AuthorMostRecent           */
    uint32_t modified;            /* LastModifiedTime (Time32) ...              */
    int      has_modified;        /*   ... if the element gives one             */
    struct dsc64$descriptor name; /* an author object's name, a tag
                                   * definition's label: UTF-8, a string of
                                   * the zone (take_name); empty for every
                                   * other object                          */
    struct dsc$descriptor_a tags; /* its note tags (look_tag): btag elements,
                                   * from the zone ...                      */
    uint32_t ntags;               /*   ... of which in use                 */
    uint32_t tags_odd;            /*   ... and whether more is there than
                                   * they hold (onemodel.h)               */
    uint32_t tag_shape, tag_type; /* a tag's definition; its colour in fmt */
    size_t   ridx_off, ridx_len;  /* TextRunIndex                               */
    one_fmt  fmt;                 /* a style or format object: what it sets     */
    int      link_prot;           /*   ... HyperlinkProtected                   */
    uint32_t style_id;            /* a style: ONE_STYLE_* plus 1; 0 none of these */
    uint32_t align;               /* a text or a picture: ONE_ALIGN_*           */
    uint32_t gap_has;             /* a text: which of the three the file gives  */
    uint32_t gap_before, gap_after, gap_line; /* ... the bits of each float     */
    uint32_t step;                /* an element: OutlineElementChildLevel, 0 not given */
    uint32_t list_kind;           /* a list item: ONE_LIST_BULLET or _NUMBER    */
    uint32_t list_char;           /*   ... its bullet (a UTF-16 code unit)       */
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
    /* the x, y, w, h floats: four fields, each named, not an array a
     * constant indexes (README, coding standard 21) */
    uint32_t src_pos_x, src_pos_y, src_pos_w, src_pos_h;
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
#define INK_HAS_ROP    0x100u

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

/* Every table of the builder is an array descriptor of the zone, as long as
 * its room, with the count in use beside it (README, coding standard 21):
 * an entry is read and written by its index through the descriptor. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    unsigned int    zone;
    const onestore *s;
    struct dsc$descriptor_a gid;  size_t ngid;     /* gident elements        */
    struct dsc$descriptor_a objs; size_t nobj;     /* bobj elements          */
    /* an index of objs by identity (obj_index): open addressing, each entry
     * an index into objs plus 1 (0 = free), at most half full; the objects
     * from nhashed on are not in it yet. Its room is its count. */
    struct dsc$descriptor_a hix;  size_t nhashed;  /* size_t elements        */
    struct dsc$descriptor_a fd;   size_t nfd;      /* filedata elements      */
    /* the revision manifest list being read (scratch, reused per list) */
    struct dsc$descriptor_a revs; size_t nrev;     /* brev elements          */
    uint8_t  active[20];      /* rid last named for (default context, role 1) */
    int      has_active;
    size_t   revk;            /* manifests passed so far in the content walk  */
    int      skip;            /* inside a manifest that is not live           */
    /* every object space read, kept for the document */
    struct dsc$descriptor_a spaces; size_t nspace; /* bspace elements        */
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
    /* the version histories (pkg_context, pkg_history, history_end) */
    uint32_t history;         /* the space whose history context is being
                               * read (as space); 0: none                    */
    struct dsc$descriptor_a hkids; size_t nhkid;   /* eguid: its versions, in
                                                    * the history's order    */
    eguid    hroot;           /* the history's root, which lists them         */
    struct dsc$descriptor_a hprox; size_t nhprox;  /* hproxy: its proxies     */
    struct dsc$descriptor_a hauth; size_t nhauth;  /* hauthor: its authors    */
    uint64_t h_when;          /* the FILETIME of the proxy being read (history_cb) */
    size_t   h_at, h_len;     /* the name of the author object being read     */
    struct dsc$descriptor_a vers; size_t nver;     /* bversion: every page's
                                                    * versions, for the document */
    struct dsc$descriptor_a names; size_t nname;   /* bytes: the authors' names */
    /* one version read as a document of its own (one_doc_open_version) */
    int      only;            /* 1: only the cell of want_ctx in want_osid counts */
    int      mute;            /* 1: the objects that come are not that cell's */
    eguid    want_osid, want_ctx;
} builder;
#define builder_BID BLK$K_BUILDER

struct one_doc {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    unsigned int zone;
    struct dsc$descriptor_a pages;  /* one_node * elements ...                */
    size_t       npage;             /*   ... of which in use                  */
    struct dsc64$descriptor src;  /* the borrowed source image, a view (save
                                   * copies it and appends; node offsets are
                                   * offsets into it)                        */
    struct dsc$descriptor_a spaces; /* bspace elements: the object spaces,
                                     * indexed by node->src_space-1          */
    struct dsc$descriptor_a metas;  /* bmeta elements: every page metadata
                                     * object (cached titles)                */
    struct dsc$descriptor_a tags;   /* one_note_tag elements: the tags'
                                     * definitions (one_doc_tag)            */
    struct dsc$descriptor_a levels; /* uint8_t elements: each page's level, 1
                                     * a page, 2 and 3 subpages (as many as
                                     * pages)                                */
    struct dsc$descriptor_a series; /* bseries elements: the series that
                                     * lists each page (as many as pages)    */
    struct dsc$descriptor_a vers;   /* bversion elements: the pages' versions,
                                     * each page's together and newest first */
    size_t         nver;            /*   ... of which in use                 */
    struct dsc$descriptor_a names;  /* bytes: the names of who made them      */
    eguid          section;       /* the section node, which lists the series */
    uint32_t       section_space; /*   ... its object space, as src_space:
                                   * 0 where no section node was found       */
    uint32_t       section_cells; /*   ... and how many object spaces the
                                   * node itself references: a node that
                                   * references one is not written anew
                                   * (onepkg.c, w_set_children)              */
    uint32_t       colour;   /* the section's colour, ONE_NO_COLOUR if none     */
    one_doc_info   info;     /* what the reading met                            */
};
#define one_doc_BID BLK$K_ONE_DOC

/* ---- small readers (explicit byte loops, like the rest of the tree) ------ */

/*
* Function: rd_float
*
* Description: The 32-bit float of s at offset off, as stored (IEEE 754 single,
*              little-endian): its bits read through the descriptor (rd_le32)
*              and moved into a float - no float is read from an address that
*              may not be aligned for one. Outside s: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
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
static float rd_float(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    uint32_t bits = rd_le32(s, off);
    float f;
    mem_move(&f, &bits, sizeof f);
    return f;
}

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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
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
    BLK_IN(b, builder);
    uint32_t n = cid & 0xFF, idx = cid >> 8;
    size_t i;
    gident g;
    int found = 0;
    for (i = 0; !found && i < b->ngid; i++) {
        arr_get(&g, sizeof g, &b->gid, i);
        found = g.index == idx;
    }
    if (found) {
        mem_move(out->guid, g.guid, sizeof out->guid);
        out->n = n;
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t key_hash(const eguid *k)
{
    uint32_t h = 2166136261u;
    struct dsc64$descriptor g;
    size_t i;
    /* FNV-1a over the GUID's bytes, read through a view of the field */
    dsc64_view(&g, k->guid, sizeof k->guid);
    for (i = 0; i < sizeof k->guid; i++) { h ^= rd_u8(&g, i); h *= 16777619u; }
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the object index is hashed)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void hix_put(builder *b, size_t i)
{
    BLK_IN(b, builder);
    bobj o, other;
    size_t m = arr_count(&b->hix) - 1, h, at;
    int there = 0;
    arr_get(&o, sizeof o, &b->objs, i);
    /* the first free entry from the key's hash on - unless the identity is
     * in the index already */
    for (h = key_hash(&o.key) & m; !there && (at = arr_sz(&b->hix, h)) != 0; h = (h + 1) & m) {
        arr_get(&other, sizeof other, &b->objs, at - 1u);
        there = other.key.n == o.key.n && mem_eq(other.key.guid, o.key.guid, sizeof o.key.guid);
    }
    if (!there) arr_set_sz(&b->hix, h, i + 1);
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Hashed: no longer a search from the start
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t obj_index(builder *b, const eguid *k)
{
    BLK_IN(b, builder);
    size_t m, h, at, found = (size_t) -1, room = arr_count(&b->hix);
    bobj o;
    if (b->nhashed < b->nobj) {
        if ((b->nobj + 1u) * 2u > room) {
            size_t nc = room ? room : 4096u;
            while ((b->nobj + 1u) * 2u > nc) nc *= 2u;
            /* a new index, all free (arr_get1 zeroes it), every object
             * entered again, in order */
            arr_free1(&b->hix, b->zone);
            if (!$VMS_STATUS_SUCCESS(arr_get1(&b->hix, sizeof(size_t), nc, b->zone))) {
                b->oom = 1;
                return (size_t) -1;
            }
            room = nc;
            b->nhashed = 0;
        }
        for (; b->nhashed < b->nobj; b->nhashed++) hix_put(b, b->nhashed);
    }
    if (room) {
        m = room - 1;
        for (h = key_hash(k) & m; found == (size_t) -1 && (at = arr_sz(&b->hix, h)) != 0; h = (h + 1) & m) {
            arr_get(&o, sizeof o, &b->objs, at - 1u);
            if (o.key.n == k->n && mem_eq(o.key.guid, k->guid, sizeof o.key.guid)) found = at - 1u;
        }
    }
    return found;
}

/*
* Function: obj_init
*
* Description: Makes *o an empty object: zeroed, its head made, and every
*              descriptor in it a valid empty one (text, name, tags, kids,
*              spaces).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          bobj *    -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*   2026-12-20  Bruli       Claude       Initialises the object's author name
*   2026-12-22  Bruli       Claude       Its tags an empty array
*
* Copyright: (C) Bruli, 2026
*
*/
static void obj_init(bobj *o)
{
    mem_fill(o, 0, sizeof *o);
    blk_init(&o->blk, bobj_BID, sizeof *o);
    /* zero bytes are not an empty descriptor (a 64-bit one has two marks,
     * an array one its class): each is made a valid empty one before
     * anything can read it */
    dsc64_init(&o->text);
    dsc64_init(&o->name);
    arr_view(&o->tags, (void *) 0, sizeof(btag), 0);
    arr_view(&o->kids, (void *) 0, sizeof(eguid), 0);
    arr_view(&o->spaces, (void *) 0, sizeof(eguid), 0);
}

/*
* Function: obj_slot
*
* Description: The index of a fresh object slot of the builder b, an empty
*              object (obj_init); the table grows by doubling (arr_grow).
*              (size_t) -1 on OOM (b->oom set).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Empty 64-bit text descriptor in a new slot
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t obj_slot(builder *b)
{
    BLK_IN(b, builder);
    size_t at = (size_t) -1, room = arr_count(&b->objs);
    bobj o;
    if (b->nobj < room || $VMS_STATUS_SUCCESS(arr_grow(&b->objs, room ? room * 2u : 1024u, b->zone))) {
        obj_init(&o);
        at = b->nobj++;
        arr_put(&b->objs, at, &o, sizeof o);
    } else {
        b->oom = 1;
    }
    return at;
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
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          builder *   const           IN
*       o          bobj *      const           IN
*       out        filedata *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int find_fd(const builder *b, const bobj *o, filedata *out)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    size_t i;
    int found = 0;
    for (i = 0; !found && i < b->nfd; i++) {
        arr_get(out, sizeof *out, &b->fd, i);
        found = mem_eq(out->guid, o->img, sizeof o->img);
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    static const uint8_t fdso_[16] = { 0xE7,0x16,0xE3,0xBD, 0x65,0x26, 0x11,0x45, 0xA4,0xC4,
                                       0x8D,0x4D,0x0B,0x7A,0x9E,0xAC };
    static const $BYTES64(fdso, fdso_);
    uint64_t cb;
    /* made here, whatever the way: the caller's descriptor is an output */
    dsc64_init(out);
    if (fd->raw) {
        /* the server packaging's BLOB "transmits the data of the file data
         * object" ([MS-ONESTORE] 2.7.6): the file itself - unless a writer
         * sent the whole FileDataStoreObject, which its header GUID then
         * begins; its FileData is taken, as from a desktop file. Without
         * this a picture sent that way would be "bytes of no kind shown"
         * and left out of the page. */
        uint64_t n = fd->bytes.dsc64$pq_pointer ? fd->bytes.dsc64$q_length : 0;
        if (n >= 36 && rd_eq(&fd->bytes, 0, &fdso) && rd_le64(&fd->bytes, 16) <= n - 36)
            dsc64_part(out, &fd->bytes, 36, rd_le64(&fd->bytes, 16));
        else
            dsc64_part(out, &fd->bytes, 0, n);
    } else {
        size_t off = (size_t) fd->blob.stp;
        /* compared as "what is left", so neither sum can wrap: cbLength is
         * a 64-bit number from the file, and "off + 36 + cb" would let a
         * huge one come out small */
        if (off > one_len(s) || one_len(s) - off < 36) return 0;
        cb = rd_le64(&s->file, off + 16);
        if (cb > one_len(s) - off - 36) return 0;
        /* the picture as a part of the image's descriptor: a view, no copy */
        dsc64_part(out, &s->file, off + 36, cb);
    }
    cb = out->dsc64$pq_pointer ? out->dsc64$q_length : 0;
    *mime = (cb >= 4 && rd_u8(out, 0) == 0x89 && rd_u8(out, 1) == 'P') ? &k_png
          : (cb >= 3 && rd_u8(out, 0) == 0xFF && rd_u8(out, 1) == 0xD8) ? &k_jpeg : &k_bytes;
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
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_ifndf(const struct dsc64$descriptor *value, const struct dsc64$descriptor *out)
{
    DSC64_IN(value);
    DSC64_IN(out);
    static const $DESCRIPTOR(pfx, "<ifndf>{");
    size_t len = value->dsc64$pq_pointer ? (size_t) value->dsc64$q_length : 0;
    size_t i;
    uint8_t tmp_[16];
    struct dsc64$descriptor tmp, last8;
    unsigned hi = 0, byte = 0, hexn = 0;
    int ok = len >= 18, end = 0;
    PROGRAM_ERROR_IF(out->dsc64$q_length != 16u, "a GUID that is not 16 bytes");
    /* the hex digits, as bytes in text order, written through tmp */
    dsc64_view(&tmp, tmp_, sizeof tmp_);
    /* len >= 18 covers the prefix's eight UTF-16 units */
    for (i = 0; ok && i < pfx.dsc$w_length; i++) ok = rd_le16(value, i * 2) == ch_at(&pfx, i);
    for (i = 8; ok && !end && i * 2 + 1 < len; i++) {
        unsigned c = rd_le16(value, i * 2);
        int v = c >= '0' && c <= '9' ? (int) (c - '0') : c >= 'A' && c <= 'F' ? (int) (c - 'A' + 10) :
                c >= 'a' && c <= 'f' ? (int) (c - 'a' + 10) : -1;
        if (c == '}') {
            end = 1;
        } else if (c != '-') {
            /* a hyphen separates groups; anything else not a digit refuses */
            ok = v >= 0;
            byte = (byte << 4) | (unsigned) (v & 0xF);
            if (ok && ++hi == 2) {
                if (hexn < 16) wr_u8(&tmp, hexn++, byte);
                hi = 0;
                byte = 0;
            }
        }
    }
    ok = ok && hexn == 16;
    if (ok) {
        /* text order to disk order: the first three groups of a GUID are
         * stored little-endian (a 32-bit and two 16-bit numbers), so their
         * bytes swap ends; the last eight bytes are stored as written */
        wr_le32(out, 0, rd_be32(&tmp, 0));
        wr_le16(out, 4, rd_be16(&tmp, 4));
        wr_le16(out, 6, rd_be16(&tmp, 6));
        dsc64_part(&last8, &tmp, 8, 8);
        wr_set(out, 8, &last8);
    }
    return ok;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned u16_next(const struct dsc64$descriptor *value, size_t *i)
{
    DSC64_IN(value);
    /* the caller's loop keeps *i + 1 inside the value; the second unit of a
     * pair is tested against the length here */
    size_t len = (size_t) value->dsc64$q_length;
    unsigned c = rd_le16(value, *i);
    *i += 2;
    if (c >= 0xD800 && c <= 0xDBFF && *i + 1 < len) {
        unsigned lo = rd_le16(value, *i);
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
            *i += 2;
            return 0x10000u + ((c - 0xD800u) << 10) + (lo - 0xDC00u);
        }
    }
    if (c >= 0xD800 && c <= 0xDFFF) return 0xFFFDu;
    return c;
}

/*
* Function: utf16_utf8
*
* Description: Decodes UTF-16LE (a RichEditTextUnicode value, an author's name)
*              into a new 64-bit UTF-8 string of the zone (dsc64_get1), of
*              exactly the length the first pass counted, in *out: 1, or 0 for
*              an empty value and out of memory (b->oom is set then). A run's
*              text has no length limit of its own, so neither has this string.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       value      dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*
* Copyright: (C) Bruli, 2026
*
*/
static int utf16_utf8(builder *b, const struct dsc64$descriptor *value, struct dsc64$descriptor *out)
{
    BLK_IN(b, builder);
    DSC64_IN(value);
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0;
    uint64_t n = 0, p = 0;
    size_t i;
    int ok;
    /* pass one: the length of the UTF-8, counted in 64 bits - a run has no
     * length limit of its own, and its UTF-8 is up to one and a half times
     * as long as its UTF-16 */
    for (i = 0; i + 1 < len; ) {
        unsigned c = u16_next(value, &i);
        n += utf8_size(c);
    }
    /* a new string each time: an object whose property is met again (a
     * later revision) gets the new value, and the earlier block stays in
     * the zone - a node may already show it, and the zone takes it back
     * with the document */
    dsc64_init(out);
    ok = n > 0 && $VMS_STATUS_SUCCESS(dsc64_get1(out, n, b->zone));
    if (n > 0 && !ok) b->oom = 1;
    /* pass two writes exactly what pass one counted, through the string's
     * descriptor (wr_utf8): a byte past what was allocated would be a
     * program error, and the same count of the same text cannot get there */
    for (i = 0; ok && i + 1 < len; ) {
        unsigned c = u16_next(value, &i);
        p += wr_utf8(out, p, c);
    }
    return ok;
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
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Text as a 64-bit string (no 65535-byte limit)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Text converted by utf16_utf8, shared with author names
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_text(builder *b, bobj *o, const struct dsc64$descriptor *value)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    DSC64_IN(value);
    struct dsc64$descriptor text;
    /* the object takes the string over: the descriptor is copied (24 bytes -
     * below the size at which a compiler calls memcpy for an assignment) */
    if (utf16_utf8(b, value, &text)) o->text = text;
}

/*
* Function: take_name
*
* Description: An author object's name (its Author property, 0x1C001D75:
*              UTF-16LE with its terminating null - "Martin" is 14 bytes), or a
*              tag definition's label (NoteTagLabel, stored the same way), into
*              o->name as UTF-8 without the null (utf16_utf8). A later
*              declaration of the object replaces it, as a text's does. Out of
*              memory: b->oom is set and the object keeps the name it had.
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
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       A tag definition's label too (was author_name)
*
* Copyright: (C) Bruli, 2026
*
*/
static void take_name(builder *b, bobj *o, const struct dsc64$descriptor *value)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    DSC64_IN(value);
    uint64_t len = value->dsc64$q_length;
    struct dsc64$descriptor chars, name;
    /* without the null where the value ends with one */
    if (len >= 2u && rd_le16(value, len - 2u) == 0) len -= 2u;
    dsc64_part(&chars, value, 0, len);
    if (utf16_utf8(b, &chars, &name)) o->name = name;
}

/* Windows-1252 0x80-0x9F, the bytes where it differs from Latin-1; the five
 * it leaves undefined are read as U+FFFD, and 0xA0-0xFF are Latin-1, the
 * code point equal to the byte. Read by set_text_ascii, written by
 * enc_w1252: one table, so that what is written is read back as it was. */
static const uint16_t W1252_[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178 };
static const $ARRAY(W1252, W1252_);

/*
* Function: w1252_char
*
* Description: The code point the Windows-1252 byte c stands for: below 0x80
*              and from 0xA0 on the byte itself (ASCII, Latin-1); from 0x80 to
*              0x9F the table W1252, read by index through its descriptor.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          unsigned int  -               IN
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
static unsigned int w1252_char(unsigned int c)
{
    return c < 0x80u ? c : c < 0xA0u ? arr_u16(&W1252, c - 0x80u) : c;
}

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
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (pages made in a browser)
*   2026-12-08  Bruli       Claude       The code page table shared with enc_w1252
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_text_ascii(builder *b, bobj *o, const struct dsc64$descriptor *value)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    DSC64_IN(value);
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0, out = 0, p = 0, i;
    struct dsc64$descriptor text;
    /* pass one: the length of the UTF-8 (at most three bytes a byte) */
    for (i = 0; i < len; i++) out += utf8_size(w1252_char(rd_u8(value, i)));
    if (out == 0) return;
    dsc64_init(&text);
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(&text, out, b->zone))) { b->oom = 1; return; }
    /* pass two writes exactly what pass one counted, through the string's
     * descriptor (wr_utf8) */
    for (i = 0; i < len; i++) p += wr_utf8(&text, p, w1252_char(rd_u8(value, i)));
    o->text = text;
}

/* ---- phase one: collect the tables -------------------------------------- */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    builder *b;
    bobj *o;
} capctx;
#define capctx_BID BLK$K_MODEL_CAPCTX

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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_dims(bobj *o, const struct dsc64$descriptor *v)
{
    BLK_IN(o, bobj);
    DSC64_IN(v);
    size_t len = v->dsc64$pq_pointer ? (size_t) v->dsc64$q_length : 0;
    /* GUID_X {598A6A8F-52C0-4BA0-93AF-AF357411A561} and GUID_Y
     * {B53F9F75-04E0-4498-A7EE-C30DBB5A9011} of Ink Serialized Format, in
     * the byte order a GUID is stored in */
    static const uint8_t gx_[16] = { 0x8F, 0x6A, 0x8A, 0x59, 0xC0, 0x52, 0xA0, 0x4B,
                                     0x93, 0xAF, 0xAF, 0x35, 0x74, 0x11, 0xA5, 0x61 };
    static const uint8_t gy_[16] = { 0x75, 0x9F, 0x3F, 0xB5, 0xE0, 0x04, 0x98, 0x44,
                                     0xA7, 0xEE, 0xC3, 0x0D, 0xBB, 0x5A, 0x90, 0x11 };
    static const $BYTES64(gx, gx_);
    static const $BYTES64(gy, gy_);
    size_t n = len / 32u, i;
    int ix = -1, iy = -1;
    o->ink_has |= INK_HAS_DIMS;
    o->ink_ndim = 0;
    if (n == 0 || n > 255u || len % 32u != 0) return;
    for (i = 0; i < n; i++) {
        /* dimension i: its GUID, then its unit and resolution at 24 and 28 */
        size_t e = i * 32u;
        uint32_t unit = rd_le32(v, e + 24);
        float res = rd_float(v, e + 28);
        /* HIMETRIC to one unit of the path: 2540 to the inch, 1000 to the
         * centimetre, over the resolution; any other unit (or a resolution
         * that is not a positive number - a NaN fails the test) is taken
         * as HIMETRIC already */
        double per = 1.0;
        if (res > 0.0f && unit == 1u) per = 2540.0 / (double) res;
        else if (res > 0.0f && unit == 2u) per = 1000.0 / (double) res;
        if (ix < 0 && rd_eq(v, e, &gx)) { ix = (int) i; o->ink_ux = per; }
        else if (iy < 0 && rd_eq(v, e, &gy)) { iy = (int) i; o->ink_uy = per; }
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
*              container's scale, the title - and, for the writer, the offsets
*              in the image of the values an edit may replace (the run index's:
*              look_cb). Always 1: every property is visited.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A table's size and columns, a cell's shading
*   2026-12-22  Bruli       Claude       A file data object's extension without its null
*
* Copyright: (C) Bruli, 2026
*
*/
static int cap_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    capctx *c = (capctx *) user;
    BLK_IN(c, capctx);
    /* the value's length, which each fixed-size read below is checked
     * against before it reads through the descriptor */
    size_t len = value->dsc64$pq_pointer ? (size_t) value->dsc64$q_length : 0;
    struct dsc64$descriptor img;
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
    else if (prid == PRID_ENTITY_GUID && type == ONE_PT_LEN_DATA && len == sizeof c->o->entity) {
        rd_get(c->o->entity, sizeof c->o->entity, value, 0);
        c->o->has_entity = 1;
    }
    else if (prid == PRID_FDO_GUID && type == ONE_PT_LEN_DATA && len == sizeof c->o->img) {
        /* the server packaging names a file data object's bytes by this GUID
         * (one_pkg_object.blob is registered under it); a desktop file names
         * them with an <ifndf>{GUID} string on its declaration instead */
        rd_get(c->o->img, sizeof c->o->img, value, 0);
        c->o->has_img = 1;
    }
    else if (prid == PRID_FDO_EXT && type == ONE_PT_LEN_DATA) {
        c->o->ext_open = len >= 2u && rd_le16(value, len - 2u) != 0u;
    }
    else if (prid == PRID_INK_PATH && type == ONE_PT_LEN_DATA) {
        c->o->ink_off = at;
        c->o->ink_len = len;
        c->o->has_ink = 1;
    }
    else if (prid == PRID_INK_DIMS && type == ONE_PT_LEN_DATA) ink_dims(c->o, value);
    else if (prid == PRID_TABLE_WIDTHS && type == ONE_PT_LEN_DATA) {
        c->o->tbl_w_off = at;
        c->o->tbl_w_len = len;
    }
    else if (prid == PRID_TABLE_LOCKED && type == ONE_PT_LEN_DATA) {
        c->o->tbl_l_off = at;
        c->o->tbl_l_len = len;
    }
    else if (type == ONE_PT_LEN_DATA && !c->o->has_img &&
             $VMS_STATUS_SUCCESS(dsc64_view(&img, c->o->img, sizeof c->o->img)) && parse_ifndf(value, &img))
        c->o->has_img = 1;
    else if (type == ONE_PT_1BYTE && len == 1) {
        if (prid == PRID_INK_TIP) { c->o->ink_tip = (uint8_t) rd_u8(value, 0); c->o->ink_has |= INK_HAS_TIP; }
        else if (prid == PRID_INK_ROP) { c->o->ink_rop = (uint8_t) rd_u8(value, 0); c->o->ink_has |= INK_HAS_ROP; }
        else if (prid == PRID_INK_TRANSP) {
            c->o->ink_transp = (uint8_t) rd_u8(value, 0);
            c->o->ink_has |= INK_HAS_TRANSP;
        }
    }
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_PAGE_LEVEL) c->o->level = rd_le32(value, 0);
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_TABLE_ROWS) c->o->tbl_rows = rd_le32(value, 0);
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_TABLE_COLS) c->o->tbl_cols = rd_le32(value, 0);
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_CELL_SHADING) {
        c->o->shade = rd_le32(value, 0);
        c->o->has_shade = 1;
    }
    else if (type == ONE_PT_4BYTES && len == 4 && prid == PRID_SECTION_COLOUR) {
        c->o->colour = rd_le32(value, 0);
        c->o->has_colour = 1;
    }
    else if (type == ONE_PT_4BYTES && len == 4) {
        float f = rd_float(value, 0);
        if (prid == PRID_POS_X) { c->o->pos.x = f; c->o->pos.has_x = 1; c->o->src_pos_x = off; }
        else if (prid == PRID_POS_Y) { c->o->pos.y = f; c->o->pos.has_y = 1; c->o->src_pos_y = off; }
        else if (prid == PRID_WIDTH) { c->o->pos.w = f; c->o->pos.has_w = 1; c->o->src_pos_w = off; }
        else if (prid == PRID_HEIGHT) { c->o->pos.h = f; c->o->pos.has_h = 1; c->o->src_pos_h = off; }
        else if (prid == PRID_MARGIN_X) { c->o->margin.x = f; c->o->margin.has_x = 1; }
        else if (prid == PRID_MARGIN_Y) { c->o->margin.y = f; c->o->margin.has_y = 1; }
        else if (prid == PRID_INK_WIDTH) { c->o->ink_w = f; c->o->ink_has |= INK_HAS_W; }
        else if (prid == PRID_INK_HEIGHT) { c->o->ink_h = f; c->o->ink_has |= INK_HAS_H; }
        else if (prid == PRID_INK_COLOUR) { c->o->ink_colour = rd_le32(value, 0); c->o->ink_has |= INK_HAS_COLOUR; }
        else if (prid == PRID_INK_SCALE_X) { c->o->ink_sx = f; c->o->ink_has |= INK_HAS_SX; }
        else if (prid == PRID_INK_SCALE_Y) { c->o->ink_sy = f; c->o->ink_has |= INK_HAS_SY; }
    }
    return 1;
}

/* the ids of OneNote's paragraph styles, in the order of ONE_STYLE_*
 * (onepkg.h): a style object's ParagraphStyleId says which it is. Each a
 * descriptor of its own, as every string here (README, coding standard 4) */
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
static const struct dsc$descriptor *const K_STYLE_IDS_[ONE_STYLE_COUNT] = {
    &k_sid_p, &k_sid_h1, &k_sid_h2, &k_sid_h3, &k_sid_h4, &k_sid_h5, &k_sid_h6, &k_sid_title, &k_sid_cite,
    &k_sid_quote, &k_sid_code
};
static const $ARRAY(K_STYLE_IDS, K_STYLE_IDS_);

/*
* Function: look_style_id
*
* Description: Which of OneNote's styles (K_STYLE_IDS) the ParagraphStyleId v
*              names - UTF-16, with or without a terminating null -, plus 1; 0
*              for any other: a style of the user's own, or none.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*   2026-12-18  Bruli       Claude       The ids are descriptors (rule 4); the search ends by its condition (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t look_style_id(const struct dsc64$descriptor *v)
{
    DSC64_IN(v);
    uint64_t n = v->dsc64$pq_pointer ? v->dsc64$q_length / 2u : 0;
    uint32_t found = 0;
    size_t k, i;
    /* without the null, where the file has one */
    if (n && rd_le16(v, 2u * (n - 1u)) == 0) n--;
    /* the first id of the same length whose characters are the value's
     * code units (a loop over the id, bounded by its own length; each code
     * unit read through the value's descriptor) */
    for (k = 0; !found && k < ONE_STYLE_COUNT; k++) {
        const struct dsc$descriptor *id = (const struct dsc$descriptor *) arr_ptr(&K_STYLE_IDS, k);
        int same = n == (uint64_t) id->dsc$w_length;
        for (i = 0; same && i < id->dsc$w_length; i++) same = rd_le16(v, 2u * i) == ch_at(id, i);
        if (same) found = (uint32_t) k + 1u;
    }
    return found;
}

/*
* Function: look_tag
*
* Description: A property inside another of the text, picture or table o, met
*              by look_cb: one of a note tag's state (NoteTagStates holds a
*              property set a tag) into o's tags - the reference of its
*              definition, ref counting among the object's references, begins a
*              tag; its times and whether it is done follow. The sets come one
*              after another without a word where one ends: so a tag is told by
*              its reference, which OneNote writes first, and a value met twice
*              for one tag, before any, or that is none of the four marks o as
*              one with more than this reads (tags_odd: a task of Outlook's has
*              more, and so has a status with another bit), as do more tags
*              than a paragraph may have. No memory: the builder is marked so.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       o          bobj *              -               IN/OUT
*       id         uint32_t            -               IN
*       t          uint32_t            -               IN
*       value      dsc64$descriptor *  const           IN
*       ref        uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
static void look_tag(builder *b, bobj *o, uint32_t id, uint32_t t, const struct dsc64$descriptor *value, uint32_t ref)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    DSC64_IN(value);
    btag g;
    uint32_t has = 0, v = 0;
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0;
    if (id == PRID_TAG_DEF && t == ONE_PT_OBJECTID) {
        /* a new tag: the table with its room at the first */
        if (!o->ntags && !$VMS_STATUS_SUCCESS(arr_get1(&o->tags, sizeof(btag), ONE_TAGS_MAX, b->zone))) {
            b->oom = 1;
        } else if (o->ntags < ONE_TAGS_MAX) {
            mem_fill(&g, 0, sizeof g);
            g.ref = ref + 1u;
            arr_put(&o->tags, o->ntags++, &g, sizeof g);
        } else {
            o->tags_odd = 1;
        }
    } else {
        if (id == PRID_TAG_CREATED && t == ONE_PT_4BYTES && len == 4u) has = TAG_HAS_CREATED;
        else if (id == PRID_TAG_DONE_AT && t == ONE_PT_4BYTES && len == 4u) has = TAG_HAS_DONE_AT;
        else if (id == PRID_TAG_STATUS && t == ONE_PT_2BYTES && len == 2u) has = TAG_HAS_STATUS;
        if (!has || !o->ntags) {
            o->tags_odd = 1;
        } else {
            v = has == TAG_HAS_STATUS ? rd_le16(value, 0) : rd_le32(value, 0);
            arr_get(&g, sizeof g, &o->tags, o->ntags - 1u);
            if ((g.has & has) || (has == TAG_HAS_STATUS && v > 1u)) o->tags_odd = 1;
            g.has |= has;
            if (has == TAG_HAS_CREATED) g.created = v;
            else if (has == TAG_HAS_DONE_AT) g.completed = v;
            else g.done = v & 1u;
            arr_put(&o->tags, o->ntags - 1u, &g, sizeof g);
        }
    }
}

/*
* Function: look_cb
*
* Description: The property walker's callback (one_propset_walk) for the
*              objects whose look the model reads - a text, an element, a style
*              or run format, a list item: every reference is counted, in the
*              order of the properties, so that the index of the references of
*              ParagraphStyle, TextRunFormatting and ListNodes among the
*              object's kids is known; TextRunIndex's place in the image is
*              noted; what a style or format sets - the booleans true (the ID's
*              top bit), the font (as ASCII: another character becomes "?"),
*              size, colour and highlight (a COLORREF with a high byte is
*              automatic: not set) - and a style's id, a list item's kind (a
*              number where its format has U+FFFD, [MS-ONE] 2.2.25) and bullet,
*              a text's and a picture's alignment, a tag definition's label,
*              shape, number and colour. Properties inside other properties are
*              a tag's (look_tag) or counted, not read. Always 1: the walk goes
*              on.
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
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*   2026-12-18  Bruli       Claude       One course: no early return, no break (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Reads an element's authors and time, an author object's name
*   2026-12-20  Bruli       Claude       A pen's raster operation (MaskPen: a highlighter)
*   2026-12-21  Bruli       Claude       TableBordersVisible
*   2026-12-21  Bruli       Claude       HyperlinkProtected
*   2026-12-22  Bruli       Claude       A text's and a picture's alignment
*   2026-12-22  Bruli       Claude       Note tags (look_tag) and their definitions
*   2026-12-22  Bruli       Claude       How many levels an element stands below its parent
*   2026-12-22  Bruli       Claude       A text's room around its lines (ParagraphSpaceBefore, -After, line)
*
* Copyright: (C) Bruli, 2026
*
*/
static int look_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    capctx *c = (capctx *) user;
    BLK_IN(c, capctx);
    bobj *o = c->o;
    uint32_t t = type & 0x1Fu, id = prid & 0x7FFFFFFFu, count = 0, idx = o->nref_seen;
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0;
    struct dsc64$descriptor font;
    size_t i;

    if (t == ONE_PT_OBJECTID) {
        count = 1;
    } else if (t == ONE_PT_ARRAY_OID && len == 4u) {
        count = rd_le32(value, 0);
    }
    /* the count is the file's: added only where it cannot wrap */
    o->nref_seen = count <= 0xFFFFFFFFu - o->nref_seen ? o->nref_seen + count : 0xFFFFFFFFu;

    if (type & ONE_PT_NESTED) {
        /* inside another property: a tag's, where the object can have one;
         * of any other object counted above, not read */
        if (o->jcid == JCID_RICH_TEXT || o->jcid == JCID_IMAGE || o->jcid == JCID_TABLE)
            look_tag(c->b, o, id, t, value, idx);
    } else if (id == PRID_PARA_STYLE && t == ONE_PT_OBJECTID) o->style_ref = idx + 1u;
    else if (id == PRID_RUN_FORMATS && t == ONE_PT_ARRAY_OID && count) {
        o->runs_ref = idx + 1u;
        o->nruns_ref = count;
    } else if (id == PRID_LIST_NODES && t == ONE_PT_ARRAY_OID && count) {
        o->list_ref = idx + 1u;
    } else if (id == PRID_AUTHOR_FIRST && t == ONE_PT_OBJECTID) {
        o->first_ref = idx + 1u;
    } else if (id == PRID_AUTHOR_LAST && t == ONE_PT_OBJECTID) {
        o->last_ref = idx + 1u;
    } else if (id == PRID_MODIFIED && t == ONE_PT_4BYTES && len == 4u) {
        o->modified = rd_le32(value, 0);
        o->has_modified = 1;
    } else if (id == PRID_AUTHOR && t == ONE_PT_LEN_DATA && o->jcid == JCID_AUTHOR) {
        take_name(c->b, o, value);
    } else if (id == PRID_TAG_LABEL && t == ONE_PT_LEN_DATA && o->jcid == JCID_TAG_DEF) {
        take_name(c->b, o, value);
    } else if (id == PRID_TAG_SHAPE && t == ONE_PT_2BYTES && len == 2u && o->jcid == JCID_TAG_DEF) {
        o->tag_shape = rd_le16(value, 0);
    } else if (id == PRID_TAG_TYPE && t == ONE_PT_2BYTES && len == 2u && o->jcid == JCID_TAG_DEF) {
        o->tag_type = rd_le16(value, 0);
    } else if (id == PRID_PARA_ALIGN && t == ONE_PT_1BYTE && len == 1u && o->jcid == JCID_RICH_TEXT) {
        if (rd_u8(value, 0) <= ONE_ALIGN_RIGHT) o->align = rd_u8(value, 0);
    } else if (id == PRID_SPACE_BEFORE && t == ONE_PT_4BYTES && len == 4u && o->jcid == JCID_RICH_TEXT) {
        /* the room around a text's lines: the bits as they are - what they
         * are worth is for who uses them */
        o->gap_before = rd_le32(value, 0);
        o->gap_has |= 1u << ONE_SPACE_BEFORE;
    } else if (id == PRID_SPACE_AFTER && t == ONE_PT_4BYTES && len == 4u && o->jcid == JCID_RICH_TEXT) {
        o->gap_after = rd_le32(value, 0);
        o->gap_has |= 1u << ONE_SPACE_AFTER;
    } else if (id == PRID_LINE_SPACING && t == ONE_PT_4BYTES && len == 4u && o->jcid == JCID_RICH_TEXT) {
        o->gap_line = rd_le32(value, 0);
        o->gap_has |= 1u << ONE_SPACE_LINE;
    } else if (id == PRID_CHILD_LEVEL && t == ONE_PT_1BYTE && len == 1u && o->jcid == JCID_OUTLINE_ELEM) {
        o->step = rd_u8(value, 0);
    } else if (id == PRID_ALIGN_PARENT && t == ONE_PT_4BYTES && len == 4u && o->jcid == JCID_IMAGE) {
        /* centre and right; anything else is where a picture begins */
        uint32_t v = rd_le32(value, 0) & 7u;
        if (v == 2u || v == 3u) o->align = v - 1u;
    } else if (id == PRID_TEXT_RUN_IDX && t == ONE_PT_LEN_DATA) {
        o->ridx_off = at;
        o->ridx_len = (size_t) len;
    } else if (id == PRID_TABLE_BORDERS && t == ONE_PT_BOOL) {
        o->tbl_borders = (prid >> 31) & 1u;
        o->has_tbl_borders = 1;
    } else if (t == ONE_PT_BOOL && (prid & 0x80000000u)) {
        if (id == PRID_BOLD) o->fmt.flags |= ONE_FMT_BOLD;
        else if (id == PRID_ITALIC) o->fmt.flags |= ONE_FMT_ITALIC;
        else if (id == PRID_UNDERLINE) o->fmt.flags |= ONE_FMT_UNDERLINE;
        else if (id == PRID_STRIKE) o->fmt.flags |= ONE_FMT_STRIKE;
        else if (id == PRID_SUPERSCRIPT) o->fmt.flags |= ONE_FMT_SUPER;
        else if (id == PRID_SUBSCRIPT) o->fmt.flags |= ONE_FMT_SUB;
        else if (id == PRID_HIDDEN) o->fmt.flags |= ONE_FMT_HIDDEN;
        else if (id == PRID_HYPERLINK) o->fmt.flags |= ONE_FMT_LINK;
        else if (id == PRID_HYPERLINK_PROT) o->link_prot = 1;
    } else if (id == PRID_FONT && t == ONE_PT_LEN_DATA) {
        /* UTF-16 up to the null or ONE_FMT_FONT_MAX - 1 characters, written
         * through a view of the field */
        int end = 0;
        dsc64_view(&font, o->fmt.font, sizeof o->fmt.font);
        dsc64_fill(&font, 0);
        for (i = 0; !end && i + 1u < sizeof o->fmt.font && 2u * i + 1u < len; i++) {
            unsigned ch = rd_le16(value, 2u * i);
            if (ch == 0) end = 1;
            else wr_u8(&font, i, ch >= 0x20u && ch < 0x7Fu ? ch : '?');
        }
    } else if (id == PRID_FONT_SIZE && t == ONE_PT_2BYTES && len == 2u) {
        o->fmt.size2 = rd_le16(value, 0);
    } else if ((id == PRID_FONT_COLOUR || id == PRID_HIGHLIGHT || (id == PRID_TAG_HIGH && o->jcid == JCID_TAG_DEF)) &&
               t == ONE_PT_4BYTES && len == 4u) {
        uint32_t v = rd_le32(value, 0);
        if (!(v & COLOUR_SET_MASK)) {
            if (id == PRID_FONT_COLOUR) o->fmt.colour = v;
            else o->fmt.highlight = v;
        }
    } else if (id == PRID_STYLE_ID && t == ONE_PT_LEN_DATA) {
        o->style_id = look_style_id(value);
    } else if (id == PRID_LIST_FORMAT && t == ONE_PT_LEN_DATA && len >= 4u) {
        /* the count, then the characters: the first is a bullet's, and
         * U+FFFD anywhere makes it a number */
        uint32_t n = rd_le16(value, 0);
        o->list_kind = ONE_LIST_BULLET;
        o->list_char = rd_le16(value, 2);
        for (i = 0; i < n && 2u + 2u * i + 1u < len; i++)
            if (rd_le16(value, 2u + 2u * i) == LIST_NUMBER_MARK) o->list_kind = ONE_LIST_NUMBER;
    }
    return 1;
}

/*
* Function: look_walk
*
* Description: The look of the object o read from its property set (look_cb),
*              for the kinds whose look the model reads: a text, a picture, an
*              element, a style or format, a list item, an author, a table, a
*              tag's definition; nothing for others. Its format starts as none:
*              no colour, no highlight. pset is a view into the store s.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       o          bobj *     -               IN/OUT
*       pset       one_fcr    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*   2026-12-18  Bruli       Claude       One course: no early return (rule 17)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Walks author objects too, so their names are read
*   2026-12-21  Bruli       Claude       Walks tables too (their borders)
*   2026-12-21  Bruli       Claude       An address typed as text told from a link with a field code
*   2026-12-22  Bruli       Claude       Walks pictures too (their alignment)
*   2026-12-22  Bruli       Claude       Walks tags' definitions too
*
* Copyright: (C) Bruli, 2026
*
*/
static void look_walk(builder *b, bobj *o, one_fcr pset)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    capctx cx;
    o->fmt.colour = ONE_FMT_COLOUR_NONE;
    o->fmt.highlight = ONE_FMT_COLOUR_NONE;
    if (o->jcid == JCID_RICH_TEXT || o->jcid == JCID_OUTLINE_ELEM || o->jcid == JCID_PARA_STYLE ||
        o->jcid == JCID_LIST || o->jcid == JCID_AUTHOR || o->jcid == JCID_TABLE || o->jcid == JCID_IMAGE ||
        o->jcid == JCID_TAG_DEF) {
        mem_fill(&cx, 0, sizeof cx);
        blk_init(&cx.blk, capctx_BID, sizeof cx);
        cx.b = b;
        cx.o = o;
        one_propset_walk(b->s, pset, look_cb, &cx, (const struct dsc$descriptor **) 0);
        /* told apart once both are read, whichever comes first: a link
         * that is not protected is an address typed as text */
        if ((o->fmt.flags & ONE_FMT_LINK) && !o->link_prot) o->fmt.flags |= ONE_FMT_ADDRESS;
    }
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Emptied slot's text is a valid empty string
*   2026-12-08  Bruli       Claude       The slot gets its identity here (the object index)
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       A redeclared object gives its note tags back
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t claim_slot(builder *b, const eguid *key)
{
    BLK_IN(b, builder);
    size_t i = obj_index(b, key);
    bobj o;
    if (i == (size_t) -1) {
        /* a new slot has its identity from the start: obj_index enters it
         * into the index at the next look-up */
        i = obj_slot(b);
    } else {
        arr_get(&o, sizeof o, &b->objs, i);
        if (!b->space || o.space != b->space) {
            i = (size_t) -1;
        } else {
            /* redeclared: what the earlier declaration had goes, and the
             * slot is an empty object again (obj_init: a redeclared object
             * without a text property would otherwise carry the old one
             * into its node) */
            arr_free1(&o.kids, b->zone);
            arr_free1(&o.spaces, b->zone);
            arr_free1(&o.tags, b->zone);
            obj_init(&o);
            arr_put(&b->objs, i, &o, sizeof o);
        }
    }
    if (i != (size_t) -1) {
        arr_get(&o, sizeof o, &b->objs, i);
        mem_move(&o.key, key, sizeof o.key);
        arr_put(&b->objs, i, &o, sizeof o);
    }
    return i;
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       The object spaces it references kept
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void take_object(builder *b, const one_filenode *node, uint32_t oidc, uint32_t jcid, one_fcr pset)
{
    BLK_IN(b, builder);
    eguid key, g;
    bobj o;
    capctx cx;
    uint32_t cids_[2048];
    struct dsc$descriptor_a cids;
    size_t cc = 0, m, k, at;
    ARR_OF(cids, cids_);
    if (!resolve_cid(b, oidc, &key)) return;
    at = claim_slot(b, &key);
    if (at == (size_t) -1) return;
    /* the object filled in a copy of its slot, put back at the end: the
     * callbacks below write into the copy, never into the table */
    arr_get(&o, sizeof o, &b->objs, at);
    o.key = key;
    o.jcid = jcid;
    o.space = b->space;
    o.group = b->group;
    o.decl_off = node->fnd_off - 4;      /* the node begins at its 4-byte header */
    o.decl_id = node->id;
    o.pset = pset;
    mem_fill(&cx, 0, sizeof cx);
    blk_init(&cx.blk, capctx_BID, sizeof cx);
    cx.b = b;
    cx.o = &o;
    one_propset_parse(b->s, pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
    look_walk(b, &o, pset);
    /* the object spaces it references - a page series names its pages so
     * (section_pages); resolved through the same id table as its objects */
    if (one_propset_osids(b->s, pset, &cids, &cc, (const struct dsc$descriptor **) 0)) {
        m = cc < arr_count(&cids) ? cc : arr_count(&cids);
        if (m && !$VMS_STATUS_SUCCESS(arr_get1(&o.spaces, sizeof(eguid), m, b->zone))) b->oom = 1;
        for (k = 0; !b->oom && k < m; k++)
            if (resolve_cid(b, arr_u32(&cids, k), &g)) arr_put(&o.spaces, o.nspaces++, &g, sizeof g);
    }
    if (!b->oom && one_propset_oids(b->s, pset, &cids, &cc, (const struct dsc$descriptor **) 0)) {
        m = cc < arr_count(&cids) ? cc : arr_count(&cids);
        if (m && !$VMS_STATUS_SUCCESS(arr_get1(&o.kids, sizeof(eguid), m, b->zone))) b->oom = 1;
        for (k = 0; !b->oom && k < m; k++)
            if (resolve_cid(b, arr_u32(&cids, k), &g)) arr_put(&o.kids, o.nkids++, &g, sizeof g);
    }
    arr_put(&b->objs, at, &o, sizeof o);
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_zero20(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    size_t i;
    int zero = 1;
    for (i = 0; zero && i < 20; i++) zero = rd_u8(s, off + i) == 0;
    return zero;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int revscan_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    /* the node's data, from this offset of the image, read through its
     * descriptor at offsets below fnd_len (each read checks once more) */
    size_t f = node->fnd_off, room = arr_count(&b->revs);
    if (is_rev_start(node->id)) {
        size_t role_off = node->id == ONE_FND_REVISION_MANIFEST_START_4 ? 48u : 40u;
        size_t need = node->id == ONE_FND_REVISION_MANIFEST_START_4 ? 54u
                    : node->id == ONE_FND_REVISION_MANIFEST_START_6 ? 46u : 66u;
        brev r;
        if (b->nrev == room && !$VMS_STATUS_SUCCESS(arr_grow(&b->revs, room ? room * 2u : 64u, b->zone))) {
            b->oom = 1;
            return 0;
        }
        mem_fill(&r, 0, sizeof r);
        if (node->fnd_len >= need) {
            rd_get(r.rid, sizeof r.rid, &s->file, f);
            rd_get(r.dep, sizeof r.dep, &s->file, f + 20);
            /* role 1 in the default context: for Start7 the context (the 20
             * bytes after odcsDefault) must be the null ExtendedGUID */
            if (rd_le32(&s->file, f + role_off) == 1 &&
                (node->id != ONE_FND_REVISION_MANIFEST_START_7 || is_zero20(&s->file, f + 46))) {
                mem_move(b->active, r.rid, sizeof b->active);
                b->has_active = 1;
            }
        }
        arr_put(&b->revs, b->nrev++, &r, sizeof r);
    } else if (node->id == ONE_FND_REVISION_ROLE_DECL) {
        /* rid (20), RevisionRole (4): the default context */
        if (node->fnd_len >= 24 && rd_le32(&s->file, f + 20) == 1) {
            rd_get(b->active, sizeof b->active, &s->file, f);
            b->has_active = 1;
        }
    } else if (node->id == ONE_FND_REVISION_ROLE_CONTEXT_DECL) {
        /* rid (20), RevisionRole (4), gctxid (20) */
        if (node->fnd_len >= 44 && rd_le32(&s->file, f + 20) == 1 && is_zero20(&s->file, f + 24)) {
            rd_get(b->active, sizeof b->active, &s->file, f);
            b->has_active = 1;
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New: taken out of take_revlist
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t new_space(builder *b)
{
    BLK_IN(b, builder);
    size_t at = (size_t) -1, room = arr_count(&b->spaces);
    /* the new entry is zero: arr_grow zeroes what it adds */
    if (b->nspace < room || $VMS_STATUS_SUCCESS(arr_grow(&b->spaces, room ? room * 2u : 64u, b->zone)))
        at = b->nspace++;
    else b->oom = 1;
    return at;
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
*       b          builder *  -               IN/OUT
*       list       one_fcr    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Space entry through new_space
*   2026-12-06  Bruli       Claude       The space keeps its identity
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void take_revlist(builder *b, one_fcr list)
{
    BLK_IN(b, builder);
    size_t cur = (size_t) -1, i, at, j;
    bspace sp;
    brev r, dep;
    int more = 1, found;
    b->nrev = 0;
    b->has_active = 0;
    onestore_walk(b->s, list, revscan_cb, b, (const struct dsc$descriptor **) 0);
    if (b->oom || !b->nrev) return;

    /* the manifest that `active` names; a rid is unique in its list, the
     * search runs from the end only so that a file breaking that rule gets
     * the later one. A list in which nothing claims (default, role 1) - not
     * seen in a real file - falls back to its first manifest, which is what
     * this reader showed before it knew about roles. */
    for (i = b->nrev; b->has_active && cur == (size_t) -1 && i-- > 0; ) {
        arr_get(&r, sizeof r, &b->revs, i);
        if (mem_eq(r.rid, b->active, sizeof r.rid)) cur = i;
    }
    if (cur == (size_t) -1) cur = 0;
    at = new_space(b);
    if (at == (size_t) -1) return;
    arr_get(&sp, sizeof sp, &b->spaces, at);
    arr_get(&r, sizeof r, &b->revs, cur);
    sp.revlist = list;
    mem_move(sp.rid, r.rid, sizeof sp.rid);
    if (b->has_osml_osid) {
        mem_move(&sp.osid, &b->osml_osid, sizeof sp.osid);
        sp.has_osid = 1;
    }
    arr_put(&b->spaces, at, &sp, sizeof sp);

    /* the dependency chain: ridDependent "MUST be" the rid of an EARLIER
     * manifest of the same list ([MS-ONESTORE] 2.5.7), so the search for it
     * only looks below cur - which also means the chain cannot loop, each
     * step moving strictly towards the start of the list */
    while (more) {
        struct dsc64$descriptor depv;
        arr_get(&r, sizeof r, &b->revs, cur);
        r.live = 1;
        arr_put(&b->revs, cur, &r, sizeof r);
        dsc64_view(&depv, r.dep, sizeof r.dep);
        found = 0;
        for (j = cur; !is_zero20(&depv, 0) && !found && j-- > 0; ) {
            arr_get(&dep, sizeof dep, &b->revs, j);
            found = mem_eq(dep.rid, r.dep, sizeof dep.rid);
        }
        /* a dependency not in the list: take what there is */
        if (found) cur = j;
        else more = 0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int build_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    brev r;
    bspace sp;
    gident gi;
    filedata fd;
    bobj o;
    struct dsc64$descriptor roots, src, img;
    /* Manifest boundaries, while a revision manifest list is being read. The
     * k-th start node is the k-th record of the scan; everything from a
     * manifest that is not live up to its end is passed over - its nodes are
     * not looked at and its object groups are not entered. (These node kinds
     * occur only in a revision manifest list, never inside a group, so the
     * test needs no notion of nesting depth.) */
    if (b->space) {
        if (is_rev_start(node->id)) {
            size_t k = b->revk++;
            if (k < b->nrev) arr_get(&r, sizeof r, &b->revs, k);
            b->skip = !(k < b->nrev && r.live);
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
            uint32_t i, role = rd_le32(&s->file, node->fnd_off + 20);
            int same = 0;
            /* the space's roots as bytes: 24 each, the role at 20 */
            arr_get(&sp, sizeof sp, &b->spaces, b->space - 1u);
            dsc64_view(&roots, sp.roots, sizeof sp.roots);
            for (i = 0; !same && i < sp.nroots; i++) same = rd_le32(&roots, 24u * i + 20u) == role;
            if (same) i--;
            if (i < ONE_REV_ROOTS_MAX) {
                dsc64_part(&src, &s->file, node->fnd_off, 24);
                wr_set(&roots, 24u * i, &src);
                if (i == sp.nroots) sp.nroots++;
                arr_put(&b->spaces, b->space - 1u, &sp, sizeof sp);
            }
        }
        break;
    case 0x021: case 0x022:            /* GlobalIdTableStart - a new revision table */
        b->ngid = 0;
        break;
    case 0x024:                        /* GlobalIdTableEntryFNDX: index (4) + guid (16) */
        if (node->fnd_len >= 20 && b->ngid < arr_count(&b->gid)) {
            gi.index = rd_le32(&s->file, node->fnd_off);
            rd_get(gi.guid, sizeof gi.guid, &s->file, node->fnd_off + 4);
            arr_put(&b->gid, b->ngid++, &gi, sizeof gi);
        }
        break;
    case 0x094: {                      /* FileDataStoreObjectReference: blob ref + guidReference */
        size_t used = 0;
        one_fcr blob = one_fnd_ref(s, node, &used);
        if (used + 16 <= node->fnd_len && b->nfd < arr_count(&b->fd)) {
            mem_fill(&fd, 0, sizeof fd);
            blk_init(&fd.blk, filedata_BID, sizeof fd);
            rd_get(fd.guid, sizeof fd.guid, &s->file, node->fnd_off + used);
            fd.blob = blob;
            fd.raw = 0;
            dsc64_init(&fd.bytes);
            arr_put(&b->fd, b->nfd++, &fd, sizeof fd);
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
            take_object(b, node, rd_le32(&s->file, node->fnd_off + used), rd_le32(&s->file, node->fnd_off + used + 4),
                        pset);
        break;
    }
    case 0x072: case 0x073: {          /* ObjectDeclarationFileData3(Large)RefCountFND */
        size_t p = node->fnd_off, end = node->fnd_off + node->fnd_len, crefsz = node->id == 0x072 ? 1 : 4;
        if (p + 8 + crefsz + 4 <= end) {
            uint32_t oidc = rd_le32(&s->file, p), jcid = rd_le32(&s->file, p + 4), cch;
            eguid key;
            size_t at;
            p += 8 + crefsz;
            cch = rd_le32(&s->file, p); p += 4;
            if (p + (size_t) cch * 2 <= end && resolve_cid(b, oidc, &key)) {
                at = claim_slot(b, &key);
                if (at != (size_t) -1) {
                    struct dsc64$descriptor name;
                    /* space is recorded so a later revision of the same page
                     * can replace this declaration; group and decl_off stay
                     * zero - a file-data object has no property set to edit */
                    arr_get(&o, sizeof o, &b->objs, at);
                    o.key = key; o.jcid = jcid; o.space = b->space;
                    /* the name as a part of the image; p + cch * 2 <= end was
                     * checked above, and dsc64_part clamps besides. The GUID
                     * goes straight into the field, through a view of it */
                    dsc64_part(&name, &s->file, p, (uint64_t) cch * 2);
                    dsc64_view(&img, o.img, sizeof o.img);
                    if (parse_ifndf(&name, &img)) o.has_img = 1;
                    arr_put(&b->objs, at, &o, sizeof o);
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
                    rd_get(b->osml_osid.guid, sizeof b->osml_osid.guid, &s->file, node->fnd_off + used);
                    b->osml_osid.n = rd_le32(&s->file, node->fnd_off + used + 16);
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
* Function: tab_room
*
* Description: 1 if the table a of the builder b, used elements of which are in
*              use, has room for one more - made larger where it has not. 0 if
*              memory ran out (b->oom is set).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       a          dsc$descriptor_a *  -               IN/OUT
*       used       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int tab_room(builder *b, struct dsc$descriptor_a *a, size_t used)
{
    BLK_IN(b, builder);
    size_t room = arr_count(a);
    int ok = used < room || $VMS_STATUS_SUCCESS(arr_grow(a, room ? room * 2u : 16u, b->zone));
    if (!ok) b->oom = 1;
    return ok;
}

/*
* Function: history_cb
*
* Description: A property of an object of a page's history context, for
*              pkg_history: a version proxy's time (a FILETIME) into b->h_when;
*              an author object's name - UTF-16, with its null - as UTF-8 at
*              the end of the builder's names, where b->h_at and b->h_len say
*              it is. Always 1: the sweep goes on.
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
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int history_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    DSC64_IN(value);
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    uint32_t t = type & 0x1Fu, id = prid & 0x7FFFFFFFu;
    uint64_t len = value->dsc64$pq_pointer ? value->dsc64$q_length : 0;
    struct dsc64$descriptor chars, name, all;
    size_t room = arr_count(&b->names);
    (void) at;
    if (type & ONE_PT_NESTED) {
        /* a property of a property: none of a history's */
    } else if (id == PRID_VERSION_TIME && t == ONE_PT_8BYTES && len == 8u) {
        b->h_when = rd_le64(value, 0);
    } else if (id == PRID_AUTHOR && t == ONE_PT_LEN_DATA && len >= 2u) {
        /* without the null where the value ends with one */
        if (rd_le16(value, len - 2u) == 0) len -= 2u;
        dsc64_part(&chars, value, 0, len);
        if (utf16_utf8(b, &chars, &name)) {
            /* into the names, made larger for it where they must be */
            size_t n = (size_t) name.dsc64$q_length, need = b->nname + n;
            if (need > room && !$VMS_STATUS_SUCCESS(arr_grow(&b->names, need > room * 2u ? need : room * 2u, b->zone))) {
                b->oom = 1;
            } else {
                arr_bytes(&all, &b->names);
                dsc64_put(&all, b->nname, &name);
                b->h_at = b->nname;
                b->h_len = n;
                b->nname = need;
            }
            dsc64_free1(&name, b->zone);
        }
    }
    return 1;
}

/*
* Function: pkg_history
*
* Description: An object of the history context of the page whose space is
*              being read (b->history), into the history's tables instead of
*              the object table (which is keyed by identity alone, and a
*              history's root has the same identity on every page): the
*              history's root (jcidVersionHistoryContent) gives the versions in
*              their order, a later declaration of it replacing the list; a
*              version proxy its time, its author object - the first object it
*              references - and, among the cells it names, the context of the
*              page's own space, where the version's page is; an author object
*              its name. Anything else of that context is passed over. 1, or 0
*              if memory ran out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          builder *         -               IN/OUT
*       po         one_pkg_object *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or po is not a valid one_pkg_object.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*   2026-12-22  Bruli       Claude       The history's root noted: it lists the versions (one_doc_version_ids)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_history(builder *b, const one_pkg_object *po)
{
    BLK_IN(b, builder);
    BLK_IN(po, one_pkg_object);
    size_t k, nrefs = arr_count(&po->refs), ncells = arr_count(&po->spaces);
    one_xguid x, c;
    eguid key;
    hproxy p;
    hauthor a;
    bspace sp;
    mem_move(key.guid, po->key.guid, sizeof key.guid);
    key.n = po->key.n;
    if (po->jcid == JCID_VERSIONS) {
        b->nhkid = 0;
        b->hroot = key;
        for (k = 0; k < nrefs && k < HISTORY_MAX && tab_room(b, &b->hkids, b->nhkid); k++) {
            eguid kid;
            arr_get(&x, sizeof x, &po->refs, k);
            mem_move(kid.guid, x.guid, sizeof kid.guid);
            kid.n = x.n;
            arr_put(&b->hkids, b->nhkid++, &kid, sizeof kid);
        }
    } else if (po->jcid == JCID_VERSION && b->nhprox < HISTORY_MAX && tab_room(b, &b->hprox, b->nhprox)) {
        mem_fill(&p, 0, sizeof p);
        p.key = key;
        b->h_when = 0;
        one_propset_walk(b->s, po->pset, history_cb, b, (const struct dsc$descriptor **) 0);
        p.when = b->h_when;
        if (nrefs) {
            arr_get(&x, sizeof x, &po->refs, 0);
            mem_move(p.author.guid, x.guid, sizeof p.author.guid);
            p.author.n = x.n;
            p.has_author = 1;
        }
        arr_get(&sp, sizeof sp, &b->spaces, b->history - 1u);
        for (k = 0; !p.has_ctx && k < ncells; k++) {
            arr_get(&x, sizeof x, &po->spaces, k);
            arr_get(&c, sizeof c, &po->ctxs, k);
            if (x.n == sp.osid.n && mem_eq(x.guid, sp.osid.guid, sizeof x.guid)) {
                mem_move(p.ctx.guid, c.guid, sizeof p.ctx.guid);
                p.ctx.n = c.n;
                p.has_ctx = 1;
            }
        }
        arr_put(&b->hprox, b->nhprox++, &p, sizeof p);
    } else if (po->jcid == JCID_AUTHOR && b->nhauth < HISTORY_MAX && tab_room(b, &b->hauth, b->nhauth)) {
        b->h_at = b->nname;
        b->h_len = 0;
        one_propset_walk(b->s, po->pset, history_cb, b, (const struct dsc$descriptor **) 0);
        a.key = key;
        a.at = b->h_at;
        a.len = b->h_len;
        arr_put(&b->hauth, b->nhauth++, &a, sizeof a);
    }
    return !b->oom;
}

/*
* Function: history_end
*
* Description: The history that was being read (b->history) is complete: its
*              versions, in the history's order - newest first -, are added to
*              the builder's versions, each with its page's space, the context
*              its page is in, its time and its author's name. A version whose
*              proxy did not come, or names no context of the page's space, is
*              left out: there is no page to show for it. Then no history is
*              being read, and its tables are empty for the next. Nothing where
*              none was being read.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*   2026-12-22  Bruli       Claude       A version keeps what lists it: the history's root and its proxy
*
* Copyright: (C) Bruli, 2026
*
*/
static void history_end(builder *b)
{
    BLK_IN(b, builder);
    size_t k, j, at;
    eguid kid;
    hproxy p;
    hauthor a;
    bversion v;
    for (k = 0; b->history && k < b->nhkid; k++) {
        arr_get(&kid, sizeof kid, &b->hkids, k);
        at = b->nhprox;
        for (j = 0; at == b->nhprox && j < b->nhprox; j++) {
            arr_get(&p, sizeof p, &b->hprox, j);
            if (p.key.n == kid.n && mem_eq(p.key.guid, kid.guid, sizeof kid.guid)) at = j;
        }
        if (at < b->nhprox && p.has_ctx && tab_room(b, &b->vers, b->nver)) {
            mem_fill(&v, 0, sizeof v);
            v.space = b->history;
            v.ctx = p.ctx;
            v.when = p.when;
            v.root = b->hroot;
            v.proxy = p.key;
            for (j = 0; p.has_author && !v.who_len && j < b->nhauth; j++) {
                arr_get(&a, sizeof a, &b->hauth, j);
                if (a.key.n == p.author.n && mem_eq(a.key.guid, p.author.guid, sizeof a.key.guid)) {
                    v.who_at = a.at;
                    v.who_len = a.len;
                }
            }
            arr_put(&b->vers, b->nver++, &v, sizeof v);
        }
    }
    b->history = 0;
    b->nhkid = 0;
    b->nhprox = 0;
    b->nhauth = 0;
}

/*
* Function: pkg_context
*
* Description: onepkg's context: a cell of the space osid that is not its
*              default context's begins, and its objects are wanted or not.
*              Reading a section, the history's context of the space just read
*              is wanted - its objects go to the history's tables (pkg_history)
*              -, and no other: a version's page is read when it is asked for.
*              Reading one version (one_doc_open_version), the cell asked for
*              is wanted, as the one space of the document, and no other.
*              ONE_CTX_READ or ONE_CTX_SKIP; 0 if memory ran out.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       user       void *       -               IN/OUT
*       osid       one_xguid *  const           IN
*       ctx        one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_context(void *user, const one_xguid *osid, const one_xguid *ctx)
{
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    bspace sp;
    size_t at;
    int want = ONE_CTX_SKIP;
    history_end(b);
    if (b->only) {
        b->mute = 1;
        if (osid->n == b->want_osid.n && mem_eq(osid->guid, b->want_osid.guid, sizeof osid->guid) &&
            ctx->n == b->want_ctx.n && mem_eq(ctx->guid, b->want_ctx.guid, sizeof ctx->guid)) {
            at = new_space(b);
            if (at != (size_t) -1) {
                arr_get(&sp, sizeof sp, &b->spaces, at);
                mem_move(sp.osid.guid, osid->guid, sizeof sp.osid.guid);
                sp.osid.n = osid->n;
                sp.has_osid = 1;
                arr_put(&b->spaces, at, &sp, sizeof sp);
                b->space = (uint32_t) b->nspace;
                b->mute = 0;
                want = ONE_CTX_READ;
            }
        }
    } else if (b->space && ctx->n == 1u && mem_eq(ctx->guid, HISTORY_CTX_, sizeof ctx->guid)) {
        arr_get(&sp, sizeof sp, &b->spaces, b->space - 1u);
        if (sp.has_osid && sp.osid.n == osid->n && mem_eq(sp.osid.guid, osid->guid, sizeof osid->guid)) {
            b->history = b->space;
            want = ONE_CTX_READ;
        }
    }
    return b->oom ? 0 : want;
}

/*
* Function: pkg_space
*
* Description: onepkg's "an object space begins": a new entry in the table of
*              spaces, whose number the objects that follow carry - so that a
*              later revision's declaration replaces an earlier one only within
*              the space (claim_slot). A history that was being read is whole
*              now (history_end). Where one version is read as a document of
*              its own (one_doc_open_version), a space's own objects are not
*              that version's: no entry is made, and they are passed over.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       Ends the history being read; one version read: no space of its own
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_space(void *user, const one_xguid *osid)
{
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    bspace sp;
    size_t at;
    int ok = 1;
    /* the history that was being read is whole now */
    history_end(b);
    if (b->only) {
        /* one version is read: a space's own objects are not that
         * version's, whichever space it is (pkg_context) */
        b->mute = 1;
    } else {
        at = new_space(b);
        ok = at != (size_t) -1;
        if (ok) {
            arr_get(&sp, sizeof sp, &b->spaces, at);
            mem_move(sp.osid.guid, osid->guid, sizeof sp.osid.guid);
            sp.osid.n = osid->n;
            sp.has_osid = 1;
            arr_put(&b->spaces, at, &sp, sizeof sp);
            b->space = (uint32_t) b->nspace;
        }
    }
    return ok && !b->oom;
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
*              picture is found the way it is for a desktop file. An object of
*              a page's history context goes to the history's tables instead
*              (pkg_history), and one of a cell that is not read (one version
*              is read as a document) is passed over. Returns 0 only when
*              memory ran out.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       A history's objects to its own tables; another cell's passed over
*
* Copyright: (C) Bruli, 2026
*
*/
static int pkg_object(void *user, const one_pkg_object *po)
{
    BLK_IN(po, one_pkg_object);
    builder *b = (builder *) user;
    BLK_IN(b, builder);
    eguid key;
    one_xguid x;
    bobj obj;
    bobj *o;
    filedata fd;
    capctx cx;
    struct dsc64$descriptor img;
    size_t k, at, nrefs = arr_count(&po->refs), nspaces = arr_count(&po->spaces);
    /* not this document's (one version is read, and this is another cell's),
     * or a history's, which has tables of its own */
    if (b->mute) return 1;
    if (b->history) return pkg_history(b, po);
    mem_move(key.guid, po->key.guid, sizeof key.guid);
    key.n = po->key.n;
    at = claim_slot(b, &key);
    if (at == (size_t) -1) return !b->oom;    /* another space's identity: kept as it is */
    /* the object filled in a copy of its slot (take_object says why) */
    arr_get(&obj, sizeof obj, &b->objs, at);
    o = &obj;
    o->key = key;
    o->jcid = po->jcid;
    o->space = b->space;
    o->pset = po->pset;
    /* declared in the package: no FileNode and no object group list says
     * where - the space's identity and the object's do, and the writer
     * (one_pkg_append) finds the declaration from them (onemodel.h,
     * ONE_DECL_PKG) */
    o->decl_id = ONE_DECL_PKG;
    mem_fill(&cx, 0, sizeof cx);
    blk_init(&cx.blk, capctx_BID, sizeof cx);
    cx.b = b;
    cx.o = o;
    one_propset_parse(b->s, po->pset, cap_cb, &cx, (const struct dsc$descriptor **) 0);
    look_walk(b, o, po->pset);
    /* the references, copied element by element: the reader's tables are
     * gone when this callback returns */
    if (nrefs && !$VMS_STATUS_SUCCESS(arr_get1(&o->kids, sizeof(eguid), nrefs, b->zone))) b->oom = 1;
    for (k = 0; !b->oom && k < nrefs; k++) {
        arr_get(&x, sizeof x, &po->refs, k);
        mem_move(key.guid, x.guid, sizeof key.guid);
        key.n = x.n;
        arr_put(&o->kids, o->nkids++, &key, sizeof key);
    }
    if (!b->oom && nspaces && !$VMS_STATUS_SUCCESS(arr_get1(&o->spaces, sizeof(eguid), nspaces, b->zone))) b->oom = 1;
    for (k = 0; !b->oom && k < nspaces; k++) {
        eguid g;
        arr_get(&x, sizeof x, &po->spaces, k);
        mem_move(g.guid, x.guid, sizeof g.guid);
        g.n = x.n;
        arr_put(&o->spaces, o->nspaces++, &g, sizeof g);
    }
    mem_move(key.guid, po->key.guid, sizeof key.guid);
    key.n = po->key.n;
    if (!b->oom && po->blob.dsc64$q_length && b->nfd < arr_count(&b->fd)) {
        if (!o->has_img) {
            /* no FileDataObject_GUID to file the bytes under (the property
             * is left out for an invalid file data object, [MS-ONESTORE]
             * 2.7.6 - but the bytes are there): the object's own identity
             * is used, its number mixed into the last four bytes - a key of
             * this document's, which no <ifndf> reference can name */
            mem_move(o->img, key.guid, sizeof o->img);
            dsc64_view(&img, o->img, sizeof o->img);
            wr_le32(&img, 12, rd_le32(&img, 12) ^ key.n);
            o->has_img = 1;
        }
        mem_fill(&fd, 0, sizeof fd);
        blk_init(&fd.blk, filedata_BID, sizeof fd);
        mem_move(fd.guid, o->img, sizeof fd.guid);
        fd.blob.stp = 0;
        fd.blob.cb = 0;
        fd.raw = 1;
        dsc64_part(&fd.bytes, &po->blob, 0, po->blob.dsc64$q_length);
        arr_put(&b->fd, b->nfd++, &fd, sizeof fd);
    }
    arr_put(&b->objs, at, o, sizeof *o);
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
*   2026-12-21  Bruli       Claude       Tables, rows and cells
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
    case JCID_TABLE:        return ONE_TABLE;
    case JCID_TABLE_ROW:    return ONE_TABLE_ROW;
    case JCID_TABLE_CELL:   return ONE_TABLE_CELL;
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Text is 64-bit
*   2026-12-08  Bruli       Claude       src_text_ascii carried over
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Initialises the node's author name
*   2026-12-21  Bruli       Claude       A table's widths and locks begin empty
*   2026-12-22  Bruli       Claude       Its tags begin empty
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *new_node(builder *b, bobj *o)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    one_node *n = (one_node *) zalloc(b->zone, sizeof *n);
    if (!n) { b->oom = 1; return (one_node *) 0; }
    mem_fill(n, 0, sizeof *n);
    blk_init(&n->blk, one_node_BID, sizeof *n);
    /* the 64-bit strings of a node are valid, empty descriptors from the
     * start (zero bytes are not: the 64-bit form has its two marks) */
    dsc64_init(&n->image);
    dsc64_init(&n->ink);
    dsc64_init(&n->tbl_widths);
    dsc64_init(&n->tbl_locked);
    dsc64_init(&n->edit_text);
    dsc64_init(&n->author);
    /* ... and so are its arrays (an array descriptor has its class) */
    arr_view(&n->runs, (void *) 0, sizeof(one_run), 0);
    arr_view(&n->run_fmts, (void *) 0, sizeof(one_fmt), 0);
    arr_view(&n->stroke.xy, (void *) 0, sizeof(int32_t), 0);
    arr_view(&n->tags, (void *) 0, sizeof(one_tag), 0);
    dsc64_init(&n->edit_runs);
    n->kind = map_kind(o->jcid);
    n->pos = o->pos;
    n->text = o->text;
    n->jcid = o->jcid;
    /* its identity, which the editing page names it by in a change - none
     * for a node of a version read as a document of its own: a version's
     * page has the identities of the page it is a version of, and a change
     * that named one would change that page */
    if (!b->only) {
        mem_move(n->oid_guid, o->key.guid, sizeof n->oid_guid);
        n->oid_n = o->key.n;
    }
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
    n->src_pos_x = o->src_pos_x;
    n->src_pos_y = o->src_pos_y;
    n->src_pos_w = o->src_pos_w;
    n->src_pos_h = o->src_pos_h;
    n->src_ridx_off = o->ridx_len ? (uint32_t) o->ridx_off : 0u;
    n->src_ridx_len = (uint32_t) o->ridx_len;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ink_number(const struct dsc64$descriptor *path, size_t *at, int64_t *v)
{
    DSC64_IN(path);
    size_t len = path->dsc64$pq_pointer ? (size_t) path->dsc64$q_length : 0;
    uint64_t u = 0;
    unsigned shift = 0;
    while (*at < len) {
        unsigned int c = rd_u8(path, *at);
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
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (ink drawn)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The pen's raster operation taken into the stroke
*
* Copyright: (C) Bruli, 2026
*
*/
static void ink_stroke(builder *b, const bobj *o, one_node *n)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    const int64_t lim = (int64_t) 1 << 40;
    one_stroke *st = &n->stroke;
    bobj pen_o;
    const bobj *pen = (const bobj *) 0;
    eguid kid;
    size_t len = n->ink.dsc64$pq_pointer ? (size_t) n->ink.dsc64$q_length : 0, at = 0, k, i, points;
    unsigned ndim = 2, ix = 0, iy = 1, d;
    double ux = 1.0, uy = 1.0;
    int64_t count;
    int x, y;
    b->info.strokes++;
    /* the first of its kids that is a pen, copied out of the table */
    for (k = 0; !pen && k < o->nkids; k++) {
        size_t ci;
        arr_get(&kid, sizeof kid, &o->kids, k);
        ci = obj_index(b, &kid);
        if (ci != (size_t) -1) {
            arr_get(&pen_o, sizeof pen_o, &b->objs, ci);
            if (pen_o.jcid == JCID_INK_PEN) pen = &pen_o;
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
        if (pen->ink_has & INK_HAS_ROP) st->rop = pen->ink_rop;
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
    /* x0, y0, x1, y1, ...: an array of the zone, every point through it */
    if (!$VMS_STATUS_SUCCESS(arr_get1(&st->xy, sizeof(int32_t), points * 2u, b->zone))) {
        b->oom = 1;
        return;
    }
    for (d = 0; d < ndim; d++) {
        int64_t acc = 0, v;
        for (i = 0; i < points; i++) {
            if (!ink_number(&n->ink, &at, &v) || v > lim || v < -lim) {
                arr_free1(&st->xy, b->zone);
                goto none;
            }
            acc += v;
            if (acc > lim) acc = lim;
            else if (acc < -lim) acc = -lim;
            if (d == ix) arr_set_int(&st->xy, 2 * i, ink_coord((double) acc * ux));
            else if (d == iy) arr_set_int(&st->xy, 2 * i + 1, ink_coord((double) acc * uy));
        }
    }
    st->min_x = st->max_x = arr_int(&st->xy, 0);
    st->min_y = st->max_y = arr_int(&st->xy, 1);
    for (i = 1; i < points; i++) {
        x = arr_int(&st->xy, 2 * i);
        y = arr_int(&st->xy, 2 * i + 1);
        if (x < st->min_x) st->min_x = x;
        if (x > st->max_x) st->max_x = x;
        if (y < st->min_y) st->min_y = y;
        if (y > st->max_y) st->max_y = y;
    }
    st->n = (uint32_t) points;
    return;
none:
    b->info.strokes_none++;
}

/*
* Function: text_units
*
* Description: The UTF-16 code units of the UTF-8 text t: one a character, two
*              for a character beyond the Basic Multilingual Plane (four bytes
*              of UTF-8) - what a run index counts in. A text read from
*              TextExtendedAscii counts one a character too: it was read one
*              byte a character, and each became one character here.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*   2026-12-18  Bruli       Claude       One course: no break (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t text_units(const struct dsc64$descriptor *t)
{
    DSC64_IN(t);
    uint64_t i, n = t->dsc64$pq_pointer ? t->dsc64$q_length : 0, units = 0;
    unsigned int c;
    /* a lead byte begins a character; a continuation byte does not (each
     * byte read through the descriptor) */
    for (i = 0; i < n; i++) {
        c = rd_u8(t, i);
        if ((c & 0xC0u) != 0x80u) units += c >= 0xF0u ? 2u : 1u;
    }
    return units;
}

/*
* Function: kid_obj
*
* Description: Copies into *out the object that kid k of o (an index among its
*              references) names, where the table has one: 1, or 0 for a kid no
*              object was read for. k must be below o->nkids.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       b          builder *  -               IN/OUT
*       o          bobj *     const           IN
*       k          size_t     -               IN
*       out        bobj *     -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static int kid_obj(builder *b, const bobj *o, size_t k, bobj *out)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    eguid key;
    size_t ci;
    PROGRAM_ERROR_IF(k >= o->nkids, "a kid past the object's references");
    arr_get(&key, sizeof key, &o->kids, k);
    ci = obj_index(b, &key);
    if (ci != (size_t) -1) arr_get(out, sizeof *out, &b->objs, ci);
    return ci != (size_t) -1;
}

/*
* Function: look_node
*
* Description: The look of the node n of the object o (onemodel.h, "How a
*              paragraph looks"), read through o's references: for a text the
*              style object its ParagraphStyle references and the format
*              objects its TextRunFormatting does, with the run ends of its
*              TextRunIndex; for an element the list item of its ListNodes.
*              Used only where o's kids are its references one for one - the
*              references counted while its properties were walked are as many
*              as its kids (a reference that could not be resolved is not among
*              the kids, and every index after it would point one too far).
*              Runs are kept only where they add up: one format more than the
*              index has ends, ascending, the last before the text's end -
*              otherwise the text has its style's look. No memory: no runs (the
*              builder is marked out of memory).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          builder *   -               IN/OUT
*       o          bobj *      const           IN
*       n          one_node *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder or o is not a valid bobj.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*   2026-12-18  Bruli       Claude       One course (rule 17); a sum written as what is left (rule 13); runs freed
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       An outline element's author and time, for the view's marks
*   2026-12-22  Bruli       Claude       A text's and a picture's alignment
*   2026-12-22  Bruli       Claude       The note tags of a text, a picture and a table
*   2026-12-22  Bruli       Claude       How many levels an element stands below its parent
*   2026-12-22  Bruli       Claude       Carries a text's room around its lines to the node
*   2026-12-22  Bruli       Claude       A version's nodes carry no identity (one_doc_open_version)
*
* Copyright: (C) Bruli, 2026
*
*/
static void look_node(builder *b, const bobj *o, one_node *n)
{
    BLK_IN(b, builder);
    BLK_IN(o, bobj);
    size_t k;
    bobj x;
    one_run run;
    one_fmt fmt;
    btag g;
    one_tag tag;
    /* the references counted are the kids one for one: an index among the
     * references is an index among the kids */
    int aligned = (size_t) o->nref_seen == o->nkids;
    n->align = o->align;
    n->para_space_has = o->gap_has;
    n->para_space_before = o->gap_before;
    n->para_space_after = o->gap_after;
    n->para_space_line = o->gap_line;
    n->step = o->step ? o->step : 1u;
    n->style = ONE_STYLE_P;
    n->pstyle.colour = ONE_FMT_COLOUR_NONE;
    n->pstyle.highlight = ONE_FMT_COLOUR_NONE;
    if (aligned && n->kind == ONE_RICH_TEXT && o->style_ref && kid_obj(b, o, o->style_ref - 1u, &x) &&
        x.jcid == JCID_PARA_STYLE) {
        mem_move(&n->pstyle, &x.fmt, sizeof n->pstyle);
        n->has_pstyle = 1;
        if (x.style_id) n->style = x.style_id - 1u;
    }
    /* the formats' references inside the kids: their first index plus their
     * count no more than the kids - written as a comparison with what is
     * left (README, coding standard 13) */
    if (aligned && n->kind == ONE_RICH_TEXT && o->runs_ref && o->nruns_ref <= 4096u &&
        o->ridx_len == 4u * ((size_t) o->nruns_ref - 1u) && (size_t) o->nruns_ref <= o->nkids &&
        (size_t) (o->runs_ref - 1u) <= o->nkids - (size_t) o->nruns_ref) {
        uint64_t units = text_units(&n->text), last = 0;
        int ok = $VMS_STATUS_SUCCESS(arr_get1(&n->runs, sizeof(one_run), o->nruns_ref, b->zone)) &&
                 $VMS_STATUS_SUCCESS(arr_get1(&n->run_fmts, sizeof(one_fmt), o->nruns_ref, b->zone));
        if (!ok) b->oom = 1;
        for (k = 0; ok && k < o->nruns_ref; k++) {
            uint64_t end = units;
            /* the run index, an array of 32-bit positions in the image
             * (its length checked against nruns_ref above): a read past the
             * image is refused as a run that does not add up */
            if (k + 1u < o->nruns_ref) {
                ok = o->ridx_off <= one_len(b->s) && 4u * k + 4u <= one_len(b->s) - o->ridx_off;
                if (ok) end = rd_le32(&b->s->file, (uint64_t) o->ridx_off + 4u * k);
            }
            ok = ok && end > last && end <= units;
            last = end;
            run.end = (uint32_t) end;
            run.fmt = (uint32_t) k;
            arr_put(&n->runs, k, &run, sizeof run);
            mem_fill(&fmt, 0, sizeof fmt);
            fmt.colour = ONE_FMT_COLOUR_NONE;
            fmt.highlight = ONE_FMT_COLOUR_NONE;
            if (ok && kid_obj(b, o, o->runs_ref - 1u + k, &x) && x.jcid == JCID_PARA_STYLE)
                mem_move(&fmt, &x.fmt, sizeof fmt);
            arr_put(&n->run_fmts, k, &fmt, sizeof fmt);
        }
        /* runs that do not add up are not shown wrongly: none at all, and
         * their tables go back to the zone at once */
        if (ok) {
            n->nruns = o->nruns_ref;
        } else {
            arr_free1(&n->runs, b->zone);
            arr_free1(&n->run_fmts, b->zone);
            n->nruns = 0;
        }
    }
    if (aligned && n->kind == ONE_OUTLINE_ELEMENT && o->list_ref && kid_obj(b, o, o->list_ref - 1u, &x) &&
        x.jcid == JCID_LIST && x.list_kind) {
        n->list = x.list_kind;
        n->list_char = x.list_char;
    }
    /* its note tags, each with what its definition says; a tag that is not
     * whole, or whose definition is not there, is not among them */
    if (n->kind == ONE_RICH_TEXT || n->kind == ONE_IMAGE || n->kind == ONE_TABLE) {
        n->tags_odd = o->tags_odd || (o->ntags && !aligned);
        if (aligned && o->ntags && !$VMS_STATUS_SUCCESS(arr_get1(&n->tags, sizeof(one_tag), o->ntags, b->zone)))
            b->oom = 1;
        for (k = 0; aligned && !b->oom && k < o->ntags; k++) {
            arr_get(&g, sizeof g, &o->tags, k);
            if (g.has == TAG_HAS_ALL && kid_obj(b, o, g.ref - 1u, &x) && x.jcid == JCID_TAG_DEF) {
                mem_fill(&tag, 0, sizeof tag);
                mem_move(tag.def.guid, x.key.guid, sizeof tag.def.guid);
                tag.def.n = x.key.n;
                tag.shape = x.tag_shape;
                tag.highlight = x.fmt.highlight;
                tag.done = g.done;
                tag.created = g.created;
                tag.completed = g.completed;
                arr_put(&n->tags, n->ntags++, &tag, sizeof tag);
            } else {
                n->tags_odd = 1;
            }
        }
    }
    /* who changed it last, or else who wrote it - the name OneNote shows
     * beside it - and when it was changed */
    if (n->kind == ONE_OUTLINE_ELEMENT) {
        n->modified = o->modified;
        n->has_modified = (uint32_t) o->has_modified;
    }
    if (aligned && n->kind == ONE_OUTLINE_ELEMENT && o->last_ref && kid_obj(b, o, o->last_ref - 1u, &x) &&
        x.jcid == JCID_AUTHOR && x.name.dsc64$q_length)
        n->author = x.name;
    if (aligned && n->kind == ONE_OUTLINE_ELEMENT && !n->author.dsc64$q_length && o->first_ref &&
        kid_obj(b, o, o->first_ref - 1u, &x) && x.jcid == JCID_AUTHOR && x.name.dsc64$q_length)
        n->author = x.name;
}

/*
* Function: build_node
*
* Description: The node of the object with the id k and the nodes of its
*              children, built depth first (at most 64 levels; an object
*              already on the path or not found gives NULL, so a cycle in the
*              file ends) - an element's content before the elements below it.
*              An image node gets the bytes of its first file-data child and no
*              children of its own; a stroke its points and pen (ink_stroke),
*              and no children either; an ink container its scale, a page its
*              margin.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       key        eguid *             const           IN
*       seen       dsc$descriptor_a *  const           IN
*       depth      int                 -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Pictures counted (one_doc_info)
*   2026-12-06  Bruli       Claude       Ink strokes decoded; the page margin
*   2026-12-18  Bruli       Claude       How a paragraph looks read for its node (look_node)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A table's size, borders, widths and locks; a cell's shading
*   2026-12-22  Bruli       Claude       A picture whose file OneNote for Windows does not find (image_lost)
*   2026-12-22  Bruli       Claude       An element's content before the elements below it, as the page has them
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *build_node(builder *b, const eguid *key, const struct dsc$descriptor_a *seen, int depth)
{
    BLK_IN(b, builder);
    ARR_IN(seen);
    size_t i = obj_index(b, key);
    bobj obj, x;
    const bobj *o;
    eguid kid;
    filedata fd;
    one_node *n;
    if (i == (size_t) -1 || arr_u8(seen, i) || depth > 64) return (one_node *) 0;
    arr_set_u8(seen, i, 1);
    /* the object copied out of the table: building its kids reads the
     * table again, and nothing here writes it */
    arr_get(&obj, sizeof obj, &b->objs, i);
    o = &obj;
    n = new_node(b, &obj);
    if (!n) return (one_node *) 0;
    look_node(b, o, n);

    if (n->kind == ONE_IMAGE) {
        /* an image node references the picture twice (full + optimised copy);
         * take the first file-data child and attach its bytes, do not recurse */
        static const $DESCRIPTOR(k_other, "application/octet-stream");
        size_t k;
        int had = 0, done = 0;
        b->info.pictures++;
        for (k = 0; k < o->nkids; k++)
            if (kid_obj(b, o, k, &x) && x.ext_open) n->image_lost = 1;
        for (k = 0; !done && k < o->nkids; k++) {
            if (kid_obj(b, o, k, &x) && x.has_img) {
                /* the first file-data child decides, found or not */
                done = 1;
                if (find_fd(b, &x, &fd)) {
                    const struct dsc$descriptor *mime = (const struct dsc$descriptor *) 0;
                    struct dsc64$descriptor bytes;
                    if (filedata_bytes(b->s, &fd, &bytes, &mime) && bytes.dsc64$q_length) {
                        dsc64_part(&n->image, &bytes, 0, bytes.dsc64$q_length);
                        n->image_mime = mime;
                        had = 1;
                        if (str$compare_eql(mime, &k_other) != 0) b->info.pictures_shown++;
                        else {
                            /* the first bytes of the first one, for the log:
                             * what kind of file it is, or what wraps it */
                            b->info.pictures_other++;
                            if (!b->info.other_len) {
                                uint64_t m = bytes.dsc64$q_length < sizeof b->info.other_head ?
                                             bytes.dsc64$q_length : sizeof b->info.other_head;
                                rd_get(b->info.other_head, (size_t) m, &bytes, 0);
                                b->info.other_len = (unsigned) m;
                            }
                        }
                    }
                }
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
    if (n->kind == ONE_TABLE) {
        n->tbl_rows = o->tbl_rows;
        n->tbl_cols = o->tbl_cols;
        n->tbl_borders = o->has_tbl_borders ? o->tbl_borders : 1u;
        if (o->tbl_w_len) dsc64_part(&n->tbl_widths, &b->s->file, o->tbl_w_off, o->tbl_w_len);
        if (o->tbl_l_len) dsc64_part(&n->tbl_locked, &b->s->file, o->tbl_l_off, o->tbl_l_len);
    }
    if (n->kind == ONE_TABLE_CELL) {
        n->shade = o->shade;
        n->has_shade = o->has_shade;
    }
    {
        /* The children in the order the page has them. An element's object
         * names the elements below it before its own content (OneNote writes
         * ElementChildNodesOfOutlineElement before ContentChildNodesOf...,
         * in every one of the 5279 elements of the sections seen that have
         * both), but on the page its content comes first and they stand
         * under it: so an element's children are taken in two passes, the
         * content, then the elements - and every other node's as they are
         * named. */
        size_t k;
        int pass, passes = n->kind == ONE_OUTLINE_ELEMENT ? 2 : 1, below;
        for (pass = 0; pass < passes; pass++) {
            for (k = 0; k < o->nkids; k++) {
                one_node *c = (one_node *) 0;
                below = passes == 2 && kid_obj(b, o, k, &x) && x.jcid == JCID_OUTLINE_ELEM;
                arr_get(&kid, sizeof kid, &o->kids, k);
                if (below == pass) c = build_node(b, &kid, seen, depth + 1);
                if (c) append_child(n, c);
            }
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
*              and not a byte array is passed) -, and the series that names it,
*              with how many pages that series names, to doc's series; the
*              section node and its object space are kept with the document too
*              (one_doc_page_series). The number of pages; 0 if the file has no
*              section node with series that name a space that was read (the
*              caller then lists every page object, in the order of the table,
*              as this reader did before).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          builder *           -               IN/OUT
*       out        dsc$descriptor_a *  const           IN
*       doc        one_doc *           -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid builder.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (only the pages the section lists)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       Each page's series and the section node kept (a page taken out of a section)
*   2026-12-22  Bruli       Claude       Whether a series keeps what a change of level writes (bseries.kept)
*   2026-12-22  Bruli       Claude       How many object spaces the section node references kept
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t section_pages(builder *b, const struct dsc$descriptor_a *out, one_doc *doc)
{
    BLK_IN(b, builder);
    ARR_IN(out);
    BLK_IN(doc, one_doc);
    size_t sec = (size_t) -1, i, k, m, n = 0, sp, max = arr_count(out);
    struct dsc$descriptor_a page_of, level_of, taken;
    bobj o, section, ser;
    bspace space;
    bseries listed;
    eguid kid, want;
    int found;
    arr_view(&page_of, (void *) 0, sizeof(size_t), 0);
    arr_view(&level_of, (void *) 0, 1, 0);
    arr_view(&taken, (void *) 0, 1, 0);
    /* the section node of the current state: a later revision's
     * declaration has already replaced an earlier one's (claim_slot) */
    for (i = 0; sec == (size_t) -1 && i < b->nobj; i++) {
        arr_get(&o, sizeof o, &b->objs, i);
        if (o.jcid == JCID_SECTION && o.nkids) sec = i;
    }
    if (sec == (size_t) -1 || !b->nspace) return 0;
    arr_get(&section, sizeof section, &b->objs, sec);
    doc->section = section.key;
    doc->section_space = (uint32_t) section.space;
    doc->section_cells = (uint32_t) section.nspaces;
    /* per space: its page object and its page's level (spaces are 1-based) */
    if (!$VMS_STATUS_SUCCESS(arr_get1(&page_of, sizeof(size_t), b->nspace + 1, b->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&level_of, 1, b->nspace + 1, b->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&taken, 1, b->nobj ? b->nobj : 1, b->zone))) {
        b->oom = 1;
        arr_free1(&page_of, b->zone);
        arr_free1(&level_of, b->zone);
        arr_free1(&taken, b->zone);
        return 0;
    }
    for (k = 0; k <= b->nspace; k++) {
        arr_set_sz(&page_of, k, (size_t) -1);
        arr_set_u8(&level_of, k, 1);
    }
    for (i = 0; i < b->nobj; i++) {
        arr_get(&o, sizeof o, &b->objs, i);
        if (o.space && o.space <= b->nspace) {
            if (o.jcid == JCID_PAGE && arr_sz(&page_of, o.space) == (size_t) -1) arr_set_sz(&page_of, o.space, i);
            /* OneNote has three levels: a page, its subpage, and that one's */
            if (o.jcid == JCID_PAGE_META && o.level) arr_set_u8(&level_of, o.space, o.level > 3 ? 3 : o.level);
        }
    }
    for (k = 0; k < section.nkids && n < max; k++) {
        size_t s;
        arr_get(&kid, sizeof kid, &section.kids, k);
        s = obj_index(b, &kid);
        if (s != (size_t) -1) arr_get(&ser, sizeof ser, &b->objs, s);
        for (m = 0; s != (size_t) -1 && ser.jcid == JCID_PAGE_SERIES && m < ser.nspaces && n < max; m++) {
            arr_get(&want, sizeof want, &ser.spaces, m);
            found = 0;
            for (sp = 0; !found && sp < b->nspace; sp++) {
                arr_get(&space, sizeof space, &b->spaces, sp);
                found = space.has_osid && space.osid.n == want.n &&
                        mem_eq(space.osid.guid, want.guid, sizeof want.guid);
            }
            /* a space the file does not hold, a space without a page, or a
             * page taken already is passed over */
            i = found ? arr_sz(&page_of, sp) : (size_t) -1;
            if (i != (size_t) -1 && !arr_u8(&taken, i)) {
                /* which series lists it, and with how many others: what
                 * taking the page out of the section needs to know
                 * (one_doc_page_series) */
                mem_move(&listed.key, &kid, sizeof listed.key);
                listed.pages = (uint32_t) ser.nspaces;
                /* a series' object references are the copies of its
                 * pages' metadata (MetaDataObjectsAboveGraphSpace) */
                listed.kept = ser.has_entity && ser.nkids >= ser.nspaces;
                arr_put(&doc->series, n, &listed, sizeof listed);
                arr_set_u8(&taken, i, 1);
                arr_set_u8(&doc->levels, n, arr_u8(&level_of, sp));
                arr_set_sz(out, n++, i);
            }
        }
    }
    arr_free1(&taken, b->zone);
    arr_free1(&level_of, b->zone);
    arr_free1(&page_of, b->zone);
    return n;
}

/* ---- the public call ---------------------------------------------------- */

/*
* Function: doc_open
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
*       osid       one_xguid *         const           IN
*       ctx        one_xguid *         const           IN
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       Keeps the note tags' definitions
*   2026-12-22  Bruli       Claude       Each page's series kept with the document (a page taken out of a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_doc *doc_open(unsigned int zone, const struct dsc64$descriptor *file, const one_xguid *osid,
                         const one_xguid *ctx, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    builder b;
    onestore s;
    one_doc *doc;
    struct dsc$descriptor_a seen, which;
    bobj o;
    size_t i, np;
    int packaged, cobalt;
    mem_fill(&b, 0, sizeof b);
    blk_init(&b.blk, builder_BID, sizeof b);
    b.zone = zone;
    /* every table an empty array to begin with (an array descriptor has its
     * class: zero bytes are not one) */
    arr_view(&b.gid, (void *) 0, sizeof(gident), 0);
    arr_view(&b.objs, (void *) 0, sizeof(bobj), 0);
    arr_view(&b.hix, (void *) 0, sizeof(size_t), 0);
    arr_view(&b.fd, (void *) 0, sizeof(filedata), 0);
    arr_view(&b.revs, (void *) 0, sizeof(brev), 0);
    arr_view(&b.spaces, (void *) 0, sizeof(bspace), 0);
    arr_view(&b.hkids, (void *) 0, sizeof(eguid), 0);
    arr_view(&b.hprox, (void *) 0, sizeof(hproxy), 0);
    arr_view(&b.hauth, (void *) 0, sizeof(hauthor), 0);
    arr_view(&b.vers, (void *) 0, sizeof(bversion), 0);
    arr_view(&b.names, (void *) 0, 1, 0);
    if (osid && ctx) {
        /* one version of a page: the cell of that context in that space */
        b.only = 1;
        b.mute = 1;
        mem_move(b.want_osid.guid, osid->guid, sizeof b.want_osid.guid);
        b.want_osid.n = osid->n;
        mem_move(b.want_ctx.guid, ctx->guid, sizeof b.want_ctx.guid);
        b.want_ctx.n = ctx->n;
    }
    arr_view(&seen, (void *) 0, 1, 0);
    arr_view(&which, (void *) 0, sizeof(size_t), 0);
    if (!file) { ONE_WHY(why, "no image"); return (one_doc *) 0; }
    /* the server packaging is read by onepkg, which has no header to
     * validate in onestore's sense; the store is then only the image, for
     * the property sets and pictures that point into it. A cobalt answer
     * (MS-FSSHTTPB, onepkg.h) holds the same data elements in another
     * envelope, and is that form for everything after its reading. */
    cobalt = one_cobalt_is(file);
    packaged = cobalt || one_pkg_is(file);
    if (b.only && !packaged) {
        ONE_WHY(why, "a version of a page is read from the server packaging or a cobalt answer only");
        return (one_doc *) 0;
    }
    if (packaged) onestore_view(&s, file);
    else if (!onestore_open(&s, file, why)) return (one_doc *) 0;
    b.s = &s;
    /* the id table and the file data table have a fixed room */
    if (!$VMS_STATUS_SUCCESS(arr_get1(&b.gid, sizeof(gident), 16384u, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&b.fd, sizeof(filedata), 8192u, zone))) {
        ONE_WHY(why, "out of memory");
        return (one_doc *) 0;
    }

    if (packaged) {
        static const one_pkg_sink sink = { pkg_space, pkg_object, pkg_context };
        int read = cobalt ? one_pkg_read_cobalt(zone, file, &sink, &b, &b.info.pkg, why)
                          : one_pkg_read(zone, file, &sink, &b, &b.info.pkg, why);
        /* the last history is whole when the read ends */
        history_end(&b);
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
    for (i = 0; i < b.nobj; i++) {
        arr_get(&o, sizeof o, &b.objs, i);
        if (o.jcid == JCID_PAGE) np++;
    }
    doc = (one_doc *) zalloc(zone, sizeof *doc);
    if (!doc || !$VMS_STATUS_SUCCESS(arr_get1(&seen, 1, b.nobj ? b.nobj : 1, zone))) {
        ONE_WHY(why, "out of memory");
        return (one_doc *) 0;
    }
    mem_fill(doc, 0, sizeof *doc);
    blk_init(&doc->blk, one_doc_BID, sizeof *doc);
    doc->zone = zone;
    doc->npage = 0;
    arr_view(&doc->pages, (void *) 0, sizeof(one_node *), 0);
    arr_view(&doc->metas, (void *) 0, sizeof(bmeta), 0);
    arr_view(&doc->levels, (void *) 0, 1, 0);
    arr_view(&doc->series, (void *) 0, sizeof(bseries), 0);
    arr_view(&doc->tags, (void *) 0, sizeof(one_note_tag), 0);
    /* the pages' versions and their authors' names are the document's from
     * here on: the builder's tables, handed over */
    doc->vers = b.vers;
    doc->nver = b.nver;
    doc->names = b.names;
    /* borrowed; must outlive the document, as the image/ink views and the
     * writer both read it. A view of the same memory, so the caller's
     * descriptor itself need not live on. */
    dsc64_part(&doc->src, file, 0, file->dsc64$q_length);
    /* the spaces kept: save needs each space's current revision. The table
     * as many as were read (its room may be more) */
    arr_head(&doc->spaces, &b.spaces, b.nspace);
    /* the page metadata objects, in their current state (a later live
     * revision's declaration has already replaced an earlier one's): not part
     * of any page tree, but save must find them when a title changes */
    {
        size_t nm = 0, k = 0;
        bmeta m;
        for (i = 0; i < b.nobj; i++) {
            arr_get(&o, sizeof o, &b.objs, i);
            if (o.jcid == JCID_PAGE_META) nm++;
        }
        if (nm && !$VMS_STATUS_SUCCESS(arr_get1(&doc->metas, sizeof(bmeta), nm, zone))) {
            ONE_WHY(why, "out of memory");
            return (one_doc *) 0;
        }
        for (i = 0; nm && i < b.nobj; i++) {
            arr_get(&o, sizeof o, &b.objs, i);
            if (o.jcid == JCID_PAGE_META) {
                mem_fill(&m, 0, sizeof m);
                m.space = o.space;
                mem_move(&m.key, &o.key, sizeof m.key);
                m.group = o.group;
                m.decl_off = o.decl_off;
                m.decl_id = o.decl_id;
                m.pset = o.pset;
                m.title_off = o.meta_title_off;
                m.title_len = o.meta_title_len;
                mem_move(m.entity, o.entity, sizeof m.entity);
                m.has_entity = o.has_entity;
                arr_put(&doc->metas, k++, &m, sizeof m);
            }
        }
    }
    {
        /* the note tags' definitions, which paragraphs share: a tree holds
         * one below the first text that references it only */
        size_t nt = 0, k = 0;
        one_note_tag d;
        for (i = 0; i < b.nobj; i++) {
            arr_get(&o, sizeof o, &b.objs, i);
            if (o.jcid == JCID_TAG_DEF) nt++;
        }
        if (nt && !$VMS_STATUS_SUCCESS(arr_get1(&doc->tags, sizeof(one_note_tag), nt, zone))) {
            ONE_WHY(why, "out of memory");
            return (one_doc *) 0;
        }
        for (i = 0; nt && i < b.nobj; i++) {
            arr_get(&o, sizeof o, &b.objs, i);
            if (o.jcid == JCID_TAG_DEF) {
                mem_fill(&d, 0, sizeof d);
                blk_init(&d.blk, one_note_tag_BID, sizeof d);
                mem_move(d.key.guid, o.key.guid, sizeof d.key.guid);
                d.key.n = o.key.n;
                d.space = o.space;
                d.shape = o.tag_shape;
                d.type = o.tag_type;
                d.highlight = o.fmt.highlight;
                d.label = o.name;
                arr_put(&doc->tags, k++, &d, sizeof d);
            }
        }
    }
    if (np && (!$VMS_STATUS_SUCCESS(arr_get1(&doc->pages, sizeof(one_node *), np, zone)) ||
               !$VMS_STATUS_SUCCESS(arr_get1(&doc->levels, 1, np, zone)) ||
               !$VMS_STATUS_SUCCESS(arr_get1(&doc->series, sizeof(bseries), np, zone)) ||
               !$VMS_STATUS_SUCCESS(arr_get1(&which, sizeof(size_t), np, zone)))) {
        ONE_WHY(why, "out of memory");
        return (one_doc *) 0;
    }
    {
        /* the pages the section lists, in its order (section_pages); a file
         * without the section's own objects gives every page object, in the
         * order of the table */
        size_t nw = 0, k;
        one_node *pg;
        bseries listed;
        if (np) nw = section_pages(&b, &which, doc);
        if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
        if (!nw) {
            /* no series is known for any of them: pages 0 */
            mem_fill(&listed, 0, sizeof listed);
            doc->section_space = 0;
            for (i = 0; i < b.nobj; i++) {
                arr_get(&o, sizeof o, &b.objs, i);
                if (o.jcid == JCID_PAGE) {
                    arr_set_u8(&doc->levels, nw, 1);
                    arr_put(&doc->series, nw, &listed, sizeof listed);
                    arr_set_sz(&which, nw++, i);
                }
            }
        }
        for (k = 0; k < nw; k++) {
            /* each page with its own visited set: all zero again */
            struct dsc64$descriptor sv;
            arr_bytes(&sv, &seen);
            dsc64_fill(&sv, 0);
            arr_get(&o, sizeof o, &b.objs, arr_sz(&which, k));
            pg = build_node(&b, &o.key, &seen, 0);
            if (pg) {
                /* a page that could not be built is passed over: what is
                 * kept per page moves up with the pages */
                arr_get(&listed, sizeof listed, &doc->series, k);
                arr_put(&doc->series, doc->npage, &listed, sizeof listed);
                arr_set_u8(&doc->levels, doc->npage, arr_u8(&doc->levels, k));
                arr_set_ptr(&doc->pages, doc->npage++, pg);
            }
        }
        arr_free1(&which, zone);
    }
    if (b.oom) { ONE_WHY(why, "out of memory"); return (one_doc *) 0; }
    /* the section's colour, from its metadata (the first that gives one) */
    doc->colour = ONE_NO_COLOUR;
    for (i = 0; doc->colour == ONE_NO_COLOUR && i < b.nobj; i++) {
        arr_get(&o, sizeof o, &b.objs, i);
        if (o.jcid == JCID_SECTION_META && o.has_colour) doc->colour = o.colour;
    }
    mem_move(&doc->info, &b.info, sizeof b.info);
    /* the build tables were scratch; the tree and its text/picture spans do not
     * point into them, so give them back to the zone now */
    arr_free1(&seen, zone);
    for (i = 0; i < b.nobj; i++) {
        arr_get(&o, sizeof o, &b.objs, i);
        arr_free1(&o.kids, zone);
        arr_free1(&o.spaces, zone);
        arr_free1(&o.tags, zone);
    }
    arr_free1(&b.objs, zone);
    arr_free1(&b.hix, zone);
    arr_free1(&b.fd, zone);
    arr_free1(&b.gid, zone);
    arr_free1(&b.revs, zone);
    arr_free1(&b.hkids, zone);
    arr_free1(&b.hprox, zone);
    arr_free1(&b.hauth, zone);
    return doc;
}

/*
* Function: one_doc_open
*
* Description: Parses the section image file into a page tree in zone
*              (onemodel.h): doc_open, for the section as it is shown. The
*              document, or NULL with a short reason in *why (why may be NULL).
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
*   2026-12-22  Bruli       Claude       Its work is doc_open's, which also reads one version of a page
*
* Copyright: (C) Bruli, 2026
*
*/
one_doc *one_doc_open(unsigned int zone, const struct dsc64$descriptor *file, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    return doc_open(zone, file, (const one_xguid *) 0, (const one_xguid *) 0, why);
}

/*
* Function: one_doc_open_version
*
* Description: Parses one version of a page out of the section image file into
*              a document of its own: the cell of the context ctx in the object
*              space osid (one_doc_version gives both), read as the document's
*              one space - a version's page has the identities of the page it
*              is a version of, so the two cannot be in one document. Its one
*              page is the version's (none, where the file has no such cell).
*              The image is borrowed as for one_doc_open. The document, or NULL
*              with a short reason in *why (why may be NULL) - for a section in
*              the revision store form too, whose versions this reader does not
*              follow.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       file       dsc64$descriptor *  const           IN
*       osid       one_xguid *         const           IN
*       ctx        one_xguid *         const           IN
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
one_doc *one_doc_open_version(unsigned int zone, const struct dsc64$descriptor *file, const one_xguid *osid,
                              const one_xguid *ctx, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    one_doc *doc = (one_doc *) 0;
    if (osid && ctx) doc = doc_open(zone, file, osid, ctx, why);
    else ONE_WHY(why, "no version named");
    return doc;
}

/*
* Function: one_doc_version_count
*
* Description: How many versions the history of page i of the section lists; 0
*              for a page that is not there or has none.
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
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_doc_version_count(const one_doc *doc, size_t i)
{
    const one_node *pg = one_doc_page(doc, i);
    bversion v;
    size_t k, n = 0;
    for (k = 0; pg && pg->src_space && k < doc->nver; k++) {
        arr_get(&v, sizeof v, &doc->vers, k);
        if (v.space == pg->src_space) n++;
    }
    return n;
}

/*
* Function: one_doc_version
*
* Description: Version k of page i, in the history's order - 0 the newest: when
*              it was made (a FILETIME) into *when, who made it into *who (a
*              view of the name, UTF-8, which lives as long as the document;
*              empty where the history does not say), and where its page is -
*              the page's object space into *space, the version's context into
*              *ctx (one_doc_open_version reads it). 1, or 0 - with nothing set
*              - where there is no such version.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           const           IN
*       i          size_t              -               IN
*       k          size_t              -               IN
*       when       uint64_t *          -               OUT
*       who        dsc64$descriptor *  -               OUT
*       space      one_xguid *         -               OUT
*       ctx        one_xguid *         -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_version(const one_doc *doc, size_t i, size_t k, uint64_t *when, struct dsc64$descriptor *who,
                    one_xguid *space, one_xguid *ctx)
{
    const one_node *pg = one_doc_page(doc, i);
    struct dsc64$descriptor all;
    bversion v;
    bspace bs;
    size_t j, seen = 0;
    int found = 0;
    for (j = 0; !found && pg && pg->src_space && pg->src_space <= arr_count(&doc->spaces) && j < doc->nver; j++) {
        arr_get(&v, sizeof v, &doc->vers, j);
        if (v.space == pg->src_space) found = seen++ == k;
    }
    if (found) {
        arr_get(&bs, sizeof bs, &doc->spaces, pg->src_space - 1u);
        found = bs.has_osid;
    }
    if (found) {
        *when = v.when;
        arr_bytes(&all, &doc->names);
        dsc64_part(who, &all, v.who_at, v.who_len);
        mem_move(space->guid, bs.osid.guid, sizeof space->guid);
        space->n = bs.osid.n;
        mem_move(ctx->guid, v.ctx.guid, sizeof ctx->guid);
        ctx->n = v.ctx.n;
    }
    return found;
}

/*
* Function: one_doc_version_ids
*
* Description: What lists version k of page i of doc (onemodel.h): the page's
*              object space, the history's context, the history's root and the
*              version's proxy, found as one_doc_version finds the version. 1,
*              or 0 with nothing set where there is no such version.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       i          size_t       -               IN
*       k          size_t       -               IN
*       space      one_xguid *  -               OUT
*       hctx       one_xguid *  -               OUT
*       root       one_xguid *  -               OUT
*       proxy      one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a version of a page deleted)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_version_ids(const one_doc *doc, size_t i, size_t k, one_xguid *space, one_xguid *hctx, one_xguid *root,
                        one_xguid *proxy)
{
    const one_node *pg = one_doc_page(doc, i);
    bversion v;
    bspace bs;
    size_t j, seen = 0;
    int found = 0;
    for (j = 0; !found && pg && pg->src_space && pg->src_space <= arr_count(&doc->spaces) && j < doc->nver; j++) {
        arr_get(&v, sizeof v, &doc->vers, j);
        if (v.space == pg->src_space) found = seen++ == k;
    }
    if (found) {
        arr_get(&bs, sizeof bs, &doc->spaces, pg->src_space - 1u);
        found = bs.has_osid;
    }
    if (found) {
        mem_move(space->guid, bs.osid.guid, sizeof space->guid);
        space->n = bs.osid.n;
        mem_move(hctx->guid, HISTORY_CTX_, sizeof hctx->guid);
        hctx->n = 1u;
        mem_move(root->guid, v.root.guid, sizeof root->guid);
        root->n = v.root.n;
        mem_move(proxy->guid, v.proxy.guid, sizeof proxy->guid);
        proxy->n = v.proxy.n;
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_doc_page_count(const one_doc *doc)
{
    return doc ? doc->npage : 0;
}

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
    return (doc && i < doc->npage) ? (one_node *) arr_ptr(&doc->pages, i) : (one_node *) 0;
}

/*
* Function: one_doc_page_ids
*
* Description: The identities under which something is added to page i of a
*              section read from the server packaging or a cobalt answer
*              (one_pkg_new_outline): the page's object space, as the reader
*              named it, into *space, and its page node, into *node. 1, or 0 -
*              with nothing set - for a page that is not there, a section in
*              the revision store form, or a space whose identity the reader
*              did not name.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       i          size_t       -               IN
*       space      one_xguid *  -               OUT
*       node       one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (a new outline on a page)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_page_ids(const one_doc *doc, size_t i, one_xguid *space, one_xguid *node)
{
    const one_node *pg = one_doc_page(doc, i);
    bspace bs;
    int have = 0;
    if (pg && doc->info.packaged && pg->src_space && pg->src_space <= arr_count(&doc->spaces)) {
        arr_get(&bs, sizeof bs, &doc->spaces, pg->src_space - 1u);
        have = bs.has_osid;
    }
    if (have) {
        mem_move(space->guid, bs.osid.guid, sizeof space->guid);
        space->n = bs.osid.n;
        mem_move(node->guid, pg->oid_guid, sizeof node->guid);
        node->n = pg->oid_n;
    }
    return have;
}

/*
* Function: one_doc_page_series
*
* Description: Where page i of a section read from the server packaging or a
*              cobalt answer is listed: the section node, into *section, the
*              object space it lives in, as the reader named it, into *space,
*              and the page series among the section node's children that names
*              the page, into *series. The number of pages that series names -
*              1 where the page is alone in it, so that taking the series away
*              takes this page out of the section and no other
*              (one_pkg_remove); more where it shares the series with the pages
*              that were made its subpages, or is such a subpage. 0 - with
*              nothing set - for a page that is not there, a section in the
*              revision store form, a file without the section's own objects,
*              or a space whose identity the reader did not name.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       i          size_t       -               IN
*       space      one_xguid *  -               OUT
*       section    one_xguid *  -               OUT
*       series     one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page taken out of a section)
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t one_doc_page_series(const one_doc *doc, size_t i, one_xguid *space, one_xguid *section, one_xguid *series)
{
    bseries listed;
    bspace bs;
    uint32_t pages = 0;
    if (one_doc_page(doc, i) && doc->info.packaged && doc->section_space &&
        doc->section_space <= arr_count(&doc->spaces)) {
        arr_get(&listed, sizeof listed, &doc->series, i);
        arr_get(&bs, sizeof bs, &doc->spaces, doc->section_space - 1u);
        if (bs.has_osid) pages = listed.pages;
    }
    if (pages) {
        mem_move(space->guid, bs.osid.guid, sizeof space->guid);
        space->n = bs.osid.n;
        mem_move(section->guid, doc->section.guid, sizeof section->guid);
        section->n = doc->section.n;
        mem_move(series->guid, listed.key.guid, sizeof series->guid);
        series->n = listed.key.n;
    }
    return pages;
}

/*
* Function: one_doc_section_lists
*
* Description: Whether the list of page series the section node of doc keeps
*              can be written anew by the writer - what takes a page out of the
*              section, and what makes a page a subpage or a page again,
*              changes (onepkg.c, w_set_children): 1 for a section read from
*              the server packaging or a cobalt answer whose section node was
*              found and references no object space itself; 0 for any other,
*              and without a document.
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
*   2026-12-22  Bruli       Claude       New (a page made a subpage)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_section_lists(const one_doc *doc)
{
    return doc && doc->info.packaged && doc->section_space && !doc->section_cells;
}

/*
* Function: one_doc_page_may_leave
*
* Description: Whether page i of the section may be taken out of it, as the
*              writer does it - what the page list's menu offers as Delete: a
*              section of more than one page whose section node the writer
*              writes anew (one_doc_section_lists), and a page that is alone in
*              its page series (the series goes: one_pkg_remove on the section
*              node), a subpage after which no page is left two levels below
*              the page before it, or a page with subpages that is not the
*              section's first - its subpages become those of the page before
*              it (onepkg.h, one_pkg_page_out; for these two the series that is
*              written anew must keep what the writer writes, bseries.kept). No
*              other page's level changes when a page goes. 0 for a page that
*              is not there and one no series is known for.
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
*   2026-12-22  Bruli       Claude       New (a page out of a series of several)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_page_may_leave(const one_doc *doc, size_t i)
{
    one_xguid space, section, series;
    bseries mine, prev, next;
    unsigned level = one_doc_page_level(doc, i);
    uint32_t named = one_doc_page_series(doc, i, &space, &section, &series);
    int heads, last, may = 0;
    if (named && doc->npage > 1u && one_doc_section_lists(doc)) {
        /* the series of the page, of the page before it and of the one
         * after it, as one_doc_page_may_level takes them */
        arr_get(&mine, sizeof mine, &doc->series, i);
        mem_fill(&prev, 0, sizeof prev);
        mem_fill(&next, 0, sizeof next);
        if (i > 0u) arr_get(&prev, sizeof prev, &doc->series, i - 1u);
        if (i + 1u < doc->npage) arr_get(&next, sizeof next, &doc->series, i + 1u);
        heads = !prev.pages || prev.key.n != mine.key.n || !mem_eq(prev.key.guid, mine.key.guid, sizeof mine.key.guid);
        last = !next.pages || next.key.n != mine.key.n || !mem_eq(next.key.guid, mine.key.guid, sizeof mine.key.guid);
        if (named == 1u) {
            may = 1;
        } else if (!mine.kept) {
            may = 0;
        } else if (!heads) {
            /* a subpage: what follows it in the series stands behind the
             * page before it then */
            may = level > 1u && (last || one_doc_page_level(doc, i + 1u) <= one_doc_page_level(doc, i - 1u) + 1u);
        } else {
            /* a page with subpages: the series before it takes them */
            may = level == 1u && i > 0u && prev.kept && !last && one_doc_page_level(doc, i + 1u) == 2u;
        }
    }
    return may;
}

/*
* Function: one_doc_page_may_level
*
* Description: Whether page i of the section may be made a level deeper (deeper
*              not 0) or a level less deep, as the writer does it (onepkg.h,
*              one_pkg_page_level) - what the page list's menu offers. A page
*              heads its page series, a subpage follows in it; a page becomes a
*              subpage if it is not the section's first, a subpage of level 2
*              goes to level 3 below another subpage, and comes back a page of
*              its own if the page after it is not its subpage of level 3; one
*              of level 3 goes back to 2. So no page is left more than one
*              level below the page before it. 0 for a page that is not there,
*              one no series is known for (a section in the revision store
*              form, a file without the section's own objects), one that does
*              not stand in its series where its level says, and one whose
*              series - or, for a page that would become a subpage, the series
*              before it - does not keep what the writer writes anew
*              (bseries.kept). And between the levels 1 and 2, where the list
*              of the section node changes, 0 in a section whose node itself
*              references an object space: the writer does not write such a
*              node anew.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       doc        one_doc *  const           IN
*       i          size_t     -               IN
*       deeper     int        -               IN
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
int one_doc_page_may_level(const one_doc *doc, size_t i, int deeper)
{
    one_xguid space, section, series;
    bseries mine, prev, next;
    unsigned level = one_doc_page_level(doc, i);
    int heads, last, may = 0;
    if (one_doc_page_series(doc, i, &space, &section, &series)) {
        /* the series of the page, of the page before it and of the one
         * after it (a page that is not there: no series, which is none
         * of the page's own) */
        arr_get(&mine, sizeof mine, &doc->series, i);
        mem_fill(&prev, 0, sizeof prev);
        mem_fill(&next, 0, sizeof next);
        if (i > 0u) arr_get(&prev, sizeof prev, &doc->series, i - 1u);
        if (i + 1u < doc->npage) arr_get(&next, sizeof next, &doc->series, i + 1u);
        /* the head of its series: the first page the series names - the
         * section's first, or one after a page of another series */
        heads = !prev.pages || prev.key.n != mine.key.n || !mem_eq(prev.key.guid, mine.key.guid, sizeof mine.key.guid);
        last = !next.pages || next.key.n != mine.key.n || !mem_eq(next.key.guid, mine.key.guid, sizeof mine.key.guid);
        /* between the levels 1 and 2 the section node's list changes:
         * not where that node is one the writer does not write anew */
        if (!mine.kept) may = 0;
        else if (deeper && level == 1u) may = heads && i > 0u && prev.kept && one_doc_section_lists(doc);
        else if (deeper && level == 2u) may = !heads && one_doc_page_level(doc, i - 1u) >= 2u;
        else if (!deeper && level == 2u)
            may = !heads && (last || one_doc_page_level(doc, i + 1u) < 3u) && one_doc_section_lists(doc);
        else if (!deeper && level == 3u) may = !heads;
    }
    return may;
}

/*
* Function: one_doc_tag_count
*
* Description: How many definitions of note tags the section holds, of all its
*              pages together; 0 without a document.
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
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t one_doc_tag_count(const one_doc *doc)
{
    return doc ? arr_count(&doc->tags) : 0;
}

/*
* Function: one_doc_tag
*
* Description: Definition i of the section's note tags into *tag (its label a
*              string of the document's zone, not the caller's to free). 1, or
*              0 where there is no such one, and *tag is not touched.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       doc        one_doc *       const           IN
*       i          size_t          -               IN
*       tag        one_note_tag *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (note tags)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_doc_tag(const one_doc *doc, size_t i, one_note_tag *tag)
{
    int have = i < one_doc_tag_count(doc);
    if (have) arr_get(tag, sizeof *tag, &doc->tags, i);
    return have;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned one_doc_page_level(const one_doc *doc, size_t i)
{
    unsigned level = doc && i < doc->npage ? arr_u8(&doc->levels, i) : 0u;
    return level ? level : 1u;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned u8_next(const struct dsc64$descriptor *text, uint64_t *i)
{
    DSC64_IN(text);
    uint64_t len = text->dsc64$pq_pointer ? text->dsc64$q_length : 0, at = *i;
    /* the lead byte and the three after it, each read only where it lies
     * inside the text (a byte past the end counts as no continuation) */
    unsigned c = rd_u8(text, at), cp = 0xFFFDu, n = 1;
    unsigned c1 = at + 1 < len ? rd_u8(text, at + 1) : 0u, c2 = at + 2 < len ? rd_u8(text, at + 2) : 0u;
    unsigned c3 = at + 3 < len ? rd_u8(text, at + 3) : 0u;
    if (c < 0x80) {
        cp = c;
    } else if ((c & 0xE0) == 0xC0 && (c1 & 0xC0) == 0x80) {
        cp = ((c & 0x1F) << 6) | (c1 & 0x3F);
        n = 2;
    } else if ((c & 0xF0) == 0xE0 && (c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
        cp = ((c & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
        n = 3;
        if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFDu;
    } else if ((c & 0xF8) == 0xF0 && (c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
        cp = ((c & 0x07) << 18) | ((c1 & 0x3F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
        n = 4;
        if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFDu;
    }
    *i = at + n;
    return cp;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int enc_utf16le(unsigned int zone, const struct dsc64$descriptor *s, int trailing_nul,
                       struct dsc64$descriptor *out)
{
    DSC64_IN(s);
    uint64_t i = 0, units = 0, p = 0, len = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    dsc64_init(out);
    /* pass one: count UTF-16 units, in 64 bits as the text's length is */
    while (i < len) units += u8_next(s, &i) > 0xFFFF ? 2u : 1u;
    if (trailing_nul) units++;
    if (!units) return 1;
    /* the byte count is twice the units: no wrap for any length a 64-bit
     * descriptor can describe in this address space */
    if (units > UINT64_MAX / 2) return 0;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(out, units * 2, zone))) return 0;
    /* pass two: each code point little-endian, as one unit or a pair,
     * written through the new string's descriptor; p ends at exactly
     * units * 2, the length allocated - pass one counted what pass two
     * writes, so a store past it is a program error (wr_le16) */
    i = 0;
    while (i < len) {
        unsigned cp = u8_next(s, &i);
        if (cp > 0xFFFF) {
            unsigned v = cp - 0x10000u;
            wr_le16(out, p, 0xD800u + (v >> 10));
            wr_le16(out, p + 2u, 0xDC00u + (v & 0x3FF));
            p += 4;
        } else {
            wr_le16(out, p, cp);
            p += 2;
        }
    }
    if (trailing_nul) wr_le16(out, p, 0);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int w1252_byte(unsigned cp)
{
    unsigned k;
    int b = -1;
    if (cp < 0x80u || (cp >= 0xA0u && cp <= 0xFFu)) {
        b = (int) cp;
    } else if (cp != 0xFFFDu) {
        /* the byte of the table's entry that is this code point */
        for (k = 0; b < 0 && k < arr_count(&W1252); k++)
            if (arr_u16(&W1252, k) == cp) b = (int) (0x80u + k);
    }
    return b;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int enc_w1252(unsigned int zone, const struct dsc64$descriptor *s, int trailing_nul,
                     struct dsc64$descriptor *out, int *bad)
{
    DSC64_IN(s);
    uint64_t i = 0, n = 0, p = 0, len = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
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
    /* pass two writes what pass one counted, through the new string's
     * descriptor (wr_u8: a store past it would be a program error) */
    i = 0;
    while (i < len) {
        int b = w1252_byte(u8_next(s, &i));
        wr_u8(out, p++, b < 0 ? 0x3Fu : (unsigned int) b);
    }
    if (trailing_nul) wr_u8(out, p, 0);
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
*              Windows-1252 lacks in a one-byte run, formatting that cannot
*              follow it - runs_moved.)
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
* Function: text_unit
*
* Description: Character i of a run's text as its object stores it, which
*              begins at the byte at of d: a UTF-16 code unit, or - ascii set -
*              a byte of one-byte text.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       i          uint64_t            -               IN
*       ascii      int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the runs follow the text)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned text_unit(const struct dsc64$descriptor *d, uint64_t at, uint64_t i, int ascii)
{
    DSC64_IN(d);
    return ascii ? rd_u8(d, at + i) : rd_le16(d, at + 2u * i);
}

/*
* Function: run_end
*
* Description: Where run k of a text of was characters ends: as element k of
*              its TextRunIndex says, which has nend elements of 32 bits from
*              the byte at of ends on; the last run, which has none there, with
*              the text.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ends       dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       nend       uint64_t            -               IN
*       was        uint64_t            -               IN
*       k          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ends is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the runs follow the text)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t run_end(const struct dsc64$descriptor *ends, uint64_t at, uint64_t nend, uint64_t was, uint64_t k)
{
    DSC64_IN(ends);
    return k < nend ? rd_le32(ends, at + 4u * k) : was;
}

/*
* Function: run_field
*
* Description: 1 if run k of the text of node is a hyperlink's field code
*              (hidden text: onepkg.h, ONE_FMT_LINK), else 0 - and 0 for a node
*              whose runs were not read (look_node).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       node       one_node *  const           IN
*       k          uint64_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the runs follow the text)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_field(const one_node *node, uint64_t k)
{
    one_fmt f;
    mem_fill(&f, 0, sizeof f);
    if (k < node->nruns) arr_get(&f, sizeof f, &node->run_fmts, k);
    return (f.flags & ONE_FMT_HIDDEN) != 0;
}

/*
* Function: units_find
*
* Description: The first place from from on, before units, where the text enc
*              holds the n characters that begin at character i of the text at
*              the byte at of d; units where it does not hold them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       enc        dsc64$descriptor *  const           IN
*       from       uint64_t            -               IN
*       units      uint64_t            -               IN
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*       i          uint64_t            -               IN
*       n          uint64_t            -               IN
*       ascii      int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if enc or d are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the runs follow the text)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t units_find(const struct dsc64$descriptor *enc, uint64_t from, uint64_t units,
                           const struct dsc64$descriptor *d, uint64_t at, uint64_t i, uint64_t n, int ascii)
{
    DSC64_IN(enc);
    DSC64_IN(d);
    uint64_t place, j;
    int found = 0;
    for (place = from; !found && place < units && n <= units - place; place++) {
        for (j = 0; j < n && text_unit(enc, 0, place + j, ascii) == text_unit(d, at, i + j, ascii); j++) {}
        found = j == n;
    }
    return found ? place - 1u : units;
}

/*
* Function: runs_moved
*
* Description: The ends of the formatting runs of node, whose text becomes the
*              units characters of enc, as its TextRunIndex ([MS-ONE] 2.2.76):
*              in out, zone memory, as many as the object has - a save replaces
*              values, it adds and removes none.
*
*              A hyperlink's field code is looked for as it is, in its order:
*              it stays hidden and nothing else becomes so. The text between
*              two of them (or an end of the text and one) is compared as one
*              piece: what both texts begin and end with there keeps its runs,
*              and an end inside what differs stays where the new text reaches
*              so far, so that every run keeps a character. Text put in where
*              one run ends and the next begins belongs to the one before it.
*
*              ONE_S_OK; ONE_E_UNSUPPORTED where the runs cannot follow: a
*              field code changed or taken away, text put before one that the
*              paragraph begins with (a run less or one more), fewer characters
*              than runs; ONE_E_NOMEM.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           const           IN
*       node       one_node *          const           IN
*       enc        dsc64$descriptor *  const           IN
*       units      uint64_t            -               IN
*       out        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if enc is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the runs follow the text)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int runs_moved(const one_doc *doc, const one_node *node, const struct dsc64$descriptor *enc,
                               uint64_t units, struct dsc64$descriptor *out)
{
    DSC64_IN(enc);
    int edited = (node->edits & ONE_EDIT_RUNS) != 0, ascii = node->src_text_ascii, ok;
    uint64_t nend = node->src_ridx_len / 4u;
    /* the text and the ends the node has now: an earlier edit's, or the
     * image's */
    const struct dsc64$descriptor *text = edited ? &node->edit_text : &doc->src;
    const struct dsc64$descriptor *ends = edited ? &node->edit_runs : &doc->src;
    uint64_t at = edited ? 0 : node->src_text_off, ends_at = edited ? 0 : node->src_ridx_off;
    uint64_t was = (edited ? node->edit_text.dsc64$q_length : node->src_text_len) / (ascii ? 1u : 2u);
    /* a piece: the runs k to h - 1, from s0 to s1 in the text as it was and
     * from t0 to t1 in the new one; h the field code after it, to s2 */
    uint64_t k, h, i, s0 = 0, s1, s2, t0 = 0, t1, pre, post, end, to, last;

    dsc64_init(out);
    /* without the null the string ends with, as units is counted */
    if (was && text_unit(text, at, was - 1u, ascii) == 0u) was--;
    ok = nend > 0 && node->src_ridx_len % 4u == 0u && units <= 0xFFFFFFFFu;
    /* ends that do not ascend inside the text: a run index this reader does
     * not understand is not rewritten */
    for (i = 0, last = 0; ok && i <= nend; i++) {
        end = run_end(ends, ends_at, nend, was, i);
        ok = end > last && end <= was;
        last = end;
    }
    if (ok && !$VMS_STATUS_SUCCESS(dsc64_get1(out, node->src_ridx_len, doc->zone))) return ONE_E_NOMEM;
    for (k = 0; ok && k <= nend; k = h + 1u) {
        for (h = k; h <= nend && !run_field(node, h); h++) {}
        s1 = h == 0 ? 0 : run_end(ends, ends_at, nend, was, h - 1u);
        s2 = run_end(ends, ends_at, nend, was, h);
        t1 = h > nend ? units : units_find(enc, t0, units, text, at, s1, s2 - s1, ascii);
        /* the field code is there, and a character for each run before it */
        ok = (h > nend || t1 < units) && (h == k ? t1 == t0 : t1 - t0 >= h - k);
        for (pre = 0; ok && pre < s1 - s0 && pre < t1 - t0 &&
                      text_unit(text, at, s0 + pre, ascii) == text_unit(enc, 0, t0 + pre, ascii); pre++) {}
        for (post = 0; ok && post < s1 - s0 - pre && post < t1 - t0 - pre &&
                       text_unit(text, at, s1 - post - 1u, ascii) == text_unit(enc, 0, t1 - post - 1u, ascii); post++) {}
        for (i = k, last = t0; ok && i < h; i++) {
            end = run_end(ends, ends_at, nend, was, i) - s0;
            /* before what differs, after it, or inside it */
            if (end < pre || (end == pre && pre + post < s1 - s0)) to = t0 + end;
            else if (end >= s1 - s0 - post) to = t1 - (s1 - s0 - end);
            else to = t0 + (end < t1 - t0 - post ? end : t1 - t0 - post);
            /* and a character left for each run after it, and for itself */
            if (to > t1 - (h - 1u - i)) to = t1 - (h - 1u - i);
            if (to <= last) to = last + 1u;
            if (i < nend) wr_le32(out, 4u * i, (uint32_t) to);
            last = to;
        }
        t0 = t1 + (s2 - s1);
        s0 = s2;
        if (ok && h < nend) wr_le32(out, 4u * h, (uint32_t) t0);
    }
    if (!ok) dsc64_free1(out, doc->zone);
    return ok ? ONE_S_OK : ONE_E_UNSUPPORTED;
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
*              object has no text property to replace, is not rewritable, its
*              formatting cannot follow the new text (runs_moved), or a run of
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
*   2026-12-21  Bruli       Claude       The formatting runs follow the text (runs_moved)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_node_set_text(one_doc *doc, one_node *node, const struct dsc64$descriptor *utf8)
{
    DSC64_IN_OPT(utf8);
    int src_has_nul;
    struct dsc64$descriptor enc;    /* the new text as UTF-16LE: zone memory */
    struct dsc64$descriptor ends;   /* its run ends (runs_moved): zone memory */
    one_run r;
    uint64_t tail;                  /* the run's last unit, where it has one */
    uint64_t units, i, len;
    int bad_char = 0;
    dsc64_init(&ends);
    if (!doc || !node || !utf8) return ONE_E_BADARG;
    len = utf8->dsc64$pq_pointer ? utf8->dsc64$q_length : 0;
    if (node->kind != ONE_RICH_TEXT) return ONE_E_BADARG;
    /* a run is one paragraph: RichEditTextUnicode "MUST NOT contain" a line
     * feed ([MS-ONE] 2.2.23), and a NUL inside would end the string for every
     * reader that stops at the terminator - each byte read through the
     * text's descriptor */
    for (i = 0; !bad_char && i < len; i++) bad_char = rd_u8(utf8, i) == '\n' || rd_u8(utf8, i) == 0u;
    if (bad_char) return ONE_E_BADARG;
    /* there must be a text value to replace, in an object that can be
     * redeclared; adding the property to an object without one is not written */
    if (!node->src_text_off || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
    /* the new text in the form of the value it replaces - UTF-16LE for
     * RichEditTextUnicode, Windows-1252 for TextExtendedAscii: replacing the
     * one property with the other would change the set's property ids, and a
     * save replaces values only - keeping the source run's terminator
     * convention: OneNote stores the string with a trailing NUL (one unit,
     * one byte), and a run that had one gets one again. (The run's last bytes
     * are read through rd_try, which checks the offset against the source
     * image.) */
    if (node->src_text_ascii) {
        int bad;
        src_has_nul = node->src_text_len >= 1 &&
                      rd_try(&doc->src, (uint64_t) node->src_text_off + node->src_text_len - 1, 1, &tail) && tail == 0;
        if (!enc_w1252(doc->zone, utf8, src_has_nul, &enc, &bad)) return bad ? ONE_E_UNSUPPORTED : ONE_E_NOMEM;
        units = enc.dsc64$q_length - (src_has_nul ? 1u : 0u);
    } else {
        src_has_nul = node->src_text_len >= 2 &&
                      rd_try(&doc->src, (uint64_t) node->src_text_off + node->src_text_len - 2, 2, &tail) && tail == 0;
        if (!enc_utf16le(doc->zone, utf8, src_has_nul, &enc)) return ONE_E_NOMEM;
        units = enc.dsc64$q_length / 2 - (src_has_nul ? 1u : 0u);
    }
    /* the formatting runs follow the text: without that a word typed at the
     * start of a paragraph moved the text under its runs - the bold off the
     * bold word, and off a hyperlink's field code its hiding (units: the
     * characters of the new text, counted above - UTF-16 units, or bytes of
     * one-byte text, which is what the run index counts in) */
    if (node->src_ridx_off) {
        unsigned int st = runs_moved(doc, node, &enc, units, &ends);
        if (st != ONE_S_OK) { dsc64_free1(&enc, doc->zone); return st; }
    }
    /* the read view (UTF-8) is made first, so that a failure leaves the node
     * as it was: the text it shows and the text it saves never disagree */
    if (!set_text_utf8(doc->zone, node, utf8)) {
        dsc64_free1(&ends, doc->zone);
        dsc64_free1(&enc, doc->zone);
        return ONE_E_NOMEM;
    }
    /* an earlier edit of the same node is replaced: its text goes back to
     * the zone before the new one takes its place (edit_text is this
     * node's own, made by enc_utf16le for it alone) */
    dsc64_free1(&node->edit_text, doc->zone);
    /* the node takes the string over: the descriptor is copied (24 bytes -
     * below the size at which a compiler calls memcpy for an assignment),
     * and enc is not freed here */
    node->edit_text = enc;
    node->edits |= ONE_EDIT_TEXT;
    if (node->src_ridx_off) {
        dsc64_free1(&node->edit_runs, doc->zone);
        node->edit_runs = ends;
        node->edits |= ONE_EDIT_RUNS;
        /* and the runs of the read view, whose last one ends with the text */
        for (i = 0; i < node->nruns; i++) {
            arr_get(&r, sizeof r, &node->runs, i);
            r.end = i + 1u < node->nruns ? rd_le32(&ends, 4u * i) : (uint32_t) units;
            arr_put(&node->runs, i, &r, sizeof r);
        }
    }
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
    if (!node->src_pos_x || !node->src_pos_y || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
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
    if (!node->src_pos_w || !node->src_pos_h || !node_rewritable(node)) return ONE_E_UNSUPPORTED;
    node->pos.w = w; node->pos.has_w = 1;
    node->pos.h = h; node->pos.has_h = 1;
    node->edits |= ONE_EDIT_W | ONE_EDIT_H;
    return ONE_S_OK;
}

/* ---- pass three: saving -------------------------------------------------- */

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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       n          one_node *          -               IN/OUT
*       v          dsc$descriptor_a *  const           IN
*       k          size_t *            -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void gather_edits(one_node *n, const struct dsc$descriptor_a *v, size_t *k)
{
    one_node *c;
    if (n) {
        if (n->edits) {
            if (v) arr_set_ptr(v, *k, n);
            (*k)++;
        }
        for (c = n->first_child; c; c = c->next) gather_edits(c, v, k);
    }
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
*              size floats and run ends are to be stored as well. 1 with the
*              new set in out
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       The run ends that go with a new text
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
    uint64_t srclen = doc->src.dsc64$pq_pointer ? doc->src.dsc64$q_length : 0;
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
            text_len > content - (text_off - base) || text_off > srclen ||
            rd_le32(&doc->src, (uint64_t) text_off - 4) != text_len) {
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
        wr_le32(out, toff - 4, (uint32_t) tnew);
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
     * The float's bits are written little-endian (wr_le32), the file's
     * order, as rd_float reads them */
    for (k = 0; n && k < 4; k++) {
        size_t off;
        uint32_t at = k == 0 ? n->src_pos_x : k == 1 ? n->src_pos_y : k == 2 ? n->src_pos_w : n->src_pos_h, bits;
        float val = k == 0 ? n->pos.x : k == 1 ? n->pos.y : k == 2 ? n->pos.w : n->pos.h;
        if (n->edits & (ONE_EDIT_X << k)) {
            if (at < base || at - base > content || content - (at - base) < 4) {
                ONE_WHY(why, "position value is not where the object's property set has it");
                dsc64_free1(out, doc->zone);
                *st = ONE_E_CORRUPT; return 0;
            }
            off = at - base;
            if (text_off && off >= toff) off = off - told + tnew;
            mem_move(&bits, &val, sizeof bits);
            wr_le32(out, off, bits);
        }
    }
    /* the run ends that go with a new text, over the ones the set had: as
     * many, so nothing after them moves */
    if (n && (n->edits & ONE_EDIT_RUNS)) {
        size_t off = n->src_ridx_off - base, len = (size_t) n->edit_runs.dsc64$q_length;
        if (n->src_ridx_off < base || off > content || content - off < len) {
            ONE_WHY(why, "the run index is not where the object's property set has it");
            dsc64_free1(out, doc->zone);
            *st = ONE_E_CORRUPT; return 0;
        }
        if (text_off && off >= toff) off = off - told + tnew;
        ok &= dsc64_put(out, off, &n->edit_runs);
    }
    /* the arithmetic above sizes every piece: one that does not fit is this
     * code's error, not the file's (README, coding standard 20) */
    PROGRAM_ERROR_IF(!ok, "a piece of the new property set does not fit it");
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        one_doc *           -               IN/OUT
*       s          onestore *          const           IN
*       run        one_node *          const           IN
*       pq         dsc$descriptor_a *  const           IN
*       npq        size_t *            -               IN/OUT
*       why        dsc$descriptor **   const           IN/OUT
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
                                      const struct dsc$descriptor_a *pq, size_t *npq, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    ARR_IN(pq);
    bmeta own_m, m_;
    const bmeta *own = (const bmeta *) 0, *m = &m_;
    pend p, q;
    size_t i, j, body, nmeta = arr_count(&doc->metas);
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
        if (body >= 2 && rd_le16(&run->edit_text, body - 2) == 0) body -= 2;
        dsc64_part(&u16, &run->edit_text, 0, body);
    }
    if (!body) { if (made) dsc64_free1(&u16, doc->zone); return ONE_S_OK; }
    for (i = 0; !own && i < nmeta; i++) {
        arr_get(&own_m, sizeof own_m, &doc->metas, i);
        if (own_m.space == run->src_space) own = &own_m;
    }
    for (i = 0; i < nmeta; i++) {
        struct dsc64$descriptor text, ps, piece;
        uint32_t tlen;
        int nul, ok, queued = 0, mine;
        arr_get(&m_, sizeof m_, &doc->metas, i);
        /* this page's own metadata, or another of the same page entity */
        mine = own && (m_.space == own->space && m_.key.n == own->key.n &&
                       mem_eq(m_.key.guid, own->key.guid, sizeof m_.key.guid));
        if (!mine && !(own && own->has_entity && m->has_entity && mem_eq(m->entity, own->entity, sizeof m->entity)))
            continue;
        if (!m->title_off || !decl_rewritable(m->space, m->group, m->decl_off, m->decl_id, m->pset)) continue;
        /* already queued? The same object in the same space: its identity
         * says so in either form (in the packaging every decl_off is 0) */
        for (j = 0; !queued && j < *npq; j++) {
            arr_get(&q, sizeof q, pq, j);
            queued = q.space == m->space && q.key.n == m->key.n && mem_eq(q.key.guid, m->key.guid, sizeof q.key.guid);
        }
        if (queued) continue;
        /* keep this copy's own terminator convention (a title inside the
         * image: the parser recorded it there) */
        nul = m->title_len >= 2 && m->title_off <= doc->src.dsc64$q_length &&
              m->title_len <= doc->src.dsc64$q_length - m->title_off &&
              rd_le16(&doc->src, (uint64_t) m->title_off + m->title_len - 2) == 0;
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
        if (nul) wr_le16(&text, body, 0);
        ok = ok && rewrite_pset(doc, s, m->pset, m->title_off, m->title_len, &text,
                                (const one_node *) 0, !doc->info.packaged, &ps, &st, why);
        dsc64_free1(&text, doc->zone);
        if (!ok) {
            if (made) dsc64_free1(&u16, doc->zone);
            return st != ONE_S_OK ? st : ONE_E_CORRUPT;
        }
        mem_fill(&p, 0, sizeof p);
        blk_init(&p.blk, pend_BID, sizeof p);
        p.space    = m->space;
        mem_move(&p.key, &m->key, sizeof p.key);
        p.group    = m->group;
        p.decl_off = m->decl_off;
        p.old      = m->pset;
        p.pset     = ps;
        arr_put(pq, (*npq)++, &p, sizeof p);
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
*   2026-12-21  Bruli       Claude       Run ends that changed need their place and their bytes, as a text does
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int one_doc_save(one_doc *doc, one_rand_fn rnd, struct dsc64$descriptor *out,
                          const struct dsc$descriptor **why)
{
    onestore s;
    /* the tables of the save, each an array descriptor of the zone, empty
     * until it is made, so that "done" can give back every one */
    struct dsc$descriptor_a ed, pq, objs, sps, pe, part;
    one_rev_space sp;
    one_rev_obj ro;
    one_pkg_edit e;
    bspace bs;
    pend p;
    size_t i, k, ned = 0, npq = 0, nfill = 0, nsp = 0, nmeta, nspace;
    unsigned int st = ONE_S_OK;
    arr_view(&ed, (void *) 0, sizeof(one_node *), 0);
    arr_view(&pq, (void *) 0, sizeof(pend), 0);
    arr_view(&objs, (void *) 0, sizeof(one_rev_obj), 0);
    arr_view(&sps, (void *) 0, sizeof(one_rev_space), 0);
    arr_view(&pe, (void *) 0, sizeof(one_pkg_edit), 0);
    if (!doc || !out) return ONE_E_BADARG;
    nmeta = arr_count(&doc->metas);
    nspace = arr_count(&doc->spaces);
    dsc64_init(out);
    if (!doc->src.dsc64$pq_pointer || !doc->src.dsc64$q_length) {
        ONE_WHY(why, "no source image");
        return ONE_E_BADARG;
    }
    for (i = 0; i < doc->npage; i++) gather_edits(one_doc_page(doc, i), (const struct dsc$descriptor_a *) 0, &ned);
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
    if (!$VMS_STATUS_SUCCESS(arr_get1(&ed, sizeof(one_node *), ned, doc->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&pq, sizeof(pend), ned + nmeta, doc->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&objs, sizeof(one_rev_obj), ned + nmeta, doc->zone)) ||
        /* at most one entry per space that exists; fewer if some have no edits */
        !$VMS_STATUS_SUCCESS(arr_get1(&sps, sizeof(one_rev_space), nspace ? nspace : 1, doc->zone))) {
        st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done;
    }
    k = 0;
    for (i = 0; i < doc->npage; i++) gather_edits(one_doc_page(doc, i), &ed, &k);
    /* the edit calls only record what can be saved; check again all the same,
     * since the fields are public and a caller may have set them by hand */
    for (k = 0; k < ned; k++) {
        const one_node *n = (const one_node *) arr_ptr(&ed, k);
        if (!node_rewritable(n) || n->src_space > nspace ||
            ((n->edits & ONE_EDIT_TEXT) && (!n->src_text_off || !n->edit_text.dsc64$pq_pointer)) ||
            ((n->edits & ONE_EDIT_RUNS) && (!n->src_ridx_off || !n->edit_runs.dsc64$pq_pointer)) ||
            ((n->edits & ONE_EDIT_X) && !n->src_pos_x) || ((n->edits & ONE_EDIT_Y) && !n->src_pos_y) ||
            ((n->edits & ONE_EDIT_W) && !n->src_pos_w) || ((n->edits & ONE_EDIT_H) && !n->src_pos_h)) {
            st = ONE_E_UNSUPPORTED;
            ONE_WHY(why, "an edit adds a property or changes an object that cannot be rewritten");
            goto done;
        }
    }

    /* the new property set of every edited node */
    for (k = 0; k < ned; k++) {
        const one_node *n = (const one_node *) arr_ptr(&ed, k);
        int text = (n->edits & ONE_EDIT_TEXT) != 0;
        struct dsc64$descriptor ps;
        if (!rewrite_pset(doc, &s, n->src_pset, text ? n->src_text_off : 0, n->src_text_len,
                          &n->edit_text, n, !doc->info.packaged, &ps, &st, why))
            goto done;
        mem_fill(&p, 0, sizeof p);
        blk_init(&p.blk, pend_BID, sizeof p);
        p.space    = n->src_space;
        mem_move(p.key.guid, n->oid_guid, sizeof p.key.guid);
        p.key.n    = n->oid_n;
        p.group    = n->src_group;
        p.decl_off = n->src_decl_off;
        p.old      = n->src_pset;
        p.pset     = ps;
        arr_put(&pq, npq++, &p, sizeof p);
    }
    /* and, where a page's title run was edited, its cached titles */
    for (i = 0; i < doc->npage; i++) {
        const one_node *run = title_run(one_doc_page(doc, i));
        if (run && (run->edits & ONE_EDIT_TEXT)) {
            st = queue_title_metas(doc, &s, run, &pq, &npq, why);
            if (st != ONE_S_OK) goto done;
        }
    }
    if (doc->info.packaged) {
        /* the packaging writer: each queued object by its space's identity
         * and its own, with the set it had and the set it gets */
        if (!$VMS_STATUS_SUCCESS(arr_get1(&pe, sizeof(one_pkg_edit), npq, doc->zone))) {
            st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done;
        }
        for (k = 0; k < npq; k++) {
            arr_get(&p, sizeof p, &pq, k);
            /* every queued object's space was read with its identity (a
             * packaged section's spaces all have one): one without is this
             * code's error (README, coding standard 20) */
            PROGRAM_ERROR_IF(!p.space || p.space > nspace, "an edited object's space is not one of the document's");
            arr_get(&bs, sizeof bs, &doc->spaces, p.space - 1u);
            PROGRAM_ERROR_IF(!bs.has_osid, "an edited object's space has no identity");
            mem_fill(&e, 0, sizeof e);
            blk_init(&e.blk, one_pkg_edit_BID, sizeof e);
            mem_move(e.osid.guid, bs.osid.guid, sizeof e.osid.guid);
            e.osid.n = bs.osid.n;
            mem_move(e.key.guid, p.key.guid, sizeof e.key.guid);
            e.key.n = p.key.n;
            e.pset_old = p.old;
            /* a view: pq keeps the string and frees it at "done" */
            dsc64_part(&e.pset, &p.pset, 0, p.pset.dsc64$q_length);
            arr_put(&pe, k, &e, sizeof e);
        }
        /* a section read from a cobalt answer has no file to write back: it
         * is saved as OneNote Online saves one, by a Put Changes of only the
         * new parts (onepkg.h, "saving through cobalt"), and out is that
         * request; a packaged file gets its new image */
        st = doc->info.cobalt ? one_pkg_put_changes(doc->zone, &doc->src, &pe, rnd, out, why)
                              : one_pkg_append(doc->zone, &doc->src, &pe, rnd, out, why);
    } else {
        /* One revision per object space that has something queued. The objects
         * of a space are laid out next to each other in objs, so each space's
         * entry for the writer is a part of that one array (arr_head of the
         * rest). */
        for (i = 1; i <= nspace; i++) {
            size_t first = nfill;
            arr_get(&bs, sizeof bs, &doc->spaces, i - 1u);
            for (k = 0; k < npq; k++) {
                arr_get(&p, sizeof p, &pq, k);
                if (p.space == i) {
                    mem_fill(&ro, 0, sizeof ro);
                    blk_init(&ro.blk, one_rev_obj_BID, sizeof ro);
                    ro.decl_off = p.decl_off;
                    ro.group    = p.group;
                    /* the writer reads the set through a view; pq keeps the
                     * string and frees it at "done" */
                    dsc64_part(&ro.pset, &p.pset, 0, p.pset.dsc64$q_length);
                    arr_put(&objs, nfill++, &ro, sizeof ro);
                }
            }
            /* a space with nothing queued gets no revision */
            if (nfill != first) {
                mem_fill(&sp, 0, sizeof sp);
                sp.revlist = bs.revlist;
                mem_move(sp.rid_cur, bs.rid, sizeof sp.rid_cur);
                mem_move(sp.roots, bs.roots, sizeof sp.roots);
                sp.nroots  = bs.nroots;
                /* this space's objects: the entries first .. nfill - 1 */
                arr_head(&part, &objs, nfill);
                arr_tail(&sp.objs, &part, first);
                arr_put(&sps, nsp++, &sp, sizeof sp);
            }
        }
        arr_head(&part, &sps, nsp);
        st = one_rev_append(doc->zone, &s, &part, rnd, out, why);
    }
done:
    /* the new property sets were copied into the image (or never used) */
    for (k = 0; k < npq; k++) {
        arr_get(&p, sizeof p, &pq, k);
        dsc64_free1(&p.pset, doc->zone);
    }
    arr_free1(&ed, doc->zone);
    arr_free1(&pq, doc->zone);
    arr_free1(&objs, doc->zone);
    arr_free1(&sps, doc->zone);
    arr_free1(&pe, doc->zone);
    return st;
}
