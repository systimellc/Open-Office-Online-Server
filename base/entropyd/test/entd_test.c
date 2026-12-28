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
 * entd_test.c - the tests of the entropy daemon (entropyd/src).
 *
 *   entd_test <path of the entropyd program>
 *
 * 1. the protocol: requests built and parsed, every malformed one refused;
 * 2. NTP: a good answer accepted with its stratum and offset, each check of
 *    ntp.h failing a crafted answer on its own;
 * 3. the pool: bytes served and counted, reseeds as configured, a credit
 *    this machine cannot deliver refused at start;
 * 4. program errors: each must end the process with a bugcheck;
 * 5. the program: started as a daemon on a socket of its own, feeding the
 *    kernel's pool (which needs root on Linux; without it the daemon warns
 *    and serves on - both ways it must live), asked for bytes through the
 *    client, sent malformed requests, stopped with SIGTERM; the command
 *    line's data errors; --raw.
 *
 * Test code: it may use the C library for its own bookkeeping and to talk
 * to the daemon without the client.
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>

#include "../../test/test_common.h"
#include "cr_int.h"
#include "entd.h"
#include "proto.h"
#include "ntp.h"
#include "pool.h"
#include "entc.h"
#include "plat.h"
#include "noise.h"

static unsigned char g_a[8192], g_b[8192];

/* the tests call no daemon loop; the platform layer names it */
unsigned int entd_serve(void)
{
    return SS$_NORMAL;
}

/* ---- 1. the protocol ------------------------------------------------------- */

static void protocol(void)
{
    static const unsigned char bad[][4] = {
        { 'X', 1, 0, 32 },      /* not 'E' */
        { 'E', 2, 0, 32 },      /* another version */
        { 'E', 1, 0, 0 },       /* 0 bytes */
        { 'E', 1, 0x10, 0x01 }, /* 4097 */
        { 'E', 1, 0xFF, 0xFF },
    };
    unsigned int i;
    proto_request(1, T64(g_a, 4));
    check_true("proto: request for 1 byte", memcmp(g_a, "E\1\0\1", 4) == 0 && proto_parse(T64(g_a, 4)) == 1);
    proto_request(4096, T64(g_a, 4));
    check_true("proto: request for 4096 bytes", memcmp(g_a, "E\1\x10\0", 4) == 0 && proto_parse(T64(g_a, 4)) == 4096);
    proto_request(300, T64(g_a, 4));
    check_true("proto: 300 big-endian", g_a[2] == 1 && g_a[3] == 44 && proto_parse(T64(g_a, 4)) == 300);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char what[64];
        memcpy(g_a, bad[i], 4);
        snprintf(what, sizeof what, "proto: malformed request %u refused", i + 1);
        check_true(what, proto_parse(T64(g_a, 4)) == 0);
    }
    proto_request(16, T64(g_a, 4));
    check_true("proto: a request of 3 bytes refused", proto_parse(T64(g_a, 3)) == 0);
    check_true("proto: a request of 5 bytes refused", proto_parse(T64(g_a, 5)) == 0);
}

/* ---- 2. NTP ---------------------------------------------------------------- */

static void put64(unsigned char *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) p[i] = (unsigned char) (v >> (56 - 8 * i));
}

static const uint64_t T1 = 0xEA0000001234ABCDull;   /* some second of 2024, random low bits */

/* a good answer to T1: stratum 1, version 4, server receive and transmit
 * times rx and tx */
static void good_answer(unsigned char *p, uint64_t rx, uint64_t tx)
{
    memset(p, 0, 48);
    p[0] = (0 << 6) | (4 << 3) | 4;
    p[1] = 1;
    memcpy(p + 12, "GPS\0", 4);
    put64(p + 24, T1);
    put64(p + 32, rx);
    put64(p + 40, tx);
}

static void ntp(void)
{
    static const struct {
        const char *what;
        unsigned int at, value;
    } bad[] = {
        { "mode 3 (client)", 0, (0 << 6) | (4 << 3) | 3 },
        { "mode 5 (broadcast)", 0, (0 << 6) | (4 << 3) | 5 },
        { "version 2", 0, (0 << 6) | (2 << 3) | 4 },
        { "version 5", 0, (0 << 6) | (5 << 3) | 4 },
        { "leap indicator 3 (unsynchronised)", 0, (3u << 6) | (4 << 3) | 4 },
        { "stratum 0 (kiss-of-death)", 1, 0 },
        { "stratum 16", 1, 16 },
        { "originate timestamp not ours", 31, 0xCC },
    };
    unsigned int i;
    char what[96];
    uint64_t ten = 10ull << 32;
    ntp_request(T1, T64(g_a, 48));
    check_true("NTP: request is client mode, version 4, our transmit timestamp",
               g_a[0] == ((4 << 3) | 3) && all_zero(g_a + 1, 39) && g_a[40] == 0xEA && g_a[47] == 0xCD);

    good_answer(g_a, T1 + ten, T1 + ten);
    check_true("NTP: a good answer passes", ntp_check(T64(g_a, 48), T1) == SS$_NORMAL);
    check_true("NTP: its stratum", ntp_stratum(T64(g_a, 48)) == 1);
    check_true("NTP: offset +10 s (server 10 s ahead, no delay)", ntp_offset(T64(g_a, 48), T1, T1) == (int64_t) ten);
    good_answer(g_a, T1 - ten + (1ull << 31), T1 - ten + (1ull << 31));
    check_true("NTP: offset -10 s with a 1 s round trip",
               ntp_offset(T64(g_a, 48), T1, T1 + (1ull << 32)) == -(int64_t) ten);
    g_a[0] = (0 << 6) | (3 << 3) | 4;
    check_true("NTP: version 3 passes", ntp_check(T64(g_a, 48), T1) == SS$_NORMAL);

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        good_answer(g_a, T1 + ten, T1 + ten);
        g_a[bad[i].at] = (unsigned char) bad[i].value;
        snprintf(what, sizeof what, "NTP: refused: %s", bad[i].what);
        check_true(what, ntp_check(T64(g_a, 48), T1) == ENT$_BADNTP);
    }
    good_answer(g_a, 0, T1);
    check_true("NTP: refused: receive timestamp 0", ntp_check(T64(g_a, 48), T1) == ENT$_BADNTP);
    good_answer(g_a, T1, 0);
    check_true("NTP: refused: transmit timestamp 0", ntp_check(T64(g_a, 48), T1) == ENT$_BADNTP);
    good_answer(g_a, T1 + ten, T1 + ten);
    check_true("NTP: refused: 47 bytes", ntp_check(T64(g_a, 47), T1) == ENT$_BADNTP);
    check_true("NTP: refused: 56 bytes (an extension or a MAC)", ntp_check(T64(g_a, 56), T1) == ENT$_BADNTP);
}

/* ---- 3. the pool ----------------------------------------------------------- */

/* what the start check saw (pool.h) */
static unsigned int g_seen[POOL_SEEN];
CR$TABLE(g_seen_d, DSC$K_DTYPE_LU, 4, g_seen);

static void pool(void)
{
    CR$CONTEXT(p);
    static const char perso[] = "entd_test";
    unsigned int st;
    st = pool_new(&p, 4, 1, 1, T64(perso, sizeof perso - 1), &g_seen_d);
    ok_st("pool_new at 1 bit per sample", st);
    check_true("pool: the start check says what it saw: 100,000 samples, the most common value's count, a rate that "
               "holds of at least the one credited",
               g_seen[POOL_SEEN_SAMPLES] == 100000 && g_seen[POOL_SEEN_MOST] >= 100000 / 256 &&
               g_seen[POOL_SEEN_MOST] < 100000 && g_seen[POOL_SEEN_HQ] >= 4 && g_seen[POOL_SEEN_HQ] <= 30);
    check_true("pool: healthy after start", pool_healthy(&p));
    check_true("pool: 4096 bytes", pool_get(&p, T64(g_a, 4096), T64(perso, 0)) == SS$_NORMAL && !all_zero(g_a, 4096));
    check_true("pool: the next 4096 differ",
               pool_get(&p, T64(g_b, 4096), T64(perso, 3)) == SS$_NORMAL && memcmp(g_a, g_b, 4096) != 0);
    check_true("pool: 2 requests, 2 reseeds (every request)",
               pool_stat(&p, POOL_REQUESTS) == 2 && pool_stat(&p, POOL_RESEEDS) == 2);
    check_true("pool: a block for the kernel", pool_block(&p, T64(g_a, 64)) == SS$_NORMAL && !all_zero(g_a, 64));
    check_true("pool: no failures, samples counted",
               pool_stat(&p, POOL_FAILURES) == 0 && pool_stat(&p, POOL_SAMPLES) > 100000);
    check_true("pool: RDSEED in use exactly when the processor has it", pool_rdseed(&p) == noise_has_rdseed());
    pool_free(&p);
    check_true("pool: pool_free empties the context", cr_ctx_empty(&p));

    ok_st("pool_new reseeding every 3", pool_new(&p, 4, 0, 3, T64(perso, 0), &g_seen_d));
    for (st = 0; st < 7; st++) ok_st("pool_get", pool_get(&p, T64(g_a, 16), T64(perso, 0)));
    check_true("pool: every 3: 7 requests, reseeds before the 3rd and the 6th", pool_stat(&p, POOL_RESEEDS) == 2);
    check_true("pool: RDSEED switched off", pool_rdseed(&p) == 0);
    pool_free(&p);

    g_seen[POOL_SEEN_SAMPLES] = 7;
    st = pool_new(&p, 30, 1, 1, T64(perso, 0), &g_seen_d);
    check_true("pool: 7.5 bits per jitter sample refused at start (ENT$_LOWENT), context left empty",
               st == ENT$_LOWENT && cr_ctx_empty(&p));
    check_true("pool: a refused rate leaves what the check saw: the samples, and a rate below the one refused",
               g_seen[POOL_SEEN_SAMPLES] == 100000 && g_seen[POOL_SEEN_MOST] >= 100000 / 256 &&
               g_seen[POOL_SEEN_HQ] < 30);
}

/* ---- 4. program errors ----------------------------------------------------- */

static void proto_zero(void)
{
    proto_request(0, T64(g_a, 4));
}

static void proto_4097(void)
{
    proto_request(4097, T64(g_a, 4));
}

static void ntp_short(void)
{
    ntp_request(T1, T64(g_a, 47));
}

static void pool_hq0(void)
{
    CR$CONTEXT(p);
    (void) pool_new(&p, 0, 0, 1, T64(g_a, 0), &g_seen_d);
}

static void pool_every0(void)
{
    CR$CONTEXT(p);
    (void) pool_new(&p, 4, 0, 0, T64(g_a, 0), &g_seen_d);
}

static void client_zero(void)
{
    (void) entc_get(T32("/tmp/none", 9), T64(g_a, 0));
}

static void client_4097(void)
{
    (void) entc_get(T32("/tmp/none", 9), T64(g_a, 4097));
}

static void program_errors(void)
{
    printf("entd_test: program errors\n");
    must_die("proto: request for 0 bytes", proto_zero, "%DSC-F-BUGCHECK");
    must_die("proto: request for 4097 bytes", proto_4097, "%DSC-F-BUGCHECK");
    must_die("NTP: request string of 47 bytes", ntp_short, "%DSC-F-BUGCHECK");
    must_die("pool: credit 0", pool_hq0, "%DSC-F-BUGCHECK");
    must_die("pool: reseed every 0", pool_every0, "%DSC-F-BUGCHECK");
    must_die("client: 0 bytes", client_zero, "%DSC-F-BUGCHECK");
    must_die("client: 4097 bytes", client_4097, "%DSC-F-BUGCHECK");
}

/* ---- 5. the program -------------------------------------------------------- */

static char g_sock[108];

static char g_log[64];   /* where the program's log (its standard error) goes */

/* runs the program with args (NULL-terminated) and waits: its exit status,
 * standard error - the log - into g_log, which is made anew */
static int run(const char *prog, const char **args)
{
    const char *argv[16];
    int i, status = 0;
    pid_t pid;
    argv[0] = prog;
    for (i = 0; args[i]; i++) argv[i + 1] = args[i];
    argv[i + 1] = NULL;
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_WRONLY);
        int log = open(g_log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        dup2(nul, 1);
        dup2(log, 2);
        execv(prog, (char **) argv);
        _exit(127);
    }
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* 1 if the log (g_log) has the text */
static int logged(const char *text)
{
    static char buf[16384];
    FILE *f = fopen(g_log, "rb");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    return strstr(buf, text) != NULL;
}

/* 1 once the log has the text, 0 if it has not within two seconds. The
 * daemon writes the line of a request after it has answered it, so a client
 * is ahead of the log by that much; on a busy machine that was enough for
 * the checks below to read the log one line short. */
static int logged_soon(const char *text)
{
    const struct timespec tenth = { 0, 100 * 1000 * 1000 };
    int i, there = logged(text);
    for (i = 0; i < 20 && !there; i++) {
        nanosleep(&tenth, NULL);
        there = logged(text);
    }
    return there;
}

/* one raw request to the daemon: the status byte of its answer, -1 if
 * none came */
static int raw_request(const unsigned char *req, size_t n)
{
    struct sockaddr_un sa;
    unsigned char st;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0), r = -1;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, g_sock);
    if (connect(fd, (struct sockaddr *) &sa, sizeof sa) == 0 && write(fd, req, n) == (ssize_t) n &&
        read(fd, &st, 1) == 1)
        r = st;
    close(fd);
    return r;
}

/* Two NTP servers for the daemon to ask, at 127.0.0.1 and 127.0.0.2 - the
 * first 10 seconds ahead of this machine's clock, the second 10.5 (of the
 * clock, not of the timestamp in the request: that one's low bits are
 * random, RFC 4330) -, served by a process of their own until it is
 * killed: its process id. 0
 * where they cannot be: NTP's port 123 is a privileged one (the tests need
 * not run as root), 127.0.0.2 is an address of Linux' loopback only. */
static pid_t ntp_servers(void)
{
    pid_t pid = 0;
#if defined(__linux__)
    static const char *const addr[2] = { "127.0.0.1", "127.0.0.2" };
    static const uint64_t ahead[2] = { 10ull << 32, (10ull << 32) + (1ull << 31) };
    struct sockaddr_in sa, peer;
    struct pollfd pf[2];
    struct timespec now;
    unsigned char req[64], ans[48];
    socklen_t pl;
    uint64_t t;
    int i, k, ok = 1;
    for (i = 0; i < 2; i++) {
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons(123);
        inet_pton(AF_INET, addr[i], &sa.sin_addr);
        pf[i].fd = socket(AF_INET, SOCK_DGRAM, 0);
        pf[i].events = POLLIN;
        ok = ok && pf[i].fd >= 0 && bind(pf[i].fd, (struct sockaddr *) &sa, sizeof sa) == 0;
    }
    fflush(NULL);
    if (ok) pid = fork();
    if (ok && pid == 0) {
        for (;;) {
            if (poll(pf, 2, -1) <= 0) continue;
            for (i = 0; i < 2; i++) {
                pl = sizeof peer;
                if (!(pf[i].revents & POLLIN) || recvfrom(pf[i].fd, req, sizeof req, 0, (struct sockaddr *) &peer, &pl) != 48)
                    continue;
                /* a server's answer (ntp.h): mode 4, version 4, stratum 1;
                 * the request's transmit timestamp as the originate one,
                 * and the server's clock as receive and transmit */
                memset(ans, 0, sizeof ans);
                ans[0] = 0x24;
                ans[1] = 1;
                memcpy(ans + 24, req + 40, 8);
                /* the clock in NTP's format: seconds since 1900, and the
                 * fraction in units of 2^-32 s */
                clock_gettime(CLOCK_REALTIME, &now);
                t = (((uint64_t) now.tv_sec + 2208988800ull) << 32) + (((uint64_t) now.tv_nsec << 32) / 1000000000ull);
                t += ahead[i];
                for (k = 0; k < 8; k++) ans[32 + k] = ans[40 + k] = (unsigned char) (t >> (56 - 8 * k));
                sendto(pf[i].fd, ans, sizeof ans, 0, (struct sockaddr *) &peer, pl);
            }
        }
    }
    for (i = 0; i < 2; i++) {
        if (pf[i].fd >= 0) close(pf[i].fd);
    }
    if (pid < 0) pid = 0;
#endif
    return pid;
}

static void program(const char *prog)
{
    struct stat sb;
    struct timespec pause = { 0, 50000000 };
    char raw[64];
    int i, status = 0, up = 0;
    pid_t pid, ntp;
    const struct dsc$descriptor *sock;

    snprintf(g_sock, sizeof g_sock, "/tmp/entd_test.%d.sock", (int) getpid());
    snprintf(raw, sizeof raw, "/tmp/entd_test.%d.raw", (int) getpid());
    snprintf(g_log, sizeof g_log, "/tmp/entd_test.%d.log", (int) getpid());
    unlink(g_sock);
    sock = T32(g_sock, strlen(g_sock));

    check_true("program: --get 0 is a command-line error (exit 2)", run(prog, (const char *[]){ "--get", "0", NULL }) == 2);
    check_true("program: --get 4097 is a command-line error",
               run(prog, (const char *[]){ "--get", "4097", NULL }) == 2);
    check_true("program: --credit 31 is a command-line error",
               run(prog, (const char *[]){ "--credit", "31", NULL }) == 2);
    check_true("program: --credit x is a command-line error",
               run(prog, (const char *[]){ "--credit", "x", NULL }) == 2);
    check_true("program: an unknown option is a command-line error", run(prog, (const char *[]){ "--fast", NULL }) == 2);
    check_true("program: --socket without its path is a command-line error",
               run(prog, (const char *[]){ "--socket", NULL }) == 2);
    check_true("program: --get from no daemon fails (exit 1)",
               run(prog, (const char *[]){ "--get", "16", "--socket", g_sock, NULL }) == 1);
    check_true("program: and says at which endpoint, and which call the system refused",
               logged("no random bytes from the daemon at /tmp/entd_test.") && logged(": the connection failed: connect: errno "));
    check_true("program: the options that say what the default says are options (--rdseed, --no-ntp, --no-log-requests)",
               run(prog, (const char *[]){ "--rdseed", "--no-ntp", "--no-log-requests", "--get", "16", "--socket", g_sock,
                                           NULL }) == 1);
    check_true("program: four NTP servers are a list (and the daemon is asked: none here, exit 1)",
               run(prog, (const char *[]){ "--ntp", "a.example;b.example;10.0.0.1;2001:db8::1", "--get", "16", "--socket",
                                           g_sock, NULL }) == 1);
    check_true("program: five NTP servers, a list with an empty name, one with a blank: command-line errors",
               run(prog, (const char *[]){ "--ntp", "a;b;c;d;e", NULL }) == 2 &&
                   run(prog, (const char *[]){ "--ntp", "a;;b", NULL }) == 2 &&
                   run(prog, (const char *[]){ "--ntp", "a;b;", NULL }) == 2 &&
                   run(prog, (const char *[]){ "--ntp", ";a", NULL }) == 2 &&
                   run(prog, (const char *[]){ "--ntp", "a; b", NULL }) == 2);
    check_true("program: a credit this machine does not carry: the daemon does not start (exit 1)",
               run(prog, (const char *[]){ "--socket", g_sock, "--credit", "30", NULL }) == 1);
    check_true("program: and the log has what the start check measured, against what was claimed",
               logged("starting: credit 30 quarter bits per sample (command line), RDSEED ") &&
                   logged("error: start check: the most common of the 256 values came ") &&
                   logged(" times in 100000 samples - that supports ") &&
                   logged("; 30 are claimed: not starting (set a credit the machine supports"));
    check_true("program: --raw 200000 writes the file",
               run(prog, (const char *[]){ "--raw", "200000", raw, NULL }) == 0 && stat(raw, &sb) == 0 &&
                   sb.st_size == 200000);
    check_true("program: a file at the socket's path: the daemon does not start and leaves it",
               run(prog, (const char *[]){ "--socket", raw, NULL }) == 1 && stat(raw, &sb) == 0 && S_ISREG(sb.st_mode));
    check_true("program: and the log names the endpoint and the call the system refused",
               logged("error: the endpoint /tmp/entd_test.") && logged(" could not be opened: bind: errno ") &&
                   logged(": not starting (does another entropyd serve it?)"));
    unlink(raw);
    check_true("program: a socket path not of printable ASCII is a command-line error",
               run(prog, (const char *[]){ "--socket", "/tmp/\x01x", NULL }) == 2);

    ntp = ntp_servers();
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        int log = open(g_log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        dup2(log, 2);
        if (ntp) {
            execl(prog, prog, "--socket", g_sock, "--feed-kernel", "--log-requests", "--ntp", "127.0.0.1;127.0.0.2",
                  (char *) NULL);
        } else {
            execl(prog, prog, "--socket", g_sock, "--feed-kernel", "--log-requests", (char *) NULL);
        }
        _exit(127);
    }
    for (i = 0; i < 200 && !up; i++) {
        nanosleep(&pause, NULL);
        up = stat(g_sock, &sb) == 0;
    }
    check_true("program: the daemon opens its socket", up);
    check_true("program: the socket is a socket for everyone (0666)", up && S_ISSOCK(sb.st_mode) && (sb.st_mode & 0777) == 0666);

    check_true("client: 32 bytes", entc_get(sock, T64(g_a, 32)) == SS$_NORMAL && !all_zero(g_a, 32));
    check_true("client: 4096 bytes, not the 32 again",
               entc_get(sock, T64(g_b, 4096)) == SS$_NORMAL && memcmp(g_a, g_b, 32) != 0);
    check_true("client: from no daemon: ENT$_SYSERR, out zeroed",
               entc_get(T32("/tmp/entd_none.sock", 19), T64(g_a, 32)) == ENT$_SYSERR && all_zero(g_a, 32));

    check_true("daemon: a request not starting with 'E' answered with status 2",
               raw_request((const unsigned char *) "XA\0\40", 4) == PROTO_BADREQ);
    check_true("daemon: version 2 answered with status 2", raw_request((const unsigned char *) "E\2\0\40", 4) == PROTO_BADREQ);
    check_true("daemon: 0 bytes answered with status 2", raw_request((const unsigned char *) "E\1\0\0", 4) == PROTO_BADREQ);
    check_true("daemon: 4097 bytes answered with status 2",
               raw_request((const unsigned char *) "E\1\x10\1", 4) == PROTO_BADREQ);
    check_true("daemon: a request cut short gets no answer", raw_request((const unsigned char *) "E\1", 2) == -1);
    check_true("daemon: serves on after them", entc_get(sock, T64(g_a, 64)) == SS$_NORMAL);
    /* its log is read before the next program run makes the file anew - and
     * not before the line of the request just made is in it (logged_soon) */
    (void) logged_soon("entropyd: request served: 64 bytes");
    check_true("daemon: its log says what it runs with and where each value came from",
               logged("starting: credit 4 quarter bits per sample (default), RDSEED ") &&
                   logged(" (default), reseed every 1 (default)\n") && logged("entropyd: endpoint /tmp/entd_test.") &&
                   logged(ntp ? ".sock (command line), NTP 127.0.0.1;127.0.0.2 (command line), every request logged: yes "
                                "(command line)\n"
                              : ".sock (command line), no NTP server (default), every request logged: yes (command "
                                "line)\n"));
    if (ntp) {
        /* 10 s and 10.5 s ahead, give or take half of what the way there
         * and the way back differ by: a few microseconds either side */
        check_true("daemon: two NTP servers, each asked at the start: the stratum and the offset of each",
                   (logged("entropyd: NTP server 127.0.0.1: stratum 1, offset 100") ||
                    logged("entropyd: NTP server 127.0.0.1: stratum 1, offset 99")) &&
                       (logged("entropyd: NTP server 127.0.0.2: stratum 1, offset 105") ||
                        logged("entropyd: NTP server 127.0.0.2: stratum 1, offset 104")));
        check_true("daemon: and what the second differs from the first by, mixed in as well",
                   logged(" microseconds; its difference to the other servers' offsets, mixed in as well: ") &&
                       !logged("no usable answer"));
        kill(ntp, SIGKILL);
        waitpid(ntp, &status, 0);
        status = 0;
    } else {
        printf("  --   daemon: the exchange with two NTP servers is not run here (port 123 could not be bound: not "
               "root, in use, or not Linux)\n");
    }
    check_true("daemon: what the start check measured, and that it serves, and where",
               logged("entropyd: start check: the most common of the 256 values came ") &&
                   logged(" quarter bits per sample on this machine; 4 are credited\n") &&
                   logged("entropyd: serving at /tmp/entd_test."));
    check_true("daemon: the first request served, and every one after it as that was asked for",
               logged("entropyd: first request served: 32 bytes") && logged("entropyd: request served: 4096 bytes") &&
                   logged("entropyd: request served: 64 bytes"));
    check_true("daemon: the requests it refused, and the one that did not come",
               logged("warning: request refused: not of the protocol") &&
                   logged("warning: a client connected and sent no request within a second"));
#if defined(__linux__)
    snprintf(raw, sizeof raw, "first request served: 32 bytes - the client is process %d\n", (int) getpid());
    check_true("daemon: with the client's process id (Linux: the kernel tells it)", logged(raw));
    snprintf(raw, sizeof raw, "/tmp/entd_test.%d.raw", (int) getpid());
#endif
    {
        char second[64];
        snprintf(second, sizeof second, "/tmp/entd_test.%d.log2", (int) getpid());
        rename(g_log, second);   /* the daemon writes on, into the same file under its new name */
        check_true("daemon: a second one on the same socket does not start (exit 1)",
                   run(prog, (const char *[]){ "--socket", g_sock, NULL }) == 1);
        check_true("daemon: and says that the endpoint is taken",
                   logged(" could not be opened: bind: errno ") && logged("(does another entropyd serve it?)"));
        rename(second, g_log);
    }
    check_true("daemon: and the first serves on", entc_get(sock, T64(g_a, 64)) == SS$_NORMAL);
    for (i = 0; i < 100; i++) status |= entc_get(sock, T64(g_a, 1 + i * 40)) != SS$_NORMAL;
    check_true("daemon: 100 requests of 1 .. 3961 bytes", status == 0);

    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    check_true("daemon: SIGTERM ends it with exit status 0", WIFEXITED(status) && WEXITSTATUS(status) == 0);
    check_true("daemon: its socket removed", stat(g_sock, &sb) != 0);
    /* 2 + 1 + 1 + 100 answered with bytes (202356 of them: 32, 4096, 64,
     * 64, and 1 .. 3961 in steps of 40); 4 not of the protocol, 1 cut
     * short, 1 the second daemon's look at the socket */
    check_true("daemon: its last line counts the requests: 104 served, 6 refused",
               logged("entropyd: stopping: requests served 104 (202356 bytes), refused 6, reseeds 104, health failures 0\n"));
    unlink(g_log);
}

int main(int argc, char **argv)
{
    g_prog = "entd_test";
    if (argc != 2) {
        fprintf(stderr, "usage: entd_test <entropyd>\n");
        return 2;
    }
    ok_st("cr_init", cr_init(0));
    ok_st("plat_init", plat_init());
    protocol();
    ntp();
    pool();
    program_errors();
    program(argv[1]);
    plat_done();
    zone_clean();
    printf("entd_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
