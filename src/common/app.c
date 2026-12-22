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
 *   below /oo/s/<session>/, for a OneNote view (POST /oo/onenote):
 *   GET  view.html, s<n>.html     the notebook, a section's pages
 *   POST onesave                  where the view edits: changed text of a
 *                                 section, saved into it (h_onenote_save)
 *
 *   GET  /oo/static/<version>/... viewer.css, start.js, editor.css,
 *                                 editor.js, slides.js, onenote.js,
 *                                 onetags.css, the logo and the icon (ASSET)
 *   GET  /favicon.ico             the icon, where browsers look unasked
 *
 * The frame page of a view is plain HTML without any script: the document
 * is shown by the browser's own PDF viewer in an iframe. Three pages have
 * a script, each one file from this server and none inline: the start
 * page (the copy buttons; it works without), the editor frame (editor.js
 * paints the tiles LibreOffice renders and sends the input; the files of
 * that page are in web/ and get here through web_assets.h), the
 * broadcast frame (slides.js follows the presenter's slide) and, where a
 * OneNote view edits, its section pages (onenote.js).
 *
 * The /op/ paths are those of Office Online Server, so links made for one
 * keep working; IIS compares them without regard to case, and so do we.
 */
#include "app.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "dscacc.h"    /* every byte and element through its descriptor (rule 21) */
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
#include "uitext.h"
#include "selftest_docs.h"

/* The pages, scripts and pictures of web_assets.h and brand_assets.h are
 * arrays of bytes, the largest of them several times what a 32-bit
 * descriptor counts (the editor's script). Each gets a 64-bit descriptor
 * here, once, where sizeof still knows the array - and is passed and
 * appended as that descriptor from then on, never as an array's name with
 * a "sizeof" typed beside it. */
static const $DESCRIPTOR64_A(a_editor_html, web_editor_html);
static const $DESCRIPTOR64_A(a_sheet_html, web_sheet_html);
static const $DESCRIPTOR64_A(a_reader_html, web_reader_html);
static const $DESCRIPTOR64_A(a_sheetread_html, web_sheetread_html);
static const $DESCRIPTOR64_A(a_slides_html, web_slides_html);
static const $DESCRIPTOR64_A(a_deck_html, web_deck_html);
static const $DESCRIPTOR64_A(a_editor_css, web_editor_css);
static const $DESCRIPTOR64_A(a_editor_js, web_editor_js);
static const $DESCRIPTOR64_A(a_slides_js, web_slides_js);
static const $DESCRIPTOR64_A(a_onenote_js, web_onenote_js);
static const $DESCRIPTOR64_A(a_onetags_css, web_onetags_css);
static const $DESCRIPTOR64_A(a_logo_png, systime_logo_png);
static const $DESCRIPTOR64_A(a_favicon_ico, favicon_ico);
#include "lo_profile.h"
#include "oneauthor.h" /* who wrote a paragraph of OneNote, as OneNote shows it */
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
/* requests of a OneNote editing page for a session this server does not
 * have, since the last app_tick (atomic operations, no lock: counted where
 * the request is answered, taken and logged once a minute) */
static unsigned   g_one_lost;
/* requests of open editors in progress, and how many there may be: in all,
 * and for one document (gate_init). Under g_docs_mtx. */
static unsigned   g_edit_busy, g_edit_max, g_edit_doc_max;

/*
* Function: gate_init
*
* Description: Two threads stay free - one where there are four or fewer; with
*              a single thread there is nothing to keep free
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes g_edit_busy, g_edit_doc_max, g_edit_max, g_gate_mtx,
*               g_gate_ready, g_slow, g_slow_anon, g_slow_anon_max, g_slow_max
*               and g_turned_away.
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
static void gate_init(const config *c)
{
    BLK_IN(c, config);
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

/*
* Function: gate_enter
*
* Description: A place for one slow request, or 0 - never a wait (see above: a
*              waiting request holds a thread all the same). anon: a request of
*              an Online Viewer session, which also counts against the smaller
*              share. One lock around test and count, so two threads cannot
*              both take the last place; a refusal is counted for the line
*              app_tick writes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       anon       int       -               IN
*
* Side effects: Changes g_gate_mtx, g_slow, g_slow_anon and g_turned_away.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: gate_leave
*
* Description: Gives back the place at the gate that gate_enter took: one fewer
*              slow request, and one fewer anonymous one if it was (anon).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       anon       int       -               IN
*
* Side effects: Changes g_gate_mtx, g_slow and g_slow_anon.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void gate_leave(int anon)
{
    plat_lock(&g_gate_mtx);
    g_slow--;
    if (anon) g_slow_anon--;
    plat_unlock(&g_gate_mtx);
}

/*
* Function: sess_settled
*
* Description: Has a session's document been prepared - so that a request for
*              it is quick and needs no place at the gate? The question must
*              not be asked with the session's own lock (work): that is held
*              for as long as the preparation takes, and waiting for it is
*              exactly the slow thing the gate counts. Nor can it be read off
*              s->state, which convert() changes while it works. So there is a
*              flag of its own, set once when the work is over; it is read and
*              written under the gate's lock, held for a few instructions.
*              Whoever reads it as set also sees everything the preparing
*              thread wrote before it set it.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_gate_mtx.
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
static int sess_settled(session *s)
{
    BLK_IN(s, session);
    int v;
    plat_lock(&g_gate_mtx);
    v = s->settled;
    plat_unlock(&g_gate_mtx);
    return v;
}

/*
* Function: sess_settle
*
* Description: Marks the session s as settled - its first request has been
*              answered - under the gate's lock, which also guards the counts
*              the gate keeps per session.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_gate_mtx.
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
static void sess_settle(session *s)
{
    BLK_IN(s, session);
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

/* a text of the catalog in the language of r's response (uitext.h) */
#define T(r, id) ui_text(rq_lang(r), (id))

/* ---- constants used by several handlers -------------------------------- */
/* response headers */
static const $DESCRIPTOR(hn_cache, "Cache-Control");
static const $DESCRIPTOR(hn_csp, "Content-Security-Policy");
static const $DESCRIPTOR(hn_allow, "Allow");
static const $DESCRIPTOR(hv_no_store, "no-store");
/* content types */
static const $DESCRIPTOR(ct_html, "text/html; charset=utf-8");
static const $DESCRIPTOR(ct_plain, "text/plain; charset=utf-8");
static const $DESCRIPTOR(ct_css, "text/css; charset=utf-8");
static const $DESCRIPTOR(ct_js, "text/javascript; charset=utf-8");
/* the body class of message pages */
static const $DESCRIPTOR(cls_msg, "msg");
/* pieces */
static const $DESCRIPTOR(k_sep, ": ");
static const $DESCRIPTOR(k_path_sep, PLAT_SEP);

/* ======================================================================== */
/* request object                                                           */

/*
* Function: rq_begin
*
* Description: Makes r a new request in the zone zone: status 500 until a
*              handler sets another, no content type, no headers, an empty
*              response body, no file to send, nothing to call when the
*              response has gone, and the start time for the log line. The
*              platform fills in the request's own data (method, path, headers,
*              body) after this call.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          rq *          -               OUT
*       zone       unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void rq_begin(rq *r, unsigned int zone)
{
    int i;
    blk_init(&r->blk, rq_BID, sizeof *r);
    r->zone = zone;
    r->status = 500;
    dsc_init(&r->ctype);
    r->nh = 0;
    for (i = 0; i < RQ_NHDR; i++) {
        dsc_init(rq_hname(r, i));
        dsc_init(rq_hval(r, i));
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
    r->lang = -1;
    /* the platform fills these in after this call; a structure that comes
     * from a zone holds whatever was there before */
    r->header = NULL;
    r->header_at = NULL;
}

/*
* Function: rq_end
*
* Description: The end of a request, on every path: the handler's own clean-up
*              first (done), then everything the request allocated. The scratch
*              strings of the pool and the header strings are class D strings
*              and are given back to STR$ one by one; the next request on this
*              thread starts with none.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Calls r->done, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void rq_end(rq *r)
{
    int i;
    if (r->done) r->done(r->done_arg);
    r->done = NULL;
    for (i = 0; i < r->nds; i++) str$free1_dx(rq_pool_at(r, i));
    r->nds = 0;
    for (i = 0; i < RQ_NHDR; i++) {
        str$free1_dx(rq_hname(r, i));
        str$free1_dx(rq_hval(r, i));
    }
    r->nh = 0;
    str$free1_dx(&r->ctype);
    str$free1_dx(&r->file);
    str$free1_dx(&r->spare);
    str$free1_dx(&r->ref);
    buf_free(&r->out);
}

/*
* Function: rq_lang
*
* Description: The language the texts of r's response are in: the one its
*              browser asks for first among those there are (Accept-Language,
*              every line of it; uitext.c, ui_pick), else English. Read once,
*              then kept in r.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Calls r->header_at, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*
* Copyright: (C) Bruli, 2026
*
*/
int rq_lang(rq *r)
{
    static const $DESCRIPTOR(hn_accept_language, "Accept-Language");
    if (r->lang < 0) {
        ui_choice c;
        struct dsc$descriptor line;
        unsigned nth;
        ui_choice_init(&c);
        /* a list may be spread over several lines; 16 is more than any
         * browser sends */
        for (nth = 0; nth < 16 && r->header_at && r->header_at(r, &hn_accept_language, nth, &line); nth++)
            ui_pick(&c, &line);
        r->lang = ui_choice_lang(&c);
    }
    return r->lang;
}

/*
* Function: rq_ref
*
* Description: the request's reference, created on first use; empty only if the
*              system has no randomness to give
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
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
const struct dsc$descriptor *rq_ref(rq *r)
{
    if (!r->ref.dsc$w_length) wopi_corr_new(&r->ref);
    return &r->ref;
}

/*
* Function: rq_dsc
*
* Description: A new empty class D string from the request's pool, given back
*              when the request ends. When the pool is used up, the request is
*              marked out of memory (it ends with 500) and a spare string is
*              returned, so that callers need not test for NULL.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
struct dsc$descriptor *rq_dsc(rq *r)
{
    if (r->nds == RQ_NDS) {
        /* a programming error, not an attack: no request needs this many
         * strings. The request finishes with a 500. */
        r->oom = 1;
        str$free1_dx(&r->spare);
        return &r->spare;
    }
    dsc_init(rq_pool_at(r, r->nds));
    return rq_pool_at(r, r->nds++);
}

/*
* Function: rq_dsc_mark
*
* Description: How many strings the request r has taken from its pool (rq_dsc):
*              the mark that rq_dsc_release gives the ones taken after it back
*              to.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a request that works in turns gives the strings of a turn back
*
* Copyright: (C) Bruli, 2026
*
*/
static int rq_dsc_mark(const rq *r)
{
    return r->nds;
}

/*
* Function: rq_dsc_release
*
* Description: Gives the strings the request r took from its pool since mark
*              (rq_dsc_mark) back to it: they are freed, and the pool has their
*              places again. For a request that works in turns - sections read
*              ahead, onenote_tints - and would otherwise use the pool up;
*              whoever calls it holds none of those strings any more. A mark
*              that is none - below nothing, or past what has been taken -
*              gives nothing back.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*       mark       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a request that works in turns gives the strings of a turn back
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void rq_dsc_release(rq *r, int mark)
{
    int i;
    /* only what was taken since: a mark that is none (below nothing, past
     * what is taken) gives nothing back */
    if (mark >= 0 && mark < r->nds) {
        for (i = mark; i < r->nds; i++) str$free1_dx(rq_pool_at(r, i));
        r->nds = mark;
    }
}

/*
* Function: rq_hdr
*
* Description: One response header, copied: the caller's strings may be scratch
*              that is gone before the response is sent. No room or no memory
*              sets r->oom, and the request then ends in a 500 - a response
*              that silently lacks a header (a Content-Security-Policy, a cache
*              rule) is worse than none.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or
*               value are not a valid descriptor.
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
void rq_hdr(rq *r, const struct dsc$descriptor *name, const struct dsc$descriptor *value)
{
    DSC_IN(name);
    DSC_IN(value);
    if (r->nh == RQ_NHDR) { r->oom = 1; return; }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(rq_hname(r, r->nh), name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(rq_hval(r, r->nh), value)))
        r->oom = 1;
    r->nh++;
}

/*
* Function: set_ctype
*
* Description: Sets the Content-Type of the response to ct. A failure marks the
*              request out of memory, which ends it with 500.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       ct         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct is not a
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
static void set_ctype(rq *r, const struct dsc$descriptor *ct)
{
    DSC_IN(ct);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&r->ctype, ct))) r->oom = 1;
}

/*
* Function: app_new_zone
*
* Description: A vmsrt zone with a name (the name is what a zone report shows),
*              0 if none could be made. Every request thread and every
*              long-lived owner of memory gets its own, so what one forgets is
*              given back with its zone and a damaged block is found in the
*              zone it belongs to (dsc.h, "Memory").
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
unsigned int app_new_zone(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    unsigned int z = 0;
    if (!$VMS_STATUS_SUCCESS(lib$create_vm_zone(&z, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                name, NULL, NULL)))
        return 0;
    return z;
}

/* ======================================================================== */
/* responses                                                                */

/*
* Function: common_headers
*
* Description: Adds the headers every response carries: X-Content-Type-Options
*              nosniff, Referrer-Policy no-referrer and, behind https,
*              Strict-Transport-Security. A response whose texts were chosen by
*              the browser's languages (rq_lang was asked) says so with Vary:
*              Accept-Language.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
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
static void common_headers(rq *r)
{
    static const $DESCRIPTOR(hn_nosniff, "X-Content-Type-Options");
    static const $DESCRIPTOR(hv_nosniff, "nosniff");
    static const $DESCRIPTOR(hn_referrer, "Referrer-Policy");
    static const $DESCRIPTOR(hv_referrer, "no-referrer");
    static const $DESCRIPTOR(hn_hsts, "Strict-Transport-Security");
    static const $DESCRIPTOR(hv_hsts, "max-age=31536000");
    static const $DESCRIPTOR(hn_vary, "Vary");
    static const $DESCRIPTOR(hv_vary_lang, "Accept-Language");
    rq_hdr(r, &hn_nosniff, &hv_nosniff);
    rq_hdr(r, &hn_referrer, &hv_referrer);
    if (g_cfg->ext.https) rq_hdr(r, &hn_hsts, &hv_hsts);
    /* The same address gives another page to a browser that asks for
     * another language. Most pages are not kept by anyone (no-store), but
     * a proxy that keeps what it may - a start page, an error page - must
     * not hand the German one to the next who asks in French. */
    if (r->lang >= 0) rq_hdr(r, &hn_vary, &hv_vary_lang);
}

/*
* Function: html_headers_anc
*
* Description: HTML pages: no script at all, styles only from our own file,
*              frames only from our own origin (the PDF). frame-ancestors is
*              checked against every ancestor: the frame page sits in the
*              host's page, pages inside our iframe sit in our frame page
*              within the host's page - hence 'self' plus anc: the allowed
*              hosts (WOPI), or those plus the Online Viewer hosts.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       anc        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if anc is not a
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
static void html_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    DSC_IN(anc);
    static const $DESCRIPTOR(csp_head, "default-src 'none'; style-src 'self'; img-src 'self'; "
                                       "frame-src 'self'; base-uri 'none'; form-action 'none'; "
                                       "frame-ancestors 'self' ");
    struct dsc$descriptor *csp = rq_dsc(r);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, anc, DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

/*
* Function: ancestors_for
*
* Description: The frame-ancestors list for the session s: the WOPI hosts' for
*              a WOPI session, the viewer hosts' for a viewer session.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static const struct dsc$descriptor *ancestors_for(const session *s)
{
    BLK_IN(s, session);
    return s->kind == SK_WOPI ? &g_cfg->frame_ancestors : &g_cfg->viewer_ancestors;
}

/*
* Function: edit_headers_anc
*
* Description: the editor frame: like html_headers_anc, but it has a script
*              (editor.js) and that script fetches tiles and posts input to our
*              own origin, so script-src and connect-src 'self' are added. No
*              inline script, as on the start page, so any markup that slipped
*              through escaping still cannot run.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       anc        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if anc is not a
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
static void edit_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    DSC_IN(anc);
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
* Function: bcast_headers_anc
*
* Description: The broadcast frame differs from the editor frame in one way: it
*              shows the converted PDF in a same-origin <iframe>, so it needs
*              frame-src 'self'. The editor paints tiles onto a canvas and
*              never frames anything, which is why edit_headers_anc keeps
*              frame-src at the default-src 'none' default. Giving the
*              broadcast frame its own policy avoids loosening the editor's.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       anc        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if anc is not a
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
static void bcast_headers_anc(rq *r, const struct dsc$descriptor *anc)
{
    DSC_IN(anc);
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
* Function: start_headers
*
* Description: The start page: the one page with a script (the copy buttons),
*              from our own origin only - no inline script, so markup that
*              slipped through escaping still could not run any. Its form
*              submits only to itself, and no other site may frame it (a framed
*              form invites clickjacking).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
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
static void start_headers(rq *r)
{
    static const $DESCRIPTOR(csp, "default-src 'none'; style-src 'self'; script-src 'self'; "
                                  "img-src 'self'; form-action 'self'; base-uri 'none'; "
                                  "frame-ancestors 'none'");
    rq_hdr(r, &hn_csp, &csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    set_ctype(r, &ct_html);
}

/*
* Function: page_head
*
* Description: The start of every HTML page the server writes itself. The title
*              is the only text in it that can come from outside (a file name),
*              so it is the one piece that goes through buf_append_esc; cls is
*              always one of the server's own class constants. Only the start
*              page asks for the script (and only where its form is on); every
*              other page is sent without one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       lang       int               -               IN
*       title      dsc$descriptor *  const           IN
*       cls        dsc$descriptor *  const           IN
*       script     int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title or cls
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static void page_head(buf *b, int lang, const struct dsc$descriptor *title, const struct dsc$descriptor *cls,
                      int script)
{
    BLK_IN(b, buf);
    DSC_IN(title);
    DSC_IN(cls);
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"");
    static const $DESCRIPTOR(h_rtl, "\" dir=\"rtl");
    static const $DESCRIPTOR(h_head, "\"><head><meta charset=\"utf-8\">"
                                     "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                                     "<title>");
    static const $DESCRIPTOR(h_css, "</title><link rel=\"icon\" href=\"" ASSET("favicon.ico") "\" "
                                    "type=\"image/x-icon\">"
                                    "<link rel=\"stylesheet\" href=\"" ASSET("viewer.css") "\">");
    static const $DESCRIPTOR(h_script, "<script src=\"" ASSET("start.js") "\" defer></script>");
    static const $DESCRIPTOR(h_body, "</head>\n<body class=\"");
    static const $DESCRIPTOR(h_body_end, "\">\n");
    /* the language of the texts, and the direction it is written in */
    buf_append(b, &h_open);
    buf_append(b, ui_tag(lang));
    if (ui_rtl(lang)) buf_append(b, &h_rtl);
    buf_append(b, &h_head);
    buf_append_esc(b, title);
    buf_append(b, &h_css);
    if (script) buf_append(b, &h_script);
    buf_append(b, &h_body);
    buf_append(b, cls);
    buf_append(b, &h_body_end);
}

/* a page with a message: errors, and the result of a failed conversion;
 * anc: who may embed it (see html_headers_anc) */
/*
* Function: page_ref
*
* Description: The line under a message that lets an administrator find its
*              cause: the request's reference, if the request has one. The page
*              itself stays as general as before - what exactly went wrong is
*              in the log line with the same reference, and nowhere a visitor
*              can read it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       lang       int               -               IN
*       ref        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ref is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static void page_ref(buf *b, int lang, const struct dsc$descriptor *ref)
{
    BLK_IN(b, buf);
    DSC_IN(ref);
    static const $DESCRIPTOR(p_a, "<p class=\"ref\">");
    static const $DESCRIPTOR(p_b, "</p>");
    if (!ref->dsc$w_length) return;
    buf_append(b, &p_a);
    ui_put(b, lang, UI_PAGE_REF_HTML, ref, NULL, NULL);
    buf_append(b, &p_b);
}

/*
* Function: page_anc
*
* Description: A page of a title and one message, with the frame-ancestors the
*              caller names (a page shown inside a host's frame must allow that
*              host, an error before the host is known must not). Both texts
*              are escaped: a message may quote what was requested.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               OUT
*       status     int               -               IN
*       title      dsc$descriptor *  const           IN
*       msg        dsc$descriptor *  const           IN
*       anc        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title, msg
*               or anc are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void page_anc(rq *r, int status, const struct dsc$descriptor *title, const struct dsc$descriptor *msg,
                     const struct dsc$descriptor *anc)
{
    DSC_IN(title);
    DSC_IN(msg);
    DSC_IN(anc);
    static const $DESCRIPTOR(p_h1, "<main><h1>");
    static const $DESCRIPTOR(p_p, "</h1><p>");
    static const $DESCRIPTOR(p_p_end, "</p>");
    static const $DESCRIPTOR(p_end, "</main>\n</body></html>\n");
    r->status = status;
    html_headers_anc(r, anc);
    page_head(&r->out, rq_lang(r), title, &cls_msg, 0);
    buf_append(&r->out, &p_h1);
    buf_append_esc(&r->out, title);
    buf_append(&r->out, &p_p);
    buf_append_esc(&r->out, msg);
    buf_append(&r->out, &p_p_end);
    page_ref(&r->out, rq_lang(r), &r->ref);
    buf_append(&r->out, &p_end);
}

/*
* Function: page
*
* Description: An HTML message page (title and msg) with the status status,
*              framed by the configured frame-ancestors (see page_anc).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               OUT
*       status     int               -               IN
*       title      dsc$descriptor *  const           IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void page(rq *r, int status, const struct dsc$descriptor *title, const struct dsc$descriptor *msg)
{
    DSC_IN(title);
    DSC_IN(msg);
    page_anc(r, status, title, msg, &g_cfg->frame_ancestors);
}

/*
* Function: gate_busy_page
*
* Description: What a request gets that found no place at the gate: a page that
*              says so, and the request to the browser to come back - the
*              "Refresh" header (the HTML standard defines it beside <meta
*              http-equiv="refresh">, and browsers honoured it long before
*              that), not a script: these pages run none. Status 200 like the
*              other pages shown inside the frame: a 503 for one document must
*              not make a load balancer in front take the whole server for
*              down.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               OUT
*       anc        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if anc is not a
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
static void gate_busy_page(rq *r, const struct dsc$descriptor *anc)
{
    DSC_IN(anc);
    static const $DESCRIPTOR(hn_refresh, "Refresh");
    static const $DESCRIPTOR(hv_refresh, "5");
    static const $DESCRIPTOR(p_main, "<main><p>");
    static const $DESCRIPTOR(p_end, "</p></main>\n</body></html>\n");
    r->status = 200;
    html_headers_anc(r, anc);
    rq_hdr(r, &hn_refresh, &hv_refresh);
    page_head(&r->out, rq_lang(r), T(r, UI_PAGE_WAIT_TITLE), &cls_msg, 0);
    buf_append(&r->out, &p_main);
    ui_put(&r->out, rq_lang(r), UI_PAGE_WAIT_TEXT, NULL, NULL, NULL);
    buf_append(&r->out, &p_end);
}

/*
* Function: plain
*
* Description: A response of the content type ctype with body as it is, not to
*              be cached (Cache-Control: no-store).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               OUT
*       status     int               -               IN
*       ctype      dsc$descriptor *  const           IN
*       body       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ctype or
*               body are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void plain(rq *r, int status, const struct dsc$descriptor *ctype, const struct dsc$descriptor *body)
{
    DSC_IN(ctype);
    DSC_IN(body);
    r->status = status;
    set_ctype(r, ctype);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, body);
}

/*
* Function: log_detail
*
* Description: log a problem; the detail goes to the log, never to the browser
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       what       dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what or
*               detail are not a valid descriptor.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_detail(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail)
{
    DSC_IN(what);
    DSC_IN_OPT(detail);
    $DESCRIPTOR_D(line);
    /* a log line: its STR$ status is not checked (see dsc.h) */
    if (detail && detail->dsc$w_length)
        str$concat(&line, what, &k_sep, detail, DSC_END);
    else
        str$copy_dx(&line, what);
    plat_log(level, &line);
    str$free1_dx(&line);
}

/*
* Function: line_ref
*
* Description: " [ref <id>]" at the end of a log line, if there is an id
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       ref        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line or ref
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void line_ref(struct dsc$descriptor *line, const struct dsc$descriptor *ref)
{
    DSC_IN(line);
    DSC_IN_OPT(ref);
    static const $DESCRIPTOR(k_a, " [ref ");
    static const $DESCRIPTOR(k_b, "]");
    if (ref && ref->dsc$w_length) str$concat(line, line, &k_a, ref, &k_b, DSC_END);
}

/*
* Function: log_ref_corr
*
* Description: a line with the given reference, which may be NULL or empty (a
*              save on the way out of a session belongs to no request)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       what       dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  const           IN
*       corr       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what, detail
*               or corr are not a valid descriptor.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_ref_corr(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail,
                         const struct dsc$descriptor *corr)
{
    DSC_IN(what);
    DSC_IN(detail);
    DSC_IN_OPT(corr);
    $DESCRIPTOR_D(line);
    str$concat(&line, what, detail, DSC_END);
    line_ref(&line, corr);
    plat_log(level, &line);
    str$free1_dx(&line);
}

/*
* Function: log_ref
*
* Description: The same for a problem a request ran into: the line ends with
*              the request's reference, which the error page shows (page_ref).
*              A message "the document could not be displayed" on a user's
*              screen and the reason in this log are otherwise only linked by
*              the time of day.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       level      int               -               IN
*       what       dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what or
*               detail are not a valid descriptor.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_ref(rq *r, int level, const struct dsc$descriptor *what, const struct dsc$descriptor *detail)
{
    DSC_IN(what);
    DSC_IN_OPT(detail);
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
* Function: log_wopi
*
* Description: A WOPI call that failed, in one line:
*                <what>: <reason> (HTTP <status> from <origin>); host says: ...;
*                answered by <machine> [ref <id>]
*              origin is the host that was asked - several can be allowed, and
*              the name says which farm to look at. The id is the
*              X-WOPI-CorrelationId that was sent (t->corr): the host's log has
*              the request under it. Whatever the host put into its headers is
*              in the line as text; plat_log() sees to it that it stays one
*              line.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       what       dsc$descriptor *  const           IN
*       reason     dsc$descriptor *  const           IN
*       status     int               -               IN
*       src        url_t *           const           IN
*       t          wopi_trace *      const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what or
*               reason are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if src is not a
*               valid url_t or t is not a valid wopi_trace.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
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
static void log_wopi(int level, const struct dsc$descriptor *what, const struct dsc$descriptor *reason,
                     int status, const url_t *src, const wopi_trace *t)
{
    DSC_IN(what);
    DSC_IN_OPT(reason);
    BLK_IN(src, url_t);
    BLK_IN(t, wopi_trace);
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
* Function: edit_refusal
*
* Description: Why a document a host asked to have edited is not edited here:
*              each condition of the edit launch (launch, can_edit) that does
*              not hold, in words a user can read - "; " between them - into
*              out. A host that asks for editing and gets a view is otherwise a
*              riddle on both sides: the user sees a document they cannot
*              change, and the log said only "POST /oo/edit 200". The words go
*              into the bar of the view and, with the values of CheckFileInfo
*              they come from, into the log (launch).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          cfi *             const           IN
*       ext        dsc$descriptor *  const           IN
*       lang       int               -               IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext or out
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if f is not a
*               valid cfi.
*               Can give the memory of out back (it is empty then).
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
static void edit_refusal(const cfi *f, const struct dsc$descriptor *ext, int lang, struct dsc$descriptor *out)
{
    BLK_IN(f, cfi);
    DSC_IN(ext);
    DSC_IN(out);
    static const $DESCRIPTOR(k_sep2, "; ");
    unsigned why_[7];
    struct dsc$descriptor_a why;        /* the reasons, each by its place */
    unsigned n = 0, i;
    ARR_OF(why, why_);
    if (!g_cfg->editing) arr_set_u32(&why, n++, UI_BAR_NOEDIT_OFF);
    if (!wf_editable(ext)) arr_set_u32(&why, n++, UI_BAR_NOEDIT_TYPE);
    if (!f->user_can_write) arr_set_u32(&why, n++, UI_BAR_NOEDIT_WRITE);
    if (f->read_only) arr_set_u32(&why, n++, UI_BAR_NOEDIT_READONLY);
    if (f->web_editing_disabled) arr_set_u32(&why, n++, UI_BAR_NOEDIT_WEB);
    if (!f->supports_locks) arr_set_u32(&why, n++, UI_BAR_NOEDIT_LOCKS);
    if (!f->supports_update) arr_set_u32(&why, n++, UI_BAR_NOEDIT_UPDATE);
    str$free1_dx(out);
    for (i = 0; i < n; i++) {
        if (i) str$append(out, &k_sep2);
        str$append(out, ui_text(lang, (unsigned) arr_u32(&why, i)));
    }
}

/*
* Function: edit_caps
*
* Description: the members of CheckFileInfo the edit launch looks at, as the
*              host gave them, appended to a log line: " (UserCanWrite=1
*              ReadOnly=0 ...)"
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       f          cfi *             const           IN
*       line       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if f is not a
*               valid cfi.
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
static void edit_caps(const cfi *f, struct dsc$descriptor *line)
{
    BLK_IN(f, cfi);
    DSC_IN(line);
    static const $DESCRIPTOR(k_w, " (UserCanWrite=");
    static const $DESCRIPTOR(k_ro, " ReadOnly=");
    static const $DESCRIPTOR(k_web, " WebEditingDisabled=");
    static const $DESCRIPTOR(k_l, " SupportsLocks=");
    static const $DESCRIPTOR(k_u, " SupportsUpdate=");
    static const $DESCRIPTOR(k_end, ")");
    /* static: an initialised array on the stack is a memcpy at -O0 */
    static const struct dsc$descriptor *const name_[5] = { &k_w, &k_ro, &k_web, &k_l, &k_u };
    static const $ARRAY(name, name_);
    int v_[5];
    struct dsc$descriptor_a v;          /* the values, each by its place */
    unsigned i;
    ARR_OF(v, v_);
    arr_set_int(&v, 0, f->user_can_write);
    arr_set_int(&v, 1, f->read_only);
    arr_set_int(&v, 2, f->web_editing_disabled);
    arr_set_int(&v, 3, f->supports_locks);
    arr_set_int(&v, 4, f->supports_update);
    for (i = 0; i < 5; i++) {
        str$append(line, (const struct dsc$descriptor *) arr_ptr(&name, i));
        dsc_append_u64(line, arr_int(&v, i) ? 1u : 0u);
    }
    str$append(line, &k_end);
}

/* ======================================================================== */
/* GET /hosting/discovery                                                   */

/*
* Function: build_discovery
*
* Description: Builds the discovery document (discovery_build) and puts it in
*              place of the one served so far, under the discovery's lock. 1,
*              or 0 if it could not be built - the old one then stays.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_disc and g_disc_mtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: app_reload_keys
*
* Description: proof keys were rotated: rebuild the discovery document
*
* Parameters:
*
*       None
*
* Side effects: Through build_discovery: changes g_disc and g_disc_mtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int app_reload_keys(void)
{
    return build_discovery();
}

/*
* Function: h_discovery
*
* Description: GET /hosting/discovery: the discovery document, as XML, with
*              Cache-Control no-cache (hosts keep their own copy, and the proof
*              keys can be rotated at any time). The document is copied out
*              under its lock.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               OUT
*
* Side effects: Changes g_disc_mtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_discovery(rq *r)
{
    static const $DESCRIPTOR(ct_xml, "text/xml; charset=utf-8");
    static const $DESCRIPTOR(hv_no_cache, "no-cache");
    r->status = 200;
    set_ctype(r, &ct_xml);
    /* hosts cache it themselves; keys can be rotated at any time */
    rq_hdr(r, &hn_cache, &hv_no_cache);
    plat_lock(&g_disc_mtx);
    buf_append64(&r->out, &g_disc.d);
    plat_unlock(&g_disc_mtx);
}

/* ======================================================================== */
/* POST /oo/view                                                            */

/*
* Function: form_content_type
*
* Description: 1 if the request's Content-Type is
*              application/x-www-form-urlencoded, in any case of letters and
*              with or without parameters after it; else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Calls r->header, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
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
    return ct.dsc$w_length == n || ch_at(&ct, n) == ';' || ch_at(&ct, n) == ' ';
}

/*
* Function: frame_page
*
* Description: The frame of the plain view of the session s: the page with the
*              product's bar (document name, Close, and Edit in Browser where
*              the host offers it) and the PDF of the document in an iframe
*              below it, with a message behind the iframe that shows until the
*              PDF has painted over it.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       OneNote: the frame shows view.html
*   2026-12-08  Bruli       Claude       A OneNote view that edits says so
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-19  Bruli       Claude       The OneNote editing note taken away: editing is no test any more
*
* Copyright: (C) Bruli, 2026
*
*/
static void frame_page(rq *r, const session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(cls_frame, "frame");
    static const $DESCRIPTOR(cls_embed, "frame embed");
    static const $DESCRIPTOR(f_header, "<header>" BAR_LOGO "<span class=\"doc\">");
    static const $DESCRIPTOR(f_span_end, "</span>");
    static const $DESCRIPTOR(f_brand, "<span class=\"brand\">");
    static const $DESCRIPTOR(f_close, "<a class=\"close\" href=\"");
    /* target _top: the host's page is replaced, as its Close does */
    static const $DESCRIPTOR(f_close_end, "\" target=\"_top\" rel=\"noopener noreferrer\">");
    static const $DESCRIPTOR(f_a_end, "</a>");
    /* the same for the host's edit page: the library opens the document
     * again, for editing, as Office Online's "Edit in Browser" does */
    static const $DESCRIPTOR(f_note, "<span class=\"note\">");
    static const $DESCRIPTOR(f_edit, "<a class=\"edit\" href=\"");
    static const $DESCRIPTOR(f_edit_title, "\" target=\"_top\" rel=\"noopener noreferrer\" title=\"");
    static const $DESCRIPTOR(f_title_end, "\">");
    static const $DESCRIPTOR(f_header_end, "</header>\n");
    /* the message lies behind the iframe and is visible until the PDF
     * has arrived and painted over it - no script needed */
    static const $DESCRIPTOR(f_main, "<main><p class=\"wait\">");
    static const $DESCRIPTOR(f_iframe, "</p><iframe src=\"/oo/s/");
    static const $DESCRIPTOR(f_pdf, "/view.pdf\" title=\"");
    static const $DESCRIPTOR(f_html, "/view.html\" title=\"");
    static const $DESCRIPTOR(f_end, "\"></iframe></main>\n</body></html>\n");
    buf *b = &r->out;
    struct dsc$descriptor sid;
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    html_headers_anc(r, ancestors_for(s));
    int lang = rq_lang(r);
    page_head(b, lang, &s->filename, s->embed ? &cls_embed : &cls_frame, 0);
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
            ui_put(b, lang, UI_BAR_READONLY, &s->note, NULL, NULL);
            buf_append(b, &f_span_end);
        }
        if (s->edit_url.dsc$w_length) {
            buf_append(b, &f_edit);
            buf_append_esc(b, &s->edit_url);
            buf_append(b, &f_edit_title);
            ui_put(b, lang, UI_BAR_EDIT_TIP, NULL, NULL, NULL);
            buf_append(b, &f_title_end);
            ui_put(b, lang, UI_BAR_EDIT, NULL, NULL, NULL);
            buf_append(b, &f_a_end);
        }
        if (s->close_url.dsc$w_length) {
            buf_append(b, &f_close);
            buf_append_esc(b, &s->close_url);
            buf_append(b, &f_close_end);
            ui_put(b, lang, UI_BAR_CLOSE, NULL, NULL, NULL);
            buf_append(b, &f_a_end);
        }
        buf_append(b, &f_header_end);
    }
    buf_append(b, &f_main);
    ui_put(b, lang, UI_BAR_PREPARING, NULL, NULL, NULL);
    buf_append(b, &f_iframe);
    buf_append(b, &sid);
    buf_append(b, s->onenote ? &f_html : &f_pdf);
    buf_append_esc(b, &s->filename);
    buf_append(b, &f_end);
}

/*
* Function: edit_frame_page
*
* Description: The editor frame. Its bar is written here, because it has what
*              belongs to the session: the name of the document, the address to
*              go to on "Close". What is below the bar - the ribbon, the place
*              of the document, the status bar - is the same for every document
*              and is a file of its own (web/editor.html), as are the page's
*              style sheet and its script (web/editor.css, web/editor.js;
*              web_assets.h is how they get into the program).
*
*              The session id travels in a body data attribute (it is
*              [A-Za-z0-9_-], so safe unescaped) rather than in inline script,
*              because the CSP forbids inline script. The script talks only to
*              /oo/s/<id>/... on this origin. data-product is what the page's
*              "File" tab says the program is.
*
*              A workbook gets the part of a spreadsheet instead
*              (web/sheet.html: its ribbon, the formula bar, the headers of the
*              grid, the sheet's tab), the same style sheet and script, and
*              data-kind="sheet", by which the script knows which part it has.
*              Which one is decided by the extension, as the editing of the
*              format is (wframe.h); LibreOffice's view of the file is checked
*              against it when the document is opened (doc_start).
*
*              A reading view (s->reading) is this page too, with what is below
*              its bar from web/reader.html - a ribbon with Print and the zoom,
*              the document, the status bar - and data-mode="read". Its bar is
*              the PDF view's (frame_page): the name, the library, why it is
*              read-only where it was to be edited, "Edit in browser" where it
*              can be; and Print - a link to the PDF of the document, which
*              opens in a tab of its own and works without the script.
*
*              A workbook's reading view (s->book, from 0.30.650) is the
*              spreadsheet's page with data-mode="read" and its own part
*              (web/sheetread.html: a ribbon with Copy, the zoom and Print, the
*              formula bar to look at, the grid, the sheets' tabs without "+").
*
*              A presentation that is edited (from 0.53.0) has a part of its
*              own (web/deck.html: the ribbon, the slides beside the slide, the
*              status bar) and data-kind="deck"; editor.js shows it.
*
*              A presentation's reading view (s->slides, from 0.30.640) has the
*              same bar, and below it the presentation's part (web/slides.html:
*              the slides, the slide, the arrows) with its own script
*              (web/slides.js) - the one of a meeting (broadcast_frame_page),
*              which is written for the browser of Skype for Business and asks
*              for that browser's newest mode (X-UA-Compatible) here too.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: their own page (web/deck.html)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-20  Bruli       Claude       The bar has the circles of who else is editing (people) before the status
*
* Copyright: (C) Bruli, 2026
*
*/
static void edit_frame_page(rq *r, const session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(e_body, "<header>" BAR_LOGO "<span class=\"doc\">");
    static const $DESCRIPTOR(e_span, "</span>");
    /* what is saved, and Save: in the bar, where they are seen whichever
     * tab of the ribbon is open */
    /* ... and before them, who else is editing (web/editor.js, people):
     * empty and hidden until the first poll says */
    static const $DESCRIPTOR(e_tools, "<span class=\"tools\"><span id=\"people\" class=\"people\" hidden></span>"
        "<span id=\"status\" role=\"status\"></span><button id=\"b-save\" type=\"button\" title=\"");
    static const $DESCRIPTOR(e_tools_mid, "\">");
    static const $DESCRIPTOR(e_tools_end, "</button></span>");
    static const $DESCRIPTOR(e_close, "<a class=\"close\" href=\"");
    static const $DESCRIPTOR(e_close_end, "\" target=\"_top\" rel=\"noopener noreferrer\">");
    static const $DESCRIPTOR(e_a_end, "</a>");
    static const $DESCRIPTOR(e_header_end, "</header>\n");
    /* the texts the script shows (messages, the status, the labels it
     * makes), as data the script reads: a script element of a type that
     * is not run, so the page's policy, which runs no inline script, is
     * kept (edit_headers_anc) */
    static const $DESCRIPTOR(e_texts, "<script type=\"application/json\" id=\"ui-texts\">");
    static const $DESCRIPTOR(e_texts_end, "</script>\n");
    static const $DESCRIPTOR(e_js_prefix, "js.");
    static const $DESCRIPTOR(e_script, "<script src=\"" ASSET("editor.js") "\" defer></script>\n</body></html>\n");
    static const $DESCRIPTOR(e_slides_script, "<script src=\"" ASSET("slides.js") "\" defer></script>\n"
                                              "</body></html>\n");
    static const $DESCRIPTOR(hn_xua, "X-UA-Compatible");
    static const $DESCRIPTOR(hv_edge, "IE=edge");
    /* The page's own opening instead of page_head(): the body element
     * carries the session id in a data-sid attribute, which is where
     * editor.js reads it. No inline script hands it over - the page has
     * none (edit_headers_anc). */
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"");
    static const $DESCRIPTOR(h_rtl, "\" dir=\"rtl");
    static const $DESCRIPTOR(h_head, "\"><head><meta charset=\"utf-8\">"
                                     "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                                     "<title>");
    static const $DESCRIPTOR(h_head_slides, "\"><head><meta charset=\"utf-8\">"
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
    static const $DESCRIPTOR(h_deck, "\" data-kind=\"deck");
    static const $DESCRIPTOR(h_read, "\" data-mode=\"read");
    static const $DESCRIPTOR(h_body_end, "\">\n");
    /* the reading view's bar */
    static const $DESCRIPTOR(r_brand, "<span class=\"brand\">");
    static const $DESCRIPTOR(r_note, "<span class=\"note\">");
    /* the status: what the page has to say for a moment (Copied, or which
     * keys copy where the browser would not let the button do it) */
    static const $DESCRIPTOR(r_print, "<span class=\"tools\"><span id=\"status\" role=\"status\"></span>"
                                      "<a class=\"print\" href=\"/oo/s/");
    static const $DESCRIPTOR(r_print_end, "/view.pdf\" target=\"_blank\" rel=\"noopener noreferrer\" title=\"");
    static const $DESCRIPTOR(r_title_end, "\">");
    static const $DESCRIPTOR(r_edit, "<a class=\"edit\" href=\"");
    static const $DESCRIPTOR(r_edit_end, "\" target=\"_top\" rel=\"noopener noreferrer\" title=\"");
    buf *b = &r->out;
    int lang = rq_lang(r);
    struct dsc$descriptor sid;
    int sheet = s->book || (!s->reading && wf_ext_kind(&s->ext) == WF_KIND_SHEET);
    int deck = !s->reading && wf_ext_kind(&s->ext) == WF_KIND_SLIDES;
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    edit_headers_anc(r, ancestors_for(s));
    if (s->slides) rq_hdr(r, &hn_xua, &hv_edge);
    buf_append(b, &h_open);
    buf_append(b, ui_tag(lang));
    if (ui_rtl(lang)) buf_append(b, &h_rtl);
    buf_append(b, s->slides ? &h_head_slides : &h_head);
    buf_append_esc(b, &s->filename);
    buf_append(b, &h_css);
    if (s->reading) buf_append(b, &h_read_class);
    if (s->slides) buf_append(b, &h_slides_class);
    buf_append(b, &h_data);
    buf_append(b, &sid);                 /* [A-Za-z0-9_-]: safe unescaped */
    if (sheet) buf_append(b, &h_sheet);
    if (deck) buf_append(b, &h_deck);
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
            ui_put(b, lang, UI_BAR_READONLY, &s->note, NULL, NULL);
            buf_append(b, &e_span);
        }
        buf_append(b, &r_print);
        buf_append(b, &sid);
        buf_append(b, &r_print_end);
        ui_put(b, lang, UI_BAR_PRINT_TIP, NULL, NULL, NULL);
        buf_append(b, &r_title_end);
        ui_put(b, lang, UI_BAR_PRINT, NULL, NULL, NULL);
        buf_append(b, &e_a_end);
        if (s->edit_url.dsc$w_length) {
            buf_append(b, &r_edit);
            buf_append_esc(b, &s->edit_url);
            buf_append(b, &r_edit_end);
            ui_put(b, lang, UI_BAR_EDIT_TIP, NULL, NULL, NULL);
            buf_append(b, &r_title_end);
            ui_put(b, lang, UI_BAR_EDIT, NULL, NULL, NULL);
            buf_append(b, &e_a_end);
        }
        buf_append(b, &e_span);          /* the end of the tools */
    } else {
        buf_append(b, &e_tools);
        ui_put(b, lang, UI_BAR_SAVE_TIP, NULL, NULL, NULL);
        buf_append(b, &e_tools_mid);
        ui_put(b, lang, UI_BAR_SAVE, NULL, NULL, NULL);
        buf_append(b, &e_tools_end);
    }
    if (s->close_url.dsc$w_length) {
        buf_append(b, &e_close);
        buf_append_esc(b, &s->close_url);
        buf_append(b, &e_close_end);
        ui_put(b, lang, UI_BAR_CLOSE, NULL, NULL, NULL);
        buf_append(b, &e_a_end);
    }
    buf_append(b, &e_header_end);
    /* the part of the page below the bar (web/): its texts are {{key}} of
     * the catalog, filled in here in the page's language */
    if (s->slides) ui_expand(b, lang, &a_slides_html);
    else if (s->book) ui_expand(b, lang, &a_sheetread_html);
    else if (s->reading) ui_expand(b, lang, &a_reader_html);
    else if (sheet) ui_expand(b, lang, &a_sheet_html);
    else if (deck) ui_expand(b, lang, &a_deck_html);
    else ui_expand(b, lang, &a_editor_html);
    buf_append(b, &e_texts);
    ui_json(b, lang, &e_js_prefix);
    buf_append(b, &e_texts_end);
    buf_append(b, s->slides ? &e_slides_script : &e_script);
}

static void edit_frame_page(rq *r, const session *s);
static void broadcast_frame_page(rq *r, const session *s);
static int show_join(rq *r, session *s);

/* the ways a host opens the frame (the WOPI actions), and OneNote's */
enum { LM_VIEW, LM_EDIT, LM_PRESENT, LM_ATTEND, LM_ONENOTE };

/*
* Function: is_section_name
*
* Description: 1 if the file name ends in ".one" (in any case): a OneNote
*              section. policy_app_for does not know the extension - it is no
*              format of the file apps, which discovery lists from that table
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
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-13  Bruli       Claude       Its check of name strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_section_name(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_dot_one, ".one");
    struct dsc$descriptor tail;
    if (name->dsc$w_length <= 4) return 0;
    dsc_part(&tail, name, name->dsc$w_length - 4u, 4u);
    return str$case_blind_compare(&tail, &k_dot_one) == 0;
}

/*
* Function: onenote_asked_edit
*
* Description: 1 if the OneNote action that opened this view writes: discovery
*              gives the view and embedview actions "edit=0" in their urlsrc
*              (discovery.c, onenote_app), the edit and open actions nothing
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onenote_asked_edit(rq *r)
{
    static const $DESCRIPTOR(p_edit, "edit");
    static const $DESCRIPTOR(k_zero, "0");
    struct dsc$descriptor *v = rq_dsc(r);
    return param_get(&r->query, &p_edit, 0, v) != 1 || str$compare_eql(v, &k_zero) != 0;
}

/*
* Function: token_why
*
* Description: Why tok is not a Bearer token, into why, for the log: the place
*              of the first byte that does not fit (at, from wopi_token_ok) and
*              that byte in hex - "byte 4 of 40 is 0x0d" -, or that the token
*              has nothing before its closing "=". Of the token nothing else is
*              written: it is the user's key to the document, and the log holds
*              none of it (wopi.c, request_url). The byte shown is one a token
*              cannot hold, and so tells nothing of a valid one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       why        dsc$descriptor *  -               IN/OUT
*       tok        dsc$descriptor *  const           IN
*       at         size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why or tok
*               are not a valid descriptor.
*               Can give the memory of why back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (security review 2026-12-20, finding 1: why a token was refused)
*
* Copyright: (C) Bruli, 2026
*
*/
static void token_why(struct dsc$descriptor *why, const struct dsc$descriptor *tok, size_t at)
{
    DSC_IN(why);
    DSC_IN(tok);
    static const $DESCRIPTOR(k_head, "not a Bearer token (RFC 6750): ");
    static const $DESCRIPTOR(k_empty, "nothing before its closing \"=\"");
    static const $DESCRIPTOR(k_byte, "byte ");
    static const $DESCRIPTOR(k_of, " of ");
    static const $DESCRIPTOR(k_is, " is 0x");
    struct dsc$descriptor one;
    unsigned int st = str$copy_dx(why, &k_head);
    if (at < tok->dsc$w_length) {
        dsc_part(&one, tok, at, 1);
        if ($VMS_STATUS_SUCCESS(st)) st = str$append(why, &k_byte);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(why, (uint64_t) at + 1u);
        if ($VMS_STATUS_SUCCESS(st)) st = str$append(why, &k_of);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(why, (uint64_t) tok->dsc$w_length);
        if ($VMS_STATUS_SUCCESS(st)) st = str$append(why, &k_is);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_hex(why, &one);
    } else if ($VMS_STATUS_SUCCESS(st)) {
        st = str$append(why, &k_empty);
    }
    /* a reason that could not be written whole is none; the caller's own
     * text still says what was refused */
    if (!$VMS_STATUS_SUCCESS(st)) str$free1_dx(why);
}

/*
* Function: launch
*
* Description: A host opens the frame with the access token. The modes share
*              everything up to the point where the document is served: a
*              read-only PDF viewer (view), the editor (edit, when writable and
*              enabled), the broadcast frame (present/attend, for a PowerPoint
*              shown in a Skype for Business meeting), or the read-only OneNote
*              view (a notebook, which is a folder to the host, or one of its
*              sections). Anything not available falls back to the plain view.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*       mode       int       -               IN
*
* Side effects: Through log_ref, log_wopi, sess_new, sess_put, show_join,
*               wopi_check_file_info and 1 more: changes g_evicted, g_evsrc,
*               g_logdate, g_logfile, g_shows_mtx, g_shows_ready, g_slots and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       OneNote: notebooks (folders) and sections
*   2026-12-06  Bruli       Claude       OneNote read-only note from the catalog
*   2026-12-08  Bruli       Claude       OneNote: the edit action edits where EnableOneNoteEditing says so
*   2026-12-20  Bruli       Claude       The session keeps the user's name and id from CheckFileInfo, for who is editing
*   2026-12-20  Bruli       Claude       A token that is not a Bearer token is refused; the raw form is wiped too
*
* Copyright: (C) Bruli, 2026
*
*/
static void launch(rq *r, int mode)
{
    static const $DESCRIPTOR(p_wopisrc, "WOPISrc");
    static const $DESCRIPTOR(p_token, "access_token");
    static const $DESCRIPTOR(p_ttl, "access_token_ttl");
    static const $DESCRIPTOR(p_embed, "embed");
    static const $DESCRIPTOR(hv_post, "POST");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(l_rejected, "rejected WOPISrc");
    static const $DESCRIPTOR(l_shape, "WOPISrc is not the address of a WOPI file (.../wopi*/files/<id>)");
    static const $DESCRIPTOR(l_host, "WOPI host not in AllowedHosts");
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(l_token, "access token refused");
    struct dsc$descriptor *src_s = rq_dsc(r), *token = rq_dsc(r), *ttl_s = rq_dsc(r), *embed = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *err = rq_dsc(r), *ext = rq_dsc(r), *note = rq_dsc(r);
    struct dsc$descriptor form;
    url_t src;
    cfi f;
    wopi_trace tr;
    session *s = NULL;
    int st, app, rc, editing = 0, can_edit = 0, bcast = 0, kind;
    uint64_t ttl = 0, now = plat_now_ms(), max = (uint64_t) g_cfg->max_file_mb * MB;
    size_t bad = 0;

    (void) dsc_view(&form, (const void *) 0, 0);      /* empty until the body is read */
    url_init(&src);
    cfi_init(&f);
    wopi_trace_init(&tr);
    if (r->method != M_POST) {
        rq_hdr(r, &hn_allow, &hv_post);
        page(r, 405, T(r, UI_PAGE_METHOD_TITLE), T(r, UI_WOPI_POST_TEXT));
        goto done;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length))) {
        page(r, 413, T(r, UI_WOPI_LARGE_TITLE), T(r, UI_WOPI_LARGE_TEXT));
        goto done;
    }
    if (!form_content_type(r)) {
        page(r, 415, T(r, UI_WOPI_FORM_TITLE), T(r, UI_WOPI_FORM_TEXT));
        goto done;
    }
    rc = param_get(&r->query, &p_wopisrc, 0, src_s);
    if (rc != 1) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), rc < 0 ? T(r, UI_WOPI_SRC_BAD) : T(r, UI_WOPI_SRC_MISSING));
        goto done;
    }
    rc = param_get(&form, &p_token, 1, token);
    if (rc != 1 || token->dsc$w_length == 0) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_WOPI_TOKEN_MISSING));
        goto done;
    }
    /* The token goes, as it is, into the Authorization header of every
     * request this server makes for the session (wopi.c, call): a CR or LF
     * in it - percent-decoding leaves them - would end that header and begin
     * one of the sender's choosing, signed with this server's proof key. A
     * Bearer token has letters, digits, - . _ ~ + / and a closing "=" only
     * (wopi_token_ok); anything else is refused before the host is asked. */
    if (!wopi_token_ok(token, &bad)) {
        token_why(why, token, bad);
        log_ref(r, LOG_WARN, &l_token, why);
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_WOPI_TOKEN_BAD));
        goto done;
    }
    rc = param_get(&form, &p_ttl, 1, ttl_s);
    if (rc < 0 || (rc == 1 && ttl_s->dsc$w_length && !dsc_to_u64(ttl_s, &ttl))) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_WOPI_TTL_BAD));
        goto done;
    }
    /* access_token_ttl: when the token expires, ms since 1970; 0 = unknown */
    if (ttl && ttl <= now) {
        page(r, 401, T(r, UI_WOPI_EXPIRED_TITLE), T(r, UI_WOPI_EXPIRED_TEXT));
        goto done;
    }
    if (param_get(&r->query, &p_embed, 0, embed) < 0) str$free1_dx(embed);

    if (!url_parse(&src, src_s, why)) {
        log_ref(r, LOG_WARN, &l_rejected, why);
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_WOPI_SRC_INVALID));
        goto done;
    }
    if (!policy_host_allowed(g_cfg, &src)) {
        log_ref(r, LOG_WARN, &l_host, &src.origin);
        page(r, 403, T(r, UI_WOPI_HOST_TITLE), T(r, UI_WOPI_HOST_TEXT));
        goto done;
    }
    /* the host may be asked - but only for a WOPI file, not for any path
     * a visitor likes (config.h); a folder only for OneNote, whose notebook
     * is one on SharePoint */
    kind = policy_wopisrc_kind(&src.path);
    if (kind != WOPISRC_FILE && !(kind == WOPISRC_FOLDER && mode == LM_ONENOTE)) {
        log_ref(r, LOG_WARN, &l_rejected, &l_shape);
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_WOPI_SRC_INVALID));
        goto done;
    }

    /* the request's reference is the correlation id of its calls: the
     * host logs it, the log line below ends with it, the page shows it */
    str$copy_dx(&tr.corr, rq_ref(r));
    /* A OneNote notebook is a folder: its name comes from CheckFolderInfo,
     * and what is in it is asked for when the view is made (convert_onenote).
     * The folder stands in for the file from here on - its name is the
     * view's title, and there is no size to check: each section is checked
     * against MaxFileSizeMB when it is fetched. */
    if (kind == WOPISRC_FOLDER) {
        static const $DESCRIPTOR(l_cfo, "CheckFolderInfo failed");
        if (!wopi_check_folder_info(g_cfg, &src, token, r->zone, &f.base_file_name, &tr, &st, err)) {
            log_wopi(LOG_WARN, &l_cfo, err, st, &src, &tr);
            page(r, st == 401 || st == 403 ? 403 : st == 404 ? 404 : 502,
                 st == 401 || st == 403 ? T(r, UI_WOPI_DENIED_TITLE) : st == 404 ? T(r, UI_PAGE_NOT_FOUND_TITLE) : T(r, UI_WOPI_UNAVAILABLE_TITLE),
                 st == 401 || st == 403 ? T(r, UI_WOPI_DENIED_TEXT) : st == 404 ? T(r, UI_WOPI_GONE_TEXT) : T(r, UI_WOPI_UNAVAILABLE_TEXT));
            goto done;
        }
        f.have_size = 1;
        f.size = 0;
    } else if (!wopi_check_file_info(g_cfg, &src, token, r->zone, &f, &tr, &st, err)) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &src, &tr);
        /* Four different things used to end on the one page "Document
         * library unavailable": no connection (or no trusted certificate),
         * an error status, an answer that is not CheckFileInfo, and one
         * without the two members that are needed. The page now says which
         * kind it was - which side to look at - and the log line says the
         * rest. The status is the host's own answer to this user's
         * request; naming it gives nothing away. */
        if (st == 401 || st == 403) {
            page(r, 403, T(r, UI_WOPI_DENIED_TITLE), T(r, UI_WOPI_DENIED_TEXT));
        } else if (st == 404) {
            page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_WOPI_GONE_TEXT));
        } else if (st == 0) {
            page(r, 502, T(r, UI_WOPI_UNAVAILABLE_TITLE), T(r, UI_WOPI_UNAVAILABLE_TEXT));
        } else if (st != 200) {
            struct dsc$descriptor *m = rq_dsc(r);
            $DESCRIPTOR_D(code);
            if (!$VMS_STATUS_SUCCESS(dsc_append_u64(&code, (uint64_t) st)) ||
                !$VMS_STATUS_SUCCESS(ui_fmt(m, rq_lang(r), UI_WOPI_HOST_STATUS_TEXT, &code, NULL, NULL)))
                r->oom = 1;
            str$free1_dx(&code);
            page(r, 502, T(r, UI_WOPI_HOST_ERROR_TITLE), m);
        } else {
            page(r, 502, T(r, UI_WOPI_HOST_ERROR_TITLE), T(r, UI_WOPI_HOST_ANSWER_TEXT));
        }
        goto done;
    }
    if (mode == LM_ONENOTE) {
        /* a notebook (a folder), or one of its sections (a .one); the
         * .onetoc2 index is never asked for as a file: discovery binds it
         * with useParent, so the host sends its folder */
        static const $DESCRIPTOR(k_one, "one");
        app = APP_NONE;
        if (kind == WOPISRC_FOLDER) {
            app = APP_ONENOTE;
            str$copy_dx(ext, &k_one);
        } else if (is_section_name(&f.base_file_name)) {
            app = APP_ONENOTE;
            str$copy_dx(ext, &k_one);
        }
    } else {
        app = policy_app_for(&f.base_file_name, ext);
    }
    if (app == APP_NONE) {
        page(r, 415, T(r, UI_WOPI_TYPE_TITLE), T(r, UI_WOPI_TYPE_TEXT));
        goto done;
    }
    /* edit only when it was asked for, is enabled, the host grants writes
     * and locking, and the format is one editing is offered for
     * (wf_editable - what discovery lists; a host may still ask for more,
     * from a discovery it read when the list was longer). Otherwise the
     * document is served read-only, as a view. */
    can_edit = app != APP_ONENOTE && g_cfg->editing && wf_editable(ext) && f.user_can_write && !f.read_only &&
               !f.web_editing_disabled && f.supports_locks && f.supports_update;
    editing = mode == LM_EDIT && can_edit;
    if (mode == LM_EDIT && !can_edit) {
        /* asked to edit, and served a view: why, in the log - with the
         * host's own words for it - and in the bar of the view */
        static const $DESCRIPTOR(l_noedit, "edit asked for, view served");
        $DESCRIPTOR_D(detail);
        /* the bar's in the language of the page, the log's in English */
        edit_refusal(&f, ext, rq_lang(r), note);
        edit_refusal(&f, ext, 0, &detail);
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
        page(r, 403, T(r, UI_WOPI_RESTRICTED_TITLE), T(r, UI_WOPI_RESTRICTED_TEXT));
        goto done;
    }
    if ((uint64_t) f.size > max) {
        page(r, 413, T(r, UI_WOPI_TOO_BIG_TITLE), T(r, UI_WOPI_TOO_BIG_TEXT));
        goto done;
    }

    s = sess_new(0);
    if (!s) {
        page(r, 503, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&s->src, src_s)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->token, token)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->filename, &f.base_file_name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->ext, ext)) || !$VMS_STATUS_SUCCESS(str$copy_dx(&s->version, &f.version)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->brand, &f.brand)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->user_name, &f.user_friendly_name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(&s->user_id, &f.user_id))) {
        r->oom = 1;
        goto done;
    }
    s->app = app;
    s->onenote = app == APP_ONENOTE ? (kind == WOPISRC_FOLDER ? 2 : 1) : 0;
    s->editing = editing;
    s->broadcast = bcast == LM_PRESENT ? 1 : bcast == LM_ATTEND ? 2 : 0;
    s->size = (uint64_t) f.size;
    s->embed = str$compare_eql(embed, &k_one) == 0;
    /* (after embed is known: an embedded view has no bar to show it in) */
    if (mode == LM_EDIT && !can_edit && !s->embed) str$copy_dx(&s->note, note);
    /* OneNote: its edit action (the notebook's default) edits the text of
     * paragraphs and titles where the server is told to - EnableOneNoteEditing,
     * a test of the section writer - and EnableEditing is on too: a save
     * takes a WOPI lock, and the lock's id is made as an editor's is
     * (lock_id, whose key is loaded where editing is on). Not embedded: a
     * page in another page has no bar to say that it edits. Elsewhere the
     * host that asked for editing is told in the bar that notebooks are
     * only shown - in the page's language, as the other reasons there are
     * (this one was English text in the code until a German bar showed it).
     * The bar of an editing view says what it does (frame_page). */
    s->one_edit = s->onenote && !s->embed && onenote_asked_edit(r) && g_cfg->onenote_edit && g_cfg->editing;
    if (s->onenote && !s->embed && onenote_asked_edit(r) && !s->one_edit)
        str$copy_dx(&s->note, T(r, UI_BAR_NOEDIT_ONENOTE));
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
            edit_refusal(&f, ext, 0, &detail);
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
    /* (a OneNote view is its own page, made by the worker: never one of the
     * LibreOffice views below) */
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
    /* the token was copied into the session; the request's copy is wiped -
     * the decoded one, and the form as it came, where it stands encoded:
     * the request's zone is reset after the request, not overwritten
     * (security review 2026-12-20, smaller observations) */
    dsc_wipe(token);
    dsc_wipe(&form);
    if (s) sess_put(s);
    cfi_free(&f);
    wopi_trace_free(&tr);
    url_free(&src);
}

/*
* Function: h_view
*
* Description: The WOPI action view: opens the frame read-only (launch,
*              LM_VIEW).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through launch: changes g_evicted, g_evsrc, g_logdate,
*               g_logfile, g_shows_mtx, g_shows_ready, g_slots and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_view(rq *r) { launch(r, LM_VIEW); }
/*
* Function: h_edit
*
* Description: The WOPI action edit: opens the frame for editing (launch,
*              LM_EDIT); launch falls back to the plain view where editing is
*              not available.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through launch: changes g_evicted, g_evsrc, g_logdate,
*               g_logfile, g_shows_mtx, g_shows_ready, g_slots and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit(rq *r) { launch(r, LM_EDIT); }
/*
* Function: h_present
*
* Description: The WOPI action present: the presenter's frame of a broadcast
*              (launch, LM_PRESENT).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through launch: changes g_evicted, g_evsrc, g_logdate,
*               g_logfile, g_shows_mtx, g_shows_ready, g_slots and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_present(rq *r) { launch(r, LM_PRESENT); }
/*
* Function: h_attend
*
* Description: The WOPI action attend: an attendee's frame of a broadcast
*              (launch, LM_ATTEND).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through launch: changes g_evicted, g_evsrc, g_logdate,
*               g_logfile, g_shows_mtx, g_shows_ready, g_slots and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_attend(rq *r) { launch(r, LM_ATTEND); }



/*
* Function: h_onenote
*
* Description: The WOPI actions of the OneNote app (discovery.c, onenote_app):
*              a notebook or a section of one, shown read-only. Not served
*              unless EnableOneNote is set: discovery does not offer them then,
*              and an address that is not offered is not answered either.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through launch: changes g_evicted, g_evsrc, g_logdate,
*               g_logfile, g_shows_mtx, g_shows_ready, g_slots and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote(rq *r)
{
    if (!g_cfg->onenote) {
        page(r, 404, T(r, UI_ONENOTE_OFF_TITLE), T(r, UI_ONENOTE_OFF_TEXT));
        return;
    }
    launch(r, LM_ONENOTE);
}

/* ======================================================================== */
/* GET /  - the start page                                                  */

/*
* Function: add_formats
*
* Description: the formats, grouped by application, from the same table that
*              decides what is accepted - the page cannot promise a format the
*              server refuses
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static void add_formats(buf *b)
{
    BLK_IN(b, buf);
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
    typedef struct { int app; const struct dsc$descriptor *name; } fgroup;
    static const fgroup group_[] = {
        { APP_WORD, &word }, { APP_EXCEL, &excel }, { APP_POWERPOINT, &powerpoint }, { APP_PDF, &pdf },
    };
    static const $ARRAY(group, group_);
    fgroup gr;
    unsigned g, i;
    buf_append(b, &x_ul);
    for (g = 0; g < arr_count(&group); g++) {
        int first = 1;
        arr_get(&gr, sizeof gr, &group, g);
        buf_append(b, &x_li);
        buf_append(b, gr.name);
        buf_append(b, &x_b_end);
        for (i = 0; i < policy_nexts; i++) {
            if (policy_ext(i)->app == gr.app) {
                if (!first) buf_append(b, &x_comma);
                buf_append(b, &policy_ext(i)->ext);
                first = 0;
            }
        }
        buf_append(b, &x_li_end);
    }
    buf_append(b, &x_ul_end);
}

/*
* Function: trim_address
*
* Description: an address as pasted: surrounding blanks, and the quotes
*              Explorer's "Copy as path" puts around a path, are not part of
*              it. v becomes a view of the part of raw that remains.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  -               OUT
*       raw        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if raw is not a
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
static void trim_address(struct dsc$descriptor *v, const struct dsc$descriptor *raw)
{
    DSC_IN(raw);
    size_t a = 0, e = raw->dsc$w_length;
    /* each character read through the descriptor */
    while (a < e && (ch_at(raw, a) == ' ' || ch_at(raw, a) == '\t')) a++;
    while (e > a && (ch_at(raw, e - 1u) == ' ' || ch_at(raw, e - 1u) == '\t')) e--;
    if (e - a >= 2 && ch_at(raw, a) == '"' && ch_at(raw, e - 1u) == '"') { a++; e--; }
    dsc_part(v, raw, a, e - a);
}

/*
* Function: copy_button
*
* Description: a result field with its copy button; the button is hidden until
*              start.js shows it, so without the script nothing is offered that
*              does not work - the field can still be selected and copied by
*              hand
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       lang       int               -               IN
*       field      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if field is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
static void copy_button(buf *b, int lang, const struct dsc$descriptor *field)
{
    BLK_IN(b, buf);
    DSC_IN(field);
    static const $DESCRIPTOR(x_open, "<button type=\"button\" class=\"copy\" data-copy=\"");
    static const $DESCRIPTOR(x_hidden, "\" hidden>");
    static const $DESCRIPTOR(x_close, "</button>");
    buf_append(b, &x_open);
    buf_append(b, field);
    buf_append(b, &x_hidden);
    ui_put(b, lang, UI_START_COPY, NULL, NULL, NULL);
    buf_append(b, &x_close);
}

/*
* Function: h_start
*
* Description: GET /: the start page - the product's name and version, what the
*              server is for, and the Online Viewers form with a worked example
*              of the links it makes (viewer_normalize), filled in from src=
*              when the page's own form sent an address.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Viewer off and the form are two branches; no jump to the foot
*
* Copyright: (C) Bruli, 2026
*
*/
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
    static const $DESCRIPTOR(x_h1, "<h1>");
    static const $DESCRIPTOR(x_h1_lead, "</h1>\n<p class=\"lead\">");
    static const $DESCRIPTOR(x_lead_note, "</p>\n<p class=\"note\">");
    static const $DESCRIPTOR(x_p_end, "</p>\n");
    static const $DESCRIPTOR(x_form, "</p>\n<form method=\"get\" action=\"/\">\n<label for=\"src\">");
    static const $DESCRIPTOR(x_input, "</label>\n<div class=\"row\"><input id=\"src\" name=\"src\" type=\"text\" "
                                      "required spellcheck=\"false\" autocomplete=\"off\" "
                                      "placeholder=\"https://intranet.example.com/docs/report.docx\" value=\"");
    static const $DESCRIPTOR(x_submit, "\"><button type=\"submit\">");
    static const $DESCRIPTOR(x_form_end, "</button></div>\n</form>\n");
    static const $DESCRIPTOR(x_error, "<p class=\"error\" role=\"alert\">");
    static const $DESCRIPTOR(x_error_end, "</p>\n");
    static const $DESCRIPTOR(x_res_link, "<section class=\"result\">\n<h2>");
    static const $DESCRIPTOR(x_res_link_input, "</h2>\n<div class=\"row\"><input id=\"link\" type=\"text\" readonly "
                                               "aria-label=\"");
    static const $DESCRIPTOR(x_value, "\" value=\"");
    static const $DESCRIPTOR(x_attr_end, "\">");
    static const $DESCRIPTOR(x_test, "</div>\n<a class=\"test\" href=\"");
    static const $DESCRIPTOR(x_test_end, "\" target=\"_blank\" rel=\"noopener\">");
    static const $DESCRIPTOR(x_res_code, "</a>\n</section>\n<section class=\"result\">\n<h2>");
    static const $DESCRIPTOR(x_res_code_area, "</h2>\n<textarea id=\"code\" readonly rows=\"6\" aria-label=\"");
    static const $DESCRIPTOR(x_code_end, "</textarea>\n<div class=\"row\">");
    static const $DESCRIPTOR(x_res_end, "</div>\n</section>\n");
    static const $DESCRIPTOR(x_manual, "<section class=\"manual\">\n<h2>");
    static const $DESCRIPTOR(x_h2_p, "</h2>\n<p>");
    static const $DESCRIPTOR(x_ex_link, "</p>\n<dl><dt>");
    static const $DESCRIPTOR(x_dt_dd, "</dt><dd><code>");
    static const $DESCRIPTOR(x_ex_code, "</code></dd><dt>");
    static const $DESCRIPTOR(x_types, "</code></dd></dl>\n<h2>");
    static const $DESCRIPTOR(x_h2_end, "</h2>\n");
    static const $DESCRIPTOR(x_note, "<p class=\"small\">");
    static const $DESCRIPTOR(x_note_end, "</p>\n</section>\n");
    /* The version, so that "is the new build running?" is answered by
     * looking at the server: a redeployed package that Windows Installer
     * did not accept left the old build in service without any sign of it.
     * The version only, not the commit: this page is public (version.h). */
    static const $DESCRIPTOR(x_footer, "</main>\n<footer>" WOPI_PRODUCT_NAME " " WOPI_VERSION_STR " &#183; ");
    static const $DESCRIPTOR(x_footer_link, " &#183; <a href=\"/hosting/discovery\">");
    static const $DESCRIPTOR(x_footer_end, "</a></footer>\n");
    /* the texts of start.js (Copied), as data it reads: see edit_frame_page */
    static const $DESCRIPTOR(x_texts, "<script type=\"application/json\" id=\"ui-texts\">");
    static const $DESCRIPTOR(x_texts_end, "</script>\n</body></html>\n");
    static const $DESCRIPTOR(x_js_prefix, "js.");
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
    int lang = rq_lang(r);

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
    page_head(b, lang, &title, &cls_start, on);
    buf_append(b, &x_header);
    if (!on) {
        buf_append(b, &x_h1);
        ui_put(b, lang, UI_START_OFF_HEADING, NULL, NULL, NULL);
        buf_append(b, &x_h1_lead);
        ui_put(b, lang, UI_START_OFF_LEAD, NULL, NULL, NULL);
        buf_append(b, &x_lead_note);
        ui_put(b, lang, UI_START_OFF_NOTE, NULL, NULL, NULL);
        buf_append(b, &x_p_end);
    } else {
        buf_append(b, &x_h1);
        ui_put(b, lang, UI_START_HEADING, NULL, NULL, NULL);
        buf_append(b, &x_h1_lead);
        ui_put(b, lang, UI_START_LEAD, NULL, NULL, NULL);
        buf_append(b, &x_form);
        ui_put(b, lang, UI_START_ADDRESS_LABEL, NULL, NULL, NULL);
        buf_append(b, &x_input);
        buf_append_esc(b, &typed);
        buf_append(b, &x_submit);
        ui_put(b, lang, UI_START_CREATE, NULL, NULL, NULL);
        buf_append(b, &x_form_end);

        if (have && rc != V_OK) {
            buf_append(b, &x_error);
            ui_put(b, lang, viewer_reason(rc), NULL, NULL, NULL);
            buf_append(b, &x_error_end);
        } else if (have) {
            if (!$VMS_STATUS_SUCCESS(viewer_link(link, g_cfg, src, 0)) ||
                !$VMS_STATUS_SUCCESS(viewer_embed_code(code, g_cfg, lang, src, &v.filename))) {
                r->oom = 1;
                goto done;
            }
            buf_append(b, &x_res_link);
            ui_put(b, lang, UI_START_RESULT_LINK_HEADING, NULL, NULL, NULL);
            buf_append(b, &x_res_link_input);
            ui_put(b, lang, UI_START_RESULT_LINK_LABEL, NULL, NULL, NULL);
            buf_append(b, &x_value);
            buf_append_esc(b, link);
            buf_append(b, &x_attr_end);
            copy_button(b, lang, &f_link);
            buf_append(b, &x_test);
            buf_append_esc(b, link);
            buf_append(b, &x_test_end);
            ui_put(b, lang, UI_START_RESULT_TEST, NULL, NULL, NULL);
            buf_append(b, &x_res_code);
            ui_put(b, lang, UI_START_RESULT_CODE_HEADING, NULL, NULL, NULL);
            buf_append(b, &x_res_code_area);
            ui_put(b, lang, UI_START_RESULT_CODE_LABEL, NULL, NULL, NULL);
            buf_append(b, &x_attr_end);
            buf_append_esc(b, code);
            buf_append(b, &x_code_end);
            copy_button(b, lang, &f_code);
            buf_append(b, &x_res_end);
        }

        if (!$VMS_STATUS_SUCCESS(viewer_link(link, g_cfg, &ex_path, 0)) ||
            !$VMS_STATUS_SUCCESS(viewer_embed_code(code, g_cfg, lang, &ex_path, &ex_name))) {
            r->oom = 1;
            goto done;
        }
        buf_append(b, &x_manual);
        ui_put(b, lang, UI_START_MANUAL_HEADING, NULL, NULL, NULL);
        buf_append(b, &x_h2_p);
        ui_put(b, lang, UI_START_MANUAL_INTRO_HTML, &ex_path, NULL, NULL);
        buf_append(b, &x_ex_link);
        ui_put(b, lang, UI_START_RESULT_LINK_LABEL, NULL, NULL, NULL);
        buf_append(b, &x_dt_dd);
        buf_append_esc(b, link);
        buf_append(b, &x_ex_code);
        ui_put(b, lang, UI_START_RESULT_CODE_LABEL, NULL, NULL, NULL);
        buf_append(b, &x_dt_dd);
        buf_append_esc(b, code);
        buf_append(b, &x_types);
        ui_put(b, lang, UI_START_TYPES_HEADING, NULL, NULL, NULL);
        buf_append(b, &x_h2_end);
        add_formats(b);
        buf_append(b, &x_note);
        ui_put(b, lang, UI_START_NOTE, NULL, NULL, NULL);
        buf_append(b, &x_note_end);
    }
    buf_append(b, &x_footer);
    ui_put(b, lang, UI_START_FOOTER_RENDERED, NULL, NULL, NULL);
    buf_append(b, &x_footer_link);
    ui_put(b, lang, UI_START_FOOTER_DISCOVERY, NULL, NULL, NULL);
    buf_append(b, &x_footer_end);
    buf_append(b, &x_texts);
    ui_json(b, lang, &x_js_prefix);
    buf_append(b, &x_texts_end);
done:
    vsrc_free(&v);
}

/* ======================================================================== */
/* GET /op/view.aspx?src=...  and  /op/embed.aspx?src=...                   */

/*
* Function: h_viewer
*
* Description: The Online Viewers (/op/view.aspx and /op/embed.aspx, embed):
*              checks the document's address src= against the viewer policy
*              (viewer_check), opens an Online Viewer session for it and serves
*              the frame; an error page, with the viewer's frame-ancestors, for
*              an address that is missing, malformed, not allowed or of a file
*              type that is not shown.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*       embed      int       -               IN
*
* Side effects: Through log_ref, sess_new, sess_put: changes g_evicted,
*               g_evsrc, g_logdate, g_logfile, g_slots and w_nul; writes files,
*               pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_viewer(rq *r, int embed)
{
    static const $DESCRIPTOR(p_src, "src");
    static const $DESCRIPTOR(l_refused, "Online Viewer: address refused");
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
        page_anc(r, 404, T(r, UI_VIEWER_UNAVAILABLE_TITLE), T(r, viewer_reason(V_OFF)), anc);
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
        page_anc(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), p < 0 ? T(r, UI_VIEWER_SRC_BAD) : T(r, UI_VIEWER_SRC_MISSING), anc);
        goto done;
    }
    rc = viewer_check(g_cfg, src, &v, why);
    if (rc != V_OK) {
        log_ref(r, LOG_WARN, &l_refused, why);
        page_anc(r, rc == V_HOST ? 403 : rc == V_TYPE ? 415 : 400,
                 rc == V_HOST ? T(r, UI_VIEWER_LOCATION_TITLE) : rc == V_TYPE ? T(r, UI_WOPI_TYPE_TITLE) :
                 T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, viewer_reason(rc)), anc);
        goto done;
    }
    /* an Online Viewer session: anyone can ask for one, so it has a share
     * of the table of its own and may be replaced (session.h) */
    s = sess_new(1);
    if (!s) {
        page_anc(r, 503, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT), anc);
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

/*
* Function: is_pdf
*
* Description: 1 if the file at path begins with "%PDF-", the signature of a
*              PDF; 0 if it does not or cannot be read.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Through plat_read_head: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_pdf(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(magic, "%PDF-");
    unsigned char h[5];
    struct dsc$descriptor head;
    /* the block the file's first bytes are read into, described before the
     * read: the platform fills exactly what the descriptor covers. Zeroed
     * first, so a read that fails leaves no leftovers of the stack in it. */
    mem_fill(h, 0, sizeof h);
    dsc_view(&head, h, sizeof h);
    if (!plat_read_head(path, &head)) return 0;
    return str$compare_eql(&head, &magic) == 0;
}

/*
* Function: magic_ok
*
* Description: Does the content match the extension? LibreOffice does not trust
*              the extension: it sniffs the content and, failing a match, falls
*              back to other import filters - an HTML page named report.docx
*              would go through the HTML import, which can fetch linked
*              resources. Every supported format has a fixed signature, so
*              anything else is refused before LibreOffice sees it:
*                OOXML and OpenDocument  ZIP          50 4B 03 04
*                doc, xls, ppt, dot ...  OLE2         D0 CF 11 E0 A1 B1 1A E1
*                rtf                     "{\rtf"
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext or path
*               are not a valid descriptor.
*               Through plat_read_head: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int magic_ok(const struct dsc$descriptor *ext, const struct dsc$descriptor *path)
{
    DSC_IN(ext);
    DSC_IN(path);
    /* the signatures as string constants; a file's first bytes are
     * compared with them as strings (STR$COMPARE_EQL), not as two arrays
     * with a length typed beside them */
    static const $DESCRIPTOR(zip, "\x50\x4B\x03\x04");
    static const $DESCRIPTOR(ole, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1");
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
    struct dsc$descriptor all, head;
    mem_fill(h, 0, sizeof h);       /* as in is_pdf */
    dsc_view(&all, h, sizeof h);
    if (!plat_read_head(path, &all)) return 0;
    if (str$compare_eql(ext, &e_rtf) == 0) {
        dsc_part(&head, &all, 0, rtf_magic.dsc$w_length);
        return str$compare_eql(&head, &rtf_magic) == 0;
    }
    if (str$compare_eql(ext, &e_doc) == 0 || str$compare_eql(ext, &e_dot) == 0 ||
        str$compare_eql(ext, &e_xls) == 0 || str$compare_eql(ext, &e_ppt) == 0 ||
        str$compare_eql(ext, &e_pot) == 0 || str$compare_eql(ext, &e_pps) == 0)
        return str$compare_eql(&all, &ole) == 0;
    dsc_part(&head, &all, 0, zip.dsc$w_length);
    return str$compare_eql(&head, &zip) == 0;       /* the x-formats, xlsb, odt/ods/odp */
}

/*
* Function: fetch_url
*
* Description: Online Viewer, http(s): an anonymous GET - no headers of ours,
*              no credentials (the HTTP client never answers an authentication
*              challenge), no cookies, no redirects followed. The HTTP client
*              checks every address the host resolves to, as for WOPI hosts.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       src        dsc$descriptor *  const           IN
*       max        uint64_t          -               IN
*       in         dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src, in or
*               err are not a valid descriptor.
*               Through plat_http_get: writes files, pipes or devices; opens or
*               creates files; sends on the network.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int fetch_url(const struct dsc$descriptor *src, uint64_t max, const struct dsc$descriptor *in,
                     struct dsc$descriptor *err)
{
    DSC_IN(src);
    DSC_IN(in);
    DSC_IN(err);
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

/*
* Function: fetch
*
* Description: the document into the file in: from the WOPI host, a web server
*              or a share. 0 on failure, with the message for the user in msg -
*              s->error for the PDF view, s->edit_error for an editor or a
*              reading view (session.h). A message is a constant; if even its
*              copy fails, the generic one set before stays.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       in         dsc$descriptor *  const           IN
*       lang       int               -               IN
*       msg        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or msg
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through fetch_url, log_ref, log_wopi, plat_unc_read,
*               wopi_get_file: changes g_evsrc, g_logdate and g_logfile; writes
*               files, pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; sends on the network;
*               writes the Event Log.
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
static int fetch(rq *r, session *s, const struct dsc$descriptor *in, int lang, struct dsc$descriptor *msg)
{
    BLK_IN(s, session);
    DSC_IN(in);
    DSC_IN(msg);
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_download, "Online Viewer: download failed");
    static const $DESCRIPTOR(l_share, "Online Viewer: share read failed");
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
            str$copy_dx(msg, ui_text(lang, UI_DOC_FETCH_LIBRARY));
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
    case FETCH_NOTFOUND: m = ui_text(lang, UI_DOC_FETCH_NOTFOUND); break;
    case FETCH_DENIED:   m = ui_text(lang, UI_DOC_FETCH_DENIED); break;
    case FETCH_TOOBIG:   m = ui_text(lang, UI_DOC_FETCH_TOOBIG); break;
    case FETCH_REDIRECT: m = ui_text(lang, UI_DOC_FETCH_REDIRECT); break;
    default:             m = ui_text(lang, UI_DOC_FETCH_FAILED); break;
    }
    str$copy_dx(msg, m);
    return 0;
}

/*
* Function: line_ms
*
* Description: Appends what, the number ms and " ms" to line (a piece of a
*              timing log line).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       what       dsc$descriptor *  const           IN
*       ms         uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line or what
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void line_ms(struct dsc$descriptor *line, const struct dsc$descriptor *what, uint64_t ms)
{
    DSC_IN(line);
    DSC_IN(what);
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

/*
* Function: worker_note
*
* Description: Appends lead and the text of the note prof + suffix that the
*              worker left to detail, and removes the note. At most `most`
*              bytes (and NOTE_MAX) are read. A character cut by that limit is
*              dropped; text that is not UTF-8 anyway is kept with every byte
*              that is not ASCII shown as '?' (the Windows Event Log takes the
*              line as UTF-16 and would lose all of it). See the comment at
*              NOTE_MAX for why the text is treated as untrusted.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*       suffix     dsc$descriptor *  const           IN
*       lead       dsc$descriptor *  const           IN
*       most       size_t            -               IN
*       detail     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof,
*               suffix, lead or detail are not a valid descriptor.
*               Through plat_file_size, plat_read_head, plat_remove_tree:
*               changes w_nul; creates, moves or deletes files and directories;
*               opens or creates files.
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
static void worker_note(const struct dsc$descriptor *prof, const struct dsc$descriptor *suffix,
                        const struct dsc$descriptor *lead, size_t most, struct dsc$descriptor *detail)
{
    DSC_IN(prof);
    DSC_IN(suffix);
    DSC_IN(lead);
    DSC_IN(detail);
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
    /* text: the n bytes of b the note is read into (n <= NOTE_MAX, which a
     * descriptor holds) - and from here on the note itself */
    if (n && $VMS_STATUS_SUCCESS(dsc_view(&text, b, n)) && plat_read_head(&path, &text)) {
        /* cut in the middle of a character: drop the piece. If that does
         * not make it UTF-8, the fault is not at the end: all of it
         * stays, with every byte that is not ASCII shown as '?' (the
         * Windows Event Log takes the line as UTF-16, and an invalid byte
         * would lose all of it) */
        size_t all = n;
        while (n && trimmed < 3 && !utf8_valid_dx(&text)) {
            n--;
            trimmed++;
            dsc_view(&text, b, n);
        }
        if (!utf8_valid_dx(&text)) {
            n = all;
            dsc_view(&text, b, n);
            for (i = 0; i < n; i++)
                if (ch_at(&text, i) >= 0x80u) ch_put(&text, i, '?');
        }
        if (n) str$concat(detail, detail, lead, &text, DSC_END);
    }
    plat_remove_tree(&path);
    str$free1_dx(&path);
}

/*
* Function: worker_says
*
* Description: "; the worker says: ..." for a worker that did not deliver
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof or
*               detail are not a valid descriptor.
*               Through worker_note: changes w_nul; creates, moves or deletes
*               files and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void worker_says(const struct dsc$descriptor *prof, struct dsc$descriptor *detail)
{
    DSC_IN(prof);
    DSC_IN(detail);
    static const $DESCRIPTOR(k_says, "; the worker says: ");
    worker_note(prof, &k_note_err, &k_says, NOTE_MAX, detail);
}

/* "; fonts LibreOffice did not find: ..." for a document that was drawn
 * with other fonts than it names; nothing if it has all of them. The
 * worker keeps its list short (1000 bytes and a mark that there are
 * more); a longer one is a worker that does not keep to that, and is cut
 * here. */
#define FONTS_NOTE_MAX 1200u
/*
* Function: worker_fonts
*
* Description: Appends "; fonts LibreOffice did not find: " and the names from
*              the worker's .fonts note to line, if it left one (worker_note).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*       line       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof or line
*               are not a valid descriptor.
*               Through worker_note: changes w_nul; creates, moves or deletes
*               files and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void worker_fonts(const struct dsc$descriptor *prof, struct dsc$descriptor *line)
{
    DSC_IN(prof);
    DSC_IN(line);
    static const $DESCRIPTOR(k_fonts, "; fonts LibreOffice did not find: ");
    worker_note(prof, &k_note_fonts, &k_fonts, FONTS_NOTE_MAX, line);
}

/*
* Function: worker_forget
*
* Description: What the worker wrote goes when it has been read, or when nobody
*              wants to read it - the progress of a worker that delivered, the
*              fonts of a document that could not be shown: it does not lie
*              beside the PDF for as long as the session lasts.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof is not
*               a valid descriptor.
*               Through plat_remove_tree: changes w_nul; creates, moves or
*               deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void worker_forget(const struct dsc$descriptor *prof)
{
    DSC_IN(prof);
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

/*
* Function: app_fonts_dir
*
* Description: The directory of the extra fonts into dir: FontsDir if it is
*              configured, else "fonts" in the data directory. 1, or 0 if it
*              could not be built.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       dir        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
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
int app_fonts_dir(const config *c, struct dsc$descriptor *dir)
{
    BLK_IN(c, config);
    DSC_IN(dir);
    static const $DESCRIPTOR(k_fonts, "fonts");
    if (c->fonts_dir.dsc$w_length) return $VMS_STATUS_SUCCESS(str$copy_dx(dir, &c->fonts_dir));
    return $VMS_STATUS_SUCCESS(str$concat(dir, &c->data_dir, &k_path_sep, &k_fonts, DSC_END));
}

/*
* Function: fonts_give
*
* Description: The fonts for the job whose profile lo_profile_write() has just
*              written. Whatever fails here leaves a job with fewer fonts, and
*              the log line of its document says which it missed.
*
*              With them goes a note for the worker, <profile>.alias: the text
*              of FontAliases, if there is one. The profile has those pairs as
*              LibreOffice's replacement table (lo_profile.c); the worker needs
*              them to tell a font that was replaced on the administrator's
*              word from one that is missing (lokworker.c, "which of the fonts
*              LibreOffice names are missing").
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       prof       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through plat_fonts_copy, plat_mkdir, plat_write_text: writes
*               files, pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files.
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
static void fonts_give(const config *c, const struct dsc$descriptor *prof)
{
    BLK_IN(c, config);
    DSC_IN(prof);
    static const $DESCRIPTOR(k_user, "user");
    static const $DESCRIPTOR(k_fonts, "fonts");
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(to);
    fonts_found found;
    if (c->font_aliases.dsc$w_length &&
        $VMS_STATUS_SUCCESS(str$concat(&to, prof, &k_note_alias, DSC_END)))
        plat_write_text(&to, &c->font_aliases);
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

/*
* Function: app_fonts
*
* Description: The font files the server keeps for its documents - in FontsDir,
*              or in "fonts" below the data directory, which this creates - as
*              one line for the log: how many go to every worker, how many that
*              are named like fonts do not, or that there are none. Like
*              app_selftest it needs nothing app_start() sets up; the service
*              calls it before each self-test. report: class D.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       report     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Can give the memory of report back (it is empty then).
*               Through plat_fonts_copy, plat_mkdir: creates, moves or deletes
*               files and directories; opens or creates files.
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
void app_fonts(const config *c, struct dsc$descriptor *report)
{
    BLK_IN(c, config);
    DSC_IN(report);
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

/*
* Function: app_font_aliases
*
* Description: FontAliases as the workers get it, as one line for the log:
*              which font names are drawn with which other fonts, and how many
*              entries of the setting are left out because they are not a pair
*              of names. report (class D) stays empty if the setting is.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       report     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Can give the memory of report back (it is empty then).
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
void app_font_aliases(const config *c, struct dsc$descriptor *report)
{
    BLK_IN(c, config);
    DSC_IN(report);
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
    const struct dsc$descriptor *text = &c->font_aliases;   /* read by ch_at */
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
        if (i < len && ch_at(text, i) != ';') {
            if (ch_at(text, i) != ' ' && ch_at(text, i) != '\t') some = 1;
        } else {
            written += some ? 1u : 0u;
            some = 0;
        }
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
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor lo;       /* class D: what LibreOffice has, a line per name */
    struct dsc$descriptor os;       /* class D: what Windows offers the process       */
    unsigned lo_n, os_n;            /* names in each                                  */
} fontlists;
#define fontlists_BID BLK$K_FONTLISTS

/*
* Function: fontlists_init
*
* Description: Makes l two empty lists, with its control block head (dsc.h,
*              "control blocks").
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          fontlists *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: fontlists is a control block, made in one place
*
* Copyright: (C) Bruli, 2026
*
*/
static void fontlists_init(fontlists *l)
{
    blk_init(&l->blk, fontlists_BID, sizeof *l);
    dsc_init(&l->lo);
    dsc_init(&l->os);
    l->lo_n = 0;
    l->os_n = 0;
}

/*
* Function: fontlist_want
*
* Description: Asks the worker for its font lists: the worker writes them only
*              when it finds the file <profile>.want, because listing every
*              font costs time no ordinary conversion should pay. The content
*              is irrelevant - the file's existence is the request.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof is not
*               a valid descriptor.
*               Through plat_write_text: writes files, pipes or devices; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fontlist_want(const struct dsc$descriptor *prof)
{
    DSC_IN(prof);
    static const $DESCRIPTOR(k_yes, "fonts\n");
    $DESCRIPTOR_D(path);
    if ($VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_note_want, DSC_END)))
        plat_write_text(&path, &k_yes);
    str$free1_dx(&path);
}

/*
* Function: fontlist_read
*
* Description: one list the worker wrote, <prof><suffix>, as lines of fonts.txt
*              in out (class D); the number of names, 0 if there is no such
*              list
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*       suffix     dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof, suffix
*               or out are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*               Through plat_file_size, plat_read_head, plat_remove_tree:
*               changes w_nul; creates, moves or deletes files and directories;
*               opens or creates files.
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
static unsigned fontlist_read(const struct dsc$descriptor *prof, const struct dsc$descriptor *suffix,
                              struct dsc$descriptor *out)
{
    DSC_IN(prof);
    DSC_IN(suffix);
    DSC_IN(out);
    static const $DESCRIPTOR(k_eol, "\r\n");
    /* Up to 32 KB, in a class D string of exactly the size that is read
     * (STR$GET1_DX): STR$'s zone memory, with its guard checks - not the
     * stack. The buffer was a local array once and made this the largest
     * stack frame of the service (found with -Wframe-larger-than while
     * checking memory use for 0.30.550); a thread's stack is not where a
     * buffer of that size belongs: its end is a guard page, not a status. */
    $DESCRIPTOR_D(list);
    $DESCRIPTOR_D(path);
    unsigned short want;
    int64_t size;
    size_t n, i, from;
    unsigned names = 0;
    int full = 0;
    _Static_assert(FONTLIST_MAX <= 65535, "the font list must fit a string");
    str$free1_dx(out);
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, prof, suffix, DSC_END))) return 0;
    size = plat_file_size(&path);
    n = size <= 0 ? 0 : size > (int64_t) FONTLIST_MAX ? FONTLIST_MAX : (size_t) size;
    want = (unsigned short) n;
    if (n && $VMS_STATUS_SUCCESS(str$get1_dx(&want, &list)) && plat_read_head(&path, &list)) {
        /* the list's bytes, each read through its descriptor, i within n:
         * a name per line, until the text has no room for one more */
        for (i = 0, from = 0; !full && i <= n; i++) {
            struct dsc$descriptor name;
            $DESCRIPTOR_D(clean);
            if (i == n || ch_at(&list, i) == '\n') {
                /* a name the limit has cut in two is not one */
                dsc_part(&name, &list, from, i - from);
                if (i > from && !(i == n && size > (int64_t) FONTLIST_MAX) &&
                    $VMS_STATUS_SUCCESS(log_clean(&clean, &name, FONTLIST_NAME_MAX))) {
                    if ((size_t) out->dsc$w_length + clean.dsc$w_length + k_eol.dsc$w_length > FONTLIST_TEXT_MAX)
                        full = 1;
                    else if ($VMS_STATUS_SUCCESS(str$concat(out, out, &clean, &k_eol, DSC_END)))
                        names++;
                }
                from = i + 1;
            }
            str$free1_dx(&clean);
        }
    }
    plat_remove_tree(&path);
    str$free1_dx(&path);
    str$free1_dx(&list);
    return names;
}

/*
* Function: fontlist_keep
*
* Description: fonts.txt from what the first worker of a self-test answered,
*              and the line for the log about it (class D; empty if there was
*              no answer)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       l          fontlists *       const           IN
*       line       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or l is not a valid fontlists.
*               Can give the memory of line back (it is empty then).
*               Through plat_mkdir, plat_remove_tree, plat_write_text: changes
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files.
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
static void fontlist_keep(const config *c, const fontlists *l, struct dsc$descriptor *line)
{
    BLK_IN(c, config);
    BLK_IN(l, fontlists);
    DSC_IN(line);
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
        if (plat_write_text(&path, &text)) {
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
static const selftest_doc selftest_docs_[APP_SELFTEST_DOCS] = {
    { &st_text_what, &st_text_name, &st_text },
    { &st_sheet_what, &st_sheet_name, &st_sheet },
    { &st_book_what, &st_book_name, &st_book },
    { &st_show_what, &st_show_name, &st_show },
};
static const $ARRAY(selftest_docs, selftest_docs_);    /* each by its place */

/*
* Function: selftest_run
*
* Description: one conversion of a built-in document under configuration c: 1
*              if a PDF came out; otherwise why holds the reason (as the log
*              would show it for a user's document). *ms: how long the worker
*              ran. lists: NULL, or where the lists of the fonts this worker
*              has are put (see "which fonts a worker has").
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       doc        selftest_doc *    const           IN
*       why        dsc$descriptor *  -               IN/OUT
*       ms         uint64_t *        -               OUT
*       lists      fontlists *       -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config or lists is not a valid fontlists.
*               Can give the memory of why back (it is empty then).
*               Through fontlist_read, fontlist_want, fonts_give, is_pdf,
*               lo_profile_write, plat_mkdir_job and 4 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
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
static int selftest_run(const config *c, const selftest_doc *doc, struct dsc$descriptor *why, uint64_t *ms,
                        fontlists *lists)
{
    BLK_IN(c, config);
    DSC_IN(why);
    BLK_IN_OPT(lists, fontlists);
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
        !plat_write_text(&in, doc->content) ||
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

/*
* Function: sb_count
*
* Description: The number of bits set among the three lowest of set.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       set        int       -               IN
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
static int sb_count(int set)
{
    return (set & 1) + ((set >> 1) & 1) + ((set >> 2) & 1);
}

/*
* Function: sb_names
*
* Description: appends the registry names of the restrictions in set, joined by
*              " + "
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       set        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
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
static void sb_names(struct dsc$descriptor *line, int set)
{
    DSC_IN(line);
    static const $DESCRIPTOR(n_sids, "SandboxRestrictedSids");
    static const $DESCRIPTOR(n_mitig, "SandboxMitigations");
    static const $DESCRIPTOR(n_lowil, "SandboxLowIntegrity");
    static const $DESCRIPTOR(k_plus, " + ");
    static const struct dsc$descriptor *const names_[3] = { &n_sids, &n_mitig, &n_lowil };
    static const $ARRAY(names, names_);
    int i, first = 1;
    for (i = 0; i < 3; i++) {
        if (set & (1 << i)) {
            if (!first) str$append(line, &k_plus);
            str$append(line, (const struct dsc$descriptor *) arr_ptr(&names, (size_t) i));
            first = 0;
        }
    }
}

/*
* Function: selftest_try
*
* Description: The built-in document once more, with exactly the restrictions
*              in set switched on: 1 if a PDF came out, otherwise why says what
*              happened. The copy of the configuration is a shallow one - its
*              strings are the originals, only read here and never freed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       doc        selftest_doc *    const           IN
*       set        int               -               IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through selftest_run: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; changes security
*               settings of objects; writes the Event Log; may end the process.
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
static int selftest_try(const config *c, const selftest_doc *doc, int set, struct dsc$descriptor *why)
{
    BLK_IN(c, config);
    DSC_IN(why);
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
* Function: selftest_trial
*
* Description: After a self-test that passed with every restriction on: the
*              test document once more, under the two process mitigation
*              policies not yet in use as well (config.h, sandbox_trial:
*              dynamic code prohibited, strict handle checks), and whether
*              LibreOffice converted it appended to report - the data the
*              decision to switch them on needs, from every server at every
*              start, without putting a document of a user under them first
*              (security review 2026-12-20, finding 3). The verdict of the
*              self-test is not changed by it. Nothing is appended when the
*              service stops meanwhile: a conversion the stop has ended says
*              nothing about the policies.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       report     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through selftest_run: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; changes security
*               settings of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (security review 2026-12-20, finding 3: mitigations not yet used)
*
* Copyright: (C) Bruli, 2026
*
*/
static void selftest_trial(const config *c, struct dsc$descriptor *report)
{
    BLK_IN(c, config);
    DSC_IN(report);
    /* the passed line ends with the last document's time, without a stop */
    static const $DESCRIPTOR(m_head, ". Tried as well: the two process mitigations not yet in use (dynamic code "
                                     "prohibited, strict handle checks) - ");
    static const $DESCRIPTOR(m_yes, "LibreOffice converted the test document under them too.");
    static const $DESCRIPTOR(m_no, "LibreOffice does not convert the test document under them: ");
    static const $DESCRIPTOR(k_stop, ".");
    const selftest_doc *doc = (const selftest_doc *) arr_ref(&selftest_docs, 0, sizeof(selftest_doc));
    config t;
    uint64_t ms = 0;
    int ok;
    $DESCRIPTOR_D(why);
    /* a shallow copy, as selftest_try's: its strings are the originals */
    mem_move(&t, c, sizeof t);
    if (t.conv_timeout_s > APP_SELFTEST_TRY_S) t.conv_timeout_s = APP_SELFTEST_TRY_S;
    t.sandbox_trial = 1;
    ok = selftest_run(&t, doc, &why, &ms, NULL);
    if (!plat_stopping()) {
        if (ok) str$concat(report, report, &m_head, &m_yes, DSC_END);
        else str$concat(report, report, &m_head, &m_no, &why, &k_stop, DSC_END);
    }
    str$free1_dx(&why);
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

/*
* Function: selftest_passed
*
* Description: "the test document in 5210 ms, the test spreadsheet in 4870 ms,
*              the test Excel workbook in 4630 ms and the test PowerPoint
*              presentation in 4410 ms": the first n documents of the test,
*              which converted, with their times
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       line       dsc$descriptor *    -               IN/OUT
*       ms         dsc$descriptor_a *  const           IN
*       n          unsigned            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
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
static void selftest_passed(struct dsc$descriptor *line, const struct dsc$descriptor_a *ms, unsigned n)
{
    DSC_IN(line);
    ARR_IN(ms);
    selftest_doc d;
    static const $DESCRIPTOR(k_the, "the ");
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_next, ", ");
    static const $DESCRIPTOR(k_and, " and ");
    unsigned i;
    for (i = 0; i < n; i++) {
        if (i) str$append(line, i + 1 == n ? &k_and : &k_next);
        arr_get(&d, sizeof d, &selftest_docs, i);
        str$append(line, &k_the);
        str$append(line, d.what);
        line_ms(line, &k_in, arr_u64(ms, i));
    }
}

/*
* Function: sb_result
*
* Description: one result of the diagnosis: "<names> - converts", "<names> -
*              fails the same way" (as the test itself did: why0) or "<names> -
*              fails: <why>", after "; " unless it is the first of its list
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  -               IN/OUT
*       set        int               -               IN
*       ok         int               -               IN
*       why        dsc$descriptor *  const           IN
*       why0       dsc$descriptor *  const           IN
*       first      int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line, why or
*               why0 are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void sb_result(struct dsc$descriptor *line, int set, int ok, const struct dsc$descriptor *why,
                      const struct dsc$descriptor *why0, int first)
{
    DSC_IN(line);
    DSC_IN(why);
    DSC_IN(why0);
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
* Function: app_selftest
*
* Description: app_selftest() - see app.h. The diagnosis after a failed test:
*
*                0. The same restrictions once more, the document alone. If it
*                   converts now, the failure did not repeat, and the tries
*                   below would compare a failure that is not there with
*                   restrictions that are not its cause: the report says so
*                   and ends. (1.0.1430: on Windows Server 2025 the
*                   spreadsheet hung right after the service had started -
*                   every pair converted, and the report named one
*                   restriction to switch off; with all three it converted a
*                   few minutes later.)
*                1. All restrictions off. If the document still does not convert, the
*                   sandbox is not the cause, and that is all there is to find out
*                   here.
*                2. Each restriction that is configured, alone. A restriction only
*                   takes away: what LibreOffice does not run under one, it does not
*                   run under two. So the ones that fail alone are settled, and each
*                   comes with its own reason - they differ, and the reason is what
*                   tells where a restriction bites.
*                3. Two at a time, where all three are configured and at least two
*                   work alone: those pairs. (With two configured, the pair is the
*                   configuration, which is known to fail.)
*
*              The report lists every try, and ends with the largest set that
*              worked: what can stay switched on until the cause is removed -
*              where every pair worked, any two (no pair is better than the
*              others). An earlier version switched the restrictions off one at
*              a time and stopped at "more than one is in the way" - on the
*              first server where that happened, which ones and why was the
*              whole question.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       report     dsc$descriptor *  -               IN/OUT
*       fonts      dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report or
*               fonts are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes g_selftest_failed.
*               Through fontlist_keep, selftest_run, selftest_trial,
*               selftest_try: changes dsc_nul, g_evsrc, g_logdate, g_logfile
*               and w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; changes security settings
*               of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): fontlists made by fontlists_init
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       A pass with every restriction on tries the mitigations not yet used
*   2026-12-20  Bruli       Claude       The failed set tried once more first; every pair working: any two
*
* Copyright: (C) Bruli, 2026
*
*/
int app_selftest(const config *c, struct dsc$descriptor *report, struct dsc$descriptor *fonts)
{
    BLK_IN(c, config);
    DSC_IN(report);
    DSC_IN(fonts);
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
    static const $DESCRIPTOR(m_runs_any, " So it runs with any two of them left on and the third set to 0: it fails "
                                         "only with all three.");
    static const $DESCRIPTOR(m_again, ". Tried once more, alone and with the same restrictions: it fails");
    static const $DESCRIPTOR(m_again_same, " the same way");
    static const $DESCRIPTOR(m_again_ok, ". Tried once more, alone and with the same restrictions, it converted: "
                                         "the failure did not repeat, so it says nothing about the restrictions, "
                                         "and none is to be switched off for it.");
    static const $DESCRIPTOR(m_cut, " The remaining combinations were not tried: the tries so far took too long.");
    /* what failed is in the reason above (the worker's exit code in words,
     * LibreOffice's own text); these only say where not to look */
    static const $DESCRIPTOR(m_none, ". It fails with the sandbox restrictions switched off as well, so they are "
                                     "not the cause.");
    static const $DESCRIPTOR(m_nosb, ". No sandbox restriction is switched on, so none is the cause.");
    static const $DESCRIPTOR(k_stop, ".");
    static const int pairs_[3] = { SB_SIDS | SB_MITIG, SB_SIDS | SB_LOWIL, SB_MITIG | SB_LOWIL };
    static const $ARRAY(pairs, pairs_);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(other);
    fontlists lists;
    const selftest_doc *doc = NULL;         /* the one that did not convert */
    uint64_t ms_[APP_SELFTEST_DOCS], t_end, took;
    struct dsc$descriptor_a ms;             /* each document's time by its place */
    unsigned done;
    int on, i, ok, first, good = 0, best = 0, cut = 0, pair, pairs_ok = 0;
    ARR_OF(ms, ms_);

    fontlists_init(&lists);
    lists.lo_n = lists.os_n = 0;
    on = (c->sandbox_sids ? SB_SIDS : 0) | (c->sandbox_mitigations ? SB_MITIG : 0) |
         (c->sandbox_lowil ? SB_LOWIL : 0);
    for (done = 0; !doc && done < APP_SELFTEST_DOCS; done++) {
        /* the worker of the first document also says which fonts it has;
         * each document in its place in the table (arr_ref) */
        const selftest_doc *d = (const selftest_doc *) arr_ref(&selftest_docs, done, sizeof(selftest_doc));
        took = 0;
        if (!selftest_run(c, d, &why, &took, done ? NULL : &lists)) doc = d;
        arr_set_u64(&ms, done, took);
    }
    /* done: the documents that converted */
    if (doc) done--;
    /* the fonts: there whether or not the rest passes */
    fontlist_keep(c, &lists, fonts);
    str$free1_dx(&lists.lo);
    str$free1_dx(&lists.os);
    if (!doc) {
        str$copy_dx(report, &m_ok);
        selftest_passed(report, &ms, APP_SELFTEST_DOCS);
        /* "passed" is a statement about the restrictions that are on. A
         * server that got by with some of them switched off must not read
         * it as one about those. */
        if (on != SB_ALL) {
            str$append(report, &m_untested);
            sb_names(report, SB_ALL & ~on);
            str$append(report, &k_stop);
        }
        /* with all of them on: whether the two policies not yet in use
         * could join them (selftest_trial) - a statement, not a verdict */
        if (on == SB_ALL && !plat_stopping()) selftest_trial(c, report);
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
        selftest_passed(report, &ms, done);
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
    /* 0. once more as it was: whether there is a failure to diagnose */
    ok = selftest_try(c, doc, on, &other);
    if (plat_stopping()) goto out;
    if (ok) {
        str$append(report, &m_again_ok);
        goto out;
    }
    str$append(report, &m_again);
    if (str$compare_eql(&other, &why) == 0) {
        str$append(report, &m_again_same);
    } else {
        /* the full text of the first failure is in the report already; of
         * this one enough to tell the two apart */
        $DESCRIPTOR_D(cutw);
        if ($VMS_STATUS_SUCCESS(log_clean(&cutw, &other, SELFTEST_WHY_MAX)))
            str$concat(report, report, &k_colon, &cutw, DSC_END);
        str$free1_dx(&cutw);
    }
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
            pair = arr_int(&pairs, (size_t) i);
            if ((pair & good) != pair) continue;
            if (plat_mono_ms() > t_end) {
                cut = 1;
                break;
            }
            ok = selftest_try(c, doc, pair, &other);
            if (plat_stopping()) goto out;
            /* the heading with the first result: none, if time ran out
             * before the first pair */
            if (first) str$append(report, &m_pairs);
            sb_result(report, pair, ok, &other, &why, first);
            first = 0;
            if (ok && sb_count(best) < 2) best = pair;
            pairs_ok += ok ? 1 : 0;
        }
        if (!first) str$append(report, &k_stop);
    }
    if (cut) str$append(report, &m_cut);
    if (pairs_ok == 3) {
        str$append(report, &m_runs_any);
    } else if (best) {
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

/* ---- the OneNote view ---------------------------------------------------- */

/* A notebook is a folder: its sections are the .one files in it, and its
 * section groups are the folders in it, each a notebook of its own kind -
 * sections and groups again. The view shows them as OneNote Online - Office
 * Online Server's OneNote - shows them, measured against it on a notebook of
 * about a hundred sections in thirty groups: a column of tabs, the sections
 * of a folder first, in the order of the folder's index (.onetoc2), then its
 * groups, by name; a group's own tabs below it, indented, when it is opened.
 * The recycle bin of OneNote (the folder OneNote_RecycleBin) is not shown.
 *
 * The tree is learnt when the view is first asked for (convert_onenote): a
 * listing (EnumerateChildren) and the index of each folder. A section is read
 * only when its tab is chosen (onenote_document), as OneNote Online does -
 * that notebook is 300 MB of sections, and one page of all of them would be
 * more than a browser can be asked to load - or, within bounds, ahead of
 * that for the colour of its tab ("sections read ahead", below). Each
 * section is a document of its own (s<n>.html beside view.html), with the
 * tabs of the whole notebook and the pages of that section.
 *
 * Bounds: NB_NODES_MAX sections and groups, groups NB_DEPTH_MAX deep, and
 * NB_LISTS_MAX listings - what is beyond them is left out and counted. */
#define NB_NODES_MAX 512u
#define NB_DEPTH_MAX 8u
#define NB_LISTS_MAX 160u
/* the entries of one folder's listing that are looked at, and of its index */
#define NB_LIST_MAX  512u
#define NB_INDEX_MAX 1024u
/* the most bytes of an index's entries as the worker writes them (lokworker.c,
 * run_onetoc): a line an entry, 255 bytes of name at most */
#define NB_INDEX_LIST_MAX ((uint64_t) NB_INDEX_MAX * 280u)
/* a section's document: the section's pictures are in it (data: URIs, a
 * third larger than the pictures), so it is a multiple of what one section
 * may be */
#define ONE_VIEW_MAX ((uint64_t) 1024 * MB)
#define NB_NO_ORDER 0xFFFFFFFFu
/* no colour known: the value a section's file and an index say "none" with
 * (onemodel.h, ONE_NO_COLOUR - the service does not include the reader) */
#define NB_NO_COLOUR 0xFFFFFFFFu
#define NB_NO_PARENT 0xFFFFu
/* a section's state: not read yet, read (its document's part is in the job
 * directory), or not readable (its tab leads to a page that says so) */
enum { NB_NEW = 0, NB_READY = 1, NB_BAD = 2 };
/* what a listing's entry is */
enum { LK_OTHER = 0, LK_SECTION = 1, LK_INDEX = 2, LK_FOLDER = 3 };
/* how the host gave a notebook's section groups (notebook.how), for the log
 * line that tells an administrator - and the next version of this file - what
 * the host does: MS-WOPI lets a folder's listing name folders, and it lets a
 * listing be asked for by a path (X-WOPI-RelativeTarget); which of the two
 * SharePoint does is not written down anywhere */
#define NB_BY_FOLDER    0x1u     /* folders in a listing                        */
#define NB_BY_PATH      0x2u     /* a listing asked for by the group's path     */
#define NB_PATH_IGNORED 0x4u     /* ... answered with the notebook's own listing */

/* Why a group that only an index names is not shown - an index keeps the
 * entries of groups deleted long ago, and OneNote Online shows none of them.
 * Counted per reason (notebook.gone) for the log line, which so tells what
 * the host answers for a folder it does not have:
 *   NB_GONE_UNLISTED  the host lists folders, and none of that name: a host
 *                     that lists folders lists them all, so the group is not
 *                     asked for at all
 *   NB_GONE_NOTFOUND  asked for by its path: 404
 *   NB_GONE_EMPTY     asked for by its path: a listing with no section, no
 *                     index and no folder - a group OneNote made has its own
 *                     index at least, so an empty answer is a folder that is
 *                     not there (or no longer holds anything to show)
 *   NB_GONE_SAME      asked for by its path: the notebook's own listing - a
 *                     host that answers a path it does not have with the
 *                     folder above, or one that ignores the header
 *   NB_GONE_FAILED    asked for by its path: another failure (logged)      */
enum { NB_GONE_UNLISTED, NB_GONE_NOTFOUND, NB_GONE_EMPTY, NB_GONE_SAME, NB_GONE_FAILED, NB_GONE_N };

/* a section or a section group of the notebook, in the order of the tabs */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor name;   /* the file's or the folder's name, as listed */
    struct dsc$descriptor url;    /* a section's address, with the token the
                                   * host gave for it: wiped when freed. Empty
                                   * for a group                              */
    uint32_t order;               /* its number in the folder's index         */
    uint32_t colour;              /* a COLORREF (one_doc_colour), from the index
                                   * or, once read, from the section itself;
                                   * NB_NO_COLOUR while none is known         */
    uint16_t parent;              /* the group it is in, NB_NO_PARENT if none */
    uint8_t  depth;               /* 0 for the notebook's own                 */
    uint8_t  group;               /* 1 a section group                        */
    uint8_t  state;               /* a section's NB_*                         */
    uint8_t  late;                /* 1 a section that is not read ahead: it did
                                   * not fit or could not be read ahead
                                   * (nb_ahead_one), or it has been read and
                                   * is to be read again (onesave_done,
                                   * onepage_done) - read when its tab is
                                   * chosen                                   */
} nb_node;
#define nb_node_BID BLK$K_NB_NODE

typedef struct notebook {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    nb_node  node_[NB_NODES_MAX];  /* each in its place: nb_node_at       */
    unsigned n;
    unsigned more;                /* sections left out by the bounds         */
    unsigned lists;               /* listings asked for                      */
    unsigned how;                 /* NB_BY_* (above)                         */
    unsigned stale;               /* groups the index names that the host
                                   * does not have (deleted long ago)        */
    unsigned gone_[NB_GONE_N];    /* ... by reason (NB_GONE_*): nb_gone       */
    unsigned single;              /* a section opened by itself: its address
                                   * is the session's, with the session's
                                   * token                                   */
    unsigned cobalt;              /* how its sections are read: NB_COBALT_*
                                   * (nb_cobalt_offered)                     */
    uint64_t ahead;               /* the bytes of the sections read ahead, as
                                   * the host stated their sizes: at most
                                   * NB_AHEAD_MB of them (nb_ahead_one)      */
    unsigned pages;               /* the pages of the notebook asked for
                                   * (onenote_document), counted under
                                   * s->work: a request that reads ahead
                                   * ends when it sees another page asked
                                   * for (onenote_tints)                     */
    unsigned up_parts;            /* a picture the editing page uploads: its
                                   * parts so far (up<i>.bin in the job
                                   * directory) ...                          */
    uint64_t up_bytes;            /*   ... and their bytes (h_onenote_upload) */
} notebook;
/* How a notebook's sections are read. Through cobalt (MS-FSSHTTP: a Query
 * Changes, as OneNote Online reads a section) where the host offers it -
 * CheckFileInfo's SupportsCobalt, asked of the first section shown - and by
 * GetFile where it does not, or where a cobalt request went unanswered or
 * was answered with anything but 200. One answer is enough for the notebook:
 * its sections are files of one library. */
enum { NB_COBALT_UNKNOWN = 0, NB_COBALT_YES, NB_COBALT_NO };
#define notebook_BID BLK$K_NOTEBOOK

/* one folder's listing */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor name_[NB_LIST_MAX];  /* each by its place: nb_name */
    struct dsc$descriptor url_[NB_LIST_MAX];   /* ... nb_url                 */
    unsigned char kind_[NB_LIST_MAX];          /* ... nb_kind               */
    unsigned n, more;
} nb_list;
#define nb_list_BID BLK$K_NB_LIST

/*
* Function: nb_node_at
*
* Description: Node k of the notebook nb, in its place in the table (arr_ref: a
*              node is a control block the walk and the requests change in
*              place). A k beyond the table is a program error.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  const           IN
*       k          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static nb_node *nb_node_at(const notebook *nb, unsigned k)
{
    BLK_IN(nb, notebook);
    struct dsc$descriptor_a a;
    ARR_OF(a, nb->node_);
    return (nb_node *) arr_ref(&a, k, sizeof(nb_node));
}

/*
* Function: nb_gone
*
* Description: How many of the notebook's groups were found gone for the reason
*              w (NB_GONE_*), read from its table by index.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  const           IN
*       w          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_gone(const notebook *nb, unsigned w)
{
    BLK_IN(nb, notebook);
    struct dsc$descriptor_a a;
    ARR_OF(a, nb->gone_);
    return (unsigned) arr_u32(&a, w);
}

/*
* Function: nb_gone_set
*
* Description: Sets the count of the notebook's groups gone for the reason w to
*              v, in its place in the table.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  -               IN/OUT
*       w          unsigned    -               IN
*       v          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_gone_set(notebook *nb, unsigned w, unsigned v)
{
    BLK_IN(nb, notebook);
    struct dsc$descriptor_a a;
    ARR_OF(a, nb->gone_);
    arr_set_u32(&a, w, v);
}

/*
* Function: nb_name
*
* Description: The name of entry i of the listing l, in its place in the table
*              (arr_ref: str$ routines take the descriptor's address). An i
*              beyond the table is a program error.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       l          nb_list *  const           IN
*       i          unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor *nb_name(const nb_list *l, unsigned i)
{
    BLK_IN(l, nb_list);
    struct dsc$descriptor_a a;
    ARR_OF(a, l->name_);
    return (struct dsc$descriptor *) arr_ref(&a, i, sizeof(struct dsc$descriptor));
}

/*
* Function: nb_url
*
* Description: The address of entry i of the listing l, as nb_name gives its
*              name.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       l          nb_list *  const           IN
*       i          unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor *nb_url(const nb_list *l, unsigned i)
{
    BLK_IN(l, nb_list);
    struct dsc$descriptor_a a;
    ARR_OF(a, l->url_);
    return (struct dsc$descriptor *) arr_ref(&a, i, sizeof(struct dsc$descriptor));
}

/*
* Function: nb_kind
*
* Description: What entry i of the listing l is (LK_*), read from its table by
*              index.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       l          nb_list *  const           IN
*       i          unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_kind(const nb_list *l, unsigned i)
{
    BLK_IN(l, nb_list);
    struct dsc$descriptor_a a;
    ARR_OF(a, l->kind_);
    return arr_u8(&a, i);
}

/* an entry of a folder's index, as the worker wrote it; name is a view into
 * the worker's list */
typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor name;
    uint32_t order, colour;
    unsigned char group;
} nb_ix;
#define nb_ix_BID BLK$K_NB_IX

/* what the walk through the folders carries */
typedef struct {
    rq            *r;
    session       *s;
    const url_t   *src;          /* the notebook's folder                     */
    notebook      *nb;
    wopi_trace    *tr;
    nb_list       *root;         /* the notebook's own listing: a host that
                                  * ignores X-WOPI-RelativeTarget answers with
                                  * it (nb_same_list)                       */
    struct dsc$descriptor *prof; /* the worker's profile, for its notes      */
    unsigned       nidx;         /* indexes read so far (their file names)   */
    unsigned       miss;         /* why nb_folder found no group by a path
                                  * (NB_GONE_*), for its caller             */
} nb_ctx;

/*
* Function: nb_free
*
* Description: Gives back the memory of the notebook of a OneNote view: its
*              names, and its sections' addresses, which carry the host's
*              tokens and are overwritten before their memory goes back (STR$
*              does not clear what it frees).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*               Can give the memory of nb back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups, a section read when chosen)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_free(notebook *nb)
{
    BLK_IN_OPT(nb, notebook);
    unsigned i;
    if (!nb) return;
    for (i = 0; i < NB_NODES_MAX; i++) {
        dsc_wipe(&nb_node_at(nb, i)->url);
        str$free1_dx(&nb_node_at(nb, i)->url);
        str$free1_dx(&nb_node_at(nb, i)->name);
    }
    zfree(0, nb);
}

/*
* Function: nb_new
*
* Description: A notebook of no sections yet, in the default zone - it lives as
*              long as the session (nb_free, from app_session_free) - or NULL
*              if there is no memory for it.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups, a section read when chosen)
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static notebook *nb_new(void)
{
    notebook *nb = (notebook *) zalloc(0, sizeof *nb);
    unsigned i;
    if (!nb) return (notebook *) 0;
    mem_fill(nb, 0, sizeof *nb);
    blk_init(&nb->blk, notebook_BID, sizeof *nb);
    for (i = 0; i < NB_NODES_MAX; i++) {
        blk_init(&nb_node_at(nb, i)->blk, nb_node_BID, sizeof(nb_node));
        dsc_init(&nb_node_at(nb, i)->name);
        dsc_init(&nb_node_at(nb, i)->url);
    }
    return nb;
}

/*
* Function: nb_truncate
*
* Description: Takes the nodes from n on back off the notebook - a group whose
*              folder the host does not have, with what was added below it -
*              their addresses wiped.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  -               IN/OUT
*       n          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_truncate(notebook *nb, unsigned n)
{
    BLK_IN(nb, notebook);
    while (nb->n > n) {
        nb_node *e = nb_node_at(nb, --nb->n);
        dsc_wipe(&e->url);
        str$free1_dx(&e->url);
        str$free1_dx(&e->name);
    }
}

/*
* Function: is_index_name
*
* Description: 1 if name is that of a notebook's or a group's index (it ends in
*              ".onetoc2", in any case); else 0.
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
*   2026-12-06  Bruli       Claude       New (the order of a folder's sections)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_index_name(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_toc, ".onetoc2");
    struct dsc$descriptor tail;
    if (name->dsc$w_length <= k_toc.dsc$w_length) return 0;
    dsc_part(&tail, name, name->dsc$w_length - k_toc.dsc$w_length, k_toc.dsc$w_length);
    return str$case_blind_compare(&tail, &k_toc) == 0;
}

/*
* Function: nb_child
*
* Description: wopi_child_cb: notes each child of a folder with what it is - a
*              section (a .one file), the folder's index (.onetoc2), a folder
*              (its address is a WOPI folder's, whatever its name: a section
*              group), or something else, which is passed over. 0 (stop) only
*              when there is no memory for the copy.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       url        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or url
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Indexes and folders too (section groups)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_child(void *ctx, const struct dsc$descriptor *name, const struct dsc$descriptor *url)
{
    DSC_IN(name);
    DSC_IN(url);
    nb_list *l = (nb_list *) ctx;
    unsigned char kind = LK_OTHER;
    struct dsc$descriptor_a kinds;
    url_t u;
    $DESCRIPTOR_D(why);
    url_init(&u);
    if (url_parse(&u, url, &why) && policy_wopisrc_kind(&u.path) == WOPISRC_FOLDER) kind = LK_FOLDER;
    else if (is_section_name(name)) kind = LK_SECTION;
    else if (is_index_name(name)) kind = LK_INDEX;
    url_free(&u);
    str$free1_dx(&why);
    if (kind == LK_OTHER || !name->dsc$w_length) return 1;
    if (l->n == NB_LIST_MAX) {
        l->more++;
        return 1;
    }
    /* the entry into its place in the three tables */
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(nb_name(l, l->n), name)) ||
        !$VMS_STATUS_SUCCESS(str$copy_dx(nb_url(l, l->n), url)))
        return 0;
    ARR_OF(kinds, l->kind_);
    arr_set_u8(&kinds, l->n++, kind);
    return 1;
}

/*
* Function: nb_list_free
*
* Description: Gives back a folder's listing: its names, and its addresses,
*              which carry the host's tokens and are wiped first.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       l          nb_list *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list.
*               Can give the memory of l back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_list_free(rq *r, nb_list *l)
{
    BLK_IN_OPT(l, nb_list);
    unsigned i;
    if (!l) return;
    for (i = 0; i < NB_LIST_MAX; i++) {
        dsc_wipe(nb_url(l, i));
        str$free1_dx(nb_url(l, i));
        str$free1_dx(nb_name(l, i));
    }
    zfree(r->zone, l);
}

/*
* Function: nb_list_new
*
* Description: An empty listing, from the request's zone; NULL if there is no
*              memory for it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static nb_list *nb_list_new(rq *r)
{
    nb_list *l = (nb_list *) zalloc(r->zone, sizeof *l);
    unsigned i;
    if (!l) return (nb_list *) 0;
    mem_fill(l, 0, sizeof *l);
    blk_init(&l->blk, nb_list_BID, sizeof *l);
    for (i = 0; i < NB_LIST_MAX; i++) {
        dsc_init(nb_name(l, i));
        dsc_init(nb_url(l, i));
    }
    return l;
}

/*
* Function: child_src
*
* Description: The address and the token of a section or a section group from
*              the Url EnumerateChildren gave for it, into out (parsed, without
*              its access_token) and tok. The Url comes from the host, and the
*              next request of this server goes where it points, with a token
*              in it: it is used only if it is a WOPI resource of the kind
*              asked for - a file (WOPISRC_FILE) or a folder (WOPISRC_FOLDER),
*              policy_wopisrc_kind - of the same origin as the notebook: a
*              token is never sent to another host than the one that issued it
*              ("token trading", MS-WOPI). A Url without a token of its own is
*              given the notebook's. 1, or 0 with the reason in why.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       folder      url_t *           const           IN
*       url         dsc$descriptor *  const           IN
*       folder_tok  dsc$descriptor *  const           IN
*       kind        int               -               IN
*       out         url_t *           -               IN/OUT
*       tok         dsc$descriptor *  -               IN/OUT
*       why         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if url,
*               folder_tok, tok or why are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if folder is
*               not a valid url_t or out is not a valid url_t.
*               Can give the memory of tok back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       A folder's address too (kind)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       A token in a child's Url is held to the Bearer token rule
*
* Copyright: (C) Bruli, 2026
*
*/
static int child_src(const url_t *folder, const struct dsc$descriptor *url, const struct dsc$descriptor *folder_tok,
                     int kind, url_t *out, struct dsc$descriptor *tok, struct dsc$descriptor *why)
{
    BLK_IN(folder, url_t);
    DSC_IN(url);
    DSC_IN(folder_tok);
    BLK_IN(out, url_t);
    DSC_IN(tok);
    DSC_IN(why);
    static const $DESCRIPTOR(p_token, "access_token");
    static const $DESCRIPTOR(p_ttl, "access_token_ttl");
    static const $DESCRIPTOR(m_origin, "the address is on another host than the notebook");
    static const $DESCRIPTOR(m_shape, "the address is not that of a WOPI file");
    static const $DESCRIPTOR(m_shape_folder, "the address is not that of a WOPI folder");
    static const $DESCRIPTOR(m_token, "the address carries its token twice");
    static const $DESCRIPTOR(m_token_bad, "the address carries a token that is ");
    static const $DESCRIPTOR(k_qm, "?");
    static const $DESCRIPTOR(k_amp, "&");
    url_t u;
    $DESCRIPTOR_D(rebuilt);
    $DESCRIPTOR_D(query);
    $DESCRIPTOR_D(tw);
    struct dsc$descriptor piece, pname;
    size_t n, i, k, from = 0, bad = 0;
    int rc, ok = 0;
    url_init(&u);
    if (!url_parse(&u, url, why)) goto done;
    if (str$compare_eql(&u.origin, &folder->origin) != 0) { str$copy_dx(why, &m_origin); goto done; }
    if (policy_wopisrc_kind(&u.path) != kind) {
        str$copy_dx(why, kind == WOPISRC_FOLDER ? &m_shape_folder : &m_shape);
        goto done;
    }
    rc = param_get(&u.query, &p_token, 0, tok);
    if (rc < 0) { str$copy_dx(why, &m_token); goto done; }
    if (rc == 0 && !$VMS_STATUS_SUCCESS(str$copy_dx(tok, folder_tok))) goto done;
    /* The host's own token, but from a Url it wrote, percent-encoded: once
     * decoded it may hold what no Bearer token holds, and it goes into the
     * Authorization header as the browser's does (launch, wopi_token_ok) */
    if (!wopi_token_ok(tok, &bad)) {
        token_why(&tw, tok, bad);
        str$concat(why, &m_token_bad, &tw, DSC_END);
        dsc_wipe(tok);
        str$free1_dx(tok);
        goto done;
    }
    /* the query without the token: call() adds the token itself, and one
     * in the query as well would be sent twice. A byte loop over the query
     * alone, bounded by its length. */
    n = u.query.dsc$w_length;
    for (i = 0; i <= n; i++) {
        if (i < n && ch_at(&u.query, i) != '&') continue;
        dsc_part(&piece, &u.query, from, i - from);
        from = i + 1;
        if (!piece.dsc$w_length) continue;
        for (k = 0; k < piece.dsc$w_length && ch_at(&piece, k) != '='; k++)
            ;
        dsc_part(&pname, &piece, 0, k);
        if ((pname.dsc$w_length == p_token.dsc$w_length && str$case_blind_compare(&pname, &p_token) == 0) ||
            (pname.dsc$w_length == p_ttl.dsc$w_length && str$case_blind_compare(&pname, &p_ttl) == 0))
            continue;
        if ((query.dsc$w_length && !$VMS_STATUS_SUCCESS(str$append(&query, &k_amp))) ||
            !$VMS_STATUS_SUCCESS(str$append(&query, &piece)))
            goto done;
    }
    if (!$VMS_STATUS_SUCCESS(query.dsc$w_length ? str$concat(&rebuilt, &u.origin, &u.path, &k_qm, &query, DSC_END)
                                                : str$concat(&rebuilt, &u.origin, &u.path, DSC_END)))
        goto done;
    ok = url_parse(out, &rebuilt, why);
done:
    url_free(&u);
    str$free1_dx(&rebuilt);
    str$free1_dx(&query);
    str$free1_dx(&tw);
    return ok;
}

/*
* Function: section_heading
*
* Description: Appends the name of a section as its heading: the file name
*              without ".one", escaped.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of name strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static int section_heading(buf *b, const struct dsc$descriptor *name)
{
    BLK_IN(b, buf);
    DSC_IN(name);
    struct dsc$descriptor stem;
    dsc_part(&stem, name, 0, is_section_name(name) ? name->dsc$w_length - 4u : name->dsc$w_length);
    return buf_append_esc(b, &stem);
}

/*
* Function: one_place
*
* Description: Appends the worker's page of section i (src) to dst with each
*              {{@}} - the section's place, which the worker does not know -
*              written as "s<i>": the pages of the section become s<i>-1,
*              s<i>-2 ..., unique in the notebook, and the section's links and
*              rules name them so. Text from the section cannot hold the marker
*              (onehtml.c writes a brace of it as &#123;). 1, or 0 if dst has
*              failed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        buf *               -               IN/OUT
*       src        dsc64$descriptor *  const           IN
*       i          unsigned            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if src is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if dst is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the view as OneNote Online's)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int one_place(buf *dst, const struct dsc64$descriptor *src, unsigned i)
{
    BLK_IN(dst, buf);
    DSC64_IN(src);
    static const $DESCRIPTOR(k_mark, "{{@}}");
    static const $DESCRIPTOR(k_s, "s");
    struct dsc64$descriptor part;
    uint64_t from = 0, at;
    while ((at = dsc64_find(src, from, &k_mark)) != DSC64_NONE) {
        dsc64_part(&part, src, from, at - from);
        if (!(buf_append64(dst, &part) && buf_append(dst, &k_s) && buf_append_u64(dst, i))) return 0;
        from = at + k_mark.dsc$w_length;
    }
    dsc64_part(&part, src, from, src->dsc64$q_length - from);
    return buf_append64(dst, &part);
}

/*
* Function: nb_index_parse
*
* Description: The entries the worker wrote for a folder's index (lokworker.c,
*              run_onetoc: "S" or "G", the number, eight hex digits of colour,
*              the name - a line each) into ix, at most NB_INDEX_MAX; their
*              number. The worker is this program's own, but what it read came
*              from outside: a line that is not exactly of that shape is passed
*              over, and the names are only ever compared with the names the
*              host listed - never used as a path or written into the page.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc64$descriptor *  const           IN
*       ix         dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the order of a folder's sections)
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_index_parse(const struct dsc64$descriptor *list, const struct dsc$descriptor_a *ix)
{
    DSC64_IN(list);
    ARR_IN(ix);
    uint64_t n = list->dsc64$q_length, at = 0, e, p, k, v;
    unsigned got = 0, max = (unsigned) arr_count(ix), c, h;
    uint32_t order, colour;
    nb_ix x;
    int ok;
    /* each line read through the list's descriptor (rd_u8), each entry made
     * in x - its name a view of the list - and stored into its place */
    while (at < n && got < max) {
        order = 0;
        colour = 0;
        ok = 1;
        for (e = at; e < n && rd_u8(list, e) != '\n'; e++) {}
        /* "K " */
        p = at;
        if (e - p < 2 || (rd_u8(list, p) != 'S' && rd_u8(list, p) != 'G') || rd_u8(list, p + 1u) != ' ') ok = 0;
        else p += 2;
        /* the number: 1 to 10 digits, at most 0xFFFFFFFF */
        for (k = 0; ok && p < e && rd_u8(list, p) != ' '; p++, k++) {
            c = rd_u8(list, p);
            v = (uint64_t) order * 10u + (uint64_t) (c - '0');
            ok = c >= '0' && c <= '9' && k < 10 && v <= 0xFFFFFFFFu;
            if (ok) order = (uint32_t) v;
        }
        if (ok && (k == 0 || p >= e || rd_u8(list, p) != ' ')) ok = 0;
        if (ok) p++;
        /* the colour: 8 hex digits */
        for (k = 0; ok && k < 8; k++, p++) {
            c = p < e ? rd_u8(list, p) : 0u;
            h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16u;
            ok = h != 16u;
            if (ok) colour = (colour << 4) | h;
        }
        if (ok && (p >= e || rd_u8(list, p) != ' ')) ok = 0;
        if (ok) p++;
        /* the name: what is left of the line, 1 to 255 bytes */
        if (ok && (e - p == 0 || e - p > 255)) ok = 0;
        if (ok) {
            mem_fill(&x, 0, sizeof x);
            blk_init(&x.blk, nb_ix_BID, sizeof x);
            x.group = rd_u8(list, at) == 'G';
            x.order = order;
            x.colour = colour;
            if ($VMS_STATUS_SUCCESS(dsc64_text(&x.name, list, p, e - p))) arr_put(ix, got++, &x, sizeof x);
        }
        at = e + 1;
    }
    return got;
}

/*
* Function: nb_index
*
* Description: Reads the index of a folder - the listing's entry at - into ix:
*              fetched from the host with the token the listing gave for it,
*              into the job directory, and read by a worker (lokworker.c,
*              run_onetoc: the file is taken apart in the sandbox, not here),
*              whose list is kept in keep (ix's names are views into it). The
*              number of entries; 0 when the index could not be had, which is
*              logged and costs the folder its order only.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       c          nb_ctx *            -               IN/OUT
*       l          nb_list *           const           IN
*       at         unsigned            -               IN
*       ix         dsc$descriptor_a *  const           IN
*       keep       buf *               -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list or keep is not a valid buf.
*               Through log_ref, log_wopi, plat_read_file, plat_remove_tree,
*               plat_run_worker, wopi_get_file and 2 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the order of a folder's sections)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       keep's check made once, not twice
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_index(nb_ctx *c, const nb_list *l, unsigned at, const struct dsc$descriptor_a *ix, buf *keep)
{
    BLK_IN(l, nb_list);
    BLK_IN(keep, buf);
    ARR_IN(ix);
    static const $DESCRIPTOR(l_skip, "OneNote: index skipped");
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_failed, "OneNote: index not read");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_idx, "idx");
    static const $DESCRIPTOR(k_dot_toc, ".onetoc2");
    static const $DESCRIPTOR(k_dot_txt, ".txt");
    rq *r = c->r;
    session *s = c->s;
    /* strings of the function's own, not the request's (rq_dsc): a notebook
     * has dozens of folders, and the request's pool is for a request */
    $DESCRIPTOR_D(in);
    $DESCRIPTOR_D(out);
    $DESCRIPTOR_D(tok);
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(detail);
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    url_t csrc;
    unsigned got = 0;
    int st = 0, rc, named = 0;
    url_init(&csrc);
    /* jobdir/idx<n>.onetoc2 and idx<n>.txt: names of this file's own; the
     * worker reads a file by what its name ends in */
    if (!$VMS_STATUS_SUCCESS(str$concat(&in, &s->jobdir, &k_path_sep, &k_idx, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(&in, c->nidx)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&out, &in, &k_dot_txt, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$append(&in, &k_dot_toc))) {
        r->oom = 1;
        goto done;
    }
    c->nidx++;
    named = 1;
    if (!child_src(c->src, nb_url(l, at), &s->token, WOPISRC_FILE, &csrc, &tok, &why)) {
        str$concat(&detail, nb_name(l, at), &k_sep2, &why, DSC_END);
        log_ref(r, LOG_WARN, &l_skip, &detail);
        goto done;
    }
    if (!wopi_get_file(g_cfg, &csrc, &tok, max, &in, r->zone, c->tr, &st, &err)) {
        log_wopi(LOG_WARN, &l_getfile, &err, st, &csrc, c->tr);
        goto done;
    }
    rc = plat_run_worker(g_cfg, c->prof, &in, &out, &err);
    if (rc == CONV_OK && plat_read_file(&out, keep, NB_INDEX_LIST_MAX)) {
        got = nb_index_parse(&keep->d, ix);
    } else {
        str$concat(&detail, nb_name(l, at), &k_sep2, &err, DSC_END);
        worker_says(c->prof, &detail);
        log_ref(r, LOG_WARN, &l_failed, &detail);
    }
    worker_forget(c->prof);
done:
    dsc_wipe(&tok);
    /* only files this function named: never a path left half-built */
    if (named) {
        plat_remove_tree(&in);
        plat_remove_tree(&out);
    }
    url_free(&csrc);
    str$free1_dx(&in);
    str$free1_dx(&out);
    str$free1_dx(&tok);
    str$free1_dx(&err);
    str$free1_dx(&why);
    str$free1_dx(&detail);
    return got;
}

/*
* Function: nb_add
*
* Description: Adds a section (url its address with its token) or a group (url
*              NULL) to the notebook, below parent at depth; its index.
*              NB_NODES_MAX if the notebook is full - the entry is then counted
*              as left out - or there is no memory.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       nb         notebook *        -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       url        dsc$descriptor *  const           IN
*       order      uint32_t          -               IN
*       colour     uint32_t          -               IN
*       parent     unsigned          -               IN
*       depth      unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or url
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       A new entry is not left out of reading ahead (late)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_add(notebook *nb, const struct dsc$descriptor *name, const struct dsc$descriptor *url,
                       uint32_t order, uint32_t colour, unsigned parent, unsigned depth)
{
    BLK_IN(nb, notebook);
    DSC_IN(name);
    DSC_IN_OPT(url);
    nb_node *e;
    if (nb->n == NB_NODES_MAX) {
        if (url) nb->more++;
        return NB_NODES_MAX;
    }
    e = nb_node_at(nb, nb->n);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&e->name, name)) ||
        (url && !$VMS_STATUS_SUCCESS(str$copy_dx(&e->url, url)))) {
        dsc_wipe(&e->url);
        str$free1_dx(&e->url);
        str$free1_dx(&e->name);
        return NB_NODES_MAX;
    }
    e->order = order;
    e->colour = colour;
    e->parent = (uint16_t) parent;
    e->depth = (uint8_t) depth;
    e->group = url ? 0 : 1;
    e->state = NB_NEW;
    e->late = 0;
    return nb->n++;
}

/*
* Function: nb_same_list
*
* Description: 1 if the listing l has the very names of the notebook's own
*              listing, in its order: the answer of a host that does not know
*              X-WOPI-RelativeTarget and lists the folder addressed - the
*              notebook - instead of the one the path names. Else 0.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       l          nb_list *  const           IN
*       root       nb_list *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list or root is not a valid nb_list.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups listed by their path)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_same_list(const nb_list *l, const nb_list *root)
{
    BLK_IN(l, nb_list);
    BLK_IN_OPT(root, nb_list);
    unsigned i;
    int same = 0;
    if (root && l->n == root->n) {
        same = 1;
        for (i = 0; same && i < l->n; i++) same = str$compare_eql(nb_name(l, i), nb_name(root, i)) == 0;
    }
    return same;
}

/*
* Function: nb_same_name
*
* Description: 1 if a and b are the same name as a document library takes
*              names: of the same length, and alike but for the case of their
*              ASCII letters. The length is asked first because
*              STR$CASE_BLIND_COMPARE pads the shorter string with blanks -
*              "abc" and "abc " would be one name (dsc.h, "comparisons"). Its
*              folding of the DEC Multinational letters cannot make two
*              different names of well-formed UTF-8 alike: it changes lead
*              bytes only (0xE0-0xFE to 0xC0-0xDE), in both names at once, and
*              a lead byte of another length is followed by a different number
*              of continuation bytes.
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
*   2026-12-13  Bruli       Claude       New: names compared with their lengths, as dsc.h asks
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_same_name(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    DSC_IN(a);
    DSC_IN(b);
    return a->dsc$w_length == b->dsc$w_length && str$case_blind_compare(a, b) == 0;
}

/*
* Function: nb_name_cmp
*
* Description: The order of two names in the tabs: case-blind, by code unit,
*              and by the exact bytes where they are alike in that - so that
*              the order does not depend on the order the host listed them in.
*              OneNote Online orders a folder's groups so: "-tbd-01" before "02
*              Daily Tasks" before "Legacy". Negative, 0 or positive.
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
*   2026-12-06  Bruli       Claude       New (section groups)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_name_cmp(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    DSC_IN(a);
    DSC_IN(b);
    int k = str$case_blind_compare(a, b);
    return k ? k : str$compare(a, b);
}

/*
* Function: nb_section_cmp
*
* Description: The order of two sections the index does not place (nb_folder):
*              by the names their tabs show - the file's name without ".one" -,
*              as nb_name_cmp compares, and the whole names only where those
*              are the same. Compared with ".one", a name that goes on after
*              another would come before it whenever what follows is lower than
*              the point: "neu 2.one" before "neu.one", as the space is - and
*              so "neu 2" before "neu", the opposite of OneNote's order for the
*              sections it finds in a notebook's folder (before 1.0.1400).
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
*   2026-12-20  Bruli       Claude       New (sections without a place in the index ordered as their tabs read)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_section_cmp(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    DSC_IN(a);
    DSC_IN(b);
    struct dsc$descriptor sa, sb;
    int k;
    /* a section's name ends in ".one" (is_section_name: nb_child lists
     * nothing else as a section), and the stem is what is before it */
    dsc_part(&sa, a, 0, is_section_name(a) ? a->dsc$w_length - 4u : a->dsc$w_length);
    dsc_part(&sb, b, 0, is_section_name(b) ? b->dsc$w_length - 4u : b->dsc$w_length);
    k = nb_name_cmp(&sa, &sb);
    return k ? k : nb_name_cmp(a, b);
}

/*
* Function: nb_ord_name
*
* Description: The name of the group at place v of nb_folder's order: the
*              listing's entry v below NB_LIST_MAX, the index's entry v -
*              NB_LIST_MAX from there on (in its place in the table: the name
*              is a view of the index's list).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       l          nb_list *           const           IN
*       ix         dsc$descriptor_a *  const           IN
*       v          unsigned            -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if l is not a
*               valid nb_list.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *nb_ord_name(const nb_list *l, const struct dsc$descriptor_a *ix, unsigned v)
{
    BLK_IN(l, nb_list);
    ARR_IN(ix);
    return v < NB_LIST_MAX ? nb_name(l, v)
                           : &((const nb_ix *) arr_ref(ix, v - NB_LIST_MAX, sizeof(nb_ix)))->name;
}

/*
* Function: nb_folder
*
* Description: Lists the folder of a notebook and adds what is in it, at depth
*              and below parent: its sections, in the order its index gives
*              (those it does not name after them, by name), then its section
*              groups by name, each with what is in it - the way OneNote Online
*              shows a notebook. A group is a folder the listing names (folder:
*              its address, with tok), or one the index names that the listing
*              does not - an index keeps the names of groups that were deleted
*              long ago, and OneNote Online shows none of them. From a host
*              that lists folders such a name is a deleted group, counted and
*              not asked for; from one that lists none it is asked for by its
*              path from the notebook (path; MS-WOPI's X-WOPI-RelativeTarget)
*              and not shown if the answer is 404, an empty listing or the
*              notebook's own listing. OneNote's recycle bin is not shown. 1 if
*              the folder was listed; 0 if not, with the reason in c->miss
*              (NB_GONE_*) - logged, unless the host said it has no such
*              folder.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          nb_ctx *          -               IN/OUT
*       folder     url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       path       dsc$descriptor *  const           IN
*       depth      unsigned          -               IN
*       parent     unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok or path
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if folder is
*               not a valid url_t.
*               Through log_ref, log_wopi, nb_index, wopi_children: changes
*               dsc_nul, g_evsrc, g_logdate, g_logfile and w_nul; writes files,
*               pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; starts, ends or controls
*               processes and jobs; sends on the network; changes security
*               settings of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups)
*   2026-12-07  Bruli       Claude       A group only the index names: shown only if the host has it
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Names compared by nb_same_name: their lengths too (dsc.h)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       Sections the index does not place ordered by their tabs' names
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_folder(nb_ctx *c, const url_t *folder, const struct dsc$descriptor *tok,
                     const struct dsc$descriptor *path, unsigned depth, unsigned parent)
{
    BLK_IN_OPT(folder, url_t);
    DSC_IN_OPT(tok);
    DSC_IN(path);
    static const $DESCRIPTOR(l_children, "EnumerateChildren failed");
    static const $DESCRIPTOR(l_skip, "OneNote: section group skipped");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_slash, "/");
    static const $DESCRIPTOR(k_bin, "OneNote_RecycleBin");
    rq *r = c->r;
    notebook *nb = c->nb;
    nb_list *l = (nb_list *) 0;
    /* the folder's index (nb_ix), the places of its sections and groups in
     * the listing - NB_LIST_MAX + j for the index's entry j - and, for the
     * sorting, each section's number and colour: array descriptors of zone
     * memory, every element by index */
    struct dsc$descriptor_a ix, ord, sorder, scolour;
    nb_ix x, y;
    unsigned nix = 0, i, j, k, ns = 0, ng = 0, li, w;
    uint32_t lo, lc;
    int found;
    /* the function's own strings, not the request's (rq_dsc): it is called
     * once a folder, and the request's pool is for a request */
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(sub);
    $DESCRIPTOR_D(gtok);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(detail);
    buf keep;
    int st = 0, ok = 0;
    buf_init(&keep, r->zone, (size_t) NB_INDEX_LIST_MAX);
    arr_view(&ix, (void *) 0, sizeof(nb_ix), 0);
    arr_view(&ord, (void *) 0, sizeof(unsigned), 0);
    arr_view(&sorder, (void *) 0, sizeof(uint32_t), 0);
    arr_view(&scolour, (void *) 0, sizeof(uint32_t), 0);
    if (nb->lists == NB_LISTS_MAX) goto done;
    nb->lists++;
    l = nb_list_new(r);
    if (!l || !$VMS_STATUS_SUCCESS(arr_get1(&ix, sizeof(nb_ix), NB_INDEX_MAX, r->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&ord, sizeof(unsigned), NB_LIST_MAX * 2u, r->zone))) {
        r->oom = 1;
        goto done;
    }
    /* the folder itself, or - by its path - one below the notebook */
    c->miss = NB_GONE_FAILED;
    if (!wopi_children(g_cfg, folder ? folder : c->src, folder ? tok : &c->s->token, folder ? NULL : path,
                       r->zone, nb_child, l, c->tr, &st, &err)) {
        if (st != 404) log_wopi(LOG_WARN, &l_children, &err, st, folder ? folder : c->src, c->tr);
        else c->miss = NB_GONE_NOTFOUND;
        goto done;
    }
    if (!folder && path->dsc$w_length) {
        /* A group asked for by its path. Not every answer of 200 is the
         * folder: what a host answers for a path it does not have is not
         * written down - SharePoint showed groups an index still named
         * after they had been deleted. Two answers are taken as "no such
         * folder": the notebook's own listing (the folder above, or the
         * header ignored - which of the two, the walk tells at its end,
         * convert_onenote), and an empty one. Neither ends the walk:
         * another path may still be a folder the host has. */
        if (nb_same_list(l, c->root)) {
            c->miss = NB_GONE_SAME;
            goto done;
        }
        found = 0;
        for (i = 0; !found && i < l->n; i++)
            found = nb_kind(l, i) == LK_SECTION || nb_kind(l, i) == LK_INDEX || nb_kind(l, i) == LK_FOLDER;
        if (!found) {
            c->miss = NB_GONE_EMPTY;
            goto done;
        }
        nb->how |= NB_BY_PATH;
    }
    if (depth == 0 && !c->root) c->root = l;
    ok = 1;

    /* the index, if the folder has one: the order of its sections, and the
     * names of its groups */
    found = 0;
    for (i = 0; !found && i < l->n; i++) {
        found = nb_kind(l, i) == LK_INDEX;
        if (found) nix = nb_index(c, l, i, &ix, &keep);
    }

    /* the sections: each with its number in the index (the first entry of
     * its name - an index carries the entries of deleted sections too, some
     * with a name a section has now) and its colour there, if any */
    for (i = 0; i < l->n; i++)
        if (nb_kind(l, i) == LK_SECTION) arr_set_u32(&ord, ns++, i);
    if (!$VMS_STATUS_SUCCESS(arr_get1(&sorder, sizeof(uint32_t), ns ? ns : 1u, r->zone)) ||
        !$VMS_STATUS_SUCCESS(arr_get1(&scolour, sizeof(uint32_t), ns ? ns : 1u, r->zone))) {
        r->oom = 1;
        goto done;
    }
    for (k = 0; k < ns; k++) {
        arr_set_u32(&sorder, k, NB_NO_ORDER);
        arr_set_u32(&scolour, k, NB_NO_COLOUR);
        found = 0;
        for (j = 0; !found && j < nix; j++) {
            arr_get(&x, sizeof x, &ix, j);
            found = !x.group && nb_same_name(&x.name, nb_name(l, arr_u32(&ord, k)));
            if (found) {
                arr_set_u32(&sorder, k, x.order);
                if (x.colour != NB_NO_COLOUR) arr_set_u32(&scolour, k, x.colour);
            }
        }
    }
    /* by the index's number, then by the name the tab shows (an insertion
     * sort: a folder has some dozens of sections); those the index does not
     * place - NB_NO_ORDER, the highest - come after the others, by name
     * (nb_section_cmp) */
    for (k = 1; k < ns; k++) {
        li = arr_u32(&ord, k);
        lo = arr_u32(&sorder, k);
        lc = arr_u32(&scolour, k);
        for (j = k; j > 0 && (arr_u32(&sorder, j - 1u) > lo ||
                              (arr_u32(&sorder, j - 1u) == lo &&
                               nb_section_cmp(nb_name(l, arr_u32(&ord, j - 1u)), nb_name(l, li)) > 0)); j--) {
            arr_set_u32(&ord, j, arr_u32(&ord, j - 1u));
            arr_set_u32(&sorder, j, arr_u32(&sorder, j - 1u));
            arr_set_u32(&scolour, j, arr_u32(&scolour, j - 1u));
        }
        arr_set_u32(&ord, j, li);
        arr_set_u32(&sorder, j, lo);
        arr_set_u32(&scolour, j, lc);
    }
    for (k = 0; k < ns; k++)
        (void) nb_add(nb, nb_name(l, arr_u32(&ord, k)), nb_url(l, arr_u32(&ord, k)), arr_u32(&sorder, k),
                      arr_u32(&scolour, k), parent, depth);

    /* the groups: the folders listed, then those only the index names (in
     * ord after them, as index entries: NB_LIST_MAX + j), each name once.
     * A host that lists folders - in this listing or in one before it, the
     * notebook's own coming first - lists all of them: a name only the
     * index has is a group deleted long ago, counted and not asked for.
     * Only from a host that lists no folders is such a name asked for by
     * its path. (The recycle bin, a folder too, says that the host lists
     * folders as well as any other.) */
    for (i = 0; i < l->n; i++) {
        if (nb_kind(l, i) == LK_FOLDER) {
            nb->how |= NB_BY_FOLDER;
            if (!nb_same_name(nb_name(l, i), &k_bin)) arr_set_u32(&ord, ng++, i);
        }
    }
    for (j = 0; j < nix && ng < NB_LIST_MAX * 2u; j++) {
        arr_get(&x, sizeof x, &ix, j);
        found = !x.group || nb_same_name(&x.name, &k_bin);
        /* a name listed already, as a folder or by the index before */
        for (k = 0; !found && k < ng; k++) found = nb_same_name(nb_ord_name(l, &ix, arr_u32(&ord, k)), &x.name);
        if (!found && (nb->how & NB_BY_FOLDER)) {
            /* each name once here too: an index may name a group twice */
            for (k = 0; !found && k < j; k++) {
                arr_get(&y, sizeof y, &ix, k);
                found = y.group && nb_same_name(&y.name, &x.name);
            }
            if (!found) {
                nb->stale++;
                nb_gone_set(nb, NB_GONE_UNLISTED, nb_gone(nb, NB_GONE_UNLISTED) + 1u);
            }
        } else if (!found) {
            arr_set_u32(&ord, ng++, NB_LIST_MAX + j);
        }
    }
    for (k = 1; k < ng; k++) {
        unsigned v = arr_u32(&ord, k);
        const struct dsc$descriptor *vn = nb_ord_name(l, &ix, v);
        for (j = k; j > 0 && nb_name_cmp(nb_ord_name(l, &ix, arr_u32(&ord, j - 1u)), vn) > 0; j--)
            arr_set_u32(&ord, j, arr_u32(&ord, j - 1u));
        arr_set_u32(&ord, j, v);
    }
    for (k = 0; k < ng; k++) {
        unsigned v = arr_u32(&ord, k), g, before = nb->n;
        const struct dsc$descriptor *gname = nb_ord_name(l, &ix, v);
        int listed;
        if (depth + 1 >= NB_DEPTH_MAX) continue;
        g = nb_add(nb, gname, (const struct dsc$descriptor *) 0, NB_NO_ORDER, NB_NO_COLOUR, parent, depth);
        if (g == NB_NODES_MAX) break;
        if (!$VMS_STATUS_SUCCESS(path->dsc$w_length ? str$concat(&sub, path, &k_slash, gname, DSC_END)
                                                    : str$copy_dx(&sub, gname))) {
            r->oom = 1;
            break;
        }
        if (v < NB_LIST_MAX) {
            /* a folder the host listed, at its own address */
            url_t gsrc;
            url_init(&gsrc);
            nb->how |= NB_BY_FOLDER;
            if (child_src(c->src, nb_url(l, v), tok ? tok : &c->s->token, WOPISRC_FOLDER, &gsrc, &gtok, &why)) {
                (void) nb_folder(c, &gsrc, &gtok, &sub, depth + 1, g);
            } else {
                str$concat(&detail, gname, &k_sep2, &why, DSC_END);
                log_ref(r, LOG_WARN, &l_skip, &detail);
            }
            dsc_wipe(&gtok);
            url_free(&gsrc);
        } else {
            /* one only the index names: by its path, and gone if the host
             * has no such folder (nb_folder says why, in c->miss) */
            listed = nb_folder(c, (const url_t *) 0, (const struct dsc$descriptor *) 0, &sub, depth + 1, g);
            if (!listed) {
                nb_truncate(nb, before);
                w = c->miss < NB_GONE_N ? c->miss : NB_GONE_FAILED;
                nb->stale++;
                nb_gone_set(nb, w, nb_gone(nb, w) + 1u);
            }
        }
    }
done:
    if (l && c->root == l) {
        /* the notebook's own listing is kept by the caller until the walk
         * is over: groups below compare their listings with it */
    } else {
        nb_list_free(r, l);
    }
    arr_free1(&ix, r->zone);
    arr_free1(&ord, r->zone);
    arr_free1(&sorder, r->zone);
    arr_free1(&scolour, r->zone);
    buf_free(&keep);
    dsc_wipe(&gtok);
    str$free1_dx(&err);
    str$free1_dx(&sub);
    str$free1_dx(&gtok);
    str$free1_dx(&why);
    str$free1_dx(&detail);
    return ok;
}

/*
* Function: nb_cobalt_offered
*
* Description: 1 if the notebook's sections are to be read through cobalt. The
*              first time it is asked, the host is: CheckFileInfo of the
*              section csrc (token tok), whose SupportsCobalt says whether the
*              host has ExecuteCellStorageRequest; the answer is kept for the
*              notebook (nb->cobalt) and logged once. A CheckFileInfo that
*              fails counts as "not offered" - the section is then read by
*              GetFile, which reports its own failure if the host has one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       nb         notebook *        -               IN/OUT
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, wopi_check_file_info: changes
*               g_evsrc, g_logdate and g_logfile; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_cobalt_offered(rq *r, notebook *nb, const url_t *csrc, const struct dsc$descriptor *tok,
                             wopi_trace *tr)
{
    BLK_IN(nb, notebook);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(l_how, "OneNote: how sections are read");
    static const $DESCRIPTOR(k_yes, "through cobalt (MS-FSSHTTP), as OneNote Online reads them: the host offers "
                                    "it (SupportsCobalt)");
    static const $DESCRIPTOR(k_no, "by GetFile: the host does not offer cobalt (SupportsCobalt)");
    struct dsc$descriptor *err = rq_dsc(r);
    cfi f;
    int st = 0;
    if (nb->cobalt == NB_COBALT_UNKNOWN) {
        cfi_init(&f);
        if (!wopi_check_file_info(g_cfg, csrc, tok, r->zone, &f, tr, &st, err) || st != 200) {
            log_wopi(LOG_WARN, &l_cfi, err, st, csrc, tr);
            nb->cobalt = NB_COBALT_NO;
        } else {
            nb->cobalt = f.supports_cobalt ? NB_COBALT_YES : NB_COBALT_NO;
            log_ref(r, LOG_INFO, &l_how, f.supports_cobalt ? &k_yes : &k_no);
        }
        cfi_free(&f);
    }
    return nb->cobalt == NB_COBALT_YES;
}

/*
* Function: nb_cobalt_read
*
* Description: Section k read through cobalt: the request that reads a whole
*              section (wopi_cobalt_query) is written to the job directory and
*              sent to the section csrc (token tok); the answer goes to in, and
*              the worker turns it into the section's pages (out), reading it
*              as it reads any section (onepkg.h, one_pkg_read_cobalt). 1 if
*              that gave the pages. 0 if not, logged with the reason: a host
*              that does not answer, or answers with another status than 200,
*              is not asked again for this notebook (nb->cobalt), and a worker
*              that could not read the answer - a partial answer, an error the
*              answer reports - leaves the next section to try again. Either
*              way the caller reads the section by GetFile instead.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, in,
*               prof or out are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, plat_remove_tree, plat_run_worker,
*               wopi_cobalt, worker_forget and 1 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (sections read through cobalt)
*   2026-12-12  Bruli       Claude       The request sent in MS-FSSHTTP's XML (wopi_cobalt)
*   2026-12-13  Bruli       Claude       The log line of an unread answer names its Content-Type and Content-Encoding
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_cobalt_read(rq *r, session *s, unsigned k, const url_t *csrc, const struct dsc$descriptor *tok,
                          const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                          const struct dsc$descriptor *out, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_cobalt, "cobalt request failed");
    static const $DESCRIPTOR(l_unread, "OneNote: section not read through cobalt, read by GetFile");
    static const $DESCRIPTOR(k_query, "query");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    static const $DESCRIPTOR(k_sep2, ": ");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *err = rq_dsc(r), *detail = rq_dsc(r);
    struct dsc64$descriptor body;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int st = 0, rc, done = 0;

    /* jobdir/query<k>.xml: the request as it is sent, a name of this
     * file's own (wopi_cobalt writes it) */
    wopi_cobalt_query(&body);
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, k)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml))) {
        r->oom = 1;
        return 0;
    }
    if (!wopi_cobalt(g_cfg, csrc, tok, &body, (const struct dsc$descriptor *) 0, q, max, in, r->zone, tr, &st,
                     err) || st != 200) {
        /* the host does not take the request (or did not answer): the
         * notebook's sections are read by GetFile from now on */
        log_wopi(LOG_WARN, &l_cobalt, err, st, csrc, tr);
        nb->cobalt = NB_COBALT_NO;
    } else {
        rc = plat_run_worker(g_cfg, prof, in, out, err);
        if (rc == CONV_OK) {
            done = 1;
        } else {
            str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, err, DSC_END);
            /* how the host sent it, and what the worker met in it (its
             * size and first bytes): an answer in a form the reader does
             * not know is named by this line */
            wopi_answer_append(detail, tr);
            worker_says(prof, detail);
            log_ref(r, LOG_WARN, &l_unread, detail);
            plat_remove_tree(out);
            /* read: what the worker wrote goes, so that the notes of the
             * GetFile read after this one are that read's alone */
            worker_forget(prof);
        }
    }
    plat_remove_tree(q);
    return done;
}

/* a section that reading ahead left for when its tab is chosen, and why
 * (nb_ahead_one; nb_section, where the section could not be read) */
static const $DESCRIPTOR(l_one_late, "OneNote: section not read ahead, read when its tab is chosen");

/*
* Function: nb_section_src
*
* Description: The address and the token a section e of the session's notebook
*              is asked for with, into csrc and tok: the session's own address
*              and token where the view is of one section (single), else what
*              the host's listing gave for the section (child_src, which takes
*              it only if it is a file of the notebook's host). 1, or 0 with
*              the reason in why. tok is the caller's to wipe.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          session *         -               IN/OUT
*       e          nb_node *         const           IN
*       csrc       url_t *           -               IN/OUT
*       tok        dsc$descriptor *  -               IN/OUT
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok or why
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, e is not a valid nb_node or csrc is not a valid
*               url_t.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: one place for what nb_section and the editing requests each did
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_section_src(session *s, const nb_node *e, url_t *csrc, struct dsc$descriptor *tok,
                          struct dsc$descriptor *why)
{
    BLK_IN(s, session);
    BLK_IN(e, nb_node);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(why);
    notebook *nb = (notebook *) s->notebook;
    url_t src;
    int got;
    url_init(&src);
    if (nb->single)
        got = url_parse(csrc, &e->url, why) && $VMS_STATUS_SUCCESS(str$copy_dx(tok, &s->token));
    else
        got = url_parse(&src, &s->src, why) && child_src(&src, &e->url, &s->token, WOPISRC_FILE, csrc, tok, why);
    /* csrc has strings of its own (url_parse): the notebook's address can go */
    url_free(&src);
    return got;
}

/*
* Function: nb_section
*
* Description: Reads section k of the notebook - fetched into the job directory
*              and turned into HTML by a worker (lokworker.c, run_onenote: the
*              file is taken apart in the sandbox, not here) - and keeps the
*              worker's page as out<k>.html in the job directory for the
*              section's document (onenote_document). The section's colour, the
*              first line of that page, is taken into the notebook. Sets the
*              section's state: NB_READY, or NB_BAD with the reason logged - as
*              a warning where the section is to be shown, as information where
*              it is read ahead (ahead; nb_ahead_one), with the words of each.
*              Called with s->work held.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          rq *          -               IN/OUT
*       s          session *     -               IN/OUT
*       k          unsigned      -               IN
*       tr         wopi_trace *  -               IN/OUT
*       ahead      int           -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or tr is not a valid wopi_trace.
*               Through log_ref, log_wopi, nb_cobalt_offered, nb_cobalt_read,
*               plat_read_file, plat_remove_tree and 4 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       The worker's note logged for a shown section
*   2026-12-06  Bruli       Claude       The section's pages placed (one_place)
*   2026-12-06  Bruli       Claude       Read when chosen; its page kept, its colour taken
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-12  Bruli       Claude       Read through cobalt where the host offers it, by GetFile else
*   2026-12-12  Bruli       Claude       in removed before the GetFile after cobalt: a download is a new file only
*   2026-12-13  Bruli       Claude       The colour digits taken out by dsc64_get, not read through the pointer
*   2026-12-13  Bruli       Claude       The section's address derived by nb_section_src
*   2026-12-13  Bruli       Claude       Says "read ahead" in the log where it reads ahead, and warns of nothing then
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_section(rq *r, session *s, unsigned k, wopi_trace *tr, int ahead)
{
    BLK_IN(s, session);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_child, "OneNote: section skipped");
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_failed, "OneNote: section not shown");
    static const $DESCRIPTOR(l_shown, "OneNote: section shown");
    /* ... read ahead (nb_ahead_one): nobody asked to see it yet, so a
     * section that cannot be read is no warning - it is one when its tab
     * is chosen and it is read again */
    static const $DESCRIPTOR(l_ahead, "OneNote: section read ahead");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_in, "in");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_dot_html, ".html");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_colour, "<!--colour ");
    notebook *nb = (notebook *) s->notebook;
    nb_node *e = nb_node_at(nb, k);
    struct dsc$descriptor *in = rq_dsc(r), *out = rq_dsc(r), *tok = rq_dsc(r), *prof = rq_dsc(r);
    struct dsc$descriptor *err = rq_dsc(r), *why = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    url_t csrc;
    int good = 0, st = 0, rc = CONV_OK, named = 0;
    url_init(&csrc);
    e->state = NB_BAD;
    /* jobdir/in<k>.one and out<k>.html: names of this file's own, never the
     * host's (a section's name is text from outside) */
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_in, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, k)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_out, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_html))) {
        r->oom = 1;
        goto done;
    }
    named = 1;
    if (!nb_section_src(s, e, &csrc, tok, why)) {
        str$concat(detail, &e->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_child, detail);
        goto done;
    }
    /* through cobalt where the host offers it, as OneNote Online reads a
     * section; by GetFile where it does not, or where cobalt did not give
     * pages (nb_cobalt_read says why in the log) */
    if (!(nb_cobalt_offered(r, nb, &csrc, tok, tr) && nb_cobalt_read(r, s, k, &csrc, tok, in, prof, out, tr))) {
        /* in may hold the cobalt answer that was not used; a download is
         * written as a new file only (Windows: CREATE_NEW), so it goes */
        plat_remove_tree(in);
        if (!wopi_get_file(g_cfg, &csrc, tok, max, in, r->zone, tr, &st, err)) {
            log_wopi(LOG_WARN, &l_getfile, err, st, &csrc, tr);
            goto done;
        }
        rc = plat_run_worker(g_cfg, prof, in, out, err);
        if (rc == CONV_FAILED) worker_says(prof, err);
    }
    if (rc == CONV_OK) {
        /* read whole once, to know it can be read and to take the colour
         * from its first line ("<!--colour rrggbb-->", onehtml.c) */
        buf sec;
        struct dsc64$descriptor head, mark;
        buf_init(&sec, r->zone, (size_t) ONE_VIEW_MAX);
        good = plat_read_file(out, &sec, ONE_VIEW_MAX);
        /* the file's first bytes, as long as the mark, against the mark */
        dsc64_of(&mark, &k_colour);
        if (good) dsc64_part(&head, &sec.d, 0, mark.dsc64$q_length);
        if (good && sec.d.dsc64$q_length >= mark.dsc64$q_length + 9u && dsc64_eq(&head, &mark)) {
            /* the six digits behind the mark, read through the file's
             * descriptor (the length test above has them in it) */
            uint32_t rgb = 0, ref;
            unsigned q, v, ch;
            int hexok = 1;
            for (q = 0; hexok && q < 6u; q++) {
                ch = rd_u8(&sec.d, mark.dsc64$q_length + q);
                v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10u : 16u;
                if (v == 16u) hexok = 0;
                else rgb = (rgb << 4) | v;
            }
            /* rrggbb back into a COLORREF, 0x00BBGGRR, as the notebook keeps
             * colours (its index's are COLORREFs as well) */
            ref = ((rgb >> 16) & 0xFFu) | (rgb & 0xFF00u) | ((rgb & 0xFFu) << 16);
            if (hexok) e->colour = ref;
        }
        buf_free(&sec);
    }
    if (!good) {
        str$concat(detail, &e->name, &k_sep2, err, DSC_END);
        if (rc != CONV_FAILED) worker_says(prof, detail);
        log_ref(r, ahead ? LOG_INFO : LOG_WARN, ahead ? &l_one_late : &l_failed, detail);
        plat_remove_tree(out);
    } else {
        /* a section that was shown can still show less than it holds - a
         * picture whose bytes the reader did not find; the worker notes
         * what it met ("OneNote: read: ...", lokworker.c, one_note), and
         * that goes beside the section's name */
        unsigned short n0;
        e->state = NB_READY;
        str$copy_dx(detail, &e->name);
        n0 = detail->dsc$w_length;
        worker_says(prof, detail);
        if (detail->dsc$w_length > n0) log_ref(r, LOG_INFO, ahead ? &l_ahead : &l_shown, detail);
    }
    worker_forget(prof);
done:
    dsc_wipe(tok);
    if (named) plat_remove_tree(in);
    url_free(&csrc);
}

/* ---- sections read ahead for their colours -------------------------------- */

/* A section's colour is in the section itself (its metadata), so the tab of
 * a section not read yet has none, unless the folder's index gives it one:
 * a tab stayed grey until it was chosen. A page whose notebook has such
 * sections therefore asks for their colours as soon as it is shown - a
 * stylesheet of its own, s<n>.css beside s<n>.html (onenote_tints) - and the
 * server reads those sections ahead to answer: as it reads a section whose
 * tab is chosen, and keeping what it read, so that such a tab opens at once
 * when it is chosen later.
 *
 * A section is read whole. [MS-FSSHTTPB] has a Query Changes scoped to one
 * cell (2.2.2.1.3, Cell ID), which could ask for less than the whole
 * section; what a host answers to it is not known here, and it is not
 * built. And a notebook can hold hundreds of megabytes of sections, which
 * is why a section is read only when its tab is chosen. So reading ahead
 * has two bounds:
 *   NB_AHEAD_MB  what is read ahead in a session, in the sizes the host
 *                states (CheckFileInfo, asked before a section is read): a
 *                section that does not fit into what is left of it is not
 *                read ahead, and keeps its grey tab until it is chosen
 *                (nb_node.late) - as does one the host does not state a
 *                size for, and one larger than the server reads at all
 *                (MaxFileSizeMB)
 *   NB_AHEAD_MS  the time of one request: no section is begun after it; the
 *                next page asks again
 * The sections whose tabs the asking page shows are read first; those in
 * groups it shows closed come after them (nb_ahead_next). */
#define NB_AHEAD_MB 64u
#define NB_AHEAD_MS 10000u

/*
* Function: nb_ahead_room
*
* Description: The bytes that may still be read ahead in the notebook's
*              session: what is left of NB_AHEAD_MB after the sections read
*              ahead so far (nb->ahead); 0 when it is used up.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t nb_ahead_room(const notebook *nb)
{
    BLK_IN(nb, notebook);
    const uint64_t most = (uint64_t) NB_AHEAD_MB * MB;
    return nb->ahead < most ? most - nb->ahead : 0;
}

/*
* Function: nb_ahead_wants
*
* Description: 1 if the entry e is a section to read ahead for its colour: a
*              section not read yet, of no known colour - the index gave none -
*              that has not been left for when its tab is chosen (late).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       e          nb_node *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if e is not a
*               valid nb_node.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_ahead_wants(const nb_node *e)
{
    BLK_IN(e, nb_node);
    return !e->group && e->state == NB_NEW && e->colour == NB_NO_COLOUR && !e->late;
}

/*
* Function: nb_shown
*
* Description: 1 if the page of section on shows the tab of entry i without a
*              group having to be opened: i is one of the notebook's own, or is
*              in a group that holds section on - the groups nb_tabs writes
*              open. on beyond the notebook's entries is a page that shows the
*              notebook's own tabs only.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  const           IN
*       i          unsigned    -               IN
*       on         unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_shown(const notebook *nb, unsigned i, unsigned on)
{
    BLK_IN(nb, notebook);
    unsigned p = i < nb->n ? nb_node_at(nb, i)->parent : NB_NO_PARENT;
    unsigned a = on < nb->n ? nb_node_at(nb, on)->parent : NB_NO_PARENT, steps = 0;
    int shown = p == NB_NO_PARENT;
    /* up the groups that hold section on - the ones nb_tabs writes open; a
     * group is NB_DEPTH_MAX deep at most, which bounds the way up */
    while (!shown && a != NB_NO_PARENT && a < nb->n && steps <= NB_DEPTH_MAX) {
        shown = a == p;
        a = nb_node_at(nb, a)->parent;
        steps++;
    }
    return shown;
}

/*
* Function: nb_ahead_next
*
* Description: The section to read ahead next for the page of section on: the
*              first that wants it (nb_ahead_wants) whose tab that page shows
*              (nb_shown), or, where there is none such, the first that wants
*              it at all - the tabs a reader sees get their colours before
*              those in groups still closed. NB_NODES_MAX if none wants it, or
*              if nothing is left of what may be read ahead in the session
*              (nb_ahead_room).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       nb         notebook *  const           IN
*       on         unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if nb is not a
*               valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned nb_ahead_next(const notebook *nb, unsigned on)
{
    BLK_IN(nb, notebook);
    unsigned i, seen = NB_NODES_MAX, any = NB_NODES_MAX;
    if (nb_ahead_room(nb)) {
        for (i = 0; i < nb->n && seen == NB_NODES_MAX; i++) {
            if (nb_ahead_wants(nb_node_at(nb, i))) {
                if (nb_shown(nb, i, on)) seen = i;
                else if (any == NB_NODES_MAX) any = i;
            }
        }
    }
    return seen != NB_NODES_MAX ? seen : any;
}

/*
* Function: nb_ahead_one
*
* Description: Section k of the session's notebook read ahead, if it fits: the
*              host is asked for its size (CheckFileInfo), and a section that
*              fits into what is left of what may be read ahead (nb_ahead_room)
*              is read as one whose tab is chosen is (nb_section), its size
*              counted. A section that does not fit, one larger than the server
*              reads at all (MaxFileSizeMB), one the host does not state a size
*              for (a CheckFileInfo that fails), one whose address cannot be
*              used, and one that could not be read is left for when its tab is
*              chosen: marked (late) so that it is not tried ahead again, still
*              not read, and named in the log with the reason. Called with
*              s->work held.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          rq *          -               IN/OUT
*       s          session *     -               IN/OUT
*       k          unsigned      -               IN
*       tr         wopi_trace *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or tr is not a valid wopi_trace.
*               Through log_ref, log_wopi, nb_section, wopi_check_file_info:
*               changes dsc_nul, g_evsrc, g_logdate, g_logfile and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; starts, ends or
*               controls processes and jobs; sends on the network; changes
*               security settings of objects; writes the Event Log; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_ahead_one(rq *r, session *s, unsigned k, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_no_answer, "the host did not say how large it is (CheckFileInfo)");
    static const $DESCRIPTOR(k_bytes, " bytes, and ");
    static const $DESCRIPTOR(k_left, " are left of what is read ahead in a session");
    static const $DESCRIPTOR(k_over, " bytes, more than this server reads (MaxFileSizeMB)");
    notebook *nb = (notebook *) s->notebook;
    nb_node *e = nb_node_at(nb, k);
    struct dsc$descriptor *tok = rq_dsc(r), *why = rq_dsc(r), *err = rq_dsc(r), *detail = rq_dsc(r);
    const uint64_t room = nb_ahead_room(nb), most = (uint64_t) g_cfg->max_file_mb * MB;
    url_t csrc;
    cfi f;
    int st = 0, fits = 0;
    url_init(&csrc);
    cfi_init(&f);
    /* the log line of a section that is not read: its name, and why (a log
     * line: its STR$ statuses are not checked, dsc.h) */
    str$concat(detail, &e->name, &k_sep2, DSC_END);
    if (!nb_section_src(s, e, &csrc, tok, why)) {
        /* an address that cannot be used: the section's own page says so
         * when its tab is chosen (nb_section) */
        str$append(detail, why);
    } else if (!wopi_check_file_info(g_cfg, &csrc, tok, r->zone, &f, tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &csrc, tr);
        str$append(detail, &k_no_answer);
    } else if ((uint64_t) f.size > most) {
        /* (a CheckFileInfo that was taken has a Size, and none below zero:
         * wopi_check_file_info.) A section the server does not read at all:
         * fetching it would end at the limit, with nothing to show for what
         * was fetched */
        dsc_append_u64(detail, (uint64_t) f.size);
        str$append(detail, &k_over);
    } else if ((uint64_t) f.size > room) {
        dsc_append_u64(detail, (uint64_t) f.size);
        str$append(detail, &k_bytes);
        dsc_append_u64(detail, room);
        str$append(detail, &k_left);
    } else {
        fits = 1;
    }
    dsc_wipe(tok);
    url_free(&csrc);
    if (fits) {
        nb->ahead += (uint64_t) f.size;
        nb_section(r, s, k, tr, 1);
        /* What could not be read now is not given up: a host that did not
         * answer for a moment would otherwise cost every section read ahead
         * in that moment its page for as long as the session lives. The
         * section is as it was - not read - and is read when its tab is
         * chosen; only reading it ahead is not tried again. nb_section has
         * said in the log why it could not be read. */
        if (e->state != NB_READY) {
            e->state = NB_NEW;
            e->late = 1;
        }
    } else {
        e->late = 1;
        log_ref(r, LOG_INFO, &l_one_late, detail);
    }
    cfi_free(&f);
}

/* The colours of a section in OneNote Online. A section keeps its colour as
 * OneNote's own palette has it (a COLORREF in its metadata, one_doc_colour);
 * OneNote Online draws the section in a palette of its own - a stronger
 * colour for the tab's bar, and two tints of it, one for the chosen tab and
 * its page list, a paler one for the whole column of tabs. Measured from
 * OneNote Online on two notebooks: OneNote's yellow and the green-grey drawn
 * completely, two purples by their bar. A colour not measured is drawn in
 * one made from OneNote's colour by the same kind of change (stronger, at
 * half lightness), and its tints so: the measured tints are the bar at about
 * a third over white for the list, a tenth for the column. A section with no
 * colour, or not read yet, has a grey bar - as in OneNote Online, which
 * knows a section's colour only once it has opened it. Here a section not
 * read yet is read ahead for its colour as soon as a page is shown (above),
 * so its bar is grey only until then - or until its tab is chosen, if it is
 * one that is not read ahead. */
typedef struct { uint32_t ref, bar, list, column; } nb_palette_entry;   /* ref a COLORREF; the others 0xRRGGBB */
static const nb_palette_entry k_palette_[] = {
    { 0x0069D8FFu, 0xF2A82Fu, 0xFFE8BFu, 0xFFFBF1u },  /* #FFD869 yellow                    */
    { 0x00AEBA91u, 0x4AB9D2u, 0xC5E3EAu, 0xE9F6F8u },  /* #91BAAE green-grey                */
    { 0x00DE9EB4u, 0x6F459Bu, 0u, 0u },                /* #B49EDE purple: the bar measured  */
    { 0x00B79CABu, 0x6F64ADu, 0u, 0u }                 /* #AB9CB7 purple-grey: the bar      */
};
static const $ARRAY(k_palette, k_palette_);      /* each entry by its place */
#define NB_GREY_BAR    0xBBBBBBu
#define NB_GREY_LIST   0xE8E8E8u
#define NB_GREY_COLUMN 0xF7F7F7u

typedef struct { uint32_t bar, list, column, hover, plhover; } nb_tint;

/*
* Function: rgb_mix
*
* Description: The colour a over the colour b at the share pa (in hundredths):
*              each channel pa/100 of a's and the rest of b's, rounded. Both,
*              and the result, are 0xRRGGBB.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*       pa         unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (sections in their colours)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t rgb_mix(uint32_t a, uint32_t b, unsigned pa)
{
    uint32_t out = 0;
    unsigned sh;
    for (sh = 0; sh < 24; sh += 8) {
        unsigned ca = (a >> sh) & 0xFFu, cb = (b >> sh) & 0xFFu;
        unsigned v = (ca * pa + cb * (100u - pa) + 50u) / 100u;
        out |= (uint32_t) (v > 255u ? 255u : v) << sh;
    }
    return out;
}

/*
* Function: hue_part
*
* Description: One channel of a colour from hue, saturation and lightness: the
*              usual piecewise function of the hue's third t (0..1) between p
*              and q.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          double    -               IN
*       q          double    -               IN
*       t          double    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (sections in their colours)
*
* Copyright: (C) Bruli, 2026
*
*/
static double hue_part(double p, double q, double t)
{
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

/*
* Function: nb_bar_of
*
* Description: The bar of a OneNote colour OneNote Online was not measured
*              with: the colour's hue, its saturation a fifth stronger (at most
*              0.6), at a lightness of 0.55 - OneNote's colours are pale (a
*              lightness of two thirds to three quarters), OneNote Online's
*              bars half as light and more saturated. ref is a COLORREF; the
*              result 0xRRGGBB.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ref        uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (sections in their colours)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t nb_bar_of(uint32_t ref)
{
    double r = (double) (ref & 0xFFu) / 255.0, g = (double) ((ref >> 8) & 0xFFu) / 255.0;
    double b = (double) ((ref >> 16) & 0xFFu) / 255.0;
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double l = (mx + mn) / 2.0, d = mx - mn, h = 0.0, s = 0.0, q, p;
    unsigned cr, cg, cb;
    if (d > 0.0) {
        s = l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
        if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h /= 6.0;
    }
    s *= 1.2;
    if (s > 0.6) s = 0.6;
    l = 0.55;
    q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
    p = 2.0 * l - q;
    cr = (unsigned) (hue_part(p, q, h + 1.0 / 3.0) * 255.0 + 0.5);
    cg = (unsigned) (hue_part(p, q, h) * 255.0 + 0.5);
    cb = (unsigned) (hue_part(p, q, h - 1.0 / 3.0) * 255.0 + 0.5);
    return ((uint32_t) (cr > 255u ? 255u : cr) << 16) | ((uint32_t) (cg > 255u ? 255u : cg) << 8) |
           (uint32_t) (cb > 255u ? 255u : cb);
}

/*
* Function: nb_tint_of
*
* Description: The colours OneNote Online draws a section of the colour ref in
*              (a COLORREF, or NB_NO_COLOUR): its tab's bar, the tint of the
*              chosen tab and of the page list, the column's tint, and the two
*              tints a row takes under the mouse - each 0xRRGGBB, into t.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       ref        uint32_t   -               IN
*       t          nb_tint *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (sections in their colours)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nb_tint_of(uint32_t ref, nb_tint *t)
{
    nb_palette_entry e;
    size_t i;
    int found = 0;
    t->bar = NB_GREY_BAR;
    t->list = NB_GREY_LIST;
    t->column = NB_GREY_COLUMN;
    if (ref != NB_NO_COLOUR) {
        /* the colour's entry in the palette, each read out by its place */
        for (i = 0; !found && i < arr_count(&k_palette); i++) {
            arr_get(&e, sizeof e, &k_palette, i);
            found = e.ref == (ref & 0x00FFFFFFu);
        }
        if (found) {
            t->bar = e.bar;
            t->list = e.list ? e.list : rgb_mix(t->bar, 0xFFFFFFu, 35u);
            t->column = e.column ? e.column : rgb_mix(t->bar, 0xFFFFFFu, 10u);
        } else {
            t->bar = nb_bar_of(ref);
            t->list = rgb_mix(t->bar, 0xFFFFFFu, 35u);
            t->column = rgb_mix(t->bar, 0xFFFFFFu, 10u);
        }
    }
    t->hover = rgb_mix(t->list, t->column, 50u);
    t->plhover = rgb_mix(t->list, 0xFFFFFFu, 50u);
}

/*
* Function: buf_append_rgb
*
* Description: Appends the colour rgb (0xRRGGBB) as CSS writes it, "#rrggbb".
*              1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       rgb        uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (sections in their colours)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int buf_append_rgb(buf *b, uint32_t rgb)
{
    BLK_IN(b, buf);
    static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
    char t_[7];
    struct dsc$descriptor t;
    unsigned k;
    /* "#" and six digits, written through the field's descriptor */
    dsc_view(&t, t_, sizeof t_);
    ch_put(&t, 0, '#');
    for (k = 0; k < 6; k++) ch_put(&t, 1u + k, ch_at(&k_hexd, (rgb >> (20u - 4u * k)) & 0xFu));
    return buf_append(b, &t);
}

/*
* Function: nb_tabs
*
* Description: Appends the notebook's tabs to b, in the order of the notebook:
*              a section as a link to its document (s<n>.html), with its bar in
*              its colour where it is known; a group as a <details> whose
*              <summary> opens it - without script, as the view runs none -
*              holding what is in it, open if the section cur is in it; each
*              row indented by its depth (class d<depth>). The tab of section
*              cur is marked (class on). Names are escaped; a section's is its
*              file's without ".one". 1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          buf *       -               IN/OUT
*       nb         notebook *  const           IN
*       cur        unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf or nb is not a valid notebook.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups, a section read when chosen)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int nb_tabs(buf *b, const notebook *nb, unsigned cur)
{
    BLK_IN(b, buf);
    BLK_IN(nb, notebook);
    static const $DESCRIPTOR(k_g_open, "<details class=\"g\" open><summary class=\"d");
    static const $DESCRIPTOR(k_g, "<details class=\"g\"><summary class=\"d");
    static const $DESCRIPTOR(k_g_mid, "\">");
    static const $DESCRIPTOR(k_g_end, "</summary>\n");
    static const $DESCRIPTOR(k_close, "</details>\n");
    static const $DESCRIPTOR(k_a, "<a class=\"d");
    static const $DESCRIPTOR(k_on, " on");
    static const $DESCRIPTOR(k_href, "\" href=\"s");
    static const $DESCRIPTOR(k_html, ".html\"");
    static const $DESCRIPTOR(k_style, " style=\"border-color:");
    static const $DESCRIPTOR(k_q, "\"");
    static const $DESCRIPTOR(k_gt, ">");
    static const $DESCRIPTOR(k_a_end, "</a>\n");
    unsigned char opened_[NB_NODES_MAX];
    unsigned stack_[NB_DEPTH_MAX + 1], top = 0, i, p;
    struct dsc$descriptor_a opened, stack;  /* each by its place */
    int ok = 1;
    /* the groups that hold the section shown are open */
    mem_fill(opened_, 0, sizeof opened_);
    ARR_OF(opened, opened_);
    ARR_OF(stack, stack_);
    for (p = cur < nb->n ? nb_node_at(nb, cur)->parent : NB_NO_PARENT; p != NB_NO_PARENT && p < nb->n;
         p = nb_node_at(nb, p)->parent)
        arr_set_u8(&opened, p, 1);
    for (i = 0; ok && i < nb->n; i++) {
        const nb_node *e = nb_node_at(nb, i);
        while (top && arr_u32(&stack, top - 1u) >= e->depth) {
            ok = ok && buf_append(b, &k_close);
            top--;
        }
        if (e->group) {
            ok = ok && buf_append(b, arr_u8(&opened, i) ? &k_g_open : &k_g) && buf_append_u64(b, e->depth) &&
                 buf_append(b, &k_g_mid) && buf_append_esc(b, &e->name) && buf_append(b, &k_g_end);
            if (top <= NB_DEPTH_MAX) arr_set_u32(&stack, top++, e->depth);
        } else {
            nb_tint t;
            nb_tint_of(e->colour, &t);
            ok = ok && buf_append(b, &k_a) && buf_append_u64(b, e->depth) && (i != cur || buf_append(b, &k_on)) &&
                 buf_append(b, &k_href) && buf_append_u64(b, i) && buf_append(b, &k_html) &&
                 (e->colour == NB_NO_COLOUR ||
                  (buf_append(b, &k_style) && buf_append_rgb(b, t.bar) && buf_append(b, &k_q))) &&
                 buf_append(b, &k_gt) && section_heading(b, &e->name) && buf_append(b, &k_a_end);
        }
    }
    while (ok && top) {
        ok = buf_append(b, &k_close);
        top--;
    }
    return ok && !b->failed;
}

/*
* Function: convert_onenote
*
* Description: Learns the notebook of the session s - the folders the host
*              lists, from the notebook down, with the index of each
*              (nb_folder)
*              - or takes the one section the host named; its sections are read
*              when they are first shown (onenote_document). The session is
*              S_READY when there is a section to show; S_FAILED with the
*              message shown if the notebook could not be listed or has no
*              section. Its log line says what the notebook held, and how the
*              host gave its section groups. Called with s->work held.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_ref, nb_folder, plat_mkdir_job: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Laid out as OneNote Online: tabs, page list, one page
*   2026-12-06  Bruli       Claude       Measured against OneNote Online: colours, sizes, canvas
*   2026-12-06  Bruli       Claude       Section groups; a section read when it is chosen
*   2026-12-07  Bruli       Claude       The log says why each group the index names was left out
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-12  Bruli       Claude       A notebook without sections: the log says what the host listed and why
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void convert_onenote(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(l_jobdir, "cannot create job directory");
    static const $DESCRIPTOR(l_ready, "OneNote view ready: ");
    static const $DESCRIPTOR(k_sections, " sections, ");
    static const $DESCRIPTOR(k_groups, " section groups");
    static const $DESCRIPTOR(k_more, ", left out: ");
    static const $DESCRIPTOR(k_by_folder, "; groups as folders of the listing");
    static const $DESCRIPTOR(k_by_path, "; groups listed by their path (X-WOPI-RelativeTarget)");
    static const $DESCRIPTOR(k_ignored, "; the groups the index names could not be listed: the host answered "
                                        "X-WOPI-RelativeTarget with the notebook's own listing");
    static const $DESCRIPTOR(k_stale, "; groups the index names that the host does not have: ");
    /* the reasons, NB_GONE_* in that order: what the host answered */
    static const $DESCRIPTOR(k_gone0, "not among the folders it lists ");
    static const $DESCRIPTOR(k_gone1, "not found ");
    static const $DESCRIPTOR(k_gone2, "an empty listing ");
    static const $DESCRIPTOR(k_gone3, "the notebook's own listing ");
    static const $DESCRIPTOR(k_gone4, "failed ");
    static const struct dsc$descriptor *const gone_txt_[NB_GONE_N] = { &k_gone0, &k_gone1, &k_gone2, &k_gone3,
                                                                        &k_gone4 };
    static const $ARRAY(gone_txt, gone_txt_);
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_empty, "");
    /* a notebook with no section anywhere: the log says what the host
     * listed in its folder and the usual reason - the document library
     * makes a new notebook as an empty folder, and OneNote Online then adds
     * its first section through MS-FSSHTTP (ExecuteCellStorageRelative-
     * Request). An editing view does that too (h_onenote_new): it opens,
     * and its page offers the button. A view that does not edit has nothing
     * to show, and its page says only that (the user's words). */
    static const $DESCRIPTOR(l_none, "OneNote: notebook without sections");
    static const $DESCRIPTOR(k_none_ix, ": the host lists no section in it (an index: ");
    static const $DESCRIPTOR(k_yes, "yes");
    static const $DESCRIPTOR(k_no, "no");
    static const $DESCRIPTOR(k_none_dirs, ", folders: ");
    static const $DESCRIPTOR(k_none_end, "). A notebook the document library has just made is empty until "
                                         "a section is added to it; this view does not add sections (it is "
                                         "not an editing view)");
    static const $DESCRIPTOR(k_none_edit, "). A notebook the document library has just made is empty until "
                                          "a section is added to it; this editing view adds one with its "
                                          "Section button");
    struct dsc$descriptor *line = rq_dsc(r), *prof = rq_dsc(r);
    notebook *nb;
    url_t src;
    wopi_trace tr;
    nb_ctx c;
    unsigned i, nsec = 0, ngrp = 0, root_ix = 0, root_dirs = 0;

    s->state = S_FAILED;
    str$copy_dx(&s->error, T(r, UI_ONE_PREPARE));
    str$copy_dx(&s->ref, rq_ref(r));
    url_init(&src);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    if (!s->notebook) s->notebook = nb_new();
    nb = (notebook *) s->notebook;
    if (!nb) {
        r->oom = 1;
        goto done;
    }
    if (!url_parse(&src, &s->src, line)) goto done;
    if (!plat_mkdir_job(g_cfg, &s->jobdir)) {
        log_ref(r, LOG_ERROR, &l_jobdir, &g_cfg->data_dir);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END))) goto done;

    if (s->onenote == 2) {
        int listed;
        mem_fill(&c, 0, sizeof c);
        c.r = r;
        c.s = s;
        c.src = &src;
        c.nb = nb;
        c.tr = &tr;
        c.prof = prof;
        listed = nb_folder(&c, (const url_t *) 0, (const struct dsc$descriptor *) 0, &k_empty, 0, NB_NO_PARENT);
        /* what the notebook's own folder held, for the log of a notebook
         * with no section (below), before its listing is given back */
        if (c.root) {
            for (i = 0; i < c.root->n; i++) {
                if (nb_kind(c.root, i) == LK_INDEX) root_ix = 1;
                if (nb_kind(c.root, i) == LK_FOLDER) root_dirs++;
            }
        }
        nb_list_free(r, c.root);
        if (!listed) {
            str$copy_dx(&s->error, T(r, UI_ONE_LIST));
            goto done;
        }
    } else {
        nb->single = 1;
        (void) nb_add(nb, &s->filename, &s->src, NB_NO_ORDER, NB_NO_COLOUR, NB_NO_PARENT, 0);
    }
    for (i = 0; i < nb->n; i++) {
        if (nb_node_at(nb, i)->group) ngrp++;
        else nsec++;
    }
    if (nsec == 0 && !s->one_edit) {
        /* only a notebook listed as a folder can have none: one opened as a
         * single section is that section (above) */
        str$concat(line, &s->filename, &k_none_ix, root_ix ? &k_yes : &k_no, &k_none_dirs, DSC_END);
        dsc_append_u64(line, root_dirs);
        str$append(line, &k_none_end);
        log_ref(r, LOG_WARN, &l_none, line);
        str$copy_dx(&s->error, T(r, UI_ONE_NONE));
        goto done;
    }
    /* ... but where the view edits, it opens all the same: its page has
     * the button that adds the first section (onenote_document,
     * h_onenote_new) */
    if (nsec == 0) {
        str$concat(line, &s->filename, &k_none_ix, root_ix ? &k_yes : &k_no, &k_none_dirs, DSC_END);
        dsc_append_u64(line, root_dirs);
        str$append(line, &k_none_edit);
        log_ref(r, LOG_INFO, &l_none, line);
    }
    str$copy_dx(line, &l_ready);
    dsc_append_u64(line, nsec);
    str$append(line, &k_sections);
    dsc_append_u64(line, ngrp);
    str$append(line, &k_groups);
    if (nb->more) {
        str$append(line, &k_more);
        dsc_append_u64(line, nb->more);
    }
    /* the notebook's own listing for every path asked for, and no path
     * answered otherwise: the host ignores X-WOPI-RelativeTarget, and the
     * groups so asked for cannot be told present or gone - not counted as
     * gone then */
    if (nb_gone(nb, NB_GONE_SAME) && !(nb->how & NB_BY_PATH)) {
        nb->how |= NB_PATH_IGNORED;
        nb->stale -= nb_gone(nb, NB_GONE_SAME);
        nb_gone_set(nb, NB_GONE_SAME, 0);
    }
    if (nb->how & NB_BY_FOLDER) str$append(line, &k_by_folder);
    if (nb->how & NB_BY_PATH) str$append(line, &k_by_path);
    if (nb->how & NB_PATH_IGNORED) str$append(line, &k_ignored);
    if (nb->stale) {
        unsigned w, first = 1;
        str$append(line, &k_stale);
        dsc_append_u64(line, nb->stale);
        /* and what the host answered for them - the one thing that tells
         * how a host treats a folder it does not have */
        str$append(line, &k_open);
        for (w = 0; w < NB_GONE_N; w++) {
            if (nb_gone(nb, w)) {
                if (!first) str$append(line, &k_comma);
                str$append(line, (const struct dsc$descriptor *) arr_ptr(&gone_txt, w));
                dsc_append_u64(line, nb_gone(nb, w));
                first = 0;
            }
        }
        str$append(line, &k_close);
    }
    log_ref(r, LOG_INFO, line, NULL);
    str$free1_dx(&s->ref);
    s->state = S_READY;
done:
    wopi_trace_free(&tr);
    url_free(&src);
}

/*
* Function: onenote_document
*
* Description: Answers with the document of section want of the OneNote view of
*              s - want -1 for view.html, the first section - reading the
*              section first if it has not been read yet (nb_section: a slow
*              request, which takes a place at the gate). The document is the
*              notebook as OneNote Online lays it out: the tabs of the whole
*              notebook, this section's marked and in its colour, the column in
*              its tint; the section's page list; one page at a time on a white
*              canvas, the one the address names (:target) or the first - the
*              view runs no script. The section's part is the worker's (it was
*              read in the sandbox); everything else is written here. A section
*              that could not be read has a page that says so. The tabs are
*              written anew for each request, so that a section read since
*              shows its colour. Not a section of the notebook: 404.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       want       long       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, nb_section, plat_read_file:
*               changes dsc_nul, g_evsrc, g_gate_mtx, g_logdate, g_logfile,
*               g_slow, g_slow_anon, g_turned_away and 1 more; writes files,
*               pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; starts, ends or controls
*               processes and jobs; sends on the network; changes security
*               settings of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups, a section read when chosen)
*   2026-12-07  Bruli       Claude       OneNote Online's band over the lists, inactive; lists in 10 pt
*   2026-12-08  Bruli       Claude       Where the view edits: its script, texts and the session it sends to
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       The page column's + Page a button where the edit action shows a section
*   2026-12-13  Bruli       Claude       The session's work taken in line (sess_work)
*   2026-12-13  Bruli       Claude       Asks for the colours of the tabs not read yet (s<n>.css), its policy for it
*   2026-12-13  Bruli       Claude       Counts the page: reading ahead for an earlier page ends (nb->pages)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       Styles for moving: the bar above an outline, a picture dragged
*   2026-12-19  Bruli       Claude       Save state in the tab row (the ribbon covered it), Save at its start
*   2026-12-20  Bruli       Claude       Highlighters multiplied with the page; styles of the Draw tab
*   2026-12-21  Bruli       Claude       Canvas a stacking context; Draw tab: Arrange, Rotate, Insert Space
*   2026-12-21  Bruli       Claude       Tables: borders, cells; the Insert Table grid
*   2026-12-21  Bruli       Claude       Authors' marks on pictures and tables too, beside the outline
*   2026-12-21  Bruli       Claude       A picture or an outline chosen with a click framed, for Delete
*   2026-12-21  Bruli       Claude       Search this page where the view edits; no grey search box or pin
*   2026-12-21  Bruli       Claude       The search box's hint not cut: field, count and magnifier in a row
*   2026-12-21  Bruli       Claude       Hyperlinks blue, underlined; the read-only view opens them in a new page
*   2026-12-21  Bruli       Claude       What cannot be used left out, not grey: no band in the read-only view
*   2026-12-22  Bruli       Claude       The bar that offers to repair a picture OneNote does not show
*   2026-12-22  Bruli       Claude       The drawings of the note tags: a stylesheet of this server
*
* Copyright: (C) Bruli, 2026
*
*/
static void onenote_document(rq *r, session *s, long want)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(ct_html, "text/html; charset=utf-8");
    /* the read-only view: no script, no form, nothing loaded but its
     * pictures (data:) and this server's stylesheets - the drawings of the
     * note tags (h_tags), the colours of its tabs (below) -, a sandbox that lets only a link of a page open in
     * a page of its own (allow-popups; onehtml.c, link_open: http, https,
     * mailto, ftp, target _blank) and that page leave the sandbox, as a
     * page opened from OneNote is an ordinary page (allow-popups-to-escape-
     * sandbox); without them a click on a link did nothing */
    static const $DESCRIPTOR(csp_one, "default-src 'none'; img-src data:; style-src 'unsafe-inline' 'self'; "
                                      "sandbox allow-popups allow-popups-to-escape-sandbox; frame-ancestors 'self' ");
    static const $DESCRIPTOR(h_head, "<!DOCTYPE html>\n<html lang=\"");
    static const $DESCRIPTOR(h_rtl, "\" dir=\"rtl");
    static const $DESCRIPTOR(h_title, "\"><head><meta charset=\"utf-8\"><title>");
    /* The layout of OneNote's reading view as OneNote Online - Office Online
     * Server - draws a notebook, measured from it: a column of tabs (130 px),
     * a section's with a bar at its start (8 px in, 5 wide, the name 12 px
     * after it), 40 px high and 6 apart; a group's
     * with a small triangle where a section has its bar, 32 px high, 6 px
     * after what is above it and 8 px before what follows it, its name and
     * triangle 2 px above the row's middle; what is in a group below it,
     * indented - the bars of its first level 18 px further in than the
     * notebook's, of each level below 14 px more - and its sections with no
     * space between them (OneNote Online draws a group's sections as one
     * block, the notebook's 6 px apart). Each space is the bottom margin of
     * the row above it and of nothing else - not margins that collapse into
     * each other: Chromium lays out the closed part of a <details> as a box
     * of its own (content-visibility), through which no margin collapses. So
     * a group's row has 8 below it, a section of the notebook 6, a section
     * in a group 0 - and 6 where a group's row follows it: the next row
     * after the last section of a group is always a group's or none, since
     * a folder's sections come before its groups. A name too long for its row is cut at the column's edge, without
     * an ellipsis, in the tabs and in the page list alike. Beside the column
     * the page list of the section shown (220 px, in the section's tint, the
     * page shown white, a subpage 20 px in); and the
     * page, a white canvas on which every element stands where the file
     * puts it (onehtml.h) - its title in Calibri Light 20 pt over a grey line
     * at least 250 px long, the date and time in grey 10 pt below, the text
     * in Calibri 11 pt, or as its paragraph style and runs say (onehtml.c:
     * their look in each paragraph's style attribute, its list's marker
     * drawn in front of it from data-n). Lists in Segoe UI 10 pt (13.33 px: OneNote Online's
     * names measure 5 % narrower than at 14 px, every one of them). Over
     * the tabs and the page list, where the view edits, a band 80 px high, as
     * OneNote Online has it: "+ Section" over the tabs, the search box
     * "Search this page" and "+ Page" over the page list (web/onenote.js) -
     * each only where it can be used. The read-only view has no band: it
     * adds nothing, and a search needs script, which its policy does not
     * allow (the browser's own search finds text there); what cannot be
     * used is left out, not shown grey. The
     * band is drawn with the place, size and icons of OneNote Online's, so
     * that the rows below it stand where they stand there (the first at 90
     * px); the page beside it begins at the top, as there. The colours are the
     * section's (nb_tint_of), written into the second style below. A group
     * opens without script: <details>. The notebook's name is not repeated
     * here: the frame's bar above the view carries it, where OneNote Online
     * has it in its own. */
    static const $DESCRIPTOR(h_style,
        "</title><style>"
        "html,body{margin:0;height:100%}"
        "body{font:14px/1.3 \"Segoe UI\",\"Segoe UI Web (West European)\",-apple-system,Carlito,Arial,"
        "sans-serif;color:#262626;background:#fff}"
        ".one{display:grid;grid-template-columns:130px 222px minmax(0,1fr);grid-template-rows:auto minmax(0,1fr);"
        "height:100vh}"
        ".tabs,.plist,.bt,.bp{font-size:13.33px}"
        ".tabs{grid-column:1;grid-row:2;overflow:auto;padding:10px 0}"
        ".tabs a,.tabs summary{display:block;height:40px;line-height:40px;margin:0 0 6px;margin-inline-start:8px;"
        "padding:0;padding-inline-start:12px;border-inline-start:5px solid #bbb;color:#262626;"
        "text-decoration:none;white-space:nowrap;overflow:hidden}"
        ".tabs summary{position:relative;height:32px;line-height:28px;margin-bottom:8px;border-inline-start:0;"
        "padding-inline-start:18px;list-style:none;cursor:pointer}"
        ".tabs a:not(.d0){margin-bottom:0}"
        ".tabs a:not(.d0):last-child,.tabs a:not(.d0):has(+details){margin-bottom:6px}"
        ".tabs summary::-webkit-details-marker{display:none}"
        ".tabs summary::before{content:\"\";position:absolute;inset-inline-start:0;top:10px;border-style:solid;"
        "border-width:4px 0 4px 4px;border-color:transparent transparent transparent #5d6263}"
        "[dir=rtl] .tabs summary::before{border-width:4px 4px 4px 0;"
        "border-color:transparent #5d6263 transparent transparent}"
        ".tabs .d1{margin-inline-start:26px}.tabs .d2{margin-inline-start:40px}.tabs .d3{margin-inline-start:54px}"
        ".tabs .d4{margin-inline-start:68px}.tabs .d5{margin-inline-start:82px}.tabs .d6{margin-inline-start:96px}"
        ".tabs .d7{margin-inline-start:110px}"
        ".sec{display:contents}"
        ".plist{grid-column:2;grid-row:2;overflow:auto;border-inline-end:2px solid #f5f5f5;padding:10px 0}"
        ".plist a{display:block;height:40px;line-height:40px;margin-inline-start:8px;padding:0;"
        "padding-inline-start:12px;color:#262626;text-decoration:none;white-space:nowrap;overflow:hidden}"
        ".plist a.l2{padding-inline-start:32px}.plist a.l3{padding-inline-start:52px}"
        /* the versions of a page (onehtml.c, one_html_pages): entries after
         * their page's, hidden until the editing page lists them - said
         * here, as the rule above would show what the attribute hides -,
         * then a step in, lower than a page's; the one shown is marked by
         * the script (web/onenote.js, "the versions of a page") */
        ".plist a[hidden]{display:none}"
        ".plist a.pv{height:30px;line-height:30px;padding-inline-start:28px;font-size:12px}"
        ".plist a.pv.on{background:#fff}"
        /* the band (where the view edits): entries of OneNote Online's,
         * measured from it - "+" icons of 10 x 10 px with strokes of 2, the
         * labels 26 px (27 over the page list) after the icon's place, the
         * rows' middle at 72 px; the search box 171 x 27 px at (10, 19),
         * its text 5 px in, the magnifier 13 x 12 px at its end. The search
         * box: the text typed in it, then which of how many places found (cnt),
         * before the magnifier, which goes to the next - OneNote Online's
         * pin and the arrow of its scopes left out: this search has one
         * scope, the page, and nothing to pin. */
        ".bt,.bp{position:relative;height:80px;cursor:default;user-select:none}"
        ".bt{grid-column:1;grid-row:1}"
        ".bp{grid-column:2;grid-row:1;border-inline-end:2px solid #fefefe}"
        ".add{position:absolute;top:56px;inset-inline-start:0;height:32px;line-height:32px;"
        "padding-inline-start:26px;white-space:nowrap}"
        ".bp .add{inset-inline-start:12px;padding-inline-start:27px}"
        ".add::before{content:\"\";position:absolute;inset-inline-start:7px;top:11px;width:10px;height:10px;"
        "background:linear-gradient(currentColor,currentColor) 4px 0/2px 10px no-repeat,"
        "linear-gradient(currentColor,currentColor) 0 4px/10px 2px no-repeat}"
        /* the search box in a row: the field takes what the count and the
         * magnifier leave - all of it while nothing is counted (cnt
         * empty, not shown), so that "Search this page" is not cut (a room
         * kept for the count cut it) -, the magnifier 7 px from the end */
        ".srch{position:absolute;top:19px;inset-inline-start:10px;width:171px;height:27px;box-sizing:border-box;"
        "border:1px solid #d3d3d3;background:#fff;line-height:25px;padding-inline-start:5px;padding-inline-end:6px;"
        "white-space:nowrap;color:#605e5c;cursor:text;display:flex;align-items:center}"
        ".srch:focus-within{border-color:#7719aa}"
        ".srch input{flex:1 1 auto;min-width:0;width:auto;height:25px;box-sizing:border-box;margin:0;padding:0;"
        "border:0;outline:0;background:transparent;font:inherit;color:#262626;-webkit-user-select:text;"
        "user-select:text;-webkit-appearance:none;appearance:none}"
        ".srch input::-webkit-search-cancel-button{display:none}"
        ".srch input::placeholder{color:#605e5c;opacity:1}"
        ".srch .cnt{flex:none;max-width:70px;overflow:hidden;padding-inline-start:4px;font-size:11px;color:#605e5c}"
        ".srch .cnt:empty{display:none}"
        ".srch .mag{flex:none;margin-inline-start:4px;cursor:pointer}"
        ".page{grid-column:3;grid-row:1/3;display:none;overflow:auto;min-width:0;background:#fff;color:#000;"
        "direction:ltr}"
        ".page:target{display:block}"
        ".one:not(:has(.page:target)) .page:first-of-type{display:block}"
        ".one:not(:has(.page:target)) .plist a:first-of-type{background:#fff}"
        /* the canvas: one grid cell that every element stands in, placed by
         * its margins, and that grows to hold them all (onehtml.h); where
         * its elements say where they lie (z-index: onehtml.c,
         * page_stacked) they do so among themselves - the canvas is a
         * stacking context of its own, under the ribbon and its menus */
        ".cv{position:relative;z-index:0;display:grid;justify-content:start;align-content:start;"
        "padding:0 48px 48px 0;"
        "font:14.67px Calibri,Carlito,\"Segoe UI\",sans-serif}"
        ".cv>*{grid-area:1/1;justify-self:start;align-self:start}"
        ".ttl{min-width:250px}"
        ".ttl h3{margin:0;border-bottom:1px solid #c8cacc;font:300 26.67px/32px \"Calibri Light\",Calibri,"
        "Carlito,\"Segoe UI Light\",\"Segoe UI\",sans-serif;color:#000;white-space:pre-wrap;"
        "overflow-wrap:anywhere}"
        ".when{margin:7px 0 0;font-size:13.33px;line-height:16px;color:#666}"
        ".when span+span{margin-left:13px}"
        /* an outline has a frame of a pixel, unseen until OneNote Online
         * edits it: its content begins a pixel in */
        ".el{border:1px solid transparent}"
        ".el p{margin:0;white-space:pre-wrap;overflow-wrap:anywhere;unicode-bidi:plaintext}"
        /* An outline is as wide as the file says and wider where a picture
         * or a table in it is, as Microsoft's Office Online Server shows
         * one (onehtml.c, box_html: the least width, and the class w). Its
         * text must not widen it - a paragraph is as long as its words - so
         * a paragraph counts as empty while the outline's width is worked
         * out (contain), and is then as wide as the rest made the outline:
         * the text runs to the picture's edge, as it does there. */
        ".el.w>p:not(.pic),.el.w>div{contain:inline-size}"
        /* The room around a paragraph's lines (onehtml.c, gap_css) is in
         * its style: its margins - of two paragraphs that follow each
         * other the browser shows the larger one between them, which is
         * what Microsoft's Office Online Server shows - and the height of
         * a line. That height is the least a line has, as its name in
         * OneNote for Windows says, "Line spacing at least":
         * the paragraph's own line-height is what an empty line gets, and
         * its text - every run of it in a span, or in a link (onehtml.c,
         * runs_append) - takes what its letters need where that is more. */
        ".el p[data-sp] span,.el p[data-sp] a{line-height:normal}"
        /* a list item: its marker - the bullet, or its number and a full
         * stop, which the paragraph carries (onehtml.c, para_open) - in
         * front of it, 24 px for itself, so that the text of the items
         * stands in one line */
        ".el p[data-n]{position:relative;padding-inline-start:24px}"
        ".el p[data-n]::before{content:attr(data-n);position:absolute;inset-inline-start:0}"
        ".el img{display:block}.el p.pic{margin:0}"
        /* a paragraph centred or at the outline's right edge (onehtml.c,
         * data-al: ONE_ALIGN_*), a picture in its paragraph as the text */
        ".el [data-al=\"1\"]{text-align:center}.el [data-al=\"2\"]{text-align:right}"
        ".el [data-al] img{margin-left:auto}.el [data-al=\"1\"] img{margin-right:auto}"
        /* a hyperlink (onehtml.c, link_open) as OneNote shows one: blue and
         * underlined, unless its text has a colour of its own (a span in
         * it); the hand only over one the browser may open (href) */
        ".el a{color:#0563c1;text-decoration:underline;cursor:text}"
        ".el a[href]{cursor:pointer}"
        /* a table (onehtml.c, table_html): its borders where OneNote shows
         * them, each column as wide as the file says at least - wider where
         * a cell needs it, as OneNote widens a column -, a cell's
         * paragraphs as an outline's; who wrote them is not shown in a cell,
         * where the mark would lie over the next one (a paragraph's, a
         * picture's or a table's in it). The table element itself a block
         * as wide as the outline, its rows in the table the browser makes
         * around them (CSS 2.1, 17.2.1: anonymous table objects; the
         * collapsed borders inherited): so the bar of who wrote the table
         * stands beside the outline, in one line with its paragraphs' bars,
         * as OneNote draws it - not beside the table's last column, which
         * is where a table as wide as its columns would put it */
        ".el table.tb{display:block;border-collapse:collapse}"
        ".el table.tb td{border:1px solid #a6a6a6;padding:0 5px;vertical-align:top}"
        ".el table.tb.nb td{border-color:transparent}"
        ".el td [data-ac]::after{display:none}"
        /* who changed a paragraph last, as OneNote shows it (onehtml.c,
         * para_open; oneauthor.h): after the paragraph, outside the
         * outline, a bar of the person's colour - consecutive paragraphs
         * of one person make one bar - and the initials at the top of a
         * group, "Unknown" for nobody; over a paragraph the name, and where
         * the editing page has put it, when (web/onenote.js). Not text of
         * the page: the editing page reads the paragraph as before.
         * "View, Hide Authors" takes it away (body.noauthors). Between
         * the name and the time a middle dot, "\B7": the space after an
         * escape ends it, so a second one is the space of the text. A
         * picture in an outline and a table are marked as a paragraph is
         * (a "pic" paragraph around the picture: an <img> has no ::after). */
        ".el [data-ac]{position:relative}"
        ".el [data-ac]::after{content:\"\";position:absolute;top:0;bottom:0;left:100%;margin-left:10px;"
        "padding-left:5px;border-left:2px solid #a19f9d;font:11px/16px \"Segoe UI\",sans-serif;color:#605e5c;"
        "white-space:nowrap}"
        ".el [data-au]::after{content:attr(data-au)}"
        ".el [data-an]:hover::after{content:attr(data-an)}"
        ".el [data-ad]:hover::after{content:attr(data-an) \" \\B7  \" attr(data-ad)}"
        ".el [data-ac=\"0\"]::after{border-color:#e3008c}.el [data-ac=\"1\"]::after{border-color:#10893e}"
        ".el [data-ac=\"2\"]::after{border-color:#0078d4}.el [data-ac=\"3\"]::after{border-color:#ca5010}"
        ".el [data-ac=\"4\"]::after{border-color:#8764b8}.el [data-ac=\"5\"]::after{border-color:#038387}"
        ".el [data-ac=\"6\"]::after{border-color:#c239b3}.el [data-ac=\"7\"]::after{border-color:#986f0b}"
        ".noauthors .el [data-ac]::after{display:none}"
        ".ink{overflow:visible}"
        ".ink polyline{fill:none;stroke-linecap:round;stroke-linejoin:round}"
        ".ink .sq{stroke-linecap:square}"
        /* a highlighter of OneNote for Windows (MaskPen: onehtml.c,
         * ink_lines) as it draws one: its colour multiplied with the page
         * under it, opaque on white - so where the browser can multiply a
         * drawing with the page; elsewhere (a browser without @supports
         * reads none of this) as half transparent, as OneNote Online draws
         * it */
        "@supports (mix-blend-mode:multiply){.ink.hl{mix-blend-mode:multiply}.ink.hl .hl{opacity:1}}"
        ".note{color:#767676;font-style:italic;padding:0 14px}"
        ".page>.note{padding:0 48px 24px}"
        "</style>");
    /* the section's colours: the column's tint, a row under the mouse, the
     * chosen tab, the page list (nb_tint_of) */
    static const $DESCRIPTOR(c_tabs, "<style>.tabs,.bt{background:");
    static const $DESCRIPTOR(c_hover, "}.tabs a:hover,.tabs summary:hover{background:");
    static const $DESCRIPTOR(c_on, "}.tabs a.on{background:");
    static const $DESCRIPTOR(c_on_bar, ";border-color:");
    static const $DESCRIPTOR(c_plist, "}.plist,.bp{background:");
    static const $DESCRIPTOR(c_plhover, "}.plist a:hover{background:");
    static const $DESCRIPTOR(c_end, "}</style>");
    static const $DESCRIPTOR(c_body, "</head><body>\n<div class=\"one\">\n");
    /* where the view edits (s->one_edit): a run that can be edited is
     * marked as OneNote Online marks the one under the mouse and the one
     * being edited; a run not saved has a red frame; the state of the last
     * save stands at the top of the page. The page's texts for the script
     * (ui_json, "js.one."), the script itself (web/onenote.js), and the
     * session and the section it sends with a change. */
    static const $DESCRIPTOR(e_style, "<style>[data-k][contenteditable]{outline:none;border-radius:2px}"
                                      "[data-k][contenteditable]:hover{box-shadow:0 0 0 1px #c8c8c8}"
                                      "[data-k][contenteditable]:focus{box-shadow:0 0 0 1px #7719aa;cursor:text}"
                                      "[data-k].unsaved{box-shadow:0 0 0 1px #a4262c}"
                                      ".stat{position:fixed;top:6px;inset-inline-end:16px;z-index:1;margin:0;"
                                      "padding:2px 8px;font-size:12px;color:#605e5c;background:#fff}"
                                      ".stat:empty{display:none}.stat.bad{color:#a4262c}"
                                      "button.add{background:none;border:0;padding-block:0;"
                                      "padding-inline-end:8px;font:inherit;color:#333;cursor:pointer}"
                                      "button.add:hover,button.add:focus{background:#e1dfdd;outline:none}"
                                      ".newsec{position:absolute;top:58px;inset-inline-start:4px;"
                                      "width:calc(100% - 12px);height:28px;box-sizing:border-box;"
                                      "font:inherit;padding:0 6px;border:1px solid #7719aa;outline:none}"
                                      /* the ribbon the script puts above the page (web/onenote.js), as
                                       * OneNote Online's measures: its tab row 30 px high in grey
                                       * (#e1e1e1), the tab shown white with its name in purple; its
                                       * body 93 px, white, a grey line under it; groups divided by a
                                       * grey line, their names at the bottom in 12 px. The grid of the
                                       * page gets a row above the band for it, 124 px - 31 when it is
                                       * folded up */
                                      "body.ribbed .one{grid-template-rows:124px 80px minmax(0,1fr)}"
                                      "body.ribbed.ribshut .one{grid-template-rows:31px 80px minmax(0,1fr)}"
                                      "body.ribbed .bt,body.ribbed .bp{grid-row:2}"
                                      "body.ribbed .tabs,body.ribbed .plist{grid-row:3}"
                                      "body.ribbed .page{grid-row:2/4}"
                                      ".rib{grid-column:1/4;grid-row:1;position:relative;z-index:2;background:#fff;"
                                      "border-bottom:1px solid #e1e1e1;font-size:13.33px;color:#262626;"
                                      "user-select:none}"
                                      ".rtabs{display:flex;align-items:center;height:30px;background:#e1e1e1;"
                                      "padding-inline-start:12px}"
                                      ".rtab{height:30px;border:0;background:none;padding:0 13px;font:inherit;"
                                      "color:#262626;cursor:pointer}"
                                      ".rtab.on{background:#fff;color:#7719aa}"
                                      /* how the last save went, in the row's free width before the
                                       * arrow (onenote.js, say: a long text cut short, whole in its
                                       * tooltip); Save at the row's start */
                                      ".rstate{flex:1;min-width:0;display:flex;justify-content:flex-end}"
                                      ".rtabs .stat{position:static;overflow:hidden;text-overflow:ellipsis;"
                                      "white-space:nowrap;background:none;padding:0 12px;font-size:13px}"
                                      ".rsave{margin-inline-start:4px;height:26px}"
                                      ".rshut{margin-inline-end:8px}"
                                      ".ribshut .ribb{display:none}"
                                      ".rtb{display:flex;height:93px;align-items:stretch}"
                                      ".rgrp{position:relative;display:flex;flex-direction:column;"
                                      "justify-content:space-between;padding:4px 8px;border-inline-end:1px solid #e1e1e1}"
                                      ".rrows{display:flex;flex-direction:column;gap:2px}"
                                      ".rrow,.rcols{display:flex;align-items:center;gap:2px}"
                                      ".rstack{display:flex;flex-direction:column}"
                                      ".rname{text-align:center;font-size:12px;color:#605e5c;white-space:nowrap}"
                                      ".rbtn{position:relative;display:inline-flex;align-items:center;gap:4px;"
                                      "height:26px;min-width:26px;padding:0 4px;border:0;border-radius:4px;"
                                      "background:none;font:inherit;color:#262626;cursor:pointer}"
                                      ".rbtn:hover:not(:disabled){background:#e1dfdd}"
                                      ".rbtn.on{background:#c8c6c4}"
                                      ".rbtn:disabled{color:#a6a6a6;cursor:default}"
                                      ".rbtn.big{flex-direction:column;justify-content:center;height:62px;padding:2px 6px}"
                                      ".rbtn.big svg{width:32px;height:32px}"
                                      /* the drawings (web/onenote.js, icon): what has a colour of
                                       * its own - the accent, a tint of it - is drawn in the
                                       * button's where the button cannot be used; the chevron of
                                       * a button that opens a menu is small, in a large button too */
                                      ".ric{flex:none}"
                                      ".rbtn:disabled .ric path[stroke^=\"#\"]{stroke:currentColor}"
                                      ".rbtn:disabled .ric path[fill^=\"#\"]{fill:currentColor}"
                                      ".rbtn .rchev,.rbtn.big .rchev{width:10px;height:10px}"
                                      ".rbtn span .rchev{margin-inline-start:3px}"
                                      ".rb{font-weight:bold}.ri{font-style:italic}.ru{text-decoration:underline}"
                                      ".rs{text-decoration:line-through}"
                                      ".rfont{width:120px;height:24px}.rsize{width:50px;height:24px}"
                                      ".rcol{position:relative;display:inline-flex}"
                                      ".rcol .rbtn i{position:absolute;inset-inline:5px;bottom:3px;height:3px}"
                                      ".rdrop{min-width:12px;padding:0 1px}"
                                      ".rmenu{display:none;position:absolute;top:28px;inset-inline-start:0;z-index:3;"
                                      "padding:4px;background:#fff;border:1px solid #c8c6c4;"
                                      "box-shadow:0 2px 6px rgba(0,0,0,.2)}"
                                      ".rcol .rmenu{width:132px}"
                                      /* the page list's menu (web/onenote.js,
                                       * pageMenuOpen) and the question its
                                       * Delete asks (pageAsk): where the
                                       * pointer was, in the window - not in
                                       * the list, which scrolls and would cut
                                       * it off. The entry that has the focus
                                       * is drawn as the one under the pointer,
                                       * with a line around it for who works
                                       * with the keyboard. */
                                      ".pmenu{position:fixed;z-index:9;min-width:160px;padding:4px 0;background:#fff;"
                                      "border:1px solid #c8c6c4;box-shadow:0 2px 6px rgba(0,0,0,.2);font-size:13.33px}"
                                      ".pmenu button{display:block;width:100%;padding:7px 16px;border:0;background:none;"
                                      "font:inherit;text-align:start;cursor:pointer}"
                                      ".pmenu button:hover,.pmenu button:focus{background:#f3f2f1}"
                                      ".pmenu button:focus{outline:1px solid #7719aa;outline-offset:-1px}"
                                      ".pmdlg{width:300px;padding:12px 14px}"
                                      ".pmttl{font-weight:bold;margin-bottom:6px;overflow:hidden;text-overflow:ellipsis;"
                                      "white-space:nowrap}"
                                      ".pmask{margin-bottom:12px;line-height:1.4}"
                                      ".pmrow{display:flex;justify-content:flex-end;gap:8px}"
                                      ".pmrow button{width:auto;padding:5px 14px;border:1px solid #c8c6c4}"
                                      /* the box of Move/Copy: the notebook's sections, one of them chosen */
                                      ".pmmove{width:340px}"
                                      ".pmlist{position:relative;max-height:240px;overflow-y:auto;margin-bottom:12px;"
                                      "border:1px solid #c8c6c4}"
                                      ".pmlist:focus{outline:1px solid #7719aa;outline-offset:-1px}"
                                      ".pmlist div{padding:5px 10px;white-space:nowrap;overflow:hidden;"
                                      "text-overflow:ellipsis}"
                                      ".pmlist .pmgrp{color:#605e5c;font-weight:bold}"
                                      ".pmnote{color:#605e5c}"
                                      ".pmlist [role=option]{cursor:pointer}"
                                      ".pmlist [role=option]:hover{background:#f3f2f1}"
                                      ".pmlist [aria-selected=true],.pmlist [aria-selected=true]:hover{"
                                      "background:#e8d5f0}"
                                      /* the bar over a version of a page
                                       * (web/onenote.js, versionBar): it
                                       * stays at the top while the version
                                       * is scrolled, in the yellow Office
                                       * Online Server gives it */
                                      ".vbar{position:sticky;top:0;z-index:2;display:flex;align-items:center;gap:12px;"
                                      "padding:6px 12px;background:#fff4ce;border-bottom:1px solid #e5d9a5;"
                                      "font:13.33px 'Segoe UI',sans-serif}"
                                      ".vbar button{padding:3px 10px;border:1px solid #c8c6c4;background:#fff;"
                                      "font:inherit;cursor:pointer}"
                                      ".rsw{width:18px;height:18px;margin:2px;padding:0;border:1px solid #c8c6c4;"
                                      "cursor:pointer}"
                                      ".rgal{position:relative;display:flex;align-items:flex-start}"
                                      ".rtile{width:76px;height:56px;margin:0 2px;border:1px solid transparent;"
                                      "background:#fff;font-size:12px;white-space:nowrap;overflow:hidden;"
                                      "cursor:pointer}"
                                      ".rtile:hover{border-color:#c8c6c4}.rtile.on{border-color:#7719aa}"
                                      ".rstyles{top:60px;width:240px}"
                                      ".rstyles .rtile{display:block;width:100%;height:32px;text-align:start}"
                                      ".rmore{height:56px}"
                                      /* an outline being edited, a new one, a picture chosen; an empty
                                       * place of a page that can be changed takes a new outline. Chosen
                                       * with a click (onenote.js, pick) for Delete: an outline - by its
                                       * bar - framed as Lasso Select frames one, a picture of an outline
                                       * framed itself (its paragraph is as wide as the outline) */
                                      ".el[contenteditable]{outline:none}"
                                      ".el[contenteditable]:hover{border-color:#c8c8c8}"
                                      ".el[contenteditable]:focus-within,.el.newbox,.el.picked{border-color:#7719aa}"
                                      ".el[data-o].picked{outline:1px dashed #7719aa;outline-offset:2px}"
                                      /* Search this page (onenote.js, findDraw): the places found marked
                                       * over the text, in a layer of the canvas above the page's elements
                                       * (below the Draw tab's pad and the bar), the pointer going through
                                       * it; the layer multiplied with the page where the browser can, so
                                       * that the text stays as dark as it is, else a light colour over
                                       * it. The layer, not each mark: its z-index makes it a stacking
                                       * context of its own, and a mark would be multiplied only with what
                                       * is in it - nothing -, and lie over the text opaque (seen in
                                       * Chromium). The one shown in orange, the others in yellow, as
                                       * OneNote marks them */
                                      ".findhl{position:absolute;left:0;top:0;width:0;height:0;z-index:99999;"
                                      "pointer-events:none}"
                                      ".findhl i{position:absolute;background:rgba(255,221,0,.4)}"
                                      ".findhl i.cur{background:rgba(255,140,0,.45)}"
                                      "@supports (mix-blend-mode:multiply){.findhl{mix-blend-mode:multiply}"
                                      ".findhl i{background:#fff176}.findhl i.cur{background:#ffb74d}}"
                                      /* a picture OneNote for Windows does not show (onenote.js,
                                       * repairBar): said over the page, in the yellow Office says
                                       * such things in */
                                      ".lost{display:flex;align-items:center;gap:12px;margin:8px 16px 0 48px;padding:6px 10px;"
                                      "background:#fff4ce;border:1px solid #f2e0a0;font-size:13.33px;color:#323130}"
                                      ".lost button{flex:none;font:inherit;padding:2px 14px;border:1px solid #8a8886;"
                                      "background:#fff;cursor:pointer}"
                                      ".lost button:hover{background:#f3f2f1}.lost button:disabled{opacity:.5;cursor:default}"
                                      ".el p.pic.picked img{outline:2px solid #7719aa;outline-offset:1px}"
                                      ".page[data-g] .el[contenteditable] p.pic img{cursor:default}"
                                      ".el.unsaved{border-color:#a4262c}"
                                      ".el.newbox{min-height:22px}"
                                      /* a table whose borders are not shown, as OneNote shows one
                                       * while it is edited: dashed; the Insert Table grid (onenote.js) */
                                      ".page[data-g] .el table.tb.nb td{border:1px dashed #d4d4d4}"
                                      ".rcol .rtable{top:66px;width:auto;padding:6px}"
                                      ".rgrid{display:grid;grid-template-columns:repeat(10,16px);gap:2px;margin:4px 0}"
                                      ".rgrid span{width:14px;height:14px;border:1px solid #c8c6c4;background:#fff;cursor:pointer}"
                                      ".rgrid span.on{border-color:#7719aa;background:#f1e6f7}"
                                      ".page[data-g] .cv{cursor:text}"
                                      /* moving: the bar above an outline (onenote.js puts it on the
                                       * canvas, in the outline's grid cell, above the outlines), a
                                       * picture dragged by itself; while a drag lasts nothing of the
                                       * page is selected */
                                      ".page[data-g] .el[data-p]{cursor:move}"
                                      ".grip{display:none;position:relative;z-index:100000;height:8px;"
                                      "box-sizing:border-box;border:1px solid #c8c6c4;border-radius:2px;"
                                      "background:#f3f2f1;cursor:move}"
                                      ".grip:hover{background:#e1dfdd;border-color:#7719aa}"
                                      ".el.moving{border-color:#7719aa;opacity:.85}"
                                      "body.moving{cursor:move;-webkit-user-select:none;-ms-user-select:none;"
                                      "user-select:none}"
                                      /* ink (onenote.js, "ink: the Draw tab"): the pad over a page while
                                       * a tool of the Draw tab is chosen, above the outlines and the ink
                                       * whatever they say of where they lie (the bar that moves them is
                                       * hidden meanwhile; both are in the canvas's stacking context, so
                                       * below the ribbon, whose menus and box lie over the page); what is
                                       * drawn on it as it is drawn, a
                                       * highlighter's multiplied with the page as the view draws it; the
                                       * eraser's ring; the box around what Lasso Select chose (the pad
                                       * takes the pointer, the box only shows where); a drawing chosen,
                                       * one not saved (dashed, in the drawing's HIMETRIC). The menus and
                                       * the Color & Thickness box of the Draw tab */
                                      ".inkpad{position:relative;z-index:100000;touch-action:none;cursor:crosshair;"
                                      "-webkit-user-select:none;-ms-user-select:none;user-select:none}"
                                      ".inkpad[data-tool=hand]{cursor:grab}.inkpad[data-tool=lasso]{cursor:default}"
                                      ".inkpad[data-tool=space]{cursor:row-resize}"
                                      ".inklive{position:absolute;left:0;top:0;width:100%;height:100%;overflow:visible;"
                                      "pointer-events:none}"
                                      ".inklive polyline{fill:none;stroke-linecap:round;stroke-linejoin:round}"
                                      "@supports (mix-blend-mode:multiply){.inklive.hl{mix-blend-mode:multiply}"
                                      ".inklive.hl polyline{opacity:1}}"
                                      ".inkdot{position:absolute;display:none;box-sizing:border-box;border:1px solid #605e5c;"
                                      "border-radius:50%;background:rgba(255,255,255,.5);pointer-events:none}"
                                      ".inksel{position:absolute;display:none;box-sizing:border-box;border:1px dashed #7719aa;"
                                      "pointer-events:none}"
                                      ".ink.chosen{filter:drop-shadow(0 0 2px #7719aa)}"
                                      /* an outline or a picture Lasso Select chose; the band Insert
                                       * Space puts in or takes away; the menus of Arrange and Rotate */
                                      ".el.chosen{border-color:#7719aa;outline:1px dashed #7719aa;outline-offset:2px}"
                                      ".inkspace{position:absolute;display:none;box-sizing:border-box;"
                                      "border:1px dashed #7719aa;background:rgba(119,25,170,.08);pointer-events:none}"
                                      ".rcol .rarrange,.rcol .rrotate,.rcol .ralign{width:auto}"
                                      ".rarrange .rbtn,.rrotate .rbtn,.ralign .rbtn,.rtags .rbtn{display:flex;"
                                      "width:100%;white-space:nowrap}"
                                      /* the note tags' menu (onenote.js, tagMenu), a tag's drawing before
                                       * its name; the hand over a check box of the page */
                                      ".rcol .rtags{top:66px;width:230px;max-height:420px;overflow:auto}"
                                      ".rtagi{flex:none;width:16px;height:16px;background-repeat:no-repeat}"
                                      ".rtagrm{border-top:1px solid #e1e1e1}"
                                      "body.overtag .el [data-tg]{cursor:pointer}"
                                      ".ink.unsaved polyline{stroke-dasharray:150 100}"
                                      "body.inking .grip{display:none!important}"
                                      ".rpen{height:24px;min-width:0;padding:0 2px}.rpen svg{display:block}"
                                      ".rmhead{padding:4px 2px 2px;font-weight:600;color:#444;white-space:nowrap}"
                                      ".rpenmenu,.rshapemenu{top:56px;width:auto}"
                                      ".rpengrid{display:grid;grid-template-columns:repeat(7,auto);gap:2px}"
                                      ".rerase{width:160px}.rerase .rbtn,.rshapemenu>.rbtn{display:flex;width:100%}"
                                      ".rsw.on{outline:2px solid #7719aa}"
                                      ".inkdlg{top:92px;width:300px;padding:8px}"
                                      ".rtight{gap:0}.rtight .rbtn{height:22px}"
                                      ".inksizes{flex-wrap:wrap}"
                                      ".inkcols{display:grid;grid-template-columns:repeat(11,auto);gap:2px}"
                                      ".inkprev{display:flex;align-items:center;justify-content:center;height:30px;"
                                      "margin:6px 0;border:1px solid #e1e1e1}"
                                      ".inkbtns{justify-content:flex-end;gap:6px}"
                                      /* Link (onenote.js, linkDialog): under the ribbon, which it is a
                                       * part of - a new outline being written is not left for it */
                                      ".linkdlg{top:100%;width:320px;padding:10px}"
                                      ".linkdlg label{display:block;margin-bottom:8px}"
                                      ".linkdlg input{display:block;box-sizing:border-box;width:100%;height:26px;"
                                      "margin-top:2px;padding:0 6px;border:1px solid #8a8886;outline:0;font:inherit;"
                                      "-webkit-user-select:text;user-select:text}"
                                      ".linkdlg input:focus{border-color:#7719aa}"
                                      ".linkbad{color:#a4262c}.linkbad:not(:empty){margin-bottom:8px}"
                                      ".linkdlg .inkbtns button{font:inherit;padding:2px 12px;border:1px solid #8a8886;"
                                      "background:#fff;cursor:pointer}"
                                      ".linkdlg .inkbtns button:hover{background:#f3f2f1}"
                                      "@media print{.rib,.stat,.tabs,.plist,.bt,.bp,.findhl,.lost,.pmenu{display:none}"
                                      "body.ribbed .one{display:block;height:auto}.page{overflow:visible}}"
                                      "</style>");
    static const $DESCRIPTOR(e_texts, "<script type=\"application/json\" id=\"ui-texts\">");
    static const $DESCRIPTOR(e_texts_end, "</script>");
    static const $DESCRIPTOR(e_script, "<script src=\"" ASSET("onenote.js") "\" defer></script>");
    static const $DESCRIPTOR(e_js_prefix, "js.one.");
    static const $DESCRIPTOR(e_body, "</head><body data-sid=\"");
    static const $DESCRIPTOR(e_body_sec, "\" data-sec=\"");
    static const $DESCRIPTOR(e_body_end, "\">\n<div class=\"one\">\n<p id=\"onestat\" class=\"stat\" role=\"status\" "
                                         "aria-live=\"polite\"></p>\n");
    static const $DESCRIPTOR(csp_edit, "default-src 'none'; img-src data:; style-src 'unsafe-inline' 'self'; "
                                       "script-src 'self'; connect-src 'self'; frame-ancestors 'self' ");
    /* the drawings of OneNote's note tags and how they stand beside their
     * paragraphs (web/onetags.css): a file of its own, which the browser
     * keeps, not part of every page */
    static const $DESCRIPTOR(h_tags, "<link rel=\"stylesheet\" href=\"" ASSET("onetags.css") "\">");
    /* The colours of the tabs of sections not read yet (above, "sections
     * read ahead"): where there are such, the page asks for the stylesheet
     * that gives them, s<n>.css (onenote_tints), which the server answers
     * when it has read them. The link stands at the end of the body, where
     * a browser shows the page before the stylesheet has come (tried in
     * Chromium: the page painted, the tab grey, and the bar coloured two
     * seconds later when the stylesheet came). Where the view edits, the
     * page only says that there is something to ask for (data-ahead) and
     * the script adds the link (web/onenote.js): a stylesheet the parser
     * finds holds a deferred script back until it has come - there the
     * script ran two seconds late - and the page could not be edited
     * meanwhile. */
    static const $DESCRIPTOR(h_link, "<link rel=\"stylesheet\" href=\"s");
    static const $DESCRIPTOR(h_link_end, ".css\">\n");
    static const $DESCRIPTOR(e_body_ahead, "\" data-ahead=\"1");
    /* the band (above): its texts in the page's language, between these */
    static const $DESCRIPTOR(b_tabs, "<div class=\"bt\"></div>\n");
    static const $DESCRIPTOR(b_tabs_new, "<div class=\"bt\"><button type=\"button\" class=\"add\" id=\"onenew\">");
    static const $DESCRIPTOR(b_tabs_new_end, "</button></div>\n");
    static const $DESCRIPTOR(b_pages, "<div class=\"bp\"></div>\n");
    /* the page column where the view edits a section it shows: the search
     * box (web/onenote.js, "Search this page"; its words both the hint in
     * it and its name for a screen reader), and "+ Page" a button
     * (web/onenote.js; h_onenote_page) */
    static const $DESCRIPTOR(b_pages_new, "<div class=\"bp\"><div class=\"srch\"><input type=\"search\" id=\"onefind\" "
                                          "spellcheck=\"false\" autocomplete=\"off\" placeholder=\"");
    static const $DESCRIPTOR(b_search_label, "\" aria-label=\"");
    static const $DESCRIPTOR(b_search_end, "\"><span class=\"cnt\" id=\"onefindn\" aria-live=\"polite\"></span>"
                                           "<svg class=\"mag\" width=\"13\" height=\"12\" viewBox=\"0 0 13 12\" "
                                           "aria-hidden=\"true\"><circle cx=\"8.5\" cy=\"4.5\" r=\"3.8\" fill=\"none\" "
                                           "stroke=\"currentColor\" stroke-width=\"1.4\"/><path d=\"M5.6 7.4 1.6 11\" "
                                           "stroke=\"currentColor\" stroke-width=\"2.4\" stroke-linecap=\"round\"/></svg>"
                                           "</div>");
    static const $DESCRIPTOR(b_add_page, "<button type=\"button\" class=\"add\" id=\"onepage\">");
    static const $DESCRIPTOR(b_end_new, "</button></div>\n");
    static const $DESCRIPTOR(b_end, "<nav class=\"tabs\">\n");
    static const $DESCRIPTOR(h_note, "<p class=\"note\">");
    static const $DESCRIPTOR(h_note_end, "</p>\n");
    static const $DESCRIPTOR(h_tabs_end, "</nav>\n");
    static const $DESCRIPTOR(h_sec, "<section class=\"sec\" id=\"s");
    static const $DESCRIPTOR(h_sec_mid, "\">\n");
    /* a section that could not be read: an empty list and a page that
     * says so, so that its tab leads somewhere */
    static const $DESCRIPTOR(h_bad, "<nav class=\"plist\"></nav><article class=\"page\" id=\"s");
    static const $DESCRIPTOR(h_bad_mid, "-1\"><p class=\"note\">");
    static const $DESCRIPTOR(h_bad_end, "</p></article>\n");
    static const $DESCRIPTOR(h_sec_end, "</section>\n</div>");
    static const $DESCRIPTOR(h_end, "</body></html>\n");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_html, ".html");
    static const $DESCRIPTOR(k_colour, "<!--colour ");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *csp = rq_dsc(r), *out = rq_dsc(r);
    buf *b = &r->out;
    unsigned k, i;
    int ready, ok, empty, bad, ahead;
    nb_tint t;

    if (!nb) {
        page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    sess_work(s);
    /* a page is asked for: a request that reads ahead for an earlier page
     * ends with the section it is at (onenote_tints) - that page is gone,
     * and this one asks again for what is still to be read */
    nb->pages++;
    if (want < 0) {
        for (k = 0; k < nb->n && nb_node_at(nb, k)->group; k++)
            ;
    } else {
        k = (unsigned) want;
    }
    /* view.html of an editing view of a notebook with no section yet: the
     * notebook's page all the same - its band with the button that adds a
     * section, no tabs, and a note where a section would be */
    empty = want < 0 && k >= nb->n && s->one_edit && !nb->single;
    bad = !empty && (k >= nb->n || nb_node_at(nb, k)->group);
    /* the section, read now if it has not been: a slow request, which
     * needs a place at the gate; s->work keeps two requests from reading
     * it at once (the second finds it read) */
    ready = empty || bad || nb_node_at(nb, k)->state != NB_NEW;
    sess_work_done(s);
    if (bad) {
        page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    if (!ready) {
        wopi_trace tr;
        if (!gate_enter(s->anon)) {
            gate_busy_page(r, ancestors_for(s));
            return;
        }
        wopi_trace_init(&tr);
        str$copy_dx(&tr.corr, rq_ref(r));
        sess_work(s);
        if (nb_node_at(nb, k)->state == NB_NEW) nb_section(r, s, k, &tr, 0);
        sess_work_done(s);
        gate_leave(s->anon);
        wopi_trace_free(&tr);
    }

    r->status = 200;
    set_ctype(r, &ct_html);
    /* The page is HTML a worker wrote in part: whatever a section held, this
     * page can run no script, load nothing from anywhere - its pictures are
     * data: URIs - and is a sandbox of its own (no origin, no forms, no
     * popups). Its markup and styles are the server's own (onehtml.c, and
     * here); the policy holds should a worker ever be made to write
     * something else. One thing a page may load, and only while it asks for
     * the colours of its tabs: a stylesheet of this server (csp_one_ahead;
     * 'self' is the server the page came from, also for a sandboxed page -
     * tried in Chromium, where the stylesheet is refused without it). */
    /* Where the view edits, the page runs one script - this server's own,
     * from its address (script-src 'self': nothing inline, so nothing the
     * worker wrote can run) - which sends a change to this server and to
     * no other (connect-src 'self'), and is not a sandbox: a sandboxed page
     * has no origin of its own to send to. The policy is set below, when
     * it is known whether the page asks for the colours of its tabs. */
    rq_hdr(r, &hn_cache, &hv_no_store);
    ok = buf_append(b, &h_head) && buf_append(b, ui_tag(rq_lang(r))) &&
         (!ui_rtl(rq_lang(r)) || buf_append(b, &h_rtl)) && buf_append(b, &h_title) &&
         buf_append_esc(b, &s->filename) && buf_append(b, &h_style) && buf_append(b, &h_tags);
    /* the colours and the tabs: under s->work, as a section read meanwhile
     * changes its colour and its state */
    sess_work(s);
    /* are there sections to read ahead for their colours? Asked once, here:
     * the policy, the link and the script's mark all go by this answer */
    ahead = nb_ahead_next(nb, k) != NB_NODES_MAX;
    nb_tint_of(empty ? NB_NO_COLOUR : nb_node_at(nb, k)->colour, &t);
    ok = ok && buf_append(b, &c_tabs) && buf_append_rgb(b, t.column) && buf_append(b, &c_hover) &&
         buf_append_rgb(b, t.hover) && buf_append(b, &c_on) && buf_append_rgb(b, t.list) &&
         buf_append(b, &c_on_bar) && buf_append_rgb(b, t.bar) && buf_append(b, &c_plist) &&
         buf_append_rgb(b, t.list) && buf_append(b, &c_plhover) && buf_append_rgb(b, t.plhover) &&
         buf_append(b, &c_end);
    if (s->one_edit) {
        struct dsc$descriptor sid;
        dsc_view(&sid, s->id, SID_LEN);
        ok = ok && buf_append(b, &e_style) && buf_append(b, &e_texts) && ui_json(b, rq_lang(r), &e_js_prefix) &&
             buf_append(b, &e_texts_end) && buf_append(b, &e_script) && buf_append(b, &e_body) &&
             buf_append(b, &sid) && buf_append(b, &e_body_sec) && buf_append_u64(b, k) &&
             (!ahead || buf_append(b, &e_body_ahead)) && buf_append(b, &e_body_end);
    } else {
        ok = ok && buf_append(b, &c_body);
    }
    /* the band, where the view edits: over the tabs "+ Section" in a
     * notebook listed as a folder, which it can add one to (web/onenote.js;
     * h_onenote_new) */
    if (s->one_edit && !nb->single)
        ok = ok && buf_append(b, &b_tabs_new) && ui_put(b, rq_lang(r), UI_ONE_ADD_SECTION, NULL, NULL, NULL) &&
             buf_append(b, &b_tabs_new_end);
    else if (s->one_edit)
        ok = ok && buf_append(b, &b_tabs);
    /* ... and over the page list the search box "Search this page" and "+
     * Page", with a section shown to add one to (h_onenote_page) */
    if (s->one_edit && !empty)
        ok = ok && buf_append(b, &b_pages_new) && ui_put(b, rq_lang(r), UI_ONE_SEARCH, NULL, NULL, NULL) &&
             buf_append(b, &b_search_label) && ui_put(b, rq_lang(r), UI_ONE_SEARCH, NULL, NULL, NULL) &&
             buf_append(b, &b_search_end) && buf_append(b, &b_add_page) &&
             ui_put(b, rq_lang(r), UI_ONE_ADD_PAGE, NULL, NULL, NULL) && buf_append(b, &b_end_new);
    else if (s->one_edit)
        ok = ok && buf_append(b, &b_pages);
    ok = ok && buf_append(b, &b_end);
    ok = ok && nb_tabs(b, nb, empty ? NB_NODES_MAX : k);
    ready = !empty && nb_node_at(nb, k)->state == NB_READY;
    i = nb->more;
    sess_work_done(s);
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, s->one_edit ? &csp_edit : &csp_one, ancestors_for(s), DSC_END)))
        r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    if (ok && i) {
        $DESCRIPTOR_D(n);
        $DESCRIPTOR_D(most);
        ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&n, i)) && $VMS_STATUS_SUCCESS(dsc_append_u64(&most, NB_NODES_MAX)) &&
             buf_append(b, &h_note) && ui_put(b, rq_lang(r), UI_ONE_SECTIONS_MORE, &n, &most, NULL) &&
             buf_append(b, &h_note_end);
        str$free1_dx(&n);
        str$free1_dx(&most);
    }
    ok = ok && buf_append(b, &h_tabs_end) && buf_append(b, &h_sec) && buf_append_u64(b, k) && buf_append(b, &h_sec_mid);
    if (ok && ready) {
        /* the worker's page, its pages given their places in the notebook
         * (one_place) and its notes - {{key}} of the catalog (onehtml.c) -
         * filled in in the language of the page; the colour line it begins
         * with was the service's to read (nb_section) and is left out */
        buf sec, placed;
        struct dsc64$descriptor body;
        buf_init(&sec, r->zone, (size_t) ONE_VIEW_MAX);
        buf_init(&placed, r->zone, (size_t) ONE_VIEW_MAX);
        ready = $VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_out, DSC_END)) &&
                $VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) && $VMS_STATUS_SUCCESS(str$append(out, &k_dot_html)) &&
                plat_read_file(out, &sec, ONE_VIEW_MAX);
        if (ready) {
            uint64_t from = 0;
            struct dsc64$descriptor head, mark;
            /* the file's first bytes, as long as the mark, against the mark
             * (dsc64_part clamps: a shorter file gives a shorter view) */
            dsc64_of(&mark, &k_colour);
            dsc64_part(&head, &sec.d, 0, mark.dsc64$q_length);
            if (dsc64_eq(&head, &mark))
                while (from < sec.d.dsc64$q_length && rd_u8(&sec.d, from++) != '\n')
                    ;
            dsc64_part(&body, &sec.d, from, sec.d.dsc64$q_length - from);
            ready = one_place(&placed, &body, k) && ui_expand(b, rq_lang(r), &placed.d);
        }
        buf_free(&placed);
        buf_free(&sec);
    }
    if (ok && !ready)
        ok = buf_append(b, &h_bad) && buf_append_u64(b, k) && buf_append(b, &h_bad_mid) &&
             ui_put(b, rq_lang(r), empty ? UI_ONE_EMPTY_EDIT : UI_ONE_SECTION_BAD, NULL, NULL, NULL) &&
             buf_append(b, &h_bad_end);
    ok = ok && buf_append(b, &h_sec_end);
    if (ahead && !s->one_edit) ok = ok && buf_append(b, &h_link) && buf_append_u64(b, k) && buf_append(b, &h_link_end);
    ok = ok && buf_append(b, &h_end);
    if (!ok || b->failed) r->oom = 1;
}

/*
* Function: onenote_tints
*
* Description: GET s<n>.css of a OneNote view: the colours of the notebook's
*              tabs, for the page of section on, which asked (onenote_document
*              writes the link where sections are still to be read ahead;
*              web/onenote.js adds it where the view edits). The sections that
*              want it are read ahead, one a turn - those whose tabs the page
*              shows first (nb_ahead_next), each if it fits (nb_ahead_one) -
*              until none wants it, NB_AHEAD_MS have passed since the request
*              began, or the service is stopping. Between two sections the
*              session's work is given back and taken through the line
*              (sess_work), so that a request of the user gets its turn, and
*              the strings a turn took go back to the request. The answer is a
*              stylesheet: a rule for the tab of every section whose colour is
*              known, its bar in that colour. The log says how many sections
*              were read, how many are left for when their tabs are chosen, and
*              how many were not begun. A slow request: where the gate has no
*              place for it, the answer is 503 and the tabs keep their grey on
*              that page.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       on         unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, nb_ahead_one: changes
*               dsc_nul, g_evsrc, g_gate_mtx, g_logdate, g_logfile, g_slow,
*               g_slow_anon, g_turned_away and 1 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void onenote_tints(rq *r, session *s, unsigned on)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(k_busy, "/* the server is busy: the tabs keep their grey on this page */\n");
    static const $DESCRIPTOR(c_rule, ".tabs a[href=\"s");
    static const $DESCRIPTOR(c_colour, ".html\"]{border-color:");
    static const $DESCRIPTOR(c_end, "}\n");
    static const $DESCRIPTOR(l_ahead, "OneNote: sections read ahead for the colours of their tabs");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_read, " read, ");
    static const $DESCRIPTOR(k_late, " left for when their tabs are chosen, ");
    static const $DESCRIPTOR(k_left, " not begun");
    /* why sections were not begun, in the order the loop asks */
    static const $DESCRIPTOR(k_why_page, ": another page was asked for, which asks again");
    static const $DESCRIPTOR(k_why_time, ": the time of a request is over, the next page asks again");
    static const $DESCRIPTOR(k_why_stop, ": the service is stopping");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *line = rq_dsc(r);
    const struct dsc$descriptor *why = (const struct dsc$descriptor *) 0;
    buf *b = &r->out;
    uint64_t t0 = plat_mono_ms();
    unsigned k, i, read = 0, late = 0, left = 0, pages;
    int going = 1, ok = 1, mark;
    wopi_trace tr;
    /* a slow request, as the request for a section not read yet is: it
     * needs a place at the gate. Without one the tabs keep their grey on
     * this page, and the next page asks again. */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_css, &k_busy);
        return;
    }
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    /* the pages asked for so far: the page this request reads for is the
     * last of them */
    sess_work(s);
    pages = nb->pages;
    sess_work_done(s);
    /* One section a turn. The work is taken for the one section and given
     * back - through the line (sess_work), so a request of the user that
     * came meanwhile, a tab chosen or a change saved, has its turn before
     * the next section. A tab chosen ends the reading ahead altogether: the
     * page that asked is gone then and the new page asks again - and the
     * new page's request takes the work three times (onenote_document), so
     * it would wait for a section each time. And the strings the turn took
     * from the request go back to it (rq_dsc_release): a section read ahead
     * takes fifteen of the request's RQ_NDS (nb_ahead_one, nb_section and
     * what that calls), and a notebook has more sections than that leaves. */
    while (going) {
        mark = rq_dsc_mark(r);
        sess_work(s);
        k = nb_ahead_next(nb, on);
        if (k == NB_NODES_MAX || r->oom) going = 0;
        else if (nb->pages != pages) why = &k_why_page;
        else if (plat_mono_ms() - t0 >= NB_AHEAD_MS) why = &k_why_time;
        else if (plat_stopping()) why = &k_why_stop;
        if (why) going = 0;
        if (going) {
            nb_ahead_one(r, s, k, &tr);
            if (nb_node_at(nb, k)->state == NB_READY) read++;
            else late++;
        }
        sess_work_done(s);
        rq_dsc_release(r, mark);
    }
    /* the answer: a rule for the tab of every section whose colour is known
     * - its bar in the colour nb_tabs gives the tab of such a section when a
     * page is made. A tab whose colour the asking page knew has it in its
     * own style already; the rule gives it the same. */
    sess_work(s);
    for (i = 0; i < nb->n; i++) {
        const nb_node *e = nb_node_at(nb, i);
        if (!e->group && e->colour != NB_NO_COLOUR) {
            nb_tint t;
            nb_tint_of(e->colour, &t);
            ok = ok && buf_append(b, &c_rule) && buf_append_u64(b, i) && buf_append(b, &c_colour) &&
                 buf_append_rgb(b, t.bar) && buf_append(b, &c_end);
        }
        /* what still wants reading ahead was not begun (time, or the
         * service stopping) - or will not be, if nothing is left of what is
         * read ahead in a session */
        if (nb_ahead_wants(e)) {
            if (nb_ahead_room(nb)) left++;
            else late++;
        }
    }
    sess_work_done(s);
    gate_leave(s->anon);
    wopi_trace_free(&tr);
    r->status = 200;
    set_ctype(r, &ct_css);
    rq_hdr(r, &hn_cache, &hv_no_store);
    if (!ok || b->failed) r->oom = 1;
    /* a log line: its STR$ statuses are not checked (dsc.h) */
    if (read || late || left) {
        str$concat(line, &s->filename, &k_sep2, DSC_END);
        dsc_append_u64(line, read);
        str$append(line, &k_read);
        dsc_append_u64(line, late);
        str$append(line, &k_late);
        dsc_append_u64(line, left);
        str$append(line, &k_left);
        if (left && why) str$append(line, why);
        log_ref(r, LOG_INFO, &l_ahead, line);
    }
}

/*
* Function: section_doc
*
* Description: The number n of a section from the end of a session's address,
*              "/s<n>" and the ending ext - ".html" for the section's document
*              (onenote_document), ".css" for the colours its page asks for
*              (onenote_tints): 1 to 4 digits; -1 if the end is not of that
*              form.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       tail       dsc$descriptor *  const           IN
*       ext        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tail or ext
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (a section read when chosen)
*   2026-12-13  Bruli       Claude       The ending is the caller's: s<n>.css as well (onenote_tints)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static long section_doc(const struct dsc$descriptor *tail, const struct dsc$descriptor *ext)
{
    DSC_IN(tail);
    DSC_IN(ext);
    struct dsc$descriptor end;
    size_t n = tail->dsc$w_length, x = ext->dsc$w_length, i;
    long v = 0;
    /* "/s", the digits, the ending */
    if (n < 3u + x || n > 6u + x) return -1;
    if (ch_at(tail, 0) != '/' || ch_at(tail, 1) != 's') return -1;
    dsc_part(&end, tail, n - x, x);
    if (str$compare_eql(&end, ext) != 0) return -1;
    for (i = 2; i < n - x; i++) {
        char c = ch_at(tail, i);
        if (c < '0' || c > '9') return -1;
        v = v * 10 + (c - '0');
    }
    return v;
}

/*
* Function: convert
*
* Description: Fetches the document and converts it into the PDF the view shows
*              (a OneNote view is made by convert_onenote instead); called with
*              s->work held.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through convert_onenote, fetch, fonts_give, is_pdf,
*               lo_profile_write, log_ref and 8 more: changes dsc_nul, g_evsrc,
*               g_logdate, g_logfile and w_nul; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       OneNote views go to convert_onenote
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void convert(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(l_jobdir, "cannot create job directory");
    static const $DESCRIPTOR(l_magic, "content does not match the file extension");
    static const $DESCRIPTOR(l_profile, "cannot write LibreOffice profile");
    static const $DESCRIPTOR(l_timeout, "conversion timed out");
    static const $DESCRIPTOR(l_failed, "conversion failed");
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

    /* a OneNote view is made of its sections, by a path of its own */
    if (s->onenote) {
        convert_onenote(r, s);
        return;
    }
    s->state = S_FAILED;
    str$copy_dx(&s->error, T(r, UI_DOC_PREPARE));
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
    if (!fetch(r, s, in, rq_lang(r), &s->error)) {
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
            str$copy_dx(&s->error, T(r, UI_DOC_NOTPDF));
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
        str$copy_dx(&s->error, T(r, UI_DOC_MAGIC));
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
        str$copy_dx(&s->error, rc == CONV_TIMEOUT ? T(r, UI_DOC_TIMEOUT) : T(r, UI_DOC_FAILED));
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

/*
* Function: release_session
*
* Description: Called when the response has been sent: gives the reference of
*              the session arg back (sess_put) that kept it, and the file being
*              sent, alive.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        void *    -               IN/OUT
*
* Side effects: Through sess_put: changes w_nul; creates, moves or deletes
*               files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void release_session(void *arg)
{
    sess_put((session *) arg);
}

/*
* Function: disposition
*
* Description: Content-Disposition for "<name>.pdf": an ASCII fallback and the
*              exact UTF-8 name (RFC 6266 / RFC 8187); quotes, backslashes,
*              control and non-ASCII bytes never reach the quoted form
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static void disposition(rq *r, const session *s)
{
    BLK_IN(s, session);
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
        unsigned char c = (unsigned char) ch_at(fallback, i);
        if (c < 0x20 || c >= 0x7F || c == '"' || c == '\\' || c == '%') ch_put(fallback, i, '_');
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

/*
* Function: h_document
*
* Description: GET /oo/s/<id>/view.pdf (view.html, and s<n>.html for section
*              section, for OneNote): the document of the session id. A session
*              whose document is not prepared yet is prepared by this request,
*              or this request waits for the one that prepares it - with a
*              place at the gate, as a slow request. An expired session or a
*              failed preparation is a message page (the failure with the
*              reference of the request that failed). The PDF is sent with only
*              a frame-ancestors policy, and the session is kept until the file
*              has been sent; a OneNote view's section is put together by
*              onenote_document, under a policy that allows no script, loads
*              nothing and makes the page a sandbox. section is -1 but for
*              s<n>.html.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       id         dsc$descriptor *  const           IN
*       section    long              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id is not a
*               valid descriptor.
*               Through convert, gate_enter, gate_leave, onenote_document,
*               plat_file_size, sess_put and 2 more: changes dsc_nul, g_evsrc,
*               g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       OneNote: HTML under a no-script policy
*   2026-12-06  Bruli       Claude       OneNote: a section's document (s<n>.html)
*   2026-12-13  Bruli       Claude       The session's work taken in line (sess_work)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_document(rq *r, const struct dsc$descriptor *id, long section)
{
    DSC_IN(id);
    static const $DESCRIPTOR(ct_pdf, "application/pdf");
    static const $DESCRIPTOR(csp_head, "frame-ancestors 'self' ");
    static const $DESCRIPTOR(p_main, "<main><p>");
    static const $DESCRIPTOR(p_p_end, "</p>");
    static const $DESCRIPTOR(p_end, "</main>\n</body></html>\n");
    session *s = sess_get(id);
    struct dsc$descriptor *csp;
    if (!s) {
        page(r, 404, T(r, UI_DOC_ENDED_TITLE), T(r, UI_DOC_ENDED_TEXT));
        return;
    }
    /* s<n>.html: a section of a OneNote view's notebook, and nothing else */
    if (section >= 0 && !s->onenote) {
        page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        sess_put(s);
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
        sess_work(s);
        if (s->state == S_NEW) convert(r, s);
        sess_settle(s);
        sess_work_done(s);
        gate_leave(s->anon);
    }
    if (s->state != S_READY) {
        r->status = 200;           /* shown inside the frame, as content */
        html_headers_anc(r, ancestors_for(s));
        page_head(&r->out, rq_lang(r), &s->error, &cls_msg, 0);
        buf_append(&r->out, &p_main);
        buf_append_esc(&r->out, &s->error);
        buf_append(&r->out, &p_p_end);
        /* the reference of the request that failed, which may have been an
         * earlier one: its log line says why */
        page_ref(&r->out, rq_lang(r), &s->ref);
        buf_append(&r->out, &p_end);
        sess_put(s);
        return;
    }
    if (s->onenote) {
        /* a section of the notebook: its document is put together for this
         * request, the section read first if it has not been */
        onenote_document(r, s, section);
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
    csp = rq_dsc(r);
    disposition(r, s);
    /* only frame-ancestors: a default-src policy on the PDF response can
     * stop the browser's PDF viewer from working */
    if (!$VMS_STATUS_SUCCESS(str$concat(csp, &csp_head, ancestors_for(s), DSC_END))) r->oom = 1;
    rq_hdr(r, &hn_csp, csp);
    rq_hdr(r, &hn_cache, &hv_no_store);
    /* keep the session (and its file) until the platform has sent it */
    r->done = release_session;
    r->done_arg = s;
}

/*
* Function: h_tints
*
* Description: GET /oo/s/<id>/s<n>.css: the colours of the tabs of the OneNote
*              view id, asked for by the page of its section section
*              (onenote_tints). 404 if the session is none, is not a OneNote
*              view, or its notebook has not been learnt - the page that asks
*              is made only once it has.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       id         dsc$descriptor *  const           IN
*       section    long              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id is not a
*               valid descriptor.
*               Through onenote_tints, sess_put, sess_settled: changes dsc_nul,
*               g_evsrc, g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: sections read ahead for the colours of their tabs
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_tints(rq *r, const struct dsc$descriptor *id, long section)
{
    DSC_IN(id);
    session *s = sess_get(id);
    /* settled: the notebook is learnt, and s->state no longer changes
     * (sess_settled). The page that asks is made only then. */
    if (s && s->onenote && s->notebook && section >= 0 && sess_settled(s) && s->state == S_READY)
        onenote_tints(r, s, (unsigned) section);
    else
        page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
    sess_put(s);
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

/* Who is editing (from 1.0): as Office Online shows the others who have a
 * document open, each page shows who else edits it - a coloured circle
 * with their initials, their names in a list (web/editor.js, people).
 * An entry per editor's view: made when the view is (people_join), gone
 * when it closes (people_leave), seen at each poll of its page
 * (people_seen). At most as many as LibreOffice has views of a document
 * (lokworker.c, MAX_VIEWS): the 65th editor is refused before he gets
 * here. */
#define EDIT_PEOPLE_MAX 64
/* the colours of the page's palette (editor.css, .p0 to .p9): an editor
 * gets the first one nobody has, as Office Online gives each its own */
#define PEOPLE_COLOURS 10u
/* an editor whose page has not asked for three minutes is left out of
 * the list - a browser that was closed without a word, a computer that
 * went to sleep - and comes back with its next poll. Three minutes, not
 * seconds: a tab in the background is asked by its browser to wait up to
 * a minute between polls (Chrome's throttling of hidden pages), and is
 * still open for its user. */
#define PEOPLE_AWAY_MS (3u * 60u * 1000u)
/* a name is written out at most this long (json_text_append cuts it) */
#define PEOPLE_NAME_MAX 128u

typedef struct edit_person {
    blk_head blk;                    /* block id, length (dsc.h, "control blocks") */
    int        used;                 /* an editor's view right now           */
    unsigned   view;                 /* its LibreOfficeKit view              */
    unsigned   colour;               /* 0 .. PEOPLE_COLOURS - 1              */
    unsigned   seq;                  /* the order in which they came         */
    int        shown;                /* in the list the pages were last given */
    uint64_t   seen_ms;              /* plat_mono_ms of its page's last poll */
    struct dsc$descriptor name;      /* UserFriendlyName (session.h)         */
    struct dsc$descriptor user;      /* UserId: one person, two tabs         */
} edit_person;
#define edit_person_BID BLK$K_EDIT_PERSON

typedef struct editdoc {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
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
    int        lo;                   /* its LibreOffice: 0 LibreOfficeProgram-
                                        Dir, 1 WorkbookLibreOfficeProgramDir
                                        (doc_lo); counted in g_docs_lo      */
    unsigned   parts;                /* a presentation's slides             */
    struct dsc$descriptor lock;      /* shared host lock id                 */
    struct dsc$descriptor ext;       /* file extension (save format)        */
    struct dsc$descriptor jobdir;    /* <data>/jobs/<rand>                  */
    struct dsc$descriptor savefile;  /* <jobdir>/out.<ext>                  */
    edit_worker *worker;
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
    int        cmd_refused;          /* LibreOffice once said it did not
                                        carry out a command (WF_ACK 2): said
                                        in the log once per document        */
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
    int        releasing;            /* its host lock is being released
                                        right now (no lock held)           */
    unsigned   pics;                 /* a presentation's pictures put into
                                        the job directory so far: the next
                                        one's number (h_edit_picture)      */
    /* who has it open (people_join): edit_person elements from g_zone,
     * made with the first editor's entry; none for a reading view's
     * document - its readers edit nothing, and a presentation's share
     * one view. pgen changes whenever the list the pages are given does. */
    struct dsc$descriptor_a people;
    unsigned   people_seq;
    uint64_t   pgen;
    plat_mutex mtx;                  /* serialises worker access + fields   */
} editdoc;
#define editdoc_BID BLK$K_EDITDOC

static editdoc    g_docs_[MAX_DOCS];
static const $ARRAY(g_docs, g_docs_);    /* each slot in its place (arr_ref) */
static plat_mutex g_docs_mtx;
static int        g_docs_ready;

/*
* Function: docs_init
*
* Description: Creates the lock of the table of edited documents, once
*              (app_start calls it while the service is still single-threaded).
*
* Parameters:
*
*       None
*
* Side effects: Changes g_docs_mtx and g_docs_ready.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
/*
* Function: rpc_timeout_ms
*
* Description: How long a call into the editing worker may take, in
*              milliseconds, by kind: five minutes for a save, three times
*              EditTimeoutSeconds for loading a document, EditTimeoutSeconds
*              otherwise (default 60 s, at most 3600 s).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       int       -               IN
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
static unsigned rpc_timeout_ms(int kind)
{
    unsigned s = g_cfg->edit_timeout_s ? g_cfg->edit_timeout_s : 60;
    if (s > 3600) s = 3600;                       /* keeps the products in range */
    if (kind == RPC_SAVE) return 300u * 1000u;
    return (kind == RPC_LOAD ? 3u : 1u) * s * 1000u;
}

/*
* Function: worker_call
*
* Description: one request/response with a document's worker; doc->mtx is held
*              (or, at the first open, the document is not yet visible to
*              anyone else). body is emptied then filled with the reply payload
*              (no type byte). 0 on failure. When the worker fails - it exited
*              (a crash closes its pipe) or did not answer in time (a hang) -
*              it is killed here at once and the document marked dead, so every
*              later call fails immediately instead of waiting out the same
*              deadline again. The caller then calls doc_fail() after releasing
*              doc->mtx (lock order: g_docs_mtx before doc->mtx), which retires
*              the document.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          editdoc *           -               IN/OUT
*       zone       unsigned int        -               IN
*       type       unsigned char       -               IN
*       pl         dsc64$descriptor *  const           IN
*       rtype      unsigned char *     -               IN/OUT
*       body       buf *               -               OUT
*       kind       int                 -               IN
*       err        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pl or err
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*               Through log_detail, plat_edit_send, plat_edit_stop,
*               worker_says: changes g_evsrc, g_logdate, g_logfile and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; starts, ends or
*               controls processes and jobs; writes the Event Log.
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
static int worker_call(editdoc *d, unsigned int zone, unsigned char type, const struct dsc64$descriptor *pl,
                       unsigned char *rtype, buf *body, int kind, struct dsc$descriptor *err)
{
    BLK_IN(d, editdoc);
    DSC64_IN(pl);
    DSC_IN(err);
    buf_init(body, zone, EDIT_MAX);
    if (!d->worker || d->dead) return 0;
    if (plat_edit_send(d->worker, type, pl, err) &&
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

/* A frame's payload goes to the worker as a 64-bit descriptor - what a buf
 * holds (&pl.d). k_no_payload is the one for the frames that have none: an
 * empty string, instead of a null pointer the callee would have to test. */
static const $DESCRIPTOR64(k_no_payload, "");

/*
* Function: worker_rpc
*
* Description: A call into the editing worker of d for the request r
*              (worker_call): frame type and payload pl out, the answer's type
*              and body back; a failure's text goes into the request's spare
*              string.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          rq *                -               IN/OUT
*       d          editdoc *           -               IN/OUT
*       type       unsigned char       -               IN
*       pl         dsc64$descriptor *  const           IN
*       rtype      unsigned char *     -               IN/OUT
*       body       buf *               -               OUT
*       kind       int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pl is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*               Through worker_call: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; writes the Event Log.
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
static int worker_rpc(rq *r, editdoc *d, unsigned char type, const struct dsc64$descriptor *pl, unsigned char *rtype,
                      buf *body, int kind)
{
    BLK_IN(d, editdoc);
    DSC64_IN(pl);
    return worker_call(d, r->zone, type, pl, rtype, body, kind, rq_dsc(r));
}

/*
* Function: doc_new_view
*
* Description: a new LibreOfficeKit view in the document; returns the view id
*              or -1
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*               Through worker_rpc: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; writes the Event Log.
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
static long doc_new_view(rq *r, editdoc *d)
{
    BLK_IN(d, editdoc);
    /* a reading view's view underlines no misspelt word (WF_VIEW_READ) */
    static const unsigned char read_flag[1] = { WF_VIEW_READ };
    static const $DESCRIPTOR64_A(k_read_flag, read_flag);
    unsigned char rt = 0;
    buf body;
    wfrd rd;
    if (!worker_rpc(r, d, WF_VIEW, d->reading ? &k_read_flag : &k_no_payload, &rt, &body, RPC_INTERACTIVE) ||
        rt != WF_VIEWID)
        return -1;
    wf_read_init(&rd, &body.d);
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
/* the key as it is passed around: a descriptor of the block above, so that
 * reading, creating, writing and using it all take the same 32 bytes and
 * none of them a size typed at the call */
static struct dsc$descriptor g_lock_key_d = { sizeof g_lock_key, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) g_lock_key };
static int           g_lock_key_ok;

/*
* Function: lock_key_load
*
* Description: at start, single-threaded: the key from the data directory, or a
*              new one
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes g_lock_key_ok.
*               Through plat_file_size, plat_log, plat_read_head,
*               plat_write_text: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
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
static void lock_key_load(const config *c)
{
    BLK_IN(c, config);
    static const $DESCRIPTOR(k_name, "lock.key");
    static const $DESCRIPTOR(m_new, "lock.key could not be written: lock ids will not survive a restart of this "
                                    "server (documents open at a restart stay locked on their host for up to 30 "
                                    "minutes)");
    static const $DESCRIPTOR(m_none, "no random numbers for the lock key: editing is not possible");
    $DESCRIPTOR_D(path);
    g_lock_key_ok = 0;
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, &c->data_dir, &k_path_sep, &k_name, DSC_END))) return;
    if (plat_file_size(&path) == (int64_t) sizeof g_lock_key && plat_read_head(&path, &g_lock_key_d)) {
        g_lock_key_ok = 1;
    } else if (plat_random(&g_lock_key_d)) {
        /* a missing file, or one of another size - not a key this server
         * wrote. Without the file the key lives as long as this process. */
        g_lock_key_ok = 1;
        if (!plat_write_text(&path, &g_lock_key_d)) plat_log(LOG_WARN, &m_new);
    } else {
        plat_log(LOG_ERROR, &m_none);
    }
    str$free1_dx(&path);
}

/*
* Function: lock_id
*
* Description: The id of this server's lock on a document: "oos-" and the HMAC
*              of the document's address under this server's key - for the
*              reasons in the table above: the same after a restart, another
*              server's is different, and nobody without the key can compute
*              it. 0 if there is no key or the system's cryptography refuses;
*              the caller then takes no lock.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       wopisrc    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or
*               wopisrc are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int lock_id(struct dsc$descriptor *out, const struct dsc$descriptor *wopisrc)
{
    DSC_IN(out);
    DSC_IN(wopisrc);
    static const $DESCRIPTOR(k_head, "oos-");
    unsigned char mac[32];
    struct dsc$descriptor mac_d;
    if (!g_lock_key_ok || !plat_hmac_sha256(&g_lock_key_d, wopisrc, mac)) return 0;
    dsc_view(&mac_d, mac, sizeof mac);
    return $VMS_STATUS_SUCCESS(str$copy_dx(out, &k_head)) && $VMS_STATUS_SUCCESS(b64_append(out, &mac_d, 1));
}

/* ---- a OneNote view's edit saved (POST onesave) --------------------------- */

/* the most runs one request saves (web/onenote.js sends at most 32 at a
 * time) and the random bytes a save is handed (lokworker.c, run_onesave:
 * 4096, a GUID takes 16) */
#define ONESAVE_MAX_EDITS 32u
#define ONESAVE_RND       4096u

/*
* Function: onesave_field
*
* Description: Form field name<i> of the body form (name a short ASCII prefix,
*              i its number) into v, decoded. 1 if it is there, once, and
*              decodes; else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       form       dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*       i          unsigned          -               IN
*       v          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if form, name
*               or v are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_field(const struct dsc$descriptor *form, const struct dsc$descriptor *name, unsigned i,
                         struct dsc$descriptor *v)
{
    DSC_IN(form);
    DSC_IN(name);
    DSC_IN(v);
    $DESCRIPTOR_D(full);
    int rc;
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&full, name)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&full, i))) {
        str$free1_dx(&full);
        return 0;
    }
    rc = param_get(form, &full, 1, v);
    str$free1_dx(&full);
    return rc == 1;
}

/*
* Function: onesave_text_ok
*
* Description: 1 if t can be a run's text in the edits file the worker reads
*              (lokworker.c, run_onesave): valid UTF-8, and no line feed,
*              carriage return or NUL - the file has a line a text, a run is
*              one paragraph ([MS-ONE] 2.2.23: no line feed in it), and the
*              view never shows a NUL.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       t          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_text_ok(const struct dsc$descriptor *t)
{
    DSC_IN(t);
    unsigned short i;
    if (!utf8_valid_dx(t)) return 0;
    for (i = 0; i < t->dsc$w_length; i++) {
        char c = ch_at(t, i);
        if (c == '\n' || c == '\r' || c == 0) return 0;
    }
    return 1;
}

/*
* Function: onesave_key_ok
*
* Description: 1 if k is a run's identity as the view writes it (onehtml.c,
*              key_attr): 32 lower-case hexadecimal digits, a point, 1 to 10
*              decimal digits.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if k is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_key_ok(const struct dsc$descriptor *k)
{
    DSC_IN(k);
    unsigned short i, n = k->dsc$w_length;
    if (n < 34u || n > 43u || ch_at(k, 32) != '.') return 0;
    for (i = 0; i < n; i++) {
        char c = ch_at(k, i);
        if (i == 32u) continue;
        if (i < 32u ? !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) : !(c >= '0' && c <= '9')) return 0;
    }
    return 1;
}

/* the answers to the editing page (web/onenote.js): {"ok":true}, or why not */
static const $DESCRIPTOR(j_one_ok, "{\"ok\":true}");
static const $DESCRIPTOR(j_one_conflict, "{\"ok\":false,\"why\":\"conflict\"}");
static const $DESCRIPTOR(j_one_refused, "{\"ok\":false,\"why\":\"refused\"}");
static const $DESCRIPTOR(j_one_locked, "{\"ok\":false,\"why\":\"locked\"}");
static const $DESCRIPTOR(j_one_denied, "{\"ok\":false,\"why\":\"denied\"}");
static const $DESCRIPTOR(j_one_failed, "{\"ok\":false,\"why\":\"failed\"}");
/* ... a request the page does not make as it makes them, and one for a
 * session this server does not have (or that does not edit): JSON as well,
 * so that the page can tell this server's refusal from an answer that is
 * not this server's at all - a proxy's or a firewall's page - and say
 * which (web/onenote.js, why) */
static const $DESCRIPTOR(j_one_bad, "{\"ok\":false,\"why\":\"bad\"}");
static const $DESCRIPTOR(j_one_session, "{\"ok\":false,\"why\":\"session\"}");
/* why a request of the editing page is refused before anything is asked
 * of the host (one_refuse) */
static const $DESCRIPTOR(r_one_form, "it is not of the form the editing page sends");
static const $DESCRIPTOR(r_one_section, "the notebook has no such section");
static const $DESCRIPTOR(r_one_view, "the notebook's view does not edit, or has not read the notebook yet");

/*
* Function: one_refuse
*
* Description: A request of the editing page (onesave, onechange, oneup,
*              onenew, onepage) refused before anything was asked of the host:
*              logged as a warning (what it was and why, with the request's
*              reference) and answered 400 with {"ok":false,"why":"bad"}, which
*              the page says as this server's refusal. Before 1.0 such a
*              request had a message page and left no trace in the log: a
*              change that never arrived as the page sent it could not be told
*              from one that never arrived at all.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       what       dsc$descriptor *  const           IN
*       why        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what or why
*               are not a valid descriptor.
*               Through log_ref: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (refusals of the editing page logged)
*
* Copyright: (C) Bruli, 2026
*
*/
static void one_refuse(rq *r, const struct dsc$descriptor *what, const struct dsc$descriptor *why)
{
    DSC_IN(what);
    DSC_IN(why);
    static const $DESCRIPTOR(l_refused, "OneNote: request refused");
    static const $DESCRIPTOR(k_sep2, ": ");
    struct dsc$descriptor *detail = rq_dsc(r);
    /* a log line: its STR$ status is not checked (see dsc.h) */
    str$concat(detail, what, &k_sep2, why, DSC_END);
    log_ref(r, LOG_WARN, &l_refused, detail);
    plain(r, 400, &ct_json, &j_one_bad);
}
/* the log lines of a save */
static const $DESCRIPTOR(l_one_unsaved, "OneNote: section not saved");
static const $DESCRIPTOR(l_one_saved, "OneNote: section saved");
/* how often a save through cobalt is tried while the section keeps changing
 * under it (each try reads it again and redoes the edits on what it is) */
#define ONESAVE_COBALT_TRIES 3u

/*
* Function: onesave_edits_file
*
* Description: The edits file of one try of a save (lokworker.c, run_onesave):
*              its head, ONESAVE_RND fresh random bytes in hexadecimal, then
*              the runs as h_onenote_save checked them - written to epath.
*              Fresh for every try: a try's new parts are named from these
*              bytes, and a try the host refused may have left its data
*              elements there, so a second try under the same names could meet
*              them. The random bytes are wiped from memory once written. 1, or
*              0 (no random bytes, no memory, or the file not written).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       epath      dsc$descriptor *  const           IN
*       runs       buf *             const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if epath is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if runs is not
*               a valid buf.
*               Through plat_write_file: writes files, pipes or devices; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of h_onenote_save, fresh bytes for every try
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_edits_file(unsigned int zone, const struct dsc$descriptor *epath, const buf *runs)
{
    DSC_IN(epath);
    BLK_IN(runs, buf);
    static const $DESCRIPTOR(k_head, "onesave 1\n");
    static const $DESCRIPTOR(k_nl, "\n");
    unsigned char rnd[ONESAVE_RND];
    struct dsc$descriptor rnd_d;
    $DESCRIPTOR_D(hex);
    buf edits;
    int ok;
    dsc_view(&rnd_d, rnd, sizeof rnd);
    buf_init(&edits, zone, (size_t) 64u * MB + 2u * ONESAVE_RND + 16u);
    ok = plat_random(&rnd_d) && $VMS_STATUS_SUCCESS(dsc_append_hex(&hex, &rnd_d)) && buf_append(&edits, &k_head) &&
         buf_append(&edits, &hex) && buf_append(&edits, &k_nl) && buf_append64(&edits, &runs->d) &&
         plat_write_file(epath, &edits.d);
    dsc_wipe(&hex);
    str$free1_dx(&hex);
    mem_fill(rnd, 0, sizeof rnd);
    buf_free(&edits);
    return ok;
}

/*
* Function: onesave_run
*
* Description: One run of the worker's save (lokworker.c, run_onesave) over the
*              section in (as fetched) with the runs: a fresh edits file, the
*              worker, its word. NULL if it saved - out then holds the saved
*              section, or for a section fetched through cobalt the Put Changes
*              request - else the answer for the page, logged: conflict (a run
*              changed elsewhere, or is gone), refused (the writer cannot save
*              that text there), failed (the worker did not say "saved").
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       epath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       runs       buf *             const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, prof,
*               in, out, epath or rpath are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if runs is not
*               a valid buf.
*               Through log_ref, onesave_edits_file, plat_file_size,
*               plat_read_file, plat_remove_tree, plat_run_worker and 1 more:
*               changes dsc_nul, g_evsrc, g_logdate, g_logfile and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; starts, ends or
*               controls processes and jobs; changes security settings of
*               objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of h_onenote_save, for both ways of saving
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onesave_run(rq *r, const struct dsc$descriptor *name,
                                                const struct dsc$descriptor *prof, const struct dsc$descriptor *in,
                                                const struct dsc$descriptor *out, const struct dsc$descriptor *epath,
                                                const struct dsc$descriptor *rpath, const buf *runs)
{
    DSC_IN(name);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(epath);
    DSC_IN(rpath);
    BLK_IN(runs, buf);
    static const $DESCRIPTOR(r_conflict, "a run changed elsewhere since the page was shown, or is not on its "
                                         "page any more: nothing saved");
    static const $DESCRIPTOR(r_refused, "the section writer cannot save this text in that run yet: nothing "
                                        "saved");
    static const $DESCRIPTOR(r_worker, "the worker did not save the section");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(w_saved, "saved");
    static const $DESCRIPTOR(w_conflict, "conflict");
    static const $DESCRIPTOR(w_refused, "refused");
    struct dsc$descriptor *err = rq_dsc(r), *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = &j_one_failed;
    struct dsc64$descriptor word;
    buf result;
    int rc;

    buf_init(&result, r->zone, 64);
    plat_remove_tree(rpath);
    plat_remove_tree(out);
    if (!onesave_edits_file(r->zone, epath, runs)) {
        str$concat(detail, name, &k_sep2, &r_worker, DSC_END);
        log_ref(r, LOG_ERROR, &l_one_unsaved, detail);
    } else {
        rc = plat_run_worker(g_cfg, prof, in, out, err);
        if (rc != CONV_OK || !plat_read_file(rpath, &result, 64)) {
            str$concat(detail, name, &k_sep2, err->dsc$w_length ? err : &r_worker, DSC_END);
            worker_says(prof, detail);
            log_ref(r, LOG_WARN, &l_one_unsaved, detail);
        } else {
            dsc64_of(&word, &w_saved);
            if (dsc64_eq(&result.d, &word) && plat_file_size(out) > 0) {
                answer = (const struct dsc$descriptor *) 0;
            } else {
                dsc64_of(&word, &w_conflict);
                if (dsc64_eq(&result.d, &word)) {
                    str$concat(detail, name, &k_sep2, &r_conflict, DSC_END);
                    log_ref(r, LOG_INFO, &l_one_unsaved, detail);
                    answer = &j_one_conflict;
                } else {
                    dsc64_of(&word, &w_refused);
                    if (dsc64_eq(&result.d, &word)) {
                        str$concat(detail, name, &k_sep2, &r_refused, DSC_END);
                        log_ref(r, LOG_INFO, &l_one_unsaved, detail);
                        answer = &j_one_refused;
                    } else {
                        str$concat(detail, name, &k_sep2, &r_worker, DSC_END);
                        log_ref(r, LOG_WARN, &l_one_unsaved, detail);
                    }
                }
            }
        }
    }
    buf_free(&result);
    /* the edits file holds the save's random bytes: not left behind */
    plat_remove_tree(epath);
    return answer;
}

/*
* Function: onesave_done
*
* Description: After a save the host took: the section is read again from the
*              host the next time it is shown (its state NB_NEW again, its
*              rendered pages removed), so the view never shows a copy older
*              than the host's; and the log says so - the section, how many
*              runs, how many bytes went to the host, and which way (the whole
*              section by PutFile, or a Put Changes through cobalt).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       k          unsigned   -               IN
*       n          uint64_t   -               IN
*       bytes      int64_t    -               IN
*       cobalt     int        -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_ref, plat_remove_tree: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: taken out of h_onenote_save, says which way it saved
*   2026-12-13  Bruli       Claude       The section, to be read again, is not read ahead (late)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void onesave_done(rq *r, session *s, unsigned k, uint64_t n, int64_t bytes, int cobalt)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_changes, " run(s), ");
    static const $DESCRIPTOR(k_put, " bytes by PutFile");
    static const $DESCRIPTOR(k_cobalt, " bytes by a Put Changes through cobalt");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_html, ".html");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *html = rq_dsc(r), *detail = rq_dsc(r);
    nb_node_at(nb, k)->state = NB_NEW;
    /* read again when it is next shown, and not ahead: its colour is known
     * - or known to be none, which reading it ahead again would not change */
    nb_node_at(nb, k)->late = 1;
    if ($VMS_STATUS_SUCCESS(str$concat(html, &s->jobdir, &k_path_sep, &k_out, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_append_u64(html, k)) && $VMS_STATUS_SUCCESS(str$append(html, &k_dot_html)))
        plat_remove_tree(html);
    str$copy_dx(detail, &nb_node_at(nb, k)->name);
    str$append(detail, &k_sep2);
    dsc_append_u64(detail, n);
    str$append(detail, &k_changes);
    dsc_append_u64(detail, bytes > 0 ? (uint64_t) bytes : 0u);
    str$append(detail, cobalt ? &k_cobalt : &k_put);
    log_ref(r, LOG_INFO, &l_one_saved, detail);
}

/*
* Function: onesave_locked
*
* Description: A save as a host without cobalt takes it: the whole section,
*              under a WOPI lock. In this order, so that nothing anybody else
*              saves is lost: the section is locked (a lock of this server's,
*              as an editor's - lock_id); then fetched as it is now; the worker
*              checks and makes the changes and writes the section
*              (onesave_run); the result is put (PutFile) under the lock, and
*              the lock given back. A section somebody else has locked is not
*              saved. Returns the answer for the page.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       epath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       runs       buf *             const           IN
*       n          uint64_t          -               IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               in, out, epath or rpath are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t, runs is not a valid
*               buf or tr is not a valid wopi_trace.
*               Through log_ref, log_wopi, onesave_done, onesave_run,
*               plat_file_size, wopi_get_file and 3 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits), in h_onenote_save
*   2026-12-12  Bruli       Claude       Taken out of h_onenote_save: the way of a host without cobalt
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onesave_locked(rq *r, session *s, unsigned k, const url_t *csrc,
                                                   const struct dsc$descriptor *tok,
                                                   const struct dsc$descriptor *prof,
                                                   const struct dsc$descriptor *in,
                                                   const struct dsc$descriptor *out,
                                                   const struct dsc$descriptor *epath,
                                                   const struct dsc$descriptor *rpath, const buf *runs, uint64_t n,
                                                   wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(epath);
    DSC_IN(rpath);
    BLK_IN(runs, buf);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_lock, "WOPI lock");
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_put, "PutFile failed");
    static const $DESCRIPTOR(l_unlock, "WOPI unlock failed");
    static const $DESCRIPTOR(r_locked, "the section is locked by another program; its lock: ");
    static const $DESCRIPTOR(r_lockid, "no lock id (EnableEditing is off?)");
    static const $DESCRIPTOR(r_nolock, "(the host named none)");
    static const $DESCRIPTOR(k_sep2, ": ");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *err = rq_dsc(r), *lock = rq_dsc(r), *cur = rq_dsc(r), *wsrc = rq_dsc(r);
    struct dsc$descriptor *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = &j_one_failed;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int st = 0, ust = 0;

    /* the lock: this server's id for this section (lock_id: the same from
     * every server of a farm) */
    if (!$VMS_STATUS_SUCCESS(str$concat(wsrc, &csrc->origin, &csrc->path, DSC_END)) || !lock_id(lock, wsrc)) {
        log_ref(r, LOG_ERROR, &l_one_unsaved, &r_lockid);
        return answer;
    }
    if (!wopi_lock(g_cfg, csrc, tok, lock, r->zone, tr, &st, cur, err)) {
        log_wopi(LOG_WARN, &l_lock, err, st, csrc, tr);
        return answer;
    }
    if (st == 409 && str$compare_eql(cur, lock) != 0) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_locked, cur->dsc$w_length ? cur : &r_nolock, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unsaved, detail);
        return &j_one_locked;
    }
    if (st != 200 && st != 409) {
        log_wopi(LOG_WARN, &l_lock, err, st, csrc, tr);
        return st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
    }
    /* ours: taken now, or one of ours left before. The section as it is now,
     * under the lock; the worker's save; the result put under the lock */
    if (!wopi_get_file(g_cfg, csrc, tok, max, in, r->zone, tr, &st, err)) {
        log_wopi(LOG_WARN, &l_getfile, err, st, csrc, tr);
    } else {
        answer = onesave_run(r, &nb_node_at(nb, k)->name, prof, in, out, epath, rpath, runs);
        if (!answer) {
            if (!wopi_put_file(g_cfg, csrc, tok, lock, out, (uint64_t) plat_file_size(out), r->zone, tr, &st, cur,
                               err) || st != 200) {
                log_wopi(LOG_WARN, &l_put, err, st, csrc, tr);
                answer = st == 409 ? &j_one_locked : st == 401 || st == 403 || st == 404 ? &j_one_denied
                                                                                        : &j_one_failed;
            } else {
                answer = &j_one_ok;
                onesave_done(r, s, k, n, plat_file_size(out), 0);
            }
        }
    }
    if (!wopi_unlock(g_cfg, csrc, tok, lock, r->zone, tr, &ust, cur, err) || ust != 200)
        log_wopi(LOG_WARN, &l_unlock, err, ust, csrc, tr);
    return answer;
}

/*
* Function: onenote_put
*
* Description: The second half of a try of a change through cobalt - a save
*              (onesave_cobalt), a new page (onepage_cobalt): the Put Changes
*              request the worker wrote (out) sent - written as it is sent to
*              pq (wopi_cobalt) - and the host's answer, saved to ans, read by
*              the worker (lokworker.c, run_oneput), which says into rpath what
*              the host made of it. "applied": j_one_ok, and the request's size
*              in *sent - the caller logs what it changed. "coherency": the
*              section changed after it was read; NULL, to try again, with the
*              line l_again, unless this was the last of ONESAVE_COBALT_TRIES
*              tries (conflict, the reason r_changing). Any other word, an
*              answer not read, a request not sent or a status other than 200:
*              a failure (denied for 401, 403, 404), logged under l_not.
*              Returns the answer for the page, or NULL to read the section
*              again and redo the change.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       r           rq *              -               IN/OUT
*       s           session *         -               IN/OUT
*       k           unsigned          -               IN
*       csrc        url_t *           const           IN
*       tok         dsc$descriptor *  const           IN
*       prof        dsc$descriptor *  const           IN
*       out         dsc$descriptor *  const           IN
*       pq          dsc$descriptor *  const           IN
*       ans         dsc$descriptor *  const           IN
*       none        dsc$descriptor *  const           IN
*       rpath       dsc$descriptor *  const           IN
*       tries       unsigned          -               IN
*       l_not       dsc$descriptor *  const           IN
*       l_again     dsc$descriptor *  const           IN
*       r_changing  dsc$descriptor *  const           IN
*       tr          wopi_trace *      -               IN/OUT
*       sent        int64_t *         -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               out, pq, ans, none, rpath, l_not, l_again or r_changing are not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, plat_read_file, plat_remove_tree,
*               plat_run_worker, wopi_cobalt and 2 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: out of onesave_cobalt, the request sent in MS-FSSHTTP's XML
*   2026-12-13  Bruli       Claude       The log line of an unread answer names its Content-Type and Content-Encoding
*   2026-12-13  Bruli       Claude       Shared by a save and a new page; texts and the step after success the caller's
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onenote_put(rq *r, session *s, unsigned k, const url_t *csrc,
                                                const struct dsc$descriptor *tok, const struct dsc$descriptor *prof,
                                                const struct dsc$descriptor *out, const struct dsc$descriptor *pq,
                                                const struct dsc$descriptor *ans, const struct dsc$descriptor *none,
                                                const struct dsc$descriptor *rpath, unsigned tries,
                                                const struct dsc$descriptor *l_not, const struct dsc$descriptor *l_again,
                                                const struct dsc$descriptor *r_changing, wopi_trace *tr,
                                                int64_t *sent)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(out);
    DSC_IN(pq);
    DSC_IN(ans);
    DSC_IN(none);
    DSC_IN(rpath);
    DSC_IN(l_not);
    DSC_IN(l_again);
    DSC_IN(r_changing);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_put, "cobalt request failed (Put Changes)");
    static const $DESCRIPTOR(r_write, "the Put Changes request the worker wrote could not be read");
    static const $DESCRIPTOR(r_answer, "the host's answer to the change was not read");
    static const $DESCRIPTOR(r_rejected, "the host did not take the change");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(w_applied, "applied");
    static const $DESCRIPTOR(w_coherency, "coherency");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *err = rq_dsc(r), *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    struct dsc64$descriptor word;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    buf req, result;
    int st = 0, rc;

    buf_init(&req, r->zone, (size_t) max);
    buf_init(&result, r->zone, 64);
    if (!plat_read_file(out, &req, max)) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_write, DSC_END);
        log_ref(r, LOG_ERROR, l_not, detail);
        answer = &j_one_failed;
    } else if (!wopi_cobalt(g_cfg, csrc, tok, &req.d, (const struct dsc$descriptor *) 0, pq, max, ans, r->zone, tr,
                            &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_put, err, st, csrc, tr);
        answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
    } else {
        /* what the host made of it, read by the worker */
        plat_remove_tree(rpath);
        rc = plat_run_worker(g_cfg, prof, ans, none, err);
        if (rc != CONV_OK || !plat_read_file(rpath, &result, 64)) {
            str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_answer, DSC_END);
            wopi_answer_append(detail, tr);
            worker_says(prof, detail);
            log_ref(r, LOG_WARN, l_not, detail);
            answer = &j_one_failed;
        } else {
            dsc64_of(&word, &w_applied);
            if (dsc64_eq(&result.d, &word)) {
                answer = &j_one_ok;
                *sent = (int64_t) req.d.dsc64$q_length;
            } else {
                dsc64_of(&word, &w_coherency);
                if (!dsc64_eq(&result.d, &word)) {
                    str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_rejected, DSC_END);
                    worker_says(prof, detail);
                    log_ref(r, LOG_WARN, l_not, detail);
                    answer = &j_one_failed;
                } else if (tries < ONESAVE_COBALT_TRIES) {
                    log_ref(r, LOG_INFO, l_again, &nb_node_at(nb, k)->name);
                } else {
                    str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, r_changing, DSC_END);
                    log_ref(r, LOG_WARN, l_not, detail);
                    answer = &j_one_conflict;
                }
            }
        }
        /* a try's notes go, so that the next try's are its own */
        worker_forget(prof);
    }
    buf_free(&result);
    buf_free(&req);
    return answer;
}

/*
* Function: onesave_cobalt
*
* Description: A save as OneNote Online makes it, for a host with cobalt
*              (CheckFileInfo: SupportsCobalt). One try: the section read
*              through cobalt as the view reads it (a Query Changes of the
*              whole storage, wopi_cobalt_query); the worker checks and makes
*              the changes, and writes the Put Changes request that hands the
*              host only the new parts, naming as the expected storage index
*              the one just read (onesave_run; onepkg.h, one_pkg_put_changes);
*              the request sent; the host's answer read by the worker
*              (lokworker.c, run_oneput). "applied": saved. "coherency": the
*              section changed between the read and the change - a OneNote user
*              syncing it, another server's save - and the host did not apply
*              the change; the next try reads it again and redoes the edits on
*              what it now is, which keeps both changes, or answers conflict
*              when the other change touched a run this one changes. At most
*              ONESAVE_COBALT_TRIES tries; a section that keeps changing is
*              answered conflict. No WOPI lock: the expected storage index is
*              what keeps another change from being lost (ExecuteCellStorage-
*              Request carries no lock). Returns the answer for the page.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       epath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       runs       buf *             const           IN
*       n          uint64_t          -               IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               in, out, epath or rpath are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t, runs is not a valid
*               buf or tr is not a valid wopi_trace.
*               Through log_wopi, onenote_put, onesave_done, onesave_run,
*               plat_remove_tree, wopi_cobalt: changes dsc_nul, g_evsrc,
*               g_logdate, g_logfile and w_nul; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*   2026-12-12  Bruli       Claude       Both requests sent in MS-FSSHTTP's XML (wopi_cobalt)
*   2026-12-13  Bruli       Claude       Its Put Changes sent by onenote_put; once saved, onesave_done here
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onesave_cobalt(rq *r, session *s, unsigned k, const url_t *csrc,
                                                   const struct dsc$descriptor *tok,
                                                   const struct dsc$descriptor *prof,
                                                   const struct dsc$descriptor *in,
                                                   const struct dsc$descriptor *out,
                                                   const struct dsc$descriptor *epath,
                                                   const struct dsc$descriptor *rpath, const buf *runs, uint64_t n,
                                                   wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(epath);
    DSC_IN(rpath);
    BLK_IN(runs, buf);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_read, "cobalt request failed (reading the section to save)");
    static const $DESCRIPTOR(l_again, "OneNote: the section changed while it was saved, read again");
    static const $DESCRIPTOR(r_changing, "it kept changing while it was saved (coherency failure at every try)");
    static const $DESCRIPTOR(k_query, "query");
    static const $DESCRIPTOR(k_put, "put");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    static const $DESCRIPTOR(k_dot_cobalt, ".cobalt");
    static const $DESCRIPTOR(k_dot_none, ".none");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *ans = rq_dsc(r), *none = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *pq = rq_dsc(r);
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    struct dsc64$descriptor body;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int64_t sent = 0;
    unsigned tries = 0;
    int st = 0;

    /* the job directory's names: query<k>.xml and put<k>.xml (the two
     * requests as they are sent; wopi_cobalt writes them), the answer to
     * the change put<k>.cobalt (the worker reads a ".cobalt" as one), and
     * put<k>.none, the worker's output there, which is not written */
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, k)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ans, &s->jobdir, &k_path_sep, &k_put, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(ans, k)) || !$VMS_STATUS_SUCCESS(str$concat(none, ans, &k_dot_none, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(pq, ans, &k_dot_xml, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$append(ans, &k_dot_cobalt))) {
        r->oom = 1;
        return &j_one_failed;
    }
    wopi_cobalt_query(&body);
    while (!answer) {
        tries++;
        plat_remove_tree(in);
        plat_remove_tree(ans);
        /* the section as the host has it now */
        if (!wopi_cobalt(g_cfg, csrc, tok, &body, (const struct dsc$descriptor *) 0, q, max, in, r->zone, tr, &st,
                         err) || st != 200) {
            log_wopi(LOG_WARN, &l_read, err, st, csrc, tr);
            answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        } else {
            /* the edits made on it: the Put Changes request, in out */
            answer = onesave_run(r, &nb_node_at(nb, k)->name, prof, in, out, epath, rpath, runs);
            if (!answer)
                answer = onenote_put(r, s, k, csrc, tok, prof, out, pq, ans, none, rpath, tries, &l_one_unsaved,
                                     &l_again, &r_changing, tr, &sent);
            /* saved: logged, and the section read again when next shown */
            if (answer == &j_one_ok) onesave_done(r, s, k, n, sent, 1);
        }
    }
    plat_remove_tree(q);
    plat_remove_tree(pq);
    plat_remove_tree(ans);
    plat_remove_tree(none);
    return answer;
}

/* ---- a new section (POST onenew) -----------------------------------------
 *
 * A notebook's view that edits adds a section as OneNote Online does: a new
 * file in the notebook's folder, made through cobalt - MS-WOPI's
 * ExecuteCellStorageRelativeRequest, a POST to the folder with
 * X-WOPI-Override: COBALT and the file's name as X-WOPI-RelativeTarget ("a
 * child of a folder"). The body is the Put Changes that makes a new, empty
 * section (onepkg.h, one_pkg_new_section), written by the worker from what
 * the service gives it (lokworker.c, run_onenew: random bytes, the time,
 * the colour, the name) and wrapped in MS-FSSHTTP's XML (wopi_cobalt). The
 * host's answer is read by the worker as a save's is (run_oneput):
 * "applied" - the file is made; "coherency" - a file of that name exists
 * already, and the request, which may make the file only where nothing is
 * yet, changed nothing; anything else a refusal, logged with its code. The
 * folder is then listed again for the new file's address, and the section
 * becomes one of the notebook's (nb_add), shown when the page asks for it.
 *
 * The page answers: {"ok":true,"section":<its number>}, or why not -
 * "name" (a name a document library does not take, below), "exists",
 * "denied" (401, 403, 404), "unsupported" (501: a host without cobalt),
 * "failed". */
static const $DESCRIPTOR(j_one_exists, "{\"ok\":false,\"why\":\"exists\"}");
static const $DESCRIPTOR(j_one_badname, "{\"ok\":false,\"why\":\"name\"}");
static const $DESCRIPTOR(j_one_unsupported, "{\"ok\":false,\"why\":\"unsupported\"}");
static const $DESCRIPTOR(l_one_created, "OneNote: section created");
static const $DESCRIPTOR(l_one_uncreated, "OneNote: section not created");
static const $DESCRIPTOR(l_one_unread, "OneNote: new section");
#define ONENEW_RND       256u   /* random bytes for the request: four GUIDs
                                 * take 64; the rest is room               */
#define ONENEW_NAME_MAX  120u   /* a section's name, at most, in bytes of
                                 * UTF-8 (before ".one")                    */
/* The colour of a new section (NotebookColor, a COLORREF 0x00BBGGRR): the
 * next of these, by the number of sections the notebook has. The first two
 * are the colours of the two sections from SharePoint this was written
 * against; the others are light colours of the same kind. */
static const uint32_t k_onenew_colours_[] = {
    0x00E4A88Au, 0x0069D8FFu, 0x006EBA91u, 0x008E96F5u, 0x00DE9EB4u, 0x006FB5FFu
};
static const $ARRAY(k_onenew_colours, k_onenew_colours_);   /* each by its place */

/*
* Function: onenew_name_ok
*
* Description: 1 if v is a name a section can be given: 1 to ONENEW_NAME_MAX
*              bytes of well-formed UTF-8, without a control character, without
*              any of " * : < > ? / \ | # % (characters a document library does
*              not take in a file's name, or takes only in some versions), not
*              beginning or ending with a blank or a point, and not beginning
*              with a tilde (SharePoint's own files). The name becomes a file's
*              name with ".one" after it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onenew_name_ok(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    static const $DESCRIPTOR(k_bad, "\"*:<>?/\\|#%");
    unsigned short i, j, n = v->dsc$w_length;
    int ok = n > 0 && n <= ONENEW_NAME_MAX && utf8_valid_dx(v);
    for (i = 0; ok && i < n; i++) {
        unsigned char c = (unsigned char) ch_at(v, i);
        if (c < 0x20u || c == 0x7Fu) ok = 0;
        for (j = 0; ok && j < k_bad.dsc$w_length; j++)
            if (c == (unsigned char) ch_at(&k_bad, j)) ok = 0;
    }
    if (ok) {
        char first = ch_at(v, 0), last = ch_at(v, n - 1);
        ok = first != ' ' && first != '.' && first != '~' && last != ' ' && last != '.';
    }
    return ok;
}

/*
* Function: onenew_params_file
*
* Description: The parameters of the worker's new section (lokworker.c,
*              run_onenew), written to path: "onenew 1", fresh random bytes in
*              hexadecimal (plat_random: the worker has no randomness of its
*              own), the time now as a FILETIME (100 ns since 1601-01-01 UTC,
*              from plat_now_ms), the colour as six hexadecimal digits, the
*              file's name - a line each. 1, or 0 if anything failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       path       dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*       colour     uint32_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or name
*               are not a valid descriptor.
*               Through plat_write_file: writes files, pipes or devices; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onenew_params_file(unsigned int zone, const struct dsc$descriptor *path,
                              const struct dsc$descriptor *name, uint32_t colour)
{
    DSC_IN(path);
    DSC_IN(name);
    static const $DESCRIPTOR(k_head, "onenew 1\n");
    static const $DESCRIPTOR(k_nl, "\n");
    /* milliseconds from 1601-01-01 to 1970-01-01 */
    const uint64_t epoch_ms = 11644473600000ull;
    unsigned char rnd[ONENEW_RND], rgb[3];
    struct dsc$descriptor rnd_d, rgb_d;
    $DESCRIPTOR_D(hex);
    $DESCRIPTOR_D(chex);
    struct dsc64$descriptor rgb64;
    buf params;
    int ok;
    /* the colour's three bytes, red first: big-endian through the field's
     * descriptor (wr_be16, wr_u8) */
    dsc64_view(&rgb64, rgb, sizeof rgb);
    wr_u8(&rgb64, 0, (colour >> 16) & 0xFFu);
    wr_be16(&rgb64, 1, colour & 0xFFFFu);
    dsc_view(&rnd_d, rnd, sizeof rnd);
    dsc_view(&rgb_d, rgb, sizeof rgb);
    buf_init(&params, zone, 4096u);
    ok = plat_random(&rnd_d) && $VMS_STATUS_SUCCESS(dsc_append_hex(&hex, &rnd_d)) &&
         $VMS_STATUS_SUCCESS(dsc_append_hex(&chex, &rgb_d)) && buf_append(&params, &k_head) &&
         buf_append(&params, &hex) && buf_append(&params, &k_nl) &&
         buf_append_u64(&params, (plat_now_ms() + epoch_ms) * 10000u) && buf_append(&params, &k_nl) &&
         buf_append(&params, &chex) && buf_append(&params, &k_nl) && buf_append(&params, name) &&
         buf_append(&params, &k_nl) && plat_write_file(path, &params.d);
    dsc_wipe(&hex);
    str$free1_dx(&hex);
    str$free1_dx(&chex);
    mem_fill(rnd, 0, sizeof rnd);
    buf_free(&params);
    return ok;
}

/* what onenew_found looks for in the folder's listing, and finds */
typedef struct {
    blk_head blk;                       /* block id, length (dsc.h, "control blocks") */
    const struct dsc$descriptor *name;  /* the new file's name                  */
    struct dsc$descriptor *url;         /* its address, once found (the caller's) */
    int found;
} onenew_find;
#define onenew_find_BID BLK$K_ONENEW_FIND

/*
* Function: onenew_found
*
* Description: One entry of the folder's listing (wopi_children's callback): if
*              its name is the new file's - compared case-blind, as a document
*              library compares names - its address is kept and the listing
*              stops.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       url        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or url
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       One return; names by nb_same_name; its descriptors checked once, not twice
*
* Copyright: (C) Bruli, 2026
*
*/
static int onenew_found(void *ctx, const struct dsc$descriptor *name, const struct dsc$descriptor *url)
{
    DSC_IN(name);
    DSC_IN(url);
    onenew_find *f = (onenew_find *) ctx;
    int more = 1;
    BLK_IN(f, onenew_find);
    if (nb_same_name(name, f->name)) {
        f->found = $VMS_STATUS_SUCCESS(str$copy_dx(f->url, url));
        more = 0;
    }
    return more;
}

/*
* Function: h_onenote_new
*
* Description: POST /oo/s/<id>/onenew: name, the new section's name without
*              ".one" - made in the notebook's folder through cobalt (above).
*              The name is checked (onenew_name_ok) and compared with the
*              notebook's sections before anything is asked of the host. A
*              notebook view only, of a folder; its work lock is held from the
*              request to the new section's entry, so no section of this view
*              is read or saved meanwhile. A host answer the worker cannot read
*              is logged with its size and first bytes, and the folder's
*              listing decides: the file there now is the new section.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, log_wopi, one_refuse,
*               onenew_params_file and 7 more: changes dsc_nul, g_evsrc,
*               g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       An answer not read: the folder's listing decides whether the section was made
*   2026-12-13  Bruli       Claude       Names by nb_same_name; the sections counted without a continue
*   2026-12-13  Bruli       Claude       The session's work taken in line (sess_work)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A refusal logged and answered as JSON (one_refuse)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_new(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_name, "name");
    static const $DESCRIPTOR(w_what, "a new section");
    static const $DESCRIPTOR(r_single, "the notebook was opened as a single section, which has no folder to add to");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_params, "new.onenew");
    static const $DESCRIPTOR(k_request, "new.request");
    static const $DESCRIPTOR(k_xml, "new.xml");
    static const $DESCRIPTOR(k_answer, "new.cobalt");
    static const $DESCRIPTOR(k_none, "new.none");
    static const $DESCRIPTOR(k_result, ".result");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_bytes, " bytes through cobalt (ExecuteCellStorageRelativeRequest)");
    static const $DESCRIPTOR(l_send, "cobalt request failed (a new section)");
    static const $DESCRIPTOR(l_list, "EnumerateChildren failed");
    static const $DESCRIPTOR(r_params, "the request could not be prepared");
    static const $DESCRIPTOR(r_request, "the worker did not write the request");
    static const $DESCRIPTOR(r_answer, "the host's answer was not read");
    static const $DESCRIPTOR(r_unmade, "the host's answer was not read, and the folder's listing does not name "
                                       "the file: not made");
    static const $DESCRIPTOR(r_listed, "; the host's answer was not read, the folder's listing names the file");
    static const $DESCRIPTOR(r_rejected, "the host did not take it");
    static const $DESCRIPTOR(r_exists, "a file of that name exists in the folder already");
    static const $DESCRIPTOR(r_unlisted, "made, but the folder's listing does not name it; it is shown when the "
                                         "notebook is opened again");
    static const $DESCRIPTOR(w_applied, "applied");
    static const $DESCRIPTOR(w_coherency, "coherency");
    static const $DESCRIPTOR(j_ok_head, "{\"ok\":true,\"section\":");
    static const $DESCRIPTOR(j_ok_tail, "}");
    static const $DESCRIPTOR(j_ok_plain, "{\"ok\":true}");
    const struct dsc$descriptor *answer = &j_one_failed;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor form, *v = rq_dsc(r), *file = rq_dsc(r), *err = rq_dsc(r), *detail = rq_dsc(r);
    struct dsc$descriptor *prof = rq_dsc(r), *params = rq_dsc(r), *req = rq_dsc(r), *xml = rq_dsc(r);
    struct dsc$descriptor *ans = rq_dsc(r), *none = rq_dsc(r), *rpath = rq_dsc(r), *url = rq_dsc(r);
    struct dsc$descriptor *json = rq_dsc(r);
    struct dsc64$descriptor word;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    unsigned i, k = NB_NODES_MAX, nsec = 0;
    uint32_t colour;
    int st = 0, named = 0, entered = 0, exists = 0, unread = 0, rc;
    buf rb, result;
    url_t src;
    wopi_trace tr;
    onenew_find fnd;

    url_init(&src);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    buf_init(&rb, r->zone, (size_t) max);
    buf_init(&result, r->zone, 64u);
    mem_fill(&fnd, 0, sizeof fnd);
    blk_init(&fnd.blk, onenew_find_BID, sizeof fnd);

    /* the form, and a notebook listed as a folder (one opened as a single
     * section has no folder to add to); a refusal is logged (one_refuse) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (nb->single) {
        one_refuse(r, &w_what, &r_single);
        goto out;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length)) ||
        param_get(&form, &p_name, 1, v) != 1) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    if (!onenew_name_ok(v)) {
        plain(r, 200, &ct_json, &j_one_badname);
        goto out;
    }
    if (!$VMS_STATUS_SUCCESS(str$concat(file, v, &k_dot_one, DSC_END))) {
        r->oom = 1;
        goto out;
    }
    /* a slow request: a place at the gate, and the session's work lock */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    /* a section of that name in the notebook's own folder: not asked for */
    for (i = 0; i < nb->n; i++) {
        if (!nb_node_at(nb, i)->group) {
            nsec++;
            if (nb_node_at(nb, i)->parent == NB_NO_PARENT && nb_same_name(&nb_node_at(nb, i)->name, file)) exists = 1;
        }
    }
    colour = arr_u32(&k_onenew_colours, nsec % arr_count(&k_onenew_colours));
    if (exists) {
        str$concat(detail, file, &k_sep2, &r_exists, DSC_END);
        log_ref(r, LOG_INFO, &l_one_uncreated, detail);
        answer = &j_one_exists;
        goto unlock_work;
    }
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(params, &s->jobdir, &k_path_sep, &k_params, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(req, &s->jobdir, &k_path_sep, &k_request, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(xml, &s->jobdir, &k_path_sep, &k_xml, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ans, &s->jobdir, &k_path_sep, &k_answer, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(none, &s->jobdir, &k_path_sep, &k_none, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(rpath, prof, &k_result, DSC_END)) || !url_parse(&src, &s->src, err)) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    /* the request, by the worker */
    if (!onenew_params_file(r->zone, params, file, colour)) {
        str$concat(detail, file, &k_sep2, &r_params, DSC_END);
        log_ref(r, LOG_ERROR, &l_one_uncreated, detail);
        goto unlock_work;
    }
    rc = plat_run_worker(g_cfg, prof, params, req, err);
    if (rc != CONV_OK || !plat_read_file(req, &rb, max)) {
        str$concat(detail, file, &k_sep2, &r_request, DSC_END);
        worker_says(prof, detail);
        log_ref(r, LOG_WARN, &l_one_uncreated, detail);
        goto unlock_work;
    }
    worker_forget(prof);
    /* sent to the folder, the file's name as the target */
    if (!wopi_cobalt(g_cfg, &src, &s->token, &rb.d, file, xml, max, ans, r->zone, &tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_send, err, st, &src, &tr);
        answer = st == 501 ? &j_one_unsupported : st == 401 || st == 403 || st == 404 ? &j_one_denied
                                                                                     : &j_one_failed;
        goto unlock_work;
    }
    /* what the host made of it, read by the worker */
    plat_remove_tree(rpath);
    rc = plat_run_worker(g_cfg, prof, ans, none, err);
    unread = rc != CONV_OK || !plat_read_file(rpath, &result, 64u);
    if (unread) {
        /* An answer the worker could not read says nothing either way: the
         * host may have made the file (SharePoint Server 2019 did, with an
         * answer in a form the reader did not know yet). The worker's line,
         * which names the answer's size and first bytes, goes to the log; the
         * folder's listing below then decides - a file of that name there
         * now was made by this request, as none was there when it began
         * (the notebook's sections were compared above, and the request may
         * make a file only where none is: flag A, onepkg.c). */
        str$concat(detail, file, &k_sep2, &r_answer, DSC_END);
        wopi_answer_append(detail, &tr);
        worker_says(prof, detail);
        log_ref(r, LOG_WARN, &l_one_unread, detail);
    } else {
        dsc64_of(&word, &w_coherency);
        if (dsc64_eq(&result.d, &word)) {
            str$concat(detail, file, &k_sep2, &r_exists, DSC_END);
            log_ref(r, LOG_INFO, &l_one_uncreated, detail);
            answer = &j_one_exists;
            goto unlock_work;
        }
        dsc64_of(&word, &w_applied);
        if (!dsc64_eq(&result.d, &word)) {
            str$concat(detail, file, &k_sep2, &r_rejected, DSC_END);
            worker_says(prof, detail);
            log_ref(r, LOG_WARN, &l_one_uncreated, detail);
            goto unlock_work;
        }
    }
    /* made (or, with an unread answer, perhaps made): its address from the
     * folder's listing, and an entry in the notebook, read from the host
     * when the page asks for it */
    fnd.name = file;
    fnd.url = url;
    if (!wopi_children(g_cfg, &src, &s->token, (const struct dsc$descriptor *) 0, r->zone, onenew_found, &fnd, &tr,
                       &st, err))
        log_wopi(LOG_WARN, &l_list, err, st, &src, &tr);
    if (unread && !fnd.found) {
        str$concat(detail, file, &k_sep2, &r_unmade, DSC_END);
        log_ref(r, LOG_WARN, &l_one_uncreated, detail);
        goto unlock_work;
    }
    str$copy_dx(detail, file);
    str$append(detail, &k_sep2);
    dsc_append_u64(detail, rb.d.dsc64$q_length);
    str$append(detail, &k_bytes);
    if (unread) str$append(detail, &r_listed);
    log_ref(r, LOG_INFO, &l_one_created, detail);
    if (fnd.found) k = nb_add(nb, file, url, NB_NO_ORDER, colour, NB_NO_PARENT, 0);
    if (k == NB_NODES_MAX) {
        str$concat(detail, file, &k_sep2, &r_unlisted, DSC_END);
        log_ref(r, LOG_WARN, &l_one_created, detail);
        answer = &j_ok_plain;
    } else if ($VMS_STATUS_SUCCESS(str$copy_dx(json, &j_ok_head)) &&
               $VMS_STATUS_SUCCESS(dsc_append_u64(json, k)) && $VMS_STATUS_SUCCESS(str$append(json, &j_ok_tail))) {
        answer = json;
    } else {
        r->oom = 1;
    }
unlock_work:
    if (named) {
        plat_remove_tree(params);
        plat_remove_tree(req);
        plat_remove_tree(xml);
        plat_remove_tree(ans);
        plat_remove_tree(none);
        plat_remove_tree(rpath);
        worker_forget(prof);
    }
    sess_work_done(s);
    plain(r, 200, &ct_json, answer);
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(url);
    url_free(&src);
    wopi_trace_free(&tr);
    buf_free(&result);
    buf_free(&rb);
}

/* ---- a new page: POST onepage ----------------------------------------------
 *
 * "+ Page" of the editing view (web/onenote.js) asks for a page at the end
 * of the section shown, with the title the view's box gives it. Through
 * cobalt only: as OneNote Online adds a page - a Put Changes on the
 * section's file, built on the section as the host has it then (onepkg.h,
 * one_pkg_new_page) - with the section read again and the page made anew
 * where the host answers coherency failure, as a save is (onenote_put).
 * The answer is JSON for the page: {"ok":true}, or {"ok":false,"why":...}
 * - "name" (a title the server does not take), "unsupported" (a host
 * without cobalt for the section), "denied", "conflict" (the section kept
 * changing), "failed" (anything else: the log line says what). */
static const $DESCRIPTOR(l_one_paged, "OneNote: page added");
static const $DESCRIPTOR(l_one_unpaged, "OneNote: page not added");
#define ONEPAGE_TITLE_MAX 255u   /* a title's UTF-16 code units, at most  */

/*
* Function: onepage_title_ok
*
* Description: 1 if t can be a new page's title: valid UTF-8 of at most
*              ONEPAGE_TITLE_MAX UTF-16 code units (a character beyond the
*              Basic Multilingual Plane, four bytes of UTF-8, takes two), no
*              control character - the parameters file has a line a value, and
*              a title is one line. An empty title is a page without one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       t          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onepage_title_ok(const struct dsc$descriptor *t)
{
    DSC_IN(t);
    unsigned short i;
    unsigned units = 0;
    int ok = utf8_valid_dx(t);
    for (i = 0; ok && i < t->dsc$w_length; i++) {
        unsigned char c = (unsigned char) ch_at(t, i);
        if (c < 0x20u || c == 0x7Fu) ok = 0;
        /* a lead byte begins a character: one code unit, two for four bytes */
        else if ((c & 0xC0u) != 0x80u) units += c >= 0xF0u ? 2u : 1u;
    }
    return ok && units <= ONEPAGE_TITLE_MAX;
}

/* bytes of the user's name a request of OneNote's carries, at most: as
 * many as the list of who is editing shows (PEOPLE_NAME_MAX); OneNote's own
 * author names are of that kind */
#define ONE_AUTHOR_LINE_MAX 128u

/*
* Function: one_author_clean
*
* Description: The user's name (name, UTF-8) as the worker gets it and so as a
*              section records it (one_author_line): copied into line
*              (ONE_AUTHOR_LINE_MAX bytes; another length is a program error),
*              every control character turned into "?", cut at
*              ONE_AUTHOR_LINE_MAX bytes where a character begins, so that no
*              character is cut in two; *part is the piece of line that holds
*              it. The answer to a change marks the paragraphs with the same
*              name (onechange_answer), so that its initials and colour are
*              those the view finds in the section.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*       line       dsc$descriptor *  const           IN
*       part       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or line
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*
* Copyright: (C) Bruli, 2026
*
*/
static void one_author_clean(const struct dsc$descriptor *name, const struct dsc$descriptor *line,
                             struct dsc$descriptor *part)
{
    DSC_IN(name);
    DSC_IN(line);
    size_t i, n = name->dsc$w_length;
    unsigned int c;
    PROGRAM_ERROR_IF(line->dsc$w_length != ONE_AUTHOR_LINE_MAX, "one_author_clean: a line of another length");
    /* where to cut: at most the room, and back to the first byte of the
     * character there (a UTF-8 continuation byte is 10xxxxxx) */
    if (n > ONE_AUTHOR_LINE_MAX) {
        n = ONE_AUTHOR_LINE_MAX;
        while (n > 0 && (ch_at(name, n) & 0xC0u) == 0x80u) n--;
    }
    for (i = 0; i < n; i++) {
        c = ch_at(name, i);
        ch_put(line, i, c < 0x20u || c == 0x7Fu ? '?' : (char) c);
    }
    dsc_part(part, line, 0, n);
}

/*
* Function: one_author_line
*
* Description: The user's name (name, UTF-8 from the host's CheckFileInfo:
*              UserFriendlyName; empty where it sent none) as a line of a
*              worker's parameters (run_onepage, run_onechange): appended to
*              params, every control character - a line feed would end the line
*              and begin the next parameter - turned into "?", and cut at
*              ONE_AUTHOR_LINE_MAX bytes where a character begins, so that no
*              character is cut in two (one_author_clean). 1, or 0 (params
*              full).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       params     buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if params is
*               not a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the user's name as the worker's parameters carry it)
*   2026-12-20  Bruli       Claude       Name cleaned by one_author_clean, shared with the answer
*
* Copyright: (C) Bruli, 2026
*
*/
static int one_author_line(buf *params, const struct dsc$descriptor *name)
{
    BLK_IN(params, buf);
    DSC_IN(name);
    char line_[ONE_AUTHOR_LINE_MAX];
    struct dsc$descriptor line, part;
    dsc_view(&line, line_, sizeof line_);
    one_author_clean(name, &line, &part);
    return buf_append(params, &part);
}

/*
* Function: onepage_params_file
*
* Description: The parameters of the worker's request for a new page
*              (lokworker.c, run_onepage) in the file path: "onepage 2",
*              ONENEW_RND random bytes in hexadecimal - fresh for each try, as
*              each request has GUIDs of its own - the time now as a FILETIME,
*              the user's name (one_author_line: the title's author) and the
*              title in UTF-8, a line each. 1, or 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       path       dsc$descriptor *  const           IN
*       author     dsc$descriptor *  const           IN
*       title      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path, author
*               or title are not a valid descriptor.
*               Through plat_remove_tree, plat_write_file: changes w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-20  Bruli       Claude       onepage 2: the user's name on its second line
*
* Copyright: (C) Bruli, 2026
*
*/
static int onepage_params_file(unsigned int zone, const struct dsc$descriptor *path,
                               const struct dsc$descriptor *author, const struct dsc$descriptor *title)
{
    DSC_IN(path);
    DSC_IN(author);
    DSC_IN(title);
    static const $DESCRIPTOR(k_head, "onepage 2\n");
    static const $DESCRIPTOR(k_nl, "\n");
    /* milliseconds from 1601-01-01 to 1970-01-01 */
    const uint64_t epoch_ms = 11644473600000ull;
    unsigned char rnd[ONENEW_RND];
    struct dsc$descriptor rnd_d;
    $DESCRIPTOR_D(hex);
    buf params;
    int ok;
    dsc_view(&rnd_d, rnd, sizeof rnd);
    buf_init(&params, zone, 4096u);
    plat_remove_tree(path);
    ok = plat_random(&rnd_d) && $VMS_STATUS_SUCCESS(dsc_append_hex(&hex, &rnd_d)) && buf_append(&params, &k_head) &&
         buf_append(&params, &hex) && buf_append(&params, &k_nl) &&
         buf_append_u64(&params, (plat_now_ms() + epoch_ms) * 10000u) && buf_append(&params, &k_nl) &&
         one_author_line(&params, author) && buf_append(&params, &k_nl) &&
         buf_append(&params, title) && buf_append(&params, &k_nl) && plat_write_file(path, &params.d);
    dsc_wipe(&hex);
    str$free1_dx(&hex);
    mem_fill(rnd, 0, sizeof rnd);
    buf_free(&params);
    return ok;
}

/*
* Function: onepage_done
*
* Description: A page added to section k: the section is read again from the
*              host when it is next shown (its state, and its page as the
*              worker wrote it removed), and the log says so - the section, the
*              title, the size of the request.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       title      dsc$descriptor *  const           IN
*       bytes      int64_t           -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if title is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_ref, plat_remove_tree: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       The section, to be read again, is not read ahead (late)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void onepage_done(rq *r, session *s, unsigned k, const struct dsc$descriptor *title, int64_t bytes)
{
    BLK_IN(s, session);
    DSC_IN(title);
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_cobalt, " bytes by a Put Changes through cobalt)");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_html, ".html");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *html = rq_dsc(r), *detail = rq_dsc(r), part;
    nb_node_at(nb, k)->state = NB_NEW;
    /* read again when it is next shown, and not ahead: its colour is known
     * - or known to be none, which reading it ahead again would not change */
    nb_node_at(nb, k)->late = 1;
    if ($VMS_STATUS_SUCCESS(str$concat(html, &s->jobdir, &k_path_sep, &k_out, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_append_u64(html, k)) && $VMS_STATUS_SUCCESS(str$append(html, &k_dot_html)))
        plat_remove_tree(html);
    /* a log line: its STR$ statuses are not checked (dsc.h); the title is
     * the user's, and the line takes 255 bytes of it */
    dsc_part(&part, title, 0, 255);
    str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &part, &k_open, DSC_END);
    dsc_append_u64(detail, bytes > 0 ? (uint64_t) bytes : 0u);
    str$append(detail, &k_cobalt);
    log_ref(r, LOG_INFO, &l_one_paged, detail);
}

/*
* Function: onenote_writer
*
* Description: Who writes into a section of the notebook of session s, as
*              OneNote is to show it beside what is written (onepkg.c, "Who
*              wrote a paragraph"): the name the section's own CheckFileInfo
*              (f) gives the user, or, where it gives none, the session's (from
*              the CheckFileInfo or CheckFolderInfo it was opened with). The
*              section's answer comes first: it is the host's word about this
*              file and this user now, and a notebook is opened by its folder,
*              whose CheckFolderInfo need not name the user at all
*              (UserFriendlyName is optional there, [MS-WOPI] 3.3.5.1.1.2).
*              Empty where neither names the user: nothing is then said of who
*              wrote.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*       f          cfi *      const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or f is not a valid cfi.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who writes into a section: OneNote shows the name)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onenote_writer(session *s, const cfi *f)
{
    BLK_IN(s, session);
    BLK_IN(f, cfi);
    return f->user_friendly_name.dsc$w_length ? &f->user_friendly_name : &s->user_name;
}

/*
* Function: onepage_cobalt
*
* Description: A new page in section k through cobalt, as onesave_cobalt saves:
*              each try reads the section as the host has it (wopi_cobalt, a
*              Query Changes, into in), has the worker make the request on it
*              (the parameters in ppath, onepage_params_file; lokworker.c,
*              run_onepage; the request in out), and sends it (onenote_put).
*              Applied: onepage_done. Coherency failure: another try, up to
*              ONESAVE_COBALT_TRIES. Returns the answer for the page. author is
*              who adds the page, the name OneNote shows beside its title
*              (onenote_writer).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       ppath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       title      dsc$descriptor *  const           IN
*       author     dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               in, out, ppath, rpath, title or author are not a valid
*               descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, onenote_put, onepage_done,
*               onepage_params_file, plat_file_size and 5 more: changes
*               dsc_nul, g_evsrc, g_logdate, g_logfile and w_nul; writes files,
*               pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; starts, ends or controls
*               processes and jobs; sends on the network; changes security
*               settings of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The writer's name to the worker (the title's author)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onepage_cobalt(rq *r, session *s, unsigned k, const url_t *csrc,
                                                   const struct dsc$descriptor *tok,
                                                   const struct dsc$descriptor *prof,
                                                   const struct dsc$descriptor *in,
                                                   const struct dsc$descriptor *out,
                                                   const struct dsc$descriptor *ppath,
                                                   const struct dsc$descriptor *rpath,
                                                   const struct dsc$descriptor *title,
                                                   const struct dsc$descriptor *author, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(ppath);
    DSC_IN(rpath);
    DSC_IN(title);
    DSC_IN(author);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_read, "cobalt request failed (reading the section to add a page)");
    static const $DESCRIPTOR(l_again, "OneNote: the section changed while a page was added, read again");
    static const $DESCRIPTOR(r_changing, "it kept changing while the page was added (coherency failure at every "
                                         "try)");
    static const $DESCRIPTOR(r_params, "the request could not be prepared");
    static const $DESCRIPTOR(r_worker, "the worker did not write the request");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_query, "pagequery");
    static const $DESCRIPTOR(k_put, "pageput");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    static const $DESCRIPTOR(k_dot_cobalt, ".cobalt");
    static const $DESCRIPTOR(k_dot_none, ".none");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *ans = rq_dsc(r), *none = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *pq = rq_dsc(r), *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    struct dsc64$descriptor body;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int64_t sent = 0;
    unsigned tries = 0;
    int st = 0, rc;

    /* the job directory's names, as a save's (onesave_cobalt) under names
     * of their own: pagequery<k>.xml, pageput<k>.xml, the answer
     * pageput<k>.cobalt and the worker's unused output pageput<k>.none */
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, k)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ans, &s->jobdir, &k_path_sep, &k_put, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(ans, k)) || !$VMS_STATUS_SUCCESS(str$concat(none, ans, &k_dot_none, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(pq, ans, &k_dot_xml, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$append(ans, &k_dot_cobalt))) {
        r->oom = 1;
        return &j_one_failed;
    }
    wopi_cobalt_query(&body);
    while (!answer) {
        tries++;
        plat_remove_tree(in);
        plat_remove_tree(ans);
        plat_remove_tree(out);
        /* the section as the host has it now */
        if (!wopi_cobalt(g_cfg, csrc, tok, &body, (const struct dsc$descriptor *) 0, q, max, in, r->zone, tr, &st,
                         err) || st != 200) {
            log_wopi(LOG_WARN, &l_read, err, st, csrc, tr);
            answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        } else if (!onepage_params_file(r->zone, ppath, author, title)) {
            str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_params, DSC_END);
            log_ref(r, LOG_ERROR, &l_one_unpaged, detail);
            answer = &j_one_failed;
        } else {
            /* the request on it, by the worker */
            rc = plat_run_worker(g_cfg, prof, in, out, err);
            if (rc != CONV_OK || plat_file_size(out) <= 0) {
                str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_worker, DSC_END);
                worker_says(prof, detail);
                log_ref(r, LOG_WARN, &l_one_unpaged, detail);
                answer = &j_one_failed;
            } else {
                worker_forget(prof);
                answer = onenote_put(r, s, k, csrc, tok, prof, out, pq, ans, none, rpath, tries, &l_one_unpaged,
                                     &l_again, &r_changing, tr, &sent);
                if (answer == &j_one_ok) onepage_done(r, s, k, title, sent);
            }
        }
        /* the parameters hold the request's random bytes: not left behind */
        plat_remove_tree(ppath);
    }
    plat_remove_tree(q);
    plat_remove_tree(pq);
    plat_remove_tree(ans);
    plat_remove_tree(none);
    return answer;
}

/*
* Function: h_onenote_page
*
* Description: POST /oo/s/<id>/onepage: s, the section, and name, the new
*              page's title - a page added at the end of that section (above).
*              The form is checked (onepage_title_ok) before anything is asked
*              of the host; then CheckFileInfo of the section: a host that
*              offers no cobalt for it (SupportsCobalt) is answered
*              "unsupported", one that does not let this user change it
*              (UserCanWrite, ReadOnly) "denied". The editing view only; its
*              work lock is held throughout, so no section of this view is read
*              or saved meanwhile.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, log_wopi, one_refuse,
*               onepage_cobalt and 3 more: changes dsc_nul, g_evsrc,
*               g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       The session's work taken in line (sess_work)
*   2026-12-13  Bruli       Claude       The section's address derived by nb_section_src
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A refusal logged and answered as JSON (one_refuse)
*   2026-12-20  Bruli       Claude       The writer named by the section's CheckFileInfo (onenote_writer)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_page(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(w_what, "a new page");
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(p_name, "name");
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(r_denied, "the document library does not let this user change the section "
                                       "(UserCanWrite, ReadOnly)");
    static const $DESCRIPTOR(r_unsupported, "the host does not offer cobalt for the section (SupportsCobalt), "
                                            "which a new page needs");
    static const $DESCRIPTOR(r_size, "the section is larger than MaxFileSizeMB");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_page, "page");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_dot_onepage, ".onepage");
    static const $DESCRIPTOR(k_params, ".page");
    static const $DESCRIPTOR(k_result, ".result");
    const struct dsc$descriptor *answer = &j_one_failed;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor form, *v = rq_dsc(r), *title = rq_dsc(r), *tok = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *prof = rq_dsc(r), *in = rq_dsc(r), *out = rq_dsc(r);
    struct dsc$descriptor *ppath = rq_dsc(r), *rpath = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t sec = 0, max = (uint64_t) g_cfg->max_file_mb * MB;
    unsigned k = NB_NODES_MAX;
    int st = 0, named = 0, entered = 0;
    url_t csrc;
    wopi_trace tr;
    cfi f;

    url_init(&csrc);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    cfi_init(&f);

    /* the form, in the editing view of a notebook; a refusal is logged
     * (one_refuse) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length)) ||
        param_get(&form, &p_s, 1, v) != 1 || !dsc_to_u64(v, &sec) || param_get(&form, &p_name, 1, title) != 1) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    sess_work(s);
    k = sec < nb->n && !nb_node_at(nb, sec)->group ? (unsigned) sec : NB_NODES_MAX;
    sess_work_done(s);
    if (k == NB_NODES_MAX) {
        one_refuse(r, &w_what, &r_one_section);
        goto out;
    }
    if (!onepage_title_ok(title)) {
        plain(r, 200, &ct_json, &j_one_badname);
        goto out;
    }

    /* a slow request: a place at the gate, and the session's work lock */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_page, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, k)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_page, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_onepage)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ppath, prof, &k_params, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(rpath, prof, &k_result, DSC_END))) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    /* the section's address and token, as its view fetched it (nb_section) */
    if (!nb_section_src(s, nb_node_at(nb, k), &csrc, tok, why)) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unpaged, detail);
        goto unlock_work;
    }
    if (!wopi_check_file_info(g_cfg, &csrc, tok, r->zone, &f, &tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &csrc, &tr);
        answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        goto unlock_work;
    }
    if (!f.supports_cobalt) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_unsupported, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unpaged, detail);
        answer = &j_one_unsupported;
        goto unlock_work;
    }
    if (!f.user_can_write || f.read_only) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_denied, DSC_END);
        edit_caps(&f, detail);
        log_ref(r, LOG_WARN, &l_one_unpaged, detail);
        answer = &j_one_denied;
        goto unlock_work;
    }
    if (f.have_size && (uint64_t) f.size > max) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_size, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unpaged, detail);
        goto unlock_work;
    }
    answer = onepage_cobalt(r, s, k, &csrc, tok, prof, in, out, ppath, rpath, title, onenote_writer(s, &f), &tr);
unlock_work:
    if (named) {
        plat_remove_tree(in);
        plat_remove_tree(out);
        plat_remove_tree(ppath);
        plat_remove_tree(rpath);
        worker_forget(prof);
    }
    sess_work_done(s);
    plain(r, 200, &ct_json, answer);
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(tok);
    url_free(&csrc);
    wopi_trace_free(&tr);
    cfi_free(&f);
}

/* ---- a version of a page: GET onever ----------------------------------------
 *
 * A section's page lists the versions of each of its pages, as the section's
 * history has them (onehtml.c, one_html_pages), and the editing page asks
 * for one when its entry is chosen (web/onenote.js, "the versions of a
 * page"): GET onever?s=<section>&p=<page>&n=<place>&v=<version> - the
 * page's identity as the view writes it, its place among the section's
 * pages and the version's number, the oldest 1. The section is read from
 * the host as it is now - through cobalt where the host offers it, by
 * GetFile else, as a section's page is (nb_section) -, and the worker
 * writes the version's article (lokworker.c, run_oneversion), which is
 * answered as a section's pages are: its place written in (one_place), its
 * notes in the page's language (ui_expand). A version is not kept by the
 * server: it is as large as its page, and asked for seldom.
 *
 * The answer: 200 and the article (text/html); 404 where the page or the
 * version is not there any more; 502 where the section could not be read
 * or the version not written; 400 for a request not of this form. The
 * article is markup of this server's own (onehtml.c) around text of the
 * section, as a section's page is; opened by itself it is a sandbox that
 * loads nothing. */

/*
* Function: onever_key_ok
*
* Description: 1 if v has the form of an identity as the view writes one
*              (onehtml.c, key_text): 32 hexadecimal digits in lower case, a
*              full stop, 1 to 10 decimal digits. It goes into the worker's
*              parameters as a line, so nothing else may be in it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onever_key_ok(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    unsigned short i, n = v->dsc$w_length;
    int ok = n >= 34u && n <= 43u;
    for (i = 0; ok && i < n; i++) {
        unsigned c = ch_at(v, i);
        ok = i < 32u ? (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') : i == 32u ? c == '.' : c >= '0' && c <= '9';
    }
    return ok;
}

/*
* Function: h_onenote_version
*
* Description: GET
*              /oo/s/<id>/onever?s=<section>&p=<page>&n=<place>&v=<version>: a
*              version of a page of that section (above). The request's form is
*              checked; then the section is read from the host and the worker
*              writes the version's article, which is the answer. The editing
*              view only; a slow request, which needs a place at the gate, and
*              the session's work lock is held throughout - the section's files
*              in the job directory are the session's.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, log_wopi,
*               nb_cobalt_offered, nb_cobalt_read and 8 more: changes dsc_nul,
*               g_evsrc, g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_version(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(p_p, "p");
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(p_v, "v");
    static const $DESCRIPTOR(w_what, "a version of a page");
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(l_failed, "OneNote: version not shown");
    static const $DESCRIPTOR(l_gone, "OneNote: version not shown: the page or the version is not in the section any more");
    static const $DESCRIPTOR(l_shown, "OneNote: version shown");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_version, ", version ");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_ver, "ver");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_dot_onever, ".onever");
    static const $DESCRIPTOR(k_params, ".version");
    static const $DESCRIPTOR(k_head, "oneversion 1\n");
    static const $DESCRIPTOR(k_nl, "\n");
    static const $DESCRIPTOR(csp_version, "default-src 'none'; img-src data:; style-src 'unsafe-inline'; sandbox");
    static const $DESCRIPTOR(j_gone, "{\"ok\":false,\"why\":\"gone\"}");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *v = rq_dsc(r), *key = rq_dsc(r), *tok = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *prof = rq_dsc(r), *in = rq_dsc(r), *out = rq_dsc(r);
    struct dsc$descriptor *ppath = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t sec = 0, place = 0, ver = 0, max = (uint64_t) g_cfg->max_file_mb * MB;
    unsigned k = NB_NODES_MAX;
    int st = 0, named = 0, entered = 0, rc = CONV_FAILED, read = 0, shown = 0;
    buf params, art, placed;
    url_t csrc;
    wopi_trace tr;

    url_init(&csrc);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    buf_init(&params, r->zone, 256u);
    buf_init(&art, r->zone, (size_t) ONE_VIEW_MAX);
    buf_init(&placed, r->zone, (size_t) ONE_VIEW_MAX);

    /* the request, in the editing view of a notebook; a refusal is logged
     * (one_refuse) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (param_get(&r->query, &p_s, 0, v) != 1 || !dsc_to_u64(v, &sec) ||
        param_get(&r->query, &p_p, 0, key) != 1 || !onever_key_ok(key) ||
        param_get(&r->query, &p_n, 0, v) != 1 || !dsc_to_u64(v, &place) || place < 1u || place > 0xFFFFFFFFu ||
        param_get(&r->query, &p_v, 0, v) != 1 || !dsc_to_u64(v, &ver) || ver < 1u || ver > 0xFFFFFFFFu) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    sess_work(s);
    k = sec < nb->n && !nb_node_at(nb, sec)->group ? (unsigned) sec : NB_NODES_MAX;
    sess_work_done(s);
    if (k == NB_NODES_MAX) {
        one_refuse(r, &w_what, &r_one_section);
        goto out;
    }
    /* a slow request: a place at the gate, and the session's work lock */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    /* jobdir/ver<k>.one and ver<k>.onever: names of this file's own; the
     * parameters beside the profile, as the worker looks for them */
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_ver, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, k)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_ver, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_onever)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ppath, prof, &k_params, DSC_END))) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    plat_remove_tree(in);
    plat_remove_tree(out);
    plat_remove_tree(ppath);
    if (!(buf_append(&params, &k_head) && buf_append(&params, key) && buf_append(&params, &k_nl) &&
          buf_append_u64(&params, place) && buf_append(&params, &k_nl) && buf_append_u64(&params, ver) &&
          buf_append(&params, &k_nl) && plat_write_file(ppath, &params.d))) {
        r->oom = 1;
        goto unlock_work;
    }
    /* which version of which section, for the log */
    str$copy_dx(detail, &nb_node_at(nb, k)->name);
    str$append(detail, &k_version);
    dsc_append_u64(detail, ver);
    /* the section's address and token, as its view fetched it (nb_section) */
    if (!nb_section_src(s, nb_node_at(nb, k), &csrc, tok, why)) {
        str$append(detail, &k_sep2);
        str$append(detail, why);
        log_ref(r, LOG_WARN, &l_failed, detail);
        goto unlock_work;
    }
    /* through cobalt where the host offers it, by GetFile where it does
     * not or cobalt did not give the section (nb_cobalt_read says why) */
    if (nb_cobalt_offered(r, nb, &csrc, tok, &tr) && nb_cobalt_read(r, s, k, &csrc, tok, in, prof, out, &tr)) {
        rc = CONV_OK;
    } else {
        plat_remove_tree(in);
        if (!wopi_get_file(g_cfg, &csrc, tok, max, in, r->zone, &tr, &st, err)) {
            log_wopi(LOG_WARN, &l_getfile, err, st, &csrc, &tr);
            goto unlock_work;
        }
        rc = plat_run_worker(g_cfg, prof, in, out, err);
    }
    read = rc == CONV_OK && plat_read_file(out, &art, ONE_VIEW_MAX);
    if (!read) {
        str$append(detail, &k_sep2);
        if (rc == CONV_FAILED) str$append(detail, err);
        worker_says(prof, detail);
        log_ref(r, LOG_WARN, &l_failed, detail);
    } else if (!art.d.dsc64$q_length) {
        log_ref(r, LOG_INFO, &l_gone, detail);
    } else {
        log_ref(r, LOG_INFO, &l_shown, detail);
        shown = 1;
    }
unlock_work:
    if (named) {
        plat_remove_tree(in);
        plat_remove_tree(out);
        plat_remove_tree(ppath);
        worker_forget(prof);
    }
    sess_work_done(s);
    if (shown && one_place(&placed, &art.d, k) && ui_expand(&r->out, rq_lang(r), &placed.d)) {
        r->status = 200;
        set_ctype(r, &ct_html);
        rq_hdr(r, &hn_cache, &hv_no_store);
        rq_hdr(r, &hn_csp, &csp_version);
    } else if (shown) {
        r->oom = 1;
    } else {
        plain(r, read ? 404 : 502, &ct_json, read ? &j_gone : &j_one_failed);
    }
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(tok);
    buf_free(&placed);
    buf_free(&art);
    buf_free(&params);
    url_free(&csrc);
    wopi_trace_free(&tr);
}

/* ---- a page copied to a section: POST onecopy --------------------------------
 *
 * Move/copy of the page list's menu (web/onenote.js, "a page moved or
 * copied"): POST onecopy, a form - s, the section the page is in; p, the
 * page's identity as that section's view writes it; t, the section the page
 * goes to, the same or another of the notebook's; m, 0 for a copy and 1 for
 * a page that is moved. The page is added to t as its last page
 * (lokworker.c, run_onecopy; onepkg.h, one_pkg_copy_page), through cobalt
 * as a new page is (above): each try reads t as the host has it, has the
 * worker make the request on it and sends it (onenote_put); coherency
 * failure, another try. The section the page is in is read once before,
 * through cobalt where the host offers it and by GetFile else, and handed
 * to the worker beside the profile ("<profile>.from") - or not at all where
 * it is t itself: the worker then takes the page from what a try reads of
 * t. Nothing of the page comes from the request: its content and its title
 * are what the host holds.
 *
 * A move is two requests of the editing page: this one with m=1 - the copy
 * is then named by the GUID its page is named by, and before anything is
 * copied the host is asked whether this user may change s too - and, once
 * it is answered ok, the request that takes the page out of s (POST
 * onechange, "unpage"). The two cannot be one change: they are two files of
 * the host. Should the second fail, the page is in both sections, and the
 * editing page says so.
 *
 * The answer is JSON as for a new page: {"ok":true}, or
 * {"ok":false,"why":...} - "conflict" (the page was taken away meanwhile,
 * or t kept changing), "unsupported", "denied", "failed". A page whose
 * request would be larger than MaxFileSizeMB - its pictures and files go
 * with it - is not copied ("failed"; the log says why). */
static const $DESCRIPTOR(l_one_copied, "OneNote: page copied");
static const $DESCRIPTOR(l_one_uncopied, "OneNote: page not copied");

/*
* Function: onecopy_params_file
*
* Description: Writes the parameters of a page's copy for the worker
*              (lokworker.c, run_onecopy) to path: the line "onecopy 1", fresh
*              random bytes in hexadecimal (the request's GUIDs), the time as a
*              FILETIME, the page's identity key (checked by the caller:
*              onever_key_ok), "keep" or "new" - whether the copy is named by
*              its page's GUID -, and "other" or "same": whether the page's
*              section is the file beside the profile or the section the worker
*              is handed. 1, or 0 if no random bytes were to be had or the file
*              could not be written. The random bytes are wiped.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       path       dsc$descriptor *  const           IN
*       key        dsc$descriptor *  const           IN
*       keep       int               -               IN
*       other      int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or key
*               are not a valid descriptor.
*               Through plat_remove_tree, plat_write_file: changes w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onecopy_params_file(unsigned int zone, const struct dsc$descriptor *path,
                               const struct dsc$descriptor *key, int keep, int other)
{
    DSC_IN(path);
    DSC_IN(key);
    static const $DESCRIPTOR(k_head, "onecopy 1\n");
    static const $DESCRIPTOR(k_nl, "\n");
    static const $DESCRIPTOR(k_keep, "keep\n");
    static const $DESCRIPTOR(k_new, "new\n");
    static const $DESCRIPTOR(k_other, "other\n");
    static const $DESCRIPTOR(k_same, "same\n");
    /* milliseconds from 1601-01-01 to 1970-01-01 */
    const uint64_t epoch_ms = 11644473600000ull;
    unsigned char rnd[ONENEW_RND];
    struct dsc$descriptor rnd_d;
    $DESCRIPTOR_D(hex);
    buf params;
    int ok;
    dsc_view(&rnd_d, rnd, sizeof rnd);
    buf_init(&params, zone, 4096u);
    plat_remove_tree(path);
    ok = plat_random(&rnd_d) && $VMS_STATUS_SUCCESS(dsc_append_hex(&hex, &rnd_d)) && buf_append(&params, &k_head) &&
         buf_append(&params, &hex) && buf_append(&params, &k_nl) &&
         buf_append_u64(&params, (plat_now_ms() + epoch_ms) * 10000u) && buf_append(&params, &k_nl) &&
         buf_append(&params, key) && buf_append(&params, &k_nl) && buf_append(&params, keep ? &k_keep : &k_new) &&
         buf_append(&params, other ? &k_other : &k_same) && plat_write_file(path, &params.d);
    dsc_wipe(&hex);
    str$free1_dx(&hex);
    mem_fill(rnd, 0, sizeof rnd);
    buf_free(&params);
    return ok;
}

/*
* Function: onecopy_done
*
* Description: A page of section ks was copied to section kt of the session's
*              notebook: kt's pages are read again when the section is next
*              shown (its page as the server has it is taken away), and the
*              copy is logged - from where to where, whether it is one half of
*              a move, and the size of the request.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       ks         unsigned   -               IN
*       kt         unsigned   -               IN
*       keep       int        -               IN
*       bytes      int64_t    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_ref, plat_remove_tree: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static void onecopy_done(rq *r, session *s, unsigned ks, unsigned kt, int keep, int64_t bytes)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(k_to, " -> ");
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_moved, "to be moved: its section is asked to let it go next; ");
    static const $DESCRIPTOR(k_cobalt, " bytes by a Put Changes through cobalt)");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_html, ".html");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *html = rq_dsc(r), *detail = rq_dsc(r);
    nb_node_at(nb, kt)->state = NB_NEW;
    /* read again when it is next shown, and not ahead (onepage_done) */
    nb_node_at(nb, kt)->late = 1;
    if ($VMS_STATUS_SUCCESS(str$concat(html, &s->jobdir, &k_path_sep, &k_out, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_append_u64(html, kt)) && $VMS_STATUS_SUCCESS(str$append(html, &k_dot_html)))
        plat_remove_tree(html);
    /* a log line: its STR$ statuses are not checked (dsc.h) */
    str$concat(detail, &nb_node_at(nb, ks)->name, &k_to, &nb_node_at(nb, kt)->name, &k_open, DSC_END);
    if (keep) str$append(detail, &k_moved);
    dsc_append_u64(detail, bytes > 0 ? (uint64_t) bytes : 0u);
    str$append(detail, &k_cobalt);
    log_ref(r, LOG_INFO, &l_one_copied, detail);
}

/*
* Function: onecopy_may_change
*
* Description: Whether the host lets this user change section k of the
*              session's notebook through cobalt, by the section's
*              CheckFileInfo (csrc, tok): NULL if it does. Else the answer for
*              the editing page, logged with the reason: "unsupported" for a
*              host that offers no cobalt for the section (SupportsCobalt),
*              "denied" for one that does not let this user change it
*              (UserCanWrite, ReadOnly) or does not answer for it (401, 403,
*              404), "failed" for a section larger than MaxFileSizeMB or a
*              CheckFileInfo that failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, wopi_check_file_info: changes
*               g_evsrc, g_logdate and g_logfile; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onecopy_may_change(rq *r, session *s, unsigned k, const url_t *csrc,
                                                       const struct dsc$descriptor *tok, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(r_denied, "the document library does not let this user change the section "
                                       "(UserCanWrite, ReadOnly)");
    static const $DESCRIPTOR(r_unsupported, "the host does not offer cobalt for the section (SupportsCobalt), "
                                            "which a page's copy and its removal need");
    static const $DESCRIPTOR(r_size, "the section is larger than MaxFileSizeMB");
    static const $DESCRIPTOR(k_sep2, ": ");
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *err = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int st = 0;
    cfi f;

    cfi_init(&f);
    if (!wopi_check_file_info(g_cfg, csrc, tok, r->zone, &f, tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_cfi, err, st, csrc, tr);
        answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
    } else if (!f.supports_cobalt) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_unsupported, DSC_END);
        log_ref(r, LOG_WARN, &l_one_uncopied, detail);
        answer = &j_one_unsupported;
    } else if (!f.user_can_write || f.read_only) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_denied, DSC_END);
        edit_caps(&f, detail);
        log_ref(r, LOG_WARN, &l_one_uncopied, detail);
        answer = &j_one_denied;
    } else if (f.have_size && (uint64_t) f.size > max) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_size, DSC_END);
        log_ref(r, LOG_WARN, &l_one_uncopied, detail);
        answer = &j_one_failed;
    }
    cfi_free(&f);
    return answer;
}

/*
* Function: onecopy_source
*
* Description: Reads section k of the session's notebook, the section a page is
*              copied from, into the file from as the host has it now: through
*              cobalt where the host offers it (nb_cobalt_offered; a Query
*              Changes of the whole section, as its view read it), by GetFile
*              where it does not or the cobalt request failed. NULL if from
*              holds the section; else the answer for the editing page -
*              "denied" where the host does not answer for it (401, 403, 404),
*              "failed" else -, the host's failure logged.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       from       dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok or from
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_wopi, nb_cobalt_offered, plat_remove_tree,
*               wopi_cobalt, wopi_get_file: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onecopy_source(rq *r, session *s, unsigned k, const url_t *csrc,
                                                   const struct dsc$descriptor *tok,
                                                   const struct dsc$descriptor *from, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(from);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_cobalt, "cobalt request failed (reading the section a page is copied from), read by "
                                       "GetFile");
    static const $DESCRIPTOR(l_getfile, "GetFile failed");
    static const $DESCRIPTOR(k_query, "copyquery");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *err = rq_dsc(r);
    struct dsc64$descriptor body;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int st = 0, got = 0;

    /* jobdir/copyquery<k>.xml: the request as it is sent, a name of this
     * file's own (wopi_cobalt writes it) */
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, k)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml))) {
        r->oom = 1;
        return &j_one_failed;
    }
    plat_remove_tree(from);
    if (nb_cobalt_offered(r, nb, csrc, tok, tr)) {
        wopi_cobalt_query(&body);
        got = wopi_cobalt(g_cfg, csrc, tok, &body, (const struct dsc$descriptor *) 0, q, max, from, r->zone, tr, &st,
                          err) && st == 200;
        if (!got) log_wopi(LOG_WARN, &l_cobalt, err, st, csrc, tr);
        plat_remove_tree(q);
    }
    if (!got) {
        plat_remove_tree(from);
        got = wopi_get_file(g_cfg, csrc, tok, max, from, r->zone, tr, &st, err);
        if (!got) {
            log_wopi(LOG_WARN, &l_getfile, err, st, csrc, tr);
            answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        }
    }
    return answer;
}

/*
* Function: onecopy_cobalt
*
* Description: A page of section ks copied to section kt through cobalt, as a
*              new page is added (onepage_cobalt): each try reads kt as the
*              host has it (wopi_cobalt, a Query Changes, into in), has the
*              worker make the request on it (the parameters in ppath,
*              onecopy_params_file; lokworker.c, run_onecopy; the request in
*              out, the worker's word in rpath) and sends it (onenote_put).
*              "gone": the page is not in its section any more, conflict.
*              Applied: onecopy_done. Coherency failure: another try, up to
*              ONESAVE_COBALT_TRIES. Returns the answer for the page. key is
*              the page's identity, keep whether the copy is named by its
*              page's GUID; where ks is not kt, the caller has put the page's
*              section beside the profile (onecopy_source).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       ks         unsigned          -               IN
*       kt         unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       ppath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       key        dsc$descriptor *  const           IN
*       keep       int               -               IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               in, out, ppath, rpath or key are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, onecopy_done, onecopy_params_file,
*               onenote_put, plat_file_size and 6 more: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onecopy_cobalt(rq *r, session *s, unsigned ks, unsigned kt, const url_t *csrc,
                                                   const struct dsc$descriptor *tok,
                                                   const struct dsc$descriptor *prof,
                                                   const struct dsc$descriptor *in,
                                                   const struct dsc$descriptor *out,
                                                   const struct dsc$descriptor *ppath,
                                                   const struct dsc$descriptor *rpath,
                                                   const struct dsc$descriptor *key, int keep, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(ppath);
    DSC_IN(rpath);
    DSC_IN(key);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_read, "cobalt request failed (reading the section a page is copied to)");
    static const $DESCRIPTOR(l_again, "OneNote: the section changed while a page was copied to it, read again");
    static const $DESCRIPTOR(r_changing, "it kept changing while the page was copied to it (coherency failure at "
                                         "every try)");
    static const $DESCRIPTOR(r_gone, "the page is not in its section any more: nothing copied");
    static const $DESCRIPTOR(r_params, "the request could not be prepared");
    static const $DESCRIPTOR(r_worker, "the worker did not write the request");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_query, "copyquery");
    static const $DESCRIPTOR(k_put, "copyput");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    static const $DESCRIPTOR(k_dot_cobalt, ".cobalt");
    static const $DESCRIPTOR(k_dot_none, ".none");
    static const $DESCRIPTOR(w_made, "made");
    static const $DESCRIPTOR(w_gone, "gone");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *ans = rq_dsc(r), *none = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *pq = rq_dsc(r), *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    struct dsc64$descriptor body, word;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    int64_t sent = 0;
    unsigned tries = 0;
    int st = 0, rc;
    buf result;

    /* the job directory's names, as a new page's under names of their own:
     * copyquery<kt>.xml, copyput<kt>.xml, the answer copyput<kt>.cobalt and
     * the worker's unused output copyput<kt>.none */
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, kt)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ans, &s->jobdir, &k_path_sep, &k_put, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(ans, kt)) ||
        !$VMS_STATUS_SUCCESS(str$concat(none, ans, &k_dot_none, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(pq, ans, &k_dot_xml, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$append(ans, &k_dot_cobalt))) {
        r->oom = 1;
        return &j_one_failed;
    }
    buf_init(&result, r->zone, 16u);
    wopi_cobalt_query(&body);
    while (!answer) {
        tries++;
        plat_remove_tree(in);
        plat_remove_tree(ans);
        plat_remove_tree(out);
        plat_remove_tree(rpath);
        /* the word of this try only */
        buf_free(&result);
        buf_init(&result, r->zone, 16u);
        /* the section the page goes to, as the host has it now */
        if (!wopi_cobalt(g_cfg, csrc, tok, &body, (const struct dsc$descriptor *) 0, q, max, in, r->zone, tr, &st,
                         err) || st != 200) {
            log_wopi(LOG_WARN, &l_read, err, st, csrc, tr);
            answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        } else if (!onecopy_params_file(r->zone, ppath, key, keep, ks != kt)) {
            str$concat(detail, &nb_node_at(nb, kt)->name, &k_sep2, &r_params, DSC_END);
            log_ref(r, LOG_ERROR, &l_one_uncopied, detail);
            answer = &j_one_failed;
        } else {
            /* the request on it, by the worker, and its word */
            rc = plat_run_worker(g_cfg, prof, in, out, err);
            dsc64_of(&word, &w_gone);
            if (rc != CONV_OK || !plat_read_file(rpath, &result, 16u)) {
                str$concat(detail, &nb_node_at(nb, kt)->name, &k_sep2, err->dsc$w_length ? err : &r_worker, DSC_END);
                worker_says(prof, detail);
                log_ref(r, LOG_WARN, &l_one_uncopied, detail);
                answer = &j_one_failed;
            } else if (dsc64_eq(&result.d, &word)) {
                worker_forget(prof);
                str$concat(detail, &nb_node_at(nb, ks)->name, &k_sep2, &r_gone, DSC_END);
                log_ref(r, LOG_INFO, &l_one_uncopied, detail);
                answer = &j_one_conflict;
            } else {
                dsc64_of(&word, &w_made);
                if (!dsc64_eq(&result.d, &word) || plat_file_size(out) <= 0) {
                    str$concat(detail, &nb_node_at(nb, kt)->name, &k_sep2, &r_worker, DSC_END);
                    worker_says(prof, detail);
                    log_ref(r, LOG_WARN, &l_one_uncopied, detail);
                    answer = &j_one_failed;
                } else {
                    worker_forget(prof);
                    plat_remove_tree(rpath);
                    answer = onenote_put(r, s, kt, csrc, tok, prof, out, pq, ans, none, rpath, tries, &l_one_uncopied,
                                         &l_again, &r_changing, tr, &sent);
                    if (answer == &j_one_ok) onecopy_done(r, s, ks, kt, keep, sent);
                }
            }
        }
        /* the parameters hold the request's random bytes: not left behind */
        plat_remove_tree(ppath);
    }
    buf_free(&result);
    plat_remove_tree(q);
    plat_remove_tree(pq);
    plat_remove_tree(ans);
    plat_remove_tree(none);
    return answer;
}

/*
* Function: h_onenote_copy
*
* Description: POST /oo/s/<id>/onecopy: s, the section a page is in; p, the
*              page's identity; t, the section it is copied to; m, 1 for a page
*              that is moved (above). The form is checked before anything is
*              asked of the host; then CheckFileInfo of t - and, for a move, of
*              s - says whether the host lets this user change it through
*              cobalt (onecopy_may_change); the page's section is read
*              (onecopy_source) unless it is t; the copy is made
*              (onecopy_cobalt). The editing view only; a slow request, which
*              needs a place at the gate, and the session's work lock is held
*              throughout, so no section of this view is read or saved
*              meanwhile.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, one_refuse,
*               onecopy_cobalt, onecopy_may_change and 3 more: changes dsc_nul,
*               g_evsrc, g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied to a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_copy(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(w_what, "a page's copy");
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(p_p, "p");
    static const $DESCRIPTOR(p_t, "t");
    static const $DESCRIPTOR(p_m, "m");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_copy, "copy");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_dot_onecopy, ".onecopy");
    static const $DESCRIPTOR(k_params, ".copy");
    static const $DESCRIPTOR(k_from, ".from");
    static const $DESCRIPTOR(k_result, ".result");
    const struct dsc$descriptor *answer = &j_one_failed, *no;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor form, *v = rq_dsc(r), *key = rq_dsc(r), *tok = rq_dsc(r), *stok = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *prof = rq_dsc(r), *in = rq_dsc(r), *out = rq_dsc(r);
    struct dsc$descriptor *ppath = rq_dsc(r), *rpath = rq_dsc(r), *from = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t sec = 0, to = 0, mode = 0;
    unsigned ks = NB_NODES_MAX, kt = NB_NODES_MAX;
    int named = 0, entered = 0;
    url_t csrc, ssrc;
    wopi_trace tr;

    url_init(&csrc);
    url_init(&ssrc);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));

    /* the form, in the editing view of a notebook; a refusal is logged
     * (one_refuse). The page's identity goes into the worker's parameters
     * as a line: nothing but its form is let through (onever_key_ok, with
     * the versions of a page above) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length)) ||
        param_get(&form, &p_s, 1, v) != 1 || !dsc_to_u64(v, &sec) || param_get(&form, &p_t, 1, v) != 1 ||
        !dsc_to_u64(v, &to) || param_get(&form, &p_m, 1, v) != 1 || !dsc_to_u64(v, &mode) || mode > 1u ||
        param_get(&form, &p_p, 1, key) != 1 || !onever_key_ok(key)) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    sess_work(s);
    ks = sec < nb->n && !nb_node_at(nb, sec)->group ? (unsigned) sec : NB_NODES_MAX;
    kt = to < nb->n && !nb_node_at(nb, to)->group ? (unsigned) to : NB_NODES_MAX;
    sess_work_done(s);
    if (ks == NB_NODES_MAX || kt == NB_NODES_MAX) {
        one_refuse(r, &w_what, &r_one_section);
        goto out;
    }

    /* a slow request: a place at the gate, and the session's work lock */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    /* jobdir/copy<t>.one and copy<t>.onecopy: names of this file's own; the
     * parameters, the page's section and the worker's word beside the
     * profile, as the worker looks for them */
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_copy, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, kt)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_copy, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, kt)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_onecopy)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ppath, prof, &k_params, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(from, prof, &k_from, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(rpath, prof, &k_result, DSC_END))) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    plat_remove_tree(from);
    /* the address and token of the section the page goes to, as its view
     * fetched it (nb_section), and whether the user may change it */
    if (!nb_section_src(s, nb_node_at(nb, kt), &csrc, tok, why)) {
        str$concat(detail, &nb_node_at(nb, kt)->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_one_uncopied, detail);
        goto unlock_work;
    }
    no = onecopy_may_change(r, s, kt, &csrc, tok, &tr);
    if (no) {
        answer = no;
        goto unlock_work;
    }
    if (ks != kt) {
        /* the page's own section: asked, for a move, whether the page can
         * be taken out of it afterwards - before anything is copied -,
         * then read */
        if (!nb_section_src(s, nb_node_at(nb, ks), &ssrc, stok, why)) {
            str$concat(detail, &nb_node_at(nb, ks)->name, &k_sep2, why, DSC_END);
            log_ref(r, LOG_WARN, &l_one_uncopied, detail);
            goto unlock_work;
        }
        no = mode ? onecopy_may_change(r, s, ks, &ssrc, stok, &tr) : (const struct dsc$descriptor *) 0;
        if (!no) no = onecopy_source(r, s, ks, &ssrc, stok, from, &tr);
        if (no) {
            answer = no;
            goto unlock_work;
        }
    }
    answer = onecopy_cobalt(r, s, ks, kt, &csrc, tok, prof, in, out, ppath, rpath, key, (int) mode, &tr);
unlock_work:
    if (named) {
        plat_remove_tree(in);
        plat_remove_tree(out);
        plat_remove_tree(ppath);
        plat_remove_tree(rpath);
        plat_remove_tree(from);
        worker_forget(prof);
    }
    sess_work_done(s);
    plain(r, 200, &ct_json, answer);
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(tok);
    dsc_wipe(stok);
    url_free(&csrc);
    url_free(&ssrc);
    wopi_trace_free(&tr);
}

/* ---- a change to a page: POST onechange, POST oneup -------------------------
 *
 * What the editing page changes on a page (web/onenote.js): text typed on an
 * empty place of it or dropped onto it (a new outline), an outline edited -
 * its text, the look of its runs, its paragraphs' styles, lists and levels
 * (the outline with new paragraphs) -, a picture dropped onto it, an outline
 * or a picture taken away or moved, ink drawn, erased or moved (the Draw
 * tab: onepkg.h, one_pkg_ink), what lies on it brought forward or sent
 * back (Arrange: one_pkg_arrange) - and the page itself taken out of the
 * section (the page list's menu: "unpage"), made a subpage or a page again
 * (the menu's Increase Indent and Decrease Indent: "level") or one of its
 * versions taken off its history (a version's bar: "unversion"). Through
 * cobalt only, as a new page
 * (above): each try reads the section as the host has it, has the worker
 * make the request on it (lokworker.c, run_onechange; onepkg.h, "changes to
 * a page through cobalt") and sends it (onenote_put); coherency failure,
 * another try.
 *
 * POST onechange?s=<section>: the body is the change as the page describes
 * it, in the form run_onechange reads (its first line says which change: an
 * outline, a picture, a removal, a page's removal, a version's, a page's
 * level, a move, ink, Arrange;
 * then, for an outline,
 * its formats, paragraphs and runs, for ink its containers to take away,
 * pens and strokes, for Arrange what it moves, a line each) - UTF-8, lines
 * ended by a line feed,
 * no control character but a tab and the vertical tab of a line break, at
 * most 65535 bytes; checked here for that form only (onechange_body_ok):
 * what it says is the worker's to read, in its sandbox. The answer is JSON
 * as for a new page: {"ok":true}, or {"ok":false,"why":...} - "conflict"
 * (the page, the outline or a paragraph to be kept was taken away
 * meanwhile, or the section kept changing), "unsupported", "denied",
 * "failed".
 *
 * A picture is too large for one request (a request's body is at most
 * RQ_MAX_FORM): the page uploads it first, in parts, POST oneup?s=<section>
 * &n=<i> with i from 0, each part a file of the job directory (up<i>.bin;
 * part 0 begins a new upload and takes away the one before), at most
 * ONEUP_MAX bytes in all. The upload is the picture's file and, where it
 * has one, its web version after it; the change's first line ends with the
 * size of the file, and the service splits the upload there into
 * "<profile>.pic" and "<profile>.web" for the worker - each a PNG or a
 * JPEG by its first bytes, the file's matching the extension the line names
 * (onechange_pictures). The upload is taken away when the change is done,
 * made or not. */
static const $DESCRIPTOR(l_one_changed, "OneNote: page changed");
static const $DESCRIPTOR(l_one_unchanged, "OneNote: page not changed");
#define ONEUP_MAX       (64u * MB)    /* a picture and its web version, at most */
#define ONEUP_PARTS_MAX 4096u         /* ... in so many parts at most         */

/*
* Function: onechange_body_ok
*
* Description: 1 if body has the form of a change as the editing page sends it
*              (above): text of 1 to 65535 bytes, valid UTF-8, every line ended
*              by a line feed, no control character in it but a tab and the
*              vertical tab, its first word "outline", "picture", "remove",
*              "unpage", "unversion", "level", "move", "ink", "arrange" or
*              "repair". The change is in t then - a view of body as a string.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       body       dsc64$descriptor *  const           IN
*       t          dsc$descriptor *    -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if body is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A move of an outline or a picture accepted (move)
*   2026-12-20  Bruli       Claude       An ink change accepted (ink)
*   2026-12-21  Bruli       Claude       An Arrange change accepted (arrange)
*   2026-12-22  Bruli       Claude       A picture's repair accepted (repair)
*   2026-12-22  Bruli       Claude       A page taken out of the section accepted (unpage)
*   2026-12-22  Bruli       Claude       "unversion": a version taken off its page's history
*   2026-12-22  Bruli       Claude       "level": a page made a subpage, or a subpage a page
*
* Copyright: (C) Bruli, 2026
*
*/
static int onechange_body_ok(const struct dsc64$descriptor *body, struct dsc$descriptor *t)
{
    DSC64_IN(body);
    static const $DESCRIPTOR(k_outline, "outline ");
    static const $DESCRIPTOR(k_picture, "picture ");
    static const $DESCRIPTOR(k_remove, "remove ");
    static const $DESCRIPTOR(k_unpage, "unpage ");
    static const $DESCRIPTOR(k_unversion, "unversion ");
    static const $DESCRIPTOR(k_level, "level ");
    static const $DESCRIPTOR(k_repair, "repair ");
    static const $DESCRIPTOR(k_move, "move ");
    static const $DESCRIPTOR(k_ink, "ink ");
    static const $DESCRIPTOR(k_arrange, "arrange ");
    struct dsc$descriptor head;
    unsigned short i;
    int ok = body->dsc64$q_length >= 2u && body->dsc64$q_length <= 65535u &&
             $VMS_STATUS_SUCCESS(dsc64_text(t, body, 0, body->dsc64$q_length)) && utf8_valid_dx(t) &&
             ch_at(t, t->dsc$w_length - 1) == '\n';
    for (i = 0; ok && i < t->dsc$w_length; i++) {
        unsigned char c = (unsigned char) ch_at(t, i);
        ok = c >= 0x20u ? c != 0x7Fu : c == '\n' || c == '\t' || c == 0x0Bu;
    }
    if (ok) {
        dsc_part(&head, t, 0, 10);
        ok = str$compare_eql(&head, &k_unversion) == 0;
        dsc_part(&head, t, 0, 8);
        ok = ok || str$compare_eql(&head, &k_outline) == 0 || str$compare_eql(&head, &k_picture) == 0 ||
             str$compare_eql(&head, &k_arrange) == 0;
        dsc_part(&head, t, 0, 7);
        ok = ok || str$compare_eql(&head, &k_remove) == 0 || str$compare_eql(&head, &k_repair) == 0 ||
             str$compare_eql(&head, &k_unpage) == 0;
        dsc_part(&head, t, 0, 6);
        ok = ok || str$compare_eql(&head, &k_level) == 0;
        dsc_part(&head, t, 0, 5);
        ok = ok || str$compare_eql(&head, &k_move) == 0;
        dsc_part(&head, t, 0, 4);
        ok = ok || str$compare_eql(&head, &k_ink) == 0;
    }
    return ok;
}

/*
* Function: onechange_params_file
*
* Description: The parameters of the worker's request for a change
*              (lokworker.c, run_onechange) in the file path: "onechange 2",
*              ONENEW_RND random bytes in hexadecimal - fresh for each try, as
*              each request has GUIDs of its own - the time now as a FILETIME,
*              the user's name (one_author_line: OneNote shows it beside what
*              the change writes), a line each, then the change as the page
*              sent it (body). 1, or 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       path       dsc$descriptor *  const           IN
*       author     dsc$descriptor *  const           IN
*       body       dsc$descriptor *  const           IN
*       now_ms     uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path, author
*               or body are not a valid descriptor.
*               Through plat_remove_tree, plat_write_file: changes w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-20  Bruli       Claude       onechange 2: the user's name on its second line
*   2026-12-22  Bruli       Claude       The time is the caller's, who also tells it to the page
*
* Copyright: (C) Bruli, 2026
*
*/
static int onechange_params_file(unsigned int zone, const struct dsc$descriptor *path,
                                 const struct dsc$descriptor *author, const struct dsc$descriptor *body,
                                 uint64_t now_ms)
{
    DSC_IN(path);
    DSC_IN(author);
    DSC_IN(body);
    static const $DESCRIPTOR(k_head, "onechange 2\n");
    static const $DESCRIPTOR(k_nl, "\n");
    /* milliseconds from 1601-01-01 to 1970-01-01 */
    const uint64_t epoch_ms = 11644473600000ull;
    unsigned char rnd[ONENEW_RND];
    struct dsc$descriptor rnd_d;
    $DESCRIPTOR_D(hex);
    buf params;
    int ok;
    dsc_view(&rnd_d, rnd, sizeof rnd);
    buf_init(&params, zone, 70000u);
    plat_remove_tree(path);
    ok = plat_random(&rnd_d) && $VMS_STATUS_SUCCESS(dsc_append_hex(&hex, &rnd_d)) && buf_append(&params, &k_head) &&
         buf_append(&params, &hex) && buf_append(&params, &k_nl) &&
         buf_append_u64(&params, (now_ms + epoch_ms) * 10000u) && buf_append(&params, &k_nl) &&
         one_author_line(&params, author) && buf_append(&params, &k_nl) &&
         buf_append(&params, body) && plat_write_file(path, &params.d);
    dsc_wipe(&hex);
    str$free1_dx(&hex);
    mem_fill(rnd, 0, sizeof rnd);
    buf_free(&params);
    return ok;
}

/*
* Function: oneup_part_path
*
* Description: The name of part i of the session's upload (above): up<i>.bin in
*              its job directory, into path. 1, or 0 (no memory).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          session *         const           IN
*       i          unsigned          -               IN
*       path       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (pictures uploaded in parts)
*
* Copyright: (C) Bruli, 2026
*
*/
static int oneup_part_path(const session *s, unsigned i, struct dsc$descriptor *path)
{
    BLK_IN(s, session);
    DSC_IN(path);
    static const $DESCRIPTOR(k_up, "up");
    static const $DESCRIPTOR(k_dot_bin, ".bin");
    return $VMS_STATUS_SUCCESS(str$concat(path, &s->jobdir, &k_path_sep, &k_up, DSC_END)) &&
           $VMS_STATUS_SUCCESS(dsc_append_u64(path, i)) && $VMS_STATUS_SUCCESS(str$append(path, &k_dot_bin));
}

/*
* Function: oneup_forget
*
* Description: The session's upload taken away: each of its parts' files, and
*              its count and size set to none. Under the session's work lock.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through plat_remove_tree: changes w_nul; creates, moves or
*               deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (pictures uploaded in parts)
*   2026-12-18  Bruli       Claude       One course (rule 17); the notebook checked as a control block
*
* Copyright: (C) Bruli, 2026
*
*/
static void oneup_forget(rq *r, session *s)
{
    BLK_IN(s, session);
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *path = rq_dsc(r);
    unsigned i;
    BLK_IN_OPT(nb, notebook);
    /* a session that has no notebook open has no upload either */
    if (nb) {
        for (i = 0; i < nb->up_parts; i++)
            if (oneup_part_path(s, i, path)) plat_remove_tree(path);
        nb->up_parts = 0;
        nb->up_bytes = 0;
    }
}

/*
* Function: onechange_pictures
*
* Description: The session's upload split for the worker: its first olen bytes
*              into pic ("<profile>.pic"), the rest into web ("<profile>.web",
*              empty where there is no web version) - the parts read one after
*              another into one block (they hold ONEUP_MAX bytes at most). The
*              file must begin as a PNG does (ext ".png") or a JPEG (".jpg"),
*              and a web version as one or the other. 1, or 0 - with the reason
*              in why - for an upload of another size than the page said, or
*              files of another kind.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         const           IN
*       olen       uint64_t          -               IN
*       ext        dsc$descriptor *  const           IN
*       pic        dsc$descriptor *  const           IN
*       web        dsc$descriptor *  const           IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext, pic,
*               web or why are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through plat_read_file, plat_remove_tree, plat_write_file:
*               changes w_nul; writes files, pipes or devices; creates, moves
*               or deletes files and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (pictures dropped on a page)
*   2026-12-18  Bruli       Claude       Heads read through the descriptor (dsc64_get); one course (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onechange_pictures(rq *r, const session *s, uint64_t olen, const struct dsc$descriptor *ext,
                              const struct dsc$descriptor *pic, const struct dsc$descriptor *web,
                              struct dsc$descriptor *why)
{
    BLK_IN(s, session);
    DSC_IN(ext);
    DSC_IN(pic);
    DSC_IN(web);
    DSC_IN(why);
    static const uint8_t k_png_sig[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
    static const uint8_t k_jpg_sig[3] = { 0xFF, 0xD8, 0xFF };
    static const $DESCRIPTOR(k_png, ".png");
    static const $DESCRIPTOR(k_jpg, ".jpg");
    static const $DESCRIPTOR(r_size, "the picture uploaded is not as large as the page said");
    static const $DESCRIPTOR(r_kind, "the picture is not a PNG or a JPEG as its name says, or its web version neither");
    static const $DESCRIPTOR(r_write, "the picture could not be put where the worker reads it");
    const notebook *nb = (const notebook *) s->notebook;
    struct dsc$descriptor *path = rq_dsc(r);
    struct dsc64$descriptor part;
    uint8_t head[sizeof k_png_sig], whead[sizeof k_png_sig];
    buf all;
    unsigned i;
    uint64_t rest = 0;
    int ok, png, jpg;
    BLK_IN_OPT(nb, notebook);

    /* the notebook checked before its fields are read: an upload there is */
    ok = nb && nb->up_parts && olen && olen <= nb->up_bytes;
    buf_init(&all, r->zone, (size_t) ONEUP_MAX);
    for (i = 0; ok && i < nb->up_parts; i++) ok = oneup_part_path(s, i, path) && plat_read_file(path, &all, ONEUP_MAX);
    ok = ok && all.d.dsc64$q_length == nb->up_bytes;
    if (!ok) {
        str$copy_dx(why, &r_size);
    } else {
        rest = all.d.dsc64$q_length - olen;
        /* the file: its first bytes, read through the descriptor (README,
         * coding standard 13: no pointer into the buffer), and its
         * extension */
        png = olen >= sizeof k_png_sig && dsc64_get(head, sizeof k_png_sig, &all.d, 0) &&
              mem_eq(head, k_png_sig, sizeof k_png_sig);
        jpg = olen >= sizeof k_jpg_sig && dsc64_get(head, sizeof k_jpg_sig, &all.d, 0) &&
              mem_eq(head, k_jpg_sig, sizeof k_jpg_sig);
        ok = (png && str$compare_eql(ext, &k_png) == 0) || (jpg && str$compare_eql(ext, &k_jpg) == 0);
        /* the web version, where there is one: a PNG or a JPEG */
        if (ok && rest) {
            ok = (rest >= sizeof k_png_sig && dsc64_get(whead, sizeof k_png_sig, &all.d, olen) &&
                  mem_eq(whead, k_png_sig, sizeof k_png_sig)) ||
                 (rest >= sizeof k_jpg_sig && dsc64_get(whead, sizeof k_jpg_sig, &all.d, olen) &&
                  mem_eq(whead, k_jpg_sig, sizeof k_jpg_sig));
        }
        if (!ok) str$copy_dx(why, &r_kind);
    }
    if (ok) {
        plat_remove_tree(pic);
        plat_remove_tree(web);
        dsc64_part(&part, &all.d, 0, olen);
        ok = plat_write_file(pic, &part);
        dsc64_part(&part, &all.d, olen, rest);
        ok = ok && plat_write_file(web, &part);
        if (!ok) str$copy_dx(why, &r_write);
    }
    buf_free(&all);
    return ok;
}

/*
* Function: onechange_done
*
* Description: A change made to section k: the section is read again from the
*              host when it is next shown (as after a new page, onepage_done),
*              and the log says so - the section, what changed (what), the size
*              of the request.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       what       dsc$descriptor *  const           IN
*       bytes      int64_t           -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_ref, plat_remove_tree: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void onechange_done(rq *r, session *s, unsigned k, const struct dsc$descriptor *what, int64_t bytes)
{
    BLK_IN(s, session);
    DSC_IN(what);
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_cobalt, " bytes by a Put Changes through cobalt)");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_dot_html, ".html");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *html = rq_dsc(r), *detail = rq_dsc(r);
    nb_node_at(nb, k)->state = NB_NEW;
    nb_node_at(nb, k)->late = 1;
    if ($VMS_STATUS_SUCCESS(str$concat(html, &s->jobdir, &k_path_sep, &k_out, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_append_u64(html, k)) && $VMS_STATUS_SUCCESS(str$append(html, &k_dot_html)))
        plat_remove_tree(html);
    /* a log line: its STR$ statuses are not checked (dsc.h) */
    str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, what, &k_open, DSC_END);
    dsc_append_u64(detail, bytes > 0 ? (uint64_t) bytes : 0u);
    str$append(detail, &k_cobalt);
    log_ref(r, LOG_INFO, &l_one_changed, detail);
}

/* bytes of the worker's word after a change, at most: "made" and the
 * identity of each paragraph of an outline (lokworker.c, run_onechange:
 * 200 at most, 32 hexadecimal digits, a full stop and up to ten digits) */
#define ONECHANGE_RESULT_MAX 16384u
#define CHG_IDS_MAX 200u    /* paragraphs of an outline (onepkg.h, one_pkg_put_outline) */

/*
* Function: onechange_answer
*
* Description: The answer to the editing page for a change that was made, from
*              the worker's word (result: "made", then for an outline each
*              paragraph's content after the change, a line each): {"ok":true,
*              "t":..., "keys":[...]} with those identities, which the page
*              takes as its paragraphs' own (web/onenote.js), or {"ok":true}
*              where there are none. "t" is when the change was made (when:
*              seconds since 1970-01-01 UTC, the time the request was made
*              with): the time the section now has for what the change wrote
*              - who changed a paragraph when, when a note tag was put there or
*              done -, which the page must know to send the same again with the
*              paragraph's next change, and cannot take from a clock of its
*              own. The worker opens documents of others and is not trusted
*              with the page: an identity must have the form the view writes
*              (onesave_key_ok), and a word with anything else answers without
*              keys - the change is made all the same, and the page treats its
*              paragraphs as new the next time.
*
*              With the keys, who the change was written by (author, the name
*              the worker was given: onenote_writer), as the view marks a
*              paragraph (oneauthor.h; onehtml.c, para_open): "who":{"n": the
*              name, "i": the initials, "c": the colour}, so that the page
*              marks the paragraphs it sent with their text as written by that
*              person without reading the page again. None where the name is
*              not known (the changed paragraphs keep their marks then, as the
*              writer keeps who wrote them).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          rq *                -               IN/OUT
*       result     dsc64$descriptor *  const           IN
*       author     dsc$descriptor *    const           IN
*       when       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if result or
*               author are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the paragraphs' identities after a change, for the page)
*   2026-12-20  Bruli       Claude       Names the user, initials and colour ("who") for the marks
*   2026-12-22  Bruli       Claude       Says when the change was made ("t")
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onechange_answer(rq *r, const struct dsc64$descriptor *result,
                                                     const struct dsc$descriptor *author, uint64_t when)
{
    DSC64_IN(result);
    DSC_IN(author);
    static const $DESCRIPTOR(k_head, "{\"ok\":true,\"t\":");
    static const $DESCRIPTOR(k_keys, ",\"keys\":[");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_end, "]}");
    static const $DESCRIPTOR(k_who, "],\"who\":{\"n\":\"");
    static const $DESCRIPTOR(k_ini, "\",\"i\":\"");
    static const $DESCRIPTOR(k_col, "\",\"c\":");
    static const $DESCRIPTOR(k_who_end, "}}");
    uint8_t ini_[ONE_INITIALS_MAX];
    char who_[ONE_AUTHOR_LINE_MAX];
    struct dsc64$descriptor name64, ini;
    struct dsc$descriptor ini_text, who, name;
    size_t nini = 0;
    struct dsc$descriptor *json = rq_dsc(r), line;
    struct dsc64$descriptor piece;
    uint64_t at = 4, end, len = result->dsc64$q_length;  /* past "made" */
    size_t n = 0;
    int ok = len > at && $VMS_STATUS_SUCCESS(str$copy_dx(json, &k_head)) &&
             $VMS_STATUS_SUCCESS(dsc_append_u64(json, when)) && $VMS_STATUS_SUCCESS(str$append(json, &k_keys));
    /* each line: its line feed, then the identity up to the next one */
    while (ok && at < len) {
        ok = rd_u8(result, at) == '\n';
        at++;
        for (end = at; ok && end < len && rd_u8(result, end) != '\n'; end++) {}
        dsc64_part(&piece, result, at, end - at);
        ok = ok && n < CHG_IDS_MAX && $VMS_STATUS_SUCCESS(dsc64_text(&line, &piece, 0, end - at)) &&
             onesave_key_ok(&line) && (n == 0 || $VMS_STATUS_SUCCESS(str$append(json, &k_comma))) &&
             $VMS_STATUS_SUCCESS(str$append(json, &k_quote)) && $VMS_STATUS_SUCCESS(str$append(json, &line)) &&
             $VMS_STATUS_SUCCESS(str$append(json, &k_quote));
        n++;
        at = end;
    }
    /* who wrote it, where the name is known: the name as the worker got
     * it (one_author_clean), the initials and the colour made from it as
     * the view makes them; the name and the initials escaped as text from
     * outside is (json_text_append) */
    dsc_view(&who, who_, sizeof who_);
    one_author_clean(author, &who, &name);
    dsc64_of(&name64, &name);
    dsc64_view(&ini, ini_, sizeof ini_);
    if (name.dsc$w_length) nini = one_author_initials(&name64, &ini);
    if (ok && nini) {
        $DESCRIPTOR_D(esc_name);
        $DESCRIPTOR_D(esc_ini);
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&ini_text, &ini, 0, nini)) &&
             $VMS_STATUS_SUCCESS(json_text_append(&esc_name, &name, PEOPLE_NAME_MAX)) &&
             $VMS_STATUS_SUCCESS(json_text_append(&esc_ini, &ini_text, ONE_INITIALS_MAX)) &&
             $VMS_STATUS_SUCCESS(str$concat(json, json, &k_who, &esc_name, &k_ini, &esc_ini, &k_col, DSC_END)) &&
             $VMS_STATUS_SUCCESS(dsc_append_u64(json, one_author_colour(&name64))) &&
             $VMS_STATUS_SUCCESS(str$append(json, &k_who_end));
        str$free1_dx(&esc_name);
        str$free1_dx(&esc_ini);
    } else {
        ok = ok && $VMS_STATUS_SUCCESS(str$append(json, &k_end));
    }
    return ok ? json : &j_one_ok;
}

/*
* Function: onechange_cobalt
*
* Description: A change to section k through cobalt, as onepage_cobalt adds a
*              page: each try reads the section as the host has it
*              (wopi_cobalt, a Query Changes, into in), has the worker make the
*              request on it (the parameters in ppath, onechange_params_file;
*              lokworker.c, run_onechange; the request in out, its word in
*              rpath) and sends it (onenote_put). The worker's "gone" - what
*              the change is for was taken away meanwhile - is a conflict, and
*              no request is sent. Made: onechange_done. Coherency failure:
*              another try, up to ONESAVE_COBALT_TRIES. Returns the answer for
*              the page. author is who makes the change, the name OneNote shows
*              beside the paragraphs it writes (onenote_writer).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       k          unsigned          -               IN
*       csrc       url_t *           const           IN
*       tok        dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       ppath      dsc$descriptor *  const           IN
*       rpath      dsc$descriptor *  const           IN
*       body       dsc$descriptor *  const           IN
*       what       dsc$descriptor *  const           IN
*       author     dsc$descriptor *  const           IN
*       tr         wopi_trace *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tok, prof,
*               in, out, ppath, rpath, body, what or author are not a valid
*               descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session, csrc is not a valid url_t or tr is not a valid
*               wopi_trace.
*               Through log_ref, log_wopi, onechange_done,
*               onechange_params_file, onenote_put, plat_file_size and 6 more:
*               changes dsc_nul, g_evsrc, g_logdate, g_logfile and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; starts, ends or
*               controls processes and jobs; sends on the network; changes
*               security settings of objects; writes the Event Log; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The writer's name to the worker; the paragraphs' identities answered
*   2026-12-20  Bruli       Claude       Passes the user's name to onechange_answer
*   2026-12-22  Bruli       Claude       One time a try, for the request and for the page
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *onechange_cobalt(rq *r, session *s, unsigned k, const url_t *csrc,
                                                     const struct dsc$descriptor *tok,
                                                     const struct dsc$descriptor *prof,
                                                     const struct dsc$descriptor *in,
                                                     const struct dsc$descriptor *out,
                                                     const struct dsc$descriptor *ppath,
                                                     const struct dsc$descriptor *rpath,
                                                     const struct dsc$descriptor *body,
                                                     const struct dsc$descriptor *what,
                                                     const struct dsc$descriptor *author, wopi_trace *tr)
{
    BLK_IN(s, session);
    BLK_IN(csrc, url_t);
    DSC_IN(tok);
    DSC_IN(prof);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(ppath);
    DSC_IN(rpath);
    DSC_IN(body);
    DSC_IN(what);
    DSC_IN(author);
    BLK_IN(tr, wopi_trace);
    static const $DESCRIPTOR(l_read, "cobalt request failed (reading the section to change a page)");
    static const $DESCRIPTOR(l_again, "OneNote: the section changed while a page was changed, read again");
    static const $DESCRIPTOR(r_changing, "it kept changing while the page was changed (coherency failure at every "
                                         "try)");
    static const $DESCRIPTOR(r_gone, "what the change is for - the page, the outline or a paragraph to be kept - "
                                     "was taken away meanwhile: nothing changed");
    static const $DESCRIPTOR(r_params, "the request could not be prepared");
    static const $DESCRIPTOR(r_worker, "the worker did not write the request");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_query, "changequery");
    static const $DESCRIPTOR(k_put, "changeput");
    static const $DESCRIPTOR(k_dot_xml, ".xml");
    static const $DESCRIPTOR(k_dot_cobalt, ".cobalt");
    static const $DESCRIPTOR(k_dot_none, ".none");
    static const $DESCRIPTOR(w_made, "made");
    static const $DESCRIPTOR(w_gone, "gone");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *q = rq_dsc(r), *ans = rq_dsc(r), *none = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *pq = rq_dsc(r), *detail = rq_dsc(r);
    const struct dsc$descriptor *answer = (const struct dsc$descriptor *) 0;
    struct dsc64$descriptor qbody, word, head;
    uint64_t max = (uint64_t) g_cfg->max_file_mb * MB;
    uint64_t now = 0;      /* when this try began (milliseconds since 1970) */
    int64_t sent = 0;
    unsigned tries = 0;
    int st = 0, rc, made;
    buf result;

    /* the job directory's names, as a new page's under names of their own */
    if (!$VMS_STATUS_SUCCESS(str$concat(q, &s->jobdir, &k_path_sep, &k_query, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(q, k)) || !$VMS_STATUS_SUCCESS(str$append(q, &k_dot_xml)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ans, &s->jobdir, &k_path_sep, &k_put, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(ans, k)) || !$VMS_STATUS_SUCCESS(str$concat(none, ans, &k_dot_none, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(pq, ans, &k_dot_xml, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$append(ans, &k_dot_cobalt))) {
        r->oom = 1;
        return &j_one_failed;
    }
    buf_init(&result, r->zone, ONECHANGE_RESULT_MAX);
    wopi_cobalt_query(&qbody);
    while (!answer) {
        tries++;
        /* the time this try's request is made with - and, once the host has
         * taken it, the time the page is told the change was made at
         * (onechange_answer): one value, so that the page knows the times
         * the section has */
        now = plat_now_ms();
        plat_remove_tree(in);
        plat_remove_tree(ans);
        plat_remove_tree(out);
        plat_remove_tree(rpath);
        /* the word of this try only */
        buf_free(&result);
        buf_init(&result, r->zone, ONECHANGE_RESULT_MAX);
        /* the section as the host has it now */
        if (!wopi_cobalt(g_cfg, csrc, tok, &qbody, (const struct dsc$descriptor *) 0, q, max, in, r->zone, tr, &st,
                         err) || st != 200) {
            log_wopi(LOG_WARN, &l_read, err, st, csrc, tr);
            answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        } else if (!onechange_params_file(r->zone, ppath, author, body, now)) {
            str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_params, DSC_END);
            log_ref(r, LOG_ERROR, &l_one_unchanged, detail);
            answer = &j_one_failed;
        } else {
            /* the request on it, by the worker, and its word */
            rc = plat_run_worker(g_cfg, prof, in, out, err);
            if (rc != CONV_OK || !plat_read_file(rpath, &result, ONECHANGE_RESULT_MAX)) {
                str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, err->dsc$w_length ? err : &r_worker, DSC_END);
                worker_says(prof, detail);
                log_ref(r, LOG_WARN, &l_one_unchanged, detail);
                answer = &j_one_failed;
            } else {
                dsc64_of(&word, &w_gone);
                if (dsc64_eq(&result.d, &word)) {
                    worker_forget(prof);
                    str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_gone, DSC_END);
                    log_ref(r, LOG_INFO, &l_one_unchanged, detail);
                    answer = &j_one_conflict;
                } else {
                    /* "made", alone or before the paragraphs' identities
                     * (lokworker.c, run_onechange) */
                    dsc64_of(&word, &w_made);
                    made = result.d.dsc64$q_length >= word.dsc64$q_length;
                    if (made) {
                        dsc64_part(&head, &result.d, 0, word.dsc64$q_length);
                        made = dsc64_eq(&head, &word) && (result.d.dsc64$q_length == word.dsc64$q_length ||
                                                          rd_u8(&result.d, word.dsc64$q_length) == '\n');
                    }
                    if (!made || plat_file_size(out) <= 0) {
                        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_worker, DSC_END);
                        worker_says(prof, detail);
                        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
                        answer = &j_one_failed;
                    } else {
                        worker_forget(prof);
                        plat_remove_tree(rpath);
                        answer = onenote_put(r, s, k, csrc, tok, prof, out, pq, ans, none, rpath, tries,
                                             &l_one_unchanged, &l_again, &r_changing, tr, &sent);
                        if (answer == &j_one_ok) {
                            onechange_done(r, s, k, what, sent);
                            answer = onechange_answer(r, &result.d, author, now / 1000u);
                        }
                    }
                }
            }
        }
        /* the parameters hold the request's random bytes: not left behind */
        plat_remove_tree(ppath);
    }
    buf_free(&result);
    plat_remove_tree(q);
    plat_remove_tree(pq);
    plat_remove_tree(ans);
    plat_remove_tree(none);
    return answer;
}

/*
* Function: h_onenote_upload
*
* Description: POST /oo/s/<id>/oneup?s=<section>&n=<i>: part i of a picture the
*              editing page uploads (above): its body, 1 to RQ_MAX_FORM bytes,
*              written as up<i>.bin into the job directory. Part 0 takes away
*              the upload before; every other part must be the next one, and
*              the parts together at most ONEUP_MAX bytes in ONEUP_PARTS_MAX
*              parts. {"ok":true}, or {"ok":false,"why":"failed"}; a request
*              not of the editing view of a notebook, or of a part out of
*              order, is a bad request. Under the session's work lock.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through one_refuse, oneup_forget, plat_remove_tree,
*               plat_write_file: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (pictures uploaded in parts)
*   2026-12-18  Bruli       Claude       The size limit written as what is left (rule 13)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A refusal logged and answered as JSON (one_refuse)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_upload(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(w_what, "a part of a picture");
    static const $DESCRIPTOR(r_order, "a part out of order, or more than a picture's upload may hold");
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor *v = rq_dsc(r), *path = rq_dsc(r);
    uint64_t sec = 0, n = 0, len = r->body.dsc64$q_length;
    int ok;

    /* a refusal is logged (one_refuse) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        return;
    }
    if (r->body_too_big || !len || len > RQ_MAX_FORM || param_get(&r->query, &p_s, 0, v) != 1 ||
        !dsc_to_u64(v, &sec) || param_get(&r->query, &p_n, 0, v) != 1 || !dsc_to_u64(v, &n)) {
        one_refuse(r, &w_what, &r_one_form);
        return;
    }
    if (sec >= nb->n || nb_node_at(nb, sec)->group) {
        one_refuse(r, &w_what, &r_one_section);
        return;
    }
    sess_work(s);
    if (n == 0) oneup_forget(r, s);
    /* the parts in order, and no more bytes than ONEUP_MAX in all: the sum
     * written as what is left, which cannot wrap (README, coding standard
     * 13; up_bytes never exceeds ONEUP_MAX, this check keeps it so) */
    ok = n == nb->up_parts && n < ONEUP_PARTS_MAX && nb->up_bytes <= ONEUP_MAX && len <= ONEUP_MAX - nb->up_bytes;
    if (!ok) {
        sess_work_done(s);
        one_refuse(r, &w_what, &r_order);
        return;
    }
    ok = oneup_part_path(s, (unsigned) n, path);
    if (ok) {
        plat_remove_tree(path);
        ok = plat_write_file(path, &r->body);
    }
    if (ok) {
        nb->up_parts++;
        nb->up_bytes += len;
    }
    sess_work_done(s);
    plain(r, 200, &ct_json, ok ? &j_one_ok : &j_one_failed);
}

/*
* Function: h_onenote_change
*
* Description: POST /oo/s/<id>/onechange?s=<section>: a change to a page of
*              that section (above). The body's form is checked first
*              (onechange_body_ok) - for a picture also the upload, split into
*              the worker's two files (onechange_pictures) once the host has
*              been asked -; then CheckFileInfo of the section, as for a new
*              page: a host that offers no cobalt for it is answered
*              "unsupported", one that does not let this user change it
*              "denied"; then the change (onechange_cobalt). The editing view
*              only; its work lock is held throughout. A picture's upload is
*              taken away afterwards, whatever came of the change.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, log_wopi, one_refuse,
*               onechange_cobalt and 5 more: changes dsc_nul, g_evsrc,
*               g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       The picture extension's copy checked (rule 14)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A move logged as an outline or a picture moved
*   2026-12-19  Bruli       Claude       A refusal logged and answered as JSON (one_refuse)
*   2026-12-20  Bruli       Claude       The writer named by the section's CheckFileInfo (onenote_writer)
*   2026-12-20  Bruli       Claude       An ink change logged as ink drawn, erased or moved
*   2026-12-21  Bruli       Claude       An Arrange change logged as elements arranged
*   2026-12-21  Bruli       Claude       A picture line in an outline's change: the upload split there
*   2026-12-22  Bruli       Claude       A picture repaired
*   2026-12-22  Bruli       Claude       A page taken out of the section named in the log (unpage)
*   2026-12-22  Bruli       Claude       "unversion" named in the log: a version taken off its history
*   2026-12-22  Bruli       Claude       "level" named in the log: a page made a subpage or a page again
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_change(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(w_what, "a change to a page");
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(r_denied, "the document library does not let this user change the section "
                                       "(UserCanWrite, ReadOnly)");
    static const $DESCRIPTOR(r_unsupported, "the host does not offer cobalt for the section (SupportsCobalt), "
                                            "which a change to a page needs");
    static const $DESCRIPTOR(r_size, "the section is larger than MaxFileSizeMB");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_change, "change");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_dot_change, ".onechange");
    static const $DESCRIPTOR(k_params, ".change");
    static const $DESCRIPTOR(k_result, ".result");
    static const $DESCRIPTOR(k_dot_pic, ".pic");
    static const $DESCRIPTOR(k_dot_web, ".web");
    static const $DESCRIPTOR(k_outline_new, "outline ");
    static const $DESCRIPTOR(k_picture, "picture ");
    static const $DESCRIPTOR(k_nl_picture, "\npicture ");
    static const $DESCRIPTOR(k_new, " new ");
    static const $DESCRIPTOR(w_new_outline, "an outline added");
    static const $DESCRIPTOR(w_outline, "an outline changed");
    static const $DESCRIPTOR(w_picture, "a picture added");
    static const $DESCRIPTOR(w_remove, "an outline or a picture taken away");
    static const $DESCRIPTOR(k_move, "move ");
    static const $DESCRIPTOR(w_move, "an outline or a picture moved");
    static const $DESCRIPTOR(k_ink, "ink ");
    static const $DESCRIPTOR(w_ink, "ink drawn, erased or moved");
    static const $DESCRIPTOR(k_arrange, "arrange ");
    static const $DESCRIPTOR(w_arrange, "elements arranged");
    static const $DESCRIPTOR(k_repair, "repair ");
    static const $DESCRIPTOR(w_repair, "a picture's files written anew, as OneNote for Windows finds them");
    static const $DESCRIPTOR(k_unpage, "unpage ");
    static const $DESCRIPTOR(w_unpage, "a page taken out of the section");
    static const $DESCRIPTOR(k_unversion, "unversion ");
    static const $DESCRIPTOR(w_unversion, "a version of a page taken off the page's history");
    static const $DESCRIPTOR(k_level, "level ");
    static const $DESCRIPTOR(k_in, " in");
    static const $DESCRIPTOR(w_level_in, "a page made a level deeper (a subpage of the page before it)");
    static const $DESCRIPTOR(w_level_out, "a subpage made a level less deep");
    const struct dsc$descriptor *answer = &j_one_failed, *what = &w_remove;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor body, head, word, *v = rq_dsc(r), *tok = rq_dsc(r), *err = rq_dsc(r);
    struct dsc$descriptor *why = rq_dsc(r), *prof = rq_dsc(r), *in = rq_dsc(r), *out = rq_dsc(r);
    struct dsc$descriptor *ppath = rq_dsc(r), *rpath = rq_dsc(r), *pic = rq_dsc(r), *web = rq_dsc(r);
    struct dsc$descriptor *detail = rq_dsc(r), *ext = rq_dsc(r);
    uint64_t sec = 0, olen = 0, max = (uint64_t) g_cfg->max_file_mb * MB;
    unsigned k = NB_NODES_MAX;
    int st = 0, named = 0, entered = 0, picture = 0;
    unsigned short pline = 0;     /* where a picture's line of an outline's change begins */
    url_t csrc;
    wopi_trace tr;
    cfi f;

    url_init(&csrc);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    cfi_init(&f);

    /* the change, in the editing view of a notebook; a refusal is logged
     * (one_refuse) */
    if (!nb || s->onenote != 2) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (r->body_too_big || !onechange_body_ok(&r->body, &body) || param_get(&r->query, &p_s, 0, v) != 1 ||
        !dsc_to_u64(v, &sec)) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    /* which change, for the log; a picture's extension and size: the two
     * last words of its line - the first line of a new picture, or the
     * line of a picture an outline's change puts in it ("picture" at a
     * line's start after the first: lokworker.c, run_onechange) */
    dsc_part(&head, &body, 0, 8);
    picture = str$compare_eql(&head, &k_picture) == 0;
    pline = picture ? 0u : (unsigned short) str$position(&body, &k_nl_picture, NULL);
    if (picture || pline) {
        unsigned short e = pline, b, a, from = pline;
        while (e < body.dsc$w_length && ch_at(&body, e) != '\n') e++;
        b = e;
        while (b > from && ch_at(&body, b - 1) != ' ') b--;
        a = b > from ? (unsigned short) (b - 1u) : from;
        while (a > from && ch_at(&body, a - 1) != ' ') a--;
        dsc_part(&word, &body, b, (size_t) (e - b));
        if (b < from + 2u || !dsc_to_u64(&word, &olen) || !olen) {
            one_refuse(r, &w_what, &r_one_form);
            goto out;
        }
        dsc_part(&word, &body, a, (size_t) (b - 1u - a));
        /* the extension names the files the picture is checked against: a
         * copy that failed must not let an empty one through (rule 14) */
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(ext, &word))) {
            r->oom = 1;
            goto out;
        }
    }
    if (picture) {
        what = &w_picture;
    } else if (str$compare_eql(&head, &k_outline_new) == 0) {
        /* "outline <page> new ...": a new one (no identity reads " new ") */
        unsigned short e = 0;
        while (e < body.dsc$w_length && ch_at(&body, e) != '\n') e++;
        dsc_part(&word, &body, 0, e);
        what = str$position(&word, &k_new, NULL) != 0 ? &w_new_outline : &w_outline;
    } else {
        dsc_part(&head, &body, 0, 5);
        if (str$compare_eql(&head, &k_move) == 0) what = &w_move;
        dsc_part(&head, &body, 0, 4);
        if (str$compare_eql(&head, &k_ink) == 0) what = &w_ink;
        dsc_part(&head, &body, 0, 8);
        if (str$compare_eql(&head, &k_arrange) == 0) what = &w_arrange;
        dsc_part(&head, &body, 0, 7);
        if (str$compare_eql(&head, &k_repair) == 0) what = &w_repair;
        if (str$compare_eql(&head, &k_unpage) == 0) what = &w_unpage;
        dsc_part(&head, &body, 0, 10);
        if (str$compare_eql(&head, &k_unversion) == 0) what = &w_unversion;
        dsc_part(&head, &body, 0, 6);
        if (str$compare_eql(&head, &k_level) == 0) {
            /* "level <page> in" or "... out": which way, by the line's
             * last word (a page's identity is hexadecimal, a dot and a
             * number: no " in" in it) */
            unsigned short e = 0;
            while (e < body.dsc$w_length && ch_at(&body, e) != '\n') e++;
            dsc_part(&word, &body, 0, e);
            what = str$position(&word, &k_in, NULL) != 0 ? &w_level_in : &w_level_out;
        }
    }
    sess_work(s);
    k = sec < nb->n && !nb_node_at(nb, sec)->group ? (unsigned) sec : NB_NODES_MAX;
    sess_work_done(s);
    if (k == NB_NODES_MAX) {
        one_refuse(r, &w_what, &r_one_section);
        goto out;
    }

    /* a slow request: a place at the gate, and the session's work lock */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_change, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, k)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_change, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_change)) ||
        !$VMS_STATUS_SUCCESS(str$concat(ppath, prof, &k_params, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(rpath, prof, &k_result, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(pic, prof, &k_dot_pic, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(web, prof, &k_dot_web, DSC_END))) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    /* the section's address and token, as its view fetched it (nb_section) */
    if (!nb_section_src(s, nb_node_at(nb, k), &csrc, tok, why)) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
        goto unlock_work;
    }
    if (!wopi_check_file_info(g_cfg, &csrc, tok, r->zone, &f, &tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &csrc, &tr);
        answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        goto unlock_work;
    }
    if (!f.supports_cobalt) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_unsupported, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
        answer = &j_one_unsupported;
        goto unlock_work;
    }
    if (!f.user_can_write || f.read_only) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_denied, DSC_END);
        edit_caps(&f, detail);
        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
        answer = &j_one_denied;
        goto unlock_work;
    }
    if (f.have_size && (uint64_t) f.size > max) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_size, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
        goto unlock_work;
    }
    if ((picture || pline) && !onechange_pictures(r, s, olen, ext, pic, web, why)) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unchanged, detail);
        goto unlock_work;
    }
    answer = onechange_cobalt(r, s, k, &csrc, tok, prof, in, out, ppath, rpath, &body, what, onenote_writer(s, &f),
                              &tr);
unlock_work:
    if (named) {
        plat_remove_tree(in);
        plat_remove_tree(out);
        plat_remove_tree(ppath);
        plat_remove_tree(rpath);
        plat_remove_tree(pic);
        plat_remove_tree(web);
        worker_forget(prof);
    }
    if (picture || pline) oneup_forget(r, s);
    sess_work_done(s);
    plain(r, 200, &ct_json, answer);
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(tok);
    url_free(&csrc);
    wopi_trace_free(&tr);
    cfi_free(&f);
}

/*
* Function: h_onenote_save
*
* Description: POST /oo/s/<id>/onesave: the changes the editing page of a
*              OneNote view sends (web/onenote.js) - section s, n runs, each
*              with its page p<i>, identity k<i>, the text it had o<i> and the
*              text it is to have t<i> - saved into the section on the host.
*
*              Every field is checked before anything is asked of the host.
*              Then the host is: CheckFileInfo of the section. A host that
*              offers cobalt (SupportsCobalt) is saved to as OneNote Online
*              saves - only the new parts, by a Put Changes whose expected
*              storage index keeps another change from being lost
*              (onesave_cobalt); any other host as before, the whole section
*              under a WOPI lock (onesave_locked). Either way the worker checks
*              that every run is on its page and still reads what the page
*              showed, and only then makes the changes (onesave_run). A section
*              the host does not let this user change is not saved
*              (CheckFileInfo: UserCanWrite, not ReadOnly; without cobalt also
*              SupportsUpdate and SupportsLocks, which PutFile under a lock
*              needs).
*
*              The answer is JSON for the page: {"ok":true}, or {"ok":false,
*              "why":...} - "conflict" (a run changed elsewhere meanwhile, or
*              is gone, or the section kept changing), "refused" (the writer
*              cannot save that text there yet), "locked", "denied", "failed"
*              (anything else: the log line says what). A section that was
*              saved is read again from the host the next time it is shown
*              (onesave_done), so the view never shows a copy older than the
*              host's.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through gate_enter, gate_leave, log_ref, log_wopi, one_refuse,
*               onesave_cobalt and 4 more: changes dsc_nul, g_evsrc,
*               g_gate_mtx, g_logdate, g_logfile, g_slow, g_slow_anon,
*               g_turned_away and 1 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-12  Bruli       Claude       Saved through cobalt where the host offers it; its steps taken out
*   2026-12-13  Bruli       Claude       The session's work taken in line (sess_work)
*   2026-12-13  Bruli       Claude       The section's address derived by nb_section_src
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A refusal logged and answered as JSON (one_refuse)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_onenote_save(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_s, "s");
    static const $DESCRIPTOR(w_what, "a save of text");
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(p_p, "p");
    static const $DESCRIPTOR(p_k, "k");
    static const $DESCRIPTOR(p_o, "o");
    static const $DESCRIPTOR(p_t, "t");
    static const $DESCRIPTOR(l_cfi, "CheckFileInfo failed");
    static const $DESCRIPTOR(r_denied, "the document library does not let this user change the section "
                                       "(UserCanWrite, ReadOnly, SupportsUpdate, SupportsLocks)");
    static const $DESCRIPTOR(r_size, "the section is larger than MaxFileSizeMB");
    static const $DESCRIPTOR(k_sep2, ": ");
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(k_save, "save");
    static const $DESCRIPTOR(k_saved, "saved");
    static const $DESCRIPTOR(k_dot_one, ".one");
    static const $DESCRIPTOR(k_edits, ".edits");
    static const $DESCRIPTOR(k_result, ".result");
    static const $DESCRIPTOR(k_nl, "\n");
    const struct dsc$descriptor *answer = &j_one_failed;
    notebook *nb = (notebook *) s->notebook;
    struct dsc$descriptor form, *v = rq_dsc(r), *tok = rq_dsc(r), *err = rq_dsc(r), *why = rq_dsc(r);
    struct dsc$descriptor *prof = rq_dsc(r), *in = rq_dsc(r), *out = rq_dsc(r), *epath = rq_dsc(r);
    struct dsc$descriptor *rpath = rq_dsc(r), *detail = rq_dsc(r);
    uint64_t sec = 0, n = 0, pg, max = (uint64_t) g_cfg->max_file_mb * MB;
    unsigned i, k;
    int st = 0, named = 0, entered = 0, cobalt;
    buf runs;
    url_t csrc;
    wopi_trace tr;
    cfi f;

    url_init(&csrc);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    cfi_init(&f);
    buf_init(&runs, r->zone, (size_t) 64u * MB);

    /* the form: s, n, and n times p, k, o, t - every one checked before
     * anything is asked of the host; a refusal is logged (one_refuse) */
    if (!nb) {
        one_refuse(r, &w_what, &r_one_view);
        goto out;
    }
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length)) ||
        param_get(&form, &p_s, 1, v) != 1 || !dsc_to_u64(v, &sec) || param_get(&form, &p_n, 1, v) != 1 ||
        !dsc_to_u64(v, &n) || n == 0 || n > ONESAVE_MAX_EDITS) {
        one_refuse(r, &w_what, &r_one_form);
        goto out;
    }
    sess_work(s);
    k = sec < nb->n && !nb_node_at(nb, sec)->group ? (unsigned) sec : NB_NODES_MAX;
    sess_work_done(s);
    if (k == NB_NODES_MAX) {
        one_refuse(r, &w_what, &r_one_section);
        goto out;
    }
    /* the runs, four lines each, as the edits file has them after its head
     * (lokworker.c, run_onesave; onesave_edits_file adds the head) */
    for (i = 0; i < (unsigned) n; i++) {
        if (!onesave_field(&form, &p_p, i, v) || !dsc_to_u64(v, &pg) || pg == 0 || pg > 1000000u ||
            !buf_append_u64(&runs, pg) || !buf_append(&runs, &k_nl) ||
            !onesave_field(&form, &p_k, i, v) || !onesave_key_ok(v) || !buf_append(&runs, v) ||
            !buf_append(&runs, &k_nl) ||
            !onesave_field(&form, &p_o, i, v) || !onesave_text_ok(v) || !buf_append(&runs, v) ||
            !buf_append(&runs, &k_nl) ||
            !onesave_field(&form, &p_t, i, v) || !onesave_text_ok(v) || !buf_append(&runs, v) ||
            !buf_append(&runs, &k_nl)) {
            one_refuse(r, &w_what, &r_one_form);
            goto out;
        }
    }

    /* a slow request: a place at the gate, and the session's work lock -
     * no section of this view is read or saved meanwhile */
    if (!gate_enter(s->anon)) {
        plain(r, 503, &ct_json, &j_one_failed);
        goto out;
    }
    entered = 1;
    sess_work(s);
    if (!$VMS_STATUS_SUCCESS(str$concat(prof, &s->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &s->jobdir, &k_path_sep, &k_save, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(in, k)) || !$VMS_STATUS_SUCCESS(str$append(in, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(out, &s->jobdir, &k_path_sep, &k_saved, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_u64(out, k)) || !$VMS_STATUS_SUCCESS(str$append(out, &k_dot_one)) ||
        !$VMS_STATUS_SUCCESS(str$concat(epath, prof, &k_edits, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(rpath, prof, &k_result, DSC_END))) {
        r->oom = 1;
        goto unlock_work;
    }
    named = 1;
    /* the section's address and token, as its view fetched it (nb_section) */
    if (!nb_section_src(s, nb_node_at(nb, k), &csrc, tok, why)) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, why, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unsaved, detail);
        goto unlock_work;
    }
    if (!wopi_check_file_info(g_cfg, &csrc, tok, r->zone, &f, &tr, &st, err) || st != 200) {
        log_wopi(LOG_WARN, &l_cfi, err, st, &csrc, &tr);
        answer = st == 401 || st == 403 || st == 404 ? &j_one_denied : &j_one_failed;
        goto unlock_work;
    }
    /* cobalt where the host offers it; then it needs no lock and no PutFile */
    cobalt = f.supports_cobalt;
    if (!f.user_can_write || f.read_only || (!cobalt && (!f.supports_update || !f.supports_locks))) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_denied, DSC_END);
        edit_caps(&f, detail);
        log_ref(r, LOG_WARN, &l_one_unsaved, detail);
        answer = &j_one_denied;
        goto unlock_work;
    }
    if (f.have_size && (uint64_t) f.size > max) {
        str$concat(detail, &nb_node_at(nb, k)->name, &k_sep2, &r_size, DSC_END);
        log_ref(r, LOG_WARN, &l_one_unsaved, detail);
        goto unlock_work;
    }
    answer = cobalt ? onesave_cobalt(r, s, k, &csrc, tok, prof, in, out, epath, rpath, &runs, n, &tr)
                    : onesave_locked(r, s, k, &csrc, tok, prof, in, out, epath, rpath, &runs, n, &tr);
unlock_work:
    if (named) {
        plat_remove_tree(in);
        plat_remove_tree(out);
        plat_remove_tree(epath);
        plat_remove_tree(rpath);
        worker_forget(prof);
    }
    sess_work_done(s);
    plain(r, 200, &ct_json, answer);
out:
    if (entered) gate_leave(s->anon);
    dsc_wipe(tok);
    url_free(&csrc);
    wopi_trace_free(&tr);
    cfi_free(&f);
    buf_free(&runs);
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
 * the server does not draw workbooks (lokworker.c, sheet_drawn);
 * OPEN_SLIDES (from 0.53.0): a presentation of more slides than are
 * edited (WF_PARTS_MAX) */
enum { OPEN_FAILED, OPEN_AGAIN, OPEN_LOCKED, OPEN_LOCKED_HERE, OPEN_REFUSED, OPEN_FULL, OPEN_SHEETS,
       OPEN_KIND, OPEN_DRAW, OPEN_SLIDES };

/* ---- warm workers ------------------------------------------------------ */

/*
 * WARM WORKERS. Most of what a user waits for when a document opens in the
 * editor or the reading view is LibreOffice starting: the worker's
 * process, LibreOffice's library loaded, LibreOffice started with its
 * profile - seconds, before the document is even looked at. A warm worker
 * has done that before anybody asked (lokworker "warm"; wframe.h,
 * WF_OPEN): it was started with a job directory and a profile of its own,
 * and waits for the frame that names its document. doc_start takes one,
 * fetches the document into its job directory and names it, and
 * LibreOffice loads it at once. Then another is started in its place:
 * creating the process is quick, and its LibreOffice starts in that
 * process while this document loads.
 *
 * How many: for each LibreOffice in use - LibreOfficeProgramDir, and
 * WorkbookLibreOfficeProgramDir where it is set (doc_lo) - WarmWorkers-
 * Percent of the documents open with it, rounded up, and at least
 * WarmWorkers (app_warm_size); none where neither editing nor the reading
 * view needs a LibreOffice of the service's. The pool is filled at the
 * start and once a minute (app_tick) - which also ends what is beyond the
 * number when documents have closed, and replaces a warm worker older than
 * WARM_AGE_MS: it has the fonts and the profile of the hour it was started
 * in. An open adds one, whether it took a warm worker or found none: the
 * one it used, or the one it lacked. One and no more, because the user
 * whose document opens waits for it - the process is created and given
 * its profile and fonts while the document loads, and that is all the
 * open can hide. Where the documents call for more (a share of them that
 * grew), the next opens and the next minute add them.
 *
 * What a warm worker is not: shared. Each serves one document and goes
 * with it, as a worker started for the document would; it runs in the
 * same sandbox (plat_edit_start), and its job directory is its own from
 * the start - nothing of one document reaches another.
 *
 * A warm worker can end while it waits (LibreOffice did not start, the
 * system ended it): warm_take passes it by and takes the next. One that
 * ends between that look and its first frame fails its document's open as
 * a worker started for the document would; the next open takes another.
 */
#define WARM_AGE_MS (60u * 60u * 1000u)

static void dsc_move(struct dsc$descriptor *to, struct dsc$descriptor *from);   /* below */

typedef struct {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    edit_worker          *worker;
    struct dsc$descriptor jobdir;    /* class D: <data>/jobs/<rand>, with its profile */
    uint64_t              born_ms;   /* plat_mono_ms when it was started             */
} warm_one;
#define warm_one_BID BLK$K_WARM_ONE

/*
* Function: warm_one_init
*
* Description: Makes one an empty place in the pool: no worker, no job
*              directory, with its control block head (dsc.h, "control
*              blocks").
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       one        warm_one *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: warm_one is a control block, made in one place
*
* Copyright: (C) Bruli, 2026
*
*/
static void warm_one_init(warm_one *one)
{
    blk_init(&one->blk, warm_one_BID, sizeof *one);
    one->worker = NULL;
    dsc_init(&one->jobdir);
    one->born_ms = 0;
}

/* the pools, one for each LibreOffice (doc_lo): each table by its place -
 * the workers of LibreOffice lo are those from lo * APP_WARM_MAX on, the
 * oldest first (warm_at) */
static warm_one   g_warm_[2 * APP_WARM_MAX];
static const $ARRAY(g_warm, g_warm_);
static unsigned   g_nwarm_[2];
static const $ARRAY(g_nwarm, g_nwarm_);
static unsigned   g_warm_coming_[2];        /* being started now, outside the lock   */
static const $ARRAY(g_warm_coming, g_warm_coming_);
static int        g_warm_failing_[2];       /* the last start failed: said once      */
static const $ARRAY(g_warm_failing, g_warm_failing_);
static int        g_warm_closed;            /* app_stop: no warm worker any more     */
static int        g_warm_ready;             /* g_warm_mtx made (app_start)           */
static plat_mutex g_warm_mtx;
/* The documents open with each LibreOffice: changed under g_docs_mtx when a
 * slot is taken and given back, read by the pool without that lock - which
 * doc_start may not take, as it holds a document's lock (the order is
 * table, then document). Atomic both ways. */
static int        g_docs_lo_[2];
static const $ARRAY(g_docs_lo, g_docs_lo_);   /* each by its place: docs_lo */

/*
* Function: warm_at
*
* Description: Warm worker i of LibreOffice lo's pool, in its place in the
*              table (arr_ref: a warm_one is a control block, moved in and out
*              whole). An i or a lo beyond the table is a program error.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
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
static warm_one *warm_at(int lo, unsigned i)
{
    PROGRAM_ERROR_IF(i >= APP_WARM_MAX, "a warm worker beyond its pool");
    return (warm_one *) arr_ref(&g_warm, (size_t) lo * APP_WARM_MAX + i, sizeof(warm_one));
}

/*
* Function: docs_lo
*
* Description: The counter of the documents open with LibreOffice lo, in its
*              place in the table: its address, for the atomic operations on
*              it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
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
static int *docs_lo(int lo)
{
    return (int *) arr_ref(&g_docs_lo, (size_t) lo, sizeof(int));
}

/*
* Function: app_warm_size
*
* Description: How many warm workers to keep started for a LibreOffice with
*              docs documents open: pct percent of docs, rounded up - one
*              document is reason for one - and at least min; at most
*              APP_WARM_MAX. 0 if min and pct are both 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       docs       unsigned  -               IN
*       min        unsigned  -               IN
*       pct        unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the size of the pool of warm workers
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned app_warm_size(unsigned docs, unsigned min, unsigned pct)
{
    unsigned n = 0;
    if (min || pct) {
        n = (unsigned) (((uint64_t) docs * pct + 99u) / 100u);
        if (n < min) n = min;
        if (n > APP_WARM_MAX) n = APP_WARM_MAX;
    }
    return n;
}

/*
* Function: doc_lo
*
* Description: The LibreOffice a document is opened with: 1 for
*              WorkbookLibreOfficeProgramDir where that is set and the document
*              is a workbook or a presentation - by the extension ext, and by
*              what the reading view says it is (slides, book: every format of
*              Excel's, .xls and .csv too) -, else 0 for LibreOfficeProgramDir.
*              doc_start says why.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*       slides     int               -               IN
*       book       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the choice doc_start made inline, for the warm workers too
*
* Copyright: (C) Bruli, 2026
*
*/
static int doc_lo(const struct dsc$descriptor *ext, int slides, int book)
{
    DSC_IN(ext);
    int sheet_or_slides = wf_ext_kind(ext) == WF_KIND_SHEET || wf_ext_kind(ext) == WF_KIND_SLIDES || slides || book;
    return sheet_or_slides && g_cfg->lo_book_dir.dsc$w_length ? 1 : 0;
}

/*
* Function: lo_dir
*
* Description: The program directory of LibreOffice lo (doc_lo).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the directory of a LibreOffice by its number
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *lo_dir(int lo)
{
    return lo ? &g_cfg->lo_book_dir : &g_cfg->lo_program_dir;
}

/*
* Function: warm_target
*
* Description: How many warm workers LibreOffice lo is to have now
*              (app_warm_size of the documents open with it); 0 where it is not
*              used - the second where WorkbookLibreOfficeProgramDir is not
*              set, both where neither editing nor the reading view starts a
*              LibreOffice of the service's.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the size of the pool of warm workers now
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned warm_target(int lo)
{
    int used = (g_cfg->editing || g_cfg->reading_docs) && (lo == 0 || g_cfg->lo_book_dir.dsc$w_length);
    unsigned docs = (unsigned) __atomic_load_n(docs_lo(lo), __ATOMIC_RELAXED);
    return used ? app_warm_size(docs, g_cfg->warm_min, g_cfg->warm_pct) : 0;
}

/*
* Function: warm_end
*
* Description: Ends the warm worker one: its process, and its job directory
*              with the profile LibreOffice was started with.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       one        warm_one *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if one is not a
*               valid warm_one.
*               Through plat_edit_stop, plat_remove_tree: changes w_nul;
*               creates, moves or deletes files and directories; starts, ends
*               or controls processes and jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a warm worker that is not needed or died
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void warm_end(warm_one *one)
{
    BLK_IN(one, warm_one);
    if (one->worker) plat_edit_stop(one->worker);
    one->worker = NULL;
    if (one->jobdir.dsc$w_length) plat_remove_tree(&one->jobdir);
    str$free1_dx(&one->jobdir);
}

/*
* Function: warm_spawn
*
* Description: Starts a warm worker of LibreOffice lo: a job directory into
*              jobdir (class D), its profile written and given the fonts as for
*              a document (doc_start), and the worker started without a
*              document (plat_edit_start). The worker, or NULL with the reason
*              in err and nothing left behind.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lo         int               -               IN
*       jobdir     dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if jobdir or
*               err are not a valid descriptor.
*               Can give the memory of jobdir back (it is empty then).
*               Through fonts_give, lo_profile_write, plat_edit_start,
*               plat_mkdir_job, plat_remove_tree: changes dsc_nul, g_evsrc,
*               g_logdate, g_logfile and w_nul; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a warm worker is started
*
* Copyright: (C) Bruli, 2026
*
*/
static edit_worker *warm_spawn(int lo, struct dsc$descriptor *jobdir, struct dsc$descriptor *err)
{
    DSC_IN(jobdir);
    DSC_IN(err);
    static const $DESCRIPTOR(k_profile, "profile");
    static const $DESCRIPTOR(m_prep, "its job directory or profile could not be made");
    $DESCRIPTOR_D(prof);
    edit_worker *w = NULL;
    int made = plat_mkdir_job(g_cfg, jobdir);
    if (made && $VMS_STATUS_SUCCESS(str$concat(&prof, jobdir, &k_path_sep, &k_profile, DSC_END)) &&
        lo_profile_write(&prof, &g_cfg->font_aliases)) {
        fonts_give(g_cfg, &prof);
        w = plat_edit_start(g_cfg, lo_dir(lo), &prof, NULL, err);
    } else {
        str$copy_dx(err, &m_prep);
    }
    if (!w && made) plat_remove_tree(jobdir);
    if (!w) str$free1_dx(jobdir);
    str$free1_dx(&prof);
    return w;
}

/*
* Function: warm_fill
*
* Description: Starts as many warm workers of LibreOffice lo as it lacks
*              (warm_target, counting those being started by other threads),
*              most at the most: the start and the minute fill the pool, an
*              open adds one (doc_start). The processes are started here,
*              outside the lock; LibreOffice starts in each of them on its own.
*              A start that fails ends the filling - the next open or the next
*              minute tries again - and is said in the log once until one
*              succeeds again.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
*       most       unsigned  -               IN
*
* Side effects: Changes g_nwarm_, g_warm_, g_warm_coming_, g_warm_failing_ and
*               g_warm_mtx.
*               Through log_detail, warm_end, warm_spawn: changes dsc_nul,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the pool of warm workers is filled
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-13  Bruli       Claude       No pool is "none wanted", reached at the end, not a return at the top
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void warm_fill(int lo, unsigned most)
{
    static const $DESCRIPTOR(l_warm, "a warm worker could not be started, documents start their own: ");
    unsigned want = 0, i = 0, n;
    int failed = 0;
    /* no pool (the service has not set it up, or has no use for one): none
     * is wanted, and the loop below has nothing to start */
    if (g_warm_ready) {
        plat_lock(&g_warm_mtx);
        if (!g_warm_closed) {
            unsigned have = arr_u32(&g_nwarm, (size_t) lo) + arr_u32(&g_warm_coming, (size_t) lo);
            unsigned target = warm_target(lo);
            want = target > have ? target - have : 0;
            if (want > most) want = most;
            arr_set_u32(&g_warm_coming, (size_t) lo, arr_u32(&g_warm_coming, (size_t) lo) + want);
        }
        plat_unlock(&g_warm_mtx);
    }
    while (i < want && !failed) {
        $DESCRIPTOR_D(err);
        warm_one one;
        int say = 0;
        warm_one_init(&one);
        one.worker = warm_spawn(lo, &one.jobdir, &err);
        one.born_ms = plat_mono_ms();
        failed = one.worker == NULL;
        plat_lock(&g_warm_mtx);
        arr_set_u32(&g_warm_coming, (size_t) lo, arr_u32(&g_warm_coming, (size_t) lo) - 1u);
        /* into the pool - unless the service is stopping meanwhile (or,
         * which cannot be, the pool is full): then it is ended below */
        n = arr_u32(&g_nwarm, (size_t) lo);
        if (one.worker && !g_warm_closed && n < APP_WARM_MAX) {
            mem_move(warm_at(lo, n), &one, sizeof one);
            arr_set_u32(&g_nwarm, (size_t) lo, n + 1u);
            one.worker = NULL;
            dsc_init(&one.jobdir);
            arr_set_int(&g_warm_failing, (size_t) lo, 0);
        }
        if (failed) {
            say = !arr_int(&g_warm_failing, (size_t) lo);
            arr_set_int(&g_warm_failing, (size_t) lo, 1);
            /* the ones not tried any more */
            arr_set_u32(&g_warm_coming, (size_t) lo, arr_u32(&g_warm_coming, (size_t) lo) - (want - i - 1u));
        }
        plat_unlock(&g_warm_mtx);
        warm_end(&one);
        if (say) log_detail(LOG_WARN, &l_warm, &err);
        str$free1_dx(&err);
        i++;
    }
}

/*
* Function: warm_take
*
* Description: A warm worker of LibreOffice lo for a document, the oldest - the
*              one most likely to have LibreOffice started already -, with its
*              job directory into jobdir (class D, empty before); NULL if there
*              is none. One that has ended while it waited is passed by and
*              ended.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lo         int               -               IN
*       jobdir     dsc$descriptor *  -               OUT
*
* Side effects: Changes g_nwarm_, g_warm_ and g_warm_mtx.
*               Through warm_end: changes w_nul; creates, moves or deletes
*               files and directories; starts, ends or controls processes and
*               jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a document takes a warm worker
*   2026-12-13  Bruli       Claude       No pool is "no worker", reached at the end, not a return at the top
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static edit_worker *warm_take(int lo, struct dsc$descriptor *jobdir)
{
    warm_one dead_[APP_WARM_MAX], one;
    struct dsc$descriptor_a dead;       /* the dead ones taken out, by place */
    unsigned ndead = 0, i, n;
    edit_worker *w = NULL;
    ARR_OF(dead, dead_);
    /* no pool: no worker to take */
    if (g_warm_ready) {
        plat_lock(&g_warm_mtx);
        n = arr_u32(&g_nwarm, (size_t) lo);
        while (!w && n > 0) {
            /* the oldest out, the others one place forward */
            mem_move(&one, warm_at(lo, 0), sizeof one);
            for (i = 1; i < n; i++) mem_move(warm_at(lo, i - 1u), warm_at(lo, i), sizeof one);
            n--;
            if (plat_edit_alive(one.worker)) {
                w = one.worker;
                dsc_move(jobdir, &one.jobdir);
            } else {
                arr_put(&dead, ndead++, &one, sizeof one);
            }
        }
        arr_set_u32(&g_nwarm, (size_t) lo, n);
        plat_unlock(&g_warm_mtx);
    }
    for (i = 0; i < ndead; i++) warm_end((warm_one *) arr_ref(&dead, i, sizeof(warm_one)));
    return w;
}

/*
* Function: warm_trim
*
* Description: Once a minute (app_tick), for LibreOffice lo: ends the warm
*              workers that have ended by themselves, that are older than
*              WARM_AGE_MS, and - the newest - those beyond the number the open
*              documents call for now; then fills the pool again (warm_fill),
*              which replaces the old ones.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lo         int       -               IN
*
* Side effects: Changes g_nwarm_, g_warm_ and g_warm_mtx.
*               Through warm_end, warm_fill: changes dsc_nul, g_evsrc,
*               g_logdate, g_logfile, g_warm_coming_, g_warm_failing_ and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; changes security settings
*               of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the pool follows the documents, and nothing in it grows old
*   2026-12-13  Bruli       Claude       No pool is "nothing to do", reached at the end, not a return at the top
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void warm_trim(int lo)
{
    warm_one gone_[APP_WARM_MAX];
    struct dsc$descriptor_a gone;       /* the ones taken out, by place */
    unsigned ngone = 0, kept = 0, i, n, target;
    uint64_t now = plat_mono_ms();
    ARR_OF(gone, gone_);
    /* no pool: nothing to trim or to fill */
    if (g_warm_ready) {
        plat_lock(&g_warm_mtx);
        target = warm_target(lo);
        n = arr_u32(&g_nwarm, (size_t) lo);
        /* too old or no longer alive: out; the rest kept in order */
        for (i = 0; i < n; i++) {
            warm_one *o = warm_at(lo, i);
            if (now - o->born_ms > WARM_AGE_MS || !plat_edit_alive(o->worker)) arr_put(&gone, ngone++, o, sizeof *o);
            else if (kept++ != i) mem_move(warm_at(lo, kept - 1u), o, sizeof *o);
        }
        /* and the youngest beyond the target */
        while (kept > target) arr_put(&gone, ngone++, warm_at(lo, --kept), sizeof(warm_one));
        arr_set_u32(&g_nwarm, (size_t) lo, kept);
        plat_unlock(&g_warm_mtx);
        for (i = 0; i < ngone; i++) warm_end((warm_one *) arr_ref(&gone, i, sizeof(warm_one)));
        warm_fill(lo, APP_WARM_MAX);
    }
}

/*
* Function: warm_stop_all
*
* Description: The service stops (app_stop): every warm worker ends, and no new
*              one is taken into the pool - one being started meanwhile is
*              ended by warm_fill.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_nwarm_, g_warm_closed and g_warm_mtx.
*               Through warm_end: changes w_nul; creates, moves or deletes
*               files and directories; starts, ends or controls processes and
*               jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: the warm workers end with the service
*   2026-12-13  Bruli       Claude       No pool is "nothing to do", reached at the end, not a return at the top
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void warm_stop_all(void)
{
    warm_one gone_[2 * APP_WARM_MAX];
    struct dsc$descriptor_a gone;       /* the ones taken out, by place */
    unsigned ngone = 0, i;
    int lo;
    ARR_OF(gone, gone_);
    /* no pool: no worker to end */
    if (g_warm_ready) {
        plat_lock(&g_warm_mtx);
        g_warm_closed = 1;
        for (lo = 0; lo < 2; lo++) {
            for (i = 0; i < arr_u32(&g_nwarm, (size_t) lo); i++)
                arr_put(&gone, ngone++, warm_at(lo, i), sizeof(warm_one));
            arr_set_u32(&g_nwarm, (size_t) lo, 0);
        }
        plat_unlock(&g_warm_mtx);
        for (i = 0; i < ngone; i++) warm_end((warm_one *) arr_ref(&gone, i, sizeof(warm_one)));
    }
}

/*
* Function: warm_name_doc
*
* Description: Names the document in to the warm worker w: its first frame,
*              WF_OPEN with the path (wframe.h). 1 if it was sent.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          edit_worker *     -               IN/OUT
*       in         dsc$descriptor *  const           IN
*       zone       unsigned int      -               IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or err
*               are not a valid descriptor.
*               Through plat_edit_send: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a warm worker is given its document
*
* Copyright: (C) Bruli, 2026
*
*/
static int warm_name_doc(edit_worker *w, const struct dsc$descriptor *in, unsigned int zone,
                         struct dsc$descriptor *err)
{
    DSC_IN(in);
    DSC_IN(err);
    buf b;
    int ok;
    buf_init(&b, zone, WF_PATH_MAX + 16u);
    ok = wf_str(&b, in) && !b.failed && plat_edit_send(w, WF_OPEN, &b.d, err);
    buf_free(&b);
    return ok;
}

/*
* Function: doc_start
*
* Description: Starts the edited document d for its first editor s: takes the
*              host lock (not for a reading view), fetches the document, starts
*              the worker and loads the document, and opens the first view.
*              Runs with d->mtx held and without the table's lock (doc_attach):
*              the slot is claimed, and only a second editor of this document
*              waits. On failure s->edit_error is set and *why says which of
*              the OPEN_* reasons it was, for the page's sentence. 1 if the
*              document is open.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       s          session *  -               IN/OUT
*       why        int *      -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Through fetch, fonts_give, lo_profile_write, log_ref, log_wopi,
*               magic_ok and 7 more: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_nwarm_, g_warm_, g_warm_coming_, g_warm_failing_
*               and 2 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: the workbooks' LibreOffice, up to WF_PARTS_MAX slides
*   2026-12-11  Bruli       Claude       Taking the lock is a branch of its own; no jump over it for a reading view
*   2026-12-11  Bruli       Claude       A warm worker where there is one (warm_take, WF_OPEN); the pool refilled
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int doc_start(rq *r, editdoc *d, session *s, int *why)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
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
    if (!d->reading) {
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
    }
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&d->ext, &s->ext))) { r->oom = 1; goto out; }
    /* A warm worker if there is one: LibreOffice started already, with a
     * job directory and a profile of its own, waiting to be named the
     * document (README, "Warm workers"). The document goes into its job
     * directory; otherwise a job directory is made for a worker started
     * below. */
    d->worker = warm_take(d->lo, &d->jobdir);
    if ((!d->worker && !plat_mkdir_job(g_cfg, &d->jobdir)) ||
        !$VMS_STATUS_SUCCESS(str$concat(in, &d->jobdir, &k_path_sep, &k_in, &d->ext, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(prof, &d->jobdir, &k_path_sep, &k_profile, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&d->savefile, &d->jobdir, &k_path_sep, &k_out, &d->ext, DSC_END))) {
        str$copy_dx(&s->edit_error, m_prep); goto out;
    }
    /* an editor's reason goes to the log, in English; the page names its
     * own (editor.js, WHY_NOT) */
    if (!fetch(r, s, in, 0, &s->edit_error)) goto out;     /* fetch sets s->edit_error */
    if (!magic_ok(&d->ext, in)) {
        log_ref(r, LOG_WARN, d->reading ? &l_read_open : &l_open, &m_magic);
        str$copy_dx(&s->edit_error, m_prep);
        goto out;
    }
    if (d->worker) {
        /* its profile was written and given the fonts when it was started
         * (warm_spawn); now it is named the document, which it loads at
         * once - and another warm worker is started while it does: one,
         * the one this document used (warm_fill says why no more) */
        if (!warm_name_doc(d->worker, in, r->zone, err)) {
            log_ref(r, LOG_ERROR, &l_worker, err);
            str$copy_dx(&s->edit_error, m_prep);
            goto out;
        }
        warm_fill(d->lo, 1);
    }
    if (!d->worker && !lo_profile_write(prof, &g_cfg->font_aliases)) { str$copy_dx(&s->edit_error, m_prep); goto out; }
    if (!d->worker) fonts_give(g_cfg, prof);
    /* A workbook is edited by the LibreOffice of WorkbookLibreOfficeProgramDir
     * where that is set: LibreOffice 25.8 and later on Windows draw no
     * workbook (lokworker.c, sheet_drawn), and an administrator may keep
     * one that does for workbooks alone - and everything else on the one
     * that is kept up to date. A kind by the extension, as for the page:
     * LibreOffice has not looked at the file yet. Presentations too, from
     * 0.30.640: how LibreOffice 25.8 and later paint a slide on Windows
     * has not been seen, and the LibreOffice that draws workbooks is
     * known to draw. And from 0.30.650 the workbooks of the reading view,
     * of every format of Excel's (.xls, .csv: no kind by the extension).
     * And from 0.53.0 the presentations that are edited, for the reason
     * of the ones that are read. The choice is doc_lo's, made when the
     * slot was taken (d->lo): the warm worker above was one of it. */
    if (!d->worker) {
        d->worker = plat_edit_start(g_cfg, lo_dir(d->lo), prof, in, err);
        if (!d->worker) { log_ref(r, LOG_ERROR, &l_worker, err); str$copy_dx(&s->edit_error, m_prep); goto out; }
        /* none was warm: one is started for the next document, while
         * this one's LibreOffice starts */
        warm_fill(d->lo, 1);
    }
    if (!worker_rpc(r, d, WF_LOAD, &k_no_payload, &rt, &body, RPC_LOAD) || rt != WF_LOADED) {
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
        static const $DESCRIPTOR(m_slides1, "The presentation has ");
        static const $DESCRIPTOR(m_slides2, " slides; editing in the browser is available for presentations of up to 256 "
                                            "slides.");
        wfrd rd;
        unsigned kind = WF_KIND_TEXT, parts = 1;
        struct dsc$descriptor name;
        /* a reading view shows texts, of every format of Word's that is
         * viewed (launch) - .doc and .rtf as well, which are not edited -
         * or presentations, of every format of PowerPoint's */
        int want = d->reading ? (d->slides ? WF_KIND_SLIDES : d->book ? WF_KIND_SHEET : WF_KIND_TEXT)
                              : wf_ext_kind(&d->ext);
        dsc_view(&name, NULL, 0);
        wf_read_init(&rd, &body.d);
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
        /* ... and is edited up to WF_PARTS_MAX slides, as many as the
         * worker passes on (wframe.h, WF_SYNCED); its reading view shows
         * more */
        if (kind == WF_KIND_SLIDES && !d->reading && parts > WF_PARTS_MAX) {
            str$copy_dx(&s->edit_error, &m_slides1);
            dsc_append_u64(&s->edit_error, parts);
            str$append(&s->edit_error, &m_slides2);
            *why = OPEN_SLIDES;
            goto out;
        }
        d->parts = parts;
        d->kind = kind;
        if (kind == WF_KIND_SHEET && name.dsc$w_length <= WF_PART_NAME_MAX &&
            utf8_valid_dx(&name))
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
 * the job directory - is moved out of the slot under
 * g_docs_mtx and released after it (res_release): killing a process and a
 * WOPI Unlock round-trip must not stall every other document's open and
 * close. While that runs the slot is "releasing", and an open of the same
 * document is told to try again instead of failing on the lock that is
 * still being given back.                                                   */

typedef struct doc_res {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    edit_worker *worker;
    struct dsc$descriptor lock;      /* host lock id, empty if none          */
    struct dsc$descriptor jobdir;    /* empty if it stays with the slot      */
} doc_res;
#define doc_res_BID BLK$K_DOC_RES

/*
* Function: res_init
*
* Description: Makes x a set of document resources that holds nothing: no
*              worker, no lock and no job directory.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       x          doc_res *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No farm edit lock of a shared folder any more (ClusterLockDir)
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*
* Copyright: (C) Bruli, 2026
*
*/
static void res_init(doc_res *x)
{
    blk_init(&x->blk, doc_res_BID, sizeof *x);
    x->worker = NULL;
    dsc_init(&x->lock);
    dsc_init(&x->jobdir);
}

/*
* Function: dsc_move
*
* Description: hand a dynamic string to a new, empty owner: the pointer moves,
*              nothing is copied or freed, and the old descriptor is left empty
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       to         dsc$descriptor *  -               OUT
*       from       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if from is not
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
static void dsc_move(struct dsc$descriptor *to, struct dsc$descriptor *from)
{
    DSC_IN(from);
    *to = *from;
    dsc_init(from);
}

/*
* Function: host_unlock
*
* Description: WOPI Unlock with the given session's token. Any editor's token
*              will do: the lock is shared by all editors of the document, and
*              each of them was allowed to write it. A failure is not retried -
*              the lock expires on the host after 30 minutes.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          session *         -               IN/OUT
*       lock       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lock is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through log_wopi, wopi_unlock: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       Its check of s strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static void host_unlock(session *s, const struct dsc$descriptor *lock)
{
    BLK_IN(s, session);
    DSC_IN(lock);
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

/*
* Function: res_release
*
* Description: release what was moved out of a slot, with no lock held. The
*              worker is killed and reaped first: on Windows a dying process
*              may still hold files in the job directory. Without a session
*              (nothing was locked yet) or during shutdown the host unlock is
*              skipped; the lock then expires.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       x          doc_res *  -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if x is not a
*               valid doc_res or s is not a valid session.
*               Through host_unlock, plat_edit_stop, plat_remove_tree: changes
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The farm edit lock of a shared folder (ClusterLockDir) removed
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void res_release(doc_res *x, session *s)
{
    BLK_IN(x, doc_res);
    BLK_IN_OPT(s, session);
    if (x->worker) { plat_edit_stop(x->worker); x->worker = NULL; }
    if (x->lock.dsc$w_length && s && !g_shutting_down) host_unlock(s, &x->lock);
    if (x->jobdir.dsc$w_length) plat_remove_tree(&x->jobdir);
    str$free1_dx(&x->lock);
    str$free1_dx(&x->jobdir);
}

/*
* Function: people_at
*
* Description: The entry of the editor's view view in d's list of who is
*              editing, or NULL where it has none (a reading view's document,
*              or a view whose entry could not be made).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       view       unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*
* Copyright: (C) Bruli, 2026
*
*/
static edit_person *people_at(editdoc *d, unsigned view)
{
    BLK_IN(d, editdoc);
    edit_person *found = NULL;
    size_t i;
    for (i = 0; !found && i < arr_count(&d->people); i++) {
        edit_person *e = (edit_person *) arr_ref(&d->people, i, sizeof(edit_person));
        if (e->used && e->view == view) found = e;
    }
    return found;
}

/*
* Function: people_join
*
* Description: An editor's view was made (doc_attach_once): its entry in d's
*              list of who is editing, under d->mtx - the user's name and
*              identity as the host gave them, the first colour of the palette
*              nobody in the list has (where all are taken, the colours go
*              round again; a second tab of the same user that user's colour),
*              the next place in the order of arrival. The list is made with
*              the first entry; the callers do not ask for one for a reading
*              view's document. Without memory for the list or the names, the
*              editor edits all the same and is shown without a name, or not at
*              all.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       s          session *  const           IN
*       view       unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*   2026-12-21  Bruli       Claude       Not called for a reading view, rather than leaving early (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static void people_join(editdoc *d, const session *s, unsigned view)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
    edit_person *p = NULL, *twin = NULL;
    size_t i;
    unsigned c, taken = 0;           /* the colours in use, a bit each */
    if (!arr_count(&d->people) &&
        !$VMS_STATUS_SUCCESS(arr_get1(&d->people, sizeof(edit_person), EDIT_PEOPLE_MAX, g_zone)))
        return;
    for (i = 0; i < arr_count(&d->people); i++) {
        edit_person *e = (edit_person *) arr_ref(&d->people, i, sizeof(edit_person));
        if (e->used) {
            taken |= 1u << e->colour;
            /* the same user in another tab already (people_json) */
            if (!twin && s->user_id.dsc$w_length && str$compare_eql(&e->user, &s->user_id) == 0) twin = e;
        } else if (!p) {
            p = e;
        }
    }
    /* as many entries as LibreOffice gives views, and each goes with its
     * view (people_leave): a view without a free entry is an entry that was
     * not given back - a program error */
    PROGRAM_ERROR_IF(!p, "people_join: no free entry for a view (an entry was not given back)");
    for (c = 0; c < PEOPLE_COLOURS && (taken & (1u << c)); c++) {}
    mem_fill(p, 0, sizeof *p);
    blk_init(&p->blk, edit_person_BID, sizeof *p);
    dsc_init(&p->name);
    dsc_init(&p->user);
    p->used = 1;
    p->view = view;
    /* a second tab of the same user takes that user's colour: it is listed
     * as the first tab (people_json), and stands in for it in the same
     * colour when the first tab is closed - a colour of its own would be
     * one nobody sees, and the next person would not get it */
    p->colour = twin ? twin->colour : c < PEOPLE_COLOURS ? c : d->people_seq % PEOPLE_COLOURS;
    p->seq = d->people_seq++;
    p->shown = 1;
    p->seen_ms = plat_mono_ms();
    /* a name or an identity that cannot be copied (no memory) is left
     * empty: the page shows a guest, and the person is merged with nobody */
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&p->name, &s->user_name))) str$free1_dx(&p->name);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&p->user, &s->user_id))) str$free1_dx(&p->user);
    d->pgen++;
}

/*
* Function: people_leave
*
* Description: The editor's view view closes (app_edit_free): its entry is
*              taken out of d's list, under d->mtx, and the pages learn it with
*              their next poll.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       view       unsigned   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*
* Copyright: (C) Bruli, 2026
*
*/
static void people_leave(editdoc *d, unsigned view)
{
    BLK_IN(d, editdoc);
    edit_person *e = people_at(d, view);
    if (e) {
        str$free1_dx(&e->name);
        str$free1_dx(&e->user);
        e->used = 0;
        d->pgen++;
    }
}

/*
* Function: people_free
*
* Description: d's list of who is editing given back with the document's slot
*              (doc_drop: nobody can reach the slot any more), the names of
*              those still in it first.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*
* Copyright: (C) Bruli, 2026
*
*/
static void people_free(editdoc *d)
{
    BLK_IN(d, editdoc);
    size_t i;
    for (i = 0; i < arr_count(&d->people); i++) {
        edit_person *e = (edit_person *) arr_ref(&d->people, i, sizeof(edit_person));
        if (e->used) {
            str$free1_dx(&e->name);
            str$free1_dx(&e->user);
            e->used = 0;
        }
    }
    arr_free1(&d->people, g_zone);
    arr_view(&d->people, (void *) 0, sizeof(edit_person), 0);
    d->people_seq = 0;
    d->pgen = 0;
}

/*
* Function: people_seen
*
* Description: The page of the editor's view view polled (h_edit_events): its
*              entry is seen now, and every entry is shown in the list or left
*              out of it by when its page last asked (PEOPLE_AWAY_MS). Where
*              that changes the list, pgen changes, and each page is given the
*              list anew. Under d->mtx.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       view       unsigned   -               IN
*       now        uint64_t   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*
* Copyright: (C) Bruli, 2026
*
*/
static void people_seen(editdoc *d, unsigned view, uint64_t now)
{
    BLK_IN(d, editdoc);
    edit_person *me = people_at(d, view);
    size_t i;
    int changed = 0;
    if (me) me->seen_ms = now;
    for (i = 0; i < arr_count(&d->people); i++) {
        edit_person *e = (edit_person *) arr_ref(&d->people, i, sizeof(edit_person));
        int shown = e->used && now - e->seen_ms < PEOPLE_AWAY_MS;
        if (e->used && shown != e->shown) {
            e->shown = shown;
            changed = 1;
        }
    }
    if (changed) d->pgen++;
}

/*
* Function: people_json
*
* Description: d's list of who is editing, as the page of session s is given it
*              (h_edit_events): ,"people":[{"n":name,"c":colour,"me":true},
*              ...] - those shown, in the order they came, and a person who has
*              the document open in two tabs (the same UserId) once, in the
*              place and the colour of the first. "me" marks the entry of this
*              page's view, and an entry of the same user. A name is cleaned
*              and escaped as text from outside is (json_text_append) and cut
*              at PEOPLE_NAME_MAX; the page writes it as text, never as markup.
*              Under d->mtx. 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       out        buf *      -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf, d is not a valid editdoc or s is not a valid
*               session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (who is editing)
*
* Copyright: (C) Bruli, 2026
*
*/
static int people_json(buf *out, editdoc *d, const session *s)
{
    BLK_IN(out, buf);
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
    static const $DESCRIPTOR(j_head, ",\"people\":[");
    static const $DESCRIPTOR(j_n, "{\"n\":\"");
    static const $DESCRIPTOR(j_c, "\",\"c\":");
    static const $DESCRIPTOR(j_me, ",\"me\":true");
    static const $DESCRIPTOR(j_end1, "}");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_tail, "]");
    size_t n = arr_count(&d->people), i, j, k;
    unsigned last = 0;
    int first = 1, any = 1;
    buf_append(out, &j_head);
    /* the next entry in the order of arrival, each round - the first round
     * the earliest, then the earliest after the last one: a list of at most
     * EDIT_PEOPLE_MAX, so a search a round is cheap and needs no copy */
    for (k = 0; any && k < n; k++) {
        edit_person *e = NULL;
        for (i = 0; i < n; i++) {
            edit_person *c = (edit_person *) arr_ref(&d->people, i, sizeof(edit_person));
            if (c->used && c->shown && (k == 0 || c->seq > last) && (!e || c->seq < e->seq)) e = c;
        }
        any = e != NULL;
        if (e) {
            int twin = 0, me;
            $DESCRIPTOR_D(esc);
            last = e->seq;
            /* the same person came before, in another tab */
            for (j = 0; !twin && e->user.dsc$w_length && j < n; j++) {
                edit_person *c = (edit_person *) arr_ref(&d->people, j, sizeof(edit_person));
                twin = c != e && c->used && c->shown && c->seq < e->seq &&
                       str$compare_eql(&c->user, &e->user) == 0;
            }
            me = e->view == s->edit_view ||
                 (e->user.dsc$w_length && str$compare_eql(&e->user, &s->user_id) == 0);
            if (!twin) {
                if (!first) buf_append(out, &j_comma);
                first = 0;
                /* a name that cannot be escaped (no memory) is written
                 * empty: the page shows a guest */
                json_text_append(&esc, &e->name, PEOPLE_NAME_MAX);
                buf_append(out, &j_n);
                buf_append(out, &esc);
                buf_append(out, &j_c);
                buf_append_u64(out, e->colour);
                if (me) buf_append(out, &j_me);
                buf_append(out, &j_end1);
            }
            str$free1_dx(&esc);
        }
    }
    buf_append(out, &j_tail);
    return !out->failed;
}

/*
* Function: doc_drop
*
* Description: drop holds on d: unref an editor's reference, unpin a request's
*              pin. When neither is left, the document is closed: retired at
*              once (an open of the same document meanwhile is asked to try
*              again), its resources released outside the table lock, then the
*              slot is freed. Called with no lock held; s supplies the token
*              for the host unlock.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       s          session *  -               IN/OUT
*       unref      int        -               IN
*       unpin      int        -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Changes g_docs_lo_ and g_docs_mtx.
*               Through res_release: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The document is counted off its LibreOffice (warm workers)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The list of who is editing is given back with the slot (people_free)
*
* Copyright: (C) Bruli, 2026
*
*/
static void doc_drop(editdoc *d, session *s, int unref, int unpin)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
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
    people_free(d);
    plat_mutex_free(&d->mtx);
    d->used = d->ready = d->dead = d->retired = d->releasing = 0;
    d->gen = 0;
    __atomic_sub_fetch(docs_lo(d->lo), 1, __ATOMIC_RELAXED);   /* (warm_target) */
    plat_unlock(&g_docs_mtx);
}

/*
* Function: doc_fail
*
* Description: The worker of d failed (worker_call or the liveness check marked
*              it dead). Retire the document for every editor: no new editor is
*              attached to it, the host lock is released now - so the user can
*              open the document again at once, with a fresh worker - and every
*              request of every editor is answered "ended" (edit_ended) until
*              they leave. The job directory stays until the last editor has
*              left (doc_drop). Called with no lock held, by a request that
*              holds a pin or a reference on d; idempotent.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Changes g_docs_mtx.
*               Through res_release: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The farm edit lock of a shared folder (ClusterLockDir) removed
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void doc_fail(editdoc *d, session *s)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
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
* Function: doc_key
*
* Description: The key of the document a session attaches to (editdoc.key).
*
*              An editor's is the WOPISrc: everybody who edits a file edits the
*              same document, under the one host lock there is for the file.
*
*              A reading view's is the WOPISrc and the version of the file: the
*              readers of one version share one LibreOffice - each with a view
*              of his own - while somebody who opens the file after it changed
*              is given a document of the new version. The version is what
*              CheckFileInfo named for this user, and two users who were told
*              the same version of the same file are shown the same bytes.
*              Where the host names no version, nothing says that two readers
*              see the same file: the reader has a document of his own, keyed
*              by his session's id.
*
*                "read " <length of the WOPISrc> " " <WOPISrc> <version>
*                "read " <session id>
*
*              The length makes the pair the key is made of readable again - a
*              version is text from the host, and could look like the end of an
*              address. "read" begins no WOPISrc (url_parse wants http or
*              https), and a session id has no blank where the other kind of
*              key has one after the length: an editor's document is never
*              found for a reader, and a document of one version never for a
*              reader of none.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          session *         const           IN
*       key        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static int doc_key(const session *s, struct dsc$descriptor *key)
{
    BLK_IN(s, session);
    DSC_IN(key);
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

/*
* Function: doc_attach_once
*
* Description: One try of doc_attach: attaches the session to the document with
*              the key key - creating and starting the document if this is its
*              first editor - and gives the session its own view. 1 if it is
*              attached. 0 if not: s->edit_error and *why say why, unless the
*              document was open and could not be used - its worker dead, or
*              its opening by the first editor failed while this session
*              waited. It has been retired then, and with again given, *again
*              is set to 1 and nothing else is said: the caller tries once
*              more, which starts a fresh worker. Without again (NULL) that
*              case is a failure like any other.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       why        int *             -               OUT
*       key        dsc$descriptor *  const           IN
*       again      int *             -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_docs_lo_ and g_docs_mtx.
*               Through doc_drop, doc_fail, doc_new_view, doc_start,
*               log_detail, plat_log: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_nwarm_, g_warm_, g_warm_coming_, g_warm_failing_
*               and 2 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: one of too many slides is said as information
*   2026-12-11  Bruli       Claude       Was doc_attach; the second try is the caller's, not a jump back
*   2026-12-12  Bruli       Claude       The farm edit lock of a shared folder (ClusterLockDir) removed
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       A view that is made is entered in the list of who is editing (people_join)
*   2026-12-21  Bruli       Claude       A reader is not among those who edit: people_join only for an editor
*
* Copyright: (C) Bruli, 2026
*
*/
static int doc_attach_once(rq *r, session *s, int *why, const struct dsc$descriptor *key, int *again)
{
    BLK_IN(s, session);
    DSC_IN(key);
    static const $DESCRIPTOR(m_prepare_edit, "The document could not be opened for editing.");
    static const $DESCRIPTOR(m_prepare_read, "The document could not be opened for reading.");
    static const $DESCRIPTOR(m_closing, "The document is still being closed. Please try again in a moment.");
    static const $DESCRIPTOR(m_read_full, "as many documents as ReadingViewDocuments allows are open in the "
                                          "reading view already");
    static const $DESCRIPTOR(m_all_full, "all places for open documents are taken");
    const struct dsc$descriptor *m_prep = s->reading ? &m_prepare_read : &m_prepare_edit;
    int i, free_slot = -1, closing = 0, dead, wdead;
    unsigned nread = 0;
    editdoc *d = NULL;
    long view;

    plat_lock(&g_docs_mtx);
    if (s->edit_attached || s->edit_attaching) {
        /* attached already (load is idempotent), or a second concurrent load
         * of the same session - refused, so one session never holds two
         * references (the second would never be dropped) */
        i = s->edit_attached;
        plat_unlock(&g_docs_mtx);
        return i;
    }
    for (i = 0; !d && i < MAX_DOCS; i++) {
        /* each slot in its place in the table */
        editdoc *e = (editdoc *) arr_ref(&g_docs, (size_t) i, sizeof(editdoc));
        if (e->used && str$compare_eql(&e->key, key) == 0) {
            if (e->releasing) closing = 1;
            else if (!e->retired) d = e;
        }
        /* the documents open in the reading view - counted to the end only
         * when none of them is this one, which is when it matters */
        if (!d) {
            if (e->used && e->reading && !e->retired) nread++;
            if (!e->used && free_slot < 0) free_slot = i;
        }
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
            str$copy_dx(&s->edit_error, free_slot < 0 ? ui_text(0, UI_PAGE_BUSY_TEXT) : &m_read_full);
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
        d = (editdoc *) arr_ref(&g_docs, (size_t) free_slot, sizeof(editdoc));
        mem_fill(d, 0, sizeof *d);
        blk_init(&d->blk, editdoc_BID, sizeof *d);
        dsc_init(&d->key); dsc_init(&d->lock); dsc_init(&d->ext);
        dsc_init(&d->jobdir); dsc_init(&d->savefile); dsc_init(&d->version); dsc_init(&d->sheet);
        arr_view(&d->people, (void *) 0, sizeof(edit_person), 0);
        d->used = 1;
        d->refs = 1;
        d->reading = s->reading;
        d->slides = s->reading && s->slides;
        d->book = s->reading && s->book;
        d->view0 = -1;
        d->lo = doc_lo(&s->ext, d->slides, d->book);
        plat_mutex_init(&d->mtx);
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(&d->key, key))) {
            d->used = 0; plat_mutex_free(&d->mtx); plat_unlock(&g_docs_mtx); r->oom = 1; return 0;
        }
        /* one more document of its LibreOffice: what the pool of warm
         * workers is sized by (warm_target) */
        __atomic_add_fetch(docs_lo(d->lo), 1, __ATOMIC_RELAXED);
        /* The document's own lock is taken before the table's is given up,
         * and the open runs under it alone. Whoever finds the slot from
         * here on - a second editor of the same document - waits for the
         * open at d->mtx; everybody else is not held up at all.
         *
         * The whole open used to run under the table lock: WOPI Lock,
         * download, LibreOffice start, load. Every tile, key
         * and poll of every other document needs the table lock for a
         * moment (edit_doc_get), so all of them stood still for as long
         * as one document took to open - 2.5 s for a poll that takes a
         * millisecond, measured with a download of 3 s. */
        plat_lock(&d->mtx);
        s->edit_attaching = 1;          /* a second load of this session is refused meanwhile */
        plat_unlock(&g_docs_mtx);
        /* Between the servers of a farm the host's lock decides who edits
         * a document (doc_start, WOPI Lock: a second server gets 409). The
         * lock file on a shared folder that used to stand before it
         * (ClusterLockDir) went with 0.53.0: the farm shares nothing. */
        view = -1;
        if (!doc_start(r, d, s, why)) ;                      /* doc_start set s->edit_error and *why */
        else if ((view = doc_new_view(r, d)) < 0) str$copy_dx(&s->edit_error, m_prep);
        if (view >= 0) {
            if (d->slides) d->view0 = view;
            d->ready = 1;               /* under d->mtx: what a waiting second editor looks at */
            if (!d->reading) people_join(d, s, (unsigned) view);    /* who is editing: the first */
        }
        plat_unlock(&d->mtx);
        plat_lock(&g_docs_mtx);         /* (never while holding d->mtx: the order is table, document) */
        s->edit_attaching = 0;
        if (view < 0) {
            /* No new editor attaches to the half-started document; one who
             * was waiting at d->mtx finds it not ready and leaves. What
             * was taken - the host lock, the worker, the job directory -
             * goes back when the last of them has dropped its reference
             * (doc_drop). */
            d->retired = 1;
            plat_unlock(&g_docs_mtx);
            if (*why == OPEN_SHEETS || *why == OPEN_SLIDES) {
                /* not a failure of anything: a workbook (a presentation)
                 * that is not edited. Said, with the file's name, as
                 * information - an administrator asked why a workbook is
                 * not edited finds it by the name. */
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
    /* who is editing: one more (a reading view's document has no list) */
    if (view >= 0 && !d->reading) people_join(d, s, (unsigned) view);
    wdead = d->dead;
    dead = wdead || !d->ready;
    plat_unlock(&d->mtx);
    if (view < 0) {
        if (wdead) doc_fail(d, s);         /* our reference keeps d alive */
        plat_lock(&g_docs_mtx);
        s->edit_attaching = 0;
        plat_unlock(&g_docs_mtx);
        doc_drop(d, s, 1, 0);
        if (dead && again) {
            *again = 1;                    /* the caller's second try: a fresh worker */
            return 0;
        }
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

/*
* Function: doc_attach
*
* Description: attach the session to the document for its WOPISrc - a reading
*              view to the one of its version (doc_key) -, creating and
*              starting the document if it is the first editor; gives the
*              session its own view. s->edit_error is set on failure. If the
*              open document turns out to have a dead worker, it is retired and
*              the attach is tried once more, which starts a fresh worker.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       why        int *      -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through doc_attach_once: changes dsc_nul, g_docs_lo_,
*               g_docs_mtx, g_evsrc, g_logdate, g_logfile, g_nwarm_, g_warm_
*               and 4 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Two tries (doc_attach_once) in place of a jump back to the start
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int doc_attach(rq *r, session *s, int *why)
{
    BLK_IN(s, session);
    struct dsc$descriptor *key = rq_dsc(r);
    int again = 0, ok;
    if (!doc_key(s, key)) return 0;                     /* out of memory */
    ok = doc_attach_once(r, s, why, key, &again);
    /* The document was open and could not be used: its worker was dead, or
     * the first editor's opening of it failed while this session waited
     * for it. It has been retired, and this session opens the document for
     * itself - once. */
    if (!ok && again) ok = doc_attach_once(r, s, why, key, NULL);
    return ok;
}

/*
* Function: edit_doc_get
*
* Description: the session's document, pinned for one request (release with
*              doc_drop(d, s, 0, 1)); NULL if the session is not attached.
*              *ended is set when the document has been retired - the request
*              is then answered edit_ended.
*
*              full (edit_call passes it): the request is one of an open
*              editor's, and there is a limit to how many of those are in
*              progress - for one document, and in all. Every one of them waits
*              for the document's worker on a request thread of its own. A
*              worker that hangs keeps them waiting until its deadline, and a
*              page asks for all tiles of a repaint at once: twelve tile
*              requests for one hung document used to hold every thread of the
*              server, the health check included. Beyond the limit *full is set
*              and nothing is pinned; the page asks again.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*       ended      int *      -               OUT
*       full       int *      -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_docs_mtx and g_edit_busy.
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
static editdoc *edit_doc_get(session *s, int *ended, int *full)
{
    BLK_IN(s, session);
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
/*
* Function: edit_summary
*
* Description: The log line written when an editing or reading session s ends:
*              how long it lasted, and how many polls, tiles (with their
*              kilobytes), inputs and saves it made.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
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
static void edit_summary(session *s)
{
    BLK_IN(s, session);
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

/*
* Function: edit_routine
*
* Description: a routine request of an editor that went well: counted
*              (edit_summary), and 1 - its line is left out of the log; 0
*              otherwise
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       s          session *         -               IN/OUT
*       tail       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tail is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-19  Bruli       Claude       The parts of a presentation's picture counted as input
*
* Copyright: (C) Bruli, 2026
*
*/
static int edit_routine(rq *r, session *s, const struct dsc$descriptor *tail)
{
    BLK_IN(s, session);
    DSC_IN(tail);
    static const $DESCRIPTOR(t_events, "/events");
    static const $DESCRIPTOR(t_client, "/client");
    static const $DESCRIPTOR(t_tile, "/tile");
    static const $DESCRIPTOR(t_input, "/input");
    static const $DESCRIPTOR(t_seltext, "/seltext");
    static const $DESCRIPTOR(t_state, "/state");
    static const $DESCRIPTOR(t_picture, "/picture");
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
    /* the parts of a picture are input as typing is: a picture of a few
     * megabytes comes in dozens of them */
    else if (str$compare_eql(tail, &t_input) == 0 || str$compare_eql(tail, &t_picture) == 0) n = &s->n_input;
    else if (str$compare_eql(tail, &t_seltext) == 0) n = &s->n_seltext;
    else return 0;
    __atomic_add_fetch(n, 1, __ATOMIC_RELAXED);
    if (n == &s->n_tiles) __atomic_add_fetch(&s->tile_bytes, r->out.d.dsc64$q_length, __ATOMIC_RELAXED);
    return 1;
}

/*
* Function: app_edit_free
*
* Description: detach a session: close its view, and when the last editor
*              leaves, close the document (doc_drop). This is the session free
*              hook, and the close request calls it too; the second call finds
*              the session detached.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_docs_mtx.
*               Through doc_drop, doc_fail, doc_save, edit_summary,
*               worker_call: changes g_docs_lo_, g_evsrc, g_logdate, g_logfile
*               and w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-20  Bruli       Claude       The view that closes is taken out of the list of who is editing (people_leave)
*
* Copyright: (C) Bruli, 2026
*
*/
static void app_edit_free(session *s)
{
    BLK_IN(s, session);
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
    /* out of the list of who is editing: the others' pages learn it with
     * their next poll */
    people_leave(d, view);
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
            (void) worker_call(d, g_zone, WF_VCLOSE, &pl.d, &rt, &body, RPC_INTERACTIVE, &e);
        buf_free(&body);
        buf_free(&pl);
        str$free1_dx(&e);
    }
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (dead) doc_fail(d, s);
    doc_drop(d, s, 1, 1);              /* the reference and the pin */
}

/*
* Function: host_version
*
* Description: the host's current version of the document, with this session's
*              token; "" if the host does not say
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          session *         -               IN/OUT
*       src        url_t *           const           IN
*       zone       unsigned int      -               IN
*       corr       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if corr or out
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or src is not a valid url_t.
*               Can give the memory of out back (it is empty then).
*               Through wopi_check_file_info: writes files, pipes or devices;
*               opens or creates files; sends on the network.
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
static void host_version(session *s, const url_t *src, unsigned int zone, const struct dsc$descriptor *corr,
                         struct dsc$descriptor *out)
{
    BLK_IN(s, session);
    BLK_IN(src, url_t);
    DSC_IN_OPT(corr);
    DSC_IN(out);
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
* Function: doc_save
*
* Description: Saves the document to its host with this session's token: the
*              worker writes the file, the service uploads it (PutFile under
*              the lock). d->mtx is held - every editor's save writes the same
*              file, so a second save must not overwrite it while this one is
*              being read, and the lock id must not be dropped (doc_fail)
*              halfway; every editor's input waits meanwhile. corr: the
*              reference of the request this belongs to, or NULL when there is
*              none (a session that is freed saves on its way out). 1 if the
*              host has the document; d->dirty is cleared then. Otherwise *why
*              (if asked for) says what stood in the way: the editor could not
*              write the file, the host has another lock on it, finds it too
*              large, does not let this user (any more), or did not answer.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          editdoc *         -               IN/OUT
*       s          session *         -               IN/OUT
*       zone       unsigned int      -               IN
*       corr       dsc$descriptor *  const           IN
*       why        int *             -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if corr is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Through host_version, log_ref_corr, log_wopi, plat_file_size,
*               wopi_put_file, worker_call: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; sends on the
*               network; writes the Event Log.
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
static int doc_save(editdoc *d, session *s, unsigned int zone, const struct dsc$descriptor *corr, int *why)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
    DSC_IN_OPT(corr);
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
    if (!pl.failed && worker_call(d, zone, WF_SAVE, &pl.d, &rtype, &body, RPC_SAVE, &err) &&
        rtype == WF_SAVED) {
        answered = 1;
        wf_read_init(&rd, &body.d);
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
* Function: doc_autosave
*
* Description: A changed document is saved without being asked: a minute after
*              its first unsaved change, and then every minute while there are
*              more - by the poll of whoever has it open, with that editor's
*              token; d->mtx is held. Until this existed, everything since the
*              last click on Save went with the tab that was closed, the
*              session that expired, the service that was restarted or the
*              worker that failed, and nothing said so.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Through doc_save: changes g_evsrc, g_logdate, g_logfile and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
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
static void doc_autosave(rq *r, editdoc *d, session *s)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
    uint64_t now = plat_mono_ms();
    if (!d->dirty || d->dead || !d->lock.dsc$w_length || now < d->autosave_due_ms) return;
    /* whatever comes of it: the next try is a full interval away */
    d->autosave_due_ms = now + (uint64_t) g_cfg->autosave_s * 1000u;
    (void) doc_save(d, s, r->zone, rq_ref(r), NULL);
}

/*
* Function: doc_keepalive
*
* Description: Keeps the host lock of an open document: called with d->mtx held
*              from the requests an open editor sends by itself - its poll,
*              every 1.5 s - and from input, with that session's token.
*
*              A WOPI lock lasts half an hour unless it is renewed. It used to
*              be renewed only when somebody typed, and what the host answered
*              was not looked at: a document left open over lunch kept its
*              session - the poll sees to that - while its lock ran out, and
*              from then on every save failed and anybody else could lock or
*              change the file.
*
*              Every lock_refresh_s (ten minutes) the lock is renewed, and the
*              answer decides:
*
*                renewed                 nothing more to do
*                no answer, or one that  tried again in a minute, by whichever editor
*                says nothing about the  polls next - with another token, if this
*                lock (401, 5xx)         one's was the trouble
*                the file has no lock    it ran out, or was removed on the host. It is
*                                        taken again. If the file still has the
*                                        version this document was loaded from or
*                                        saved as, nothing was missed. If not, somebody
*                                        changed the file meanwhile: a save from here
*                                        would silently replace that change, so the
*                                        lock is given back and the session ends.
*                another lock            somebody else has the document: the session
*                                        ends, and their lock is left alone.
*
*              "Ends" is the end every editor of the document sees when the
*              worker fails (d->dead), with the host named as the reason
*              (d->host_lost): no more input, no more saves, and what was typed
*              since the last save is gone - there is nowhere it could be saved
*              to.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc or s is not a valid session.
*               Through host_version, log_ref, log_wopi, wopi_lock,
*               wopi_refresh_lock: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Refreshed, refused and lost are branches; a jump is left for a failure only
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void doc_keepalive(rq *r, editdoc *d, session *s)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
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
    int st = 0, lost = 0, retaken = 0;
    struct dsc$descriptor *cur = rq_dsc(r), *err = rq_dsc(r), *ver = rq_dsc(r);
    if (!d->lock.dsc$w_length || d->dead || now < d->refresh_due_ms) return;
    /* whatever happens next, not before a minute has passed */
    d->refresh_due_ms = now + 60u * 1000u;
    url_init(&src);
    wopi_trace_init(&tr);
    str$copy_dx(&tr.corr, rq_ref(r));
    if (!url_parse(&src, &s->src, err)) goto out;
    if (!wopi_refresh_lock(g_cfg, &src, &s->token, &d->lock, r->zone, &tr, &st, cur, err) || st != 409) {
        /* refreshed: the next time when the configuration says. Not
         * refreshed, and not because of another lock: again in a minute. */
        if (st == 200) d->refresh_due_ms = now + (uint64_t) g_cfg->lock_refresh_s * 1000u;
        else log_wopi(LOG_WARN, &l_refresh, err, st, &src, &tr);
    } else if (str$compare_eql(cur, &d->lock) == 0) {
        /* a refusal that names our own lock says nothing we can act on */
        log_wopi(LOG_WARN, &l_refresh, err, st, &src, &tr);
    } else {
        /* The host has another lock on the file, or none. Editing ends
         * here - unless there is none, the host gives ours back, and the
         * file is still the one that was opened. */
        if (cur->dsc$w_length == 0) {
            /* no lock on the file: ours again, if the host gives it */
            if (!wopi_lock(g_cfg, &src, &s->token, &d->lock, r->zone, &tr, &st, cur, err) ||
                (st != 200 && st != 409)) {
                log_wopi(LOG_WARN, &l_relock, err, st, &src, &tr);
                goto out;                        /* tried again in a minute */
            }
            if (st == 200) {
                host_version(s, &src, r->zone, rq_ref(r), ver);
                retaken = d->version.dsc$w_length && str$compare_eql(ver, &d->version) == 0;
                if (retaken) {
                    log_ref(r, LOG_WARN, &l_relock, &m_retaken);
                    d->refresh_due_ms = now + (uint64_t) g_cfg->lock_refresh_s * 1000u;
                } else {
                    struct dsc$descriptor *m = rq_dsc(r);
                    str$concat(m, &m_changed, &d->version, &m_changed_to, ver, &m_changed_end, DSC_END);
                    log_ref(r, LOG_ERROR, &l_relock, m);
                    lost = 1;                    /* our lock: doc_fail gives it back */
                }
            }
        }
        if (!retaken) {
            if (!lost) {
                /* somebody else's lock, now or after ours ran out: nothing
                 * of ours is on the host any more, and nothing is to be
                 * unlocked */
                log_ref(r, LOG_ERROR, &l_relock, &m_taken);
                str$free1_dx(&d->lock);
            }
            d->host_lost = 1;
            d->dead = 1;
            d->gen++;
        }
    }
out:
    wopi_trace_free(&tr);
    url_free(&src);
}

/*
* Function: edit_json
*
* Description: A JSON answer of the editor with the status status (plain, as
*              application/json, not cached).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               OUT
*       status     int               -               IN
*       body       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if body is not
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
static void edit_json(rq *r, int status, const struct dsc$descriptor *body)
{
    DSC_IN(body);
    plain(r, status, &ct_json, body);
}

/*
* Function: edit_ended
*
* Description: 410 Gone: the document's worker failed, and editing has ended
*              for every editor of it (doc_fail). "saved" is how many seconds
*              ago this server last saved the document to the host, or -1 if it
*              has not since it was opened; the editor tells the user from it
*              which changes are lost. Called with no lock held, before
*              anything was written to the response.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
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
static void edit_ended(rq *r, editdoc *d)
{
    BLK_IN(d, editdoc);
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

/*
* Function: edit_check_dead
*
* Description: after a failed worker call, with d->mtx released: if the worker
*              died, retire the document and answer "ended" (1); otherwise the
*              caller answers the failure itself (0) - the worker is alive and
*              refused the request
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       dead       int        -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_fail: changes g_docs_mtx, g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; sends on the
*               network; writes the Event Log.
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
static int edit_check_dead(rq *r, session *s, editdoc *d, int dead)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    if (!dead) return 0;
    doc_fail(d, s);
    edit_ended(r, d);
    return 1;
}

/*
* Function: h_edit_load
*
* Description: POST .../load : attach (start + lock + load if first), reply
*              {ok,w,h,view}
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through doc_attach, doc_drop, edit_doc_get: changes dsc_nul,
*               g_docs_lo_, g_docs_mtx, g_edit_busy, g_evsrc, g_logdate,
*               g_logfile, g_nwarm_ and 5 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: one of too many slides
*   2026-12-12  Bruli       Claude       No "farm" reason: the edit lock of a shared folder is gone (ClusterLockDir)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit_load(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(j_fail, "{\"ok\":false}");
    static const $DESCRIPTOR(j_again, "{\"ok\":false,\"again\":true}");
    static const $DESCRIPTOR(j_locked, "{\"ok\":false,\"why\":\"locked\"}");
    static const $DESCRIPTOR(j_here, "{\"ok\":false,\"why\":\"here\"}");
    static const $DESCRIPTOR(j_refused, "{\"ok\":false,\"why\":\"refused\"}");
    static const $DESCRIPTOR(j_full, "{\"ok\":false,\"why\":\"full\"}");
    static const $DESCRIPTOR(j_sheets, "{\"ok\":false,\"why\":\"sheets\"}");
    static const $DESCRIPTOR(j_kind, "{\"ok\":false,\"why\":\"kind\"}");
    static const $DESCRIPTOR(j_draw, "{\"ok\":false,\"why\":\"draw\"}");
    static const $DESCRIPTOR(j_slides_why, "{\"ok\":false,\"why\":\"slides\"}");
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
                          why == OPEN_FULL ? &j_full :
                          why == OPEN_SHEETS ? &j_sheets : why == OPEN_KIND ? &j_kind :
                          why == OPEN_DRAW ? &j_draw : why == OPEN_SLIDES ? &j_slides_why : &j_fail);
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

/*
* Function: tile_numbers
*
* Description: The numbers of a tile's bands as the page names them (tile.h):
*              16 hexadecimal digits for each band, one after the other.
*              Returns how many there are; anything that is not that - "0" is
*              what a page sends that has nothing of the tile - is none, and
*              the page then gets all pixels.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor *    const           IN
*       has        dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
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
static unsigned tile_numbers(const struct dsc$descriptor *v, const struct dsc$descriptor_a *has)
{
    DSC_IN(v);
    ARR_IN(has);
    size_t i, n = v->dsc$w_length;
    unsigned c, d = 0;
    if (n == 0 || n % 16u || n / 16u > TILE_BANDS_MAX || n / 16u > arr_count(has)) return 0;
    /* sixteen hex digits a number, each into its place in has */
    for (i = 0; d <= 15u && i < n; i++) {
        c = ch_at(v, i);
        d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16u;
        if (d <= 15u) arr_set_u64(has, i / 16u, (i % 16u ? arr_u64(has, i / 16u) << 4 : 0) | d);
    }
    return d <= 15u ? (unsigned) (n / 16u) : 0u;
}

/*
* Function: h_edit_tile
*
* Description: GET .../tile?part&x&y&tw&th&cw&ch[&z] : one tile for this view.
*
*              Without z: its pixels, 4 bytes each (RGBA), as LibreOffice
*              painted them.
*
*              With z, which is how the editor's page asks: the tile in bands,
*              each with the number of its pixels, and the pixels - packed - of
*              the bands the page does not have (tile.h). z says which it has:
*              the numbers of an earlier answer, or 0. If it has them all, the
*              answer is the numbers and nothing else: 145 bytes for a tile of
*              512 rows. That is what makes a typed letter cost a few
*              kilobytes: LibreOffice reports the whole document as changed
*              after it, the page asks for every tile it shows, and what comes
*              back is the line the letter is in.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through edit_check_dead, worker_rpc: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       The notes page of a presentation's editor's slide (notes=1)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit_tile(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(p_part, "part");
    static const $DESCRIPTOR(p_x, "x"); static const $DESCRIPTOR(p_y, "y");
    static const $DESCRIPTOR(p_tw, "tw"); static const $DESCRIPTOR(p_th, "th");
    static const $DESCRIPTOR(p_cw, "cw"); static const $DESCRIPTOR(p_ch, "ch");
    static const $DESCRIPTOR(p_z, "z");
    static const $DESCRIPTOR(p_notes, "notes");
    static const $DESCRIPTOR(k_one, "1");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t part = 0, x = 0, y = 0, tw = 0, th = 0, cw = 0, ch = 0;
    int notes = 0;
    uint64_t has_[TILE_BANDS_MAX];
    struct dsc$descriptor_a has, known;  /* the numbers the page has, by place */
    unsigned nhas = 0;
    int packed = 0;
    unsigned char rtype = 0;
    buf pl, body;
    wfrd rd;
    uint32_t gw, gh;
    struct dsc64$descriptor px;      /* the tile's pixels, a view into body */
    int ok, dead;
    if (param_get(&r->query, &p_part, 0, v) == 1) dsc_to_u64(v, &part);
    if (param_get(&r->query, &p_x, 0, v) == 1) dsc_to_u64(v, &x);
    if (param_get(&r->query, &p_y, 0, v) == 1) dsc_to_u64(v, &y);
    if (param_get(&r->query, &p_tw, 0, v) == 1) dsc_to_u64(v, &tw);
    if (param_get(&r->query, &p_th, 0, v) == 1) dsc_to_u64(v, &th);
    if (param_get(&r->query, &p_cw, 0, v) == 1) dsc_to_u64(v, &cw);
    if (param_get(&r->query, &p_ch, 0, v) == 1) dsc_to_u64(v, &ch);
    /* notes=1: the notes page of a presentation's editor's slide, as its
     * view shows it (wframe.h, WF_TILE_NOTES) */
    if (param_get(&r->query, &p_notes, 0, v) == 1) notes = str$compare_eql(v, &k_one) == 0;
    if (param_get(&r->query, &p_z, 0, v) == 1) {
        packed = 1;
        ARR_OF(has, has_);
        nhas = tile_numbers(v, &has);
    }
    /* what the page asks for, and nothing beyond it (wframe.h): the
     * values go to LibreOffice as they are */
    if (!wf_tile_ok(x, y, tw, th, cw, ch) || part > 0xFFFu || (uint64_t) cw * ch * 4 > EDIT_MAX) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    buf_init(&pl, r->zone, 64);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, (uint32_t) part | (notes && d->kind == WF_KIND_SLIDES ? WF_TILE_NOTES : 0u));
    wf_i32(&pl, (int32_t) x); wf_i32(&pl, (int32_t) y);
    wf_i32(&pl, (int32_t) tw); wf_i32(&pl, (int32_t) th);
    wf_u32(&pl, (uint32_t) cw); wf_u32(&pl, (uint32_t) ch);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_TILE, &pl.d, &rtype, &body, RPC_INTERACTIVE) &&
         rtype == WF_TILEDATA;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    wf_read_init(&rd, &body.d);
    gw = wf_get_u32(&rd);
    gh = wf_get_u32(&rd);
    /* the worker's word for the size is checked against what was asked:
     * the page lays the pixels out by its own numbers - and the pixels must
     * all be there, which wf_get_bytes checks against the frame's length */
    if (!wf_get_bytes(&rd, (size_t) gw * gh * 4, &px) || gw != cw || gh != ch) {
        page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    rq_hdr(r, &hn_cache, &hv_no_store);
    if (!packed) {
        r->status = 200;
        set_ctype(r, &ct_octet);
        buf_append64(&r->out, &px);
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_octet);
    /* the numbers the page sent, as a part of their table (none: an empty
     * array) */
    if (nhas) arr_head(&known, &has, nhas);
    else arr_view(&known, (void *) 0, sizeof(uint64_t), 0);
    if (tile_bands(&r->out, &px, (unsigned) gw, (unsigned) gh, &known) < 0) r->oom = 1;
}

/*
* Function: input_event
*
* Description: one event of an input request -> the frame for the worker (type
*              and payload). 0 if it is not something the editor page sends:
*              only that is forwarded - keys with Shift or Ctrl only where they
*              move the cursor, clicks with Shift and no other modifier, the
*              commands of the ribbon and the values it can give them, all
*              within their bounds (wframe.h). Anything else would only reach
*              LibreOffice's own bindings - shortcuts and Ctrl+click actions
*              nobody has reviewed for a shared server. *edits is set if the
*              event can change the document (wframe.h). *mouse is what a mouse
*              event is (0 pressed, 1 released, 2 moved), -1 for any other: a
*              presentation's mouse can move a shape, which h_edit_input sees
*              from the row of them.
*
*              A reading view (reading) sends less, and what it sends selects
*              text and does nothing else (wframe.h, "The reading view"): the
*              selection set at a point (t=s&a=<0 start|1 end|2
*              reset>&b=<x>&c=<y>), the keys that move the cursor with Shift,
*              and the commands that select all, a word, a sentence. No mouse,
*              no value, no other key or command. A workbook's (0.30.650)
*              selects cells: the keys of the cursor with and without Shift and
*              Ctrl, Return and Tab, a cell or a range to go to and a sheet
*              (the two values of wf_read_arg_ok), all, a column, a row - and
*              no selection at a point, which is a text's.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       form       dsc$descriptor *  const           IN
*       kind       unsigned          -               IN
*       reading    int               -               IN
*       view       unsigned          -               IN
*       pl         buf *             -               IN/OUT
*       type       unsigned char *   -               OUT
*       t          dsc$descriptor *  -               IN/OUT
*       v          dsc$descriptor *  -               IN/OUT
*       edits      int *             -               OUT
*       mouse      int *             -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if form, t or v
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if pl is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Presentations: the mouse's event, a slide to go to is no change
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-19  Bruli       Claude       Presentations: no picture named by a page; notes, pane and pick change nothing
*
* Copyright: (C) Bruli, 2026
*
*/
static int input_event(const struct dsc$descriptor *form, unsigned kind, int reading, unsigned view, buf *pl,
                       unsigned char *type, struct dsc$descriptor *t, struct dsc$descriptor *v, int *edits,
                       int *mouse)
{
    DSC_IN(form);
    BLK_IN(pl, buf);
    DSC_IN(t);
    DSC_IN(v);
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
        *mouse = (int) mt;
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
        /* a picture is never named by a page: the service sends it after
         * an upload it has checked (h_edit_picture), with a name of its own */
        if (what == WF_ARG_PICTURE) return 0;
        if (param_get(form, &p_b, 1, v) != 1 || !wf_arg_ok(kind, what, v)) return 0;
        wf_u8(pl, (unsigned) what);
        wf_str(pl, v);
        /* every value changes the document, but where to go - a cell, a
         * sheet or a slide -, the notes page a view shows, which
         * animation is chosen, and the pane that shows them */
        if (what != WF_ARG_GOTO && what != WF_ARG_SHEET && what != WF_ARG_SLIDE && what != WF_ARG_NOTES &&
            what != WF_ARG_ANIM_PICK && what != WF_ARG_ANIM_PANE)
            *edits = 1;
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
 *   "cell", "addr", "fx", "fxro", "part", "sheets"
 *                            a spreadsheet's cell and sheets
 *   "gsel":[x,y,w,h], "part", "slides", "notes", "slide", "anims"
 *                            a presentation's selected shape and slides,
 *                            its notes page, the slides' size, and its
 *                            animations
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
/*
* Function: sync_twips
*
* Description: a position or a length in twips as a JSON number: none of them
*              is below zero in a document, and one that is said to be is
*              written as 0 - as a number without a sign it would be four
*              thousand million, and the page would scroll there
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       rd         wfrd *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf or rd is not a valid wfrd.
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
static void sync_twips(buf *out, wfrd *rd)
{
    BLK_IN(out, buf);
    BLK_IN(rd, wfrd);
    int32_t v = wf_get_i32(rd);
    buf_append_u64(out, v > 0 ? (uint64_t) v : 0u);
}

/*
* Function: edit_sync
*
* Description: What has changed in the document d for the page of session s
*              since the generation have, appended to out as the JSON members
*              of an answer: the areas that changed (inval), the document's
*              size (doc), the visible area, the cursor and the selection, and
*              the generation. Waits up to wait_ms for a change first. When
*              LibreOffice applied input and named no changed area, the whole
*              document counts as changed (see the comment in the body).
*              *changed is 1 if anything changed. 1, or 0 if the worker could
*              not be asked.
*
* Parameters:
*
*       Parameter    Datatype   const/volatile  Input/Output/Both
*       r            rq *       -               IN/OUT
*       d            editdoc *  -               IN/OUT
*       s            session *  -               IN/OUT
*       wait_ms      unsigned   -               IN
*       have         uint64_t   -               IN
*       all_if_none  int        -               IN
*       out          buf *      -               IN/OUT
*       changed      int *      -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc, s is not a valid session or out is not a valid
*               buf.
*               Through log_ref, worker_rpc: changes g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; writes the Event
*               Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: the slides and the selected shape
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-19  Bruli       Claude       A presentation's notes page, the slides' size and its animations
*
* Copyright: (C) Bruli, 2026
*
*/
static int edit_sync(rq *r, editdoc *d, session *s, unsigned wait_ms, uint64_t have, int all_if_none, buf *out,
                     int *changed)
{
    BLK_IN(d, editdoc);
    BLK_IN(s, session);
    BLK_IN(out, buf);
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
    unsigned blk;
    *changed = 0;
    buf_init(&pl, r->zone, 16);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, wait_ms);
    wf_u32(&pl, (uint32_t) have);
    if (pl.failed || !worker_rpc(r, d, WF_SYNC, &pl.d, &rtype, &body, RPC_INTERACTIVE) || rtype != WF_SYNCED) {
        buf_free(&pl);
        return 0;
    }
    buf_free(&pl);
    wf_read_init(&rd, &body.d);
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
        struct dsc64$descriptor skipped;
        wf_read_init(&rest, &body.d);
        (void) wf_get_bytes(&rest, 4u, &skipped);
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
         * before 0.30.580 sends nothing here; one from 0.53.0 sends 2 for
         * a presentation's slides instead (below). */
        blk = wf_done(&rd) ? 0u : wf_get_u8(&rd);
        if (blk == 2u) {
            /* A presentation's (wframe.h): "gsel":[x,y,w,h], the frame of
             * the selected shape - none where none is -, "part", the
             * view's slide from 0, and "slides":[["Slide 1",0,7],...] -
             * each slide's name, whether it is hidden, and its count of
             * changes, by which the page sees which of its pictures to
             * paint again. The names are the document's text, as a
             * workbook's sheets'. */
            static const $DESCRIPTOR(j_gsel, ",\"gsel\":[");
            static const $DESCRIPTOR(j_part, "],\"part\":");
            static const $DESCRIPTOR(j_part0, ",\"part\":");
            static const $DESCRIPTOR(j_slides, ",\"slides\":[");
            static const $DESCRIPTOR(j_open, "[\"");
            static const $DESCRIPTOR(j_mid2, "\",");
            static const $DESCRIPTOR(j_close, "]");
            $DESCRIPTOR_D(esc);
            uint32_t part, ns;
            unsigned shape = wf_get_u8(&rd);
            if (shape) {
                buf_append(out, &j_gsel);
                for (i = 0; i < 4 && !rd.bad; i++) {
                    if (i) buf_append(out, &j_comma);
                    sync_twips(out, &rd);
                }
                buf_append(out, &j_part);
            } else {
                for (i = 0; i < 4 && !rd.bad; i++) (void) wf_get_i32(&rd);
                buf_append(out, &j_part0);
            }
            part = wf_get_u32(&rd);
            ns = wf_get_u32(&rd);
            if (rd.bad || ns > WF_PARTS_MAX || part >= (ns ? ns : 1u)) return 0;
            buf_append_u64(out, part);
            buf_append(out, &j_slides);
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
                buf_append(out, &j_comma);
                buf_append_u64(out, wf_get_u32(&rd));
                buf_append(out, &j_close);
                str$free1_dx(&esc);
            }
            buf_append(out, &j_close);
            /* From 0.54.0 (wframe.h): "notes":1 where the view shows the
             * slide's notes page, "slide":[w,h], the slides' own size in
             * twips - the page's pictures of the slides keep it while the
             * view's document is the notes page -, and, where the view's
             * animation pane is open, "anims":{"add":0|1,"list":[["Shape
             * 'Title': First slide",1],...]}: whether an animation can be
             * added, and the slide's animations as LibreOffice names them -
             * text out of the document, as the slides' names - with the
             * one that is chosen. A worker before 0.54.0 sends none. */
            if (!wf_done(&rd)) {
                static const $DESCRIPTOR(j_notes, ",\"notes\":1");
                static const $DESCRIPTOR(j_slide, ",\"slide\":[");
                static const $DESCRIPTOR(j_anims, ",\"anims\":{\"add\":");
                static const $DESCRIPTOR(j_list, ",\"list\":[");
                static const $DESCRIPTOR(j_end, "]}");
                uint32_t na;
                if (wf_get_u8(&rd)) buf_append(out, &j_notes);
                buf_append(out, &j_slide);
                sync_twips(out, &rd);
                buf_append(out, &j_comma);
                sync_twips(out, &rd);
                buf_append(out, &j_close);
                if (wf_get_u8(&rd)) {
                    buf_append(out, &j_anims);
                    buf_append_u64(out, wf_get_u8(&rd) ? 1u : 0u);
                    buf_append(out, &j_list);
                    na = wf_get_u32(&rd);
                    if (rd.bad || na > WF_ANIMS_MAX) return 0;
                    for (i = 0; i < na; i++) {
                        struct dsc$descriptor text;
                        if (!wf_get_str(&rd, &text) || text.dsc$w_length > WF_ANIM_TEXT_MAX ||
                            !$VMS_STATUS_SUCCESS(json_text_append(&esc, &text, WF_ANIM_TEXT_MAX))) {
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
                    buf_append(out, &j_end);
                }
            }
        }
        if (blk == 1u) {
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

/*
* Function: edit_have
*
* Description: the number of its view's state a page says it has (?vs=...), 0
*              if none
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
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
static uint64_t edit_have(rq *r)
{
    static const $DESCRIPTOR(p_vs, "vs");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t have = 0;
    if (param_get(&r->query, &p_vs, 0, v) == 1) dsc_to_u64(v, &have);
    return have > 0xFFFFFFFFu ? 0 : have;
}

/*
* Function: edit_dirty
*
* Description: Input that can change the document was passed on: the document
*              has something its library has not. Not "an area was reported as
*              changed" - LibreOffice reports areas for more than changes
*              (wframe.h, wf_key_edits). Called with the document's lock held.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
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
static void edit_dirty(editdoc *d)
{
    BLK_IN(d, editdoc);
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
/*
* Function: h_edit_input
*
* Description: POST input: applies the page's input events (keys, mouse,
*              commands) to the document through the worker, in one call, and
*              answers with what changed (edit_sync) and the generation before
*              and after. A new sheet that LibreOffice did not add is said to
*              the page and written to the log; a document that was changed by
*              the input counts as unsaved.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_keepalive, edit_check_dead, edit_sync, log_ref,
*               worker_rpc: changes g_docs_mtx, g_evsrc, g_logdate, g_logfile
*               and w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: a drag with the mouse counts as a change
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-17  Bruli       Claude       A command LibreOffice did not carry out: said in the log
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit_input(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(j_head, "{");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_gen, ",\"gen\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_tail, "}");
    struct dsc$descriptor form, line, *t = rq_dsc(r), *v = rq_dsc(r);
    uint64_t gen_was = 0, gen_now = 0, have = edit_have(r);
    /* the request's events: each one's payload, its kind, whether it
     * changes the document and its mouse action (-1: none), in four tables
     * of its place */
    unsigned char types_[INPUT_MAX_EVENTS], edits_[INPUT_MAX_EVENTS];
    int mice_[INPUT_MAX_EVENTS];
    buf pls_[INPUT_MAX_EVENTS], json;
    struct dsc$descriptor_a types, edits, mice, pls;
    buf *pl;
    size_t a, e;
    int ne = 0, k, bad = 0, dirty = 0;
    ARR_OF(types, types_);
    ARR_OF(edits, edits_);
    ARR_OF(mice, mice_);
    ARR_OF(pls, pls_);
    if (r->body_too_big || !$VMS_STATUS_SUCCESS(dsc64_text(&form, &r->body, 0, r->body.dsc64$q_length))) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    for (a = 0; a < form.dsc$w_length && !bad; a = e + 1) {
        for (e = a; e < form.dsc$w_length && ch_at(&form, e) != '\n'; e++)
            ;
        if (e == a) continue;                    /* an empty line */
        if (ne == INPUT_MAX_EVENTS) { bad = 1; break; }
        dsc_part(&line, &form, a, e - a);
        {
            int can_change = 0, mouse = -1;
            unsigned char type = 0;
            pl = (buf *) arr_ref(&pls, (size_t) ne, sizeof(buf));
            buf_init(pl, r->zone, 4096);
            if (!input_event(&line, d->kind, d->reading, s->edit_view, pl, &type, t, v, &can_change, &mouse))
                bad = 1;
            arr_set_u8(&types, (size_t) ne, type);
            arr_set_u8(&edits, (size_t) ne, (unsigned char) can_change);
            arr_set_int(&mice, (size_t) ne, mouse);
        }
        ne++;
    }
    if (bad || ne == 0) {
        for (k = 0; k < ne; k++) buf_free((buf *) arr_ref(&pls, (size_t) k, sizeof(buf)));
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    buf_init(&json, r->zone, 65536);
    {
        int ok = 1, dead, changed = 0, applied_edits = 0;
        plat_lock(&d->mtx);
        for (k = 0; k < ne && ok; k++) {
            unsigned char ack = 0;
            unsigned type = arr_u8(&types, (size_t) k), first;
            int mouse = arr_int(&mice, (size_t) k);
            buf ackbody;
            /* the worker acknowledges an event it applied; anything else (an
             * "unknown view" error) is a refusal, not a change */
            pl = (buf *) arr_ref(&pls, (size_t) k, sizeof(buf));
            ok = worker_rpc(r, d, (unsigned char) type, &pl->d, &ack, &ackbody, RPC_INTERACTIVE) && ack == WF_ACK;
            /* the answer's first byte, where it has one (0: none) */
            first = ok && ackbody.d.dsc64$q_length >= 1 ? rd_u8(&ackbody.d, 0) : 0u;
            /* a new sheet that LibreOffice did not add (wframe.h,
             * WF_ARG_SHEET_NEW): the page sees the tabs unchanged and
             * says so; the log says it for the administrator, with the
             * file's name - "+" did nothing on the first Windows server,
             * and nothing anywhere said so */
            if (ok && type == WF_ARG && first == 1) {
                static const $DESCRIPTOR(l_nosheet, "new sheet not added");
                static const $DESCRIPTOR(l_nosheet2, ": LibreOffice added none - asked with its own name, with "
                                                     "one of the worker's and at the end. Is the structure of the "
                                                     "workbook protected?");
                struct dsc$descriptor *why = rq_dsc(r);
                str$concat(why, &s->filename, &l_nosheet2, DSC_END);
                log_ref(r, LOG_WARN, &l_nosheet, why);
            }
            /* A command LibreOffice said it did not carry out - Bold, a
             * font, anything of the ribbon (wframe.h: WF_ACK, the byte 2 and
             * LibreOffice's words, "Failed to dispatch .uno:Bold"): taken,
             * the page goes on, and the log says it once per document, with
             * the file's name. On the Windows server the commands did
             * nothing while typing worked, and nothing said why. */
            if (ok && (type == WF_UNO || type == WF_ARG) && !d->cmd_refused && first == 2) {
                static const $DESCRIPTOR(l_refused, "LibreOffice did not carry out an editor's command");
                static const $DESCRIPTOR(l_refused2, " (said once per document); LibreOffice said: ");
                struct dsc$descriptor *why = rq_dsc(r);
                struct dsc$descriptor said;
                wfrd rd;
                wf_read_init(&rd, &ackbody.d);
                (void) wf_get_u8(&rd);
                if (!wf_get_str(&rd, &said)) dsc_view(&said, NULL, 0);
                d->cmd_refused = 1;
                /* a log line: STR$ statuses are not checked (see dsc.h) */
                str$concat(why, &s->filename, &l_refused2, &said, DSC_END);
                log_ref(r, LOG_WARN, &l_refused, why);
            }
            /* A presentation's mouse: a press, a move with the button
             * down and the release may have dragged a shape elsewhere, or
             * made it larger by a handle, or drawn a selection over some
             * text, which the service cannot tell apart; the release counts
             * as a change
             * (the document may be saved once more than it had to be). A
             * click, and a double click that edits a shape's text, change
             * nothing. In a text and a spreadsheet the mouse is not counted:
             * their pages send no drag that changes something (wframe.h).
             * The press may have come in an earlier request: the state is
             * the session's. */
            if (ok && d->kind == WF_KIND_SLIDES && mouse >= 0) {
                if (mouse == 0) s->edit_drag = 1;
                else if (mouse == 2) s->edit_drag = s->edit_drag ? 2 : 0;
                else {
                    if (s->edit_drag == 2) arr_set_u8(&edits, (size_t) k, 1);
                    s->edit_drag = 0;
                }
            }
            /* unsaved from here on, whatever becomes of the events after
             * this one and of the answer (see above) - a reading view's
             * input selects and is never saved, whatever it is taken for */
            if (ok && arr_u8(&edits, (size_t) k) && !d->reading) {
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
        for (k = 0; k < ne; k++) buf_free((buf *) arr_ref(&pls, (size_t) k, sizeof(buf)));
        if (!ok) {
            buf_free(&json);
            if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
            return;
        }
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_head);
    buf_append64(&r->out, &json.d);
    buf_append(&r->out, &j_was);
    buf_append_u64(&r->out, gen_was);
    buf_append(&r->out, &j_gen);
    buf_append_u64(&r->out, gen_now);
    /* as the poll says it: the page shows it, and asks before it is closed */
    if (dirty) buf_append(&r->out, &j_unsaved);
    buf_append(&r->out, &j_tail);
    buf_free(&json);
}

/*
* Function: h_edit_paste
*
* Description: POST .../paste : text from the browser's clipboard into the
*              document at this view's cursor. The body is the text, as plain
*              text; the answer is that of .../input. Text and no more: what a
*              clipboard holds besides (HTML, pictures) would be content of
*              unknown origin handed to LibreOffice's importers in a session
*              that already has a document.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_keepalive, edit_check_dead, edit_sync, worker_rpc:
*               changes g_docs_mtx, g_evsrc, g_logdate, g_logfile and w_nul;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; starts, ends or
*               controls processes and jobs; sends on the network; writes the
*               Event Log.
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
static void h_edit_paste(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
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
    if (r->body_too_big || r->body.dsc64$q_length == 0 || r->body.dsc64$q_length > WF_PASTE_MAX ||
        !$VMS_STATUS_SUCCESS(dsc64_text(&text, &r->body, 0, r->body.dsc64$q_length)) || !wf_paste_ok(&text)) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    buf_init(&pl, r->zone, (size_t) r->body.dsc64$q_length + 16);
    buf_init(&json, r->zone, 65536);
    wf_u32(&pl, s->edit_view);
    wf_str(&pl, &text);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_PASTE, &pl.d, &ack, &ackbody, RPC_INTERACTIVE) && ack == WF_ACK;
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
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_head);
    buf_append64(&r->out, &json.d);
    buf_append(&r->out, &j_was);
    buf_append_u64(&r->out, gen_was);
    buf_append(&r->out, &j_gen);
    buf_append_u64(&r->out, gen_now);
    buf_append(&r->out, &j_unsaved);
    buf_append(&r->out, &j_tail);
    buf_free(&json);
}

/*
 * A presentation's picture (from 0.54.0): the page sends the file in parts
 * of at most RQ_MAX_FORM bytes - POST .../picture?n=0, ?n=1, ... - and the
 * last with done=1. The parts go into the job directory, picup<view>-<n>,
 * under names of the session's own view (two editors may upload at once);
 * the last one has them read together - PIC_MAX bytes at most - and
 * looked at: a PNG, a JPEG, a GIF or a BMP by its first bytes, and nothing
 * else, as LibreOffice would hand any other file to the importer it found
 * for it. The picture is written as pic<k>.<ext> with a number of the
 * document's, and the worker is told that name (WF_ARG_PICTURE), which no
 * page can send (input_event). The parts are taken away either way.
 */
#define PIC_MAX       (16u * MB)    /* a picture, at most                     */
#define PIC_PARTS_MAX 1024u         /* ... in so many parts at most           */

/*
* Function: pic_part_path
*
* Description: The name of part i of the picture view is uploading:
*              picup<view>-<i> in the job directory of d, into path. 1, or 0
*              (no memory).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          editdoc *         const           IN
*       view       unsigned          -               IN
*       i          unsigned          -               IN
*       path       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if d is not a
*               valid editdoc.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pic_part_path(const editdoc *d, unsigned view, unsigned i, struct dsc$descriptor *path)
{
    BLK_IN(d, editdoc);
    DSC_IN(path);
    static const $DESCRIPTOR(k_up, "picup");
    static const $DESCRIPTOR(k_dash, "-");
    return $VMS_STATUS_SUCCESS(str$concat(path, &d->jobdir, &k_path_sep, &k_up, DSC_END)) &&
           $VMS_STATUS_SUCCESS(dsc_append_u64(path, view)) && $VMS_STATUS_SUCCESS(str$append(path, &k_dash)) &&
           $VMS_STATUS_SUCCESS(dsc_append_u64(path, i));
}

/*
* Function: pic_forget
*
* Description: The picture the session was uploading taken away: each of its
*              parts' files, and its count and size set to none. Under the
*              document's lock.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through plat_remove_tree: changes w_nul; creates, moves or
*               deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pic_forget(rq *r, session *s, const editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    struct dsc$descriptor *path = rq_dsc(r);
    unsigned i;
    for (i = 0; i < s->pic_parts; i++)
        if (pic_part_path(d, s->edit_view, i, path)) plat_remove_tree(path);
    s->pic_parts = 0;
    s->pic_bytes = 0;
}

/*
* Function: pic_kind
*
* Description: The extension of a picture by its first bytes: ".png" for PNG's
*              eight (89 50 4E 47 0D 0A 1A 0A), ".jpg" for JPEG's FF D8 FF,
*              ".gif" for "GIF87a" and "GIF89a", ".bmp" for "BM"; NULL for
*              anything else.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *pic_kind(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    static const unsigned char sig_png_[] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    static const unsigned char sig_jpg_[] = { 0xFF, 0xD8, 0xFF };
    static const unsigned char sig_gif87_[] = { 'G', 'I', 'F', '8', '7', 'a' };
    static const unsigned char sig_gif89_[] = { 'G', 'I', 'F', '8', '9', 'a' };
    static const unsigned char sig_bmp_[] = { 'B', 'M' };
    static const $DESCRIPTOR(k_png, ".png");
    static const $DESCRIPTOR(k_jpg, ".jpg");
    static const $DESCRIPTOR(k_gif, ".gif");
    static const $DESCRIPTOR(k_bmp, ".bmp");
    struct dsc64$descriptor head, sig;
    const struct dsc$descriptor *kind = NULL;
    uint64_t n = data->dsc64$q_length;
    /* each signature against as many first bytes of the data, where it has
     * that many (dsc64_view of a constant table, mem_eq through both) */
    dsc64_view(&sig, sig_png_, sizeof sig_png_);
    dsc64_part(&head, data, 0, n < sizeof sig_png_ ? n : sizeof sig_png_);
    if (n >= sizeof sig_png_ && dsc64_eq(&head, &sig)) kind = &k_png;
    dsc64_view(&sig, sig_jpg_, sizeof sig_jpg_);
    dsc64_part(&head, data, 0, n < sizeof sig_jpg_ ? n : sizeof sig_jpg_);
    if (!kind && n >= sizeof sig_jpg_ && dsc64_eq(&head, &sig)) kind = &k_jpg;
    dsc64_view(&sig, sig_gif87_, sizeof sig_gif87_);
    dsc64_part(&head, data, 0, n < sizeof sig_gif87_ ? n : sizeof sig_gif87_);
    if (!kind && n >= sizeof sig_gif87_ && dsc64_eq(&head, &sig)) kind = &k_gif;
    dsc64_view(&sig, sig_gif89_, sizeof sig_gif89_);
    if (!kind && n >= sizeof sig_gif89_ && dsc64_eq(&head, &sig)) kind = &k_gif;
    dsc64_view(&sig, sig_bmp_, sizeof sig_bmp_);
    dsc64_part(&head, data, 0, n < sizeof sig_bmp_ ? n : sizeof sig_bmp_);
    if (!kind && n >= sizeof sig_bmp_ && dsc64_eq(&head, &sig)) kind = &k_bmp;
    return kind;
}

/*
* Function: pic_insert
*
* Description: The last part of a picture has come (h_edit_picture): the parts
*              read together, looked at (pic_kind), written as the picture
*              under the document's next number, and the worker told its name
*              (WF_ARG_PICTURE); answered as .../input is, with the areas it
*              changed - or 400 where the upload is no picture or was not
*              taken. Called with the document's lock held; gives it back.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*       have       uint64_t   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_keepalive, edit_check_dead, edit_sync, log_ref,
*               pic_forget, plat_read_file and 2 more: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pic_insert(rq *r, session *s, editdoc *d, uint64_t have)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(k_pic, "pic");
    static const $DESCRIPTOR(j_head, "{");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_gen, ",\"gen\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_tail, "}");
    static const $DESCRIPTOR(l_kind, "picture refused");
    static const $DESCRIPTOR(l_kind2, ": not a PNG, JPEG, GIF or BMP file");
    struct dsc$descriptor *path = rq_dsc(r), *name = rq_dsc(r), *why = rq_dsc(r);
    const struct dsc$descriptor *kind = NULL;
    uint64_t gen_was = 0, gen_now = 0;
    unsigned char ack = 0;
    unsigned i;
    buf all, pl, ackbody, json;
    int ok = 1, dead, changed = 0;
    /* the parts read together, looked at, and written as the picture
     * under the document's next number */
    buf_init(&all, r->zone, (size_t) PIC_MAX);
    for (i = 0; ok && i < s->pic_parts; i++)
        ok = pic_part_path(d, s->edit_view, i, path) && plat_read_file(path, &all, PIC_MAX);
    pic_forget(r, s, d);
    if (ok) kind = pic_kind(&all.d);
    if (ok && !kind) {
        str$concat(why, &s->filename, &l_kind2, DSC_END);
        log_ref(r, LOG_WARN, &l_kind, why);
        ok = 0;
    }
    ok = ok && $VMS_STATUS_SUCCESS(str$copy_dx(name, &k_pic)) && $VMS_STATUS_SUCCESS(dsc_append_u64(name, d->pics + 1u)) &&
         $VMS_STATUS_SUCCESS(str$append(name, kind)) &&
         $VMS_STATUS_SUCCESS(str$concat(path, &d->jobdir, &k_path_sep, name, DSC_END)) && plat_write_file(path, &all.d);
    buf_free(&all);
    if (ok) d->pics++;
    buf_init(&pl, r->zone, 256);
    buf_init(&json, r->zone, 65536);
    wf_u32(&pl, s->edit_view);
    wf_u8(&pl, WF_ARG_PICTURE);
    wf_str(&pl, name);
    ok = ok && !pl.failed && worker_rpc(r, d, WF_ARG, &pl.d, &ack, &ackbody, RPC_INTERACTIVE) && ack == WF_ACK;
    if (ok) {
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
        if (!edit_check_dead(r, s, d, dead)) page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append(&r->out, &j_head);
    buf_append64(&r->out, &json.d);
    buf_append(&r->out, &j_was);
    buf_append_u64(&r->out, gen_was);
    buf_append(&r->out, &j_gen);
    buf_append_u64(&r->out, gen_now);
    buf_append(&r->out, &j_unsaved);
    buf_append(&r->out, &j_tail);
    buf_free(&json);
}

/*
* Function: h_edit_picture
*
* Description: POST .../picture?n=<part>[&done=1] : a part of a picture to be
*              inserted into the view's slide (above). A part is answered
*              {"ok":true}; the last one, once the picture was taken, as
*              .../input is - with the areas it changed. A presentation's
*              editor only; the parts in order, within PIC_MAX bytes and
*              PIC_PARTS_MAX parts; part 0 begins a new picture.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through pic_forget, pic_insert, plat_remove_tree,
*               plat_write_file: changes g_docs_mtx, g_evsrc, g_logdate,
*               g_logfile and w_nul; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               starts, ends or controls processes and jobs; sends on the
*               network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit_picture(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(p_done, "done");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(j_part, "{\"ok\":true}");
    struct dsc$descriptor *v = rq_dsc(r), *path = rq_dsc(r);
    uint64_t n = 0, len = r->body.dsc64$q_length, have = edit_have(r);
    int ok, done = 0;
    if (r->body_too_big || !len || len > RQ_MAX_FORM || d->kind != WF_KIND_SLIDES || d->reading ||
        param_get(&r->query, &p_n, 0, v) != 1 || !dsc_to_u64(v, &n)) {
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    if (param_get(&r->query, &p_done, 0, v) == 1) done = str$compare_eql(v, &k_one) == 0;
    plat_lock(&d->mtx);
    if (n == 0) pic_forget(r, s, d);
    /* the parts in order, and no more bytes than PIC_MAX in all: the sum
     * written as what is left, which cannot wrap (README, coding standard
     * 13; pic_bytes never exceeds PIC_MAX, this check keeps it so) */
    ok = n == s->pic_parts && n < PIC_PARTS_MAX && s->pic_bytes <= PIC_MAX && len <= PIC_MAX - s->pic_bytes &&
         pic_part_path(d, s->edit_view, (unsigned) n, path);
    if (ok) {
        plat_remove_tree(path);
        ok = plat_write_file(path, &r->body);
    }
    if (ok) {
        s->pic_parts++;
        s->pic_bytes += len;
    }
    if (!ok) {
        pic_forget(r, s, d);
        plat_unlock(&d->mtx);
        page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
        return;
    }
    if (done) {
        pic_insert(r, s, d, have);
    } else {
        plat_unlock(&d->mtx);
        plain(r, 200, &ct_json, &j_part);
    }
}


/*
* Function: h_edit_seltext
*
* Description: GET .../seltext : what is selected in this view, as plain text -
*              for the browser's clipboard, which only the page can write to
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through edit_check_dead, worker_rpc: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void h_edit_seltext(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(ct_text, "text/plain; charset=utf-8");
    unsigned char rtype = 0;
    struct dsc64$descriptor text;    /* the selection, a view into body */
    uint32_t n = 0;
    buf pl, body;
    wfrd rd;
    int ok, dead;
    buf_init(&pl, r->zone, 16);
    wf_u32(&pl, s->edit_view);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_SEL, &pl.d, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_TEXT;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (ok) {
        /* text from the worker is served as text only if it is text:
         * well-formed UTF-8, as long as the worker says and no longer
         * than a worker may say */
        wf_read_init(&rd, &body.d);
        n = wf_get_u32(&rd);
        ok = n <= WF_TEXT_MAX && wf_get_bytes(&rd, n, &text) && wf_ok(&rd) && utf8_valid_dx64(&text);
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_text);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append64(&r->out, &text);
}

/* GET .../lists : what the ribbon's lists offer - the fonts LibreOffice
 * has and the paragraph styles of the document, as two arrays of names.
 * Names are text from the worker and go through json_text_append; a list
 * ends at EDIT_LIST_NAMES names. */
#define EDIT_LIST_NAMES 600u
/*
* Function: edit_names
*
* Description: Appends the names of list - one per line - to the response as
*              JSON strings, separated by commas, at most EDIT_LIST_NAMES of
*              them and each escaped and cut to 100 bytes (json_text_append).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       list       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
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
static void edit_names(rq *r, const struct dsc$descriptor *list)
{
    DSC_IN(list);
    static const $DESCRIPTOR(j_quote, "\"");
    static const $DESCRIPTOR(j_next, "\",\"");
    size_t from = 0, i;
    unsigned n = 0;
    for (i = 0; i <= list->dsc$w_length && n < EDIT_LIST_NAMES; i++) {
        struct dsc$descriptor name;
        $DESCRIPTOR_D(esc);
        if (i < list->dsc$w_length && ch_at(list, i) != '\n') continue;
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
* Function: hdr_json
*
* Description: POST .../client?tpx&ttw&x&y&w&h : what a spreadsheet's page
*              shows - the zoom of its tiles (a tile of tpx pixels is ttw
*              twips) and the area in its window, in twips - and the answer is
*              the headers of that area (wframe.h, WF_CLIENT): which columns
*              and rows are in it, their labels and where each ends, in pixels
*              of the tiles -
*
*                {"c":[first,start,"A",end,"B",end,...],"r":[first,start,"1",end,...]}
*
*              first: the index of the first column or row (0 is A and 1),
*              start: where it begins. POST: it changes what LibreOffice takes
*              for the view's zoom. Only for a spreadsheet; a text has no
*              headers (404).
*
*              The labels are the worker's - LibreOffice's - and are checked to
*              be what a column's or a row's label is, letters and digits; the
*              numbers are written as numbers. An answer that is not what it
*              should be ends this request, not the session.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        buf *     -               IN/OUT
*       rd         wfrd *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf or rd is not a valid wfrd.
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
static int hdr_json(buf *out, wfrd *rd)
{
    BLK_IN(out, buf);
    BLK_IN(rd, wfrd);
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
            char c = ch_at(&label, k);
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

/*
* Function: h_edit_client
*
* Description: POST client: for a workbook, tells LibreOffice which area of the
*              sheet the page shows (tpx, ttw: pixels per twip; x, y, w, h: the
*              area in twips) and answers with the column and row headers of
*              that area as JSON (c and r). 404 for a document that is not a
*              workbook, 400 for values wf_client_ok refuses.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through edit_check_dead, worker_rpc: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void h_edit_client(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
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
    if (d->kind != WF_KIND_SHEET) { page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT)); return; }
    if (param_get(&r->query, &p_tpx, 0, v) == 1) dsc_to_u64(v, &tpx);
    if (param_get(&r->query, &p_ttw, 0, v) == 1) dsc_to_u64(v, &ttw);
    if (param_get(&r->query, &p_x, 0, v) == 1) dsc_to_u64(v, &x);
    if (param_get(&r->query, &p_y, 0, v) == 1) dsc_to_u64(v, &y);
    if (param_get(&r->query, &p_w, 0, v) == 1) dsc_to_u64(v, &w);
    if (param_get(&r->query, &p_h, 0, v) == 1) dsc_to_u64(v, &h);
    /* what the page may ask for (wframe.h): it goes to LibreOffice as it is */
    if (!wf_client_ok(tpx, ttw, x, y, w, h)) { page(r, 400, T(r, UI_PAGE_BAD_REQUEST_TITLE), T(r, UI_PAGE_NOTHING_TEXT)); return; }
    buf_init(&pl, r->zone, 64);
    wf_u32(&pl, s->edit_view);
    wf_u32(&pl, (uint32_t) tpx); wf_u32(&pl, (uint32_t) ttw);
    wf_i32(&pl, (int32_t) x); wf_i32(&pl, (int32_t) y); wf_i32(&pl, (int32_t) w); wf_i32(&pl, (int32_t) h);
    plat_lock(&d->mtx);
    ok = !pl.failed && worker_rpc(r, d, WF_CLIENT, &pl.d, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_HEADERS;
    dead = d->dead;
    plat_unlock(&d->mtx);
    buf_free(&pl);
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    /* written aside first: nothing of a half-written answer goes out */
    wf_read_init(&rd, &body.d);
    buf_init(&json, r->zone, 0);
    buf_append(&json, &j_c);
    ok = hdr_json(&json, &rd);
    buf_append(&json, &j_r);
    ok = ok && hdr_json(&json, &rd) && wf_done(&rd);
    buf_append(&json, &j_end);
    if (!ok || json.failed) {
        buf_free(&json);
        page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
        return;
    }
    r->status = 200;
    set_ctype(r, &ct_json);
    rq_hdr(r, &hn_cache, &hv_no_store);
    buf_append64(&r->out, &json.d);
    buf_free(&json);
}

/*
* Function: h_edit_lists
*
* Description: GET .../lists: the fonts and paragraph styles the ribbon offers,
*              as JSON. The worker is asked under the document's lock (one RPC
*              at a time), the lock is released before the answer is written:
*              writing can take as long as the client reads. The names are the
*              worker's text about a document from outside and are escaped one
*              by one (edit_names).
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through edit_check_dead, worker_rpc: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void h_edit_lists(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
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
    ok = worker_rpc(r, d, WF_LISTS, &k_no_payload, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_NAMES;
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (ok) {
        wf_read_init(&rd, &body.d);
        ok = wf_get_str(&rd, &fonts) && wf_get_str(&rd, &styles) && wf_ok(&rd);
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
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

/*
* Function: h_read_pages
*
* Description: GET .../pages : where the pages of a reading view's text are, in
*              twips, as {"p":[x,y,w,h, x,y,w,h, ...]} - the page shows from
*              them which page is in the window. The numbers are the worker's
*              and are checked as any of its answers: at most WF_PAGES_MAX
*              pages, each value at most WF_COORD_MAX, and nothing behind them.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through edit_check_dead, worker_rpc: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void h_read_pages(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(j_a, "{\"p\":[");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_end, "]}");
    unsigned char rtype = 0;
    buf body;
    wfrd rd;
    uint32_t n = 0, i, v;
    int ok, dead;
    plat_lock(&d->mtx);
    ok = worker_rpc(r, d, WF_PAGES, &k_no_payload, &rtype, &body, RPC_INTERACTIVE) && rtype == WF_PAGERECTS;
    dead = d->dead;
    plat_unlock(&d->mtx);
    if (ok) {
        wf_read_init(&rd, &body.d);
        n = wf_get_u32(&rd);
        /* the count against the length first: n x 16 bytes must be there */
        ok = wf_ok(&rd) && n <= WF_PAGES_MAX && body.d.dsc64$q_length == 4u + (uint64_t) n * 16u;
    }
    if (!ok) {
        if (!edit_check_dead(r, s, d, dead)) page(r, 500, T(r, UI_PAGE_BUSY_TITLE), T(r, UI_PAGE_BUSY_TEXT));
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

/*
* Function: h_edit_events
*
* Description: GET .../events : the document's change generation (editors poll
*              it and repaint when it advances, so one user sees another's
*              edits), and with it the state of the asking page's view -
*              LibreOffice reports some of it late (whether a change can be
*              undone, which page the cursor is on), and a poll is how the page
*              comes by that. An area LibreOffice has reported since the last
*              request moves the generation on like one that came with input:
*              whatever it is, the pages have to paint it.
*
*              It is also where a worker that died while nobody was typing is
*              noticed: the poll comes every 1.5 s from every open editor.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_autosave, doc_keepalive, edit_check_dead,
*               edit_sync, log_detail, plat_edit_stop: changes g_docs_mtx,
*               g_evsrc, g_logdate, g_logfile and w_nul; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-20  Bruli       Claude       Who is editing: seen each poll (people_seen), the list when it changed
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_edit_events(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
    static const $DESCRIPTOR(j_a, "{\"gen\":");
    static const $DESCRIPTOR(j_was, ",\"was\":");
    static const $DESCRIPTOR(j_unsaved, ",\"unsaved\":true");
    static const $DESCRIPTOR(j_comma, ",");
    static const $DESCRIPTOR(j_b, "}");
    static const $DESCRIPTOR(j_pg, ",\"pg\":");
    static const $DESCRIPTOR(m_exited, "edit worker exited");
    static const $DESCRIPTOR(p_pg, "pg");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t gen, gen_was = 0, have = edit_have(r), pg = 0, pgen = 0;
    buf json, people;
    /* the list of who is editing, when the page does not have it yet: it
     * names the list it has by its number (pg), which is written with
     * every answer */
    int dead, dirty, synced = 0, changed = 0, known = param_get(&r->query, &p_pg, 0, v) == 1 && dsc_to_u64(v, &pg);
    int listed = 0;
    buf_init(&json, r->zone, 65536);
    buf_init(&people, r->zone, 65536);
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
    /* who is editing: this page is here, and the list where it changed */
    if (!d->reading) {
        people_seen(d, s->edit_view, plat_mono_ms());
        pgen = d->pgen;
        listed = 1;
        /* a list that could not be written whole (no memory) is not sent,
         * nor its number: the page asks again with the number it has */
        if ((!known || pg != pgen) && !people_json(&people, d, s)) listed = 0;
    }
    gen = d->gen;
    dead = d->dead;
    dirty = d->dirty;
    plat_unlock(&d->mtx);
    if (edit_check_dead(r, s, d, dead)) { buf_free(&json); buf_free(&people); return; }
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
        buf_append64(&r->out, &json.d);
    }
    if (listed) {
        buf_append(&r->out, &j_pg);
        buf_append_u64(&r->out, pgen);
        buf_append64(&r->out, &people.d);
    }
    buf_append(&r->out, &j_b);
    buf_free(&json);
    buf_free(&people);
}

/*
* Function: h_edit_save
*
* Description: POST .../save : the worker writes the document, then it is
*              PutFile'd back to the host under the shared lock with this
*              user's token
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*       d          editdoc *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session or d is not a valid editdoc.
*               Through doc_save, edit_check_dead: changes g_docs_mtx, g_evsrc,
*               g_logdate, g_logfile and w_nul; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void h_edit_save(rq *r, session *s, editdoc *d)
{
    BLK_IN(s, session);
    BLK_IN(d, editdoc);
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
/*
* Function: h_edit_close
*
* Description: POST close: the page of session s is being left. Frees the
*              session's part of the edited document (app_edit_free), leaves a
*              broadcast it had joined (show_detach) and answers {"ok":true}.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through app_edit_free, show_detach: changes g_docs_lo_,
*               g_docs_mtx, g_evsrc, g_logdate, g_logfile, g_shows_mtx and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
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
static void h_edit_close(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(j_ok, "{\"ok\":true}");
    app_edit_free(s);
    /* a meeting's page that is left leaves its show as well (from
     * 0.30.640; before, the session left it when it expired): a
     * presenter's session that has gone would otherwise be the one that
     * drives the show - see show_join */
    show_detach(s);
    edit_json(r, 200, &j_ok);
}

/*
* Function: edit_call
*
* Description: run one edit request (tile, input, events, save) with the
*              session's document pinned for its whole duration
*
* Parameters:
*
*       Parameter  Datatype                              const/volatile  Input/Output/Both
*       r          rq *                                  -               IN/OUT
*       s          session *                             -               IN/OUT
*       fn         void (*)(rq *, session *, editdoc *)  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_docs_mtx and g_edit_busy.
*               Calls fn, which the caller passed: what that does is the
*               caller's.
*               Through doc_drop, edit_doc_get: changes g_docs_lo_, g_evsrc,
*               g_logdate, g_logfile and w_nul; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; writes the Event Log.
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
static void edit_call(rq *r, session *s, void (*fn)(rq *, session *, editdoc *))
{
    BLK_IN(s, session);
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
            page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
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
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    int        used;
    int        refs;
    struct dsc$descriptor key;       /* WOPISrc                             */
    char       presenter[SID_LEN];   /* the driving session, when has_pres  */
    int        has_pres;
    int        slide;                /* current slide (1-based, for #page)  */
    uint64_t   gen;                  /* bumped when the slide changes        */
    plat_mutex mtx;
} bshow;
#define bshow_BID BLK$K_BSHOW

static bshow      g_shows_[MAX_DOCS];
static const $ARRAY(g_shows, g_shows_);  /* each slot in its place (arr_ref) */
static plat_mutex g_shows_mtx;
static int        g_shows_ready;

/*
* Function: show_join
*
* Description: Joins the session s to the broadcast of its document (one show
*              per WOPISrc, created on first join, at most MAX_DOCS at once). A
*              session that the host launched as presenter becomes the one that
*              drives the show: the presenter who arrives last drives it (see
*              the comment in the body). 1, or 0 if there is no room for
*              another show or no memory.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_shows_mtx and g_shows_ready.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int show_join(rq *r, session *s)
{
    BLK_IN(s, session);
    int i, free_slot = -1;
    bshow *sh = NULL;
    (void) r;
    if (!g_shows_ready) { plat_mutex_init(&g_shows_mtx); g_shows_ready = 1; }
    plat_lock(&g_shows_mtx);
    for (i = 0; !sh && i < MAX_DOCS; i++) {
        /* each slot in its place in the table */
        bshow *e = (bshow *) arr_ref(&g_shows, (size_t) i, sizeof(bshow));
        if (e->used && str$compare_eql(&e->key, &s->src) == 0) sh = e;
        else if (!e->used && free_slot < 0) free_slot = i;
    }
    if (!sh) {
        if (free_slot < 0) { plat_unlock(&g_shows_mtx); return 0; }
        sh = (bshow *) arr_ref(&g_shows, (size_t) free_slot, sizeof(bshow));
        mem_fill(sh, 0, sizeof *sh);
        blk_init(&sh->blk, bshow_BID, sizeof *sh);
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

/*
* Function: show_detach
*
* Description: Takes the session s out of the broadcast it joined: the show
*              loses its driver if s was the presenter, and is freed when
*              nobody is left in it.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Changes g_shows_mtx.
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
static void show_detach(session *s)
{
    BLK_IN(s, session);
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

/*
* Function: app_session_free
*
* Description: the session free hook: detach from an edit document and/or a
*              show; give back a OneNote view's notebook
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
*               Through app_edit_free, show_detach: changes g_docs_lo_,
*               g_docs_mtx, g_evsrc, g_logdate, g_logfile, g_shows_mtx and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; sends on the network;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       A OneNote view's notebook freed
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void app_session_free(session *s)
{
    BLK_IN(s, session);
    app_edit_free(s);
    show_detach(s);
    /* a OneNote view's notebook, its sections' tokens wiped (nb_free) */
    if (s->notebook) {
        nb_free((notebook *) s->notebook);
        s->notebook = (void *) 0;
    }
}

/*
* Function: show_of
*
* Description: the session's show, only while it is still the one it joined
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static bshow *show_of(session *s)
{
    BLK_IN(s, session);
    bshow *sh = (bshow *) s->show;
    if (!s->show_joined || !sh || !sh->used) return NULL;
    if (str$compare_eql(&sh->key, &s->src) != 0) return NULL;
    return sh;
}

/*
* Function: h_bcast_slide
*
* Description: POST .../slide?n=K : the presenter sets the current slide
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static void h_bcast_slide(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(p_n, "n");
    static const $DESCRIPTOR(j_ok, "{\"ok\":true}");
    static const $DESCRIPTOR(j_no, "{\"ok\":false}");
    struct dsc$descriptor *v = rq_dsc(r);
    uint64_t n = 0;
    bshow *sh = show_of(s);
    int ok = 0;
    if (!sh) { page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT)); return; }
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

/*
* Function: h_bcast_state
*
* Description: GET .../state : the current slide and generation, and whether
*              this session is the presenter
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               OUT
*       s          session *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static void h_bcast_state(rq *r, session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(j_a, "{\"slide\":");
    static const $DESCRIPTOR(j_b, ",\"gen\":");
    static const $DESCRIPTOR(j_pres_t, ",\"presenter\":true}");
    static const $DESCRIPTOR(j_pres_f, ",\"presenter\":false}");
    bshow *sh = show_of(s);
    int slide, pres;
    uint64_t gen;
    if (!sh) { page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT)); return; }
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

/*
* Function: broadcast_frame_page
*
* Description: The page of a presentation in a meeting of Skype for Business
*              (from 0.30.640): the presentation's part of the page
*              (web/slides.html) and slides.js, for the presenter and the
*              attendees alike - the role and the session id travel in body
*              data attributes (no inline script, as elsewhere). The slides are
*              painted on a canvas: the Subscription Edition of Skype for
*              Business shows a presentation as HTML5 or not at all, in the
*              browser built into its client, which is Internet Explorer's
*              engine - hence X-UA-Compatible, in the answer's header and in
*              the page: without it that browser shows a page as Internet
*              Explorer 7 did, which had no canvas. Where the session is no
*              reading view's (ReadingViewDocuments is 0: no LibreOffice of the
*              service shows presentations), data-pdf says so, and the page
*              shows the PDF in a frame, as every meeting did up to 0.30.630.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          rq *       -               IN/OUT
*       s          session *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if s is not a
*               valid session.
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
static void broadcast_frame_page(rq *r, const session *s)
{
    BLK_IN(s, session);
    static const $DESCRIPTOR(hn_xua, "X-UA-Compatible");
    static const $DESCRIPTOR(hv_edge, "IE=edge");
    static const $DESCRIPTOR(h_open, "<!DOCTYPE html>\n<html lang=\"");
    static const $DESCRIPTOR(h_rtl, "\" dir=\"rtl");
    static const $DESCRIPTOR(h_head, "\"><head><meta charset=\"utf-8\">"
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
    /* the texts slides.js shows, as data of the page (edit_frame_page) */
    static const $DESCRIPTOR(e_texts, "<script type=\"application/json\" id=\"ui-texts\">");
    static const $DESCRIPTOR(e_texts_end, "</script>\n");
    static const $DESCRIPTOR(e_js_prefix, "js.");
    static const $DESCRIPTOR(e_script, "<script src=\"" ASSET("slides.js") "\" defer></script>\n</body></html>\n");
    static const $DESCRIPTOR(r_pres, "presenter");
    static const $DESCRIPTOR(r_att, "attendee");
    buf *b = &r->out;
    /* each one in the meeting in the language of their own client: the
     * presenter's and the attendees' pages are asked for one by one */
    int lang = rq_lang(r);
    struct dsc$descriptor sid;
    dsc_view(&sid, s->id, SID_LEN);
    r->status = 200;
    bcast_headers_anc(r, ancestors_for(s));   /* script + connect + frame-src 'self' (the PDF) */
    rq_hdr(r, &hn_xua, &hv_edge);
    buf_append(b, &h_open);
    buf_append(b, ui_tag(lang));
    if (ui_rtl(lang)) buf_append(b, &h_rtl);
    buf_append(b, &h_head);
    buf_append_esc(b, &s->filename);
    buf_append(b, &h_css);
    buf_append(b, &sid);
    buf_append(b, &h_role);
    buf_append(b, s->broadcast == 1 ? &r_pres : &r_att);
    if (!s->reading) buf_append(b, &h_pdf);
    buf_append(b, &h_mid);
    buf_append_esc(b, &s->filename);
    buf_append(b, &e_tools);
    ui_expand(b, lang, &a_slides_html);
    buf_append(b, &e_texts);
    ui_json(b, lang, &e_js_prefix);
    buf_append(b, &e_texts_end);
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
    "  /* the texts of the page's language: data of the page (h_start) */\n"
    "  var texts = {};\n"
    "  try { texts = JSON.parse(document.getElementById('ui-texts').textContent); } catch (e) { /* English */ }\n"
    "  function done(btn, label) {\n"
    "    btn.textContent = texts['js.copied'] || 'Copied';\n"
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
* Function: asset_cache
*
* Description: How long a browser may keep a static file. Asked for under the
*              address of this build (ASSET), its content can never change: a
*              year, and "immutable" spares even the question whether it has.
*              Under any other address - without a version, as older pages and
*              bookmarks have it, or with the version of another build - it is
*              the current file that is sent, and it must not be kept as if it
*              belonged to that address. A developer build has no version of
*              its own (they are all 0.2.0 "dev"): its files are asked for
*              again every time.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*       current    int       -               IN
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
static void asset_cache(rq *r, int current)
{
    static const $DESCRIPTOR(hv_forever, "public, max-age=31536000, immutable");
    static const $DESCRIPTOR(hv_ask, "no-cache");
    static const $DESCRIPTOR(k_commit, WOPI_BUILD_COMMIT);
    static const $DESCRIPTOR(k_dev, "dev");
    rq_hdr(r, &hn_cache, current && str$compare_eql(&k_commit, &k_dev) != 0 ? &hv_forever : &hv_ask);
}

/*
* Function: h_static
*
* Description: which: 0 viewer.css, 1 start.js - the ones that are string
*              constants of this file (bcast.js, the meeting's script up to
*              0.30.630, was one too; slides.js has taken its place)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               OUT
*       which      int       -               IN
*       current    int       -               IN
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
static void h_static(rq *r, int which, int current)
{
    r->status = 200;
    asset_cache(r, current);
    set_ctype(r, which == 0 ? &ct_css : &ct_js);
    buf_append(&r->out, which == 0 ? &viewer_css : &start_js);
}

/*
* Function: h_asset
*
* Description: the ones that are arrays of bytes: the pictures (brand_assets.h)
*              and the files of the editor's page (web_assets.h). Their bytes
*              are added to the answer as they are; a view of them as a string
*              of the runtime, which is how this used to be done, ends at 65535
*              bytes, and the script of the editor's page is close to that.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          rq *                -               OUT
*       bytes      dsc64$descriptor *  const           IN
*       ctype      dsc$descriptor *    const           IN
*       current    int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if bytes or
*               ctype are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_asset(rq *r, const struct dsc64$descriptor *bytes, const struct dsc$descriptor *ctype, int current)
{
    DSC64_IN(bytes);
    DSC_IN(ctype);
    r->status = 200;
    asset_cache(r, current);
    set_ctype(r, ctype);
    buf_append64(&r->out, bytes);
}

#define LOG_FWD_LINES 8     /* X-Forwarded-For lines that are put together */

/*
* Function: log_who
*
* Description: Who a request came from, for its line in the log.
*
*              Without a reverse proxy: the address the connection came from.
*              Behind one, that is the proxy's address for every request, and
*              the proxy says in X-Forwarded-For whom it is working for. The
*              line then begins with the header's addresses, as if they were
*              the source, followed by "via" and the address the connection
*              came from:
*
*                203.0.113.7 via 192.0.2.10 GET / 200 0 ms
*                ? via 192.0.2.10 GET / 200 0 ms          the header is there, and is
*                                                         not a list of addresses
*
*              Only what stands after "via" is known to the server. What stands
*              before it is what the request says (fwd_clients, text.h): true
*              if the proxy is the only way to the server and writes or
*              completes the header itself, and anybody's guess otherwise. It
*              is shown here and decides nothing.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          rq *              -               IN/OUT
*       who        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if who is not a
*               valid descriptor.
*               Can give the memory of who back (it is empty then).
*               Calls r->header_at, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_who(rq *r, struct dsc$descriptor *who)
{
    DSC_IN(who);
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
/*
* Function: log_request
*
* Description: The log line of a request: method, path (without the query,
*              which can contain an access token, and with unprintable bytes
*              replaced), status, the size of the response, how long the
*              handler took and the request's reference.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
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
        char c = ch_at(&shown, i);
        if (!(c > 0x20 && c < 0x7F)) ch_put(&shown, i, '?');
    }
    log_who(r, &who);
    /* never the query: it can contain an access token */
    str$concat(&line, &who, &k_blank, m, &k_blank, &shown, sess ? &k_more : &k_none, DSC_END);
    if (sess && r->path.dsc$w_length > 6u + SID_LEN) {
        size_t n = r->path.dsc$w_length - (6u + SID_LEN);
        dsc_part(&p, &r->path, 6u + SID_LEN, n > LOG_TAIL_MAX ? LOG_TAIL_MAX : n);
        str$copy_dx(&shown, &p);
        for (i = 0; i < shown.dsc$w_length; i++) {
            char c = ch_at(&shown, i);
            if (!(c > 0x20 && c < 0x7F)) ch_put(&shown, i, '?');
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

/*
* Function: path_is
*
* Description: exact path comparison, and the case-blind one for the /op/ paths
*              (length first: STR$CASE_BLIND_COMPARE pads the shorter string)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       p          dsc$descriptor *  const           IN
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if p or k are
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
static int path_is(const struct dsc$descriptor *p, const struct dsc$descriptor *k)
{
    DSC_IN(p);
    DSC_IN(k);
    return str$compare_eql(p, k) == 0;
}

/*
* Function: path_is_ci
*
* Description: 1 if the path p is the constant k in any case of letters (same
*              length, then STR$CASE_BLIND_COMPARE); else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       p          dsc$descriptor *  const           IN
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if p or k are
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
static int path_is_ci(const struct dsc$descriptor *p, const struct dsc$descriptor *k)
{
    DSC_IN(p);
    DSC_IN(k);
    return p->dsc$w_length == k->dsc$w_length && str$case_blind_compare(p, k) == 0;
}

/*
* Function: app_handle
*
* Description: The entry of every HTTP request: routes it by method and path to
*              its handler
*              - discovery, health and heartbeat, the WOPI actions, the Online Viewers, the
*              sessions' documents and editor calls, the page's assets -
*              answers 404 or 405 otherwise, and writes the request's log line.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      -               IN/OUT
*
* Side effects: Changes g_one_lost.
*               Calls r->done, which the caller passed: what that does is the
*               caller's.
*               Through edit_call, h_attend, h_discovery, h_document, h_edit,
*               h_edit_close and 16 more: changes dsc_nul, g_disc_mtx,
*               g_docs_lo_, g_docs_mtx, g_edit_busy, g_evicted, g_evsrc,
*               g_gate_mtx and 14 more; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; starts, ends or controls processes and jobs;
*               sends on the network; changes security settings of objects;
*               writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Route /oo/onenote and view.html
*   2026-12-12  Bruli       Claude       Route /onenew (a new OneNote section through cobalt)
*   2026-12-13  Bruli       Claude       Route /onepage (a new OneNote page through cobalt)
*   2026-12-13  Bruli       Claude       s<n>.css: the colours of a OneNote view's tabs (h_tints)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       The upload of a presentation's picture (/picture)
*   2026-12-19  Bruli       Claude       OneNote changes for a lost or viewing session: JSON, counted, logged
*   2026-12-22  Bruli       Claude       Serves the drawings of the note tags (onetags.css)
*   2026-12-22  Bruli       Claude       POST onecopy: a page copied to a section (h_onenote_copy)
*
* Copyright: (C) Bruli, 2026
*
*/
void app_handle(rq *r)
{
    static const $DESCRIPTOR(r_discovery, "/hosting/discovery");
    static const $DESCRIPTOR(r_health, "/hosting/health");
    static const $DESCRIPTOR(r_heartbeat, "/hosting/heartbeats.ashx");
    static const $DESCRIPTOR(r_view, "/oo/view");
    static const $DESCRIPTOR(r_edit, "/oo/edit");
    static const $DESCRIPTOR(r_present, "/oo/present");
    static const $DESCRIPTOR(r_attend, "/oo/attend");
    static const $DESCRIPTOR(r_onenote, "/oo/onenote");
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
    static const $DESCRIPTOR(n_onenote_js, "onenote.js");
    static const $DESCRIPTOR(n_onetags_css, "onetags.css");
    static const $DESCRIPTOR(r_one_save, "/onesave");
    static const $DESCRIPTOR(r_one_new, "/onenew");
    static const $DESCRIPTOR(r_one_page, "/onepage");
    static const $DESCRIPTOR(r_one_change, "/onechange");
    static const $DESCRIPTOR(r_one_ver, "/onever");
    static const $DESCRIPTOR(r_one_copy, "/onecopy");
    static const $DESCRIPTOR(r_one_up, "/oneup");
    static const $DESCRIPTOR(l_one_view, "OneNote: request refused: the notebook was opened to be viewed, not edited");
    static const $DESCRIPTOR(n_logo, "systime-logo.png");
    static const $DESCRIPTOR(n_favicon, "favicon.ico");
    static const $DESCRIPTOR(r_favicon, "/favicon.ico");
    static const $DESCRIPTOR(ct_png, "image/png");
    static const $DESCRIPTOR(ct_ico, "image/x-icon");
    static const $DESCRIPTOR(r_sessions, "/oo/s/");
    static const $DESCRIPTOR(r_pdf, "/view.pdf");
    static const $DESCRIPTOR(r_html, "/view.html");
    static const $DESCRIPTOR(x_html, ".html");
    static const $DESCRIPTOR(x_css, ".css");
    static const $DESCRIPTOR(r_e_load, "/load");
    static const $DESCRIPTOR(r_e_tile, "/tile");
    static const $DESCRIPTOR(r_e_input, "/input");
    static const $DESCRIPTOR(r_e_save, "/save");
    static const $DESCRIPTOR(r_e_close, "/close");
    static const $DESCRIPTOR(r_e_events, "/events");
    static const $DESCRIPTOR(r_e_paste, "/paste");
    static const $DESCRIPTOR(r_e_picture, "/picture");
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
    } else if (path_is(p, &r_onenote)) {
        h_onenote(r);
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
        else if (path_is(&name, &n_editor_js)) h_asset(r, &a_editor_js, &ct_js, current);
        else if (path_is(&name, &n_editor_css)) h_asset(r, &a_editor_css, &ct_css, current);
        else if (path_is(&name, &n_slides_js)) h_asset(r, &a_slides_js, &ct_js, current);
        else if (path_is(&name, &n_onenote_js)) h_asset(r, &a_onenote_js, &ct_js, current);
        else if (path_is(&name, &n_onetags_css)) h_asset(r, &a_onetags_css, &ct_css, current);
        else if (path_is(&name, &n_logo)) h_asset(r, &a_logo_png, &ct_png, current);
        else if (path_is(&name, &n_favicon)) h_asset(r, &a_favicon_ico, &ct_ico, current);
        else page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
    } else if (path_is(p, &r_favicon) && get) {
        /* where browsers look for an icon without being told */
        h_asset(r, &a_favicon_ico, &ct_ico, 0);
    } else if (str$position(p, &r_sessions, NULL) == 1 && p->dsc$w_length > 6 + SID_LEN &&
               ch_at(p, 6 + SID_LEN) == '/') {
        /* /oo/s/<43-character id>/<verb> : the viewer PDF, the editor's
         * load/tile/input/save/close/events, and the broadcast slide/state */
        struct dsc$descriptor id, tail;
        dsc_part(&id, p, 6, SID_LEN);
        dsc_part(&tail, p, 6 + SID_LEN, DSC_MAX);
        long sec_no = section_doc(&tail, &x_html), css_no = section_doc(&tail, &x_css);
        if ((path_is(&tail, &r_pdf) || path_is(&tail, &r_html)) && get) {
            h_document(r, &id, -1);
        } else if (sec_no >= 0 && get) {
            /* a section of a OneNote view: s<n>.html */
            h_document(r, &id, sec_no);
        } else if (css_no >= 0 && get) {
            /* ... and the colours of the tabs, which its page asks for
             * while sections are still to be read ahead: s<n>.css */
            h_tints(r, &id, css_no);
        } else {
            session *es = sess_get(&id);
            /* a request of a OneNote editing page (web/onenote.js), which
             * reads this server's JSON - also where it names no session
             * that edits (below) */
            int one_post = r->method == M_POST &&
                           (path_is(&tail, &r_one_save) || path_is(&tail, &r_one_new) || path_is(&tail, &r_one_page) ||
                            path_is(&tail, &r_one_change) || path_is(&tail, &r_one_up));
            if (!es && one_post) {
                /* its session is gone - ended, or never this server's (a
                 * load balancer that sent the request to another server of
                 * the farm): counted, and said once a minute (app_tick), as
                 * anyone can make such a request; the page says it */
                __atomic_add_fetch(&g_one_lost, 1, __ATOMIC_RELAXED);
                plain(r, 404, &ct_json, &j_one_session);
            } else if (!es) {
                page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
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
                else page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
                routine = edit_routine(r, es, &tail);
                sess_put(es);
            } else if (es->editing) {
                if (path_is(&tail, &r_e_tile) && get) edit_call(r, es, h_edit_tile);
                else if (path_is(&tail, &r_e_events) && get) edit_call(r, es, h_edit_events);
                else if (path_is(&tail, &r_e_load) && r->method == M_POST) h_edit_load(r, es);
                else if (path_is(&tail, &r_e_input) && r->method == M_POST) edit_call(r, es, h_edit_input);
                else if (path_is(&tail, &r_e_paste) && r->method == M_POST) edit_call(r, es, h_edit_paste);
                else if (path_is(&tail, &r_e_picture) && r->method == M_POST) edit_call(r, es, h_edit_picture);
                else if (path_is(&tail, &r_e_seltext) && get) edit_call(r, es, h_edit_seltext);
                else if (path_is(&tail, &r_e_lists) && get) edit_call(r, es, h_edit_lists);
                else if (path_is(&tail, &r_e_client) && r->method == M_POST) edit_call(r, es, h_edit_client);
                else if (path_is(&tail, &r_r_pages) && get) edit_call(r, es, h_read_pages);
                else if (path_is(&tail, &r_e_save) && r->method == M_POST) edit_call(r, es, h_edit_save);
                else if (path_is(&tail, &r_e_close) && r->method == M_POST) h_edit_close(r, es);
                else page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
                routine = edit_routine(r, es, &tail);
                sess_put(es);
            } else if (es->one_edit) {
                /* a OneNote view that edits: its section pages send a
                 * change of text here (web/onenote.js) */
                if (path_is(&tail, &r_one_save) && r->method == M_POST) h_onenote_save(r, es);
                else if (path_is(&tail, &r_one_new) && r->method == M_POST) h_onenote_new(r, es);
                else if (path_is(&tail, &r_one_page) && r->method == M_POST) h_onenote_page(r, es);
                else if (path_is(&tail, &r_one_change) && r->method == M_POST) h_onenote_change(r, es);
                else if (path_is(&tail, &r_one_up) && r->method == M_POST) h_onenote_upload(r, es);
                else if (path_is(&tail, &r_one_ver) && get) h_onenote_version(r, es);
                else if (path_is(&tail, &r_one_copy) && r->method == M_POST) h_onenote_copy(r, es);
                else page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
                sess_put(es);
            } else if (es->broadcast) {
                /* a meeting's page that shows the PDF (no reading view on
                 * this server): the slide, the state, and close, which
                 * leaves the show (h_edit_close) */
                if (path_is(&tail, &r_b_state) && get) h_bcast_state(r, es);
                else if (path_is(&tail, &r_b_slide) && r->method == M_POST) h_bcast_slide(r, es);
                else if (path_is(&tail, &r_e_close) && r->method == M_POST) h_edit_close(r, es);
                else page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
                sess_put(es);
            } else if (one_post) {
                /* a session of this server that does not edit (a view of a
                 * notebook): its page sends nothing, so whatever sent this
                 * knew the session - logged, with its reference */
                log_ref(r, LOG_WARN, &l_one_view, &tail);
                sess_put(es);
                plain(r, 404, &ct_json, &j_one_session);
            } else {
                sess_put(es);
                page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
            }
        }
    } else if (!get && r->method != M_POST) {
        rq_hdr(r, &hn_allow, &hv_methods);
        page(r, 405, T(r, UI_PAGE_METHOD_TITLE), T(r, UI_PAGE_METHOD_TEXT));
    } else {
        page(r, 404, T(r, UI_PAGE_NOT_FOUND_TITLE), T(r, UI_PAGE_NOTHING_TEXT));
    }

    if (r->oom || r->out.failed) {
        /* a half-built response is never sent */
        int i;
        if (r->done) { r->done(r->done_arg); r->done = NULL; }
        for (i = 0; i < r->nh; i++) { str$free1_dx(rq_hname(r, i)); str$free1_dx(rq_hval(r, i)); }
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

/*
* Function: warn_weakened
*
* Description: Five switches take away something the server otherwise
*              guarantees. Two exist for the test suite, which has no TLS and
*              runs its WOPI host on the same machine; three for the case that
*              LibreOffice does not run inside part of the sandbox. Each is a
*              single registry value, and each used to be read without a word:
*              a value left behind after a test, or set by someone who should
*              not have, made a start look like any other. Now every start says
*              so, for as long as the value is there - as warnings, which on
*              Windows also reach the Event Log (plat_log), where monitoring
*              looks. The texts use the names of the registry values, because
*              that is what has to be removed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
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
static void warn_weakened(const config *c)
{
    BLK_IN(c, config);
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

/*
* Function: app_start
*
* Description: Starts the server's core with the configuration c: writes the
*              warnings about weakened settings, creates the global zone, the
*              session table, the locks of the edit and broadcast tables and
*              the proof keys' discovery document. 1, or 0 with the reason in
*              err.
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
*               Changes g_cfg, g_disc, g_disc_mtx, g_shows_mtx, g_shows_ready,
*               g_warm_mtx, g_warm_ready and g_zone.
*               Through build_discovery, docs_init, gate_init, lock_key_load,
*               plat_log, sess_set_free_hook and 4 more: changes dsc_nul,
*               g_anon_max, g_data_, g_docs_mtx, g_docs_ready, g_edit_busy,
*               g_edit_doc_max, g_edit_max and 26 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               changes security settings of objects; writes the Event Log;
*               loads libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The pool of warm workers made and filled
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int app_start(config *c, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(err);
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
    /* the texts of the pages: English, and every language DLL there is
     * (uitext.c); read once, before the first request */
    {
        $DESCRIPTOR_D(report);
        ui_init(g_zone, &report);
        plat_log(LOG_INFO, &report);
        str$free1_dx(&report);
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
    /* the warm workers: their lock made while the service is single-
     * threaded, and the first ones started - their LibreOffices start
     * while the service takes its first requests (README, "Warm
     * workers") */
    plat_mutex_init(&g_warm_mtx);
    g_warm_ready = 1;
    warm_fill(0, APP_WARM_MAX);
    warm_fill(1, APP_WARM_MAX);
    return 1;
}

/*
* Function: app_tick
*
* Description: periodic housekeeping (once a minute): expired sessions and
*              their job directories go, also when no new session would trigger
*              the sweep
*
* Parameters:
*
*       None
*
* Side effects: Changes g_gate_mtx, g_one_lost and g_turned_away.
*               Through plat_log, sess_sweep, sess_take_evicted, warm_trim:
*               changes dsc_nul, g_evicted, g_evsrc, g_logdate, g_logfile,
*               g_nwarm_, g_slots, g_warm_ and 4 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               changes security settings of objects; writes the Event Log; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The pool of warm workers trimmed, renewed and filled
*   2026-12-19  Bruli       Claude       Changes for sessions this server does not have, said once a minute
*
* Copyright: (C) Bruli, 2026
*
*/
void app_tick(void)
{
    static const $DESCRIPTOR(m_evicted, "Online Viewer sessions replaced by newer ones in the last minute: ");
    static const $DESCRIPTOR(m_hint, " (their share of MaxSessions was full)");
    static const $DESCRIPTOR(m_away, "requests asked to come back because the server was busy preparing "
                                     "documents, in the last minute: ");
    static const $DESCRIPTOR(m_away_hint, " (documents are prepared by at most Threads - 2 requests at a time, "
                                          "half of them for the Online Viewers)");
    static const $DESCRIPTOR(m_one_lost, "OneNote: changes refused in the last minute, as their editing session is "
                                         "not this server's: ");
    static const $DESCRIPTOR(m_one_hint, " (the session ended - after SessionIdleMinutes without a request, or "
                                         "when the access token expired: the notebook must be opened again - or "
                                         "another server of the farm has it: the load balancer must keep a "
                                         "user's requests on one server)");
    unsigned n;
    sess_sweep();
    /* the warm workers follow the documents open now, and are renewed */
    warm_trim(0);
    warm_trim(1);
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
    /* the same for changes of OneNote pages whose session this server does
     * not have: a page's changes that are lost, and the two reasons there
     * can be */
    n = __atomic_exchange_n(&g_one_lost, 0u, __ATOMIC_RELAXED);
    if (n) {
        $DESCRIPTOR_D(line);
        /* a log line: its STR$ status is not checked (see dsc.h) */
        str$copy_dx(&line, &m_one_lost);
        dsc_append_u64(&line, n);
        str$append(&line, &m_one_hint);
        plat_log(LOG_WARN, &line);
        str$free1_dx(&line);
    }
}

/*
* Function: app_stop
*
* Description: Stops the server's core: no host unlock any more (the process is
*              ending, the locks expire on the host), every session and its
*              worker stopped (sess_stop), the discovery document and the texts
*              of the language DLLs freed (ui_done).
*
* Parameters:
*
*       None
*
* Side effects: Changes g_disc and g_shutting_down.
*               Through sess_stop, ui_done, warm_stop_all: changes g_data_,
*               g_have_, g_nwarm_, g_slots, g_started, g_text_, g_warm_closed,
*               g_warm_mtx and 1 more; creates, moves or deletes files and
*               directories; starts, ends or controls processes and jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The warm workers end with the service
*
* Copyright: (C) Bruli, 2026
*
*/
void app_stop(void)
{
    /* edit sessions stop their workers on the way out, but skip the host
     * unlock (the process is ending; the lock expires on the host) */
    g_shutting_down = 1;
    sess_stop();
    warm_stop_all();
    buf_free(&g_disc);
    /* the texts of the other languages: no request reads them any more */
    ui_done();
}
