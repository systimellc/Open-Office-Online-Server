/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * plat.h - what the portable server core needs from the platform
 *
 * Windows (src/win): SRW locks, BCryptGenRandom, Event Log, WinHTTP,
 * CNG keys, a job object for the worker. Linux test build (test/):
 * pthreads, sockets, OpenSSL command line - only to exercise the core.
 * Everything security-relevant that is not platform-specific (URL and
 * host checks, proof data, sessions, HTML) lives in the core, so the
 * Linux tests cover it.
 */
#ifndef WOPI_PLAT_H
#define WOPI_PLAT_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "dscacc.h"    /* every element of a table through its descriptor */
#include "buf.h"
#include "url.h"
#include "config.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include <windows.h>
typedef SRWLOCK plat_mutex;
/* the path separator, for $DESCRIPTOR(name, PLAT_SEP) */
#define PLAT_SEP "\\"
#else
#include <pthread.h>
typedef pthread_mutex_t plat_mutex;
#define PLAT_SEP "/"
#endif

/* ---- synchronisation, time, randomness -------------------------------- */
void plat_mutex_init(plat_mutex *m);
void plat_mutex_free(plat_mutex *m);
void plat_lock(plat_mutex *m);
void plat_unlock(plat_mutex *m);

uint64_t plat_now_ms(void);          /* milliseconds since 1970-01-01 UTC   */
uint64_t plat_ticks(void);           /* .NET ticks: 100 ns since 0001-01-01
                                        UTC, the X-WOPI-TimeStamp format    */
/*
 * Milliseconds on a clock that only runs forward at the pace of time and
 * is never set: for everything that is a duration - reply deadlines of the
 * worker, idle time of a session, the interval between lock refreshes,
 * how long something took. The two clocks above are the system time,
 * which is set: by time synchronisation, and by hours or days at once when
 * a virtual machine resumes or a checkpoint is restored. Measured on it,
 * every pending worker call would time out at that moment (and an edit
 * session ends when its worker does not answer), or - after a step back -
 * no time-out would fire for as long as the step was. The system time
 * stays in use where a point in time is exchanged with the host:
 * X-WOPI-TimeStamp and access_token_ttl. The zero point is arbitrary
 * (system start); only differences mean anything.
 */
uint64_t plat_mono_ms(void);
/* Random bytes of the operating system's own generator: fills the block
 * that out describes (a view of the caller's memory - dsc_view(&v, key,
 * sizeof key)), all of it. 0 if the system cannot supply them. Called by
 * rnd_bytes (rnd.h) only: the server's code takes its random bytes from
 * there, where the entropy daemon is asked first and this generator stands
 * in for it. */
int plat_random(struct dsc$descriptor *out);

/* The entropy daemon (base/entropyd: the service entropyd, which the
 * package installs beside the server) as a source of random bytes.
 *
 * plat_entropyd_open: called once at the start, while the service is
 * single-threaded. 1 if this platform has a daemon to ask, with where
 * (class D) the name it is asked at, for the log; 0 if it has none - it is
 * then never asked. Windows: 1 always; the daemon's pipe, \\.\pipe\ and
 * the name its own setting Pipe gives (the daemon's service key; entropyd
 * if there is none), read here once - a server that is to ask at another
 * name is started again. The test platform: 1 if a test names a daemon's
 * socket (posix_plat.c).
 *
 * plat_entropyd: out's length - 1 to 4096 bytes, the most one request of
 * the daemon's protocol gives (base/entropyd/src/proto.h) - of random
 * bytes from the daemon, all of them: 1. Or 0, with why (class D) what
 * stood in the way, for the log, and out in any state - the caller fills
 * it from elsewhere. It does not wait long for a daemon that does not
 * answer (seconds), and it may be called on several threads at once.
 *
 * What is the daemon, on Windows: any program can make a pipe of a name
 * nobody holds. A daemon that is down leaves its pipe's name free, and a
 * program that took it would hand the server the "random" numbers of its
 * session ids and keys. So the pipe is asked only if LocalService - the
 * account the daemon's service runs under -, SYSTEM or the administrators
 * own it: an owner an unprivileged program cannot give a pipe it makes.
 * And the pipe is opened so that its server cannot act as the service
 * (anonymous: no impersonation), whoever it is.
 *
 * plat_entropyd_close: called at the stop; gives back what open made. */
int  plat_entropyd_open(struct dsc$descriptor *where);
int  plat_entropyd(struct dsc$descriptor *out, struct dsc$descriptor *why);
void plat_entropyd_close(void);
/* HMAC-SHA-256 (RFC 2104) of data under key: 32 bytes into out. 0 if the
 * system's cryptography refuses - callers then do without what they
 * wanted the value for. Used to give a document's host lock an id that
 * only this server can compute (app.c, lock_id). */
int plat_hmac_sha256(const struct dsc$descriptor *key, const struct dsc$descriptor *data, unsigned char out[32]);

/*
 * Log levels, in the order the code has always used them (INFO=0, WARN=1,
 * ERROR=2), with two more added for debugging. They are NOT the 1..5
 * LoggingLevel; each maps to the lowest LoggingLevel at which it is written
 * (ERROR at 1, WARN at 2, INFO at 3, DEBUG at 4, TRACE at 5), so raising the
 * level only ever adds lines. DEBUG and TRACE are for the developer switch and
 * go to the log file only - never to the Windows Event Log, which must not be
 * flooded. plat_log filters by the level set with plat_log_set_level.
 */
enum { LOG_INFO, LOG_WARN, LOG_ERROR, LOG_DEBUG, LOG_TRACE };
void plat_log(int level, const struct dsc$descriptor *msg);
/* Set the active LoggingLevel (1..5): plat_log writes a line only if its
 * level is enabled at this setting. config_finish calls it once the
 * configuration is read; until then the default (3, INFO) applies. */
void plat_log_set_level(int logging_level);
/* Set how many days of rotated log files are kept (0 = keep forever). On
 * Windows this arms the daily cleanup that deletes older dated archives; the
 * Linux test build logs to stderr and keeps no files, so it is a no-op there.
 * config_finish calls it once the configuration is read. */
void plat_log_set_keep_days(int days);

/* 1 from the moment the service has been told to stop. Waits of the
 * platform layer end then (a conversion is given up, a download broken
 * off); the core asks where it would otherwise begin something long that
 * nobody will wait for. */
int plat_stopping(void);

/* 1 while this server is a node of a farm that is without quorum: its
 * connection manager has said "%CNXMAN, Quorum lost, blocking activity"
 * and the node waits for the farm to come back (README, "The farm").
 * 0 otherwise - always for a server that is in no farm. The health
 * address asks with every probe (app.c, /hosting/heartbeats.ashx), so
 * the answer is the node's state as it is then, not a note of what the
 * connection manager said last: a node also leaves that state by a
 * state transition, with no message that quorum is back. */
int plat_quorum_lost(void);

/* ---- files (paths are UTF-8 descriptors) ------------------------------ */
/* A new directory with a random name under <data_dir>/jobs; path (class D)
 * receives it. The service, SYSTEM and administrators have it through the
 * data directory; it is where a sandboxed worker may write. Which worker:
 * on Windows the one that is started on it - the platform grants the
 * directory to that worker's own SID when it starts it (sandbox.c) - or,
 * with SandboxRestrictedSids off, every worker. */
int     plat_mkdir_job(const config *c, struct dsc$descriptor *path);
int     plat_mkdir(const struct dsc$descriptor *path);
/* A new directory for files of the server's own that nobody else is to
 * read, change or add to - the copies of its fonts that it serves (app.c,
 * "web fonts"). Made closed: on Windows with an access control list of
 * its own - SYSTEM, the Administrators and the account that makes it, the
 * service's; nothing inherited from the directory above; inherited by
 * everything made inside. 1 only if this call made it: a directory - or
 * anything else - that is there under the name already is not taken (0),
 * so what is served from it was put there by this run of the server. */
int     plat_mkdir_closed(const struct dsc$descriptor *path);
/* A new file with data as its whole content; never writes into a file that
 * exists. data is a 64-bit descriptor: a file can be longer than a string. */
int     plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data);
/*
* Function: plat_write_text
*
* Description: A string as a file's whole content - the form most callers have.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or text
*               are not a valid descriptor.
*               Through plat_write_file: writes files, pipes or devices; opens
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
static inline int plat_write_text(const struct dsc$descriptor *path, const struct dsc$descriptor *text)
{
    DSC_IN(path);
    DSC_IN(text);
    struct dsc64$descriptor data;
    dsc64_of(&data, text);
    return plat_write_file(path, &data);
}
int64_t plat_file_size(const struct dsc$descriptor *path);   /* -1: missing */
/* The first bytes of a file into the block head describes (a view of the
 * caller's memory), as many as head is long - all of them or failure (0):
 * the callers compare them with a file type's signature, and a shorter
 * file has none. */
int     plat_read_head(const struct dsc$descriptor *path, struct dsc$descriptor *head);
void    plat_remove_tree(const struct dsc$descriptor *path);
/* The whole plain file path, appended to into: a piece at a time, and at
 * most max bytes - a longer file is a failure, not a file cut short. 1, or
 * 0 (into then holds what was read; the caller discards it). For files a
 * worker wrote in a job directory (the OneNote view, app.c), whose size is
 * the worker's to choose. */
int     plat_read_file(const struct dsc$descriptor *path, buf *into, uint64_t max);
/* The texts of the language tag (de-DE), from its language DLL
 * (lang\<tag>\wopiui.dll next to the program): strings 0 to count - 1 of
 * its string table, appended to into as records of uitext.c - a 16-bit
 * number, a 16-bit length (little-endian) and the UTF-8 bytes. The DLL is
 * read as data; nothing of it runs. 1, or 0 if there is no such DLL or it
 * cannot be read (the language is then not offered). */
int     plat_ui_load(const struct dsc$descriptor *tag, unsigned int count, buf *into);
/*
 * The font files of directory `from`, for a worker: every plain file in
 * it (no directory, no link) that begins like a font file
 * (font_sfnt_kind) is copied into the directory `to`, which exists and is
 * empty - until max_files files or max_bytes bytes are reached. With to
 * NULL nothing is copied and the files are only counted, by the same
 * rules. 0 if `from` cannot be read at all - it need not exist - and
 * then *found is all zeros. Files in subdirectories are not looked at.
 */
typedef struct fonts_found {
    unsigned files;     /* font files copied, or that would be             */
    uint64_t bytes;     /* their size                                      */
    int      more;      /* a limit left some out                           */
    unsigned refused;   /* named like a font file (font_file_name) and not
                         * taken, for another reason than a limit: not to
                         * be read by this account, a link, or not a font
                         * by its first bytes                              */
} fonts_found;
int     plat_fonts_copy(const struct dsc$descriptor *from, const struct dsc$descriptor *to, unsigned max_files,
                        uint64_t max_bytes, fonts_found *found);
/*
 * The font files of directory `dir`, for the web fonts of the OneNote
 * page (app.c, "web fonts"): the full path of every file plat_fonts_copy
 * would take - a plain file that begins like a font file; no link,
 * nothing in a subdirectory - appended to `paths`, a line feed after
 * each, at most max_files of them. Only where the files are: the caller
 * reads each one (plat_read_file, with its own limit) and serves none of
 * them - what a browser is sent is a file the server wrote
 * (webfont.h). 0 if the directory cannot be read at all; it need not
 * exist.
 */
int     plat_fonts_list(const struct dsc$descriptor *dir, buf *paths, unsigned max_files);
/*
 * The whole font file path, appended to into, at most max bytes - a
 * longer file is a failure. plat_read_file for a file the system or an
 * administrator names, not a worker: no link is followed and no
 * directory read, but the file may have a second name (hard link). The
 * fonts Windows comes with have one - each lies in the Fonts directory
 * and in the component store -, and plat_read_file, whose rule is for
 * what a worker wrote, reads none of them.
 */
int     plat_read_font(const struct dsc$descriptor *path, buf *into, uint64_t max);

/* ---- HTTP client (WOPI host calls; Online Viewer downloads) ------------ */
#define HTTP_MAX_XHDR 12            /* a WOPI call sends up to ten          */
#define HTTP_MAX_WANT 8             /* response headers a caller can ask for:
                                       a WOPI write call asks for seven (the
                                       host's error, its server, its reason
                                       for a refused lock, the current lock,
                                       SharePoint's correlation id, the
                                       answer's Content-Type and
                                       Content-Encoding)                    */
typedef struct http_get {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    const url_t *url;           /* already checked against the host policy */
    const struct dsc$descriptor *full;  /* the URL exactly as sent (proof) */
    int          nh;
    const struct dsc$descriptor *hname_[HTTP_MAX_XHDR];   /* each by its
                                                             place: http_hname */
    const struct dsc$descriptor *hval_[HTTP_MAX_XHDR];    /* ... http_hval   */
    size_t       max_body;      /* the request fails beyond this           */
    buf         *body;          /* receives the body, or ...               */
    const struct dsc$descriptor *file;  /* ... it is written to this file  */
    int          plain_ok;      /* http:// acceptable for this call (WOPI:
                                   AllowHttp, tests only; Online Viewers:
                                   OnlineViewersAllowHttp)                 */
    /* the write path (editing): a POST with X-WOPI-Override instead of a
     * GET. NULL method means GET, and every field below is then unused -
     * http_get_init() has zeroed them for the view/download callers. */
    const struct dsc$descriptor *method;    /* "POST", or NULL for GET      */
    const struct dsc$descriptor *req_file;  /* request body streamed from
                                               this file (PutFile), or NULL
                                               for no body (lock calls)     */
    uint64_t     req_len;       /* bytes of req_file to send (its size)     */
    /* response headers to capture, whatever the status (X-WOPI-Lock on a
     * lock conflict, the host's X-WOPI-ServerError): the value of header
     * http_want(g, i) is copied into http_got(g, i) (class D), which is
     * emptied if the header is absent. nwant is 0 on calls that need none.
     * The values are the remote side's text: for comparing and for the log
     * only. The tables are reached by place through those two, which test
     * the place against them. */
    int          nwant;
    const struct dsc$descriptor *want_[HTTP_MAX_WANT];
    struct dsc$descriptor       *got_[HTTP_MAX_WANT];
    /* results */
    int          status;        /* HTTP status, 0 if no response           */
    uint64_t     body_len;
    struct dsc$descriptor err;  /* class D, reason when the call failed    */
} http_get;
#define http_get_BID BLK$K_HTTP_GET

/*
* Function: http_field_ok
*
* Description: Whether d may stand in a request header as it is: a value of the
*              characters from space to "~" (no control character - a CR or an
*              LF would end the header line and begin another - and nothing
*              beyond ASCII), or with name set a name of the characters from
*              "!" to "~" without ":". The HTTP clients join the headers into
*              lines (CRLF) for the wire or for WinHttpAddRequestHeaders, which
*              takes several lines in one string: what reaches them has been
*              checked where it came in (wopi_token_ok), and a field that does
*              not pass here is a program error (http_hname, http_hval,
*              add_hdr).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       name       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (security review 2026-12-20, finding 1: no CR LF in a header)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int http_field_ok(const struct dsc$descriptor *d, int name)
{
    DSC_IN(d);
    size_t i, n = d->dsc$w_length;
    unsigned int lo = name ? 0x21u : 0x20u, c;
    int ok = !name || n > 0;            /* a name has a character at least */
    for (i = 0; ok && i < n; i++) {
        c = ch_at(d, i);
        ok = c >= lo && c <= 0x7e && !(name && c == ':');
    }
    return ok;
}

/*
* Function: http_hname
*
* Description: The name of extra header i of the request g, read from its table
*              by index (an i beyond the table is a program error).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       g          http_get *  const           IN
*       i          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*   2026-12-20  Bruli       Claude       A name that may not stand in a header is a program error
*
* Copyright: (C) Bruli, 2026
*
*/
static inline const struct dsc$descriptor *http_hname(const http_get *g, unsigned i)
{
    BLK_IN(g, http_get);
    struct dsc$descriptor_a a;
    const struct dsc$descriptor *d;
    ARR_OF(a, g->hname_);
    d = (const struct dsc$descriptor *) arr_ptr(&a, i);
    /* both clients read the names through here to join them into lines */
    PROGRAM_ERROR_IF(!http_field_ok(d, 1), "http_hname: a header name with a character a name cannot hold");
    return d;
}

/*
* Function: http_hval
*
* Description: The value of extra header i of the request g, as http_hname
*              gives its name.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       g          http_get *  const           IN
*       i          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*   2026-12-20  Bruli       Claude       A value with a control character is a program error
*
* Copyright: (C) Bruli, 2026
*
*/
static inline const struct dsc$descriptor *http_hval(const http_get *g, unsigned i)
{
    BLK_IN(g, http_get);
    struct dsc$descriptor_a a;
    const struct dsc$descriptor *d;
    ARR_OF(a, g->hval_);
    d = (const struct dsc$descriptor *) arr_ptr(&a, i);
    /* both clients read the values through here to join them into lines:
     * a CR or an LF would begin a header nobody meant (add_hdr checks it
     * when the header is made; this is the last place before the wire) */
    PROGRAM_ERROR_IF(!http_field_ok(d, 0), "http_hval: a header value with a control character (not checked)");
    return d;
}

/*
* Function: http_want
*
* Description: The name of response header i that the request g asks for (the
*              table of add_want; an i beyond it is a program error).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       g          http_get *  const           IN
*       i          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline const struct dsc$descriptor *http_want(const http_get *g, unsigned i)
{
    BLK_IN(g, http_get);
    struct dsc$descriptor_a a;
    ARR_OF(a, g->want_);
    return (const struct dsc$descriptor *) arr_ptr(&a, i);
}

/*
* Function: http_got
*
* Description: Where the value of response header i goes (class D), as
*              http_want names the header.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       g          http_get *  const           IN
*       i          unsigned    -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if g is not a
*               valid http_get.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline struct dsc$descriptor *http_got(const http_get *g, unsigned i)
{
    BLK_IN(g, http_get);
    struct dsc$descriptor_a a;
    ARR_OF(a, g->got_);
    return (struct dsc$descriptor *) arr_ptr(&a, i);
}
/*
* Function: http_get_init
*
* Description: Every caller starts with this and then sets only the fields it
*              uses. The structure grows - the write path was added for editing
*              - and a caller that assigns its fields one by one leaves every
*              later addition undefined without a compiler warning: that is how
*              fetch_url() came to pass stack garbage as method, req_file and
*              the places of response headers to the HTTP client. Zeroed, a
*              field a caller does not know about means "not used".
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       g          http_get *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       The control block head after the zeroing (dsc.h, "control blocks")
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void http_get_init(http_get *g)
{
    mem_fill(g, 0, sizeof *g);
    blk_init(&g->blk, http_get_BID, sizeof *g);
    dsc_init(&g->err);
}
/* 1 if a response arrived (any status); 0 on transport/policy failure */
int plat_http_get(const config *c, http_get *g);

/* ---- Online Viewers: documents on file shares ------------------------- */
/* results of the document fetches for Online Viewers                     */
enum { FETCH_OK, FETCH_NOTFOUND, FETCH_DENIED, FETCH_TOOBIG, FETCH_REDIRECT, FETCH_FAILED };
/* Copies \\server\share\...\file (already checked by unc_check() and
 * against OnlineViewerHosts) to dst, at most max bytes. Only a plain file
 * is read - no directory, no reparse point. FETCH_*; err gets a detail
 * for the log. */
int plat_unc_read(const config *c, const struct dsc$descriptor *unc, uint64_t max,
                  const struct dsc$descriptor *dst, struct dsc$descriptor *err);

/* ---- proof keys ------------------------------------------------------- */
/* PKCS#1 v1.5 / SHA-256 signature of data with the current (old = 0) or
 * previous (old = 1) proof key, into sig: a class D string of the
 * signature's bytes (replaced; emptied on failure) */
int plat_proof_sign(int old, const struct dsc64$descriptor *data, struct dsc$descriptor *sig);
/* public key as big-endian modulus and exponent; like sig above, each is
 * a class D string of bytes (a 4096-bit modulus is 512 of them) */
int plat_proof_public(int old, struct dsc$descriptor *modulus, struct dsc$descriptor *exponent);

/* ---- LibreOffice worker ------------------------------------------------ */
enum { CONV_OK = 0, CONV_TIMEOUT, CONV_FAILED, CONV_NOSTART };
/* converts in -> out (PDF) in a sandboxed process; profile is the
 * LibreOffice user profile directory prepared for this job */
int plat_run_worker(const config *c, const struct dsc$descriptor *profile, const struct dsc$descriptor *in,
                    const struct dsc$descriptor *out, struct dsc$descriptor *err);

/* ---- editing worker (a long-lived LibreOfficeKit process) -------------- */
/*
 * The edit worker holds one document open and is driven by the service
 * over a pipe with the frames of wframe.h. It runs in the same sandbox as
 * the one-shot converter (job object, privilege-free restricted
 * low-integrity token, mitigations, the firewall rule on the worker
 * program), but with its stdin and stdout redirected to the service. No
 * wall-clock limit applies to the process - an edit session lives as long
 * as the user is editing - and every reply is awaited with a deadline
 * (plat_edit_recv), so a hung LibreOffice cannot block a request for ever.
 * It has a memory limit of its own (EditWorkerMemoryMB); the converter's
 * limit on processor time does not hold for it. The handle is opaque and
 * platform-defined.
 */
typedef struct edit_worker edit_worker;
/* start the worker in edit mode on the already-fetched document in, with a
 * prepared profile directory, with the LibreOffice in lodir (its program
 * directory: c->lo_program_dir, or for a workbook c->lo_book_dir where that
 * is set); NULL on failure (err set). The caller holds the only pipe to
 * it. in NULL starts a warm worker: LibreOffice is started now and the
 * document is named later, with the first frame (wframe.h, WF_OPEN); it
 * must then be a file of the job directory, the profile's parent, which
 * the sandbox opens to the worker - also for what is put there later. */
edit_worker *plat_edit_start(const config *c, const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                             const struct dsc$descriptor *in, struct dsc$descriptor *err);
/* send one frame (a type byte and its payload - a 64-bit descriptor, as a
 * buf holds it: &b.d); 1 on success */
int plat_edit_send(edit_worker *w, unsigned char type, const struct dsc64$descriptor *payload,
                   struct dsc$descriptor *err);
/* receive one frame: the type byte into *type, the payload appended to
 * body (emptied first). 1 on success, 0 on worker exit, error, or when the
 * whole frame has not arrived within timeout_ms (err says which). max caps
 * the payload so a runaway worker cannot exhaust memory. */
int plat_edit_recv(edit_worker *w, unsigned char *type, buf *body, size_t max, unsigned timeout_ms,
                   struct dsc$descriptor *err);
/* 0 once the worker process has exited (it crashed or was killed), else 1;
 * never blocks. The handle stays valid - plat_edit_stop still frees it. */
int plat_edit_alive(edit_worker *w);
/* kill the worker, wait (bounded) until it has exited, and free the handle.
 * No polite WF_QUIT first: the worker holds nothing that needs an orderly
 * LibreOffice shutdown (the caller removes its job directory), and writing
 * to the pipe of a hung worker could block. Waiting for the exit matters on
 * Windows, where a dying process may still hold files in the job directory. */
void plat_edit_stop(edit_worker *w);

#endif
