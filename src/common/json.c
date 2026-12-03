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
 * json.c - strict JSON object reader (see json.h)
 */
#include "json.h"
#include "text.h"

#define MAX_DEPTH 32

typedef struct jp {
    const unsigned char *p;
    size_t n, i;
} jp;

static void ws(jp *j)
{
    while (j->i < j->n) {
        unsigned char c = j->p[j->i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        j->i++;
    }
}

static int hex4(jp *j, unsigned *v)
{
    unsigned r = 0;
    int k;
    if (j->n - j->i < 4) return 0;
    for (k = 0; k < 4; k++) {
        unsigned char c = j->p[j->i++];
        r <<= 4;
        if (c >= '0' && c <= '9') r |= (unsigned) (c - '0');
        else if (c >= 'a' && c <= 'f') r |= (unsigned) (c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') r |= (unsigned) (c - 'A' + 10);
        else return 0;
    }
    *v = r;
    return 1;
}

/* appends n bytes at p to a class D string; 1 on success */
static int append_bytes(struct dsc$descriptor *out, const void *p, size_t n)
{
    struct dsc$descriptor part;
    return $VMS_STATUS_SUCCESS(dsc_view(&part, p, n)) && $VMS_STATUS_SUCCESS(str$append(out, &part));
}

static int add_utf8(struct dsc$descriptor *out, unsigned cp)
{
    char t[4];
    size_t k;
    if (cp < 0x80) { t[0] = (char) cp; k = 1; }
    else if (cp < 0x800) { t[0] = (char) (0xC0 | (cp >> 6)); t[1] = (char) (0x80 | (cp & 0x3F)); k = 2; }
    else if (cp < 0x10000) {
        t[0] = (char) (0xE0 | (cp >> 12));
        t[1] = (char) (0x80 | ((cp >> 6) & 0x3F));
        t[2] = (char) (0x80 | (cp & 0x3F));
        k = 3;
    } else {
        t[0] = (char) (0xF0 | (cp >> 18));
        t[1] = (char) (0x80 | ((cp >> 12) & 0x3F));
        t[2] = (char) (0x80 | ((cp >> 6) & 0x3F));
        t[3] = (char) (0x80 | (cp & 0x3F));
        k = 4;
    }
    return append_bytes(out, t, k);
}

/* out may be NULL: the string is then only checked. Unescaped runs are
 * appended in one piece, escapes one by one. */
static int string(jp *j, struct dsc$descriptor *out)
{
    size_t run;
    if (j->i >= j->n || j->p[j->i] != '"') return 0;
    j->i++;
    run = j->i;
    for (;;) {
        unsigned char c;
        if (j->i >= j->n) return 0;
        c = j->p[j->i];
        if (c == '"' || c == '\\') {
            if (out && j->i > run && !append_bytes(out, j->p + run, j->i - run)) return 0;
            if (c == '"') { j->i++; return 1; }
            j->i++;
            if (j->i >= j->n) return 0;
            c = j->p[j->i++];
            {
                char e = 0;
                unsigned cp;
                switch (c) {
                case '"': e = '"'; break;
                case '\\': e = '\\'; break;
                case '/': e = '/'; break;
                case 'b': e = '\b'; break;
                case 'f': e = '\f'; break;
                case 'n': e = '\n'; break;
                case 'r': e = '\r'; break;
                case 't': e = '\t'; break;
                case 'u':
                    if (!hex4(j, &cp)) return 0;
                    /* a surrogate must come as a high/low pair; a lone one
                     * cannot be represented in UTF-8 */
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        unsigned lo;
                        if (j->n - j->i < 6 || j->p[j->i] != '\\' || j->p[j->i + 1] != 'u') return 0;
                        j->i += 2;
                        if (!hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF) return 0;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return 0;
                    }
                    if (cp == 0) return 0;        /* NUL inside a value: refused */
                    if (out && !add_utf8(out, cp)) return 0;
                    run = j->i;
                    continue;
                default:
                    return 0;
                }
                if (out && !append_bytes(out, &e, 1)) return 0;
                run = j->i;
            }
            continue;
        }
        if (c < 0x20) return 0;                   /* raw control character */
        j->i++;
    }
}

static int number(jp *j, json_val *v)
{
    int neg = 0, integral = 1, ok = 1;
    uint64_t mag = 0;
    if (j->i < j->n && j->p[j->i] == '-') { neg = 1; j->i++; }
    if (j->i >= j->n) return 0;
    if (j->p[j->i] == '0') {
        j->i++;
    } else if (j->p[j->i] >= '1' && j->p[j->i] <= '9') {
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9') {
            unsigned d = (unsigned) (j->p[j->i] - '0');
            if (mag > (UINT64_MAX - d) / 10u) ok = 0;
            else mag = mag * 10u + d;
            j->i++;
        }
    } else {
        return 0;
    }
    if (j->i < j->n && j->p[j->i] == '.') {
        integral = 0;
        j->i++;
        if (j->i >= j->n || j->p[j->i] < '0' || j->p[j->i] > '9') return 0;
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9') j->i++;
    }
    if (j->i < j->n && (j->p[j->i] == 'e' || j->p[j->i] == 'E')) {
        integral = 0;
        j->i++;
        if (j->i < j->n && (j->p[j->i] == '+' || j->p[j->i] == '-')) j->i++;
        if (j->i >= j->n || j->p[j->i] < '0' || j->p[j->i] > '9') return 0;
        while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9') j->i++;
    }
    if (v) {
        v->type = J_NUM;
        v->is_int = integral && ok && mag <= (neg ? (uint64_t) INT64_MAX + 1u : (uint64_t) INT64_MAX);
        if (v->is_int)
            v->num = neg ? (mag == (uint64_t) INT64_MAX + 1u ? INT64_MIN : -(int64_t) mag) : (int64_t) mag;
    }
    return 1;
}

static int lit(jp *j, const struct dsc$descriptor *w)
{
    size_t n = w->dsc$w_length;
    if (j->n - j->i < n || !mem_eq(j->p + j->i, w->dsc$a_pointer, n)) return 0;
    j->i += n;
    return 1;
}

static int value(jp *j, int depth, json_val *v);

static int object(jp *j, int depth, json_cb cb, void *ctx)
{
    if (depth > MAX_DEPTH) return 0;
    j->i++;                                       /* '{' */
    ws(j);
    if (j->i < j->n && j->p[j->i] == '}') { j->i++; return 1; }
    for (;;) {
        $DESCRIPTOR_D(key);
        json_val v;
        int ok;
        ws(j);
        if (!string(j, cb ? &key : NULL)) { str$free1_dx(&key); return 0; }
        ws(j);
        if (j->i >= j->n || j->p[j->i] != ':') { str$free1_dx(&key); return 0; }
        j->i++;
        ws(j);
        dsc_init(&v.str);
        v.type = J_NULL;
        v.is_int = 0;
        v.num = 0;
        ok = value(j, depth, cb ? &v : NULL);
        if (ok && cb) ok = cb(ctx, &key, &v);
        str$free1_dx(&key);
        str$free1_dx(&v.str);
        if (!ok) return 0;
        ws(j);
        if (j->i >= j->n) return 0;
        if (j->p[j->i] == ',') { j->i++; continue; }
        if (j->p[j->i] == '}') { j->i++; return 1; }
        return 0;
    }
}

static int array(jp *j, int depth)
{
    if (depth > MAX_DEPTH) return 0;
    j->i++;                                       /* '[' */
    ws(j);
    if (j->i < j->n && j->p[j->i] == ']') { j->i++; return 1; }
    for (;;) {
        ws(j);
        if (!value(j, depth, NULL)) return 0;
        ws(j);
        if (j->i >= j->n) return 0;
        if (j->p[j->i] == ',') { j->i++; continue; }
        if (j->p[j->i] == ']') { j->i++; return 1; }
        return 0;
    }
}

/* v == NULL: validate only (nested values, array elements) */
static int value(jp *j, int depth, json_val *v)
{
    static const $DESCRIPTOR(k_true, "true");
    static const $DESCRIPTOR(k_false, "false");
    static const $DESCRIPTOR(k_null, "null");
    unsigned char c;
    if (j->i >= j->n) return 0;
    c = j->p[j->i];
    switch (c) {
    case '{':
        if (v) v->type = J_OBJ;
        return object(j, depth + 1, NULL, NULL);
    case '[':
        if (v) v->type = J_ARR;
        return array(j, depth + 1);
    case '"':
        if (v) v->type = J_STR;
        return string(j, v ? &v->str : NULL);
    case 't':
        if (v) v->type = J_TRUE;
        return lit(j, &k_true);
    case 'f':
        if (v) v->type = J_FALSE;
        return lit(j, &k_false);
    case 'n':
        if (v) v->type = J_NULL;
        return lit(j, &k_null);
    default:
        return number(j, v);
    }
}

int json_members(const unsigned char *p, size_t n, json_cb cb, void *ctx)
{
    jp j;
    j.p = p;
    j.n = n;
    j.i = 0;
    /* a UTF-8 byte order mark is tolerated: some hosts send one */
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) j.i = 3;
    if (!utf8_valid(p + j.i, n - j.i)) return 0;
    ws(&j);
    if (j.i >= j.n || p[j.i] != '{') return 0;
    if (!object(&j, 1, cb, ctx)) return 0;
    ws(&j);
    return j.i == j.n;                    /* nothing may follow the object */
}
