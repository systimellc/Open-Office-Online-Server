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
 * url.h - strict parsing of absolute http(s) URLs
 *
 * Used for WOPISrc (from the browser, i.e. untrusted) and for URLs in the
 * configuration. The parser accepts less than RFC 3986 allows, on purpose:
 * no user-info ("https://a@b/"), no fragment, no raw non-ASCII or control
 * characters, and no numeric host spellings other than a canonical dotted
 * quad - "2130706433", "0x7f.1" or "127.1" all name 127.0.0.1 for the
 * resolver but would slip past a host allow-list that only looks at names.
 */
#ifndef WOPI_URL_H
#define WOPI_URL_H

#include "dsc.h"

typedef struct url_t {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    int      https;
    struct dsc$descriptor host;   /* lower case; IPv6 without the brackets   */
    int      host_is_ip;     /* 4 = IPv4 literal, 6 = IPv6 literal, 0 = name */
    unsigned port;           /* explicit, or 443 / 80                        */
    int      port_explicit;
    struct dsc$descriptor path;   /* "/..." up to '?'; "/" when absent       */
    struct dsc$descriptor query;  /* after '?', may be empty                 */
    struct dsc$descriptor origin; /* "https://host[:port]", port only if
                                     explicit and not the scheme's default  */
} url_t;
#define url_t_BID BLK$K_URL

/* the parts are class D strings, owned by the url_t                      */
void url_init(url_t *u);
void url_free(url_t *u);
/* 1 on success; on failure why (class D) holds a short reason for the log */
int  url_parse(url_t *u, const struct dsc$descriptor *s, struct dsc$descriptor *why);
/* origin + path [+ '?' + query]; STR$ status                              */
unsigned int url_full(struct dsc$descriptor *out, const url_t *u);

#endif
