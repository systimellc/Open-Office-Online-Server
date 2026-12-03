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
 * buf.h - growable byte buffers in a vmsrt zone
 *
 * For data that can be longer than a descriptor (65535 bytes): response
 * bodies, the discovery document, JSON from the WOPI host. A buffer is not
 * a string: it is assembled from descriptors (buf_append) and copied with
 * LIB$MOVC5 (mem_move). Failures are sticky - once an append failed, all
 * later ones do, and the caller checks "failed" once at the end instead
 * of after every piece.
 */
#ifndef WOPI_BUF_H
#define WOPI_BUF_H

#include "dsc.h"

typedef struct buf {
    unsigned char *p;
    size_t         len;
    size_t         cap;
    size_t         max;      /* hard limit; 0 = 256 MiB                     */
    unsigned int   zone;
    int            failed;   /* sticky: once an append failed, all do      */
} buf;

void buf_init(buf *b, unsigned int zone, size_t max);
void buf_free(buf *b);
/* 1 on success, 0 when the buffer has failed (now or before)             */
int  buf_add(buf *b, const void *p, size_t n);                  /* bytes   */
int  buf_append(buf *b, const struct dsc$descriptor *s);        /* string  */
int  buf_append_u64(buf *b, uint64_t v);                        /* decimal */
/* XML/HTML escaped text (see xml_esc in text.h for the rules)            */
int  buf_append_esc(buf *b, const struct dsc$descriptor *s);

#endif
