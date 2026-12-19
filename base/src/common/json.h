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
 * json.h - a strict JSON reader for the members of one object
 *
 * The server reads exactly one kind of JSON: the CheckFileInfo response of
 * a WOPI host, an object whose interesting members are strings, numbers
 * and booleans. json_members() validates the whole document (RFC 8259,
 * UTF-8 only, depth <= 32) and reports each top-level member to a
 * callback; nested objects and arrays are checked and passed over.
 */
#ifndef WOPI_JSON_H
#define WOPI_JSON_H

#include "dsc.h"

enum { J_NULL, J_FALSE, J_TRUE, J_NUM, J_STR, J_OBJ, J_ARR };

typedef struct json_val {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    int     type;
    struct dsc$descriptor str;   /* J_STR: the decoded string, class D
                                    (valid in the callback)                */
    int64_t num;       /* J_NUM: the value, if is_int                       */
    int     is_int;    /* J_NUM without fraction/exponent, fits in int64    */
    /* the value's own text in the document, as it stands there - an
     * object from its '{' to its '}', a string with its quotes: a view
     * (dsc64_part) of the caller's document, valid as long as that is.
     * An object or an array is read further by handing raw to
     * json_members, json_elements or json_values: a document nested in
     * another (LibreOfficeKit's dialog reports, {"control": {"entries":
     * [...]}}), each level checked again as the whole was. */
    struct dsc64$descriptor raw;
} json_val;
#define json_val_BID BLK$K_JSON_VAL

/* return 0 from the callback to stop; json_members() then returns 0 */
typedef int (*json_cb)(void *ctx, const struct dsc$descriptor *key, const json_val *v);

/* 1: valid object, every member reported. 0: invalid, or stopped. The
 * document is a 64-bit descriptor (dsc.h): a CheckFileInfo response may be
 * longer than a 32-bit one holds. */
int json_members(const struct dsc64$descriptor *doc, json_cb cb, void *ctx);

/* An array of objects in such a document: EnumerateChildren answers
 * {"Children": [{"Name": ..., "Url": ...}, ...]} (MS-WOPI 3.3.5.4.1). For
 * the top-level member key, if its value is an array, every member of every
 * element that is an object is reported to cb with the element's index
 * (0-based); elements that are not objects are checked and passed over.
 * Return 0 from cb to stop. 1: a valid object (nothing reported if the
 * member is absent or no array); 0: invalid, the member given twice, or
 * stopped. */
typedef int (*json_elem_cb)(void *ctx, uint32_t index, const struct dsc$descriptor *key, const json_val *v);
int json_elements(const struct dsc64$descriptor *doc, const struct dsc$descriptor *key, json_elem_cb cb, void *ctx);

/* The elements of a document that is an array - the raw text of an array
 * member: each element, whatever it is, reported to cb with its index
 * (0-based); an object or an array as J_OBJ or J_ARR with its raw text.
 * Return 0 from cb to stop. 1: a valid array, every element reported; 0:
 * invalid, not an array, or stopped. */
typedef int (*json_value_cb)(void *ctx, uint32_t index, const json_val *v);
int json_values(const struct dsc64$descriptor *doc, json_value_cb cb, void *ctx);

#endif
