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
 * viewer.h - Online Viewers: documents opened by their address
 *
 * Besides serving WOPI hosts, Office Online Server shows documents that
 * live on a web server or a file share: the browser opens
 * /op/view.aspx?src=<address> (embed.aspx for a page that embeds the
 * document) and the server fetches the file itself. Its start page builds
 * these links. The same URLs are used here, so links made for an Office
 * Online Server keep working.
 *
 * Fetching on behalf of anyone who can reach the server is server-side
 * request forgery by design: the server could be made to read from
 * internal addresses its users cannot reach, and a UNC path makes Windows
 * log on to the named server with the machine's credentials, which a
 * hostile server can relay (NTLM relay). Hence:
 *   - off unless OnlineViewerHosts lists the hosts documents may come
 *     from (OOS has one switch, OpenFromUrlEnabled, and then any host);
 *   - the address must name one of them. URLs go through the same strict
 *     parser as WOPISrc, and the HTTP client's address checks apply; UNC
 *     paths get a strict syntax of their own (unc_check);
 *   - URL fetches are anonymous: no credentials, no cookies, no redirects;
 *   - the file name must have a supported extension, and the content must
 *     match it before LibreOffice sees it (as for WOPI documents).
 */
#ifndef WOPI_VIEWER_H
#define WOPI_VIEWER_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "url.h"
#include "config.h"

enum { VSRC_URL = 1, VSRC_UNC = 2 };

/* viewer_check() results */
enum { V_OK = 0, V_OFF, V_SYNTAX, V_SCHEME, V_HOST, V_TYPE };

#define VSRC_MAX 2048            /* longest address accepted (bytes)      */

typedef struct vsrc {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    int   kind;                     /* VSRC_URL or VSRC_UNC                */
    struct dsc$descriptor server;   /* URL host or UNC server, lower case  */
    int   server_ip;                /* 4 / 6 for an IP literal, else 0     */
    struct dsc$descriptor filename; /* last path component, decoded        */
    struct dsc$descriptor ext;      /* lower case, without the dot         */
    int   app;                      /* APP_WORD ... (config.h)             */
} vsrc;                             /* strings: class D, owned by the vsrc */
#define vsrc_BID BLK$K_VSRC

void vsrc_init(vsrc *v);
void vsrc_free(vsrc *v);

/* An address as people paste it, in the form it is checked, stored and
 * linked: in http(s) addresses blanks become %20, as a browser's address
 * bar does it ("Shared Documents/Q3 Report.docx"). Nothing else is
 * changed; UNC paths stay as they are (blanks are part of the name).
 * out and src must be different strings; STR$ status. */
unsigned int viewer_normalize(struct dsc$descriptor *out, const struct dsc$descriptor *src);

/* Can this (normalized) address be opened? V_OK, or the reason why not;
 * why gets a detail for the log. */
int  viewer_check(const config *c, const struct dsc$descriptor *src, vsrc *v, struct dsc$descriptor *why);
/* the message for the user (start page, error page): the number of its
 * text (uitext.h), to be shown in the page's language */
unsigned viewer_reason(int rc);

/* <ExternalUrl>/op/view.aspx?src=<src percent-encoded> (embed.aspx);
 * STR$ status */
unsigned int viewer_link(struct dsc$descriptor *out, const config *c, const struct dsc$descriptor *src,
                         int embed);
/* the <iframe> code for a web page, as text; the caller escapes it for
 * HTML when it shows it. STR$ status. */
unsigned int viewer_embed_code(struct dsc$descriptor *out, const config *c, int lang, const struct dsc$descriptor *src,
                               const struct dsc$descriptor *title);

/*
 * UNC syntax: \\server\share\path\file - exported for the unit tests.
 * server receives the server name in lower case, file the last component.
 * 1 if acceptable; 0 and a reason in why otherwise.
 */
int  unc_check(const struct dsc$descriptor *src, struct dsc$descriptor *server, int *server_ip,
               struct dsc$descriptor *file, struct dsc$descriptor *why);

#endif
