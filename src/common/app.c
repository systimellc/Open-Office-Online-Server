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
 * app.c - request routing and the handlers
 *
 *   GET  /                        start page (also /op/generate.aspx)
 *   GET  /hosting/discovery       discovery document (hosts fetch it)
 *   GET  /hosting/health          "OK" while the service answers: is it
 *                                 there? (a load balancer's or a
 *                                 monitor's probe)
 *   GET  /hosting/heartbeats.ashx "OK" while it is healthy as well: is
 *                                 it there, and does LibreOffice convert?
 *                                 503 after a self-test that failed
 *   POST /oo/view?WOPISrc=...     the frame a host opens, with the access
 *                                 token in the form body
 *   POST /oo/edit?WOPISrc=...     the same for editing (EnableEditing);
 *                                 where editing is not possible - the
 *                                 format, the user's rights, the host -
 *                                 it opens the view
 *   POST /oo/present?WOPISrc=...  a PowerPoint shown in a Skype for
 *   POST /oo/attend?WOPISrc=...   Business meeting (EnableBroadcast), for
 *                                 the presenter and for the attendees
 *   GET  /op/view.aspx?src=...    Online Viewer: a document opened by its
 *   GET  /op/embed.aspx?src=...   address (viewer.h), full page or embedded
 *   GET  /oo/s/<session>/view.pdf the rendered document (inside the frame)
 *
 *   below /oo/s/<session>/, for a session that edits:
 *   POST load                     attach to the document's worker
 *   GET  tile, events             a rendered tile; what is new - changes
 *                                 of the document, the state of the view
 *   POST input, paste             keys, clicks and commands; text
 *   GET  seltext, lists           the selected text; fonts and styles
 *   POST client                   a spreadsheet's zoom and window; its
 *                                 headers there (h_edit_client)
 *   POST save, close              PutFile; leave
 *
 *   below /oo/s/<session>/, for a session of a broadcast:
 *   GET  state                    the current slide
 *   POST slide                    the presenter sets it
 *
 *   GET  /oo/static/<version>/... viewer.css, start.js, editor.css,
 *                                 editor.js, bcast.js, the logo and the
 *                                 icon (ASSET)
 *   GET  /favicon.ico             the icon, where browsers look unasked
 *
 * The frame page of a view is plain HTML without any script: the document
 * is shown by the browser's own PDF viewer in an iframe. Three pages have
 * a script, each one file from this server and none inline: the start
 * page (the copy buttons; it works without), the editor frame (editor.js
 * paints the tiles LibreOffice renders and sends the input; the files of
 * that page are in web/ and get here through web_assets.h) and the
 * broadcast frame (bcast.js follows the presenter's slide).
 *
 * The /op/ paths are those of Office Online Server, so links made for one
 * keep working; IIS compares them without regard to case, and so do we.
 */
#include "app.h"
#include "plat.h"
#include "text.h"
#include "url.h"
#include "session.h"
#include "wopi.h"
#include "wframe.h"
#include "tile.h"
#include "discovery.h"
#include "brand_assets.h"
#include "web_assets.h"
#include "selftest_docs.h"
#include "lo_profile.h"
#include "font.h"
#include "viewer.h"
#include "version.h"

static config      *g_cfg;
static unsigned int g_zone;          /* sessions, discovery cache          */
static int          g_shutting_down; /* set before sess_stop: skip host I/O in teardown */
static plat_mutex   g_disc_mtx;
static buf          g_disc;

#define MB ((uint64_t) 1024 * 1024)

/*
 * Slow requests and the request threads.
 *
 * Every request occupies one of the Threads request threads until it is
 * answered. Most are answered at once; a request that prepares a document
 * - the download from the host, then LibreOffice - holds its thread for
 * seconds, and for up to ConversionTimeoutSec when a document is large or
 * hostile. Sixteen of those at once used to be the whole server: no
 * discovery for the hosts, no answer to the load balancer's health probe,
 * no page for anybody, until one of them finished.
 *
 * So only some of the threads may be in such a request at a time
 * (g_slow_max); the others stay free for everything that is quick. Half
 * of those, at most, may work for sessions of the Online Viewers, which
 * anybody who can reach the server can open - the users of the document
 * libraries keep the other half whatever happens there.
 *
 * A request that finds no place is not kept waiting - a waiting request
 * holds a thread just the same. It is answered at once with a page that
 * says the server is busy and asks the browser to try again in a few
 * seconds (gate_busy_page): the queue is in the browsers, where it costs
 * the server nothing.
 */
static plat_mutex g_gate_mtx;
static int        g_gate_ready;
static unsigned   g_slow, g_slow_anon;         /* requests inside, now      */
static unsigned   g_slow_max, g_slow_anon_max;
static unsigned   g_turned_away;               /* since the last app_tick   */
/* requests of open editors in progress, and how many there may be: in all,
 * and for one document (gate_init). Under g_docs_mtx. */
static unsigned   g_edit_busy, g_edit_max, g_edit_doc_max;

/* Two threads stay free - one where there are four or fewer; with a single
 * thread there is nothing to keep free */
static void gate_init(const config *c)
{
    if (!g_gate_ready) { plat_mutex_init(&g_gate_mtx); g_gate_ready = 1; }
    g_slow_max = c->threads > 4 ? c->threads - 2 : c->threads > 1 ? c->threads - 1 : 1;
    g_slow_anon_max = g_slow_max > 1 ? g_slow_max / 2 : 1;
    g_slow = g_slow_anon = g_turned_away = 0;
    /* the requests of open editors (edit_call): all of them together leave
     * the same two threads free, and those of one document take half of
     * what is left at most, four at least */
    g_edit_max = g_slow_max;
    g_edit_doc_max = g_slow_max / 2 > 4 ? g_slow_max / 2 : 4;
    g_edit_busy = 0;
}

static int gate_enter(int anon)
{
    int ok;
    plat_lock(&g_gate_mtx);
    ok = g_slow < g_slow_max && (!anon || g_slow_anon < g_slow_anon_max);
    if (ok) {
        g_slow++;
        if (anon) g_slow_anon++;
    } else {
        g_turned_away++;
    }
    plat_unlock(&g_gate_mtx);
    return ok;
}

static void gate_leave(int anon)
{
    plat_lock(&g_gate_mtx);
    g_slow--;
    if (anon) g_slow_anon--;
    plat_unlock(&g_gate_mtx);
}

/*
 * Has a session's document been prepared - so that a request for it is
 * quick and needs no place at the gate? The question must not be asked
 * with the session's own lock (work): that is held for as long as the
 * preparation takes, and waiting for it is exactly the slow thing the
 * gate counts. Nor can it be read off s->state, which convert() changes
 * while it works. So there is a flag of its own, set once when the work
 * is over; it is read and written under the gate's lock, held for a few
 * instructions. Whoever reads it as set also sees everything the
 * preparing thread wrote before it set it.
 */
static int sess_settled(session *s)
{
    int v;
    plat_lock(&g_gate_mtx);
    v = s->settled;
    plat_unlock(&g_gate_mtx);
    return v;
}

static void sess_settle(session *s)
{
    plat_lock(&g_gate_mtx);
    s->settled = 1;
    plat_unlock(&g_gate_mtx);
}

/*
 * The address of a script, the style sheet or an image: with the version
 * of the build in its path.
 *
 * These files may be cached - they are the same for everybody and are
 * asked for with every page. Under a fixed address that meant: for a day
 * after an upgrade, browsers ran the old editor.js against the new server
 * (a page is never cached, its script was). With the version in the
 * address a new build is a new address, which no cache has; the old one
 * is simply not asked for any more. The version, not the commit: pages
 * that anyone can open do not point at the exact source revision
 * (version.h).
 */
#define ASSET(name) "/oo/static/" WOPI_VERSION_STR "/" name

/*
 * The bar above a document carries the product's logo at its left end: the
 * Systime lockup of the start page, on a white bar like the head of that
 * page, with a line in the colour of the logo under it (Pantone 321 C;
 * viewer_css). A picture of this server's, under the address of the build
 * like the style sheet - the pages that show a document allow images from
 * the server itself and from nowhere else. The title names the product:
 * what a visitor sees who lets the pointer rest on it.
 */
#define BAR_LOGO "<img class=\"logo\" src=\"" ASSET("systime-logo.png") "\" width=\"101\" height=\"96\" " \
                 "alt=\"Systime\" title=\"" WOPI_PRODUCT_NAME "\">"

/* ---- constants used by several handlers -------------------------------- */
/* response headers */
static const $DESCRIPTOR(hn_cache, "Cache-Control");
static const $DESCRIPTOR(hn_csp, "Content-Security-Policy");
static const $DESCRIPTOR(hn_allow, "Allow");
static const $DESCRIPTOR(hv_no_store, "no-store");
/* content types */
static const $DESCRIPTOR(ct_html, "text/html; charset=utf-8");
static const $DESCRIPTOR(ct_plain, "text/plain; charset=utf-8");
/* page titles and messages */
static const $DESCRIPTOR(t_bad_request, "Bad request");
static const $DESCRIPTOR(t_not_found, "Not found");
static const $DESCRIPTOR(t_method, "Method not allowed");
static const $DESCRIPTOR(t_busy, "Server busy");
static const $DESCRIPTOR(m_busy, "Too many documents are open. Please try again later.");
static const $DESCRIPTOR(m_nothing, "There is nothing at this address.");
/* the body class of message pages */
static const $DESCRIPTOR(cls_msg, "msg");
/* pieces */
static const $DESCRIPTOR(k_sep, ": ");
static const $DESCRIPTOR(k_path_sep, PLAT_SEP);

/* ======================================================================== */
/* request object                                                           */

void rq_begin(rq *r, unsigned int zone)
{
    int i;
    r->zone = zone;
    r->status = 500;
    dsc_init(&r->ctype);
    r->nh = 0;
    for (i = 0; i < RQ_NHDR; i++) {
        dsc_init(&r->hname[i]);
        dsc_init(&r->hval[i]);
    }
    buf_init(&r->out, zone, 0);
    dsc_init(&r->file);
    r->file_size = 0;
    r->done = NULL;
    r->done_arg = NULL;
    r->nds = 0;
    dsc_init(&r->spare);
    r->oom = 0;
    dsc_init(&r->ref);
    r->t0 = plat_mono_ms();
    /* the platform fills these in after this call; a structure that comes
     * from a zone holds whatever was there before */
    r->header = NULL;
    r->header_at = NULL;
}

void rq_end(rq *r)
{
    int i;
    if (r->done) r->done(r->done_arg);
    r->done = NULL;
    for (i = 0; i < r->nds; i++) str$free1_dx(&r->pool[i]);
    r->nds = 0;
    for (i = 0; i < RQ_NHDR; i++) {
        str$free1_dx(&r->hname[i]);
        str$free1_dx(&r->hval[i]);
    }
    r->nh = 0;
    str$free1_dx(&r->ctype);
    str$free1_dx(&r->file);
    str$free1_dx(&r->spare);
    str$free1_dx(&r->ref);
    buf_free(&r->out);
}

const struct dsc$descriptor *rq_ref(rq *r)
{
    if (!r->ref.dsc$w_length) wopi_corr_new(&r->ref);
    return &r->ref;
}

struct dsc$descriptor *rq_dsc(rq *r)
{
    if (r->nds == RQ_NDS) {
        /* a programming error, not an attack: no request needs this many
         * strings. The request finishes with a 500. */
        r->oom = 1;
        str$free1_dx(&r->spare);
        return &r->spare;
    }
    dsc_init(&r->pool[r->nds]);
    return &r->pool[r->nds++];
}

void rq_hdr(rq *r, const struct dsc$descriptor *name, const struct dsc$descriptor *value)
{
    if (r->nh == RQ_NHDR) { r->oom = 1; return; }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&r->hname[r->nh], name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&r->hval[r->nh], value)))
        r->oom = 1;
    r->nh++;
}

/* the Content-Type of the response; a failure ends the request with 500 */
static void set_ctype(rq *r, const struct dsc$descriptor *ct)
{
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&r->ctype, ct))) r->oom = 1;
}

unsigned int app_new_zone(const struct dsc$descriptor *name)
{
    unsigned int z = 0;
    if (!$VMS_STATUS_SUCCESS(lib$create_vm_zone(&z, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                name, NULL, NULL)))
        return 0;
    return z;
}

/* ======================================================================== */
/* responses                                                                */

/* headers on every response */
static void common_headers(rq *r)
{
    static const $DESCRIPTOR(hn_nosniff, "X-Content-Type-Options");
    static const $DESCRIPTOR(hv_nosniff, "nosniff");
    static const $DESCRIPTOR(hn_referrer, "Referrer-Policy");
    static const $DESCRIPTOR(hv_referrer, "no-referrer");
    static const $DESCRIPTOR(hn_hsts, "Strict-Transport-Security");
    static const $DESCRIPTOR(hv_hsts, "max-age=31536000");
    rq_hdr(r, &hn_nosniff, &hv_nosniff);
    rq_hdr(r, &hn_referrer, &hv_referrer);
    if (g_cfg->ext.https) rq_hdr(r, &hn_hsts, &hv_hsts);
}

/*
 * HTML pages: no script at all, styles only from our own file, frames only
 * from our own origin (the PDF). frame-ancestors is checked against every
 * ancestor: the frame page sits in the host's page, pages inside our iframe
 * sit in our frame page within the host's page - hence 'self' plus anc:
 * the allowed hosts (WOPI), or those plus the Online Viewer hosts.
 */
static void html_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    static const $DESCRIPTOR(csp_head, "default-src 'none'; style-src 'self'; img-src 'self'; "
                                       "frame-src 'self'; base-uri 'none'; form-action 'none'; "
                                       "frame-ancestors 'self' ");
    struct dsc$descriptor *csp = rq_dsc(r);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, anc, DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

/* who may embed a session's frame and document */
static const struct dsc$descriptor *ancestors_for(const session *s)
{
    return s->kind == SK_WOPI ? &g_cfg->frame_ancestors : &g_cfg->viewer_ancestors;
}

/* the editor frame: like html_headers_anc, but it has a script (editor.js)
 * and that script fetches tiles and posts input to our own origin, so
 * script-src and connect-src 'self' are added. No inline script, as on the
 * start page, so any markup that slipped through escaping still cannot run. */
static void edit_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    static const $DESCRIPTOR(csp_head, "default-src 'none'; style-src 'self'; script-src 'self'; "
                                       "connect-src 'self'; img-src 'self' blob:; base-uri 'none'; "
                                       "form-action 'none'; frame-ancestors 'self' ");
    struct dsc$descriptor *csp = rq_dsc(r);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, anc, DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

/*
 * The broadcast frame differs from the editor frame in one way: it shows the
 * converted PDF in a same-origin <iframe>, so it needs frame-src 'self'. The
 * editor paints tiles onto a canvas and never frames anything, which is why
 * edit_headers_anc keeps frame-src at the default-src 'none' default. Giving
 * the broadcast frame its own policy avoids loosening the editor's.
 */
static void bcast_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    static const $DESCRIPTOR(csp_head, "default-src 'none'; style-src 'self'; script-src 'self'; "
                                       "connect-src 'self'; frame-src 'self'; img-src 'self' blob:; "
                                       "base-uri 'none'; form-action 'none'; frame-ancestors 'self' ");
    struct dsc$descriptor *csp = rq_dsc(r);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, anc, DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

/*
 * The start page: the one page with a script (the copy buttons), from our
 * own origin only - no inline script, so markup that slipped through
 * escaping still could not run any. Its form submits only to itself, and
 * no other site may frame it (a framed form invites clickjacking).
 */
static void start_headers(rq *r)
{
    static const $DESCRIPTOR(csp, "default-src 'none'; style-src 'self'; script-src 'self'; "
                                  "img-src 'self'; form-action 'self'; base-uri 'none'; "
                                  "frame-ancestors 'none'");
    rq_hdr(r, &hn_csp, &csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

static void page_head(buf *b, const struct dsc$descriptor *title, const struct dsc$descriptor *cls, int script)
{
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                                     "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                                     "<title>");
    static const $DESCRIPTOR(h_css, "</title><link rel=\"icon\" href=\"" ASSET("favicon.ico") "\" "
                                    "type=\"image/x-icon\">"
                                    "<link rel=\"stylesheet\" href=\"" ASSET("viewer.css") "\">");
    static const $DESCRIPTOR(h_script, "<script src=\"" ASSET("start.js") "\" defer></script>");
    static const $DESCRIPTOR(h_body, "</head>\n<body class=\"");
    static const $DESCRIPTOR(h_body_end, "\">\n");
    buf_append(b, &h_open);
    buf_append_esc(b, title);
    buf_append(b, &h_css);
    if (script) buf_append(b, &h_script);
    buf_append(b, &h_body);
    buf_append(b, cls);
    buf_append(b, &h_body_end);
}

/* a page with a message: errors, and the result of a failed conversion;
 * anc: who may embed it (see html_headers_anc) */
/* The line under a message that lets an administrator find its cause: the
 * request's reference, if the request has one. The page itself stays as
 * general as before - what exactly went wrong is in the log line with the
 * same reference, and nowhere a visitor can read it. */
static void page_ref(buf *b, const struct dsc$descriptor *ref)
{
    static const $DESCRIPTOR(p_a, "<p class=\"ref\">Reference for the administrator: <code>");
    static const $DESCRIPTOR(p_b, "</code></p>");
    if (!ref->dsc$w_length) return;
    buf_append(b, &p_a);
    buf_append_esc(b, ref);
    buf_append(b, &p_b);
}

static void page_anc(rq *r, int status, const struct dsc$descriptor *title, const struct dsc$descriptor *msg,
                     const struct dsc$descriptor *anc)
{
    static const $DESCRIPTOR(p_h1, "<main><h1>");
    static const $DESCRIPTOR(p_p, "</h1><p>");
    static const $DESCRIPTOR(p_p_end, "</p>");
    static const $DESCRIPTOR(p_end, "</main>\n</body></html>\n");
    r->status = status;
    html_headers_anc(r, anc);
    page_head(&r->out, title, &cls_msg, 0);
    buf_append(&r->out, &p_h1);
    buf_append_esc(&r->out, title);
    buf_append(&r->out, &p_p);
    buf_append_esc(&r->out, msg);
    buf_append(&r->out, &p_p_end);
    page_ref(&r->out, &r->ref);
    buf_append(&r->out, &p_end);
}

static void page(rq *r, int status, const struct dsc$descriptor *title, const struct dsc$descriptor *msg)
{
    page_anc(r, status, title, msg, &g_cfg->frame_ancestors);
}

/*
 * What a request gets that found no place at the gate: a page that says
 * so, and the request to the browser to come back - the "Refresh" header
 * (the HTML standard defines it beside <meta http-equiv="refresh">, and
 * browsers honoured it long before that), not a script: these pages run
 * none. Status 200 like the other
 * pages shown inside the frame: a 503 for one document must not make a
 * load balancer in front take the whole server for down.
 */
static void gate_busy_page(rq *r, const struct dsc$descriptor *anc)
{
    static const $DESCRIPTOR(hn_refresh, "Refresh");
    static const $DESCRIPTOR(hv_refresh, "5");
    static const $DESCRIPTOR(t_preparing, "One moment");
    static const $DESCRIPTOR(m_preparing, "The server is preparing other documents at the moment. This page "
                                          "tries again by itself in a few seconds.");
    static const $DESCRIPTOR(p_main, "<main><p>");
    static const $DESCRIPTOR(p_end, "</p></main>\n</body></html>\n");
    r->status = 200;
    html_headers_anc(r, anc);
    rq_hdr(r, &hn_refresh, &hv_refresh);
    page_head(&r->out, &t_preparing, &cls_msg, 0);
    buf_append(&r->out, &p_main);
    buf_append_esc(&r->out, &m_preparing);
    buf_append(&r->out, &p_end);
}

static void plain(rq *r, int status, const struct dsc$descriptor *ctype, const struct dsc$descriptor *body)
{
    r->status = status;
    set_ctype(r, ctype);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, body);
}

/* log a problem; the detail goes to the log, never to the browser */
static void log_detail(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail)
{
    $DESCRIPTOR_D(line);
    /* a log line: its STR$ status is not checked (see dsc.h) */
    if (detail && detail->dsc$w_length)
        str$concat(&line, what, &k_sep, detail, DSC_END);
    else
        str$copy_dx(&line, what);
    plat_log(level, &line);
    str$free1_dx(&line);
}

/* " [ref <id>]" at the end of a log line, if there is an id */
static void line_ref(struct dsc$descriptor *line, const struct dsc$descriptor *ref)
{
    static const $DESCRIPTOR(k_a, " [ref ");
    static const $DESCRIPTOR(k_b, "]");
    if (ref && ref->dsc$w_length) str$concat(line, line, &k_a, ref, &k_b, DSC_END);
}

/* a line with the given reference, which may be NULL or empty (a save
 * on the way out of a session belongs to no request) */
static void log_ref_corr(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail,
                         const struct dsc$descriptor *corr)
{
    $DESCRIPTOR_D(line);
    str$concat(&line, what, detail, DSC_END);
    line_ref(&line, corr);
    plat_log(level, &line);
    str$free1_dx(&line);
}

/* The same for a problem a request ran into: the line ends with the
 * request's reference, which the error page shows (page_ref). A message
 * "the document could not be displayed" on a user's screen and the reason
 * in this log are otherwise only linked by the time of day. */
static void log_ref(rq *r, int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail)
{
    $DESCRIPTOR_D(line);
    if (detail && detail->dsc$w_length)
        str$concat(&line, what, &k_sep, detail, DSC_END);
    else
        str$copy_dx(&line, what);
    line_ref(&line, rq_ref(r));
    plat_log(level, &line);
    str$free1_dx(&line);
}

/*
 * A WOPI call that failed, in one line:
 *   <what>: <reason> (HTTP <status> from <origin>); host says: ...;
 *   answered by <machine> [ref <id>]
 * origin is the host that was asked - several can be allowed, and the name
 * says which farm to look at. The id is the X-WOPI-CorrelationId that was
 * sent (t->corr): the host's log has the request under it. Whatever the
 * host put into its headers is in the line as text; plat_log() sees to it
 * that it stays one line.
 */
static void log_wopi(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *reason,
                     int status, const url_t *src, const wopi_trace *t)
{
    static const $DESCRIPTOR(k_http, " (HTTP ");
    static const $DESCRIPTOR(k_none, " (no answer");
    static const $DESCRIPTOR(k_from, " from ");
    static const $DESCRIPTOR(k_close, ")");
    $DESCRIPTOR_D(line);
    /* a log line: its STR$ statuses are not checked (see dsc.h) */
    if (reason && reason->dsc$w_length)
        str$concat(&line, what, &k_sep, reason, DSC_END);
    else
        str$copy_dx(&line, what);
    if (status) {
        str$append(&line, &k_http);
        dsc_append_u64(&line, (uint64_t) status);
    } else {
        str$append(&line, &k_none);
    }
    str$concat(&line, &line, &k_from, &src->origin, &k_close, DSC_END);
    wopi_trace_append(&line, t);
    line_ref(&line, &t->corr);
    plat_log(level, &line);
    str$free1_dx(&line);
}

/*
 * Why a document a host asked to have edited is not edited here: each
 * condition of the edit launch (launch, can_edit) that does not hold, in
 * words a user can read - "; " between them - into out. A host that asks
 * for editing and gets a view is otherwise a riddle on both sides: the
 * user sees a document they cannot change, and the log said only "POST
 * /oo/edit 200". The words go into the bar of the view and, with the
 * values of CheckFileInfo they come from, into the log (launch).
 */
static void edit_refusal(const cfi *f, const struct dsc$descriptor *ext, struct dsc$descriptor *out)
{
    static const $DESCRIPTOR(k_sep2, "; ");
    static const $DESCRIPTOR(r_off, "editing is not enabled on this server");
    static const $DESCRIPTOR(r_fmt, "this server does not edit this file type");
    static const $DESCRIPTOR(r_write, "the document library does not let you change this file");
    static const $DESCRIPTOR(r_ro, "the document library says the file is read-only");
    static const $DESCRIPTOR(r_web, "the document library does not allow editing it in the browser");
    static const $DESCRIPTOR(r_locks, "the document library does not offer locks for it");
    static const $DESCRIPTOR(r_update, "the document library does not accept saving it");
    const struct dsc$descriptor *why[7];
    unsigned n = 0, i;
    if (!g_cfg->editing) why[n++] = &r_off;
    if (!wf_editable(ext)) why[n++] = &r_fmt;
    if (!f->user_can_write) why[n++] = &r_write;
    if (f->read_only) why[n++] = &r_ro;
    if (f->web_editing_disabled) why[n++] = &r_web;
    if (!f->supports_locks) why[n++] = &r_locks;
    if (!f->supports_update) why[n++] = &r_update;
    str$free1_dx(out);
    for (i = 0; i < n; i++) {
        if (i) str$append(out, &k_sep2);
        str$append(out, why[i]);
    }
}

/* the members of CheckFileInfo the edit launch looks at, as the host gave
 * them, appended to a log line: " (UserCanWrite=1 ReadOnly=0 ...)" */
static void edit_caps(const cfi *f, struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_w, " (UserCanWrite=");
    static const $DESCRIPTOR(k_ro, " ReadOnly=");
    static const $DESCRIPTOR(k_web, " WebEditingDisabled=");
    static const $DESCRIPTOR(k_l, " SupportsLocks=");
    static const $DESCRIPTOR(k_u, " SupportsUpdate=");
    static const $DESCRIPTOR(k_end, ")");
    /* static: an initialised array on the stack is a memcpy at -O0 */
    static const struct dsc$descriptor *const name[5] = { &k_w, &k_ro, &k_web, &k_l, &k_u };
    int v[5];
    unsigned i;
    v[0] = f->user_can_write; v[1] = f->read_only; v[2] = f->web_editing_disabled;
    v[3] = f->supports_locks; v[4] = f->supports_update;
    for (i = 0; i < 5; i++) {
        str$append(line, name[i]);
        dsc_append_u64(line, v[i] ? 1u : 0u);
    }
    str$append(line, &k_end);
}

/* ======================================================================== */
/* GET /hosting/discovery                                                   */

static int build_discovery(void)
{
    buf b;
    buf_init(&b, g_zone, 4 * MB);
    if (!discovery_build(&b, g_cfg, g_zone)) {
        buf_free(&b);
        return 0;
    }
    plat_lock(&g_disc_mtx);
    buf_free(&g_disc);
    {
        /* LIB$MOVC5, not "g_disc = b": without optimisation (Debug builds)
         * the compiler copies a structure larger than 32 bytes with a call
         * to memcpy. One call is enough: the MOVC5 length is a word, and a
         * buf fits in it (checked at compile time). */
        static const char nul = 0;
        const unsigned short len = (unsigned short) sizeof b;
        _Static_assert(sizeof b <= 65535, "buf too large for one MOVC5");
        lib$movc5(&len, &b, &nul, &len, &g_disc);
    }
    plat_unlock(&g_disc_mtx);
    return 1;
}

int app_reload_keys(void)
{
    return build_discovery();
}

static void h_discovery(rq *r)
{
    static const $DESCRIPTOR(ct_xml, "text/xml; charset=utf-8");
    static const $DESCRIPTOR(hv_no_cache, "no-cache");
    r->status = 200;
    set_ctype(r, &ct_xml);
    /* hosts cache it themselves; keys can be rotated at any time */
    rq_hdr(r, &hn_cache, &hv_no_cache);
    plat_lock(&g_disc_mtx);
    buf_add(&r->out, g_disc.p, g_disc.len);
    plat_unlock(&g_disc_mtx);
}

/* ======================================================================== */
/* POST /oo/view                                                            */

static int form_content_type(rq *r)
{
    static const $DESCRIPTOR(hn_ctype, "Content-Type");
    static const $DESCRIPTOR(k_form, "application/x-www-form-urlencoded");
    struct dsc$descriptor ct, head;
    size_t n = k_form.dsc$w_length;
    if (!r->header(r, &hn_ctype, &ct)) return 0;
    /* the type, without regard to case; the length check first, since
     * STR$CASE_BLIND_COMPARE pads the shorter string with blanks */
    dsc_part(&head, &ct, 0, n);
    if (head.dsc$w_length != n || str$case_blind_compare(&head, &k_form) != 0) return 0;
    /* nothing but parameters may follow the type ("; charset=utf-8") */
    return ct.dsc$w_length == n || ct.dsc$a_pointer[n] == ';' || ct.dsc$a_pointer[n] == ' ';
}

static void frame_page(rq *r, const session *s)
{
    static const $DESCRIPTOR(cls_frame, "frame");
    static const $DESCRIPTOR(cls_embed, "frame embed");
    static const $DESCRIPTOR(f_header, "<header>" BAR_LOGO "<span class=\"doc\">");
    static const $DESCRIPTOR(f_span_end, "</span>");
    static const $DESCRIPTOR(f_brand, "<span class=\"brand\">");
    static const $DESCRIPTOR(f_close, "<a class=\"close\" href=\"");
    /* target _top: the host's page is replaced, as its Close does */
    static const $DESCRIPTOR(f_close_end, "\" target=\"_top\" rel=\"noopener noreferrer\">Close</a>");
    /* the same for the host's edit page: the library opens the document
     * again, for editing, as Office Online's "Edit in Browser" does */
    static const $DESCRIPTOR(f_note, "<span class=\"note\">Read-only: ");
    static const $DESCRIPTOR(f_edit, "<a class=\"edit\" href=\"");
    static const $DESCRIPTOR(f_edit_end, "\" target=\"_top\" rel=\"noopener noreferrer\" "
                                         "title=\"Open this document for editing\">Edit in browser</a>");
    static const $DESCRIPTOR(f_header_end, "</header>\n");
    /* the message lies behind the iframe and is visible until the PDF
     * has arrived and painted over it - no script needed */
    static const $DESCRIPTOR(f_main, "<main><p class=\"wait\">Preparing the document&#8230;</p>"
                                     "<iframe src=\"/oo/s/");
    static const $DESCRIPTOR(f_pdf, "/view.pdf\" title=\"");
    static const $DESCRIPTOR(f_end, "\"></iframe></main>\n</body></html>\n");
    buf *b = &r->out;
    struct dsc$descriptor sid;
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    html_headers_anc(r, ancestors_for(s));
    page_head(b, &s->filename, s->embed ? &cls_embed : &cls_frame, 0);
    if (!s->embed) {
        buf_append(b, &f_header);
        buf_append_esc(b, &s->filename);
        buf_append(b, &f_span_end);
        if (s->brand.dsc$w_length) {
            buf_append(b, &f_brand);
            buf_append_esc(b, &s->brand);
            buf_append(b, &f_span_end);
        }
        if (s->note.dsc$w_length) {
            buf_append(b, &f_note);
            buf_append_esc(b, &s->note);
            buf_append(b, &f_span_end);
        }
        if (s->edit_url.dsc$w_length) {
            buf_append(b, &f_edit);
            buf_append_esc(b, &s->edit_url);
            buf_append(b, &f_edit_end);
        }
        if (s->close_url.dsc$w_length) {
            buf_append(b, &f_close);
            buf_append_esc(b, &s->close_url);
            buf_append(b, &f_close_end);
        }
        buf_append(b, &f_header_end);
    }
    buf_append(b, &f_main);
    buf_append(b, &sid);
    buf_append(b, &f_pdf);
    buf_append_esc(b, &s->filename);
    buf_append(b, &f_end);
}

/*
 * The editor frame. Its bar is written here, because it has what belongs
 * to the session: the name of the document, the address to go to on
 * "Close". What is below the bar - the ribbon, the place of the document,
 * the status bar - is the same for every document and is a file of its
 * own (web/editor.html), as are the page's style sheet and its script
 * (web/editor.css, web/editor.js; web_assets.h is how they get into the
 * program).
 *
 * The session id travels in a body data attribute (it is [A-Za-z0-9_-],
 * so safe unescaped) rather than in inline script, because the CSP
 * forbids inline script. The script talks only to /oo/s/<id>/... on this
 * origin. data-product is what the page's "File" tab says the program is.
 *
 * A workbook gets the part of a spreadsheet instead (web/sheet.html: its
 * ribbon, the formula bar, the headers of the grid, the sheet's tab), the
 * same style sheet and script, and data-kind="sheet", by which the script
 * knows which part it has. Which one is decided by the extension, as the
 * editing of the format is (wframe.h); LibreOffice's view of the file is
 * checked against it when the document is opened (doc_start).
 *
 * A reading view (s->reading) is this page too, with what is below its
 * bar from web/reader.html - a ribbon with Print and the zoom, the
 * document, the status bar - and data-mode="read". Its bar is the PDF
 * view's (frame_page): the name, the library, why it is read-only where
 * it was to be edited, "Edit in browser" where it can be; and Print - a
 * link to the PDF of the document, which opens in a tab of its own and
 * works without the script.
 *
 * A workbook's reading view (s->book, from 0.30.650) is the spreadsheet's
 * page with data-mode="read" and its own part (web/sheetread.html: a
 * ribbon with Copy, the zoom and Print, the formula bar to look at, the
 * grid, the sheets' tabs without "+").
 *
 * A presentation's reading view (s->slides, from 0.30.640) has the same
 * bar, and below it the presentation's part (web/slides.html: the slides,
 * the slide, the arrows) with its own script (web/slides.js) - the one
 * of a meeting (broadcast_frame_page), which is written for the browser
 * of Skype for Business and asks for that browser's newest mode
 * (X-UA-Compatible) here too.
 */
static void edit_frame_page(rq *r, const session *s)
{
    static const $DESCRIPTOR(e_body, "<header>" BAR_LOGO "<span class=\"doc\">");
    static const $DESCRIPTOR(e_span, "</span>");
    /* what is saved, and Save: in the bar, where they are seen whichever
     * tab of the ribbon is open */
    static const $DESCRIPTOR(e_tools, "<span class=\"tools\"><span id=\"status\" role=\"status\"></span>"
        "<button id=\"b-save\" type=\"button\" title=\"Save (Ctrl+S)\">Save</button></span>");
    static const $DESCRIPTOR(e_close, "<a class=\"close\" href=\"");
    static const $DESCRIPTOR(e_close_end, "\" target=\"_top\" rel=\"noopener noreferrer\">Close</a>");
    static const $DESCRIPTOR(e_header_end, "</header>\n");
    static const $DESCRIPTOR(e_script, "<script src=\"" ASSET("editor.js") "\" defer></script>\n</body></html>\n");
    static const $DESCRIPTOR(e_slides_script, "<script src=\"" ASSET("slides.js") "\" defer></script>\n"
                                              "</body></html>\n");
    static const $DESCRIPTOR(hn_xua, "X-UA-Compatible");
    static const $DESCRIPTOR(hv_edge, "IE=edge");
    /* The page's own opening instead of page_head(): the body element
     * carries the session id in a data-sid attribute, which is where
     * editor.js reads it. No inline script hands it over - the page has
     * none (edit_headers_anc). */
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                                     "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                                     "<title>");
    static const $DESCRIPTOR(h_open_slides, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                                            "<meta http-equiv=\"X-UA-Compatible\" content=\"IE=edge\">"
                                            "<meta name=\"viewport\" content=\"width=device-width, "
                                            "initial-scale=1\"><title>");
    static const $DESCRIPTOR(h_css, "</title><link rel=\"stylesheet\" href=\"" ASSET("viewer.css") "\">"
                                    "<link rel=\"stylesheet\" href=\"" ASSET("editor.css") "\"></head>\n"
                                    "<body class=\"frame edit");
    static const $DESCRIPTOR(h_read_class, " read");
    static const $DESCRIPTOR(h_slides_class, " slides");
    static const $DESCRIPTOR(h_slides, "\" data-kind=\"slides");
    static const $DESCRIPTOR(h_data, "\" data-product=\"" WOPI_PRODUCT_NAME " " WOPI_VERSION_STR "\" data-sid=\"");
    static const $DESCRIPTOR(h_sheet, "\" data-kind=\"sheet");
    static const $DESCRIPTOR(h_read, "\" data-mode=\"read");
    static const $DESCRIPTOR(h_body_end, "\">\n");
    /* the reading view's bar */
    static const $DESCRIPTOR(r_brand, "<span class=\"brand\">");
    static const $DESCRIPTOR(r_note, "<span class=\"note\">Read-only: ");
    /* the status: what the page has to say for a moment (Copied, or which
     * keys copy where the browser would not let the button do it) */
    static const $DESCRIPTOR(r_print, "<span class=\"tools\"><span id=\"status\" role=\"status\"></span>"
                                      "<a class=\"print\" href=\"/oo/s/");
    static const $DESCRIPTOR(r_print_end, "/view.pdf\" target=\"_blank\" rel=\"noopener noreferrer\" "
                                          "title=\"Open the document as a PDF file, to print it or to save it\">"
                                          "Print</a>");
    static const $DESCRIPTOR(r_edit, "<a class=\"edit\" href=\"");
    static const $DESCRIPTOR(r_edit_end, "\" target=\"_top\" rel=\"noopener noreferrer\" "
                                         "title=\"Open this document for editing\">Edit in browser</a>");
    buf *b = &r->out;
    struct dsc$descriptor sid;
    int sheet = s->book || (!s->reading && wf_ext_kind(&s->ext) == WF_KIND_SHEET);
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    edit_headers_anc(r, ancestors_for(s));
    if (s->slides) rq_hdr(r, &hn_xua, &hv_edge);
    buf_append(b, s->slides ? &h_open_slides : &h_open);
    buf_append_esc(b, &s->filename);
    buf_append(b, &h_css);
    if (s->reading) buf_append(b, &h_read_class);
    if (s->slides) buf_append(b, &h_slides_class);
    buf_append(b, &h_data);
    buf_append(b, &sid);                 /* [A-Za-z0-9_-]: safe unescaped */
    if (sheet) buf_append(b, &h_sheet);
    if (s->slides) buf_append(b, &h_slides);
    if (s->reading) buf_append(b, &h_read);
    buf_append(b, &h_body_end);
    buf_append(b, &e_body);
    buf_append_esc(b, &s->filename);
    buf_append(b, &e_span);
    if (s->reading) {
        if (s->brand.dsc$w_length) {
            buf_append(b, &r_brand);
            buf_append_esc(b, &s->brand);
            buf_append(b, &e_span);
        }
        if (s->note.dsc$w_length) {
            buf_append(b, &r_note);
            buf_append_esc(b, &s->note);
            buf_append(b, &e_span);
        }
        buf_append(b, &r_print);
        buf_append(b, &sid);
        buf_append(b, &r_print_end);
        if (s->edit_url.dsc$w_length) {
            buf_append(b, &r_edit);
            buf_append_esc(b, &s->edit_url);
            buf_append(b, &r_edit_end);
        }
        buf_append(b, &e_span);          /* the end of the tools */
    } else {
        buf_append(b, &e_tools);
    }
    if (s->close_url.dsc$w_length) {
        buf_append(b, &e_close);
        buf_append_esc(b, &s->close_url);
        buf_append(b, &e_close_end);
    }
    buf_append(b, &e_header_end);
    if (s->slides) {
        buf_add(b, web_slides_html, sizeof web_slides_html);
        buf_append(b, &e_slides_script);
        return;
    }
    if (s->book) buf_add(b, web_sheetread_html, sizeof web_sheetread_html);
    else if (s->reading) buf_add(b, web_reader_html, sizeof web_reader_html);
    else if (sheet) buf_add(b, web_sheet_html, sizeof web_sheet_html);
    else buf_add(b, web_editor_html, sizeof web_editor_html);
    buf_append(b, &e_script);
}

static void edit_frame_page(rq *r, const session *s);
static void broadcast_frame_page(rq *r, const session *s);
static int show_join(rq *r, session *s);

/* the four ways a host opens the frame (the WOPI actions) */
enum { LM_VIEW, LM_EDIT, LM_PRESENT, LM_ATTEND };

/* a host opens the frame with the access token. The modes share everything
 * up to the point where the document is served: a read-only PDF viewer
 * (view), the editor (edit, when writable and enabled), or the broadcast
 * frame (present/attend, for a PowerPoint shown in a Skype for Business
 * meeting). Anything not available falls back to the plain view. */
static void launch(rq *r, int mode)
{
    static const $DESCRIPTOR(p_wopisrc, "WOPISrc");
    static const $DESCRIPTOR(p_token, "access_token");
    static const $DESCRIPTOR(p_ttl, "access_token_ttl");
    static const $DESCRIPTOR(p_embed, "embed");
    static const $DESCRIPTOR(hv_post, "POST");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(m_post, "This address is opened by a WOPI host with a form POST that carries the "
                                     "access token.");
    static const $DESCRIPTOR(t_large, "Request too large");
    static const $DESCRIPTOR(m_large, "The request body is too large.");
    static const $DESCRIPTOR(t_unsupported, "Unsupported request");
    static const $DESCRIPTOR(m_form, "The request must be an HTML form post.");
    static const $DESCRIPTOR(m_src_bad, "WOPISrc is malformed or given twice.");
    static const $DESCRIPTOR(m_src_missing, "WOPISrc is missing.");
    static const $DESCRIPTOR(m_token_missing, "The access token is missing.");
    static const $DESCRIPTOR(m_ttl_bad, "access_token_ttl is malformed.");
    static const $DESCRIPTOR(t_expired, "Access expired");
    static const $DESCRIPTOR(m_expired, "The access token has expired. Reload the page in your document library.");
    static const $DESCRIPTOR(l_rejected, "rejected WOPISrc");
    static const $DESCRIPTOR(m_src_invalid, "WOPISrc is not a valid address.");
    static const $DESCRIPTOR(l_shape, "WOPISrc is not the address of a WOPI file (.../wopi*/files/<id>)");
    static const $DESCRIPTOR(l_host, "WOPI host not in AllowedHosts");
    static const $DESCRIPTOR(t_host, "Host not allowed");
    static const $DESCRIPTOR(m_host, "This server does not serve documents for this host.");
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(t_denied, "Access denied");
    static const $DESCRIPTOR(m_denied, "The document library refused access to this document.");
    static const $DESCRIPTOR(m_gone, "The document no longer exists.");
    static const $DESCRIPTOR(t_unavailable, "Document library unavailable");
    static const $DESCRIPTOR(m_unavailable, "The document library could not be reached.");
    static const $DESCRIPTOR(t_host_error, "Document library error");
    static const $DESCRIPTOR(m_host_status, "The document library answered with an error (HTTP ");
    static const $DESCRIPTOR(m_host_status_end, ").");
    static const $DESCRIPTOR(m_host_answer, "The document library sent an answer that this server cannot use.");
    static const $DESCRIPTOR(t_type, "Unsupported file type");
    static const $DESCRIPTOR(m_type, "This file type cannot be displayed.");
    static const $DESCRIPTOR(t_restricted, "Restricted document");
    static const $DESCRIPTOR(m_restricted, "The document library does not allow printing, copying or downloading "
                                           "this document; this viewer cannot enforce that.");
    static const $DESCRIPTOR(t_too_big, "Document too large");
    static const $DESCRIPTOR(m_too_big, "The document is larger than this server accepts.");
    struct dsc$descriptor *src_s = rq_dsc(r), *token = rq_dsc(r), *ttl_s = rq_dsc(r), *embed = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *err = rq_dsc(r), *ext = rq_dsc(r), *note = rq_dsc(r);
    struct dsc$descriptor form;
    url_t src;
    cfi f;
    wopi_trace tr;
    session *s = NULL;
    int st, app, rc, editing = 0, can_edit = 0, bcast = 0;
    uint64_t ttl = 0, now = plat_now_ms(), max = (uint64_t) g_cfg->max_file_mb * MB;

    url_init(&src);
    cfi_init(&f);
    wopi_trace_init(&tr);
    if (r->method != M_POST) {
        rq_hdr(r, &hn_allow, &hv_post);
        page(r, 405, &t_method, &m_post);
        goto done;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc_view(&form, r->body, r->body_len))) {
        page(r, 413, &t_large, &m_large);
        goto done;
    }
    if (!form_content_type(r)) {
        page(r, 415, &t_unsupported, &m_form);
        goto done;
    }
    rc = param_get(&r->query, &p_wopisrc, 0, src_s);
    if (rc != 1) {
        page(r, 400, &t_bad_request, rc < 0 ? &m_src_bad : &m_src_missing);
        goto done;
    }
    rc = param_get(&form, &p_token, 1, token);
    if (rc != 1 || token->dsc$w_length == 0) {
        page(r, 400, &t_bad_request, &m_token_missing);
        goto done;
    }
    rc = param_get(&form, &p_ttl, 1, ttl_s);
    if (rc < 0 || (rc == 1 && ttl_s->dsc$w_length && !dsc_to_u64(ttl_s, &ttl))) {
        page(r, 400, &t_bad_request, &m_ttl_bad);
        goto done;
    }
    /* access_token_ttl: when the token expires, ms since 1970; 0 = unknown */
    if (ttl && ttl <= now) {
        page(r, 401, &t_expired, &m_expired);
        goto done;
    }
    if (param_get(&r->query, &p_embed, 0, embed) < 0) str$free1_dx(embed);

    if (!url_parse(&src, src_s, why)) {
        log_ref(r, LOG_WARN, &l_rejected, why);
        page(r, 400, &t_bad_request, &m_src_invalid);
        goto done;
    }
    if (!policy_host_allowed(g_cfg, &src)) {
        log_ref(r, LOG_WARN, &l_host, &src.origin);
        page(r, 403, &t_host, &m_host);
        goto done;
    }
    /* the host may be asked - but only for a WOPI file, not for any path
     * a visitor likes (config.h) */
    if (!policy_wopisrc_path(&src.path)) {
        log_ref(r, LOG_WARN, &l_rejected, &l_shape);
        page(r, 400, &t_bad_request, &m_src_invalid);
        goto done;
    }

    /* the request's reference is the correlation id of its calls: the
     * host logs it, the log line below ends with it, the page shows it */
    str$copy_dx(&tr.corr, rq_ref(r));
    if (!wopi_check_file_info(g_cfg, &src, token, r->zone, &f, &tr, &st, err)) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &src, &tr);
        /* Four different things used to end on the one page "Document
         * library unavailable": no connection (or no trusted certificate),
         * an error status, an answer that is not CheckFileInfo, and one
         * without the two members that are needed. The page now says which
         * kind it was - which side to look at - and the log line says the
         * rest. The status is the host's own answer to this user's
         * request; naming it gives nothing away. */
        if (st == 401 || st == 403) {
            page(r, 403, &t_denied, &m_denied);
        } else if (st == 404) {
            page(r, 404, &t_not_found, &m_gone);
        } else if (st == 0) {
            page(r, 502, &t_unavailable, &m_unavailable);
        } else if (st != 200) {
            struct dsc$descriptor *m = rq_dsc(r);
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(m, &m_host_status)) ||
                !$VMS_STATUS_SUCCESS(dsc_append_u64(m, (uint64_t) st)) ||
                !$VMS_STATUS_SUCCESS(str$append(m, &m_host_status_end)))
                r->oom = 1;
            page(r, 502, &t_host_error, m);
        } else {
            page(r, 502, &t_host_error, &m_host_answer);
        }
        goto done;
    }
    app = policy_app_for(&f.base_file_name, ext);
    if (app == APP_NONE) {
        page(r, 415, &t_type, &m_type);
        goto done;
    }
    /* edit only when it was asked for, is enabled, the host grants writes
     * and locking, and the format is one editing is offered for
     * (wf_editable - what discovery lists; a host may still ask for more,
     * from a discovery it read when the list was longer). Otherwise the
     * document is served read-only, as a view. */
    can_edit = g_cfg->editing && wf_editable(ext) && f.user_can_write && !f.read_only && !f.web_editing_disabled &&
               f.supports_locks && f.supports_update;
    editing = mode == LM_EDIT && can_edit;
    if (mode == LM_EDIT && !can_edit) {
        /* asked to edit, and served a view: why, in the log - with the
         * host's own words for it - and in the bar of the view */
        static const $DESCRIPTOR(l_noedit, "edit asked for, view served");
        $DESCRIPTOR_D(detail);
        edit_refusal(&f, ext, note);
        str$copy_dx(&detail, note);
        edit_caps(&f, &detail);
        log_ref(r, LOG_WARN, &l_noedit, &detail);
        str$free1_dx(&detail);
    }
    /* a broadcast is a synchronised read-only view of a PowerPoint */
    bcast = (mode == LM_PRESENT || mode == LM_ATTEND) && g_cfg->broadcast && app == APP_POWERPOINT ? mode : 0;
    /* The browser's PDF viewer always offers printing, download and the
     * clipboard. A document whose host forbids those (DisablePrint,
     * DisableExport, RestrictedWebViewOnly, ProtectInClient - rights-
     * managed files, for instance) is refused rather than shown against
     * the host's policy. The editor shows no PDF, so the restriction does
     * not apply to it. */
    if (!editing && (f.disable_print || f.disable_export || f.restricted)) {
        page(r, 403, &t_restricted, &m_restricted);
        goto done;
    }
    if ((uint64_t) f.size > max) {
        page(r, 413, &t_too_big, &m_too_big);
        goto done;
    }

    s = sess_new(0);
    if (!s) {
        page(r, 503, &t_busy, &m_busy);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&s->src, src_s)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->token, token)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->filename, &f.base_file_name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->ext, ext)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->version, &f.version)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->brand, &f.brand))) {
        r->oom = 1;
        goto done;
    }
    s->app = app;
    s->editing = editing;
    s->broadcast = bcast == LM_PRESENT ? 1 : bcast == LM_ATTEND ? 2 : 0;
    s->size = (uint64_t) f.size;
    s->embed = str$compare_eql(embed, &k_one) == 0;
    /* (after embed is known: an embedded view has no bar to show it in) */
    if (mode == LM_EDIT && !can_edit && !s->embed) str$copy_dx(&s->note, note);
    if (ttl) s->expires_ms = ttl < now + 24u * 3600u * 1000u ? ttl : now + 24u * 3600u * 1000u;
    if (f.close_url.dsc$w_length) {
        /* only a link back into an allowed host: CloseUrl comes from the
         * host, but a javascript: or foreign URL must never become a link */
        url_t cu;
        url_init(&cu);
        if (url_parse(&cu, &f.close_url, why) && policy_host_allowed(g_cfg, &cu))
            str$copy_dx(&s->close_url, &f.close_url);
        url_free(&cu);
    }
    /* "Edit in browser" in the bar of a view. A host opens a document
     * for viewing - SharePoint does when it is clicked - and says in
     * HostEditUrl where its page is that opens it for editing; Office
     * Online offers that page from its viewer, and this is the same
     * offer. Made only where the edit launch would edit: for this user,
     * this format and this host's rights (can_edit), in a view of its
     * own (not embedded in another page, not a broadcast), and to an
     * address of an allowed host - as CloseUrl, it comes from the host
     * and must never become a javascript: or foreign link. Without
     * HostEditUrl there is no offer: SharePoint sends it once it has
     * read an "edit" action from discovery (docs/HOSTS.md). */
    if (mode == LM_VIEW && can_edit && !s->embed && f.host_edit_url.dsc$w_length) {
        url_t eu;
        url_init(&eu);
        if (url_parse(&eu, &f.host_edit_url, why) && policy_host_allowed(g_cfg, &eu))
            str$copy_dx(&s->edit_url, &f.host_edit_url);
        url_free(&eu);
    }
    /* A view of a document of a format that is edited, on a server that
     * edits, without the offer: the log says why, with the values the
     * host gave. Where a library opens even its own edit page as a view -
     * SharePoint does when it holds the user or the file for read-only -
     * this line is all this server sees of it: whether the library lets
     * the user write, and whether it named its edit page at all. */
    if (mode == LM_VIEW && g_cfg->editing && wf_editable(ext) && !s->embed && !s->edit_url.dsc$w_length) {
        static const $DESCRIPTOR(l_nooffer, "view without \"Edit in browser\"");
        static const $DESCRIPTOR(r_nourl, "the document library named no edit page (no HostEditUrl)");
        static const $DESCRIPTOR(r_badurl, "the document library's edit page is no address of an allowed host");
        $DESCRIPTOR_D(detail);
        if (!can_edit)
            edit_refusal(&f, ext, &detail);
        else
            str$copy_dx(&detail, f.host_edit_url.dsc$w_length ? &r_badurl : &r_nourl);
        edit_caps(&f, &detail);
        log_ref(r, LOG_INFO, &l_nooffer, &detail);
        str$free1_dx(&detail);
    }
    /* The reading view (from 0.30.600): a text that is viewed is shown as
     * the editor shows it - pages on grey, the ribbon, the status bar - by
     * a LibreOffice of the service's, and Print makes the PDF (README,
     * "The reading view"). Every format of Word's that is viewed, the
     * ones that are not edited too. Not where the view is part of another
     * page (embed: a preview, which stays the PDF), not for workbooks and
     * presentations, and not where ReadingViewDocuments is 0. Where the
     * document cannot be opened that way when the page asks for it, the
     * page turns into the PDF view (editor.js).
     *
     * From 0.30.640 presentations too, of every format of PowerPoint's:
     * a slide at a time, fitted to the window, with the slides beside it
     * and a slide show (web/slides.js). And what Skype for Business shows
     * in a meeting (present, attend) is the same: the slides painted on a
     * canvas of the page, which the browser built into the Skype for
     * Business client shows where it shows no PDF - the Subscription
     * Edition shares presentations in HTML5 only. Where the presentation
     * cannot be opened that way, the meeting's page shows the PDF, as up
     * to 0.30.630 (slides.js). */
    if (!editing && !s->broadcast && !s->embed && app == APP_WORD && g_cfg->reading_docs) s->reading = 1;
    /* From 0.30.650 workbooks too, of every format of Excel's: the grid,
     * the sheets' tabs, the formula bar, as the editor shows them - the
     * cells selected and copied, nothing changed (input_event). */
    if (!editing && !s->broadcast && !s->embed && app == APP_EXCEL && g_cfg->reading_docs) {
        s->reading = 1;
        s->book = 1;
    }
    if (!editing && !s->embed && app == APP_POWERPOINT && g_cfg->reading_docs) {
        s->reading = 1;
        s->slides = 1;
    }
    if (editing || (s->reading && !s->broadcast)) {
        edit_frame_page(r, s);
    } else if (s->broadcast) {
        if (show_join(r, s)) broadcast_frame_page(r, s);
        else frame_page(r, s);         /* the show could not be joined: plain view */
    } else {
        frame_page(r, s);
    }
done:
    /* the token was copied into the session; the request's copy is wiped */
    if (token->dsc$a_pointer) mem_fill(token->dsc$a_pointer, 0, token->dsc$w_length);
    if (s) sess_put(s);
    cfi_free(&f);
    wopi_trace_free(&tr);
    url_free(&src);
}

static void h_view(rq *r) { launch(r, LM_VIEW); }
static void h_edit(rq *r) { launch(r, LM_EDIT); }
static void h_present(rq *r) { launch(r, LM_PRESENT); }
static void h_attend(rq *r) { launch(r, LM_ATTEND); }

/* ======================================================================== */
/* GET /  - the start page                                                  */

/* the formats, grouped by application, from the same table that decides
 * what is accepted - the page cannot promise a format the server refuses */
static void add_formats(buf *b)
{
    static const $DESCRIPTOR(word, "Word");
    static const $DESCRIPTOR(excel, "Excel");
    static const $DESCRIPTOR(powerpoint, "PowerPoint");
    static const $DESCRIPTOR(pdf, "PDF");
    static const $DESCRIPTOR(x_ul, "<ul class=\"formats\">");
    static const $DESCRIPTOR(x_li, "<li><b>");
    static const $DESCRIPTOR(x_b_end, "</b> ");
    static const $DESCRIPTOR(x_comma, ", ");
    static const $DESCRIPTOR(x_li_end, "</li>");
    static const $DESCRIPTOR(x_ul_end, "</ul>\n");
    static const struct { int app; const struct dsc$descriptor *name; } group[] = {
        { APP_WORD, &word }, { APP_EXCEL, &excel }, { APP_POWERPOINT, &powerpoint }, { APP_PDF, &pdf },
    };
    unsigned g, i;
    buf_append(b, &x_ul);
    for (g = 0; g < sizeof group / sizeof group[0]; g++) {
        int first = 1;
        buf_append(b, &x_li);
        buf_append(b, group[g].name);
        buf_append(b, &x_b_end);
        for (i = 0; i < policy_nexts; i++) {
            if (policy_exts[i].app != group[g].app) continue;
            if (!first) buf_append(b, &x_comma);
            buf_append(b, &policy_exts[i].ext);
            first = 0;
        }
        buf_append(b, &x_li_end);
    }
    buf_append(b, &x_ul_end);
}

/* an address as pasted: surrounding blanks, and the quotes Explorer's
 * "Copy as path" puts around a path, are not part of it. v becomes a view
 * of the part of raw that remains. */
static void trim_address(struct dsc$descriptor *v, const struct dsc$descriptor *raw)
{
    size_t a = 0, e = raw->dsc$w_length;
    const char *p = raw->dsc$a_pointer;
    while (a < e && (p[a] == ' ' || p[a] == '\t')) a++;
    while (e > a && (p[e - 1] == ' ' || p[e - 1] == '\t')) e--;
    if (e - a >= 2 && p[a] == '"' && p[e - 1] == '"') { a++; e--; }
    dsc_part(v, raw, a, e - a);
}

/* a result field with its copy button; the button is hidden until
 * start.js shows it, so without the script nothing is offered that does
 * not work - the field can still be selected and copied by hand */
static void copy_button(buf *b, const struct dsc$descriptor *field)
{
    static const $DESCRIPTOR(x_open, "<button type=\"button\" class=\"copy\" data-copy=\"");
    static const $DESCRIPTOR(x_close, "\" hidden>Copy to clipboard</button>");
    buf_append(b, &x_open);
    buf_append(b, field);
    buf_append(b, &x_close);
}

static void h_start(rq *r)
{
    static const $DESCRIPTOR(p_src, "src");
    static const $DESCRIPTOR(title, WOPI_PRODUCT_NAME);
    static const $DESCRIPTOR(cls_start, "start");
    static const $DESCRIPTOR(f_link, "link");
    static const $DESCRIPTOR(f_code, "code");
    static const $DESCRIPTOR(x_header, "<header><img class=\"brand\" src=\"" ASSET("systime-logo.png") "\" "
                                       "width=\"101\" height=\"96\" alt=\"Systime\">"
                                       "<span class=\"product\">" WOPI_PRODUCT_NAME "</span></header>\n<main>\n");
    static const $DESCRIPTOR(x_off, "<h1>Office documents in the web browser</h1>\n"
                                    "<p class=\"lead\">This server shows Word, Excel and PowerPoint documents for "
                                    "SharePoint Server, Exchange Server and Skype for Business Server.</p>\n"
                                    "<p class=\"note\">Opening documents by their address is turned off on this "
                                    "server.</p>\n");
    static const $DESCRIPTOR(x_intro, "<h1>Open documents in a web browser</h1>\n"
                                      "<p class=\"lead\">Create a link that shows a Word, Excel or PowerPoint "
                                      "document in any web browser. Nothing needs to be installed to read it.</p>\n"
                                      "<form method=\"get\" action=\"/\">\n"
                                      "<label for=\"src\">Address of the document (http, https or "
                                      "\\\\server\\share\\file)</label>\n"
                                      "<div class=\"row\"><input id=\"src\" name=\"src\" type=\"text\" required "
                                      "spellcheck=\"false\" autocomplete=\"off\" "
                                      "placeholder=\"https://intranet.example.com/docs/report.docx\" value=\"");
    static const $DESCRIPTOR(x_form_end, "\"><button type=\"submit\">Create link</button></div>\n</form>\n");
    static const $DESCRIPTOR(x_error, "<p class=\"error\" role=\"alert\">");
    static const $DESCRIPTOR(x_error_end, "</p>\n");
    static const $DESCRIPTOR(x_res_link, "<section class=\"result\">\n<h2>Open the document in a browser</h2>\n"
                                         "<div class=\"row\"><input id=\"link\" type=\"text\" readonly "
                                         "aria-label=\"Link\" value=\"");
    static const $DESCRIPTOR(x_attr_end, "\">");
    static const $DESCRIPTOR(x_test, "</div>\n<a class=\"test\" href=\"");
    static const $DESCRIPTOR(x_res_code, "\" target=\"_blank\" rel=\"noopener\">Test this link</a>\n</section>\n"
                                         "<section class=\"result\">\n<h2>Embed the document in a web page</h2>\n"
                                         "<textarea id=\"code\" readonly rows=\"6\" aria-label=\"Embedding code\">");
    static const $DESCRIPTOR(x_code_end, "</textarea>\n<div class=\"row\">");
    static const $DESCRIPTOR(x_res_end, "</div>\n</section>\n");
    static const $DESCRIPTOR(x_manual, "<section class=\"manual\">\n<h2>Writing links yourself</h2>\n"
                                       "<p>Put the address of the document, URL-encoded, into the <code>src</code> "
                                       "parameter. For a document at <code>");
    static const $DESCRIPTOR(x_ex_link, "</code>:</p>\n<dl><dt>Link</dt><dd><code>");
    static const $DESCRIPTOR(x_ex_code, "</code></dd><dt>Embedding code</dt><dd><code>");
    static const $DESCRIPTOR(x_types, "</code></dd></dl>\n<h2>File types</h2>\n");
    static const $DESCRIPTOR(x_note, "<p class=\"small\">A document must be readable without signing in, from a "
                                     "location this server's administrator has allowed.</p>\n</section>\n");
    /* The version, so that "is the new build running?" is answered by
     * looking at the server: a redeployed package that Windows Installer
     * did not accept left the old build in service without any sign of it.
     * The version only, not the commit: this page is public (version.h). */
    static const $DESCRIPTOR(x_footer, "</main>\n<footer>" WOPI_PRODUCT_NAME " " WOPI_VERSION_STR
                                       " &#183; documents are rendered "
                                       "with LibreOffice &#183; <a href=\"/hosting/discovery\">WOPI discovery</a>"
                                       "</footer>\n</body></html>\n");
    /* the worked example of the recipe, built by the same functions */
    static const $DESCRIPTOR(ex_path, "\\\\servername\\path1\\path2\\file.docx");
    static const $DESCRIPTOR(ex_name, "file.docx");
    buf *b = &r->out;
    struct dsc$descriptor *raw = rq_dsc(r), *why = rq_dsc(r), *link = rq_dsc(r), *code = rq_dsc(r);
    struct dsc$descriptor *norm = rq_dsc(r);
    struct dsc$descriptor typed;          /* view: what was typed, trimmed */
    const struct dsc$descriptor *src = norm;
    vsrc v;
    int on = g_cfg->nviewer > 0, have = 0, rc = V_OK;

    vsrc_init(&v);
    dsc_view(&typed, NULL, 0);
    if (on) {
        /* form = 1: the page's own form sends the address form-encoded */
        int p = param_get(&r->query, &p_src, 1, raw);
        if (p < 0) {
            have = 1;
            rc = V_SYNTAX;
        } else if (p == 1) {
            /* the field shows what was typed; links are built from the
             * normalized form (viewer_normalize) */
            trim_address(&typed, raw);
            if (typed.dsc$w_length) {
                have = 1;
                if (!$VMS_STATUS_SUCCESS(viewer_normalize(norm, &typed))) { r->oom = 1; goto done; }
                rc = viewer_check(g_cfg, src, &v, why);
            }
        }
    }

    r->status = 200;
    start_headers(r);
    page_head(b, &title, &cls_start, on);
    buf_append(b, &x_header);
    if (!on) {
        buf_append(b, &x_off);
        goto foot;
    }

    buf_append(b, &x_intro);
    buf_append_esc(b, &typed);
    buf_append(b, &x_form_end);

    if (have && rc != V_OK) {
        buf_append(b, &x_error);
        buf_append(b, viewer_reason(rc));
        buf_append(b, &x_error_end);
    } else if (have) {
        if (!$VMS_STATUS_SUCCESS(viewer_link(link, g_cfg, src, 0)) ||
            !$VMS_STATUS_SUCCESS(viewer_embed_code(code, g_cfg, src, &v.filename))) {
            r->oom = 1;
            goto done;
        }
        buf_append(b, &x_res_link);
        buf_append_esc(b, link);
        buf_append(b, &x_attr_end);
        copy_button(b, &f_link);
        buf_append(b, &x_test);
        buf_append_esc(b, link);
        buf_append(b, &x_res_code);
        buf_append_esc(b, code);
        buf_append(b, &x_code_end);
        copy_button(b, &f_code);
        buf_append(b, &x_res_end);
    }

    if (!$VMS_STATUS_SUCCESS(viewer_link(link, g_cfg, &ex_path, 0)) ||
        !$VMS_STATUS_SUCCESS(viewer_embed_code(code, g_cfg, &ex_path, &ex_name))) {
        r->oom = 1;
        goto done;
    }
    buf_append(b, &x_manual);
    buf_append_esc(b, &ex_path);
    buf_append(b, &x_ex_link);
    buf_append_esc(b, link);
    buf_append(b, &x_ex_code);
    buf_append_esc(b, code);
    buf_append(b, &x_types);
    add_formats(b);
    buf_append(b, &x_note);
foot:
    buf_append(b, &x_footer);
done:
    vsrc_free(&v);
}

/* ======================================================================== */
/* GET /op/view.aspx?src=...  and  /op/embed.aspx?src=...                   */

static void h_viewer(rq *r, int embed)
{
    static const $DESCRIPTOR(p_src, "src");
    static const $DESCRIPTOR(t_unavailable, "Not available");
    static const $DESCRIPTOR(m_src_bad, "The address (src) is malformed or given twice.");
    static const $DESCRIPTOR(m_src_missing, "The address of the document (src) is missing.");
    static const $DESCRIPTOR(l_refused, "Online Viewer: address refused");
    static const $DESCRIPTOR(t_location, "Location not allowed");
    static const $DESCRIPTOR(t_type, "Unsupported file type");
    struct dsc$descriptor *raw = rq_dsc(r), *src = rq_dsc(r), *why = rq_dsc(r);
    const struct dsc$descriptor *anc = &g_cfg->viewer_ancestors;
    vsrc v;
    session *s = NULL;
    int p, rc;

    vsrc_init(&v);
    /* error pages carry the viewer's frame-ancestors: shown in a page
     * that embeds the document, the message is visible instead of a
     * frame the browser blocked */
    if (g_cfg->nviewer == 0) {
        page_anc(r, 404, &t_unavailable, viewer_reason(V_OFF), anc);
        goto done;
    }
    /* form = 0: in a link, '+' is a plus sign. The links built here
     * encode a blank as %20 (as JavaScript's encodeURIComponent does);
     * reading '+' as a blank would change addresses that contain one. */
    p = param_get(&r->query, &p_src, 0, raw);
    if (p == 1 && !$VMS_STATUS_SUCCESS(viewer_normalize(src, raw))) {
        r->oom = 1;
        goto done;
    }
    if (p != 1 || src->dsc$w_length == 0) {
        page_anc(r, 400, &t_bad_request, p < 0 ? &m_src_bad : &m_src_missing, anc);
        goto done;
    }
    rc = viewer_check(g_cfg, src, &v, why);
    if (rc != V_OK) {
        log_ref(r, LOG_WARN, &l_refused, why);
        page_anc(r, rc == V_HOST ? 403 : rc == V_TYPE ? 415 : 400,
                 rc == V_HOST ? &t_location : rc == V_TYPE ? &t_type : &t_bad_request, viewer_reason(rc), anc);
        goto done;
    }
    /* an Online Viewer session: anyone can ask for one, so it has a share
     * of the table of its own and may be replaced (session.h) */
    s = sess_new(1);
    if (!s) {
        page_anc(r, 503, &t_busy, &m_busy, anc);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&s->src, src)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->filename, &v.filename)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->ext, &v.ext)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->brand, &v.server))) {
        r->oom = 1;
        goto done;
    }
    s->kind = v.kind == VSRC_UNC ? SK_UNC : SK_URL;
    s->app = v.app;
    s->embed = embed;
    frame_page(r, s);
done:
    if (s) sess_put(s);
    vsrc_free(&v);
}

/* ======================================================================== */
/* GET /oo/s/<id>/view.pdf                                                  */

static int is_pdf(const struct dsc$descriptor *path)
{
    static const $DESCRIPTOR(magic, "%PDF-");
    unsigned char h[5];
    return plat_read_head(path, h, 5) && mem_eq(h, magic.dsc$a_pointer, 5);
}

/*
 * Does the content match the extension? LibreOffice does not trust the
 * extension: it sniffs the content and, failing a match, falls back to
 * other import filters - an HTML page named report.docx would go through
 * the HTML import, which can fetch linked resources. Every supported
 * format has a fixed signature, so anything else is refused before
 * LibreOffice sees it:
 *   OOXML and OpenDocument  ZIP          50 4B 03 04
 *   doc, xls, ppt, dot ...  OLE2         D0 CF 11 E0 A1 B1 1A E1
 *   rtf                     "{\rtf"
 */
static int magic_ok(const struct dsc$descriptor *ext, const struct dsc$descriptor *path)
{
    static const unsigned char zip[4] = { 0x50, 0x4B, 0x03, 0x04 };
    static const unsigned char ole[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    static const $DESCRIPTOR(rtf_magic, "{\\rtf");
    static const $DESCRIPTOR(e_rtf, "rtf");
    /* the extensions in OLE2 files; ext is a lower-case table constant */
    static const $DESCRIPTOR(e_doc, "doc");
    static const $DESCRIPTOR(e_dot, "dot");
    static const $DESCRIPTOR(e_xls, "xls");
    static const $DESCRIPTOR(e_ppt, "ppt");
    static const $DESCRIPTOR(e_pot, "pot");
    static const $DESCRIPTOR(e_pps, "pps");
    unsigned char h[8];
    if (!plat_read_head(path, h, 8)) return 0;
    if (str$compare_eql(ext, &e_rtf) == 0) return mem_eq(h, rtf_magic.dsc$a_pointer, rtf_magic.dsc$w_length);
    if (str$compare_eql(ext, &e_doc) == 0 || str$compare_eql(ext, &e_dot) == 0 ||
        str$compare_eql(ext, &e_xls) == 0 || str$compare_eql(ext, &e_ppt) == 0 ||
        str$compare_eql(ext, &e_pot) == 0 || str$compare_eql(ext, &e_pps) == 0)
        return mem_eq(h, ole, 8);
    return mem_eq(h, zip, 4);       /* the x-formats, xlsb, odt/ods/odp */
}

/*
 * Online Viewer, http(s): an anonymous GET - no headers of ours, no
 * credentials (the HTTP client never answers an authentication challenge),
 * no cookies, no redirects followed. The HTTP client checks every address
 * the host resolves to, as for WOPI hosts.
 */
static int fetch_url(const struct dsc$descriptor *src, uint64_t max, const struct dsc$descriptor *in,
                     struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_status, "HTTP status ");
    url_t u;
    http_get g;
    $DESCRIPTOR_D(why);
    int rc = FETCH_FAILED;

    url_init(&u);
    http_get_init(&g);          /* a plain GET: no headers, no request body */
    if (!url_parse(&u, src, &why)) {
        str$copy_dx(err, &why);
        goto done;
    }
    g.url = &u;
    g.full = src;
    g.max_body = (size_t) max;
    g.file = in;
    g.plain_ok = g_cfg->viewer_http || g_cfg->allow_http;
    if (!plat_http_get(g_cfg, &g)) {
        str$copy_dx(err, &g.err);
        goto done;
    }
    switch (g.status) {
    case 200:                                   rc = FETCH_OK; break;
    case 404: case 410:                         rc = FETCH_NOTFOUND; break;
    case 401: case 403: case 407:               rc = FETCH_DENIED; break;
    case 301: case 302: case 303: case 307: case 308: rc = FETCH_REDIRECT; break;
    default:                                    rc = FETCH_FAILED; break;
    }
    if (rc != FETCH_OK) {
        str$copy_dx(err, &m_status);
        dsc_append_u64(err, (uint64_t) g.status);
    }
done:
    str$free1_dx(&why);
    str$free1_dx(&g.err);
    url_free(&u);
    return rc;
}

/* the document into the file in: from the WOPI host, a web server or a
 * share. 0 on failure, with the message for the user in msg - s->error
 * for the PDF view, s->edit_error for an editor or a reading view
 * (session.h). A message is a constant; if even its copy fails, the
 * generic one set before stays. */
static int fetch(rq *r, session *s, const struct dsc$descriptor *in, struct dsc$descriptor *msg)
{
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_download, "Online Viewer: download failed");
    static const $DESCRIPTOR(l_share, "Online Viewer: share read failed");
    static const $DESCRIPTOR(m_library, "The document could not be loaded from the document library.");
    static const $DESCRIPTOR(m_notfound, "The document was not found at its address.");
    static const $DESCRIPTOR(m_denied, "This server may not read the document. Documents opened by their "
                                       "address must be readable without signing in.");
    static const $DESCRIPTOR(m_toobig, "The document is larger than this server accepts.");
    static const $DESCRIPTOR(m_redirect, "The address forwards to another location. Use the final address "
                                         "of the document.");
    static const $DESCRIPTOR(m_failed, "The document could not be loaded from its address.");
    struct dsc$descriptor *err = rq_dsc(r), *why = rq_dsc(r);
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int st = 0, rc;
    const struct dsc$descriptor *m;

    if (s->kind == SK_WOPI) {
        url_t src;
        wopi_trace tr;
        int ok;
        url_init(&src);
        wopi_trace_init(&tr);
        str$copy_dx(&tr.corr, rq_ref(r));
        ok = url_parse(&src, &s->src, why) &&
             wopi_get_file(g_cfg, &src, &s->token, max, in, r->zone, &tr, &st, err);
        if (!ok) {
            log_wopi(LOG_WARN, &l_getfile, err, st, &src, &tr);
            str$copy_dx(msg, &m_library);
        }
        wopi_trace_free(&tr);
        url_free(&src);
        return ok;
    }
    rc = s->kind == SK_URL ? fetch_url(&s->src, max, in, err) : plat_unc_read(g_cfg, &s->src, max, in, err);
    if (rc == FETCH_OK) return 1;
    /* the detail (status, Windows error) goes to the log; the user gets
     * what they can act on */
    log_ref(r, LOG_WARN, s->kind == SK_URL ? &l_download : &l_share, err);
    switch (rc) {
    case FETCH_NOTFOUND: m = &m_notfound; break;
    case FETCH_DENIED:   m = &m_denied; break;
    case FETCH_TOOBIG:   m = &m_toobig; break;
    case FETCH_REDIRECT: m = &m_redirect; break;
    default:             m = &m_failed; break;
    }
    str$copy_dx(msg, m);
    return 0;
}

/* "<what>: <n> ms" pieces of a log line */
static void line_ms(struct dsc$descriptor *line, const struct dsc$descriptor *what, uint64_t ms)
{
    static const $DESCRIPTOR(k_ms, " ms");
    str$append(line, what);
    dsc_append_u64(line, ms);
    str$append(line, &k_ms);
}

/*
 * What the worker left for the service to read: two small files beside
 * its profile directory, both text.
 *
 *   <profile>.err    what a worker that did not deliver has to say about
 *                    it. A worker that failed has written there before it
 *                    exited - the step that failed, the reason LibreOffice
 *                    or the system gave, and which LibreOffice it was. A
 *                    worker that had to be ended has written there while
 *                    it ran: the step it was in and since when, and, where
 *                    a step lasted long, where its threads were waiting
 *                    (lokworker.c). "worker exit code 14" alone says that
 *                    a document did not load, and "timed out" that
 *                    something took too long; this says what.
 *   <profile>.fonts  the fonts the document asked for and LibreOffice did
 *                    not have, if there were any (lokworker.c, "the fonts
 *                    the document asked for"). The page is then drawn with
 *                    others, and without this nobody is told.
 *
 * worker_note() appends lead and the text of one of them to detail and
 * removes the file.
 *
 * The text comes from the sandboxed process, which a document may have
 * taken over - and the font names come out of the document in any case:
 * at most `most` bytes are read, only from a plain file (the platform's
 * file functions follow no link), it goes to the log and nowhere else,
 * and plat_log() keeps it on one line.
 */
#define NOTE_MAX 4500u
static const $DESCRIPTOR(k_note_err, ".err");
static const $DESCRIPTOR(k_note_fonts, ".fonts");
static const $DESCRIPTOR(k_note_alias, ".alias");

static void worker_note(const struct dsc$descriptor *prof, const struct dsc$descriptor *suffix,
                        const struct dsc$descriptor *lead, size_t most, struct dsc$descriptor *detail)
{
    unsigned char b[NOTE_MAX];
    $DESCRIPTOR_D(path);
    struct dsc$descriptor text;
    int64_t size;
    size_t n, i;
    int trimmed = 0;
    if (most > sizeof b) most = sizeof b;
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, prof, suffix, DSC_END))) return;
    size = plat_file_size(&path);
    n = size <= 0 ? 0 : size > (int64_t) most ? most : (size_t) size;
    if (n && plat_read_head(&path, b, n)) {
        /* cut in the middle of a character: drop the piece. If that does
         * not make it UTF-8, the fault is not at the end: all of it
         * stays, with every byte that is not ASCII shown as '?' (the
         * Windows Event Log takes the line as UTF-16, and an invalid byte
         * would lose all of it) */
        size_t all = n;
        while (n && trimmed < 3 && !utf8_valid(b, n)) { n--; trimmed++; }
        if (!utf8_valid(b, n)) {
            n = all;
            for (i = 0; i < n; i++)
                if (b[i] >= 0x80) b[i] = '?';
        }
        if (n && $VMS_STATUS_SUCCESS(dsc_view(&text, b, n))) str$concat(detail, detail, lead, &text, DSC_END);
    }
    plat_remove_tree(&path);
    str$free1_dx(&path);
}

/* "; the worker says: ..." for a worker that did not deliver */
static void worker_says(const struct dsc$descriptor *prof, struct dsc$descriptor *detail)
{
    static const $DESCRIPTOR(k_says, "; the worker says: ");
    worker_note(prof, &k_note_err, &k_says, NOTE_MAX, detail);
}

/* "; fonts LibreOffice did not find: ..." for a document that was drawn
 * with other fonts than it names; nothing if it has all of them. The
 * worker keeps its list short (1000 bytes and a mark that there are
 * more); a longer one is a worker that does not keep to that, and is cut
 * here. */
#define FONTS_NOTE_MAX 1200u
static void worker_fonts(const struct dsc$descriptor *prof, struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_fonts, "; fonts LibreOffice did not find: ");
    worker_note(prof, &k_note_fonts, &k_fonts, FONTS_NOTE_MAX, line);
}

/* What the worker wrote goes when it has been read, or when nobody wants
 * to read it - the progress of a worker that delivered, the fonts of a
 * document that could not be shown: it does not lie beside the PDF for
 * as long as the session lasts. */
static void worker_forget(const struct dsc$descriptor *prof)
{
    $DESCRIPTOR_D(path);
    if ($VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_note_err, DSC_END))) plat_remove_tree(&path);
    if ($VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_note_fonts, DSC_END))) plat_remove_tree(&path);
    /* and the one the service wrote for the worker (fonts_give) */
    if ($VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_note_alias, DSC_END))) plat_remove_tree(&path);
    str$free1_dx(&path);
}

/* ---- the fonts the server keeps for its documents -------------------------
 * A document names its fonts, and a server has to have them (README,
 * "Fonts"). One way is to install them in Windows, for all users. This is
 * the other, and it depends on nothing Windows does with fonts: a
 * directory of font files - FontsDir, or "fonts" in the data directory -
 * whose files are copied into the LibreOffice profile of every job, as
 * <profile>/user/fonts. That is where LibreOffice looks for the fonts of
 * its user (seen with LibreOffice 24.2 on Linux), and where the worker on
 * Windows takes them from itself before it starts LibreOffice
 * (lokworker.c, fonts_take). LibreOffice loads such fonts for its own
 * process only - the way it loads the fonts a document embeds, which is
 * the one way fonts were seen to reach a worker on the first server.
 *
 * Copied, not shared: the job directory is the one place a worker can
 * read without the server having to open anything else to it, and a
 * worker that a document has taken over gets at its own copies and at
 * nothing more. The price is the copying, once per document, which is
 * why there are limits; a directory that holds the fonts the documents
 * of a company name is a few megabytes.
 *
 * What a worker is given is what app_fonts() says in the log at the
 * start. A file that does not begin like a font is not copied, and
 * neither is a link, nor a file the service's account may not read -
 * which a font file is that was moved into the directory from a user's
 * profile, and that is where an administrator finds the fonts he
 * installed for himself. So the line also counts the files that are
 * named like fonts and were not taken.                                     */
#define FONTS_GIVE_FILES 256u
#define FONTS_GIVE_BYTES (64u * 1024u * 1024u)

int app_fonts_dir(const config *c, struct dsc$descriptor *dir)
{
    static const $DESCRIPTOR(k_fonts, "fonts");
    if (c->fonts_dir.dsc$w_length) return $VMS_STATUS_SUCCESS(str$copy_dx(dir, &c->fonts_dir));
    return $VMS_STATUS_SUCCESS(str$concat(dir, &c->data_dir, &k_path_sep, &k_fonts, DSC_END));
}

/* The fonts for the job whose profile lo_profile_write() has just
 * written. Whatever fails here leaves a job with fewer fonts, and the
 * log line of its document says which it missed.
 *
 * With them goes a note for the worker, <profile>.alias: the text of
 * FontAliases, if there is one. The profile has those pairs as
 * LibreOffice's replacement table (lo_profile.c); the worker needs them
 * to tell a font that was replaced on the administrator's word from one
 * that is missing (lokworker.c, "which of the fonts LibreOffice names
 * are missing"). */
static void fonts_give(const config *c, const struct dsc$descriptor *prof)
{
    static const $DESCRIPTOR(k_user, "user");
    static const $DESCRIPTOR(k_fonts, "fonts");
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(to);
    fonts_found found;
    if (c->font_aliases.dsc$w_length &&
        $VMS_STATUS_SUCCESS(str$concat(&to, prof, &k_note_alias, DSC_END)))
        plat_write_file(&to, c->font_aliases.dsc$a_pointer, c->font_aliases.dsc$w_length);
    /* counted first: without fonts there is no directory for them, and
     * most servers have none */
    if (app_fonts_dir(c, &dir) && plat_fonts_copy(&dir, NULL, FONTS_GIVE_FILES, FONTS_GIVE_BYTES, &found) &&
        found.files &&
        $VMS_STATUS_SUCCESS(str$concat(&to, prof, &k_path_sep, &k_user, &k_path_sep, &k_fonts, DSC_END)) &&
        plat_mkdir(&to))
        plat_fonts_copy(&dir, &to, FONTS_GIVE_FILES, FONTS_GIVE_BYTES, &found);
    str$free1_dx(&dir);
    str$free1_dx(&to);
}

void app_fonts(const config *c, struct dsc$descriptor *report)
{
    static const $DESCRIPTOR(m_lead, "fonts: ");
    static const $DESCRIPTOR(m_none, "fonts: no font files in ");
    static const $DESCRIPTOR(m_none_end, "; a font file put there goes to every worker from the next document on");
    static const $DESCRIPTOR(m_from, " font files from ");
    static const $DESCRIPTOR(m_one, " font file from ");
    static const $DESCRIPTOR(m_go, " go to every worker (");
    static const $DESCRIPTOR(m_goes, " goes to every worker (");
    static const $DESCRIPTOR(m_kb, " KB)");
    static const $DESCRIPTOR(m_more, "; there are more, and they are left out: a worker is given at most ");
    static const $DESCRIPTOR(m_more_mid, " files and ");
    static const $DESCRIPTOR(m_more_end, " MB");
    static const $DESCRIPTOR(k_semi, "; ");
    static const $DESCRIPTOR(m_ref_one, " file there is named like a font and not taken");
    static const $DESCRIPTOR(m_ref_many, " files there are named like fonts and not taken");
    static const $DESCRIPTOR(m_ref_end, ": not to be read by the service, a link, or no font file. Copy font files "
                                        "into the directory; do not move or link them");
    $DESCRIPTOR_D(dir);
    fonts_found found;
    str$free1_dx(report);
    if (!app_fonts_dir(c, &dir)) return;
    /* the directory of the server's own: there for whoever looks for it.
     * One that the configuration names is the administrator's to make. */
    if (!c->fonts_dir.dsc$w_length) plat_mkdir(&dir);
    plat_fonts_copy(&dir, NULL, FONTS_GIVE_FILES, FONTS_GIVE_BYTES, &found);
    if (!found.files && !found.more) {
        str$concat(report, &m_none, &dir, DSC_END);
        if (!found.refused) str$append(report, &m_none_end);
    } else {
        str$copy_dx(report, &m_lead);
        dsc_append_u64(report, found.files);
        str$concat(report, report, found.files == 1 ? &m_one : &m_from, &dir, found.files == 1 ? &m_goes : &m_go,
                   DSC_END);
        dsc_append_u64(report, (found.bytes + 1023u) / 1024u);
        str$append(report, &m_kb);
        if (found.more) {
            str$append(report, &m_more);
            dsc_append_u64(report, FONTS_GIVE_FILES);
            str$append(report, &m_more_mid);
            dsc_append_u64(report, FONTS_GIVE_BYTES / (1024u * 1024u));
            str$append(report, &m_more_end);
        }
    }
    /* what an administrator put there as a font and the workers do not
     * get: said, because nothing else would say it */
    if (found.refused) {
        str$append(report, &k_semi);
        dsc_append_u64(report, found.refused);
        str$concat(report, report, found.refused == 1 ? &m_ref_one : &m_ref_many, &m_ref_end, DSC_END);
    }
    str$free1_dx(&dir);
}

void app_font_aliases(const config *c, struct dsc$descriptor *report)
{
    static const $DESCRIPTOR(m_lead, "fonts: ");
    static const $DESCRIPTOR(m_one, " font name is drawn with another font (FontAliases): \"");
    static const $DESCRIPTOR(m_many, " font names are drawn with other fonts (FontAliases): \"");
    static const $DESCRIPTOR(m_none, "fonts: FontAliases names no font to draw with another");
    static const $DESCRIPTOR(k_with, "\" with \"");
    static const $DESCRIPTOR(k_next, "\", \"");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(m_out, " of its entries left out: an entry is From=To, both names text of at most ");
    static const $DESCRIPTOR(m_out_mid, " bytes, and the first ");
    static const $DESCRIPTOR(m_out_end, " count");
    static const $DESCRIPTOR(k_semi, "; ");
    $DESCRIPTOR_D(pairs);
    struct dsc$descriptor from, to;
    const char *text = c->font_aliases.dsc$a_pointer;
    size_t len = c->font_aliases.dsc$w_length, i;
    unsigned taken = 0, written = 0;
    int pos = 0, some = 0;
    str$free1_dx(report);
    if (!len) return;
    /* the pairs as a profile gets them (lo_profile_write) */
    while (font_pair_next(&c->font_aliases, &pos, &taken, &from, &to)) {
        if (taken > 1) str$append(&pairs, &k_next);
        str$concat(&pairs, &pairs, &from, &k_with, &to, DSC_END);
    }
    /* and what the administrator wrote: an entry ends at a semicolon, and
     * one of blanks alone is none */
    for (i = 0; i <= len; i++) {
        if (i < len && text[i] != ';') {
            if (text[i] != ' ' && text[i] != '\t') some = 1;
            continue;
        }
        written += some ? 1u : 0u;
        some = 0;
    }
    if (taken) {
        str$copy_dx(report, &m_lead);
        dsc_append_u64(report, taken);
        str$concat(report, report, taken == 1 ? &m_one : &m_many, &pairs, &k_quote, DSC_END);
    } else {
        str$copy_dx(report, &m_none);
    }
    if (written > taken) {
        str$append(report, &k_semi);
        dsc_append_u64(report, written - taken);
        str$append(report, &m_out);
        dsc_append_u64(report, FONT_PAIR_NAME_MAX);
        str$append(report, &m_out_mid);
        dsc_append_u64(report, FONT_PAIRS_MAX);
        str$append(report, &m_out_end);
    }
    str$free1_dx(&pairs);
}

/* ---- which fonts a worker has ----------------------------------------------
 * "Is the font there?" has had three answers on the first server - yes in
 * the administrator's session, yes says the administrator for Windows as
 * a whole, no in the worker - and only the third counts. So the self-test
 * asks: the worker that converts its first document is told to write
 * down which fonts there are in it (a file <profile>.want says so;
 * lokworker.c, "which fonts there are in this worker"). It answers with
 * two lists, a name per line:
 *
 *   <profile>.fontlist   the fonts LibreOffice has, by the names a
 *                        document asks for them;
 *   <profile>.gdilist    on Windows, the font families Windows offers
 *                        the worker's process, asked without LibreOffice.
 *
 * Both go to <data>/logs/fonts.txt, where an administrator can look a
 * name up, and the log says how many there are. A font in the second
 * list and not in the first is one LibreOffice leaves out; a font in
 * neither is one Windows does not give the worker, whatever it shows in
 * the session of the administrator.
 *
 * The names are text from the sandbox like the rest: of each list at
 * most FONTLIST_MAX bytes are read, from a plain file, every name is
 * cleaned as a log line is before it goes into the file, and a list
 * ends in the file where FONTLIST_TEXT_MAX bytes of it are full - the
 * two of them and their headings are one class D string.                  */
#define FONTLIST_MAX 32000u
#define FONTLIST_TEXT_MAX 30000u
#define FONTLIST_NAME_MAX 200u
static const $DESCRIPTOR(k_note_want, ".want");
static const $DESCRIPTOR(k_note_list, ".fontlist");
static const $DESCRIPTOR(k_note_gdi, ".gdilist");

typedef struct fontlists {
    struct dsc$descriptor lo;       /* class D: what LibreOffice has, a line per name */
    struct dsc$descriptor os;       /* class D: what Windows offers the process       */
    unsigned lo_n, os_n;            /* names in each                                  */
} fontlists;

static void fontlist_want(const struct dsc$descriptor *prof)
{
    static const $DESCRIPTOR(k_yes, "fonts\n");
    $DESCRIPTOR_D(path);
    if ($VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_note_want, DSC_END)))
        plat_write_file(&path, k_yes.dsc$a_pointer, k_yes.dsc$w_length);
    str$free1_dx(&path);
}

/* one list the worker wrote, <prof><suffix>, as lines of fonts.txt in out
 * (class D); the number of names, 0 if there is no such list */
static unsigned fontlist_read(const struct dsc$descriptor *prof, const struct dsc$descriptor *suffix,
                              struct dsc$descriptor *out)
{
    static const $DESCRIPTOR(k_eol, "\r\n");
    /* 32 KB: from the runtime's zone, not the stack - the buffer was a
     * local array and made this the largest stack frame of the service
     * (found with -Wframe-larger-than while checking memory use for
     * 0.30.550). A thread's stack is not where a buffer of that size
     * belongs: its end is a guard page, not a status. */
    unsigned char *b = (unsigned char *) zalloc(0, FONTLIST_MAX);
    $DESCRIPTOR_D(path);
    int64_t size;
    size_t n, i, from;
    unsigned names = 0;
    str$free1_dx(out);
    if (!b) return 0;
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, prof, suffix, DSC_END))) { zfree(0, b); return 0; }
    size = plat_file_size(&path);
    n = size <= 0 ? 0 : size > (int64_t) FONTLIST_MAX ? FONTLIST_MAX : (size_t) size;
    if (n && plat_read_head(&path, b, n)) {
        for (i = 0, from = 0; i <= n; i++) {
            struct dsc$descriptor name;
            $DESCRIPTOR_D(clean);
            int full = 0;
            if (i < n && b[i] != '\n') continue;
            /* a name the limit has cut in two is not one */
            if (i > from && !(i == n && size > (int64_t) FONTLIST_MAX) &&
                $VMS_STATUS_SUCCESS(dsc_view(&name, b + from, i - from)) &&
                $VMS_STATUS_SUCCESS(log_clean(&clean, &name, FONTLIST_NAME_MAX))) {
                if ((size_t) out->dsc$w_length + clean.dsc$w_length + k_eol.dsc$w_length > FONTLIST_TEXT_MAX) full = 1;
                else if ($VMS_STATUS_SUCCESS(str$concat(out, out, &clean, &k_eol, DSC_END))) names++;
            }
            str$free1_dx(&clean);
            if (full) break;
            from = i + 1;
        }
    }
    plat_remove_tree(&path);
    str$free1_dx(&path);
    zfree(0, b);
    return names;
}

/* fonts.txt from what the first worker of a self-test answered, and the
 * line for the log about it (class D; empty if there was no answer) */
static void fontlist_keep(const config *c, const fontlists *l, struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_logs, "logs");
    static const $DESCRIPTOR(k_file, "fonts.txt");
    static const $DESCRIPTOR(k_eol, "\r\n");
    static const $DESCRIPTOR(k_head, WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL
                                     ": the fonts in a worker of this server, as its last self-test found them\r\n\r\n");
    static const $DESCRIPTOR(k_lo, "LibreOffice has these ");
    static const $DESCRIPTOR(k_lo_end, ", by the names documents ask for them:\r\n");
    static const $DESCRIPTOR(k_lo_none, "LibreOffice did not say which fonts it has.\r\n");
    static const $DESCRIPTOR(k_os, "Windows offers the worker's process these ");
    static const $DESCRIPTOR(k_os_end, " font families:\r\n");
    static const $DESCRIPTOR(m_lead, "fonts: LibreOffice has ");
    static const $DESCRIPTOR(m_lo_end, " fonts in a worker");
    static const $DESCRIPTOR(m_os, ", and Windows offers the worker ");
    static const $DESCRIPTOR(m_os_end, " font families");
    static const $DESCRIPTOR(m_path, "; their names are in ");
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(text);
    int ok;
    str$free1_dx(line);
    if (!l->lo_n && !l->os_n) return;
    ok = $VMS_STATUS_SUCCESS(str$concat(&dir, &c->data_dir, &k_path_sep, &k_logs, DSC_END)) && plat_mkdir(&dir) &&
         $VMS_STATUS_SUCCESS(str$concat(&path, &dir, &k_path_sep, &k_file, DSC_END)) &&
         $VMS_STATUS_SUCCESS(str$copy_dx(&text, &k_head));
    if (ok && l->lo_n) {
        ok = $VMS_STATUS_SUCCESS(str$append(&text, &k_lo));
        dsc_append_u64(&text, l->lo_n);
        ok = ok && $VMS_STATUS_SUCCESS(str$concat(&text, &text, &k_lo_end, &l->lo, DSC_END));
    } else if (ok) {
        ok = $VMS_STATUS_SUCCESS(str$append(&text, &k_lo_none));
    }
    if (ok && l->os_n) {
        ok = $VMS_STATUS_SUCCESS(str$concat(&text, &text, &k_eol, &k_os, DSC_END));
        dsc_append_u64(&text, l->os_n);
        ok = ok && $VMS_STATUS_SUCCESS(str$concat(&text, &text, &k_os_end, &l->os, DSC_END));
    }
    if (ok) {
        /* plat_write_file never writes into a file that exists */
        plat_remove_tree(&path);
        if (plat_write_file(&path, text.dsc$a_pointer, text.dsc$w_length)) {
            str$copy_dx(line, &m_lead);
            dsc_append_u64(line, l->lo_n);
            str$append(line, &m_lo_end);
            if (l->os_n) {
                str$append(line, &m_os);
                dsc_append_u64(line, l->os_n);
                str$append(line, &m_os_end);
            }
            str$concat(line, line, &m_path, &path, DSC_END);
        }
    }
    str$free1_dx(&dir);
    str$free1_dx(&path);
    str$free1_dx(&text);
}

/*
 * The documents of the self-test (app.h says why there are four), in the
 * order in which a failure narrows down the most:
 *
 *   Rich Text, through the Writer import - the path of a .docx or .odt
 *   from there on: layout, PDF export. If this one does not convert,
 *   LibreOffice does not run.
 *
 *   SYLK, through an import that is Calc's own and as simple as they
 *   come - text, numbers and one formula. What a spreadsheet needs that a
 *   text does not comes after the import: Calc's document, the
 *   calculation, pages made from a sheet for the PDF. If the text
 *   converts and this does not, it is Calc.
 *
 *   An Excel workbook, through the import for Office's formats, which
 *   reads the sheets in threads of its own and has the program's main
 *   loop run meanwhile. If the two before convert and this does not, it
 *   is that import.
 *
 *   A PowerPoint presentation, through the same import and through
 *   Impress: its document, its view, a slide drawn for the PDF.
 *
 * On the first Windows server, where every text document converted, the
 * second of these was the first that did not: Calc, not the import - and
 * what Calc did that Writer had not was to show a window while its view
 * was set up (lokworker.c, "where the calls into LibreOffice are made").
 * Impress does the like, and presentations hung there the same way.
 *
 * The first two are plain text in formats every LibreOffice has had for
 * as long as it exists. A workbook or a presentation is a ZIP archive of
 * XML parts and comes as bytes, from a header that a script makes
 * (selftest_docs.h).
 *
 * what: how the report names it. name: the file in the job directory -
 * its extension is what LibreOffice goes by.
 */
typedef struct selftest_doc {
    const struct dsc$descriptor *what;
    const struct dsc$descriptor *name;
    const struct dsc$descriptor *content;
} selftest_doc;
static const $DESCRIPTOR(st_text_what, "test document");
static const $DESCRIPTOR(st_text_name, "in.rtf");
static const $DESCRIPTOR(st_text, "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0\\fswiss Arial;}}\\f0\\fs32 Open Office Online "
                                  "Server\\par\\fs22 Self-test document. If this page arrives as a PDF, LibreOffice "
                                  "runs inside the sandbox of this server.\\par}");
static const $DESCRIPTOR(st_sheet_what, "test spreadsheet");
static const $DESCRIPTOR(st_sheet_name, "in.slk");
static const $DESCRIPTOR(st_sheet, "ID;PWXL;N;E\r\n"
                                   "C;Y1;X1;K\"Open Office Online Server\"\r\n"
                                   "C;Y2;X1;K\"Self-test spreadsheet\"\r\n"
                                   "C;Y3;X1;K40\r\n"
                                   "C;Y3;X2;K2\r\n"
                                   "C;Y3;X3;K42;ER3C1+R3C2\r\n"
                                   "E\r\n");
static const $DESCRIPTOR(st_book_what, "test Excel workbook");
static const $DESCRIPTOR(st_book_name, "in.xlsx");
/* a descriptor's length has 16 bits, and the macro would cut silently */
_Static_assert(sizeof selftest_xlsx <= 65535, "the test workbook does not fit a descriptor");
static const $DESCRIPTOR_S(st_book, selftest_xlsx, sizeof selftest_xlsx);
static const $DESCRIPTOR(st_show_what, "test PowerPoint presentation");
static const $DESCRIPTOR(st_show_name, "in.pptx");
_Static_assert(sizeof selftest_pptx <= 65535, "the test presentation does not fit a descriptor");
static const $DESCRIPTOR_S(st_show, selftest_pptx, sizeof selftest_pptx);
static const selftest_doc selftest_docs[APP_SELFTEST_DOCS] = {
    { &st_text_what, &st_text_name, &st_text },
    { &st_sheet_what, &st_sheet_name, &st_sheet },
    { &st_book_what, &st_book_name, &st_book },
    { &st_show_what, &st_show_name, &st_show },
};

/* one conversion of a built-in document under configuration c: 1 if a
 * PDF came out; otherwise why holds the reason (as the log would show it
 * for a user's document). *ms: how long the worker ran. lists: NULL, or
 * where the lists of the fonts this worker has are put (see "which fonts
 * a worker has"). */
static int selftest_run(const config *c, const selftest_doc *doc, struct dsc$descriptor *why, uint64_t *ms,
                        fontlists *lists)
{
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_out, "out.pdf");
    static const $DESCRIPTOR(m_jobdir, "cannot create a job directory under DataDir");
    static const $DESCRIPTOR(m_write, "cannot write into the job directory");
    static const $DESCRIPTOR(m_timeout, "LibreOffice did not finish in time");
    static const $DESCRIPTOR(m_nopdf, "the worker reported success, but there is no PDF");
    $DESCRIPTOR_D(jobdir);
    $DESCRIPTOR_D(in);
    $DESCRIPTOR_D(prof);
    $DESCRIPTOR_D(out);
    uint64_t t0;
    int ok = 0, rc;
    *ms = 0;
    str$free1_dx(why);
    if (!plat_mkdir_job(c, &jobdir)) {
        str$copy_dx(why, &m_jobdir);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$concat(&in, &jobdir, &k_path_sep, doc->name, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&prof, &jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&out, &jobdir, &k_path_sep, &k_out, DSC_END)) ||
        !plat_write_file(&in, doc->content->dsc$a_pointer, doc->content->dsc$w_length) ||
        !lo_profile_write(&prof, &c->font_aliases)) {
        str$copy_dx(why, &m_write);
        goto done;
    }
    /* as for a user's document: the server's own fonts */
    fonts_give(c, &prof);
    if (lists) fontlist_want(&prof);
    t0 = plat_mono_ms();
    rc = plat_run_worker(c, &prof, &in, &out, why);
    *ms = plat_mono_ms() - t0;
    if (lists) {
        lists->lo_n = fontlist_read(&prof, &k_note_list, &lists->lo);
        lists->os_n = fontlist_read(&prof, &k_note_gdi, &lists->os);
    }
    if (rc == CONV_TIMEOUT) str$copy_dx(why, &m_timeout);
    else if (rc == CONV_OK && !is_pdf(&out)) str$copy_dx(why, &m_nopdf);
    /* what the worker wrote: its reason for a failure, or where it was
     * when its time was up */
    if (rc != CONV_OK || !is_pdf(&out)) worker_says(&prof, why);
    ok = rc == CONV_OK && is_pdf(&out);
done:
    if (jobdir.dsc$w_length) plat_remove_tree(&jobdir);
    str$free1_dx(&jobdir);
    str$free1_dx(&in);
    str$free1_dx(&prof);
    str$free1_dx(&out);
    return ok;
}

/* ---- which restriction is it? --------------------------------------------
 * The three restrictions of the Windows sandbox that can be switched off
 * (src/win/sandbox.c), as the bits of a set. Their order is the order in
 * which the report names them.                                             */
#define SB_SIDS  1
#define SB_MITIG 2
#define SB_LOWIL 4
#define SB_ALL   7

/* A diagnostic try gets a shorter time limit than a conversion, and no new
 * try is started once the diagnosis has taken APP_SELFTEST_DIAG_S (app.h).
 * A try that has started runs to its own limit, so the diagnosis ends at
 * most APP_SELFTEST_TRY_S after that.                                      */
/* of a reason that is quoted once more for a single try                    */
#define SELFTEST_WHY_MAX 300u

static int sb_count(int set)
{
    return (set & 1) + ((set >> 1) & 1) + ((set >> 2) & 1);
}

/* appends the registry names of the restrictions in set, joined by " + " */
static void sb_names(struct dsc$descriptor *line, int set)
{
    static const $DESCRIPTOR(n_sids, "SandboxRestrictedSids");
    static const $DESCRIPTOR(n_mitig, "SandboxMitigations");
    static const $DESCRIPTOR(n_lowil, "SandboxLowIntegrity");
    static const $DESCRIPTOR(k_plus, " + ");
    static const struct dsc$descriptor *const names[3] = { &n_sids, &n_mitig, &n_lowil };
    int i, first = 1;
    for (i = 0; i < 3; i++) {
        if (!(set & (1 << i))) continue;
        if (!first) str$append(line, &k_plus);
        str$append(line, names[i]);
        first = 0;
    }
}

/* The built-in document once more, with exactly the restrictions in set
 * switched on: 1 if a PDF came out, otherwise why says what happened. The
 * copy of the configuration is a shallow one - its strings are the
 * originals, only read here and never freed. */
static int selftest_try(const config *c, const selftest_doc *doc, int set, struct dsc$descriptor *why)
{
    config t;
    uint64_t ms = 0;
    mem_move(&t, c, sizeof t);
    if (t.conv_timeout_s > APP_SELFTEST_TRY_S) t.conv_timeout_s = APP_SELFTEST_TRY_S;
    t.sandbox_sids = (set & SB_SIDS) != 0;
    t.sandbox_mitigations = (set & SB_MITIG) != 0;
    t.sandbox_lowil = (set & SB_LOWIL) != 0;
    return selftest_run(&t, doc, why, &ms, NULL);
}

/*
 * The verdict of the last self-test, for /hosting/heartbeats.ashx: 1 after
 * one that failed, 0 before any has finished and after one that passed.
 * Written by whoever runs the self-test (a thread of its own in the
 * service), read by request threads: one int, stored and loaded with the
 * compiler's atomic operations - no lock, so that app_selftest() goes on
 * needing nothing that app_start() sets up.
 */
static int g_selftest_failed;

/* "the test document in 5210 ms, the test spreadsheet in 4870 ms, the test
 * Excel workbook in 4630 ms and the test PowerPoint presentation in 4410
 * ms": the first n documents of the test, which converted, with their
 * times */
static void selftest_passed(struct dsc$descriptor *line, const uint64_t *ms, unsigned n)
{
    static const $DESCRIPTOR(k_the, "the ");
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_next, ", ");
    static const $DESCRIPTOR(k_and, " and ");
    unsigned i;
    for (i = 0; i < n; i++) {
        if (i) str$append(line, i + 1 == n ? &k_and : &k_next);
        str$append(line, &k_the);
        str$append(line, selftest_docs[i].what);
        line_ms(line, &k_in, ms[i]);
    }
}

/* one result of the diagnosis: "<names> - converts", "<names> - fails the
 * same way" (as the test itself did: why0) or "<names> - fails: <why>",
 * after "; " unless it is the first of its list */
static void sb_result(struct dsc$descriptor *line, int set, int ok, const struct dsc$descriptor *why,
                      const struct dsc$descriptor *why0, int first)
{
    static const $DESCRIPTOR(k_next, "; ");
    static const $DESCRIPTOR(k_ok, " - converts");
    static const $DESCRIPTOR(k_same, " - fails the same way");
    static const $DESCRIPTOR(k_fails, " - fails: ");
    if (!first) str$append(line, &k_next);
    sb_names(line, set);
    if (ok) {
        str$append(line, &k_ok);
    } else if (str$compare_eql(why, why0) == 0) {
        str$append(line, &k_same);
    } else {
        /* the full text of a failure is in the report once, at its start;
         * of the others enough to tell them apart */
        $DESCRIPTOR_D(cut);
        if ($VMS_STATUS_SUCCESS(log_clean(&cut, why, SELFTEST_WHY_MAX)))
            str$concat(line, line, &k_fails, &cut, DSC_END);
        str$free1_dx(&cut);
    }
}

/*
 * app_selftest() - see app.h. The diagnosis after a failed test:
 *
 *   1. All restrictions off. If the document still does not convert, the
 *      sandbox is not the cause, and that is all there is to find out
 *      here.
 *   2. Each restriction that is configured, alone. A restriction only
 *      takes away: what LibreOffice does not run under one, it does not
 *      run under two. So the ones that fail alone are settled, and each
 *      comes with its own reason - they differ, and the reason is what
 *      tells where a restriction bites.
 *   3. Two at a time, where all three are configured and at least two
 *      work alone: those pairs. (With two configured, the pair is the
 *      configuration, which is known to fail.)
 *
 * The report lists every try, and ends with the largest set that worked:
 * what can stay switched on until the cause is removed. An earlier
 * version switched the restrictions off one at a time and stopped at
 * "more than one is in the way" - on the first server where that
 * happened, which ones and why was the whole question.
 */
int app_selftest(const config *c, struct dsc$descriptor *report, struct dsc$descriptor *fonts)
{
    static const $DESCRIPTOR(m_ok, "self-test passed: inside the sandbox LibreOffice converted ");
    static const $DESCRIPTOR(m_untested, ". Not tested, because set to 0: ");
    static const $DESCRIPTOR(m_fail, "self-test FAILED: LibreOffice did not convert the ");
    static const $DESCRIPTOR(m_fail_after, "self-test FAILED: LibreOffice converted ");
    static const $DESCRIPTOR(m_but, ", but not the ");
    static const $DESCRIPTOR(k_colon, ": ");
    static const $DESCRIPTOR(m_with, ". It does convert it with ");
    static const $DESCRIPTOR(m_with_end, " set to 0, so that restriction is what LibreOffice does not run under on "
                                         "this server.");
    static const $DESCRIPTOR(m_base, ". It does convert it with all Sandbox... values set to 0. One restriction "
                                     "at a time: ");
    static const $DESCRIPTOR(m_pairs, " Two at a time: ");
    static const $DESCRIPTOR(m_runs, " So it runs with ");
    static const $DESCRIPTOR(m_runs_mid, " left on and ");
    static const $DESCRIPTOR(m_runs_end, " set to 0.");
    static const $DESCRIPTOR(m_runs_none, " So it runs only with all of them set to 0.");
    static const $DESCRIPTOR(m_cut, " The remaining combinations were not tried: the tries so far took too long.");
    /* what failed is in the reason above (the worker's exit code in words,
     * LibreOffice's own text); these only say where not to look */
    static const $DESCRIPTOR(m_none, ". It fails with the sandbox restrictions switched off as well, so they are "
                                     "not the cause.");
    static const $DESCRIPTOR(m_nosb, ". No sandbox restriction is switched on, so none is the cause.");
    static const $DESCRIPTOR(k_stop, ".");
    static const int pairs[3] = { SB_SIDS | SB_MITIG, SB_SIDS | SB_LOWIL, SB_MITIG | SB_LOWIL };
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(other);
    fontlists lists;
    const selftest_doc *doc = NULL;         /* the one that did not convert */
    uint64_t ms[APP_SELFTEST_DOCS], t_end;
    unsigned done;
    int on, i, ok, first, good = 0, best = 0, cut = 0;

    dsc_init(&lists.lo);
    dsc_init(&lists.os);
    lists.lo_n = lists.os_n = 0;
    on = (c->sandbox_sids ? SB_SIDS : 0) | (c->sandbox_mitigations ? SB_MITIG : 0) |
         (c->sandbox_lowil ? SB_LOWIL : 0);
    for (done = 0; done < APP_SELFTEST_DOCS; done++) {
        /* the worker of the first document also says which fonts it has */
        if (!selftest_run(c, &selftest_docs[done], &why, &ms[done], done ? NULL : &lists)) {
            doc = &selftest_docs[done];
            break;
        }
    }
    /* the fonts: there whether or not the rest passes */
    fontlist_keep(c, &lists, fonts);
    str$free1_dx(&lists.lo);
    str$free1_dx(&lists.os);
    if (!doc) {
        str$copy_dx(report, &m_ok);
        selftest_passed(report, ms, APP_SELFTEST_DOCS);
        /* "passed" is a statement about the restrictions that are on. A
         * server that got by with some of them switched off must not read
         * it as one about those. */
        if (on != SB_ALL) {
            str$append(report, &m_untested);
            sb_names(report, SB_ALL & ~on);
            str$append(report, &k_stop);
        }
        str$free1_dx(&why);
        __atomic_store_n(&g_selftest_failed, 0, __ATOMIC_RELAXED);
        return 1;
    }
    /* A test the stop of the service has ended says nothing about the
     * server (below): the verdict stays what it was. */
    if (!plat_stopping()) __atomic_store_n(&g_selftest_failed, 1, __ATOMIC_RELAXED);
    /* which document, and that the ones before it converted: "the text
     * converts, the spreadsheet does not" is half the diagnosis */
    if (done) {
        str$copy_dx(report, &m_fail_after);
        selftest_passed(report, ms, done);
        str$concat(report, report, &m_but, doc->what, &k_colon, &why, DSC_END);
    } else {
        str$concat(report, &m_fail, doc->what, &k_colon, &why, DSC_END);
    }
    /* A service that is stopping has ended the conversion itself: there
     * is nothing to find out, and no reason to start LibreOffice again.
     * The same after every try below - a try the stop has ended is not a
     * finding, and the caller reports nothing while the service stops. */
    if (plat_stopping()) goto out;
    if (!on) {
        str$append(report, &m_nosb);
        goto out;
    }
    t_end = plat_mono_ms() + APP_SELFTEST_DIAG_S * 1000u;
    ok = selftest_try(c, doc, 0, &other);
    if (plat_stopping()) goto out;
    if (!ok) {
        str$append(report, &m_none);
        goto out;
    }
    if (sb_count(on) == 1) {
        /* one restriction, and without it the document converts */
        str$append(report, &m_with);
        sb_names(report, on);
        str$append(report, &m_with_end);
        goto out;
    }
    str$append(report, &m_base);
    for (i = 0, first = 1; i < 3 && !cut; i++) {
        int one = 1 << i;
        if (!(on & one)) continue;
        if (plat_mono_ms() > t_end) {
            cut = 1;
            break;
        }
        ok = selftest_try(c, doc, one, &other);
        if (plat_stopping()) goto out;
        sb_result(report, one, ok, &other, &why, first);
        first = 0;
        if (ok) {
            good |= one;
            if (!best) best = one;
        }
    }
    str$append(report, &k_stop);
    if (!cut && on == SB_ALL && sb_count(good) >= 2) {
        for (i = 0, first = 1; i < 3 && !cut; i++) {
            if ((pairs[i] & good) != pairs[i]) continue;
            if (plat_mono_ms() > t_end) {
                cut = 1;
                break;
            }
            ok = selftest_try(c, doc, pairs[i], &other);
            if (plat_stopping()) goto out;
            /* the heading with the first result: none, if time ran out
             * before the first pair */
            if (first) str$append(report, &m_pairs);
            sb_result(report, pairs[i], ok, &other, &why, first);
            first = 0;
            if (ok && sb_count(best) < 2) best = pairs[i];
        }
        if (!first) str$append(report, &k_stop);
    }
    if (cut) str$append(report, &m_cut);
    if (best) {
        str$append(report, &m_runs);
        sb_names(report, best);
        str$append(report, &m_runs_mid);
        sb_names(report, on & ~best);
        str$append(report, &m_runs_end);
    } else if (!cut) {
        str$append(report, &m_runs_none);
    }
out:
    str$free1_dx(&why);
    str$free1_dx(&other);
    return 0;
}

/* fetch the document and convert it; called with s->work held */
static void convert(rq *r, session *s)
{
    static const $DESCRIPTOR(m_prepare, "The document could not be prepared.");
    static const $DESCRIPTOR(l_jobdir, "cannot create job directory");
    static const $DESCRIPTOR(m_notpdf, "The file is not a PDF document.");
    static const $DESCRIPTOR(l_magic, "content does not match the file extension");
    static const $DESCRIPTOR(m_magic, "The file content does not match its type.");
    static const $DESCRIPTOR(l_profile, "cannot write LibreOffice profile");
    static const $DESCRIPTOR(l_timeout, "conversion timed out");
    static const $DESCRIPTOR(m_timeout, "The document took too long to prepare.");
    static const $DESCRIPTOR(l_failed, "conversion failed");
    static const $DESCRIPTOR(m_failed, "The document could not be displayed. It may be damaged or protected by "
                                       "a password.");
    static const $DESCRIPTOR(l_ready, "document ready: ");
    static const $DESCRIPTOR(k_bytes, " bytes, download ");
    static const $DESCRIPTOR(k_conv, ", conversion ");
    static const $DESCRIPTOR(k_after, " after ");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(k_in, "in.");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_out, "out.pdf");
    struct dsc$descriptor *in = rq_dsc(r), *out = rq_dsc(r), *prof = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *line = rq_dsc(r);
    uint64_t t0 = plat_mono_ms(), t1;
    int64_t size;
    int rc;

    s->state = S_FAILED;
    str$copy_dx(&s->error, &m_prepare);
    /* Whatever goes wrong below is logged with this request's reference,
     * and the session keeps it: the failure page is shown for as long as
     * the session lives, also to requests that come later. */
    str$copy_dx(&s->ref, rq_ref(r));
    if (!plat_mkdir_job(g_cfg, &s->jobdir)) {
        log_ref(r, LOG_ERROR, &l_jobdir, &g_cfg->data_dir);
        return;
    }
    /* <job>/in.<ext>, <job>/profile, <job>/out.pdf */
    if (!$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_in, &s->ext, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_out, DSC_END)))
        return;
    if (!fetch(r, s, in, &s->error)) {
        /* nothing of a failed download stays on disk (removing a file
         * that was never created is harmless) */
        plat_remove_tree(in);
        return;
    }
    t1 = plat_mono_ms();
    size = plat_file_size(in);
    /* How long each part took, for the one line a successful request
     * leaves: when users say "slow", this tells the host's part (the
     * download) from LibreOffice's. The type and the size, not the name -
     * what is logged for every document should not say whose it is. */
    str$concat(line, &l_ready, &s->ext, &k_comma, DSC_END);
    dsc_append_u64(line, size > 0 ? (uint64_t) size : 0);
    line_ms(line, &k_bytes, t1 - t0);
    if (s->app == APP_PDF) {
        /* a PDF is shown as it is - but it has to be one */
        if (!is_pdf(in)) {
            str$copy_dx(&s->error, &m_notpdf);
            return;
        }
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(&s->pdf, in))) return;
        log_ref(r, LOG_INFO, line, NULL);
        str$free1_dx(&s->ref);
        s->state = S_READY;
        return;
    }
    if (!magic_ok(&s->ext, in)) {
        log_ref(r, LOG_WARN, &l_magic, &s->filename);
        str$copy_dx(&s->error, &m_magic);
        plat_remove_tree(in);
        return;
    }
    if (!lo_profile_write(prof, &g_cfg->font_aliases)) {
        log_ref(r, LOG_ERROR, &l_profile, prof);
        return;
    }
    fonts_give(g_cfg, prof);
    rc = plat_run_worker(g_cfg, prof, in, out, err);
    if (rc == CONV_FAILED) worker_says(prof, err);
    /* the original and the profile are not needed any more: the less of a
     * user's data stays on disk, the better */
    plat_remove_tree(in);
    plat_remove_tree(prof);
    if (rc != CONV_OK || !is_pdf(out)) {
        struct dsc$descriptor *detail = rq_dsc(r);
        /* a time-out names the document (which one takes so long?), a
         * failure says what the worker reported; "after ... ms" tells a
         * document LibreOffice worked on from a worker that never started */
        str$copy_dx(detail, rc == CONV_TIMEOUT ? &s->filename : err);
        line_ms(detail, &k_after, plat_mono_ms() - t1);
        /* a worker that was ended, or ended without a PDF, has not said
         * why - but it wrote down where it was (a failed one has been
         * read above, and its file is gone) */
        if (rc != CONV_FAILED) worker_says(prof, detail);
        worker_forget(prof);
        log_ref(r, LOG_WARN, rc == CONV_TIMEOUT ? &l_timeout : &l_failed, detail);
        str$copy_dx(&s->error, rc == CONV_TIMEOUT ? &m_timeout : &m_failed);
        return;
    }
    line_ms(line, &k_conv, plat_mono_ms() - t1);
    /* shown, but perhaps not as it was written: the fonts the server
     * lacks for this document are part of its line */
    worker_fonts(prof, line);
    worker_forget(prof);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&s->pdf, out))) return;
    log_ref(r, LOG_INFO, line, NULL);
    str$free1_dx(&s->ref);
    s->state = S_READY;
}

static void release_session(void *arg)
{
    sess_put((session *) arg);
}

/* Content-Disposition for "<name>.pdf": an ASCII fallback and the exact
 * UTF-8 name (RFC 6266 / RFC 8187); quotes, backslashes, control and
 * non-ASCII bytes never reach the quoted form */
static void disposition(rq *r, const session *s)
{
    static const $DESCRIPTOR(hn_disp, "Content-Disposition");
    static const $DESCRIPTOR(k_inline, "inline; filename=\"");
    static const $DESCRIPTOR(k_star, ".pdf\"; filename*=UTF-8''");
    static const $DESCRIPTOR(k_pdf, ".pdf");
    struct dsc$descriptor *v = rq_dsc(r), *fallback = rq_dsc(r);
    struct dsc$descriptor stem;
    int dot = dsc_rposition(&s->filename, '.');
    size_t i;
    unsigned int st;
    /* the stem ends before the last dot (1-based position dot, so dot - 1
     * bytes); a name that only starts with a dot keeps all of it */
    dsc_part(&stem, &s->filename, 0, dot > 1 ? (size_t) (dot - 1) : s->filename.dsc$w_length);
    /* the fallback is a copy of the stem, changed in place byte by byte */
    st = str$copy_dx(fallback, &stem);
    for (i = 0; $VMS_STATUS_SUCCESS(st) && i < fallback->dsc$w_length; i++) {
        unsigned char c = (unsigned char) fallback->dsc$a_pointer[i];
        if (c < 0x20 || c >= 0x7F || c == '"' || c == '\\' || c == '%') fallback->dsc$a_pointer[i] = '_';
    }
    if ($VMS_STATUS_SUCCESS(st)) st = str$concat(v, &k_inline, fallback, &k_star, DSC_END);
    if ($VMS_STATUS_SUCCESS(st)) st = url_enc_append(v, &stem);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(v, &k_pdf);
    if (!$VMS_STATUS_SUCCESS(st)) {
        r->oom = 1;
        return;
    }
    rq_hdr(r, &hn_disp, v);
}

static void h_document(rq *r, const struct dsc$descriptor *id)
{
    static const $DESCRIPTOR(t_ended, "Session ended");
    static const $DESCRIPTOR(m_ended, "This view has expired. Reload the page in your document library.");
    static const $DESCRIPTOR(ct_pdf, "application/pdf");
    static const $DESCRIPTOR(csp_head, "frame-ancestors 'self' ");
    static const $DESCRIPTOR(p_main, "<main><p>");
    static const $DESCRIPTOR(p_p_end, "</p>");
    static const $DESCRIPTOR(p_end, "</main>\n</body></html>\n");
    session *s = sess_get(id);
    struct dsc$descriptor *csp;
    if (!s) {
        page(r, 404, &t_ended, &m_ended);
        return;
    }
    /* Not yet prepared: this request does it, or waits for the one that
     * does (s->work) - a slow request either way, so it needs a place at
     * the gate. */
    if (!sess_settled(s)) {
        if (!gate_enter(s->anon)) {
            gate_busy_page(r, ancestors_for(s));
            sess_put(s);
            return;
        }
        plat_lock(&s->work);
        if (s->state == S_NEW) convert(r, s);
        sess_settle(s);
        plat_unlock(&s->work);
        gate_leave(s->anon);
    }
    if (s->state != S_READY) {
        r->status = 200;           /* shown inside the frame, as content */
        html_headers_anc(r, ancestors_for(s));
        page_head(&r->out, &s->error, &cls_msg, 0);
        buf_append(&r->out, &p_main);
        buf_append_esc(&r->out, &s->error);
        buf_append(&r->out, &p_p_end);
        /* the reference of the request that failed, which may have been an
         * earlier one: its log line says why */
        page_ref(&r->out, &s->ref);
        buf_append(&r->out, &p_end);
        sess_put(s);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_pdf);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&r->file, &s->pdf))) r->oom = 1;
    {
        int64_t sz = plat_file_size(&s->pdf);
        r->file_size = sz > 0 ? (uint64_t) sz : 0;
    }
    disposition(r, s);
    /* only frame-ancestors: a default-src policy on the PDF response can
     * stop the browser's PDF viewer from working */
    csp = rq_dsc(r);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, ancestors_for(s), DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    /* keep the session (and its file) until the platform has sent it */
    r->done = release_session;
    r->done_arg = s;
}

/* ======================================================================== */
/* editing & co-authoring: one shared document per WOPISrc holds a single
 * long-lived worker (wframe.h) and a single host lock (wopi.h); each user's
 * session attaches to it with its own LibreOfficeKit view, so several
 * people edit one document at once. Per-document worker access is
 * serialised by doc->mtx; the document table by g_docs_mtx.
 *
 * First cut: a change by one user is propagated to the others by a change
 * generation the clients poll (/events) and then repaint the visible area;
 * there is no per-view cursor overlay yet, and opening a new document holds
 * g_docs_mtx across the host lock and fetch (opens are serialised server
 * wide). The lock is taken with the first editor's token and released with
 * the last editor's; each PutFile and RefreshLock uses the acting user's.  */

static const $DESCRIPTOR(ct_json, "application/json; charset=utf-8");
static const $DESCRIPTOR(ct_octet, "application/octet-stream");
static const $DESCRIPTOR(l_worker, "edit worker");
static const $DESCRIPTOR(l_lock, "WOPI lock");
static const $DESCRIPTOR(l_open, "edit open failed");
/* the same for a reading view, whose page then turns into the PDF view
 * (editor.js) */
static const $DESCRIPTOR(l_read_open, "reading view not opened, the PDF view is shown");

#define MAX_DOCS 256
#define EDIT_MAX (64u * 1024u * 1024u)

typedef struct editdoc {
    int        used;                 /* slot in use                         */
    int        ready;                /* worker started and document loaded  */
    int        refs;                 /* sessions attached                   */
    int        busy;                 /* requests using the slot right now   */
    struct dsc$descriptor key;       /* WOPISrc (the session's src), the id;
                                        a reading view's: doc_key           */
    int        reading;              /* a text shown in the reading view:
                                        no lock, no save, no input (doc_key) */
    int        slides;               /* a reading view's document is a
                                        presentation (session.h)            */
    int        book;                 /* ... a workbook (session.h)          */
    long       view0;                /* the view of a presentation's readers,
                                        one for all of them (doc_attach)    */
    unsigned   parts;                /* a presentation's slides             */
    struct dsc$descriptor lock;      /* shared host lock id                 */
    struct dsc$descriptor ext;       /* file extension (save format)        */
    struct dsc$descriptor jobdir;    /* <data>/jobs/<rand>                  */
    struct dsc$descriptor savefile;  /* <jobdir>/out.<ext>                  */
    edit_worker *worker;
    clock_hold *clock;               /* the cluster lock (server farm)      */
    int        doc_w, doc_h;         /* document size (twips)               */
    unsigned   kind;                 /* WF_KIND_*: what LibreOffice found, which
                                        is what the extension promised
                                        (doc_start); it decides which keys,
                                        commands and values are passed on   */
    struct dsc$descriptor sheet;     /* a workbook's one sheet's name       */
    uint64_t   gen;                  /* bumped on every change (co-authoring)*/
    struct dsc$descriptor version;   /* the host's version of the file this
                                        document was loaded from or last
                                        saved as; "" if it is not known     */
    uint64_t   refresh_due_ms;       /* plat_mono_ms at which the host lock
                                        is renewed next (doc_keepalive)     */
    int        dirty;                /* changed since the last save that
                                        reached the host                    */
    uint64_t   autosave_due_ms;      /* plat_mono_ms at which a changed
                                        document is saved next without
                                        being asked (doc_autosave)          */
    int        saves_unsaid;         /* the worker saves directly: said once
                                        per document (doc_save)             */
    int        areas_unsaid;         /* LibreOffice once reported no area
                                        after a change: said in the log once
                                        per document (edit_sync)            */
    int        host_lost;            /* the session ended because the host
                                        no longer has the document for us:
                                        somebody else holds its lock, or it
                                        changed while we did not            */
    uint64_t   saved_ms;             /* plat_mono_ms of the last successful
                                        save; 0: never saved                */
    int        dead;                 /* the worker failed and was killed     */
    int        retired;              /* no longer offered to new editors (it
                                        failed or is closing); the slot lives
                                        on until refs and busy are both 0  */
    int        releasing;            /* its host and cluster locks are being
                                        released right now (no lock held)  */
    plat_mutex mtx;                  /* serialises worker access + fields   */
} editdoc;

static editdoc    g_docs[MAX_DOCS];
static plat_mutex g_docs_mtx;
static int        g_docs_ready;

static void docs_init(void)
{
    if (g_docs_ready) return;
    plat_mutex_init(&g_docs_mtx);
    g_docs_ready = 1;
}

/* How long to wait for one reply of the worker. Interactive requests (tile,
 * input, view, poll) get the configured EditTimeoutSec - generous by default
 * (60 s), because a timeout ends the session for every editor of the
 * document: it exists to catch a hung LibreOffice, not a slow one. Loading
 * may take three times as long. A save gets a fixed 300 s, which is more
 * than the worker's own bound on a save (two waits of at most 120 s each,
 * see lokworker.c WF_SAVE), so the worker reports a failed save itself
 * before the service would give up on it. */
enum { RPC_INTERACTIVE, RPC_LOAD, RPC_SAVE };
static unsigned rpc_timeout_ms(int kind)
{
    unsigned s = g_cfg->edit_timeout_s ? g_cfg->edit_timeout_s : 60;
    if (s > 3600) s = 3600;                       /* keeps the products in range */
    if (kind == RPC_SAVE) return 300u * 1000u;
    return (kind == RPC_LOAD ? 3u : 1u) * s * 1000u;
}

/* one request/response with a document's worker; doc->mtx is held (or, at
 * the first open, the document is not yet visible to anyone else). body is
 * emptied then filled with the reply payload (no type byte). 0 on failure.
 * When the worker fails - it exited (a crash closes its pipe) or did not
 * answer in time (a hang) - it is killed here at once and the document marked
 * dead, so every later call fails immediately instead of waiting out the same
 * deadline again. The caller then calls doc_fail() after releasing doc->mtx
 * (lock order: g_docs_mtx before doc->mtx), which retires the document. */
static int worker_call(editdoc *d, unsigned int zone, unsigned char type, const void *pl, size_t n,
                       unsigned char *rtype, buf *body, int kind, struct dsc$descriptor *err)
{
    buf_init(body, zone, EDIT_MAX);
    if (!d->worker || d->dead) return 0;
    if (plat_edit_send(d->worker, type, pl, n, err) &&
        plat_edit_recv(d->worker, rtype, body, EDIT_MAX, rpc_timeout_ms(kind), err))
        return 1;
    plat_edit_stop(d->worker);
    d->worker = NULL;
    {
        /* a worker that ended by itself (LibreOffice could not start or
         * could not load the document) has written why - after the stop,
         * when it has certainly exited. A worker that was killed for not
         * answering has written nothing. */
        static const $DESCRIPTOR(k_profile, "profile");
        $DESCRIPTOR_D(prof);
        if (d->jobdir.dsc$w_length &&
            $VMS_STATUS_SUCCESS(str$concat(&prof, &d->jobdir, &k_path_sep, &k_profile, DSC_END)))
            worker_says(&prof, err);
        str$free1_dx(&prof);
    }
    log_detail(LOG_ERROR, &l_worker, err);
    d->dead = 1;
    d->gen++;                                   /* wakes the editors' /events polls */
    return 0;
}

static int worker_rpc(rq *r, editdoc *d, unsigned char type, const void *pl, size_t n, unsigned char *rtype,
                      buf *body, int kind)
{
    return worker_call(d, r->zone, type, pl, n, rtype, body, kind, rq_dsc(r));
}

/* a new LibreOfficeKit view in the document; returns the view id or -1 */
static long doc_new_view(rq *r, editdoc *d)
{
    /* a reading view's view underlines no misspelt word (WF_VIEW_READ) */
    static const unsigned char read_flag = WF_VIEW_READ;
    unsigned char rt = 0;
    buf body;
    wfrd rd;
    if (!worker_rpc(r, d, WF_VIEW, d->reading ? &read_flag : NULL, d->reading ? 1u : 0u, &rt, &body,
                    RPC_INTERACTIVE) || rt != WF_VIEWID)
        return -1;
    wf_read_init(&rd, body.p, body.len);
    return (long) wf_get_u32(&rd);
}

/*
 * The id of the lock this server takes on a document.
 *
 * It used to be the first editor's session id. That is the one credential
 * a session has - whoever holds it gets the document's tiles, types into
 * it and saves with the user's token - and a lock id is nothing a host
 * keeps to itself: it stores it, returns it to every other WOPI client in
 * the X-WOPI-Lock header of a conflict, and may write it to its log.
 *
 * Now it is "oos-" and the HMAC-SHA-256 of the document's WOPISrc under
 * a key of this server (lock.key in the data directory, 32 random bytes
 * made at the first start). That gives it three properties:
 *
 *   it is no credential    it opens nothing on this server, and the key
 *                          never leaves it
 *   it is the same after   a server that was stopped or failed locks a
 *   a restart              document it had open with the id the lock
 *                          already has, which a host treats as renewing
 *                          it - the document opens at once instead of
 *                          being "edited by someone else" until the old
 *                          lock expires half an hour later
 *   it is this server's    another server - one of the same farm, or one
 *   alone                  that knows nothing of this one - has another
 *                          key and so another id for the same document:
 *                          the host tells it that the document is taken.
 *                          Two servers that computed the same id would
 *                          each renew the other's lock, both edit, and
 *                          the later save would silently replace the
 *                          earlier. That is why the key is not shared in
 *                          a farm, and why the id is not a plain hash.
 */
static unsigned char g_lock_key[32];
static int           g_lock_key_ok;

/* at start, single-threaded: the key from the data directory, or a new one */
static void lock_key_load(const config *c)
{
    static const $DESCRIPTOR(k_name, "lock.key");
    static const $DESCRIPTOR(m_new, "lock.key could not be written: lock ids will not survive a restart of this "
                                    "server (documents open at a restart stay locked on their host for up to 30 "
                                    "minutes)");
    static const $DESCRIPTOR(m_none, "no random numbers for the lock key: editing is not possible");
    $DESCRIPTOR_D(path);
    g_lock_key_ok = 0;
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, &c->data_dir, &k_path_sep, &k_name, DSC_END))) return;
    if (plat_file_size(&path) == (int64_t) sizeof g_lock_key && plat_read_head(&path, g_lock_key, sizeof g_lock_key)) {
        g_lock_key_ok = 1;
    } else if (plat_random(g_lock_key, sizeof g_lock_key)) {
        /* a missing file, or one of another size - not a key this server
         * wrote. Without the file the key lives as long as this process. */
        g_lock_key_ok = 1;
        if (!plat_write_file(&path, g_lock_key, sizeof g_lock_key)) plat_log(LOG_WARN, &m_new);
    } else {
        plat_log(LOG_ERROR, &m_none);
    }
    str$free1_dx(&path);
}

static int lock_id(struct dsc$descriptor *out, const struct dsc$descriptor *wopisrc)
{
    static const $DESCRIPTOR(k_head, "oos-");
    unsigned char mac[32];
    if (!g_lock_key_ok ||
        !plat_hmac_sha256(g_lock_key, sizeof g_lock_key, wopisrc->dsc$a_pointer, wopisrc->dsc$w_length, mac))
        return 0;
    return $VMS_STATUS_SUCCESS(str$copy_dx(out, &k_head)) && $VMS_STATUS_SUCCESS(b64_append(out, mac, sizeof mac, 1));
}

/* start a document: take the host lock (not for a reading view), fetch and
 * load it, first view. Runs with d->mtx held and without the table lock
 * (doc_attach): the slot is claimed, and nobody but a second editor of this
 * document waits. s is the first editor; its token takes the lock.
 * s->edit_error is set on failure. */
/* Why a document could not be opened for editing, for the page: it knows a
 * sentence for each (editor.js), and used to show the same one for all. */
/* OPEN_SHEETS: a workbook of more sheets than are edited (WF_PARTS_MAX,
 * wframe.h); OPEN_KIND: LibreOffice found something other than what the
 * extension promised - a text named .xlsx; OPEN_DRAW: the LibreOffice of
 * the server does not draw workbooks (lokworker.c, sheet_drawn) */
enum { OPEN_FAILED, OPEN_AGAIN, OPEN_LOCKED, OPEN_LOCKED_HERE, OPEN_REFUSED, OPEN_FULL, OPEN_FARM, OPEN_SHEETS,
       OPEN_KIND, OPEN_DRAW };

static int doc_start(rq *r, editdoc *d, session *s, int *why)
{
    static const $DESCRIPTOR(k_in, "in.");
    static const $DESCRIPTOR(k_out, "out.");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(m_locked, "The document is being edited by someone else.");
    static const $DESCRIPTOR(m_lockfail, "The document library refused the edit lock.");
    static const $DESCRIPTOR(m_prepare_edit, "The document could not be opened for editing.");
    static const $DESCRIPTOR(m_prepare_read, "The document could not be opened for reading.");
    static const $DESCRIPTOR(m_magic, "the file's content does not match its extension");
    struct dsc$descriptor *in = rq_dsc(r), *prof = rq_dsc(r), *err = rq_dsc(r), *cur = rq_dsc(r);
    struct dsc$descriptor *lockid = rq_dsc(r);
    /* the words for a failure in the log: an editor's page has its own
     * sentence for each (editor.js, WHY_NOT), a reading view's page says
     * nothing and turns into the PDF view */
    const struct dsc$descriptor *m_prep = d->reading ? &m_prepare_read : &m_prepare_edit;
    url_t src;
    wopi_trace tr;
    unsigned char rt = 0;
    buf body;
    int st = 0, ok = 0;

    url_init(&src);
    wopi_trace_init(&tr);
    if (!url_parse(&src, &s->src, err)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
    /* A reading view takes no lock: it changes nothing, and what it shows
     * is the file as GetFile gives it - the version CheckFileInfo named
     * (doc_key). Somebody who edits the document meanwhile is not kept
     * from it; whoever reads it sees the version they opened. */
    if (d->reading) goto locked;
    /* the lock id: this server's own for this document (lock_id) */
    if (!lock_id(lockid, &s->src)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
    str$copy_dx(&tr.corr, rq_ref(r));
    if (!wopi_lock(g_cfg, &src, &s->token, lockid, r->zone, &tr, &st, cur, err) || (st != 200 && st != 409)) {
        /* no answer, or one that is neither "locked" nor "someone else has
         * it": the status and the host's reason belong in the log - a lock
         * the library refuses used to leave no trace here at all */
        log_wopi(LOG_WARN, &l_lock, err, st, &src, &tr);
        str$copy_dx(&s->edit_error, &m_lockfail);
        *why = OPEN_REFUSED;
        goto out;
    }
    if (st == 409) {
        /* Somebody has the document. If the lock on it has the form of
         * this product's lock ids, it is being edited in the browser -
         * through another address of the library (a document is known
         * here by its WOPISrc, and the same file under two addresses is
         * two documents), or on another server. The page says so.
         *
         * That is all that is done with it. To join that session - the
         * lock would tell which - looks like the obvious thing and is not
         * safe: a lock id is nothing a host keeps from those who may only
         * read a document, and whoever knows it can put it on a file of
         * his own and open that one here. He would be let into the
         * editing of the other document without the right to change it. */
        static const $DESCRIPTOR(k_ours, "oos-");
        struct dsc$descriptor head;
        dsc_part(&head, cur, 0, k_ours.dsc$w_length);
        *why = head.dsc$w_length == k_ours.dsc$w_length && str$compare_eql(&head, &k_ours) == 0
                   ? OPEN_LOCKED_HERE : OPEN_LOCKED;
        str$copy_dx(&s->edit_error, &m_locked);
        goto out;
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&d->lock, lockid))) { r->oom = 1; goto out; }
locked:
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&d->ext, &s->ext))) { r->oom = 1; goto out; }
    if (!plat_mkdir_job(g_cfg, &d->jobdir) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &d->jobdir, &k_path_sep, &k_in, &d->ext, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(prof, &d->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&d->savefile, &d->jobdir, &k_path_sep, &k_out, &d->ext, DSC_END))) {
        str$copy_dx(&s->edit_error, m_prep); goto out;
    }
    if (!fetch(r, s, in, &s->edit_error)) goto out;        /* fetch sets s->edit_error */
    if (!magic_ok(&d->ext, in)) {
        log_ref(r, LOG_WARN, d->reading ? &l_read_open : &l_open, &m_magic);
        str$copy_dx(&s->edit_error, m_prep);
        goto out;
    }
    if (!lo_profile_write(prof, &g_cfg->font_aliases)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
    fonts_give(g_cfg, prof);
    /* A workbook is edited by the LibreOffice of WorkbookLibreOfficeProgramDir
     * where that is set: LibreOffice 25.8 and later on Windows draw no
     * workbook (lokworker.c, sheet_drawn), and an administrator may keep
     * one that does for workbooks alone - and everything else on the one
     * that is kept up to date. A kind by the extension, as for the page:
     * LibreOffice has not looked at the file yet. Presentations too, from
     * 0.30.640: how LibreOffice 25.8 and later paint a slide on Windows
     * has not been seen, and the LibreOffice that draws workbooks is
     * known to draw. And from 0.30.650 the workbooks of the reading view,
     * of every format of Excel's (.xls, .csv: no kind by the extension). */
    d->worker = plat_edit_start(g_cfg, (wf_ext_kind(&d->ext) == WF_KIND_SHEET || d->slides || d->book) &&
                                           g_cfg->lo_book_dir.dsc$w_length
                                           ? &g_cfg->lo_book_dir : &g_cfg->lo_program_dir,
                                prof, in, err);
    if (!d->worker) { log_ref(r, LOG_ERROR, &l_worker, err); str$copy_dx(&s->edit_error, m_prep); goto out; }
    if (!worker_rpc(r, d, WF_LOAD, NULL, 0, &rt, &body, RPC_LOAD) || rt != WF_LOADED) {
        str$copy_dx(&s->edit_error, m_prep); goto out;
    }
    {
        /* The size, and - from a worker of 0.30.580 on - what the
         * document is, how many parts it has and the first one's name.
         * A worker that does not say is an older one, which opened only
         * text documents: taken as a text. Then what the extension
         * promised has to be what LibreOffice found, and a workbook may
         * not have more than WF_PARTS_MAX sheets (wframe.h; up to 0.30.580
         * it had to have one). The name is the first sheet's, from a file
         * from outside: kept only if it is text that can be shown, and
         * shown escaped (h_edit_load).
         *
         * From 0.30.610 on a byte follows: whether LibreOffice draws the
         * workbook (lokworker.c, sheet_drawn). LibreOffice 25.8 and later
         * on Windows do not - every tile is black - and an editor that
         * shows black is no editor: the workbook is not edited, and the
         * log says why and what the administrator can do about it
         * (README, "Workbooks on Windows"). */
        static const $DESCRIPTOR(m_kind, "The file is not what its name says: LibreOffice found another kind of "
                                         "document in it.");
        /* The LibreOffice that drew black is named: on the first server
         * a LibreOffice 26.2 was set as WorkbookLibreOfficeProgramDir -
         * one that has the defect itself - and the message, which named
         * no directory, read as if the value had not been set at all. */
        static const $DESCRIPTOR(m_draw, "LibreOffice draws no workbook - every tile comes back black, a defect "
                                         "of LibreOffice 25.8 and later on Windows (tdf#174143). The LibreOffice "
                                         "used was the one in ");
        /* the same for a presentation (from 0.30.640): its first slide
         * is tried as a workbook is (lokworker.c, sheet_drawn), and the
         * page shows the PDF instead */
        static const $DESCRIPTOR(m_draw_slides, "LibreOffice draws no slide - the first slide came back black, "
                                                "as workbooks do with LibreOffice 25.8 and later on Windows "
                                                "(tdf#174143). The LibreOffice used was the one in ");
        static const $DESCRIPTOR(m_draw_slides_end, ". Presentations are shown by the LibreOffice of "
                                                    "WorkbookLibreOfficeProgramDir where that is set (README, "
                                                    "\"Workbooks on Windows\")");
        static const $DESCRIPTOR(m_draw_book, " (WorkbookLibreOfficeProgramDir)");
        static const $DESCRIPTOR(m_draw_main, " (LibreOfficeProgramDir; WorkbookLibreOfficeProgramDir is not set)");
        static const $DESCRIPTOR(m_draw_end, ". Workbooks are edited where WorkbookLibreOfficeProgramDir names a "
                                             "LibreOffice before 25.8 that draws them, 25.2.7 (README, \"Workbooks "
                                             "on Windows\"), and the service was restarted after it was set");
        unsigned drawn = 1;
        static const $DESCRIPTOR(m_sheets1, "The workbook has ");
        static const $DESCRIPTOR(m_sheets2, " sheets; editing in the browser is available for workbooks of up to 256 sheets.");
        wfrd rd;
        unsigned kind = WF_KIND_TEXT, parts = 1;
        struct dsc$descriptor name;
        /* a reading view shows texts, of every format of Word's that is
         * viewed (launch) - .doc and .rtf as well, which are not edited -
         * or presentations, of every format of PowerPoint's */
        int want = d->reading ? (d->slides ? WF_KIND_SLIDES : d->book ? WF_KIND_SHEET : WF_KIND_TEXT)
                              : wf_ext_kind(&d->ext);
        dsc_view(&name, NULL, 0);
        wf_read_init(&rd, body.p, body.len);
        d->doc_w = (int) wf_get_u32(&rd);
        d->doc_h = (int) wf_get_u32(&rd);
        if (wf_ok(&rd) && !wf_done(&rd)) {
            kind = wf_get_u8(&rd);
            parts = wf_get_u32(&rd);
            if (!wf_get_str(&rd, &name)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
            if (!wf_done(&rd)) drawn = wf_get_u8(&rd);
            if (!wf_done(&rd)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
        }
        if (want < 0 || kind != (unsigned) want) {
            str$copy_dx(&s->edit_error, &m_kind);
            *why = OPEN_KIND;
            goto out;
        }
        if ((kind == WF_KIND_SHEET || kind == WF_KIND_SLIDES) && !drawn) {
            int book = g_cfg->lo_book_dir.dsc$w_length != 0;
            /* a log line: STR$ statuses are not checked (see dsc.h) */
            str$concat(&s->edit_error, kind == WF_KIND_SHEET ? &m_draw : &m_draw_slides,
                       book ? &g_cfg->lo_book_dir : &g_cfg->lo_program_dir,
                       book ? &m_draw_book : &m_draw_main, kind == WF_KIND_SHEET ? &m_draw_end : &m_draw_slides_end,
                       DSC_END);
            *why = OPEN_DRAW;
            goto out;
        }
        if (kind == WF_KIND_SHEET && (parts < 1 || parts > WF_PARTS_MAX)) {
            str$copy_dx(&s->edit_error, &m_sheets1);
            dsc_append_u64(&s->edit_error, parts);
            str$append(&s->edit_error, &m_sheets2);
            *why = OPEN_SHEETS;
            goto out;
        }
        /* a presentation of no slide is nothing to show (the page would
         * show "slide 1 of 0"); one of more slides than a page has
         * buttons for is shown all the same: a slide's number is checked
         * where it is asked for (lokworker.c, WF_TILE) */
        if (kind == WF_KIND_SLIDES && parts < 1) {
            str$copy_dx(&s->edit_error, m_prep);
            goto out;
        }
        d->parts = parts;
        d->kind = kind;
        if (kind == WF_KIND_SHEET && name.dsc$w_length <= WF_PART_NAME_MAX &&
            utf8_valid((const unsigned char *) name.dsc$a_pointer, name.dsc$w_length))
            str$copy_dx(&d->sheet, &name);
    }
    /* The version the host named when this editor's frame was opened, a
     * moment before the lock was taken. Should the file have changed in
     * that moment, doc_keepalive would one day see a change that was
     * none - and end a session it could have kept; never the other way
     * round. */
    str$copy_dx(&d->version, &s->version);
    d->refresh_due_ms = plat_mono_ms() + (uint64_t) g_cfg->lock_refresh_s * 1000u;
    ok = 1;
out:
    wopi_trace_free(&tr);
    url_free(&src);
    return ok;
}

/* ---- document lifetime ---------------------------------------------------
 * A document slot is shared by its editors' sessions (refs) and pinned by
 * every request that is using it right now (busy). It is freed only when
 * both are 0, by whichever release brings them there - so a request still
 * running when its session closes (a page's close beacon races its last tile
 * requests) never finds the slot, its mutex or its worker freed under it.
 * refs, busy, retired and releasing change only under g_docs_mtx.
 *
 * What a document holds outside this process - the worker, the host lock,
 * the cluster lock, the job directory - is moved out of the slot under
 * g_docs_mtx and released after it (res_release): killing a process and a
 * WOPI Unlock round-trip must not stall every other document's open and
 * close. While that runs the slot is "releasing", and an open of the same
 * document is told to try again instead of failing on the lock that is
 * still being given back.                                                   */

typedef struct doc_res {
    edit_worker *worker;
    clock_hold  *clock;
    struct dsc$descriptor lock;      /* host lock id, empty if none          */
    struct dsc$descriptor jobdir;    /* empty if it stays with the slot      */
} doc_res;

static void res_init(doc_res *x)
{
    x->worker = NULL;
    x->clock = NULL;
    dsc_init(&x->lock);
    dsc_init(&x->jobdir);
}

/* hand a dynamic string to a new, empty owner: the pointer moves, nothing is
 * copied or freed, and the old descriptor is left empty */
static void dsc_move(struct dsc$descriptor *to, struct dsc$descriptor *from)
{
    *to = *from;
    dsc_init(from);
}

/* WOPI Unlock with the given session's token. Any editor's token will do:
 * the lock is shared by all editors of the document, and each of them was
 * allowed to write it. A failure is not retried - the lock expires on the
 * host after 30 minutes. */
static void host_unlock(session *s, const struct dsc$descriptor *lock)
{
    static const $DESCRIPTOR(l_unlock, "WOPI unlock failed");
    url_t src;
    wopi_trace tr;
    int st = 0;
    $DESCRIPTOR_D(cur);
    $DESCRIPTOR_D(err);
    url_init(&src);
    wopi_trace_init(&tr);
    /* Not every unlock belongs to a request (a session that expires gives
     * its lock back too), so the call gets a correlation id of its own. A
     * lock that could not be given back stays on the document until the
     * host lets it expire - half an hour in which nobody else can edit it.
     * That deserves a line, with the host's reason. */
    if (url_parse(&src, &s->src, &err) &&
        (!wopi_unlock(g_cfg, &src, &s->token, lock, g_zone, &tr, &st, &cur, &err) || st != 200))
        log_wopi(LOG_WARN, &l_unlock, &err, st, &src, &tr);
    wopi_trace_free(&tr);
    url_free(&src);
    str$free1_dx(&cur);
    str$free1_dx(&err);
}

/* release what was moved out of a slot, with no lock held. The worker is
 * killed and reaped first: on Windows a dying process may still hold files
 * in the job directory. The host lock goes before the cluster lock, so that
 * another server of the farm, which waits for the cluster lock, never finds
 * the host lock still taken. Without a session (nothing was locked yet) or
 * during shutdown the host unlock is skipped; the lock then expires. */
static void res_release(doc_res *x, session *s)
{
    if (x->worker) { plat_edit_stop(x->worker); x->worker = NULL; }
    if (x->lock.dsc$w_length && s && !g_shutting_down) host_unlock(s, &x->lock);
    if (x->clock) { plat_clock_release(x->clock); x->clock = NULL; }
    if (x->jobdir.dsc$w_length) plat_remove_tree(&x->jobdir);
    str$free1_dx(&x->lock);
    str$free1_dx(&x->jobdir);
}

/* drop holds on d: unref an editor's reference, unpin a request's pin. When
 * neither is left, the document is closed: retired at once (an open of the
 * same document meanwhile is asked to try again), its resources released
 * outside the table lock, then the slot is freed. Called with no lock held; s supplies
 * the token for the host unlock. */
static void doc_drop(editdoc *d, session *s, int unref, int unpin)
{
    doc_res x;
    int last;
    res_init(&x);
    plat_lock(&g_docs_mtx);
    d->refs -= unref;
    d->busy -= unpin;
    last = d->refs == 0 && d->busy == 0;
    if (last) {
        /* nobody else can reach the slot now - no session refers to it and
         * no request has it pinned - so its fields are read without d->mtx */
        d->retired = 1;
        d->releasing = 1;
        x.worker = d->worker; d->worker = NULL;
        x.clock = d->clock; d->clock = NULL;
        dsc_move(&x.lock, &d->lock);
        dsc_move(&x.jobdir, &d->jobdir);
    }
    plat_unlock(&g_docs_mtx);
    if (!last) return;
    res_release(&x, s);
    plat_lock(&g_docs_mtx);
    str$free1_dx(&d->key);
    str$free1_dx(&d->ext);
    str$free1_dx(&d->savefile);
    str$free1_dx(&d->version);
    str$free1_dx(&d->sheet);
    plat_mutex_free(&d->mtx);
    d->used = d->ready = d->dead = d->retired = d->releasing = 0;
    d->gen = 0;
    plat_unlock(&g_docs_mtx);
}

/* The worker of d failed (worker_call or the liveness check marked it dead).
 * Retire the document for every editor: no new editor is attached to it, the
 * host and cluster locks are released now - so the user can open the
 * document again at once, with a fresh worker - and every request of every
 * editor is answered "ended" (edit_ended) until they leave. The job
 * directory stays until the last editor has left (doc_drop). Called with no
 * lock held, by a request that holds a pin or a reference on d; idempotent. */
static void doc_fail(editdoc *d, session *s)
{
    doc_res x;
    int mine = 0;
    res_init(&x);
    plat_lock(&g_docs_mtx);
    plat_lock(&d->mtx);                 /* order: g_docs_mtx, then d->mtx */
    if (!d->retired) {
        mine = 1;
        d->retired = 1;
        d->releasing = 1;
        x.worker = d->worker; d->worker = NULL;   /* normally gone already */
        x.clock = d->clock; d->clock = NULL;
        dsc_move(&x.lock, &d->lock);
    }
    plat_unlock(&d->mtx);
    plat_unlock(&g_docs_mtx);
    if (!mine) return;
    res_release(&x, s);
    plat_lock(&g_docs_mtx);
    d->releasing = 0;
    plat_unlock(&g_docs_mtx);
}

/*
 * The key of the document a session attaches to (editdoc.key).
 *
 * An editor's is the WOPISrc: everybody who edits a file edits the same
 * document, under the one host lock there is for the file.
 *
 * A reading view's is the WOPISrc and the version of the file: the readers
 * of one version share one LibreOffice - each with a view of his own -
 * while somebody who opens the file after it changed is given a document
 * of the new version. The version is what CheckFileInfo named for this
 * user, and two users who were told the same version of the same file are
 * shown the same bytes. Where the host names no version, nothing says that
 * two readers see the same file: the reader has a document of his own,
 * keyed by his session's id.
 *
 *   "read " <length of the WOPISrc> " " <WOPISrc> <version>
 *   "read " <session id>
 *
 * The length makes the pair the key is made of readable again - a version
 * is text from the host, and could look like the end of an address. "read"
 * begins no WOPISrc (url_parse wants http or https), and a session id has
 * no blank where the other kind of key has one after the length: an
 * editor's document is never found for a reader, and a document of one
 * version never for a reader of none.
 */
static int doc_key(const session *s, struct dsc$descriptor *key)
{
    static const $DESCRIPTOR(k_read, "read ");
    static const $DESCRIPTOR(k_blank, " ");
    struct dsc$descriptor sid;
    $DESCRIPTOR_D(len);
    int ok;
    if (!s->reading) return $VMS_STATUS_SUCCESS(str$copy_dx(key, &s->src));
    if (!s->version.dsc$w_length) {
        dsc_view(&sid, s->id, SID_LEN);
        return $VMS_STATUS_SUCCESS(str$concat(key, &k_read, &sid, DSC_END));
    }
    ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&len, s->src.dsc$w_length)) &&
         $VMS_STATUS_SUCCESS(str$concat(key, &k_read, &len, &k_blank, &s->src, &s->version, DSC_END));
    str$free1_dx(&len);
    return ok;
}

/* attach the session to the document for its WOPISrc - a reading view to
 * the one of its version (doc_key) -, creating and starting the document if
 * it is the first editor; gives the session its own view. s->edit_error is
 * set on failure. If the open document turns out to have a dead worker, it
 * is retired and the attach is tried once more, which starts a fresh
 * worker. */
static int doc_attach(rq *r, session *s, int *why)
{
    static const $DESCRIPTOR(m_prepare_edit, "The document could not be opened for editing.");
    static const $DESCRIPTOR(m_prepare_read, "The document could not be opened for reading.");
    static const $DESCRIPTOR(m_closing, "The document is still being closed. Please try again in a moment.");
    static const $DESCRIPTOR(m_read_full, "as many documents as ReadingViewDocuments allows are open in the "
                                          "reading view already");
    static const $DESCRIPTOR(m_all_full, "all places for open documents are taken");
    const struct dsc$descriptor *m_prep = s->reading ? &m_prepare_read : &m_prepare_edit;
    struct dsc$descriptor *key = rq_dsc(r);
    int i, free_slot, closing, tries = 0, dead, wdead;
    unsigned nread;
    editdoc *d;
    long view;

    if (!doc_key(s, key)) return 0;                     /* out of memory */
again:
    free_slot = -1;
    closing = 0;
    nread = 0;
    d = NULL;
    plat_lock(&g_docs_mtx);
    if (s->edit_attached || s->edit_attaching) {
        /* attached already (load is idempotent), or a second concurrent load
         * of the same session - refused, so one session never holds two
         * references (the second would never be dropped) */
        i = s->edit_attached;
        plat_unlock(&g_docs_mtx);
        return i;
    }
    for (i = 0; i < MAX_DOCS; i++) {
        if (g_docs[i].used && str$compare_eql(&g_docs[i].key, key) == 0) {
            if (g_docs[i].releasing) closing = 1;
            else if (!g_docs[i].retired) { d = &g_docs[i]; break; }
        }
        /* the documents open in the reading view - counted to the end only
         * when none of them is this one, which is when it matters */
        if (g_docs[i].used && g_docs[i].reading && !g_docs[i].retired) nread++;
        if (!g_docs[i].used && free_slot < 0) free_slot = i;
    }
    if (!d && closing) {
        /* the previous edit session of this document is still giving its
         * locks back; a new one would fail on them. That takes a moment -
         * a reload of the page runs into it - so the page is told to ask
         * again instead of being shown a failure. */
        plat_unlock(&g_docs_mtx);
        str$copy_dx(&s->edit_error, &m_closing);
        *why = OPEN_AGAIN;
        return 0;
    }
    if (!d) {
        /* first editor: claim a slot and start the document. A reading
         * view has a share of the slots of its own (ReadingViewDocuments):
         * each of its documents is a LibreOffice that lives for as long
         * as somebody reads, and readers come by the hundred where
         * editors come by the dozen. Beyond it, the page shows the PDF;
         * the log says why, with the file's name, as information - for
         * the administrator who wonders why some views look different. */
        if (free_slot < 0 || (s->reading && nread >= g_cfg->reading_docs)) {
            plat_unlock(&g_docs_mtx);
            str$copy_dx(&s->edit_error, free_slot < 0 ? &m_busy : &m_read_full);
            *why = OPEN_FULL;
            if (s->reading) {
                $DESCRIPTOR_D(line);
                str$concat(&line, &l_read_open, &k_sep, &s->filename, &k_sep,
                           free_slot < 0 ? &m_all_full : &m_read_full, DSC_END);
                plat_log(LOG_INFO, &line);
                str$free1_dx(&line);
            }
            return 0;
        }
        d = &g_docs[free_slot];
        mem_fill(d, 0, sizeof *d);
        dsc_init(&d->key); dsc_init(&d->lock); dsc_init(&d->ext);
        dsc_init(&d->jobdir); dsc_init(&d->savefile); dsc_init(&d->version); dsc_init(&d->sheet);
        d->used = 1;
        d->refs = 1;
        d->reading = s->reading;
        d->slides = s->reading && s->slides;
        d->book = s->reading && s->book;
        d->view0 = -1;
        plat_mutex_init(&d->mtx);
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(&d->key, key))) {
            d->used = 0; plat_mutex_free(&d->mtx); plat_unlock(&g_docs_mtx); r->oom = 1; return 0;
        }
        /* The document's own lock is taken before the table's is given up,
         * and the open runs under it alone. Whoever finds the slot from
         * here on - a second editor of the same document - waits for the
         * open at d->mtx; everybody else is not held up at all.
         *
         * The whole open used to run under the table lock: cluster lock,
         * WOPI Lock, download, LibreOffice start, load. Every tile, key
         * and poll of every other document needs the table lock for a
         * moment (edit_doc_get), so all of them stood still for as long
         * as one document took to open - 2.5 s for a poll that takes a
         * millisecond, measured with a download of 3 s. */
        plat_lock(&d->mtx);
        s->edit_attaching = 1;          /* a second load of this session is refused meanwhile */
        plat_unlock(&g_docs_mtx);
        /* the cluster lock first: in a farm, a second server refuses the
         * edit here before any host round-trip. A reading view takes none:
         * every server of a farm may show a text to whoever reads it. */
        view = -1;
        {
            struct dsc$descriptor *cerr = rq_dsc(r);
            if (!d->reading) d->clock = plat_clock_acquire(g_cfg, &s->src, cerr);
            if (!d->reading && !d->clock) {
                str$copy_dx(&s->edit_error, cerr->dsc$w_length ? cerr : m_prep);
                *why = OPEN_FARM;
            } else if (!doc_start(r, d, s, why)) ;           /* doc_start set s->edit_error and *why */
            else if ((view = doc_new_view(r, d)) < 0) str$copy_dx(&s->edit_error, m_prep);
        }
        if (view >= 0) {
            if (d->slides) d->view0 = view;
            d->ready = 1;               /* under d->mtx: what a waiting second editor looks at */
        }
        plat_unlock(&d->mtx);
        plat_lock(&g_docs_mtx);         /* (never while holding d->mtx: the order is table, document) */
        s->edit_attaching = 0;
        if (view < 0) {
            /* No new editor attaches to the half-started document; one who
             * was waiting at d->mtx finds it not ready and leaves. What
             * was taken - the cluster lock, the host lock, the worker, the
             * job directory - goes back when the last of them has dropped
             * its reference (doc_drop). */
            d->retired = 1;
            plat_unlock(&g_docs_mtx);
            if (*why == OPEN_SHEETS) {
                /* not a failure of anything: a workbook that is not
                 * edited. Said, with the file's name, as information - an
                 * administrator asked why a workbook is not edited finds it
                 * by the name. */
                static const $DESCRIPTOR(l_sheets, "not edited in the browser: ");
                $DESCRIPTOR_D(line);
                str$concat(&line, &l_sheets, &s->filename, &k_sep, &s->edit_error, DSC_END);
                plat_log(LOG_INFO, &line);
                str$free1_dx(&line);
            } else {
                /* the reason, for the admin */
                log_detail(LOG_WARN, d->reading ? &l_read_open : &l_open, &s->edit_error);
            }
            doc_drop(d, s, 1, 0);
            return 0;
        }
        s->edit_doc = d;
        s->edit_view = (unsigned) view;
        s->edit_attached = 1;
        plat_unlock(&g_docs_mtx);
        return 1;
    }
    /* another editor on an already-open document: add a reference, then a
     * view (the worker call needs doc->mtx, not the table lock). If the
     * document is still being opened by its first editor, this waits for
     * that at d->mtx - as long as the open takes, which its own deadlines
     * bound - and finds it ready, or not ready: then that open failed,
     * and this one tries once for itself (as after a dead worker). */
    d->refs++;
    s->edit_attaching = 1;
    plat_unlock(&g_docs_mtx);
    plat_lock(&d->mtx);
    /* The readers of a presentation share one view. A slide is painted as
     * the part it is (lokworker.c, LO_TILE), whatever slide the view is
     * on, and nothing a reader does reaches the view: a view of their
     * own would show each of them nothing else. And there are many of
     * them - in a Skype for Business meeting everybody who attends is a
     * reader - where LibreOffice has room for 64 views of a document
     * (lokworker.c, MAX_VIEWS). */
    view = d->ready && !d->dead ? (d->slides ? d->view0 : doc_new_view(r, d)) : -1;
    wdead = d->dead;
    dead = wdead || !d->ready;
    plat_unlock(&d->mtx);
    if (view < 0) {
        if (wdead) doc_fail(d, s);         /* our reference keeps d alive */
        plat_lock(&g_docs_mtx);
        s->edit_attaching = 0;
        plat_unlock(&g_docs_mtx);
        doc_drop(d, s, 1, 0);
        if (dead && tries++ == 0) goto again;   /* once: a fresh worker */
        str$copy_dx(&s->edit_error, m_prep);
        return 0;
    }
    plat_lock(&g_docs_mtx);
    s->edit_doc = d;
    s->edit_view = (unsigned) view;
    s->edit_attached = 1;
    s->edit_attaching = 0;
    plat_unlock(&g_docs_mtx);
    return 1;
}

/* the session's document, pinned for one request (release with doc_drop(d,
 * s, 0, 1)); NULL if the session is not attached. *ended is set when the
 * document has been retired - the request is then answered edit_ended.
 *
 * full (edit_call passes it): the request is one of an open editor's, and
 * there is a limit to how many of those are in progress - for one
 * document, and in all. Every one of them waits for the document's worker
 * on a request thread of its own. A worker that hangs keeps them waiting
 * until its deadline, and a page asks for all tiles of a repaint at once:
 * twelve tile requests for one hung document used to hold every thread of
 * the server, the health check included. Beyond the limit *full is set
 * and nothing is pinned; the page asks again. */
static editdoc *edit_doc_get(session *s, int *ended, int *full)
{
    editdoc *d = NULL;
    plat_lock(&g_docs_mtx);
    if (s->edit_attached && s->edit_doc) {
        d = (editdoc *) s->edit_doc;
        if (full && ((unsigned) d->busy >= g_edit_doc_max || g_edit_busy >= g_edit_max)) {
            *full = 1;
            d = NULL;
        } else {
            d->busy++;
            if (full) g_edit_busy++;
            *ended = d->retired;
        }
    }
    plat_unlock(&g_docs_mtx);
    return d;
}

/* why a save did not reach the host, for the page */
enum { SAVE_OK, SAVE_WRITE, SAVE_CONFLICT, SAVE_SIZE, SAVE_DENIED, SAVE_HOST };
static int doc_save(editdoc *d, session *s, unsigned int zone, const struct dsc$descriptor *corr, int *why);

/*
 * An editor's page asks every 1.5 seconds what is new, a tile for every
 * part of the document it shows, and sends what is typed: with one line
 * each, an editor that is left open writes thousands of lines an hour,
 * and the log reads like a loop (it did to the first person who looked at
 * one). Those requests are counted instead (edit_routine) when they were
 * answered with 200 in less than EDIT_LOG_SLOW_MS; one that failed or was
 * slow has its line as before. When the editor leaves, one line says what
 * there was:
 *
 *   editing ended: Report.docx, 12 min: 480 polls, 96 tiles (2140 KB),
 *   57 input, 3 selections
 *
 * A reading view's line begins "reading ended:" and has no input.
 */
#define EDIT_LOG_SLOW_MS 1000u
static void edit_summary(session *s)
{
    static const $DESCRIPTOR(k_ended, "editing ended: ");
    static const $DESCRIPTOR(k_read_ended, "reading ended: ");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(k_min, " min: ");
    static const $DESCRIPTOR(k_polls, " polls, ");
    static const $DESCRIPTOR(k_tiles, " tiles (");
    static const $DESCRIPTOR(k_kb, " KB), ");
    static const $DESCRIPTOR(k_input, " input, ");
    static const $DESCRIPTOR(k_sel, " selections");
    uint64_t polls = __atomic_exchange_n(&s->n_polls, 0, __ATOMIC_RELAXED);
    uint64_t tiles = __atomic_exchange_n(&s->n_tiles, 0, __ATOMIC_RELAXED);
    uint64_t bytes = __atomic_exchange_n(&s->tile_bytes, 0, __ATOMIC_RELAXED);
    uint64_t input = __atomic_exchange_n(&s->n_input, 0, __ATOMIC_RELAXED);
    uint64_t sel = __atomic_exchange_n(&s->n_seltext, 0, __ATOMIC_RELAXED);
    $DESCRIPTOR_D(line);
    /* the second call (close, then the free hook) finds nothing counted */
    if (!(polls | tiles | input | sel)) return;
    /* a log line: STR$ statuses are not checked (see dsc.h) */
    str$concat(&line, s->reading ? &k_read_ended : &k_ended, &s->filename, &k_comma, DSC_END);
    dsc_append_u64(&line, (plat_mono_ms() - s->created) / 60000u);
    str$append(&line, &k_min);
    dsc_append_u64(&line, polls);
    str$append(&line, &k_polls);
    dsc_append_u64(&line, tiles);
    str$append(&line, &k_tiles);
    dsc_append_u64(&line, (bytes + 1023u) / 1024u);
    str$append(&line, &k_kb);
    dsc_append_u64(&line, input);
    str$append(&line, &k_input);
    dsc_append_u64(&line, sel);
    str$append(&line, &k_sel);
    plat_log(LOG_INFO, &line);
    str$free1_dx(&line);
}

/* a routine request of an editor that went well: counted (edit_summary),
 * and 1 - its line is left out of the log; 0 otherwise */
static int edit_routine(rq *r, session *s, const struct dsc$descriptor *tail)
{
    static const $DESCRIPTOR(t_events, "/events");
    static const $DESCRIPTOR(t_client, "/client");
    static const $DESCRIPTOR(t_tile, "/tile");
    static const $DESCRIPTOR(t_input, "/input");
    static const $DESCRIPTOR(t_seltext, "/seltext");
    static const $DESCRIPTOR(t_state, "/state");
    uint64_t *n;
    if (r->status != 200 || r->oom || r->out.failed || plat_mono_ms() - r->t0 >= EDIT_LOG_SLOW_MS) return 0;
    /* a spreadsheet's page asks for its headers whenever it scrolls: those
     * are counted with the polls - both are the page asking what to show.
     * So is an attendee's question which slide the presenter shows, every
     * second and a half (slides.js). */
    if (str$compare_eql(tail, &t_events) == 0 || str$compare_eql(tail, &t_client) == 0 ||
        str$compare_eql(tail, &t_state) == 0)
        n = &s->n_polls;
    else if (str$compare_eql(tail, &t_tile) == 0) n = &s->n_tiles;
    else if (str$compare_eql(tail, &t_input) == 0) n = &s->n_input;
    else if (str$compare_eql(tail, &t_seltext) == 0) n = &s->n_seltext;
    else return 0;
    __atomic_add_fetch(n, 1, __ATOMIC_RELAXED);
    if (n == &s->n_tiles) __atomic_add_fetch(&s->tile_bytes, (uint64_t) r->out.len, __ATOMIC_RELAXED);
    return 1;
}

/* detach a session: close its view, and when the last editor leaves, close
 * the document (doc_drop). This is the session free hook, and the close
 * request calls it too; the second call finds the session detached. */
static void app_edit_free(session *s)
{
    editdoc *d;
    unsigned view;
    int dead, last = 0;
    edit_summary(s);
    plat_lock(&g_docs_mtx);
    d = s->edit_attached ? (editdoc *) s->edit_doc : NULL;
    s->edit_attached = 0;              /* no new request pins it from here */
    s->edit_doc = NULL;
    view = s->edit_view;
    if (d) {
        d->busy++;                     /* pinned while the view is closed  */
        last = d->refs == 1;           /* nobody else has it open          */
    }
    plat_unlock(&g_docs_mtx);
    if (!d) return;
    plat_lock(&d->mtx);
    /* The last editor to leave takes the unsaved changes to the host:
     * after this session the worker ends, and nobody is left whose poll
     * would save them. A tab that is closed sends "close" on its way out
     * (pagehide), so closing the window saves. Not at shutdown, where
     * there is no time to wait for a save (what a stop loses is what was
     * typed since the last minute's save). */
    if (last && d->ready && !d->dead && d->dirty && d->lock.dsc$w_length && !g_shutting_down)
        (void) doc_save(d, s, g_zone, NULL, NULL);
    if (d->ready && !d->dead && !g_shutting_down && !d->slides) {
        /* close just this view (best effort; a failure here ends the
         * document like any other worker failure) - not the one view of a
         * presentation's readers, which ends with its worker. Not at shutdown: the
         * worker is killed right after anyway, and a hung one would hold up
         * the service stop for a whole deadline per document. */
        buf pl, body;
        unsigned char rt = 0;
        $DESCRIPTOR_D(e);
        buf_init(&pl, g_zone, 8);
        buf_init(&body, g_zone, 64);
        if (wf_u32(&pl, view) && !pl.failed)
            (void) worker_call(d, g_zone, WF_VCLOSE, pl.p, pl.len, &rt, &body, RPC_INTERACTIVE, &e);
        buf_free(&body);
        buf_free(&pl);
        str$free1_dx(&e);
    }
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (dead) doc_fail(d, s);
    doc_drop(d, s, 1, 1);              /* the reference and the pin */
}

/* the host's current version of the document, with this session's token;
 * "" if the host does not say */
static void host_version(session *s, const url_t *src, unsigned int zone, const struct dsc$descriptor *corr,
                         struct dsc$descriptor *out)
{
    cfi f;
    wopi_trace tr;
    int st = 0;
    $DESCRIPTOR_D(err);
    cfi_init(&f);
    wopi_trace_init(&tr);
    if (corr) str$copy_dx(&tr.corr, corr);
    str$free1_dx(out);
    if (wopi_check_file_info(g_cfg, src, &s->token, zone, &f, &tr, &st, &err) && st == 200)
        str$copy_dx(out, &f.version);
    wopi_trace_free(&tr);
    cfi_free(&f);
    str$free1_dx(&err);
}

/*
 * Saves the document to its host with this session's token: the worker
 * writes the file, the service uploads it (PutFile under the lock). d->mtx
 * is held - every editor's save writes the same file, so a second save
 * must not overwrite it while this one is being read, and the lock id must
 * not be dropped (doc_fail) halfway; every editor's input waits meanwhile.
 * corr: the reference of the request this belongs to, or NULL when there
 * is none (a session that is freed saves on its way out). 1 if the host
 * has the document; d->dirty is cleared then. Otherwise *why (if asked
 * for) says what stood in the way: the editor could not write the file,
 * the host has another lock on it, finds it too large, does not let this
 * user (any more), or did not answer.
 */
static int doc_save(editdoc *d, session *s, unsigned int zone, const struct dsc$descriptor *corr, int *why)
{
    static const $DESCRIPTOR(l_put, "PutFile failed");
    /* a save that went wrong before the host was asked: said in the log,
     * which had nothing to say about it before 0.30.510 - the page showed
     * "could not be written in its format", and that was all there was */
    static const $DESCRIPTOR(l_unsaved, "save failed: ");
    static const $DESCRIPTOR(w_refused, "LibreOffice could not write the document in its format");
    static const $DESCRIPTOR(w_silent, "LibreOffice did not say in time that it had written the document");
    static const $DESCRIPTOR(w_unasked, "the editor could not ask LibreOffice to write the document");
    static const $DESCRIPTOR(w_worker, "the editor did not answer");
    static const $DESCRIPTOR(w_unknown, "the editor could not write the document");
    static const $DESCRIPTOR(w_empty, "the editor wrote no file, or an empty one");
    unsigned char rtype = 0;
    buf pl, body;
    wfrd rd;
    int saved = 0, put = 0, answered = 0;
    unsigned reason = 0;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(cur);
    buf_init(&pl, zone, 4096);
    wf_str(&pl, &d->savefile);
    wf_str(&pl, &d->ext);
    /* what is typed while the save runs is not in it: the mark is taken
     * down first and put up again by the next change */
    d->dirty = 0;
    if (!pl.failed && worker_call(d, zone, WF_SAVE, pl.p, pl.len, &rtype, &body, RPC_SAVE, &err) &&
        rtype == WF_SAVED) {
        answered = 1;
        wf_read_init(&rd, body.p, body.len);
        saved = wf_get_u8(&rd) == 1;
        reason = wf_get_u8(&rd);            /* 0 from a worker that does not say */
        if (wf_get_u8(&rd) == 1 && !d->saves_unsaid) {
            static const $DESCRIPTOR(l_direct, "LibreOffice did not say in 10 s that a save was done; the editor "
                                               "saved again and saves without asking from now on: ");
            d->saves_unsaid = 1;
            log_ref_corr(LOG_INFO, &l_direct, &s->filename, corr);
        }
    }
    buf_free(&body);
    buf_free(&pl);
    if (!saved) {
        log_ref_corr(LOG_WARN, &l_unsaved, !answered ? &w_worker : reason == 1 ? &w_refused :
                     reason == 2 ? &w_silent : reason == 3 ? &w_unasked : &w_unknown, corr);
    } else if (plat_file_size(&d->savefile) <= 0) {
        log_ref_corr(LOG_WARN, &l_unsaved, &w_empty, corr);
    }
    if (saved) {
        url_t src;
        wopi_trace tr;
        int st = 0;
        int64_t sz = plat_file_size(&d->savefile);
        url_init(&src);
        wopi_trace_init(&tr);
        if (corr) str$copy_dx(&tr.corr, corr);
        if (sz > 0 && url_parse(&src, &s->src, &err) &&
            wopi_put_file(g_cfg, &src, &s->token, &d->lock, &d->savefile, (uint64_t) sz, zone, &tr, &st, &cur,
                          &err) &&
            st == 200)
            put = 1;
        else
            log_wopi(LOG_WARN, &l_put, &err, st, &src, &tr);
        if (why)
            *why = put ? SAVE_OK : sz <= 0 ? SAVE_WRITE /* nothing usable was written */ :
                   st == 409 ? SAVE_CONFLICT : st == 413 ? SAVE_SIZE :
                   st == 401 || st == 403 || st == 404 ? SAVE_DENIED : SAVE_HOST;
        if (put) {
            /* never 0, which means "not saved": the clock starts at 0 when
             * the system does */
            d->saved_ms = plat_mono_ms() | 1u;
            /* what the file is now, on the host: the version doc_keepalive
             * compares with, should the lock ever be lost */
            host_version(s, &src, zone, corr, &d->version);
        }
        wopi_trace_free(&tr);
        url_free(&src);
    }
    if (!put) d->dirty = 1;                      /* still not on the host */
    if (!saved && why) *why = SAVE_WRITE;
    str$free1_dx(&err);
    str$free1_dx(&cur);
    return put;
}

/*
 * A changed document is saved without being asked: a minute after its
 * first unsaved change, and then every minute while there are more - by
 * the poll of whoever has it open, with that editor's token; d->mtx is
 * held. Until this existed, everything since the last click on Save went
 * with the tab that was closed, the session that expired, the service
 * that was restarted or the worker that failed, and nothing said so.
 */
static void doc_autosave(rq *r, editdoc *d, session *s)
{
    uint64_t now = plat_mono_ms();
    if (!d->dirty || d->dead || !d->lock.dsc$w_length || now < d->autosave_due_ms) return;
    /* whatever comes of it: the next try is a full interval away */
    d->autosave_due_ms = now + (uint64_t) g_cfg->autosave_s * 1000u;
    (void) doc_save(d, s, r->zone, rq_ref(r), NULL);
}

/*
 * Keeps the host lock of an open document: called with d->mtx held from
 * the requests an open editor sends by itself - its poll, every 1.5 s -
 * and from input, with that session's token.
 *
 * A WOPI lock lasts half an hour unless it is renewed. It used to be
 * renewed only when somebody typed, and what the host answered was not
 * looked at: a document left open over lunch kept its session - the poll
 * sees to that - while its lock ran out, and from then on every save
 * failed and anybody else could lock or change the file.
 *
 * Every lock_refresh_s (ten minutes) the lock is renewed, and the answer
 * decides:
 *
 *   renewed                 nothing more to do
 *   no answer, or one that  tried again in a minute, by whichever editor
 *   says nothing about the  polls next - with another token, if this
 *   lock (401, 5xx)         one's was the trouble
 *   the file has no lock    it ran out, or was removed on the host. It is
 *                           taken again. If the file still has the
 *                           version this document was loaded from or
 *                           saved as, nothing was missed. If not, somebody
 *                           changed the file meanwhile: a save from here
 *                           would silently replace that change, so the
 *                           lock is given back and the session ends.
 *   another lock            somebody else has the document: the session
 *                           ends, and their lock is left alone.
 *
 * "Ends" is the end every editor of the document sees when the worker
 * fails (d->dead), with the host named as the reason (d->host_lost): no
 * more input, no more saves, and what was typed since the last save is
 * gone - there is nowhere it could be saved to.
 */
static void doc_keepalive(rq *r, editdoc *d, session *s)
{
    static const $DESCRIPTOR(l_refresh, "WOPI lock refresh failed");
    static const $DESCRIPTOR(l_relock, "WOPI lock");
    static const $DESCRIPTOR(m_retaken, "the host had dropped the lock of a document that is open for editing; taken "
                                        "again, the file is unchanged");
    static const $DESCRIPTOR(m_changed, "editing ended: the host had dropped the document's lock, and the file "
                                        "changed before it could be taken again (version ");
    static const $DESCRIPTOR(m_changed_to, " -> ");
    static const $DESCRIPTOR(m_changed_end, ")");
    static const $DESCRIPTOR(m_taken, "editing ended: another application holds the document's lock on the host");
    uint64_t now = plat_mono_ms();
    url_t src;
    wopi_trace tr;
    int st = 0, lost = 0;
    struct dsc$descriptor *cur = rq_dsc(r), *err = rq_dsc(r), *ver = rq_dsc(r);
    if (!d->lock.dsc$w_length || d->dead || now < d->refresh_due_ms) return;
    /* whatever happens next, not before a minute has passed */
    d->refresh_due_ms = now + 60u * 1000u;
    url_init(&src);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    if (!url_parse(&src, &s->src, err)) goto out;
    if (!wopi_refresh_lock(g_cfg, &src, &s->token, &d->lock, r->zone, &tr, &st, cur, err) || st != 409) {
        if (st == 200) d->refresh_due_ms = now + (uint64_t) g_cfg->lock_refresh_s * 1000u;
        else log_wopi(LOG_WARN, &l_refresh, err, st, &src, &tr);
        goto out;
    }
    if (str$compare_eql(cur, &d->lock) == 0) {
        /* a refusal that names our own lock says nothing we can act on */
        log_wopi(LOG_WARN, &l_refresh, err, st, &src, &tr);
        goto out;
    }
    if (cur->dsc$w_length == 0) {
        /* no lock on the file: ours again, if the host gives it */
        if (!wopi_lock(g_cfg, &src, &s->token, &d->lock, r->zone, &tr, &st, cur, err) || (st != 200 && st != 409)) {
            log_wopi(LOG_WARN, &l_relock, err, st, &src, &tr);
            goto out;                            /* tried again in a minute */
        }
        if (st == 200) {
            host_version(s, &src, r->zone, rq_ref(r), ver);
            if (d->version.dsc$w_length && str$compare_eql(ver, &d->version) == 0) {
                log_ref(r, LOG_WARN, &l_relock, &m_retaken);
                d->refresh_due_ms = now + (uint64_t) g_cfg->lock_refresh_s * 1000u;
                goto out;
            }
            {
                struct dsc$descriptor *m = rq_dsc(r);
                str$concat(m, &m_changed, &d->version, &m_changed_to, ver, &m_changed_end, DSC_END);
                log_ref(r, LOG_ERROR, &l_relock, m);
            }
            lost = 1;                            /* our lock: doc_fail gives it back */
        }
    }
    if (!lost) {
        /* somebody else's lock, now or after ours ran out: nothing of
         * ours is on the host any more, and nothing is to be unlocked */
        log_ref(r, LOG_ERROR, &l_relock, &m_taken);
        str$free1_dx(&d->lock);
    }
    d->host_lost = 1;
    d->dead = 1;
    d->gen++;
out:
    wopi_trace_free(&tr);
    url_free(&src);
}

static void edit_json(rq *r, int status, const struct dsc$descriptor *body)
{
    plain(r, status, &ct_json, body);
}

/* 410 Gone: the document's worker failed, and editing has ended for every
 * editor of it (doc_fail). "saved" is how many seconds ago this server last
 * saved the document to the host, or -1 if it has not since it was opened;
 * the editor tells the user from it which changes are lost. Called with no
 * lock held, before anything was written to the response. */
static void edit_ended(rq *r, editdoc *d)
{
    static const $DESCRIPTOR(j_a, "{\"ok\":false,\"ended\":true,\"saved\":");
    static const $DESCRIPTOR(j_never, "-1");
    static const $DESCRIPTOR(j_host, ",\"why\":\"host\"");
    static const $DESCRIPTOR(j_b, "}");
    uint64_t saved;
    int host;
    plat_lock(&d->mtx);
    saved = d->saved_ms;
    host = d->host_lost;
    plat_unlock(&d->mtx);
    r->status = 410;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_a);
    if (saved) buf_append_u64(&r->out, (plat_mono_ms() - saved) / 1000u);
    else buf_append(&r->out, &j_never);
    /* the page says something else when it was not the editor that failed */
    if (host) buf_append(&r->out, &j_host);
    buf_append(&r->out, &j_b);
}

/* after a failed worker call, with d->mtx released: if the worker died,
 * retire the document and answer "ended" (1); otherwise the caller answers
 * the failure itself (0) - the worker is alive and refused the request */
static int edit_check_dead(rq *r, session *s, editdoc *d, int dead)
{
    if (!dead) return 0;
    doc_fail(d, s);
    edit_ended(r, d);
    return 1;
}

/* POST .../load : attach (start + lock + load if first), reply {ok,w,h,view}*/
static void h_edit_load(rq *r, session *s)
{
    static const $DESCRIPTOR(j_fail, "{\"ok\":false}");
    static const $DESCRIPTOR(j_again, "{\"ok\":false,\"again\":true}");
    static const $DESCRIPTOR(j_locked, "{\"ok\":false,\"why\":\"locked\"}");
    static const $DESCRIPTOR(j_here, "{\"ok\":false,\"why\":\"here\"}");
    static const $DESCRIPTOR(j_refused, "{\"ok\":false,\"why\":\"refused\"}");
    static const $DESCRIPTOR(j_full, "{\"ok\":false,\"why\":\"full\"}");
    static const $DESCRIPTOR(j_farm, "{\"ok\":false,\"why\":\"farm\"}");
    static const $DESCRIPTOR(j_sheets, "{\"ok\":false,\"why\":\"sheets\"}");
    static const $DESCRIPTOR(j_kind, "{\"ok\":false,\"why\":\"kind\"}");
    static const $DESCRIPTOR(j_draw, "{\"ok\":false,\"why\":\"draw\"}");
    static const $DESCRIPTOR(j_a, "{\"ok\":true,\"w\":");
    static const $DESCRIPTOR(j_b, ",\"h\":");
    static const $DESCRIPTOR(j_c, ",\"view\":");
    /* a spreadsheet: so said, with its sheet's name (the page shows it as
     * its tab) - text of the document's, escaped as JSON */
    static const $DESCRIPTOR(j_sheet, ",\"kind\":\"sheet\",\"sheet\":\"");
    static const $DESCRIPTOR(j_sheet_end, "\"");
    /* a presentation: so said, with the number of its slides */
    static const $DESCRIPTOR(j_slides, ",\"kind\":\"slides\",\"parts\":");
    static const $DESCRIPTOR(j_d, "}");
    editdoc *d;
    int ended = 0, why = OPEN_FAILED, ok;
    /* One load of a session at a time. Why one failed is written into the
     * session (edit_error) by the load, without the table lock - which a
     * load cannot hold while it fetches and starts LibreOffice - and two
     * threads giving a string a new value at once is memory freed twice.
     * A page sends one load and waits for it; a second one that comes
     * all the same waits here, and finds the session attached. */
    plat_lock(&s->load);
    ok = doc_attach(r, s, &why);
    plat_unlock(&s->load);
    if (!ok) {
        edit_json(r, 200, why == OPEN_AGAIN ? &j_again : why == OPEN_LOCKED ? &j_locked :
                          why == OPEN_LOCKED_HERE ? &j_here : why == OPEN_REFUSED ? &j_refused :
                          why == OPEN_FULL ? &j_full : why == OPEN_FARM ? &j_farm :
                          why == OPEN_SHEETS ? &j_sheets : why == OPEN_KIND ? &j_kind :
                          why == OPEN_DRAW ? &j_draw : &j_fail);
        return;
    }
    d = edit_doc_get(s, &ended, NULL);
    if (!d) { edit_json(r, 200, &j_fail); return; }       /* closed meanwhile */
    if (ended) { edit_ended(r, d); doc_drop(d, s, 0, 1); return; }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_a);
    buf_append_u64(&r->out, (uint64_t) d->doc_w);      /* set before ready */
    buf_append(&r->out, &j_b);
    buf_append_u64(&r->out, (uint64_t) d->doc_h);
    buf_append(&r->out, &j_c);
    buf_append_u64(&r->out, (uint64_t) s->edit_view);
    if (d->kind == WF_KIND_SHEET) {
        struct dsc$descriptor *name = rq_dsc(r);
        json_text_append(name, &d->sheet, WF_PART_NAME_MAX);
        buf_append(&r->out, &j_sheet);
        buf_append(&r->out, name);
        buf_append(&r->out, &j_sheet_end);
    }
    if (d->kind == WF_KIND_SLIDES) {
        buf_append(&r->out, &j_slides);
        buf_append_u64(&r->out, (uint64_t) d->parts);
    }
    buf_append(&r->out, &j_d);
    doc_drop(d, s, 0, 1);
}

/* The numbers of a tile's bands as the page names them (tile.h): 16
 * hexadecimal digits for each band, one after the other. Returns how many
 * there are; anything that is not that - "0" is what a page sends that has
 * nothing of the tile - is none, and the page then gets all pixels. */
static unsigned tile_numbers(const struct dsc$descriptor *v, uint64_t *has)
{
    size_t i, n = v->dsc$w_length;
    if (n == 0 || n % 16u || n / 16u > TILE_BANDS_MAX) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) v->dsc$a_pointer[i];
        unsigned d = c >= '0' && c <= '9' ? (unsigned) (c - '0') : c >= 'a' && c <= 'f' ? (unsigned) (c - 'a') + 10u : 16u;
        if (d > 15) return 0;
        has[i / 16u] = (i % 16u ? has[i / 16u] << 4 : 0) | d;
    }
    return (unsigned) (n / 16u);
}

/* GET .../tile?part&x&y&tw&th&cw&ch[&z] : one tile for this view.
 *
 * Without z: its pixels, 4 bytes each (RGBA), as LibreOffice painted them.
 *
 * With z, which is how the editor's page asks: the tile in bands, each
 * with the number of its pixels, and the pixels - packed - of the bands
 * the page does not have (tile.h). z says which it has: the numbers of an
 * earlier answer, or 0. If it has them all, the answer is the numbers and
 * nothing else: 145 bytes for a tile of 512 rows. That is what makes a
 * typed letter cost a few kilobytes: LibreOffice reports the whole
 * document as changed after it, the page asks for every tile it shows,
 * and what comes back is the line the letter is in. */
static void h_edit_tile(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(p_part, "part");
    static const $DESCRIPTOR(p_x, "x"); static const $DESCRIPTOR(p_y, "y");
    static const $DESCRIPTOR(p_tw, "tw"); static const $DESCRIPTOR(p_th, "th");
    static const $DESCRIPTOR(p_cw, "cw"); static const $DESCRIPTOR(p_ch, "ch");
    static const $DESCRIPTOR(p_z, "z");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t part = 0, x = 0, y = 0, tw = 0, th = 0, cw = 0, ch = 0;
    uint64_t has[TILE_BANDS_MAX];
    unsigned nhas = 0;
    int packed = 0;
    unsigned char rtype = 0;
    buf pl, body;
    wfrd rd;
    uint32_t gw, gh;
    const unsigned char *px;
    int ok, dead;
    if (param_get(&r->query, &p_part, 0, v) == 1) dsc_to_u64(v, &part);
    if (param_get(&r->query, &p_x, 0, v) == 1) dsc_to_u64(v, &x);
    if (param_get(&r->query, &p_y, 0, v) == 1) dsc_to_u64(v, &y);
    if (param_get(&r->query, &p_tw, 0, v) == 1) dsc_to_u64(v, &tw);
    if (param_get(&r->query, &p_th, 0, v) == 1) dsc_to_u64(v, &th);
    if (param_get(&r->query, &p_cw, 0, v) == 1) dsc_to_u64(v, &cw);
    if (param_get(&r->query, &p_ch, 0, v) == 1) dsc_to_u64(v, &ch);
    if (param_get(&r->query, &p_z, 0, v) == 1) {
        packed = 1;
        nhas = tile_numbers(v, has);
    }
    /* what the page asks for, and nothing beyond it (wframe.h): the
     * values go to LibreOffice as they are */
    if (!wf_tile_ok(x, y, tw, th, cw, ch) || part > 0xFFFu || (uint64_t) cw * ch * 4 > EDIT_MAX) {
        page(r, 400, &t_bad_request, &m_nothing);
        return;
    }
    buf_init(&pl, r->zone, 64);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, (uint32_t) part);
    wf_i32(&pl, (int32_t) x); wf_i32(&pl, (int32_t) y);
    wf_i32(&pl, (int32_t) tw); wf_i32(&pl, (int32_t) th);
    wf_u32(&pl, (uint32_t) cw); wf_u32(&pl, (uint32_t) ch);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_TILE, pl.p, pl.len, &rtype, &body, RPC_INTERACTIVE) &&
         rtype == WF_TILEDATA;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    wf_read_init(&rd, body.p, body.len);
    gw = wf_get_u32(&rd);
    gh = wf_get_u32(&rd);
    px = wf_get_bytes(&rd, (size_t) gw * gh * 4);
    /* the worker's word for the size is checked against what was asked:
     * the page lays the pixels out by its own numbers */
    if (!px || gw != cw || gh != ch) { page(r, 500, &t_busy, &m_busy); return; }
    rq_hdr(r, &hn_cache, &hv_no_store);
    if (!packed) {
        r->status = 200;
        set_ctype(r, &ct_octet);
        buf_add(&r->out, px, (size_t) gw * gh * 4);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_octet);
    if (tile_bands(&r->out, px, (unsigned) gw, (unsigned) gh, has, nhas) < 0) r->oom = 1;
}

/* one event of an input request -> the frame for the worker (type and
 * payload). 0 if it is not something the editor page sends: only that is
 * forwarded - keys with Shift or Ctrl only where they move the cursor,
 * clicks with Shift and no other modifier, the commands of the ribbon and
 * the values it can give them, all within their bounds (wframe.h).
 * Anything else would only reach LibreOffice's own bindings - shortcuts
 * and Ctrl+click actions nobody has reviewed for a shared server.
 * *edits is set if the event can change the document (wframe.h).
 *
 * A reading view (reading) sends less, and what it sends selects text
 * and does nothing else (wframe.h, "The reading view"): the selection set
 * at a point (t=s&a=<0 start|1 end|2 reset>&b=<x>&c=<y>), the keys that
 * move the cursor with Shift, and the commands that select all, a word, a
 * sentence. No mouse, no value, no other key or command. A workbook's
 * (0.30.650) selects cells: the keys of the cursor with and without Shift
 * and Ctrl, Return and Tab, a cell or a range to go to and a sheet (the
 * two values of wf_read_arg_ok), all, a column, a row - and no selection
 * at a point, which is a text's. */
static int input_event(const struct dsc$descriptor *form, unsigned kind, int reading, unsigned view, buf *pl,
                       unsigned char *type, struct dsc$descriptor *t, struct dsc$descriptor *v, int *edits)
{
    static const $DESCRIPTOR(p_t, "t");
    static const $DESCRIPTOR(p_a, "a"); static const $DESCRIPTOR(p_b, "b"); static const $DESCRIPTOR(p_c, "c");
    static const $DESCRIPTOR(p_d, "d"); static const $DESCRIPTOR(p_e, "e"); static const $DESCRIPTOR(p_f, "f");
    static const $DESCRIPTOR(k_key, "k"); static const $DESCRIPTOR(k_mouse, "m"); static const $DESCRIPTOR(k_uno, "u");
    static const $DESCRIPTOR(k_arg, "a");
    static const $DESCRIPTOR(k_sel, "s");
    /* t and v: two strings of the request, used again for every event */
    if (param_get(form, &p_t, 1, t) != 1) return 0;
    wf_u32(pl, view);
    if (str$compare_eql(t, &k_sel) == 0) {
        uint64_t what = 0, x = 0, y = 0;
        /* setTextSelection is a text's; a spreadsheet's page sends none */
        if (kind != WF_KIND_TEXT) return 0;
        if (param_get(form, &p_a, 1, v) != 1 || !dsc_to_u64(v, &what)) return 0;
        if (param_get(form, &p_b, 1, v) != 1 || !dsc_to_u64(v, &x)) return 0;
        if (param_get(form, &p_c, 1, v) != 1 || !dsc_to_u64(v, &y)) return 0;
        if (!wf_textsel_ok(what, x, y)) return 0;
        wf_u8(pl, (unsigned) what); wf_i32(pl, (int32_t) x); wf_i32(pl, (int32_t) y);
        *type = WF_TEXTSEL;
    } else if (str$compare_eql(t, &k_key) == 0) {
        uint64_t kt = 0, cc = 0, kc = 0;
        if (param_get(form, &p_a, 1, v) == 1) dsc_to_u64(v, &kt);
        if (param_get(form, &p_b, 1, v) == 1) dsc_to_u64(v, &cc);
        if (param_get(form, &p_c, 1, v) == 1) dsc_to_u64(v, &kc);
        /* VCL key codes: the key in the low 12 bits, Shift/Ctrl/Alt/Cmd
         * as 0x1000..0x8000 above them */
        if (!wf_key_ok(kind, kt, cc, kc) || (reading && !wf_read_key_ok(kind, kt, cc, kc))) return 0;
        wf_u8(pl, (unsigned) kt); wf_i32(pl, (int32_t) cc); wf_i32(pl, (int32_t) kc);
        if (wf_key_edits(kind, cc, kc)) *edits = 1;
        *type = WF_KEY;
    } else if (str$compare_eql(t, &k_mouse) == 0) {
        uint64_t mt = 0, x = 0, y = 0, cnt = 0, btn = 0, mod = 0;
        if (reading) return 0;
        if (param_get(form, &p_a, 1, v) == 1) dsc_to_u64(v, &mt);
        if (param_get(form, &p_b, 1, v) == 1) dsc_to_u64(v, &x);
        if (param_get(form, &p_c, 1, v) == 1) dsc_to_u64(v, &y);
        if (param_get(form, &p_d, 1, v) == 1) dsc_to_u64(v, &cnt);
        if (param_get(form, &p_e, 1, v) == 1) dsc_to_u64(v, &btn);
        if (param_get(form, &p_f, 1, v) == 1) dsc_to_u64(v, &mod);
        if (!wf_mouse_ok(mt, x, y, cnt, btn, mod)) return 0;
        wf_u8(pl, (unsigned) mt); wf_i32(pl, (int32_t) x); wf_i32(pl, (int32_t) y);
        wf_i32(pl, (int32_t) cnt); wf_i32(pl, (int32_t) btn); wf_i32(pl, (int32_t) mod);
        *type = WF_MOUSE;
    } else if (str$compare_eql(t, &k_uno) == 0) {
        if (param_get(form, &p_a, 1, v) != 1 || !wf_uno_allowed(kind, v)) return 0;
        if (reading && !wf_read_uno_allowed(kind, v)) return 0;
        wf_str(pl, v);
        if (wf_uno_edits(v)) *edits = 1;
        *type = WF_UNO;
    } else if (str$compare_eql(t, &k_arg) == 0) {
        /* a command with a value - a font, a size, a colour, a style:
         * which of them, as a number, and the value as text. What
         * LibreOffice is told is made from the two by the worker
         * (wf_arg_command); here they are checked, as there. */
        uint64_t what = 0;
        if (param_get(form, &p_a, 1, v) != 1 || !dsc_to_u64(v, &what) || what > 255u) return 0;
        /* a workbook's reader goes to a cell and to a sheet, and that is
         * all (wf_read_arg_ok) */
        if (reading && !wf_read_arg_ok(kind, what)) return 0;
        if (param_get(form, &p_b, 1, v) != 1 || !wf_arg_ok(kind, what, v)) return 0;
        wf_u8(pl, (unsigned) what);
        wf_str(pl, v);
        /* every value changes the document, but where to go - a cell or
         * a sheet */
        if (what != WF_ARG_GOTO && what != WF_ARG_SHEET) *edits = 1;
        *type = WF_ARG;
    } else {
        return 0;
    }
    return !pl->failed;
}

/*
 * What an editor's page is told about its document and its view: the
 * worker's answer to WF_SYNC (wframe.h) as members of a JSON object,
 * appended to out -
 *
 *   "inval":[x,y,w,h, ...]   the areas that changed, twips
 *   "doc":[w,h]              the document's size, twips
 *   "vs":n                   the number of the view's state, and if that
 *                            is not the number the page named:
 *   "cur":[shown,x,y,w,h]    the cursor
 *   "sel":[x,y,w,h, ...]     the selection
 *   "st":{"Bold":"true",...} the states of the commands
 *
 * Called with the document's lock held. wait_ms: how long the worker may
 * wait for LibreOffice to have applied what was just sent. *changed: an
 * area was reported. 0 if the worker did not answer as it should.
 *
 * Every number and every text in it comes from the worker, which is to
 * say from the sandbox: the numbers are written as numbers, the texts
 * through json_text_append, and what does not parse ends the session's
 * request, not the server's.
 */
#define EDIT_SYNC_WAIT_MS 150u
/* a position or a length in twips as a JSON number: none of them is
 * below zero in a document, and one that is said to be is written as 0 -
 * as a number without a sign it would be four thousand million, and the
 * page would scroll there */
static void sync_twips(buf *out, wfrd *rd)
{
    int32_t v = wf_get_i32(rd);
    buf_append_u64(out, v > 0 ? (uint64_t) v : 0u);
}

static int edit_sync(rq *r, editdoc *d, session *s, unsigned wait_ms, uint64_t have, int all_if_none, buf *out,
                     int *changed)
{
    static const $DESCRIPTOR(l_unsaid, "LibreOffice reported no changed area after a change in ");
    static const $DESCRIPTOR(l_unsaid2, "; from now on every change has the editors paint again all they show "
                                        "(the parts that are the same cost a few bytes)");
    static const $DESCRIPTOR(j_inval, "\"inval\":[");
    static const $DESCRIPTOR(j_doc, "],\"doc\":[");
    static const $DESCRIPTOR(j_vs, "],\"vs\":");
    static const $DESCRIPTOR(j_cur, ",\"cur\":[");
    static const $DESCRIPTOR(j_sel, "],\"sel\":[");
    static const $DESCRIPTOR(j_st, "],\"st\":{");
    static const $DESCRIPTOR(j_st_end, "}");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_quote, "\"");
    static const $DESCRIPTOR(j_mid, "\":\"");
    unsigned char rtype = 0;
    buf pl, body;
    wfrd rd;
    uint32_t i, n, k;
    *changed = 0;
    buf_init(&pl, r->zone, 16);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, wait_ms);
    wf_u32(&pl, (uint32_t) have);
    if (pl.failed || !worker_rpc(r, d, WF_SYNC, pl.p, pl.len, &rtype, &body, RPC_INTERACTIVE) || rtype != WF_SYNCED) {
        buf_free(&pl);
        return 0;
    }
    buf_free(&pl);
    wf_read_init(&rd, body.p, body.len);
    n = wf_get_u32(&rd);
    if (n > 4096u) return 0;
    *changed = n > 0;
    buf_append(out, &j_inval);
    for (i = 0; i < n * 4u && !rd.bad; i++) {
        if (i) buf_append(out, &j_comma);
        sync_twips(out, &rd);
    }
    if (n == 0 && all_if_none) {
        /* Input that changes the document was applied, and LibreOffice
         * named no area that changed. It does that on Windows (seen with
         * the first server that ran the editor there: the cursor moved, the
         * word count changed, the text on the page did not), and it may
         * report late anywhere. The change is taken to be everywhere: the
         * whole document, from 0,0 to its size, which comes next in the
         * worker's answer. A page asks again for what it shows, and gets
         * the numbers of the bands that are the same and the pixels of
         * those that are not (tile.h). */
        wfrd rest;
        uint32_t w, h;
        /* the size stands after the count and the areas: read from there
         * with a reader of its own, rd goes on where it is */
        wf_read_init(&rest, body.p, body.len);
        (void) wf_get_bytes(&rest, 4u);
        w = wf_get_u32(&rest);
        h = wf_get_u32(&rest);
        /* a spreadsheet's page shows more of the sheet than its size says
         * (editor.js): everything there can be */
        if (d->kind == WF_KIND_SHEET) w = h = WF_COORD_MAX;
        if (!rest.bad && w && h) {
            static const $DESCRIPTOR(j_zero, "0,0,");
            buf_append(out, &j_zero);
            buf_append_u64(out, w);
            buf_append(out, &j_comma);
            buf_append_u64(out, h);
            *changed = 1;
            if (!d->areas_unsaid) {
                $DESCRIPTOR_D(line);
                d->areas_unsaid = 1;
                /* a log line: STR$ statuses are not checked (see dsc.h) */
                str$concat(&line, &l_unsaid, &s->filename, &l_unsaid2, DSC_END);
                log_ref(r, LOG_INFO, &line, NULL);
                str$free1_dx(&line);
            }
        }
    }
    buf_append(out, &j_doc);
    buf_append_u64(out, wf_get_u32(&rd));
    buf_append(out, &j_comma);
    buf_append_u64(out, wf_get_u32(&rd));
    buf_append(out, &j_vs);
    buf_append_u64(out, wf_get_u32(&rd));
    if (wf_get_u8(&rd) && !rd.bad) {
        buf_append(out, &j_cur);
        buf_append_u64(out, wf_get_u8(&rd) ? 1u : 0u);
        for (i = 0; i < 4 && !rd.bad; i++) {
            buf_append(out, &j_comma);
            sync_twips(out, &rd);
        }
        buf_append(out, &j_sel);
        n = wf_get_u32(&rd);
        if (n > WF_SEL_MAX) return 0;
        for (i = 0; i < n * 4u && !rd.bad; i++) {
            if (i) buf_append(out, &j_comma);
            sync_twips(out, &rd);
        }
        buf_append(out, &j_st);
        n = wf_get_u32(&rd);
        if (n > WF_STATES) return 0;
        for (i = 0, k = 0; i < n && !rd.bad; i++) {
            const struct dsc$descriptor *name = wf_state_name(wf_get_u8(&rd));
            struct dsc$descriptor val;
            $DESCRIPTOR_D(esc);
            if (!wf_get_str(&rd, &val) || !name) return 0;
            if (!$VMS_STATUS_SUCCESS(json_text_append(&esc, &val, WF_STATE_VALUE_MAX))) {
                str$free1_dx(&esc);
                return 0;
            }
            if (k++) buf_append(out, &j_comma);
            buf_append(out, &j_quote);
            buf_append(out, name);
            buf_append(out, &j_mid);
            buf_append(out, &esc);
            buf_append(out, &j_quote);
            str$free1_dx(&esc);
        }
        buf_append(out, &j_st_end);
        /* A spreadsheet's cell (wframe.h): the cell cursor, the address
         * and the content - "cell":[shown,x,y,w,h], "addr", "fx", and
         * "fxro": the formula bar shows the content but cannot change it.
         * That is so when the content was longer than WF_FX_MAX, and when
         * it has a character json_text_append replaces (log_clean): a
         * line break - a cell can have them, the formula bar has one
         * line - or another control. Changed there, the content would go
         * back cut, or with a "?" for every line break. Text from the
         * document, through json_text_append like the states. A worker
         * before 0.30.580 sends nothing here. */
        if (!wf_done(&rd) && wf_get_u8(&rd)) {
            static const $DESCRIPTOR(j_cell, ",\"cell\":[");
            static const $DESCRIPTOR(j_addr, "],\"addr\":\"");
            static const $DESCRIPTOR(j_fx, "\",\"fx\":\"");
            static const $DESCRIPTOR(j_ro, "\",\"fxro\":");
            static const $DESCRIPTOR(j_true, "true");
            static const $DESCRIPTOR(j_false, "false");
            struct dsc$descriptor addr, fx;
            $DESCRIPTOR_D(esc);
            int ro;
            buf_append(out, &j_cell);
            buf_append_u64(out, wf_get_u8(&rd) ? 1u : 0u);
            for (i = 0; i < 4 && !rd.bad; i++) {
                buf_append(out, &j_comma);
                sync_twips(out, &rd);
            }
            if (!wf_get_str(&rd, &addr) || !wf_get_str(&rd, &fx) || addr.dsc$w_length > WF_ADDR_MAX ||
                fx.dsc$w_length > WF_FX_MAX)
                return 0;
            buf_append(out, &j_addr);
            if (!$VMS_STATUS_SUCCESS(json_text_append(&esc, &addr, WF_ADDR_MAX))) { str$free1_dx(&esc); return 0; }
            buf_append(out, &esc);
            str$free1_dx(&esc);
            buf_append(out, &j_fx);
            if (!$VMS_STATUS_SUCCESS(log_clean(&esc, &fx, WF_FX_MAX))) { str$free1_dx(&esc); return 0; }
            /* what log_clean changed, it changed in place: the same length,
             * other bytes */
            ro = esc.dsc$w_length != fx.dsc$w_length || str$compare_eql(&esc, &fx) != 0;
            str$free1_dx(&esc);
            if (!$VMS_STATUS_SUCCESS(json_text_append(&esc, &fx, WF_FX_MAX))) { str$free1_dx(&esc); return 0; }
            buf_append(out, &esc);
            str$free1_dx(&esc);
            buf_append(out, &j_ro);
            buf_append(out, (wf_get_u8(&rd) || ro) ? &j_true : &j_false);
            /* The workbook's sheets: "part", the view's, from 0, and
             * "sheets":[["Budget",0],["Hidden one",1],...] - each name and
             * whether it is hidden. The names are the document's text, as
             * the content is; a worker before 0.30.590 sends none. */
            if (!wf_done(&rd)) {
                static const $DESCRIPTOR(j_part, ",\"part\":");
                static const $DESCRIPTOR(j_sheets, ",\"sheets\":[");
                static const $DESCRIPTOR(j_open, "[\"");
                static const $DESCRIPTOR(j_mid2, "\",");
                static const $DESCRIPTOR(j_close, "]");
                uint32_t part = wf_get_u32(&rd), ns = wf_get_u32(&rd);
                if (rd.bad || ns > WF_PARTS_MAX || part >= (ns ? ns : 1u)) return 0;
                buf_append(out, &j_part);
                buf_append_u64(out, part);
                buf_append(out, &j_sheets);
                for (i = 0; i < ns; i++) {
                    struct dsc$descriptor name;
                    if (!wf_get_str(&rd, &name) || name.dsc$w_length > WF_SHEET_NAME_MAX ||
                        !$VMS_STATUS_SUCCESS(json_text_append(&esc, &name, WF_SHEET_NAME_MAX))) {
                        str$free1_dx(&esc);
                        return 0;
                    }
                    if (i) buf_append(out, &j_comma);
                    buf_append(out, &j_open);
                    buf_append(out, &esc);
                    buf_append(out, &j_mid2);
                    buf_append_u64(out, wf_get_u8(&rd) ? 1u : 0u);
                    buf_append(out, &j_close);
                    str$free1_dx(&esc);
                }
                buf_append(out, &j_close);
            }
        }
    }
    return wf_ok(&rd) && !out->failed;
}

/* the number of its view's state a page says it has (?vs=...), 0 if none */
static uint64_t edit_have(rq *r)
{
    static const $DESCRIPTOR(p_vs, "vs");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t have = 0;
    if (param_get(&r->query, &p_vs, 0, v) == 1) dsc_to_u64(v, &have);
    return have > 0xFFFFFFFFu ? 0 : have;
}

/* Input that can change the document was passed on: the document has
 * something its library has not. Not "an area was reported as changed" -
 * LibreOffice reports areas for more than changes (wframe.h,
 * wf_key_edits). Called with the document's lock held. */
static void edit_dirty(editdoc *d)
{
    if (!d->dirty) {
        /* the first unsaved change starts the clock of the next save
         * (doc_autosave) */
        d->dirty = 1;
        d->autosave_due_ms = plat_mono_ms() + (uint64_t) g_cfg->autosave_s * 1000u;
    }
}

/* POST .../input?vs=<n> : events for this view - keys, the mouse,
 * commands with and without a value - one to a line of the body. The
 * answer is what came of them (edit_sync): the areas that changed, which
 * move the document's generation on, the size of the document, and the
 * state of the view if it is no longer the one numbered n; and whether
 * the document is unsaved, which it is once the worker has taken an event
 * that can change it - also if the request then fails: an event after it
 * is refused, or the worker's account of what changed is none. A change
 * the page is not told of is a change all the same, and the one thing
 * that must not happen to it is that nobody saves it.
 *
 * Several to a request, because their order matters and requests have
 * none: the page sent every key as a request of its own, and 26 keys on
 * six connections arrived out of order in three runs of three. Now the
 * page has one input request in flight; what is typed meanwhile waits and
 * goes together in the next one, and the events of a request are applied
 * in the order of its lines. All of them are checked before the first is
 * applied, so a request is either what the page sends or changes nothing.
 */
#define INPUT_MAX_EVENTS 64
static void h_edit_input(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_head, "{");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_gen, ",\"gen\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_tail, "}");
    struct dsc$descriptor form, line, *t = rq_dsc(r), *v = rq_dsc(r);
    uint64_t gen_was = 0, gen_now = 0, have = edit_have(r);
    unsigned char types[INPUT_MAX_EVENTS], edits[INPUT_MAX_EVENTS];
    buf pls[INPUT_MAX_EVENTS], json;
    size_t a, e;
    int ne = 0, k, bad = 0, dirty = 0;
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc_view(&form, r->body, r->body_len))) {
        page(r, 400, &t_bad_request, &m_nothing);
        return;
    }
    for (a = 0; a < form.dsc$w_length && !bad; a = e + 1) {
        for (e = a; e < form.dsc$w_length && form.dsc$a_pointer[e] != '\n'; e++)
            ;
        if (e == a) continue;                    /* an empty line */
        if (ne == INPUT_MAX_EVENTS) { bad = 1; break; }
        dsc_part(&line, &form, a, e - a);
        {
            int can_change = 0;
            buf_init(&pls[ne], r->zone, 4096);
            if (!input_event(&line, d->kind, d->reading, s->edit_view, &pls[ne], &types[ne], t, v, &can_change))
                bad = 1;
            edits[ne] = (unsigned char) can_change;
        }
        ne++;
    }
    if (bad || ne == 0) {
        for (k = 0; k < ne; k++) buf_free(&pls[k]);
        page(r, 400, &t_bad_request, &m_nothing);
        return;
    }
    buf_init(&json, r->zone, 65536);
    {
        int ok = 1, dead, changed = 0, applied_edits = 0;
        plat_lock(&d->mtx);
        for (k = 0; k < ne && ok; k++) {
            unsigned char ack = 0;
            buf ackbody;
            /* the worker acknowledges an event it applied; anything else (an
             * "unknown view" error) is a refusal, not a change */
            ok = worker_rpc(r, d, types[k], pls[k].p, pls[k].len, &ack, &ackbody, RPC_INTERACTIVE) && ack == WF_ACK;
            /* a new sheet that LibreOffice did not add (wframe.h,
             * WF_ARG_SHEET_NEW): the page sees the tabs unchanged and
             * says so; the log says it for the administrator, with the
             * file's name - "+" did nothing on the first Windows server,
             * and nothing anywhere said so */
            if (ok && types[k] == WF_ARG && ackbody.len >= 1 && ackbody.p[0] == 1) {
                static const $DESCRIPTOR(l_nosheet, "new sheet not added");
                static const $DESCRIPTOR(l_nosheet2, ": LibreOffice added none - asked with its own name, with "
                                                     "one of the worker's and at the end. Is the structure of the "
                                                     "workbook protected?");
                struct dsc$descriptor *why = rq_dsc(r);
                str$concat(why, &s->filename, &l_nosheet2, DSC_END);
                log_ref(r, LOG_WARN, &l_nosheet, why);
            }
            /* unsaved from here on, whatever becomes of the events after
             * this one and of the answer (see above) - a reading view's
             * input selects and is never saved, whatever it is taken for */
            if (ok && edits[k] && !d->reading) {
                edit_dirty(d);
                applied_edits = 1;
            }
        }
        /* and then what came of them: the worker waits a moment for
         * LibreOffice to have applied them, so that the page gets the
         * changed areas and its cursor with the answer to its input and
         * not with its next poll */
        if (ok) ok = edit_sync(r, d, s, EDIT_SYNC_WAIT_MS, have, applied_edits, &json, &changed);
        if (ok) {
            /* The document's generation before and after this request go
             * back with the areas it changed. A page whose own count
             * equals "was" has seen everything up to here and repaints
             * these areas only; any other page missed somebody else's
             * change and repaints all. */
            gen_was = d->gen;
            if (changed) d->gen++;
            gen_now = d->gen;
            doc_keepalive(r, d, s);
        }
        dirty = d->dirty;
        dead = d->dead;
        plat_unlock(&d->mtx);
        for (k = 0; k < ne; k++) buf_free(&pls[k]);
        if (!ok) {
            buf_free(&json);
            if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
            return;
        }
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_head);
    buf_add(&r->out, json.p, json.len);
    buf_append(&r->out, &j_was);
    buf_append_u64(&r->out, gen_was);
    buf_append(&r->out, &j_gen);
    buf_append_u64(&r->out, gen_now);
    /* as the poll says it: the page shows it, and asks before it is closed */
    if (dirty) buf_append(&r->out, &j_unsaved);
    buf_append(&r->out, &j_tail);
    buf_free(&json);
}

/* POST .../paste : text from the browser's clipboard into the document at
 * this view's cursor. The body is the text, as plain text; the answer is
 * that of .../input. Text and no more: what a clipboard holds besides
 * (HTML, pictures) would be content of unknown origin handed to
 * LibreOffice's importers in a session that already has a document. */
static void h_edit_paste(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_head, "{");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_gen, ",\"gen\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_tail, "}");
    struct dsc$descriptor text;
    uint64_t gen_was = 0, gen_now = 0, have = edit_have(r);
    unsigned char ack = 0;
    buf pl, ackbody, json;
    int ok, dead, changed = 0;
    if (r->body_too_big || r->body_len == 0 || r->body_len > WF_PASTE_MAX ||
        !$VMS_STATUS_SUCCESS(dsc_view(&text, r->body, r->body_len)) || !wf_paste_ok(&text)) {
        page(r, 400, &t_bad_request, &m_nothing);
        return;
    }
    buf_init(&pl, r->zone, r->body_len + 16);
    buf_init(&json, r->zone, 65536);
    wf_u32(&pl, s->edit_view);
    wf_str(&pl, &text);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_PASTE, pl.p, pl.len, &ack, &ackbody, RPC_INTERACTIVE) && ack == WF_ACK;
    if (ok) {
        /* unsaved once the worker has taken the text, whatever becomes
         * of the answer (as for input, h_edit_input) */
        edit_dirty(d);
        ok = edit_sync(r, d, s, EDIT_SYNC_WAIT_MS, have, 1, &json, &changed);
    }
    if (ok) {
        gen_was = d->gen;
        if (changed) d->gen++;
        gen_now = d->gen;
        doc_keepalive(r, d, s);
    }
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (!ok) {
        buf_free(&json);
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_head);
    buf_add(&r->out, json.p, json.len);
    buf_append(&r->out, &j_was);
    buf_append_u64(&r->out, gen_was);
    buf_append(&r->out, &j_gen);
    buf_append_u64(&r->out, gen_now);
    buf_append(&r->out, &j_unsaved);
    buf_append(&r->out, &j_tail);
    buf_free(&json);
}

/* GET .../seltext : what is selected in this view, as plain text - for the
 * browser's clipboard, which only the page can write to */
static void h_edit_seltext(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(ct_text, "text/plain; charset=utf-8");
    unsigned char rtype = 0;
    const unsigned char *text = NULL;
    uint32_t n = 0;
    buf pl, body;
    wfrd rd;
    int ok, dead;
    buf_init(&pl, r->zone, 16);
    wf_u32(&pl, s->edit_view);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_SEL, pl.p, pl.len, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_TEXT;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (ok) {
        /* text from the worker is served as text only if it is text:
         * well-formed UTF-8, as long as the worker says and no longer
         * than a worker may say */
        wf_read_init(&rd, body.p, body.len);
        n = wf_get_u32(&rd);
        ok = n <= WF_TEXT_MAX && (text = wf_get_bytes(&rd, n)) != NULL && wf_ok(&rd) && utf8_valid(text, n);
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_text);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_add(&r->out, text, n);
}

/* GET .../lists : what the ribbon's lists offer - the fonts LibreOffice
 * has and the paragraph styles of the document, as two arrays of names.
 * Names are text from the worker and go through json_text_append; a list
 * ends at EDIT_LIST_NAMES names. */
#define EDIT_LIST_NAMES 600u
static void edit_names(rq *r, const struct dsc$descriptor *list)
{
    static const $DESCRIPTOR(j_quote, "\"");
    static const $DESCRIPTOR(j_next, "\",\"");
    size_t from = 0, i;
    unsigned n = 0;
    for (i = 0; i <= list->dsc$w_length && n < EDIT_LIST_NAMES; i++) {
        struct dsc$descriptor name;
        $DESCRIPTOR_D(esc);
        if (i < list->dsc$w_length && list->dsc$a_pointer[i] != '\n') continue;
        if (i > from) {
            dsc_part(&name, list, from, i - from);
            if ($VMS_STATUS_SUCCESS(json_text_append(&esc, &name, 100))) {
                buf_append(&r->out, n ? &j_next : &j_quote);
                buf_append(&r->out, &esc);
                n++;
            }
            str$free1_dx(&esc);
        }
        from = i + 1;
    }
    if (n) buf_append(&r->out, &j_quote);
}

/*
 * POST .../client?tpx&ttw&x&y&w&h : what a spreadsheet's page shows - the
 * zoom of its tiles (a tile of tpx pixels is ttw twips) and the area in its
 * window, in twips - and the answer is the headers of that area
 * (wframe.h, WF_CLIENT): which columns and rows are in it, their labels and
 * where each ends, in pixels of the tiles -
 *
 *   {"c":[first,start,"A",end,"B",end,...],"r":[first,start,"1",end,...]}
 *
 * first: the index of the first column or row (0 is A and 1), start:
 * where it begins. POST: it changes what LibreOffice takes for the view's
 * zoom. Only for a spreadsheet; a text has no headers (404).
 *
 * The labels are the worker's - LibreOffice's - and are checked to be
 * what a column's or a row's label is, letters and digits; the numbers
 * are written as numbers. An answer that is not what it should be ends
 * this request, not the session.
 */
static int hdr_json(buf *out, wfrd *rd)
{
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_q, "\"");
    uint32_t first = wf_get_u32(rd), n, i;
    int32_t start = wf_get_i32(rd);
    buf_append_u64(out, first);
    buf_append(out, &j_comma);
    buf_append_u64(out, start > 0 ? (uint64_t) start : 0u);
    n = wf_get_u32(rd);
    if (rd->bad || n > WF_HDR_MAX) return 0;
    for (i = 0; i < n; i++) {
        struct dsc$descriptor label;
        int32_t end;
        size_t k;
        if (!wf_get_str(rd, &label) || label.dsc$w_length > WF_HDR_LABEL_MAX) return 0;
        for (k = 0; k < label.dsc$w_length; k++) {
            char c = label.dsc$a_pointer[k];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return 0;
        }
        end = wf_get_i32(rd);
        buf_append(out, &j_comma);
        buf_append(out, &j_q);
        buf_append(out, &label);
        buf_append(out, &j_q);
        buf_append(out, &j_comma);
        buf_append_u64(out, end > 0 ? (uint64_t) end : 0u);
    }
    return !rd->bad;
}

static void h_edit_client(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(p_tpx, "tpx"); static const $DESCRIPTOR(p_ttw, "ttw");
    static const $DESCRIPTOR(p_x, "x"); static const $DESCRIPTOR(p_y, "y");
    static const $DESCRIPTOR(p_w, "w"); static const $DESCRIPTOR(p_h, "h");
    static const $DESCRIPTOR(j_c, "{\"c\":[");
    static const $DESCRIPTOR(j_r, "],\"r\":[");
    static const $DESCRIPTOR(j_end, "]}");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t tpx = 0, ttw = 0, x = 0, y = 0, w = 0, h = 0;
    unsigned char rtype = 0;
    buf pl, body, json;
    wfrd rd;
    int ok, dead;
    if (d->kind != WF_KIND_SHEET) { page(r, 404, &t_not_found, &m_nothing); return; }
    if (param_get(&r->query, &p_tpx, 0, v) == 1) dsc_to_u64(v, &tpx);
    if (param_get(&r->query, &p_ttw, 0, v) == 1) dsc_to_u64(v, &ttw);
    if (param_get(&r->query, &p_x, 0, v) == 1) dsc_to_u64(v, &x);
    if (param_get(&r->query, &p_y, 0, v) == 1) dsc_to_u64(v, &y);
    if (param_get(&r->query, &p_w, 0, v) == 1) dsc_to_u64(v, &w);
    if (param_get(&r->query, &p_h, 0, v) == 1) dsc_to_u64(v, &h);
    /* what the page may ask for (wframe.h): it goes to LibreOffice as it is */
    if (!wf_client_ok(tpx, ttw, x, y, w, h)) { page(r, 400, &t_bad_request, &m_nothing); return; }
    buf_init(&pl, r->zone, 64);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, (uint32_t) tpx); wf_u32(&pl, (uint32_t) ttw);
    wf_i32(&pl, (int32_t) x); wf_i32(&pl, (int32_t) y); wf_i32(&pl, (int32_t) w); wf_i32(&pl, (int32_t) h);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_CLIENT, pl.p, pl.len, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_HEADERS;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    /* written aside first: nothing of a half-written answer goes out */
    wf_read_init(&rd, body.p, body.len);
    buf_init(&json, r->zone, 0);
    buf_append(&json, &j_c);
    ok = hdr_json(&json, &rd);
    buf_append(&json, &j_r);
    ok = ok && hdr_json(&json, &rd) && wf_done(&rd);
    buf_append(&json, &j_end);
    if (!ok || json.failed) {
        buf_free(&json);
        page(r, 500, &t_busy, &m_busy);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_add(&r->out, json.p, json.len);
    buf_free(&json);
}

static void h_edit_lists(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_fonts, "{\"fonts\":[");
    static const $DESCRIPTOR(j_styles, "],\"styles\":[");
    static const $DESCRIPTOR(j_end, "]}");
    unsigned char rtype = 0;
    struct dsc$descriptor fonts, styles;
    buf body;
    wfrd rd;
    int ok, dead;
    (void) s;
    plat_lock(&d->mtx);
    ok = worker_rpc(r, d, WF_LISTS, NULL, 0, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_NAMES;
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (ok) {
        wf_read_init(&rd, body.p, body.len);
        ok = wf_get_str(&rd, &fonts) && wf_get_str(&rd, &styles) && wf_ok(&rd);
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_fonts);
    edit_names(r, &fonts);
    buf_append(&r->out, &j_styles);
    edit_names(r, &styles);
    buf_append(&r->out, &j_end);
}

/* GET .../pages : where the pages of a reading view's text are, in twips,
 * as {"p":[x,y,w,h, x,y,w,h, ...]} - the page shows from them which page
 * is in the window. The numbers are the worker's and are checked as any
 * of its answers: at most WF_PAGES_MAX pages, each value at most
 * WF_COORD_MAX, and nothing behind them. */
static void h_read_pages(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_a, "{\"p\":[");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_end, "]}");
    unsigned char rtype = 0;
    buf body;
    wfrd rd;
    uint32_t n = 0, i, v;
    int ok, dead;
    plat_lock(&d->mtx);
    ok = worker_rpc(r, d, WF_PAGES, NULL, 0, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_PAGERECTS;
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (ok) {
        wf_read_init(&rd, body.p, body.len);
        n = wf_get_u32(&rd);
        /* the count against the length first: n x 16 bytes must be there */
        ok = wf_ok(&rd) && n <= WF_PAGES_MAX && body.len == 4u + (size_t) n * 16u;
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, &t_busy, &m_busy);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_a);
    for (i = 0; i < n * 4u; i++) {
        v = wf_get_u32(&rd);
        if (v > WF_COORD_MAX) v = WF_COORD_MAX;
        if (i) buf_append(&r->out, &j_comma);
        buf_append_u64(&r->out, v);
    }
    buf_append(&r->out, &j_end);
}

/* GET .../events : the document's change generation (editors poll it and
 * repaint when it advances, so one user sees another's edits), and with
 * it the state of the asking page's view - LibreOffice reports some of it
 * late (whether a change can be undone, which page the cursor is on), and
 * a poll is how the page comes by that. An area LibreOffice has reported
 * since the last request moves the generation on like one that came with
 * input: whatever it is, the pages have to paint it.
 *
 * It is also where a worker that died while nobody was typing is
 * noticed: the poll comes every 1.5 s from every open editor. */
static void h_edit_events(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_a, "{\"gen\":");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_b, "}");
    static const $DESCRIPTOR(m_exited, "edit worker exited");
    uint64_t gen, gen_was = 0, have = edit_have(r);
    buf json;
    int dead, dirty, synced = 0, changed = 0;
    buf_init(&json, r->zone, 65536);
    plat_lock(&d->mtx);
    if (d->worker && !d->dead && !plat_edit_alive(d->worker)) {
        log_detail(LOG_ERROR, &l_worker, &m_exited);
        plat_edit_stop(d->worker);
        d->worker = NULL;
        d->dead = 1;
        d->gen++;
    }
    if (d->worker && !d->dead && d->ready) {
        synced = edit_sync(r, d, s, 0, have, 0, &json, &changed);
        /* as for input: "was" is the count before the areas of this
         * answer, so the page that has seen everything up to there
         * repaints those and no more. Areas alone do not make the
         * document unsaved: LibreOffice reports them when it has laid
         * out a page (edit_dirty). */
        gen_was = d->gen;
        if (synced && changed) d->gen++;
    }
    /* and it is what keeps the host lock of a document nobody types into,
     * and what saves a changed one that nobody saves */
    doc_keepalive(r, d, s);
    doc_autosave(r, d, s);
    gen = d->gen;
    dead = d->dead;
    dirty = d->dirty;
    plat_unlock(&d->mtx);
    if (edit_check_dead(r, s, d, dead)) { buf_free(&json); return; }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_a);
    buf_append_u64(&r->out, gen);
    /* the page tells its user, and asks before it is closed */
    if (dirty) buf_append(&r->out, &j_unsaved);
    if (synced) {
        buf_append(&r->out, &j_was);
        buf_append_u64(&r->out, gen_was);
        buf_append(&r->out, &j_comma);
        buf_add(&r->out, json.p, json.len);
    }
    buf_append(&r->out, &j_b);
    buf_free(&json);
}

/* POST .../save : the worker writes the document, then it is PutFile'd back
 * to the host under the shared lock with this user's token */
static void h_edit_save(rq *r, session *s, editdoc *d)
{
    static const $DESCRIPTOR(j_ok, "{\"ok\":true}");
    static const $DESCRIPTOR(j_write, "{\"ok\":false,\"why\":\"write\"}");
    static const $DESCRIPTOR(j_conflict, "{\"ok\":false,\"why\":\"conflict\"}");
    static const $DESCRIPTOR(j_size, "{\"ok\":false,\"why\":\"size\"}");
    static const $DESCRIPTOR(j_denied, "{\"ok\":false,\"why\":\"denied\"}");
    static const $DESCRIPTOR(j_host, "{\"ok\":false,\"why\":\"host\"}");
    int put, dead, why = SAVE_HOST;
    plat_lock(&d->mtx);
    put = doc_save(d, s, r->zone, rq_ref(r), &why);
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (edit_check_dead(r, s, d, dead)) return;
    edit_json(r, 200, put ? &j_ok : why == SAVE_WRITE ? &j_write : why == SAVE_CONFLICT ? &j_conflict :
                      why == SAVE_SIZE ? &j_size : why == SAVE_DENIED ? &j_denied : &j_host);
}

/* POST .../close : detach this session (releasing the lock if it is last) */
static void show_detach(session *s);
static void h_edit_close(rq *r, session *s)
{
    static const $DESCRIPTOR(j_ok, "{\"ok\":true}");
    app_edit_free(s);
    /* a meeting's page that is left leaves its show as well (from
     * 0.30.640; before, the session left it when it expired): a
     * presenter's session that has gone would otherwise be the one that
     * drives the show - see show_join */
    show_detach(s);
    edit_json(r, 200, &j_ok);
}

/* run one edit request (tile, input, events, save) with the session's
 * document pinned for its whole duration */
static void edit_call(rq *r, session *s, void (*fn)(rq *, session *, editdoc *))
{
    static const $DESCRIPTOR(j_busy, "{\"ok\":false,\"busy\":true}");
    static const $DESCRIPTOR(hn_retry, "Retry-After");
    static const $DESCRIPTOR(hv_retry, "1");
    int ended = 0, full = 0;
    editdoc *d = edit_doc_get(s, &ended, &full);
    if (!d) {
        if (full) {
            /* too many requests for this document, or of editors in all,
             * are waiting already (edit_doc_get): the page asks again */
            edit_json(r, 503, &j_busy);
            rq_hdr(r, &hn_retry, &hv_retry);
        } else {
            page(r, 404, &t_not_found, &m_nothing);
        }
        return;
    }
    if (ended) edit_ended(r, d);
    else fn(r, s, d);
    doc_drop(d, s, 0, 1);
    plat_lock(&g_docs_mtx);
    g_edit_busy--;
    plat_unlock(&g_docs_mtx);
}

/* ======================================================================== */
/* Skype for Business broadcast: a PowerPoint shown in sync. The presenter
 * drives the current slide; attendees poll the state and follow. All of
 * them are readers of the same presentation (from 0.30.640: slides.js,
 * one LibreOffice and one view for all, doc_attach) - or, where that
 * cannot be, view the same converted PDF; only the slide number is shared
 * here, per show (keyed by WOPISrc).                                       */

typedef struct bshow {
    int        used;
    int        refs;
    struct dsc$descriptor key;       /* WOPISrc                             */
    char       presenter[SID_LEN];   /* the driving session, when has_pres  */
    int        has_pres;
    int        slide;                /* current slide (1-based, for #page)  */
    uint64_t   gen;                  /* bumped when the slide changes        */
    plat_mutex mtx;
} bshow;

static bshow      g_shows[MAX_DOCS];
static plat_mutex g_shows_mtx;
static int        g_shows_ready;

static int show_join(rq *r, session *s)
{
    int i, free_slot = -1;
    bshow *sh = NULL;
    (void) r;
    if (!g_shows_ready) { plat_mutex_init(&g_shows_mtx); g_shows_ready = 1; }
    plat_lock(&g_shows_mtx);
    for (i = 0; i < MAX_DOCS; i++) {
        if (g_shows[i].used && str$compare_eql(&g_shows[i].key, &s->src) == 0) { sh = &g_shows[i]; break; }
        if (!g_shows[i].used && free_slot < 0) free_slot = i;
    }
    if (!sh) {
        if (free_slot < 0) { plat_unlock(&g_shows_mtx); return 0; }
        sh = &g_shows[free_slot];
        mem_fill(sh, 0, sizeof *sh);
        dsc_init(&sh->key);
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(&sh->key, &s->src))) { plat_unlock(&g_shows_mtx); return 0; }
        sh->used = 1;
        sh->slide = 1;
        plat_mutex_init(&sh->mtx);
    }
    sh->refs++;
    /* The presenter who arrives last drives the show (from 0.30.640; up to
     * then the first one did). A presenter whose page is loaded again, or
     * whose client reconnects, arrives with a new session - and the old
     * one is not always gone: the browser of the Skype for Business client
     * says nothing when a page is left (slides.js, pagehide), and the old
     * session lives on until it expires. Under "the first one drives" the
     * show had no driver for that long, and the presenter's slides went
     * nowhere. A presenter is whom the host launched as one (present), as
     * before; the show is the one of the same file (WOPISrc). */
    if (s->broadcast == 1) { mem_move(sh->presenter, s->id, SID_LEN); sh->has_pres = 1; }
    plat_unlock(&g_shows_mtx);
    s->show = sh;
    s->show_joined = 1;
    return 1;
}

static void show_detach(session *s)
{
    bshow *sh = (bshow *) s->show;
    if (!s->show_joined || !sh) return;
    s->show_joined = 0;
    plat_lock(&g_shows_mtx);
    if (sh->used && sh->refs > 0) {
        /* if the presenter leaves, the show has no driver until another
         * presenter opens it */
        if (sh->has_pres && mem_eq(sh->presenter, s->id, SID_LEN)) sh->has_pres = 0;
        sh->refs--;
        if (sh->refs == 0) {
            str$free1_dx(&sh->key);
            plat_mutex_free(&sh->mtx);
            sh->used = 0;
        }
    }
    plat_unlock(&g_shows_mtx);
    s->show = NULL;
}

/* the session free hook: detach from an edit document and/or a show */
static void app_session_free(session *s)
{
    app_edit_free(s);
    show_detach(s);
}

/* the session's show, only while it is still the one it joined */
static bshow *show_of(session *s)
{
    bshow *sh = (bshow *) s->show;
    if (!s->show_joined || !sh || !sh->used) return NULL;
    if (str$compare_eql(&sh->key, &s->src) != 0) return NULL;
    return sh;
}

/* POST .../slide?n=K : the presenter sets the current slide */
static void h_bcast_slide(rq *r, session *s)
{
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(j_ok, "{\"ok\":true}");
    static const $DESCRIPTOR(j_no, "{\"ok\":false}");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t n = 0;
    bshow *sh = show_of(s);
    int ok = 0;
    if (!sh) { page(r, 404, &t_not_found, &m_nothing); return; }
    if (param_get(&r->query, &p_n, 0, v) == 1) dsc_to_u64(v, &n);
    if (n < 1 || n > 100000) { edit_json(r, 200, &j_no); return; }
    plat_lock(&sh->mtx);
    /* only the presenter drives (compared in constant time) */
    if (s->broadcast == 1 && sh->has_pres && mem_eq_ct(sh->presenter, s->id, SID_LEN)) {
        sh->slide = (int) n;
        sh->gen++;
        ok = 1;
    }
    plat_unlock(&sh->mtx);
    edit_json(r, 200, ok ? &j_ok : &j_no);
}

/* GET .../state : the current slide and generation, and whether this
 * session is the presenter */
static void h_bcast_state(rq *r, session *s)
{
    static const $DESCRIPTOR(j_a, "{\"slide\":");
    static const $DESCRIPTOR(j_b, ",\"gen\":");
    static const $DESCRIPTOR(j_pres_t, ",\"presenter\":true}");
    static const $DESCRIPTOR(j_pres_f, ",\"presenter\":false}");
    bshow *sh = show_of(s);
    int slide, pres;
    uint64_t gen;
    if (!sh) { page(r, 404, &t_not_found, &m_nothing); return; }
    plat_lock(&sh->mtx);
    slide = sh->slide;
    gen = sh->gen;
    pres = s->broadcast == 1 && sh->has_pres && mem_eq_ct(sh->presenter, s->id, SID_LEN);
    plat_unlock(&sh->mtx);
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_a);
    buf_append_u64(&r->out, (uint64_t) slide);
    buf_append(&r->out, &j_b);
    buf_append_u64(&r->out, gen);
    buf_append(&r->out, pres ? &j_pres_t : &j_pres_f);
}

/* The page of a presentation in a meeting of Skype for Business (from
 * 0.30.640): the presentation's part of the page (web/slides.html) and
 * slides.js, for the presenter and the attendees alike - the role and the
 * session id travel in body data attributes (no inline script, as
 * elsewhere). The slides are painted on a canvas: the Subscription
 * Edition of Skype for Business shows a presentation as HTML5 or not at
 * all, in the browser built into its client, which is Internet
 * Explorer's engine - hence X-UA-Compatible, in the answer's header and
 * in the page: without it that browser shows a page as Internet Explorer
 * 7 did, which had no canvas. Where the session is no reading view's
 * (ReadingViewDocuments is 0: no LibreOffice of the service shows
 * presentations), data-pdf says so, and the page shows the PDF in a
 * frame, as every meeting did up to 0.30.630. */
static void broadcast_frame_page(rq *r, const session *s)
{
    static const $DESCRIPTOR(hn_xua, "X-UA-Compatible");
    static const $DESCRIPTOR(hv_edge, "IE=edge");
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                                     "<meta http-equiv=\"X-UA-Compatible\" content=\"IE=edge\">"
                                     "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                                     "<title>");
    static const $DESCRIPTOR(h_css, "</title><link rel=\"stylesheet\" href=\"" ASSET("viewer.css") "\">"
                                    "<link rel=\"stylesheet\" href=\"" ASSET("editor.css") "\"></head>\n"
                                    "<body class=\"frame edit read slides bcast\" data-kind=\"slides\" data-sid=\"");
    static const $DESCRIPTOR(h_role, "\" data-role=\"");
    static const $DESCRIPTOR(h_pdf, "\" data-pdf=\"1");
    static const $DESCRIPTOR(h_mid, "\">\n<header>" BAR_LOGO "<span class=\"doc\">");
    static const $DESCRIPTOR(e_tools, "</span><span class=\"tools\"><span id=\"status\" role=\"status\"></span>"
                                      "</span></header>\n");
    static const $DESCRIPTOR(e_script, "<script src=\"" ASSET("slides.js") "\" defer></script>\n</body></html>\n");
    static const $DESCRIPTOR(r_pres, "presenter");
    static const $DESCRIPTOR(r_att, "attendee");
    buf *b = &r->out;
    struct dsc$descriptor sid;
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    bcast_headers_anc(r, ancestors_for(s));   /* script + connect + frame-src 'self' (the PDF) */
    rq_hdr(r, &hn_xua, &hv_edge);
    buf_append(b, &h_open);
    buf_append_esc(b, &s->filename);
    buf_append(b, &h_css);
    buf_append(b, &sid);
    buf_append(b, &h_role);
    buf_append(b, s->broadcast == 1 ? &r_pres : &r_att);
    if (!s->reading) buf_append(b, &h_pdf);
    buf_append(b, &h_mid);
    buf_append_esc(b, &s->filename);
    buf_append(b, &e_tools);
    buf_add(b, web_slides_html, sizeof web_slides_html);
    buf_append(b, &e_script);
}

/* ======================================================================== */

/* ======================================================================== */

static const $DESCRIPTOR(viewer_css,
    "html,body{margin:0;height:100%;font-family:\"Segoe UI\",system-ui,sans-serif;"
    "background:#f3f3f3;color:#222}\n"
    "body.frame{display:flex;flex-direction:column}\n"
    /* The bar above a document: white, as the head of the start page is,
       with the logo in its own colours at the left end (BAR_LOGO) and a
       line in the brand's colour under it - Pantone 321 C, which is
       #008c95 on a screen. What is written in that colour on white is
       written in a darker shade of it (#006d75): the colour itself is too
       light for small letters. */
    "header{display:flex;align-items:center;gap:1em;padding:0 1em;height:44px;"
    "background:#fff;color:#1f1f1f;border-bottom:3px solid #008c95;flex:none}\n"
    "header .logo{flex:none;height:34px;width:auto}\n"
    "header .doc{font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}\n"
    "header .brand{color:#605e5c}\n"
    "header .close{margin-left:auto;color:#006d75;text-decoration:none;border:1px solid #008c95;"
    "padding:2px 10px;border-radius:3px}\n"
    "header .close:hover{background:#e6f4f5}\n"
    /* "Edit in browser": the one filled button of the bar, in the darker
       shade - white letters on #008c95 itself would be too faint. It
       takes the free space before it, and Close, if there is one, sits
       right next to it. */
    "header .edit{margin-left:auto;color:#fff;background:#006d75;text-decoration:none;"
    "border:1px solid #006d75;padding:2px 10px;border-radius:3px;white-space:nowrap}\n"
    "header .edit:hover{background:#00565c;border-color:#00565c}\n"
    "header .edit+.close{margin-left:0}\n"
    /* why a document that was to be edited is shown read-only */
    "header .note{color:#605e5c;font-size:.9em;min-width:0;overflow:hidden;text-overflow:ellipsis;"
    "white-space:nowrap}\n"
    "main{position:relative;flex:1}\n"
    "main .wait{position:absolute;top:40%;width:100%;text-align:center;margin:0}\n"
    "main iframe{position:absolute;top:0;left:0;width:100%;height:100%;border:0}\n"
    /* a page that has something to say instead of a document: no bar, the
       line of one */
    "body.msg{box-sizing:border-box;border-top:3px solid #008c95}\n"
    "body.msg main{max-width:40em;margin:3em auto;padding:0 1em}\n"
    "body.msg h1{font-size:1.4em;font-weight:600}\n"
    "body.msg .ref{margin-top:2em;font-size:.8em;color:#666}\n"
    "body.msg .ref code{font:1em Consolas,\"Cascadia Mono\",monospace;user-select:all}\n"
    /* start page */
    "[hidden]{display:none!important}\n"
    "body.start{background:#fff;color:#1f1f1f;display:flex;flex-direction:column;min-height:100%;height:auto}\n"
    /* the start page has its own white header carrying the Systime lockup; the
       pages that show a document have the bar of the base rule above */
    "body.start header{height:56px;padding:0 24px;gap:.8em;background:#fff;color:#1f1f1f;"
    "border-bottom:1px solid #e6e6e6}\n"
    "body.start .brand{height:38px;width:auto;display:block;flex:none}\n"
    "body.start .product{font-size:1.05em;font-weight:600;letter-spacing:.01em;color:#1f1f1f}\n"
    "body.start main{flex:1 0 auto;width:100%;max-width:48em;margin:0 auto;padding:28px 24px 40px;box-sizing:border-box}\n"
    "body.start h1{font-size:1.9em;font-weight:300;margin:.3em 0 .4em}\n"
    "body.start h2{font-size:1.1em;font-weight:600;margin:0 0 .6em}\n"
    "body.start .lead{font-size:1.05em;color:#444;margin:0 0 1.6em}\n"
    "body.start label{display:block;font-weight:600;margin-bottom:.45em}\n"
    "body.start .row{display:flex;gap:8px}\n"
    "body.start input[type=text]{flex:1;min-width:0;font:inherit;padding:7px 10px;border:1px solid #8a8a8a;"
    "border-radius:2px;background:#fff;color:inherit}\n"
    "body.start input[readonly],body.start textarea{background:#faf9f8}\n"
    "body.start textarea{display:block;width:100%;box-sizing:border-box;margin-bottom:8px;padding:8px 10px;"
    "font:13px/1.45 Consolas,\"Cascadia Mono\",monospace;border:1px solid #8a8a8a;border-radius:2px;resize:vertical}\n"
    "body.start input:focus,body.start textarea:focus{outline:2px solid #2b579a;outline-offset:-1px;border-color:#2b579a}\n"
    "body.start button{font:inherit;padding:7px 18px;border:1px solid #2b579a;border-radius:2px;background:#2b579a;"
    "color:#fff;cursor:pointer;white-space:nowrap}\n"
    "body.start button:hover{background:#1e3f73;border-color:#1e3f73}\n"
    "body.start button.copy{background:#fff;color:#2b579a}\n"
    "body.start button.copy:hover{background:#eef3fa}\n"
    "body.start section{margin-top:2em;padding-top:1.3em;border-top:1px solid #e1dfdd}\n"
    "body.start .test{display:inline-block;margin-top:.7em;color:#2b579a}\n"
    "body.start .error{margin:1.2em 0 0;padding:10px 14px;background:#fde7e9;border-left:4px solid #a4262c;color:#4a0b0f}\n"
    "body.start .note{padding:10px 14px;background:#f3f2f1;border-left:4px solid #8a8886}\n"
    "body.start code{font:13px Consolas,\"Cascadia Mono\",monospace;background:#f3f2f1;padding:1px 4px;"
    "overflow-wrap:anywhere}\n"
    "body.start dt{font-weight:600;margin-top:.9em}\n"
    "body.start dd{margin:.35em 0 0}\n"
    "body.start dd code{display:block;padding:8px 10px;white-space:pre-wrap}\n"
    "body.start .formats{margin:0;padding:0;list-style:none}\n"
    "body.start .formats li{margin:.25em 0}\n"
    "body.start .formats b{display:inline-block;min-width:7em;font-weight:600}\n"
    "body.start .small{color:#605e5c;font-size:.92em}\n"
    "body.start footer{padding:14px 24px;border-top:1px solid #e1dfdd;color:#605e5c;font-size:.85em}\n"
    "body.start footer a{color:#2b579a}\n");


/* The copy buttons of the start page. Served from our own origin (CSP
 * script-src 'self'); the page works without it. The clipboard API needs
 * a secure context (https); elsewhere the text is selected and copied the
 * old way, and stays selected for Ctrl+C if even that is refused. */
static const $DESCRIPTOR(start_js,
    "(function () {\n"
    "  'use strict';\n"
    "  function done(btn, label) {\n"
    "    btn.textContent = 'Copied';\n"
    "    setTimeout(function () { btn.textContent = label; }, 1500);\n"
    "  }\n"
    "  function select_copy(field, btn, label) {\n"
    "    field.focus();\n"
    "    field.select();\n"
    "    try { if (document.execCommand('copy')) done(btn, label); } catch (e) { /* left selected */ }\n"
    "  }\n"
    "  Array.prototype.forEach.call(document.querySelectorAll('button[data-copy]'), function (btn) {\n"
    "    var field = document.getElementById(btn.getAttribute('data-copy'));\n"
    "    var label = btn.textContent;\n"
    "    if (!field) return;\n"
    "    btn.hidden = false;\n"
    "    btn.addEventListener('click', function () {\n"
    "      if (navigator.clipboard && window.isSecureContext) {\n"
    "        navigator.clipboard.writeText(field.value).then(function () { done(btn, label); },\n"
    "                                                         function () { select_copy(field, btn, label); });\n"
    "      } else {\n"
    "        select_copy(field, btn, label);\n"
    "      }\n"
    "    });\n"
    "  });\n"
    "  /* a click into a result selects all of it */\n"
    "  Array.prototype.forEach.call(document.querySelectorAll('.result input, .result textarea'), function (f) {\n"
    "    f.addEventListener('focus', function () { f.select(); });\n"
    "  });\n"
    "})();\n");

/*
 * bcast.js - the Skype for Business broadcast client. All participants view
 * the same converted PDF; the presenter drives the current slide and the
 * attendees follow it. The PDF viewer is navigated with #page=N (honoured
 * by the browser PDF viewers). First cut: slide number only, ~1.5 s follow.
 */

/*
 * How long a browser may keep a static file. Asked for under the address
 * of this build (ASSET), its content can never change: a year, and
 * "immutable" spares even the question whether it has. Under any other
 * address - without a version, as older pages and bookmarks have it, or
 * with the version of another build - it is the current file that is
 * sent, and it must not be kept as if it belonged to that address.
 * A developer build has no version of its own (they are all 0.2.0 "dev"):
 * its files are asked for again every time.
 */
static void asset_cache(rq *r, int current)
{
    static const $DESCRIPTOR(hv_forever, "public, max-age=31536000, immutable");
    static const $DESCRIPTOR(hv_ask, "no-cache");
    static const $DESCRIPTOR(k_commit, WOPI_BUILD_COMMIT);
    static const $DESCRIPTOR(k_dev, "dev");
    rq_hdr(r, &hn_cache, current && str$compare_eql(&k_commit, &k_dev) != 0 ? &hv_forever : &hv_ask);
}

static const $DESCRIPTOR(ct_css, "text/css; charset=utf-8");
static const $DESCRIPTOR(ct_js, "text/javascript; charset=utf-8");

/* which: 0 viewer.css, 1 start.js - the ones that are string constants of
 * this file (bcast.js, the meeting's script up to 0.30.630, was one too;
 * slides.js has taken its place) */
static void h_static(rq *r, int which, int current)
{
    r->status = 200;
    asset_cache(r, current);
    set_ctype(r, which == 0 ? &ct_css : &ct_js);
    buf_append(&r->out, which == 0 ? &viewer_css : &start_js);
}

/* the ones that are arrays of bytes: the pictures (brand_assets.h) and the
 * files of the editor's page (web_assets.h). Their bytes are added to the
 * answer as they are; a view of them as a string of the runtime, which is
 * how this used to be done, ends at 65535 bytes, and the script of the
 * editor's page is close to that. */
static void h_asset(rq *r, const unsigned char *bytes, size_t len, const struct dsc$descriptor *ctype, int current)
{
    r->status = 200;
    asset_cache(r, current);
    set_ctype(r, ctype);
    buf_add(&r->out, bytes, len);
}

#define LOG_FWD_LINES 8     /* X-Forwarded-For lines that are put together */

/*
 * Who a request came from, for its line in the log.
 *
 * Without a reverse proxy: the address the connection came from. Behind
 * one, that is the proxy's address for every request, and the proxy says
 * in X-Forwarded-For whom it is working for. The line then begins with
 * the header's addresses, as if they were the source, followed by "via"
 * and the address the connection came from:
 *
 *   203.0.113.7 via 192.0.2.10 GET / 200 0 ms
 *   ? via 192.0.2.10 GET / 200 0 ms          the header is there, and is
 *                                            not a list of addresses
 *
 * Only what stands after "via" is known to the server. What stands before
 * it is what the request says (fwd_clients, text.h): true if the proxy is
 * the only way to the server and writes or completes the header itself,
 * and anybody's guess otherwise. It is shown here and decides nothing.
 */
static void log_who(rq *r, struct dsc$descriptor *who)
{
    static const $DESCRIPTOR(k_fwd, "X-Forwarded-For");
    static const $DESCRIPTOR(k_via, " via ");
    static const $DESCRIPTOR(k_unreadable, "?");
    static const $DESCRIPTOR(k_comma, ",");
    $DESCRIPTOR_D(all);
    struct dsc$descriptor h;
    unsigned k;
    int found = 0, fits = 1;
    /* a log line: STR$ statuses are not checked (see dsc.h) */
    str$free1_dx(who);
    /* The header may come in several lines - a proxy that adds a line of
     * its own instead of extending the one it found - and several lines
     * of one name mean one list, in their order (RFC 9110, 5.3). Taking
     * the first line alone would show what the client wrote and leave out
     * what the proxy added. More lines or more text than a list of
     * addresses has any use for is not put together at all. */
    for (k = 0; fits && r->header_at && r->header_at(r, &k_fwd, k, &h); k++) {
        found = 1;
        if (k >= LOG_FWD_LINES || (size_t) all.dsc$w_length + h.dsc$w_length + 1u > FWD_MAX) {
            fits = 0;
            break;
        }
        if (k) str$append(&all, &k_comma);
        str$append(&all, &h);
    }
    if (found) {
        if (!fits || !fwd_clients(who, &all)) str$copy_dx(who, &k_unreadable);
        str$concat(who, who, &k_via, &r->remote, DSC_END);
    } else {
        str$copy_dx(who, &r->remote);
    }
    str$free1_dx(&all);
}

/* the path for the log: session ids are capabilities and are shortened -
 * "/oo/s/6Cozdv.../events": the beginning of the id, and what is asked of
 * the session (up to LOG_TAIL_MAX characters of it), which the first
 * version left out, so that a poll and a tile looked the same */
#define LOG_TAIL_MAX 24u
static void log_request(rq *r)
{
    static const $DESCRIPTOR(m_get, "GET");
    static const $DESCRIPTOR(m_post, "POST");
    static const $DESCRIPTOR(m_head, "HEAD");
    static const $DESCRIPTOR(m_other, "OTHER");
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(k_more, "...");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(k_sessions, "/oo/s/");
    $DESCRIPTOR_D(line);
    $DESCRIPTOR_D(shown);
    $DESCRIPTOR_D(who);
    struct dsc$descriptor p;
    size_t i;
    int sess = str$position(&r->path, &k_sessions, NULL) == 1 && r->path.dsc$w_length > 12;
    const struct dsc$descriptor *m = r->method == M_GET ? &m_get : r->method == M_POST ? &m_post :
                                     r->method == M_HEAD ? &m_head : &m_other;
    /* a log line: STR$ statuses are not checked (see dsc.h). The path is
     * copied and its unprintable bytes replaced in the copy. */
    dsc_part(&p, &r->path, 0, sess ? 12 : 200);
    str$copy_dx(&shown, &p);
    for (i = 0; i < shown.dsc$w_length; i++) {
        char c = shown.dsc$a_pointer[i];
        if (!(c > 0x20 && c < 0x7F)) shown.dsc$a_pointer[i] = '?';
    }
    log_who(r, &who);
    /* never the query: it can contain an access token */
    str$concat(&line, &who, &k_blank, m, &k_blank, &shown, sess ? &k_more : &k_none, DSC_END);
    if (sess && r->path.dsc$w_length > 6u + SID_LEN) {
        size_t n = r->path.dsc$w_length - (6u + SID_LEN);
        dsc_part(&p, &r->path, 6u + SID_LEN, n > LOG_TAIL_MAX ? LOG_TAIL_MAX : n);
        str$copy_dx(&shown, &p);
        for (i = 0; i < shown.dsc$w_length; i++) {
            char c = shown.dsc$a_pointer[i];
            if (!(c > 0x20 && c < 0x7F)) shown.dsc$a_pointer[i] = '?';
        }
        str$append(&line, &shown);
    }
    str$append(&line, &k_blank);
    dsc_append_u64(&line, (uint64_t) r->status);
    /* how long the handler took (the response is sent after this), and the
     * request's reference if it has one: every reference a page shows is
     * then in the log at least here */
    line_ms(&line, &k_blank, plat_mono_ms() - r->t0);
    line_ref(&line, &r->ref);
    plat_log(LOG_INFO, &line);
    str$free1_dx(&shown);
    str$free1_dx(&who);
    str$free1_dx(&line);
}

/* exact path comparison, and the case-blind one for the /op/ paths
 * (length first: STR$CASE_BLIND_COMPARE pads the shorter string) */
static int path_is(const struct dsc$descriptor *p, const struct dsc$descriptor *k)
{
    return str$compare_eql(p, k) == 0;
}

static int path_is_ci(const struct dsc$descriptor *p, const struct dsc$descriptor *k)
{
    return p->dsc$w_length == k->dsc$w_length && str$case_blind_compare(p, k) == 0;
}

void app_handle(rq *r)
{
    static const $DESCRIPTOR(r_discovery, "/hosting/discovery");
    static const $DESCRIPTOR(r_health, "/hosting/health");
    static const $DESCRIPTOR(r_heartbeat, "/hosting/heartbeats.ashx");
    static const $DESCRIPTOR(r_view, "/oo/view");
    static const $DESCRIPTOR(r_edit, "/oo/edit");
    static const $DESCRIPTOR(r_present, "/oo/present");
    static const $DESCRIPTOR(r_attend, "/oo/attend");
    static const $DESCRIPTOR(r_root, "/");
    static const $DESCRIPTOR(r_generate, "/op/generate.aspx");
    static const $DESCRIPTOR(r_op_view, "/op/view.aspx");
    static const $DESCRIPTOR(r_op_embed, "/op/embed.aspx");
    static const $DESCRIPTOR(r_static, "/oo/static/");
    static const $DESCRIPTOR(r_this_build, WOPI_VERSION_STR "/");
    static const $DESCRIPTOR(n_css, "viewer.css");
    static const $DESCRIPTOR(n_js, "start.js");
    static const $DESCRIPTOR(n_editor_js, "editor.js");
    static const $DESCRIPTOR(n_editor_css, "editor.css");
    static const $DESCRIPTOR(n_slides_js, "slides.js");
    static const $DESCRIPTOR(n_logo, "systime-logo.png");
    static const $DESCRIPTOR(n_favicon, "favicon.ico");
    static const $DESCRIPTOR(r_favicon, "/favicon.ico");
    static const $DESCRIPTOR(ct_png, "image/png");
    static const $DESCRIPTOR(ct_ico, "image/x-icon");
    static const $DESCRIPTOR(r_sessions, "/oo/s/");
    static const $DESCRIPTOR(r_pdf, "/view.pdf");
    static const $DESCRIPTOR(r_e_load, "/load");
    static const $DESCRIPTOR(r_e_tile, "/tile");
    static const $DESCRIPTOR(r_e_input, "/input");
    static const $DESCRIPTOR(r_e_save, "/save");
    static const $DESCRIPTOR(r_e_close, "/close");
    static const $DESCRIPTOR(r_e_events, "/events");
    static const $DESCRIPTOR(r_e_paste, "/paste");
    static const $DESCRIPTOR(r_e_seltext, "/seltext");
    static const $DESCRIPTOR(r_e_lists, "/lists");
    static const $DESCRIPTOR(r_e_client, "/client");
    static const $DESCRIPTOR(r_r_pages, "/pages");
    static const $DESCRIPTOR(r_r_pdfview, "/pdfview");
    static const $DESCRIPTOR(r_b_slide, "/slide");
    static const $DESCRIPTOR(r_b_state, "/state");
    static const $DESCRIPTOR(b_ok, "OK\n");
    /* what a monitor compares with: the two letters and nothing after
     * them. The answers of a server that is not healthy do not contain
     * them, also not inside a word - some monitors only look for "OK". */
    static const $DESCRIPTOR(b_healthy, "OK");
    static const $DESCRIPTOR(b_failed, "UNHEALTHY: the self-test failed\n");
    static const $DESCRIPTOR(b_stopping, "UNHEALTHY: the service is stopping\n");
    static const $DESCRIPTOR(b_internal, "Internal error\n");
    static const $DESCRIPTOR(hv_methods, "GET, HEAD, POST");
    static const $DESCRIPTOR(m_method, "This method is not supported.");
    const struct dsc$descriptor *p = &r->path;
    int get = r->method == M_GET || r->method == M_HEAD;
    int probe_ok = 0;                   /* a probe that was told "OK" */
    int routine = 0;                    /* an editor's request, counted   */

    if (path_is(p, &r_discovery) && get) {
        h_discovery(r);
    } else if (path_is(p, &r_health) && get) {
        plain(r, 200, &ct_plain, &b_ok);
        probe_ok = 1;
    } else if (path_is_ci(p, &r_heartbeat) && get) {
        /* Healthy: the service is not on its way down, and the last
         * self-test did not fail - LibreOffice converted the test's
         * documents in its sandbox when it was last asked to
         * (app_selftest; the service asks at every start). Until the
         * first test has finished the answer is OK: nothing is known to
         * be wrong, and a server that has just been started is not taken
         * out of service for the time its test takes. The address is the
         * one the monitoring of the first installation asks for; like the
         * .aspx addresses it is taken in any spelling of upper and lower
         * case. */
        if (plat_stopping()) {
            plain(r, 503, &ct_plain, &b_stopping);
        } else if (__atomic_load_n(&g_selftest_failed, __ATOMIC_RELAXED)) {
            plain(r, 503, &ct_plain, &b_failed);
        } else {
            plain(r, 200, &ct_plain, &b_healthy);
            probe_ok = 1;
        }
    } else if (path_is(p, &r_view)) {
        h_view(r);
    } else if (path_is(p, &r_edit)) {
        h_edit(r);
    } else if (path_is(p, &r_present)) {
        h_present(r);
    } else if (path_is(p, &r_attend)) {
        h_attend(r);
    } else if ((path_is(p, &r_root) || path_is_ci(p, &r_generate)) && get) {
        h_start(r);
    } else if (path_is_ci(p, &r_op_view) && get) {
        h_viewer(r, 0);
    } else if (path_is_ci(p, &r_op_embed) && get) {
        h_viewer(r, 1);
    } else if (str$position(p, &r_static, NULL) == 1 && get) {
        /* /oo/static/[<version>/]<name>: the name is what follows the last
         * slash; "current" if exactly this build's version stands between
         * (see ASSET and asset_cache) */
        struct dsc$descriptor name, mid;
        int cut = dsc_rposition(p, '/'), current;
        dsc_part(&name, p, (size_t) cut, DSC_MAX);
        dsc_part(&mid, p, r_static.dsc$w_length, (size_t) cut - r_static.dsc$w_length);
        current = str$compare_eql(&mid, &r_this_build) == 0;
        if (path_is(&name, &n_css)) h_static(r, 0, current);
        else if (path_is(&name, &n_js)) h_static(r, 1, current);
        else if (path_is(&name, &n_editor_js)) h_asset(r, web_editor_js, sizeof web_editor_js, &ct_js, current);
        else if (path_is(&name, &n_editor_css)) h_asset(r, web_editor_css, sizeof web_editor_css, &ct_css, current);
        else if (path_is(&name, &n_slides_js)) h_asset(r, web_slides_js, sizeof web_slides_js, &ct_js, current);
        else if (path_is(&name, &n_logo)) h_asset(r, systime_logo_png, sizeof systime_logo_png, &ct_png, current);
        else if (path_is(&name, &n_favicon)) h_asset(r, favicon_ico, sizeof favicon_ico, &ct_ico, current);
        else page(r, 404, &t_not_found, &m_nothing);
    } else if (path_is(p, &r_favicon) && get) {
        /* where browsers look for an icon without being told */
        h_asset(r, favicon_ico, sizeof favicon_ico, &ct_ico, 0);
    } else if (str$position(p, &r_sessions, NULL) == 1 && p->dsc$w_length > 6 + SID_LEN &&
               p->dsc$a_pointer[6 + SID_LEN] == '/') {
        /* /oo/s/<43-character id>/<verb> : the viewer PDF, the editor's
         * load/tile/input/save/close/events, and the broadcast slide/state */
        struct dsc$descriptor id, tail;
        dsc_part(&id, p, 6, SID_LEN);
        dsc_part(&tail, p, 6 + SID_LEN, DSC_MAX);
        if (path_is(&tail, &r_pdf) && get) {
            h_document(r, &id);
        } else {
            session *es = sess_get(&id);
            if (!es) {
                page(r, 404, &t_not_found, &m_nothing);
            } else if (es->reading) {
                /* A reading view: the document is shown, its text can be
                 * selected and copied (from 0.30.620), and nothing else of
                 * an editor's reaches it - input only of the kind that
                 * selects (input_event), no paste, no values, no save;
                 * those addresses do not exist for it. Its own: where the
                 * pages are, and the PDF view, to which its page turns
                 * when the document could not be opened (editor.js).
                 * A presentation's readers share one view (doc_attach),
                 * and nothing of theirs reaches it: no input, no
                 * selection, no pages - slides.js asks for none. A
                 * workbook's reader has the area and the headers of the
                 * grid (client), which a text's has not, and no pages. */
                if (path_is(&tail, &r_e_tile) && get) edit_call(r, es, h_edit_tile);
                else if (path_is(&tail, &r_e_events) && get) edit_call(r, es, h_edit_events);
                else if (path_is(&tail, &r_e_load) && r->method == M_POST) h_edit_load(r, es);
                else if (!es->slides && !es->book && path_is(&tail, &r_r_pages) && get)
                    edit_call(r, es, h_read_pages);
                else if (es->book && path_is(&tail, &r_e_client) && r->method == M_POST)
                    edit_call(r, es, h_edit_client);
                else if (!es->slides && path_is(&tail, &r_e_input) && r->method == M_POST)
                    edit_call(r, es, h_edit_input);
                else if (!es->slides && path_is(&tail, &r_e_seltext) && get) edit_call(r, es, h_edit_seltext);
                else if (path_is(&tail, &r_e_close) && r->method == M_POST) h_edit_close(r, es);
                else if (path_is(&tail, &r_r_pdfview) && get) frame_page(r, es);
                /* a presentation in a meeting: the slide the presenter
                 * shows (h_bcast_slide, h_bcast_state) */
                else if (es->broadcast && path_is(&tail, &r_b_state) && get) h_bcast_state(r, es);
                else if (es->broadcast && path_is(&tail, &r_b_slide) && r->method == M_POST) h_bcast_slide(r, es);
                else page(r, 404, &t_not_found, &m_nothing);
                routine = edit_routine(r, es, &tail);
                sess_put(es);
            } else if (es->editing) {
                if (path_is(&tail, &r_e_tile) && get) edit_call(r, es, h_edit_tile);
                else if (path_is(&tail, &r_e_events) && get) edit_call(r, es, h_edit_events);
                else if (path_is(&tail, &r_e_load) && r->method == M_POST) h_edit_load(r, es);
                else if (path_is(&tail, &r_e_input) && r->method == M_POST) edit_call(r, es, h_edit_input);
                else if (path_is(&tail, &r_e_paste) && r->method == M_POST) edit_call(r, es, h_edit_paste);
                else if (path_is(&tail, &r_e_seltext) && get) edit_call(r, es, h_edit_seltext);
                else if (path_is(&tail, &r_e_lists) && get) edit_call(r, es, h_edit_lists);
                else if (path_is(&tail, &r_e_client) && r->method == M_POST) edit_call(r, es, h_edit_client);
                else if (path_is(&tail, &r_r_pages) && get) edit_call(r, es, h_read_pages);
                else if (path_is(&tail, &r_e_save) && r->method == M_POST) edit_call(r, es, h_edit_save);
                else if (path_is(&tail, &r_e_close) && r->method == M_POST) h_edit_close(r, es);
                else page(r, 404, &t_not_found, &m_nothing);
                routine = edit_routine(r, es, &tail);
                sess_put(es);
            } else if (es->broadcast) {
                /* a meeting's page that shows the PDF (no reading view on
                 * this server): the slide, the state, and close, which
                 * leaves the show (h_edit_close) */
                if (path_is(&tail, &r_b_state) && get) h_bcast_state(r, es);
                else if (path_is(&tail, &r_b_slide) && r->method == M_POST) h_bcast_slide(r, es);
                else if (path_is(&tail, &r_e_close) && r->method == M_POST) h_edit_close(r, es);
                else page(r, 404, &t_not_found, &m_nothing);
                sess_put(es);
            } else {
                sess_put(es);
                page(r, 404, &t_not_found, &m_nothing);
            }
        }
    } else if (!get && r->method != M_POST) {
        rq_hdr(r, &hn_allow, &hv_methods);
        page(r, 405, &t_method, &m_method);
    } else {
        page(r, 404, &t_not_found, &m_nothing);
    }

    if (r->oom || r->out.failed) {
        /* a half-built response is never sent */
        int i;
        if (r->done) { r->done(r->done_arg); r->done = NULL; }
        for (i = 0; i < r->nh; i++) { str$free1_dx(&r->hname[i]); str$free1_dx(&r->hval[i]); }
        r->nh = 0;
        str$free1_dx(&r->file);
        buf_free(&r->out);
        r->oom = 0;
        plain(r, 500, &ct_plain, &b_internal);
    }
    common_headers(r);
    /* Every request has its line in the log - except a probe that was
     * answered "OK". A monitor asks every few seconds, and thousands of
     * identical lines a day bury the ones that say something. A probe that
     * is told anything else is logged like every other request. The same
     * holds for an editor's routine requests: counted, and summed up in
     * one line when the editor leaves (edit_summary). */
    if (!(probe_ok && r->status == 200) && !routine) log_request(r);
}

/* ======================================================================== */

/* Five switches take away something the server otherwise guarantees. Two
 * exist for the test suite, which has no TLS and runs its WOPI host on the
 * same machine; three for the case that LibreOffice does not run inside part
 * of the sandbox. Each is a single registry value, and each used to be read
 * without a word: a value left behind after a test, or set by someone who
 * should not have, made a start look like any other. Now every start says
 * so, for as long as the value is there - as warnings, which on Windows
 * also reach the Event Log (plat_log), where monitoring looks. The texts
 * use the names of the registry values, because that is what has to be
 * removed. */
static void warn_weakened(const config *c)
{
    static const $DESCRIPTOR(m_http, "AllowHttp is set: ExternalUrl and WOPI hosts may use plain http, so access "
                                     "tokens and documents can cross the network unencrypted. This is a test "
                                     "switch; remove the value on a production server.");
    static const $DESCRIPTOR(m_loop, "AllowLoopbackHosts is set: addresses of this machine itself (127.0.0.0/8, "
                                     "::1) are accepted for WOPI hosts and documents. This is a test switch; "
                                     "remove the value on a production server.");
    static const $DESCRIPTOR(m_lowil, "SandboxLowIntegrity is 0: LibreOffice runs at the integrity level of the "
                                      "service, so a document that takes it over can write wherever the service "
                                      "account can. Set the value back to 1 unless LibreOffice fails without it.");
    static const $DESCRIPTOR(m_mitig, "SandboxMitigations is 0: LibreOffice runs without the process mitigation "
                                      "policies and without the child process policy. Set the value back to 1 "
                                      "unless LibreOffice fails without it.");
    static const $DESCRIPTOR(m_sids, "SandboxRestrictedSids is 0: LibreOffice can read whatever the service "
                                     "account can - the log, the documents of other conversions, the memory of "
                                     "other workers. Set the value back to 1 unless LibreOffice fails without it.");
    if (c->allow_http) plat_log(LOG_WARN, &m_http);
    if (c->allow_loopback) plat_log(LOG_WARN, &m_loop);
    if (!c->sandbox_lowil) plat_log(LOG_WARN, &m_lowil);
    if (!c->sandbox_mitigations) plat_log(LOG_WARN, &m_mitig);
    if (!c->sandbox_sids) plat_log(LOG_WARN, &m_sids);
}

int app_start(config *c, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(zone_name, "WOPI$GLOBAL");
    static const $DESCRIPTOR(m_zone, "cannot create the global memory zone");
    static const $DESCRIPTOR(m_sessions, "cannot allocate the session table");
    static const $DESCRIPTOR(m_discovery, "cannot build the discovery document (proof keys unavailable?)");
    g_cfg = c;
    /* first of all, so that the warnings are in the log even if the start
     * fails further down */
    warn_weakened(c);
    g_zone = app_new_zone(&zone_name);
    if (!g_zone) {
        str$copy_dx(err, &m_zone);
        return 0;
    }
    plat_mutex_init(&g_disc_mtx);
    buf_init(&g_disc, g_zone, 4 * MB);
    /* the edit and broadcast tables' locks are created here, while the
     * service is still single-threaded; created on first use, two first
     * opens on two threads could each initialise the same mutex */
    docs_init();
    if (c->editing) lock_key_load(c);
    if (!g_shows_ready) { plat_mutex_init(&g_shows_mtx); g_shows_ready = 1; }
    gate_init(c);
    if (!sess_start(c, g_zone)) {
        str$copy_dx(err, &m_sessions);
        return 0;
    }
    sess_set_free_hook(app_session_free);
    if (!build_discovery()) {
        str$copy_dx(err, &m_discovery);
        return 0;
    }
    return 1;
}

void app_tick(void)
{
    static const $DESCRIPTOR(m_evicted, "Online Viewer sessions replaced by newer ones in the last minute: ");
    static const $DESCRIPTOR(m_hint, " (their share of MaxSessions was full)");
    static const $DESCRIPTOR(m_away, "requests asked to come back because the server was busy preparing "
                                     "documents, in the last minute: ");
    static const $DESCRIPTOR(m_away_hint, " (documents are prepared by at most Threads - 2 requests at a time, "
                                          "half of them for the Online Viewers)");
    unsigned n;
    sess_sweep();
    /* the same for the gate: how often it was closed tells whether Threads
     * is small for this server's load, or somebody is leaning on it */
    plat_lock(&g_gate_mtx);
    n = g_turned_away;
    g_turned_away = 0;
    plat_unlock(&g_gate_mtx);
    if (n) {
        $DESCRIPTOR_D(line);
        str$copy_dx(&line, &m_away);
        dsc_append_u64(&line, n);
        str$append(&line, &m_away_hint);
        plat_log(LOG_WARN, &line);
        str$free1_dx(&line);
    }
    /* One line a minute at most, however many there were: under a flood of
     * viewer requests this is the trace it leaves; a steady trickle means
     * the table is small for the use made of the viewers. */
    n = sess_take_evicted();
    if (n) {
        $DESCRIPTOR_D(line);
        /* a log line: its STR$ status is not checked (see dsc.h) */
        str$copy_dx(&line, &m_evicted);
        dsc_append_u64(&line, n);
        str$append(&line, &m_hint);
        plat_log(LOG_WARN, &line);
        str$free1_dx(&line);
    }
}

void app_stop(void)
{
    /* edit sessions stop their workers on the way out, but skip the host
     * unlock (the process is ending; the lock expires on the host) */
    g_shutting_down = 1;
    sess_stop();
    buf_free(&g_disc);
}
