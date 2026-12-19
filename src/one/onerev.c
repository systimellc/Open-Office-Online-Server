/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onerev.c - the revision-store writer: append a new revision to a section
 * (see onerev.h for the append-only transaction model, why the new revision
 * is a dependent one, and what is and is not verified here).
 *
 * What one call writes, in the order it lands in the new image. For every
 * object space that changed:
 *
 *   1. the replacement property sets, one per changed object, at the end of
 *      the file;
 *   2. a new file node list holding ONE object group ([MS-ONESTORE] 2.1.13)
 *      per source group: ObjectGroupStart, a copy of the source group's
 *      global id table, a DataSignatureGroupDefinition, one declaration per
 *      changed object pointing at its new property set, ObjectGroupEnd;
 *   3. a revision manifest (2.1.9) appended to the space's EXISTING revision
 *      manifest list: RevisionManifestStart6 naming the current revision as
 *      its dependency, an ObjectGroupListReference + ObjectInfoDependency-
 *      Overrides pair per group, the root object references, and
 *      RevisionManifestEnd. It goes into the free space after the list's last
 *      committed node, or into a new fragment chained to the list when that
 *      space is too small.
 *
 * As each space is written its lists are entered in the transaction log (the
 * list that grew and the lists that are new, each with its node count). Once,
 * at the end, come the sentinel entry with the running CRC and the header
 * fields that commit the transaction.
 *
 * Why it runs twice. The size of the new image depends on what is copied
 * (global id tables of unknown length, whether a list needs a new fragment,
 * whether the log does), and the image is one block from the zone, which
 * cannot grow. So the same emission code runs first with no buffer - every
 * "put" only advances a position - which yields the exact length, and then
 * again into a block of that length. One body of code for both passes means
 * the two cannot disagree about a size; the second pass still bounds-checks
 * every store and the result is refused if the passes ended at different
 * lengths.
 *
 * No libc: copies and fills are LIB$MOVC5 (mem_move / mem_fill, inside
 * dsc64_put / dsc64_fill), memory is LIB$GET_VM in the caller's zone - the
 * new image a 64-bit string from dsc64_get1, the small tables from zalloc -
 * and the CRC is a byte loop. Buffers go between the functions here as
 * 64-bit descriptors (dsc.h), never as an address and a length. Every multi-byte
 * field is loaded and stored a byte at a time (ld_ / st_), never through a
 * cast to a wider pointer: the format is byte-aligned, so a field sits at any
 * offset, and an unaligned word access faults on some machines and costs a
 * split load on the rest. This object links into the sandboxed worker and is
 * covered by check-syms.
 */
#include "onerev.h"
#include "dsc.h"   /* mem_move, mem_fill, zalloc, zfree */
#include "wopiblk.h"   /* the server's control block ids */

/*
* Function: one_crc32_run
*
* Description: CRC-32, bitwise and reflected ([MS-ONESTORE] 2.1.2). The spec
*              gives the polynomial in its normal form 0x04C11DB7 and says the
*              register starts all- ones and is inverted at the end, with the
*              least-significant CRC bit being the coefficient of x^31 - that
*              bit order is the reflected form, so the reflected polynomial
*              0xEDB88320 and a right-shifting loop implement it directly. This
*              is the same CRC-32 as zlib and PNG; it was chosen by matching it
*              against the sentinel CRCs of real section files, where it
*              reproduces every one. A table would be faster but would need
*              runtime initialisation (a memset the no-libc rule forbids) or a
*              1 KiB constant; the data it runs over is a few kilobytes at
*              most, so the plain loop is used.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       reg        uint32_t            -               IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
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
uint32_t one_crc32_run(uint32_t reg, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    /* the data's bytes, each read through its descriptor (README, coding
     * standard 21) and folded into the register */
    size_t n = data->dsc64$pq_pointer ? (size_t) data->dsc64$q_length : 0;
    size_t i;
    int b;
    for (i = 0; i < n; i++) {
        reg ^= rd_u8(data, i);
        for (b = 0; b < 8; b++)
            reg = (reg & 1u) ? (reg >> 1) ^ 0xEDB88320u : (reg >> 1);
    }
    return reg;
}

/*
* Function: one_crc32
*
* Description: zlib/PNG CRC-32 (reflected, polynomial 0xEDB88320, initial and
*              final value 0xFFFFFFFF). This is the algorithm [MS-ONESTORE]
*              2.1.2 specifies for .one files, confirmed against real files in
*              two places: a transaction's sentinel carries this CRC taken over
*              every transaction-log entry from the first entry of the log up
*              to (not including) that sentinel, and an
*              ObjectInfoDependencyOverridesFND carries it over its group's
*              reference counts. One-shot over the bytes of data (a 64-bit
*              descriptor: the routine is also used over whole images by the
*              tests).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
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
uint32_t one_crc32(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    return ONE_CRC32_FINAL(one_crc32_run(ONE_CRC32_INIT, data));
}

/* ---- the transaction log, read ------------------------------------------ */

/* A TransactionLogFragment's size when this writer has to add one. Every log
 * fragment in the files examined is 0x968 bytes (299 entry slots, the 12-byte
 * nextFragment, and 4 bytes left over), so a new one is made the same. */
#define TXFRAG_CB   0x968u
/* the entry slots of a log fragment of cb bytes end here (relative to its
 * start); nextFragment follows. Rounded DOWN to whole entries: the 4 spare
 * bytes of a real fragment come after nextFragment, not before it. */
#define TX_SLOTS(cb) ((((size_t) (cb)) - 12u) / ONE_TX_ENTRY_SZ * ONE_TX_ENTRY_SZ)
/* a crafted log could chain its fragments in a ring; nothing here keeps a
 * visited set, so a hard cap bounds the walk (as FRAG_CAP does for lists) */
#define TXFRAG_CAP  100000u

typedef void (*tx_visit)(uint32_t src, uint32_t sw, void *user);

/*
* Function: tx_walk
*
* Description: Walk the committed entries of the log in order, across
*              fragments. visit (if not NULL) sees every entry that names a
*              list - never a sentinel, and never an entry past the last
*              committed transaction, because the walk stops at the
*              cTransactionsInLog-th sentinel and a transaction's entries all
*              precede its own sentinel.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       s          onestore *    const           IN
*       out        one_txinfo *  -               OUT
*       visit      tx_visit      -               IN
*       user       void *        -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid onestore.
*               Calls visit, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int tx_walk(const onestore *s, one_txinfo *out, tx_visit visit, void *user)
{
    BLK_IN(s, onestore);
    uint64_t stp;
    uint32_t cb, ctx, seen = 0, bad = 0, maxid = 0, nfrag = 0;
    uint32_t reg = ONE_CRC32_INIT;

    out->ok = 0;
    if (one_len(s) < 1024) return 0;
    ctx = rd_le32(&s->file, ONE_HDR_CTRANSACTIONS);
    /* "MUST NOT be zero" ([MS-ONESTORE] 2.3.1): a file is created by a
     * transaction, so a log with none is not a state a writer may continue */
    if (ctx == 0) return 0;
    stp = rd_le64(&s->file, ONE_HDR_FCR_TRANSACT);
    cb  = rd_le32(&s->file, ONE_HDR_FCR_TRANSACT + 8);

    for (;;) {
        size_t p, slots_end;
        if (++nfrag > TXFRAG_CAP) return 0;
        /* a real chunk inside the image, with room for one entry and the
         * nextFragment reference; the comparison is written so that a huge
         * stp or cb cannot wrap into range */
        if (stp == 0 || stp == UINT64_MAX || cb < 12u + ONE_TX_ENTRY_SZ ||
            stp > one_len(s) || cb > one_len(s) - stp) return 0;
        slots_end = (size_t) stp + TX_SLOTS(cb);
        for (p = (size_t) stp; p < slots_end && seen < ctx; p += ONE_TX_ENTRY_SZ) {
            uint32_t src = rd_le32(&s->file, p), sw = rd_le32(&s->file, p + 4);
            /* list ids start at 0x10 and the sentinel is 1, so a zero srcID is
             * the log's free space - reached before the header's count of
             * transactions was found: the header and the log disagree */
            if (src == 0) return 0;
            if (src == ONE_TX_SENTINEL) {
                /* the stored CRC covers every entry before this one, from the
                 * first entry of the log - earlier sentinels included (this is
                 * what real files hold; it is a running CRC, not one per
                 * transaction) */
                if (ONE_CRC32_FINAL(reg) != sw) bad++;
                seen++;
            } else {
                if (src > maxid) maxid = src;
                if (visit) visit(src, sw, user);
            }
            {
                /* the entry as a part of the image (clamped to it) */
                struct dsc64$descriptor entry;
                dsc64_part(&entry, &s->file, p, ONE_TX_ENTRY_SZ);
                reg = one_crc32_run(reg, &entry);
            }
        }
        if (seen == ctx) {
            out->frag_stp      = stp;
            out->frag_cb       = cb;
            out->entries_end   = p;          /* may equal slots_end: fragment full */
            out->region_end    = slots_end;
            out->ctransactions = ctx;
            out->crc_reg       = reg;
            out->crc_bad       = bad;
            out->max_list_id   = maxid;
            out->nfragments    = nfrag;
            out->ok            = 1;
            return 1;
        }
        /* every slot used and transactions still to come: the entries go on
         * in the next fragment (the 12 reference bytes are not entries and
         * are not part of the CRC) */
        stp = rd_le64(&s->file, slots_end);
        cb  = rd_le32(&s->file, slots_end + 8);
    }
}

/*
* Function: one_txlog_info
*
* Description: Walk the committed transactions of the log, across its
*              fragments, filling *out. Returns 1 on success (out->ok set), 0
*              if the log is absent, malformed or ends before
*              cTransactionsInLog sentinels were found. A CRC that does not
*              match is counted (crc_bad), not treated as failure: a .onetoc2
*              file uses a different algorithm ([MS-ONESTORE] 2.1.2), and the
*              caller decides.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       s          onestore *    const           IN
*       out        one_txinfo *  -               OUT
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
int one_txlog_info(const onestore *s, one_txinfo *out)
{
    BLK_IN(s, onestore);
    return tx_walk(s, out, (tx_visit) 0, (void *) 0);
}

typedef struct { uint32_t id, count; int found; } countq;

/*
* Function: count_visit
*
* Description: The callback of the transaction log walk that finds a list's
*              committed node count: an entry for the list q->id records its
*              count; a later entry overwrites an earlier one, so the last
*              committed count is kept.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       src        uint32_t  -               IN
*       sw         uint32_t  -               IN
*       user       void *    -               IN/OUT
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
static void count_visit(uint32_t src, uint32_t sw, void *user)
{
    countq *q = (countq *) user;
    /* keep overwriting: the LAST committed entry for a list is its count */
    if (src == q->id) { q->count = sw; q->found = 1; }
}

/*
* Function: one_txlog_count
*
* Description: The number of FileNodes the transaction log commits for the file
*              node list list_id: the switch of the last committed entry that
*              names it. This count leaves out ChunkTerminatorFND nodes (in
*              real files the count of a list that runs over two fragments is
*              its nodes without the terminator between them). Returns 1 and
*              the count, or 0 if the log is unusable or never names the list.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       list_id    uint32_t    -               IN
*       count      uint32_t *  -               OUT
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
int one_txlog_count(const onestore *s, uint32_t list_id, uint32_t *count)
{
    BLK_IN(s, onestore);
    one_txinfo tx;
    countq q;
    q.id = list_id; q.count = 0; q.found = 0;
    if (!tx_walk(s, &tx, count_visit, &q) || !q.found) return 0;
    *count = q.count;
    return 1;
}

/* ---- the image being built ---------------------------------------------- */

/* A new revision manifest list fragment, when the list's last one is full.
 * OneNote's own continuation fragments are 0x400 bytes; a manifest that does
 * not fit even that gets a fragment of its own size. */
#define MANFRAG_CB  0x400u
/* cap on the fragments of one list while looking for its end (onestore.c has
 * the same cap for the same reason: no visited set, a crafted ring) */
#define FRAG_CAP    1000000u

/* The output and the cursor state of one emission pass. In the sizing pass
 * (writing 0) there is no image yet: every put then only moves positions.
 * In the writing pass the image is a 64-bit string of exactly the size the
 * sizing pass measured (LIB$GET_VM_64 in the caller's zone), and every
 * store into it goes through dsc64_put, which checks the store against
 * that string's length. A failure is sticky - the
 * first one sets st and its message, later puts become no-ops - so the
 * emission code reads as straight-line stores without a check after each. */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    const onestore *s;
    struct dsc64$descriptor out; /* the new image, in the writing pass        */
    int         writing;        /* 0 while sizing                              */
    size_t      end;            /* length of the image so far                  */
    unsigned int st;            /* ONE_S_OK, or the first failure              */
    const struct dsc$descriptor **why;   /* where the first failure's reason goes */
    one_rand_fn rnd;
    /* the transaction log cursor */
    size_t      tx_at;          /* where the next entry goes                   */
    size_t      tx_slots_end;   /* end of the current fragment's entry slots   */
    uint32_t    tx_reg;         /* CRC register over every entry so far        */
    /* the next unused FileNodeListID */
    uint32_t    next_list_id;
} img;
#define img_BID BLK$K_IMG

/*
* Function: fail
*
* Description: Records the first failure of an emission: the status st and, for
*              the caller, the reason msg. A later failure does not replace the
*              first.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       m          img *             -               IN/OUT
*       st         unsigned int      -               IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fail(img *m, unsigned int st, const struct dsc$descriptor *msg)
{
    BLK_IN(m, img);
    DSC_IN(msg);
    if (m->st != ONE_S_OK) return;      /* keep the first reason */
    m->st = st;
    if (m->why) *m->why = msg;
}

/* fail() with the reason written at the place of the failure, as ONE_WHY
 * does for the functions that return directly (onestore.h) */
#define FAIL(m, st, text) \
    do { static const $DESCRIPTOR(fail_text_, text); fail((m), (st), &fail_text_); } while (0)

/*
* Function: put_dx
*
* Description: Store a string at *at and advance it. *at may be inside the old
*              image (a patch) or at its end (an append) - the image grows
*              whenever a put ends past its current length, so "append" is
*              nothing more than starting a cursor at m->end. In the writing
*              pass a store outside the string the sizing pass measured means
*              the two passes diverged: dsc64_put refuses it, and so does this,
*              rather than write past the image.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       at         size_t *            -               IN/OUT
*       src        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void put_dx(img *m, size_t *at, const struct dsc64$descriptor *src)
{
    BLK_IN(m, img);
    DSC64_IN(src);
    size_t n = src->dsc64$pq_pointer ? (size_t) src->dsc64$q_length : 0;
    if (m->st != ONE_S_OK) return;
    if (m->writing && !dsc64_put(&m->out, *at, src)) {
        FAIL(m, ONE_E_CORRUPT, "internal: write outside the sized image");
        return;
    }
    *at += n;
    if (*at > m->end) m->end = *at;
}

/*
* Function: put_src
*
* Description: The same for n bytes of the SOURCE image from offset off: a part
*              of the source's descriptor. dsc64_part clamps to the source, so
*              a piece that is not all there comes out shorter - which is
*              refused: the caller decoded a node or a declaration at that
*              place and it must lie inside the file.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       off        size_t    -               IN
*       n          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_src(img *m, size_t *at, size_t off, size_t n)
{
    BLK_IN(m, img);
    struct dsc64$descriptor v;
    dsc64_part(&v, &m->s->file, off, n);
    if (v.dsc64$q_length != n) {
        FAIL(m, ONE_E_CORRUPT, "a copied piece lies outside the source image");
        return;
    }
    put_dx(m, at, &v);
}

/*
* Function: put_zero
*
* Description: Stores n zero bytes at *at and moves *at past them (see put_dx);
*              in the writing pass the bytes must lie inside the sized image.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_zero(img *m, size_t *at, size_t n)
{
    BLK_IN(m, img);
    if (m->st != ONE_S_OK) return;
    if (m->writing) {
        /* the n bytes as a part of the image: shorter than n if they do not
         * all lie inside it, which is the same divergence as in put_dx */
        struct dsc64$descriptor v;
        dsc64_part(&v, &m->out, *at, n);
        if (v.dsc64$q_length != n) { FAIL(m, ONE_E_CORRUPT, "internal: write outside the sized image"); return; }
        dsc64_fill(&v, 0);
    }
    *at += n;
    if (*at > m->end) m->end = *at;
}

/*
* Function: put_le
*
* Description: The n low bytes (1 to 8) of v, little-endian, appended at *at:
*              built in eight bytes of the stack through their descriptor (wr_
*              of dscacc.h) and handed to put_dx as the part n long.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          img *         -               IN/OUT
*       at         size_t *      -               IN/OUT
*       v          uint64_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void put_le(img *m, size_t *at, uint64_t v, unsigned int n)
{
    BLK_IN(m, img);
    uint8_t b_[8];
    struct dsc64$descriptor b, part;
    dsc64_view(&b, b_, sizeof b_);
    wr_bytes(&b, 0, v, n);
    dsc64_part(&part, &b, 0, n);
    put_dx(m, at, &part);
}

/*
* Function: put_u8
*
* Description: Stores v as one byte at *at and moves *at past it (put).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_u8(img *m, size_t *at, uint32_t v)
{
    BLK_IN(m, img);
    put_le(m, at, v, 1u);
}
/*
* Function: put_u16
*
* Description: Stores v as two bytes, little-endian, at *at and moves *at past
*              them (put).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_u16(img *m, size_t *at, uint32_t v)
{
    BLK_IN(m, img);
    put_le(m, at, v, 2u);
}
/*
* Function: put_u32
*
* Description: Stores v as four bytes, little-endian, at *at and moves *at past
*              them (put).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_u32(img *m, size_t *at, uint32_t v)
{
    BLK_IN(m, img);
    put_le(m, at, v, 4u);
}
/*
* Function: put_u64
*
* Description: Stores v as eight bytes, little-endian, at *at and moves *at
*              past them (put).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       v          uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_u64(img *m, size_t *at, uint64_t v)
{
    BLK_IN(m, img);
    put_le(m, at, v, 8u);
}

/*
* Function: fresh_guid
*
* Description: A fresh ExtendedGUID {random GUID, n = 1} ([MS-ONESTORE] 2.2.1)
*              for a revision, an object group or a data signature. Each
*              identity gets its own GUID, as in the files OneNote writes, so
*              nothing depends on the n of two identities differing. The GUID
*              is made a version-4 (random) one - the version nibble is the
*              high nibble of byte 7 and the variant the top bits of byte 8 in
*              the on-disk byte order - so it cannot collide with a GUID built
*              from a timestamp or a name. Drawn only in the writing pass: the
*              value does not change any size, and the sizing pass should not
*              consume randomness for identities that are then thrown away.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       g          dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if g is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
*               Calls m->rnd, which the caller passed: what that does is the
*               caller's.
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
static void fresh_guid(img *m, struct dsc64$descriptor *g)
{
    BLK_IN(m, img);
    DSC64_IN(g);
    struct dsc$descriptor room;     /* the 16 bytes, as the generator takes them */
    PROGRAM_ERROR_IF(g->dsc64$q_length != 16u, "a GUID that is not 16 bytes");
    dsc64_fill(g, 0);
    if (m->writing && m->st == ONE_S_OK) {
        (void) dsc64_text(&room, g, 0, 16);
        if (!m->rnd || !m->rnd(&room)) {
            FAIL(m, ONE_E_BADARG, "no random bytes for a new GUID");
        } else {
            /* version 4, variant 1 ([RFC 4122] 4.4) */
            wr_u8(g, 7, (rd_u8(g, 7) & 0x0Fu) | 0x40u);
            wr_u8(g, 8, (rd_u8(g, 8) & 0x3Fu) | 0x80u);
        }
    }
}

/*
* Function: fresh_eguid
*
* Description: A new ExtendedGUID in eg: a fresh GUID (fresh_guid) and the
*              number 1.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       eg         dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if eg is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void fresh_eguid(img *m, struct dsc64$descriptor *eg)
{
    BLK_IN(m, img);
    DSC64_IN(eg);
    struct dsc64$descriptor g;
    PROGRAM_ERROR_IF(eg->dsc64$q_length != 20u, "an Extended GUID that is not 20 bytes");
    dsc64_part(&g, eg, 0, 16);
    fresh_guid(m, &g);
    wr_le32(eg, 16, 1);
}

/*
* Function: fn_hdr
*
* Description: The 32-bit FileNode header ([MS-ONESTORE] 2.4.3): FileNodeID (10
*              bits), Size (13), StpFormat (2), CbFormat (2), BaseType (4) and
*              a reserved top bit that is 1 in every node of every real file.
*              For a node without a reference (BaseType 0) the two format
*              fields "MUST be ignored"; OneNote writes StpFormat 1 there (and
*              0 for a ChunkTerminator), and the callers below pass the same
*              values so that the nodes this writer emits are bit-for-bit the
*              shape of the ones it found.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       id         uint32_t  -               IN
*       size       uint32_t  -               IN
*       stpf       uint32_t  -               IN
*       cbf        uint32_t  -               IN
*       bt         uint32_t  -               IN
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
static uint32_t fn_hdr(uint32_t id, uint32_t size, uint32_t stpf, uint32_t cbf, uint32_t bt)
{
    return id | (size << 10) | (stpf << 23) | (cbf << 25) | (bt << 27) | 0x80000000u;
}

/*
* Function: ref_form
*
* Description: The form a FileNodeChunkReference is written in ([MS-ONESTORE]
*              2.2.4.2 and the StpFormat / CbFormat fields of 2.4.3). The
*              format offers four widths for each half; this writer uses the
*              ones OneNote uses for the same node kinds in the files examined,
*              so its nodes have the header words those files have:
*                stp  StpFormat 1, four bytes uncompressed - while the offset fits (the
*                     all-ones value is fcrNil and cannot be an offset); StpFormat 0,
*                     eight bytes, for a chunk at or past 4 GiB;
*                cb   CbFormat 0, four bytes uncompressed, for a property set (OneNote
*                     writes these with a byte-exact length); for a file node list
*                     fragment (pack8) CbFormat 2, one byte holding the length divided
*                     by 8 - while the length is a multiple of 8 and at most 2040 -
*                     else CbFormat 0.
*              ref_form picks the formats and says how many bytes the reference
*              takes; put_ref writes it. Both must be given the same arguments.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       stp        uint64_t    -               IN
*       cb         uint64_t    -               IN
*       pack8      int         -               IN
*       stpf       uint32_t *  -               OUT
*       cbf        uint32_t *  -               OUT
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
static size_t ref_form(uint64_t stp, uint64_t cb, int pack8, uint32_t *stpf, uint32_t *cbf)
{
    *stpf = stp < 0xFFFFFFFFu ? 1u : 0u;
    *cbf  = (pack8 && (cb & 7u) == 0 && cb / 8u <= 0xFFu) ? 2u : 0u;
    return (*stpf ? 4u : 8u) + (*cbf ? 1u : 4u);
}

/*
* Function: put_ref
*
* Description: Stores a reference (stp, cb) at *at in the forms stpf and cbf:
*              the position as four bytes (stpf) or eight, the size as one byte
*              of eighths (cbf) or four bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       at         size_t *  -               IN/OUT
*       stp        uint64_t  -               IN
*       cb         uint64_t  -               IN
*       stpf       uint32_t  -               IN
*       cbf        uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void put_ref(img *m, size_t *at, uint64_t stp, uint64_t cb, uint32_t stpf, uint32_t cbf)
{
    BLK_IN(m, img);
    if (stpf) put_u32(m, at, (uint32_t) stp); else put_u64(m, at, stp);
    if (cbf)  put_u8(m, at, (uint32_t) (cb / 8u)); else put_u32(m, at, (uint32_t) cb);
}

/* ---- the transaction log, written --------------------------------------- */

/*
* Function: tx_put
*
* Description: Append one entry to the log. When the current fragment's last
*              slot is used, a new fragment is added at the end of the image
*              and the old one's nextFragment - the 12 bytes after its slots,
*              zero until now - is pointed at it; the new fragment is all zero
*              (free slots, a zero nextFragment), like the unused part of the
*              one OneNote made. The CRC register runs on over the entry bytes
*              only, exactly as tx_walk reads them back.
*
*              NOT verified against OneNote: no file examined has a log of more
*              than one fragment, so the continuation follows the specification
*              and the reader above, not an observed file. A fragment has 299
*              slots and a save uses three to five, so a section sees dozens of
*              saves before this path is reached.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          img *     -               IN/OUT
*       src        uint32_t  -               IN
*       sw         uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void tx_put(img *m, uint32_t src, uint32_t sw)
{
    BLK_IN(m, img);
    uint8_t e_[ONE_TX_ENTRY_SZ];
    struct dsc64$descriptor e;
    if (m->tx_at == m->tx_slots_end) {
        size_t frag = m->end, at = m->tx_slots_end, z = frag;
        put_u64(m, &at, (uint64_t) frag);
        put_u32(m, &at, TXFRAG_CB);
        put_zero(m, &z, TXFRAG_CB);
        m->tx_at = frag;
        m->tx_slots_end = frag + TX_SLOTS(TXFRAG_CB);
    }
    /* the entry built through its descriptor (dscacc.h) */
    dsc64_view(&e, e_, sizeof e_);
    wr_le32(&e, 0, src);
    wr_le32(&e, 4, sw);
    put_dx(m, &m->tx_at, &e);
    m->tx_reg = one_crc32_run(m->tx_reg, &e);
}

/* ---- where a list ends --------------------------------------------------- */

/* The end of a file node list as the transaction log commits it: the fragment
 * that holds the last committed node and the offset just past that node. That
 * is where a new node goes - NOT "after the last node found by walking",
 * because nodes past the committed count belong to a transaction that never
 * completed and are not part of the list ([MS-ONESTORE] 1.3.6). */
typedef struct {
    uint32_t list_id;
    uint32_t count;       /* committed FileNodes (ChunkTerminators not counted) */
    uint32_t seq;         /* nFragmentSequence of the tail fragment             */
    size_t   frag_stp;    /* the tail fragment                                  */
    size_t   frag_cb;
    size_t   append;      /* one past the last committed node                   */
    size_t   area_end;    /* where the tail fragment's nextFragment begins      */
} listtail;

/*
* Function: list_tail
*
* Description: The end of the file node list that starts at the fragment first,
*              as the transaction log commits it: the fragment that holds the
*              last committed node and the offset just past that node, into t.
*              A new node goes there - not after the last node found by
*              walking: nodes past the committed count belong to a transaction
*              that never completed ([MS-ONESTORE] 1.3.6). ONE_S_OK, or
*              ONE_E_CORRUPT with the reason in why for a chain that leaves its
*              list, a fragment of another list, or a log and a list that
*              disagree.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       s          onestore *         const           IN
*       first      one_fcr            -               IN
*       t          listtail *         -               OUT
*       why        dsc$descriptor **  const           OUT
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
static unsigned int list_tail(const onestore *s, one_fcr first, listtail *t, const struct dsc$descriptor **why)
{
    BLK_IN(s, onestore);
    one_fcr frag = first;
    uint32_t n = 0, guard = 0;

    if (!one_fcr_is_real(s, first) || first.cb < ONE_FRAG_MIN) {
        ONE_WHY(why, "revision manifest list reference is invalid");
        return ONE_E_CORRUPT;
    }
    t->list_id = rd_le32(&s->file, (size_t) first.stp + 8);
    if (!one_txlog_count(s, t->list_id, &t->count)) {
        ONE_WHY(why, "revision manifest list is not in the transaction log");
        return ONE_E_CORRUPT;
    }
    for (;;) {
        size_t start, total, area_end, off;
        if (++guard > FRAG_CAP || !one_fcr_is_real(s, frag) || frag.cb < ONE_FRAG_MIN) {
            ONE_WHY(why, "revision manifest list is shorter than the transaction log says");
            return ONE_E_CORRUPT;
        }
        start = (size_t) frag.stp;
        total = (size_t) frag.cb;
        /* every fragment of one list carries the list's id ([MS-ONESTORE]
         * 2.4.1); a fragment with another id means the chain was followed
         * into something else, and appending there would damage that list */
        if (rd_le64(&s->file, start) != ONE_FRAG_MAGIC ||
            rd_le64(&s->file, start + total - ONE_FRAG_FOOT) != ONE_FRAG_FOOTER ||
            rd_le32(&s->file, start + 8) != t->list_id) {
            ONE_WHY(why, "revision manifest list has a bad fragment");
            return ONE_E_CORRUPT;
        }
        area_end = start + total - ONE_FRAG_NEXT - ONE_FRAG_FOOT;
        off = start + ONE_FRAG_HDR;
        while (n < t->count && off + 4 <= area_end) {
            one_filenode node;
            /* padding (FileNodeID 0) or an undecodable node where the log
             * says a committed node is: the log and the list disagree */
            if ((rd_le32(&s->file, off) & 0x3FF) == 0 || !one_node_decode(s, off, area_end, &node)) {
                ONE_WHY(why, "revision manifest list is shorter than the transaction log says");
                return ONE_E_CORRUPT;
            }
            if (node.id == ONE_FND_CHUNK_TERMINATOR) break;   /* not counted; go on in the next fragment */
            n++;
            off += node.size;
        }
        if (n == t->count) {
            t->frag_stp = start;
            t->frag_cb  = total;
            t->seq      = rd_le32(&s->file, start + 12);
            t->append   = off;
            t->area_end = area_end;
            return ONE_S_OK;
        }
        frag.stp = rd_le64(&s->file, area_end);
        frag.cb  = rd_le32(&s->file, area_end + 8);
    }
}

/*
* Function: max_list_id
*
* Description: The largest FileNodeListID in use. A new list needs an id no
*              fragment in the file has ([MS-ONESTORE] 2.4.2: the pair of id
*              and fragment sequence "MUST be unique"). The log names every
*              committed list, but a fragment left by an incomplete transaction
*              is in no committed entry and still occupies its id, so the image
*              is also searched for the fragment magic itself. A chance
*              occurrence of the eight magic bytes in page data can only make
*              the result larger, which is harmless - ids need not be dense.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       s          onestore *  const           IN
*       from_log   uint32_t    -               IN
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t max_list_id(const onestore *s, uint32_t from_log)
{
    BLK_IN(s, onestore);
    uint32_t max = from_log;
    size_t i;
    if (one_len(s) < ONE_FRAG_HDR) return max;
    for (i = 0; i + ONE_FRAG_HDR <= one_len(s); i++) {
        /* the magic's first byte on disk is 0xC4; testing it alone first
         * keeps the scan to one byte compare for nearly every position */
        if (rd_u8(&s->file, i) == 0xC4 && rd_le64(&s->file, i) == ONE_FRAG_MAGIC) {
            uint32_t id = rd_le32(&s->file, i + 8);
            if (id > max) max = id;
        }
    }
    return max;
}

/* ---- one object group ---------------------------------------------------- */

/* What the manifest and the log need to know about a group once it is
 * written. */
typedef struct {
    one_fcr  frag;        /* the new list's single fragment                    */
    uint8_t  gid[20];     /* its ObjectGroupID                                 */
    uint32_t list_id;     /* its FileNodeListID                                */
    uint32_t nodes;       /* its FileNode count, for the transaction log       */
    uint32_t crc;         /* CRC over its declarations' reference counts       */
} grp_out;

typedef struct {
    blk_head blk;                  /* block id, length (dsc.h, "control blocks") */
    img               *m;
    size_t            *at;
    const struct dsc$descriptor_a *objs;      /* one_rev_obj elements          */
    const struct dsc$descriptor_a *pset_stp;  /* uint64_t elements: where each
                                               * object's new property set went */
    uint64_t           group_stp;  /* the source group being copied             */
    uint32_t           nodes;      /* FileNodes emitted so far                  */
    uint32_t           matched;    /* declarations rewritten                    */
    uint32_t           reg;        /* CRC register over the reference counts    */
    int                in_table;   /* between GlobalIdTableStart2 and ...End    */
    int                table_done; /* the global id table has been copied       */
    int                ended;      /* ObjectGroupEnd reached: the walk is done  */
} grpctx;
#define grpctx_BID BLK$K_GRPCTX

/* The most FileNodes a new group may hold. A real group's id table has a few
 * entries (one per GUID the page's objects use) and a save redeclares a
 * handful of objects; the cap is there for a crafted source group whose
 * fragments form a ring of table entries - the reader's walk would follow it
 * for a million fragments, and copying as it goes would turn that into an
 * image of gigabytes. */
#define GROUP_NODES_MAX 65536u

/*
* Function: grp_cb
*
* Description: The walk over the SOURCE group's list. It copies the global id
*              table node for node, and replaces each declaration the caller
*              listed; every other declaration is left out, because the new
*              revision inherits those objects from its dependency.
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
static int grp_cb(const onestore *s, const one_filenode *node, void *user)
{
    BLK_IN(s, onestore);
    grpctx *c = (grpctx *) user;
    BLK_IN(c, grpctx);
    img *m = c->m;
    size_t node_off = node->fnd_off - 4;

    if (c->nodes > GROUP_NODES_MAX) { FAIL(m, ONE_E_UNSUPPORTED, "object group too large to copy"); return 0; }

    switch (node->id) {
    case ONE_FND_OBJECT_GROUP_END:
        /* the group is over ([MS-ONESTORE] 2.1.13); whatever a damaged file
         * holds after it is not part of the group and is not looked at */
        c->ended = 1;
        return 0;

    case ONE_FND_GLOBAL_ID_TABLE_START_2:
    case ONE_FND_GLOBAL_ID_TABLE_ENTRY:
    case ONE_FND_GLOBAL_ID_TABLE_END:
        /* a group has exactly one table: Start2, entries, End, in that order */
        if (node->id == ONE_FND_GLOBAL_ID_TABLE_START_2 ? (c->in_table || c->table_done) : !c->in_table) {
            FAIL(m, ONE_E_CORRUPT, "object group's id table is malformed"); return 0;
        }
        c->in_table = node->id != ONE_FND_GLOBAL_ID_TABLE_END;
        /* Verbatim, header word included. A CompactID is an index into this
         * table ([MS-ONESTORE] 2.2.2), and both the declaration's own oid and
         * every reference inside the copied property set are CompactIDs
         * written against the source group's table - so the new group must
         * resolve them identically, and the simplest table that does is the
         * same one. */
        put_src(m, c->at, node_off, node->size);
        c->nodes++;
        if (node->id == ONE_FND_GLOBAL_ID_TABLE_END) {
            /* DataSignatureGroupDefinitionFND ([MS-ONESTORE] 2.5.33), with a
             * signature of its own. Declarations of one object under the
             * SAME non-null signature "MUST have the same data"; this group's
             * whole purpose is that the data differs, so it must not reuse
             * the source group's signature. OneNote gives every group a fresh
             * one right after the table, and so does this. */
            uint8_t sig_[20];
            struct dsc64$descriptor sig;
            dsc64_view(&sig, sig_, sizeof sig_);
            fresh_eguid(m, &sig);
            put_u32(m, c->at, fn_hdr(ONE_FND_DATA_SIGNATURE_GROUP_DEF, 24, 1, 0, 0));
            put_dx(m, c->at, &sig);
            c->nodes++;
            c->table_done = 1;
        }
        break;

    case ONE_FND_OBJECT_DECL_2_REFCOUNT:
    case ONE_FND_OBJECT_DECL_2_LARGE_REFCOUNT: {
        size_t k, used = 0, body, blen, want, rlen, nobjs = arr_count(c->objs);
        uint32_t stpf, cbf;
        uint8_t cref_[4];
        struct dsc64$descriptor cref;
        one_rev_obj o;
        int found = 0;
        for (k = 0; !found && k < nobjs; k++) {
            arr_get(&o, sizeof o, c->objs, k);
            found = o.decl_off == node_off && o.group.stp == c->group_stp;
        }
        if (!found) break;                     /* not one of the changed objects */
        k--;                                   /* o is objs[k] */
        if (!c->table_done) { FAIL(m, ONE_E_CORRUPT, "object declared before its group's id table"); return 0; }

        /* after the reference: ObjectDeclaration2Body (oid 4, jcid 4, flags 1
         * - [MS-ONESTORE] 2.6.16) and the reference count, 1 byte or 4 */
        (void) one_fnd_ref(s, node, &used);
        want = node->id == ONE_FND_OBJECT_DECL_2_REFCOUNT ? 10u : 13u;
        if (used == 0 || node->fnd_len - used != want) {
            FAIL(m, ONE_E_CORRUPT, "object declaration has an unexpected size"); return 0;
        }
        body = node->fnd_off + used;
        blen = want;

        /* The declaration again, with only the reference replaced (the form
         * of the new reference is chosen for the new offset - see ref_form -
         * not copied: the source used whichever form fitted its old one).
         * oid, jcid, the "has references" flags and the reference count are
         * the object's, not the data's, and are copied: the new property set
         * keeps the reference streams of the old one, so the flags stay true,
         * and no object gained or lost a referrer, so the count does too. */
        rlen = ref_form(arr_u64(c->pset_stp, k), o.pset.dsc64$q_length, 0, &stpf, &cbf);
        put_u32(m, c->at, fn_hdr(node->id, (uint32_t) (4 + rlen + blen), stpf, cbf, 1));
        put_ref(m, c->at, arr_u64(c->pset_stp, k), o.pset.dsc64$q_length, stpf, cbf);
        put_src(m, c->at, body, blen);

        /* the reference count, widened to four little-endian bytes, into the
         * CRC the ObjectInfoDependencyOverridesFND after this group carries
         * ([MS-ONESTORE] 2.6.10) */
        dsc64_view(&cref, cref_, sizeof cref_);
        if (node->id == ONE_FND_OBJECT_DECL_2_REFCOUNT) {
            wr_le32(&cref, 0, rd_u8(&s->file, body + 9));
        } else if (!dsc64_get(cref_, sizeof cref_, &s->file, body + 9)) {
            /* (the node was decoded inside the image; a read past it is the
             * image contradicting itself) */
            FAIL(m, ONE_E_CORRUPT, "object declaration runs past the image"); return 0;
        }
        c->reg = one_crc32_run(c->reg, &cref);
        c->nodes++;
        c->matched++;
        break;
    }

    case 0x0C4: case 0x0C5:
        /* ReadOnlyObjectDeclaration2(Large)RefCountFND carries an MD5 of the
         * property set ([MS-ONESTORE] 2.5.29); replacing the data would need
         * the hash recomputed, and an object OneNote marked read-only is not
         * one this writer should be changing. Only an error if the caller
         * actually asked for this node. */
        {
            size_t k, nobjs = arr_count(c->objs);
            one_rev_obj o;
            int found = 0;
            for (k = 0; !found && k < nobjs; k++) {
                arr_get(&o, sizeof o, c->objs, k);
                found = o.decl_off == node_off && o.group.stp == c->group_stp;
            }
            if (found) {
                FAIL(m, ONE_E_UNSUPPORTED, "object is declared read-only");
                return 0;
            }
        }
        break;

    case ONE_FND_GLOBAL_ID_TABLE_START:
        /* the .onetoc2 table form (with its 0x025/0x026 entry kinds) is not
         * what a .one object group holds; do not guess at copying it */
        FAIL(m, ONE_E_UNSUPPORTED, "object group uses the .onetoc2 id table form");
        return 0;

    default:
        break;
    }
    return m->st == ONE_S_OK;
}

/*
* Function: emit_group
*
* Description: Write one new object group: the changed objects that the source
*              group `group` declares, as property sets followed by a
*              one-fragment file node list. pset_stp[] (parallel to sp->objs)
*              receives where each set went.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       sp         one_rev_space *     const           IN
*       group      one_fcr             -               IN
*       pset_stp   dsc$descriptor_a *  const           IN
*       g          grp_out *           -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void emit_group(img *m, const one_rev_space *sp, one_fcr group, const struct dsc$descriptor_a *pset_stp,
                       grp_out *g)
{
    BLK_IN(m, img);
    ARR_IN(pset_stp);
    grpctx c;
    size_t k, at, start, want = 0, pad, nobjs = arr_count(&sp->objs);
    struct dsc64$descriptor gid;
    one_rev_obj o;
    const struct dsc$descriptor *e = (const struct dsc$descriptor *) 0;

    /* 1. the property sets. Appended with no gap: every byte this writer adds
     * is referenced by a node, so nothing unaccounted for is left between
     * chunks. No alignment is needed either - the references to them are
     * byte-exact, and real files hold property sets at odd offsets. */
    for (k = 0; k < nobjs; k++) {
        arr_get(&o, sizeof o, &sp->objs, k);
        if (o.group.stp == group.stp) {
            arr_set_u64(pset_stp, k, (uint64_t) m->end);
            at = m->end;
            put_dx(m, &at, &o.pset);
            want++;
        }
    }

    /* 2. the list: FileNodeListHeader, then the group */
    start = m->end;
    at = start;
    g->list_id = m->next_list_id++;
    put_u64(m, &at, ONE_FRAG_MAGIC);
    put_u32(m, &at, g->list_id);
    put_u32(m, &at, 0);                               /* nFragmentSequence: first is 0 */

    dsc64_view(&gid, g->gid, sizeof g->gid);
    fresh_eguid(m, &gid);
    put_u32(m, &at, fn_hdr(ONE_FND_OBJECT_GROUP_START, 24, 1, 0, 0));
    put_dx(m, &at, &gid);
    mem_fill(&c, 0, sizeof c);
    blk_init(&c.blk, grpctx_BID, sizeof c);
    c.m = m; c.at = &at;
    c.objs = &sp->objs;
    c.pset_stp = pset_stp;
    c.group_stp = group.stp;
    c.nodes = 1;                                      /* the ObjectGroupStart above */
    c.matched = 0;
    c.reg = ONE_CRC32_INIT;
    c.in_table = 0;
    c.table_done = 0;
    c.ended = 0;
    /* the walk returns 0 both when the callback stopped it - at ObjectGroupEnd,
     * the normal case, or after a failure it recorded - and on a structural
     * error of its own, which leaves a message in e */
    if (!onestore_walk(m->s, group, grp_cb, &c, &e) && !c.ended) {
        static const $DESCRIPTOR(m_unread, "object group could not be read");
        fail(m, ONE_E_CORRUPT, e ? e : &m_unread);
    }
    if (!c.ended) FAIL(m, ONE_E_CORRUPT, "object group has no end");
    /* every listed object must have been found as a declaration in the group
     * the caller named; one that was not would silently drop an edit */
    if (c.matched != want) FAIL(m, ONE_E_CORRUPT, "object declaration is not in its object group");

    put_u32(m, &at, fn_hdr(ONE_FND_OBJECT_GROUP_END, 4, 1, 0, 0));
    c.nodes++;

    /* Close the fragment: zero padding up to a multiple of 8 (every fragment
     * in the files examined is one, and such a length lets the reference to
     * it take the one-byte form), a nil nextFragment - this list has exactly
     * one fragment and never grows, a group being immutable - and the footer.
     * A reader that counts nodes by the transaction log stops at
     * ObjectGroupEnd; one that reads until the nodes run out stops at the
     * padding or at the "fewer than 4 bytes left" rule ([MS-ONESTORE] 2.4.1). */
    pad = (8u - ((at - start + ONE_FRAG_NEXT + ONE_FRAG_FOOT) & 7u)) & 7u;
    put_zero(m, &at, pad);
    put_u64(m, &at, UINT64_MAX);                      /* fcrNil: stp all ones,      */
    put_u32(m, &at, 0);                               /*   cb zero - as OneNote ends a list */
    put_u64(m, &at, ONE_FRAG_FOOTER);

    g->frag.stp = (uint64_t) start;
    g->frag.cb  = (uint64_t) (at - start);
    g->nodes    = c.nodes;
    g->crc      = ONE_CRC32_FINAL(c.reg);
}

/* ---- one revision manifest ----------------------------------------------- */

#define MAN_START6_SZ   50u   /* header 4 + rid 20 + ridDependent 20 + role 4 + odcs 2 */
#define MAN_DEPOVER_SZ  25u   /* header 4 + nil ref (8 + 1) + c8 4 + c32 4 + crc 4     */
#define MAN_ROOT_SZ     28u   /* header 4 + oidRoot 20 + RootRole 4                    */
#define MAN_END_SZ      4u

/*
* Function: groupref_size
*
* Description: an ObjectGroupListReferenceFND for the group g: header 4, the
*              reference in the form ref_form picks for it, ObjectGroupID 20
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       g          grp_out *  const           IN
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
static size_t groupref_size(const grp_out *g)
{
    uint32_t stpf, cbf;
    return 4u + ref_form(g->frag.stp, g->frag.cb, 1, &stpf, &cbf) + 20u;
}

/*
* Function: manifest_size
*
* Description: The bytes emit_manifest writes - needed before it runs, to
*              decide whether the manifest fits where the list ends. The two
*              must agree; the writing pass's bounds check and the reader's
*              walk in the tests would both show a disagreement.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       sp         one_rev_space *     const           IN
*       g          dsc$descriptor_a *  const           IN
*       ng         size_t              -               IN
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
static size_t manifest_size(const one_rev_space *sp, const struct dsc$descriptor_a *g, size_t ng)
{
    ARR_IN(g);
    size_t i, n = MAN_START6_SZ + ng * MAN_DEPOVER_SZ + sp->nroots * MAN_ROOT_SZ + MAN_END_SZ;
    grp_out x;
    for (i = 0; i < ng; i++) {
        arr_get(&x, sizeof x, g, i);
        n += groupref_size(&x);
    }
    return n;
}

/*
* Function: manifest_nodes
*
* Description: the FileNodes manifest_size() bytes hold - what the list's count
*              grows by
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       sp         one_rev_space *  const           IN
*       ng         size_t           -               IN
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
static uint32_t manifest_nodes(const one_rev_space *sp, size_t ng)
{
    return (uint32_t) (1 + 2 * ng + sp->nroots + 1);
}

/*
* Function: emit_manifest
*
* Description: The manifest of the new revision, at *at ([MS-ONESTORE] 2.1.9,
*              the .one form).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       at         size_t *            -               IN/OUT
*       sp         one_rev_space *     const           IN
*       g          dsc$descriptor_a *  const           IN
*       ng         size_t              -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void emit_manifest(img *m, size_t *at, const one_rev_space *sp, const struct dsc$descriptor_a *g, size_t ng)
{
    BLK_IN(m, img);
    ARR_IN(g);
    uint8_t rid_[20];
    struct dsc64$descriptor rid, cur, gid, roots, root;
    grp_out x;
    size_t i;

    /* RevisionManifestStart6FND (2.5.7). rid is new and therefore unique in
     * the list; ridDependent is the current revision, which the same list
     * declares earlier, as the field requires. RevisionRole 1 with the
     * default context - Start6 has no context field, it IS the default - is
     * what makes this the revision readers show: of the manifests that claim
     * a (context, role) pair, the last one in the list holds it (2.1.12).
     * odcsDefault 0: not encrypted. */
    dsc64_view(&rid, rid_, sizeof rid_);
    fresh_eguid(m, &rid);
    dsc64_view(&cur, sp->rid_cur, sizeof sp->rid_cur);
    put_u32(m, at, fn_hdr(ONE_FND_REVISION_MANIFEST_START_6, MAN_START6_SZ, 1, 0, 0));
    put_dx(m, at, &rid);
    put_dx(m, at, &cur);
    put_u32(m, at, 1);
    put_u16(m, at, 0);

    for (i = 0; i < ng; i++) {
        /* ObjectGroupListReferenceFND (2.5.31): BaseType 2, a reference to
         * the group's first fragment, then the group id, which must equal
         * the ObjectGroupStartFND.oid written there */
        uint32_t stpf, cbf;
        arr_get(&x, sizeof x, g, i);
        (void) ref_form(x.frag.stp, x.frag.cb, 1, &stpf, &cbf);
        put_u32(m, at, fn_hdr(ONE_FND_OBJECT_GROUP_LIST_REF, (uint32_t) groupref_size(&x), stpf, cbf, 2));
        put_ref(m, at, x.frag.stp, x.frag.cb, stpf, cbf);
        dsc64_view(&gid, x.gid, sizeof x.gid);
        put_dx(m, at, &gid);

        /* ObjectInfoDependencyOverridesFND (2.5.20), which MUST follow each
         * group reference. No reference count changes - the edit rewrote
         * values, it did not add or remove a reference - so there are no
         * overrides: the reference is fcrNil, which puts the data inline, and
         * both counts are zero. The crc is still required: with no overrides
         * it is the CRC over the reference counts of the objects the group
         * declares (2.6.10), which emit_group summed. The reference is the
         * exact byte form real files use for it: an 8-byte all-ones stp
         * (StpFormat 0) and a 1-byte zero cb (CbFormat 2). */
        put_u32(m, at, fn_hdr(ONE_FND_OBJECT_INFO_DEP_OVERRIDES, MAN_DEPOVER_SZ, 0, 2, 1));
        put_u64(m, at, UINT64_MAX);
        put_u8(m, at, 0);
        put_u32(m, at, 0);                 /* c8BitOverrides  */
        put_u32(m, at, 0);                 /* c32BitOverrides */
        put_u32(m, at, x.crc);
    }

    /* RootObjectReference3FND (2.5.16), one per root of the current revision.
     * By 2.1.9 a revision already includes its dependency's root objects, so
     * these say nothing new. They are repeated all the same because every
     * manifest OneNote wrote in the files examined names its roots, and a
     * reader that takes the roots from the newest manifest alone - without
     * walking the dependency chain for them - then still finds the page. */
    /* the roots as bytes: nroots entries of 24 (checked against
     * ONE_REV_ROOTS_MAX by one_rev_append), each a part of the field */
    dsc64_view(&roots, sp->roots, sizeof sp->roots);
    for (i = 0; i < sp->nroots; i++) {
        put_u32(m, at, fn_hdr(ONE_FND_ROOT_OBJECT_REFERENCE_3, MAN_ROOT_SZ, 1, 0, 0));
        dsc64_part(&root, &roots, 24u * i, 24u);
        put_dx(m, at, &root);
    }

    put_u32(m, at, fn_hdr(ONE_FND_REVISION_MANIFEST_END, MAN_END_SZ, 1, 0, 0));
}

/*
* Function: emit_space
*
* Description: One object space: its groups, then its manifest, then its log
*              entries. pset_stp and g are scratch, each with room for
*              sp->nobjs elements (there cannot be more groups than objects).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       sp         one_rev_space *     const           IN
*       t          listtail *          const           IN
*       pset_stp   dsc$descriptor_a *  const           IN
*       g          dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void emit_space(img *m, const one_rev_space *sp, const listtail *t, const struct dsc$descriptor_a *pset_stp,
                       const struct dsc$descriptor_a *g)
{
    BLK_IN(m, img);
    ARR_IN(g);
    size_t k, j, ng = 0, msize, room, at, nobjs = arr_count(&sp->objs);
    one_rev_obj o, earlier;
    grp_out x;
    int written;

    /* one new group per distinct source group, in the order the objects name
     * them: an object's CompactIDs are only valid under its own group's id
     * table, so objects from two source groups cannot share a new one */
    for (k = 0; k < nobjs && m->st == ONE_S_OK; k++) {
        arr_get(&o, sizeof o, &sp->objs, k);
        written = 0;
        for (j = 0; !written && j < k; j++) {
            arr_get(&earlier, sizeof earlier, &sp->objs, j);
            written = earlier.group.stp == o.group.stp;
        }
        if (!written) {
            mem_fill(&x, 0, sizeof x);
            emit_group(m, sp, o.group, pset_stp, &x);
            arr_put(g, ng++, &x, sizeof x);
        }
    }
    if (m->st != ONE_S_OK) return;

    msize = manifest_size(sp, g, ng);
    room  = t->area_end - t->append;
    at    = t->append;
    if (msize <= room) {
        /* The manifest fits after the list's last committed node. Whatever
         * follows it up to nextFragment is cleared: in a healthy file it is
         * zero already, but if an interrupted transaction left nodes there,
         * a reader that walks until the padding (ours) would take them for
         * part of the list. They are past the committed count, so they are
         * not list content and clearing them modifies nothing that exists. */
        emit_manifest(m, &at, sp, g, ng);
        put_zero(m, &at, t->area_end - at);
    } else {
        /* It does not fit: end the tail fragment and chain a new one. A
         * ChunkTerminatorFND says "the list continues in nextFragment"
         * ([MS-ONESTORE] 2.4.1); with fewer than 4 bytes left there is no room
         * for one and none is needed - a fragment with under 4 free bytes
         * ends by that fact alone. The terminator's header word is the one
         * OneNote writes (StpFormat 0, unlike its other reference-less nodes).
         * The tail's nextFragment was "ignored" as long as the list ended in
         * this fragment; now it is set, and the manifest goes whole into the
         * new fragment - it is not split, so a manifest is never found half
         * in one fragment by a reader. */
        size_t fragcb = (msize + ONE_FRAG_MIN + 7u) & ~(size_t) 7u, start = m->end;
        if (fragcb < MANFRAG_CB) fragcb = MANFRAG_CB;
        if (room >= 4) put_u32(m, &at, fn_hdr(ONE_FND_CHUNK_TERMINATOR, 4, 0, 0, 0));
        put_zero(m, &at, t->area_end - at);
        put_u64(m, &at, (uint64_t) start);             /* at == area_end: nextFragment */
        put_u32(m, &at, (uint32_t) fragcb);

        at = start;
        put_u64(m, &at, ONE_FRAG_MAGIC);
        put_u32(m, &at, t->list_id);                   /* same list ...                */
        put_u32(m, &at, t->seq + 1);                   /* ... next fragment in sequence */
        emit_manifest(m, &at, sp, g, ng);
        put_zero(m, &at, start + fragcb - ONE_FRAG_NEXT - ONE_FRAG_FOOT - at);
        put_u64(m, &at, UINT64_MAX);
        put_u32(m, &at, 0);
        put_u64(m, &at, ONE_FRAG_FOOTER);
    }

    /* The log entries, in the order OneNote writes them: the list that grew,
     * then the lists that are new. A ChunkTerminator is not counted (real
     * logs count one less than the nodes of a two-fragment list), so the
     * manifest list grows by the manifest's nodes whether or not a fragment
     * was added. */
    tx_put(m, t->list_id, t->count + manifest_nodes(sp, ng));
    for (k = 0; k < ng; k++) {
        arr_get(&x, sizeof x, g, k);
        tx_put(m, x.list_id, x.nodes);
    }
}

/*
* Function: emit_all
*
* Description: One whole pass: every space, the sentinel, the header. total is
*              the final image length - known only in the writing pass, where
*              it goes into cbExpectedFileLength.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       m          img *               -               IN/OUT
*       spaces     dsc$descriptor_a *  const           IN
*       tails      dsc$descriptor_a *  const           IN
*       pset_stp   dsc$descriptor_a *  const           IN
*       g          dsc$descriptor_a *  const           IN
*       tx         one_txinfo *        const           IN
*       first_id   uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if m is not a
*               valid img.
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
static void emit_all(img *m, const struct dsc$descriptor_a *spaces, const struct dsc$descriptor_a *tails,
                     const struct dsc$descriptor_a *pset_stp, const struct dsc$descriptor_a *g, const one_txinfo *tx,
                     uint32_t first_id)
{
    BLK_IN(m, img);
    ARR_IN(spaces);
    ARR_IN(tails);
    uint8_t ver_[16];
    struct dsc64$descriptor ver;
    one_rev_space sp;
    listtail t;
    size_t i, at, nsp = arr_count(spaces);

    m->end = one_len(m->s);
    m->tx_at = tx->entries_end;
    m->tx_slots_end = tx->region_end;
    m->tx_reg = tx->crc_reg;
    m->next_list_id = first_id;

    for (i = 0; i < nsp && m->st == ONE_S_OK; i++) {
        arr_get(&sp, sizeof sp, spaces, i);
        arr_get(&t, sizeof t, tails, i);
        emit_space(m, &sp, &t, pset_stp, g);
    }

    /* The sentinel ends the transaction; its switch is the CRC of every log
     * entry before it ([MS-ONESTORE] 2.3.3.2 and tx_walk above). */
    tx_put(m, ONE_TX_SENTINEL, ONE_CRC32_FINAL(m->tx_reg));

    /* The header, last - in a file written in place this store is the commit
     * point ([MS-ONESTORE] 1.3.6): until cTransactionsInLog counts the new
     * transaction, nothing appended above exists for a reader.
     *   cTransactionsInLog      one more transaction;
     *   cbExpectedFileLength    the file's new size;
     *   guidFileVersion         "MUST be changed to a new GUID" whenever
     *                           cTransactionsInLog changes (2.3.1) - it is
     *                           how a client holding a cached copy sees that
     *                           the file is no longer the one it cached;
     *   nFileVersionGeneration  "MUST be incremented when the guidFileVersion
     *                           field changes".
     * Nothing else in the header describes content this writer touched. */
    at = ONE_HDR_CTRANSACTIONS;  put_u32(m, &at, tx->ctransactions + 1);
    at = ONE_HDR_CB_EXPECTED;    put_u64(m, &at, m->writing ? m->out.dsc64$q_length : 0);
    dsc64_view(&ver, ver_, sizeof ver_);
    fresh_guid(m, &ver);
    at = ONE_HDR_GUID_FILEVER;   put_dx(m, &at, &ver);
    at = ONE_HDR_N_FILEVER_GEN;  put_u64(m, &at, rd_le64(&m->s->file, ONE_HDR_N_FILEVER_GEN) + 1);
}

/*
* Function: one_rev_append
*
* Description: Append one new revision per listed object space to the section
*              image s. The new image goes into out: a 64-bit string allocated
*              in zone with LIB$GET_VM_64 (dsc64_get1; freed with
*              dsc64_free1(out, zone) or with the zone). out is emptied first
*              and stays empty on failure. The source image is not modified.
*              All spaces are committed by ONE transaction, so a reader sees
*              either every edit or none.
*
*              Returns ONE_S_OK, or - with nothing returned and a reason in
*              *why -
*                ONE_E_BADARG       a null argument, no spaces, a space without objects,
*                                   or rnd failed to supply random bytes;
*                ONE_E_UNSUPPORTED  a .onetoc2 file, a transaction log whose CRCs this
*                                   code cannot reproduce, or a declaration of a kind it
*                                   does not rewrite - the file is fine, the writer is not
*                                   able;
*                ONE_E_CORRUPT      the image contradicts itself (a list shorter than the
*                                   log says, a declaration that is not where the caller
*                                   said);
*                ONE_E_NOMEM        the zone cannot hold the new image.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       s          onestore *          const           IN
*       spaces     dsc$descriptor_a *  const           IN
*       rnd        one_rand_fn         -               IN
*       out        dsc64$descriptor *  -               OUT
*       why        dsc$descriptor **   const           IN/OUT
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
unsigned int one_rev_append(unsigned int zone, const onestore *s, const struct dsc$descriptor_a *spaces,
                            one_rand_fn rnd, struct dsc64$descriptor *out, const struct dsc$descriptor **why)
{
    BLK_IN_OPT(s, onestore);
    ARR_IN(spaces);
    one_txinfo tx;
    struct dsc$descriptor_a tails, pset_stp, g;
    one_rev_space sp;
    one_rev_obj o, earlier;
    listtail t, other;
    img m;
    size_t i, k, j, maxobjs = 0, total, nsp = arr_count(spaces), nobjs;
    uint32_t first_id;
    unsigned int st;

    /* the scratch tables empty, so that every way out can give them back */
    arr_view(&tails, (void *) 0, sizeof(listtail), 0);
    arr_view(&pset_stp, (void *) 0, sizeof(uint64_t), 0);
    arr_view(&g, (void *) 0, sizeof(grp_out), 0);
    if (!s || !nsp || !rnd || !out) { ONE_WHY(why, "bad argument"); return ONE_E_BADARG; }
    dsc64_init(out);
    /* a .onetoc2 uses another CRC algorithm and another manifest form
     * ([MS-ONESTORE] 2.1.2, 2.1.9); this writer knows the .one ones only */
    if (s->is_toc) { ONE_WHY(why, "not a section (.one) file"); return ONE_E_UNSUPPORTED; }

    for (i = 0; i < nsp; i++) {
        arr_get(&sp, sizeof sp, spaces, i);
        nobjs = arr_count(&sp.objs);
        if (!nobjs || sp.nroots > ONE_REV_ROOTS_MAX) {
            ONE_WHY(why, "bad argument"); return ONE_E_BADARG;
        }
        for (k = 0; k < nobjs; k++) {
            arr_get(&o, sizeof o, &sp.objs, k);
            /* a property set is a multiple of 8 bytes ([MS-ONESTORE] 2.6.1);
             * the declaration must be a whole node header inside the image */
            if (!o.pset.dsc64$pq_pointer || !o.pset.dsc64$q_length || (o.pset.dsc64$q_length & 7u) ||
                !one_fcr_is_real(s, o.group) ||
                o.decl_off < 1024 || o.decl_off > one_len(s) - 4) {
                ONE_WHY(why, "bad argument"); return ONE_E_BADARG;
            }
            /* the same declaration twice would be written twice, and a group
             * that declares one object twice is not a valid group */
            for (j = 0; j < k; j++) {
                arr_get(&earlier, sizeof earlier, &sp.objs, j);
                if (earlier.decl_off == o.decl_off) { ONE_WHY(why, "object listed twice"); return ONE_E_BADARG; }
            }
        }
        if (nobjs > maxobjs) maxobjs = nobjs;
    }

    if (!one_txlog_info(s, &tx)) { ONE_WHY(why, "transaction log is missing or malformed"); return ONE_E_CORRUPT; }
    /* Every committed sentinel must carry the CRC this code computes. If one
     * does not, either the file is damaged or it was written by a rule this
     * code does not know - and then the sentinel it would add is not to be
     * trusted either. Refuse before writing anything. */
    if (tx.crc_bad) { ONE_WHY(why, "transaction log CRCs do not verify"); return ONE_E_UNSUPPORTED; }
    first_id = max_list_id(s, tx.max_list_id);
    /* ids are 32-bit; leave room for every list this call can add */
    if (first_id < 0x10u) first_id = 0x10u - 1u;
    if (first_id > 0xFFFFFFFFu - 0x10000u) { ONE_WHY(why, "no free file node list id"); return ONE_E_UNSUPPORTED; }
    first_id++;

    if (!$VMS_STATUS_SUCCESS(arr_get1(&tails, sizeof(listtail), nsp, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&pset_stp, sizeof(uint64_t), maxobjs, zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&g, sizeof(grp_out), maxobjs, zone))) {
        st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done;
    }

    for (i = 0; i < nsp; i++) {
        arr_get(&sp, sizeof sp, spaces, i);
        mem_fill(&t, 0, sizeof t);
        st = list_tail(s, sp.revlist, &t, why);
        if (st != ONE_S_OK) goto done;
        arr_put(&tails, i, &t, sizeof t);
        /* two entries for one list would give it two revisions in one
         * transaction, both appended at the same place */
        for (j = 0; j < i; j++) {
            arr_get(&other, sizeof other, &tails, j);
            if (other.list_id == t.list_id) {
                st = ONE_E_BADARG; ONE_WHY(why, "object space listed twice"); goto done;
            }
        }
    }

    /* pass one: measure */
    mem_fill(&m, 0, sizeof m);
    blk_init(&m.blk, img_BID, sizeof m);
    dsc64_init(&m.out);         /* a valid, empty descriptor until pass two */
    m.s = s; m.st = ONE_S_OK; m.why = why; m.rnd = rnd;
    emit_all(&m, spaces, &tails, &pset_stp, &g, &tx, first_id);
    if (m.st != ONE_S_OK) { st = m.st; goto done; }
    total = m.end;

    /* pass two: write, into the old image's bytes followed by zeros - a
     * 64-bit string of exactly the measured size, from LIB$GET_VM_64 in the
     * caller's zone (dsc64_get1), so vmsrt's guards stand around the new
     * image while it is written */
    if (!total || !$VMS_STATUS_SUCCESS(dsc64_get1(&m.out, total, zone))) {
        st = ONE_E_NOMEM; ONE_WHY(why, "out of memory"); goto done;
    }
    {
        struct dsc64$descriptor tail;
        /* the source first (it fits: the image only grows), zeros after it */
        if (!dsc64_put(&m.out, 0, &s->file)) FAIL(&m, ONE_E_CORRUPT, "internal: the source does not fit the new image");
        dsc64_part(&tail, &m.out, one_len(s), total - one_len(s));
        dsc64_fill(&tail, 0);
    }
    m.writing = 1;
    emit_all(&m, spaces, &tails, &pset_stp, &g, &tx, first_id);
    if (m.st == ONE_S_OK && m.end != total) FAIL(&m, ONE_E_CORRUPT, "internal: sizing and writing passes differ");
    if (m.st != ONE_S_OK) { st = m.st; dsc64_free1(&m.out, zone); goto done; }

    /* the caller takes the string over (the descriptor is 24 bytes: copied
     * by assignment without a memcpy call) */
    *out = m.out;
    st = ONE_S_OK;
done:
    arr_free1(&tails, zone);
    arr_free1(&pset_stp, zone);
    arr_free1(&g, zone);
    return st;
}
