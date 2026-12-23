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
 * winutil.h - helpers shared by the Windows files
 *
 * Windows APIs take NUL-terminated UTF-16. Such strings are kept in
 * descriptors as well:
 *
 *   built at run time  class D, allocated by STR$ (STR$GET1_DX, or the
 *                      STR$CONCAT of pieces), so vmsrt's guard checks on
 *                      STR$ memory cover them; released with STR$FREE1_DX
 *   constants          DESCRIPTOR_W(name, L"text") - class S over a wide
 *                      literal
 *
 * In both, dsc$w_length counts the bytes of the text and of its
 * terminating NUL (two bytes), so W(&d) can be passed to any LPCWSTR
 * parameter as it is. Because the NUL is part of the string, a UTF-16
 * descriptor is an API argument, not a STR$APPEND operand: wide strings
 * are joined from views without the NUL (w_text) plus w_nul at the end.
 * Text that is processed - paths, URLs, messages - stays UTF-8 and is
 * converted right before the call (dsc_to_w).
 */
#ifndef WOPI_WINUTIL_H
#define WOPI_WINUTIL_H

#include "plat.h"

/* the wide counterpart of $DESCRIPTOR (vmsrt has none): the length is
 * sizeof the literal, i.e. including its terminating NUL */
#define DESCRIPTOR_W(name, lit) \
    struct dsc$descriptor name = { sizeof(lit), DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (lit) }

/* The UTF-16 text of a wide descriptor, for an LPCWSTR parameter - that
 * is, for an API that is given no length and reads up to the NUL. So the
 * NUL is checked, not assumed: dsc_z16 (dsc.h) hands the pointer out only
 * if the descriptor's last character is the terminator, and an empty
 * string otherwise - the API then fails on an empty name instead of
 * reading past the string. Every wide string here is made to end that way
 * (dsc_to_w, DESCRIPTOR_W, a join ending in w_nul, a zero-filled buffer of
 * dsc_get_w that an API wrote a shorter text into); the check is there
 * for the day one is not.
 *
 * NOT for reading a buffer by a count or an index - an empty replacement
 * string has neither. That is WBUF with a count that was checked against
 * WCHARS, or dsc_from_wd, which takes the descriptor itself.            */
#define W(d)     ((const wchar_t *) dsc_z16(d))
/* the same as a non-const pointer: for buffers an API fills (dsc_get_w)
 * or may change (CreateProcess* writes into its command line), and for
 * parameters and structure fields Windows declares non-const although it
 * only reads them (SetNamedSecurityInfoW; the LPWSTR members of
 * SERVICE_TABLE_ENTRYW, SERVICE_DESCRIPTIONW,
 * SERVICE_REQUIRED_PRIVILEGES_INFOW and the HTTP_SERVICE_CONFIG_*
 * structures). A constant passed this
 * way is never written - exactly as with the cast (LPWSTR) L"..." it
 * replaces.                                                             */
#define WBUF(d)  ((wchar_t *) (d)->dsc$a_pointer)
/* capacity in characters, the NUL included                              */
#define WCHARS(d) ((DWORD) ((d)->dsc$w_length / sizeof(wchar_t)))

/* the sandbox building blocks (sandbox.c), shared with the edit worker so
 * both run in the identical job object and restricted low-integrity token */
/* for_edit: the job of an edit worker - the same but for the limit on
 * processor time, which only a conversion has, and with the edit
 * worker's own limit on memory (sandbox.c) */
HANDLE make_job(const config *c, int for_edit);

/* A worker's security context: its token and, with SandboxRestrictedSids,
 * the SID this one worker has and the DACL that names it. Filled by
 * sandbox_open(); the pointers inside (sa -> sd -> acl) point into the
 * structure itself, so it is used where it was filled and not copied. */
#define SANDBOX_SID_WORDS ((SECURITY_MAX_SID_SIZE + 3) / 4)
#define SANDBOX_ACL_WORDS 64        /* four ACEs with the longest SIDs: 248 bytes */
typedef struct sandbox {
    HANDLE              tok;        /* primary token for CreateProcessAsUser      */
    int                 own_sid;    /* the fields below are in use                */
    DWORD               job_sid[SANDBOX_SID_WORDS];
    DWORD               account[SANDBOX_SID_WORDS];   /* the service account     */
    DWORD               acl[SANDBOX_ACL_WORDS];
    SECURITY_DESCRIPTOR sd;
    SECURITY_ATTRIBUTES sa;
} sandbox;
/* jobdir_w: the worker's job directory as UTF-16; 0 + err on failure     */
int      sandbox_open(const config *c, const struct dsc$descriptor *jobdir_w, sandbox *sb,
                      struct dsc$descriptor *err);
/* lpProcessAttributes and lpThreadAttributes of CreateProcessAsUser      */
LPSECURITY_ATTRIBUTES sandbox_attrs(sandbox *sb);
/* between CreateProcessAsUser(CREATE_SUSPENDED) and ResumeThread         */
void     sandbox_started(sandbox *sb, HANDLE process);
void     sandbox_close(sandbox *sb);
/* the service's own process object, once at start; 0 + err on failure    */
int      sandbox_protect_self(struct dsc$descriptor *err);
/* once at start, when workers run with restricting SIDs or at low
 * integrity: the window station and desktop they are started on let them
 * in. Logs what it could not do (a warning) or what it prepared.         */
void     sandbox_prepare_desktop(const config *c);

/* names used in several files                                           */
extern const struct dsc$descriptor w_svc_name;      /* L"OpenOfficeOnlineServer"     */
extern const struct dsc$descriptor w_svc_account;   /* NT SERVICE\...    */
extern const struct dsc$descriptor w_reg_key;       /* SOFTWARE\...      */
extern const struct dsc$descriptor w_nul;           /* one wide NUL      */

/* registry values under HKLM\SOFTWARE\Systime\Open Office Online Server, defined once
 * (wincfg.c) so that setup writes what the service reads               */
extern const struct dsc$descriptor rv_external_url, rv_internal_url, rv_allowed_hosts,
    rv_viewer_hosts, rv_viewer_http, rv_port, rv_max_file_mb, rv_conv_timeout, rv_threads,
    rv_max_sessions, rv_idle_min, rv_worker_mem, rv_lowil, rv_mitigations, rv_sids, rv_allow_http,
    rv_allow_loopback, rv_lo_dir, rv_data_dir, rv_cert_thumbprint, rv_cert_host, rv_cert_host_int,
    rv_proof_current, rv_start_urls, rv_editing, rv_edit_timeout, rv_fonts_dir, rv_font_aliases,
    rv_cluster_dir, rv_broadcast, rv_cert_self, rv_edit_mem, rv_reading, rv_lo_book_dir,
    rv_log_keep_days, rv_log_dir, rv_onenote, rv_onenote_edit, rv_warm, rv_warm_pct, rv_one_webfonts,
    rv_entd_credit, rv_entd_rdseed, rv_entd_every, rv_entd_ntp, rv_entd_pipe, rv_entd_logreq, rv_entd_service;

/* removes the '\' or '/' at the end of a directory, all of them (class D,
 * in place): paths are put together with a separator of their own
 * (wincfg.c; setup.c for the log directory it stores) */
void strip_slash(struct dsc$descriptor *d);

/* a REG_SZ value as UTF-8 (class D); 0 if absent or unreadable          */
int reg_get_str(HKEY k, const struct dsc$descriptor *name, struct dsc$descriptor *out);

/* UTF-8 -> NUL-terminated UTF-16 in a class D string. Invalid UTF-8 is
 * refused (SS$_BADPARAM) instead of becoming U+FFFD, so no two different
 * byte strings name the same file. STR$ status otherwise. */
unsigned int dsc_to_w(struct dsc$descriptor *w, const struct dsc$descriptor *utf8);
/* UTF-16 (len characters; -1: up to the NUL) -> UTF-8 class D string    */
unsigned int dsc_from_w(struct dsc$descriptor *out, const wchar_t *w, int len);
/* The same from a wide DESCRIPTOR - a buffer an API filled, or a wide
 * string of ours: nchars characters of it, or with -1 up to its first NUL.
 * Either way never more than the descriptor holds, which is the point of
 * passing the descriptor instead of W(&d) and a count: the bound is the
 * string's own and cannot be mistyped at the call. dsc_from_w stays for
 * text that is not ours to describe - a string Windows allocated or keeps
 * in a structure of its own (argv, WIN32_FIND_DATAW.cFileName, a string
 * SID) - which Windows terminates.                                      */
unsigned int dsc_from_wd(struct dsc$descriptor *out, const struct dsc$descriptor *w, int nchars);
/* a class D buffer of n wide characters, all 0, for API output; the API
 * is given WCHARS(&buf) as its size, so it cannot write past the end    */
unsigned int dsc_get_w(struct dsc$descriptor *w, size_t n);
/* class S view of the text of a wide descriptor, without the NUL        */
void         w_text(struct dsc$descriptor *v, const struct dsc$descriptor *w);
/* out = what + " (Windows error <n>)"                                   */
void         win_error(struct dsc$descriptor *out, const struct dsc$descriptor *what, DWORD err);

/* opens a file for reading only if it is a plain file: no reparse point
 * (symbolic link, junction) and no second hard link. Files the sandboxed
 * worker wrote are opened this way, so it cannot point the service at a
 * file it may not read itself. INVALID_HANDLE_VALUE otherwise. */
HANDLE   open_plain_file(const struct dsc$descriptor *path);

/* the Event Log (warnings and errors, start and stop)                    */
void     win_event(int level, const struct dsc$descriptor *msg);
/* the live log wopiserver.log, in log_dir if set else <data_dir>\logs; set
 * once the configuration is known. It rotates daily to a dated archive.      */
void     win_log_open(const struct dsc$descriptor *data_dir, const struct dsc$descriptor *log_dir);
void     win_log_close(void);
/* delete rotated logs older than LogRetentionDays (0 = keep forever); run at
 * start and after each daily rotation                                        */
void     win_log_cleanup(void);

/* registry configuration -> config (raw values); 0 + err on failure      */
int      win_load_config(config *c, struct dsc$descriptor *err);

/* ---- stopping (service.c) ---------------------------------------------- */
/* The event behind plat_stopping() (plat.h): signalled from the moment the
 * service is told to stop, and never reset. Everything a request thread
 * can wait for long looks at it - a running conversion, a reply of an edit
 * worker, a download - and gives up, so the request threads come back and
 * the service can stop in order, without freeing what a request still
 * uses (httpsys_stop). For a wait on several objects; NULL in the setup
 * commands, which have nothing to stop. */
HANDLE   win_stop_event(void);

/* ---- HTTP.sys listener (httpsys.c) ------------------------------------ */
int      httpsys_start(const config *c, struct dsc$descriptor *err);
/* Ends the listener and waits for the request threads. tick (may be NULL)
 * is called every few seconds while it waits - the service reports
 * progress to the Service Control Manager there. Returns 0 if threads are
 * still running after limit_ms: the caller must then not free what
 * requests use. */
int      httpsys_stop(void (*tick)(void), unsigned limit_ms);

/* ---- WinHTTP client (httpclient.c) ------------------------------------ */
int      httpclient_start(struct dsc$descriptor *err);
void     httpclient_stop(void);
/* every address the host name (UTF-16 descriptor) resolves to passes
 * policy_ip_allowed(); also used before a file share is opened           */
int      win_resolve_ok(const config *c, const struct dsc$descriptor *host_w, struct dsc$descriptor *err);

/* ---- proof keys (proofkeys.c) ----------------------------------------- */
/* service_sid: the service SID as a UTF-16 descriptor                    */
int      proofkeys_load(struct dsc$descriptor *err);             /* service */
void     proofkeys_unload(void);
int      proofkeys_create(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err); /* install */
/* The access list of a machine key of the key storage provider (key: an
 * NCRYPT_KEY_HANDLE): SYSTEM and Administrators everything, the service
 * account may use the key, nobody else anything. For the proof keys and
 * for the key of a certificate setup makes itself. */
int      key_grant_service(ULONG_PTR key, const struct dsc$descriptor *service_sid, struct dsc$descriptor *err);
int      proofkeys_rotate(const struct dsc$descriptor *service_sid, struct dsc$descriptor *err); /* admin   */
void     proofkeys_delete(void);                                                                  /* uninstall */

/* ---- setup (setup.c), used by the MSI custom actions ------------------- */
/* args: the words of the UTF-16 command line wmain received after the
 * command, as an array descriptor of wchar_t pointers                   */
int      setup_install(const struct dsc$descriptor_a *args);
int      setup_uninstall(int purge);
int      setup_start(void);
int      setup_rotate(void);
int      setup_status(void);
int      setup_selftest(void);
/* wopisvc farm create | join | leave | show (setup.c) */
int      setup_farm(const struct dsc$descriptor_a *args);
/* this server as a node of a farm (winfarm.c): what a node keeps in the
 * registry, and the service's start and stop of its node */
int      farm_reg_load(struct dsc$descriptor *node, struct dsc$descriptor *cfg, struct dsc$descriptor *pwd);
int      farm_reg_store(const struct dsc$descriptor *sid_w, const struct dsc$descriptor *node,
                        const struct dsc$descriptor *cfg, const struct dsc$descriptor *pwd, struct dsc$descriptor *err);
void     farm_reg_clear(void);
int      farm_service_start(struct dsc$descriptor *err);
void     farm_service_stop(void);
/* The self-test, between the service (service.c) and the command that
 * asks for it (setup.c): the service control code - the range 128 to 255
 * is free for a service's own use -, the file with the result below the
 * data directory, and the line in it that says all is well. */
#define SELFTEST_CONTROL 128
#define SELFTEST_FILE    "\\logs\\selftest.txt"
#define SELFTEST_PASSED  "result: passed"
/* the lines of a report the file holds at most, each cut as a log line
 * is: four about fonts, the conversions, the network block */
#define SELFTEST_LINES   6
/* Is the block of the worker's network traffic in effect right now - the
 * firewall on for every active network profile, local rules counting, the
 * rule of this product present, enabled and for this worker program?
 * 1 yes, 0 no, -1 it cannot be told; report (class D) says which and why
 * in one line. Callable from the service: it asks, it changes nothing. */
int      setup_fw_check(const struct dsc$descriptor *worker_path, struct dsc$descriptor *report);
/* Has Windows load the fonts that are installed for all users into the
 * session of the caller - for the service, whose session has only those
 * that were installed when Windows started. report (class D): one line
 * for the log. Callable from the service, any number of times. */
void     setup_fonts_session(struct dsc$descriptor *report, buf *paths);

/* console output (UTF-8 descriptor)                                      */
void     out_dsc(const struct dsc$descriptor *s);

#endif
