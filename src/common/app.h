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
 * app.h - the request object and the application entry points
 *
 * The platform layer receives a request, fills an rq, calls app_handle()
 * and sends what the handler put into the response half of the rq. Every
 * request runs in its own vmsrt zone (one per request thread); the zone
 * is reset after the response, so nothing a request allocated there can
 * outlive it. Strings of a request are class D descriptors from the rq's
 * pool (rq_dsc), released by rq_end().
 */
#ifndef WOPI_APP_H
#define WOPI_APP_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "dscacc.h"    /* every element of a table through its descriptor */
#include "buf.h"
#include "config.h"

enum { M_GET = 1, M_HEAD, M_POST, M_OTHER };

#define RQ_NHDR 16           /* response headers                            */
#define RQ_NDS  192          /* dynamic strings per request (rq_dsc)         */
#define RQ_MAX_FORM 65536    /* request bodies: the frame POST is a small form */

typedef struct rq rq;
struct rq {
    blk_head              blk;    /* block id, length (dsc.h, "control blocks") */
    unsigned int          zone;
    /* ---- request (filled by the platform) ----------------------------- */
    int                   method;
    struct dsc$descriptor path;   /* class S view: raw path, percent-encoded */
    struct dsc$descriptor query;  /* class S view: raw query, without '?'    */
    struct dsc64$descriptor body; /* class S view: the request's body - a
                                     64-bit descriptor, because a body can
                                     be longer than a string (dsc.h); empty
                                     if there is none or it was too big   */
    int                   body_too_big;
    struct dsc$descriptor remote; /* class S view: client address (log)      */
    void                 *plat;
    /* class S view of a request header in *view; 0 if absent. The name is
     * an ASCII constant, compared without regard to case. */
    int                 (*header)(rq *r, const struct dsc$descriptor *name, struct dsc$descriptor *view);
    /* the same for a header a request may carry more than once: the view
     * of its nth line (0, 1, ...) in the order of the request, 0 when
     * there are fewer. A list may be spread over several lines of one
     * name, and a proxy may add a line of its own instead of extending
     * the one it found. */
    int                 (*header_at)(rq *r, const struct dsc$descriptor *name, unsigned nth,
                                     struct dsc$descriptor *view);
    /* ---- response (filled by the handler) ----------------------------- */
    int                   status;
    struct dsc$descriptor ctype;            /* class D                       */
    int                   nh;
    struct dsc$descriptor hname_[RQ_NHDR];  /* class D; each by its place:
                                               rq_hname                      */
    struct dsc$descriptor hval_[RQ_NHDR];   /* class D; rq_hval              */
    buf                   out;
    struct dsc$descriptor file;  /* class D; if set: send this file as body  */
    uint64_t              file_size;
    /* called after the response has been sent (e.g. to release the
     * session whose file was being sent) */
    void                (*done)(void *arg);
    void                 *done_arg;
    /* ---- string pool -------------------------------------------------- */
    int                   nds;
    struct dsc$descriptor pool_[RQ_NDS];     /* each by its place: rq_pool_at */
    struct dsc$descriptor spare;     /* handed out when the pool is empty   */
    int                   oom;       /* pool or memory exhausted: 500       */
    /* ---- diagnosis ---------------------------------------------------- */
    /* The reference of this request (class D): empty until something asks
     * for it (rq_ref). It is what links the three places a failure shows
     * up in - the page the user sees, this server's log, and the log of
     * the WOPI host, to which it is sent as X-WOPI-CorrelationId. */
    struct dsc$descriptor ref;
    uint64_t              t0;        /* plat_mono_ms when the request began */
    /* the language of the texts of the response (uitext.h): -1 until
     * rq_lang has read the request's Accept-Language */
    int                   lang;
};
#define rq_BID BLK$K_RQ

/*
* Function: rq_hname
*
* Description: The name of response header i of the request r, in its place in
*              the table (arr_ref: the str$ routines take its address). An i
*              beyond the table is a program error.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      const           IN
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
static inline struct dsc$descriptor *rq_hname(const rq *r, unsigned i)
{
    struct dsc$descriptor_a a;
    ARR_OF(a, r->hname_);
    return (struct dsc$descriptor *) arr_ref(&a, i, sizeof(struct dsc$descriptor));
}

/*
* Function: rq_hval
*
* Description: The value of response header i of the request r, as rq_hname
*              gives its name.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      const           IN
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
static inline struct dsc$descriptor *rq_hval(const rq *r, unsigned i)
{
    struct dsc$descriptor_a a;
    ARR_OF(a, r->hval_);
    return (struct dsc$descriptor *) arr_ref(&a, i, sizeof(struct dsc$descriptor));
}

/*
* Function: rq_pool_at
*
* Description: String i of the request's pool, in its place in the table.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          rq *      const           IN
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
static inline struct dsc$descriptor *rq_pool_at(const rq *r, unsigned i)
{
    struct dsc$descriptor_a a;
    ARR_OF(a, r->pool_);
    return (struct dsc$descriptor *) arr_ref(&a, i, sizeof(struct dsc$descriptor));
}

void rq_begin(rq *r, unsigned int zone);
void rq_end(rq *r);                     /* frees all strings of the request */
struct dsc$descriptor *rq_dsc(rq *r);   /* new empty class D string         */
/* the request's reference, created on first use; empty only if the system
 * has no randomness to give */
const struct dsc$descriptor *rq_ref(rq *r);
int  rq_lang(rq *r);                    /* the language its pages are in   */
/* adds a response header (copies of name and value); a failure marks the
 * request oom, so it ends with a 500 instead of a response without it    */
void rq_hdr(rq *r, const struct dsc$descriptor *name, const struct dsc$descriptor *value);

/* a new vmsrt zone for request memory (one per request thread)          */
unsigned int app_new_zone(const struct dsc$descriptor *name);

/* Warm workers (app.c, "warm workers"): how many to keep started for a
 * LibreOffice with docs documents open, at least min and pct percent of
 * docs, rounded up; 0 if min and pct are both 0. At most APP_WARM_MAX
 * (WarmWorkers is checked against the same number, config.c).           */
#define APP_WARM_MAX 64u
unsigned app_warm_size(unsigned docs, unsigned min, unsigned pct);

int  app_start(config *c, struct dsc$descriptor *err);
void app_stop(void);
void app_handle(rq *r);
/* proof keys were rotated: rebuild the discovery document */
int  app_reload_keys(void);
/* periodic housekeeping (once a minute): expired sessions and their job
 * directories go, also when no new session would trigger the sweep */
void app_tick(void);

/*
 * Does a conversion work on this server, as it is configured? Converts
 * built-in one-page documents to PDF through the same path a user's
 * document takes - job directory, LibreOffice profile, the worker in its
 * sandbox - and reports in one line what happened (report, class D).
 * Returns 1 if a PDF came out of each; the report then also names the
 * sandbox restrictions that are switched off, about which a passed test
 * says nothing.
 *
 * The documents are a text, a spreadsheet, an Excel workbook and a
 * PowerPoint presentation: one for each program of LibreOffice whose
 * documents make up what users open, and two for Calc. The programs share
 * the start of LibreOffice and little after it - on the first server
 * every spreadsheet and every presentation ran into the time limit while
 * the test, a text and then the only one, reported that LibreOffice
 * converts. The spreadsheet (a format Calc reads by itself) and the
 * workbook (read by the import for Office's formats) are two documents so
 * that a failure says which of the two it is: Calc, or that import; on
 * that server it was Calc, which an earlier guess had not thought of. The
 * test stops at the first document that does not convert.
 *
 * For that one the test is repeated (in copies of the configuration, for
 * that built-in document only) without the sandbox restrictions, then
 * with each of them alone, then with pairs of them, to find out which
 * LibreOffice does not run under. The report lists what each try did -
 * for one that failed, why - and ends with the restrictions that can stay
 * switched on. "It does not work" then comes with the registry values to
 * look at and the reason for each, or with the statement that the sandbox
 * is not the cause.
 *
 * Uses the configuration it is given and the platform layer, nothing that
 * app_start() sets up, and may run beside requests: the service gives it a
 * thread of its own (a test takes as long as a conversion does).
 *
 * The test also has the worker of its first document say which fonts
 * there are in it, and writes that down as <data>/logs/fonts.txt. fonts
 * (class D) is the line for the log about it - how many, and where the
 * names are - or empty if that worker did not answer. The first list a
 * process finds it also keeps, for the font box of the OneNote page (GET
 * onefonts); app_stop() gives it back.
 */
int  app_selftest(const config *c, struct dsc$descriptor *report, struct dsc$descriptor *fonts);
/* How long that takes at most: the test conversions (ConversionTimeoutSec
 * each, APP_SELFTEST_DOCS of them) and, when one failed, the diagnosis -
 * which gives each of its tries APP_SELFTEST_TRY_S and starts none after
 * APP_SELFTEST_DIAG_S, so that a LibreOffice that hangs does not keep the
 * self-test busy for seven conversion time-outs. "wopisvc selftest" waits
 * by these numbers. */
#define APP_SELFTEST_DOCS    4u
#define APP_SELFTEST_TRY_S   60u
#define APP_SELFTEST_DIAG_S  240u
#define APP_SELFTEST_MAX_S(conv_timeout_s) \
    (APP_SELFTEST_DOCS * (conv_timeout_s) + APP_SELFTEST_DIAG_S + APP_SELFTEST_TRY_S)

/* The font files the server keeps for its documents - in FontsDir, or in
 * "fonts" below the data directory, which this creates - as one line for
 * the log: how many go to every worker, how many that are named like
 * fonts do not, or that there are none. Like app_selftest it needs
 * nothing app_start() sets up; the service calls it before each
 * self-test. report: class D. */
void app_fonts(const config *c, struct dsc$descriptor *report);

/*
 * The copies of the server's fonts that the pages of OneNote views are
 * given (app.c, "web fonts"): made once in the life of the process, at
 * the start of the service, in "webfonts" below the data directory -
 * where the server shows OneNote and is not told to keep its fonts
 * (EnableOneNote, OneNoteWebFonts). installed: the paths of the font
 * files the system has installed for every program, a line feed after
 * each (the service: the files it has just loaded into its session);
 * the server's own font directory and LibreOffice's fonts are found
 * here. report (class D): a line for the log, empty where nothing was to
 * do. Needs nothing app_start() sets up; app_stop() frees the table and
 * removes the directory.
 */
void app_webfonts(const config *c, const struct dsc64$descriptor *installed, struct dsc$descriptor *report);
/* that directory (dir: class D); 0 if it cannot be named */
int  app_fonts_dir(const config *c, struct dsc$descriptor *dir);
/* FontAliases as the workers get it, as one line for the log: which font
 * names are drawn with which other fonts, and how many entries of the
 * setting are left out because they are not a pair of names. report
 * (class D) stays empty if the setting is. */
void app_font_aliases(const config *c, struct dsc$descriptor *report);

#endif
