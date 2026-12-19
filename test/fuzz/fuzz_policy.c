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
 * fuzz_policy.c - the three decisions of config.h that take bytes from
 * outside: is this the path of a WOPI file, which application opens this
 * file name, may the server connect to this address
 *
 * None of them can crash in an interesting way; each can say yes where it
 * must say no. So each is asked a second time:
 *
 *   policy_wopisrc_path   by a second implementation, written here from
 *                         the wording in config.h (split the path, look at
 *                         each segment as a server would after decoding
 *                         it)
 *   policy_app_for        by a plain walk through the same table
 *   policy_ip_allowed     by itself: an IPv4 address must get the same
 *                         answer in every IPv6 spelling that carries it,
 *                         and the ranges config.h lists must be refused
 */
#include "fuzz.h"
#include "config.h"

/* ---- the path of a WOPISrc ---------------------------------------------- */
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* one segment with every %XX decoded, as the host will see it; 0 if it
 * does not fit (then it is no dot segment either) */
static size_t decoded(const char *s, size_t n, char *out, size_t cap)
{
    size_t i = 0, k = 0;
    while (i < n) {
        int c = (unsigned char) s[i], h, l;
        if (c == '%' && n - i >= 3) {
            h = lower(s[i + 1]);
            l = lower(s[i + 2]);
            h = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1;
            l = l >= '0' && l <= '9' ? l - '0' : l >= 'a' && l <= 'f' ? l - 'a' + 10 : -1;
            if (h >= 0 && l >= 0) { c = h * 16 + l; i += 2; }
        }
        i++;
        if (k == cap) return 0;
        out[k++] = (char) c;
    }
    return k;
}

static int should_be_wopi_path(const char *p, size_t n)
{
    size_t i = 0, nseg = 0, k, *start, *len;
    int verdict = 0;
    if (n == 0 || p[0] != '/') return 0;
    /* a path of n bytes has at most n segments */
    start = (size_t *) malloc(2 * n * sizeof *start);
    FZ_REQUIRE(start != NULL, "memory for the segments");
    len = start + n;
    while (i < n) {                          /* p[i] is a slash here */
        size_t s = ++i;
        while (i < n && p[i] != '/') i++;
        start[nseg] = s;
        len[nseg++] = i - s;
    }
    for (k = 0; k < nseg; k++) {
        char d[8];
        size_t dl = decoded(p + start[k], len[k], d, sizeof d), j;
        /* "." and "..", however the dots are written */
        if ((dl == 1 && d[0] == '.') || (dl == 2 && d[0] == '.' && d[1] == '.')) goto out;
        /* a separator hidden in an escape */
        for (j = 0; j + 2 < len[k]; j++) {
            const char *e = p + start[k] + j;
            if (e[0] == '%' && ((e[1] == '2' && lower(e[2]) == 'f') || (e[1] == '5' && lower(e[2]) == 'c'))) goto out;
        }
    }
    /* a segment that begins with "wopi", then "files", then an id */
    for (k = 0; k + 2 < nseg; k++) {
        const char *a = p + start[k], *b = p + start[k + 1];
        if (len[k] >= 4 && lower(a[0]) == 'w' && lower(a[1]) == 'o' && lower(a[2]) == 'p' && lower(a[3]) == 'i' &&
            len[k + 1] == 5 && lower(b[0]) == 'f' && lower(b[1]) == 'i' && lower(b[2]) == 'l' && lower(b[3]) == 'e' &&
            lower(b[4]) == 's' && len[k + 2] > 0)
            verdict = 1;
    }
out:
    free(start);
    return verdict;
}

/* ---- the application of a file name ------------------------------------- */
static void check_app(const struct dsc$descriptor *name)
{
    $DESCRIPTOR_D(ext);
    const char *p = name->dsc$a_pointer;
    size_t n = name->dsc$w_length, dot = n, i;
    int app = policy_app_for(name, &ext), want = APP_NONE;
    unsigned k;
    const struct dsc$descriptor *hit = NULL;
    for (i = n; i > 0; i--)
        if (p[i - 1] == '.') { dot = i - 1; break; }
    /* the extension: what follows the last dot, compared letter by letter
     * without regard to case - ASCII case, the table holds nothing else */
    if (dot < n) {
        for (k = 0; k < policy_nexts; k++) {
            const struct dsc$descriptor *e = &policy_ext(k)->ext;
            if (e->dsc$w_length != n - dot - 1) continue;
            for (i = 0; i < e->dsc$w_length && lower(p[dot + 1 + i]) == e->dsc$a_pointer[i]; i++)
                ;
            if (i == e->dsc$w_length) { want = policy_ext(k)->app; hit = e; break; }
        }
    }
    FZ_REQUIRE(app == want, "policy_app_for knows a file name by the extension after its last dot");
    if (hit) FZ_REQUIRE(fz_same(&ext, hit), "and reports the extension as the table has it");
    str$free1_dx(&ext);
}

/* ---- addresses the server may connect to -------------------------------- */
static void check_ip(const uint8_t *a)
{
    static config strict, loop;
    static int done;
    const config *cfg[2] = { &strict, &loop };
    int i;
    if (!done) {
        /* policy_ip_allowed reads one switch of the configuration */
        done = 1;
        config_init(&strict);
        config_init(&loop);
        loop.allow_loopback = 1;
    }
    for (i = 0; i < 2; i++) {
        const config *c = cfg[i];
        uint8_t six[16];
        struct dsc64$descriptor av, sv;   /* the input's twenty bytes; six */
        int four;
        dsc64_view(&av, a, 20);
        dsc64_view(&sv, six, sizeof six);
        four = policy_ip_allowed(c, 4, &av);
        /* the ranges config.h names */
        if (a[0] == 0) FZ_REQUIRE(!four, "0.0.0.0/8 is refused");
        if (a[0] == 127) FZ_REQUIRE(four == c->allow_loopback, "loopback only with AllowLoopbackHosts");
        if (a[0] == 169 && a[1] == 254) FZ_REQUIRE(!four, "link-local (and the metadata address) is refused");
        if (a[0] >= 224) FZ_REQUIRE(!four, "multicast, reserved and broadcast are refused");
        if (a[0] == 10 || (a[0] == 192 && a[1] == 168)) FZ_REQUIRE(four, "private ranges are allowed");
        /* the same address inside an IPv6 one: the same answer */
        mem_fill(six, 0, sizeof six);
        six[10] = six[11] = 0xFF;
        memcpy(six + 12, a, 4);
        FZ_REQUIRE(policy_ip_allowed(c, 6, &sv) == four, "::ffff:a.b.c.d is judged as a.b.c.d");
        mem_fill(six, 0, sizeof six);
        six[1] = 0x64; six[2] = 0xFF; six[3] = 0x9B;
        memcpy(six + 12, a, 4);
        FZ_REQUIRE(policy_ip_allowed(c, 6, &sv) == four, "64:ff9b::a.b.c.d is judged as a.b.c.d");
        memcpy(six, a + 4, 16);              /* any tail behind the prefix */
        six[0] = 0x20; six[1] = 0x02;
        memcpy(six + 2, a, 4);
        FZ_REQUIRE(policy_ip_allowed(c, 6, &sv) == four, "2002:AABB:CCDD::/48 is judged as a.b.c.d");
        /* IPv6 ranges of their own */
        memcpy(six, a, 16);
        six[0] = 0xFE; six[1] = (uint8_t) (0x80 | (six[1] & 0x3F));
        FZ_REQUIRE(!policy_ip_allowed(c, 6, &sv), "fe80::/10 is refused");
        six[0] = 0xFF;
        FZ_REQUIRE(!policy_ip_allowed(c, 6, &sv), "ff00::/8 is refused");
        mem_fill(six, 0, 12);                  /* ::a.b.c.d */
        FZ_REQUIRE(policy_ip_allowed(c, 6, &sv) ==
                   (c->allow_loopback && six[12] == 0 && six[13] == 0 && six[14] == 0 && six[15] == 1),
                   "of ::/96 only ::1 is an address, and that one is loopback");
        FZ_REQUIRE(!policy_ip_allowed(c, 5, &av) && !policy_ip_allowed(c, 0, &av), "only families 4 and 6 exist");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct dsc$descriptor in = fz_view(data, size);
    fz_setup();
    {
        FZ_BEGIN();
        FZ_REQUIRE(policy_wopisrc_path(&in) == should_be_wopi_path((const char *) data, in.dsc$w_length),
                   "policy_wopisrc_path answers as the rule in config.h says");
        check_app(&in);
        if (size >= 20) check_ip(data);
        FZ_END();
    }
    return 0;
}
