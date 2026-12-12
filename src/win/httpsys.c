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
 * httpsys.c - the listener: HTTP Server API (HTTP.sys)
 *
 * HTTP.sys is the kernel-mode HTTP server IIS and Office Online Server run
 * on. Using it means: no HTTP parser and no TLS implementation in this
 * service at all. Requests reach us already parsed and limited (header
 * sizes, timeouts), TLS is Schannel with the certificate bound by setup
 * (SNI binding for the ExternalUrl host name), and the server can share
 * port 443 with IIS on the same machine - HTTP.sys dispatches by URL
 * prefix (https://+:443/hosting/ and https://+:443/oo/ are ours).
 *
 * Threads: Threads (registry) workers, each with its own vmsrt zone, each
 * blocking in HttpReceiveHttpRequest. Stopping the service shuts the
 * request queue down, which makes every pending receive return.
 *
 * A thread carries one request from the receive to the end of the send,
 * synchronously. What keeps that from tying the pool up:
 *   - a response held in memory is handed to HTTP.sys as a whole
 *     (HTTP_SEND_RESPONSE_FLAG_BUFFER_DATA): the call returns when HTTP.sys
 *     has copied it, not when the client has read it;
 *   - a document, sent from its file, occupies the thread until the client
 *     has it; a client slower than SEND_MIN_RATE is disconnected;
 *   - the application limits how many requests may do slow work at once
 *     (app.c, gate_enter), which leaves threads for everything else.
 */
#include "winutil.h"
#include "app.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <http.h>

static HTTP_SERVER_SESSION_ID g_sess;
static HTTP_URL_GROUP_ID      g_group;
static HANDLE                 g_queue;
static HANDLE                *g_threads;
static unsigned               g_nthreads;
static int                    g_init;

#define REQ_BUF  (16u * 1024u)
#define REQ_MAX  (256u * 1024u)          /* larger heads: 431              */

/* A response of up to this size goes through HTTP.sys' own buffer (see
 * the top of the file). The pages, discovery, script and style sheets and
 * the tiles of the editor are all far smaller; a body that is larger
 * should not be copied into kernel memory a second time. */
#define SEND_BUFFERED_MAX (1024u * 1024u)
/* Bytes per second below which HTTP.sys drops a client that is receiving
 * a response. The HTTP.sys default is 150, made for pages; at that rate a
 * 10 MB PDF may take 18 hours, and its request thread with it - sixteen
 * such clients would be the whole pool. 4096 is below every connection in
 * practical use (2G EDGE delivers three times that), and bounds the same
 * download to 41 minutes. */
#define SEND_MIN_RATE 4096u

/* The receive buffer holds an HTTP_REQUEST_V2; its first member is the
 * V1 structure, which is all we read. */
typedef struct pctx {
    HTTP_REQUEST_V1 *req;
} pctx;

/* the $DESCRIPTOR initializer, for the elements of a table */
#define HDR_ENTRY(lit, id) { { sizeof(lit) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (lit) }, (id) }

/*
* Function: same_name
*
* Description: exact length and case-blind bytes: the names compared are ASCII
*              constants (see dsc.h on STR$CASE_BLIND_COMPARE)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       b          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a or b are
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
static int same_name(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    DSC_IN(a);
    DSC_IN(b);
    return a->dsc$w_length == b->dsc$w_length && str$case_blind_compare(a, b) == 0;
}

/*
* Function: known_header
*
* Description: The number HTTP.sys gives the request header name in
*              KnownHeaders; -1 for any other name (it is then among the
*              unknown headers). Every header HTTP.sys knows is in the table,
*              not only those the server reads today: HTTP.sys puts a header it
*              knows into KnownHeaders and nowhere else, so a name missing here
*              is looked for among the unknown headers, never found, and the
*              header is silently "not there" - which is what happened to
*              Accept-Language (every page was English on Windows).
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int known_header(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    /* HTTP_HEADER_ID of http.h, the request's numbers: all of them,
     * HttpHeaderRequestMaximum in number */
    static const struct { struct dsc$descriptor n; int id; } k[] = {
        HDR_ENTRY("Cache-Control", HttpHeaderCacheControl),
        HDR_ENTRY("Connection", HttpHeaderConnection),
        HDR_ENTRY("Date", HttpHeaderDate),
        HDR_ENTRY("Keep-Alive", HttpHeaderKeepAlive),
        HDR_ENTRY("Pragma", HttpHeaderPragma),
        HDR_ENTRY("Trailer", HttpHeaderTrailer),
        HDR_ENTRY("Transfer-Encoding", HttpHeaderTransferEncoding),
        HDR_ENTRY("Upgrade", HttpHeaderUpgrade),
        HDR_ENTRY("Via", HttpHeaderVia),
        HDR_ENTRY("Warning", HttpHeaderWarning),
        HDR_ENTRY("Allow", HttpHeaderAllow),
        HDR_ENTRY("Content-Length", HttpHeaderContentLength),
        HDR_ENTRY("Content-Type", HttpHeaderContentType),
        HDR_ENTRY("Content-Encoding", HttpHeaderContentEncoding),
        HDR_ENTRY("Content-Language", HttpHeaderContentLanguage),
        HDR_ENTRY("Content-Location", HttpHeaderContentLocation),
        HDR_ENTRY("Content-MD5", HttpHeaderContentMd5),
        HDR_ENTRY("Content-Range", HttpHeaderContentRange),
        HDR_ENTRY("Expires", HttpHeaderExpires),
        HDR_ENTRY("Last-Modified", HttpHeaderLastModified),
        HDR_ENTRY("Accept", HttpHeaderAccept),
        HDR_ENTRY("Accept-Charset", HttpHeaderAcceptCharset),
        HDR_ENTRY("Accept-Encoding", HttpHeaderAcceptEncoding),
        HDR_ENTRY("Accept-Language", HttpHeaderAcceptLanguage),
        HDR_ENTRY("Authorization", HttpHeaderAuthorization),
        HDR_ENTRY("Cookie", HttpHeaderCookie),
        HDR_ENTRY("Expect", HttpHeaderExpect),
        HDR_ENTRY("From", HttpHeaderFrom),
        HDR_ENTRY("Host", HttpHeaderHost),
        HDR_ENTRY("If-Match", HttpHeaderIfMatch),
        HDR_ENTRY("If-Modified-Since", HttpHeaderIfModifiedSince),
        HDR_ENTRY("If-None-Match", HttpHeaderIfNoneMatch),
        HDR_ENTRY("If-Range", HttpHeaderIfRange),
        HDR_ENTRY("If-Unmodified-Since", HttpHeaderIfUnmodifiedSince),
        HDR_ENTRY("Max-Forwards", HttpHeaderMaxForwards),
        HDR_ENTRY("Proxy-Authorization", HttpHeaderProxyAuthorization),
        HDR_ENTRY("Referer", HttpHeaderReferer),
        HDR_ENTRY("Range", HttpHeaderRange),
        HDR_ENTRY("TE", HttpHeaderTe),
        HDR_ENTRY("Translate", HttpHeaderTranslate),
        HDR_ENTRY("User-Agent", HttpHeaderUserAgent),
    };
    /* the build fails if a header of http.h has no line here */
    _Static_assert(sizeof k / sizeof k[0] == HttpHeaderRequestMaximum, "every request header of http.h");
    unsigned i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (same_name(name, &k[i].n)) return k[i].id;
    return -1;
}

/*
* Function: get_header
*
* Description: A request header as a view into HTTP.sys's own buffer - nothing
*              is copied, the buffer lives as long as the request. HTTP.sys
*              keeps the headers it knows in a table by number and the rest as
*              a list of names; both are looked in. A value too long for a
*              descriptor is "not there".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       view       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int get_header(rq *r, const struct dsc$descriptor *name, struct dsc$descriptor *view)
{
    DSC_IN(name);
    HTTP_REQUEST_V1 *q = ((pctx *) r->plat)->req;
    int id = known_header(name);
    USHORT i;
    struct dsc$descriptor nm;
    if (id >= 0) {
        HTTP_KNOWN_HEADER *h = &q->Headers.KnownHeaders[id];
        if (!h->pRawValue) return 0;
        return $VMS_STATUS_SUCCESS(dsc_view(view, h->pRawValue, h->RawValueLength));
    }
    for (i = 0; i < q->Headers.UnknownHeaderCount; i++) {
        HTTP_UNKNOWN_HEADER *u = &q->Headers.pUnknownHeaders[i];
        dsc_view(&nm, u->pName, u->NameLength);
        if (same_name(&nm, name)) return $VMS_STATUS_SUCCESS(dsc_view(view, u->pRawValue, u->RawValueLength));
    }
    return 0;
}

/*
* Function: get_header_at
*
* Description: The nth line of a header that is not one HTTP.sys knows by
*              number: it lists those lines one by one, in the order of the
*              request. (A header it does know has one value there; nth 0 is
*              that one.)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       nth        unsigned          -               IN
*       view       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int get_header_at(rq *r, const struct dsc$descriptor *name, unsigned nth, struct dsc$descriptor *view)
{
    DSC_IN(name);
    HTTP_REQUEST_V1 *q = ((pctx *) r->plat)->req;
    USHORT i;
    struct dsc$descriptor nm;
    if (known_header(name) >= 0) return nth == 0 && get_header(r, name, view);
    for (i = 0; i < q->Headers.UnknownHeaderCount; i++) {
        HTTP_UNKNOWN_HEADER *u = &q->Headers.pUnknownHeaders[i];
        dsc_view(&nm, u->pName, u->NameLength);
        if (!same_name(&nm, name)) continue;
        if (nth == 0) return $VMS_STATUS_SUCCESS(dsc_view(view, u->pRawValue, u->RawValueLength));
        nth--;
    }
    return 0;
}

/*
* Function: resp_known
*
* Description: The number of the response header name in HTTP.sys's
*              KnownHeaders; -1 for any other name. As for a request
*              (known_header), every header HTTP.sys knows by number for a
*              response is in the table: one it knows is sent from there, the
*              way HTTP.sys expects it, and not as an unknown header with a
*              known name, which HTTP.sys refuses for some (Cache-Control,
*              Allow, Location) and might for any.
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int resp_known(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    /* HTTP_HEADER_ID of http.h, the response's numbers: the first 20
     * are those of a request, 20 and on its own - HttpHeaderResponseMaximum
     * in number. Content-Type and Content-Length are set from the
     * response's own fields (send_response). */
    static const struct { struct dsc$descriptor n; int id; } k[] = {
        HDR_ENTRY("Cache-Control", HttpHeaderCacheControl),
        HDR_ENTRY("Connection", HttpHeaderConnection),
        HDR_ENTRY("Date", HttpHeaderDate),
        HDR_ENTRY("Keep-Alive", HttpHeaderKeepAlive),
        HDR_ENTRY("Pragma", HttpHeaderPragma),
        HDR_ENTRY("Trailer", HttpHeaderTrailer),
        HDR_ENTRY("Transfer-Encoding", HttpHeaderTransferEncoding),
        HDR_ENTRY("Upgrade", HttpHeaderUpgrade),
        HDR_ENTRY("Via", HttpHeaderVia),
        HDR_ENTRY("Warning", HttpHeaderWarning),
        HDR_ENTRY("Allow", HttpHeaderAllow),
        HDR_ENTRY("Content-Encoding", HttpHeaderContentEncoding),
        HDR_ENTRY("Content-Language", HttpHeaderContentLanguage),
        HDR_ENTRY("Content-Location", HttpHeaderContentLocation),
        HDR_ENTRY("Content-MD5", HttpHeaderContentMd5),
        HDR_ENTRY("Content-Range", HttpHeaderContentRange),
        HDR_ENTRY("Expires", HttpHeaderExpires),
        HDR_ENTRY("Last-Modified", HttpHeaderLastModified),
        HDR_ENTRY("Accept-Ranges", HttpHeaderAcceptRanges),
        HDR_ENTRY("Age", HttpHeaderAge),
        HDR_ENTRY("ETag", HttpHeaderEtag),
        HDR_ENTRY("Location", HttpHeaderLocation),
        HDR_ENTRY("Proxy-Authenticate", HttpHeaderProxyAuthenticate),
        HDR_ENTRY("Retry-After", HttpHeaderRetryAfter),
        HDR_ENTRY("Server", HttpHeaderServer),
        HDR_ENTRY("Set-Cookie", HttpHeaderSetCookie),
        HDR_ENTRY("Vary", HttpHeaderVary),
        HDR_ENTRY("WWW-Authenticate", HttpHeaderWwwAuthenticate),
    };
    /* the build fails if a header of http.h has no line here - but the
     * two the response fields carry */
    _Static_assert(sizeof k / sizeof k[0] == HttpHeaderResponseMaximum - 2,
                   "every response header of http.h but the two the response fields carry");
    unsigned i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (same_name(name, &k[i].n)) return k[i].id;
    return -1;
}

/*
* Function: reason
*
* Description: the reason phrases of the statuses this server sends; any other
*              status would be a mistake of ours and is announced as what it
*              then is, a 500
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       st         int       -               IN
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
static const struct dsc$descriptor *reason(int st)
{
    static const $DESCRIPTOR(r200, "OK");
    static const $DESCRIPTOR(r400, "Bad Request");
    static const $DESCRIPTOR(r401, "Unauthorized");
    static const $DESCRIPTOR(r403, "Forbidden");
    static const $DESCRIPTOR(r404, "Not Found");
    static const $DESCRIPTOR(r405, "Method Not Allowed");
    static const $DESCRIPTOR(r410, "Gone");
    static const $DESCRIPTOR(r413, "Payload Too Large");
    static const $DESCRIPTOR(r415, "Unsupported Media Type");
    static const $DESCRIPTOR(r431, "Request Header Fields Too Large");
    static const $DESCRIPTOR(r502, "Bad Gateway");
    static const $DESCRIPTOR(r503, "Service Unavailable");
    static const $DESCRIPTOR(r500, "Internal Server Error");
    switch (st) {
    case 200: return &r200;
    case 400: return &r400;
    case 401: return &r401;
    case 403: return &r403;
    case 404: return &r404;
    case 405: return &r405;
    case 410: return &r410;
    case 413: return &r413;
    case 415: return &r415;
    case 431: return &r431;
    case 502: return &r502;
    case 503: return &r503;
    default:  return &r500;
    }
}

/*
* Function: addr_text
*
* Description: remote address for the log, without any library formatting; a
*              log text, so STR$ statuses are not checked (see dsc.h)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       sa         SOCKADDR *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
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
static void addr_text(struct dsc$descriptor *out, const SOCKADDR *sa)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_unknown, "?");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_colon, ":");
    static const $DESCRIPTOR(hxd, "0123456789abcdef");
    const char *hx = hxd.dsc$a_pointer;
    str$free1_dx(out);
    if (sa && sa->sa_family == AF_INET) {
        const unsigned char *a = (const unsigned char *) &((const SOCKADDR_IN *) sa)->sin_addr;
        int i;
        for (i = 0; i < 4; i++) {
            if (i) str$append(out, &k_dot);
            dsc_append_u64(out, a[i]);
        }
    } else if (sa && sa->sa_family == AF_INET6) {
        const unsigned char *a = (const unsigned char *) &((const SOCKADDR_IN6 *) sa)->sin6_addr;
        int i;
        for (i = 0; i < 16; i += 2) {
            char t[4];
            struct dsc$descriptor group;
            t[0] = hx[a[i] >> 4]; t[1] = hx[a[i] & 15]; t[2] = hx[a[i + 1] >> 4]; t[3] = hx[a[i + 1] & 15];
            dsc_view(&group, t, 4);
            if (i) str$append(out, &k_colon);
            str$append(out, &group);
        }
    } else {
        str$copy_dx(out, &k_unknown);
    }
}

/*
* Function: send_response
*
* Description: With version 2 of the API, HttpSendHttpResponse reads an
*              HTTP_RESPONSE_V2: the V1 fields followed by
*              ResponseInfoCount/pResponseInfo. The V2 struct is therefore what
*              is allocated and zeroed; the V1 part (its first member, same
*              layout) is filled through a V1 pointer, which avoids relying on
*              the anonymous-struct extension the header uses for C.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       q          HTTP_REQUEST_V1 *  -               IN/OUT
*       r          rq *               -               IN/OUT
*
* Side effects: Sends on the network (HttpSendHttpResponse).
*               Through open_plain_file: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_response(HTTP_REQUEST_V1 *q, rq *r)
{
    HTTP_RESPONSE_V2 full;
    HTTP_RESPONSE_V1 *resp1 = (HTTP_RESPONSE_V1 *) &full;
    HTTP_UNKNOWN_HEADER uh[RQ_NHDR];
    HTTP_DATA_CHUNK chunk;
    $DESCRIPTOR_D(cl);
    HANDLE fh = INVALID_HANDLE_VALUE;
    uint64_t len = r->out.d.dsc64$q_length;
    const struct dsc$descriptor *rs = reason(r->status);
    int i, nu = 0;
    ULONG sent = 0, flags = 0;

    mem_fill(&full, 0, sizeof full);
    mem_fill(&chunk, 0, sizeof chunk);
    resp1->StatusCode = (USHORT) r->status;
    if (r->file.dsc$w_length) {
        /* the worker wrote this file: opened only if it is a plain file */
        LARGE_INTEGER sz;
        fh = open_plain_file(&r->file);
        if (fh == INVALID_HANDLE_VALUE || !GetFileSizeEx(fh, &sz)) {
            if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh);
            fh = INVALID_HANDLE_VALUE;
            resp1->StatusCode = 500;
            rs = reason(500);
            len = 0;
        } else {
            len = (uint64_t) sz.QuadPart;
        }
    }
    resp1->pReason = rs->dsc$a_pointer;
    resp1->ReasonLength = rs->dsc$w_length;
    resp1->Headers.KnownHeaders[HttpHeaderContentType].pRawValue = r->ctype.dsc$a_pointer;
    resp1->Headers.KnownHeaders[HttpHeaderContentType].RawValueLength = r->ctype.dsc$w_length;
    /* the Content-Length text lives in cl until the response is sent */
    if (!$VMS_STATUS_SUCCESS(dsc_append_u64(&cl, len))) return;
    resp1->Headers.KnownHeaders[HttpHeaderContentLength].pRawValue = cl.dsc$a_pointer;
    resp1->Headers.KnownHeaders[HttpHeaderContentLength].RawValueLength = cl.dsc$w_length;
    for (i = 0; i < r->nh; i++) {
        int k = resp_known(&r->hname[i]);
        if (k >= 0) {
            resp1->Headers.KnownHeaders[k].pRawValue = r->hval[i].dsc$a_pointer;
            resp1->Headers.KnownHeaders[k].RawValueLength = r->hval[i].dsc$w_length;
        } else {
            uh[nu].pName = r->hname[i].dsc$a_pointer;
            uh[nu].NameLength = r->hname[i].dsc$w_length;
            uh[nu].pRawValue = r->hval[i].dsc$a_pointer;
            uh[nu].RawValueLength = r->hval[i].dsc$w_length;
            nu++;
        }
    }
    resp1->Headers.UnknownHeaderCount = (USHORT) nu;
    resp1->Headers.pUnknownHeaders = nu ? uh : NULL;
    /* HEAD: same headers, no body */
    if (r->method != M_HEAD && len) {
        if (fh != INVALID_HANDLE_VALUE) {
            chunk.DataChunkType = HttpDataChunkFromFileHandle;
            chunk.FromFileHandle.ByteRange.StartingOffset.QuadPart = 0;
            chunk.FromFileHandle.ByteRange.Length.QuadPart = HTTP_BYTE_RANGE_TO_EOF;
            chunk.FromFileHandle.FileHandle = fh;
        } else {
            chunk.DataChunkType = HttpDataChunkFromMemory;
            /* HTTP.sys takes the address with its length: both are the
             * response buffer's descriptor (a buffer holds at most 256 MiB,
             * buf.h, so the length fits the ULONG) */
            chunk.FromMemory.pBuffer = r->out.d.dsc64$pq_pointer;
            chunk.FromMemory.BufferLength = (ULONG) r->out.d.dsc64$q_length;
        }
        resp1->EntityChunkCount = 1;
        resp1->pEntityChunks = &chunk;
    }
    /* what is in memory and not large: HTTP.sys takes a copy and the call
     * returns (the flag is for synchronous callers with one send at a
     * time - this one). A file is sent from the file, and the call lasts
     * as long as the client takes. */
    if (fh == INVALID_HANDLE_VALUE && len <= SEND_BUFFERED_MAX) flags = HTTP_SEND_RESPONSE_FLAG_BUFFER_DATA;
    HttpSendHttpResponse(g_queue, q->RequestId, flags, (PHTTP_RESPONSE) &full, NULL, &sent, NULL, 0, NULL, NULL);
    if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh);
    str$free1_dx(&cl);
}

/*
* Function: simple_error
*
* Description: A status and nothing else, for a request that is turned away
*              before the core sees it (431, 503): built on the stack, so it
*              can be sent when nothing can be allocated.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       id         HTTP_REQUEST_ID  -               IN
*       status     USHORT           -               IN
*
* Side effects: Sends on the network (HttpSendHttpResponse).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void simple_error(HTTP_REQUEST_ID id, USHORT status)
{
    HTTP_RESPONSE_V2 full;
    HTTP_RESPONSE_V1 *resp1 = (HTTP_RESPONSE_V1 *) &full;
    const struct dsc$descriptor *rs = reason(status);
    mem_fill(&full, 0, sizeof full);
    resp1->StatusCode = status;
    resp1->pReason = rs->dsc$a_pointer;
    resp1->ReasonLength = rs->dsc$w_length;
    HttpSendHttpResponse(g_queue, id, HTTP_SEND_RESPONSE_FLAG_BUFFER_DATA, (PHTTP_RESPONSE) &full, NULL, NULL,
                         NULL, 0, NULL, NULL);
}

/*
* Function: receive_failed
*
* Description: A receive failed with an error that is neither "a client left"
*              nor "the queue is shut down". The thread goes on - see worker()
*              - and the error is logged, but not every time: an error that
*              comes back at once would otherwise fill the log from every
*              thread. One line per thread for each new error code, and one for
*              every thousandth repetition.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       thread     unsigned    -               IN
*       rc         ULONG       -               IN
*       last       ULONG *     -               IN/OUT
*       repeats    unsigned *  -               IN/OUT
*
* Side effects: Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void receive_failed(unsigned thread, ULONG rc, ULONG *last, unsigned *repeats)
{
    static const $DESCRIPTOR(m_recv, "HTTP.sys receive failed, request thread ");
    static const $DESCRIPTOR(m_goes_on, " goes on");
    static const $DESCRIPTOR(m_again, " (the same error again, 1000 times)");
    $DESCRIPTOR_D(what);
    $DESCRIPTOR_D(line);
    if (rc == *last && ++*repeats % 1000u != 0) return;
    /* a log line: STR$ statuses not checked (see dsc.h) */
    str$copy_dx(&what, &m_recv);
    dsc_append_u64(&what, thread);
    str$append(&what, &m_goes_on);
    if (rc == *last) str$append(&what, &m_again);
    else *repeats = 0;
    *last = rc;
    win_error(&line, &what, rc);
    plat_log(LOG_WARN, &line);
    str$free1_dx(&what);
    str$free1_dx(&line);
}

/*
* Function: worker
*
* Description: A thread of the request pool (arg: its number). In a zone of its
*              own ("RQ_<n>") it takes requests from the HTTP.sys queue one
*              after the other, reads the head and the body (a bigger buffer
*              when the head does not fit), turns them into an rq with views
*              into the receive buffer, lets app_handle answer, sends the
*              response, and resets its zone. It ends only when the queue is
*              shut down or its handle is gone; an error that returns at once
*              is not allowed to become a busy loop. Returns 0 when it ends
*              normally, 1 if it could not start.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        LPVOID    -               IN
*
* Side effects: Through app_handle, receive_failed, send_response,
*               simple_error: changes dsc_nul, g_disc_mtx, g_docs_lo,
*               g_docs_mtx, g_edit_busy, g_evicted, g_evsrc, g_gate_mtx and 14
*               more; writes files, pipes or devices; creates, moves or deletes
*               files and directories; opens or creates files; starts, ends or
*               controls processes and jobs; sends on the network; changes
*               security settings of objects; writes the Event Log; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI worker(LPVOID arg)
{
    static const $DESCRIPTOR(k_zone, "RQ_");
    static const $DESCRIPTOR(k_root, "/");
    unsigned n = (unsigned) (uintptr_t) arg, zone;
    ULONG cap = REQ_BUF;
    HTTP_REQUEST_V1 *q = (HTTP_REQUEST_V1 *) zalloc(0, cap);
    unsigned char *body = (unsigned char *) zalloc(0, RQ_MAX_FORM + 1);
    rq *r = (rq *) zalloc(0, sizeof(rq));
    pctx pc;
    ULONG last_err = NO_ERROR;
    unsigned err_repeats = 0;
    $DESCRIPTOR_D(remote);
    $DESCRIPTOR_D(name);

    /* the zone of this thread: "RQ_<n>" */
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&name, &k_zone)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&name, n))) return 1;
    zone = app_new_zone(&name);
    str$free1_dx(&name);
    if (!q || !body || !r || !zone) return 1;

    for (;;) {
        HTTP_REQUEST_ID id = HTTP_NULL_ID;
        ULONG got = 0, rc;
        size_t blen = 0;
        int too_big = 0;
        USHORT i;
        const char *raw, *qm;
        size_t rawlen;

        mem_fill(q, 0, cap);
        rc = HttpReceiveHttpRequest(g_queue, id, HTTP_RECEIVE_REQUEST_FLAG_COPY_BODY, (PHTTP_REQUEST) q, cap, &got, NULL);
        if (rc == ERROR_MORE_DATA) {
            /* the head does not fit: a bigger buffer, same request */
            HTTP_REQUEST_V1 *bigger;
            id = q->RequestId;
            if (got > REQ_MAX) {
                simple_error(id, 431);
                continue;
            }
            /* no memory for it: this request fails, the thread stays */
            bigger = (HTTP_REQUEST_V1 *) zalloc(0, got);
            if (!bigger) {
                simple_error(id, 503);
                continue;
            }
            zfree(0, q);
            q = bigger;
            cap = got;
            mem_fill(q, 0, cap);
            rc = HttpReceiveHttpRequest(g_queue, id, HTTP_RECEIVE_REQUEST_FLAG_COPY_BODY, (PHTTP_REQUEST) q, cap, &got, NULL);
        }
        if (rc != NO_ERROR) {
            /* The thread ends when the listener does: the queue has been
             * shut down or its I/O cancelled (httpsys_stop), or the handle
             * is gone. Nothing else may end it - a thread that left on any
             * error was never replaced, and the pool shrank without a
             * trace until the service answered nobody. */
            if (rc == ERROR_OPERATION_ABORTED || rc == ERROR_INVALID_HANDLE || plat_stopping()) break;
            if (rc == ERROR_CONNECTION_INVALID) continue;   /* client left */
            receive_failed(n, rc, &last_err, &err_repeats);
            /* an error that returns at once must not become a busy loop */
            Sleep(100);
            continue;
        }

        /* body: what HTTP.sys copied with the head, then the rest */
        for (i = 0; i < q->EntityChunkCount; i++) {
            HTTP_DATA_CHUNK *c = &q->pEntityChunks[i];
            if (c->DataChunkType != HttpDataChunkFromMemory) continue;
            if (blen + c->FromMemory.BufferLength > RQ_MAX_FORM) { too_big = 1; break; }
            mem_move(body + blen, c->FromMemory.pBuffer, c->FromMemory.BufferLength);
            blen += c->FromMemory.BufferLength;
        }
        while (!too_big && (q->Flags & HTTP_REQUEST_FLAG_MORE_ENTITY_BODY_EXISTS)) {
            ULONG k = 0;
            rc = HttpReceiveRequestEntityBody(g_queue, q->RequestId, 0, body + blen,
                                              (ULONG) (RQ_MAX_FORM + 1 - blen), &k, NULL);
            if (rc == ERROR_HANDLE_EOF) break;
            if (rc != NO_ERROR) break;
            blen += k;
            if (blen > RQ_MAX_FORM) too_big = 1;
        }

        rq_begin(r, zone);
        r->method = q->Verb == HttpVerbGET ? M_GET : q->Verb == HttpVerbPOST ? M_POST :
                    q->Verb == HttpVerbHEAD ? M_HEAD : M_OTHER;
        /* pRawUrl: the request target as sent ("/oo/view?..."); an
         * absolute form ("https://host/oo/...") is reduced to its path */
        raw = q->pRawUrl ? q->pRawUrl : k_root.dsc$a_pointer;
        rawlen = q->pRawUrl ? q->RawUrlLength : 1;
        if (rawlen > 7 && raw[0] != '/') {
            size_t k = 0, slashes = 0;
            while (k < rawlen && slashes < 3) {
                if (raw[k] == '/') slashes++;
                if (slashes < 3) k++;
            }
            raw += k;
            rawlen -= k;
            if (rawlen == 0) { raw = k_root.dsc$a_pointer; rawlen = 1; }
        }
        for (qm = raw; qm < raw + rawlen && *qm != '?'; qm++)
            ;
        /* views into the receive buffer; a request target longer than a
         * descriptor can hold is cut to nothing and finds no handler */
        dsc_view(&r->path, raw, (size_t) (qm - raw));
        if (qm < raw + rawlen) dsc_view(&r->query, qm + 1, (size_t) (raw + rawlen - qm - 1));
        else dsc_view(&r->query, NULL, 0);
        /* the body as a view of the receive buffer; none of it when it was
         * too big (body_too_big says so) */
        dsc64_view(&r->body, body, too_big ? 0 : blen);
        r->body_too_big = too_big;
        addr_text(&remote, q->Address.pRemoteAddress);
        dsc_part(&r->remote, &remote, 0, remote.dsc$w_length);
        pc.req = q;
        r->plat = &pc;
        r->header = get_header;
        r->header_at = get_header_at;

        app_handle(r);
        send_response(q, r);

        /* the form body and the query held the access token */
        mem_fill(body, 0, RQ_MAX_FORM + 1);
        mem_fill(q, 0, cap);
        rq_end(r);
        lib$reset_vm_zone(&zone);
    }
    str$free1_dx(&remote);
    zfree(0, r);
    zfree(0, body);
    zfree(0, q);
    return 0;
}

/*
* Function: add_prefix
*
* Description: host NULL: https://+:443/oo/ - the strong wildcard: every host
*              name, so the SNI binding (not the URL) decides which certificate
*              is used. host given: https://oos.contoso.com:443/ - for the
*              start page at the root, see httpsys_start().
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       host       url_t *           const           IN
*       path       dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or err
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or host is not a valid url_t.
*               Changes the HTTP.sys configuration (HttpAddUrlToUrlGroup).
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
static int add_prefix(const config *c, const url_t *host, const struct dsc$descriptor *path,
                      struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    BLK_IN_OPT(host, url_t);
    DSC_IN(path);
    DSC_IN(err);
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_http, "http://");
    static const $DESCRIPTOR(k_strong, "+");
    static const $DESCRIPTOR(k_lbr, "[");
    static const $DESCRIPTOR(k_rbr, "]");
    static const $DESCRIPTOR(k_colon, ":");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(k_sep, ": ");
    static const $DESCRIPTOR(m_listen, "cannot listen on the URL prefix (URL ACL missing? run \"wopisvc install\")");
    $DESCRIPTOR_D(u);
    $DESCRIPTOR_D(w);
    ULONG rc = ERROR_OUTOFMEMORY;
    int v6 = host && host->host_is_ip == 6;
    unsigned int st = str$concat(&u, c->ext.https ? &k_https : &k_http, v6 ? &k_lbr : &k_none,
                                 host ? &host->host : &k_strong, v6 ? &k_rbr : &k_none, &k_colon, DSC_END);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(&u, c->port);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(&u, path);
    if ($VMS_STATUS_SUCCESS(st) && $VMS_STATUS_SUCCESS(dsc_to_w(&w, &u))) rc = HttpAddUrlToUrlGroup(g_group, W(&w), 0, 0);
    if (rc != NO_ERROR) {
        win_error(err, &m_listen, rc);
        str$concat(err, err, &k_sep, &u, DSC_END);
    }
    str$free1_dx(&w);
    str$free1_dx(&u);
    return rc == NO_ERROR;
}

/*
* Function: httpsys_start
*
* Description: Starts HTTP.sys for the configuration c: the server session, the
*              URL group with the reservations of the server's addresses (and
*              the start page at "/" for its own names, where no other site
*              holds it), the request queue with its limits and timeouts, and
*              the threads of the request pool. 1, or 0 with the reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes g_group, g_init, g_nthreads, g_queue, g_sess and
*               g_threads.
*               Starts threads (CreateThread).
*               Changes the HTTP.sys configuration (HttpCreateRequestQueue,
*               HttpCreateServerSession, HttpCreateUrlGroup, HttpInitialize,
*               HttpSetRequestQueueProperty, HttpSetUrlGroupProperty).
*               Through add_prefix, plat_log: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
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
int httpsys_start(const config *c, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(err);
    static const $DESCRIPTOR(m_init, "HttpInitialize");
    static const $DESCRIPTOR(m_queue, "cannot create the HTTP.sys request queue");
    static const $DESCRIPTOR(m_bind, "cannot bind the URL group");
    static const $DESCRIPTOR(m_thread, "CreateThread");
    static const $DESCRIPTOR(m_root_only, " - the start page is available at /op/generate.aspx only");
    static const $DESCRIPTOR(p_hosting, "/hosting/");
    static const $DESCRIPTOR(p_oo, "/oo/");
    static const $DESCRIPTOR(p_op, "/op/");
    static const $DESCRIPTOR(p_root, "/");
    HTTPAPI_VERSION v = HTTPAPI_VERSION_2;
    HTTP_BINDING_INFO bind;
    HTTP_TIMEOUT_LIMIT_INFO to;
    ULONG rc, qlen = 1000;
    unsigned i;

    rc = HttpInitialize(v, HTTP_INITIALIZE_SERVER, NULL);
    if (rc != NO_ERROR) { win_error(err, &m_init, rc); return 0; }
    g_init = 1;
    if ((rc = HttpCreateServerSession(v, &g_sess, 0)) != NO_ERROR ||
        (rc = HttpCreateUrlGroup(g_sess, &g_group, 0)) != NO_ERROR ||
        (rc = HttpCreateRequestQueue(v, NULL, NULL, 0, &g_queue)) != NO_ERROR) {
        win_error(err, &m_queue, rc);
        return 0;
    }
    mem_fill(&bind, 0, sizeof bind);
    bind.Flags.Present = 1;
    bind.RequestQueueHandle = g_queue;
    if ((rc = HttpSetUrlGroupProperty(g_group, HttpServerBindingProperty, &bind, sizeof bind)) != NO_ERROR) {
        win_error(err, &m_bind, rc);
        return 0;
    }
    /* seconds; slow clients cannot hold connections open indefinitely */
    mem_fill(&to, 0, sizeof to);
    to.Flags.Present = 1;
    to.EntityBody = 60;
    to.DrainEntityBody = 30;
    to.RequestQueue = 60;
    to.IdleConnection = 120;
    to.HeaderWait = 30;
    to.MinSendRate = SEND_MIN_RATE;        /* bytes per second */
    HttpSetUrlGroupProperty(g_group, HttpServerTimeoutsProperty, &to, sizeof to);
    HttpSetRequestQueueProperty(g_queue, HttpServerQueueLengthProperty, &qlen, sizeof qlen, 0, NULL);
    if (!add_prefix(c, NULL, &p_hosting, err) || !add_prefix(c, NULL, &p_oo, err) || !add_prefix(c, NULL, &p_op, err))
        return 0;
    {
        /* The start page at "/", for this server's own names only
         * (ExternalUrl, InternalUrl). HTTP.sys tries strong wildcards
         * first, then explicit host names, then weak wildcards: an IIS
         * site bound to "All Unassigned" (weak wildcard, host "*") keeps
         * the root of every other name, and a site with another host name
         * is not touched. Not fatal: without it, the start page is still
         * at /op/generate.aspx. */
        $DESCRIPTOR_D(why);
        int k;
        for (k = 0; k < 2; k++) {
            const url_t *h = k == 0 ? &c->ext : &c->intl;
            if (k == 1 && str$compare_eql(&c->intl.host, &c->ext.host) == 0) break;
            if (!add_prefix(c, h, &p_root, &why)) {
                str$append(&why, &m_root_only);
                plat_log(LOG_WARN, &why);
            }
            str$free1_dx(&why);
        }
    }

    g_nthreads = c->threads;
    g_threads = (HANDLE *) zalloc(0, sizeof(HANDLE) * g_nthreads);
    if (!g_threads) return 0;
    for (i = 0; i < g_nthreads; i++) {
        g_threads[i] = CreateThread(NULL, 0, worker, (LPVOID) (uintptr_t) i, 0, NULL);
        if (!g_threads[i]) { win_error(err, &m_thread, GetLastError()); return 0; }
    }
    return 1;
}

/*
* Function: httpsys_stop
*
* Description: Ends the listener. The order matters: what the threads use -
*              sessions, the configuration, the HTTP client - is freed by the
*              caller afterwards, so every thread has to be gone first. They
*              used to be given 60 seconds each, after which the caller went on
*              and freed under them.
*
*              Now nothing a thread waits for outlasts a stop: the service's
*              stop event (plat_stopping) ends conversions, replies of edit
*              workers and downloads; shutting the queue down ends the
*              receives; and cancelling the queue's I/O ends the sends that are
*              on their way to clients (HTTP.sys performs every call as
*              overlapped I/O on the queue handle, also those that look
*              synchronous here, so CancelIoEx reaches them). What remains is
*              one step of a call to a WOPI host, a minute at most.
*
*              limit_ms is therefore generous, and reaching it means something
*              is wrong: 0 is returned with the threads still running, and the
*              caller leaves without freeing anything (the process ends;
*              Windows cleans up).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       tick       void (*)(void)  -               IN
*       limit_ms   unsigned        -               IN
*
* Side effects: Changes g_group, g_init, g_queue, g_sess and g_threads.
*               Changes the HTTP.sys configuration (HttpCloseRequestQueue,
*               HttpCloseServerSession, HttpCloseUrlGroup,
*               HttpShutdownRequestQueue, HttpTerminate).
*               Calls tick, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int httpsys_stop(void (*tick)(void), unsigned limit_ms)
{
    unsigned i;
    uint64_t t0 = plat_mono_ms();
    int all = 1;
    /* every HttpReceiveHttpRequest returns ERROR_OPERATION_ABORTED */
    if (g_queue) HttpShutdownRequestQueue(g_queue);
    if (g_threads) {
        for (i = 0; i < g_nthreads; i++) {
            if (!g_threads[i]) continue;
            for (;;) {
                /* again each round: a send may have begun after the last */
                if (g_queue) CancelIoEx(g_queue, NULL);
                if (WaitForSingleObject(g_threads[i], 2000) != WAIT_TIMEOUT) break;
                if (tick) tick();
                if (plat_mono_ms() - t0 >= limit_ms) { all = 0; break; }
            }
            if (!all) break;
            CloseHandle(g_threads[i]);
            g_threads[i] = NULL;
        }
        if (!all) return 0;
        zfree(0, g_threads);
        g_threads = NULL;
    }
    if (g_group) HttpCloseUrlGroup(g_group);
    if (g_queue) HttpCloseRequestQueue(g_queue);
    if (g_sess) HttpCloseServerSession(g_sess);
    if (g_init) HttpTerminate(HTTP_INITIALIZE_SERVER, NULL);
    g_group = 0;
    g_queue = NULL;
    g_sess = 0;
    g_init = 0;
    return 1;
}
