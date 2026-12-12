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
 * twrite.c - integration driver for the WOPI write protocol (Linux test
 * build only). It runs a scripted lock/PutFile lifecycle against a mock
 * WOPI host with the real wopi.c code, the real proof signing and the real
 * (posix) HTTP client, and prints a transcript of KEY=VALUE lines that
 * e2e.py checks - together with what the mock host saw (lock state, saved
 * bytes, proof validity). This is the protocol-level counterpart of the
 * end-to-end viewer tests; the interactive editor is tested separately.
 *
 *   twrite <WOPISrc> <access-token> <new-content-file>
 */
#define _GNU_SOURCE
#include "tdsc.h"
#include "wopi.h"
#include "app.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

/* one transcript line: name, HTTP status, and the current lock (if any) */
static void show(const char *name, int ok, int status, const struct dsc$descriptor *cur)
{
    printf("%s=%d status=%d cur=%.*s\n", name, ok, status, (int) cur->dsc$w_length, cur->dsc$a_pointer);
}

int main(int argc, char **argv)
{
    static config c;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(cur);
    struct dsc$descriptor token, file;
    url_t src;
    cfi f;
    /* the trace the service gives every WOPI call: the calls take a
     * control block (dsc.h), not NULL */
    wopi_trace tr;
    unsigned int zone;
    int status = 0, ok;
    uint64_t flen = 0;
    struct stat stbuf;

    if (argc != 4) {
        fprintf(stderr, "usage: twrite <WOPISrc> <token> <content-file>\n");
        return 2;
    }
    config_init(&c);
    tset(&c.external_url, "http://127.0.0.1/");
    tset(&c.allowed_hosts, "127.0.0.1");
    tset(&c.data_dir, getenv("WOPI_DATA_DIR") ? getenv("WOPI_DATA_DIR") : "/tmp");
    /* config_finish checks the LibreOffice directory exists, though this
     * protocol test never converts; take it from the env like testsrv */
    if (getenv("WOPI_LO_DIR")) tset(&c.lo_program_dir, getenv("WOPI_LO_DIR"));
    if (getenv("WOPI_WORKER")) tset(&c.worker_path, getenv("WOPI_WORKER"));
    c.allow_http = 1;
    c.allow_loopback = 1;
    c.max_file_mb = 100;
    if (!config_finish(&c, &err)) {
        fprintf(stderr, "config: %.*s\n", (int) err.dsc$w_length, err.dsc$a_pointer);
        return 3;
    }
    { struct dsc$descriptor zn = tv("TW"); zone = app_new_zone(&zn); }

    token = tv(argv[2]);
    file = tv(argv[3]);
    /* url_parse frees what the url_t held before it parses: it must hold
     * empty strings first. (Without this, the free of the uninitialised
     * strings was refused with a status nobody looked at - since STR$ ends
     * the process for a descriptor that is no string, the test tool ended
     * here, and the fault was found.) */
    url_init(&src);
    { struct dsc$descriptor s = tv(argv[1]);
      if (!url_parse(&src, &s, &err)) { fprintf(stderr, "bad WOPISrc\n"); return 4; } }
    if (!policy_host_allowed(&c, &src)) { fprintf(stderr, "host not allowed\n"); return 5; }
    if (stat(argv[3], &stbuf) == 0) flen = (uint64_t) stbuf.st_size;

    /* CheckFileInfo: the write capabilities the host advertises */
    cfi_init(&f);
    wopi_trace_init(&tr);
    ok = wopi_check_file_info(&c, &src, &token, zone, &f, &tr, &status, &err);
    printf("cfi ok=%d status=%d can_write=%d read_only=%d supports_update=%d supports_locks=%d "
           "supports_get_lock=%d name=%.*s\n",
           ok, status, f.user_can_write, f.read_only, f.supports_update, f.supports_locks, f.supports_get_lock,
           (int) f.base_file_name.dsc$w_length, f.base_file_name.dsc$a_pointer);

    /* a fresh file is unlocked */
    ok = wopi_get_lock(&c, &src, &token, zone, &tr, &status, &cur, &err);
    show("getlock0", ok, status, &cur);

    /* take the lock, then a second LOCK with the same id is a refresh */
    { struct dsc$descriptor l = tv("LOCK-1");
      ok = wopi_lock(&c, &src, &token, &l, zone, &tr, &status, &cur, &err); show("lock1", ok, status, &cur);
      ok = wopi_lock(&c, &src, &token, &l, zone, &tr, &status, &cur, &err); show("lock1_again", ok, status, &cur); }
    ok = wopi_get_lock(&c, &src, &token, zone, &tr, &status, &cur, &err);
    show("getlock1", ok, status, &cur);

    /* a different lock id on a locked file: 409, current lock returned */
    { struct dsc$descriptor l = tv("LOCK-X");
      ok = wopi_lock(&c, &src, &token, &l, zone, &tr, &status, &cur, &err); show("lock_conflict", ok, status, &cur); }

    /* PutFile under the right lock, then under a wrong lock (409) */
    { struct dsc$descriptor l = tv("LOCK-1");
      ok = wopi_put_file(&c, &src, &token, &l, &file, flen, zone, &tr, &status, &cur, &err);
      show("put_ok", ok, status, &cur); }
    { struct dsc$descriptor l = tv("LOCK-WRONG");
      ok = wopi_put_file(&c, &src, &token, &l, &file, flen, zone, &tr, &status, &cur, &err);
      show("put_conflict", ok, status, &cur); }

    /* refresh, then atomically swap the lock id, then unlock */
    { struct dsc$descriptor l = tv("LOCK-1");
      ok = wopi_refresh_lock(&c, &src, &token, &l, zone, &tr, &status, &cur, &err); show("refresh", ok, status, &cur); }
    { struct dsc$descriptor nw = tv("LOCK-3"), od = tv("LOCK-1");
      ok = wopi_unlock_and_relock(&c, &src, &token, &nw, &od, zone, &tr, &status, &cur, &err);
      show("relock", ok, status, &cur); }
    { struct dsc$descriptor l = tv("LOCK-3");
      ok = wopi_unlock(&c, &src, &token, &l, zone, &tr, &status, &cur, &err); show("unlock", ok, status, &cur); }
    ok = wopi_get_lock(&c, &src, &token, zone, &tr, &status, &cur, &err);
    show("getlock_end", ok, status, &cur);

    cfi_free(&f);
    wopi_trace_free(&tr);
    url_free(&src);
    str$free1_dx(&err);
    str$free1_dx(&cur);
    config_free(&c);
    lib$delete_vm_zone(&zone);
    /* the WOPI client has been through every operation it has: whatever a
     * zone still holds now, one of them did not give back (tdsc.h) */
    if (tzones_in_use(NULL)) {
        fprintf(stderr, "zones at exit:\n");
        tzones_in_use(stderr);
        return 6;
    }
    return 0;
}
