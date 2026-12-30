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
 * posix_plat.c - plat.h for the Linux TEST build only
 *
 * Lets the portable core run on Linux against a mock WOPI host and the
 * real LibreOffice, so that everything outside src/win is tested end to
 * end. It is not a product: plain HTTP only, signatures via the openssl
 * command line, no sandbox. Test code may use the C library freely; the
 * rule "no C library memory/string functions" applies to src/ only.
 */
#define _GNU_SOURCE
#include "tdsc.h"
#include "plat.h"
#include "rnd.h"
#include "text.h"
#include "font.h"
#include "wframe.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <ftw.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

void plat_mutex_init(plat_mutex *m) { pthread_mutex_init(m, NULL); }
void plat_mutex_free(plat_mutex *m) { pthread_mutex_destroy(m); }
void plat_lock(plat_mutex *m) { pthread_mutex_lock(m); }
void plat_unlock(plat_mutex *m) { pthread_mutex_unlock(m); }

/* Test hook: the unit test moves the two clocks apart to check which one
 * each time-out depends on (a session's idle time on the monotonic clock,
 * the host's token expiry on the system time). Milliseconds added to what
 * the real clocks say; set once by a single-threaded test. */
static int64_t g_skew_wall, g_skew_mono;
void plat_test_skew(int64_t wall_ms, int64_t mono_ms)
{
    g_skew_wall += wall_ms;
    g_skew_mono += mono_ms;
}

uint64_t plat_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (uint64_t) ((int64_t) ((uint64_t) t.tv_sec * 1000u + (uint64_t) t.tv_nsec / 1000000u) + g_skew_wall);
}

uint64_t plat_ticks(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return 621355968000000000ULL + (uint64_t) t.tv_sec * 10000000ULL + (uint64_t) t.tv_nsec / 100u;
}

/* the test server ends with its process: nothing waits for it */
int plat_stopping(void)
{
    return 0;
}

/* The farm is the Windows service's (winfarm.c): the test server is no
 * node. WOPI_TEST_QUORUM_LOST names a file, and while that file exists
 * this platform says what a node without quorum says - so the end-to-end
 * test can take the quorum away and give it back while the server runs,
 * as a farm does. */
int plat_quorum_lost(void)
{
    const char *flag = getenv("WOPI_TEST_QUORUM_LOST");
    return flag && access(flag, F_OK) == 0;
}

uint64_t plat_mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t) ((int64_t) ((uint64_t) t.tv_sec * 1000u + (uint64_t) t.tv_nsec / 1000000u) + g_skew_mono);
}

int plat_random(struct dsc$descriptor *out)
{
    size_t n = out->dsc$w_length;
    return getrandom(out->dsc$a_pointer, n, 0) == (ssize_t) n;
}

/* ---- the entropy daemon ---------------------------------------------------
 * The test platform has none (plat.h: plat_entropyd_open 0, and rnd.c then
 * never asks and logs nothing), unless a test brings one:
 *
 * - WOPI_TEST_ENTROPYD, the path of the socket of an entropyd (the Linux
 *   build of base/entropyd) that the end-to-end test has started: the test
 *   server asks it as the service asks the daemon's pipe on Windows - one
 *   request a connection, the same four bytes there, the status byte and
 *   the bytes back (base/entropyd/src/proto.h). What Windows adds - whose
 *   pipe it is - has no counterpart here: src/win/winrnd.c is not tested
 *   by this.
 * - plat_test_entropyd, with which the unit test plays a daemon: one that
 *   gives bytes (all 0xA5, so that the test sees where a block came from),
 *   one that gives none, and one that answers one request and then no
 *   more. It returns how often the played daemon has been asked. */
static char g_entd_sock[100];
static int g_entd_play;          /* 0 no played daemon, 1 it gives, 2 it gives none, 3 it gives once more */
static int g_entd_asked;

int plat_test_entropyd(int play)
{
    g_entd_play = play;
    return g_entd_asked;
}

int plat_entropyd_open(struct dsc$descriptor *where)
{
    const char *sock = getenv("WOPI_TEST_ENTROPYD");
    g_entd_sock[0] = 0;
    if (sock && strlen(sock) < sizeof g_entd_sock) strcpy(g_entd_sock, sock);
    tset(where, g_entd_play ? "the unit test's daemon" : g_entd_sock);
    return g_entd_play != 0 || g_entd_sock[0] != 0;
}

void plat_entropyd_close(void)
{
    g_entd_sock[0] = 0;
}

/* all of the n bytes at p from the socket fd, each read within two seconds:
 * 1, or 0 with errno (0: the daemon closed the connection; ETIMEDOUT) */
static int entd_read(int fd, unsigned char *p, size_t n)
{
    struct pollfd pf = { fd, POLLIN, 0 };
    size_t done = 0;
    ssize_t k = 1;
    while (k > 0 && done < n) {
        k = poll(&pf, 1, 2000);
        if (k == 0) errno = ETIMEDOUT;
        if (k > 0) k = read(fd, p + done, n - done);
        if (k == 0) errno = 0;
        if (k > 0) done += (size_t) k;
    }
    return done == n;
}

int plat_entropyd(struct dsc$descriptor *out, struct dsc$descriptor *why)
{
    size_t n = out->dsc$w_length;
    unsigned char req[4] = { 'E', 1, (unsigned char) (n >> 8), (unsigned char) n }, status = 0xFF;
    struct sockaddr_un sa;
    char text[160];
    int fd, ok = 0;
    if (g_entd_play) {
        ok = g_entd_play != 2;
        g_entd_asked++;
        if (ok) mem_fill(out->dsc$a_pointer, 0xA5, n);
        else tset(why, "the unit test's daemon gives none");
        if (g_entd_play == 3) g_entd_play = 2;
        return ok;
    }
    mem_fill(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, g_entd_sock);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *) &sa, sizeof sa) != 0) {
        snprintf(text, sizeof text, "its socket %s cannot be reached: connect (errno %d)", g_entd_sock, errno);
    } else if (write(fd, req, sizeof req) != (ssize_t) sizeof req) {
        snprintf(text, sizeof text, "the request could not be written to its socket: write (errno %d)", errno);
    } else if (!entd_read(fd, &status, 1)) {
        snprintf(text, sizeof text, "its answer could not be read: read (errno %d)", errno);
    } else if (status != 0) {
        snprintf(text, sizeof text, status == 1 ? "it serves nothing now: its noise source failed a health test"
                                                : "it refused the request (status %d)", status);
    } else if (!entd_read(fd, (unsigned char *) out->dsc$a_pointer, n)) {
        snprintf(text, sizeof text, "its answer could not be read: read (errno %d)", errno);
    } else {
        ok = 1;
    }
    if (fd >= 0) close(fd);
    if (!ok) tset(why, text);
    return ok;
}

/* ---- HMAC-SHA-256 -------------------------------------------------------
 * Windows has it in CNG (winplat.c); this test platform links no
 * cryptographic library (signatures go through the openssl program), so
 * here it is written out: SHA-256 from FIPS 180-4, HMAC from RFC 2104. The
 * unit test holds it against the test cases of RFC 4231, and the
 * end-to-end test against Python's hmac module. Test code - the product
 * uses the system's. */
typedef struct { uint32_t h[8]; unsigned char blk[64]; size_t used; uint64_t total; } sha256_t;

static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(sha256_t *s, const unsigned char *p)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    uint32_t w[64], a[8], t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t) p[4 * i] << 24 | (uint32_t) p[4 * i + 1] << 16 | (uint32_t) p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; i++)
        w[i] = (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10)) + w[i - 7] +
               (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 16];
    for (i = 0; i < 8; i++) a[i] = s->h[i];
    for (i = 0; i < 64; i++) {
        t1 = a[7] + (rotr(a[4], 6) ^ rotr(a[4], 11) ^ rotr(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
        t2 = (rotr(a[0], 2) ^ rotr(a[0], 13) ^ rotr(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        a[7] = a[6]; a[6] = a[5]; a[5] = a[4]; a[4] = a[3] + t1;
        a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) s->h[i] += a[i];
}

static void sha256_init(sha256_t *s)
{
    static const uint32_t H0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, H0, sizeof H0);
    s->used = 0;
    s->total = 0;
}

static void sha256_add(sha256_t *s, const void *data, size_t n)
{
    const unsigned char *p = data;
    s->total += n;
    while (n) {
        size_t k = 64 - s->used < n ? 64 - s->used : n;
        memcpy(s->blk + s->used, p, k);
        s->used += k; p += k; n -= k;
        if (s->used == 64) { sha256_block(s, s->blk); s->used = 0; }
    }
}

static void sha256_end(sha256_t *s, unsigned char out[32])
{
    uint64_t bits = s->total * 8;
    unsigned char pad[72] = { 0x80 }, len[8];
    size_t padn = (s->used < 56 ? 56 : 120) - s->used;
    int i;
    for (i = 0; i < 8; i++) len[i] = (unsigned char) (bits >> (56 - 8 * i));
    sha256_add(s, pad, padn);
    sha256_add(s, len, 8);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (unsigned char) (s->h[i] >> 24); out[4 * i + 1] = (unsigned char) (s->h[i] >> 16);
        out[4 * i + 2] = (unsigned char) (s->h[i] >> 8); out[4 * i + 3] = (unsigned char) s->h[i];
    }
}

int plat_hmac_sha256(const struct dsc$descriptor *key_d, const struct dsc$descriptor *data_d, unsigned char out[32])
{
    const void *key = key_d->dsc$a_pointer, *data = data_d->dsc$a_pointer;
    size_t klen = key_d->dsc$w_length, n = data_d->dsc$w_length;
    unsigned char k[64] = { 0 }, pad[64], inner[32];
    sha256_t s;
    int i;
    /* a key longer than a block is replaced by its hash (RFC 2104, 2.) */
    if (klen > 64) { sha256_init(&s); sha256_add(&s, key, klen); sha256_end(&s, k); }
    else memcpy(k, key, klen);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&s); sha256_add(&s, pad, 64); sha256_add(&s, data, n); sha256_end(&s, inner);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&s); sha256_add(&s, pad, 64); sha256_add(&s, inner, 32); sha256_end(&s, out);
    return 1;
}

static pthread_mutex_t g_log = PTHREAD_MUTEX_INITIALIZER;
static int g_log_level = 3;   /* LoggingLevel 1..5; 3 (INFO) until configured */

void plat_log_set_level(int logging_level)
{
    if (logging_level >= 1 && logging_level <= 5) g_log_level = logging_level;
}

void plat_log_set_keep_days(int days)
{
    /* the test build logs to stderr and keeps no files to rotate or clean up */
    (void) days;
}

void plat_log(int level, const struct dsc$descriptor *msg)
{
    static const char *lv[] = { "INFO", "WARN", "ERROR", "DEBUG", "TRACE" };
    /* lowest LoggingLevel at which each level is written, indexed by the enum
     * value (INFO=0..TRACE=4): ERROR shows from 1, WARN from 2, INFO from 3,
     * DEBUG from 4, TRACE from 5 - so a line is written only when enabled. */
    static const int need[] = { 3, 2, 1, 4, 5 };
    $DESCRIPTOR_D(clean);
    if (level < 0 || level > 4 || need[level] > g_log_level) return;
    /* one message, one line - as on Windows (text.h, log_clean) */
    if (!$VMS_STATUS_SUCCESS(log_clean(&clean, msg, LOG_LINE_MAX))) return;
    pthread_mutex_lock(&g_log);
    fprintf(stderr, "[%s] %.*s\n", lv[level], (int) clean.dsc$w_length, clean.dsc$a_pointer);
    pthread_mutex_unlock(&g_log);
    str$free1_dx(&clean);
}

static char *z(const struct dsc$descriptor *s)
{
    char *r = malloc(s->dsc$w_length + 1);
    memcpy(r, s->dsc$a_pointer, s->dsc$w_length);
    r[s->dsc$w_length] = 0;
    return r;
}

int plat_mkdir(const struct dsc$descriptor *path)
{
    char *p = z(path);
    int ok = mkdir(p, 0700) == 0 || errno == EEXIST;
    free(p);
    return ok;
}

/* plat.h: the owner alone, and only if this call made it */
int plat_mkdir_closed(const struct dsc$descriptor *path)
{
    char *f = z(path);
    int ok = mkdir(f, 0700) == 0;
    free(f);
    return ok;
}

int plat_mkdir_job(const config *c, struct dsc$descriptor *path)
{
    unsigned char r[12];
    struct dsc$descriptor r_d;
    $DESCRIPTOR_D(jobs);
    int ok;
    mem_fill(r, 0, sizeof r);
    dsc_view(&r_d, r, sizeof r);
    if (!rnd_bytes(&r_d)) return 0;
    (void) TSET_DX(&jobs, &c->data_dir);
    tadd(&jobs, "/jobs");
    plat_mkdir(&jobs);
    ok = TSET_DX(path, &jobs) && tadd_c(path, '/') && $VMS_STATUS_SUCCESS(dsc_append_hex(path, &r_d)) &&
         plat_mkdir(path);
    str$free1_dx(&jobs);
    return ok;
}

/* A new file only, as on Windows (winplat.c, plat_write_file: CREATE_NEW,
 * "never write through a file someone placed there"): a file that exists
 * already is not written. The same here, so that the tests find code that
 * would write a file twice, which works on Linux and fails on Windows (a
 * section's GetFile after a cobalt answer to the same name did). */
int plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data)
{
    const void *p = data->dsc64$pq_pointer;
    size_t n = p ? (size_t) data->dsc64$q_length : 0;
    char *f = z(path);
    int fd = open(f, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    int ok = fd >= 0 && write(fd, p, n) == (ssize_t) n;
    if (fd >= 0) close(fd);
    free(f);
    return ok;
}

/* A file a worker wrote is opened only if it is a plain file: no symbolic
 * link, and no second name (hard link) - as on Windows, where every such
 * file goes through open_plain_file (winplat.c), so that a worker cannot
 * point the service at a file it may not read itself. -1 otherwise. */
static int open_for_read(const struct dsc$descriptor *path, struct stat *st, int one_name)
{
    char *f = z(path);
    int fd = open(f, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    free(f);
    if (fd >= 0 && (fstat(fd, st) != 0 || !S_ISREG(st->st_mode) || (one_name && st->st_nlink != 1))) {
        close(fd);
        fd = -1;
    }
    return fd;
}

static int open_plain(const struct dsc$descriptor *path, struct stat *st)
{
    return open_for_read(path, st, 1);
}

int64_t plat_file_size(const struct dsc$descriptor *path)
{
    struct stat st;
    int fd = open_plain(path, &st);
    if (fd < 0) return -1;
    close(fd);
    return (int64_t) st.st_size;
}

/* the open file fd to its end into into, at most max bytes, and closed */
static int read_whole(int fd, buf *into, uint64_t max)
{
    unsigned char part[8192];
    struct dsc64$descriptor v;
    uint64_t got = 0;
    int ok = 1;
    if (fd < 0) return 0;
    for (;;) {
        ssize_t k = read(fd, part, sizeof part);
        if (k < 0) { ok = 0; break; }
        if (k == 0) break;
        if ((uint64_t) k > max - got) { ok = 0; break; }
        got += (uint64_t) k;
        if (!$VMS_STATUS_SUCCESS(dsc64_view(&v, part, (size_t) k)) || !buf_append64(into, &v)) { ok = 0; break; }
    }
    close(fd);
    return ok && !into->failed;
}

int plat_read_file(const struct dsc$descriptor *path, buf *into, uint64_t max)
{
    struct stat st;
    return read_whole(open_plain(path, &st), into, max);
}

/* plat.h: a font file may have a second name, as the fonts of Windows have */
int plat_read_font(const struct dsc$descriptor *path, buf *into, uint64_t max)
{
    struct stat st;
    return read_whole(open_for_read(path, &st, 0), into, max);
}

/* plat.h. The tests have no DLLs: tools/mk_lang.py --blobs writes the
 * records a DLL would give into WOPI_UI_DIR/<tag>.ui, and that is what is
 * read here. Without WOPI_UI_DIR there are no languages but English. */
int plat_ui_load(const struct dsc$descriptor *tag, unsigned int count, buf *into)
{
    const char *dir = getenv("WOPI_UI_DIR");
    char path[4096];
    struct dsc$descriptor p;
    (void) count;
    if (!dir || snprintf(path, sizeof path, "%s/%.*s.ui", dir, (int) tag->dsc$w_length, tag->dsc$a_pointer) >=
                    (int) sizeof path)
        return 0;
    p.dsc$w_length = (unsigned short) strlen(path);
    p.dsc$b_dtype = DSC$K_DTYPE_T;
    p.dsc$b_class = DSC$K_CLASS_S;
    p.dsc$a_pointer = path;
    return plat_read_file(&p, into, 4u << 20);
}

int plat_read_head(const struct dsc$descriptor *path, struct dsc$descriptor *head)
{
    char *p = head->dsc$a_pointer;
    size_t n = head->dsc$w_length;
    struct stat st;
    int fd = open_plain(path, &st);
    int ok = fd >= 0 && read(fd, p, n) == (ssize_t) n;
    if (fd >= 0) close(fd);
    return ok;
}

/* The walk of plat_fonts_copy and plat_fonts_list (plat.h): with paths the
 * full path of each font file is appended to it, a line feed after it, and
 * nothing is copied - a name with a control character in it would not be
 * a line, and is passed over. The order of a directory is whatever readdir
 * gives; the tests that depend on which files a limit leaves out use one
 * file. */
static int fonts_walk(const struct dsc$descriptor *from, const struct dsc$descriptor *to, buf *paths,
                      unsigned max_files, uint64_t max_bytes, fonts_found *found)
{
    char *dir = z(from), *todir = to ? z(to) : NULL;
    DIR *d = opendir(dir);
    struct dirent *e;
    mem_fill(found, 0, sizeof *found);
    while (d && (e = readdir(d)) != NULL) {
        char src[PATH_MAX], dst[PATH_MAX], block[65536];
        unsigned char head[16];
        struct dsc$descriptor head_d;
        struct dsc$descriptor name;
        struct stat st;
        ssize_t k;
        int in, out = -1, ok = 1, named, plain;
        named = $VMS_STATUS_SUCCESS(dsc_view(&name, e->d_name, strlen(e->d_name))) && font_file_name(&name);
        if (snprintf(src, sizeof src, "%s/%s", dir, e->d_name) >= (int) sizeof src) continue;
        /* a link is not opened (O_NOFOLLOW), a file of another account's
         * may not be: both are "named like a font and not taken" */
        in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (in < 0) {
            found->refused += named ? 1u : 0u;
            continue;
        }
        plain = fstat(in, &st) == 0 && S_ISREG(st.st_mode);
        dsc_view(&head_d, head, sizeof head);
        if (!plain || read(in, head, sizeof head) != (ssize_t) sizeof head ||
            font_sfnt_kind(&head_d) == FONT_NONE) {
            /* a directory with such a name is a directory */
            if (named && plain) found->refused++;
            close(in);
            continue;
        }
        if (found->files >= max_files || (uint64_t) st.st_size > max_bytes - found->bytes) {
            found->more = 1;
            close(in);
            continue;
        }
        if (paths) {
            struct dsc$descriptor line;
            const char *c;
            for (c = e->d_name; ok && *c; c++) ok = (unsigned char) *c >= 0x20;
            ok = ok && $VMS_STATUS_SUCCESS(dsc_view(&line, src, strlen(src))) && buf_append(paths, &line) &&
                 $VMS_STATUS_SUCCESS(dsc_view(&line, "\n", 1)) && buf_append(paths, &line);
        } else if (todir) {
            ok = snprintf(dst, sizeof dst, "%s/%s", todir, e->d_name) < (int) sizeof dst &&
                 (out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) >= 0 &&
                 write(out, head, sizeof head) == (ssize_t) sizeof head;
            while (ok && (k = read(in, block, sizeof block)) > 0) ok = write(out, block, (size_t) k) == k;
            if (out >= 0) close(out);
            if (!ok && out >= 0) unlink(dst);
        }
        close(in);
        if (ok) {
            found->files++;
            found->bytes += (uint64_t) st.st_size;
        }
    }
    if (d) closedir(d);
    free(dir);
    free(todir);
    return d != NULL;
}

int plat_fonts_copy(const struct dsc$descriptor *from, const struct dsc$descriptor *to, unsigned max_files,
                    uint64_t max_bytes, fonts_found *found)
{
    return fonts_walk(from, to, NULL, max_files, max_bytes, found);
}

int plat_fonts_list(const struct dsc$descriptor *dir, buf *paths, unsigned max_files)
{
    fonts_found found;
    return fonts_walk(dir, NULL, paths, max_files, UINT64_MAX, &found) && !paths->failed;
}

static int rm_one(const char *p, const struct stat *s, int flag, struct FTW *f)
{
    (void) s; (void) flag; (void) f;
    remove(p);
    return 0;
}

void plat_remove_tree(const struct dsc$descriptor *path)
{
    char *f = z(path);
    nftw(f, rm_one, 16, FTW_DEPTH | FTW_PHYS);
    free(f);
}

/* ---- HTTP client: plain HTTP/1.1, Connection: close ------------------ */
static int addr_ok(const config *c, const struct sockaddr *sa)
{
    struct dsc64$descriptor ip;        /* the address's bytes, as a string */
    if (sa->sa_family == AF_INET) {
        dsc64_view(&ip, &((const struct sockaddr_in *) sa)->sin_addr, sizeof(struct in_addr));
        return policy_ip_allowed(c, 4, &ip);
    }
    if (sa->sa_family == AF_INET6) {
        dsc64_view(&ip, &((const struct sockaddr_in6 *) sa)->sin6_addr, sizeof(struct in6_addr));
        return policy_ip_allowed(c, 6, &ip);
    }
    return 0;
}

int plat_http_get(const config *c, http_get *g)
{
    char *host = z(&g->url->host), port[8], *req = NULL;
    struct addrinfo hints, *ai = NULL, *a;
    int fd = -1, ok = 0, i;
    size_t rl = 0, cap = 0;
    char *resp = NULL, *bodybuf = NULL;
    size_t breq = 0;
    FILE *out = NULL;

    if (g->url->https) { tset(&g->err, "test build: https not supported"); goto done; }
    if (!g->plain_ok) { tset(&g->err, "plain HTTP not allowed"); goto done; }
    snprintf(port, sizeof port, "%u", g->url->port);
    mem_fill(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &ai) != 0) { tset(&g->err, "cannot resolve"); goto done; }
    /* every address must pass, not just the first one used */
    for (a = ai; a; a = a->ai_next)
        if (!addr_ok(c, a->ai_addr)) { tset(&g->err, "address not allowed"); goto done; }
    for (a = ai; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) != 0) { close(fd); fd = -1; }
    }
    if (fd < 0) { tset(&g->err, "cannot connect"); goto done; }
    {
        size_t n = 0;
        const char *meth = g->method ? g->method->dsc$a_pointer : "GET";
        int mlen = g->method ? (int) g->method->dsc$w_length : 3;
        /* the POST body (PutFile) is read whole into memory: test documents
         * are small, and this is the test build only */
        if (g->req_file && g->req_len) {
            struct stat fst;
            int bfd = open_plain(g->req_file, &fst);      /* a worker wrote it */
            if (bfd >= 0) {
                bodybuf = malloc(g->req_len);
                while (bodybuf && breq < g->req_len) {
                    ssize_t k = read(bfd, bodybuf + breq, g->req_len - breq);
                    if (k <= 0) break;
                    breq += (size_t) k;
                }
                close(bfd);
            }
            if (!bodybuf || breq != g->req_len) { tset(&g->err, "cannot read upload body"); goto done; }
        }
        cap = 4096 + (g->url->path).dsc$w_length + (g->url->query).dsc$w_length;
        for (i = 0; i < g->nh; i++) cap += http_hname(g, (unsigned) i)->dsc$w_length + http_hval(g, (unsigned) i)->dsc$w_length + 4;
        req = malloc(cap);
        n += sprintf(req + n, "%.*s %.*s%s%.*s HTTP/1.1\r\nHost: %s:%s\r\nConnection: close\r\n"
                              "User-Agent: WopiServer-test\r\nContent-Length: %zu\r\n",
                     mlen, meth,
                     (int) (g->url->path).dsc$w_length, (g->url->path).dsc$a_pointer, (g->url->query).dsc$w_length ? "?" : "",
                     (int) (g->url->query).dsc$w_length, (g->url->query).dsc$a_pointer, host, port, breq);
        for (i = 0; i < g->nh; i++)
            n += sprintf(req + n, "%.*s: %.*s\r\n", (int) http_hname(g, (unsigned) i)->dsc$w_length, http_hname(g, (unsigned) i)->dsc$a_pointer,
                         (int) http_hval(g, (unsigned) i)->dsc$w_length, http_hval(g, (unsigned) i)->dsc$a_pointer);
        n += sprintf(req + n, "\r\n");
        if (write(fd, req, n) != (ssize_t) n) { tset(&g->err, "write failed"); goto done; }
        if (breq && write(fd, bodybuf, breq) != (ssize_t) breq) { tset(&g->err, "write failed"); goto done; }
    }
    cap = 65536;
    resp = malloc(cap);
    for (;;) {
        ssize_t k;
        if (rl == cap) {
            if (cap > g->max_body + 65536) { tset(&g->err, "response too large"); goto done; }
            cap *= 2;
            resp = realloc(resp, cap);
        }
        k = read(fd, resp + rl, cap - rl);
        if (k < 0) { tset(&g->err, "read failed"); goto done; }
        if (k == 0) break;
        rl += (size_t) k;
    }
    {
        char *hend = memmem(resp, rl, "\r\n\r\n", 4);
        size_t blen;
        if (!hend || rl < 12 || memcmp(resp, "HTTP/1.", 7) != 0) { tset(&g->err, "bad response"); goto done; }
        g->status = atoi(resp + 9);
        /* capture the response headers the caller asked for (X-WOPI-Lock,
         * X-WOPI-ServerError ...); hend + 2 so that the last header line,
         * whose CRLF starts the blank line, is found as well */
        for (i = 0; i < g->nwant; i++) {
            char *nm = z(http_want(g, (unsigned) i)), *p = resp;
            size_t nlen = http_want(g, (unsigned) i)->dsc$w_length;
            str$free1_dx(http_got(g, (unsigned) i));
            while (p < hend + 2) {
                char *eol = memmem(p, (size_t) (hend + 2 - p), "\r\n", 2), *colon;
                if (!eol) break;
                colon = memchr(p, ':', (size_t) (eol - p));
                if (colon && (size_t) (colon - p) == nlen && strncasecmp(p, nm, nlen) == 0) {
                    char *v = colon + 1;
                    struct dsc$descriptor hv;
                    while (v < eol && *v == ' ') v++;
                    dsc_view(&hv, v, (size_t) (eol - v));
                    str$copy_dx(http_got(g, (unsigned) i), &hv);
                    break;
                }
                p = eol + 2;
            }
            free(nm);
        }
        hend += 4;
        blen = rl - (size_t) (hend - resp);
        if (blen > g->max_body) { tset(&g->err, "body exceeds limit"); goto done; }
        g->body_len = blen;
        if (g->body) {
            struct dsc64$descriptor got;
            dsc64_view(&got, hend, blen);
            if (!buf_append64(g->body, &got)) { tset(&g->err, "buffer"); goto done; }
        } else if (g->file) {
            /* a new file only, as the Windows client writes a body
             * (httpclient.c: CREATE_NEW) - see plat_write_file */
            char *f = z(g->file);
            int ofd = open(f, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            out = ofd >= 0 ? fdopen(ofd, "wb") : NULL;
            if (ofd >= 0 && !out) close(ofd);
            free(f);
            if (!out || fwrite(hend, 1, blen, out) != blen) { tset(&g->err, "cannot write file"); goto done; }
        }
    }
    ok = 1;
done:
    if (out) fclose(out);
    if (fd >= 0) close(fd);
    if (ai) freeaddrinfo(ai);
    free(req);
    free(resp);
    free(bodybuf);
    free(host);
    return ok;
}

/* ---- UNC paths: \\server\share\rest -> $WOPI_TEST_UNC_ROOT/server/share/rest
 * The core has checked the path (unc_check: no "..", no empty or dot
 * components), so the mapping cannot leave the root. Like the Windows
 * version: only a plain file, no symbolic link, at most max bytes. */
int plat_unc_read(const config *c, const struct dsc$descriptor *unc, uint64_t max, const struct dsc$descriptor *dst, struct dsc$descriptor *err)
{
    const char *root = getenv("WOPI_TEST_UNC_ROOT");
    char path[4096], *d = NULL;
    size_t n = 0, i;
    int in = -1, out = -1, rc = FETCH_FAILED;
    struct stat st;
    char buf[65536];
    ssize_t k;
    uint64_t total = 0;
    (void) c;
    if (!root) { tset(err, "WOPI_TEST_UNC_ROOT not set"); return FETCH_FAILED; }
    n = (size_t) snprintf(path, sizeof path, "%s/", root);
    for (i = 2; i < unc->dsc$w_length && n + 1 < sizeof path; i++) path[n++] = unc->dsc$a_pointer[i] == '\\' ? '/' : unc->dsc$a_pointer[i];
    path[n] = 0;
    in = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) {
        tset(err, "open failed");
        return errno == ENOENT || errno == ENOTDIR ? FETCH_NOTFOUND : errno == EACCES ? FETCH_DENIED : FETCH_FAILED;
    }
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) { tset(err, "not a plain file"); goto done; }
    if ((uint64_t) st.st_size > max) { tset(err, "file too large"); rc = FETCH_TOOBIG; goto done; }
    d = malloc(dst->dsc$w_length + 1);
    memcpy(d, dst->dsc$a_pointer, dst->dsc$w_length);
    d[dst->dsc$w_length] = 0;
    out = open(d, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0) { tset(err, "cannot create the job file"); goto done; }
    while ((k = read(in, buf, sizeof buf)) > 0) {
        total += (uint64_t) k;
        if (total > max) { tset(err, "file grew beyond the limit"); rc = FETCH_TOOBIG; goto done; }
        if (write(out, buf, (size_t) k) != k) { tset(err, "write failed"); goto done; }
    }
    rc = k == 0 ? FETCH_OK : FETCH_FAILED;
done:
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    free(d);
    return rc;
}

/* ---- proof keys: $WOPI_TEST_KEYS/{A,B}.pem and {A,B}.mod (hex) --------- */
static const char *keydir(void)
{
    const char *k = getenv("WOPI_TEST_KEYS");
    return k ? k : ".";
}

int plat_proof_sign(int old, const struct dsc64$descriptor *data_d, struct dsc$descriptor *sig_d)
{
    const char *data = data_d->dsc64$pq_pointer;
    size_t n = data ? (size_t) data_d->dsc64$q_length : 0;
    unsigned char sig[1024];
    size_t cap = sizeof sig, got = 0, *len = &got;
    unsigned short sig_n;
    char din[64], dsig[80], key[512];
    int fd, st;
    pid_t pid;
    FILE *f;
    snprintf(din, sizeof din, "/tmp/wopi-proof-%d-XXXXXX", (int) getpid());
    fd = mkstemp(din);
    if (fd < 0) return 0;
    if (write(fd, data, n) != (ssize_t) n) { close(fd); unlink(din); return 0; }
    close(fd);
    snprintf(dsig, sizeof dsig, "%s.sig", din);
    snprintf(key, sizeof key, "%s/%s.pem", keydir(), old ? "B" : "A");
    pid = fork();
    if (pid == 0) {
        execlp("openssl", "openssl", "dgst", "-sha256", "-sign", key, "-out", dsig, din, (char *) NULL);
        _exit(127);
    }
    waitpid(pid, &st, 0);
    unlink(din);
    f = fopen(dsig, "rb");
    if (!f) return 0;
    *len = fread(sig, 1, cap, f);
    fclose(f);
    unlink(dsig);
    str$free1_dx(sig_d);
    if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0 && *len > 0)) return 0;
    sig_n = (unsigned short) got;
    return $VMS_STATUS_SUCCESS(str$copy_r(sig_d, &sig_n, (const char *) sig));
}

int plat_proof_public(int old, struct dsc$descriptor *modulus, struct dsc$descriptor *exponent)
{
    char path[512], hex[2100];
    unsigned char bytes[1050];
    unsigned short nbytes = 0, three = 3;
    size_t n, i;
    FILE *f;
    static const unsigned char e[3] = { 1, 0, 1 };
    snprintf(path, sizeof path, "%s/%s.mod", keydir(), old ? "B" : "A");
    f = fopen(path, "r");
    if (!f) return 0;
    n = fread(hex, 1, sizeof hex - 1, f);
    fclose(f);
    while (n && (hex[n - 1] == '\n' || hex[n - 1] == '\r')) n--;
    for (i = 0; i + 1 < n; i += 2) {
        unsigned v;
        unsigned char b;
        if (sscanf(hex + i, "%2x", &v) != 1) return 0;
        b = (unsigned char) v;
        bytes[nbytes++] = b;
    }
    return $VMS_STATUS_SUCCESS(str$copy_r(modulus, &nbytes, (const char *) bytes)) &&
           $VMS_STATUS_SUCCESS(str$copy_r(exponent, &three, (const char *) e));
}

/*
 * The limits the job object puts on a worker on Windows (sandbox.c,
 * make_job), as far as this system has them: memory - the private writable
 * memory of the process, which is what the worker's zones and LibreOffice's
 * heap are - to WorkerMemoryMB or, for an edit worker, EditWorkerMemoryMB;
 * and for a conversion the processor time to ConversionTimeoutSec. Called
 * in the child, between fork and exec.
 *
 * Without them this platform let a worker have whatever it took, and two
 * defects of the edit worker could not show in any test: it never freed a
 * tile, and on Windows it ran under the converter's limit on processor
 * time. A test platform that is kinder than production hides exactly the
 * failures production has.
 */
static void worker_limits(const config *c, int for_edit)
{
    struct rlimit rl;
    rl.rlim_cur = rl.rlim_max = (rlim_t) (for_edit ? c->edit_mem_mb : c->worker_mem_mb) * 1024u * 1024u;
    setrlimit(RLIMIT_DATA, &rl);
    if (!for_edit) {
        rl.rlim_cur = rl.rlim_max = (rlim_t) c->conv_timeout_s;
        setrlimit(RLIMIT_CPU, &rl);
    }
}

/* ---- worker: fork/exec with a timeout ----------------------------------- */
/*
 * The Windows sandbox, as far as the self-test's diagnosis needs one here:
 * WOPI_TEST_SANDBOX_BLOCK names the restrictions LibreOffice "does not run
 * under" in this test. Terms separated by commas; a term is one name or
 * several joined by '+' (sids, mitigations, lowil, trial) and blocks a
 * worker whose configuration has all of them switched on:
 *   sids,mitigations     each of the two is enough
 *   mitigations+lowil    only the two together
 *   trial                the self-test's try of the two mitigation policies
 *                        not yet in use (config.h, sandbox_trial), which on
 *                        Windows come with the mitigations only
 * Returns 0 if the worker may run, otherwise the exit code it is to have
 * ended with - a different one for each term, as on Windows each
 * restriction fails in its own way.
 */
static unsigned long sandbox_blocks(const config *c)
{
    static const unsigned long codes[] = { 0xC0000142ul, 0xC0000022ul, 0xC0000135ul };
    const char *e = getenv("WOPI_TEST_SANDBOX_BLOCK");
    unsigned term = 0;
    while (e && *e) {
        int all = 1, any = 0;
        while (*e && *e != ',') {
            size_t n = strcspn(e, "+,");
            int on = n == 4 && !memcmp(e, "sids", 4) ? c->sandbox_sids
                   : n == 11 && !memcmp(e, "mitigations", 11) ? c->sandbox_mitigations
                   : n == 5 && !memcmp(e, "lowil", 5) ? c->sandbox_lowil
                   : n == 5 && !memcmp(e, "trial", 5) ? c->sandbox_trial && c->sandbox_mitigations : 0;
            if (!on) all = 0;
            any = 1;
            e += n;
            if (*e == '+') e++;
        }
        if (any && all) return codes[term % (sizeof codes / sizeof codes[0])];
        if (*e == ',') e++;
        term++;
    }
    return 0;
}

int plat_run_worker(const config *c, const struct dsc$descriptor *profile, const struct dsc$descriptor *in, const struct dsc$descriptor *out, struct dsc$descriptor *err)
{
    char *w = z(&c->worker_path), *lo = z(&c->lo_program_dir), *p = z(profile), *i = z(in), *o = z(out);
    uint64_t end = plat_mono_ms() + (uint64_t) c->conv_timeout_s * 1000u;
    int st = 0, rc = CONV_FAILED;
    unsigned long blocked = sandbox_blocks(c);
    pid_t pid;
    if (blocked) {
        /* as src/win/sandbox.c reports a worker that Windows ended */
        wx_text(err, blocked, 0);
        goto done;
    }
    pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_WRONLY);
        if (!getenv("WOPI_TEST_WORKER_STDERR")) dup2(nul, 2);
        dup2(nul, 1);
        worker_limits(c, 0);
        execl(w, w, lo, p, i, o, (char *) NULL);
        _exit(127);
    }
    if (pid < 0) { rc = CONV_NOSTART; goto done; }
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (plat_mono_ms() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            rc = CONV_TIMEOUT;
            tset(err, "timeout");
            goto done;
        }
        usleep(20000);
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) rc = CONV_OK;
    else wx_text(err, WIFEXITED(st) ? (unsigned long) WEXITSTATUS(st) : 0, WIFSIGNALED(st) ? WTERMSIG(st) : 0);
done:
    free(w); free(lo); free(p); free(i); free(o);
    return rc;
}

/* ---- editing worker (test build) -------------------------------------- *
 * The Linux counterpart of src/win/editworker.c: the worker binary is run
 * with its stdin/stdout on pipes (no sandbox in the test build) and driven
 * with the same length-prefixed frames. Enough to exercise the service's
 * edit session and the browser path against the mock worker; the real
 * sandboxing and LibreOfficeKit run on Windows.                            */
struct edit_worker {
    pid_t pid;
    int   wr;      /* to the worker's stdin  */
    int   rd;      /* from the worker's stdout */
    int   reaped;  /* waitpid has collected it: the pid may be reused, so it
                      must never be signalled again */
};

edit_worker *plat_edit_start(const config *c, const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                             const struct dsc$descriptor *in, struct dsc$descriptor *err)
{
    int inp[2], outp[2];
    edit_worker *w = calloc(1, sizeof *w);
    /* in NULL: a warm worker, whose document comes with its first frame */
    char *wk = z(&c->worker_path), *lo = z(lodir), *p = z(profile), *i = in ? z(in) : strdup("-");
    /* O_CLOEXEC: the service's ends must not leak into workers started
     * later; the child's dup2 to 0/1 clears the flag on its own copies */
    if (!w || !wk || !lo || !p || !i || pipe2(inp, O_CLOEXEC) || pipe2(outp, O_CLOEXEC)) {
        tset(err, "cannot start the edit worker");
        free(w); free(wk); free(lo); free(p); free(i);
        return NULL;
    }
    w->pid = fork();
    if (w->pid == 0) {
        dup2(inp[0], 0);
        dup2(outp[1], 1);
        close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]);
        worker_limits(c, 1);
        execl(wk, wk, lo, p, in ? "edit" : "warm", i, (char *) NULL);
        _exit(127);
    }
    close(inp[0]);
    close(outp[1]);
    w->wr = inp[1];
    w->rd = outp[0];
    free(wk); free(lo); free(p); free(i);
    if (w->pid < 0) { tset(err, "fork failed"); close(w->wr); close(w->rd); free(w); return NULL; }
    return w;
}

static int wr_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) { ssize_t k = write(fd, c, n); if (k <= 0) return 0; c += k; n -= (size_t) k; }
    return 1;
}
/* read exactly n bytes before the deadline (plat_mono_ms clock): 1 done,
 * 0 the worker closed its end or the read failed, -1 the deadline passed.
 * poll() also wakes on POLLHUP, so a dead worker is seen at once. */
static int rd_all_dl(int fd, void *p, size_t n, uint64_t deadline)
{
    char *c = p;
    while (n) {
        struct pollfd pfd;
        uint64_t now = plat_mono_ms();
        int ms, k;
        if (now >= deadline) return -1;
        ms = deadline - now > (uint64_t) INT_MAX ? INT_MAX : (int) (deadline - now);
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        k = poll(&pfd, 1, ms);
        if (k < 0) { if (errno == EINTR) continue; return 0; }
        if (k == 0) return -1;
        {
            ssize_t got = read(fd, c, n);
            if (got <= 0) return 0;
            c += got;
            n -= (size_t) got;
        }
    }
    return 1;
}

int plat_edit_send(edit_worker *w, unsigned char type, const struct dsc64$descriptor *pl, struct dsc$descriptor *err)
{
    const void *payload = pl->dsc64$pq_pointer;
    size_t n = payload ? (size_t) pl->dsc64$q_length : 0;
    unsigned char len4[4];
    uint32_t len = (uint32_t) (n + 1);
    len4[0] = len >> 24; len4[1] = len >> 16; len4[2] = len >> 8; len4[3] = (unsigned char) len;
    if (!wr_all(w->wr, len4, 4) || !wr_all(w->wr, &type, 1) || (n && !wr_all(w->wr, payload, n))) {
        tset(err, "edit worker write failed");
        return 0;
    }
    return 1;
}

int plat_edit_recv(edit_worker *w, unsigned char *type, buf *body, size_t max, unsigned timeout_ms,
                   struct dsc$descriptor *err)
{
    unsigned char len4[4], *mem = NULL;
    uint32_t len;
    size_t paylen;
    uint64_t deadline = plat_mono_ms() + timeout_ms;   /* one deadline for the whole frame */
    int k;
    if ((k = rd_all_dl(w->rd, len4, 4, deadline)) <= 0) goto fail;
    len = ((uint32_t) len4[0] << 24) | ((uint32_t) len4[1] << 16) | ((uint32_t) len4[2] << 8) | len4[3];
    if (len < 1 || len - 1 > max) { tset(err, "edit worker frame too large"); return 0; }
    if ((k = rd_all_dl(w->rd, type, 1, deadline)) <= 0) goto fail;
    paylen = len - 1;
    if (paylen) {
        mem = malloc(paylen);
        if (!mem) { tset(err, "out of memory"); return 0; }
        if ((k = rd_all_dl(w->rd, mem, paylen, deadline)) <= 0) { free(mem); goto fail; }
        {
            struct dsc64$descriptor got;
            dsc64_view(&got, mem, paylen);
            buf_append64(body, &got);
        }
        free(mem);
    }
    return 1;
fail:
    tset(err, k < 0 ? "edit worker did not answer in time" : "edit worker closed");
    return 0;
}

int plat_edit_alive(edit_worker *w)
{
    int st;
    if (w->reaped) return 0;
    if (waitpid(w->pid, &st, WNOHANG) == w->pid) { w->reaped = 1; return 0; }
    return 1;
}

void plat_edit_stop(edit_worker *w)
{
    int st;
    if (!w) return;
    close(w->wr);
    close(w->rd);
    if (!w->reaped) {
        kill(w->pid, SIGKILL);          /* cannot be caught or ignored ...  */
        waitpid(w->pid, &st, 0);        /* ... so this returns promptly    */
    }
    free(w);
}
