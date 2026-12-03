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
 * dsc.c - what STR$ has no routine for, and LIB$MOVC5 byte copies
 * (see dsc.h)
 */
#include "dsc.h"

/* const: the byte is never written - STR$ only reads a source */
const $DESCRIPTOR(dsc_nul, "\0");

void dsc_init(struct dsc$descriptor *d)
{
    d->dsc$w_length = 0;
    d->dsc$b_dtype = DSC$K_DTYPE_T;
    d->dsc$b_class = DSC$K_CLASS_D;
    d->dsc$a_pointer = NULL;
}

unsigned int dsc_view(struct dsc$descriptor *v, const void *p, size_t n)
{
    v->dsc$b_dtype = DSC$K_DTYPE_T;
    v->dsc$b_class = DSC$K_CLASS_S;
    if (n > DSC_MAX || (n && !p)) {
        v->dsc$w_length = 0;
        v->dsc$a_pointer = NULL;
        return STR$_STRTOOLON;
    }
    v->dsc$w_length = (unsigned short) n;
    /* descriptors carry a non-const pointer; views are never written to */
    v->dsc$a_pointer = (char *) p;
    return SS$_NORMAL;
}

void dsc_part(struct dsc$descriptor *v, const struct dsc$descriptor *s, size_t off, size_t len)
{
    size_t n = s->dsc$w_length;
    if (off > n) off = n;
    if (len > n - off) len = n - off;
    dsc_view(v, s->dsc$a_pointer ? s->dsc$a_pointer + off : NULL, len);
}

int dsc_rposition(const struct dsc$descriptor *s, char c)
{
    size_t i = s->dsc$w_length;
    while (i > 0) {
        i--;
        if (s->dsc$a_pointer[i] == c) return (int) i + 1;
    }
    return 0;
}

unsigned int dsc_append_u64(struct dsc$descriptor *d, uint64_t v)
{
    char t[20];                 /* 2^64-1 has 20 digits */
    size_t i = sizeof t;
    struct dsc$descriptor digits;
    do {
        t[--i] = (char) ('0' + (int) (v % 10u));
        v /= 10u;
    } while (v && i > 0);
    dsc_view(&digits, t + i, sizeof t - i);
    return str$append(d, &digits);
}

unsigned int dsc_append_hex(struct dsc$descriptor *d, const unsigned char *p, size_t n)
{
    /* the digits as a descriptor; indexed through its pointer, a table */
    static const $DESCRIPTOR(hx, "0123456789abcdef");
    char t[64];
    struct dsc$descriptor chunk;
    size_t i = 0, k;
    unsigned int st = SS$_NORMAL;
    /* 32 bytes per STR$APPEND: one call per byte would reallocate the
     * destination for every two characters */
    while (i < n && $VMS_STATUS_SUCCESS(st)) {
        for (k = 0; k < sizeof t && i < n; i++) {
            t[k++] = hx.dsc$a_pointer[p[i] >> 4];
            t[k++] = hx.dsc$a_pointer[p[i] & 15];
        }
        dsc_view(&chunk, t, k);
        st = str$append(d, &chunk);
    }
    return st;
}

int dsc_to_u64(const struct dsc$descriptor *s, uint64_t *v)
{
    uint64_t r = 0;
    size_t i, n = s->dsc$w_length;
    if (n == 0 || n > 20) return 0;
    for (i = 0; i < n; i++) {
        unsigned d = (unsigned) (unsigned char) s->dsc$a_pointer[i] - '0';
        if (d > 9) return 0;
        if (r > (UINT64_MAX - d) / 10u) return 0;       /* would overflow */
        r = r * 10u + d;
    }
    *v = r;
    return 1;
}

/* ======================================================================== */

/*
 * MOVC5 lengths are words, so longer copies are split. When the
 * destination lies above an overlapping source, the pieces are copied from
 * the end backwards: a forward order would overwrite source bytes before
 * they are read. Inside each piece LIB$MOVC5 handles the overlap itself.
 */
void mem_move(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *) dst;
    const unsigned char *s = (const unsigned char *) src;
    static const char zero = 0;
    if (n == 0 || d == s) return;
    if (d > s && (size_t) (d - s) < n) {
        size_t left = n;
        while (left) {
            unsigned short c = (unsigned short) (left > DSC_MAX ? DSC_MAX : left);
            left -= c;
            lib$movc5(&c, s + left, &zero, &c, d + left);
        }
    } else {
        size_t done = 0;
        while (done < n) {
            unsigned short c = (unsigned short) (n - done > DSC_MAX ? DSC_MAX : n - done);
            lib$movc5(&c, s + done, &zero, &c, d + done);
            done += c;
        }
    }
}

/* MOVC5 with a source length of 0 is a pure fill */
void mem_fill(void *dst, unsigned char c, size_t n)
{
    unsigned char *d = (unsigned char *) dst;
    const unsigned short none = 0;
    const char f = (char) c;
    while (n) {
        unsigned short k = (unsigned short) (n > DSC_MAX ? DSC_MAX : n);
        lib$movc5(&none, NULL, &f, &k, d);
        d += k;
        n -= k;
    }
}

int mem_eq(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *) a, *q = (const unsigned char *) b;
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != q[i]) return 0;
    return 1;
}

/* For secrets (session ids): the time taken must not depend on where the
 * first difference is, or an attacker could guess an id byte by byte -
 * which is why this is not STR$COMPARE_EQL, which stops at the first
 * difference. */
int mem_eq_ct(const void *a, const void *b, size_t n)
{
    const volatile unsigned char *p = (const volatile unsigned char *) a;
    const volatile unsigned char *q = (const volatile unsigned char *) b;
    unsigned char acc = 0;
    size_t i;
    for (i = 0; i < n; i++) acc |= (unsigned char) (p[i] ^ q[i]);
    return acc == 0;
}

size_t z_len(const char *z)
{
    size_t n = 0;
    while (z[n]) n++;
    return n;
}

/* 16 bytes in front of the block: the size for LIB$FREE_VM, and 16-byte
 * alignment of the returned address is kept */
#define ZHDR 16u

void *zalloc(unsigned int zone, size_t n)
{
    int len;
    void *p = NULL;
    if (n > 0x7FFFFFF0u - ZHDR) return NULL;    /* LIB$GET_VM takes an int */
    len = (int) (n + ZHDR);
    if (!$VMS_STATUS_SUCCESS(lib$get_vm(&len, &p, &zone)) || !p) return NULL;
    *(size_t *) p = n;
    return (unsigned char *) p + ZHDR;
}

void zfree(unsigned int zone, void *p)
{
    void *b;
    int len;
    if (!p) return;
    b = (unsigned char *) p - ZHDR;
    len = (int) (*(size_t *) b + ZHDR);
    lib$free_vm(&len, &b, &zone);
}
