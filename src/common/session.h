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
 * session.h - view sessions
 *
 * A session is created when a WOPI host opens our frame (the POST with
 * the access token), or when a browser opens an Online Viewer link
 * (/op/view.aspx?src=...), and lives until no request has used it for
 * SessionIdleMinutes, or the host's access_token_ttl has passed. Every
 * request that names the session counts as use (sess_get): a view goes
 * idle once its document has been delivered, while an open editor or
 * broadcast frame asks for news every second or two and so keeps its
 * session for as long as the page stays open and the token is valid.
 *
 * The two kinds do not compete on equal terms. A host's session stands for
 * a user the host has authenticated; an Online Viewer session costs nothing
 * but one GET that anyone can send, hundreds a second. So Online Viewer
 * sessions
 *   - may hold at most a quarter of the table (ANON_SHARE); when that is
 *     full, a new one replaces an old one - first those whose document was
 *     never asked for, then the one unused for longest - instead of being
 *     refused,
 *   - expire after ANON_FIRST_USE_MS when their document is never asked
 *     for (the frame page asks for it at once; a session nobody follows up
 *     on is a request that was only sent to create it),
 *   - and give way when a host's session finds the table full.
 * A flood of viewer requests therefore recycles viewer sessions and cannot
 * turn away a user who comes through a host.
 *
 * Its id is the only thing the browser holds: 32 random bytes, base64url,
 * placed in the URL path of the document request (/oo/s/<id>/view.pdf).
 * A cookie would not work reliably here - the frame is embedded by
 * another site, where browsers increasingly block third-party cookies -
 * and a 256-bit capability cannot be guessed. The access token itself
 * never reaches the browser again; it stays in server memory.
 */
#ifndef WOPI_SESSION_H
#define WOPI_SESSION_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "plat.h"
#include "config.h"

#define SID_LEN 43                   /* 32 bytes in base64url, no padding  */

enum { S_NEW, S_READY, S_FAILED };
/* where the document comes from */
enum { SK_WOPI, SK_URL, SK_UNC };

/* Online Viewer sessions: their share of the table (one in ANON_SHARE
 * slots, at least one) and how long one may wait for the first request for
 * its document */
#define ANON_SHARE 4
#define ANON_FIRST_USE_MS (2u * 60u * 1000u)

typedef struct session {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    char       id[SID_LEN];
    int        refs;                 /* requests using it right now        */
    int        dead;                 /* removed from the table             */
    /* created and last are durations' ends on the monotonic clock
     * (plat_mono_ms): idle time must not jump when the system time is set.
     * expires_ms is a point in time the host named (access_token_ttl) and
     * so is compared with the system time (plat_now_ms). */
    uint64_t   created, last;
    /* an editor's routine requests - its polls, tiles, input and selected
     * text - that were answered without trouble: counted here instead of
     * logged one by one, and logged together when the editor leaves
     * (app.c, edit_routine). Added to by concurrent requests of the
     * session, hence atomically. */
    uint64_t   n_polls, n_tiles, tile_bytes, n_input, n_seltext;
    uint64_t   expires_ms;
    int        anon;                 /* an Online Viewer session: opened by
                                        a link, without a host's token      */
    int        used;                 /* its document has been asked for    */
    plat_mutex work;                 /* one fetch/convert at a time        */
    plat_mutex line;                 /* who wants the work stands in line
                                        here first (sess_work), so that a
                                        request which takes the work again
                                        and again - sections read ahead,
                                        app.c - lets another in between    */
    plat_mutex load;                 /* one load of an editor's or a reading
                                        view's document at a time (app.c,
                                        h_edit_load): edit_error is written
                                        there, without another lock        */
    int        state;                /* under work while the document is
                                        being prepared                     */
    int        settled;              /* it has been prepared, for good or
                                        ill: state, pdf, error and ref no
                                        longer change (app.c, h_document)  */
    int        kind;                 /* SK_WOPI, SK_URL, SK_UNC            */
    int        app;
    int        embed;
    uint64_t   size;                 /* from CheckFileInfo; 0 for viewers  */
    /* strings: class D, owned by the session */
    struct dsc$descriptor src;       /* WOPISrc, or the Online Viewer
                                        address - checked, as received     */
    struct dsc$descriptor token;     /* access token: wiped on free        */
    struct dsc$descriptor filename;  /* BaseFileName, or from the address  */
    struct dsc$descriptor ext;       /* lower case, without the dot        */
    struct dsc$descriptor version;
    struct dsc$descriptor brand;     /* BreadcrumbBrandName; the source
                                        server for Online Viewers          */
    struct dsc$descriptor close_url; /* checked, or empty                  */
    struct dsc$descriptor edit_url;  /* HostEditUrl, checked; set only for
                                        a view whose document this user
                                        could edit here, else empty       */
    struct dsc$descriptor note;      /* why a document that was to be
                                        edited is shown read-only, else
                                        empty (app.c, edit_refusal)      */
    struct dsc$descriptor jobdir;
    struct dsc$descriptor pdf;       /* the file served, once S_READY      */
    struct dsc$descriptor error;     /* message shown when S_FAILED        */
    struct dsc$descriptor edit_error;/* why an editor's or a reading view's
                                        document could not be opened - for
                                        the log (app.c, doc_attach). Not
                                        error: a reading view's session
                                        also has a PDF (Print, h_document),
                                        whose message is read without a
                                        lock once it is settled           */
    struct dsc$descriptor ref;       /* ... and the reference of the request
                                        that failed: the log line that says
                                        why carries it (app.h, rq.ref)     */
    /* who the user is, for the others who edit the same document (from 1.0,
     * app.c, "who is editing"): the host's UserFriendlyName and UserId of
     * CheckFileInfo, as the host gave them - each written out only through
     * json_text_append, which cleans text from outside */
    struct dsc$descriptor user_name;
    struct dsc$descriptor user_id;
    /* editing (SK_WOPI with editing set): the session attaches to a shared
     * edit document (one worker + one host lock per WOPISrc, see app.c) and
     * holds its own LibreOfficeKit view there, so several people can edit
     * one document at once (co-authoring) */
    int        editing;              /* launched for edit, not view        */
    /* the reading view (from 0.30.600): a view of a text is shown as the
     * editor shows it, by a LibreOffice of the service's (app.c), and
     * nothing typed or clicked reaches it. Its session attaches to a
     * document as an editor's does (edit_* below); the document is one
     * of its own, read-only, and is never locked or saved. */
    int        reading;
    /* (from 0.30.640) the document a reading view shows is a presentation,
     * shown a slide at a time (web/slides.js) - in the reading view, and
     * in a Skype for Business meeting (broadcast), where a reading view's
     * document is what the presenter and the attendees see */
    int        slides;
    /* (from 0.30.650) the document a reading view shows is a workbook,
     * shown as the editor shows one - the grid, the sheets' tabs - with
     * nothing that changes a cell (app.c, input_event) */
    int        book;
    /* a OneNote view (app.c, h_onenote): 1 a section, 2 a notebook - the
     * folder whose sections and section groups are listed when the view is
     * first asked for (convert_onenote), and each section read when it is
     * first shown (onenote_document) or, within bounds, ahead of that for
     * the colour of its tab (onenote_tints). Its pages are HTML that the
     * worker made, served as view.html and s<n>.html under a policy that
     * allows no script - except where one_edit is set. */
    int        onenote;
    /* (from 0.52) the OneNote view edits: its edit action, on a server that
     * edits OneNote (EnableOneNoteEditing, EnableEditing). The section's
     * pages then carry one script of this server's (web/onenote.js), which
     * makes the text of paragraphs and titles editable and sends a change to
     * POST onesave (app.c, h_onenote_save), which saves it into the section
     * on the host. */
    int        one_edit;
    /* the notebook of a OneNote view: its sections and section
     * groups, each section read when it is first shown (app.c, notebook).
     * Freed, its sections' tokens wiped, by the hook (app_session_free) */
    void      *notebook;
    int        edit_attached;        /* attached to an edit document        */
    int        edit_attaching;       /* a load is adding a view (app.c)     */
    void      *edit_doc;             /* the shared editdoc (app.c), or NULL */
    unsigned   edit_view;            /* this session's view id in the doc   */
    /* a presentation's mouse (from 0.53.0): 1 its button was pressed, 2
     * and then moved - a shape may have been dragged somewhere else, and
     * its release counts as a change (app.c, h_edit_input). Changed under
     * the document's lock. */
    int        edit_drag;
    /* a presentation's picture on its way up (from 0.54.0, app.c,
     * h_edit_picture): the parts that have come, and their bytes. Changed
     * under the document's lock. */
    unsigned   pic_parts;
    uint64_t   pic_bytes;
    /* Skype for Business broadcast: a presentation shown in sync, driven by
     * the presenter and followed by attendees (app.c bshow) */
    int        broadcast;            /* 0 none, 1 presenter, 2 attendee     */
    int        show_joined;          /* attached to a broadcast show        */
    void      *show;                 /* the shared bshow (app.c), or NULL   */
} session;
#define session_BID BLK$K_SESSION

/* app sets this hook; session.c calls it from free_session so an edit
 * session releases its host lock and stops its worker when it is swept or
 * at shutdown (the network part is skipped once shutdown has begun) */
typedef void (*sess_free_fn)(session *s);
void sess_set_free_hook(sess_free_fn fn);

int      sess_start(const config *c, unsigned int zone);
void     sess_stop(void);
/* a new session with one reference; anon: an Online Viewer session (see
 * above). NULL when the table is full and nothing may be replaced, or
 * without randomness. */
session *sess_new(int anon);
/* the session for an id, with a reference added; NULL if unknown/expired */
session *sess_get(const struct dsc$descriptor *id);
void     sess_put(session *s);
/* The session's work (s->work: one fetch, conversion or section read at a
 * time), taken and given back. Taken through the line: the platform's
 * mutex keeps no order, so a thread that gives the work back and asks for
 * it again at once could have it again and again while another waits. In
 * line it cannot - whoever waits for the work holds the line until it has
 * the work, and the one that comes back stands behind it. Every taker of
 * the work comes this way; one that took s->work itself would be passed
 * by. */
void     sess_work(session *s);
void     sess_work_done(session *s);
void     sess_sweep(void);
int      sess_count(void);
/* how many Online Viewer sessions were replaced by newer ones since the
 * last call (for a log line: a steady number means abuse, or a table too
 * small for the use made of the viewers) */
unsigned sess_take_evicted(void);

#endif
