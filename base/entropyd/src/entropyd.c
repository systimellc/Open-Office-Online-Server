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
 * entropyd.c - the entropy daemon: our random number source on Windows,
 * macOS and Linux. Inspired by haveged - a new implementation with our own
 * design and further sources, not a fork (README.md).
 *
 *   entropyd [options]                the daemon
 *   entropyd --raw N FILE             N raw jitter samples into FILE, for
 *                                     the entropy assessment (tools/ea.c)
 *   entropyd --get N [--socket P]     N random bytes from the running
 *                                     daemon, as hex on standard output
 *
 * Where the configuration comes from, one laid over the other: what is
 * built in (the defaults below); then the settings the system keeps for
 * the daemon (plat.h, plat_setting - on Windows the values Credit, Rdseed,
 * ReseedEvery, NtpServer, Pipe and LogRequests of the service's key
 * Parameters in the registry, read at every start; Linux and macOS have
 * none); then the command line. So a Windows service needs no command
 * line, and what an administrator changes in the registry holds from the
 * next start on - and a command line still wins, which is what a test at
 * a console wants. The start's first log lines say where each value came
 * from.
 *
 * Options of the daemon:
 *   --socket PATH     its endpoint (default /run/entropyd.sock on Linux,
 *                     /var/run/entropyd.sock on macOS, the pipe
 *                     \\.\pipe\entropyd on Windows)
 *   --credit Q        min-entropy credited per jitter sample, in quarter
 *                     bits (1 .. 30; default 4 = 1 bit) - what an SP 800-90B
 *                     assessment on the target supports; 30, as the start
 *                     check cannot confirm more (pool.h)
 *   --no-rdseed       RDSEED not used even where the processor has it
 *   --rdseed          RDSEED used where the processor has it (the default;
 *                     the option is for a setting that says otherwise)
 *   --reseed-every N  the DRBG reseeded every N requests (default 1:
 *                     before every request - prediction resistance)
 *   --ntp HOSTS       up to four NTP servers (best stratum-1 clocks),
 *                     their names or addresses separated by semicolons, no
 *                     blanks: each asked once at the start and then every
 *                     64 seconds, one after the other. Each one's offset
 *                     to this machine's clock, and its difference to the
 *                     offsets of the other servers, go into the additional
 *                     input - mixed in, never credited (ntp.h)
 *   --no-ntp          no NTP server (the default; as --rdseed)
 *   --log-requests    every request logged, with the client's process id
 *                     where the system tells it - to find out who asks,
 *                     not for every day: any local user can make requests
 *   --no-log-requests the default: the first request served is logged,
 *                     and a count every hour in which there were any
 *   --feed-kernel     a fresh conditioned block into the kernel's pool every
 *                     60 seconds (Linux: crediting 256 of its 512 bits;
 *                     macOS: mixed in; Windows: not possible)
 *
 * The loop: one request answered after the other (proto.h); every 10
 * seconds the network and disk counters, every 64 seconds each NTP
 * server's offset and its differences to the other servers', into a
 * running SHA-512 of additional input that the next request's reseed
 * takes; while the pool is unhealthy a retry every 10 seconds - until it
 * passes, the daemon answers every request with "serves nothing" (fail
 * closed).
 *
 * The command line is data from outside, and so are the system's
 * settings: a wrong option or number is reported - the command line with
 * the usage, a setting by its name and what it may be - and the daemon
 * does not start (exit status 2), not a program error. Their strings - the
 * endpoint, the server, the file - are taken only of printable ASCII and
 * within the room for them, which is what the platform layers require of
 * a name for the system (plat.h): anything else is refused here, as data,
 * before it could reach them.
 *
 * What the log says (plat_log: standard error, the Application event log
 * of a Windows service). At the start: every value in use and where it
 * came from; what the start check measured, against the credit claimed;
 * the endpoint. Where the daemon does not start: which of its checks
 * refused, with the numbers, or the call the system refused and the
 * system's error number. While it serves: the first request, a count
 * every hour in which there were requests, every request if asked for;
 * health failures and their end; the NTP server's coming and going. At
 * the end: the counts. A daemon that is silent about a request has not
 * had one: nothing asks it.
 *
 * The context (entd.h): MF_VARS the configuration, where each value came
 * from, the counts of the requests and the times of the periodic tasks;
 * MF_SUB the pool and the digest of the additional input; the arrays of
 * the strings and buffers below.
 */
#include "entd.h"
#include "pool.h"
#include "ntp.h"
#include "proto.h"
#include "entc.h"
#include "plat.h"
#include "noise.h"
#include "hash.h"
#include "cr_int.h"

#define MF_VARS 1
#define MF_SUB  2
#define MF_SOCK 3
#define MF_NTP  4
#define MF_FILE 5
#define MF_REQ  6
#define MF_ANS  7
#define MF_ADD  8
#define MF_CNT  9
#define MF_NQ   10
#define MF_NA   11
#define MF_MSG  12
#define MF_RAW  13
#define MF_SEEN 14             /* what the start check saw (pool.h, POOL_SEEN_...) */
#define MF_TXT  15             /* a setting's text; what the system said to a refused call */
#define MF_NOFF 16             /* each NTP server's last offset (2^-32 s, two's complement) */
#define MF_NDIF 17             /* a server's differences to the others, for the digest */

#define MV_HQ      0
#define MV_RDSEED  1
#define MV_EVERY   2
#define MV_FEED    3
#define MV_SOCKLEN 4
#define MV_NTPLEN  5
#define MV_FILELEN 6
#define MV_MODE    7           /* 0 daemon, 1 raw, 2 get */
#define MV_N       8           /* the N of --raw and --get */
#define MV_TCNT    9           /* when the counters are next due (ms) */
#define MV_TNTP    10
#define MV_TFEED   11
#define MV_TRETRY  12
#define MV_NTPOK   13          /* bit i: the last exchange with NTP server i went well */
#define MV_MSGLEN  14
#define MV_LOGREQ  15          /* 1: every request is logged */
#define MV_FROM    16          /* where each value came from: two bits (FROM_...) per value (ST_...) */
#define MV_CFG     17          /* 1 once the settings and the command line made sense */
#define MV_SERVED  18          /* requests answered with bytes */
#define MV_BYTES   19          /* the bytes of those answers */
#define MV_REFUSED 20          /* requests that got none: not sent in time, not of the protocol, an
                                  unhealthy pool, an answer the client did not take */
#define MV_TSTAT   21          /* when the count of the requests is next due in the log (ms) */
#define MV_STATN   22          /* the requests counted when it was logged last */
#define MV_NTPI    23          /* the NTP server that is asked next */
#define MV_NTPASK  24          /* bit i: NTP server i has been asked at least once */

/* the values of the configuration that have a default, a setting of the
 * system and an option of the command line, and which of the three is in
 * use (MV_FROM) */
#define ST_CREDIT 0u
#define ST_RDSEED 1u
#define ST_EVERY  2u
#define ST_NTP    3u
#define ST_SOCK   4u
#define ST_LOGREQ 5u

#define FROM_DEFAULT 0u
#define FROM_SYSTEM  1u
#define FROM_CMDLINE 2u

#define KS_POOL  0
#define KS_EXTRA 1

#define MODE_DAEMON 0
#define MODE_RAW    1
#define MODE_GET    2

#define ADDLEN  (32u + 64u + 16u)     /* OS random, the extra digest, ticks and time */
#define CNTMAX  32768u
#define MSGMAX  480u
#define TXTMAX  300u
#define NTPMAX  4u             /* NTP servers at most */
#define RAWCHUNK 65536u

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 25, 0,                /* MF_VARS */
    DSC$K_DTYPE_DSC, 2, 0,                /* MF_SUB  */
    DSC$K_DTYPE_BU, 100, 0,               /* MF_SOCK */
    DSC$K_DTYPE_BU, 255, 0,               /* MF_NTP  */
    DSC$K_DTYPE_BU, 100, 0,               /* MF_FILE */
    DSC$K_DTYPE_BU, PROTO_REQLEN, 0,      /* MF_REQ  */
    DSC$K_DTYPE_BU, 1 + ENT_MAXREQ, 0,    /* MF_ANS  */
    DSC$K_DTYPE_BU, ADDLEN, 0,            /* MF_ADD  */
    DSC$K_DTYPE_BU, CNTMAX, 0,            /* MF_CNT  */
    DSC$K_DTYPE_BU, NTP_LEN, 0,           /* MF_NQ   */
    DSC$K_DTYPE_BU, NTP_LEN + 8, 0,       /* MF_NA   */
    DSC$K_DTYPE_BU, MSGMAX, 0,            /* MF_MSG  */
    DSC$K_DTYPE_BU, RAWCHUNK, 0,          /* MF_RAW  */
    DSC$K_DTYPE_LU, POOL_SEEN, 0,         /* MF_SEEN */
    DSC$K_DTYPE_BU, TXTMAX, 0,            /* MF_TXT  */
    DSC$K_DTYPE_QU, NTPMAX, 0,            /* MF_NOFF */
    DSC$K_DTYPE_BU, 8 * NTPMAX, 0         /* MF_NDIF */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* The endpoint's default; what the platform puts before the endpoint's
 * name (the log shows the whole of it: the administrator looks for that);
 * and what the system's settings are called in the log, where there are
 * any. */
#if defined(_WIN32)
static const $DESCRIPTOR(k_defsock, "entropyd");
static const $DESCRIPTOR(k_endpre, "\\\\.\\pipe\\");
static const $DESCRIPTOR(k_system, "registry");
static const $DESCRIPTOR(k_where, "the registry (HKLM\\SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters)");
#elif defined(__APPLE__)
static const $DESCRIPTOR(k_defsock, "/var/run/entropyd.sock");
static const $DESCRIPTOR(k_endpre, "");
static const $DESCRIPTOR(k_system, "settings");
static const $DESCRIPTOR(k_where, "the system's settings");
#else
static const $DESCRIPTOR(k_defsock, "/run/entropyd.sock");
static const $DESCRIPTOR(k_endpre, "");
static const $DESCRIPTOR(k_system, "settings");
static const $DESCRIPTOR(k_where, "the system's settings");
#endif

static struct dsc$descriptor_a g_m;   /* the daemon's context, made by main */

/*
* Function: fld
*
* Description: The array f of the daemon's context.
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
    return cr_fld(&g_m, BLK$K_ENT_MAIN, f);
}

/*
* Function: sub
*
* Description: The sub-context i (KS_...).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       i          size_t    -               IN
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
static struct dsc$descriptor_a *sub(size_t i)
{
    return cr_sub(cr_fld(&g_m, BLK$K_ENT_MAIN, MF_SUB), i);
}

/*
* Function: mv
*
* Description: Variable v (MV_...).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       v          unsigned int  -               IN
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
static uint64_t mv(unsigned int v)
{
    return cr_q(fld(MF_VARS), v);
}

/*
* Function: ms
*
* Description: Sets variable v to x.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       v          unsigned int  -               IN
*       x          uint64_t      -               IN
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
static void ms(unsigned int v, uint64_t x)
{
    cr_qs(fld(MF_VARS), v, x);
}

/*
* Function: str_of
*
* Description: The string in array f of length variable lv as a view in v.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  -               OUT
*       f          unsigned int      -               IN
*       lv         unsigned int      -               IN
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
static void str_of(struct dsc$descriptor *v, unsigned int f, unsigned int lv)
{
    cr_view(v, fld(f), 0, mv(lv));
}

/*
* Function: msg_text
*
* Description: The text s appended to the log message in MF_MSG (cut at its
*              room).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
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
static void msg_text(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    struct dsc64$descriptor v;
    uint64_t n = mv(MV_MSGLEN), i;
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length && n < MSGMAX; i++) cr_bs(fld(MF_MSG), n++, cr_db(&v, i));
    ms(MV_MSGLEN, n);
}

/*
* Function: msg_num
*
* Description: The decimal number v, signed when neg is 1, appended to the
*              message.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          uint64_t  -               IN
*       neg        int       -               IN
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
static void msg_num(uint64_t v, int neg)
{
    const struct dsc$descriptor_a *m = fld(MF_MSG);
    uint64_t n = mv(MV_MSGLEN), div = 1;
    if (neg && n < MSGMAX) cr_bs(m, n++, '-');
    while (v / div >= 10) div *= 10;
    while (div > 0 && n < MSGMAX) {
        cr_bs(m, n++, (unsigned int) ('0' + (v / div) % 10));
        div /= 10;
    }
    ms(MV_MSGLEN, n);
}

/*
* Function: msg_us
*
* Description: A span of time in NTP's units of 2^-32 seconds, signed (two's
*              complement in d), appended to the log message as microseconds
*              with its sign.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       d          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (was in ntp_round; the differences between the servers use it too)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_us(uint64_t d)
{
    int neg = (d >> 63) != 0;
    uint64_t mag = neg ? ~d + 1u : d;
    msg_num((mag >> 32) * 1000000u + (((mag & 0xFFFFFFFFu) * 1000000u) >> 32), neg);
}

/*
* Function: msg_log
*
* Description: The message logged at level, and emptied.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       level      unsigned int  -               IN
*
* Side effects: Through plat_log: changes g_log; writes files, pipes or
*               devices; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_log(unsigned int level)
{
    struct dsc$descriptor v;
    cr_view(&v, fld(MF_MSG), 0, mv(MV_MSGLEN));
    plat_log(level, &v);
    ms(MV_MSGLEN, 0);
}

/*
* Function: say
*
* Description: The text s logged at level as one message.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      unsigned int      -               IN
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Through msg_log: changes g_log; writes files, pipes or devices;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void say(unsigned int level, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    ms(MV_MSGLEN, 0);
    msg_text(s);
    msg_log(level);
}

/*
* Function: msg_why
*
* Description: What the system said to the call it refused last (plat_error),
*              appended to the log message behind ": " - nothing where no call
*              was refused. For a message that reports a failure of the
*              platform layer: "could not be opened" alone leaves the
*              administrator guessing.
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
*   2026-12-23  Bruli       Claude       New (the log says which call the system refused)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_why(void)
{
    static const $DESCRIPTOR(k_sep, ": ");
    struct dsc64$descriptor room;
    struct dsc$descriptor said;
    uint64_t n;
    cr_view64(&room, fld(MF_TXT), 0, TXTMAX);
    n = plat_error(&room);
    if (n > 0) {
        cr_view(&said, fld(MF_TXT), 0, n);
        msg_text(&k_sep);
        msg_text(&said);
    }
}

/*
* Function: msg_endpoint
*
* Description: The endpoint as the system knows it - what the platform puts
*              before the name, and the name - appended to the log message.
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
*   2026-12-23  Bruli       Claude       New (the log names the endpoint)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_endpoint(void)
{
    struct dsc$descriptor sock;
    str_of(&sock, MF_SOCK, MV_SOCKLEN);
    msg_text(&k_endpre);
    msg_text(&sock);
}

/*
* Function: from
*
* Description: Notes that the value s (ST_...) of the configuration now comes
*              from w (FROM_...).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       s          unsigned int  -               IN
*       w          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the log says where each value came from)
*
* Copyright: (C) Bruli, 2026
*
*/
static void from(unsigned int s, unsigned int w)
{
    ms(MV_FROM, (mv(MV_FROM) & ~((uint64_t) 3 << (2u * s))) | ((uint64_t) w << (2u * s)));
}

/*
* Function: msg_from
*
* Description: Where the value s (ST_...) came from, in brackets, appended to
*              the log message: the default, the system's settings, the command
*              line.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       s          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the log says where each value came from)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_from(unsigned int s)
{
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(k_default, "default");
    static const $DESCRIPTOR(k_cmdline, "command line");
    unsigned int w = (unsigned int) ((mv(MV_FROM) >> (2u * s)) & 3u);
    msg_text(&k_open);
    msg_text(w == FROM_CMDLINE ? &k_cmdline : w == FROM_SYSTEM ? &k_system : &k_default);
    msg_text(&k_close);
}

/*
* Function: msg_counts
*
* Description: The counts of the requests and of the pool, appended to the log
*              message: served and their bytes, refused, reseeds, health
*              failures. The pool must exist.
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
*   2026-12-23  Bruli       Claude       New (the count of the requests, every hour and at the end)
*
* Copyright: (C) Bruli, 2026
*
*/
static void msg_counts(void)
{
    static const $DESCRIPTOR(k_served, "requests served ");
    static const $DESCRIPTOR(k_bytes, " (");
    static const $DESCRIPTOR(k_refused, " bytes), refused ");
    static const $DESCRIPTOR(k_rs, ", reseeds ");
    static const $DESCRIPTOR(k_fl, ", health failures ");
    msg_text(&k_served);
    msg_num(mv(MV_SERVED), 0);
    msg_text(&k_bytes);
    msg_num(mv(MV_BYTES), 0);
    msg_text(&k_refused);
    msg_num(mv(MV_REFUSED), 0);
    msg_text(&k_rs);
    msg_num(pool_stat(sub(KS_POOL), POOL_RESEEDS), 0);
    msg_text(&k_fl);
    msg_num(pool_stat(sub(KS_POOL), POOL_FAILURES), 0);
}

/*
* Function: is_opt
*
* Description: 1 if the argument a (a view of the system's string) is the
*              option text o.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc64$descriptor *  const           IN
*       o          dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a or o are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_opt(const struct dsc64$descriptor *a, const struct dsc$descriptor *o)
{
    DSC64_IN(a);
    DSC_IN(o);
    struct dsc64$descriptor v;
    dsc64_of(&v, o);
    return dsc64_eq(a, &v);
}

/*
* Function: num_of
*
* Description: The decimal number of the argument a, 0 if it is not one, has
*              more than 9 digits, or exceeds max - none of the numbers of the
*              command line may be 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc64$descriptor *  const           IN
*       max        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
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
static uint64_t num_of(const struct dsc64$descriptor *a, uint64_t max)
{
    DSC64_IN(a);
    uint64_t n = cr_dspan(a, 0, 0), v = 0, i;
    int ok = n >= 1 && n <= 9;
    for (i = 0; ok && i < n; i++) {
        ok = cr_db(a, i) >= '0' && cr_db(a, i) <= '9';
        v = v * 10 + (cr_db(a, i) - '0');
    }
    return ok && v <= max ? v : 0;
}

/*
* Function: keep
*
* Description: The argument a copied into array f (of room max), its length
*              into variable lv; 0 if it is empty, too long, or holds a byte
*              that is not printable ASCII (32 .. 126).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc64$descriptor *  const           IN
*       f          unsigned int        -               IN
*       lv         unsigned int        -               IN
*       max        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a is not a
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
static int keep(const struct dsc64$descriptor *a, unsigned int f, unsigned int lv, uint64_t max)
{
    DSC64_IN(a);
    uint64_t n = cr_dspan(a, 0, 0), i;
    int ok = n >= 1 && n <= max;
    for (i = 0; ok && i < n; i++) ok = cr_db(a, i) >= 32 && cr_db(a, i) <= 126;
    if (ok) {
        cr_in(fld(f), 0, a, 0, n);
        ms(lv, n);
    }
    return ok;
}

/*
* Function: ntp_list_ok
*
* Description: The list of NTP servers in MF_NTP (keep has taken it: printable
*              ASCII, 255 characters at most): 1 if it is one to four names,
*              separated by single semicolons, none empty and none with a blank
*              - a host's name has none, and "a; b" would ask the resolver for
*              " b". 0 if not.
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
*   2026-12-23  Bruli       Claude       New (up to four NTP servers)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ntp_list_ok(void)
{
    const struct dsc$descriptor_a *list = fld(MF_NTP);
    uint64_t n = mv(MV_NTPLEN), i, run = 0;
    unsigned int names = 1;
    int ok = n >= 1;
    for (i = 0; i < n; i++) {
        if (cr_b(list, i) == ';') {
            ok = ok && run > 0;
            names++;
            run = 0;
        } else {
            ok = ok && cr_b(list, i) != ' ';
            run++;
        }
    }
    return ok && run > 0 && names <= NTPMAX;
}

/*
* Function: ntp_count
*
* Description: The number of NTP servers in the list (MF_NTP, checked by
*              ntp_list_ok): one more than its semicolons; 0 for no list.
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
*   2026-12-23  Bruli       Claude       New (up to four NTP servers)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int ntp_count(void)
{
    const struct dsc$descriptor_a *list = fld(MF_NTP);
    uint64_t n = mv(MV_NTPLEN), i;
    unsigned int names = n > 0;
    for (i = 0; i < n; i++) names += cr_b(list, i) == ';';
    return names;
}

/*
* Function: ntp_host
*
* Description: The name of NTP server i (0 .. ntp_count() - 1) as the view v of
*              its part of the list: from behind semicolon i - 1 to semicolon
*              i.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       i          unsigned int      -               IN
*       v          dsc$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (up to four NTP servers)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ntp_host(unsigned int i, struct dsc$descriptor *v)
{
    const struct dsc$descriptor_a *list = fld(MF_NTP);
    uint64_t n = mv(MV_NTPLEN), j, start = 0, end = n;
    unsigned int semi = 0;
    for (j = 0; j < n; j++) {
        if (cr_b(list, j) == ';') {
            if (semi < i) start = j + 1;
            if (semi == i) end = j;
            semi++;
        }
    }
    cr_view(v, list, start, end - start);
}

/*
* Function: defaults
*
* Description: The configuration as it is built in: one bit credited per
*              sample, RDSEED used, a reseed before every request, the
*              platform's endpoint, no NTP server, the requests not logged one
*              by one. The context is new and all zero: only what is not zero
*              is set.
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
*   2026-12-23  Bruli       Claude       New (was the first lines of parse: the settings come between)
*
* Copyright: (C) Bruli, 2026
*
*/
static void defaults(void)
{
    struct dsc64$descriptor a;
    ms(MV_HQ, 4);
    ms(MV_RDSEED, 1);
    ms(MV_EVERY, 1);
    dsc64_of(&a, &k_defsock);
    (void) keep(&a, MF_SOCK, MV_SOCKLEN, 100);
}

/*
* Function: setting
*
* Description: The setting name as the system keeps it (plat_setting), its text
*              into MF_TXT and v a view of it. What plat_setting returned: the
*              length, 0 for no such setting, PLAT_SETTING_BAD for one that is
*              there and is not a number or a string that fits - v is empty
*              then, which no setting can be, so the caller's check of the text
*              refuses it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc$descriptor *    const           IN
*       v          dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Through plat_setting: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t setting(const struct dsc$descriptor *name, struct dsc64$descriptor *v)
{
    DSC_IN(name);
    struct dsc64$descriptor room;
    uint64_t n;
    cr_view64(&room, fld(MF_TXT), 0, TXTMAX);
    n = plat_setting(name, &room);
    cr_view64(v, fld(MF_TXT), 0, n == PLAT_SETTING_BAD ? 0 : n);
    return n;
}

/*
* Function: bad_setting
*
* Description: Logs that the setting name is not what it may be - may says that
*              -, with what the system said where it could not be read at all
*              (unreadable 1). A setting that is there is meant: the daemon
*              does not start on its default in place of a value it could not
*              make sense of.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       name        dsc$descriptor *  const           IN
*       may         dsc$descriptor *  const           IN
*       unreadable  int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or may
*               are not a valid descriptor.
*               Through msg_log: changes g_log; writes files, pipes or devices;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
static void bad_setting(const struct dsc$descriptor *name, const struct dsc$descriptor *may, int unreadable)
{
    DSC_IN(name);
    DSC_IN(may);
    static const $DESCRIPTOR(k_the, "the setting ");
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_must, " must be ");
    static const $DESCRIPTOR(k_isnot, " and is not");
    static const $DESCRIPTOR(k_unread, " and could not be read as that");
    static const $DESCRIPTOR(k_no, ": not starting");
    ms(MV_MSGLEN, 0);
    msg_text(&k_the);
    msg_text(name);
    msg_text(&k_in);
    msg_text(&k_where);
    msg_text(&k_must);
    msg_text(may);
    msg_text(unreadable ? &k_unread : &k_isnot);
    if (unreadable) msg_why();
    msg_text(&k_no);
    msg_log(PLAT_ERROR);
}

/*
* Function: set_num
*
* Description: The setting name, a number from 1 to max, into variable var as
*              the value s (ST_...) of the configuration. 1 if there is no such
*              setting (the variable is left) or it is such a number; 0,
*              logged, if it is anything else.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*       s          unsigned int      -               IN
*       var        unsigned int      -               IN
*       max        uint64_t          -               IN
*       may        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or may
*               are not a valid descriptor.
*               Through bad_setting, setting: changes g_err_call, g_err_no and
*               g_log; writes files, pipes or devices; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_num(const struct dsc$descriptor *name, unsigned int s, unsigned int var, uint64_t max,
                   const struct dsc$descriptor *may)
{
    DSC_IN(name);
    DSC_IN(may);
    struct dsc64$descriptor v;
    uint64_t n = setting(name, &v), x = 0;
    int ok = 1;
    if (n != 0) {
        x = num_of(&v, max);
        ok = x != 0;
        if (ok) {
            ms(var, x);
            from(s, FROM_SYSTEM);
        } else {
            bad_setting(name, may, n == PLAT_SETTING_BAD);
        }
    }
    return ok;
}

/*
* Function: set_flag
*
* Description: The setting name, 0 or 1, into variable var as the value s
*              (ST_...) of the configuration. 1 if there is no such setting or
*              it is 0 or 1; 0, logged, if it is anything else.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*       s          unsigned int      -               IN
*       var        unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Through bad_setting, setting: changes g_err_call, g_err_no and
*               g_log; writes files, pipes or devices; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_flag(const struct dsc$descriptor *name, unsigned int s, unsigned int var)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_may, "0 or 1");
    struct dsc64$descriptor v;
    uint64_t n = setting(name, &v);
    int ok = n == 0 || (n == 1 && (cr_db(&v, 0) == '0' || cr_db(&v, 0) == '1'));
    if (ok && n != 0) {
        ms(var, cr_db(&v, 0) == '1');
        from(s, FROM_SYSTEM);
    }
    if (!ok) bad_setting(name, &k_may, n == PLAT_SETTING_BAD);
    return ok;
}

/*
* Function: set_str
*
* Description: The setting name, a string of printable ASCII of up to max
*              characters, into array f with its length in variable lv, as the
*              value s (ST_...) of the configuration. 1 if there is no such
*              setting or it is such a string; 0, logged, if it is anything
*              else.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name       dsc$descriptor *  const           IN
*       s          unsigned int      -               IN
*       f          unsigned int      -               IN
*       lv         unsigned int      -               IN
*       max        uint64_t          -               IN
*       may        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or may
*               are not a valid descriptor.
*               Through bad_setting, setting: changes g_err_call, g_err_no and
*               g_log; writes files, pipes or devices; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_str(const struct dsc$descriptor *name, unsigned int s, unsigned int f, unsigned int lv, uint64_t max,
                   const struct dsc$descriptor *may)
{
    DSC_IN(name);
    DSC_IN(may);
    struct dsc64$descriptor v;
    uint64_t n = setting(name, &v);
    int ok = n == 0 || keep(&v, f, lv, max);
    if (ok && n != 0) from(s, FROM_SYSTEM);
    if (!ok) bad_setting(name, may, n == PLAT_SETTING_BAD);
    return ok;
}

/*
* Function: settings
*
* Description: The settings the system keeps for the daemon (entropyd.c's head
*              comment) laid over the defaults: Credit, Rdseed, ReseedEvery,
*              NtpServer, Pipe (the endpoint: only Windows has settings) and
*              LogRequests. Each is read, whatever the one before it was, so
*              that the log names every one that is wrong. 1 if all that are
*              there make sense, 0 if one does not.
*
* Parameters:
*
*       None
*
* Side effects: Through bad_setting, set_flag, set_num, set_str: changes
*               g_err_call, g_err_no and g_log; writes files, pipes or devices;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings the system keeps, read at every start)
*   2026-12-23  Bruli       Claude       NtpServer: up to four servers, separated by semicolons
*
* Copyright: (C) Bruli, 2026
*
*/
static int settings(void)
{
    static const $DESCRIPTOR(s_credit, "Credit");
    static const $DESCRIPTOR(s_rdseed, "Rdseed");
    static const $DESCRIPTOR(s_every, "ReseedEvery");
    static const $DESCRIPTOR(s_ntp, "NtpServer");
    static const $DESCRIPTOR(s_sock, "Pipe");
    static const $DESCRIPTOR(s_logreq, "LogRequests");
    static const $DESCRIPTOR(m_credit, "a number from 1 to 30");
    static const $DESCRIPTOR(m_every, "a number from 1 to 65536");
    static const $DESCRIPTOR(m_ntp, "one to four hosts' names or addresses, separated by semicolons, without blanks, 255 "
                                    "characters at most");
    static const $DESCRIPTOR(m_sock, "a name of 1 to 100 printable ASCII characters");
    int ok = set_num(&s_credit, ST_CREDIT, MV_HQ, 30, &m_credit);
    ok = set_flag(&s_rdseed, ST_RDSEED, MV_RDSEED) && ok;
    ok = set_num(&s_every, ST_EVERY, MV_EVERY, 65536, &m_every) && ok;
    if (!set_str(&s_ntp, ST_NTP, MF_NTP, MV_NTPLEN, 255, &m_ntp)) {
        ok = 0;
    } else if (mv(MV_NTPLEN) > 0 && !ntp_list_ok()) {
        bad_setting(&s_ntp, &m_ntp, 0);
        ok = 0;
    }
    ok = set_str(&s_sock, ST_SOCK, MF_SOCK, MV_SOCKLEN, 100, &m_sock) && ok;
    ok = set_flag(&s_logreq, ST_LOGREQ, MV_LOGREQ) && ok;
    return ok;
}

/*
* Function: parse
*
* Description: The command line laid over the configuration (entropyd.c's head
*              comment): argv's strings, from the system, each read through a
*              view. 1 if it makes sense, 0 if not (the caller prints the
*              usage).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       int       -               IN
*       argv       char **   -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       Laid over the settings; --rdseed, --no-ntp, --log-requests and its no
*   2026-12-23  Bruli       Claude       --ntp: up to four servers, separated by semicolons
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse(int argc, char **argv)
{
    static const $DESCRIPTOR(o_socket, "--socket");
    static const $DESCRIPTOR(o_credit, "--credit");
    static const $DESCRIPTOR(o_rdseed, "--rdseed");
    static const $DESCRIPTOR(o_nordseed, "--no-rdseed");
    static const $DESCRIPTOR(o_every, "--reseed-every");
    static const $DESCRIPTOR(o_ntp, "--ntp");
    static const $DESCRIPTOR(o_nontp, "--no-ntp");
    static const $DESCRIPTOR(o_logreq, "--log-requests");
    static const $DESCRIPTOR(o_nologreq, "--no-log-requests");
    static const $DESCRIPTOR(o_feed, "--feed-kernel");
    static const $DESCRIPTOR(o_raw, "--raw");
    static const $DESCRIPTOR(o_get, "--get");
    struct dsc64$descriptor a, b, c;
    int i = 1, ok = 1;
    while (ok && i < argc) {
        dsc64_from_z(&a, argv[i]);
        dsc64_from_z(&b, argv[i + 1 < argc ? i + 1 : i]);
        dsc64_from_z(&c, argv[i + 2 < argc ? i + 2 : i]);
        if (is_opt(&a, &o_rdseed) || is_opt(&a, &o_nordseed)) {
            ms(MV_RDSEED, is_opt(&a, &o_rdseed));
            from(ST_RDSEED, FROM_CMDLINE);
            i += 1;
        } else if (is_opt(&a, &o_logreq) || is_opt(&a, &o_nologreq)) {
            ms(MV_LOGREQ, is_opt(&a, &o_logreq));
            from(ST_LOGREQ, FROM_CMDLINE);
            i += 1;
        } else if (is_opt(&a, &o_nontp)) {
            ms(MV_NTPLEN, 0);
            from(ST_NTP, FROM_CMDLINE);
            i += 1;
        } else if (is_opt(&a, &o_feed)) {
            ms(MV_FEED, 1);
            i += 1;
        } else if (i + 1 >= argc) {
            ok = 0;
        } else if (is_opt(&a, &o_socket)) {
            ok = keep(&b, MF_SOCK, MV_SOCKLEN, 100);
            from(ST_SOCK, FROM_CMDLINE);
            i += 2;
        } else if (is_opt(&a, &o_credit)) {
            ms(MV_HQ, num_of(&b, 30));
            from(ST_CREDIT, FROM_CMDLINE);
            ok = mv(MV_HQ) != 0;
            i += 2;
        } else if (is_opt(&a, &o_every)) {
            ms(MV_EVERY, num_of(&b, 65536));
            from(ST_EVERY, FROM_CMDLINE);
            ok = mv(MV_EVERY) != 0;
            i += 2;
        } else if (is_opt(&a, &o_ntp)) {
            ok = keep(&b, MF_NTP, MV_NTPLEN, 255) && ntp_list_ok();
            from(ST_NTP, FROM_CMDLINE);
            i += 2;
        } else if (is_opt(&a, &o_get)) {
            ms(MV_MODE, MODE_GET);
            ms(MV_N, num_of(&b, ENT_MAXREQ));
            ok = mv(MV_N) != 0;
            i += 2;
        } else if (is_opt(&a, &o_raw) && i + 2 < argc) {
            ms(MV_MODE, MODE_RAW);
            ms(MV_N, num_of(&b, 100000000));
            ok = mv(MV_N) != 0 && keep(&c, MF_FILE, MV_FILELEN, 100);
            i += 3;
        } else {
            ok = 0;
        }
    }
    return ok;
}

/*
* Function: usage
*
* Description: The usage, to the log (standard error).
*
* Parameters:
*
*       None
*
* Side effects: Through say: changes g_log; writes files, pipes or devices;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       --rdseed, --no-ntp, --log-requests and --no-log-requests
*   2026-12-23  Bruli       Claude       --ntp takes up to four servers
*
* Copyright: (C) Bruli, 2026
*
*/
static void usage(void)
{
    static const $DESCRIPTOR(u1, "usage: entropyd [--socket PATH] [--credit Q] [--rdseed | --no-rdseed] "
                                 "[--reseed-every N] [--ntp HOST[;HOST...] | --no-ntp] [--log-requests | --no-log-requests] "
                                 "[--feed-kernel]");
    static const $DESCRIPTOR(u2, "       entropyd --raw N FILE      raw jitter samples for the entropy assessment");
    static const $DESCRIPTOR(u3, "       entropyd --get N [--socket PATH]   N random bytes (1 .. 4096) as hex");
    say(PLAT_ERROR, &u1);
    say(PLAT_ERROR, &u2);
    say(PLAT_ERROR, &u3);
}

/*
* Function: run_raw
*
* Description: --raw: N raw samples of a jitter source into the file, in chunks
*              of 64 KiB. 0 if all were written, 1 if not.
*
* Parameters:
*
*       None
*
* Side effects: Through plat_write_file, say: changes g_log; writes files,
*               pipes or devices; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_raw(void)
{
    static const $DESCRIPTOR(k_fail, "the raw samples could not be written");
    CR$CONTEXT(n);
    struct dsc64$descriptor chunk;
    struct dsc$descriptor file;
    uint64_t left = mv(MV_N), k;
    unsigned int st = noise_new(&n, (unsigned int) mv(MV_HQ));
    str_of(&file, MF_FILE, MV_FILELEN);
    k = 0;
    while (st == SS$_NORMAL && left > 0) {
        cr_view64(&chunk, fld(MF_RAW), 0, left < RAWCHUNK ? left : RAWCHUNK);
        noise_raw(&n, &chunk);
        st = plat_write_file(&file, &chunk, k > 0);
        left -= cr_dspan(&chunk, 0, 0);
        k++;
    }
    if (!cr_ctx_empty(&n)) noise_free(&n);
    if (st != SS$_NORMAL) say(PLAT_ERROR, &k_fail);
    return st == SS$_NORMAL ? 0 : 1;
}

/*
* Function: run_get
*
* Description: --get: N random bytes from the daemon (into MF_ANS), as hex and a line
*              end (built in MF_RAW) on standard output; both wiped after.
*              Where the daemon gave none, the log says at which endpoint it
*              was asked and why there are none: what it answered, that it did
*              not, or the call the system refused. 0 on success, 1 if the
*              daemon gave nothing.
*
* Parameters:
*
*       None
*
* Side effects: Through entc_get, msg_log, plat_stdout: changes g_answered,
*               g_client, g_conn, g_err_call, g_err_no, g_event, g_log and
*               g_server; writes files, pipes or devices; opens or creates
*               files; sends on the network; writes the Event Log; signals
*               events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The log says at which endpoint and why there are no bytes
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_get(void)
{
    static const $DESCRIPTOR(k_fail, "no random bytes from the daemon at ");
    static const $DESCRIPTOR(k_unhealthy, ": it serves nothing now - its jitter source failed a health test (its log "
                                          "says more)");
    static const $DESCRIPTOR(k_badreq, ": it refused the request as not of its protocol");
    static const $DESCRIPTOR(k_timeout, ": no answer within five seconds");
    static const $DESCRIPTOR(k_system, ": the connection failed");
    static const $DESCRIPTOR(k_hex, "0123456789abcdef");
    struct dsc64$descriptor out, hex, digits;
    struct dsc$descriptor sock;
    uint64_t n = mv(MV_N), i;
    unsigned int st;
    str_of(&sock, MF_SOCK, MV_SOCKLEN);
    cr_view64(&out, fld(MF_ANS), 0, n);
    st = entc_get(&sock, &out);
    if (st == SS$_NORMAL) {
        dsc64_of(&digits, &k_hex);
        for (i = 0; i < n; i++) {
            cr_bs(fld(MF_RAW), 2 * i, cr_db(&digits, cr_b(fld(MF_ANS), i) >> 4));
            cr_bs(fld(MF_RAW), 2 * i + 1, cr_db(&digits, cr_b(fld(MF_ANS), i) & 15u));
        }
        cr_bs(fld(MF_RAW), 2 * n, '\n');
        cr_view64(&hex, fld(MF_RAW), 0, 2 * n + 1);
        plat_stdout(&hex);
    } else {
        ms(MV_MSGLEN, 0);
        msg_text(&k_fail);
        msg_endpoint();
        msg_text(st == ENT$_UNHEALTHY ? &k_unhealthy : st == ENT$_BADREQ ? &k_badreq
                 : st == ENT$_TIMEOUT ? &k_timeout : &k_system);
        if (st == ENT$_SYSERR) msg_why();
        msg_log(PLAT_ERROR);
    }
    cr_wipe(fld(MF_ANS));
    cr_wipe(fld(MF_RAW));
    return st == SS$_NORMAL ? 0 : 1;
}

/*
* Function: addin
*
* Description: The additional input of a request or a retry into MF_ADD, as the
*              view v: 32 bytes of the operating system's generator (zeros if
*              it failed - nothing is credited to them), the digest of what was
*              gathered since the last one (counters, NTP; the digest starts
*              again), the cycle counter and the wall clock.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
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
static void addin(struct dsc64$descriptor *v)
{
    const struct dsc$descriptor_a *ad = fld(MF_ADD);
    struct dsc64$descriptor os;
    struct dsc$descriptor dg;
    cr_view64(v, ad, 0, ADDLEN);
    cr_view64(&os, ad, 0, 32);
    (void) plat_os_random(&os);
    cr_view(&dg, ad, 32, 64);
    hash_end(sub(KS_EXTRA), &dg);
    cr_sbe64(ad, 96, noise_ticks());
    cr_sbe64(ad, 104, plat_ntp_now());
}

/*
* Function: gather
*
* Description: The bytes of array f from 0 to n into the digest of additional
*              input, and the cycle counter behind them.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          unsigned int  -               IN
*       n          uint64_t      -               IN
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
static void gather(unsigned int f, uint64_t n)
{
    struct dsc64$descriptor v;
    cr_view64(&v, fld(f), 0, n);
    hash_add(sub(KS_EXTRA), &v);
    cr_sbe64(fld(MF_ADD), 96, noise_ticks());
    cr_view64(&v, fld(MF_ADD), 96, 8);
    hash_add(sub(KS_EXTRA), &v);
}

static const $DESCRIPTOR(k_noisefail, "the jitter source failed its health tests: serving nothing until it passes again");

/*
* Function: noise_failed
*
* Description: A health failure of the jitter source: logged, and its retry set
*              10 seconds ahead - the pause health.h asks for before the start-
*              up test runs again.
*
* Parameters:
*
*       None
*
* Side effects: Through say: changes g_log; writes files, pipes or devices;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void noise_failed(void)
{
    say(PLAT_ERROR, &k_noisefail);
    ms(MV_TRETRY, plat_mono_ms() + 10000);
}

/*
* Function: serve_one
*
* Description: One request (proto.h): read within a second; a request not of
*              the protocol answered with status 2; with the pool unhealthy,
*              status 1; else the bytes, from the pool with fresh additional
*              input. Counted - served with its bytes, or refused, which is
*              also a request that did not come in time and an answer that
*              could not be written. Logged: the first request served, always -
*              the sign that something uses the daemon; every request, served
*              or not, when asked for (--log-requests); with the client's
*              process id where the system tells it, which it is asked only for
*              a line that is written.
*
* Parameters:
*
*       None
*
* Side effects: Through msg_log, noise_failed, plat_conn_read, plat_conn_write:
*               changes g_answered, g_err_call, g_err_no and g_log; writes
*               files, pipes or devices; writes the Event Log; signals events
*               or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       Requests counted; the first one logged, every one if asked for
*
* Copyright: (C) Bruli, 2026
*
*/
static void serve_one(void)
{
    static const $DESCRIPTOR(k_first, "first request served: ");
    static const $DESCRIPTOR(k_served, "request served: ");
    static const $DESCRIPTOR(k_bytes, " bytes");
    static const $DESCRIPTOR(k_none, "a client connected and sent no request within a second");
    static const $DESCRIPTOR(k_badreq, "request refused: not of the protocol");
    static const $DESCRIPTOR(k_unhealthy, "request refused: the jitter source is unhealthy");
    static const $DESCRIPTOR(k_lost, "the answer to a request could not be written");
    static const $DESCRIPTOR(k_pid, " - the client is process ");
    const struct dsc$descriptor *refused = &k_none;
    struct dsc64$descriptor req, ans, out, add;
    uint64_t pid;
    uint32_t n = 0;
    unsigned int st;
    int served = 0;
    cr_view64(&req, fld(MF_REQ), 0, PROTO_REQLEN);
    if (plat_conn_read(&req, 1000) == SS$_NORMAL) {
        n = proto_parse(&req);
        refused = n == 0 ? &k_badreq : &k_unhealthy;
        cr_bs(fld(MF_ANS), 0, n == 0 ? PROTO_BADREQ : PROTO_UNHEALTHY);
        cr_view64(&ans, fld(MF_ANS), 0, 1);
        if (n != 0 && pool_healthy(sub(KS_POOL))) {
            addin(&add);
            cr_view64(&out, fld(MF_ANS), 1, n);
            st = pool_get(sub(KS_POOL), &out, &add);
            if (st == SS$_NORMAL) {
                cr_bs(fld(MF_ANS), 0, PROTO_OK);
                cr_view64(&ans, fld(MF_ANS), 0, 1u + n);
                served = 1;
            } else {
                noise_failed();
            }
        }
        if (plat_conn_write(&ans) != SS$_NORMAL) {
            served = 0;
            refused = &k_lost;
        }
        cr_wipe(fld(MF_ANS));
    }
    ms(served ? MV_SERVED : MV_REFUSED, mv(served ? MV_SERVED : MV_REFUSED) + 1);
    if (served) ms(MV_BYTES, mv(MV_BYTES) + n);
    if (mv(MV_LOGREQ) || (served && mv(MV_SERVED) == 1)) {
        ms(MV_MSGLEN, 0);
        if (served) {
            msg_text(mv(MV_SERVED) == 1 ? &k_first : &k_served);
            msg_num(n, 0);
            msg_text(&k_bytes);
        } else {
            msg_text(refused);
        }
        pid = plat_conn_peer();
        if (pid != 0) {
            msg_text(&k_pid);
            msg_num(pid, 0);
        }
        msg_log(served ? PLAT_INFO : PLAT_WARN);
    }
}

/*
* Function: ntp_round
*
* Description: One NTP exchange, with the server whose turn it is (MV_NTPI; the
*              next call takes the next): the transmit timestamp the wall clock
*              with its low 32 bits from the operating system's generator (RFC
*              4330, 5); the answer checked (ntp.h); a good one - the packet,
*              its arrival - into the digest of additional input, and behind it
*              this server's offset less the last offset of each other server
*              that answers: what the servers disagree by, which moves with
*              each one's path through the network. The offset is reckoned from
*              the time the request was sent, not from the timestamp in it,
*              whose low bits are random. All of it mixed in, none of it
*              credited (ntp.h says why). The subtraction is done unsigned: the
*              offsets come from timestamps a server sent, and a hostile one
*              must not be able to make it overflow. A server's change between
*              good and bad is logged, with its name: the stratum, the offset
*              in microseconds, and the differences to the others.
*
* Parameters:
*
*       None
*
* Side effects: Through msg_log, plat_ntp_exchange: changes g_log; writes
*               files, pipes or devices; sends on the network; writes the Event
*               Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       Up to four servers in turn; their differences to each other mixed in too
*   2026-12-23  Bruli       Claude       The offset from the time really sent: the random low bits were in it
*
* Copyright: (C) Bruli, 2026
*
*/
static void ntp_round(void)
{
    static const $DESCRIPTOR(k_server, "NTP server ");
    static const $DESCRIPTOR(k_ok, ": stratum ");
    static const $DESCRIPTOR(k_off, ", offset ");
    static const $DESCRIPTOR(k_us, " microseconds");
    static const $DESCRIPTOR(k_differs, "; its difference to the other servers' offsets, mixed in as well: ");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(k_bad, ": no usable answer (its offset is left out until there is one)");
    const struct dsc$descriptor_a *offs = fld(MF_NOFF), *difs = fld(MF_NDIF);
    struct dsc64$descriptor q, a, a48, r;
    struct dsc$descriptor host;
    uint64_t sent, t1, t4, off, was = mv(MV_NTPOK), asked = mv(MV_NTPASK);
    unsigned int i = (unsigned int) mv(MV_NTPI), k, others = 0;
    unsigned int st;
    cr_view64(&r, fld(MF_ADD), 96, 4);
    (void) plat_os_random(&r);
    /* The timestamp in the request has random low bits, so that only who
     * saw the request can answer it; the offset is reckoned from the time
     * the request was really sent. Until 2026-12-23 it was reckoned from
     * the timestamp in the request, and so was off by up to half a second
     * either way - by half of those random bits, which told nothing about
     * the server's clock and drowned what two servers differ by. */
    sent = plat_ntp_now();
    t1 = (sent & 0xFFFFFFFF00000000ull) | cr_be32(fld(MF_ADD), 96);
    cr_view64(&q, fld(MF_NQ), 0, NTP_LEN);
    cr_view64(&a, fld(MF_NA), 0, NTP_LEN + 8);
    cr_view64(&a48, fld(MF_NA), 0, NTP_LEN);
    ntp_request(t1, &q);
    ntp_host(i, &host);
    st = plat_ntp_exchange(&host, &q, &a, 2000);
    if (st == SS$_NORMAL) st = ntp_check(&a48, t1);
    ms(MV_MSGLEN, 0);
    msg_text(&k_server);
    msg_text(&host);
    if (st == SS$_NORMAL) {
        t4 = cr_be64(fld(MF_NA), NTP_LEN);
        off = (uint64_t) ntp_offset(&a48, sent, t4);
        gather(MF_NA, NTP_LEN + 8);
        msg_text(&k_ok);
        msg_num(ntp_stratum(&a48), 0);
        msg_text(&k_off);
        msg_us(off);
        msg_text(&k_us);
        for (k = 0; k < NTPMAX; k++) {
            if (k != i && ((was >> k) & 1u) != 0) {
                cr_sbe64(difs, 8u * others, off - cr_q(offs, k));
                msg_text(others == 0 ? &k_differs : &k_comma);
                msg_us(off - cr_q(offs, k));
                others++;
            }
        }
        if (others > 0) {
            gather(MF_NDIF, 8u * others);
            msg_text(&k_us);
        }
        cr_qs(offs, i, off);
        if (((was >> i) & 1u) == 0) msg_log(PLAT_INFO);
        ms(MV_NTPOK, was | ((uint64_t) 1 << i));
    } else {
        msg_text(&k_bad);
        if (((was >> i) & 1u) != 0 || ((asked >> i) & 1u) == 0) msg_log(PLAT_WARN);
        ms(MV_NTPOK, was & ~((uint64_t) 1 << i));
    }
    ms(MV_MSGLEN, 0);
    ms(MV_NTPASK, asked | ((uint64_t) 1 << i));
    ms(MV_NTPI, (i + 1u) % ntp_count());
}

/*
* Function: periodic
*
* Description: The periodic tasks that are due at now (milliseconds): the
*              counters (every 10 s), an NTP exchange (when servers are set:
*              one server after the other without a pause until each has been
*              asked once, then one every 64 s divided by their number, so that
*              each is asked every 64 s), the kernel's feed (60 s, when asked
*              for and the pool is healthy; a health failure there is logged as
*              at a request), the retry of an unhealthy pool (10 s after the
*              failure, then every 10 s), the count of the requests into the
*              log (every hour in which there were requests).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       now        uint64_t  -               IN
*
* Side effects: Through msg_log, noise_failed, ntp_round, plat_counters,
*               plat_feed_kernel, say: changes g_log; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The count of the requests, every hour in which there were any
*   2026-12-23  Bruli       Claude       Each NTP server asked once at the start, then each every 64 seconds
*
* Copyright: (C) Bruli, 2026
*
*/
static void periodic(uint64_t now)
{
    static const $DESCRIPTOR(k_back, "the jitter source passed its start-up test again: serving");
    static const $DESCRIPTOR(k_feedfail, "the kernel's pool could not be fed (Linux: CAP_SYS_ADMIN needed)");
    static const $DESCRIPTOR(k_since, "since the start: ");
    struct dsc64$descriptor v, add;
    uint64_t n;
    unsigned int st;
    if (now >= mv(MV_TCNT)) {
        cr_view64(&v, fld(MF_CNT), 0, CNTMAX);
        n = plat_counters(&v);
        if (n > 0) gather(MF_CNT, n);
        ms(MV_TCNT, now + 10000);
    }
    if (mv(MV_NTPLEN) > 0 && now >= mv(MV_TNTP)) {
        ntp_round();
        /* MV_NTPI is the next server's turn: 0 again once all were asked */
        if ((mv(MV_NTPASK) >> mv(MV_NTPI)) & 1u) ms(MV_TNTP, now + 64000 / ntp_count());
    }
    if (mv(MV_FEED) && pool_healthy(sub(KS_POOL)) && now >= mv(MV_TFEED)) {
        cr_view64(&v, fld(MF_ANS), 1, NOISE_BLOCK);
        st = pool_block(sub(KS_POOL), &v);
        if (st == SS$_NORMAL && plat_feed_kernel(&v, 256) != SS$_NORMAL) {
            say(PLAT_WARN, &k_feedfail);
            ms(MV_FEED, 0);
        }
        if (st != SS$_NORMAL) noise_failed();
        cr_wipe(fld(MF_ANS));
        ms(MV_TFEED, now + 60000);
    }
    if (!pool_healthy(sub(KS_POOL)) && now >= mv(MV_TRETRY)) {
        addin(&add);
        if (pool_retry(sub(KS_POOL), &add) == SS$_NORMAL) say(PLAT_INFO, &k_back);
        ms(MV_TRETRY, now + 10000);
    }
    if (now >= mv(MV_TSTAT)) {
        if (mv(MV_SERVED) + mv(MV_REFUSED) != mv(MV_STATN)) {
            ms(MV_MSGLEN, 0);
            msg_text(&k_since);
            msg_counts();
            msg_log(PLAT_INFO);
            ms(MV_STATN, mv(MV_SERVED) + mv(MV_REFUSED));
        }
        ms(MV_TSTAT, now + 3600000);
    }
}

/*
* Function: entd_serve
*
* Description: The daemon's loop (plat.h). A configuration that made no sense
*              ends it at once (ENT$_BADCFG; main has said what was wrong) - it
*              is called all the same, so that a Windows service ends as a
*              service that failed, with a reason, and not as a program that
*              never answered the service control manager. Else: the
*              configuration into the log, each value with where it came from;
*              the pool made (its start check - what it measured is logged,
*              passed or not -, the start-up test, the DRBG), the digest of
*              additional input, the endpoint; the system told that the daemon
*              serves (plat_serving); then requests and periodic tasks until a
*              stop; then everything closed and wiped. Every reason not to
*              start is logged with what there is to know about it. SS$_NORMAL
*              after a stop; the failure's status when the daemon could not
*              start.
*
* Parameters:
*
*       None
*
* Side effects: Through msg_log, periodic, plat_accept, plat_conn_close,
*               plat_listen, plat_serving and 4 more: changes g_answered,
*               g_bound, g_client, g_conn, g_err_call, g_err_no, g_event,
*               g_listen and 4 more; writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               changes services or the service status; sends on the network;
*               writes the Event Log; signals events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       Every value with its origin, the start check's numbers, each refusal's reason
*   2026-12-23  Bruli       Claude       Each value with its origin, the start check's numbers, each refusal's reason
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int entd_serve(void)
{
    static const $DESCRIPTOR(k_start, "starting: credit ");
    static const $DESCRIPTOR(k_qb, " quarter bits per sample");
    static const $DESCRIPTOR(k_rdseed, ", RDSEED ");
    static const $DESCRIPTOR(k_on, "on");
    static const $DESCRIPTOR(k_off, "off");
    static const $DESCRIPTOR(k_absent, "asked for, and this processor has none");
    static const $DESCRIPTOR(k_every, ", reseed every ");
    static const $DESCRIPTOR(k_endpoint, "endpoint ");
    static const $DESCRIPTOR(k_ntp, ", NTP ");
    static const $DESCRIPTOR(k_nontp, ", no NTP server");
    static const $DESCRIPTOR(k_logreq, ", every request logged: ");
    static const $DESCRIPTOR(k_yes, "yes");
    static const $DESCRIPTOR(k_no, "no");
    static const $DESCRIPTOR(k_check, "start check: the most common of the 256 values came ");
    static const $DESCRIPTOR(k_times, " times in ");
    static const $DESCRIPTOR(k_holds, " samples - that supports a credit of up to ");
    static const $DESCRIPTOR(k_nothing, " samples - that supports no credit at all");
    static const $DESCRIPTOR(k_here, " quarter bits per sample on this machine");
    static const $DESCRIPTOR(k_against, "; ");
    static const $DESCRIPTOR(k_credited, " are credited");
    static const $DESCRIPTOR(k_low, " are claimed: not starting (set a credit the machine supports - README, the "
                                    "assessment)");
    static const $DESCRIPTOR(k_noise, "the jitter source failed its start-up test: not starting (the limits of the "
                                      "test follow from the credit - a source that delivers less than it is credited "
                                      "with fails it)");
    static const $DESCRIPTOR(k_pool, "the pool could not be made (condition value ");
    static const $DESCRIPTOR(k_nostart, "): not starting");
    static const $DESCRIPTOR(k_listen, "the endpoint ");
    static const $DESCRIPTOR(k_closed, " could not be opened");
    static const $DESCRIPTOR(k_other, ": not starting (does another entropyd serve it?)");
    static const $DESCRIPTOR(k_ready, "serving at ");
    static const $DESCRIPTOR(k_stop, "stopping: ");
    const struct dsc$descriptor_a *seen = fld(MF_SEEN);
    struct dsc64$descriptor perso;
    struct dsc$descriptor sock, ntp;
    uint64_t n;
    unsigned int st = mv(MV_CFG) ? SS$_NORMAL : ENT$_BADCFG;
    if (st == SS$_NORMAL) {
        ms(MV_MSGLEN, 0);
        msg_text(&k_start);
        msg_num(mv(MV_HQ), 0);
        msg_text(&k_qb);
        msg_from(ST_CREDIT);
        msg_text(&k_rdseed);
        msg_text(!mv(MV_RDSEED) ? &k_off : noise_has_rdseed() ? &k_on : &k_absent);
        msg_from(ST_RDSEED);
        msg_text(&k_every);
        msg_num(mv(MV_EVERY), 0);
        msg_from(ST_EVERY);
        msg_log(PLAT_INFO);
        str_of(&ntp, MF_NTP, MV_NTPLEN);
        msg_text(&k_endpoint);
        msg_endpoint();
        msg_from(ST_SOCK);
        msg_text(mv(MV_NTPLEN) > 0 ? &k_ntp : &k_nontp);
        msg_text(&ntp);
        msg_from(ST_NTP);
        msg_text(&k_logreq);
        msg_text(mv(MV_LOGREQ) ? &k_yes : &k_no);
        msg_from(ST_LOGREQ);
        msg_log(PLAT_INFO);
        cr_view64(&perso, fld(MF_CNT), 0, 300);
        n = plat_hostinfo(&perso);
        cr_sbe64(fld(MF_CNT), n, plat_ntp_now());
        cr_view64(&perso, fld(MF_CNT), 0, n + 8);
        st = pool_new(sub(KS_POOL), (unsigned int) mv(MV_HQ), (unsigned int) mv(MV_RDSEED), (unsigned int) mv(MV_EVERY),
                      &perso, seen);
        cr_wipe(fld(MF_CNT));
        /* what the start check measured, whether it passed or not: "less
         * than claimed" alone does not tell the administrator which credit
         * this machine would carry */
        if (cr_l(seen, POOL_SEEN_SAMPLES) != 0) {
            msg_text(&k_check);
            msg_num(cr_l(seen, POOL_SEEN_MOST), 0);
            msg_text(&k_times);
            msg_num(cr_l(seen, POOL_SEEN_SAMPLES), 0);
            msg_text(cr_l(seen, POOL_SEEN_HQ) != 0 ? &k_holds : &k_nothing);
            if (cr_l(seen, POOL_SEEN_HQ) != 0) {
                msg_num(cr_l(seen, POOL_SEEN_HQ), 0);
                msg_text(&k_here);
            }
            msg_text(&k_against);
            msg_num(mv(MV_HQ), 0);
            msg_text(st == ENT$_LOWENT ? &k_low : &k_credited);
            msg_log(st == ENT$_LOWENT ? PLAT_ERROR : PLAT_INFO);
        }
        if (st == CR$_NOISEFAIL) say(PLAT_ERROR, &k_noise);
        if (st == SS$_NORMAL) st = hash_new(sub(KS_EXTRA), HASH$K_SHA512);
        if (st != SS$_NORMAL && st != ENT$_LOWENT && st != CR$_NOISEFAIL) {
            msg_text(&k_pool);
            msg_num(st, 0);
            msg_text(&k_nostart);
            msg_log(PLAT_ERROR);
        }
    }
    if (st == SS$_NORMAL) {
        str_of(&sock, MF_SOCK, MV_SOCKLEN);
        st = plat_listen(&sock);
        if (st != SS$_NORMAL) {
            msg_text(&k_listen);
            msg_endpoint();
            msg_text(&k_closed);
            msg_why();
            msg_text(&k_other);
            msg_log(PLAT_ERROR);
        }
    }
    if (st == SS$_NORMAL) {
        plat_serving();
        msg_text(&k_ready);
        msg_endpoint();
        msg_log(PLAT_INFO);
        while (!plat_stop_requested()) {
            periodic(plat_mono_ms());
            if (plat_accept(500) == SS$_NORMAL) {
                serve_one();
                plat_conn_close();
            }
        }
        msg_text(&k_stop);
        msg_counts();
        msg_log(PLAT_INFO);
    }
    plat_unlisten();
    if (!cr_ctx_empty(sub(KS_EXTRA))) hash_free(sub(KS_EXTRA));
    if (!cr_ctx_empty(sub(KS_POOL))) pool_free(sub(KS_POOL));
    return st;
}

/*
* Function: main
*
* Description: The program: the crypto zone, the platform, the daemon's
*              context; the configuration - the defaults, the system's settings
*              over them, the command line over those; then the mode - the raw
*              samples, a request to the running daemon, or the daemon itself
*              (as a Windows service when the service control manager started
*              it). A configuration that makes no sense takes the daemon's way
*              too, where entd_serve ends at once: only so does a Windows
*              service whose settings are wrong end as a service that failed,
*              with its reason in the event log. Exit status 0, 1 when the work
*              failed, 2 for a setting or a command line that makes no sense.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       int       -               IN
*       argv       char **   -               IN/OUT
*
* Side effects: Through cr_init, entd_serve, plat_done, plat_init,
*               plat_service, run_get and 3 more: changes g_answered, g_bound,
*               g_client, g_conn, g_ctx, g_err_call, g_err_no, g_event and 8
*               more; writes files, pipes or devices; creates, moves or deletes
*               files and directories; opens or creates files; changes services
*               or the service status; sends on the network; writes the Event
*               Log; changes the console, the desktop or windows; signals
*               events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The system's settings under the command line; a bad one ends a failed service
*
* Copyright: (C) Bruli, 2026
*
*/
int main(int argc, char **argv)
{
    unsigned int st = cr_init(0);
    int rc = 1, cfg = 0;
    if (st == SS$_NORMAL) st = plat_init();
    if (st == SS$_NORMAL) st = cr_ctx_new(&g_m, BLK$K_ENT_MAIN, &k_layout_d);
    if (st == SS$_NORMAL) {
        defaults();
        cfg = settings();
        if (cfg && !parse(argc, argv)) {
            usage();
            cfg = 0;
        }
        ms(MV_CFG, (uint64_t) cfg);
    }
    if (st == SS$_NORMAL && cfg && mv(MV_MODE) == MODE_RAW) {
        rc = run_raw();
    } else if (st == SS$_NORMAL && cfg && mv(MV_MODE) == MODE_GET) {
        rc = run_get();
    } else if (st == SS$_NORMAL) {
        st = plat_service();
        if (st == ENT$_NOTSUP) st = entd_serve();
        rc = !cfg ? 2 : st == SS$_NORMAL ? 0 : 1;
    }
    if (!cr_ctx_empty(&g_m)) cr_ctx_free(&g_m, BLK$K_ENT_MAIN);
    plat_done();
    return rc;
}
