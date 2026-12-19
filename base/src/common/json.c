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
    const struct dsc64$descriptor *doc;   /* the document, as it was passed */
    const unsigned char *p;               /* its bytes, for the cursor ...  */
    size_t n, i;                          /* ... its length, and the cursor */
} jp;

/*
* Function: ws
*
* Description: the four characters RFC 8259 allows between tokens - no others:
*              a form feed or a non-breaking space is not white space in JSON
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       j          jp *      -               IN/OUT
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
static void ws(jp *j)
{
    while (j->i < j->n) {
        unsigned char c = j->p[j->i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        j->i++;
    }
}

/*
* Function: hex4
*
* Description: Reads the four hex digits of a \u escape at the cursor of j into
*              *v. 1, or 0 if fewer than four are left or one is not a hex
*              digit.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       j          jp *        -               IN/OUT
*       v          unsigned *  -               OUT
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

/*
* Function: append_piece
*
* Description: appends a piece (a view) to a class D string; 1 on success. A
*              piece longer than a string can be has an empty view with a
*              failure status from the routine that made it - checked here, so
*              it fails the value instead of being appended as nothing.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       out          dsc$descriptor *  -               IN/OUT
*       view_status  unsigned int      -               IN
*       piece        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or piece
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of out strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int append_piece(struct dsc$descriptor *out, unsigned int view_status, const struct dsc$descriptor *piece)
{
    DSC_IN(out);
    DSC_IN(piece);
    return $VMS_STATUS_SUCCESS(view_status) && $VMS_STATUS_SUCCESS(str$append(out, piece));
}

/*
* Function: add_utf8
*
* Description: A code point as UTF-8, for an escape of four hex digits. The
*              caller has already joined surrogate pairs and refused lone
*              surrogates, so cp is a scalar value and the four branches cover
*              it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       cp         unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of out strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int add_utf8(struct dsc$descriptor *out, unsigned cp)
{
    DSC_IN(out);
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
    {
        struct dsc$descriptor seq;
        return append_piece(out, dsc_view(&seq, t, k), &seq);
    }
}

/*
* Function: string
*
* Description: out may be NULL: the string is then only checked. Unescaped runs
*              are appended in one piece, escapes one by one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       j          jp *              -               IN/OUT
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int string(jp *j, struct dsc$descriptor *out)
{
    DSC_IN_OPT(out);
    size_t run;
    if (j->i >= j->n || j->p[j->i] != '"') return 0;
    j->i++;
    run = j->i;
    for (;;) {
        unsigned char c;
        if (j->i >= j->n) return 0;
        c = j->p[j->i];
        if (c == '"' || c == '\\') {
            if (out && j->i > run) {
                /* the run as a view into the document; one of more than
                 * 65535 bytes is no string value and fails here */
                struct dsc$descriptor plain;
                if (!append_piece(out, dsc64_text(&plain, j->doc, run, j->i - run), &plain)) return 0;
            }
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
                if (out) {
                    struct dsc$descriptor one;
                    if (!append_piece(out, dsc_view(&one, &e, 1), &one)) return 0;
                }
                run = j->i;
            }
            continue;
        }
        if (c < 0x20) return 0;                   /* raw control character */
        j->i++;
    }
}

/*
* Function: number
*
* Description: A JSON number by the grammar of RFC 8259 (no leading zeros,
*              digits after a point and after an exponent), so that "01" or
*              "1." is not accepted as something the host did not write. Only
*              integers are given a value - a fraction or an exponent is parsed
*              and passed over - and a magnitude that does not fit 64 bits
*              makes the number "not an integer" instead of a wrapped one: the
*              multiplication is tested before it is done.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       j          jp *        -               IN/OUT
*       v          json_val *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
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
static int number(jp *j, json_val *v)
{
    BLK_IN_OPT(v, json_val);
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

/*
* Function: lit
*
* Description: 1 and the cursor moved past it if the input at the cursor of j
*              is the literal w (true, false, null); else 0 and the cursor
*              unchanged.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       j          jp *              -               IN/OUT
*       w          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int lit(jp *j, const struct dsc$descriptor *w)
{
    DSC_IN(w);
    size_t n = w->dsc$w_length;
    struct dsc$descriptor here;
    /* the next n bytes of the input as a string of their own, so the
     * comparison is string against string; the length test comes first, so
     * the view never reaches past the input */
    if (j->n - j->i < n) return 0;
    dsc_view(&here, j->p + j->i, n);
    if (str$compare_eql(&here, w) != 0) return 0;
    j->i += n;
    return 1;
}

/*
* Function: json_val_init
*
* Description: Makes v an empty value (J_NULL, no string, no number) with its
*              control block head (dsc.h, "control blocks"), before the parser
*              fills it.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       v          json_val *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: a json_val is a control block, made in one place
*   2026-12-19  Bruli       Claude       raw, empty to begin with
*
* Copyright: (C) Bruli, 2026
*
*/
static void json_val_init(json_val *v)
{
    blk_init(&v->blk, json_val_BID, sizeof *v);
    v->type = J_NULL;
    dsc_init(&v->str);
    v->num = 0;
    v->is_int = 0;
    dsc64_init(&v->raw);
}

static int value(jp *j, int depth, json_val *v);

/*
* Function: object
*
* Description: Parses a JSON object at the cursor of j (the '{' already taken):
*              members "key": value, separated by commas, up to '}'. Each
*              member is reported to cb (with ctx) when one is given; nesting
*              deeper than MAX_DEPTH is refused. 1 for a well-formed object (or
*              one cb stopped), else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       j          jp *      -               IN/OUT
*       depth      int       -               IN
*       cb         json_cb   -               IN
*       ctx        void *    -               IN/OUT
*
* Side effects: Calls cb, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its value made by json_val_init, a control block
*
* Copyright: (C) Bruli, 2026
*
*/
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
        json_val_init(&v);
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

/*
* Function: array
*
* Description: Parses a JSON array at the cursor of j ('[' at the cursor):
*              values separated by commas up to ']', none of them reported.
*              Nesting deeper than MAX_DEPTH is refused. 1 for a well-formed
*              array, else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       j          jp *      -               IN/OUT
*       depth      int       -               IN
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

/*
* Function: value
*
* Description: Parses one JSON value at the cursor of j; with v, also its type
*              (and the text of a string, or the number) into v; with v NULL
*              only validates it (nested values, array elements). depth counts
*              the nesting for MAX_DEPTH. 1 if well-formed, else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       j          jp *        -               IN/OUT
*       depth      int         -               IN
*       v          json_val *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-19  Bruli       Claude       The value's own text (raw), for a nested document
*
* Copyright: (C) Bruli, 2026
*
*/
static int value(jp *j, int depth, json_val *v)
{
    BLK_IN_OPT(v, json_val);
    static const $DESCRIPTOR(k_true, "true");
    static const $DESCRIPTOR(k_false, "false");
    static const $DESCRIPTOR(k_null, "null");
    size_t start = j->i;                  /* where the value's text begins (raw) */
    unsigned char c;
    int ok;
    if (j->i >= j->n) return 0;
    c = j->p[j->i];
    switch (c) {
    case '{':
        if (v) v->type = J_OBJ;
        ok = object(j, depth + 1, NULL, NULL);
        break;
    case '[':
        if (v) v->type = J_ARR;
        ok = array(j, depth + 1);
        break;
    case '"':
        if (v) v->type = J_STR;
        ok = string(j, v ? &v->str : NULL);
        break;
    case 't':
        if (v) v->type = J_TRUE;
        ok = lit(j, &k_true);
        break;
    case 'f':
        if (v) v->type = J_FALSE;
        ok = lit(j, &k_false);
        break;
    case 'n':
        if (v) v->type = J_NULL;
        ok = lit(j, &k_null);
        break;
    default:
        ok = number(j, v);
        break;
    }
    /* the text the value took, as a view of the caller's document: what a
     * nested object or array is read again from (json.h, raw). The cursor
     * only moves forward, so j->i - start is the value's length. */
    if (ok && v) dsc64_part(&v->raw, j->doc, start, j->i - start);
    return ok;
}

/*
* Function: json_members
*
* Description: 1: valid object, every member reported. 0: invalid, or stopped.
*              The document is a 64-bit descriptor (dsc.h): a CheckFileInfo
*              response may be longer than a 32-bit one holds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        dsc64$descriptor *  const           IN
*       cb         json_cb             -               IN
*       ctx        void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if doc is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int json_members(const struct dsc64$descriptor *doc, json_cb cb, void *ctx)
{
    DSC64_IN(doc);
    /* the document's bytes for the parser's cursor: one string, every
     * index of the parser tested against its length (j.n) */
    const unsigned char *p = (const unsigned char *) doc->dsc64$pq_pointer;
    size_t n = p ? (size_t) doc->dsc64$q_length : 0;
    struct dsc64$descriptor text;
    jp j;
    j.doc = doc;
    j.p = p;
    j.n = n;
    j.i = 0;
    /* a UTF-8 byte order mark is tolerated: some hosts send one */
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) j.i = 3;
    dsc64_part(&text, doc, j.i, n - j.i);
    if (!utf8_valid_dx64(&text)) return 0;
    ws(&j);
    if (j.i >= j.n || p[j.i] != '{') return 0;
    if (!object(&j, 1, cb, ctx)) return 0;
    ws(&j);
    return j.i == j.n;                    /* nothing may follow the object */
}

/* what an element's members are reported with: the caller's callback and
 * context, and the index of the element being read */
typedef struct {
    json_elem_cb cb;
    void        *ctx;
    uint32_t     index;
} elem_ctx;

/*
* Function: elem_member
*
* Description: json_cb for the members of one element: passes them on with its
*              index
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (EnumerateChildren)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int elem_member(void *c, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    elem_ctx *e = (elem_ctx *) c;
    return e->cb(e->ctx, e->index, key, v);
}

/*
* Function: elements
*
* Description: Parses the array at the cursor of j ('[' there): an element that
*              is an object has its members reported (elem_member), any other
*              is checked and passed over. 1 for a well-formed array, else 0.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       j          jp *        -               IN/OUT
*       depth      int         -               IN
*       e          elem_ctx *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (EnumerateChildren)
*
* Copyright: (C) Bruli, 2026
*
*/
static int elements(jp *j, int depth, elem_ctx *e)
{
    if (depth > MAX_DEPTH) return 0;
    j->i++;                                       /* '[' */
    ws(j);
    if (j->i < j->n && j->p[j->i] == ']') { j->i++; return 1; }
    for (;;) {
        ws(j);
        if (j->i < j->n && j->p[j->i] == '{') {
            if (!object(j, depth + 1, elem_member, e)) return 0;
        } else if (!value(j, depth, NULL)) {
            return 0;
        }
        /* the index stops at its largest value rather than wrapping: a
         * host's list is never that long, and a wrapped one would report
         * two elements under one number */
        if (e->index < UINT32_MAX) e->index++;
        ws(j);
        if (j->i >= j->n) return 0;
        if (j->p[j->i] == ',') { j->i++; continue; }
        if (j->p[j->i] == ']') { j->i++; return 1; }
        return 0;
    }
}

/*
* Function: find_elements
*
* Description: Parses the top-level object at the cursor of j ('{' there) and
*              reports the elements of its member want (elements); every other
*              member is checked and passed over. A second member want is
*              refused: which of two lists is the host's would be a guess. 1
*              for a well-formed object.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       j          jp *              -               IN/OUT
*       want       dsc$descriptor *  const           IN
*       e          elem_ctx *        -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if want is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (EnumerateChildren)
*
* Copyright: (C) Bruli, 2026
*
*/
static int find_elements(jp *j, const struct dsc$descriptor *want, elem_ctx *e)
{
    DSC_IN(want);
    int seen = 0;
    j->i++;                                       /* '{' */
    ws(j);
    if (j->i < j->n && j->p[j->i] == '}') { j->i++; return 1; }
    for (;;) {
        $DESCRIPTOR_D(key);
        int ok, match;
        ws(j);
        if (!string(j, &key)) { str$free1_dx(&key); return 0; }
        ws(j);
        if (j->i >= j->n || j->p[j->i] != ':') { str$free1_dx(&key); return 0; }
        j->i++;
        ws(j);
        match = str$compare_eql(&key, want) == 0;
        str$free1_dx(&key);
        if (match && seen++) return 0;
        if (match && j->i < j->n && j->p[j->i] == '[') ok = elements(j, 2, e);
        else ok = value(j, 1, NULL);
        if (!ok) return 0;
        ws(j);
        if (j->i >= j->n) return 0;
        if (j->p[j->i] == ',') { j->i++; continue; }
        if (j->p[j->i] == '}') { j->i++; return 1; }
        return 0;
    }
}

/*
* Function: json_elements
*
* Description: The elements of the array that the top-level member key of the
*              JSON object doc holds: every member of every element that is an
*              object is reported to cb with the element's index (0-based);
*              other elements are checked and passed over. 1 for a valid object
*              (nothing reported if the member is absent or no array); 0 for
*              invalid JSON, the member given twice, or when cb stopped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        dsc64$descriptor *  const           IN
*       key        dsc$descriptor *    const           IN
*       cb         json_elem_cb        -               IN
*       ctx        void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if doc or key
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (EnumerateChildren)
*
* Copyright: (C) Bruli, 2026
*
*/
int json_elements(const struct dsc64$descriptor *doc, const struct dsc$descriptor *key, json_elem_cb cb, void *ctx)
{
    DSC64_IN(doc);
    DSC_IN(key);
    /* the document's bytes for the parser's cursor, as in json_members */
    const unsigned char *p = (const unsigned char *) doc->dsc64$pq_pointer;
    size_t n = p ? (size_t) doc->dsc64$q_length : 0;
    struct dsc64$descriptor text;
    elem_ctx e;
    jp j;
    j.doc = doc;
    j.p = p;
    j.n = n;
    j.i = 0;
    e.cb = cb;
    e.ctx = ctx;
    e.index = 0;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) j.i = 3;
    dsc64_part(&text, doc, j.i, n - j.i);
    if (!utf8_valid_dx64(&text)) return 0;
    ws(&j);
    if (j.i >= j.n || p[j.i] != '{') return 0;
    if (!find_elements(&j, key, &e)) return 0;
    ws(&j);
    return j.i == j.n;                    /* nothing may follow the object */
}

/* what each element of an array document is reported with (json_values):
 * the caller's callback and context */
typedef struct {
    json_value_cb cb;
    void         *ctx;
} values_ctx;

/*
* Function: values
*
* Description: Parses the array at the cursor of j ('[' there) and reports each
*              element to the caller's callback as a value, with its index. 1
*              for a well-formed array every element of which was reported, 0
*              if it is not one or the callback stopped.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       j          jp *          -               IN/OUT
*       e          values_ctx *  -               IN/OUT
*
* Side effects: Calls the callback in e, which the caller passed: what that
*               does is the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (LibreOfficeKit's dialog reports)
*
* Copyright: (C) Bruli, 2026
*
*/
static int values(jp *j, values_ctx *e)
{
    uint32_t index = 0;
    j->i++;                                       /* '[' */
    ws(j);
    if (j->i < j->n && j->p[j->i] == ']') { j->i++; return 1; }
    for (;;) {
        json_val v;
        int ok;
        ws(j);
        json_val_init(&v);
        /* depth 2: the array is the first level, as an object's members
         * are below it (json_members) */
        ok = value(j, 2, &v);
        if (ok) ok = e->cb(e->ctx, index, &v);
        str$free1_dx(&v.str);
        if (!ok) return 0;
        /* stops at its largest value rather than wrapping, as in elements */
        if (index < UINT32_MAX) index++;
        ws(j);
        if (j->i >= j->n) return 0;
        if (j->p[j->i] == ',') { j->i++; continue; }
        if (j->p[j->i] == ']') { j->i++; return 1; }
        return 0;
    }
}

/*
* Function: json_values
*
* Description: The elements of the JSON document doc, which is an array - the
*              raw text of an array member (json.h): each reported to cb with
*              its index, whatever it is. 1 for a valid array every element of
*              which was reported; 0 for invalid JSON, a document that is no
*              array, or when cb stopped.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       doc        dsc64$descriptor *  const           IN
*       cb         json_value_cb       -               IN
*       ctx        void *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if doc is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (LibreOfficeKit's dialog reports)
*
* Copyright: (C) Bruli, 2026
*
*/
int json_values(const struct dsc64$descriptor *doc, json_value_cb cb, void *ctx)
{
    DSC64_IN(doc);
    /* the document's bytes for the parser's cursor, as in json_members;
     * no byte order mark: the text is always a part of another document */
    const unsigned char *p = (const unsigned char *) doc->dsc64$pq_pointer;
    size_t n = p ? (size_t) doc->dsc64$q_length : 0;
    values_ctx e;
    jp j;
    j.doc = doc;
    j.p = p;
    j.n = n;
    j.i = 0;
    e.cb = cb;
    e.ctx = ctx;
    if (!utf8_valid_dx64(doc)) return 0;
    ws(&j);
    if (j.i >= j.n || p[j.i] != '[') return 0;
    if (!values(&j, &e)) return 0;
    ws(&j);
    return j.i == j.n;                    /* nothing may follow the array */
}
