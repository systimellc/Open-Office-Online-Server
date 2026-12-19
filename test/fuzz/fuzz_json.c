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
 * fuzz_json.c - json_members(), the reader of CheckFileInfo (and, through
 * each value's own text, json_values)
 *
 * The one structured document the server reads from outside: what a WOPI
 * host answers to CheckFileInfo. The input is that answer.
 *
 * Apart from "does not crash" the target holds the reader to
 *   - a second reader, written here from RFC 8259 and the rules json.h
 *     adds (the document is one object, UTF-8, at most 32 levels deep, a
 *     byte order mark is tolerated, no NUL in a string): both must accept
 *     and refuse the same documents;
 *   - itself: the same verdict whether or not anybody listens;
 *   - its callback contract: names and strings are well-formed UTF-8
 *     without a NUL, and a callback that says "stop" is not called again.
 */
#include "fuzz.h"
#include "json.h"
#include "text.h"

/* ---- the second reader -------------------------------------------------- */
typedef struct rj { const unsigned char *p; size_t n, i; } rj;

static void r_ws(rj *j)
{
    while (j->i < j->n && (j->p[j->i] == ' ' || j->p[j->i] == '\t' || j->p[j->i] == '\n' || j->p[j->i] == '\r')) j->i++;
}

static int r_hex4(rj *j, unsigned *v)
{
    unsigned k, r = 0;
    for (k = 0; k < 4; k++) {
        int c;
        if (j->i >= j->n) return 0;
        c = j->p[j->i++];
        if (c >= '0' && c <= '9') r = r * 16 + (unsigned) (c - '0');
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') r = r * 16 + (unsigned) ((c | 32) - 'a' + 10);
        else return 0;
    }
    *v = r;
    return 1;
}

static int r_string(rj *j)
{
    if (j->i >= j->n || j->p[j->i] != '"') return 0;
    j->i++;
    while (j->i < j->n) {
        unsigned char c = j->p[j->i++];
        unsigned cp, lo;
        if (c == '"') return 1;
        if (c < 0x20) return 0;                              /* RFC 8259: must be escaped */
        if (c != '\\') continue;
        if (j->i >= j->n) return 0;
        c = j->p[j->i++];
        if (c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't') continue;
        if (c != 'u' || !r_hex4(j, &cp)) return 0;
        if (cp == 0) return 0;                               /* json.h: no NUL in a string */
        if (cp >= 0xDC00 && cp <= 0xDFFF) return 0;          /* a low surrogate on its own */
        if (cp >= 0xD800 && cp <= 0xDBFF) {                  /* a high one needs its low one */
            if (j->n - j->i < 2 || j->p[j->i] != '\\' || j->p[j->i + 1] != 'u') return 0;
            j->i += 2;
            if (!r_hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF) return 0;
        }
    }
    return 0;
}

static int r_digits(rj *j)
{
    size_t at = j->i;
    while (j->i < j->n && j->p[j->i] >= '0' && j->p[j->i] <= '9') j->i++;
    return j->i > at;
}

static int r_number(rj *j)
{
    if (j->i < j->n && j->p[j->i] == '-') j->i++;
    if (j->i >= j->n) return 0;
    if (j->p[j->i] == '0') j->i++;                           /* no leading zeros */
    else if (!r_digits(j)) return 0;
    if (j->i < j->n && j->p[j->i] == '.') {
        j->i++;
        if (!r_digits(j)) return 0;
    }
    if (j->i < j->n && (j->p[j->i] == 'e' || j->p[j->i] == 'E')) {
        j->i++;
        if (j->i < j->n && (j->p[j->i] == '+' || j->p[j->i] == '-')) j->i++;
        if (!r_digits(j)) return 0;
    }
    return 1;
}

static int r_word(rj *j, const char *w)
{
    size_t n = strlen(w);
    if (j->n - j->i < n || memcmp(j->p + j->i, w, n) != 0) return 0;
    j->i += n;
    return 1;
}

/* level: that of the object or array this value would open */
static int r_value(rj *j, int level)
{
    if (j->i >= j->n) return 0;
    switch (j->p[j->i]) {
    case '{':
        if (level > 32) return 0;
        j->i++;
        r_ws(j);
        if (j->i < j->n && j->p[j->i] == '}') { j->i++; return 1; }
        for (;;) {
            r_ws(j);
            if (!r_string(j)) return 0;
            r_ws(j);
            if (j->i >= j->n || j->p[j->i++] != ':') return 0;
            r_ws(j);
            if (!r_value(j, level + 1)) return 0;
            r_ws(j);
            if (j->i >= j->n) return 0;
            if (j->p[j->i] == ',') { j->i++; continue; }
            return j->p[j->i++] == '}';
        }
    case '[':
        if (level > 32) return 0;
        j->i++;
        r_ws(j);
        if (j->i < j->n && j->p[j->i] == ']') { j->i++; return 1; }
        for (;;) {
            r_ws(j);
            if (!r_value(j, level + 1)) return 0;
            r_ws(j);
            if (j->i >= j->n) return 0;
            if (j->p[j->i] == ',') { j->i++; continue; }
            return j->p[j->i++] == ']';
        }
    case '"': return r_string(j);
    case 't': return r_word(j, "true");
    case 'f': return r_word(j, "false");
    case 'n': return r_word(j, "null");
    default:  return r_number(j);
    }
}

static int second_reader(const unsigned char *p, size_t n)
{
    rj j;
    j.p = p;
    j.n = n;
    j.i = (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) ? 3 : 0;
    if (!fz_utf8_ok(p + j.i, n - j.i)) return 0;
    r_ws(&j);
    if (j.i >= j.n || j.p[j.i] != '{') return 0;
    if (!r_value(&j, 1)) return 0;
    r_ws(&j);
    return j.i == j.n;
}

/* ---- the callbacks ------------------------------------------------------ */
typedef struct seen { unsigned members, stop_at, calls_after_stop; int stopped; } seen;

static void check_text(const struct dsc$descriptor *s)
{
    FZ_REQUIRE(fz_utf8_ok((const unsigned char *) s->dsc$a_pointer, s->dsc$w_length),
               "names and strings reach the callback as well-formed UTF-8");
    FZ_REQUIRE(!fz_has_byte(s, 0, 0), "and without a NUL");
}

/* json_value_cb that counts the elements it is given and never stops */
static int count_value(void *ctx, uint32_t index, const json_val *v)
{
    (void) index;
    (void) v;
    (*(unsigned *) ctx)++;
    return 1;
}

/* a value's own text (json.h, raw) is a document of its own: an object
 * that json_members takes, an array that json_values takes - and nothing
 * else is either */
static void check_raw(const json_val *v)
{
    unsigned n = 0;
    FZ_REQUIRE(v->raw.dsc64$q_length > 0, "every value has its own text");
    FZ_REQUIRE(json_members(&v->raw, NULL, NULL) == (v->type == J_OBJ), "an object's text, and only that, is an object");
    FZ_REQUIRE(json_values(&v->raw, count_value, &n) == (v->type == J_ARR), "an array's text, and only that, is an array");
}

static int listen(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    seen *s = (seen *) ctx;
    check_text(key);
    check_raw(v);
    FZ_REQUIRE(v->type >= J_NULL && v->type <= J_ARR, "a value has one of the seven types");
    if (v->type == J_STR) check_text(&v->str);
    else FZ_REQUIRE(v->str.dsc$w_length == 0, "only a string value has a string");
    if (v->type != J_NUM) FZ_REQUIRE(!v->is_int, "only a number is an integer");
    if (s->stopped) s->calls_after_stop++;
    if (s->members == s->stop_at) { s->members++; s->stopped = 1; return 0; }
    s->members++;
    return 1;
}

/* json_elem_cb that counts the members it is given and never stops */
static int count_elem(void *ctx, uint32_t index, const struct dsc$descriptor *key, const json_val *v)
{
    (void) index;
    (void) key;
    (void) v;
    (*(unsigned *) ctx)++;
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    seen all, part;
    int ok, quiet, second;
    fz_setup();
    {
        FZ_BEGIN();
        mem_fill(&all, 0, sizeof all);
        all.stop_at = (unsigned) -1;                         /* never */
        ok = json_members(T64(data, size), listen, &all);
        quiet = json_members(T64(data, size), NULL, NULL);
        second = second_reader(data, size);
        FZ_REQUIRE(ok == 0 || ok == 1, "json_members answers 0 or 1");
        FZ_REQUIRE(ok == quiet, "the same verdict with and without a callback");
        FZ_REQUIRE(ok == second, "the same verdict as the second reader");
        {
            /* the reader of EnumerateChildren walks the same documents: it
             * never takes one json_members refuses, and with a callback
             * that goes on it gives the same verdict - but for a document
             * with two lists of children, which it refuses */
            static const $DESCRIPTOR(k_children, "Children");
            unsigned n = 0;
            int el = json_elements(T64(data, size), &k_children, count_elem, &n);
            FZ_REQUIRE(el == 0 || el == 1, "json_elements answers 0 or 1");
            FZ_REQUIRE(!el || ok, "json_elements takes no document json_members refuses");
        }
        if (ok && all.members) {
            /* stop at one of the members, chosen by the document itself */
            mem_fill(&part, 0, sizeof part);
            part.stop_at = (unsigned) (size * 2654435761u) % all.members;
            FZ_REQUIRE(json_members(T64(data, size), listen, &part) == 0, "a callback that stops makes the answer 0");
            FZ_REQUIRE(part.members == part.stop_at + 1 && part.calls_after_stop == 0,
                       "and is not called again");
        }
        FZ_END();
    }
    return 0;
}
