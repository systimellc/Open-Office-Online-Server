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
 * fuzz_viewer.c - Online Viewers: the address of a document
 *
 * /op/view.aspx?src=<address> makes the server fetch what the address
 * names - for anyone who can reach the server, without a login. What keeps
 * that from being a way into the network is the check of the address
 * (viewer.h). The input is the address as it arrives in the query.
 *
 * For every address the check accepts, the target states what the fetch
 * that follows relies on: the server is one of OnlineViewerHosts; a UNC
 * path has no component that Windows would resolve to something else (a
 * parent directory, a device, a stream, a drive); the file name is one
 * plain name with a known extension. And it takes the address through the
 * link builder and back: the link the start page shows must be an address
 * of this server that carries the document's address unchanged.
 */
#include "fuzz.h"
#include "viewer.h"
#include "text.h"
#include "uitext.h"

static config g_https, g_http;

static void setup(void)
{
    static int done;
    config *c[2] = { &g_https, &g_http };
    int i;
    $DESCRIPTOR_D(err);
    if (done) return;
    done = 1;
    fz_setup();
    for (i = 0; i < 2; i++) {
        config_init(c[i]);
        tset(&c[i]->external_url, "https://oos.contoso.com");
        tset(&c[i]->allowed_hosts, "contoso.com");
        tset(&c[i]->viewer_hosts, "fileserver;docs.contoso.com;10.1.2.3");
        tset(&c[i]->lo_program_dir, "/tmp");
        tset(&c[i]->data_dir, "/tmp");
        tset(&c[i]->worker_path, "/bin/true");
        c[i]->viewer_http = i;
        FZ_REQUIRE(config_finish(c[i], &err), "the test configuration is accepted");
    }
    str$free1_dx(&err);
}

static size_t count(const struct dsc$descriptor *d, char ch)
{
    size_t i, n = 0;
    for (i = 0; i < d->dsc$w_length; i++) n += d->dsc$a_pointer[i] == ch;
    return n;
}

/* a UNC path as the fetch may be given it: \\server\share\...\file, every
 * part a plain Windows name */
static void check_unc(const struct dsc$descriptor *a)
{
    const unsigned char *p = (const unsigned char *) a->dsc$a_pointer;
    size_t n = a->dsc$w_length, i = 2, parts = 0;
    FZ_REQUIRE(n >= 5 && p[0] == '\\' && p[1] == '\\', "a UNC path begins with two backslashes");
    while (i <= n) {
        size_t s = i, k;
        while (i < n && p[i] != '\\') i++;
        FZ_REQUIRE(i > s, "no empty part in a UNC path");
        FZ_REQUIRE(!(i - s == 1 && p[s] == '.') && !(i - s == 2 && p[s] == '.' && p[s + 1] == '.'),
                   "no part of a UNC path is . or ..");
        for (k = s; k < i; k++) {
            FZ_REQUIRE(p[k] >= 0x20 && p[k] != 0x7F, "no control character in a UNC path");
            /* ':' would name a stream or a drive, '?' and '*' a pattern, '/'
             * is a second separator to Windows */
            FZ_REQUIRE(!strchr("<>:\"/|?*", p[k]), "no character Windows refuses in a name");
        }
        if (parts > 0)                  /* not the server: a name Windows shortens is a second spelling */
            FZ_REQUIRE(p[i - 1] != '.' && p[i - 1] != ' ', "no part ends in a dot or a blank");
        parts++;
        i++;
    }
    FZ_REQUIRE(parts >= 3, "a UNC path has a server, a share and a file");
}

static void check_accepted(const config *c, const struct dsc$descriptor *a, const vsrc *v)
{
    const unsigned char *f = (const unsigned char *) v->filename.dsc$a_pointer;
    size_t i, fl = v->filename.dsc$w_length;
    $DESCRIPTOR_D(ext);
    $DESCRIPTOR_D(link);
    $DESCRIPTOR_D(back);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(code);
    $DESCRIPTOR_D(plain);
    static const $DESCRIPTOR(k_src, "src");
    static const $DESCRIPTOR(k_none, "");
    url_t u;
    int embed;

    FZ_REQUIRE(v->kind == VSRC_URL || v->kind == VSRC_UNC, "an accepted address is a URL or a UNC path");
    FZ_REQUIRE(v->server.dsc$w_length > 0 && !fz_has_byte(&v->server, 'A', 'Z'), "the server is named, in lower case");
    FZ_REQUIRE(policy_viewer_host(c, &v->server, v->server_ip), "the server is one of OnlineViewerHosts");

    FZ_REQUIRE(fl >= 1 && fl <= 255 && fz_utf8_ok(f, fl), "the file name is 1 to 255 bytes of UTF-8");
    for (i = 0; i < fl; i++)
        FZ_REQUIRE(f[i] >= 0x20 && f[i] != 0x7F && f[i] != '/' && f[i] != '\\',
                   "the file name has no control character and no path separator");
    FZ_REQUIRE(v->app != APP_NONE && policy_app_for(&v->filename, &ext) == v->app && fz_same(&ext, &v->ext),
               "the type is the one the file name's extension has");

    url_init(&u);
    if (v->kind == VSRC_UNC) {
        check_unc(a);
    } else {
        FZ_REQUIRE(url_parse(&u, a, &why), "an accepted URL is one the URL parser accepts");
        FZ_REQUIRE(fz_same(&u.host, &v->server), "and its host is the server that was checked");
        FZ_REQUIRE(u.https || c->viewer_http, "plain http only with OnlineViewerHttp");
    }

    /* the link of the start page, and back: an address of this server
     * whose src parameter is the address, byte for byte */
    for (embed = 0; embed < 2; embed++) {
        FZ_REQUIRE($VMS_STATUS_SUCCESS(viewer_link(&link, c, a, embed)), "viewer_link succeeds");
        FZ_REQUIRE(url_parse(&u, &link, &why) && fz_same(&u.origin, &c->ext.origin), "the link is an address of this server");
        FZ_REQUIRE(param_get(&u.query, &k_src, 0, &back) == 1 && fz_same(&back, a), "its src parameter is the address");
    }
    /* the embed code is HTML that people paste into pages: whatever the
     * title is, it must stay text inside its attribute */
    FZ_REQUIRE($VMS_STATUS_SUCCESS(viewer_embed_code(&plain, c, 0, a, &k_none)), "viewer_embed_code succeeds");
    FZ_REQUIRE($VMS_STATUS_SUCCESS(viewer_embed_code(&code, c, 0, a, &v->filename)), "also with a title");
    FZ_REQUIRE(count(&code, '"') == count(&plain, '"') && count(&code, '<') == count(&plain, '<') &&
               count(&code, '>') == count(&plain, '>'), "a title adds no quote and no tag to the embed code");

    url_free(&u);
    str$free1_dx(&ext);
    str$free1_dx(&link);
    str$free1_dx(&back);
    str$free1_dx(&why);
    str$free1_dx(&code);
    str$free1_dx(&plain);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct dsc$descriptor in = fz_view(data, size);
    const config *cfg[2] = { &g_https, &g_http };
    int i;
    setup();
    {
        FZ_BEGIN();
        $DESCRIPTOR_D(a);
        $DESCRIPTOR_D(why);
        $DESCRIPTOR_D(server);
        $DESCRIPTOR_D(file);
        int ip = 0;
        /* as the request handler does: normalize, then check */
        FZ_REQUIRE($VMS_STATUS_SUCCESS(viewer_normalize(&a, &in)), "viewer_normalize succeeds");
        for (i = 0; i < 2; i++) {
            vsrc v;
            int rc;
            vsrc_init(&v);
            rc = viewer_check(cfg[i], &a, &v, &why);
            FZ_REQUIRE(rc >= V_OK && rc <= V_TYPE, "viewer_check answers with one of its results");
            /* the number of a text of the catalog (uitext.c), in English
             * here - the language does not change whether there is one */
            FZ_REQUIRE(ui_text(0, viewer_reason(rc))->dsc$w_length > 0, "every result has a message for the user");
            if (rc == V_OK) check_accepted(cfg[i], &a, &v);
            vsrc_free(&v);
        }
        /* the UNC syntax on its own, as the unit tests call it */
        if (unc_check(&a, &server, &ip, &file, &why)) {
            check_unc(&a);
            FZ_REQUIRE(server.dsc$w_length > 0 && file.dsc$w_length > 0, "an accepted UNC path has a server and a file");
        }
        str$free1_dx(&a);
        str$free1_dx(&why);
        str$free1_dx(&server);
        str$free1_dx(&file);
        FZ_END();
    }
    return 0;
}
