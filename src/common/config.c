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
 * config.c - configuration checks and host policy (see config.h)
 */
#include "config.h"
#include "text.h"

/* the initializer $DESCRIPTOR uses, for the elements of a table */
#define EXT(lit, app) { { sizeof(lit) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (lit) }, (app) }

/* The formats LibreOffice imports faithfully enough for viewing; the same
 * set Office Online Server offers for its viewers (Word, Excel,
 * PowerPoint, PDF), plus the OpenDocument formats. */
const ext_entry policy_exts[] = {
    EXT("doc", APP_WORD), EXT("docm", APP_WORD), EXT("docx", APP_WORD),
    EXT("dot", APP_WORD), EXT("dotm", APP_WORD), EXT("dotx", APP_WORD),
    EXT("odt", APP_WORD), EXT("rtf", APP_WORD),
    EXT("ods", APP_EXCEL), EXT("xls", APP_EXCEL), EXT("xlsb", APP_EXCEL),
    EXT("xlsm", APP_EXCEL), EXT("xlsx", APP_EXCEL),
    EXT("odp", APP_POWERPOINT), EXT("pot", APP_POWERPOINT), EXT("potm", APP_POWERPOINT),
    EXT("potx", APP_POWERPOINT), EXT("pps", APP_POWERPOINT), EXT("ppsm", APP_POWERPOINT),
    EXT("ppsx", APP_POWERPOINT), EXT("ppt", APP_POWERPOINT), EXT("pptm", APP_POWERPOINT),
    EXT("pptx", APP_POWERPOINT),
    EXT("pdf", APP_PDF),
};
const unsigned policy_nexts = sizeof policy_exts / sizeof policy_exts[0];

/* separators and pieces used by several functions below */
static const $DESCRIPTOR(k_sep, ": ");
static const $DESCRIPTOR(k_https, "https://");
static const $DESCRIPTOR(k_blank, " ");
static const $DESCRIPTOR(k_lbr, "[");
static const $DESCRIPTOR(k_rbr, "]");

void config_init(config *c)
{
    dsc_init(&c->external_url);
    dsc_init(&c->internal_url);
    dsc_init(&c->allowed_hosts);
    dsc_init(&c->viewer_hosts);
    c->viewer_http = 0;
    c->port = 443;
    c->allow_http = 0;
    c->allow_loopback = 0;
    c->max_file_mb = 100;
    c->conv_timeout_s = 120;
    c->threads = 16;
    c->max_sessions = 500;
    c->session_idle_min = 30;
    c->worker_mem_mb = 2048;
    c->edit_mem_mb = 2048;
    c->sandbox_lowil = 1;
    c->sandbox_mitigations = 1;
    c->sandbox_sids = 1;
    c->editing = 0;
    c->broadcast = 0;
    /* sixteen LibreOffices of some 200 MB each, at most: what a server
     * that edits has to spare, and the PDF view for whoever comes after */
    c->reading_docs = 16;
    c->edit_timeout_s = 60;
    c->lock_refresh_s = 600;
    c->autosave_s = 60;
    dsc_init(&c->lo_program_dir);
    dsc_init(&c->lo_book_dir);
    dsc_init(&c->data_dir);
    dsc_init(&c->worker_path);
    dsc_init(&c->fonts_dir);
    dsc_init(&c->font_aliases);
    dsc_init(&c->cluster_dir);
    url_init(&c->ext);
    url_init(&c->intl);
    c->nallowed = 0;
    dsc_init(&c->frame_ancestors);
    c->nviewer = 0;
    dsc_init(&c->viewer_ancestors);
}

void config_free(config *c)
{
    int i;
    str$free1_dx(&c->external_url);
    str$free1_dx(&c->internal_url);
    str$free1_dx(&c->allowed_hosts);
    str$free1_dx(&c->viewer_hosts);
    str$free1_dx(&c->lo_program_dir);
    str$free1_dx(&c->lo_book_dir);
    str$free1_dx(&c->data_dir);
    str$free1_dx(&c->worker_path);
    str$free1_dx(&c->fonts_dir);
    str$free1_dx(&c->font_aliases);
    str$free1_dx(&c->cluster_dir);
    url_free(&c->ext);
    url_free(&c->intl);
    for (i = 0; i < c->nallowed; i++) str$free1_dx(&c->allowed[i]);
    str$free1_dx(&c->frame_ancestors);
    for (i = 0; i < c->nviewer; i++) str$free1_dx(&c->viewer[i]);
    str$free1_dx(&c->viewer_ancestors);
    config_init(c);
}

/* err = message [": " detail]; returns 0 for "return err_set(...)" */
static int err_set(struct dsc$descriptor *err, const struct dsc$descriptor *msg,
                   const struct dsc$descriptor *detail)
{
    if (detail && detail->dsc$w_length)
        str$concat(err, msg, &k_sep, detail, DSC_END);
    else
        str$copy_dx(err, msg);
    return 0;
}

/* the base URLs must be bare origins: discovery appends "/oo/view..." */
static int check_base(url_t *u, const struct dsc$descriptor *raw, struct dsc$descriptor *err, int need_https)
{
    static const $DESCRIPTOR(m_invalid, "ExternalUrl/InternalUrl is not a valid URL");
    static const $DESCRIPTOR(m_path, "ExternalUrl/InternalUrl must not have a path or query");
    static const $DESCRIPTOR(m_https, "ExternalUrl/InternalUrl must use https");
    static const $DESCRIPTOR(k_slash, "/");
    $DESCRIPTOR_D(why);
    struct dsc$descriptor trimmed;
    size_t n = raw->dsc$w_length;
    int ok;
    /* one trailing slash is tolerated ("https://oos.contoso.com/") */
    dsc_part(&trimmed, raw, 0, n && raw->dsc$a_pointer[n - 1] == '/' ? n - 1 : n);
    ok = url_parse(u, &trimmed, &why);
    if (!ok) err_set(err, &m_invalid, &why);
    str$free1_dx(&why);
    if (!ok) return 0;
    if (str$compare_eql(&u->path, &k_slash) != 0 || u->query.dsc$w_length)
        return err_set(err, &m_path, raw);
    if (need_https && !u->https)
        return err_set(err, &m_https, raw);
    return 1;
}

/*
 * A host list ("contoso.com; sp.fabrikam.net"): entries separated by ';',
 * ',' or blanks; "*.x" and ".x" mean the same as "x" (x and its
 * subdomains), as with OOS. Each entry is validated with the URL parser's
 * host rules, so a list entry can never be a spelling the parser would
 * refuse in a request (decimal IPs, user-info, ports).
 */
static int parse_hosts(const struct dsc$descriptor *raw, struct dsc$descriptor *list, int *is_ip, int *n,
                       const struct dsc$descriptor *what, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_many, "too many entries");
    static const $DESCRIPTOR(m_invalid, "invalid entry: ");
    static const $DESCRIPTOR(k_star, "*.");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_slash, "/");
    size_t pos = 0, len = raw->dsc$w_length;
    int i;
    for (i = 0; i < *n; i++) str$free1_dx(&list[i]);
    *n = 0;
    while (pos < len) {
        size_t e = pos;
        struct dsc$descriptor item;
        $DESCRIPTOR_D(probe_s);
        $DESCRIPTOR_D(why);
        url_t probe;
        int ok;
        const char *p = raw->dsc$a_pointer;
        while (e < len && p[e] != ';' && p[e] != ',' && p[e] != ' ' && p[e] != '\t')
            e++;
        dsc_part(&item, raw, pos, e - pos);
        pos = e + 1;
        if (!item.dsc$w_length) continue;
        /* "*.x" and ".x": the prefix is dropped (STR$POSITION = 1 means
         * the string starts with it) */
        if (str$position(&item, &k_star, NULL) == 1) dsc_part(&item, &item, 2, DSC_MAX);
        else if (str$position(&item, &k_dot, NULL) == 1) dsc_part(&item, &item, 1, DSC_MAX);
        if (*n == MAX_ALLOWED_HOSTS) {
            str$concat(err, what, &k_sep, &m_many, DSC_END);
            return 0;
        }
        url_init(&probe);
        ok = $VMS_STATUS_SUCCESS(str$concat(&probe_s, &k_https, &item, DSC_END)) &&
             url_parse(&probe, &probe_s, &why) && str$compare_eql(&probe.path, &k_slash) == 0 &&
             !probe.port_explicit;
        dsc_init(&list[*n]);
        if (ok) ok = $VMS_STATUS_SUCCESS(str$copy_dx(&list[*n], &probe.host));
        is_ip[*n] = probe.host_is_ip;
        url_free(&probe);
        str$free1_dx(&probe_s);
        str$free1_dx(&why);
        if (!ok) {
            str$free1_dx(&list[*n]);
            str$concat(err, what, &k_sep, &m_invalid, &item, DSC_END);
            return 0;
        }
        (*n)++;
    }
    return 1;
}

/* CSP frame-ancestors sources for a host list: https://host, the
 * wildcard source for its subdomains (as in policy_host_allowed; an IP
 * has none), and with http also http://host:<any port> */
static unsigned int add_ancestors(struct dsc$descriptor *out, const struct dsc$descriptor *list,
                                  const int *is_ip, int n, int http)
{
    static const $DESCRIPTOR(k_sub, " https://*.");
    static const $DESCRIPTOR(k_http, " http://");
    static const $DESCRIPTOR(k_anyport, ":*");
    int i;
    unsigned int st = SS$_NORMAL;
    for (i = 0; i < n && $VMS_STATUS_SUCCESS(st); i++) {
        /* an IPv6 literal is written in brackets */
        const struct dsc$descriptor *lb = is_ip[i] == 6 ? &k_lbr : NULL;
        const struct dsc$descriptor *rb = is_ip[i] == 6 ? &k_rbr : NULL;
        if (out->dsc$w_length) st = str$append(out, &k_blank);
        if ($VMS_STATUS_SUCCESS(st))
            st = lb ? str$concat(out, out, &k_https, lb, &list[i], rb, DSC_END)
                    : str$concat(out, out, &k_https, &list[i], DSC_END);
        if ($VMS_STATUS_SUCCESS(st) && !is_ip[i]) st = str$concat(out, out, &k_sub, &list[i], DSC_END);
        if ($VMS_STATUS_SUCCESS(st) && http)
            st = lb ? str$concat(out, out, &k_http, lb, &list[i], rb, &k_anyport, DSC_END)
                    : str$concat(out, out, &k_http, &list[i], &k_anyport, DSC_END);
    }
    return st;
}

int config_finish(config *c, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_noext, "ExternalUrl is not set");
    static const $DESCRIPTOR(m_port, "Port is out of range");
    static const $DESCRIPTOR(m_size, "MaxFileSizeMB must be 1..1024");
    static const $DESCRIPTOR(m_timeout, "ConversionTimeoutSec must be 5..3600");
    static const $DESCRIPTOR(m_threads, "Threads must be 1..256");
    static const $DESCRIPTOR(m_sessions, "MaxSessions must be 1..100000");
    static const $DESCRIPTOR(m_idle, "SessionIdleMinutes must be 1..1440");
    static const $DESCRIPTOR(m_mem, "WorkerMemoryMB must be at least 256");
    static const $DESCRIPTOR(m_emem, "EditWorkerMemoryMB must be at least 256");
    static const $DESCRIPTOR(m_reading, "ReadingViewDocuments must be 0..256");
    static const $DESCRIPTOR(m_lo, "LibreOffice program directory not found");
    static const $DESCRIPTOR(m_data, "data directory not set");
    static const $DESCRIPTOR(m_worker, "worker path not set");
    static const $DESCRIPTOR(m_quotes, "paths must not contain quotes");
    static const $DESCRIPTOR(m_noallowed, "AllowedHosts is empty");
    static const $DESCRIPTOR(m_memory, "out of memory");
    static const $DESCRIPTOR(n_allowed, "AllowedHosts");
    static const $DESCRIPTOR(n_viewer, "OnlineViewerHosts");
    static const $DESCRIPTOR(k_quote, "\"");
    unsigned int st;

    if (!c->external_url.dsc$w_length) return err_set(err, &m_noext, NULL);
    if (!check_base(&c->ext, &c->external_url, err, !c->allow_http)) return 0;
    if (!check_base(&c->intl, c->internal_url.dsc$w_length ? &c->internal_url : &c->external_url, err,
                    !c->allow_http))
        return 0;
    if (c->port == 0 || c->port > 65535) return err_set(err, &m_port, NULL);
    if (c->max_file_mb == 0 || c->max_file_mb > 1024) return err_set(err, &m_size, NULL);
    if (c->conv_timeout_s < 5 || c->conv_timeout_s > 3600) return err_set(err, &m_timeout, NULL);
    if (c->threads == 0 || c->threads > 256) return err_set(err, &m_threads, NULL);
    if (c->max_sessions == 0 || c->max_sessions > 100000) return err_set(err, &m_sessions, NULL);
    if (c->session_idle_min == 0 || c->session_idle_min > 24 * 60) return err_set(err, &m_idle, NULL);
    if (c->worker_mem_mb < 256) return err_set(err, &m_mem, NULL);
    if (c->edit_mem_mb < 256) return err_set(err, &m_emem, NULL);
    /* the documents the service has open share 256 places (app.c,
     * MAX_DOCS) with those that are edited */
    if (c->reading_docs > 256) return err_set(err, &m_reading, NULL);
    if (!c->lo_program_dir.dsc$w_length) return err_set(err, &m_lo, NULL);
    if (!c->data_dir.dsc$w_length) return err_set(err, &m_data, NULL);
    if (!c->worker_path.dsc$w_length) return err_set(err, &m_worker, NULL);
    /* these paths go into a command line inside quotes (Windows) */
    if (str$find_first_in_set(&c->lo_program_dir, &k_quote) || str$find_first_in_set(&c->lo_book_dir, &k_quote) ||
        str$find_first_in_set(&c->data_dir, &k_quote) ||
        str$find_first_in_set(&c->worker_path, &k_quote))
        return err_set(err, &m_quotes, NULL);

    if (!parse_hosts(&c->allowed_hosts, c->allowed, c->allowed_ip, &c->nallowed, &n_allowed, err))
        return 0;
    if (c->nallowed == 0) return err_set(err, &m_noallowed, NULL);
    /* may be empty: then the Online Viewers are off */
    if (!parse_hosts(&c->viewer_hosts, c->viewer, c->viewer_ip, &c->nviewer, &n_viewer, err))
        return 0;

    /* CSP frame-ancestors: our frame may only be embedded by allowed hosts.
     * An Online Viewer frame is meant to be embedded in intranet pages
     * (the embed code of the start page). Those pages may sit on a WOPI
     * host or on a host the documents come from; nowhere else. */
    str$free1_dx(&c->frame_ancestors);
    st = add_ancestors(&c->frame_ancestors, c->allowed, c->allowed_ip, c->nallowed, c->allow_http);
    if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(&c->viewer_ancestors, &c->frame_ancestors);
    if ($VMS_STATUS_SUCCESS(st))
        st = add_ancestors(&c->viewer_ancestors, c->viewer, c->viewer_ip, c->nviewer,
                           c->allow_http || c->viewer_http);
    if (!$VMS_STATUS_SUCCESS(st)) return err_set(err, &m_memory, NULL);
    return 1;
}

/* host equal to an entry, or a subdomain of one: host ends with "." +
 * entry. Never a suffix match where an IP literal is involved, on either
 * side: an address has no subdomains. The entry's side matters as much as
 * the host's - "evil.10.0.0.5" is a well-formed host NAME, and with the
 * entry 10.0.0.5 it ended in "." + entry and was let through, until a
 * fuzz target's cross-check asked for it (test/fuzz/fuzz_url.c). Such a
 * name does not resolve unless somebody controls the resolver the server
 * uses, but an allow-list must not depend on that. */
static int host_in(const struct dsc$descriptor *list, const int *list_ip, int n,
                   const struct dsc$descriptor *host, int host_is_ip)
{
    int i;
    size_t hl = host->dsc$w_length;
    for (i = 0; i < n; i++) {
        const struct dsc$descriptor *a = &list[i];
        size_t al = a->dsc$w_length;
        if (str$compare_eql(host, a) == 0) return 1;
        if (!host_is_ip && !list_ip[i] && hl > al + 1 && host->dsc$a_pointer[hl - al - 1] == '.') {
            struct dsc$descriptor tail;
            dsc_part(&tail, host, hl - al, al);
            if (str$compare_eql(&tail, a) == 0) return 1;
        }
    }
    return 0;
}

int policy_host_allowed(const config *c, const url_t *u)
{
    if (!u->https && !c->allow_http) return 0;
    return host_in(c->allowed, c->allowed_ip, c->nallowed, &u->host, u->host_is_ip);
}

/* one path segment, with "%2e" read as the dot it stands for: is it "."
 * or ".."? */
static int dot_segment(const char *p, size_t n)
{
    size_t i = 0, dots = 0;
    while (i < n) {
        if (p[i] == '.') {
            i++;
        } else if (i + 2 < n && p[i] == '%' && p[i + 1] == '2' && (p[i + 2] == 'e' || p[i + 2] == 'E')) {
            i += 3;
        } else {
            return 0;
        }
        dots++;
    }
    return dots == 1 || dots == 2;
}

/* "wopi" at the start of a segment, in either case (ASCII, byte by byte:
 * STR$CASE_BLIND_COMPARE would fold more than letters - see dsc.h) */
static int starts_wopi(const char *p, size_t n)
{
    static const $DESCRIPTOR(k_wopi, "wopi");
    size_t i;
    if (n < k_wopi.dsc$w_length) return 0;
    for (i = 0; i < k_wopi.dsc$w_length; i++) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
        if (c != k_wopi.dsc$a_pointer[i]) return 0;
    }
    return 1;
}

static int is_files(const char *p, size_t n)
{
    static const $DESCRIPTOR(k_files, "files");
    size_t i;
    if (n != k_files.dsc$w_length) return 0;
    for (i = 0; i < n; i++) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
        if (c != k_files.dsc$a_pointer[i]) return 0;
    }
    return 1;
}

int policy_wopisrc_path(const struct dsc$descriptor *path)
{
    const char *p = path->dsc$a_pointer;
    size_t n = path->dsc$w_length, i = 0, seg, len;
    int prev_wopi = 0, after_files = 0, shape = 0;
    /* segment by segment; an empty one (a doubled slash, the end after a
     * final slash) is neither a name nor an id */
    while (i < n) {
        if (p[i] != '/') return 0;                 /* a path starts with a slash */
        seg = ++i;
        while (i < n && p[i] != '/') i++;
        len = i - seg;
        if (dot_segment(p + seg, len)) return 0;
        {
            /* an encoded slash or backslash: a server that decodes it
             * before it resolves the path sees other segments than these */
            size_t k;
            for (k = seg; k + 2 < i; k++) {
                if (p[k] == '%' && ((p[k + 1] == '2' && (p[k + 2] == 'f' || p[k + 2] == 'F')) ||
                                    (p[k + 1] == '5' && (p[k + 2] == 'c' || p[k + 2] == 'C'))))
                    return 0;
            }
        }
        if (after_files && len) shape = 1;         /* "wopi..." "files" <id>    */
        after_files = prev_wopi && is_files(p + seg, len);
        prev_wopi = starts_wopi(p + seg, len);
    }
    return shape;
}

int policy_viewer_host(const config *c, const struct dsc$descriptor *host, int host_is_ip)
{
    return c->nviewer > 0 && host_in(c->viewer, c->viewer_ip, c->nviewer, host, host_is_ip);
}

static int ip4_allowed(const config *c, const unsigned char *a)
{
    if (a[0] == 0) return 0;                                  /* 0.0.0.0/8      */
    if (a[0] == 127) return c->allow_loopback;                /* loopback       */
    if (a[0] == 169 && a[1] == 254) return 0;                 /* link-local     */
    if (a[0] >= 224) return 0;                                /* multicast, 240/4, broadcast */
    return 1;
}

/*
 * An IPv6 address can carry an IPv4 address inside, and what then answers
 * is the IPv4 one - reached directly or through a translator or a tunnel.
 * The IPv4 rules have to be asked for it, or "the loopback address" and
 * "the link-local range" are refused in one spelling and accepted in
 * another:
 *   ::ffff:a.b.c.d    IPv4-mapped: the socket connects to a.b.c.d
 *   64:ff9b::a.b.c.d  the well-known NAT64 prefix (RFC 6052): a gateway
 *                     passes the connection on to a.b.c.d
 *   2002:AABB:CCDD::  6to4 (RFC 3056): the packet is tunnelled to a.b.c.d
 *   ::a.b.c.d         "IPv4-compatible", long deprecated (RFC 4291): no
 *                     host has such an address. Refused as a whole, apart
 *                     from ::1, which is the loopback address.
 */
int policy_ip_allowed(const config *c, int family, const unsigned char *a)
{
    static const unsigned char mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    static const unsigned char nat64[12] = { 0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0 };
    int i;
    if (family == 4) return ip4_allowed(c, a);
    if (family != 6) return 0;
    if (mem_eq(a, mapped, 12) || mem_eq(a, nat64, 12)) return ip4_allowed(c, a + 12);
    if (a[0] == 0x20 && a[1] == 0x02) return ip4_allowed(c, a + 2);
    for (i = 0; i < 12 && a[i] == 0; i++)
        ;
    if (i == 12) {
        /* ::/96 - of which only ::1 is an address */
        if (a[12] == 0 && a[13] == 0 && a[14] == 0 && a[15] == 1) return c->allow_loopback;
        return 0;                                             /* ::, ::a.b.c.d  */
    }
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return 0;      /* fe80::/10      */
    if (a[0] == 0xFF) return 0;                               /* multicast      */
    return 1;
}

int policy_app_for(const struct dsc$descriptor *filename, struct dsc$descriptor *ext)
{
    int dot = dsc_rposition(filename, '.');
    struct dsc$descriptor e;
    unsigned i;
    if (dot == 0) return APP_NONE;
    /* the extension starts after the dot: 0-based offset = 1-based dot */
    dsc_part(&e, filename, (size_t) dot, DSC_MAX);
    if (e.dsc$w_length == 0 || e.dsc$w_length > 8) return APP_NONE;
    for (i = 0; i < policy_nexts; i++) {
        const struct dsc$descriptor *k = &policy_exts[i].ext;
        /* the table holds ASCII constants, so the case-blind comparison
         * is exact once the lengths match */
        if (e.dsc$w_length == k->dsc$w_length && str$case_blind_compare(&e, k) == 0) {
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(ext, k))) return APP_NONE;
            return policy_exts[i].app;
        }
    }
    return APP_NONE;
}
