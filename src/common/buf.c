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

void buf_init(buf *b, unsigned int zone, size_t max)
{
    b->p = NULL;
    b->len = b->cap = 0;
    b->max = max ? max : BUF_DEFAULT_MAX;
    b->zone = zone;
    b->failed = 0;
}

void buf_free(buf *b)
{
    zfree(b->zone, b->p);
    buf_init(b, b->zone, b->max);
}

/* Doubling keeps the number of copies logarithmic. The old block is copied
 * with LIB$MOVC5 and freed at once; the limit check comes first, so a
 * hostile Content-Length or an endless body cannot make us allocate more
 * than max. */
static int grow(buf *b, size_t need)
{
    size_t cap = b->cap ? b->cap : 256;
    unsigned char *np;
    if (need > b->max) return 0;
    while (cap < need) {
        if (cap > b->max / 2) { cap = b->max; break; }
        cap *= 2;
    }
    np = (unsigned char *) zalloc(b->zone, cap);
    if (!np) return 0;
    mem_move(np, b->p, b->len);
    zfree(b->zone, b->p);
    b->p = np;
    b->cap = cap;
    return 1;
}

int buf_add(buf *b, const void *p, size_t n)
{
    if (b->failed) return 0;
    if (n > b->max - b->len) { b->failed = 1; return 0; }
    if (b->len + n > b->cap && !grow(b, b->len + n)) { b->failed = 1; return 0; }
    mem_move(b->p + b->len, p, n);
    b->len += n;
    return 1;
}

int buf_append(buf *b, const struct dsc$descriptor *s)
{
    return buf_add(b, s->dsc$a_pointer, s->dsc$w_length);
}

int buf_append_u64(buf *b, uint64_t v)
{
    $DESCRIPTOR_D(t);
    int ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&t, v)) && buf_append(b, &t);
    str$free1_dx(&t);
    if (!ok) b->failed = 1;
    return ok;
}

int buf_append_esc(buf *b, const struct dsc$descriptor *s)
{
    $DESCRIPTOR_D(e);
    int ok = $VMS_STATUS_SUCCESS(xml_esc_append(&e, s)) && buf_append(b, &e);
    str$free1_dx(&e);
    if (!ok) b->failed = 1;
    return ok;
}
