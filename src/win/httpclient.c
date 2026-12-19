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
 * httpclient.c - plat_http_get() with WinHTTP: the calls to the WOPI host,
 * and the downloads of the Online Viewers
 *
 * Settings, each closing one way to misuse the server:
 *   - no redirects: a host (or someone in between) could otherwise send
 *     the request, access token included, to any other address;
 *   - no automatic logon: WinHTTP would answer an NTLM/Kerberos challenge
 *     with the service's machine credentials;
 *   - no cookies, no proxy auto-detection (WOPI hosts are internal);
 *   - TLS 1.2 or 1.3 only, certificates checked against the Windows trust
 *     store (WinHTTP's default, never switched off here);
 *   - every address the host name resolves to must pass
 *     policy_ip_allowed(), checked before the request and again for the
 *     address actually connected to (DNS can change in between).
 */
#include "winutil.h"
/* Winsock before winhttp.h: WINHTTP_CONNECTION_INFO (SOCKADDR_STORAGE) is
 * only declared when the Winsock types are known */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include "version.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

/* bytes of the transfer buffer (plat_http_get): what one read or write of a
 * body moves */
#define CHUNK 65536u

static HINTERNET g_session;
static int       g_wsa;

/*
* Function: httpclient_start
*
* Description: Prepares the HTTP client of the calls to WOPI hosts, once at the
*              start: Winsock (for GetAddrInfoW), a WinHTTP session without
*              proxy, TLS 1.2 and 1.3 (1.2 alone where the system does not know
*              1.3), no redirects followed, and timeouts of 10 s to resolve and
*              connect, 30 s to send and 60 s to receive. 1, or 0 with the
*              reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Changes g_session and g_wsa.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int httpclient_start(struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const $DESCRIPTOR(m_wsa, "WSAStartup failed");
    static const $DESCRIPTOR(m_open, "WinHttpOpen failed");
    static const DESCRIPTOR_W(w_agent, WOPI_USER_AGENT);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WSADATA wd;
    /* GetAddrInfoW (the address check) needs Winsock initialised */
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        str$copy_dx(err, &m_wsa);
        return 0;
    }
    g_wsa = 1;
    g_session = WinHttpOpen(W(&w_agent), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session) {
        win_error(err, &m_open, GetLastError());
        return 0;
    }
    /* TLS 1.3 is unknown to older systems: fall back to 1.2 alone */
    if (!WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    WinHttpSetOption(g_session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    /* resolve, connect, send, receive (ms) */
    WinHttpSetTimeouts(g_session, 10000, 10000, 30000, 60000);
    return 1;
}

/*
* Function: httpclient_stop
*
* Description: Closes the WinHTTP session and gives Winsock back, if they were
*              set up.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_session and g_wsa.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void httpclient_stop(void)
{
    if (g_session) WinHttpCloseHandle(g_session);
    g_session = NULL;
    if (g_wsa) WSACleanup();
    g_wsa = 0;
}

/*
* Function: sockaddr_ok
*
* Description: Is this address one the server may connect to? Asked for every
*              address a name resolves to, and again for the address the
*              connection was really made to: the policy is about where a
*              request ends up, not about what the host name looks like. Any
*              family other than IPv4 and IPv6 is refused.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          config *    const           IN
*       sa         sockaddr *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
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
static int sockaddr_ok(const config *c, const struct sockaddr *sa)
{
    BLK_IN(c, config);
    struct dsc64$descriptor ip;        /* the address's bytes, as a string */
    if (sa->sa_family == AF_INET) {
        dsc64_view(&ip, &((const struct sockaddr_in *) sa)->sin_addr, sizeof(struct in_addr));
        return policy_ip_allowed(c, 4, &ip);
    }
    if (sa->sa_family == AF_INET6) {
        dsc64_view(&ip, &((const struct sockaddr_in6 *) sa)->sin6_addr, sizeof(struct in6_addr));
        return policy_ip_allowed(c, 6, &ip);
    }
    return 0;
}

/*
* Function: win_resolve_ok
*
* Description: every address the host name (UTF-16 descriptor) resolves to
*              passes policy_ip_allowed(); also used before a file share is
*              opened
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       host_w     dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host_w or
*               err are not a valid descriptor.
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
int win_resolve_ok(const config *c, const struct dsc$descriptor *host_w, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(host_w);
    DSC_IN(err);
    static const $DESCRIPTOR(m_resolve, "host name does not resolve");
    static const $DESCRIPTOR(m_address, "host resolves to an address that is not allowed (loopback, link-local ...)");
    /* res: the list GetAddrInfoW allocates, given back with FreeAddrInfoW
     * right after it was looked through (dsc.h, "Memory") */
    ADDRINFOW hints, *res = NULL, *a;
    int ok = 1, any = 0;
    mem_fill(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (GetAddrInfoW(W(host_w), NULL, &hints, &res) != 0) {
        str$copy_dx(err, &m_resolve);
        return 0;
    }
    /* EVERY address must be allowed, not just one: which of them the
     * connection is made to is not decided here, and a name that resolves
     * to a public address and to 127.0.0.1 would otherwise pass on the
     * first and connect to the second. (The address really connected to is
     * checked once more after the fact, in plat_http_get.) */
    for (a = res; a; a = a->ai_next) {
        any = 1;
        if (!sockaddr_ok(c, a->ai_addr)) ok = 0;
    }
    FreeAddrInfoW(res);
    if (!any) ok = 0;
    if (!ok) str$copy_dx(err, &m_address);
    return ok;
}

/*
* Function: plat_http_get
*
* Description: 1 if a response arrived (any status); 0 on transport/policy
*              failure
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          config *    const           IN
*       g          http_get *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or g is not a valid http_get.
*               Writes files, pipes or devices (WriteFile).
*               Opens or creates files (CreateFileW).
*               Sends on the network (WinHttpReceiveResponse,
*               WinHttpSendRequest, WinHttpWriteData).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Reading the body is a branch of its own; no jump over it for other statuses
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_http_get(const config *c, http_get *g)
{
    BLK_IN(c, config);
    BLK_IN(g, http_get);
    static const $DESCRIPTOR(m_started, "HTTP client not started");
    static const $DESCRIPTOR(m_plain, "plain HTTP not allowed");
    static const $DESCRIPTOR(m_large, "request too large");
    static const $DESCRIPTOR(m_connect, "WinHttpConnect");
    static const $DESCRIPTOR(m_openreq, "WinHttpOpenRequest");
    static const $DESCRIPTOR(m_headers, "WinHttpAddRequestHeaders");
    static const $DESCRIPTOR(m_tls, "TLS certificate of the remote host not trusted");
    static const $DESCRIPTOR(m_failed, "request to the remote host failed");
    static const $DESCRIPTOR(m_connected, "connected address not allowed");
    static const $DESCRIPTOR(m_jobfile, "cannot create the job file");
    static const $DESCRIPTOR(m_read, "reading the response failed");
    static const $DESCRIPTOR(m_limit, "response larger than allowed");
    static const $DESCRIPTOR(m_memory, "out of memory");
    static const $DESCRIPTOR(m_write, "writing the job file failed");
    static const $DESCRIPTOR(m_stopping, "the service is stopping");
    static const $DESCRIPTOR(k_qm, "?");
    static const $DESCRIPTOR(k_sep, ": ");
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const DESCRIPTOR_W(w_get, L"GET");
    static const $DESCRIPTOR(m_reqbody, "cannot read the upload body");
    static const $DESCRIPTOR(m_reqopen, "cannot open the upload body");
    $DESCRIPTOR_D(host);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(hdrs);
    $DESCRIPTOR_D(fw);
    $DESCRIPTOR_D(pq);
    $DESCRIPTOR_D(hd);
    $DESCRIPTOR_D(wverb);
    HINTERNET conn = NULL, req = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE rf = INVALID_HANDLE_VALUE;
    /* The transfer buffer: one 64-bit string of CHUNK bytes from
     * LIB$GET_VM_64 (dsc64_get1), used for the request's body and for the
     * response's. WinHTTP and the file calls are handed its address with a
     * count that is its length, or - for writing on what was read - the
     * count the read returned, after that was checked against its length. */
    struct dsc64$descriptor chunk;
    DWORD flag, sz;
    int ok = 0, i;
    unsigned int st = SS$_NORMAL;
    uint64_t total = 0;

    dsc64_init(&chunk);     /* empty until it is needed; "done" frees it */
    if (!g_session) { str$copy_dx(&g->err, &m_started); return 0; }
    if (!g->url->https && !g->plain_ok) { str$copy_dx(&g->err, &m_plain); return 0; }
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&host, &g->url->host))) goto done;
    if (!win_resolve_ok(c, &host, &g->err)) goto done;

    /* path and query exactly as in the URL that was signed */
    if (g->url->query.dsc$w_length)
        st = str$concat(&pq, &g->url->path, &k_qm, &g->url->query, DSC_END);
    else
        st = str$copy_dx(&pq, &g->url->path);
    for (i = 0; i < g->nh && $VMS_STATUS_SUCCESS(st); i++)
        st = str$concat(&hd, &hd, http_hname(g, (unsigned) i), &k_sep, http_hval(g, (unsigned) i), &k_crlf, DSC_END);
    if (!$VMS_STATUS_SUCCESS(st) || !$VMS_STATUS_SUCCESS(dsc_to_w(&path, &pq)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&hdrs, &hd))) {
        str$copy_dx(&g->err, &m_large);
        goto done;
    }

    /* GET by default; the editing calls (lock, PutFile) are a POST, whose
     * verb is a UTF-8 descriptor from the caller converted to UTF-16 here */
    if (g->method && !$VMS_STATUS_SUCCESS(dsc_to_w(&wverb, g->method))) goto done;
    conn = WinHttpConnect(g_session, W(&host), (INTERNET_PORT) g->url->port, 0);
    if (!conn) { win_error(&g->err, &m_connect, GetLastError()); goto done; }
    /* WINHTTP_FLAG_ESCAPE_DISABLE: send the path as given - it is already
     * percent-encoded, and it is what the proof signed */
    req = WinHttpOpenRequest(conn, g->method ? W(&wverb) : W(&w_get), W(&path), NULL, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                             (g->url->https ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_ESCAPE_DISABLE |
                             WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);
    if (!req) { win_error(&g->err, &m_openreq, GetLastError()); goto done; }
    flag = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    WinHttpSetOption(req, WINHTTP_OPTION_AUTOLOGON_POLICY, &flag, sizeof flag);
    flag = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &flag, sizeof flag);
    /* more than the NUL: there are headers to add */
    if (WCHARS(&hdrs) > 1 && !WinHttpAddRequestHeaders(req, W(&hdrs), (DWORD) -1L, WINHTTP_ADDREQ_FLAG_ADD)) {
        win_error(&g->err, &m_headers, GetLastError());
        goto done;
    }
    if (g->req_file && g->req_len) {
        /* PutFile: the document body is streamed from the job file, not
         * held in memory - it can be many megabytes. Content-Length is
         * declared up front so no chunked encoding is needed. */
        uint64_t sent = 0;
        if (g->req_len > 0xFFFFFFFFu) { str$copy_dx(&g->err, &m_large); goto done; }
        /* The file is one a sandboxed worker wrote, in a directory it can
         * write to: opened as every such file is (open_plain_file) - a
         * plain file, no link of any kind. Opened by its name alone, a
         * worker that had been taken over could put a link there and
         * have the service send the host a file only the service may
         * read - with the user's token, into the user's document. */
        rf = open_plain_file(g->req_file);
        if (rf == INVALID_HANDLE_VALUE) { win_error(&g->err, &m_reqopen, GetLastError()); goto done; }
        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                                (DWORD) g->req_len, 0)) {
            win_error(&g->err, &m_failed, GetLastError());
            goto done;
        }
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(&chunk, CHUNK, 0))) goto done;
        while (sent < g->req_len) {
            DWORD got = 0, wrote = 0;
            if (plat_stopping()) { str$copy_dx(&g->err, &m_stopping); goto done; }
            if (!ReadFile(rf, chunk.dsc64$pq_pointer, (DWORD) chunk.dsc64$q_length, &got, NULL) || got == 0 ||
                got > chunk.dsc64$q_length) {
                str$copy_dx(&g->err, &m_reqbody);
                goto done;
            }
            if (!WinHttpWriteData(req, chunk.dsc64$pq_pointer, got, &wrote) || wrote != got) {
                win_error(&g->err, &m_failed, GetLastError());
                goto done;
            }
            sent += got;
        }
        if (!WinHttpReceiveResponse(req, NULL)) {
            DWORD e = GetLastError();
            win_error(&g->err, e == ERROR_WINHTTP_SECURE_FAILURE ? &m_tls : &m_failed, e);
            goto done;
        }
    } else if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
               !WinHttpReceiveResponse(req, NULL)) {
        DWORD e = GetLastError();
        win_error(&g->err, e == ERROR_WINHTTP_SECURE_FAILURE ? &m_tls : &m_failed, e);
        goto done;
    }
    {
        /* the address WinHTTP actually connected to */
        WINHTTP_CONNECTION_INFO ci;
        sz = sizeof ci;
        mem_fill(&ci, 0, sizeof ci);
        ci.cbSize = sizeof ci;
        if (!WinHttpQueryOption(req, WINHTTP_OPTION_CONNECTION_INFO, &ci, &sz) ||
            !sockaddr_ok(c, (const struct sockaddr *) &ci.RemoteAddress)) {
            str$copy_dx(&g->err, &m_connected);
            goto done;
        }
    }
    {
        DWORD code = 0;
        sz = sizeof code;
        if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX))
            goto done;
        g->status = (int) code;
    }
    /* capture the response headers the caller asked for, whatever the
     * status (X-WOPI-Lock comes back on a 409 lock conflict, the host's
     * X-WOPI-ServerError on a failure). A missing header is not an error:
     * its http_got is left empty. */
    for (i = 0; i < g->nwant; i++) {
        $DESCRIPTOR_D(wwant);
        DWORD hlen = 0;
        str$free1_dx(http_got(g, (unsigned) i));
        if ($VMS_STATUS_SUCCESS(dsc_to_w(&wwant, http_want(g, (unsigned) i)))) {
            /* the first call asks for the size and is meant to fail */
            SetLastError(ERROR_SUCCESS);
            WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, W(&wwant), WINHTTP_NO_OUTPUT_BUFFER, &hlen,
                                WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && hlen >= sizeof(wchar_t)) {
                $DESCRIPTOR_D(hw);
                if ($VMS_STATUS_SUCCESS(dsc_get_w(&hw, hlen / sizeof(wchar_t)))) {
                    /* hlen counts the terminating NUL; it fits in the buffer */
                    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, W(&wwant), WBUF(&hw), &hlen,
                                            WINHTTP_NO_HEADER_INDEX))
                        dsc_from_wd(http_got(g, (unsigned) i), &hw, -1);
                }
                str$free1_dx(&hw);
            }
        }
        str$free1_dx(&wwant);
    }
    /* The body is read of an answer of 200 only. Any other answer is taken
     * as it is: the caller reads the status, and the call has succeeded. */
    if (g->status == 200) {
        if (g->file) {
            if ($VMS_STATUS_SUCCESS(dsc_to_w(&fw, g->file)))
                file = CreateFileW(W(&fw), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (file == INVALID_HANDLE_VALUE) { win_error(&g->err, &m_jobfile, GetLastError()); goto done; }
        }
        if (!chunk.dsc64$pq_pointer && !$VMS_STATUS_SUCCESS(dsc64_get1(&chunk, CHUNK, 0))) goto done;
        for (;;) {
            DWORD got = 0;
            /* Each step of a transfer has a time limit (WinHttpSetTimeouts),
             * the transfer as a whole has none: a remote side that sends a
             * little every minute keeps it alive for as long as the size limit
             * allows. A stopping service does not wait for that. */
            if (plat_stopping()) { str$copy_dx(&g->err, &m_stopping); goto done; }
            if (!WinHttpReadData(req, chunk.dsc64$pq_pointer, (DWORD) chunk.dsc64$q_length, &got)) {
                win_error(&g->err, &m_read, GetLastError());
                goto done;
            }
            if (got == 0) break;
            /* WinHTTP's count is its claim; more than the buffer holds would be
             * a fault of its own, and nothing is taken from such a read */
            if (got > chunk.dsc64$q_length) { str$copy_dx(&g->err, &m_memory); goto done; }
            total += got;
            /* the limit is enforced while reading: Content-Length is the
             * host's claim, the bytes are the fact */
            if (total > g->max_body) { str$copy_dx(&g->err, &m_limit); goto done; }
            if (g->body) {
                /* what was read: the first "got" bytes of the chunk, as a part
                 * of it (clamped to it by dsc64_part) */
                struct dsc64$descriptor piece;
                dsc64_part(&piece, &chunk, 0, got);
                if (!buf_append64(g->body, &piece)) { str$copy_dx(&g->err, &m_memory); goto done; }
            } else if (file != INVALID_HANDLE_VALUE) {
                DWORD w = 0;
                if (!WriteFile(file, chunk.dsc64$pq_pointer, got, &w, NULL) || w != got) {
                    win_error(&g->err, &m_write, GetLastError());
                    goto done;
                }
            }
        }
        g->body_len = total;
    }
    ok = 1;
done:
    dsc64_free1(&chunk, 0);
    if (rf != INVALID_HANDLE_VALUE) CloseHandle(rf);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    /* the path holds the access token (WOPI calls): wiped in both forms */
    dsc_wipe(&path);
    dsc_wipe(&pq);
    str$free1_dx(&host);
    str$free1_dx(&path);
    str$free1_dx(&hdrs);
    str$free1_dx(&fw);
    str$free1_dx(&pq);
    str$free1_dx(&hd);
    str$free1_dx(&wverb);
    return ok;
}
