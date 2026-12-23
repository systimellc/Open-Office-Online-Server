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
#include "dscacc.h"   /* every element of a table through its descriptor (rule 21) */
#include "text.h"
#include "plat.h"   /* plat_log_set_level / plat_log_set_keep_days: the logging
                     * level and retention are pushed to the platform logger */

/* the initializer of an element of the table: its control block head, as
 * blk_init would write it (a constant table has no _init routine), and the
 * initializer $DESCRIPTOR uses */
#define EXT(lit, app) { { ext_entry_BID, 0, sizeof(ext_entry) },                       \
                        { sizeof(lit) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (lit) }, (app) }

/* The formats LibreOffice imports faithfully enough for viewing; the same
 * set Office Online Server offers for its viewers (Word, Excel,
 * PowerPoint, PDF), plus the OpenDocument formats. */
static const ext_entry policy_exts_[] = {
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
static const $ARRAY(policy_exts, policy_exts_);     /* each entry by its place */
const unsigned policy_nexts = sizeof policy_exts_ / sizeof policy_exts_[0];

/*
* Function: policy_ext
*
* Description: Entry i of the table of extensions, in its place (arr_ref: the
*              entry holds the extension's descriptor). An i of policy_nexts or
*              more is a program error.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       i          unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
const ext_entry *policy_ext(unsigned i)
{
    return (const ext_entry *) arr_ref(&policy_exts, i, sizeof(ext_entry));
}

/* separators and pieces used by several functions below */
static const $DESCRIPTOR(k_sep, ": ");
static const $DESCRIPTOR(k_https, "https://");
static const $DESCRIPTOR(k_blank, " ");
static const $DESCRIPTOR(k_lbr, "[");
static const $DESCRIPTOR(k_rbr, "]");

/*
* Function: config_init
*
* Description: Gives every field of c its default value (empty strings, the
*              documented defaults of the numbers and switches), before the
*              configuration is loaded.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No cluster directory (ClusterLockDir removed)
*   2026-12-12  Bruli       Claude       The control block head first (dsc.h, "control blocks")
*   2026-12-20  Bruli       Claude       sandbox_trial off: it is the self-test's alone
*
* Copyright: (C) Bruli, 2026
*
*/
void config_init(config *c)
{
    blk_init(&c->blk, config_BID, sizeof *c);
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
    c->sandbox_trial = 0;               /* the self-test's alone (config.h) */
    c->sandbox_sids = 1;
    c->editing = 0;
    c->broadcast = 0;
    c->onenote = 0;
    c->onenote_edit = 0;
    c->one_webfonts = 1;
    /* sixteen LibreOffices of some 200 MB each, at most: what a server
     * that edits has to spare, and the PDF view for whoever comes after */
    c->reading_docs = 16;
    /* Three LibreOffices kept started, and one for every ten documents
     * open beyond thirty: what the first open after a quiet while and the
     * opens of a busy hour need, so that a user waits for the document and
     * not for LibreOffice. Each holds the memory of a LibreOffice that has
     * no document yet - 90 MB on the Linux test machine (e2e.py,
     * warm_checks) - until it is taken (README, "Warm workers"). */
    c->warm_min = 3;
    c->warm_pct = 10;
    c->edit_timeout_s = 60;
    c->lock_refresh_s = 600;
    c->autosave_s = 60;
    c->log_keep_days = 30;        /* a month of rotated logs; 0 = keep forever */
    dsc_init(&c->lo_program_dir);
    dsc_init(&c->lo_book_dir);
    dsc_init(&c->data_dir);
    dsc_init(&c->log_dir);
    dsc_init(&c->worker_path);
    dsc_init(&c->fonts_dir);
    dsc_init(&c->font_aliases);
    url_init(&c->ext);
    url_init(&c->intl);
    c->nallowed = 0;
    dsc_init(&c->frame_ancestors);
    c->nviewer = 0;
    dsc_init(&c->viewer_ancestors);
}

/*
* Function: host_at
*
* Description: Entry i of a host list (AllowedHosts, OnlineViewerHosts): a
*              string of the configuration's own table, which does not move
*              while the configuration lives. An i outside the table is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc$descriptor_a *  const           IN
*       i          int                 -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor *host_at(const struct dsc$descriptor_a *list, int i)
{
    ARR_IN(list);
    PROGRAM_ERROR_IF(i < 0, "a host list entry before the first");
    return (struct dsc$descriptor *) arr_ref(list, (size_t) i, sizeof(struct dsc$descriptor));
}

/*
* Function: config_free
*
* Description: Every string the configuration owns, then config_init again: the
*              structure is left empty and valid, so a second config_free, or
*              reading a new configuration into it, is safe.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No cluster directory (ClusterLockDir removed)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void config_free(config *c)
{
    BLK_IN(c, config);
    struct dsc$descriptor_a hosts;      /* a host list, as the table it is */
    int i;
    str$free1_dx(&c->external_url);
    str$free1_dx(&c->internal_url);
    str$free1_dx(&c->allowed_hosts);
    str$free1_dx(&c->viewer_hosts);
    str$free1_dx(&c->lo_program_dir);
    str$free1_dx(&c->lo_book_dir);
    str$free1_dx(&c->data_dir);
    str$free1_dx(&c->log_dir);
    str$free1_dx(&c->worker_path);
    str$free1_dx(&c->fonts_dir);
    str$free1_dx(&c->font_aliases);
    url_free(&c->ext);
    url_free(&c->intl);
    ARR_OF(hosts, c->allowed);
    for (i = 0; i < c->nallowed; i++) str$free1_dx(host_at(&hosts, i));
    str$free1_dx(&c->frame_ancestors);
    ARR_OF(hosts, c->viewer);
    for (i = 0; i < c->nviewer; i++) str$free1_dx(host_at(&hosts, i));
    str$free1_dx(&c->viewer_ancestors);
    config_init(c);
}

/*
* Function: err_set
*
* Description: err = message [": " detail]; returns 0 for "return err_set(...)"
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       err        dsc$descriptor *  -               IN/OUT
*       msg        dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err, msg or
*               detail are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int err_set(struct dsc$descriptor *err, const struct dsc$descriptor *msg,
                   const struct dsc$descriptor *detail)
{
    DSC_IN(err);
    DSC_IN(msg);
    DSC_IN_OPT(detail);
    if (detail && detail->dsc$w_length)
        str$concat(err, msg, &k_sep, detail, DSC_END);
    else
        str$copy_dx(err, msg);
    return 0;
}

/*
* Function: check_base
*
* Description: Parses ExternalUrl or InternalUrl raw (a trailing '/' ignored)
*              into u and checks that it is a bare origin - no path, no query,
*              as discovery appends "/oo/view..." to it - and that it uses
*              https where need_https. 1, or 0 with the reason in err.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       u           url_t *           -               IN/OUT
*       raw         dsc$descriptor *  const           IN
*       err         dsc$descriptor *  -               IN/OUT
*       need_https  int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if raw or err
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if u is not a
*               valid url_t.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int check_base(url_t *u, const struct dsc$descriptor *raw, struct dsc$descriptor *err, int need_https)
{
    BLK_IN(u, url_t);
    DSC_IN(raw);
    DSC_IN(err);
    static const $DESCRIPTOR(m_invalid, "ExternalUrl/InternalUrl is not a valid URL");
    static const $DESCRIPTOR(m_path, "ExternalUrl/InternalUrl must not have a path or query");
    static const $DESCRIPTOR(m_https, "ExternalUrl/InternalUrl must use https");
    static const $DESCRIPTOR(k_slash, "/");
    $DESCRIPTOR_D(why);
    struct dsc$descriptor trimmed;
    size_t n = raw->dsc$w_length;
    int ok;
    /* one trailing slash is tolerated ("https://oos.contoso.com/") */
    dsc_part(&trimmed, raw, 0, n && ch_at(raw, n - 1) == '/' ? n - 1 : n);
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
* Function: parse_hosts
*
* Description: A host list ("contoso.com; sp.fabrikam.net"): entries separated
*              by ';', ',' or blanks; "*.x" and ".x" mean the same as "x" (x
*              and its subdomains), as with OOS. Each entry is validated with
*              the URL parser's host rules, so a list entry can never be a
*              spelling the parser would refuse in a request (decimal IPs,
*              user-info, ports).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       raw        dsc$descriptor *    const           IN
*       list       dsc$descriptor_a *  const           IN
*       is_ip      dsc$descriptor_a *  const           IN
*       n          int *               -               IN/OUT
*       what       dsc$descriptor *    const           IN
*       err        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if raw, what or
*               err are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_hosts(const struct dsc$descriptor *raw, const struct dsc$descriptor_a *list,
                       const struct dsc$descriptor_a *is_ip, int *n, const struct dsc$descriptor *what,
                       struct dsc$descriptor *err)
{
    DSC_IN(raw);
    DSC_IN(what);
    DSC_IN(err);
    ARR_IN(list);
    ARR_IN(is_ip);
    DSC_IN(what);
    DSC_IN(err);
    static const $DESCRIPTOR(m_many, "too many entries");
    static const $DESCRIPTOR(m_invalid, "invalid entry: ");
    static const $DESCRIPTOR(k_star, "*.");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_slash, "/");
    size_t pos = 0, len = raw->dsc$w_length;
    int i;
    for (i = 0; i < *n; i++) str$free1_dx(host_at(list, i));
    *n = 0;
    while (pos < len) {
        size_t e = pos;
        struct dsc$descriptor item;
        $DESCRIPTOR_D(probe_s);
        $DESCRIPTOR_D(why);
        url_t probe;
        int ok;
        while (e < len && ch_at(raw, e) != ';' && ch_at(raw, e) != ',' && ch_at(raw, e) != ' ' &&
               ch_at(raw, e) != '\t')
            e++;
        dsc_part(&item, raw, pos, e - pos);
        pos = e + 1;
        if (!item.dsc$w_length) continue;
        /* "*.x" and ".x": the prefix is dropped (STR$POSITION = 1 means
         * the string starts with it) */
        if (str$position(&item, &k_star, NULL) == 1) dsc_part(&item, &item, 2, DSC_MAX);
        else if (str$position(&item, &k_dot, NULL) == 1) dsc_part(&item, &item, 1, DSC_MAX);
        if ((size_t) *n == arr_count(list) || (size_t) *n == arr_count(is_ip)) {
            str$concat(err, what, &k_sep, &m_many, DSC_END);
            return 0;
        }
        url_init(&probe);
        ok = $VMS_STATUS_SUCCESS(str$concat(&probe_s, &k_https, &item, DSC_END)) &&
             url_parse(&probe, &probe_s, &why) && str$compare_eql(&probe.path, &k_slash) == 0 &&
             !probe.port_explicit;
        dsc_init(host_at(list, *n));
        if (ok) ok = $VMS_STATUS_SUCCESS(str$copy_dx(host_at(list, *n), &probe.host));
        arr_set_int(is_ip, (size_t) *n, probe.host_is_ip);
        url_free(&probe);
        str$free1_dx(&probe_s);
        str$free1_dx(&why);
        if (!ok) {
            str$free1_dx(host_at(list, *n));
            str$concat(err, what, &k_sep, &m_invalid, &item, DSC_END);
            return 0;
        }
        (*n)++;
    }
    return 1;
}

/*
* Function: add_ancestors
*
* Description: CSP frame-ancestors sources for a host list: https://host, the
*              wildcard source for its subdomains (as in policy_host_allowed;
*              an IP has none), and with http also http://host:<any port>
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor *    -               IN/OUT
*       list       dsc$descriptor_a *  const           IN
*       is_ip      dsc$descriptor_a *  const           IN
*       n          int                 -               IN
*       http       int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int add_ancestors(struct dsc$descriptor *out, const struct dsc$descriptor_a *list,
                                  const struct dsc$descriptor_a *is_ip, int n, int http)
{
    DSC_IN(out);
    ARR_IN(list);
    ARR_IN(is_ip);
    static const $DESCRIPTOR(k_sub, " https://*.");
    static const $DESCRIPTOR(k_http, " http://");
    static const $DESCRIPTOR(k_anyport, ":*");
    int i;
    unsigned int st = SS$_NORMAL;
    for (i = 0; i < n && $VMS_STATUS_SUCCESS(st); i++) {
        const struct dsc$descriptor *host = host_at(list, i);
        int ip = arr_int(is_ip, (size_t) i);
        /* an IPv6 literal is written in brackets */
        const struct dsc$descriptor *lb = ip == 6 ? &k_lbr : NULL;
        const struct dsc$descriptor *rb = ip == 6 ? &k_rbr : NULL;
        if (out->dsc$w_length) st = str$append(out, &k_blank);
        if ($VMS_STATUS_SUCCESS(st))
            st = lb ? str$concat(out, out, &k_https, lb, host, rb, DSC_END)
                    : str$concat(out, out, &k_https, host, DSC_END);
        if ($VMS_STATUS_SUCCESS(st) && !ip) st = str$concat(out, out, &k_sub, host, DSC_END);
        if ($VMS_STATUS_SUCCESS(st) && http)
            st = lb ? str$concat(out, out, &k_http, lb, host, rb, &k_anyport, DSC_END)
                    : str$concat(out, out, &k_http, host, &k_anyport, DSC_END);
    }
    return st;
}

/*
* Function: config_finish
*
* Description: 1 if usable; otherwise err names the first problem
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through plat_log_set_keep_days, plat_log_set_level: changes
*               g_log_keep and g_log_level.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int config_finish(config *c, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(err);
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
    static const $DESCRIPTOR(m_warm, "WarmWorkers must be 0..64");
    static const $DESCRIPTOR(m_warm_pct, "WarmWorkersPercent must be 0..100");
    static const $DESCRIPTOR(m_lo, "LibreOffice program directory not found");
    static const $DESCRIPTOR(m_data, "data directory not set");
    static const $DESCRIPTOR(m_worker, "worker path not set");
    static const $DESCRIPTOR(m_quotes, "paths must not contain quotes");
    static const $DESCRIPTOR(m_noallowed, "AllowedHosts is empty");
    static const $DESCRIPTOR(m_memory, "out of memory");
    static const $DESCRIPTOR(n_allowed, "AllowedHosts");
    static const $DESCRIPTOR(n_viewer, "OnlineViewerHosts");
    static const $DESCRIPTOR(k_quote, "\"");
    struct dsc$descriptor_a allowed, allowed_ip, viewer, viewer_ip;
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
    /* 64: the pool's room for each LibreOffice (app.c, APP_WARM_MAX) */
    if (c->warm_min > 64) return err_set(err, &m_warm, NULL);
    if (c->warm_pct > 100) return err_set(err, &m_warm_pct, NULL);
    if (!c->lo_program_dir.dsc$w_length) return err_set(err, &m_lo, NULL);
    if (!c->data_dir.dsc$w_length) return err_set(err, &m_data, NULL);
    if (!c->worker_path.dsc$w_length) return err_set(err, &m_worker, NULL);
    /* these paths go into a command line inside quotes (Windows) */
    if (str$find_first_in_set(&c->lo_program_dir, &k_quote) || str$find_first_in_set(&c->lo_book_dir, &k_quote) ||
        str$find_first_in_set(&c->data_dir, &k_quote) ||
        str$find_first_in_set(&c->worker_path, &k_quote))
        return err_set(err, &m_quotes, NULL);

    /* the host lists and their IP marks, as the tables they are */
    ARR_OF(allowed, c->allowed);
    ARR_OF(allowed_ip, c->allowed_ip);
    ARR_OF(viewer, c->viewer);
    ARR_OF(viewer_ip, c->viewer_ip);
    if (!parse_hosts(&c->allowed_hosts, &allowed, &allowed_ip, &c->nallowed, &n_allowed, err))
        return 0;
    if (c->nallowed == 0) return err_set(err, &m_noallowed, NULL);
    /* may be empty: then the Online Viewers are off */
    if (!parse_hosts(&c->viewer_hosts, &viewer, &viewer_ip, &c->nviewer, &n_viewer, err))
        return 0;

    /* CSP frame-ancestors: our frame may only be embedded by allowed hosts.
     * An Online Viewer frame is meant to be embedded in intranet pages
     * (the embed code of the start page). Those pages may sit on a WOPI
     * host or on a host the documents come from; nowhere else. */
    str$free1_dx(&c->frame_ancestors);
    st = add_ancestors(&c->frame_ancestors, &allowed, &allowed_ip, c->nallowed, c->allow_http);
    if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(&c->viewer_ancestors, &c->frame_ancestors);
    if ($VMS_STATUS_SUCCESS(st))
        st = add_ancestors(&c->viewer_ancestors, &viewer, &viewer_ip, c->nviewer,
                           c->allow_http || c->viewer_http);
    if (!$VMS_STATUS_SUCCESS(st)) return err_set(err, &m_memory, NULL);

    /* LoggingLevel is a developer-only debug switch (1..5); it is never
     * written by the installer, so an absent value reads as 0 here. A value
     * outside 1..5 (including the absent 0) is not an error - it falls back
     * to the normal level 3 (INFO), so a typo never stops the service. The
     * level is pushed to the platform logger, which filters every line by it. */
    if (c->logging_level < 1 || c->logging_level > 5) c->logging_level = 3;
    plat_log_set_level((int) c->logging_level);

    /* LogRetentionDays: how many days of rotated logs to keep. 0 means keep
     * forever (cleanup disabled); any other value is capped at ten years so a
     * typo cannot turn cleanup effectively off while looking finite. The limit
     * is pushed to the platform logger, which runs the cleanup. */
    if (c->log_keep_days > 3650) c->log_keep_days = 3650;
    plat_log_set_keep_days((int) c->log_keep_days);
    return 1;
}

/*
* Function: host_in
*
* Description: host equal to an entry, or a subdomain of one: host ends with
*              "." + entry. Never a suffix match where an IP literal is
*              involved, on either side: an address has no subdomains. The
*              entry's side matters as much as the host's - "evil.10.0.0.5" is
*              a well-formed host NAME, and with the entry 10.0.0.5 it ended in
*              "." + entry and was let through, until a fuzz target's
*              cross-check asked for it (test/fuzz/fuzz_url.c). Such a name
*              does not resolve unless somebody controls the resolver the
*              server uses, but an allow-list must not depend on that.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       list        dsc$descriptor_a *  const           IN
*       list_ip     dsc$descriptor_a *  const           IN
*       n           int                 -               IN
*       host        dsc$descriptor *    const           IN
*       host_is_ip  int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int host_in(const struct dsc$descriptor_a *list, const struct dsc$descriptor_a *list_ip, int n,
                   const struct dsc$descriptor *host, int host_is_ip)
{
    DSC_IN(host);
    ARR_IN(list);
    ARR_IN(list_ip);
    DSC_IN(host);
    int i, in = 0;
    size_t hl = host->dsc$w_length;
    for (i = 0; !in && i < n; i++) {
        const struct dsc$descriptor *a = host_at(list, i);
        size_t al = a->dsc$w_length;
        struct dsc$descriptor tail;
        in = str$compare_eql(host, a) == 0;
        /* a subdomain: the entry at the end, after a dot */
        if (!in && !host_is_ip && !arr_int(list_ip, (size_t) i) && hl > al + 1 && ch_at(host, hl - al - 1) == '.') {
            dsc_part(&tail, host, hl - al, al);
            in = str$compare_eql(&tail, a) == 0;
        }
    }
    return in;
}

/*
* Function: policy_host_allowed
*
* Description: Is this URL acceptable as WOPISrc / CloseUrl? Scheme https (or
*              http when allow_http), host equal to an allowed entry or a
*              subdomain of one, the way Office Online Server's allow list
*              (New-OfficeWebAppsHost) works.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*       u          url_t *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or u is not a valid url_t.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_host_allowed(const config *c, const url_t *u)
{
    BLK_IN(c, config);
    BLK_IN(u, url_t);
    if (!u->https && !c->allow_http) return 0;
    struct dsc$descriptor_a hosts, ips;
    ARR_OF(hosts, c->allowed);
    ARR_OF(ips, c->allowed_ip);
    return host_in(&hosts, &ips, c->nallowed, &u->host, u->host_is_ip);
}

/*
* Function: dot_segment
*
* Description: one path segment, with "%2e" read as the dot it stands for: is
*              it "." or ".."?
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       seg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int dot_segment(const struct dsc$descriptor *seg)
{
    DSC_IN(seg);
    size_t n = seg->dsc$w_length, i = 0, dots = 0;
    while (i < n) {
        if (ch_at(seg, i) == '.') {
            i++;
        } else if (i + 2 < n && ch_at(seg, i) == '%' && ch_at(seg, i + 1) == '2' && (ch_at(seg, i + 2) == 'e' || ch_at(seg, i + 2) == 'E')) {
            i += 3;
        } else {
            return 0;
        }
        dots++;
    }
    return dots == 1 || dots == 2;
}

/*
* Function: starts_wopi
*
* Description: "wopi" at the start of a segment, in either case (ASCII, byte by
*              byte: STR$CASE_BLIND_COMPARE would fold more than letters - see
*              dsc.h)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       seg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int starts_wopi(const struct dsc$descriptor *seg)
{
    DSC_IN(seg);
    static const $DESCRIPTOR(k_wopi, "wopi");
    size_t i;
    if (seg->dsc$w_length < k_wopi.dsc$w_length) return 0;
    for (i = 0; i < k_wopi.dsc$w_length; i++) {
        unsigned c = ch_at(seg, i);
        if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
        if (c != ch_at(&k_wopi, i)) return 0;
    }
    return 1;
}

/*
* Function: is_word
*
* Description: 1 if the whole path segment seg is the lower-case word word, in
*              either case ("files" and "folders" of a WOPISrc), else 0 - the
*              same byte-wise folding as in starts_wopi, and for the same
*              reason.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       seg        dsc$descriptor *  const           IN
*       word       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seg or word
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Was is_files; compares with any word
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_word(const struct dsc$descriptor *seg, const struct dsc$descriptor *word)
{
    DSC_IN(seg);
    DSC_IN(word);
    size_t i, n = seg->dsc$w_length;
    if (n != word->dsc$w_length) return 0;
    for (i = 0; i < n; i++) {
        unsigned c = ch_at(seg, i);
        if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
        if (c != ch_at(word, i)) return 0;
    }
    return 1;
}

/*
* Function: policy_wopisrc_kind
*
* Description: The kind of WOPI resource the path of a WOPISrc names:
*              WOPISRC_FILE for a segment that begins with "wopi", then
*              "files", then the id; WOPISRC_FOLDER for "wopi...", "folders",
*              id (a OneNote notebook); 0 for anything else, and for any path
*              with a "." or ".." segment or a slash or backslash hidden in a
*              percent-escape (config.h says why).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       Was policy_wopisrc_path; folders as well
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_wopisrc_kind(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(k_files, "files");
    static const $DESCRIPTOR(k_folders, "folders");
    size_t n = path->dsc$w_length, i = 0, seg, len;
    struct dsc$descriptor part;
    int prev_wopi = 0, after = 0, shape = 0;
    while (i < n) {
        if (ch_at(path, i) != '/') return 0;                 /* a path starts with a slash */
        seg = ++i;
        while (i < n && ch_at(path, i) != '/') i++;
        len = i - seg;
        dsc_part(&part, path, seg, len);
        if (dot_segment(&part)) return 0;
        {
            size_t k;
            for (k = seg; k + 2 < i; k++) {
                if (ch_at(path, k) == '%' && ((ch_at(path, k + 1) == '2' && (ch_at(path, k + 2) == 'f' || ch_at(path, k + 2) == 'F')) ||
                                    (ch_at(path, k + 1) == '5' && (ch_at(path, k + 2) == 'c' || ch_at(path, k + 2) == 'C'))))
                    return 0;
            }
        }
        /* "wopi..." "files" <id> is a file, "wopi..." "folders" <id> a
         * folder; the first such triple decides */
        if (after && len && !shape) shape = after;
        after = !prev_wopi ? 0 : is_word(&part, &k_files) ? WOPISRC_FILE : is_word(&part, &k_folders) ? WOPISRC_FOLDER : 0;
        prev_wopi = starts_wopi(&part);
    }
    return shape;
}

/*
* Function: policy_wopisrc_path
*
* Description: 1 if the path of a WOPISrc is that of a WOPI file
*              (policy_wopisrc_kind), else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Now a call of policy_wopisrc_kind
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_wopisrc_path(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    return policy_wopisrc_kind(path) == WOPISRC_FILE;
}

/*
* Function: policy_viewer_host
*
* Description: Online Viewers: may a document opened by its address come from
*              this host (the host of a URL, the server of a UNC path; lower
*              case)? The same matching as for AllowedHosts, against
*              OnlineViewerHosts. Always 0 when that list is empty - the
*              viewers are off.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       c           config *          const           IN
*       host        dsc$descriptor *  const           IN
*       host_is_ip  int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_viewer_host(const config *c, const struct dsc$descriptor *host, int host_is_ip)
{
    BLK_IN(c, config);
    DSC_IN(host);
    struct dsc$descriptor_a hosts, ips;
    ARR_OF(hosts, c->viewer);
    ARR_OF(ips, c->viewer_ip);
    return c->nviewer > 0 && host_in(&hosts, &ips, c->nviewer, host, host_is_ip);
}

/*
* Function: path_sep
*
* Description: '\' or '/': Windows takes either between the names of a path
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          char      -               IN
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
static int path_sep(char c)
{
    return c == '\\' || c == '/';
}

/*
* Function: vanishing_name
*
* Description: A name in a path that Windows does not keep as it is written:
*              "." and ".." stand for another directory, and a name of nothing
*              but periods and blanks is dropped or cut when the path is
*              normalised. Any of them can turn "X:\name" back into the root,
*              so none is counted as a name.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int vanishing_name(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    size_t i;
    for (i = 0; i < name->dsc$w_length; i++) {
        if (ch_at(name, i) != '.' && ch_at(name, i) != ' ') return 0;
    }
    return 1;
}

/*
* Function: policy_log_dir
*
* Description: May setup take this path as LogDirectory?
*
*              Setup makes that folder the server's own: it replaces the
*              folder's access control list (SYSTEM, Administrators, the
*              service account), and everything below inherits the new list.
*              Pointed at the root of a drive or of a share, that would take
*              the whole volume away from everybody else in one call. So a
*              LogDirectory has to be a folder BELOW a root, fully qualified:
*                  X:\name[\...]                a drive, a separator, at least one name
*                  \\server\share\name[\...]    a share, then at least one name
*              Refused: a root ("D:\", "\\srv\logs"); a relative path ("logs",
*              "D:logs"), which would be resolved against the service's working
*              directory, nobody's choice; a path with a "." or ".." name or a
*              name of only periods and blanks, which Windows resolves to
*              another directory than the one written ("D:\x\.." is the root);
*              a device or extended-length path ("\\.\...", "\\?\..."), whose
*              root sits one name further in. '\' and '/' both separate;
*              doubled and trailing separators do not count.
*
*              A check of the path as it is written, not of the file system: a
*              junction that leads to a root is not seen. And it does not make
*              a shared folder safe to name - README says that the folder has
*              to be one for the logs alone.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_log_dir(const struct dsc$descriptor *dir)
{
    DSC_IN(dir);
    size_t n = dir->dsc$w_length, i, start, names = 0, need;
    struct dsc$descriptor name;
    if (n >= 3 && ((ch_at(dir, 0) >= 'A' && ch_at(dir, 0) <= 'Z') || (ch_at(dir, 0) >= 'a' && ch_at(dir, 0) <= 'z')) && ch_at(dir, 1) == ':' && path_sep(ch_at(dir, 2))) {
        i = 3;
        need = 1;                       /* X:\ and at least one name below it */
    } else if (n >= 2 && path_sep(ch_at(dir, 0)) && path_sep(ch_at(dir, 1))) {
        i = 2;
        need = 3;                       /* \\server\share and a name below it */
    } else {
        return 0;                       /* relative, or relative to a drive ("X:logs") */
    }
    /* name by name; doubled separators and trailing ones are passed over */
    while (i < n) {
        while (i < n && path_sep(ch_at(dir, i))) i++;
        start = i;
        while (i < n && !path_sep(ch_at(dir, i))) i++;
        if (i == start) break;          /* nothing but separators was left */
        dsc_part(&name, dir, start, i - start);
        if (vanishing_name(&name)) return 0;
        /* "\\?\..." is not a server: an extended-length path, in which the
         * drive or the share comes one name later ("\\.\...", a device, has
         * been refused as a vanishing name already) */
        if (need == 3 && names == 0 && i - start == 1 && ch_at(dir, start) == '?') return 0;
        names++;
    }
    return names >= need;
}

/*
* Function: entd_word
*
* Description: Is text a word the entropy daemon's command line can carry as it
*              is: 1 to max characters, each a letter, a digit or one of marks,
*              and not a hyphen first - that would read as an option? Such a
*              word needs no quoting, and nothing in it ends an argument or
*              begins another.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*       max        size_t            -               IN
*       marks      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text or
*               marks are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the entropy daemon's options from the installation)
*
* Copyright: (C) Bruli, 2026
*
*/
static int entd_word(const struct dsc$descriptor *text, size_t max, const struct dsc$descriptor *marks)
{
    DSC_IN(text);
    DSC_IN(marks);
    size_t n = text->dsc$w_length, i, k;
    unsigned int c;
    int ok = n >= 1 && n <= max && ch_at(text, 0) != '-';
    for (i = 0; ok && i < n; i++) {
        c = ch_at(text, i);
        ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        for (k = 0; !ok && k < marks->dsc$w_length; k++) ok = c == ch_at(marks, k);
    }
    return ok;
}

/*
* Function: policy_entd_host
*
* Description: policy_entd_host() - config.h: a name of a host or an address,
*              as written: letters, digits, full stops, hyphens and colons (an
*              IPv6 address has those), 255 at most - what the daemon takes for
*              its NTP server.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       host       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the entropy daemon's options from the installation)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_entd_host(const struct dsc$descriptor *host)
{
    DSC_IN(host);
    static const $DESCRIPTOR(k_marks, ".-:");
    return entd_word(host, 255, &k_marks);
}

/*
* Function: policy_entd_hosts
*
* Description: policy_entd_hosts() - config.h: the daemon's NTP servers, as
*              written - one to POLICY_ENTD_NTP_MAX hosts (policy_entd_host),
*              separated by single semicolons, 255 characters in all: what the
*              daemon takes for its setting NtpServer (base/entropyd,
*              entropyd.c, ntp_list_ok - which refuses the same lists, and a
*              blank). A list that ends with a semicolon, or has two in a row,
*              has an empty name in it and is refused.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (up to four NTP servers)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_entd_hosts(const struct dsc$descriptor *list)
{
    DSC_IN(list);
    struct dsc$descriptor host;
    size_t n = list->dsc$w_length, i, start = 0;
    unsigned int hosts = 0;
    int ok = n >= 1 && n <= 255;
    /* one position past the end stands for the semicolon behind the last
     * host: every host is checked where its end is found */
    for (i = 0; ok && i <= n; i++) {
        if (i == n || ch_at(list, i) == ';') {
            dsc_part(&host, list, start, i - start);
            ok = policy_entd_host(&host);
            hosts++;
            start = i + 1;
        }
    }
    return ok && hosts <= POLICY_ENTD_NTP_MAX;
}

/*
* Function: policy_entd_pipe
*
* Description: policy_entd_pipe() - config.h: the name of a pipe below
*              \\.\pipe\: letters, digits, full stops, hyphens and underscores,
*              100 at most - no backslash, which a pipe's name cannot have, and
*              what the daemon takes for its endpoint.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the entropy daemon's options from the installation)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_entd_pipe(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_marks, "._-");
    return entd_word(name, 100, &k_marks);
}

/*
* Function: ip4_allowed
*
* Description: 1 if the IPv4 address in a at byte at (four bytes) may be a WOPI
*              host: not 0.0.0.0/8, not link-local 169.254/16, not multicast,
*              reserved or broadcast (224 and above); loopback 127/8 only if
*              the configuration allows it. Else 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       c          config *            const           IN
*       a          dsc64$descriptor *  const           IN
*       at         uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ip4_allowed(const config *c, const struct dsc64$descriptor *a, uint64_t at)
{
    BLK_IN(c, config);
    DSC64_IN(a);
    /* the first two bytes decide; rd_u8 tests each against a */
    unsigned b0 = rd_u8(a, at), b1 = rd_u8(a, at + 1u);
    if (b0 == 0) return 0;                                    /* 0.0.0.0/8      */
    if (b0 == 127) return c->allow_loopback;                  /* loopback       */
    if (b0 == 169 && b1 == 254) return 0;                     /* link-local     */
    if (b0 >= 224) return 0;                                  /* multicast, 240/4, broadcast */
    return 1;
}

/*
* Function: policy_ip_allowed
*
* Description: An IPv6 address can carry an IPv4 address inside, and what then
*              answers is the IPv4 one - reached directly or through a
*              translator or a tunnel. The IPv4 rules have to be asked for it,
*              or "the loopback address" and "the link-local range" are refused
*              in one spelling and accepted in another:
*                ::ffff:a.b.c.d    IPv4-mapped: the socket connects to a.b.c.d
*                64:ff9b::a.b.c.d  the well-known NAT64 prefix (RFC 6052): a gateway
*                                  passes the connection on to a.b.c.d
*                2002:AABB:CCDD::  6to4 (RFC 3056): the packet is tunnelled to a.b.c.d
*                ::a.b.c.d         "IPv4-compatible", long deprecated (RFC 4291): no
*                                  host has such an address. Refused as a whole, apart
*                                  from ::1, which is the loopback address.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       c          config *            const           IN
*       family     int                 -               IN
*       a          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_ip_allowed(const config *c, int family, const struct dsc64$descriptor *a)
{
    BLK_IN(c, config);
    DSC64_IN(a);
    static const unsigned char mapped_[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    static const unsigned char nat64_[12] = { 0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const $BYTES64(mapped, mapped_);
    static const $BYTES64(nat64, nat64_);
    int i;
    if (family != 4 && family != 6) return 0;
    /* an address shorter than its family's is the caller's mistake: it
     * would be judged by bytes that are not there */
    PROGRAM_ERROR_IF(a->dsc64$q_length < (family == 6 ? 16u : 4u), "an address shorter than its family's");
    if (family == 4) return ip4_allowed(c, a, 0);
    if (rd_eq(a, 0, &mapped) || rd_eq(a, 0, &nat64)) return ip4_allowed(c, a, 12);
    if (rd_u8(a, 0) == 0x20 && rd_u8(a, 1) == 0x02) return ip4_allowed(c, a, 2);
    for (i = 0; i < 12 && rd_u8(a, (uint64_t) i) == 0; i++)
        ;
    if (i == 12) {
        /* ::/96 - of which only ::1 is an address */
        if (rd_be32(a, 12) == 1u) return c->allow_loopback;
        return 0;                                             /* ::, ::a.b.c.d  */
    }
    if (rd_u8(a, 0) == 0xFE && (rd_u8(a, 1) & 0xC0) == 0x80) return 0;   /* fe80::/10 */
    if (rd_u8(a, 0) == 0xFF) return 0;                       /* multicast      */
    return 1;
}

/*
* Function: policy_app_for
*
* Description: application for a file name's extension; ext (class D) gets the
*              extension in lower case without the dot
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       filename   dsc$descriptor *  const           IN
*       ext        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if filename or
*               ext are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int policy_app_for(const struct dsc$descriptor *filename, struct dsc$descriptor *ext)
{
    DSC_IN(filename);
    DSC_IN(ext);
    int dot = dsc_rposition(filename, '.');
    struct dsc$descriptor e;
    unsigned i;
    if (dot == 0) return APP_NONE;
    /* the extension starts after the dot: 0-based offset = 1-based dot */
    dsc_part(&e, filename, (size_t) dot, DSC_MAX);
    if (e.dsc$w_length == 0 || e.dsc$w_length > 8) return APP_NONE;
    for (i = 0; i < policy_nexts; i++) {
        const struct dsc$descriptor *k = &policy_ext(i)->ext;
        /* the table holds ASCII constants, so the case-blind comparison
         * is exact once the lengths match */
        if (e.dsc$w_length == k->dsc$w_length && str$case_blind_compare(&e, k) == 0) {
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(ext, k))) return APP_NONE;
            return policy_ext(i)->app;
        }
    }
    return APP_NONE;
}
