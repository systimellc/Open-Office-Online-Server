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
    int     type;
    struct dsc$descriptor str;   /* J_STR: the decoded string, class D
                                    (valid in the callback)                */
    int64_t num;       /* J_NUM: the value, if is_int                       */
    int     is_int;    /* J_NUM without fraction/exponent, fits in int64    */
} json_val;

/* return 0 from the callback to stop; json_members() then returns 0 */
typedef int (*json_cb)(void *ctx, const struct dsc$descriptor *key, const json_val *v);

/* 1: valid object, every member reported. 0: invalid, or stopped. The
 * document is a byte range, not a descriptor: a CheckFileInfo response may
 * be longer than a string can be. */
int json_members(const unsigned char *p, size_t n, json_cb cb, void *ctx);

#endif
