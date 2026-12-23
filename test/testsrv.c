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
 * testsrv.c - the WOPI server core behind a minimal HTTP/1.1 front end,
 * for the Linux TEST build only (on Windows, HTTP.sys is the front end).
 *
 * Configuration from the environment:
 *   WOPI_LISTEN_PORT, WOPI_EXTERNAL_URL, WOPI_ALLOWED_HOSTS, WOPI_LO_DIR,
 *   WOPI_DATA_DIR, WOPI_WORKER, WOPI_MAX_FILE_MB, WOPI_TIMEOUT_S,
 *   WOPI_ALLOW_HTTP, WOPI_ALLOW_LOOPBACK, WOPI_THREADS, WOPI_WORKER_MEM_MB,
 *   WOPI_EDIT_MEM_MB, WOPI_LOCK_REFRESH_S, WOPI_AUTOSAVE_S,
 *   WOPI_VIEWER_HOSTS, WOPI_VIEWER_HTTP (Online Viewers),
 *   WOPI_TEST_UNC_ROOT (posix_plat.c: where \\server\share\... is read),
 *   WOPI_TICK_MS (how often app_tick() runs; the service: once a minute),
 *   WOPI_WARM, WOPI_WARM_PCT (WarmWorkers, WarmWorkersPercent; 0 here)
 *   WOPI_WEBFONTS (OneNoteWebFonts; 0 here), WOPI_TEST_SYSTEM_FONTS (a
 *   directory whose font files stand for the fonts the system has installed)
 *
 * SIGTERM or SIGINT stops it the way a stop control stops the service -
 * see "stopping" below. It then reports what the product code has not
 * given back and exits with 0 only if that is nothing.
 */
#define _GNU_SOURCE
#include "tdsc.h"
#include "app.h"
#include "plat.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>

static int g_listen;

/* ---- stopping ----------------------------------------------------------
 * SIGTERM and SIGINT end the server the way the Windows service ends on a
 * stop control: no new request is accepted, the requests in progress are
 * answered, the application is stopped and everything is given back. That
 * is not politeness towards a test. Only a process that returns from
 * main() can be asked what it still holds: the zones are counted after
 * app_stop() (tzones_in_use), and LeakSanitizer looks at the harness's own
 * malloc memory when the process exits. A server killed by the signal's
 * default action was never examined at all - and it is the server, not the
 * unit tests, that runs the request paths.
 *
 * The handler writes one byte to a pipe and does nothing else: write() may
 * be called from a signal handler, nearly nothing else may. Every thread
 * waits in poll() for its own business AND for the pipe. The byte is never
 * read, so the pipe stays readable and each of them finds it.
 */
static int g_stop_pipe[2] = { -1, -1 };

static void on_stop(int sig)
{
    int e = errno;                     /* the interrupted code may be about
                                          to look at it */
    (void) sig;
    if (write(g_stop_pipe[1], "x", 1) < 0) {
        /* the pipe is full: then it is readable, which is all that counts */
    }
    errno = e;
}

/* 1 when the server has been told to stop; otherwise waits until fd (if
 * not negative) is readable or ms have passed (ms < 0: without limit) */
static int stop_or(int fd, int ms)
{
    struct pollfd pf[2];
    pf[0].fd = g_stop_pipe[0];
    pf[0].events = POLLIN;
    pf[0].revents = 0;
    pf[1].fd = fd;
    pf[1].events = POLLIN;
    pf[1].revents = 0;
    /* a signal ends poll() with EINTR; the answer is then in the pipe on
     * the next round of the caller's loop */
    if (poll(pf, fd >= 0 ? 2 : 1, ms) < 0) return 0;
    return pf[0].revents != 0;
}

typedef struct conn {
    char  *hdr;            /* request head, NUL-terminated */
    size_t hlen;
} conn;

static int get_header(rq *r, const struct dsc$descriptor *nm, struct dsc$descriptor *view)
{
    const char *name = nm->dsc$a_pointer;
    size_t nlen = nm->dsc$w_length;
    conn *c = (conn *) r->plat;
    char *line = strstr(c->hdr, "\r\n");
    while (line && line[2] != '\r' && line[2]) {
        char *s = line + 2, *e = strstr(s, "\r\n"), *colon = memchr(s, ':', (size_t) (e - s));
        if (colon && (size_t) (colon - s) == nlen && strncasecmp(s, name, nlen) == 0) {
            char *v = colon + 1;
            while (*v == ' ') v++;
            dsc_view(view, v, (size_t) (e - v));
            return 1;
        }
        line = e;
    }
    return 0;
}

/* the nth line of that name, in the order of the request */
static int get_header_at(rq *r, const struct dsc$descriptor *nm, unsigned nth, struct dsc$descriptor *view)
{
    const char *name = nm->dsc$a_pointer;
    size_t nlen = nm->dsc$w_length;
    conn *c = (conn *) r->plat;
    char *line = strstr(c->hdr, "\r\n");
    while (line && line[2] != '\r' && line[2]) {
        char *s = line + 2, *e = strstr(s, "\r\n"), *colon = memchr(s, ':', (size_t) (e - s));
        if (colon && (size_t) (colon - s) == nlen && strncasecmp(s, name, nlen) == 0 && nth-- == 0) {
            char *v = colon + 1;
            while (*v == ' ') v++;
            dsc_view(view, v, (size_t) (e - v));
            return 1;
        }
        line = e;
    }
    return 0;
}

static void send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t k = write(fd, c, n);
        if (k <= 0) return;
        c += k;
        n -= (size_t) k;
    }
}

static void serve(int fd, unsigned int zone)
{
    char *buf = malloc(65536 + RQ_MAX_FORM + 2);
    size_t got = 0, cap = 65536 + RQ_MAX_FORM + 1;
    char *hend = NULL, *sp1, *sp2, *q;
    size_t clen = 0;
    rq *r = malloc(sizeof *r);
    conn c;
    char addr[64] = "127.0.0.1";

    while (!hend && got < 65536) {
        ssize_t k = read(fd, buf + got, 65536 - got);
        if (k <= 0) goto out;
        got += (size_t) k;
        buf[got] = 0;
        hend = strstr(buf, "\r\n\r\n");
    }
    if (!hend) goto out;
    hend[2] = 0;                       /* head ends after the last header CRLF */
    {
        char *cl = NULL, *l = strstr(buf, "\r\n");
        while (l && l[2]) {
            if (strncasecmp(l + 2, "Content-Length:", 15) == 0) cl = l + 17;
            l = strstr(l + 2, "\r\n");
        }
        if (cl) clen = strtoul(cl, NULL, 10);
    }
    rq_begin(r, zone);
    r->body_too_big = clen > RQ_MAX_FORM;
    {
        size_t have = got - (size_t) (hend + 4 - buf);
        size_t want = r->body_too_big ? 0 : clen;
        while (have < want && (size_t) (hend + 4 - buf) + have < cap) {
            ssize_t k = read(fd, hend + 4 + have, want - have);
            if (k <= 0) break;
            have += (size_t) k;
        }
        dsc64_view(&r->body, hend + 4, have < want ? have : want);
    }
    sp1 = strchr(buf, ' ');
    sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    if (!sp1 || !sp2) { rq_end(r); goto out; }
    *sp1 = 0;
    r->method = !strcmp(buf, "GET") ? M_GET : !strcmp(buf, "POST") ? M_POST : !strcmp(buf, "HEAD") ? M_HEAD : M_OTHER;
    *sp1 = ' ';
    q = memchr(sp1 + 1, '?', (size_t) (sp2 - sp1 - 1));
    dsc_view(&r->path, sp1 + 1, (size_t) ((q ? q : sp2) - sp1 - 1));
    if (q) dsc_view(&r->query, q + 1, (size_t) (sp2 - q - 1));
    else dsc_view(&r->query, "", 0);
    dsc_view(&r->remote, addr, strlen(addr));
    c.hdr = buf;
    c.hlen = (size_t) (hend - buf);
    r->plat = &c;
    r->header = get_header;
    r->header_at = get_header_at;

    app_handle(r);

    {
        char head[8192];
        size_t n = 0;
        int i;
        uint64_t blen = (r->file).dsc$w_length ? r->file_size : r->out.d.dsc64$q_length;
        n += (size_t) snprintf(head + n, sizeof head - n, "HTTP/1.1 %d X\r\nContent-Type: %.*s\r\nContent-Length: %llu\r\nConnection: close\r\n",
                               r->status, (int) (r->ctype).dsc$w_length, (r->ctype).dsc$a_pointer, (unsigned long long) blen);
        for (i = 0; i < r->nh; i++)
            n += (size_t) snprintf(head + n, sizeof head - n, "%.*s: %.*s\r\n", (int) rq_hname(r, i)->dsc$w_length,
                                   rq_hname(r, i)->dsc$a_pointer, (int) rq_hval(r, i)->dsc$w_length, rq_hval(r, i)->dsc$a_pointer);
        n += (size_t) snprintf(head + n, sizeof head - n, "\r\n");
        send_all(fd, head, n);
        if (r->method != M_HEAD) {
            if ((r->file).dsc$w_length) {
                char path[4096];
                int f;
                snprintf(path, sizeof path, "%.*s", (int) (r->file).dsc$w_length, (r->file).dsc$a_pointer);
                f = open(path, O_RDONLY);
                if (f >= 0) {
                    char b[65536];
                    ssize_t k;
                    while ((k = read(f, b, sizeof b)) > 0) send_all(fd, b, (size_t) k);
                    close(f);
                }
            } else {
                send_all(fd, r->out.d.dsc64$pq_pointer, (size_t) r->out.d.dsc64$q_length);
            }
        }
    }
    /* the request buffer held the form with the access token */
    mem_fill(buf, 0, cap);
    rq_end(r);
out:
    free(r);
    free(buf);
    close(fd);
}

static void *worker(void *arg)
{
    char name[16];
    unsigned int zone;
    snprintf(name, sizeof name, "RQ_%ld", (long) (intptr_t) arg);
    {
        struct dsc$descriptor n = tv(name);
        zone = app_new_zone(&n);
    }
    while (!stop_or(g_listen, -1)) {
        /* The listening socket does not block: all threads wake for one
         * connection, one of them gets it, and the others must come back
         * to poll() - blocked in accept() the stop would not reach them. */
        /* SOCK_CLOEXEC here and on the listening socket: a worker gets no
         * descriptor of the server's (as on Windows, where it inherits no
         * handle). A worker that held the listening socket kept the port
         * open after a test had killed its server, for as long as it took
         * to notice - and a test that waits for the port to open before
         * it uses the next server then did not wait. */
        int fd = accept4(g_listen, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) continue;
        /* some systems hand the listening socket's O_NONBLOCK on to the
         * new one (Linux does not); serve() reads and writes blocking */
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        serve(fd, zone);
        lib$reset_vm_zone(&zone);
    }
    lib$delete_vm_zone(&zone);
    return NULL;
}

static void env_ds(struct dsc$descriptor *d, const char *name)
{
    const char *v = getenv(name);
    if (v) tset(d, v);
}

static unsigned env_u(const char *name, unsigned dflt)
{
    const char *v = getenv(name);
    return v ? (unsigned) strtoul(v, NULL, 10) : dflt;
}

int main(void)
{
    static config c;
    $DESCRIPTOR_D(err);
    struct sockaddr_in sa;
    struct sigaction act;
    pthread_t *th;
    int one = 1, tick_ms;
    unsigned i, nthreads;
    unsigned long long left;

    /* a write to the pipe of an edit worker that has died, or to a client
     * that has gone, must fail with EPIPE (and end that edit session or
     * that request), not kill the server with SIGPIPE - Windows, the real
     * platform, has no such signal: WriteFile just fails */
    signal(SIGPIPE, SIG_IGN);
    /* a segmentation fault is reported with its stack, as by the service */
    dsc_fault_init();
    if (pipe(g_stop_pipe)) {
        perror("pipe");
        return 4;
    }
    /* a handler that blocked on a full pipe would hang the server */
    fcntl(g_stop_pipe[1], F_SETFL, O_NONBLOCK);
    mem_fill(&act, 0, sizeof act);
    act.sa_handler = on_stop;
    sigemptyset(&act.sa_mask);
    /* SA_RESTART: a request that is reading from its client or waiting for
     * a worker when the signal arrives carries on and is answered; only
     * poll() returns, and that is where the stop is looked for */
    act.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &act, NULL);
    sigaction(SIGINT, &act, NULL);
    config_init(&c);
    env_ds(&c.external_url, "WOPI_EXTERNAL_URL");
    env_ds(&c.allowed_hosts, "WOPI_ALLOWED_HOSTS");
    env_ds(&c.viewer_hosts, "WOPI_VIEWER_HOSTS");
    c.viewer_http = (int) env_u("WOPI_VIEWER_HTTP", 0);
    env_ds(&c.lo_program_dir, "WOPI_LO_DIR");
    env_ds(&c.lo_book_dir, "WOPI_BOOK_LO_DIR");
    env_ds(&c.data_dir, "WOPI_DATA_DIR");
    env_ds(&c.worker_path, "WOPI_WORKER");
    env_ds(&c.fonts_dir, "WOPI_FONTS_DIR");
    env_ds(&c.font_aliases, "WOPI_FONT_ALIASES");
    c.allow_http = (int) env_u("WOPI_ALLOW_HTTP", 0);
    /* no warm workers unless a test asks for them: every server of e2e.py
     * would otherwise start three LibreOffices - warm_checks asks for them,
     * and "make check-warm" for every server */
    c.warm_min = env_u("WOPI_WARM", 0);
    c.warm_pct = env_u("WOPI_WARM_PCT", 0);
    c.allow_loopback = (int) env_u("WOPI_ALLOW_LOOPBACK", 0);
    /* this platform has no sandbox; the two switches are read so that the
     * warnings app_start() logs for them can be tested */
    c.sandbox_lowil = (int) env_u("WOPI_SANDBOX_LOWIL", 1);
    c.sandbox_mitigations = (int) env_u("WOPI_SANDBOX_MITIGATIONS", 1);
    c.sandbox_sids = (int) env_u("WOPI_SANDBOX_SIDS", 1);
    c.editing = (int) env_u("WOPI_EDITING", 0);
    c.broadcast = (int) env_u("WOPI_BROADCAST", 0);
    c.onenote = (int) env_u("WOPI_ONENOTE", 0);
    c.onenote_edit = (int) env_u("WOPI_ONENOTE_EDIT", 0);
    /* off unless a test asks: every server of e2e.py would otherwise copy
     * the fonts of the machine at its start */
    c.one_webfonts = (int) env_u("WOPI_WEBFONTS", 0);
    /* off unless a test asks: the tests of the PDF view expect a PDF */
    c.reading_docs = (unsigned) env_u("WOPI_READING", 0);
    c.edit_timeout_s = (unsigned) env_u("WOPI_EDIT_TIMEOUT_S", 60);
    c.max_file_mb = env_u("WOPI_MAX_FILE_MB", 100);
    c.conv_timeout_s = env_u("WOPI_TIMEOUT_S", 120);
    c.max_sessions = env_u("WOPI_MAX_SESSIONS", 500);
    c.worker_mem_mb = env_u("WOPI_WORKER_MEM_MB", c.worker_mem_mb);
    c.edit_mem_mb = env_u("WOPI_EDIT_MEM_MB", c.edit_mem_mb);
    c.lock_refresh_s = env_u("WOPI_LOCK_REFRESH_S", c.lock_refresh_s);
    c.autosave_s = env_u("WOPI_AUTOSAVE_S", c.autosave_s);
    nthreads = env_u("WOPI_THREADS", 8);
    /* what the service reads from the registry: the application sizes its
     * gate for slow requests by it (app.c) */
    c.threads = nthreads;
    tick_ms = (int) env_u("WOPI_TICK_MS", 60000);
    if (!config_finish(&c, &err)) {
        fprintf(stderr, "config: %.*s\n", (int) err.dsc$w_length, err.dsc$a_pointer);
        return 2;
    }
    if (!app_start(&c, &err)) {
        fprintf(stderr, "start: %.*s\n", (int) err.dsc$w_length, err.dsc$a_pointer);
        return 3;
    }
    /* WOPI_SELFTEST=1: what the Windows service does at every start - the
     * line about the server's own fonts, the built-in documents through
     * the worker, which fonts that worker has, the result into the log */
    if (env_u("WOPI_SELFTEST", 0)) {
        $DESCRIPTOR_D(report);
        $DESCRIPTOR_D(own);
        $DESCRIPTOR_D(has);
        int ok;
        app_fonts(&c, &own);
        if (own.dsc$w_length) plat_log(LOG_INFO, &own);
        app_font_aliases(&c, &own);
        if (own.dsc$w_length) plat_log(LOG_INFO, &own);
        ok = app_selftest(&c, &report, &has);
        if (has.dsc$w_length) plat_log(LOG_INFO, &has);
        plat_log(ok ? LOG_INFO : LOG_ERROR, &report);
        str$free1_dx(&report);
        str$free1_dx(&own);
        str$free1_dx(&has);
    }
    /* What the service does after its first self-test: the copies of the
     * server's fonts for the pages of OneNote views (app_webfonts; off
     * unless a test asks, WOPI_WEBFONTS). The fonts the system has
     * installed - on Windows a list in the registry - are here the font
     * files of the directory WOPI_TEST_SYSTEM_FONTS, if that is set. Before
     * the server listens, so that a test finds the fonts there. */
    {
        $DESCRIPTOR_D(report);
        struct dsc$descriptor dir;
        const char *sysdir = getenv("WOPI_TEST_SYSTEM_FONTS");
        buf installed;
        buf_init(&installed, 0, 0);
        if (sysdir && $VMS_STATUS_SUCCESS(dsc_view(&dir, sysdir, strlen(sysdir))))
            plat_fonts_list(&dir, &installed, 4096);
        app_webfonts(&c, &installed.d, &report);
        if (report.dsc$w_length) plat_log(LOG_INFO, &report);
        buf_free(&installed);
        str$free1_dx(&report);
    }
    g_listen = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    mem_fill(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short) env_u("WOPI_LISTEN_PORT", 8085));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_listen, (struct sockaddr *) &sa, sizeof sa) || listen(g_listen, 64)) {
        perror("bind");
        return 4;
    }
    fcntl(g_listen, F_SETFL, O_NONBLOCK);      /* see worker() */
    fprintf(stderr, "listening\n");
    th = calloc(nthreads, sizeof *th);
    if (!th) return 4;
    for (i = 0; i < nthreads; i++) pthread_create(&th[i], NULL, worker, (void *) (intptr_t) i);
    /* this thread does what the service's main thread does between start
     * and stop: the periodic work (service.c) */
    while (!stop_or(-1, tick_ms)) app_tick();

    for (i = 0; i < nthreads; i++) pthread_join(th[i], NULL);
    free(th);
    close(g_listen);
    app_stop();
    config_free(&c);
    str$free1_dx(&err);
    /* Everything has been given back now, or it never will be. The line is
     * what the end-to-end tests look for in the log of every server they
     * stop; the exit status says the same to whoever runs it by hand. */
    left = tzones_in_use(NULL);
    if (left) {
        fprintf(stderr, "zones at exit: %llu blocks still in use\n", left);
        tzones_in_use(stderr);
    } else {
        fprintf(stderr, "zones at exit: nothing in use\n");
    }
    return left ? 5 : 0;
}
