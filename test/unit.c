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
 * unit.c - unit tests of the portable core (Linux test build)
 */
#define _GNU_SOURCE
#include "dsc.h"
#include "tdsc.h"
#include "buf.h"
#include "text.h"
#include "json.h"
#include "url.h"
#include "config.h"
#include "proof.h"
#include "wopi.h"
#include "viewer.h"
#include "wframe.h"
#include "tile.h"
#include "font.h"
#include "cluster.h"
#include "app.h"
#include "plat.h"
#include "session.h"
#include "version.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>

static int g_n, g_fail;
#define CHECK(c, m) do { g_n++; if (c) printf("  ok   %s\n", m); else { g_fail++; printf("  FAIL %s (%s:%d)\n", m, __FILE__, __LINE__); } } while (0)


static void t_ds(void)
{
    $DESCRIPTOR_D(a);
    $DESCRIPTOR_D(b);
    struct dsc$descriptor v, w, part;
    unsigned char big[200000], ref[200000];
    size_t i;
    uint64_t u;
    unsigned short n65535 = 65535;
    int three = 3;
    printf("== descriptors, STR$ semantics the server relies on, MOVC5 copies\n");
    CHECK(tset(&a, "Hello") && tadd(&a, ", ") && $VMS_STATUS_SUCCESS(dsc_append_u64(&a, 18446744073709551615ULL)) &&
          tis(&a, "Hello, 18446744073709551615"), "STR$COPY_DX/APPEND, dsc_append_u64");
    v = tv("abc");
    w = tv("abc ");
    CHECK(str$compare_eql(&v, &v) == 0 && str$compare_eql(&v, &w) != 0, "STR$COMPARE_EQL is exact (no blank padding)");
    CHECK(str$case_blind_compare(&v, &w) == 0, "STR$CASE_BLIND_COMPARE pads with blanks - hence the length checks");
    {
        /* DEC MCS folds 0xE0-0xFD to 0xC0-0xDD - in UTF-8 those are lead
         * bytes: U+4E00 (E4 B8 80) compares equal to the bytes C4 B8 80.
         * Hence STR$CASE_BLIND_COMPARE only against ASCII constants. */
        struct dsc$descriptor x = tv("\xE4\xB8\x80"), y = tv("\xC4\xB8\x80");
        CHECK(str$case_blind_compare(&x, &y) == 0, "STR$CASE_BLIND_COMPARE folds DEC MCS bytes");
    }
    v = tv("a,b,c");
    w = tv(",");
    CHECK(str$position(&v, &w, NULL) == 2 && str$position(&v, &w, &three) == 4 && dsc_rposition(&v, ',') == 4 &&
          dsc_rposition(&v, ';') == 0, "positions count from 1, 0 = not found");
    dsc_part(&part, &v, 2, 100);
    CHECK(tis(&part, "b,c"), "dsc_part clamps");
    dsc_part(&part, &v, 9, 1);
    CHECK(part.dsc$w_length == 0, "dsc_part beyond the end is empty");
    CHECK(!$VMS_STATUS_SUCCESS(dsc_view(&part, big, 65536)) && part.dsc$w_length == 0, "a view longer than a word refused");
    CHECK(tset(&b, "x") && $VMS_STATUS_SUCCESS(str$get1_dx(&n65535, &a)) && !$VMS_STATUS_SUCCESS(str$append(&a, &b)),
          "STR$APPEND beyond 65535 bytes fails");
    v = tv("12345678901234567890");
    CHECK(dsc_to_u64(&v, &u) && u == 12345678901234567890ULL, "dsc_to_u64");
    v = tv("18446744073709551616");
    CHECK(!dsc_to_u64(&v, &u), "dsc_to_u64 overflow refused");
    str$free1_dx(&a);
    CHECK($VMS_STATUS_SUCCESS(dsc_append_hex(&a, (const unsigned char *) "\x00\xab\xff", 3)) && tis(&a, "00abff"),
          "dsc_append_hex");
    for (i = 0; i < sizeof big; i++) big[i] = (unsigned char) (i * 7 + (i >> 9));
    memcpy(ref, big, sizeof big);
    memmove(ref + 3, ref, 150000);
    mem_move(big + 3, big, 150000);
    CHECK(memcmp(big, ref, sizeof big) == 0, "mem_move 150000 bytes, overlapping upwards");
    memmove(ref, ref + 70001, 100000);
    mem_move(big, big + 70001, 100000);
    CHECK(memcmp(big, ref, sizeof big) == 0, "mem_move 100000 bytes, overlapping downwards");
    mem_fill(big + 1, 0xAB, 140000);
    for (i = 1; i < 140001 && big[i] == 0xAB; i++)
        ;
    CHECK(i == 140001 && big[140001] == ref[140001], "mem_fill exact");
    CHECK(mem_eq_ct("abcd", "abcd", 4) && !mem_eq_ct("abcd", "abce", 4), "constant-time compare");
    str$free1_dx(&a);
    str$free1_dx(&b);
}

static void t_text(void)
{
    static const $DESCRIPTOR(n_wopisrc, "WOPISrc");
    $DESCRIPTOR_D(o);
    struct dsc$descriptor v;
    printf("== encodings\n");
    tset(&o, "");
    b64_append(&o, (const unsigned char *) "foobar", 6, 0);
    CHECK(tis(&o, "Zm9vYmFy"), "base64");
    tset(&o, "");
    b64_append(&o, (const unsigned char *) "fo", 2, 0);
    CHECK(tis(&o, "Zm8="), "base64 padding");
    tset(&o, "");
    b64_append(&o, (const unsigned char *) "\xfb\xff", 2, 1);
    CHECK(tis(&o, "-_8"), "base64url, no padding");
    v = tv("<a href=\"x\">'&'</a>\x01");
    tset(&o, "");
    xml_esc_append(&o, &v);
    CHECK(tis(&o, "&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;?"), "XML escaping, control char replaced");
    v = tv("a b/ä~");
    tset(&o, "");
    url_enc_append(&o, &v);
    CHECK(tis(&o, "a%20b%2F%C3%A4~"), "percent-encoding, upper-case hex");
    v = tv("a%20b+c");
    CHECK($VMS_STATUS_SUCCESS(url_dec(&o, &v, 1)) && tis(&o, "a b c"), "form decoding");
    v = tv("a%2");
    CHECK(!$VMS_STATUS_SUCCESS(url_dec(&o, &v, 0)), "truncated escape refused");
    v = tv("a%00b");
    CHECK(!$VMS_STATUS_SUCCESS(url_dec(&o, &v, 0)), "encoded NUL refused");
    v = tv("x=1&WOPISrc=http%3A%2F%2Fh%2Fw&&y=2");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 1 && tis(&o, "http://h/w"), "param lookup, case-insensitive name");
    v = tv("WOPISrc=a&wopisrc=b");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == -1, "two different WOPISrc values refused");
    v = tv("WOPISrc=a&wopisrc=a");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 1, "repeated identical value accepted");
    v = tv("y=2");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 0, "absent parameter");
    CHECK(utf8_valid((const unsigned char *) "\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80", 9), "valid UTF-8");
    CHECK(!utf8_valid((const unsigned char *) "\xC0\xAF", 2), "overlong refused");
    CHECK(!utf8_valid((const unsigned char *) "\xED\xA0\x80", 3), "surrogate refused");
    CHECK(!utf8_valid((const unsigned char *) "\xE2\x82", 2), "truncated sequence refused");
    str$free1_dx(&o);
}

typedef struct jc { int n; int64_t size; struct dsc$descriptor name; } jc;
static int jcb(void *ctx, const struct dsc$descriptor *k, const json_val *v)
{
    jc *c = (jc *) ctx;
    c->n++;
    if (tis(k, "Size") && v->type == J_NUM && v->is_int) c->size = v->num;
    if (tis(k, "BaseFileName") && v->type == J_STR) (void) TSET_DX(&c->name, &v->str);
    return 1;
}

static int jparse(const char *z, jc *c)
{
    c->n = 0;
    c->size = -1;
    dsc_init(&c->name);
    return json_members((const unsigned char *) z, strlen(z), jcb, c);
}

static void t_json(void)
{
    jc c;
    printf("== JSON\n");
    CHECK(jparse("\xEF\xBB\xBF{\"BaseFileName\":\"a\\u00e4\\ud83d\\ude00.docx\",\"Size\":123,\"x\":[1,{\"y\":null}],\"z\":-1.5e3}", &c) &&
          c.n == 4 && c.size == 123 && tis(&c.name, "a\xC3\xA4\xF0\x9F\x98\x80.docx"), "object, escapes, surrogate pair, BOM");
    str$free1_dx(&c.name);
    CHECK(!jparse("{\"a\":1} x", &c), "trailing data refused");
    CHECK(!jparse("{\"a\":\"\\ud800\"}", &c), "lone surrogate refused");
    CHECK(!jparse("{\"a\":\"x\ty\"}", &c), "raw control character refused");
    CHECK(!jparse("{\"a\":01}", &c), "leading zero refused");
    CHECK(!jparse("{\"a\":\"\\u0000\"}", &c), "NUL in string refused");
    CHECK(!jparse("[1]", &c), "top level must be an object");
    {
        char deep[200];
        int i;
        strcpy(deep, "{\"a\":");
        for (i = 0; i < 40; i++) strcat(deep, "[");
        for (i = 0; i < 40; i++) strcat(deep, "]");
        strcat(deep, "}");
        CHECK(!jparse(deep, &c), "nesting deeper than 32 refused");
    }
    CHECK(!jparse("{\"a\":\"\xC3\x28\"}", &c), "invalid UTF-8 refused");
}

static int up(const char *z, url_t *u)
{
    struct dsc$descriptor s = tv(z);
    $DESCRIPTOR_D(why);
    int r;
    url_init(u);
    r = url_parse(u, &s, &why);
    /* a refused address leaves in u the parts that were parsed before the
     * refusal; whoever called url_parse() frees them, and so must this
     * helper - its callers free only what was accepted */
    if (!r) url_free(u);
    str$free1_dx(&why);
    return r;
}

static void t_url(void)
{
    url_t u;
    printf("== URL parsing\n");
    CHECK(up("https://SP.Contoso.com/_vti_bin/wopi.ashx/files/abc", &u) && u.https && tis(&u.host, "sp.contoso.com") &&
          u.port == 443 && tis(&u.path, "/_vti_bin/wopi.ashx/files/abc") && tis(&u.origin, "https://sp.contoso.com"),
          "SharePoint WOPISrc");
    url_free(&u);
    CHECK(up("https://mail.contoso.com:8443/owa/wopi/files/x@contoso.com/y?a=1", &u) && u.port == 8443 &&
          tis(&u.origin, "https://mail.contoso.com:8443") && tis(&u.query, "a=1"), "port, '@' in the path, query");
    url_free(&u);
    CHECK(up("http://[::1]:80/x", &u) && u.host_is_ip == 6 && tis(&u.host, "::1") && tis(&u.origin, "http://[::1]"), "IPv6 literal");
    url_free(&u);
    CHECK(up("https://10.1.2.3/x", &u) && u.host_is_ip == 4, "IPv4 literal");
    url_free(&u);
    CHECK(!up("https://user@sp.contoso.com/x", &u), "user-info refused");
    CHECK(!up("https://sp.contoso.com/x#f", &u), "fragment refused");
    CHECK(!up("https://2130706433/x", &u), "decimal IP refused");
    CHECK(!up("https://0x7f.1/x", &u), "hex IP refused");
    CHECK(!up("https://127.1/x", &u), "short IP refused");
    CHECK(!up("https://010.0.0.1/x", &u), "octal-looking IP refused");
    CHECK(!up("https://sp.contoso.com./x", &u), "trailing dot refused");
    CHECK(!up("https://sp.contoso.com\\@evil/x", &u), "backslash refused");
    CHECK(!up("https://sp.contoso.com/a b", &u), "space refused");
    CHECK(!up("https://sp.cont\xC3\xB6so.com/", &u), "raw non-ASCII refused");
    CHECK(!up("ftp://h/x", &u), "other schemes refused");
    CHECK(!up("https://h:0/", &u) && !up("https://h:65536/", &u), "port range");
    CHECK(up("HTTPS://h/", &u), "scheme case-insensitive");
    url_free(&u);
}

static void t_policy(void)
{
    config c;
    $DESCRIPTOR_D(err);
    url_t u;
    unsigned char ip[16];
    printf("== configuration and host policy\n");
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com/");
    tset(&c.allowed_hosts, "contoso.com; *.fabrikam.net,sp.example.org");
    tset(&c.lo_program_dir, "/usr/lib/libreoffice/program");
    tset(&c.data_dir, "/tmp");
    tset(&c.worker_path, "/bin/true");
    CHECK(config_finish(&c, &err) && c.nallowed == 3, "config with three allowed hosts");
    CHECK(up("https://sp.contoso.com/x", &u) && policy_host_allowed(&c, &u), "subdomain allowed");
    url_free(&u);
    CHECK(up("https://contoso.com/x", &u) && policy_host_allowed(&c, &u), "domain itself allowed");
    url_free(&u);
    CHECK(up("https://evilcontoso.com/x", &u) && !policy_host_allowed(&c, &u), "suffix without dot refused");
    url_free(&u);
    CHECK(up("https://contoso.com.evil.net/x", &u) && !policy_host_allowed(&c, &u), "prefix trick refused");
    url_free(&u);
    CHECK(up("http://sp.contoso.com/x", &u) && !policy_host_allowed(&c, &u), "plain http refused");
    url_free(&u);
    CHECK(up("https://a.sp.example.org/x", &u) && policy_host_allowed(&c, &u), "subdomain of exact entry");
    url_free(&u);
    {
        /* an address in the list allows that address and nothing that
         * merely ends in it: "evil.10.0.0.5" is a host name */
        static config ci;
        config_init(&ci);
        tset(&ci.external_url, "https://oos.contoso.com/");
        tset(&ci.allowed_hosts, "10.0.0.5;[fd00::5]");
        tset(&ci.viewer_hosts, "10.0.0.5");
        tset(&ci.lo_program_dir, "/usr/lib/libreoffice/program");
        tset(&ci.data_dir, "/tmp");
        tset(&ci.worker_path, "/bin/true");
        CHECK(config_finish(&ci, &err) && ci.nallowed == 2, "config with two addresses as allowed hosts");
        CHECK(up("https://10.0.0.5/x", &u) && policy_host_allowed(&ci, &u), "the listed address is allowed");
        url_free(&u);
        CHECK(up("https://[fd00::5]/x", &u) && policy_host_allowed(&ci, &u), "... and the listed IPv6 address");
        url_free(&u);
        CHECK(up("https://evil.10.0.0.5/x", &u) && u.host_is_ip == 0 && !policy_host_allowed(&ci, &u),
              "a host name that ends in a listed address is refused");
        CHECK(!policy_viewer_host(&ci, &u.host, u.host_is_ip), "... for the Online Viewers as well");
        url_free(&u);
        CHECK(up("https://a.b.10.0.0.5/x", &u) && !policy_host_allowed(&ci, &u), "... however many labels it has");
        url_free(&u);
        CHECK(tis(&ci.frame_ancestors, "https://10.0.0.5 https://[fd00::5]"),
              "CSP frame-ancestors: an address gets no wildcard either");
        config_free(&ci);
    }
    {
        /* the reading view's limit, and the LibreOffice for workbooks, which
         * goes into a command line inside quotes as the other paths do */
        static config cr;
        int ok;
        config_init(&cr);
        tset(&cr.external_url, "https://oos.contoso.com/");
        tset(&cr.allowed_hosts, "contoso.com");
        tset(&cr.lo_program_dir, "/usr/lib/libreoffice/program");
        tset(&cr.data_dir, "/tmp");
        tset(&cr.worker_path, "/bin/true");
        ok = cr.reading_docs == 16 && cr.lo_book_dir.dsc$w_length == 0 && config_finish(&cr, &err);
        cr.reading_docs = 257;
        ok = ok && !config_finish(&cr, &err) && tis(&err, "ReadingViewDocuments must be 0..256");
        cr.reading_docs = 0;
        tset(&cr.lo_book_dir, "C:\\LibreOffice \"25.2\"\\program");
        ok = ok && !config_finish(&cr, &err) && tis(&err, "paths must not contain quotes");
        tset(&cr.lo_book_dir, "C:\\LibreOffice 25.2\\program");
        CHECK(ok && config_finish(&cr, &err),
              "ReadingViewDocuments: 16 by default, 0..256; WorkbookLibreOfficeProgramDir: empty by default, no quotes");
        config_free(&cr);
    }
    CHECK(tis(&c.frame_ancestors, "https://contoso.com https://*.contoso.com https://fabrikam.net https://*.fabrikam.net "
                                 "https://sp.example.org https://*.sp.example.org"), "CSP frame-ancestors list");
    ip[0] = 127; ip[1] = 0; ip[2] = 0; ip[3] = 1;
    CHECK(!policy_ip_allowed(&c, 4, ip), "loopback refused");
    ip[0] = 169; ip[1] = 254; ip[2] = 169; ip[3] = 254;
    CHECK(!policy_ip_allowed(&c, 4, ip), "metadata/link-local refused");
    ip[0] = 10; ip[1] = 1;
    CHECK(policy_ip_allowed(&c, 4, ip), "private range allowed");
    memset(ip, 0, 16); ip[10] = 0xFF; ip[11] = 0xFF; ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "IPv4-mapped loopback refused");
    memset(ip, 0, 16); ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "::1 refused");
    ip[0] = 0xFE; ip[1] = 0x80; ip[15] = 5;
    CHECK(!policy_ip_allowed(&c, 6, ip), "fe80::/10 refused");
    /* the same IPv4 addresses in the other IPv6 forms that carry one */
    memset(ip, 0, 16); ip[1] = 0x64; ip[2] = 0xFF; ip[3] = 0x9B; ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "64:ff9b::127.0.0.1 (NAT64) refused");
    ip[12] = 169; ip[13] = 254; ip[14] = 169; ip[15] = 254;
    CHECK(!policy_ip_allowed(&c, 6, ip), "64:ff9b::169.254.169.254 refused");
    ip[12] = 10; ip[13] = 1; ip[14] = 2; ip[15] = 3;
    CHECK(policy_ip_allowed(&c, 6, ip), "64:ff9b::10.1.2.3 allowed, as 10.1.2.3 is");
    memset(ip, 0, 16); ip[0] = 0x20; ip[1] = 0x02; ip[2] = 127; ip[5] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "2002:7f00:1:: (6to4 to 127.0.0.1) refused");
    ip[2] = 169; ip[3] = 254; ip[4] = 169; ip[5] = 254;
    CHECK(!policy_ip_allowed(&c, 6, ip), "2002:a9fe:a9fe:: (6to4 to 169.254.169.254) refused");
    ip[2] = 192; ip[3] = 0; ip[4] = 2; ip[5] = 7;
    CHECK(policy_ip_allowed(&c, 6, ip), "2002:c000:207:: (6to4 to a public address) allowed");
    memset(ip, 0, 16); ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "::127.0.0.1 (IPv4-compatible) refused");
    ip[12] = 10; ip[13] = 1;
    CHECK(!policy_ip_allowed(&c, 6, ip), "::10.1.0.1 refused: nothing has such an address");
    memset(ip, 0, 16);
    CHECK(!policy_ip_allowed(&c, 6, ip), ":: refused");
    memset(ip, 0, 16); ip[0] = 0x20; ip[1] = 0x01; ip[2] = 0x0d; ip[3] = 0xb8; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, ip), "an ordinary global IPv6 address allowed");
    memset(ip, 0, 16); ip[0] = 0xFD; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, ip), "a unique local IPv6 address (fd00::/8) allowed, like a private IPv4 one");
    c.allow_loopback = 1;
    memset(ip, 0, 16); ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, ip), "::1 allowed with AllowLoopbackHosts (tests)");
    memset(ip, 0, 16); ip[1] = 0x64; ip[2] = 0xFF; ip[3] = 0x9B; ip[12] = 127; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, ip), "... and so is 127.0.0.1 in any of its forms");
    c.allow_loopback = 0;
    {
        /* WOPISrc: only the address of a WOPI file */
        static const char *good[] = {
            "/_vti_bin/wopi.ashx/files/8c2f6a1d0b7e4c0f9a3d5e6f7a8b9c0d",
            "/sites/team/_vti_bin/wopi.ashx/files/abc",
            "/owa/user@contoso.com/wopi/files/@/owaatt",
            "/DataCollabWeb/wopi/files/42",
            "/wopi/files/x",
            "/WOPI/Files/x",
            "/index.php/apps/richdocuments/wopi/files/17_oc1/contents",
        };
        static const char *bad[] = {
            "/",
            "/_layouts/15/start.aspx",
            "/wopi/files",                       /* no id                          */
            "/wopi/files/",
            "/files/abc",                        /* no wopi segment before          */
            "/mywopi/files/abc",                 /* does not begin with wopi        */
            "/wopi/folders/abc",
            "/wopi/x/files/abc",                 /* files does not follow directly  */
            "/wopi/files/../../_layouts/15/x.aspx",
            "/wopi/files/a/./b",
            "/wopi/files/a/%2e%2e/b",
            "/wopi/files/a/.%2E/b",
            "/wopi/files/a%2Fb",
            "/wopi/files/a%5cb",
            "/x/..%2f/wopi/files/a",
            "wopi/files/x",                      /* not a path                     */
        };
        unsigned k;
        int ok = 1;
        for (k = 0; k < sizeof good / sizeof good[0]; k++) {
            struct dsc$descriptor v = tv(good[k]);
            if (!policy_wopisrc_path(&v)) { ok = 0; printf("       not accepted: %s\n", good[k]); }
        }
        CHECK(ok, "WOPISrc paths of SharePoint, Exchange, Skype for Business and others accepted");
        ok = 1;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            struct dsc$descriptor v = tv(bad[k]);
            if (policy_wopisrc_path(&v)) { ok = 0; printf("       not refused: %s\n", bad[k]); }
        }
        CHECK(ok, "other paths refused: no wopi.../files/<id>, dot segments, hidden slashes");
    }
    {
        struct dsc$descriptor f = tv("Report.Final.DOCX");
        $DESCRIPTOR_D(e);
        CHECK(policy_app_for(&f, &e) == APP_WORD && tis(&e, "docx"), "extension lookup");
        f = tv("tool.exe");
        CHECK(policy_app_for(&f, &e) == APP_NONE, "unsupported extension");
        str$free1_dx(&e);
    }
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com/wopi");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err), "ExternalUrl with a path refused");
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "http://oos.contoso.com");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err), "plain http ExternalUrl refused");
    config_free(&c);
    /* what a tile request, a key and a mouse event may be (wframe.h): the
     * bounds themselves, and the numbers that would wrap if they were
     * narrowed or multiplied before being checked */
    CHECK(wf_tile_ok(0, 0, 3840, 3840, 256, 256) && wf_tile_ok(0, 0, 7680, 7680, 1024, 1024) &&
          wf_tile_ok(WF_COORD_MAX, WF_COORD_MAX, 15, 15, 1, 1),
          "a tile as the page asks for it, the largest one, and one at the far end are taken");
    CHECK(!wf_tile_ok(0, 0, 1, 1, 4096, 4096) && !wf_tile_ok(0, 0, 1, 1, 1024, 1024) &&
          !wf_tile_ok(0, 0, 15360, 15360, 1025, 1024) && !wf_tile_ok(0, 0, 15360, 15360, 1024, 1025) &&
          !wf_tile_ok(0, 0, 0, 0, 0, 0) && !wf_tile_ok(0, 0, 15, 15, 0, 1),
          "the tile that ended the worker - one twip on 4096 pixels - is refused, as is any side over 1024 or of 0");
    CHECK(wf_tile_ok(0, 0, 1920, 1920, 1024, 1024) && !wf_tile_ok(0, 0, 1919, 1920, 1024, 1024) &&
          !wf_tile_ok(0, 0, 1920, 1919, 1024, 1024) && wf_tile_ok(0, 0, 1536000, 1536000, 1024, 1024) &&
          !wf_tile_ok(0, 0, 1536001, 1536000, 1024, 1024) && !wf_tile_ok(0, 0, 1536000, 1536001, 1024, 1024),
          "the zoom of a tile is bounded at 800 % and at 1 %, in each direction");
    CHECK(!wf_tile_ok((uint64_t) WF_COORD_MAX + 1, 0, 15, 15, 1, 1) && !wf_tile_ok(0, (uint64_t) WF_COORD_MAX + 1, 15, 15, 1, 1) &&
          !wf_tile_ok(0xFFFFFFFF00000000ull, 0, 15, 15, 1, 1) && !wf_tile_ok(0, 0, 0x2000000000000000ull, 15, 1, 1) &&
          !wf_tile_ok(0, 0, 15, 0xFFFFFFFFFFFFFFFFull, 1, 1) && !wf_tile_ok(0, 0, 15, 15, 0x100000001ull, 1),
          "positions and sizes that only fit after wrapping around are refused");
    CHECK(wf_key_ok(WF_KIND_TEXT, 0, 'a', 0) && wf_key_ok(WF_KIND_TEXT, 1, 0x10FFFF, 0) && wf_key_ok(WF_KIND_TEXT, 0, 0, 0x0FFF) &&
          !wf_key_ok(WF_KIND_TEXT, 2, 'a', 0) && !wf_key_ok(WF_KIND_TEXT, 0, 0x110000, 0) && !wf_key_ok(WF_KIND_TEXT, 0, 0xD800, 0) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0xDFFF, 0) && wf_key_ok(WF_KIND_TEXT, 0, 0xE000, 0) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0, 0x1000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 0x2000 | 1280) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0x100000061ull, 0),
          "a key is a character or a key code, without half a surrogate pair; a modifier alone or Ctrl with Return is none");
    CHECK(wf_key_ok(WF_KIND_TEXT, 0, 0, 1280 | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_SHEET, 0, 0, 1282 | WF_KEY_SHIFT) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, 1280 | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 1282 | WF_KEY_SHIFT | WF_KEY_CTRL) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 'x', 1280 | WF_KEY_SHIFT) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 1283 | WF_KEY_SHIFT),
          "Return and Tab may come with Shift - and with nothing else, and Backspace not at all");
    CHECK(wf_key_ok(WF_KIND_SHEET, 0, 0, WF_KEY_F2) && !wf_key_ok(WF_KIND_TEXT, 0, 0, WF_KEY_F2) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, 768) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 793) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 779) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, WF_KEY_F2 | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_TEXT, 0, 0, 767) &&
          wf_key_ok(WF_KIND_TEXT, 0, 0, 794) && !wf_key_ok(WF_KIND_SLIDES, 0, 0, WF_KEY_F2),
          "of the function keys only F2 in a spreadsheet passes - it edits the cell");
    CHECK(wf_client_ok(512, 7680, 0, 0, 20000, 9000) && wf_client_ok(256, 480, 100, 200, 1, 1) &&
          !wf_client_ok(256, 480, 100, 200, 0, 1) && !wf_client_ok(256, 480, 100, 200, 1, 0) &&
          !wf_client_ok(512, 479, 0, 0, 1, 1) && !wf_client_ok(512, 768001, 0, 0, 1, 1) && !wf_client_ok(0, 15, 0, 0, 1, 1) &&
          !wf_client_ok(1025, 15375, 0, 0, 1, 1) && !wf_client_ok(512, 7680, WF_COORD_MAX, 0, 1, 1) &&
          wf_client_ok(512, 7680, WF_COORD_MAX - 1, 0, 1, 1) && !wf_client_ok(512, 7680, 0, 0x100000000ull, 1, 1) &&
          !wf_client_ok(512, 7680, 0, 0, 0xFFFFFFFFFFFFFFFFull, 2),
          "a spreadsheet's zoom is a tile's, and its area lies within what a document can have");
    CHECK(wf_mouse_ok(0, 10, 10, 1, 1, 0) && wf_mouse_ok(1, 10, 10, 3, 1, 0) && wf_mouse_ok(2, 10, 10, 1, 0, 0) &&
          !wf_mouse_ok(3, 10, 10, 1, 1, 0) && !wf_mouse_ok(0, 10, 10, 0, 1, 0) && !wf_mouse_ok(0, 10, 10, 4, 1, 0) &&
          !wf_mouse_ok(0, 10, 10, 1, 0, 0) && !wf_mouse_ok(0, 10, 10, 1, 2, 0) && !wf_mouse_ok(0, 10, 10, 1, 4, 0) &&
          !wf_mouse_ok(0, 10, 10, 1, 1, 8192) && !wf_mouse_ok(0, (uint64_t) WF_COORD_MAX + 1, 10, 1, 1, 0) &&
          !wf_mouse_ok(0, 10, 0x100000000ull, 1, 1, 0),
          "a mouse event is a click or a move with the left button, up to three times, and not with Ctrl");
    /* The keyed hash a lock id is made with (plat_hmac_sha256). On Windows
     * it is the system's; what runs here is the test platform's own, and
     * these are the test cases 1, 2, 3 and 6 of RFC 4231 - a short key, a
     * key shorter than the digest, data longer than a block and a key
     * longer than a block. */
    {
        static const struct { const char *key; size_t klen; const char *data; size_t n; const char *hex; } tc[] = {
            { "\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b", 20, "Hi There", 8,
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7" },
            { "Jefe", 4, "what do ya want for nothing?", 28,
              "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843" },
            { NULL, 20, NULL, 50, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe" },
            { NULL, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54,
              "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54" } };
        unsigned char aa[131], dd[50], mac[32];
        char hex[65];
        size_t i, k;
        int good = 0;
        memset(aa, 0xaa, sizeof aa);
        memset(dd, 0xdd, sizeof dd);
        for (i = 0; i < sizeof tc / sizeof tc[0]; i++) {
            if (!plat_hmac_sha256(tc[i].key ? (const void *) tc[i].key : (const void *) aa, tc[i].klen,
                                  tc[i].data ? (const void *) tc[i].data : (const void *) dd, tc[i].n, mac))
                continue;
            for (k = 0; k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", mac[k]);
            if (strcmp(hex, tc[i].hex) == 0) good++;
        }
        CHECK(good == 4, "HMAC-SHA-256 of the test platform: four test cases of RFC 4231");
    }
    /* the formats of editing (wframe.h): what the worker can save, and
     * the part of it that is offered */
    {
        static const $DESCRIPTOR(docx, "docx"); static const $DESCRIPTOR(odt, "odt");
        static const $DESCRIPTOR(xlsx, "xlsx"); static const $DESCRIPTOR(odp, "odp");
        static const $DESCRIPTOR(rtf, "rtf"); static const $DESCRIPTOR(doc, "doc");
        static const $DESCRIPTOR(docm, "docm"); static const $DESCRIPTOR(pdf, "pdf");
        static const $DESCRIPTOR(upper, "DOCX"); static const $DESCRIPTOR(longer, "docxx");
        static const $DESCRIPTOR(shorter, "doc"); static const $DESCRIPTOR(none, "");
        static const $DESCRIPTOR(f_docx, "MS Word 2007 XML"); static const $DESCRIPTOR(f_odt, "writer8");
        static const $DESCRIPTOR(f_docm, "MS Word 2007 XML VBA");
        const struct dsc$descriptor *f = wf_save_filter(&docx), *g = wf_save_filter(&odt), *m = wf_save_filter(&docm);
        CHECK(f && g && m && str$compare_eql(f, &f_docx) == 0 && str$compare_eql(g, &f_odt) == 0 &&
              str$compare_eql(m, &f_docm) == 0 && wf_editable(&docx) && wf_editable(&odt) && wf_editable(&docm) &&
              wf_editable(&upper),
              "docx, docm and odt are saved with their filters - docm with the one that keeps the macros - and "
              "editing is offered for them");
        static const $DESCRIPTOR(ods, "ods"); static const $DESCRIPTOR(xlsm, "xlsm");
        static const $DESCRIPTOR(f_xlsx, "Calc MS Excel 2007 XML"); static const $DESCRIPTOR(f_ods, "calc8");
        const struct dsc$descriptor *x = wf_save_filter(&xlsx), *o = wf_save_filter(&ods);
        CHECK(x && o && str$compare_eql(x, &f_xlsx) == 0 && str$compare_eql(o, &f_ods) == 0 && wf_editable(&xlsx) &&
              wf_editable(&ods) && !wf_editable(&xlsm) && !wf_save_filter(&xlsm),
              "xlsx and ods are saved with Calc's filters and are offered for editing (of one sheet); xlsm is not");
        CHECK(wf_save_filter(&odp) && !wf_editable(&odp),
              "presentations could be saved, and are not offered: the editor shows one slide");
        CHECK(wf_ext_kind(&docx) == WF_KIND_TEXT && wf_ext_kind(&docm) == WF_KIND_TEXT && wf_ext_kind(&odt) == WF_KIND_TEXT &&
              wf_ext_kind(&xlsx) == WF_KIND_SHEET && wf_ext_kind(&ods) == WF_KIND_SHEET && wf_ext_kind(&odp) == -1 &&
              wf_ext_kind(&rtf) == -1 && wf_ext_kind(&none) == -1,
              "a format is edited as the kind of document LibreOffice has to find in it");
        CHECK(!wf_save_filter(&rtf) && !wf_save_filter(&doc) && !wf_save_filter(&pdf) &&
              !wf_editable(&rtf) && !wf_editable(&doc) && !wf_editable(&pdf) &&
              !wf_save_filter(&longer) && !wf_save_filter(&shorter) && !wf_save_filter(&none),
              "what has no filter is not offered: rtf, the binary formats, pdf, and no near miss");
    }
    /* each kind of worker has its own memory limit, and neither may be
     * set so low that LibreOffice cannot start */
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(c.worker_mem_mb == 2048 && c.edit_mem_mb == 2048 && config_finish(&c, &err),
          "both kinds of worker may have 2048 MB unless told otherwise");
    c.edit_mem_mb = 255;
    CHECK(!config_finish(&c, &err) && err.dsc$w_length >= 18 && memcmp(err.dsc$a_pointer, "EditWorkerMemoryMB", 18) == 0,
          "an EditWorkerMemoryMB below 256 is refused, by its name");
    config_free(&c);
    str$free1_dx(&err);
}

static void t_proof(void)
{
    buf b;
    struct dsc$descriptor tok = tv("tok"), url = tv("https://h/wopi/files/1?access_token=tok");
    $DESCRIPTOR_D(v);
    static const unsigned char want[] = {
        0, 0, 0, 3, 't', 'o', 'k', 0, 0, 0, 39,
        'H', 'T', 'T', 'P', 'S', ':', '/', '/', 'H', '/', 'W', 'O', 'P', 'I', '/', 'F', 'I', 'L', 'E', 'S',
        '/', '1', '?', 'A', 'C', 'C', 'E', 'S', 'S', '_', 'T', 'O', 'K', 'E', 'N', '=', 'T', 'O', 'K',
        0, 0, 0, 8, 0x08, 0xD8, 0xB3, 0x84, 0xE2, 0x00, 0x00, 0x00 };
    unsigned char mod[256], e[3] = { 1, 0, 1 };
    printf("== proof data\n");
    buf_init(&b, 0, 0);
    CHECK(proof_data(&b, &tok, &url, 0x08D8B384E2000000ULL) && b.len == sizeof want && memcmp(b.p, want, b.len) == 0,
          "proof bytes: lengths, upper-case URL, big-endian ticks");
    buf_free(&b);
    memset(mod, 0xC3, sizeof mod);
    CHECK(proof_csp_blob(&v, mod, sizeof mod, e, 3) && v.dsc$w_length >= 16 && memcmp(v.dsc$a_pointer, "BgIAAACkAABSU0Ex", 16) == 0,
          "CSP PUBLICKEYBLOB header (BgIAAACkAABSU0Ex)");
    str$free1_dx(&v);
}

/* unc_check on a C string; 1 = accepted */
static int unc(const char *z, const char *want_server, const char *want_file)
{
    struct dsc$descriptor s = tv(z);
    $DESCRIPTOR_D(srv);
    $DESCRIPTOR_D(f);
    $DESCRIPTOR_D(why);
    int ip = 0, ok = unc_check(&s, &srv, &ip, &f, &why);
    if (ok && want_server) ok = tis(&srv, want_server) && tis(&f, want_file);
    str$free1_dx(&srv); str$free1_dx(&f); str$free1_dx(&why);
    return ok;
}

static void t_viewer(void)
{
    config c;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(out);
    vsrc v;
    struct dsc$descriptor s;
    printf("== Online Viewers: UNC paths\n");
    CHECK(unc("\\\\FileServer\\Docs\\Plan 2026.docx", "fileserver", "Plan 2026.docx"), "plain UNC path; server in lower case");
    CHECK(unc("\\\\fs.contoso.com\\docs$\\x\\y.xlsx", "fs.contoso.com", "y.xlsx"), "hidden share (name$) allowed");
    CHECK(unc("\\\\10.1.2.3\\s\\a.docx", "10.1.2.3", "a.docx"), "IPv4 server");
    CHECK(!unc("\\\\?\\C:\\secret.docx", 0, 0) && !unc("\\\\.\\pipe\\x.docx", 0, 0), "device / long-path prefixes refused");
    CHECK(!unc("\\\\fs\\share\\..\\x.docx", 0, 0) && !unc("\\\\fs\\share\\.\\x.docx", 0, 0), "relative components refused");
    CHECK(!unc("\\\\fs\\share\\\\x.docx", 0, 0) && !unc("\\\\fs\\share\\x.docx\\", 0, 0), "empty components refused");
    CHECK(!unc("\\\\fs\\share\\x.docx:hidden", 0, 0), "alternate data stream refused");
    CHECK(!unc("\\\\fs\\share\\x.docx.", 0, 0) && !unc("\\\\fs\\share\\x.docx ", 0, 0), "trailing dot / blank refused");
    CHECK(!unc("\\\\fs\\share\\CON.docx", 0, 0) && !unc("\\\\fs\\share\\nul .docx", 0, 0) &&
          !unc("\\\\fs\\share\\COM1.xlsx", 0, 0) && !unc("\\\\fs\\share\\LPT\xc2\xb9.docx", 0, 0),
          "device names refused (CON, NUL with blank, COM1, LPT superscript 1)");
    CHECK(unc("\\\\fs\\share\\CONTRACT.docx", "fs", "CONTRACT.docx") && unc("\\\\fs\\share\\COM10.docx", "fs", "COM10.docx"),
          "names that only start like devices are fine");
    CHECK(!unc("\\\\fs\\C$\\x.docx", 0, 0) && !unc("\\\\fs\\ADMIN$\\x.docx", 0, 0) && !unc("\\\\fs\\ipc$\\x.docx", 0, 0),
          "administrative shares refused");
    CHECK(!unc("\\\\evil@SSL@8443\\dav\\x.docx", 0, 0) && !unc("\\\\evil@80\\x\\y.docx", 0, 0),
          "WebDAV forms (@SSL, @port) refused");
    CHECK(!unc("\\\\2130706433\\s\\x.docx", 0, 0) && !unc("\\\\127.1\\s\\x.docx", 0, 0), "numeric server spellings refused");
    CHECK(!unc("\\\\fs:445\\s\\x.docx", 0, 0) && !unc("\\\\[::1]\\s\\x.docx", 0, 0), "ports and IPv6 brackets refused");
    CHECK(!unc("\\\\fs\\share", 0, 0) && !unc("\\\\fs", 0, 0) && !unc("\\\\\\share\\x.docx", 0, 0), "incomplete paths refused");
    CHECK(!unc("\\\\fs\\s\\a\x01" "b.docx", 0, 0) && !unc("\\\\fs\\s\\a|b.docx", 0, 0) && !unc("\\\\fs\\s\\a/b.docx", 0, 0),
          "control and reserved characters refused");
    CHECK(!unc("\\\\fs\\s\\\xff.docx", 0, 0), "invalid UTF-8 refused");

    printf("== Online Viewers: addresses and links\n");
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(config_finish(&c, &err) && c.nviewer == 0, "no OnlineViewerHosts: viewers off");
    vsrc_init(&v);
    s = tv("https://intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OFF, "every address refused while off");
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.viewer_hosts, "intranet.contoso.com; fs01, 10.0.0.5");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(config_finish(&c, &err) && c.nviewer == 3, "three viewer hosts");
    CHECK(tis(&c.viewer_ancestors, "https://sp.contoso.com https://*.sp.contoso.com https://intranet.contoso.com "
                                  "https://*.intranet.contoso.com https://fs01 https://*.fs01 https://10.0.0.5"),
          "viewer frame-ancestors: WOPI hosts plus viewer hosts");
    s = tv("https://intranet.contoso.com/sites/x/Shared%20Documents/Q3%20Report.pptx?web=1");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK && v.kind == VSRC_URL && tis(&v.filename, "Q3 Report.pptx") &&
          tis(&v.ext, "pptx") && v.app == APP_POWERPOINT && tis(&v.server, "intranet.contoso.com"),
          "https address: file name decoded, query ignored");
    vsrc_free(&v);
    s = tv("https://www.intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK, "subdomain of a viewer host");
    vsrc_free(&v);
    s = tv("https://evil.example.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "other host refused");
    vsrc_free(&v);
    s = tv("https://sp.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "a WOPI host is not a viewer host by itself");
    vsrc_free(&v);
    s = tv("http://intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SCHEME, "plain http refused unless OnlineViewersAllowHttp");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/download.aspx?id=7");
    CHECK(viewer_check(&c, &s, &v, &why) == V_TYPE, "no file name with a type in the path: refused");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/a%2F..%2Fb.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "encoded separator in the file name refused");
    vsrc_free(&v);
    s = tv("https://user@intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "user-info refused");
    vsrc_free(&v);
    s = tv("\\\\FS01\\Public\\Budget.xlsx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK && v.kind == VSRC_UNC && v.app == APP_EXCEL, "UNC path on a viewer host");
    vsrc_free(&v);
    s = tv("\\\\fs02\\Public\\Budget.xlsx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "UNC path on another server refused");
    vsrc_free(&v);
    s = tv("\\\\10.0.0.5\\p\\x.exe");
    CHECK(viewer_check(&c, &s, &v, &why) == V_TYPE, "unsupported type refused");
    vsrc_free(&v);
    s = tv("file:///etc/passwd");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "file: URL refused");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/Shared Documents/Q3 Report.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "https://intranet.contoso.com/Shared%20Documents/Q3%20Report.docx"),
          "normalize: blanks in a URL become %20");
    s = tv("HTTPS://h/a b.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "HTTPS://h/a%20b.docx"), "normalize: scheme in any case");
    s = tv("\\\\fs\\Public Docs\\a b.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "\\\\fs\\Public Docs\\a b.docx"), "normalize: UNC path unchanged");
    s = tv("http://h/a\tb.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "http://h/a\tb.docx"), "normalize: nothing but blanks rewritten");
    s = tv("\\\\servername\\path1\\path2\\file");
    CHECK($VMS_STATUS_SUCCESS(viewer_link(&out, &c, &s, 0)) &&
          tis(&out, "https://oos.contoso.com/op/view.aspx?src=%5C%5Cservername%5Cpath1%5Cpath2%5Cfile"),
          "view link as Office Online Server builds it");
    CHECK($VMS_STATUS_SUCCESS(viewer_link(&out, &c, &s, 1)) &&
          tis(&out, "https://oos.contoso.com/op/embed.aspx?src=%5C%5Cservername%5Cpath1%5Cpath2%5Cfile"), "embed link");
    {
        struct dsc$descriptor t = tv("a\"<b>.docx");
        char *z;
        z = $VMS_STATUS_SUCCESS(viewer_embed_code(&out, &c, &s, &t)) ? tz(&out) : NULL;
        static const char head[] = "<iframe src=\"https://oos.contoso.com/op/embed.aspx?src=%5C%5Cservername";
        CHECK(z && strncmp(z, head, sizeof head - 1) == 0 &&
              strstr(z, "title=\"a&quot;&lt;b&gt;.docx\"") != NULL &&
              strstr(z, "width=\"476px\" height=\"288px\"") != NULL,
              "embed code: OOS size, title escaped");
        free(z);
    }
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.viewer_hosts, "intranet.contoso.com:8080");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err) && err.dsc$w_length >= 17 && memcmp(err.dsc$a_pointer, "OnlineViewerHosts", 17) == 0, "invalid viewer host entry named in the error");
    config_free(&c);
    str$free1_dx(&err); str$free1_dx(&why); str$free1_dx(&out);
}

/* what an editor's page shows of a tile's answer: the packed pixels
 * unpacked (tile.h) - written here a second time, as web/editor.js has it,
 * so that the packer is not tested against itself. Returns the pixels
 * written, or (size_t) -1 if the pieces do not end where data and room do. */
static size_t t_unpack(const unsigned char *in, size_t n, unsigned char *out, size_t room)
{
    size_t at = 0, o = 0, k, i;
    while (at < n) {
        unsigned c = in[at++];
        if (c < 0x40) {
            k = c + 1;
            if (at + 4 > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) memcpy(out + 4 * (o + i), in + at, 4);
            at += 4;
        } else if (c < 0x80) {
            k = c - 0x3F;
            if (o + k > room) return (size_t) -1;
            memset(out + 4 * o, 0xFF, 4 * k);
        } else if (c < 0xC0) {
            k = c - 0x7F;
            if (at + 4 * k > n || o + k > room) return (size_t) -1;
            memcpy(out + 4 * o, in + at, 4 * k);
            at += 4 * k;
        } else {
            k = c - 0xBF;
            if (at + k > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) {
                out[4 * (o + i)] = out[4 * (o + i) + 1] = out[4 * (o + i) + 2] = in[at + i];
                out[4 * (o + i) + 3] = 255;
            }
            at += k;
        }
        o += k;
    }
    return o;
}

/* the editor of 0.30: what its page may send (wframe.h) and how the tiles
 * travel (tile.h) */
static void t_editor(void)
{
    struct dsc$descriptor zn = tv("ED"), v, name;
    unsigned int zone;
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(args);
    $DESCRIPTOR_D(o);
    int i, ok;
    printf("== the editor: input with values, states, tiles\n");
    zone = app_new_zone(&zn);

    /* keys: Shift and Ctrl travel with the eight keys that move the cursor */
    ok = 1;
    for (i = 1024; i <= 1031; i++)
        ok = ok && wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | WF_KEY_CTRL) &&
             wf_key_ok(WF_KIND_TEXT, 1, 0, (uint64_t) i | WF_KEY_SHIFT | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_TEXT, 0, 'a', (uint64_t) i | WF_KEY_SHIFT) &&
             !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x4000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x8000) &&
             !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x10000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x100001000ull);
    CHECK(ok && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1023 | WF_KEY_SHIFT) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1032 | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1283 | WF_KEY_CTRL) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0, 'A' | WF_KEY_SHIFT),
          "Shift and Ctrl go with the keys that move the cursor - with no other key, no character, no other modifier");
    CHECK(wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_SHIFT) && wf_mouse_ok(0, 10, 10, 2, 1, 0) && !wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_CTRL) &&
          !wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_SHIFT | WF_KEY_CTRL) && !wf_mouse_ok(0, 10, 10, 1, 1, 0x100001000ull),
          "a click may come with Shift, and with nothing else");
    /* what can change a document */
    CHECK(wf_key_edits(WF_KIND_TEXT, 'a', 0) && wf_key_edits(WF_KIND_TEXT, 0, 1280) && wf_key_edits(WF_KIND_TEXT, 0, 1282) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1283) && wf_key_edits(WF_KIND_TEXT, 0, 1286) && wf_key_edits(WF_KIND_TEXT, 0, 1023) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1032) && !wf_key_edits(WF_KIND_TEXT, 0, 1024) && !wf_key_edits(WF_KIND_TEXT, 0, 1031) &&
          !wf_key_edits(WF_KIND_TEXT, 0, 1026 | WF_KEY_SHIFT) && !wf_key_edits(WF_KIND_TEXT, 0, 1029 | WF_KEY_CTRL | WF_KEY_SHIFT) &&
          !wf_key_edits(WF_KIND_TEXT, 0, 1281),
          "a character, Return, Tab and the keys that delete change a document; the keys that move the cursor and Escape do not");
    CHECK(wf_key_edits(WF_KIND_SHEET, 'a', 0) && wf_key_edits(WF_KIND_SHEET, 0, 1283) && wf_key_edits(WF_KIND_SHEET, 0, 1286) &&
          !wf_key_edits(WF_KIND_SHEET, 0, 1280) && !wf_key_edits(WF_KIND_SHEET, 0, 1282 | WF_KEY_SHIFT) &&
          !wf_key_edits(WF_KIND_SHEET, 0, WF_KEY_F2) && !wf_key_edits(WF_KIND_SHEET, 0, 1027) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1280 | WF_KEY_SHIFT),
          "in a spreadsheet Return, Tab and F2 move or edit and change nothing; typing and deleting do");
    v = tv(".uno:SelectAll");
    ok = !wf_uno_edits(&v) && wf_uno_allowed(WF_KIND_TEXT, &v) && wf_uno_allowed(WF_KIND_SHEET, &v);
    v = tv(".uno:SelectColumn");
    ok = ok && !wf_uno_edits(&v);
    v = tv(".uno:SelectRow");
    ok = ok && !wf_uno_edits(&v);
    v = tv(".uno:Bold");
    ok = ok && wf_uno_edits(&v);
    v = tv(".uno:Undo");
    CHECK(ok && wf_uno_edits(&v), "every command changes a document but selecting all, a column or a row");
    {
        static const char *const both[] = { ".uno:Bold", ".uno:Italic", ".uno:Underline", ".uno:Undo", ".uno:Redo",
            ".uno:Strikeout", ".uno:ResetAttributes", ".uno:SelectAll" };
        static const char *const text[] = { ".uno:SuperScript", ".uno:SubScript", ".uno:LeftPara",
            ".uno:CenterPara", ".uno:RightPara", ".uno:JustifyPara", ".uno:DefaultBullet", ".uno:DefaultNumbering",
            ".uno:IncrementIndent", ".uno:DecrementIndent", ".uno:InsertPagebreak" };
        static const char *const sheet[] = { ".uno:AlignLeft", ".uno:AlignHorizontalCenter", ".uno:AlignRight",
            ".uno:AlignTop", ".uno:AlignVCenter", ".uno:AlignBottom", ".uno:WrapText", ".uno:ToggleMergeCells",
            ".uno:NumberFormatStandard", ".uno:NumberFormatCurrency", ".uno:NumberFormatPercent", ".uno:NumberFormatDate",
            ".uno:NumberFormatIncDecimals", ".uno:NumberFormatDecDecimals", ".uno:InsertRowsBefore",
            ".uno:InsertColumnsBefore", ".uno:DeleteRows", ".uno:DeleteColumns", ".uno:AutoSum", ".uno:SortAscending",
            ".uno:SortDescending", ".uno:SelectColumn", ".uno:SelectRow" };
        static const char *const never[] = { ".uno:CharFontName", ".uno:FontHeight", ".uno:Color", ".uno:StyleApply",
            ".uno:Paste", ".uno:Copy", ".uno:Cut", ".uno:Save", ".uno:SaveAs", ".uno:Print", ".uno:InsertGraphic",
            ".uno:HyperlinkDialog", ".uno:FontDialog", ".uno:SelectAll ", ".uno:selectall", ".uno:Bold=true",
            ".uno:InsertCell", ".uno:DeleteCell", ".uno:Delete", ".uno:EnterString", ".uno:GoToCell",
            ".uno:BackgroundColor", ".uno:NumberFormatThousands", ".uno:MergeCells", ".uno:InsertObjectChart",
            ".uno:DataFilterAutoFilter", ".uno:ModifiedStatus" };
        ok = 1;
        for (i = 0; i < (int) (sizeof both / sizeof both[0]); i++) {
            v = tv(both[i]);
            ok = ok && wf_uno_allowed(WF_KIND_TEXT, &v) && wf_uno_allowed(WF_KIND_SHEET, &v) && !wf_uno_allowed(WF_KIND_SLIDES, &v);
        }
        CHECK(ok, "the commands of both ribbons are allowed in texts and in spreadsheets, and in nothing else");
        for (i = 0; i < (int) (sizeof text / sizeof text[0]); i++) {
            v = tv(text[i]);
            ok = ok && wf_uno_allowed(WF_KIND_TEXT, &v) && !wf_uno_allowed(WF_KIND_SHEET, &v);
        }
        for (i = 0; i < (int) (sizeof sheet / sizeof sheet[0]); i++) {
            v = tv(sheet[i]);
            ok = ok && wf_uno_allowed(WF_KIND_SHEET, &v) && !wf_uno_allowed(WF_KIND_TEXT, &v);
        }
        CHECK(ok, "a text's commands are a text's and a spreadsheet's a spreadsheet's");
        for (i = 0; i < (int) (sizeof never / sizeof never[0]); i++) {
            v = tv(never[i]);
            ok = ok && !wf_uno_allowed(WF_KIND_TEXT, &v) && !wf_uno_allowed(WF_KIND_SHEET, &v);
        }
        CHECK(ok, "the commands that take a value, open a dialog or reach a file are not commands in either");
    }
    /* the states the page is told */
    ok = wf_state_name(WF_STATES) == NULL && wf_state_name(255) == NULL;
    for (i = 0; i < WF_STATES; i++) {
        const struct dsc$descriptor *n = wf_state_name((unsigned) i);
        ok = ok && n && n->dsc$w_length && wf_state_index(n) == i;
    }
    v = tv("Bold");
    name = tv("bold");
    ok = ok && wf_state_index(&v) == 0 && wf_state_index(&name) == -1;
    v = tv("StateWordCount");
    name = tv("Paste");
    CHECK(ok && wf_state_index(&v) >= 0 && wf_state_index(&name) == -1,
          "the table of command states: every index has a name that leads back to it, and other names lead nowhere");
    /* commands with a value: checked, and written as LibreOffice wants them */
    v = tv("Liberation Serif");
    ok = wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && wf_arg_command(WF_KIND_TEXT, WF_ARG_FONT, &v, &cmd, &args) && cmd.dsc$w_length == 18 &&
         !memcmp(cmd.dsc$a_pointer, ".uno:CharFontName", 18) && args.dsc$w_length == strlen(args.dsc$a_pointer) + 1 &&
         !strcmp(args.dsc$a_pointer, "{\"CharFontName.FamilyName\":{\"type\":\"string\",\"value\":\"Liberation Serif\"}}");
    CHECK(ok, "a font becomes .uno:CharFontName and its name as an argument, both ending in a NUL");
    v = tv("A \"quoted\\name\" \xC3\xA4");
    ok = wf_arg_command(WF_KIND_TEXT, WF_ARG_STYLE, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:StyleApply") &&
         !strcmp(args.dsc$a_pointer, "{\"Style\":{\"type\":\"string\",\"value\":\"A \\\"quoted\\\\name\\\" \xC3\xA4\"},"
                                     "\"FamilyName\":{\"type\":\"string\",\"value\":\"ParagraphStyles\"}}");
    CHECK(ok, "a name with quotation marks and a backslash stays inside its string in the arguments");
    v = tv("10.5");
    ok = wf_arg_command(WF_KIND_TEXT, WF_ARG_SIZE, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:FontHeight") &&
         !strcmp(args.dsc$a_pointer, "{\"FontHeight.Height\":{\"type\":\"float\",\"value\":\"10.5\"}}");
    v = tv("16711680");
    ok = ok && wf_arg_command(WF_KIND_TEXT, WF_ARG_COLOR, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Color") &&
         !strcmp(args.dsc$a_pointer, "{\"Color.Color\":{\"type\":\"long\",\"value\":16711680}}");
    v = tv("-1");
    ok = ok && wf_arg_command(WF_KIND_TEXT, WF_ARG_HIGHLIGHT, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:CharBackColor") &&
         !strcmp(args.dsc$a_pointer, "{\"CharBackColor.Color\":{\"type\":\"long\",\"value\":-1}}");
    CHECK(ok, "a size, a colour and \"no highlight\" become their commands with a number as the argument");
    {
        static const struct { unsigned what; const char *v; } bad[] = {
            { WF_ARG_FONT, "" }, { WF_ARG_FONT, "a\x01" "b" }, { WF_ARG_FONT, "a\x7f" }, { WF_ARG_FONT, "\xC3" }, { WF_ARG_FONT, "a\nb" },
            { WF_ARG_SIZE, "" }, { WF_ARG_SIZE, "0" }, { WF_ARG_SIZE, "012" }, { WF_ARG_SIZE, "1000" }, { WF_ARG_SIZE, "12." },
            { WF_ARG_SIZE, "12.55" }, { WF_ARG_SIZE, ".5" }, { WF_ARG_SIZE, "1e2" }, { WF_ARG_SIZE, "-1" }, { WF_ARG_SIZE, "12,5" },
            { WF_ARG_COLOR, "" }, { WF_ARG_COLOR, "16777216" }, { WF_ARG_COLOR, "-2" }, { WF_ARG_COLOR, "-01" }, { WF_ARG_COLOR, "007" },
            { WF_ARG_COLOR, "0x10" }, { WF_ARG_COLOR, "255}" }, { WF_ARG_COLOR, "123456789" }, { WF_ARG_HIGHLIGHT, "red" },
            { WF_ARG_STYLE, "" }, { WF_ARG_STYLE, "a\tb" }, { 0, "x" }, { 6, "x" }, { 255, "x" } };
        char long101[102];
        ok = 1;
        for (i = 0; i < (int) (sizeof bad / sizeof bad[0]); i++) {
            v = tv(bad[i].v);
            ok = ok && !wf_arg_ok(WF_KIND_TEXT, bad[i].what, &v) && !wf_arg_command(WF_KIND_TEXT, bad[i].what, &v, &cmd, &args);
        }
        memset(long101, 'x', 101);
        long101[101] = 0;
        v = tv(long101);
        ok = ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_STYLE, &v);
        long101[100] = 0;
        v = tv(long101);
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && wf_arg_ok(WF_KIND_TEXT, WF_ARG_STYLE, &v);
        v = tv("999.9");
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_SIZE, &v);
        v = tv("0");
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_COLOR, &v);
        v = tv("16777215");
        CHECK(ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_HIGHLIGHT, &v),
              "a value that is none for its command is none: control characters, broken UTF-8, numbers out of range or not numbers");
    }
    /* a spreadsheet's values: the cells' colour, a cell's content, where to go */
    v = tv("65280");
    ok = wf_arg_command(WF_KIND_SHEET, WF_ARG_FILL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:BackgroundColor") &&
         !strcmp(args.dsc$a_pointer, "{\"BackgroundColor.Color\":{\"type\":\"long\",\"value\":65280}}");
    v = tv("=SUM(A1:A3)*\"x\\y\" \xC3\xA4");
    ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_CELL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:EnterString") &&
         !strcmp(args.dsc$a_pointer, "{\"StringName\":{\"type\":\"string\",\"value\":\"=SUM(A1:A3)*\\\"x\\\\y\\\" \xC3\xA4\"}}");
    v = tv("b7:XFD1048576");
    ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_GOTO, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:GoToCell") &&
         !strcmp(args.dsc$a_pointer, "{\"ToPoint\":{\"type\":\"string\",\"value\":\"b7:XFD1048576\"}}");
    v = tv("Calibri");
    ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_FONT, &v);
    v = tv("12");
    ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_SIZE, &v) && wf_arg_ok(WF_KIND_SHEET, WF_ARG_COLOR, &v) &&
         !wf_arg_ok(WF_KIND_SHEET, WF_ARG_HIGHLIGHT, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_FILL, &v) &&
         !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SIZE, &v);
    v = tv("Heading");
    ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_STYLE, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_CELL, &v) &&
         wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
    v = tv("A1");
    CHECK(ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_GOTO, &v) && wf_arg_ok(WF_KIND_SHEET, WF_ARG_GOTO, &v),
          "a spreadsheet's fill, cell content and place to go become their commands; each value only in its kind of document");
    {
        static const char *const bad_goto[] = { "", "A", "1", "A0", "A01", "AAAA1", "A12345678", "A1:", ":A1", "A1:B",
            "A1:B2:C3", "$A$1", "Sheet1.A1", "A1 ", " A1", "A-1", "R1C1", "A1;B2", "\xC3\x84" "1" };
        char longer[WF_CELL_MAX + 2];
        ok = 1;
        for (i = 0; i < (int) (sizeof bad_goto / sizeof bad_goto[0]); i++) {
            v = tv(bad_goto[i]);
            ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_GOTO, &v);
        }
        v = tv("");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        v = tv("a\nb");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        v = tv("a\tb");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        memset(longer, 'x', WF_CELL_MAX + 1);
        longer[WF_CELL_MAX + 1] = 0;
        v = tv(longer);
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        longer[WF_CELL_MAX] = 0;
        v = tv(longer);
        ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v) && wf_arg_command(WF_KIND_SHEET, WF_ARG_CELL, &v, &cmd, &args) &&
             args.dsc$w_length == WF_CELL_MAX + 44u;   /* 40 before the value, 3 and a NUL after it */
        CHECK(ok, "where to go is an address and nothing else; a cell's content is one line, of at most 8 KB, all of which arrives");
    }
    /* a workbook's sheets: named by place and name, renamed as Excel allows */
    {
        unsigned place = 99;
        struct dsc$descriptor name;
        static const char *const bad_ref[] = { "", ":x", "x", "1", "1:", "01:x", "256:x", "1000:x", "-1:x", "a:x",
                                               "1:a\tb", "1:\x01", "1:\xC3" };
        static const char *const bad_name[] = { "", "a:b", "a[b", "a]b", "a*b", "a?b", "a/b", "a\\b", "'ab", "ab'",
            "a\tb", "\xC3", "0123456789012345678901234567890123" };
        v = tv("12:Plan 2027: second");
        ok = wf_sheet_ref(&v, &place, &name) && place == 12 && name.dsc$w_length == 17 && !memcmp(name.dsc$a_pointer, "Plan 2027: second", 17);
        v = tv("0:\xC3\x9C" "bersicht");
        ok = ok && wf_sheet_ref(&v, &place, &name) && place == 0;
        v = tv("255:x");
        ok = ok && wf_sheet_ref(&v, &place, &name) && place == 255;
        for (i = 0; i < (int) (sizeof bad_ref / sizeof bad_ref[0]); i++) {
            v = tv(bad_ref[i]);
            ok = ok && !wf_sheet_ref(&v, &place, &name) && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_SHEET, &v);
        }
        CHECK(ok, "a sheet is named by its place, a number below 256 without leading zeros, a colon, and its name");
        v = tv("Plan 2027 (\xC3\xBC)");
        ok = wf_sheet_name_ok(&v);
        v = tv("0123456789012345678901234567890");
        ok = ok && wf_sheet_name_ok(&v);
        v = tv("\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4"
               "\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4"
               "\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4");
        ok = ok && wf_sheet_name_ok(&v);
        v = tv("it's");
        ok = ok && wf_sheet_name_ok(&v);
        for (i = 0; i < (int) (sizeof bad_name / sizeof bad_name[0]); i++) {
            v = tv(bad_name[i]);
            ok = ok && !wf_sheet_name_ok(&v) && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_SHEET_NAME, &v);
        }
        CHECK(ok, "a sheet's new name is what Excel takes: 1 to 31 characters, none of []:*?/\\, no apostrophe at an end");
        v = tv("2:Third");
        ok = wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:JumpToTable") &&
             !strcmp(args.dsc$a_pointer, "{\"Nr\":{\"type\":\"unsigned short\",\"value\":3}}");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_NEW, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Insert") &&
             !strcmp(args.dsc$a_pointer, "{\"Name\":{\"type\":\"string\",\"value\":\"\"},\"Index\":{\"type\":\"long\",\"value\":4}}");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_DEL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Remove") &&
             !strcmp(args.dsc$a_pointer, "{\"Index\":{\"type\":\"long\",\"value\":3}}");
        v = tv("Plan \"2027\"");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_NAME, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:RenameTable") &&
             !strcmp(args.dsc$a_pointer, "{\"Name\":{\"type\":\"string\",\"value\":\"Plan \\\"2027\\\"\"}}");
        v = tv("2:Third");
        CHECK(ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_SHEET, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_SHEET_DEL, &v),
              "a sheet is gone to, added after, deleted by LibreOffice's number for its place - from 1 - and renamed; "
              "only in a spreadsheet");
    }
    /* text pasted into cells: a table of the worker's own making */
    {
        buf t;
        static const char want[] = "<html><head><meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\"></head>"
                                   "<body><table><tr><td>a&amp;b</td><td>&lt;img src=x&gt;</td></tr><tr><td>&quot;12.5&quot;"
                                   "</td><td></td><td>\xC3\xA4</td></tr></table></body></html>";
        buf_init(&t, zone, 0);
        v = tv("a&b\t<img src=x>\n\"12.5\"\t\t\xC3\xA4\n");
        ok = wf_paste_is_table(&v) && wf_paste_table(&t, &v) && t.len == sizeof want - 1 && !memcmp(t.p, want, t.len);
        buf_free(&t);
        v = tv("one cell");
        ok = ok && !wf_paste_is_table(&v);
        v = tv("x\n");
        ok = ok && wf_paste_is_table(&v);
        buf_init(&t, zone, 0);
        CHECK(ok && wf_paste_table(&t, &v) && strstr((const char *) t.p, "<tr><td>x</td></tr></table>") != NULL &&
              strstr((const char *) t.p, "<tr><td></td></tr>") == NULL,
              "text of several cells becomes rows and cells of an HTML table, every character that means something escaped, "
              "and the line feed at its end begins no row");
        buf_free(&t);
    }
    /* pasted text */
    v = tv("line one\n\ttabbed \xC3\xA4 \xF0\x9F\x98\x80");
    ok = wf_paste_ok(&v);
    v = tv("");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\rb");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\x1b[31m");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\x7f");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\xFF");
    ok = ok && !wf_paste_ok(&v);
    dsc_view(&v, "a\0b", 3);
    CHECK(ok && !wf_paste_ok(&v), "pasted text is lines and tabs of well-formed UTF-8, with no other control character");
    /* text from the worker as the inside of a JSON string */
    v = tv("Say \"hi\" \\ there\x01\n\xC3\xA4\xE2\x80\xA8" "end\xFF");
    tset(&o, "[");
    CHECK($VMS_STATUS_SUCCESS(json_text_append(&o, &v, 100)) && tis(&o, "[Say \\\"hi\\\" \\\\ there??\xC3\xA4???end?"),
          "text for a JSON string: marks and backslashes escaped, control characters and broken UTF-8 replaced");
    v = tv("0123456789");
    tset(&o, "");
    CHECK($VMS_STATUS_SUCCESS(json_text_append(&o, &v, 4)) && tis(&o, "0123..."), "... and cut where it is longer than allowed");

    /* tiles: the packed pixels come out as they went in */
    {
        enum { W = 96, H = 70, N = W * H };
        static unsigned char px[N * 4], back[N * 4], white[512 * 32 * 4];
        static const unsigned char rgba[][4] = { {255, 255, 255, 255}, {0, 0, 0, 255}, {128, 128, 128, 255}, {200, 10, 10, 255},
                                                 {0, 0, 0, 0}, {128, 128, 128, 197}, {255, 255, 255, 254}, {255, 255, 254, 255} };
        unsigned seed = 12345;
        buf b, same;
        size_t at, got, n;
        uint64_t has[TILE_BANDS_MAX];
        int sent;
        /* every kind of piece: long and short rows of white, greys alone
         * and in rows, coloured and transparent pixels, rows that end at
         * 64 and at the end of the data */
        for (at = 0; at < N; ) {
            const unsigned char *c;
            seed = seed * 1103515245u + 12345u;
            c = rgba[(seed >> 16) % 8];
            n = (seed >> 20) % 5 == 0 ? 1 + (seed >> 8) % 200 : 1 + (seed >> 8) % 7;
            if ((seed >> 28) == 3) c = NULL;                      /* a grey of any value */
            for (; n && at < N; n--, at++) {
                if (c) memcpy(px + 4 * at, c, 4);
                else { seed = seed * 1103515245u + 12345u; memset(px + 4 * at, (int) (seed >> 24), 3); px[4 * at + 3] = 255; }
            }
        }
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, px, N);
        got = ok ? t_unpack(b.p, b.len, back, N) : 0;
        CHECK(ok && got == N && !memcmp(px, back, sizeof px) && b.len < sizeof px,
              "packed pixels of every kind - white, greys, colours, transparent - unpack to what they were");
        buf_free(&b);
        memset(white, 0xFF, sizeof white);
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, white, 512 * 32);
        CHECK(ok && b.len == 256 && t_unpack(b.p, b.len, back, 0) == (size_t) -1,
              "a band of paper is 256 bytes for 65536; what does not fit its place is not unpacked");
        buf_free(&b);
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, px, 1) && b.len >= 2 && tile_pack(&b, px, 0);
        CHECK(ok, "one pixel and none are packed");
        buf_free(&b);
        /* the answer for a tile: its bands, and of those only the ones asked for */
        buf_init(&b, zone, 0);
        sent = tile_bands(&b, px, W, H, NULL, 0);
        ok = sent == 3 && b.len > 1 && b.p[0] == 3;
        for (at = 1, i = 0; ok && i < 3; i++) {
            size_t rows = i < 2 ? 32 : H - 64, len;
            uint64_t h = 0;
            int k;
            for (k = 0; k < 8; k++) h = h << 8 | b.p[at + k];
            has[i] = h;
            ok = h == tile_hash(px + (size_t) i * 32 * W * 4, rows * W * 4) && b.p[at + 8] == 1;
            len = (size_t) b.p[at + 9] << 24 | (size_t) b.p[at + 10] << 16 | (size_t) b.p[at + 11] << 8 | b.p[at + 12];
            at += 13;
            ok = ok && at + len <= b.len && t_unpack(b.p + at, len, back, rows * W) == rows * W &&
                 !memcmp(back, px + (size_t) i * 32 * W * 4, rows * W * 4);
            at += len;
        }
        CHECK(ok && at == b.len, "a tile of 70 rows is answered in three bands - 32, 32 and 6 rows - each with its number and its pixels");
        buf_init(&same, zone, 0);
        CHECK(tile_bands(&same, px, W, H, has, 3) == 0 && same.len == 1 + 3 * 9,
              "asked for again with the three numbers, no band has pixels in the answer");
        buf_free(&same);
        px[4 * (40 * W + 5)] ^= 1;                                /* one pixel in the second band */
        buf_init(&same, zone, 0);
        sent = tile_bands(&same, px, W, H, has, 3);
        CHECK(sent == 1 && same.p[1 + 8] == 0 && same.p[1 + 9 + 8] == 1 && same.p[same.len - 1 - 8] != 1 && same.p[same.len - 1] == 0,
              "one pixel changed: the band it is in, and no other, is sent");
        buf_free(&same);
        buf_init(&same, zone, 0);
        CHECK(tile_bands(&same, px, W, H, has, 2) == 2 && tile_bands(&same, px, 0, H, NULL, 0) == -1 &&
              tile_bands(&same, px, W, 1025, NULL, 0) == -1 && tile_hash(px, 0) != 0 && tile_hash(px, 8) != tile_hash(px, 9),
              "fewer numbers than bands: the rest is sent; a tile without pixels or with too many rows is none");
        buf_free(&same);
        buf_free(&b);
    }
    str$free1_dx(&cmd);
    str$free1_dx(&args);
    str$free1_dx(&o);
    lib$delete_vm_zone(&zone);
}

static void t_wframe(void)
{
    buf b;
    unsigned int zone;
    wfrd r;
    struct dsc$descriptor s, got;
    const unsigned char *bytes;
    struct dsc$descriptor zn = tv("WF");
    printf("== wframe (editing RPC codec)\n");
    zone = app_new_zone(&zn);

    /* round trip: u8, i32 (negative), u32, string, raw bytes */
    buf_init(&b, zone, 4096);
    s = tv("Hello");
    wf_u8(&b, WF_TILEDATA);
    wf_i32(&b, -12345);
    wf_u32(&b, 0xDEADBEEFu);
    wf_str(&b, &s);
    wf_bytes(&b, "\x01\x02\x03\x04", 4);
    CHECK(!b.failed, "wframe writer: fields appended");

    /* read the type byte, then the payload with a cursor */
    wf_read_init(&r, b.p, b.len);
    CHECK(wf_get_u8(&r) == WF_TILEDATA, "wf type byte");
    CHECK(wf_get_i32(&r) == -12345, "wf i32 negative round-trips (two's complement)");
    CHECK(wf_get_u32(&r) == 0xDEADBEEFu, "wf u32 round-trips big-endian");
    CHECK(wf_get_str(&r, &got) && tis(&got, "Hello"), "wf string round-trips");
    bytes = wf_get_bytes(&r, 4);
    CHECK(bytes && bytes[0] == 1 && bytes[3] == 4, "wf raw bytes round-trip");
    CHECK(wf_done(&r), "wf cursor fully consumed, no bad read");

    /* a short read sets bad and every later read yields zero, not a crash */
    wf_read_init(&r, b.p, 3);
    (void) wf_get_u32(&r);         /* only 3 bytes: over-read */
    CHECK(!wf_ok(&r), "wf short read is detected (bad set)");
    CHECK(wf_get_u32(&r) == 0 && !wf_get_bytes(&r, 1), "wf reads after bad return zero/NULL");

    /* a string whose length claims more than remains: refused, not read */
    buf_free(&b);
    buf_init(&b, zone, 64);
    wf_u32(&b, 1000);              /* claims a 1000-byte string */
    wf_bytes(&b, "abc", 3);
    wf_read_init(&r, b.p, b.len);
    CHECK(!wf_get_str(&r, &got) && got.dsc$w_length == 0, "wf string longer than the frame is refused");
    buf_free(&b);
    {
        /* a string that is all in the frame but longer than a descriptor
         * can say: refused as a failed read, not returned as an empty one */
        static unsigned char big[4 + 65536 + 4];
        big[1] = 1;                    /* length 0x00010000, big-endian */
        wf_read_init(&r, big, sizeof big);
        CHECK(!wf_get_str(&r, &got) && got.dsc$w_length == 0 && !wf_ok(&r),
              "wf string of 65,536 bytes is refused: a descriptor cannot hold it");
        big[0] = 0; big[1] = 0; big[2] = 0xFF; big[3] = 0xFF;      /* 65,535: the longest that fits */
        wf_read_init(&r, big, sizeof big);
        CHECK(wf_get_str(&r, &got) && got.dsc$w_length == 65535 && wf_ok(&r), "wf string of 65,535 bytes is read");
    }
    {
        /* the page rectangles of a text, as LibreOffice gives them
         * (wf_page_next): the reading view's "Page 2 of 7" */
        static const char lo[] = "284, 284, 12240, 15840; 284, 16408, 12240, 15840";
        static const char odd[] = "1, 2, 3, 4;5,6,0,8; -7, 99999999999999, 9, 10 ; 11, 12, 13";
        static const char junk[] = "1, 2, 3, 4; x, 2, 3, 4; 5, 6, 7, 8";
        uint32_t rc[4];
        size_t at = 0;
        int ok = wf_page_next(lo, sizeof lo - 1, &at, rc) && rc[0] == 284 && rc[1] == 284 && rc[2] == 12240 &&
                 rc[3] == 15840 && wf_page_next(lo, sizeof lo - 1, &at, rc) && rc[1] == 16408 &&
                 !wf_page_next(lo, sizeof lo - 1, &at, rc) && !wf_page_next(lo, sizeof lo - 1, &at, rc);
        CHECK(ok, "wf_page_next: LibreOffice's page rectangles, one after the other, then none");
        at = 0;
        ok = wf_page_next(odd, sizeof odd - 1, &at, rc) && rc[0] == 1 && rc[3] == 4 &&
             wf_page_next(odd, sizeof odd - 1, &at, rc) && rc[0] == 0 && rc[1] == WF_COORD_MAX && rc[2] == 9 &&
             rc[3] == 10 && !wf_page_next(odd, sizeof odd - 1, &at, rc);
        CHECK(ok, "wf_page_next: an empty rectangle is skipped, a minus sign is 0, a number beyond WF_COORD_MAX is "
                  "WF_COORD_MAX, three numbers are no rectangle");
        at = 0;
        ok = wf_page_next(junk, sizeof junk - 1, &at, rc) && !wf_page_next(junk, sizeof junk - 1, &at, rc) &&
             at == sizeof junk - 1 && !wf_page_next(junk, sizeof junk - 1, &at, rc) && !wf_page_next(NULL, 0, &at, rc);
        at = 0;
        CHECK(ok && !wf_page_next("", 0, &at, rc), "wf_page_next: anything else ends the list, for good");
    }
    lib$delete_vm_zone(&zone);
}

static void t_font(void)
{
    int pos = 0;
    struct dsc$descriptor from, to, list;
    printf("== font validation and aliases\n");
    CHECK(font_sfnt_kind((const unsigned char *) "\x00\x01\x00\x00", 4) == FONT_TTF, "TrueType magic");
    CHECK(font_sfnt_kind((const unsigned char *) "OTTO", 4) == FONT_OTF, "OpenType/CFF magic");
    CHECK(font_sfnt_kind((const unsigned char *) "ttcf", 4) == FONT_TTC, "TrueType collection magic");
    CHECK(font_sfnt_kind((const unsigned char *) "true", 4) == FONT_LEGACY, "legacy sfnt magic");
    CHECK(font_sfnt_kind((const unsigned char *) "PK\x03\x04", 4) == FONT_NONE, "a ZIP is not a font");
    CHECK(font_sfnt_kind((const unsigned char *) "\x00\x01", 2) == FONT_NONE, "too short is not a font");

    {
        struct dsc$descriptor a = tv("Bembo.ttf"), b = tv("FRUTIGER.TTF"), c2 = tv("x.OtF"), d = tv("many.ttc"),
                              e = tv(".ttf"), f = tv("font.ttf.txt"), g = tv("ttf"), h = tv("README");
        CHECK(font_file_name(&a) && font_file_name(&b) && font_file_name(&c2) && font_file_name(&d),
              "a file called .ttf, .otf or .ttc is called like a font, in any mix of upper and lower case");
        CHECK(!font_file_name(&e) && !font_file_name(&f) && !font_file_name(&g) && !font_file_name(&h),
              "the ending alone is no name, and it is the ending that counts");
    }

    /* entries trimmed, malformed ones skipped */
    list = tv("  Calibri = Carlito ; bad ; =x ; y= ; Cambria=Caladea ");
    CHECK(font_alias_next(&list, &pos, &from, &to) && tis(&from, "Calibri") && tis(&to, "Carlito"),
          "first alias parsed and trimmed");
    CHECK(font_alias_next(&list, &pos, &from, &to) && tis(&from, "Cambria") && tis(&to, "Caladea"),
          "malformed entries skipped, next alias parsed");
    CHECK(!font_alias_next(&list, &pos, &from, &to), "no more aliases");

    /* what of that goes into a LibreOffice profile, which is an XML file:
     * names that are text. An entry that is none is passed over, the
     * ones around it are taken. */
    {
        char longest[2 * FONT_PAIR_NAME_MAX + 64];
        size_t k = 0, i;
        unsigned n = 0;
        for (i = 0; i < FONT_PAIR_NAME_MAX; i++) longest[k++] = 'n';
        longest[k++] = '=';
        longest[k++] = 'A';
        longest[k++] = ';';
        for (i = 0; i < FONT_PAIR_NAME_MAX + 1; i++) longest[k++] = 'm';
        longest[k++] = '=';
        longest[k++] = 'B';
        dsc_view(&list, longest, k);
        pos = 0;
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && from.dsc$w_length == FONT_PAIR_NAME_MAX && tis(&to, "A") &&
              !font_pair_next(&list, &pos, &n, &from, &to) && n == 1,
              "a pair for LibreOffice: a name of 100 bytes is one, a name of 101 is not");
    }
    {
        unsigned n = 0;
        list = tv("A\tB=C; Fr\xc3\xbctiger=Adelboden; Bad\xff=X; Y=Tab\x01; D\x7f=E; a<b>&\"c'=d");
        pos = 0;
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && tis(&from, "Fr\xc3\xbctiger") && tis(&to, "Adelboden"),
              "a control character in a name: no pair for LibreOffice; letters beyond ASCII are");
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && tis(&from, "a<b>&\"c'") && tis(&to, "d") &&
              !font_pair_next(&list, &pos, &n, &from, &to) && n == 2,
              "what is not UTF-8 and the character DEL: neither; what XML has to escape is a name like any other");
    }
    {
        /* forty pairs: thirty-two are given, and the count says so */
        $DESCRIPTOR_D(many);
        static const $DESCRIPTOR(k_pair, "a=b;");
        unsigned n = 0, got = 0;
        int i;
        for (i = 0; i < 40; i++) str$append(&many, &k_pair);
        pos = 0;
        while (font_pair_next(&many, &pos, &n, &from, &to)) got++;
        CHECK(got == FONT_PAIRS_MAX && n == FONT_PAIRS_MAX, "of forty pairs the first thirty-two are LibreOffice's");
        str$free1_dx(&many);
    }
}

static void t_cluster(void)
{
    config c;
    struct dsc$descriptor a = tv("http://host/wopi/files/1"), b = tv("http://host/wopi/files/2");
    $DESCRIPTOR_D(path);
    printf("== cluster lock naming\n");
    CHECK(cluster_hash(&a) != cluster_hash(&b), "different documents hash differently");
    CHECK(cluster_hash(&a) == cluster_hash(&a), "the hash is stable");
    config_init(&c);
    CHECK(cluster_lock_path(&c, &a, &path) == 0, "no ClusterLockDir: single node, no lock path");
    tset(&c.cluster_dir, "/mnt/csv/wopi");
    CHECK(cluster_lock_path(&c, &a, &path) && path.dsc$w_length > 20, "with ClusterLockDir: a lock path is built");
    { struct dsc$descriptor ext = tv(".lock");
      int at = path.dsc$w_length >= 5 ? (int) (path.dsc$w_length - 5) : 0;
      struct dsc$descriptor tail; dsc_part(&tail, &path, (size_t) at, 5);
      CHECK(str$compare_eql(&tail, &ext) == 0, "the lock path ends in .lock"); }
    config_free(&c);
    str$free1_dx(&path);
}

/* version.h carries the version twice, as a string and as four numbers
 * (the resource compiler needs both forms), and a pipeline build rewrites
 * both. If they disagreed, the file properties of wopisvc.exe would show one
 * version and Windows Installer would compare another. */
static void t_version(void)
{
    static const int rc[] = { WOPI_VERSION_RC };
    static const wchar_t ua[] = WOPI_USER_AGENT;
    char want[64];
    wchar_t wwant[96];
    printf("== version numbers\n");
    snprintf(want, sizeof want, "%d.%d.%d", rc[0], rc[1], rc[2]);
    CHECK(sizeof rc / sizeof rc[0] == 4 && strcmp(want, WOPI_VERSION_STR) == 0 && rc[3] == 0,
          "version.h: string and numbers agree, the fourth field is 0");
    CHECK(rc[0] >= 0 && rc[0] <= 255 && rc[1] >= 0 && rc[1] <= 255 && rc[2] >= 0 && rc[2] <= 65535,
          "version.h: fields within the limits of a Windows Installer product version");
    /* %s in a wide format takes a char string */
    swprintf(wwant, sizeof wwant / sizeof wwant[0], L"OpenOfficeOnlineServer/%s", WOPI_VERSION_STR);
    CHECK(wcscmp(ua, wwant) == 0, "version.h: the User-Agent is built from the same version");
    CHECK(strcmp(WOPI_VERSION_FULL, WOPI_VERSION_STR " (" WOPI_BUILD_COMMIT ")") == 0 && strlen(WOPI_BUILD_COMMIT) > 0,
          "version.h: the full version names the commit");
}

/* http_get_init() is what keeps a caller that sets only some fields from
 * passing stack contents to the HTTP client (fetch_url() did, for the five
 * fields of the write path). Whatever the memory held: afterwards every
 * pointer is NULL, every number 0 and err an empty dynamic string. */
static void t_http_get(void)
{
    http_get g;
    int i, clean = 1;
    printf("== HTTP request structure\n");
    memset(&g, 0xA5, sizeof g);
    http_get_init(&g);
    for (i = 0; i < HTTP_MAX_XHDR; i++)
        if (g.hname[i] || g.hval[i]) clean = 0;
    CHECK(!g.url && !g.full && g.nh == 0 && clean && g.max_body == 0 && !g.body && !g.file && g.plain_ok == 0,
          "http_get_init: the request fields are empty");
    clean = 1;
    for (i = 0; i < HTTP_MAX_WANT; i++)
        if (g.want_hdr[i] || g.got_hdr[i]) clean = 0;
    CHECK(!g.method && !g.req_file && g.req_len == 0 && g.nwant == 0 && clean,
          "http_get_init: the write path is off (a plain GET), no response header is asked for");
    CHECK(g.status == 0 && g.body_len == 0 && g.err.dsc$w_length == 0 && g.err.dsc$a_pointer == NULL &&
          g.err.dsc$b_class == DSC$K_CLASS_D,
          "http_get_init: no result yet, err is an empty dynamic string");
}

/* test platform (posix_plat.c): move the system time and the monotonic
 * clock, in milliseconds */
void plat_test_skew(int64_t wall_ms, int64_t mono_ms);

static int sess_alive(const session *s)
{
    struct dsc$descriptor id;
    session *g;
    dsc_view(&id, s->id, SID_LEN);
    g = sess_get(&id);
    if (g) sess_put(g);
    return g != NULL;
}

/* does the id still name a session - asked without touching the session:
 * sess_get() would mark it used and reset its idle time */
static int sess_listed(const char *idcopy)
{
    struct dsc$descriptor id;
    session *g;
    dsc_view(&id, idcopy, SID_LEN);
    g = sess_get(&id);
    if (g) sess_put(g);
    return g != NULL;
}

/*
 * The session table (session.h): Online Viewer sessions have a share of
 * their own and replace each other, a host's session is never the one to
 * go, and each time-out runs on the clock that fits it.
 */
static void t_sessions(void)
{
    static const $DESCRIPTOR(zn, "TEST$SESS");
    config c;
    unsigned int zone = 0;
    session *h[8], *a[4], *x;
    char id0[SID_LEN], id1[SID_LEN], id2[SID_LEN];
    int i, ok;
    printf("== session table\n");
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    config_init(&c);
    c.max_sessions = 8;                 /* the viewers' share: 8 / 4 = 2 */
    c.session_idle_min = 30;
    CHECK(sess_start(&c, zone), "session table of 8");

    /* --- the share of the Online Viewers */
    a[0] = sess_new(1); a[1] = sess_new(1);
    CHECK(a[0] && a[1], "two viewer sessions fit into a quarter of eight");
    mem_move(id0, a[0]->id, SID_LEN); mem_move(id1, a[1]->id, SID_LEN);
    /* both are still held by "their request": nothing may be replaced */
    x = sess_new(1);
    CHECK(x == NULL, "a third is refused while the two are being served");
    sess_put(a[0]); sess_put(a[1]);
    plat_test_skew(0, 10);              /* a[1] ... a[2]: 10 ms apart */
    a[2] = sess_new(1);
    CHECK(a[2] != NULL && sess_take_evicted() == 1 && sess_count() == 2,
          "once they are idle, a third replaces one instead of being refused");
    mem_move(id2, a[2]->id, SID_LEN);
    sess_put(a[2]);
    CHECK(!sess_listed(id0) && sess_listed(id1), "the one replaced is the oldest whose document was never asked for");
    /* id1 has now been asked for (sess_listed used it), id2 has not: the
     * next one replaces id2 although id1 is older */
    plat_test_skew(0, 10);
    a[3] = sess_new(1);
    ok = a[3] != NULL;
    if (a[3]) sess_put(a[3]);
    CHECK(ok && sess_listed(id1) && !sess_listed(id2), "a session in use is kept before one that never was");

    /* --- sessions of hosts */
    for (i = 0; i < 6; i++) h[i] = sess_new(0);
    ok = 1;
    for (i = 0; i < 6; i++) ok = ok && h[i] != NULL;
    CHECK(ok && sess_count() == 8, "six sessions of hosts beside them: the table is full");
    h[6] = sess_new(0);
    h[7] = sess_new(0);
    CHECK(h[6] && h[7] && sess_count() == 8 && sess_take_evicted() == 3,
          "two more of hosts take the places of the two viewer sessions");
    CHECK(sess_new(0) == NULL && sess_new(1) == NULL, "a table full of hosts' sessions gives nothing away");
    for (i = 0; i < 8; i++) sess_put(h[i]);
    ok = 1;
    for (i = 0; i < 8; i++) ok = ok && sess_alive(h[i]);
    CHECK(ok, "none of the hosts' sessions was touched");

    /* --- clocks. The system time jumps ahead by an hour (a virtual
     * machine resumed): idle time has not passed, nothing expires. */
    plat_test_skew(3600 * 1000, 0);
    CHECK(sess_alive(h[0]) && sess_count() == 8, "the system time set ahead by an hour: no session has become idle");
    /* the host said when its token expires: that is a point in time */
    h[1]->expires_ms = plat_now_ms() + 600 * 1000u;
    plat_test_skew(601 * 1000, 0);
    CHECK(!sess_alive(h[1]) && sess_alive(h[2]), "a token's expiry follows the system time");
    /* 31 minutes pass without a request */
    plat_test_skew(0, 31 * 60 * 1000);
    sess_sweep();
    CHECK(sess_count() == 0, "31 idle minutes on the monotonic clock: all gone");

    /* --- a viewer session nobody follows up on */
    a[0] = sess_new(1); a[1] = sess_new(1);
    mem_move(id0, a[0]->id, SID_LEN); mem_move(id1, a[1]->id, SID_LEN);
    sess_put(a[0]); sess_put(a[1]);
    (void) sess_listed(id1);            /* its document is asked for */
    plat_test_skew(0, ANON_FIRST_USE_MS + 1000);
    sess_sweep();
    CHECK(!sess_listed(id0) && sess_listed(id1),
          "a viewer session whose document is never asked for goes after two minutes, one in use stays");
    h[0] = sess_new(0);
    sess_put(h[0]);
    plat_test_skew(0, ANON_FIRST_USE_MS + 1000);
    sess_sweep();
    CHECK(sess_alive(h[0]), "that deadline is for viewer sessions only");
    sess_stop();
    config_free(&c);
    lib$delete_vm_zone(&zone);
    /* the clocks stay skewed; nothing after this test depends on them */
}

/* the three small pieces every log line and error page now rests on */
static void t_diag(void)
{
    $DESCRIPTOR_D(o);
    $DESCRIPTOR_D(big);
    struct dsc$descriptor v;
    char seen[8][37];
    int i, j, ok;
    printf("== log lines: text from outside, exit codes in words, references\n");

    v = tv("a\nb\r\tc\x1b[0m\x7f" "d");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "a?b??c?[0m?d"),
          "log_clean: line breaks, tab, ESC and DEL become '?'");
    v = tv("x\xC2\x85y\xC2\x9Bz\xE2\x80\xA8w\xE2\x80\xA9.");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "x??y??z???w???."),
          "log_clean: NEL, CSI, LINE and PARAGRAPH SEPARATOR too - viewers break lines there");
    v = tv("Gr\xC3\xBC\xC3\x9F" "e \xE2\x82\xAC \xF0\x9F\x98\x80 \xC2\xA0\xE2\x80\xA7");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && str$compare_eql(&o, &v) == 0,
          "log_clean: other text passes unchanged (umlauts, euro sign, emoji, U+00A0, U+2027)");
    /* the cut: never inside a character, and marked */
    v = tv("ab\xC3\xA4" "cd");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 4)) && tis(&o, "ab\xC3\xA4..."), "log_clean: cut after a whole character");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 3)) && tis(&o, "ab..."), "log_clean: not in the middle of one");
    v = tv("\xF0\x9F\x98\x80");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 3)) && tis(&o, "..."), "log_clean: a character that does not fit is left out");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 4)) && str$compare_eql(&o, &v) == 0, "log_clean: exactly the limit is not cut");
    for (i = 0; i < 12000; i++) tadd_c(&big, i % 100 == 99 ? '\n' : 'x');
    ok = $VMS_STATUS_SUCCESS(log_clean(&o, &big, LOG_LINE_MAX)) && o.dsc$w_length == LOG_LINE_MAX + 3;
    for (i = 0; ok && i < o.dsc$w_length; i++) ok = o.dsc$a_pointer[i] != '\n';
    CHECK(ok, "log_clean: a 12000-byte message becomes one line of LOG_LINE_MAX bytes and three dots");
    /* bytes that are not UTF-8: a header of a host in an 8-bit character
     * set, or somebody trying. 0x9B alone is CSI to an 8-bit terminal. */
    v = tv("a\x9B" "31m b\xC3 c\xE2\x82 d\xC0\xAF e\xED\xA0\x80 f\xFF");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "a?31m b? c?? d?? e??? f?") &&
          utf8_valid((const unsigned char *) o.dsc$a_pointer, o.dsc$w_length),
          "log_clean: a lone C1 byte, cut-off, overlong and surrogate sequences become '?', byte for byte");
    v = tv("ab\x80\x80\x80\x80\x80\x80" "c");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 7)) && tis(&o, "ab??..."),
          "log_clean: a run of continuation bytes does not eat the message when it is cut");
    v = tv("");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && o.dsc$w_length == 0, "log_clean: empty stays empty");

    /* X-Forwarded-For for the log: addresses and nothing else */
    {
        static const struct { const char *in, *out; } good[] = {
            { "203.0.113.7", "203.0.113.7" },
            { "0.0.0.0", "0.0.0.0" },
            { "255.255.255.255", "255.255.255.255" },
            { "203.0.113.7:4711", "203.0.113.7" },
            { "2001:db8::7", "2001:db8::7" },
            { "2001:DB8::AbCd", "2001:db8::abcd" },
            { "[2001:db8::7]", "2001:db8::7" },
            { "[2001:db8::7]:443", "2001:db8::7" },
            { "::1", "::1" },
            { "::", "::" },
            { "1::", "1::" },
            { "1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8" },
            { "1:2:3:4:5:6:7::", "1:2:3:4:5:6:7::" },
            { "::ffff:192.0.2.1", "::ffff:192.0.2.1" },
            { "1:2:3:4:5:6:192.0.2.1", "1:2:3:4:5:6:192.0.2.1" },
            { "203.0.113.7, 198.51.100.2", "203.0.113.7, 198.51.100.2" },
            { " 203.0.113.7 ,\t2001:db8::7,198.51.100.2 ", "203.0.113.7, 2001:db8::7, 198.51.100.2" },
            { "10.0.0.1,10.0.0.2,10.0.0.3,10.0.0.4", "10.0.0.1, 10.0.0.2, 10.0.0.3, 10.0.0.4" },
            { "10.0.0.1,10.0.0.2,10.0.0.3,10.0.0.4,10.0.0.5,10.0.0.6", "..., 10.0.0.3, 10.0.0.4, 10.0.0.5, 10.0.0.6" },
        };
        static const char *const bad[] = {
            "", " ", "unknown", "203.0.113.7,", ",203.0.113.7", "203.0.113.7,,198.51.100.2",
            "203.0.113", "203.0.113.7.1", "203.0.113.256", "203.0.113.07", "203.0.113.7:", "203.0.113.7:123456",
            "203.0.113.7:80x", "203.0.113.7 198.51.100.2", "203.0.113.7\r\n[INFO] forged", "203.0.113.7\x1b[31m",
            "example.com", "1:2", ":1", "1:", "1:::2", "1::2::3", "12345::", "g::1", "1:2:3:4:5:6:7:8:9",
            "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8::", "::1.2.3", "1:2:3:4:5:6:7:192.0.2.1", "fe80::1%eth0",
            "[203.0.113.7]", "[2001:db8::7", "2001:db8::7]", "[2001:db8::7]443", "[2001:db8::7]:", "[]",
            "203.0.113.7, <script>", "203.0.113.7;198.51.100.2", "\"203.0.113.7\"",
        };
        char big[FWD_MAX + 16];
        size_t k, n = 0;
        int all = 1;
        for (k = 0; k < sizeof good / sizeof good[0]; k++) {
            v = tv(good[k].in);
            if (!(fwd_clients(&o, &v) == 1 && tis(&o, good[k].out))) {
                all = 0;
                printf("       fwd_clients: \"%s\" gave \"%.*s\"\n", good[k].in, (int) o.dsc$w_length, o.dsc$a_pointer);
            }
        }
        CHECK(all, "fwd_clients: IPv4 and IPv6 addresses, with ports and brackets, alone and in lists; of a long "
                   "list the last four");
        all = 1;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            v = tv(bad[k]);
            if (!(fwd_clients(&o, &v) == 0 && o.dsc$w_length == 0)) {
                all = 0;
                printf("       fwd_clients: \"%s\" was taken\n", bad[k]);
            }
        }
        CHECK(all, "fwd_clients: anything else in the header - names, empty entries, control characters, numbers "
                   "out of range, zones, wrong brackets - and nothing of it is shown");
        /* as long as it may be, and one entry longer */
        while (n + 8 <= FWD_MAX) { memcpy(big + n, "1.1.1.1,", 8); n += 8; }
        big[n - 1] = 0;
        v = tv(big);
        CHECK(n - 1 <= FWD_MAX && fwd_clients(&o, &v) == 1 && tis(&o, "..., 1.1.1.1, 1.1.1.1, 1.1.1.1, 1.1.1.1"),
              "fwd_clients: a header of the longest size that is looked at");
        big[n - 1] = ',';
        memcpy(big + n, "1.1.1.1", 8);
        v = tv(big);
        CHECK(strlen(big) > FWD_MAX && fwd_clients(&o, &v) == 0 && o.dsc$w_length == 0,
              "fwd_clients: a longer one is not looked at");
    }

    wx_text(&o, WX_LOAD_DOC, 0);
    CHECK(tis(&o, "worker exit code 14: LibreOffice could not load the document"), "wx_text: the worker's own codes in words");
    wx_text(&o, 0xC0000142ul, 0);
    CHECK(tis(&o, "worker exit code 0xc0000142: a DLL failed to initialise - often the process may not use the "
                  "window station or desktop"), "wx_text: NTSTATUS in hex, as Windows documents it, with its meaning");
    wx_text(&o, 0xC0000FFFul, 0);
    CHECK(tis(&o, "worker exit code 0xc0000fff"), "wx_text: an unknown NTSTATUS is at least readable");
    wx_text(&o, 42, 0);
    CHECK(tis(&o, "worker exit code 42"), "wx_text: an unknown small code stays decimal");
    wx_text(&o, 1816, 0);
    v = tv("ConversionTimeoutSec");
    CHECK(str$position(&o, &v, NULL) > 0, "wx_text: the job limit names the setting");
    wx_text(&o, 0, 11);
    CHECK(tis(&o, "worker ended by signal 11"), "wx_text: a signal (test platform)");

    /* references: version 4 UUIDs, lower case, all different */
    ok = 1;
    for (i = 0; i < 8 && ok; i++) {
        ok = wopi_corr_new(&o) && o.dsc$w_length == 36;
        if (!ok) break;
        memcpy(seen[i], o.dsc$a_pointer, 36);
        seen[i][36] = 0;
        for (j = 0; j < 36 && ok; j++) {
            char c = seen[i][j];
            if (j == 8 || j == 13 || j == 18 || j == 23) ok = c == '-';
            else ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }
        ok = ok && seen[i][14] == '4' && strchr("89ab", seen[i][19]) != NULL;
        for (j = 0; j < i && ok; j++) ok = strcmp(seen[i], seen[j]) != 0;
    }
    CHECK(ok, "wopi_corr_new: xxxxxxxx-xxxx-4xxx-[89ab]xxx-xxxxxxxxxxxx, lower case, never twice");
    str$free1_dx(&o);
    str$free1_dx(&big);
}

int main(void)
{
    /* The runtime checks the trailer of every block of a zone, but by
     * default only reports damage as a status that hardly a caller looks
     * at. For the tests: verify the whole zone at every allocation and
     * release, and end the process at the first damaged block (tdsc.h
     * says why this, and not AddressSanitizer, watches the product's
     * memory). Read when a zone is created, so it is set before the first
     * one; a value from outside wins. */
    setenv("VRT_VM_CHECK", "full,abort", 0);
    t_ds();
    t_text();
    t_json();
    t_url();
    t_policy();
    t_proof();
    t_viewer();
    t_wframe();
    t_editor();
    t_font();
    t_cluster();
    t_version();
    t_http_get();
    t_sessions();
    t_diag();
    /* Each test above frees what it allocated. What a zone still holds
     * now, the code under test has lost: this is the leak check of the
     * product code, which LeakSanitizer cannot do (tdsc.h). */
    printf("== memory\n");
    {
        unsigned long long left = tzones_in_use(NULL);
        CHECK(left == 0, "nothing is left in the zones after all tests");
        if (left) tzones_in_use(stdout);
    }
    printf("\n%d checks, %d failed\n", g_n, g_fail);
    return g_fail != 0;
}
