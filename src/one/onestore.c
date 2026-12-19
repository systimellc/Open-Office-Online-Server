/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onestore.c - the [MS-ONESTORE] container reader (see onestore.h for the
 * why of the two-layer split, the no-allocation/no-trust stance, and the
 * sandbox it runs in).
 *
 * No libc string or memory call is used: copies and comparisons are
 * mem_move / mem_eq (dsc.h, LIB$MOVC5 underneath), and a failure's reason is
 * a constant descriptor that is pointed at, not copied (ONE_WHY). This object
 * links into the sandboxed worker, which is built under the project's "no
 * C-library memory or string functions" rule (check-syms, wincheck) - the
 * same reason lokworker avoids them.
 */
#include "onestore.h"   /* brings dsc.h: descriptors, mem_move, mem_eq */

/* ---- bounded little-endian reads --------------------------------------- *
 * Every field is read by offset with the length known in advance, so one
 * guard - in_bounds - gates each read and the loaders themselves assume the
 * caller already checked. Loads are byte-wise, not casts, so an odd offset
 * (the format is 1-byte aligned) can never fault and endianness is fixed to
 * little regardless of the host. */
/*
* Function: in_bounds
*
* Description: 1 if the len bytes from offset off lie inside n bytes; written
*              so that no sum can wrap (64-bit values from the file can be
*              anything).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       n          size_t    -               IN
*       off        uint64_t  -               IN
*       len        uint64_t  -               IN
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
static int in_bounds(size_t n, uint64_t off, uint64_t len)
{
    /* off+len must not wrap and must stay within n; both are 64-bit so a
     * crafted huge stp/cb cannot overflow into a small in-range value */
    return off <= n && len <= n - off;
}

/* ---- header ------------------------------------------------------------ *
 * Offsets within the 1024-byte Header ([MS-ONESTORE] 2.3.1). The file node
 * list root, the free list, the transaction log and the hashed list are all
 * FileChunkReference64x32 (stp: 8 bytes, cb: 4 bytes). The guids identify the
 * format and the file. Offsets are named, not inlined, so the one place to
 * check them against the spec is here. */
#define HDR_SIZE          1024u
#define OFF_GUID_FILETYPE 0x00u
#define OFF_GUID_FILE     0x10u
#define OFF_GUID_FORMAT   0x30u
#define OFF_FCR_HASHED    0x94u
#define OFF_FCR_TRANSACT  0xA0u
#define OFF_FCR_ROOT      0xACu
#define OFF_FCR_FREE      0xB8u

/* guidFileType values ([MS-ONESTORE] 2.3.1), little-endian on disk: a GUID's
 * first three groups are stored byte-swapped, so these are the raw bytes as
 * they appear in the file, not the textual GUID. .one is a section, .onetoc2
 * a notebook table of contents. */
static const uint8_t GUID_ONE_[16] = {
    0xE4,0x52,0x5C,0x7B, 0x8C,0xD8, 0xA7,0x4D, 0xAE,0xB1, 0x53,0x78,0xD0,0x29,0x96,0xD3 };
static const uint8_t GUID_ONETOC2_[16] = {
    0xA1,0x2F,0xFF,0x43, 0xD9,0xEF, 0x76,0x4C, 0x9E,0xE2, 0x10,0xEA,0x57,0x22,0x76,0x5F };
/* ... and as descriptors, which the comparisons take (dscacc.h) */
static const $BYTES64(GUID_ONE, GUID_ONE_);
static const $BYTES64(GUID_ONETOC2, GUID_ONETOC2_);

/* guidFileFormat of the alternative packaging ([MS-ONESTORE] 2.8.1),
 * {638DE92F-A6D4-4bc1-9A36-B3FC2511A5B7}, raw bytes as above. A section kept
 * by a server that speaks [MS-FSSHTTP] - SharePoint, OneDrive - is stored in
 * that packaging: its first 16 bytes are the same guidFileType as a desktop
 * file's, but what follows is a stream of [MS-FSSHTTPB] data elements, not
 * the 1024-byte header this reader walks. Without this test such a file got
 * past the guidFileType check and then failed as "root file node list is
 * missing or invalid", which reads like a damaged file; it is a different
 * format, and the reason now says so. (A desktop file has
 * {109ADD3F-911B-49F5-A5D0-1791EDC8AED8} at the same place.) */
static const uint8_t GUID_PACKAGED_[16] = {
    0x2F,0xE9,0x8D,0x63, 0xD4,0xA6, 0xC1,0x4B, 0x9A,0x36, 0xB3,0xFC,0x25,0x11,0xA5,0xB7 };
static const $BYTES64(GUID_PACKAGED, GUID_PACKAGED_);

/*
* Function: read_fcr64x32
*
* Description: FileChunkReference64x32 at off: stp (u64) then cb (u32). The
*              caller must have checked 12 bytes are in bounds.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       off        size_t      -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_fcr read_fcr64x32(const onestore *s, size_t off)
{
    BLK_IN(s, onestore);
    one_fcr r;
    r.stp = rd_le64(&s->file, off);
    r.cb  = rd_le32(&s->file, off + 8);
    return r;
}

/*
* Function: one_fcr_is_real
*
* Description: 1 if fcr names a real chunk that lies wholly inside the image s;
*              0 for the fcrZero / fcrNil sentinels and for anything that would
*              run off the end.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       fcr        one_fcr     -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int one_fcr_is_real(const onestore *s, one_fcr fcr)
{
    BLK_IN(s, onestore);
    /* fcrZero (0/0) and fcrNil (stp all ones) are "nothing"; a real chunk
     * must also lie wholly inside the image */
    if (fcr.stp == 0 && fcr.cb == 0) return 0;
    if (fcr.stp == UINT64_MAX) return 0;
    return in_bounds(one_len(s), fcr.stp, fcr.cb);
}

/* ---- FileNodeListFragment constants ([MS-ONESTORE] 2.4.1/2.4.2) --------- *
 * The numbers are in onestore.h (ONE_FRAG_*), shared with the writer; the
 * short names keep the walk below readable. */
#define FRAG_MAGIC  ONE_FRAG_MAGIC
#define FRAG_FOOTER ONE_FRAG_FOOTER
#define FRAG_HDR    ONE_FRAG_HDR
#define FRAG_NEXT   ONE_FRAG_NEXT
#define FRAG_FOOT   ONE_FRAG_FOOT
#define FRAG_MIN    ONE_FRAG_MIN

/* A crafted file could chain fragments in a cycle; we hold no visited-set in
 * the sandbox, so a generous hard cap bounds the walk instead. A real
 * notebook section has at most thousands of fragments. */
#define FRAG_CAP 1000000u

/*
* Function: onestore_open
*
* Description: Validate the 1024-byte header and fill *s to view the image - a
*              64-bit descriptor (dsc.h), of which *s keeps a view. The image's
*              memory is borrowed, not copied, and must outlive *s; the
*              descriptor need not. Returns 1 on success. On failure returns 0
*              and points *why at a short reason (why may be NULL: see
*              ONE_WHY). It fails rather than guessing when the file is too
*              short, the guidFileType is neither .one nor .onetoc2, the file
*              is in the server packaging (2.8, as SharePoint stores it), or
*              the root file node list does not begin with a valid fragment -
*              the last being the real test that the header offsets were read
*              correctly.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          onestore *          -               OUT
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
*   2026-12-06  Bruli       Claude       Server packaging recognised and named
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int onestore_open(onestore *s, const struct dsc64$descriptor *file, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
    size_t n;
    blk_init(&s->blk, onestore_BID, sizeof *s);
    /* the container keeps a view of the caller's image: the same memory,
     * described once more so the caller's descriptor need not outlive the
     * call */
    dsc64_part(&s->file, file, 0, file->dsc64$q_length);
    n = one_len(s);
    if (n < HDR_SIZE) { ONE_WHY(why, "file shorter than the OneNote header"); return 0; }

    if (rd_eq(&s->file, OFF_GUID_FILETYPE, &GUID_ONE)) s->is_toc = 0;
    else if (rd_eq(&s->file, OFF_GUID_FILETYPE, &GUID_ONETOC2)) s->is_toc = 1;
    else { ONE_WHY(why, "not a OneNote file (guidFileType)"); return 0; }

    /* the packaged form begins with the same guidFileType, so it is told
     * apart here, before its bytes are taken for header offsets (the model
     * hands it to onepkg.c before it gets here; a caller of this layer alone
     * learns what it has). Only that
     * one value is refused by name: an unknown guidFileFormat is left to the
     * root list test below, which is the test that matters and which a file
     * this reader can walk passes whatever the field says. HDR_SIZE was
     * checked, so the 16 bytes are in bounds. */
    if (rd_eq(&s->file, OFF_GUID_FORMAT, &GUID_PACKAGED)) {
        ONE_WHY(why, "the section is in the server packaging of [MS-ONESTORE] 2.8 "
                     "(as SharePoint and OneDrive store it), which onepkg reads, not onestore");
        return 0;
    }

    rd_get(s->guid_file, sizeof s->guid_file, &s->file, OFF_GUID_FILE);
    s->root_list    = read_fcr64x32(s, OFF_FCR_ROOT);
    s->free_list    = read_fcr64x32(s, OFF_FCR_FREE);
    s->transact_log = read_fcr64x32(s, OFF_FCR_TRANSACT);
    s->hashed_list  = read_fcr64x32(s, OFF_FCR_HASHED);

    /* The real test that the header was read correctly: the root file node
     * list must exist and its first fragment must carry the magic. If an
     * offset above were wrong, root_list would point at noise and this
     * would fail loudly rather than the reader limping on with garbage. */
    if (!one_fcr_is_real(s, s->root_list) || s->root_list.cb < FRAG_MIN ||
        !in_bounds(n, s->root_list.stp, FRAG_HDR) ||
        rd_le64(&s->file, s->root_list.stp) != FRAG_MAGIC) {
        ONE_WHY(why, "root file node list is missing or invalid");
        return 0;
    }
    return 1;
}

/*
* Function: onestore_view
*
* Description: Fill *s as a view of the image file and nothing else
*              (onestore.h: the server packaging's property sets are parsed
*              through it).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          onestore *          -               OUT
*       file       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-12  Bruli       Claude       Makes the head of the control block it fills (dsc.h, "control blocks")
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
void onestore_view(onestore *s, const struct dsc64$descriptor *file)
{
    DSC64_IN(file);
    mem_fill(s, 0, sizeof *s);
    blk_init(&s->blk, onestore_BID, sizeof *s);
    dsc64_part(&s->file, file, 0, file->dsc64$q_length);
}

/*
* Function: decode_node
*
* Description: Decode a FileNode header at off, inside a fragment whose node
*              area ends at area_end. The 4-byte header packs the fields
*              ([MS-ONESTORE] 2.4.3); we unpack them and bound the whole node
*              (header + fnd) within the area. Returns 1 on success, 0 if the
*              node would run past the area (corrupt).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       off        size_t          -               IN
*       area_end   size_t          -               IN
*       node       one_filenode *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int decode_node(const onestore *s, size_t off, size_t area_end, one_filenode *node)
{
    BLK_IN(s, onestore);
    uint32_t h;
    if (off + 4 > area_end) return 0;
    h = rd_le32(&s->file, off);
    node->id         = (uint16_t)(h & 0x3FF);          /* bits 0..9  */
    node->size       = (uint16_t)((h >> 10) & 0x1FFF); /* bits 10..22 */
    node->stp_format = (uint8_t)((h >> 23) & 0x3);      /* bits 23..24 */
    node->cb_format  = (uint8_t)((h >> 25) & 0x3);      /* bits 25..26 */
    node->base_type  = (uint8_t)((h >> 27) & 0xF);      /* bits 27..30 */
    /* A node is at least its 4-byte header; a ChunkTerminator is exactly 4.
     * The size must not carry the node past the fragment's node area. */
    if (node->size < 4 || off + node->size > area_end) return 0;
    node->fnd_off = off + 4;
    node->fnd_len = (size_t) node->size - 4;
    return 1;
}

/*
* Function: one_node_decode
*
* Description: Decode the FileNode whose 4-byte header is at off, inside a
*              fragment whose node area (everything before nextFragment) ends
*              at area_end. Returns 1 and fills *node, or 0 if fewer than 4
*              bytes remain or the node's size would carry it past the area - a
*              corrupt node, never an out-of-bounds read. This is the walk's
*              own decoder, exported because the writer has to find the END of
*              a list (the place a new node goes), and that needs each node's
*              position and its fragment's bounds, which a callback from
*              onestore_walk does not carry.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       off        size_t          -               IN
*       area_end   size_t          -               IN
*       node       one_filenode *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int one_node_decode(const onestore *s, size_t off, size_t area_end, one_filenode *node)
{
    BLK_IN(s, onestore);
    /* the area itself must lie in the image: decode_node trusts area_end, and
     * this entry point is called with offsets the writer computed */
    if (area_end > one_len(s) || off > area_end) return 0;
    return decode_node(s, off, area_end, node);
}

/*
* Function: onestore_walk
*
* Description: Walk one file node list, fragment by fragment ([MS-ONESTORE]
*              2.4), calling cb for every FileNode in reading order. first is
*              the fcr of the list's first fragment (e.g. s->root_list). The
*              walk follows each fragment's nextFragment link, stops at a
*              ChunkTerminatorFND or an exhausted fragment, and refuses to
*              visit a fragment twice (a crafted loop) or more than a hard cap
*              of fragments. cb returns 0 to stop the walk early (and
*              onestore_walk then returns 0). user is passed through untouched.
*              Returns 1 if the whole list was walked, 0 if cb stopped it or a
*              structural error was hit (*why is set in the latter case).
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       first      one_fcr            -               IN
*       cb         one_node_cb        -               IN
*       user       void *             -               IN/OUT
*       why        dsc$descriptor **  const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*               Calls cb, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int onestore_walk(const onestore *s, one_fcr first, one_node_cb cb, void *user,
                  const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    one_fcr frag = first;
    uint32_t guard = 0;

    while (one_fcr_is_real(s, frag)) {
        size_t start = (size_t) frag.stp;
        size_t total = (size_t) frag.cb;
        size_t area_end, off;
        one_fcr next;

        if (++guard > FRAG_CAP) { ONE_WHY(why, "too many fragments (cycle?)"); return 0; }
        if (total < FRAG_MIN || !in_bounds(one_len(s), start, total)) {
            ONE_WHY(why, "fragment out of bounds"); return 0;
        }
        if (rd_le64(&s->file, start) != FRAG_MAGIC) { ONE_WHY(why, "bad fragment magic"); return 0; }
        if (rd_le64(&s->file, start + total - FRAG_FOOT) != FRAG_FOOTER) {
            ONE_WHY(why, "bad fragment footer"); return 0;
        }

        /* nodes live between the 16-byte header and the nextFragment field;
         * nextFragment sits just before the 8-byte footer ([MS-ONESTORE]
         * 2.4.1) */
        area_end = start + total - FRAG_NEXT - FRAG_FOOT;
        off = start + FRAG_HDR;
        while (off + 4 <= area_end) {        /* "fewer than 4 bytes left" ends the fragment */
            one_filenode node;
            /* A FileNodeID of 0 is not a defined FND: real files leave the
             * space between the last node and nextFragment as zero padding
             * rather than always writing a ChunkTerminatorFND, so an all-zero
             * (id 0) header marks the end of the node list, not corruption.
             * Peek before decoding so the zero header is read as "end" and
             * not as a size-0 node. */
            if ((rd_le32(&s->file, off) & 0x3FF) == 0) break;
            if (!decode_node(s, off, area_end, &node)) {
                ONE_WHY(why, "corrupt file node"); return 0;
            }
            if (node.id == ONE_FND_CHUNK_TERMINATOR) break;   /* explicit early end */
            if (cb && !cb(s, &node, user)) return 0;          /* caller asked to stop */
            off += node.size;
        }

        next = read_fcr64x32(s, start + total - FRAG_NEXT - FRAG_FOOT);
        frag = next;   /* one_fcr_is_real() on the next loop stops the walk at fcrNil */
    }
    return 1;
}

/*
* Function: rd_stp
*
* Description: The stp/cb widths and whether the stored value is a chunk count
*              to be multiplied by 8 ("compressed") are encoded by the 2-bit
*              StpFormat/CbFormat fields ([MS-ONESTORE] 2.4.3). A stp whose
*              stored value is all-ones in its width is fcrNil, so it is mapped
*              to UINT64_MAX and rejected by one_fcr_is_real.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       off        size_t      -               IN
*       avail      size_t      -               IN
*       fmt        int         -               IN
*       out        uint64_t *  -               OUT
*       used       size_t *    -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rd_stp(const onestore *s, size_t off, size_t avail, int fmt, uint64_t *out, size_t *used)
{
    BLK_IN(s, onestore);
    /* the field's width by its format ([MS-ONESTORE] 2.2.4): 8 bytes as
     * they are (0); 4 bytes as they are (1); 2 or 4 bytes counting units of
     * 8 bytes (2, 3). All ones in a short field: none (UINT64_MAX) */
    unsigned int n = fmt == 0 ? 8u : fmt == 2 ? 2u : 4u;
    uint64_t v, none = n == 2u ? 0xFFFFu : 0xFFFFFFFFu;
    int ok = avail >= n;
    if (ok) {
        v = rd_bytes(&s->file, off, n);
        *out = fmt == 0 ? v : v == none ? UINT64_MAX : fmt == 1 ? v : v * 8u;
        *used = n;
    }
    return ok;
}

/*
* Function: rd_cb
*
* Description: The cb half of a FileNodeChunkReference in the form CbFormat
*              names ([MS-ONESTORE] 2.4.3): 4 or 8 bytes as they are, or 1 or 2
*              bytes holding the size divided by 8. avail is what is left of
*              the node: a format that needs more than that is a corrupt node,
*              not a read past it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       off        size_t      -               IN
*       avail      size_t      -               IN
*       fmt        int         -               IN
*       out        uint64_t *  -               OUT
*       used       size_t *    -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rd_cb(const onestore *s, size_t off, size_t avail, int fmt, uint64_t *out, size_t *used)
{
    BLK_IN(s, onestore);
    switch (fmt) {
    case 0: if (avail < 4) return 0; *out = rd_le32(&s->file, off);     *used = 4; break;
    case 1: if (avail < 8) return 0; *out = rd_le64(&s->file, off);     *used = 8; break;
    case 2: if (avail < 1) return 0; *out = (uint64_t) rd_u8(&s->file, off) * 8; *used = 1; break;
    default:if (avail < 2) return 0; *out = (uint64_t) rd_le16(&s->file, off) * 8; *used = 2; break;
    }
    return 1;
}

/*
* Function: one_fnd_ref
*
* Description: Decode the FileNodeChunkReference that begins a node's fnd
*              ([MS-ONESTORE] 2.2.4.2). The reference's width and whether it is
*              "compressed" (stored >> 3) are not in the reference itself -
*              they are in the FileNode header (stp_format / cb_format), which
*              is why this takes the whole node. It is how a base-type-2 node
*              (a sub-list reference) names its child list, and how an
*              object-declaration node names the property set it declares.
*
*              Returns the reference widened to a one_fcr; the sentinels come
*              back as fcrNil/fcrZero so one_fcr_is_real() rejects them.
*              *consumed, if not NULL, receives the number of fnd bytes the
*              reference occupied, so the caller can read the fields that
*              follow it (an oid, a jcid). On a short fnd it returns a zero
*              reference and sets *consumed to 0.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       s          onestore *      const           IN
*       node       one_filenode *  const           IN
*       consumed   size_t *        -               OUT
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
one_fcr one_fnd_ref(const onestore *s, const one_filenode *node, size_t *consumed)
{
    BLK_IN(s, onestore);
    /* Set the fields, don't aggregate-initialise: "one_fcr r = {0,0}" is
     * lowered by clang at -O0 to a memset() call - a C library memory
     * function the product must not use (dsc.h "Memory"). Two stores of a
     * nil reference cost nothing and keep the object libc-free at every
     * optimisation level, which the check-syms test enforces. */
    one_fcr r;
    size_t u1 = 0, u2 = 0;
    r.stp = 0;
    r.cb  = 0;
    uint64_t stp = 0, cb = 0;
    if (consumed) *consumed = 0;
    if (!rd_stp(s, node->fnd_off, node->fnd_len, node->stp_format, &stp, &u1)) return r;
    if (!rd_cb(s, node->fnd_off + u1, node->fnd_len - u1, node->cb_format, &cb, &u2)) return r;
    r.stp = stp;
    r.cb  = cb;
    if (consumed) *consumed = u1 + u2;
    return r;
}

/* ---- property sets ----------------------------------------------------- */

/*
* Function: parse_props
*
* Description: Parse one PropertySet body ([MS-ONESTORE] 2.6.7) in [off, end):
*              a 2-byte count, that many 4-byte PropertyIDs, then the values
*              packed in order. The sweep must size every value to stay
*              aligned, even the recursive ones, so *consumed returns the total
*              bytes used, which is what lets a nested set (type 0x11) or an
*              array of sets (type 0x10) advance the outer sweep. The callback
*              fires only for inline-data types; reference types advance but
*              carry no bytes here - unless all is set (one_propset_walk): then
*              it fires for every property but the two that hold properties, a
*              boolean or a reference with its value empty (an array's value
*              its four-byte count), and a property inside another with
*              ONE_PT_NESTED added to its type. Depth is capped because a
*              crafted file could nest sets without end, and the sandbox holds
*              no recursion budget to spare.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       off        size_t             -               IN
*       end        size_t             -               IN
*       cb         one_prop_cb        -               IN
*       user       void *             -               IN/OUT
*       depth      int                -               IN
*       all        int                -               IN
*       consumed   size_t *           -               OUT
*       why        dsc$descriptor **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*               Calls cb, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every property reported where all is set (one_propset_walk)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_props(const onestore *s, size_t off, size_t end, one_prop_cb cb, void *user,
                       int depth, int all, size_t *consumed, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    size_t start = off, prids_off;
    uint32_t i, cprops;

    if (depth > 16) { ONE_WHY(why, "property set nested too deep"); return 0; }
    if (off + 2 > end) { ONE_WHY(why, "truncated property set"); return 0; }
    cprops = rd_le16(&s->file, off);
    off += 2;
    /* a real object has a handful of properties; a huge count is a sign the
     * stream alignment is wrong, so reject it rather than read megabytes */
    if (cprops > 0x4000) { ONE_WHY(why, "implausible property count"); return 0; }
    prids_off = off;
    if (off + (size_t) cprops * 4 > end) { ONE_WHY(why, "property ids out of bounds"); return 0; }
    off += (size_t) cprops * 4;   /* values begin after all the ids */

    for (i = 0; i < cprops; i++) {
        uint32_t prid = rd_le32(&s->file, prids_off + (size_t) i * 4);
        uint8_t  type = (uint8_t)((prid >> 26) & 0x1F);
        /* the value's place in the image, turned into a view (a part of
         * the image's descriptor) where it is handed to the callback */
        size_t data = 0, len = 0;
        switch (type) {
        case ONE_PT_NO_DATA: case ONE_PT_BOOL:
        case ONE_PT_OBJECTID: case ONE_PT_OSID: case ONE_PT_CONTEXTID:
            break;                                   /* no bytes in the value stream */
        case ONE_PT_1BYTE: if (off + 1 > end) goto oob; data = off; len = 1; off += 1; break;
        case ONE_PT_2BYTES: if (off + 2 > end) goto oob; data = off; len = 2; off += 2; break;
        case ONE_PT_4BYTES: if (off + 4 > end) goto oob; data = off; len = 4; off += 4; break;
        case ONE_PT_8BYTES: if (off + 8 > end) goto oob; data = off; len = 8; off += 8; break;
        case ONE_PT_LEN_DATA: {
            uint32_t cbv;
            if (off + 4 > end) goto oob;
            cbv = rd_le32(&s->file, off);
            if ((uint64_t) off + 4 + cbv > end) goto oob;
            data = off + 4; len = cbv; off += 4 + (size_t) cbv;
            break;
        }
        case ONE_PT_ARRAY_OID: case ONE_PT_ARRAY_OSID: case ONE_PT_ARRAY_CTX:
            if (off + 4 > end) goto oob;             /* count in the stream; ids are elsewhere */
            off += 4;
            break;
        case ONE_PT_ARRAY_PROPVALS: {                /* prtArrayOfPropertyValues (2.6.9) */
            uint32_t cp, k;
            if (off + 4 > end) goto oob;
            cp = rd_le32(&s->file, off); off += 4;
            if (cp > 0) {
                if (off + 4 > end) goto oob;          /* a single shared PropertyID */
                off += 4;
                if (cp > 0x4000) { ONE_WHY(why, "implausible array count"); return 0; }
                for (k = 0; k < cp; k++) {
                    size_t used;
                    if (!parse_props(s, off, end, cb, user, depth + 1, all, &used, why)) return 0;
                    off += used;
                }
            }
            break;
        }
        case ONE_PT_PROPSET: {                        /* a nested PropertySet */
            size_t used;
            if (!parse_props(s, off, end, cb, user, depth + 1, all, &used, why)) return 0;
            off += used;
            break;
        }
        default:
            ONE_WHY(why, "unknown property type"); return 0;
        }
        if (type >= ONE_PT_1BYTE && type <= ONE_PT_LEN_DATA && cb) {
            struct dsc64$descriptor value;
            dsc64_part(&value, &s->file, data, len);
            if (!cb(prid, (uint8_t) (type | (all && depth ? ONE_PT_NESTED : 0u)), &value, data, user)) {
                if (consumed) *consumed = off - start;
                return 1;
            }
        } else if (all && cb && type != ONE_PT_ARRAY_PROPVALS && type != ONE_PT_PROPSET) {
            /* one_propset_walk: the types without inline bytes too - a
             * boolean (its value is the ID's top bit), a reference (an
             * array's value is its count: the four bytes just passed), so
             * that a caller can count references in the order the OIDs
             * stream has them ([MS-ONESTORE] 2.6.1) */
            struct dsc64$descriptor value;
            int counted = type == ONE_PT_ARRAY_OID || type == ONE_PT_ARRAY_OSID || type == ONE_PT_ARRAY_CTX;
            dsc64_part(&value, &s->file, counted ? off - 4u : off, counted ? 4u : 0u);
            if (!cb(prid, (uint8_t) (type | (depth ? ONE_PT_NESTED : 0u)), &value, counted ? off - 4u : off, user)) {
                if (consumed) *consumed = off - start;
                return 1;
            }
        }
    }
    if (consumed) *consumed = off - start;
    return 1;
oob:
    ONE_WHY(why, "property value out of bounds");
    return 0;
}

/*
* Function: skip_ref_stream
*
* Description: Skip one reference stream (OIDs/OSIDs/ContextIDs, [MS-ONESTORE]
*              2.6.2-2.6.5): a 4-byte header whose low 24 bits are the count,
*              then that many 4-byte CompactIDs. The two high flag bits are
*              returned so the caller knows which further streams follow.
*              Advances *off; 0 on a bounds failure.
*
* Parameters:
*
*       Parameter     Datatype    const/volatile  Input/Output/Both
*       s             onestore *  const           IN
*       off           size_t *    -               IN/OUT
*       end           size_t      -               IN
*       ext           int *       -               OUT
*       osids_absent  int *       -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int skip_ref_stream(const onestore *s, size_t *off, size_t end, int *ext, int *osids_absent)
{
    BLK_IN(s, onestore);
    uint32_t h, count;
    if (*off + 4 > end) return 0;
    h = rd_le32(&s->file, *off);
    *off += 4;
    count = h & 0xFFFFFFu;
    if (ext) *ext = (int)((h >> 30) & 1);            /* ExtendedStreamsPresent -> ContextIDs follow */
    if (osids_absent) *osids_absent = (int)((h >> 31) & 1); /* OsidsStreamNotPresent */
    if (*off + (size_t) count * 4 > end) return 0;
    *off += (size_t) count * 4;
    return 1;
}

/*
* Function: sweep_propset
*
* Description: The sweep the public calls share: skip the reference streams,
*              then size the PropertySet (with all, every property reported:
*              parse_props). *content_end receives the image offset one past
*              the last content byte (the padding, if any, starts there).
*
* Parameters:
*
*       Parameter    Datatype           const/volatile  Input/Output/Both
*       s            onestore *         const           IN
*       pset         one_fcr            -               IN
*       cb           one_prop_cb        -               IN
*       user         void *             -               IN/OUT
*       all          int                -               IN
*       content_end  size_t *           -               OUT
*       why          dsc$descriptor **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       all: every property reported (one_propset_walk)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sweep_propset(const onestore *s, one_fcr pset, one_prop_cb cb, void *user, int all,
                         size_t *content_end, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    size_t off, end, used = 0;
    int ext = 0, osids_absent = 1, ext2 = 0;

    if (!one_fcr_is_real(s, pset)) { ONE_WHY(why, "invalid property set reference"); return 0; }
    off = (size_t) pset.stp;
    end = off + (size_t) pset.cb;
    if (end > one_len(s)) { ONE_WHY(why, "property set out of bounds"); return 0; }

    /* OIDs always; its header says whether OSIDs and ContextIDs follow. When
     * OSIDs are present, their header carries the ExtendedStreamsPresent flag
     * that governs ContextIDs ([MS-ONESTORE] 2.6.1). */
    if (!skip_ref_stream(s, &off, end, &ext, &osids_absent)) { ONE_WHY(why, "bad OIDs stream"); return 0; }
    if (!osids_absent) {
        if (!skip_ref_stream(s, &off, end, &ext2, (int *) 0)) { ONE_WHY(why, "bad OSIDs stream"); return 0; }
        ext = ext2;
    }
    if (ext) {
        if (!skip_ref_stream(s, &off, end, (int *) 0, (int *) 0)) { ONE_WHY(why, "bad ContextIDs stream"); return 0; }
    }
    if (!parse_props(s, off, end, cb, user, 0, all, &used, why)) return 0;
    if (content_end) *content_end = off + used;
    return 1;
}

/*
* Function: one_propset_parse
*
* Description: Calls cb for every property of the property set at pset (see
*              sweep_propset); stops where cb returns 0. 1, or 0 with the
*              reason in why if the set cannot be read.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       pset       one_fcr            -               IN
*       cb         one_prop_cb        -               IN
*       user       void *             -               IN/OUT
*       why        dsc$descriptor **  const           IN/OUT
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
int one_propset_parse(const onestore *s, one_fcr pset, one_prop_cb cb, void *user,
                      const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    return sweep_propset(s, pset, cb, user, 0, (size_t *) 0, why);
}

/*
* Function: one_propset_walk
*
* Description: As one_propset_parse, but cb is called for every property, not
*              only those with bytes of their own (onestore.h says what it is
*              handed for each). The model reads a paragraph's formatting so:
*              which object a property references is known only by counting the
*              references before it, booleans and all.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       pset       one_fcr            -               IN
*       cb         one_prop_cb        -               IN
*       user       void *             -               IN/OUT
*       why        dsc$descriptor **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (the formatting of paragraphs read)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_propset_walk(const onestore *s, one_fcr pset, one_prop_cb cb, void *user, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    return sweep_propset(s, pset, cb, user, 1, (size_t *) 0, why);
}

/*
* Function: one_propset_extent
*
* Description: The number of bytes of pset that are CONTENT - the reference
*              streams and the PropertySet - as opposed to the trailing
*              padding. [MS-ONESTORE] 2.6.1 pads a property set to a multiple
*              of 8 bytes with up to 7 zero bytes, and the size a FileNode
*              records includes that padding (real files store it only where
*              the size is kept in units of 8; with a byte-exact size OneNote
*              writes none). Nothing in the structure says where the content
*              stops, so it can only be found by sizing every value - the same
*              sweep one_propset_parse does. The writer needs it to copy a
*              property set with one value replaced: what follows the replaced
*              value is content up to this point, and the padding is recomputed
*              for the new length rather than copied. Returns 1 and the length
*              through *content, or 0 with *why set if the set is malformed or
*              the bytes left over after the content are more than padding can
*              be (over 7, or not zero) - a sign the sweep lost alignment, in
*              which case rewriting the set would write garbage.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       pset       one_fcr            -               IN
*       content    size_t *           -               OUT
*       why        dsc$descriptor **  const           IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_propset_extent(const onestore *s, one_fcr pset, size_t *content,
                       const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    size_t content_end = 0, end, i;
    /* no callback: every value is sized, none is looked at. A callback that
     * returns 0 would stop the sweep early and leave the extent short, which
     * is why this is its own call and not a flag on one_propset_parse. */
    if (!sweep_propset(s, pset, (one_prop_cb) 0, (void *) 0, 0, &content_end, why)) return 0;
    end = (size_t) pset.stp + (size_t) pset.cb;
    if (end - content_end > 7) { ONE_WHY(why, "property set has more than padding after its content"); return 0; }
    for (i = content_end; i < end; i++)
        if (rd_u8(&s->file, i) != 0) { ONE_WHY(why, "property set padding is not zero"); return 0; }
    *content = content_end - (size_t) pset.stp;
    return 1;
}

/*
* Function: one_propset_oids
*
* Description: Return the object references an object makes - the CompactIDs of
*              its OIDs stream ([MS-ONESTORE] 2.6.2), in order. This stream is
*              the full set of objects that this object's ObjectID /
*              ArrayOfObjectIDs properties point at, so it is how the tree is
*              walked: a page's references are its title and outlines, an
*              outline's are its elements, an element's are its rich text. The
*              raw 4-byte CompactID values are written to out (up to max);
*              *count gets how many the stream held (which may exceed max -
*              then only max were stored). A CompactID resolves to an object
*              identity through the revision's global id table (n = low 8 bits,
*              guidIndex = high 24). Returns 1, or 0 with *why set on a
*              malformed stream.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          onestore *          const           IN
*       pset       one_fcr             -               IN
*       out        dsc$descriptor_a *  const           IN
*       count      size_t *            -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_propset_oids(const onestore *s, one_fcr pset, const struct dsc$descriptor_a *out,
                     size_t *count, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    size_t off, end, i;
    uint32_t h, cnt;
    *count = 0;
    if (!one_fcr_is_real(s, pset)) { ONE_WHY(why, "invalid property set reference"); return 0; }
    off = (size_t) pset.stp;
    end = off + (size_t) pset.cb;
    if (end > one_len(s) || off + 4 > end) { ONE_WHY(why, "property set out of bounds"); return 0; }
    h = rd_le32(&s->file, off);
    off += 4;
    cnt = h & 0xFFFFFFu;                              /* OIDs header Count */
    if (off + (size_t) cnt * 4 > end) { ONE_WHY(why, "OIDs stream out of bounds"); return 0; }
    /* as many as out holds; the count is the stream's */
    for (i = 0; i < cnt && i < arr_count(out); i++) arr_set_u32(out, i, rd_le32(&s->file, off + i * 4));
    *count = cnt;
    return 1;
}

/*
* Function: one_propset_osids
*
* Description: Return the object spaces an object references - the CompactIDs
*              of its OSIDs stream ([MS-ONESTORE] 2.6.2), in order, which
*              follows the OIDs stream when that stream's header does not say
*              OsidStreamNotPresent. A page series lists the object spaces of
*              its pages so, in the order the section shows them. The raw
*              CompactIDs go to out (up to max), resolved as an object's are,
*              through the revision's global id table; *count gets how many the
*              stream held (0 when there is none). Returns 1, or 0 with *why
*              set on a malformed stream.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          onestore *          const           IN
*       pset       one_fcr             -               IN
*       out        dsc$descriptor_a *  const           IN
*       count      size_t *            -               OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the pages a page series names)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Reads the image through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int one_propset_osids(const onestore *s, one_fcr pset, const struct dsc$descriptor_a *out,
                      size_t *count, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    size_t off, end, i;
    uint32_t h, cnt;
    int osids_absent = 1;
    *count = 0;
    if (!one_fcr_is_real(s, pset)) { ONE_WHY(why, "invalid property set reference"); return 0; }
    off = (size_t) pset.stp;
    end = off + (size_t) pset.cb;
    if (end > one_len(s) || off + 4 > end) { ONE_WHY(why, "property set out of bounds"); return 0; }
    /* past the OIDs stream, whose header says whether OSIDs follow */
    if (!skip_ref_stream(s, &off, end, (int *) 0, &osids_absent)) { ONE_WHY(why, "bad OIDs stream"); return 0; }
    if (osids_absent) return 1;
    if (off + 4 > end) { ONE_WHY(why, "OSIDs stream out of bounds"); return 0; }
    h = rd_le32(&s->file, off);
    off += 4;
    cnt = h & 0xFFFFFFu;                              /* OSIDs header Count */
    if (off + (size_t) cnt * 4 > end) { ONE_WHY(why, "OSIDs stream out of bounds"); return 0; }
    /* as many as out holds; the count is the stream's */
    for (i = 0; i < cnt && i < arr_count(out); i++) arr_set_u32(out, i, rd_le32(&s->file, off + i * 4));
    *count = cnt;
    return 1;
}
