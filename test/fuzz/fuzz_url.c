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
 * fuzz_url.c - url_parse() and the allow-list of WOPI hosts
 *
 * WOPISrc comes from the browser, and the server answers it with a request
 * of its own to that address. Two functions decide where that request may
 * go: the parser, which must not see another host than the HTTP client
 * will connect to, and the allow-list. Neither can crash usefully; what
 * can go wrong is that they say yes. So this target states, for every
 * address the parser accepts, what url.h promises about the parts, that
 * the parts written out again parse to the same parts, and what the
 * allow-list has to answer - the last worked out a second time here, from
 * the rule as config.h words it.
 */
#include "fuzz.h"
#include "url.h"
#include "config.h"

/* AllowedHosts of the test configuration, and what kind each entry is */
static const struct { const char *host; int ip; } k_allowed[] = {
    { "contoso.com", 0 }, { "sp.example.org", 0 }, { "10.0.0.5", 4 }, { "fd00::5", 6 },
};
static config g_https_only, g_http_too;

static void setup(void)
{
    static int done;
    config *c[2] = { &g_https_only, &g_http_too };
    int i;
    $DESCRIPTOR_D(err);
    if (done) return;
    done = 1;
    fz_setup();
    for (i = 0; i < 2; i++) {
        config_init(c[i]);
        tset(&c[i]->external_url, i ? "http://oos.contoso.com" : "https://oos.contoso.com");
        tset(&c[i]->allowed_hosts, "contoso.com;sp.example.org;10.0.0.5;[fd00::5]");
        tset(&c[i]->lo_program_dir, "/tmp");
        tset(&c[i]->data_dir, "/tmp");
        tset(&c[i]->worker_path, "/bin/true");
        c[i]->allow_http = i;
        FZ_REQUIRE(config_finish(c[i], &err), "the test configuration is accepted");
    }
    str$free1_dx(&err);
}

/* the rule of config.h: the host is an entry, or a subdomain of an entry
 * that is a name; plain http only with AllowHttp */
static int should_be_allowed(const url_t *u, int allow_http)
{
    const char *h = u->host.dsc$a_pointer;
    size_t hl = u->host.dsc$w_length, i;
    if (!u->https && !allow_http) return 0;
    for (i = 0; i < sizeof k_allowed / sizeof k_allowed[0]; i++) {
        size_t el = strlen(k_allowed[i].host);
        if (hl == el && memcmp(h, k_allowed[i].host, el) == 0) return 1;
        if (u->host_is_ip || k_allowed[i].ip) continue;        /* an address has no subdomains */
        if (hl > el + 1 && h[hl - el - 1] == '.' && memcmp(h + hl - el, k_allowed[i].host, el) == 0) return 1;
    }
    return 0;
}

static void check_parts(const url_t *u, const struct dsc$descriptor *in)
{
    const char *h = u->host.dsc$a_pointer;
    size_t i, hl = u->host.dsc$w_length;
    char want[400];
    int n;

    /* what the parser must never have let through, wherever it stood */
    FZ_REQUIRE(!fz_has_byte(in, 0x00, 0x20) && !fz_has_byte(in, 0x7F, 0xFF),
               "an accepted address has no blank, control or non-ASCII byte");
    FZ_REQUIRE(!fz_has_byte(in, '\\', '\\') && !fz_has_byte(in, '#', '#'),
               "an accepted address has no backslash and no fragment");

    FZ_REQUIRE(hl > 0 && hl <= 253, "the host is 1 to 253 bytes long");
    for (i = 0; i < hl; i++) {
        char ch = h[i];
        int digit = ch >= '0' && ch <= '9';
        if (u->host_is_ip == 4) FZ_REQUIRE(digit || ch == '.', "an IPv4 host is digits and dots");
        else if (u->host_is_ip == 6) FZ_REQUIRE(digit || (ch >= 'a' && ch <= 'f') || ch == ':' || ch == '.',
                                                "an IPv6 host is hex digits, colons and dots, in lower case");
        else FZ_REQUIRE(digit || (ch >= 'a' && ch <= 'z') || ch == '-' || ch == '_' || ch == '.',
                        "a host name is lower-case letters, digits, '-', '_' and dots");
    }
    FZ_REQUIRE(u->host_is_ip == 0 || u->host_is_ip == 4 || u->host_is_ip == 6, "host_is_ip is 0, 4 or 6");
    if (u->host_is_ip == 0) FZ_REQUIRE(h[0] != '.' && h[hl - 1] != '.', "a host name neither begins nor ends with a dot");
    FZ_REQUIRE(u->port >= 1 && u->port <= 65535, "the port is 1 to 65535");
    if (!u->port_explicit) FZ_REQUIRE(u->port == (u->https ? 443u : 80u), "without a port, the scheme's port");
    FZ_REQUIRE(u->path.dsc$w_length >= 1 && u->path.dsc$a_pointer[0] == '/', "the path begins with a slash");
    FZ_REQUIRE(!fz_has_byte(&u->path, '?', '?'), "the path ends before the query");

    /* the origin: scheme, host (IPv6 in brackets), the port only when it
     * was given and is not the scheme's own */
    if (u->port_explicit && u->port != (u->https ? 443u : 80u))
        n = snprintf(want, sizeof want, "%s://%s%.*s%s:%u", u->https ? "https" : "http", u->host_is_ip == 6 ? "[" : "",
                     (int) hl, h, u->host_is_ip == 6 ? "]" : "", u->port);
    else
        n = snprintf(want, sizeof want, "%s://%s%.*s%s", u->https ? "https" : "http", u->host_is_ip == 6 ? "[" : "",
                     (int) hl, h, u->host_is_ip == 6 ? "]" : "");
    FZ_REQUIRE(n > 0 && (size_t) n == u->origin.dsc$w_length && memcmp(want, u->origin.dsc$a_pointer, (size_t) n) == 0,
               "the origin is scheme, host and the port that was given");
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct dsc$descriptor in = fz_view(data, size);
    url_t u, again;
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(full);
    setup();
    {
        FZ_BEGIN();
        url_init(&u);
        url_init(&again);
        if (url_parse(&u, &in, &why)) {
            check_parts(&u, &in);
            /* written out and read again: the same address */
            FZ_REQUIRE($VMS_STATUS_SUCCESS(url_full(&full, &u)), "url_full succeeds");
            FZ_REQUIRE(url_parse(&again, &full, &why), "what url_full writes is accepted again");
            FZ_REQUIRE(again.https == u.https && again.host_is_ip == u.host_is_ip && again.port == u.port &&
                       fz_same(&again.host, &u.host) && fz_same(&again.path, &u.path) &&
                       fz_same(&again.query, &u.query) && fz_same(&again.origin, &u.origin),
                       "and has the same parts");
            FZ_REQUIRE(policy_host_allowed(&g_https_only, &u) == should_be_allowed(&u, 0),
                       "the allow-list answers as its rule says (https only)");
            FZ_REQUIRE(policy_host_allowed(&g_http_too, &u) == should_be_allowed(&u, 1),
                       "the allow-list answers as its rule says (AllowHttp)");
            (void) policy_wopisrc_path(&u.path);             /* fuzz_policy.c says what it must answer */
        } else {
            FZ_REQUIRE(why.dsc$w_length > 0, "a refusal comes with its reason");
        }
        url_free(&u);
        url_free(&again);
        str$free1_dx(&why);
        str$free1_dx(&full);
        FZ_END();
    }
    return 0;
}
