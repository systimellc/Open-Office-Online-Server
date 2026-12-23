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
 * config.h - server configuration
 *
 * The platform layer fills the raw values (registry on Windows,
 * environment in the Linux test build); config_finish() checks them and
 * derives the rest. Nothing is read from requests: in particular the
 * URLs in the discovery document come from ExternalUrl/InternalUrl, never
 * from a Host header, which a client controls.
 *
 * All strings are class D descriptors owned by the config.
 */
#ifndef WOPI_CONFIG_H
#define WOPI_CONFIG_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "url.h"

#define MAX_ALLOWED_HOSTS 64

typedef struct config {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    /* ---- raw values ---------------------------------------------------- */
    struct dsc$descriptor external_url;  /* base URL clients use, e.g.
                                            https://oos.contoso.com          */
    struct dsc$descriptor internal_url;  /* optional, internal-https zone    */
    struct dsc$descriptor allowed_hosts; /* "contoso.com;sp.fabrikam.net"    */
    struct dsc$descriptor viewer_hosts;  /* Online Viewers: where documents
                                            opened by their address may come
                                            from; empty = off                */
    int      viewer_http;         /* Online Viewers may fetch over plain http */
    unsigned port;                /* HTTPS port of the listener (443)        */
    int      allow_http;          /* test only: WOPI hosts over plain HTTP   */
    int      allow_loopback;      /* test only: hosts resolving to 127/8, ::1 */
    unsigned max_file_mb;         /* largest document accepted               */
    unsigned conv_timeout_s;      /* LibreOffice conversion limit            */
    unsigned logging_level;       /* developer debug switch (1..5): how much
                                     is written to the log. 1 = errors only,
                                     2 += warnings, 3 += info (the default,
                                     and what an absent registry value gives),
                                     4 += debug, 5 += trace. Registry value
                                     "LoggingLevel"; not written at install.  */
    unsigned log_keep_days;       /* how many days of rotated log files are
                                     kept before the daily cleanup deletes
                                     them; 0 = keep forever. Registry value
                                     "LogRetentionDays", default 30, written
                                     at install (a real setup option, unlike
                                     LoggingLevel).                           */
    unsigned threads;             /* request threads                         */
    unsigned max_sessions;
    unsigned session_idle_min;
    unsigned worker_mem_mb;       /* job memory limit of a conversion        */
    unsigned edit_mem_mb;         /* ... and of an edit worker, which lives
                                     for a whole editing session and holds
                                     the document, its undo history and
                                     LibreOffice's caches all that time    */
    int      sandbox_lowil;       /* worker at low integrity (Windows)       */
    int      sandbox_mitigations; /* process mitigation policies (Windows)   */
    int      sandbox_trial;       /* with sandbox_mitigations: also the two
                                     policies not yet in use - dynamic code
                                     prohibited, strict handle checks. Set
                                     by the self-test alone (selftest_trial),
                                     which tries whether LibreOffice runs
                                     under them; never from the registry, so
                                     no installation runs its documents so
                                     before that has been seen (security
                                     review 2026-12-20, finding 3)           */
    int      sandbox_sids;        /* worker token with restricting SIDs: it
                                     reaches its own job directory and what
                                     every user may read, nothing else of
                                     the service's (Windows)                 */
    int      editing;             /* offer in-browser editing (edit action)  */
    int      broadcast;           /* offer SfB present/attend broadcast      */
    int      onenote;             /* advertise the OneNote app in discovery
                                     (progid OneNote.Notebook, .one/.onetoc2,
                                     requires cobalt,containers): makes a host
                                     build the notebook WOPI link instead of
                                     downloading the .onetoc2. Off by default:
                                     only turn it on once the server answers
                                     the OneNote folder/cobalt surface, or to
                                     capture what a host sends. Registry value
                                     "EnableOneNote", set by "wopisvc install
                                     --onenote=1" (the wizard's checkbox, the
                                     packages' property ONENOTE).            */
    int      onenote_edit;        /* the OneNote view's edit action edits:
                                     the text of paragraphs and titles,
                                     saved into the section (PutFile under a
                                     lock of its own) - a test of the
                                     section writer (src/one) on a host.
                                     Needs EnableOneNote and EnableEditing
                                     as well. Off by default: a save
                                     changes the notebook. Registry value
                                     "EnableOneNoteEditing", set by
                                     "wopisvc install --onenote-editing=1". */
    int      one_webfonts;        /* the pages of a OneNote view are given
                                     the server's fonts (app.c, "web
                                     fonts"): copies the server writes at
                                     its start into "webfonts" below the
                                     data directory, declared in a
                                     stylesheet of the view. Only with
                                     EnableOneNote. On by default: without
                                     it a page shows a font the reader's
                                     machine lacks in another one. Only
                                     fonts whose makers allow embedding
                                     are given, whatever this says.
                                     Registry value "OneNoteWebFonts".     */
    unsigned reading_docs;        /* the reading view (app.c): how many texts
                                     may be open in it at once, each with a
                                     LibreOffice of its own for as long as
                                     somebody reads it; 0: a view of a text
                                     is a PDF, as for the other formats    */
    unsigned warm_min;            /* warm workers (app.c, "warm workers"):
                                     LibreOffices started before a document
                                     needs them - at least this many of each
                                     LibreOffice in use (WarmWorkers) ...   */
    unsigned warm_pct;            /* ... and this share, in percent, of the
                                     documents open with it
                                     (WarmWorkersPercent). Both 0: none.   */
    unsigned edit_timeout_s;      /* max wait for an interactive edit-worker
                                     reply; a load may take 3x, a save 300 s */
    unsigned autosave_s;          /* a changed document is saved to its host
                                     this long after its first unsaved
                                     change: 60. No registry value either */
    unsigned lock_refresh_s;      /* how often the host lock of an open
                                     document is renewed: 600, a third of
                                     the half hour a WOPI lock lasts. No
                                     registry value - the test suite sets
                                     seconds                               */
    struct dsc$descriptor lo_program_dir;  /* ...\LibreOffice\program        */
    struct dsc$descriptor lo_book_dir;     /* the LibreOffice that edits
                                              workbooks, where it is not the
                                              one above; empty: that one.
                                              LibreOffice 25.8 and later on
                                              Windows draw no workbook in
                                              the editor (README, "Workbooks
                                              on Windows")                  */
    struct dsc$descriptor data_dir;        /* jobs\ and logs\ live here      */
    struct dsc$descriptor log_dir;         /* where the log files are kept;
                                              empty = <data_dir>\logs. A site
                                              points this off the system drive
                                              (C: is usually the wrong place
                                              for growing logs). Registry
                                              value "LogDirectory"; the install
                                              creates it compressed where the
                                              volume (NTFS) allows it.        */
    struct dsc$descriptor worker_path;     /* full path of lokworker(.exe)   */
    struct dsc$descriptor fonts_dir;       /* font files for every worker    */
    struct dsc$descriptor font_aliases;    /* "From=To; ...": other fonts    */

    /* ---- derived by config_finish() ----------------------------------- */
    url_t    ext;
    url_t    intl;                /* = ext when internal_url is empty        */
    int      nallowed;
    struct dsc$descriptor allowed[MAX_ALLOWED_HOSTS];  /* lower case, no
                                                          wildcards          */
    int      allowed_ip[MAX_ALLOWED_HOSTS];/* entry is an IP literal         */
    struct dsc$descriptor frame_ancestors; /* CSP sources from allowed       */
    int      nviewer;             /* 0: Online Viewers are off               */
    struct dsc$descriptor viewer[MAX_ALLOWED_HOSTS];
    int      viewer_ip[MAX_ALLOWED_HOSTS];
    struct dsc$descriptor viewer_ancestors; /* frame_ancestors + the viewer
                                               hosts                         */
} config;
#define config_BID BLK$K_CONFIG

void config_init(config *c);      /* defaults, empty strings                 */
void config_free(config *c);
/* 1 if usable; otherwise err names the first problem                     */
int  config_finish(config *c, struct dsc$descriptor *err);

/* ---- policy -------------------------------------------------------------- */
/* Is this URL acceptable as WOPISrc / CloseUrl? Scheme https (or http when
 * allow_http), host equal to an allowed entry or a subdomain of one, the
 * way Office Online Server's allow list (New-OfficeWebAppsHost) works. */
int  policy_host_allowed(const config *c, const url_t *u);
/*
 * Has the path of a WOPISrc the shape MS-WOPI gives the address of a
 * file: a segment that begins with "wopi", then "files", then the id,
 * with or without more behind it?
 *     SharePoint           /_vti_bin/wopi.ashx/files/<id>
 *     Exchange             /owa/<mailbox>/wopi/files/@/owaatt
 *     Skype for Business   /DataCollabWeb/wopi/files/<id>
 *
 * WOPISrc comes from the browser, and the server answers it with a
 * request of its own to that address. The allow-list says which hosts may
 * be asked; this says what for - without it, anybody could make the
 * server request any path on an allowed host. For the same reason no
 * segment may be "." or ".." and no slash or backslash may be hidden in a
 * percent-escape: the path the host resolves must be the one checked here.
 */
int  policy_wopisrc_path(const struct dsc$descriptor *path);
/* The same check for both kinds of WOPI resource: WOPISRC_FILE for
 * ".../wopi*" "files" <id>, WOPISRC_FOLDER for ".../wopi*" "folders" <id> -
 * a OneNote notebook on SharePoint, the only thing a folder is asked for
 * (app.c, the OneNote view) - and 0 for anything else, with the same rules
 * on dots and hidden slashes. */
enum { WOPISRC_FILE = 1, WOPISRC_FOLDER = 2 };
int  policy_wopisrc_kind(const struct dsc$descriptor *path);

/* Online Viewers: may a document opened by its address come from this host
 * (the host of a URL, the server of a UNC path; lower case)? The same
 * matching as for AllowedHosts, against OnlineViewerHosts. Always 0 when
 * that list is empty - the viewers are off. */
int  policy_viewer_host(const config *c, const struct dsc$descriptor *host, int host_is_ip);

/*
 * May setup take this path as LogDirectory?
 *
 * Setup makes that folder the server's own: it replaces the folder's access
 * control list (SYSTEM, Administrators, the service account), and
 * everything below inherits the new list. Pointed at the root of a drive or
 * of a share, that would take the whole volume away from everybody else in
 * one call. So a LogDirectory has to be a folder BELOW a root, fully
 * qualified:
 *     X:\name[\...]                a drive, a separator, at least one name
 *     \\server\share\name[\...]    a share, then at least one name
 * Refused: a root ("D:\", "\\srv\logs"); a relative path ("logs", "D:logs"),
 * which would be resolved against the service's working directory, nobody's
 * choice; a path with a "." or ".." name or a name of only periods and
 * blanks, which Windows resolves to another directory than the one written
 * ("D:\x\.." is the root); a device or extended-length path ("\\.\...",
 * "\\?\..."), whose root sits one name further in. '\' and '/' both
 * separate; doubled and trailing separators do not count.
 *
 * A check of the path as it is written, not of the file system: a junction
 * that leads to a root is not seen. And it does not make a shared folder
 * safe to name - README says that the folder has to be one for the logs
 * alone.
 */
int  policy_log_dir(const struct dsc$descriptor *dir);

/* The settings of the entropy daemon (base/entropyd: entropyd.exe, the
 * random number source the package installs as a service beside the
 * server), as the installation takes them and writes them into the
 * registry, where the daemon reads them at every start (src/win/setup.c,
 * entd_settings). The daemon checks what it reads itself - printable
 * ASCII, and within its room; these are checked before they get there,
 * and are narrower: a name the daemon would take and no resolver or pipe
 * would is refused at the installation, with the option's name, and not
 * at the service's start.
 *
 * policy_entd_host: 1 for a host's name or address the daemon may be given
 * as an NTP server. policy_entd_hosts: 1 for its list of them, one to four,
 * separated by semicolons. policy_entd_pipe: 1 for a name of its pipe (what
 * follows \\.\pipe\). The limits of its two numbers - the credit of a
 * jitter sample in quarter bits, the requests between two reseeds -
 * below. (Until 1.0.1830 there was policy_entd_args too: the settings were
 * the service's command line, and that put it together.) */
#define POLICY_ENTD_CREDIT_MIN 1u
#define POLICY_ENTD_CREDIT_MAX 30u       /* the daemon's start check cannot confirm more */
#define POLICY_ENTD_EVERY_MAX  65536u
#define POLICY_ENTD_NTP_MAX    4u        /* NTP servers at most (entropyd.c, NTPMAX) */
int  policy_entd_host(const struct dsc$descriptor *host);
int  policy_entd_hosts(const struct dsc$descriptor *list);
int  policy_entd_pipe(const struct dsc$descriptor *name);

/* May the server connect to this address? family 4: addr holds 4 bytes,
 * family 6: 16 bytes (fewer is a program error). Refused: unspecified, loopback (unless
 * allow_loopback), link-local (169.254/16 with cloud metadata services,
 * fe80::/10), multicast, broadcast, 0/8. An IPv6 address that carries an
 * IPv4 address (IPv4-mapped, NAT64, 6to4) is judged by the IPv4 address
 * inside. Private ranges are allowed: WOPI hosts are usually internal
 * servers. */
int  policy_ip_allowed(const config *c, int family, const struct dsc64$descriptor *addr);

/* APP_ONENOTE is no entry of the extension table below: OneNote is not one
 * of the file apps discovery lists per extension (discovery.c, onenote_app) */
enum { APP_NONE, APP_WORD, APP_EXCEL, APP_POWERPOINT, APP_PDF, APP_ONENOTE };
/* application for a file name's extension; ext (class D) gets the
 * extension in lower case without the dot */
int  policy_app_for(const struct dsc$descriptor *filename, struct dsc$descriptor *ext);

typedef struct ext_entry {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor ext;    /* class S constant, lower case          */
    int                   app;
} ext_entry;
#define ext_entry_BID BLK$K_EXT_ENTRY
/* the table of extensions: policy_nexts entries, each by its place */
const ext_entry *policy_ext(unsigned i);
extern const unsigned  policy_nexts;

#endif
