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
 * viewer.c - Online Viewers: address checks and links (see viewer.h)
 */
#include "viewer.h"
#include "uitext.h"
#include "text.h"
#include "dscacc.h"   /* every character through its descriptor (rule 21) */
#include "version.h"

/*
* Function: vsrc_init
*
* Description: empty, with valid descriptors, so vsrc_free is safe on every
*              path out of viewer_check
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vsrc *    -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The control block head first (dsc.h, "control blocks")
*
* Copyright: (C) Bruli, 2026
*
*/
void vsrc_init(vsrc *v)
{
    blk_init(&v->blk, vsrc_BID, sizeof *v);
    v->kind = 0;
    dsc_init(&v->server);
    v->server_ip = 0;
    dsc_init(&v->filename);
    dsc_init(&v->ext);
    v->app = APP_NONE;
}

/*
* Function: vsrc_free
*
* Description: Gives the strings of the viewer source v back and makes it empty
*              again.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          vsrc *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid vsrc.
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
void vsrc_free(vsrc *v)
{
    BLK_IN(v, vsrc);
    str$free1_dx(&v->server);
    str$free1_dx(&v->filename);
    str$free1_dx(&v->ext);
    vsrc_init(v);
}

/*
* Function: why_set
*
* Description: why = reason; returns 0 for "return why_set(...)"
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       why        dsc$descriptor *  -               IN/OUT
*       reason     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why or
*               reason are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int why_set(struct dsc$descriptor *why, const struct dsc$descriptor *reason)
{
    DSC_IN(why);
    DSC_IN(reason);
    str$copy_dx(why, reason);
    return 0;
}

/*
* Function: is_ci
*
* Description: exact, case-blind comparison with an ASCII constant: the length
*              check first, because STR$CASE_BLIND_COMPARE pads the shorter
*              string
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s or k are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_ci(const struct dsc$descriptor *s, const struct dsc$descriptor *k)
{
    DSC_IN(s);
    DSC_IN(k);
    return s->dsc$w_length == k->dsc$w_length && str$case_blind_compare(s, k) == 0;
}

/* ======================================================================== */
/* UNC paths                                                                */

/*
 * Characters Windows refuses in file and directory names. ':' is among
 * them, which also rules out alternate data streams ("file.docx:secret").
 * Control characters (below 0x20, and DEL) are refused separately.
 */
static const $DESCRIPTOR(k_badchars, "<>:\"/\\|?*");

/*
* Function: device_name
*
* Description: Device names: CON, PRN, AUX, NUL, COM0-9, LPT0-9, and COM/LPT
*              with the superscript digits 1, 2, 3 (U+00B9, U+00B2, U+00B3),
*              which Windows maps to devices as well. They count with an
*              extension and with blanks before it ("NUL .txt"). On a share
*              they are the server's business, but there is no document named
*              like a device, so they are refused.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       comp       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if comp is not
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
static int device_name(const struct dsc$descriptor *comp)
{
    DSC_IN(comp);
    static const $DESCRIPTOR(con, "CON");
    static const $DESCRIPTOR(prn, "PRN");
    static const $DESCRIPTOR(aux, "AUX");
    static const $DESCRIPTOR(nul, "NUL");
    static const $DESCRIPTOR(com, "COM");
    static const $DESCRIPTOR(lpt, "LPT");
    static const $DESCRIPTOR(dot, ".");
    int d = str$position(comp, &dot, NULL);
    /* the stem ends before the first dot (1-based position d: d - 1 bytes) */
    size_t n = d ? (size_t) (d - 1) : comp->dsc$w_length;
    struct dsc$descriptor stem, head;
    while (n > 0 && ch_at(comp, n - 1) == ' ') n--;
    dsc_part(&stem, comp, 0, n);
    if (n == 3) return is_ci(&stem, &con) || is_ci(&stem, &prn) || is_ci(&stem, &aux) || is_ci(&stem, &nul);
    if (n != 4 && n != 5) return 0;
    dsc_part(&head, comp, 0, 3);
    if (!is_ci(&head, &com) && !is_ci(&head, &lpt)) return 0;
    if (n == 4) return ch_at(comp, 3) >= '0' && ch_at(comp, 3) <= '9';
    return ch_at(comp, 3) == 0xC2 && (ch_at(comp, 4) == 0xB9 || ch_at(comp, 4) == 0xB2 || ch_at(comp, 4) == 0xB3);
}

/*
* Function: component_ok
*
* Description: 1 if comp is a component a path of an Online Viewer may have:
*              not empty, at most 255 bytes, not . or .., no character Windows
*              refuses in a name and no control character, no trailing dot or
*              blank, not a device name. Else 0, with the reason in why.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       comp       dsc$descriptor *  const           IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if comp or why
*               are not a valid descriptor.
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
static int component_ok(const struct dsc$descriptor *comp, struct dsc$descriptor *why)
{
    DSC_IN(comp);
    DSC_IN(why);
    static const $DESCRIPTOR(r_empty, "empty path component");
    static const $DESCRIPTOR(r_long, "path component longer than 255 bytes");
    static const $DESCRIPTOR(r_rel, "relative path component");
    static const $DESCRIPTOR(r_char, "character not allowed in a Windows name");
    static const $DESCRIPTOR(r_trail, "name ends with a dot or blank");
    static const $DESCRIPTOR(r_dev, "reserved device name");
    static const $DESCRIPTOR(dot, ".");
    static const $DESCRIPTOR(dotdot, "..");
    size_t i, n = comp->dsc$w_length;
    if (n == 0) return why_set(why, &r_empty);
    if (n > 255) return why_set(why, &r_long);
    if (str$compare_eql(comp, &dot) == 0 || str$compare_eql(comp, &dotdot) == 0) return why_set(why, &r_rel);
    if (str$find_first_in_set(comp, &k_badchars)) return why_set(why, &r_char);
    for (i = 0; i < n; i++)
        if (ch_at(comp, i) < 0x20 || ch_at(comp, i) == 0x7F) return why_set(why, &r_char);
    /* Win32 path handling drops trailing dots and blanks, so "a.docx." and
     * "a.docx " would be second spellings of a.docx. The server opens the
     * path without that normalisation (\\?\UNC\...), but a name that only
     * exists in such a spelling is not a document anyone links to. */
    if (ch_at(comp, n - 1) == '.' || ch_at(comp, n - 1) == ' ') return why_set(why, &r_trail);
    if (device_name(comp)) return why_set(why, &r_dev);
    return 1;
}

/*
* Function: admin_share
*
* Description: C$, D$ ..., ADMIN$, IPC$, PRINT$: shares Windows creates for
*              administration, never a place documents are published from
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       share      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if share is not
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
static int admin_share(const struct dsc$descriptor *share)
{
    DSC_IN(share);
    static const $DESCRIPTOR(admin, "ADMIN$");
    static const $DESCRIPTOR(ipc, "IPC$");
    static const $DESCRIPTOR(print, "PRINT$");
    if (share->dsc$w_length == 2 && ch_at(share, 1) == '$' && ((ch_at(share, 0) >= 'A' && ch_at(share, 0) <= 'Z') || (ch_at(share, 0) >= 'a' && ch_at(share, 0) <= 'z')))
        return 1;
    return is_ci(share, &admin) || is_ci(share, &ipc) || is_ci(share, &print);
}

/*
* Function: unc_check
*
* Description: UNC syntax: \\server\share\path\file - exported for the unit
*              tests. server receives the server name in lower case, file the
*              last component. 1 if acceptable; 0 and a reason in why
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       server     dsc$descriptor *  -               IN/OUT
*       server_ip  int *             -               OUT
*       file       dsc$descriptor *  -               IN/OUT
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src, server,
*               file or why are not a valid descriptor.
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
int unc_check(const struct dsc$descriptor *src, struct dsc$descriptor *server, int *server_ip,
              struct dsc$descriptor *file, struct dsc$descriptor *why)
{
    DSC_IN(src);
    DSC_IN(server);
    DSC_IN(file);
    DSC_IN(why);
    static const $DESCRIPTOR(r_long, "address too long");
    static const $DESCRIPTOR(r_utf8, "address is not valid UTF-8");
    static const $DESCRIPTOR(r_unc, "not a UNC path");
    static const $DESCRIPTOR(r_share, "UNC path without a share");
    static const $DESCRIPTOR(r_noserver, "UNC path without a server name");
    static const $DESCRIPTOR(r_server, "invalid server name");
    static const $DESCRIPTOR(r_admin, "administrative share");
    static const $DESCRIPTOR(r_nofile, "UNC path without a file name");
    static const $DESCRIPTOR(k_bs, "\\");
    static const $DESCRIPTOR(k_server_bad, "@:[");
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_slash, "/");
    size_t n = src->dsc$w_length;
    int e, pos, ok, ncomp = 0, two = 3;
    struct dsc$descriptor srv, comp;
    $DESCRIPTOR_D(probe_s);
    $DESCRIPTOR_D(pwhy);
    url_t probe;

    if (n > VSRC_MAX) return why_set(why, &r_long);
    if (!utf8_valid_dx(src)) return why_set(why, &r_utf8);
    if (n < 3 || ch_at(src, 0) != '\\' || ch_at(src, 1) != '\\') return why_set(why, &r_unc);

    /* the server: from the third character (position 3) up to the next
     * backslash, found at 1-based position e */
    e = str$position(src, &k_bs, &two);
    if (e == 0) return why_set(why, &r_share);
    dsc_part(&srv, src, 2, (size_t) (e - 3));
    if (srv.dsc$w_length == 0) return why_set(why, &r_noserver);
    /* Checked with the URL parser's host rules through a probe URL: they
     * refuse "?" and "." (the \\?\ and \\.\ device and long-path
     * prefixes), user-info and numeric spellings other than a dotted quad.
     * Refused explicitly before that: '@', which selects the WebDAV
     * redirector (\\host@SSL@8443\ - HTTP to any port), ':' (a port in the
     * probe) and '[' (IPv6 literals; UNC paths spell them as
     * ...ipv6-literal.net names, which pass as names). */
    if (str$find_first_in_set(&srv, &k_server_bad)) return why_set(why, &r_server);
    url_init(&probe);
    ok = $VMS_STATUS_SUCCESS(str$concat(&probe_s, &k_https, &srv, &k_slash, DSC_END)) &&
         url_parse(&probe, &probe_s, &pwhy) && str$compare_eql(&probe.path, &k_slash) == 0 &&
         !probe.port_explicit && probe.query.dsc$w_length == 0;
    if (ok) {
        ok = $VMS_STATUS_SUCCESS(str$copy_dx(server, &probe.host));
        *server_ip = probe.host_is_ip;
    }
    url_free(&probe);
    str$free1_dx(&probe_s);
    str$free1_dx(&pwhy);
    if (!ok) return why_set(why, &r_server);

    /* share, directories, file: each a plain Windows name. pos is the
     * 1-based position where a component starts, e that of the backslash
     * after it (0: the component runs to the end) */
    pos = e + 1;
    for (;;) {
        int next = str$position(src, &k_bs, &pos);
        size_t end = next ? (size_t) (next - 1) : n;            /* 0-based, exclusive */
        dsc_part(&comp, src, (size_t) (pos - 1), end - (size_t) (pos - 1));
        if (!component_ok(&comp, why)) return 0;
        if (ncomp == 0 && admin_share(&comp)) return why_set(why, &r_admin);
        ncomp++;
        if (!next) break;
        pos = next + 1;
    }
    if (ncomp < 2) return why_set(why, &r_nofile);
    return $VMS_STATUS_SUCCESS(str$copy_dx(file, &comp));
}

/* ======================================================================== */
/* URLs                                                                     */

/*
* Function: url_name_ok
*
* Description: a file name taken from a URL: shown in the page and used for the
*              download name, so no control characters and no path separators
*              (an encoded %2F or %5C would otherwise survive decoding)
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
static int url_name_ok(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(seps, "/\\");
    size_t i, n = name->dsc$w_length;
    if (n == 0 || n > 255 || !utf8_valid_dx(name)) return 0;
    if (str$find_first_in_set(name, &seps)) return 0;
    for (i = 0; i < n; i++)
        if (ch_at(name, i) < 0x20 || ch_at(name, i) == 0x7F) return 0;
    return 1;
}

/*
* Function: url_source
*
* Description: Takes an http(s) address src apart for an Online Viewer: scheme
*              (http only where allowed), server and the file name - the last
*              segment of the path, decoded; the query plays no part, and an
*              address that names the file only in its query cannot be opened.
*              Fills v. 1, or 0 with the reason in why.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        dsc$descriptor *  const           IN
*       v          vsrc *            -               IN/OUT
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src or why
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or v is not a valid vsrc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int url_source(const config *c, const struct dsc$descriptor *src, vsrc *v, struct dsc$descriptor *why)
{
    BLK_IN(c, config);
    DSC_IN(src);
    BLK_IN(v, vsrc);
    DSC_IN(why);
    static const $DESCRIPTOR(r_http, "plain http not allowed");
    static const $DESCRIPTOR(r_name, "the URL does not end in a usable file name");
    url_t u;
    $DESCRIPTOR_D(name);
    struct dsc$descriptor seg;
    int sl, rc = V_SYNTAX;

    url_init(&u);
    if (!url_parse(&u, src, why)) goto done;
    /* allow_http covers the test build, where nothing speaks TLS */
    if (!u.https && !c->viewer_http && !c->allow_http) {
        str$copy_dx(why, &r_http);
        rc = V_SCHEME;
        goto done;
    }
    if (!policy_viewer_host(c, &u.host, u.host_is_ip)) {
        str$copy_dx(why, &u.origin);
        rc = V_HOST;
        goto done;
    }
    /* The file name is the last segment of the path, decoded; the query
     * plays no part ("report.docx?version=3" is report.docx). Addresses
     * that name the file only in the query (download.aspx?id=7) cannot be
     * opened: the type would be a guess. The segment starts right after
     * the last '/': at 0-based offset sl, its 1-based position. */
    sl = dsc_rposition(&u.path, '/');
    dsc_part(&seg, &u.path, (size_t) sl, DSC_MAX);
    if (!$VMS_STATUS_SUCCESS(url_dec(&name, &seg, 0)) || !url_name_ok(&name)) {
        str$copy_dx(why, &r_name);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&v->server, &u.host)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&v->filename, &name)))
        goto done;
    v->server_ip = u.host_is_ip;
    rc = V_OK;
done:
    str$free1_dx(&name);
    url_free(&u);
    return rc;
}

/* ======================================================================== */

/*
* Function: viewer_normalize
*
* Description: An address as people paste it, in the form it is checked, stored
*              and linked: in http(s) addresses blanks become %20, as a
*              browser's address bar does it ("Shared Documents/Q3
*              Report.docx"). Nothing else is changed; UNC paths stay as they
*              are (blanks are part of the name). out and src must be different
*              strings; STR$ status.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       src        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or src
*               are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int viewer_normalize(struct dsc$descriptor *out, const struct dsc$descriptor *src)
{
    DSC_IN(out);
    DSC_IN(src);
    static const $DESCRIPTOR(k_http, "http://");
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(k_pct20, "%20");
    struct dsc$descriptor h7, h8;
    int pos = 1, sp;
    unsigned int st;
    /* the scheme, without regard to case (as the URL parser takes it);
     * dsc_part clamps, so a shorter address simply does not match */
    dsc_part(&h7, src, 0, 7);
    dsc_part(&h8, src, 0, 8);
    if (!is_ci(&h7, &k_http) && !is_ci(&h8, &k_https)) return str$copy_dx(out, src);
    /* nothing but blanks is rewritten: every other character the URL
     * parser refuses stays, and is refused. Each run up to a blank is
     * appended with "%20" in one STR$CONCAT. */
    if (!$VMS_STATUS_SUCCESS(st = str$free1_dx(out))) return st;
    while ((sp = str$position(src, &k_blank, &pos)) != 0) {
        struct dsc$descriptor run;
        dsc_part(&run, src, (size_t) (pos - 1), (size_t) (sp - pos));
        if (!$VMS_STATUS_SUCCESS(st = str$concat(out, out, &run, &k_pct20, DSC_END))) return st;
        pos = sp + 1;
    }
    {
        struct dsc$descriptor rest;
        dsc_part(&rest, src, (size_t) (pos - 1), DSC_MAX);
        return str$append(out, &rest);
    }
}

/*
* Function: viewer_check
*
* Description: May the Online Viewer open this address? The order is the order
*              of what it costs and of what it reveals: off entirely, then the
*              form of the address, then whether its server is one the
*              administrator listed, and only then the file type. why receives
*              the detail for the log; the page the user sees says no more than
*              viewer_reason does.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       src        dsc$descriptor *  const           IN
*       v          vsrc *            -               IN/OUT
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src or why
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or v is not a valid vsrc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int viewer_check(const config *c, const struct dsc$descriptor *src, vsrc *v, struct dsc$descriptor *why)
{
    BLK_IN(c, config);
    DSC_IN(src);
    BLK_IN(v, vsrc);
    DSC_IN(why);
    static const $DESCRIPTOR(r_len, "address empty or too long");
    static const $DESCRIPTOR(k_unc, "\\\\");
    if (c->nviewer == 0) return V_OFF;
    if (src->dsc$w_length == 0 || src->dsc$w_length > VSRC_MAX) {
        str$copy_dx(why, &r_len);
        return V_SYNTAX;
    }
    if (str$position(src, &k_unc, NULL) == 1) {
        if (!unc_check(src, &v->server, &v->server_ip, &v->filename, why)) return V_SYNTAX;
        if (!policy_viewer_host(c, &v->server, v->server_ip)) {
            str$copy_dx(why, &v->server);
            return V_HOST;
        }
        v->kind = VSRC_UNC;
    } else {
        int rc = url_source(c, src, v, why);
        if (rc != V_OK) return rc;
        v->kind = VSRC_URL;
    }
    v->app = policy_app_for(&v->filename, &v->ext);
    if (v->app == APP_NONE) {
        str$copy_dx(why, &v->filename);
        return V_TYPE;
    }
    return V_OK;
}

/*
* Function: viewer_reason
*
* Description: What the user is told. One sentence per kind of refusal and
*              nothing of the address or the list of allowed servers: the page
*              is reachable by anybody who can reach the server.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       rc         int       -               IN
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
unsigned viewer_reason(int rc)
{
    switch (rc) {
    case V_OFF:    return UI_VIEWER_OFF;
    case V_SCHEME: return UI_VIEWER_SCHEME;
    case V_HOST:   return UI_VIEWER_HOST;
    case V_TYPE:   return UI_VIEWER_TYPE;
    default:       return UI_VIEWER_SYNTAX;
    }
}

/*
* Function: viewer_link
*
* Description: <ExternalUrl>/op/view.aspx?src=<src percent-encoded>
*              (embed.aspx); STR$ status
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       c          config *          const           IN
*       src        dsc$descriptor *  const           IN
*       embed      int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or src
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int viewer_link(struct dsc$descriptor *out, const config *c, const struct dsc$descriptor *src,
                         int embed)
{
    DSC_IN(out);
    BLK_IN(c, config);
    DSC_IN(src);
    static const $DESCRIPTOR(k_view, "/op/view.aspx?src=");
    static const $DESCRIPTOR(k_embed, "/op/embed.aspx?src=");
    unsigned int st;
    /* the base is ExternalUrl, never the Host header of the request: a
     * link built from a client-supplied name could point anywhere */
    st = str$concat(out, &c->ext.origin, embed ? &k_embed : &k_view, DSC_END);
    /* every byte but A-Z a-z 0-9 - . _ ~ is encoded, so the link holds
     * nothing that needs escaping in an HTML attribute */
    if ($VMS_STATUS_SUCCESS(st)) st = url_enc_append(out, src);
    return st;
}

/*
* Function: viewer_embed_code
*
* Description: the <iframe> code for a web page, as text; the caller escapes it
*              for HTML when it shows it. STR$ status.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       c          config *          const           IN
*       lang       int               -               IN
*       src        dsc$descriptor *  const           IN
*       title      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out, src or
*               title are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int viewer_embed_code(struct dsc$descriptor *out, const config *c, int lang, const struct dsc$descriptor *src,
                               const struct dsc$descriptor *title)
{
    DSC_IN(out);
    BLK_IN(c, config);
    DSC_IN(src);
    DSC_IN(title);
    static const $DESCRIPTOR(k_open, "<iframe src=\"");
    /* the size Office Online Server's embed code uses */
    static const $DESCRIPTOR(k_attrs, "\" width=\"476px\" height=\"288px\" frameborder=\"0\" title=\"");
    static const $DESCRIPTOR(k_attrs_end, "\">");
    static const $DESCRIPTOR(k_a, "<a target=\"_blank\" rel=\"noopener\" href=\"");
    static const $DESCRIPTOR(k_a_end, "/\">" WOPI_PRODUCT_NAME "</a>");
    static const $DESCRIPTOR(k_close, "</iframe>");
    static const $DESCRIPTOR(k_arg, "{1}");
    static const int first = 1;
    /* The sentence a browser shows that has no frames, in the language of
     * the person who made the code: escaped as HTML, with the link to this
     * server where its {1} is (the link is ours, not escaped) */
    const struct dsc$descriptor *text = ui_text(lang, UI_VIEWER_EMBEDDED);
    int at = str$position(text, &k_arg, &first);
    struct dsc$descriptor before, after;
    $DESCRIPTOR_D(link);
    unsigned int st = viewer_link(&link, c, src, 1);
    if (at > 0) {
        dsc_part(&before, text, 0, (size_t) at - 1);
        dsc_part(&after, text, (size_t) at - 1 + k_arg.dsc$w_length, DSC_MAX);
    } else {
        dsc_part(&before, text, 0, DSC_MAX);
        dsc_part(&after, text, text->dsc$w_length, 0);
    }
    if ($VMS_STATUS_SUCCESS(st)) st = str$concat(out, &k_open, &link, &k_attrs, DSC_END);
    if ($VMS_STATUS_SUCCESS(st)) st = xml_esc_append(out, title);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(out, &k_attrs_end);
    if ($VMS_STATUS_SUCCESS(st)) st = xml_esc_append(out, &before);
    if ($VMS_STATUS_SUCCESS(st) && at > 0) st = str$concat(out, out, &k_a, &c->ext.origin, &k_a_end, DSC_END);
    if ($VMS_STATUS_SUCCESS(st)) st = xml_esc_append(out, &after);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(out, &k_close);
    str$free1_dx(&link);
    return st;
}
