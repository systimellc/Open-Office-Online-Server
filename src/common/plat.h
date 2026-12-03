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
/* cryptographically secure random bytes; 0 if the system cannot supply
 * them - callers then refuse the operation instead of using weaker ones */
int plat_random(void *p, size_t n);
/* HMAC-SHA-256 (RFC 2104) of data under key: 32 bytes into out. 0 if the
 * system's cryptography refuses - callers then do without what they
 * wanted the value for. Used to give a document's host lock an id that
 * only this server can compute (app.c, lock_id). */
int plat_hmac_sha256(const void *key, size_t klen, const void *data, size_t n, unsigned char out[32]);

enum { LOG_INFO, LOG_WARN, LOG_ERROR };
void plat_log(int level, const struct dsc$descriptor *msg);

/* 1 from the moment the service has been told to stop. Waits of the
 * platform layer end then (a conversion is given up, a download broken
 * off); the core asks where it would otherwise begin something long that
 * nobody will wait for. */
int plat_stopping(void);

/* ---- files (paths are UTF-8 descriptors) ------------------------------ */
/* A new directory with a random name under <data_dir>/jobs; path (class D)
 * receives it. The service, SYSTEM and administrators have it through the
 * data directory; it is where a sandboxed worker may write. Which worker:
 * on Windows the one that is started on it - the platform grants the
 * directory to that worker's own SID when it starts it (sandbox.c) - or,
 * with SandboxRestrictedSids off, every worker. */
int     plat_mkdir_job(const config *c, struct dsc$descriptor *path);
int     plat_mkdir(const struct dsc$descriptor *path);
int     plat_write_file(const struct dsc$descriptor *path, const void *p, size_t n);
int64_t plat_file_size(const struct dsc$descriptor *path);   /* -1: missing */
int     plat_read_head(const struct dsc$descriptor *path, unsigned char *p, size_t n);
void    plat_remove_tree(const struct dsc$descriptor *path);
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

/* ---- HTTP client (WOPI host calls; Online Viewer downloads) ------------ */
#define HTTP_MAX_XHDR 12            /* a WOPI call sends up to nine         */
#define HTTP_MAX_WANT 6             /* response headers a caller can ask for:
                                       a WOPI write call asks for five (the
                                       host's error, its server, its reason
                                       for a refused lock, the current lock,
                                       SharePoint's correlation id)         */
typedef struct http_get {
    const url_t *url;           /* already checked against the host policy */
    const struct dsc$descriptor *full;  /* the URL exactly as sent (proof) */
    int          nh;
    const struct dsc$descriptor *hname[HTTP_MAX_XHDR];
    const struct dsc$descriptor *hval[HTTP_MAX_XHDR];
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
     * lock conflict, the host's X-WOPI-ServerError): the value of
     * want_hdr[i] is copied into got_hdr[i] (class D), which is emptied if
     * the header is absent. nwant is 0 on calls that need none. The values
     * are the remote side's text: for comparing and for the log only. */
    int          nwant;
    const struct dsc$descriptor *want_hdr[HTTP_MAX_WANT];
    struct dsc$descriptor       *got_hdr[HTTP_MAX_WANT];
    /* results */
    int          status;        /* HTTP status, 0 if no response           */
    uint64_t     body_len;
    struct dsc$descriptor err;  /* class D, reason when the call failed    */
} http_get;
/* Every caller starts with this and then sets only the fields it uses. The
 * structure grows - the write path was added for editing - and a caller that
 * assigns its fields one by one leaves every later addition undefined without
 * a compiler warning: that is how fetch_url() came to pass stack garbage as
 * method, req_file and got_hdr to the HTTP client. Zeroed, a field a caller
 * does not know about means "not used". */
static inline void http_get_init(http_get *g)
{
    mem_fill(g, 0, sizeof *g);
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
/* PKCS#1 v1.5 / SHA-256 signature with the current (old = 0) or previous
 * (old = 1) proof key */
int plat_proof_sign(int old, const unsigned char *data, size_t n,
                    unsigned char *sig, size_t cap, size_t *len);
/* public key as big-endian modulus and exponent */
int plat_proof_public(int old, buf *modulus, buf *exponent);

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
 * it. */
edit_worker *plat_edit_start(const config *c, const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                             const struct dsc$descriptor *in, struct dsc$descriptor *err);
/* send one frame (a type byte and its payload); 1 on success */
int plat_edit_send(edit_worker *w, unsigned char type, const void *payload, size_t n, struct dsc$descriptor *err);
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

/* ---- cluster edit lock (server farm) ---------------------------------- */
/*
 * Acquire the cluster-wide lock for a document (its WOPISrc), so only one
 * server in a farm owns its edit worker. Returns a non-NULL handle when
 * granted, NULL when another server holds it (err set) or on error. With no
 * ClusterLockDir configured this is single node and always granted. See
 * cluster.h; a Failover Cluster or $ENQ backend can replace the file lock.
 */
typedef struct clock_hold clock_hold;
clock_hold *plat_clock_acquire(const config *c, const struct dsc$descriptor *name, struct dsc$descriptor *err);
void plat_clock_release(clock_hold *h);

#endif
