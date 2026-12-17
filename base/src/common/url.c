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
 * url.c - strict absolute URL parser (see url.h)
 */
#include "url.h"

/*
* Function: url_init
*
* Description: an empty URL whose strings are valid class D descriptors:
*              url_free and every STR$ call may be applied to it before
*              anything was parsed
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       u          url_t *   -               OUT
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
void url_init(url_t *u)
{
    blk_init(&u->blk, url_t_BID, sizeof *u);
    u->https = 0;
    dsc_init(&u->host);
    u->host_is_ip = 0;
    u->port = 0;
    u->port_explicit = 0;
    dsc_init(&u->path);
    dsc_init(&u->query);
    dsc_init(&u->origin);
}

/*
* Function: url_free
*
* Description: frees and re-initialises, so a url_t can be parsed into again
*              and a second url_free does nothing
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       u          url_t *   -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if u is not a
*               valid url_t.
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
void url_free(url_t *u)
{
    BLK_IN(u, url_t);
    str$free1_dx(&u->host);
    str$free1_dx(&u->path);
    str$free1_dx(&u->query);
    str$free1_dx(&u->origin);
    url_init(u);
}

/*
* Function: fail
*
* Description: Stores the reason in why, if the caller wants one, and returns 0
*              - the end of every failed check of the URL parser.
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
static int fail(struct dsc$descriptor *why, const struct dsc$descriptor *reason)
{
    DSC_IN_OPT(why);
    DSC_IN(reason);
    if (why) str$copy_dx(why, reason);
    return 0;
}

/*
* Function: is_digit
*
* Description: 1 if c is a decimal digit, else 0.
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
static int is_digit(char c) { return c >= '0' && c <= '9'; }

/*
* Function: ipv4_kind
*
* Description: A dotted quad with exactly four decimal parts of 0..255 and no
*              leading zeros ("010" is octal 8 for some resolvers). Returns 1
*              for such a quad, 0 if the host is not numeric at all, -1 if it
*              is numeric-looking in any other way (all digits and dots, or a
*              last label that starts with a digit and is hex/decimal-like),
*              which is refused.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       h          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if h is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int ipv4_kind(const struct dsc$descriptor *h)
{
    DSC_IN(h);
    size_t i, parts = 0, plen = 0, n = h->dsc$w_length;
    unsigned val = 0;
    int all_numeric = 1, last_dot;
    const char *s = h->dsc$a_pointer;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '.') {
            if (plen == 0) return all_numeric ? -1 : 0;
            parts++;
            plen = 0;
            val = 0;
            continue;
        }
        if (!is_digit(c)) { all_numeric = 0; continue; }
        if (all_numeric) {
            if (plen == 1 && val == 0) return -1;          /* leading zero */
            val = val * 10u + (unsigned) (c - '0');
            if (val > 255) return -1;
        }
        plen++;
    }
    if (all_numeric) {
        if (plen == 0) return -1;
        parts++;
        return parts == 4 ? 1 : -1;
    }
    /* a name whose last label starts with a digit: "0x7f", "1e3" ... are
     * numbers to some resolvers; real top-level domains never do. The
     * label starts right after the last dot - at 0-based offset last_dot,
     * since the position counts from 1 - or at 0 without a dot. */
    last_dot = dsc_rposition(h, '.');
    if ((size_t) last_dot < n && is_digit(s[last_dot])) return -1;
    return 0;
}

/*
* Function: valid_name
*
* Description: 1 if the host h is a DNS name as the parser accepts it:
*              lower-case letters, digits, '-' and '_', labels of 1 to 63
*              bytes, at most 253 bytes, no empty label and no trailing dot;
*              else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       h          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if h is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int valid_name(const struct dsc$descriptor *h)
{
    DSC_IN(h);
    size_t i, label = 0, n = h->dsc$w_length;
    if (n == 0 || n > 253) return 0;
    for (i = 0; i < n; i++) {
        char c = h->dsc$a_pointer[i];
        if (c == '.') {
            if (label == 0) return 0;
            label = 0;
            continue;
        }
        /* '_' is not valid in DNS host names, but internal names with it
         * exist and resolve; it cannot change the meaning of a host     */
        if (!((c >= 'a' && c <= 'z') || is_digit(c) || c == '-' || c == '_')) return 0;
        if (++label > 63) return 0;
    }
    return label != 0;          /* no trailing dot: "host." is a second name */
}

/*
* Function: valid_ipv6
*
* Description: 1 if the host h looks like an IPv6 literal (2 to 45 bytes of hex
*              digits, dots and at least two colons); the resolver does the
*              full check. Else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       h          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if h is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int valid_ipv6(const struct dsc$descriptor *h)
{
    DSC_IN(h);
    size_t i, colons = 0, n = h->dsc$w_length;
    if (n < 2 || n > 45) return 0;
    for (i = 0; i < n; i++) {
        char c = h->dsc$a_pointer[i];
        if (c == ':') colons++;
        else if (!(is_digit(c) || (c >= 'a' && c <= 'f') || c == '.')) return 0;
    }
    return colons >= 2;        /* the resolver does the full check */
}

/*
* Function: url_parse
*
* Description: 1 on success; on failure why (class D) holds a short reason for
*              the log
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       u          url_t *           -               IN/OUT
*       s          dsc$descriptor *  const           IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s or why are
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if u is not a
*               valid url_t.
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
int url_parse(url_t *u, const struct dsc$descriptor *s, struct dsc$descriptor *why)
{
    BLK_IN(u, url_t);
    DSC_IN(s);
    DSC_IN(why);
    static const $DESCRIPTOR(r_chars, "URL contains space, control or non-ASCII characters");
    static const $DESCRIPTOR(r_backslash, "URL contains a backslash");
    static const $DESCRIPTOR(r_scheme, "URL scheme is not http or https");
    static const $DESCRIPTOR(r_userinfo, "URL contains user information");
    static const $DESCRIPTOR(r_nohost, "URL has no host");
    static const $DESCRIPTOR(r_v6open, "unterminated IPv6 literal");
    static const $DESCRIPTOR(r_v6junk, "junk after IPv6 literal");
    static const $DESCRIPTOR(r_v6, "invalid IPv6 literal");
    static const $DESCRIPTOR(r_numeric, "numeric host is not a canonical dotted quad");
    static const $DESCRIPTOR(r_name, "invalid host name");
    static const $DESCRIPTOR(r_port, "invalid port");
    static const $DESCRIPTOR(r_fragment, "URL has a fragment");
    static const $DESCRIPTOR(r_memory, "out of memory");
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_http, "http://");
    static const $DESCRIPTOR(k_slash, "/");
    static const $DESCRIPTOR(k_lbr, "[");
    static const $DESCRIPTOR(k_rbr, "]");
    static const $DESCRIPTOR(k_colon, ":");
    /* host names are compared in lower case; STR$TRANSLATE with these two
     * tables changes A-Z and nothing else (STR$ has no lower-case routine,
     * and STR$UPCASE would fold the DEC Multinational set as well) */
    static const $DESCRIPTOR(k_lower, "abcdefghijklmnopqrstuvwxyz");
    static const $DESCRIPTOR(k_upper, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    const char *p = s->dsc$a_pointer;
    size_t n = s->dsc$w_length, i, a, ae, ps;
    struct dsc$descriptor part;
    unsigned int st;
    url_free(u);

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];
        if (c <= 0x20 || c >= 0x7F) return fail(why, &r_chars);
        if (c == '\\') return fail(why, &r_backslash);
    }
    /* scheme, without regard to case ("HTTPS://"); the length checks come
     * first, STR$CASE_BLIND_COMPARE would pad a shorter string */
    dsc_part(&part, s, 0, 8);
    if (part.dsc$w_length == 8 && str$case_blind_compare(&part, &k_https) == 0) {
        u->https = 1;
        a = 8;
    } else {
        dsc_part(&part, s, 0, 7);
        if (part.dsc$w_length == 7 && str$case_blind_compare(&part, &k_http) == 0) {
            u->https = 0;
            a = 7;
        } else {
            return fail(why, &r_scheme);
        }
    }
    for (ae = a; ae < n && p[ae] != '/' && p[ae] != '?' && p[ae] != '#'; ae++)
        if (p[ae] == '@') return fail(why, &r_userinfo);
    if (ae == a) return fail(why, &r_nohost);

    /* host and port */
    {
        size_t hs = a, he, pstart = 0;
        if (p[a] == '[') {
            for (he = a + 1; he < ae && p[he] != ']'; he++)
                ;
            if (he >= ae) return fail(why, &r_v6open);
            hs = a + 1;
            pstart = he + 1;
            if (pstart < ae && p[pstart] != ':') return fail(why, &r_v6junk);
            u->host_is_ip = 6;
        } else {
            for (he = a; he < ae && p[he] != ':'; he++)
                ;
            pstart = he;
        }
        dsc_part(&part, s, hs, he - hs);
        if (!$VMS_STATUS_SUCCESS(str$translate(&u->host, &part, &k_lower, &k_upper))) return fail(why, &r_memory);
        if (u->host_is_ip == 6) {
            if (!valid_ipv6(&u->host)) return fail(why, &r_v6);
        } else {
            int k = ipv4_kind(&u->host);
            if (k < 0) return fail(why, &r_numeric);
            if (k == 1) u->host_is_ip = 4;
            else if (!valid_name(&u->host)) return fail(why, &r_name);
        }
        if (pstart < ae) {                       /* ":port" */
            uint64_t v;
            dsc_part(&part, s, pstart + 1, ae - pstart - 1);
            if (!dsc_to_u64(&part, &v) || v == 0 || v > 65535) return fail(why, &r_port);
            u->port = (unsigned) v;
            u->port_explicit = 1;
        } else {
            u->port = u->https ? 443u : 80u;
        }
    }

    /* path and query */
    ps = ae;
    if (ps < n && p[ps] == '/') {
        size_t pe = ps;
        while (pe < n && p[pe] != '?' && p[pe] != '#') pe++;
        dsc_part(&part, s, ps, pe - ps);
        st = str$copy_dx(&u->path, &part);
        ps = pe;
    } else {
        st = str$copy_dx(&u->path, &k_slash);
    }
    if (!$VMS_STATUS_SUCCESS(st)) return fail(why, &r_memory);
    if (ps < n && p[ps] == '?') {
        size_t qe = ps + 1;
        while (qe < n && p[qe] != '#') qe++;
        dsc_part(&part, s, ps + 1, qe - ps - 1);
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(&u->query, &part))) return fail(why, &r_memory);
        ps = qe;
    }
    if (ps < n) return fail(why, &r_fragment);

    /* origin, as used for comparisons and in CSP: scheme, host (IPv6 in
     * brackets), and the port only when it is not the scheme's default */
    if (u->host_is_ip == 6)
        st = str$concat(&u->origin, u->https ? &k_https : &k_http, &k_lbr, &u->host, &k_rbr, DSC_END);
    else
        st = str$concat(&u->origin, u->https ? &k_https : &k_http, &u->host, DSC_END);
    if ($VMS_STATUS_SUCCESS(st) && u->port_explicit && u->port != (u->https ? 443u : 80u)) {
        st = str$append(&u->origin, &k_colon);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(&u->origin, u->port);
    }
    if (!$VMS_STATUS_SUCCESS(st)) return fail(why, &r_memory);
    return 1;
}

/*
* Function: url_full
*
* Description: The whole URL u as text into out: origin and path, and '?' and
*              the query if there is one. The STR$ status.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       u          url_t *           const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if u is not a
*               valid url_t.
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
unsigned int url_full(struct dsc$descriptor *out, const url_t *u)
{
    DSC_IN(out);
    BLK_IN(u, url_t);
    static const $DESCRIPTOR(k_qm, "?");
    if (u->query.dsc$w_length)
        return str$concat(out, &u->origin, &u->path, &k_qm, &u->query, DSC_END);
    return str$concat(out, &u->origin, &u->path, DSC_END);
}
