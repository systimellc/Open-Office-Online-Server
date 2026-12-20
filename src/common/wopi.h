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
 * wopi.h - calls to the WOPI host: CheckFileInfo and GetFile
 */
#ifndef WOPI_WOPI_H
#define WOPI_WOPI_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "url.h"
#include "config.h"
#include "buf.h"

/* the CheckFileInfo members the server uses; strings are class D */
typedef struct cfi {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor base_file_name;
    struct dsc$descriptor version;
    struct dsc$descriptor owner_id;
    struct dsc$descriptor user_id;
    struct dsc$descriptor user_friendly_name;
    struct dsc$descriptor brand;     /* BreadcrumbBrandName                */
    struct dsc$descriptor close_url;
    /* HostEditUrl: the host's page that opens the document for editing -
     * where "Edit in browser" in the bar of a view leads to (app.c) */
    struct dsc$descriptor host_edit_url;
    int64_t size;
    int     have_size;
    int     disable_print;
    int     disable_export;
    /* RestrictedWebViewOnly (no download, no other application) or
     * ProtectInClient (no copying, no printing): what the browser's PDF
     * viewer cannot be kept from                                         */
    int     restricted;
    int     web_editing_disabled;  /* WebEditingDisabled: view, do not edit -
                                      whatever the user's rights are      */
    /* write capability, from CheckFileInfo - all default to 0 (read only),
     * so a host that says nothing is treated as view-only */
    int     user_can_write;        /* UserCanWrite                         */
    int     read_only;             /* ReadOnly (wins over UserCanWrite)    */
    int     supports_update;       /* SupportsUpdate (host accepts PutFile)*/
    int     supports_locks;        /* SupportsLocks (Lock/Unlock/...)      */
    int     supports_get_lock;     /* SupportsGetLock (GetLock)            */
    int     supports_cobalt;       /* SupportsCobalt: ExecuteCellStorage-
                                      (Relative)Request, MS-FSSHTTP - how
                                      OneNote Online reads and saves a
                                      section (wopi_cobalt)                */
    int     dup;                   /* a member we read appeared twice      */
} cfi;
#define cfi_BID BLK$K_CFI

void cfi_init(cfi *f);
void cfi_free(cfi *f);

/*
 * What ties a call to the logs on both sides, and what the host said when
 * it failed. Every wopi_ function takes one (or NULL).
 *
 * corr is sent as X-WOPI-CorrelationId, which hosts write into their own
 * log. A caller that reports to a user puts the reference of its request
 * there: the host's log entry, this server's log line and the error page
 * the user sees then carry one and the same value, and "it does not work"
 * becomes a search for it. Left empty, the call creates one (a random
 * UUID) and stores it here, so that the caller can still log it.
 *
 * host_error, host_machine and lock_reason receive the X-WOPI-ServerError,
 * X-WOPI-MachineName and X-WOPI-LockFailureReason headers of the response,
 * emptied when absent: the host's own words for a failure, which of its
 * servers answered, and why a lock was refused. They are text from the
 * other side - for the log (wopi_trace_append), never for a page.
 *
 * signed_note is this server's side of one particular failure, and empty
 * after every other call: a host whose host_error speaks of a signature
 * could not verify the proof of the request. The note says what usually
 * is behind that and what was signed - the URL up to "access_token=" as
 * the proof has it, in upper case, the length of the token and the time
 * stamp; never the token itself.
 */
typedef struct wopi_trace {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor corr;          /* all eight: class D             */
    struct dsc$descriptor host_error;
    struct dsc$descriptor host_machine;
    struct dsc$descriptor lock_reason;
    struct dsc$descriptor signed_note;
    /* SharePoint's own correlation id of the request (its SPRequestGuid
     * header): what its log - ULS, Get-SPLogEvent - files the request's
     * entries under. SharePoint's X-WOPI-ServerError is a few words
     * ("Unauthorized Access to SharePoint objects from WOPI context", seen
     * with 0.30.560); the reason behind them is in those entries, and with
     * this id they are found at once instead of by their time. */
    struct dsc$descriptor host_corr;
    /* the Content-Type and Content-Encoding of the host's answer: for a log
     * line about an answer the server could not read (wopi_answer_append) -
     * what form the host chose is then named without the answer itself */
    struct dsc$descriptor answer_type;
    struct dsc$descriptor answer_coding;
} wopi_trace;
#define wopi_trace_BID BLK$K_WOPI_TRACE
void wopi_trace_init(wopi_trace *t);
void wopi_trace_free(wopi_trace *t);
/* appends "; host says: ...; answered by ...; lock refused because ...;
 * SharePoint correlation ..." -
 * whatever of it the host supplied - to a log line, and the signed_note
 * behind the host's words it belongs to. Each part from the host is cut
 * to 512 bytes; plat_log() makes the whole line safe to write. */
void wopi_trace_append(struct dsc$descriptor *line, const wopi_trace *t);
/* appends "; the answer's Content-Type: ...; its Content-Encoding: ..." -
 * whichever the host sent, each cut to 128 bytes - to a log line about an
 * answer that could not be read */
void wopi_answer_append(struct dsc$descriptor *line, const wopi_trace *t);
/* a new correlation id: a random (version 4) UUID in the lower-case
 * 8-4-4-4-12 form that Office itself sends and hosts expect. 0 without
 * randomness - a call then goes out without the header. */
int wopi_corr_new(struct dsc$descriptor *out);

/* whether tok has the shape of a Bearer token (RFC 6750 b64token: letters,
 * digits, - . _ ~ + /, then any "="): 1, or 0 with the place of the first
 * byte that does not fit in *at (its length when nothing stands before the
 * "="). Every token from outside is checked with
 * it where it comes in; the calls below hold it again (a program error). */
int wopi_token_ok(const struct dsc$descriptor *tok, size_t *at);

/* GET <WOPISrc>?access_token=...; status is the HTTP status (0: none).
 * Returns 1 only for a 200 with a valid CheckFileInfo object. */
int wopi_check_file_info(const config *c, const url_t *src, const struct dsc$descriptor *token,
                         unsigned int zone, cfi *f, wopi_trace *t, int *status, struct dsc$descriptor *err);

/* GET <WOPISrc>/contents?access_token=... into file, at most max bytes */
/* The folder operations OneNote needs (MS-WOPI 3.3.5.2, 3.3.5.4): on
 * SharePoint a notebook is a folder, and its sections are the .one files in
 * it. src is the folder's address (on SharePoint .../wopi.ashx/folders/<id>).
 *
 * wopi_check_folder_info: CheckFolderInfo; the folder's name (FolderName)
 * into name. 1, or 0 with *status and err as for CheckFileInfo.
 *
 * wopi_children: EnumerateChildren (GET src/children); cb is called for
 * each child with its Name and its Url - the child's own WOPI address with
 * an access token for it, as the host wrote it (the caller checks it before
 * using it: it comes from the host, but it names where the next request
 * goes). Return 0 from cb to stop. relative, when not NULL and not empty,
 * names a folder below src by its path from src ("Group/Subgroup", UTF-8):
 * the list is then that folder's, asked for with X-WOPI-RelativeTarget, the
 * path written in UTF-7 as MS-WOPI says - how OneNote Online lists a
 * notebook's section groups where the host does not list them as folders.
 * 1 if the list was read (and perhaps stopped), 0 with *status and err
 * otherwise. */
int wopi_check_folder_info(const config *c, const url_t *src, const struct dsc$descriptor *token,
                           unsigned int zone, struct dsc$descriptor *name, wopi_trace *t, int *status,
                           struct dsc$descriptor *err);
typedef int (*wopi_child_cb)(void *ctx, const struct dsc$descriptor *name, const struct dsc$descriptor *url);
int wopi_children(const config *c, const url_t *src, const struct dsc$descriptor *token,
                  const struct dsc$descriptor *relative, unsigned int zone, wopi_child_cb cb, void *ctx,
                  wopi_trace *t, int *status, struct dsc$descriptor *err);

int wopi_get_file(const config *c, const url_t *src, const struct dsc$descriptor *token, uint64_t max,
                  const struct dsc$descriptor *file, unsigned int zone, wopi_trace *t, int *status,
                  struct dsc$descriptor *err);

/*
 * The write path (editing). Each call is a proof-signed POST to WOPISrc
 * (PutFile: WOPISrc/contents) with an X-WOPI-Override header, per MS-WOPI.
 *
 * Return value: 1 if the host answered (then *status holds the HTTP status
 * and the caller decides), 0 only on a transport/policy failure (err set).
 * The caller reads *status: 200 is success; 409 is a lock conflict, and
 * then cur holds the host's current lock (from the X-WOPI-Lock response
 * header) so the caller can compare or take it over. cur is emptied when
 * the header is absent. lock strings are the server's own ASCII lock ids.
 *
 * These do not themselves check CheckFileInfo's write flags; the caller
 * (the edit session) does that first. They never send the access token to
 * the browser and wipe the signed URL from memory, as the GET calls do.
 */
int wopi_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
              const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
              struct dsc$descriptor *cur, struct dsc$descriptor *err);
int wopi_refresh_lock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                      const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                      struct dsc$descriptor *cur, struct dsc$descriptor *err);
int wopi_unlock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                const struct dsc$descriptor *lock, unsigned int zone, wopi_trace *t, int *status,
                struct dsc$descriptor *cur, struct dsc$descriptor *err);
/* replaces oldlock with newlock atomically (X-WOPI-Lock + X-WOPI-OldLock) */
int wopi_unlock_and_relock(const config *c, const url_t *src, const struct dsc$descriptor *token,
                           const struct dsc$descriptor *newlock, const struct dsc$descriptor *oldlock,
                           unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                           struct dsc$descriptor *err);
/* cur receives the host's current lock (empty when the file is unlocked) */
int wopi_get_lock(const config *c, const url_t *src, const struct dsc$descriptor *token, unsigned int zone,
                  wopi_trace *t, int *status, struct dsc$descriptor *cur, struct dsc$descriptor *err);
/* PutFile: the body is streamed from file (len bytes), under lock */
int wopi_put_file(const config *c, const url_t *src, const struct dsc$descriptor *token,
                  const struct dsc$descriptor *lock, const struct dsc$descriptor *file, uint64_t len,
                  unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *cur,
                  struct dsc$descriptor *err);

/*
 * Cobalt (MS-FSSHTTP through WOPI): ExecuteCellStorageRequest - and with a
 * relative target ExecuteCellStorageRelativeRequest - a POST to the file
 * (or folder) with X-WOPI-Override: COBALT whose body is MS-FSSHTTP's XML
 * Body element around a binary request of MS-FSSHTTPB. wopi_cobalt_query
 * gives the binary request that reads a whole section; wopi_cobalt_body
 * wraps a binary request in the XML; wopi_cobalt sends it (written to
 * req_file first) and writes the answer, at most max bytes and unread, to
 * out. Returns as the write calls above do: 1 if the host answered
 * (*status), 0 on a transport failure. Only for a file whose CheckFileInfo
 * says SupportsCobalt.
 */
void wopi_cobalt_query(struct dsc64$descriptor *out);
int wopi_cobalt_body(buf *out, const url_t *src, const struct dsc64$descriptor *payload,
                     const struct dsc$descriptor *corr);
int wopi_cobalt(const config *c, const url_t *src, const struct dsc$descriptor *token,
                const struct dsc64$descriptor *payload, const struct dsc$descriptor *relative,
                const struct dsc$descriptor *req_file, uint64_t max, const struct dsc$descriptor *out,
                unsigned int zone, wopi_trace *t, int *status, struct dsc$descriptor *err);

#endif
