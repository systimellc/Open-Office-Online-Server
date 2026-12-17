/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * buf.c - growable byte buffers (see buf.h)
 */
#include "buf.h"
#include "text.h"

#define BUF_DEFAULT_MAX ((size_t) 256 * 1024 * 1024)

/*
* Function: buf_init
*
* Description: Nothing is allocated until the first byte is added, so an unused
*              buffer costs nothing and buf_free on it is harmless. max bounds
*              what a buffer may ever hold - the one check that keeps a body or
*              an answer from outside from growing without limit; 0 means the
*              default.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       b          buf *         -               OUT
*       zone       unsigned int  -               IN
*       max        size_t        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*
* Copyright: (C) Bruli, 2026
*
*/
void buf_init(buf *b, unsigned int zone, size_t max)
{
    blk_init(&b->blk, buf_BID, sizeof *b);
    dsc64_init(&b->d);
    b->cap = 0;
    b->max = max ? max : BUF_DEFAULT_MAX;
    b->zone = zone;
    b->failed = 0;
}

/*
* Function: release
*
* Description: The block goes back to the zone it came from, with the size it
*              was allocated with: LIB$FREE_VM_64 compares that size with the
*              block's header and checks the block's guards, so an overrun of
*              this buffer is reported here at the latest. The status is not
*              returned - a buffer is freed on the way out, where nothing could
*              be done about it; with VRT_VM_CHECK=full the tests end on any
*              damage (the zone no longer verifies).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static void release(buf *b)
{
    BLK_IN(b, buf);
    if (b->d.dsc64$pq_pointer) {
        void *p = b->d.dsc64$pq_pointer;
        uint64_t n = b->cap;
        lib$free_vm_64(&n, &p, &b->zone);
    }
}

/*
* Function: buf_free
*
* Description: Gives the buffer's block back to its zone (release) and makes b
*              an empty buffer of the same zone and limit, ready to be filled
*              again.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
void buf_free(buf *b)
{
    BLK_IN(b, buf);
    release(b);
    buf_init(b, b->zone, (size_t) b->max);
}

/*
* Function: grow
*
* Description: Doubling keeps the number of copies logarithmic. The new block
*              comes from LIB$GET_VM_64 in the buffer's zone; the old one is
*              copied with LIB$MOVC5 and freed at once. The limit check comes
*              first, so a hostile Content-Length or an endless body cannot
*              make us allocate more than max.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       need       uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static int grow(buf *b, uint64_t need)
{
    BLK_IN(b, buf);
    uint64_t cap = b->cap ? b->cap : 256;
    void *np = NULL;
    if (need > b->max) return 0;
    while (cap < need) {
        if (cap > b->max / 2) { cap = b->max; break; }
        cap *= 2;
    }
    if (!$VMS_STATUS_SUCCESS(lib$get_vm_64(&cap, &np, &b->zone)) || !np) return 0;
    if (b->d.dsc64$q_length) mem_move(np, b->d.dsc64$pq_pointer, (size_t) b->d.dsc64$q_length);
    release(b);
    b->d.dsc64$pq_pointer = (char *) np;
    b->cap = cap;
    return 1;
}

/*
* Function: add
*
* Description: The one place bytes enter a buffer, and the one function here
*              that takes a descriptor apart. A failure is sticky (b->failed):
*              the callers append many pieces in a row and test once at the
*              end, and after a failure nothing more is taken, so the content
*              is never a text with a hole in it. The limit is tested as "n >
*              max - len", which cannot wrap.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       p          char *    const           IN
*       n          uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static int add(buf *b, const char *p, uint64_t n)
{
    BLK_IN(b, buf);
    uint64_t len = b->d.dsc64$q_length;
    if (b->failed) return 0;
    if (n > b->max - len) { b->failed = 1; return 0; }
    if (!n) return 1;
    if (!p) { b->failed = 1; return 0; }    /* a length without memory */
    if (len + n > b->cap && !grow(b, len + n)) { b->failed = 1; return 0; }
    mem_move(b->d.dsc64$pq_pointer + len, p, (size_t) n);
    b->d.dsc64$q_length = len + n;
    return 1;
}

/*
* Function: buf_append
*
* Description: A string is taken apart by STR$ANALYZE_SDESC, which reads every
*              string class (and checks a class D string's block on the way); a
*              descriptor it refuses fails the buffer rather than being
*              skipped, for the reason given at add().
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
int buf_append(buf *b, const struct dsc$descriptor *s)
{
    BLK_IN(b, buf);
    DSC_IN(s);
    unsigned short n = 0;
    char *p = NULL;
    if (!$VMS_STATUS_SUCCESS(str$analyze_sdesc(s, &n, &p))) { b->failed = 1; return 0; }
    return add(b, p, n);
}

/*
* Function: buf_append64
*
* Description: A piece of the buffer itself may be appended to it (s a view
*              into b): growing would move the block under the view, so the
*              piece is addressed by its offset across the growth.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          buf *               -               IN/OUT
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int buf_append64(buf *b, const struct dsc64$descriptor *s)
{
    BLK_IN(b, buf);
    DSC64_IN(s);
    const char *base = b->d.dsc64$pq_pointer;
    uint64_t len = b->d.dsc64$q_length, n = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    if (base && n && s->dsc64$pq_pointer >= base && s->dsc64$pq_pointer < base + len) {
        uint64_t off = (uint64_t) (s->dsc64$pq_pointer - base);
        if (b->failed) return 0;
        if (n > len - off || n > b->max - len) { b->failed = 1; return 0; }
        if (len + n > b->cap && !grow(b, len + n)) { b->failed = 1; return 0; }
        mem_move(b->d.dsc64$pq_pointer + len, b->d.dsc64$pq_pointer + off, (size_t) n);
        b->d.dsc64$q_length = len + n;
        return 1;
    }
    /* data of somebody else: taken apart by STR$ANALYZE_SDESC_64, which
     * verifies the marks of the 64-bit form and its class */
    {
        uint64_t got = 0;
        void *p = NULL;
        if (!$VMS_STATUS_SUCCESS(str$analyze_sdesc_64(s, &got, &p, NULL))) { b->failed = 1; return 0; }
        return add(b, (const char *) p, got);
    }
}

/*
* Function: buf_append_u64
*
* Description: a number as decimal text; a failure of the conversion marks the
*              buffer failed like any other, so the caller's one test at the
*              end sees it
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int buf_append_u64(buf *b, uint64_t v)
{
    BLK_IN(b, buf);
    $DESCRIPTOR_D(t);
    int ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&t, v)) && buf_append(b, &t);
    str$free1_dx(&t);
    if (!ok) b->failed = 1;
    return ok;
}

/*
* Function: buf_append_esc
*
* Description: text from outside into HTML or XML: escaped first, as one
*              string, then appended - never appended raw and escaped later
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int buf_append_esc(buf *b, const struct dsc$descriptor *s)
{
    BLK_IN(b, buf);
    DSC_IN(s);
    $DESCRIPTOR_D(e);
    int ok = $VMS_STATUS_SUCCESS(xml_esc_append(&e, s)) && buf_append(b, &e);
    str$free1_dx(&e);
    if (!ok) b->failed = 1;
    return ok;
}
