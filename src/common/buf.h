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
 * buf.h - the 64-bit string that grows
 *
 * For data that can be longer than a 32-bit descriptor holds (65535 bytes):
 * response bodies, the discovery document, JSON from the WOPI host, the
 * frames of the editing worker. What a buffer holds is a 64-bit descriptor
 * (b->d, dsc.h "data past 65535 bytes"), and that descriptor is what goes
 * to other functions, by reference: buf_append64(&out, &json.d),
 * json_members(&body.d, ...). Nobody is handed the address and the length
 * as two numbers.
 *
 * Its memory is one block from LIB$GET_VM_64 in the buffer's zone, replaced
 * by a larger one when it fills and given back with LIB$FREE_VM_64 - a
 * request's buffers in the request's zone, a worker frame's in the frame's.
 * vmsrt's header and trailer around the block and its zone checks therefore
 * cover every body and every frame (dsc.h, "whose memory"); the C library's
 * heap is not involved.
 *
 * A buffer is assembled from descriptors (buf_append, buf_append64) and
 * copied with LIB$MOVC5_64 (mem_move). Failures are sticky - once an append
 * failed, all later ones do, and the caller checks "failed" once at the end
 * instead of after every piece.
 *
 * b->d is rewritten by every append (the block may move): a view taken from
 * it (dsc64_part) is good until the next append to the same buffer.
 */
#ifndef WOPI_BUF_H
#define WOPI_BUF_H

#include "dsc.h"

typedef struct buf {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc64$descriptor d;  /* what the buffer holds now                */
    uint64_t       cap;         /* bytes of the block (LIB$GET_VM_64)       */
    uint64_t       max;         /* hard limit; 0 = 256 MiB                  */
    unsigned int   zone;
    int            failed;      /* sticky: once an append failed, all do    */
} buf;
#define buf_BID BLK$K_BUF

void buf_init(buf *b, unsigned int zone, size_t max);
void buf_free(buf *b);
/* 1 on success, 0 when the buffer has failed (now or before)             */
int  buf_append(buf *b, const struct dsc$descriptor *s);        /* string  */
int  buf_append64(buf *b, const struct dsc64$descriptor *s);    /* data    */
int  buf_append_u64(buf *b, uint64_t v);                        /* decimal */
/* XML/HTML escaped text (see xml_esc_append in text.h for the rules)     */
int  buf_append_esc(buf *b, const struct dsc$descriptor *s);

#endif
