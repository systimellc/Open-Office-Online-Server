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
 * plat_posix.c - the platform layer on Linux and macOS (plat.h).
 *
 * The system's interfaces are called here and nowhere else in the daemon.
 * Each takes what it takes - an address, a length, a structure of the
 * system - built at the call: the structures are the system's (sockaddr_un,
 * addrinfo, pollfd, sigaction, rand_pool_info), on the stack of the
 * function that calls, never handed on; the strings the system wants
 * NUL-terminated are copied into the platform's context first, with the
 * NUL, and their length checked against the system's limit.
 *
 * The context (entd.h): PL_PATH the endpoint's path, PL_HOST a host name,
 * PL_LINE a log line - each with room for its NUL.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/random.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#elif defined(__APPLE__)
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/random.h>
#else
#error "plat_posix.c: Linux and macOS only"
#endif

#include "plat.h"
#include "cr_int.h"

/* sockets closed in a child the daemon starts - it starts none, but a
 * descriptor that is not inherited cannot leak; macOS has no SOCK_CLOEXEC */
#if defined(SOCK_CLOEXEC)
#define SOCK_CLOEXEC_FLAG SOCK_CLOEXEC
#else
#define SOCK_CLOEXEC_FLAG 0
#endif

#define PL_PATH 1
#define PL_HOST 2
#define PL_LINE 3
#define PL_FEED 4             /* struct rand_pool_info of RNDADDENTROPY: count, size, 64 bytes */
#define PL_SOCK 5             /* the path the endpoint is bound to, for its removal */

#define PATHMAX 100u          /* the endpoint's path: below sun_path's 104 (macOS) and 108 (Linux) */
#define HOSTMAX 255u
#define LINEMAX 512u

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_BU, PATHMAX + 1, 0,    /* PL_PATH */
    DSC$K_DTYPE_BU, HOSTMAX + 1, 0,    /* PL_HOST */
    DSC$K_DTYPE_BU, LINEMAX + 1, 0,    /* PL_LINE */
    DSC$K_DTYPE_BU, 8 + 64, 0,         /* PL_FEED */
    DSC$K_DTYPE_BU, PATHMAX + 1, 0     /* PL_SOCK */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

static struct dsc$descriptor_a g_ctx;     /* the platform's context, made by plat_init */
static volatile sig_atomic_t g_stop;      /* set by the stop signals */
static int g_listen = -1;                 /* the endpoint */
static int g_conn = -1;                   /* the open connection */
static int g_bound;                       /* 1 while the socket file is ours */
/* the last call the system refused, for plat_error: its name (a constant
 * of this file) and errno as it was then */
static const struct dsc$descriptor *g_err_call;
static int g_err_no;

/*
* Function: fld
*
* Description: The array f of the platform's context.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(unsigned int f)
{
    return cr_fld(&g_ctx, BLK$K_ENT_PLAT, f);
}

/*
* Function: z_copy
*
* Description: The NUL-terminated copy of s in the platform's array f (of room
*              n + 1): its address, for the system. A string longer than n
*              bytes, or one holding a NUL, is a program error: the
*              configuration is the program's.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       f          unsigned int      -               IN
*       n          unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const char *z_copy(const struct dsc$descriptor *s, unsigned int f, unsigned int n)
{
    DSC_IN(s);
    const struct dsc$descriptor_a *a = fld(f);
    struct dsc64$descriptor v;
    unsigned int i;
    PROGRAM_ERROR_IF(s->dsc$w_length > n, "string longer than the system's buffer for it");
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length; i++) {
        PROGRAM_ERROR_IF(cr_db(&v, i) == 0, "string with a NUL for the system");
        cr_bs(a, i, cr_db(&v, i));
    }
    cr_bs(a, s->dsc$w_length, 0);
    return (const char *) cr_addr(a, 0, s->dsc$w_length + 1u);
}

/*
* Function: on_stop
*
* Description: The handler of SIGTERM and SIGINT: notes the stop; the loop sees
*              it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sig        int       -               IN
*
* Side effects: Changes g_stop.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_stop(int sig)
{
    (void) sig;
    g_stop = 1;
}

/*
* Function: plat_init
*
* Description: The platform prepared (plat.h): its context; SIGTERM and SIGINT
*              noted, SIGPIPE and SIGHUP ignored - a client that goes away mid-
*              answer must not end the daemon. SS$_NORMAL, the zone's failure,
*              or ENT$_SYSERR.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ctx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_init(void)
{
    struct sigaction sa;
    unsigned int st = cr_ctx_new(&g_ctx, BLK$K_ENT_PLAT, &k_layout_d);
    if (st == SS$_NORMAL) {
        mem_fill(&sa, 0, sizeof sa);
        sa.sa_handler = on_stop;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) st = ENT$_SYSERR;
        sa.sa_handler = SIG_IGN;
        if (sigaction(SIGPIPE, &sa, NULL) != 0 || sigaction(SIGHUP, &sa, NULL) != 0) st = ENT$_SYSERR;
    }
    return st;
}

/*
* Function: plat_service
*
* Description: Not on Linux and macOS: systemd and launchd run the daemon as a
*              plain process. ENT$_NOTSUP.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_service(void)
{
    return ENT$_NOTSUP;
}

/*
* Function: plat_serving
*
* Description: The daemon serves from here on (plat.h): nothing to tell here -
*              systemd and launchd take a process that runs for a daemon that
*              serves.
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
*   2026-12-23  Bruli       Claude       New (a Windows service is "starting" until it serves)
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_serving(void)
{
}

/*
* Function: plat_stop_requested
*
* Description: 1 once a stop signal came or plat_request_stop was called.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_stop_requested(void)
{
    return g_stop != 0;
}

/*
* Function: plat_request_stop
*
* Description: Notes a stop, as the signals do.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_stop.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_request_stop(void)
{
    g_stop = 1;
}

/*
* Function: write_all
*
* Description: Writes all of d to the file descriptor fd, again after a signal;
*              1 if all went out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       fd         int                 -               IN
*       d          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Writes files, pipes or devices (write).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_all(int fd, const struct dsc64$descriptor *d)
{
    DSC64_IN(d);
    uint64_t n = cr_dspan(d, 0, 0), done = 0;
    ssize_t k = 0;
    int ok = 1;
    while (ok && done < n) {
        k = write(fd, cr_daddr(d, done, n - done), (size_t) (n - done));
        if (k > 0) {
            done += (uint64_t) k;
        } else if (!(k < 0 && errno == EINTR)) {
            ok = 0;
        }
    }
    return ok;
}

/*
* Function: plat_log
*
* Description: "entropyd: " and the level's word, msg, and a line end, to
*              standard error - assembled in PL_LINE, cut at its room.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      unsigned int      -               IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_log(unsigned int level, const struct dsc$descriptor *msg)
{
    DSC_IN(msg);
    static const $DESCRIPTOR(k_info, "entropyd: ");
    static const $DESCRIPTOR(k_warn, "entropyd: warning: ");
    static const $DESCRIPTOR(k_err, "entropyd: error: ");
    const struct dsc$descriptor *pre = level == PLAT_ERROR ? &k_err : level == PLAT_WARN ? &k_warn : &k_info;
    const struct dsc$descriptor_a *line = fld(PL_LINE);
    struct dsc64$descriptor v;
    unsigned int n = 0, i;
    dsc64_of(&v, pre);
    for (i = 0; i < pre->dsc$w_length; i++) cr_bs(line, n++, cr_db(&v, i));
    dsc64_of(&v, msg);
    for (i = 0; i < msg->dsc$w_length && n < LINEMAX; i++) cr_bs(line, n++, cr_db(&v, i));
    cr_bs(line, n++, '\n');
    cr_view64(&v, line, 0, n);
    (void) write_all(2, &v);
}

/*
* Function: plat_os_random
*
* Description: The system's generator into out: getrandom (Linux; again after a
*              signal) or getentropy (macOS, 256 bytes per call). More than
*              4096 bytes is a program error. SS$_NORMAL, or ENT$_SYSERR with
*              out zeroed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_os_random(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    uint64_t n = cr_dspan(out, 0, 0), done = 0;
    unsigned char *p;
    unsigned int st = SS$_NORMAL;
    PROGRAM_ERROR_IF(n > 4096, "plat_os_random of more than 4096 bytes");
    p = n ? cr_daddr(out, 0, n) : NULL;
    while (st == SS$_NORMAL && done < n) {
#if defined(__linux__)
        ssize_t k = getrandom(p + done, (size_t) (n - done), 0);
        if (k > 0) {
            done += (uint64_t) k;
        } else if (!(k < 0 && errno == EINTR)) {
            st = ENT$_SYSERR;
        }
#else
        size_t c = n - done > 256 ? 256 : (size_t) (n - done);
        if (getentropy(p + done, c) == 0) {
            done += c;
        } else {
            st = ENT$_SYSERR;
        }
#endif
    }
    if (st != SS$_NORMAL) cr_dfill(out, 0);
    return st;
}

/*
* Function: plat_ntp_now
*
* Description: The wall clock (CLOCK_REALTIME) as an NTP timestamp: seconds
*              since 1970 plus 2208988800 (the seconds from 1900 to 1970) in
*              the high 32 bits, nanoseconds scaled to 2^32 in the low.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_ntp_now(void)
{
    struct timespec ts;
    (void) clock_gettime(CLOCK_REALTIME, &ts);
    return (((uint64_t) ts.tv_sec + 2208988800u) << 32) + (((uint64_t) ts.tv_nsec << 32) / 1000000000u);
}

/*
* Function: plat_mono_ms
*
* Description: CLOCK_MONOTONIC in milliseconds.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_mono_ms(void)
{
    struct timespec ts;
    (void) clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

/*
* Function: put_dec
*
* Description: The decimal digits of v at off of out (as many as fit); the
*              offset after them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put_dec(const struct dsc64$descriptor *out, uint64_t off, uint64_t v)
{
    DSC64_IN(out);
    uint64_t div = 1, n = cr_dspan(out, 0, 0);
    while (v / div >= 10) div *= 10;
    while (div > 0 && off < n) {
        cr_dbs(out, off++, (unsigned int) ('0' + (v / div) % 10));
        div /= 10;
    }
    return off;
}

/*
* Function: put_text
*
* Description: The text s at off of out (as much as fits); the offset after it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       s          dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or s are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put_text(const struct dsc64$descriptor *out, uint64_t off, const struct dsc$descriptor *s)
{
    DSC64_IN(out);
    DSC_IN(s);
    struct dsc64$descriptor v;
    uint64_t n = cr_dspan(out, 0, 0), i;
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    return off;
}

/*
* Function: refused
*
* Description: Notes the call the system has just refused - call, a constant of
*              this file - and its number no for plat_error: errno, or 0 for a
*              connection the other end closed (a read that ends there sets no
*              errno).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       call       dsc$descriptor *  const           IN
*       no         int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if call is not
*               a valid descriptor.
*               Changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
static void refused(const struct dsc$descriptor *call, int no)
{
    DSC_IN(call);
    g_err_no = no;
    g_err_call = call;
}

/*
* Function: plat_error
*
* Description: What the system refused last (plat.h): the call's name, ": errno
*              " and the number - or ": the other end closed the connection" -,
*              into out as far as it reaches; the bytes written, 0 if no call
*              was refused.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_error(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    static const $DESCRIPTOR(k_errno, ": errno ");
    static const $DESCRIPTOR(k_closed, ": the other end closed the connection");
    uint64_t off = 0;
    if (g_err_call != NULL) {
        off = put_text(out, off, g_err_call);
        off = put_text(out, off, g_err_no != 0 ? &k_errno : &k_closed);
        if (g_err_no != 0) off = put_dec(out, off, (uint64_t) g_err_no);
    }
    return off;
}

/*
* Function: plat_setting
*
* Description: The daemon's settings kept by the system (plat.h): there are
*              none here - systemd's unit file and launchd's property list have
*              the daemon's command line. 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc$descriptor *    const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (Windows keeps the daemon's settings in the registry)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_setting(const struct dsc$descriptor *name, const struct dsc64$descriptor *out)
{
    DSC_IN(name);
    DSC64_IN(out);
    return 0;
}

/*
* Function: plat_hostinfo
*
* Description: "host=" the host's name (gethostname into PL_HOST) " pid=" the
*              process id, into out as far as it reaches; the bytes written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_hostinfo(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *h = fld(PL_HOST);
    uint64_t n = cr_dspan(out, 0, 0), off = 0;
    unsigned int i;
    static const $DESCRIPTOR(k_host, "host=");
    static const $DESCRIPTOR(k_pid, " pid=");
    struct dsc64$descriptor v;
    cr_wipe(h);
    if (gethostname((char *) cr_addr(h, 0, HOSTMAX), HOSTMAX) != 0) cr_wipe(h);
    dsc64_of(&v, &k_host);
    for (i = 0; i < 5 && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    for (i = 0; i < HOSTMAX && cr_b(h, i) != 0 && off < n; i++) cr_dbs(out, off++, cr_b(h, i));
    dsc64_of(&v, &k_pid);
    for (i = 0; i < 5 && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    return put_dec(out, off, (uint64_t) getpid());
}

#if defined(__linux__)
/*
* Function: read_into
*
* Description: The file at path (a constant of this file) read into out from
*              off, as much as fits; the offset after what was read (the same
*              if the file cannot be opened).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or out
*               are not a valid descriptor.
*               Opens or creates files (open).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t read_into(const struct dsc$descriptor *path, const struct dsc64$descriptor *out, uint64_t off)
{
    DSC_IN(path);
    DSC64_IN(out);
    uint64_t n = cr_dspan(out, 0, 0);
    ssize_t k = 1;
    int fd = open(z_copy(path, PL_PATH, PATHMAX), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while (k > 0 && off < n) {
            k = read(fd, cr_daddr(out, off, n - off), (size_t) (n - off));
            if (k > 0) off += (uint64_t) k;
            if (k < 0 && errno == EINTR) k = 1;
        }
        close(fd);
    }
    return off;
}
#endif

#if !defined(__linux__)
/*
* Function: put_be64
*
* Description: The number v big-endian into out at off (8 bytes, which the
*              caller has room for); the offset behind it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put_be64(const struct dsc64$descriptor *out, uint64_t off, uint64_t v)
{
    DSC64_IN(out);
    unsigned int b;
    for (b = 0; b < 8; b++) cr_dbs(out, off + b, (unsigned int) ((v >> (56 - 8 * b)) & 0xFFu));
    return off + 8;
}
#endif

/*
* Function: plat_counters
*
* Description: The counters (plat.h) into out: Linux, the three files of /proc
*              one after the other; macOS, each interface's packets and bytes
*              in and out, from getifaddrs, as 8-byte values. The bytes
*              written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Through read_into: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_counters(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    uint64_t off = 0;
#if defined(__linux__)
    static const $DESCRIPTOR(k_netdev, "/proc/net/dev");
    static const $DESCRIPTOR(k_disks, "/proc/diskstats");
    static const $DESCRIPTOR(k_irqs, "/proc/interrupts");
    off = read_into(&k_netdev, out, off);
    off = read_into(&k_disks, out, off);
    off = read_into(&k_irqs, out, off);
#else
    uint64_t n = cr_dspan(out, 0, 0);
    struct ifaddrs *list = NULL, *i;
    if (getifaddrs(&list) == 0) {
        for (i = list; i != NULL; i = i->ifa_next) {
            if (i->ifa_addr != NULL && i->ifa_addr->sa_family == AF_LINK && i->ifa_data != NULL && off + 32 <= n) {
                const struct if_data *d = (const struct if_data *) i->ifa_data;
                off = put_be64(out, off, d->ifi_ipackets);
                off = put_be64(out, off, d->ifi_opackets);
                off = put_be64(out, off, d->ifi_ibytes);
                off = put_be64(out, off, d->ifi_obytes);
            }
        }
        freeifaddrs(list);
    }
#endif
    return off;
}

/*
* Function: plat_ntp_exchange
*
* Description: One NTP exchange (plat.h): host resolved (getaddrinfo, its first
*              datagram address), a connected UDP socket, req sent, an answer
*              awaited with poll for timeout_ms and received into ans - with
*              room for 56 bytes, so that a longer answer shows - its arrival
*              time into bytes 48 .. 55. A req of another length than 48 or an
*              ans of another than 56 is a program error. SS$_NORMAL,
*              ENT$_BADNTP, ENT$_TIMEOUT or ENT$_NETERR.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       host        dsc$descriptor *    const           IN
*       req         dsc64$descriptor *  const           IN
*       ans         dsc64$descriptor *  const           IN
*       timeout_ms  uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host, req or
*               ans are not a valid descriptor.
*               Sends on the network (connect, send).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_ntp_exchange(const struct dsc$descriptor *host, const struct dsc64$descriptor *req,
                               const struct dsc64$descriptor *ans, uint64_t timeout_ms)
{
    DSC_IN(host);
    DSC64_IN(req);
    DSC64_IN(ans);
    struct addrinfo hints, *res = NULL;
    struct pollfd pf;
    const char *name;
    ssize_t k = -1;
    uint64_t t4;
    unsigned int st = ENT$_NETERR, i;
    int fd = -1;
    PROGRAM_ERROR_IF(cr_dspan(req, 0, 0) != 48 || cr_dspan(ans, 0, 0) != 56, "NTP strings not of 48 and 56 bytes");
    name = z_copy(host, PL_HOST, HOSTMAX);
    mem_fill(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(name, "123", &hints, &res) == 0 && res != NULL) {
        fd = socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC_FLAG, res->ai_protocol);
        if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) == 0 &&
            send(fd, cr_daddr(req, 0, 48), 48, 0) == 48) {
            pf.fd = fd;
            pf.events = POLLIN;
            pf.revents = 0;
            st = poll(&pf, 1, (int) timeout_ms) > 0 ? SS$_NORMAL : ENT$_TIMEOUT;
            if (st == SS$_NORMAL) {
                k = recv(fd, cr_daddr(ans, 0, 56), 56, 0);
                t4 = plat_ntp_now();
                st = k == 48 ? SS$_NORMAL : k < 0 ? ENT$_NETERR : ENT$_BADNTP;
                for (i = 0; i < 8; i++) cr_dbs(ans, 48 + i, (unsigned int) ((t4 >> (56 - 8 * i)) & 0xFFu));
            }
        }
        if (fd >= 0) close(fd);
        freeaddrinfo(res);
    }
    return st;
}

/*
* Function: plat_feed_kernel
*
* Description: The kernel's pool fed (plat.h). Linux: struct rand_pool_info -
*              the credit in bits, the length, the bytes - on the stack, given
*              to the ioctl RNDADDENTROPY on /dev/random; macOS: block written
*              to /dev/random. A block of more than 64 bytes or a credit above
*              its bits is a program error. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       block      dsc64$descriptor *  const           IN
*       bits       unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if block is not
*               a valid descriptor.
*               Opens or creates files (open).
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_feed_kernel(const struct dsc64$descriptor *block, unsigned int bits)
{
    DSC64_IN(block);
    uint64_t n = cr_dspan(block, 0, 0);
    unsigned int st = ENT$_SYSERR;
    int fd;
    PROGRAM_ERROR_IF(n > 64 || bits > 8 * n, "kernel feed of more than 64 bytes or credit above its bits");
    fd = open("/dev/random", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
#if defined(__linux__)
        /* struct rand_pool_info (linux/random.h): int entropy_count, int
         * buf_size, then the bytes - built in PL_FEED of the zone (16-byte
         * aligned, as every array of a context), not on the stack; the two
         * ints byte by byte in the machine's order */
        const struct dsc$descriptor_a *f = fld(PL_FEED);
        unsigned int i, k;
        cr_wipe(f);
        for (k = 0; k < 4; k++) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            cr_bs(f, k, (bits >> (8 * k)) & 0xFFu);
            cr_bs(f, 4 + k, (unsigned int) ((n >> (8 * k)) & 0xFFu));
#else
            cr_bs(f, k, (bits >> (24 - 8 * k)) & 0xFFu);
            cr_bs(f, 4 + k, (unsigned int) ((n >> (24 - 8 * k)) & 0xFFu));
#endif
        }
        for (i = 0; i < n; i++) cr_bs(f, 8 + i, cr_db(block, i));
        if (ioctl(fd, RNDADDENTROPY, cr_addr(f, 0, 8 + n)) == 0) st = SS$_NORMAL;
        cr_wipe(f);
#else
        if (write_all(fd, block)) st = SS$_NORMAL;
#endif
        close(fd);
    }
    return st;
}

/*
* Function: plat_write_file
*
* Description: data into a new file at path (created, or emptied, mode 0644),
*              or appended to it when append is 1. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       data       dsc64$descriptor *  const           IN
*       append     unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or data
*               are not a valid descriptor.
*               Opens or creates files (open).
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data, unsigned int append)
{
    DSC_IN(path);
    DSC64_IN(data);
    unsigned int st = ENT$_SYSERR;
    int fd = open(z_copy(path, PL_PATH, PATHMAX), O_WRONLY | O_CREAT | (append == 1 ? O_APPEND : O_TRUNC) | O_CLOEXEC,
                  0644);
    if (fd >= 0) {
        if (write_all(fd, data)) st = SS$_NORMAL;
        if (close(fd) != 0) st = ENT$_SYSERR;
    }
    return st;
}

/*
* Function: plat_stdout
*
* Description: data to standard output.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_stdout(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    (void) write_all(1, data);
}

/*
* Function: un_addr
*
* Description: The socket address of path into sa (its length below sun_path's,
*              as z_copy checked).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       sa         sockaddr_un *     -               IN/OUT
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static socklen_t un_addr(struct sockaddr_un *sa, const struct dsc$descriptor *path)
{
    DSC_IN(path);
    struct dsc64$descriptor v;
    unsigned int i;
    PROGRAM_ERROR_IF(path->dsc$w_length >= sizeof sa->sun_path, "socket path longer than sun_path");
    mem_fill(sa, 0, sizeof *sa);
    sa->sun_family = AF_UNIX;
    dsc64_of(&v, path);
    for (i = 0; i < path->dsc$w_length; i++) sa->sun_path[i] = (char) cr_db(&v, i);
    return (socklen_t) sizeof *sa;
}

/*
* Function: plat_listen
*
* Description: The endpoint (plat.h): a stream socket bound to path - an old
*              socket file there removed first - with mode 0666, listening.
*              SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Changes g_bound and g_listen.
*               Creates, moves or deletes files and directories (unlink).
*               Sends on the network (connect).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call the system refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_listen(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(c_socket, "socket");
    static const $DESCRIPTOR(c_bind, "bind");
    static const $DESCRIPTOR(c_chmod, "chmod");
    static const $DESCRIPTOR(c_listen, "listen");
    struct sockaddr_un sa;
    struct stat sb;
    const char *p = z_copy(path, PL_SOCK, PATHMAX);
    socklen_t sl = un_addr(&sa, path);
    unsigned int st = ENT$_SYSERR;
    int probe;
    /* What lies at the path: a socket left by a daemon that ended is
     * removed; a socket that takes a connection belongs to a daemon that
     * runs and is left to it; anything else - a file, a link - is never
     * removed (we may run as root, the path comes from the command line):
     * bind then fails and the daemon does not start. */
    if (lstat(p, &sb) == 0 && S_ISSOCK(sb.st_mode)) {
        probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC_FLAG, 0);
        if (probe >= 0 && connect(probe, (const struct sockaddr *) &sa, sl) != 0) (void) unlink(p);
        if (probe >= 0) close(probe);
    }
    g_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC_FLAG, 0);
    if (g_listen < 0) {
        refused(&c_socket, errno);
    } else if (bind(g_listen, (const struct sockaddr *) &sa, sl) != 0) {
        refused(&c_bind, errno);
    } else {
        g_bound = 1;
        if (chmod(p, 0666) != 0) refused(&c_chmod, errno);
        else if (listen(g_listen, 16) != 0) refused(&c_listen, errno);
        else st = SS$_NORMAL;
    }
    return st;
}

/*
* Function: plat_accept
*
* Description: A client within timeout_ms (poll, then accept). SS$_NORMAL with
*              the connection open, ENT$_TIMEOUT, or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter   Datatype  const/volatile  Input/Output/Both
*       timeout_ms  uint64_t  -               IN
*
* Side effects: Changes g_conn.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_accept(uint64_t timeout_ms)
{
    struct pollfd pf;
    unsigned int st = ENT$_TIMEOUT;
    int r;
    pf.fd = g_listen;
    pf.events = POLLIN;
    pf.revents = 0;
    r = poll(&pf, 1, (int) timeout_ms);
    if (r > 0) {
        g_conn = accept(g_listen, NULL, NULL);
        st = g_conn >= 0 ? SS$_NORMAL : ENT$_SYSERR;
    } else if (r < 0 && errno != EINTR) {
        st = ENT$_SYSERR;
    }
    return st;
}

/*
* Function: plat_unlisten
*
* Description: The endpoint closed and its socket file removed.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_bound and g_listen.
*               Creates, moves or deletes files and directories (unlink).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_unlisten(void)
{
    if (g_listen >= 0) close(g_listen);
    if (g_bound) (void) unlink((const char *) cr_addr(fld(PL_SOCK), 0, 1));
    g_listen = -1;
    g_bound = 0;
}

/*
* Function: plat_done
*
* Description: The end (plat.h): the connection and the endpoint closed, the
*              platform's context wiped and given back.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ctx.
*               Through plat_conn_close, plat_unlisten: changes g_bound, g_conn
*               and g_listen; creates, moves or deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_done(void)
{
    plat_conn_close();
    plat_unlisten();
    if (!cr_ctx_empty(&g_ctx)) cr_ctx_free(&g_ctx, BLK$K_ENT_PLAT);
}

/*
* Function: plat_connect
*
* Description: Connects to the daemon's socket at path. SS$_NORMAL or
*              ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Changes g_conn.
*               Sends on the network (connect).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call the system refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_connect(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(c_socket, "socket");
    static const $DESCRIPTOR(c_connect, "connect");
    struct sockaddr_un sa;
    socklen_t sl = un_addr(&sa, path);
    unsigned int st = ENT$_SYSERR;
    g_conn = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC_FLAG, 0);
    if (g_conn < 0) refused(&c_socket, errno);
    else if (connect(g_conn, (const struct sockaddr *) &sa, sl) != 0) refused(&c_connect, errno);
    else st = SS$_NORMAL;
    return st;
}

/*
* Function: plat_conn_read
*
* Description: Exactly buf's length read from the connection within timeout_ms
*              in all. SS$_NORMAL, ENT$_TIMEOUT, or ENT$_SYSERR (closed
*              before).
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       buf         dsc64$descriptor *  const           IN
*       timeout_ms  uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if buf is not a
*               valid descriptor.
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call the system refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_conn_read(const struct dsc64$descriptor *buf, uint64_t timeout_ms)
{
    DSC64_IN(buf);
    static const $DESCRIPTOR(c_read, "read");
    uint64_t n = cr_dspan(buf, 0, 0), done = 0, start = plat_mono_ms(), now;
    struct pollfd pf;
    unsigned int st = SS$_NORMAL;
    ssize_t k;
    while (st == SS$_NORMAL && done < n) {
        now = plat_mono_ms();
        pf.fd = g_conn;
        pf.events = POLLIN;
        pf.revents = 0;
        if (now - start >= timeout_ms || poll(&pf, 1, (int) (timeout_ms - (now - start))) == 0) {
            st = ENT$_TIMEOUT;
        } else {
            k = read(g_conn, cr_daddr(buf, done, n - done), (size_t) (n - done));
            if (k > 0) {
                done += (uint64_t) k;
            } else if (!(k < 0 && errno == EINTR)) {
                refused(&c_read, k < 0 ? errno : 0);
                st = ENT$_SYSERR;
            }
        }
    }
    return st;
}

/*
* Function: plat_conn_write
*
* Description: All of buf written to the connection. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       buf        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if buf is not a
*               valid descriptor.
*               Through refused, write_all: changes g_err_call and g_err_no;
*               writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call the system refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_conn_write(const struct dsc64$descriptor *buf)
{
    DSC64_IN(buf);
    static const $DESCRIPTOR(c_write, "write");
    int ok = write_all(g_conn, buf);
    if (!ok) refused(&c_write, errno);
    return ok ? SS$_NORMAL : ENT$_SYSERR;
}

/*
* Function: plat_conn_peer
*
* Description: The client of the open connection (plat.h): on Linux the process
*              id the kernel noted when the socket was connected (SO_PEERCRED);
*              0 on macOS, which is not asked, and where the kernel does not
*              say.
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
*   2026-12-23  Bruli       Claude       New (who asked, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_conn_peer(void)
{
    uint64_t pid = 0;
#if defined(__linux__)
    struct ucred uc;
    socklen_t len = sizeof uc;
    mem_fill(&uc, 0, sizeof uc);
    if (g_conn >= 0 && getsockopt(g_conn, SOL_SOCKET, SO_PEERCRED, &uc, &len) == 0 && uc.pid > 0) pid = (uint64_t) uc.pid;
#endif
    return pid;
}

/*
* Function: plat_conn_close
*
* Description: The connection closed.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_conn.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_conn_close(void)
{
    if (g_conn >= 0) close(g_conn);
    g_conn = -1;
}
