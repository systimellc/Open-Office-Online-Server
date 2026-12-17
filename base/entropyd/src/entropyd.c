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
 * Options of the daemon:
 *   --socket PATH     its endpoint (default /run/entropyd.sock on Linux,
 *                     /var/run/entropyd.sock on macOS, the pipe
 *                     \\.\pipe\entropyd on Windows)
 *   --credit Q        min-entropy credited per jitter sample, in quarter
 *                     bits (1 .. 30; default 4 = 1 bit) - what an SP 800-90B
 *                     assessment on the target supports; 30, as the start
 *                     check cannot confirm more (pool.h)
 *   --no-rdseed       RDSEED not used even where the processor has it
 *   --reseed-every N  the DRBG reseeded every N requests (default 1:
 *                     before every request - prediction resistance)
 *   --ntp HOST        an NTP server (best a stratum-1) asked every 64
 *                     seconds; its offset goes into the additional input
 *   --feed-kernel     a fresh conditioned block into the kernel's pool every
 *                     60 seconds (Linux: crediting 256 of its 512 bits;
 *                     macOS: mixed in; Windows: not possible)
 *
 * The loop: one request answered after the other (proto.h); every 10
 * seconds the network and disk counters, every 64 seconds the NTP offset,
 * into a running SHA-512 of additional input that the next request's reseed
 * takes; while the pool is unhealthy a retry every 10 seconds - until it
 * passes, the daemon answers every request with "serves nothing" (fail
 * closed).
 *
 * The command line is data from outside: a wrong option or number is
 * reported with the usage and exit status 2, not a program error. Its
 * strings - the endpoint, the server, the file - are taken only of
 * printable ASCII and within the room for them, which is what the
 * platform layers require of a name for the system (plat.h): anything
 * else is refused here, as data, before it could reach them.
 *
 * The context (entd.h): MF_VARS the configuration and the times of the
 * periodic tasks; MF_SUB the pool and the digest of the additional input;
 * the arrays of the strings and buffers below.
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
#define MV_NTPOK   13          /* 1 after the last exchange went well */
#define MV_MSGLEN  14

#define KS_POOL  0
#define KS_EXTRA 1

#define MODE_DAEMON 0
#define MODE_RAW    1
#define MODE_GET    2

#define ADDLEN  (32u + 64u + 16u)     /* OS random, the extra digest, ticks and time */
#define CNTMAX  32768u
#define MSGMAX  240u
#define RAWCHUNK 65536u

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 15, 0,                /* MF_VARS */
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
    DSC$K_DTYPE_BU, RAWCHUNK, 0           /* MF_RAW  */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

#if defined(_WIN32)
static const $DESCRIPTOR(k_defsock, "entropyd");
#elif defined(__APPLE__)
static const $DESCRIPTOR(k_defsock, "/var/run/entropyd.sock");
#else
static const $DESCRIPTOR(k_defsock, "/run/entropyd.sock");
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
* Function: msg_log
*
* Description: The message logged at level, and emptied.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       level      unsigned int  -               IN
*
* Side effects: Through plat_log: writes files, pipes or devices; writes the
*               Event Log.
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
*               Through msg_log: writes files, pipes or devices; writes the
*               Event Log.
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
* Function: parse
*
* Description: The command line into the configuration (entropyd.c's head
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse(int argc, char **argv)
{
    static const $DESCRIPTOR(o_socket, "--socket");
    static const $DESCRIPTOR(o_credit, "--credit");
    static const $DESCRIPTOR(o_nordseed, "--no-rdseed");
    static const $DESCRIPTOR(o_every, "--reseed-every");
    static const $DESCRIPTOR(o_ntp, "--ntp");
    static const $DESCRIPTOR(o_feed, "--feed-kernel");
    static const $DESCRIPTOR(o_raw, "--raw");
    static const $DESCRIPTOR(o_get, "--get");
    struct dsc64$descriptor a, b, c;
    int i = 1, ok = 1;
    ms(MV_HQ, 4);
    ms(MV_RDSEED, 1);
    ms(MV_EVERY, 1);
    dsc64_of(&a, &k_defsock);
    (void) keep(&a, MF_SOCK, MV_SOCKLEN, 100);
    while (ok && i < argc) {
        dsc64_from_z(&a, argv[i]);
        dsc64_from_z(&b, argv[i + 1 < argc ? i + 1 : i]);
        dsc64_from_z(&c, argv[i + 2 < argc ? i + 2 : i]);
        if (is_opt(&a, &o_nordseed)) {
            ms(MV_RDSEED, 0);
            i += 1;
        } else if (is_opt(&a, &o_feed)) {
            ms(MV_FEED, 1);
            i += 1;
        } else if (i + 1 >= argc) {
            ok = 0;
        } else if (is_opt(&a, &o_socket)) {
            ok = keep(&b, MF_SOCK, MV_SOCKLEN, 100);
            i += 2;
        } else if (is_opt(&a, &o_credit)) {
            ms(MV_HQ, num_of(&b, 30));
            ok = mv(MV_HQ) != 0;
            i += 2;
        } else if (is_opt(&a, &o_every)) {
            ms(MV_EVERY, num_of(&b, 65536));
            ok = mv(MV_EVERY) != 0;
            i += 2;
        } else if (is_opt(&a, &o_ntp)) {
            ok = keep(&b, MF_NTP, MV_NTPLEN, 255);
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
* Side effects: Through say: writes files, pipes or devices; writes the Event
*               Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void usage(void)
{
    static const $DESCRIPTOR(u1, "usage: entropyd [--socket PATH] [--credit Q] [--no-rdseed] [--reseed-every N] "
                                 "[--ntp HOST] [--feed-kernel]");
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
* Side effects: Through plat_write_file, say: writes files, pipes or devices;
*               opens or creates files; writes the Event Log.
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
* Description: --get: N random bytes from the daemon (into MF_ANS), as hex and
*              a line end (built in MF_RAW) on standard output; both wiped
*              after. 0 on success, 1 if the daemon gave nothing.
*
* Parameters:
*
*       None
*
* Side effects: Through entc_get, plat_stdout, say: changes g_client, g_conn,
*               g_event and g_server; writes files, pipes or devices; opens or
*               creates files; sends on the network; writes the Event Log;
*               signals events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_get(void)
{
    static const $DESCRIPTOR(k_fail, "the daemon gave no random bytes");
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
        say(PLAT_ERROR, &k_fail);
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
* Side effects: Through say: writes files, pipes or devices; writes the Event
*               Log.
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
*              input.
*
* Parameters:
*
*       None
*
* Side effects: Through noise_failed, plat_conn_read, plat_conn_write: writes
*               files, pipes or devices; writes the Event Log; signals events
*               or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void serve_one(void)
{
    struct dsc64$descriptor req, ans, out, add;
    uint32_t n;
    unsigned int st;
    cr_view64(&req, fld(MF_REQ), 0, PROTO_REQLEN);
    if (plat_conn_read(&req, 1000) == SS$_NORMAL) {
        n = proto_parse(&req);
        cr_bs(fld(MF_ANS), 0, n == 0 ? PROTO_BADREQ : PROTO_UNHEALTHY);
        cr_view64(&ans, fld(MF_ANS), 0, 1);
        if (n != 0 && pool_healthy(sub(KS_POOL))) {
            addin(&add);
            cr_view64(&out, fld(MF_ANS), 1, n);
            st = pool_get(sub(KS_POOL), &out, &add);
            if (st == SS$_NORMAL) {
                cr_bs(fld(MF_ANS), 0, PROTO_OK);
                cr_view64(&ans, fld(MF_ANS), 0, 1u + n);
            } else {
                noise_failed();
            }
        }
        (void) plat_conn_write(&ans);
        cr_wipe(fld(MF_ANS));
    }
}

/*
* Function: ntp_round
*
* Description: One NTP exchange: the transmit timestamp the wall clock with its
*              low 32 bits from the operating system's generator (RFC 4330, 5);
*              the answer checked (ntp.h); a good one - the packet, its
*              arrival, the offset - into the digest of additional input. A
*              change between good and bad is logged, with the stratum and the
*              offset in microseconds.
*
* Parameters:
*
*       None
*
* Side effects: Through msg_log, plat_ntp_exchange, say: writes files, pipes or
*               devices; sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void ntp_round(void)
{
    static const $DESCRIPTOR(k_ok, "NTP: stratum ");
    static const $DESCRIPTOR(k_off, ", offset ");
    static const $DESCRIPTOR(k_us, " microseconds");
    static const $DESCRIPTOR(k_bad, "NTP: no usable answer from the server (the offset is left out until there is)");
    struct dsc64$descriptor q, a, a48, r;
    struct dsc$descriptor host;
    uint64_t t1, t4, mag;
    int64_t off;
    unsigned int st;
    cr_view64(&r, fld(MF_ADD), 96, 4);
    (void) plat_os_random(&r);
    t1 = (plat_ntp_now() & 0xFFFFFFFF00000000ull) | cr_be32(fld(MF_ADD), 96);
    cr_view64(&q, fld(MF_NQ), 0, NTP_LEN);
    cr_view64(&a, fld(MF_NA), 0, NTP_LEN + 8);
    cr_view64(&a48, fld(MF_NA), 0, NTP_LEN);
    ntp_request(t1, &q);
    str_of(&host, MF_NTP, MV_NTPLEN);
    st = plat_ntp_exchange(&host, &q, &a, 2000);
    if (st == SS$_NORMAL) st = ntp_check(&a48, t1);
    if (st == SS$_NORMAL) {
        t4 = cr_be64(fld(MF_NA), NTP_LEN);
        off = ntp_offset(&a48, t1, t4);
        gather(MF_NA, NTP_LEN + 8);
        if (!mv(MV_NTPOK)) {
            mag = off < 0 ? (uint64_t) -(off + 1) + 1u : (uint64_t) off;
            ms(MV_MSGLEN, 0);
            msg_text(&k_ok);
            msg_num(ntp_stratum(&a48), 0);
            msg_text(&k_off);
            msg_num((mag >> 32) * 1000000u + (((mag & 0xFFFFFFFFu) * 1000000u) >> 32), off < 0);
            msg_text(&k_us);
            msg_log(PLAT_INFO);
        }
        ms(MV_NTPOK, 1);
    } else {
        if (mv(MV_NTPOK) || mv(MV_TNTP) == 0) say(PLAT_WARN, &k_bad);
        ms(MV_NTPOK, 0);
    }
}

/*
* Function: periodic
*
* Description: The periodic tasks that are due at now (milliseconds): the
*              counters (every 10 s), the NTP exchange (64 s, when a server is
*              set), the kernel's feed (60 s, when asked for and the pool is
*              healthy; a health failure there is logged as at a request), the
*              retry of an unhealthy pool (10 s after the failure, then every
*              10 s).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       now        uint64_t  -               IN
*
* Side effects: Through noise_failed, ntp_round, plat_counters,
*               plat_feed_kernel, say: writes files, pipes or devices; creates,
*               moves or deletes files and directories; opens or creates files;
*               sends on the network; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void periodic(uint64_t now)
{
    static const $DESCRIPTOR(k_back, "the jitter source passed its start-up test again: serving");
    static const $DESCRIPTOR(k_feedfail, "the kernel's pool could not be fed (Linux: CAP_SYS_ADMIN needed)");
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
        ms(MV_TNTP, now + 64000);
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
}

/*
* Function: entd_serve
*
* Description: The daemon's loop (plat.h): the pool made (its start check, the
*              start-up test, the DRBG), the digest of additional input, the
*              endpoint; then requests and periodic tasks until a stop; then
*              everything closed and wiped. SS$_NORMAL after a stop; the
*              failure's status when the daemon could not start (logged).
*
* Parameters:
*
*       None
*
* Side effects: Through msg_log, periodic, plat_accept, plat_conn_close,
*               plat_listen, plat_stop_requested and 3 more: changes g_bound,
*               g_client, g_conn, g_event, g_listen, g_pipe, g_server and
*               g_stop; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; sends on
*               the network; writes the Event Log; signals events or other
*               threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int entd_serve(void)
{
    static const $DESCRIPTOR(k_start, "starting: credit ");
    static const $DESCRIPTOR(k_qb, " quarter bits per sample, RDSEED ");
    static const $DESCRIPTOR(k_on, "on");
    static const $DESCRIPTOR(k_off, "off");
    static const $DESCRIPTOR(k_every, ", reseed every ");
    static const $DESCRIPTOR(k_low, "the start check measured less entropy than --credit claims: not starting "
                                    "(run the assessment, README)");
    static const $DESCRIPTOR(k_noise, "the jitter source failed its start-up test: not starting");
    static const $DESCRIPTOR(k_listen, "the endpoint could not be opened");
    static const $DESCRIPTOR(k_ready, "serving");
    static const $DESCRIPTOR(k_stop, "stopping: requests served ");
    static const $DESCRIPTOR(k_rs, ", reseeds ");
    static const $DESCRIPTOR(k_fl, ", health failures ");
    struct dsc64$descriptor perso;
    struct dsc$descriptor sock;
    uint64_t n;
    unsigned int st;
    ms(MV_MSGLEN, 0);
    msg_text(&k_start);
    msg_num(mv(MV_HQ), 0);
    msg_text(&k_qb);
    msg_text(mv(MV_RDSEED) && noise_has_rdseed() ? &k_on : &k_off);
    msg_text(&k_every);
    msg_num(mv(MV_EVERY), 0);
    msg_log(PLAT_INFO);
    cr_view64(&perso, fld(MF_CNT), 0, 300);
    n = plat_hostinfo(&perso);
    cr_sbe64(fld(MF_CNT), n, plat_ntp_now());
    cr_view64(&perso, fld(MF_CNT), 0, n + 8);
    st = pool_new(sub(KS_POOL), (unsigned int) mv(MV_HQ), (unsigned int) mv(MV_RDSEED), (unsigned int) mv(MV_EVERY),
                  &perso);
    cr_wipe(fld(MF_CNT));
    if (st == ENT$_LOWENT) say(PLAT_ERROR, &k_low);
    if (st == CR$_NOISEFAIL) say(PLAT_ERROR, &k_noise);
    if (st == SS$_NORMAL) st = hash_new(sub(KS_EXTRA), HASH$K_SHA512);
    if (st == SS$_NORMAL) {
        str_of(&sock, MF_SOCK, MV_SOCKLEN);
        st = plat_listen(&sock);
        if (st != SS$_NORMAL) say(PLAT_ERROR, &k_listen);
    }
    if (st == SS$_NORMAL) {
        say(PLAT_INFO, &k_ready);
        while (!plat_stop_requested()) {
            periodic(plat_mono_ms());
            if (plat_accept(500) == SS$_NORMAL) {
                serve_one();
                plat_conn_close();
            }
        }
        ms(MV_MSGLEN, 0);
        msg_text(&k_stop);
        msg_num(pool_stat(sub(KS_POOL), POOL_REQUESTS), 0);
        msg_text(&k_rs);
        msg_num(pool_stat(sub(KS_POOL), POOL_RESEEDS), 0);
        msg_text(&k_fl);
        msg_num(pool_stat(sub(KS_POOL), POOL_FAILURES), 0);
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
*              context, the command line; then the mode - the raw samples, a
*              request to the running daemon, or the daemon itself (as a
*              Windows service when the service control manager started it).
*              Exit status 0, 1 when the work failed, 2 for a command line that
*              makes no sense.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       int       -               IN
*       argv       char **   -               IN/OUT
*
* Side effects: Through cr_init, entd_serve, plat_done, plat_init,
*               plat_service, run_get and 2 more: changes g_bound, g_client,
*               g_conn, g_ctx, g_event, g_hw, g_is_service, g_listen and 4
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
*
* Copyright: (C) Bruli, 2026
*
*/
int main(int argc, char **argv)
{
    unsigned int st = cr_init(0);
    int rc = 1;
    if (st == SS$_NORMAL) st = plat_init();
    if (st == SS$_NORMAL) st = cr_ctx_new(&g_m, BLK$K_ENT_MAIN, &k_layout_d);
    if (st == SS$_NORMAL && !parse(argc, argv)) {
        usage();
        rc = 2;
    } else if (st == SS$_NORMAL && mv(MV_MODE) == MODE_RAW) {
        rc = run_raw();
    } else if (st == SS$_NORMAL && mv(MV_MODE) == MODE_GET) {
        rc = run_get();
    } else if (st == SS$_NORMAL) {
        st = plat_service();
        if (st == ENT$_NOTSUP) st = entd_serve();
        rc = st == SS$_NORMAL ? 0 : 1;
    }
    if (!cr_ctx_empty(&g_m)) cr_ctx_free(&g_m, BLK$K_ENT_MAIN);
    plat_done();
    return rc;
}
