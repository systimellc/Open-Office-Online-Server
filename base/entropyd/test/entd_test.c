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
#include <fcntl.h>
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

static void pool(void)
{
    CR$CONTEXT(p);
    static const char perso[] = "entd_test";
    unsigned int st;
    st = pool_new(&p, 4, 1, 1, T64(perso, sizeof perso - 1));
    ok_st("pool_new at 1 bit per sample", st);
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

    ok_st("pool_new reseeding every 3", pool_new(&p, 4, 0, 3, T64(perso, 0)));
    for (st = 0; st < 7; st++) ok_st("pool_get", pool_get(&p, T64(g_a, 16), T64(perso, 0)));
    check_true("pool: every 3: 7 requests, reseeds before the 3rd and the 6th", pool_stat(&p, POOL_RESEEDS) == 2);
    check_true("pool: RDSEED switched off", pool_rdseed(&p) == 0);
    pool_free(&p);

    st = pool_new(&p, 30, 1, 1, T64(perso, 0));
    check_true("pool: 7.5 bits per jitter sample refused at start (ENT$_LOWENT), context left empty",
               st == ENT$_LOWENT && cr_ctx_empty(&p));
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
    (void) pool_new(&p, 0, 0, 1, T64(g_a, 0));
}

static void pool_every0(void)
{
    CR$CONTEXT(p);
    (void) pool_new(&p, 4, 0, 0, T64(g_a, 0));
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

/* runs the program with args (NULL-terminated) and waits: its exit status,
 * standard error into /dev/null */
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
        dup2(nul, 1);
        dup2(nul, 2);
        execv(prog, (char **) argv);
        _exit(127);
    }
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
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

static void program(const char *prog)
{
    struct stat sb;
    struct timespec pause = { 0, 50000000 };
    char raw[64];
    int i, status = 0, up = 0;
    pid_t pid;
    const struct dsc$descriptor *sock;

    snprintf(g_sock, sizeof g_sock, "/tmp/entd_test.%d.sock", (int) getpid());
    snprintf(raw, sizeof raw, "/tmp/entd_test.%d.raw", (int) getpid());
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
    check_true("program: --raw 200000 writes the file",
               run(prog, (const char *[]){ "--raw", "200000", raw, NULL }) == 0 && stat(raw, &sb) == 0 &&
                   sb.st_size == 200000);
    check_true("program: a file at the socket's path: the daemon does not start and leaves it",
               run(prog, (const char *[]){ "--socket", raw, NULL }) == 1 && stat(raw, &sb) == 0 && S_ISREG(sb.st_mode));
    unlink(raw);
    check_true("program: a socket path not of printable ASCII is a command-line error",
               run(prog, (const char *[]){ "--socket", "/tmp/\x01x", NULL }) == 2);

    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_WRONLY);
        dup2(nul, 2);
        execl(prog, prog, "--socket", g_sock, "--feed-kernel", (char *) NULL);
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
    check_true("daemon: a second one on the same socket does not start (exit 1)",
               run(prog, (const char *[]){ "--socket", g_sock, NULL }) == 1);
    check_true("daemon: and the first serves on", entc_get(sock, T64(g_a, 64)) == SS$_NORMAL);
    for (i = 0; i < 100; i++) status |= entc_get(sock, T64(g_a, 1 + i * 40)) != SS$_NORMAL;
    check_true("daemon: 100 requests of 1 .. 3961 bytes", status == 0);

    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    check_true("daemon: SIGTERM ends it with exit status 0", WIFEXITED(status) && WEXITSTATUS(status) == 0);
    check_true("daemon: its socket removed", stat(g_sock, &sb) != 0);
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
