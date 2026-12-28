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
 * unit.c - unit tests of the portable core (Linux test build)
 */
#define _GNU_SOURCE
#include "dsc.h"
#include "dscacc.h"
#include "tdsc.h"
#include "buf.h"
#include "text.h"
#include "json.h"
#include "url.h"
#include "config.h"
#include "proof.h"
#include "wopi.h"
#include "viewer.h"
#include "wframe.h"

/* the next n bytes of a frame as a pointer (NULL if the frame is short) -
 * the form these tests compare with memcmp; the product takes them as a
 * view (wf_get_bytes) */
static const unsigned char *twf_bytes(wfrd *r, size_t n)
{
    struct dsc64$descriptor v;
    return wf_get_bytes(r, n, &v) ? (const unsigned char *) v.dsc64$pq_pointer : NULL;
}
#include "tile.h"
#include "font.h"
#include "webfont.h"
#include "app.h"
#include "uitext.h"
#include "plat.h"
#include "session.h"
#include "rnd.h"
#include "version.h"
#include "oneauthor.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/wait.h>

static int g_n, g_fail;
#define CHECK(c, m) do { g_n++; if (c) printf("  ok   %s\n", m); else { g_fail++; printf("  FAIL %s (%s:%d)\n", m, __FILE__, __LINE__); } } while (0)


static void t_ds(void)
{
    $DESCRIPTOR_D(a);
    $DESCRIPTOR_D(b);
    struct dsc$descriptor v, w, part;
    unsigned char big[200000], ref[200000];
    size_t i;
    uint64_t u;
    unsigned short n65535 = 65535;
    int three = 3;
    printf("== descriptors, STR$ semantics the server relies on, MOVC5 copies\n");
    CHECK(tset(&a, "Hello") && tadd(&a, ", ") && $VMS_STATUS_SUCCESS(dsc_append_u64(&a, 18446744073709551615ULL)) &&
          tis(&a, "Hello, 18446744073709551615"), "STR$COPY_DX/APPEND, dsc_append_u64");
    v = tv("abc");
    w = tv("abc ");
    CHECK(str$compare_eql(&v, &v) == 0 && str$compare_eql(&v, &w) != 0, "STR$COMPARE_EQL is exact (no blank padding)");
    CHECK(str$case_blind_compare(&v, &w) == 0, "STR$CASE_BLIND_COMPARE pads with blanks - hence the length checks");
    {
        /* DEC MCS folds 0xE0-0xFD to 0xC0-0xDD - in UTF-8 those are lead
         * bytes: U+4E00 (E4 B8 80) compares equal to the bytes C4 B8 80.
         * Hence STR$CASE_BLIND_COMPARE only against ASCII constants. */
        struct dsc$descriptor x = tv("\xE4\xB8\x80"), y = tv("\xC4\xB8\x80");
        CHECK(str$case_blind_compare(&x, &y) == 0, "STR$CASE_BLIND_COMPARE folds DEC MCS bytes");
    }
    v = tv("a,b,c");
    w = tv(",");
    CHECK(str$position(&v, &w, NULL) == 2 && str$position(&v, &w, &three) == 4 && dsc_rposition(&v, ',') == 4 &&
          dsc_rposition(&v, ';') == 0, "positions count from 1, 0 = not found");
    dsc_part(&part, &v, 2, 100);
    CHECK(tis(&part, "b,c"), "dsc_part clamps");
    dsc_part(&part, &v, 9, 1);
    CHECK(part.dsc$w_length == 0, "dsc_part beyond the end is empty");
    CHECK(!$VMS_STATUS_SUCCESS(dsc_view(&part, big, 65536)) && part.dsc$w_length == 0, "a view longer than a word refused");
    CHECK(tset(&b, "x") && $VMS_STATUS_SUCCESS(str$get1_dx(&n65535, &a)) && !$VMS_STATUS_SUCCESS(str$append(&a, &b)),
          "STR$APPEND beyond 65535 bytes fails");
    v = tv("12345678901234567890");
    CHECK(dsc_to_u64(&v, &u) && u == 12345678901234567890ULL, "dsc_to_u64");
    v = tv("18446744073709551616");
    CHECK(!dsc_to_u64(&v, &u), "dsc_to_u64 overflow refused");
    str$free1_dx(&a);
    CHECK($VMS_STATUS_SUCCESS(dsc_append_hex(&a, T32((const unsigned char *) "\x00\xab\xff", 3))) && tis(&a, "00abff"),
          "dsc_append_hex");
    for (i = 0; i < sizeof big; i++) big[i] = (unsigned char) (i * 7 + (i >> 9));
    memcpy(ref, big, sizeof big);
    memmove(ref + 3, ref, 150000);
    mem_move(big + 3, big, 150000);
    CHECK(memcmp(big, ref, sizeof big) == 0, "mem_move 150000 bytes, overlapping upwards");
    memmove(ref, ref + 70001, 100000);
    mem_move(big, big + 70001, 100000);
    CHECK(memcmp(big, ref, sizeof big) == 0, "mem_move 100000 bytes, overlapping downwards");
    mem_fill(big + 1, 0xAB, 140000);
    for (i = 1; i < 140001 && big[i] == 0xAB; i++)
        ;
    CHECK(i == 140001 && big[140001] == ref[140001], "mem_fill exact");
    CHECK(mem_eq_ct("abcd", "abcd", 4) && !mem_eq_ct("abcd", "abce", 4), "constant-time compare");
    {
        /* the routines that keep dsc$a_pointer out of the callers (dsc.h) */
        static const $DESCRIPTOR(k_abc, "abc");
        static const $DESCRIPTOR(k_abd, "abd");
        static const $DESCRIPTOR(k_ab, "ab");
        static const $DESCRIPTOR(k_xy, "xy");
        static const $DESCRIPTOR(k_bad, "\xC3");        /* a lead byte with nothing after it */
        static const unsigned short w16[] = { 'a', 'b', 0 }, w16_open[] = { 'a', 'b' };
        $DESCRIPTOR_D(t);
        $DESCRIPTOR_D(z);
        struct dsc$descriptor part, wide, wide_open, empty;
        unsigned short five = 5;
        char out4[4] = { 'q', 'q', 'q', 'q' };
        dsc_view(&empty, NULL, 0);
        CHECK(dsc_eq_ct(&k_abc, &k_abc) && !dsc_eq_ct(&k_abc, &k_abd) && !dsc_eq_ct(&k_abc, &k_ab),
              "dsc_eq_ct: same length and bytes; another byte or another length is unequal");
        str$copy_dx(&t, &k_abc);
        dsc_wipe(&t);
        CHECK(t.dsc$w_length == 3 && t.dsc$a_pointer[0] == 0 && t.dsc$a_pointer[1] == 0 && t.dsc$a_pointer[2] == 0,
              "dsc_wipe: the bytes are zero, the length stays");
        str$free1_dx(&t);
        dsc_wipe(&t);                                   /* empty: nothing to do, no fault */
        CHECK($VMS_STATUS_SUCCESS(str$get1_dx(&five, &t)) && dsc_put(&t, 0, &k_abc) && dsc_put(&t, 3, &k_xy) &&
              !dsc_put(&t, 4, &k_xy) && !dsc_put(&t, 6, &k_ab) && dsc_put(&t, 5, &empty),
              "dsc_put: stores inside the string's length, refuses what would pass its end");
        dsc_view(&part, "abcxy", 5);
        CHECK(str$compare_eql(&t, &part) == 0, "dsc_put: the pieces are where they were put, a refused one changed nothing");
        str$free1_dx(&t);
        CHECK(dsc_copy_out(out4, sizeof out4, &k_ab) == 2 && out4[0] == 'a' && out4[1] == 'b' && out4[2] == 'q' &&
              dsc_copy_out(out4, 2, &k_abc) == 2 && out4[1] == 'b' && out4[2] == 'q',
              "dsc_copy_out: at most the block's size, and no byte beyond what was copied");
        /* C strings for callees without a length: only a string that ends
         * in a NUL is handed out */
        str$concat(&z, &k_abc, &dsc_nul, DSC_END);
        CHECK(dsc_z(&z) == z.dsc$a_pointer && dsc_z(&k_abc)[0] == 0 && dsc_z(&t)[0] == 0,
              "dsc_z: a string ending in dsc_nul as it is; one without a NUL, or empty, as an empty C string");
        str$free1_dx(&z);
        CHECK(dsc_zk(&k_abc) == k_abc.dsc$a_pointer, "dsc_zk: a $DESCRIPTOR constant, whose literal ends in a NUL");
        dsc_view(&wide, w16, sizeof w16);
        dsc_view(&wide_open, w16_open, sizeof w16_open);
        CHECK(dsc_z16(&wide) == (const void *) w16 && dsc_z16(&wide_open) != (const void *) w16_open &&
              *(const unsigned short *) dsc_z16(&wide_open) == 0 && *(const unsigned short *) dsc_z16(&t) == 0,
              "dsc_z16: UTF-16 that ends in a NUL as it is; otherwise an empty UTF-16 string");
        CHECK(utf8_valid_dx(&k_abc) && !utf8_valid_dx(&k_bad) && utf8_valid_dx(&empty),
              "utf8_valid_dx: the descriptor form of utf8_valid");
    }
    str$free1_dx(&a);
    str$free1_dx(&b);
}

/* the 64-bit descriptor routines (dsc.h, "data past 65535 bytes") and the
 * buffer built on them (buf.h) */
static void t_ds64(void)
{
    static const unsigned char arr[5] = { 1, 2, 3, 4, 5 };
    static const $DESCRIPTOR64_A(k_arr, arr);
    static const $DESCRIPTOR64(k_lit, "needle in a haystack");
    static const $DESCRIPTOR(k_needle, "needle");
    static const $DESCRIPTOR(k_hay, "hay");
    static const $DESCRIPTOR(k_none, "straw");
    static const $DESCRIPTOR(k_empty, "");
    struct dsc64$descriptor v, part, own, own2;
    struct dsc$descriptor s32;
    $DESCRIPTOR_D(dyn);
    unsigned char out[8];
    static unsigned char big[200000];
    unsigned int zone = 0, st;
    size_t i;
    buf b;
    printf("== 64-bit descriptors: views, parts, search and comparison, zone memory, the growing buffer\n");

    CHECK($IS_DESC64(&k_arr) && k_arr.dsc64$q_length == 5 && $IS_DESC64(&k_lit) && k_lit.dsc64$q_length == 20,
          "$DESCRIPTOR64_A counts every byte of an array, $DESCRIPTOR64 a literal without its NUL");
    dsc64_init(&v);
    CHECK($IS_DESC64(&v) && v.dsc64$q_length == 0 && v.dsc64$pq_pointer == NULL, "dsc64_init: empty, and marked 64-bit");
    CHECK($VMS_STATUS_SUCCESS(dsc64_view(&v, big, sizeof big)) && v.dsc64$q_length == sizeof big &&
          !$VMS_STATUS_SUCCESS(dsc64_view(&part, NULL, 3)) && part.dsc64$q_length == 0,
          "dsc64_view: 200000 bytes in one descriptor; a length without memory is refused and leaves it empty");

    /* a part is clamped to its string, whatever is asked */
    dsc64_part(&part, &k_lit, 7, 2);
    CHECK(part.dsc64$q_length == 2 && memcmp(part.dsc64$pq_pointer, "in", 2) == 0, "dsc64_part: bytes 7 and 8");
    dsc64_part(&part, &k_lit, 15, 100);
    CHECK(part.dsc64$q_length == 5, "dsc64_part: a length past the end is cut to what is there");
    dsc64_part(&part, &k_lit, 21, 1);
    CHECK(part.dsc64$q_length == 0, "dsc64_part: an offset past the end gives nothing");
    dsc64_part(&part, &k_lit, UINT64_MAX, UINT64_MAX);
    CHECK(part.dsc64$q_length == 0, "dsc64_part: the largest offset and length do not wrap");

    /* a piece as a 32-bit string, and the refusal of one that is too long */
    CHECK($VMS_STATUS_SUCCESS(dsc64_text(&s32, &k_lit, 0, 6)) && str$compare_eql(&s32, &k_needle) == 0,
          "dsc64_text: a piece of 64-bit data as a string for STR$");
    CHECK(!$VMS_STATUS_SUCCESS(dsc64_text(&s32, &v, 0, 65536)) && s32.dsc$w_length == 0 &&
          $VMS_STATUS_SUCCESS(dsc64_text(&s32, &v, 0, 65535)) && s32.dsc$w_length == 65535,
          "dsc64_text: 65535 bytes are a string, 65536 are refused and leave it empty");

    /* a 32-bit string widened: class S and class D */
    dsc64_of(&part, &k_needle);
    tset(&dyn, "dynamic");
    dsc64_of(&own, &dyn);
    CHECK(part.dsc64$q_length == 6 && part.dsc64$pq_pointer == k_needle.dsc$a_pointer && own.dsc64$q_length == 7 &&
          memcmp(own.dsc64$pq_pointer, "dynamic", 7) == 0,
          "dsc64_of: a 64-bit view of a class S and of a class D string");
    str$free1_dx(&dyn);

    dsc64_from_z(&part, "four");
    dsc64_from_z(&own, NULL);
    dsc64_from_z(&own2, "");
    CHECK(part.dsc64$q_length == 4 && own.dsc64$q_length == 0 && own.dsc64$pq_pointer == NULL && own2.dsc64$q_length == 0,
          "dsc64_from_z: a C string without its NUL; NULL and \"\" are empty");

    /* STR$ reads the 64-bit form: position and comparison */
    CHECK(dsc64_find(&k_lit, 0, &k_needle) == 0 && dsc64_find(&k_lit, 0, &k_hay) == 12 &&
          dsc64_find(&k_lit, 13, &k_hay) == DSC64_NONE && dsc64_find(&k_lit, 0, &k_none) == DSC64_NONE &&
          dsc64_find(&k_lit, 5, &k_empty) == 5 && dsc64_find(&k_lit, 21, &k_hay) == DSC64_NONE,
          "dsc64_find: offsets from 0, an empty needle where the search starts, none past the end");
    for (i = 0; i < sizeof big; i++) big[i] = 'a';
    memcpy(big + 150000, "needle", 6);
    CHECK(dsc64_find(&v, 0, &k_needle) == 150000 && dsc64_find(&v, 150001, &k_needle) == DSC64_NONE,
          "dsc64_find: a match past 65535 bytes is found at its true offset");
    dsc64_part(&part, &k_lit, 0, 6);
    dsc64_of(&own, &k_needle);
    dsc64_init(&own2);
    CHECK(dsc64_eq(&part, &own) && !dsc64_eq(&part, &k_lit) && dsc64_eq(&own2, &own2) && !dsc64_eq(&own2, &own),
          "dsc64_eq: the same bytes in two places are equal, a longer string is not, two empty ones are");
    {
        /* STR$ANALYZE_SDESC_64 is the one vmsrt routine that reads the
         * 64-bit form, and it verifies what it is given: one without the
         * marks ends the process (t_dsc_valid, "program errors") */
        uint64_t n64 = 0;
        void *p64 = NULL;
        CHECK($VMS_STATUS_SUCCESS(str$analyze_sdesc_64(&k_lit, &n64, &p64, NULL)) && n64 == 20 &&
                  p64 == (void *) k_lit.dsc64$pq_pointer,
              "STR$ANALYZE_SDESC_64: a 64-bit descriptor's length and address");
    }
    {
        /* The form of a descriptor is said by its type, not read out of it.
         * A 32-bit descriptor has four bytes of compiler padding where the
         * 64-bit form has its mark of -1; a view of ONE character with -1
         * left there was once read by STR$ as a 64-bit descriptor - its
         * pointer as a length (the fuzz tests found it). The padding is
         * written here on purpose, as a 64-bit descriptor leaves it in a
         * stack slot, and STR$ must read the one character. */
        union {
            struct dsc$descriptor d;
            unsigned char raw[sizeof(struct dsc$descriptor)];
        } u, fresh;
        static char one[1] = { 'x' };
        static const $DESCRIPTOR(k_x, "x");
        $DESCRIPTOR_D(copy);
        int start = 1;
        mem_fill(u.raw, 0xFF, sizeof u.raw);
        u.d.dsc$w_length = 1;
        u.d.dsc$b_dtype = DSC$K_DTYPE_T;
        u.d.dsc$b_class = DSC$K_CLASS_S;
        u.d.dsc$a_pointer = one;
        CHECK(u.raw[0] == 1 && u.raw[1] == 0 && u.raw[4] == 0xFF && u.raw[7] == 0xFF &&
              str$compare_eql(&u.d, &k_x) == 0 && str$position(&u.d, &k_x, &start) == 1 &&
              $VMS_STATUS_SUCCESS(str$copy_dx(&copy, &u.d)) && copy.dsc$w_length == 1 && copy.dsc$a_pointer[0] == 'x',
              "a 1-byte string with -1 in its descriptor's padding (it carries the 64-bit marks) is read by STR$ as the 32-bit string it is");
        str$free1_dx(&copy);
        /* and the descriptors this program builds have no leftovers there */
        mem_fill(fresh.raw, 0xFF, sizeof fresh.raw);
        dsc_view(&fresh.d, one, 1);
        CHECK(fresh.raw[4] == 0 && fresh.raw[5] == 0 && fresh.raw[6] == 0 && fresh.raw[7] == 0,
              "dsc_view zeroes the whole descriptor, padding included, before it sets the fields");
        mem_fill(fresh.raw, 0xFF, sizeof fresh.raw);
        dsc_init(&fresh.d);
        CHECK(fresh.raw[4] == 0 && fresh.raw[5] == 0 && fresh.raw[6] == 0 && fresh.raw[7] == 0 &&
              fresh.d.dsc$b_class == DSC$K_CLASS_D,
              "dsc_init does the same");
    }

    /* checked reads and writes */
    mem_fill(out, 0xEE, sizeof out);
    CHECK(dsc64_get(out, 3, &k_arr, 2) && out[0] == 3 && out[2] == 5 && out[3] == 0xEE &&
          !dsc64_get(out, 3, &k_arr, 3) && !dsc64_get(out, 1, &k_arr, 5) && dsc64_get(out, 0, &k_arr, 5) &&
          !dsc64_get(out, 1, &k_arr, UINT64_MAX) && out[0] == 3,
          "dsc64_get: bytes that are there; a read past the end is refused and copies nothing");

    /* owned 64-bit strings come from LIB$GET_VM_64 in a zone */
    dsc64_init(&own);
    st = dsc64_get1(&own, 100000, zone);
    CHECK($VMS_STATUS_SUCCESS(st) && own.dsc64$q_length == 100000 && own.dsc64$pq_pointer != NULL &&
          own.dsc64$b_class == DSC$K_CLASS_S && $IS_DESC64(&own),
          "dsc64_get1: 100000 bytes from the zone, class S (the caller owns them)");
    CHECK($VMS_STATUS_SUCCESS(vrt$vm_check(&own.dsc64$pq_pointer, &zone)),
          "dsc64_get1: the block is one of the zone's (vrt$vm_check verifies its guards)");
    CHECK(dsc64_get1(&own, 10, zone) == LIB$_BADBLOADR && own.dsc64$q_length == 100000,
          "dsc64_get1: a string that still has memory is not overwritten");
    dsc64_fill(&own, 0x5A);
    dsc64_part(&part, &v, 149990, 20);
    CHECK(dsc64_put(&own, 99980, &part) && memcmp(own.dsc64$pq_pointer + 99990, "needle", 6) == 0 &&
          (unsigned char) own.dsc64$pq_pointer[99979] == 0x5A && !dsc64_put(&own, 99981, &part) &&
          !dsc64_put(&own, UINT64_MAX, &part) && (unsigned char) own.dsc64$pq_pointer[0] == 0x5A,
          "dsc64_fill and dsc64_put: a piece that fits is stored; one byte too far is refused");
    CHECK($VMS_STATUS_SUCCESS(vrt$vm_check(&own.dsc64$pq_pointer, &zone)), "the block's guards are intact after the stores");
    {
        /* a descriptor whose length was changed by mistake is refused at the
         * free: LIB$FREE_VM_64 compares the size with the block's header */
        void *p16;
        uint64_t n16 = 16;
        dsc64_init(&own2);
        st = dsc64_get1(&own2, 16, zone);
        p16 = own2.dsc64$pq_pointer;
        own2.dsc64$q_length = 17;
        CHECK($VMS_STATUS_SUCCESS(st) && dsc64_free1(&own2, zone) == LIB$_BADBLOSIZ && own2.dsc64$pq_pointer == NULL,
              "dsc64_free1: a length that is not the allocated one is refused by LIB$FREE_VM_64 (and the descriptor emptied)");
        /* the test gives the refused block back itself, with its true size */
        CHECK($VMS_STATUS_SUCCESS(lib$free_vm_64(&n16, &p16, &zone)), "(the refused block is still whole: freed with its true size)");
    }
    CHECK($VMS_STATUS_SUCCESS(dsc64_free1(&own, zone)) && own.dsc64$pq_pointer == NULL && own.dsc64$q_length == 0 &&
          $VMS_STATUS_SUCCESS(dsc64_free1(&own, zone)),
          "dsc64_free1: the block goes back; freeing an empty descriptor is harmless");

    /* the growing buffer: its content is a 64-bit descriptor */
    buf_init(&b, zone, 0);
    CHECK(b.d.dsc64$q_length == 0 && $IS_DESC64(&b.d), "buf: empty, and its descriptor is a 64-bit one");
    CHECK(buf_append(&b, &k_needle) && buf_append64(&b, &v) && buf_append64(&b, &k_arr) && !b.failed &&
          b.d.dsc64$q_length == 6 + sizeof big + 5 && memcmp(b.d.dsc64$pq_pointer, "needle", 6) == 0 &&
          dsc64_find(&b.d, 6, &k_needle) == 150006 &&
          memcmp(b.d.dsc64$pq_pointer + 6 + sizeof big, arr, 5) == 0,
          "buf: a string, 200000 bytes and an array appended; the content is found through its descriptor");
    dsc64_part(&part, &b.d, 0, 6);
    CHECK(buf_append64(&b, &part) && b.d.dsc64$q_length == 6 + sizeof big + 5 + 6 &&
          memcmp(b.d.dsc64$pq_pointer + b.d.dsc64$q_length - 6, "needle", 6) == 0,
          "buf: a part of the buffer itself is appended to it (the block may move under the view)");
    CHECK($VMS_STATUS_SUCCESS(vrt$vm_check(&b.d.dsc64$pq_pointer, &zone)), "buf: its block is the zone's, guards intact");
    buf_free(&b);
    buf_init(&b, zone, 8);
    CHECK(buf_append(&b, &k_needle) && !buf_append(&b, &k_hay) && b.failed && !buf_append(&b, &k_empty) &&
          b.d.dsc64$q_length == 6,
          "buf: the limit holds, and a buffer that failed takes nothing more");
    buf_free(&b);
}

static void t_text(void)
{
    static const $DESCRIPTOR(n_wopisrc, "WOPISrc");
    $DESCRIPTOR_D(o);
    struct dsc$descriptor v;
    printf("== encodings\n");
    tset(&o, "");
    b64_append(&o, T32((const unsigned char *) "foobar", 6), 0);
    CHECK(tis(&o, "Zm9vYmFy"), "base64");
    tset(&o, "");
    b64_append(&o, T32((const unsigned char *) "fo", 2), 0);
    CHECK(tis(&o, "Zm8="), "base64 padding");
    tset(&o, "");
    b64_append(&o, T32((const unsigned char *) "\xfb\xff", 2), 1);
    CHECK(tis(&o, "-_8"), "base64url, no padding");
    v = tv("<a href=\"x\">'&'</a>\x01");
    tset(&o, "");
    xml_esc_append(&o, &v);
    CHECK(tis(&o, "&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;?"), "XML escaping, control char replaced");
    v = tv("a b/ä~");
    tset(&o, "");
    url_enc_append(&o, &v);
    CHECK(tis(&o, "a%20b%2F%C3%A4~"), "percent-encoding, upper-case hex");
    v = tv("a%20b+c");
    CHECK($VMS_STATUS_SUCCESS(url_dec(&o, &v, 1)) && tis(&o, "a b c"), "form decoding");
    v = tv("a%2");
    CHECK(!$VMS_STATUS_SUCCESS(url_dec(&o, &v, 0)), "truncated escape refused");
    v = tv("a%00b");
    CHECK(!$VMS_STATUS_SUCCESS(url_dec(&o, &v, 0)), "encoded NUL refused");
    v = tv("");
    tset(&o, "x");
    CHECK(url_dec(&o, &v, 0) == SS$_NORMAL && tis(&o, ""), "decoding nothing gives nothing, and SS$_NORMAL");
    v = tv("%41");
    CHECK(url_dec(&o, &v, 0) == SS$_NORMAL && tis(&o, "A"), "one escape is one character");
    v = tv("x=1&WOPISrc=http%3A%2F%2Fh%2Fw&&y=2");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 1 && tis(&o, "http://h/w"), "param lookup, case-insensitive name");
    v = tv("WOPISrc=a&wopisrc=b");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == -1, "two different WOPISrc values refused");
    v = tv("WOPISrc=a&wopisrc=a");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 1, "repeated identical value accepted");
    v = tv("y=2");
    CHECK(param_get(&v, &n_wopisrc, 0, &o) == 0, "absent parameter");
    CHECK(utf8_valid_dx64(T64((const unsigned char *) "\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80", 9)), "valid UTF-8");
    CHECK(!utf8_valid_dx64(T64((const unsigned char *) "\xC0\xAF", 2)), "overlong refused");
    CHECK(!utf8_valid_dx64(T64((const unsigned char *) "\xED\xA0\x80", 3)), "surrogate refused");
    CHECK(!utf8_valid_dx64(T64((const unsigned char *) "\xE2\x82", 2)), "truncated sequence refused");
    str$free1_dx(&o);
}

typedef struct jc { int n; int64_t size; struct dsc$descriptor name; } jc;
static int jcb(void *ctx, const struct dsc$descriptor *k, const json_val *v)
{
    jc *c = (jc *) ctx;
    c->n++;
    if (tis(k, "Size") && v->type == J_NUM && v->is_int) c->size = v->num;
    if (tis(k, "BaseFileName") && v->type == J_STR) (void) TSET_DX(&c->name, &v->str);
    return 1;
}

static int jparse(const char *z, jc *c)
{
    c->n = 0;
    c->size = -1;
    dsc_init(&c->name);
    return json_members(T64((const unsigned char *) z, strlen(z)), jcb, c);
}

/* the stamp log_stamp writes for local and utc is want */
static int stamp_is(const log_time *local, const log_time *utc, const char *want)
{
    $DESCRIPTOR_D(o);
    int r = $VMS_STATUS_SUCCESS(log_stamp(&o, local, utc)) && tis(&o, want);
    if (!r) printf("       got %.*s\n", (int) o.dsc$w_length, o.dsc$a_pointer ? o.dsc$a_pointer : "");
    str$free1_dx(&o);
    return r;
}

/* The stamp of a log line (text.c, log_offset and log_stamp): the local
 * time with its offset when the system's local time of the instant is sane,
 * else UTC, else a stamp that says the clock gave no valid time. */
static void t_stamp(void)
{
    /* year, month, day, hour, minute, second */
    static const log_time u_winter = { 2026, 12, 13, 1, 17, 5 }, l_winter = { 2026, 12, 13, 2, 17, 5 };
    static const log_time u_summer = { 2026, 7, 1, 10, 0, 0 }, l_summer = { 2026, 7, 1, 12, 0, 0 };
    static const log_time u_newyear = { 2026, 12, 31, 23, 30, 0 }, l_newyear = { 2027, 1, 1, 0, 30, 0 };
    static const log_time u_west = { 2026, 3, 1, 2, 0, 0 }, l_west = { 2026, 2, 28, 21, 0, 0 };
    static const log_time l_india = { 2026, 12, 13, 6, 47, 5 }, l_nepal = { 2026, 12, 13, 7, 2, 5 };
    static const log_time l_kiribati = { 2026, 12, 13, 15, 17, 5 }, l_beyond = { 2026, 12, 13, 15, 18, 5 };
    static const log_time l_samoa_west = { 2026, 12, 12, 13, 17, 5 }, l_far_west = { 2026, 12, 12, 11, 16, 5 };
    static const log_time l_second = { 2026, 12, 13, 2, 17, 6 }, l_month13 = { 2026, 13, 13, 2, 17, 5 };
    /* the night summer time ends in Zurich: 02:30 local twice, an hour apart */
    static const log_time u_end1 = { 2026, 10, 25, 0, 30, 0 }, u_end2 = { 2026, 10, 25, 1, 30, 0 };
    static const log_time l_end = { 2026, 10, 25, 2, 30, 0 };
    static const log_time u_feb29 = { 2028, 2, 29, 12, 0, 0 }, l_feb29 = { 2028, 2, 29, 13, 0, 0 };
    static const log_time u_nofeb29 = { 2027, 2, 29, 12, 0, 0 }, u_hour24 = { 2026, 12, 13, 24, 0, 0 };
    static const log_time u_1600 = { 1600, 12, 31, 23, 0, 0 }, u_leap = { 2016, 12, 31, 23, 59, 60 };
    static const log_time l_leap = { 2017, 1, 1, 0, 59, 60 };
    int m = 99;
    printf("== log stamps\n");
    CHECK(stamp_is(&l_winter, &u_winter, "2026-12-13T02:17:05+01:00") && log_offset(&l_winter, &u_winter, &m) &&
          m == 60, "Zurich in winter: the local time, +01:00");
    CHECK(stamp_is(&l_summer, &u_summer, "2026-07-01T12:00:00+02:00"), "Zurich in summer: +02:00");
    CHECK(stamp_is(&l_end, &u_end1, "2026-10-25T02:30:00+02:00") &&
          stamp_is(&l_end, &u_end2, "2026-10-25T02:30:00+01:00"),
          "the hour that comes twice when summer time ends: the offset tells the two apart");
    CHECK(stamp_is(&l_newyear, &u_newyear, "2027-01-01T00:30:00+01:00"),
          "a local date in the next year than the UTC date: the offset over the year's end");
    CHECK(stamp_is(&l_west, &u_west, "2026-02-28T21:00:00-05:00") && log_offset(&l_west, &u_west, &m) && m == -300,
          "west of Greenwich, over a month's end: a negative offset");
    CHECK(stamp_is(&l_india, &u_winter, "2026-12-13T06:47:05+05:30") &&
          stamp_is(&l_nepal, &u_winter, "2026-12-13T07:02:05+05:45"),
          "zones of half and three quarters of an hour");
    CHECK(stamp_is(&l_kiribati, &u_winter, "2026-12-13T15:17:05+14:00") &&
          stamp_is(&l_samoa_west, &u_winter, "2026-12-12T13:17:05-12:00"),
          "the widest zones there are, +14:00 and -12:00, are local times");
    CHECK(stamp_is(&l_beyond, &u_winter, "2026-12-13T01:17:05Z") && !log_offset(&l_beyond, &u_winter, &m) &&
          m == 0 && stamp_is(&l_far_west, &u_winter, "2026-12-13T01:17:05Z"),
          "an offset wider than 14 hours is not a time zone: UTC is written, and no offset");
    CHECK(stamp_is(0, &u_winter, "2026-12-13T01:17:05Z") && !log_offset(0, &u_winter, &m),
          "no local time: UTC with its Z");
    CHECK(stamp_is(&l_second, &u_winter, "2026-12-13T01:17:05Z"),
          "a local time a second off the UTC time is not the same instant: UTC");
    CHECK(stamp_is(&l_month13, &u_winter, "2026-12-13T01:17:05Z"), "a local time in a 13th month: UTC");
    CHECK(stamp_is(&l_feb29, &u_feb29, "2028-02-29T13:00:00+01:00"), "the 29th of February of a leap year");
    CHECK(stamp_is(&l_winter, &u_nofeb29, "0000-00-00T00:00:00Z") &&
          stamp_is(0, &u_hour24, "0000-00-00T00:00:00Z") && stamp_is(0, &u_1600, "0000-00-00T00:00:00Z"),
          "a UTC time that is not one (the 29th of February 2027, hour 24, before 1601): the stamp says so");
    CHECK(stamp_is(&l_leap, &u_leap, "2017-01-01T00:59:60+01:00"), "a leap second, second 60, as it was");
    /* the number of a day (log_day): what the age of a dated log is counted by */
    {
        static const log_time d_feb28 = { 2028, 2, 28, 0, 0, 0 }, d_mar1 = { 2028, 3, 1, 0, 0, 0 };
        static const log_time c_feb28 = { 2027, 2, 28, 0, 0, 0 }, c_mar1 = { 2027, 3, 1, 0, 0, 0 };
        static const log_time d_dec31 = { 2026, 12, 31, 23, 59, 59 }, d_jan1 = { 2027, 1, 1, 0, 0, 0 };
        static const log_time d_epoch = { 1970, 1, 1, 0, 0, 0 }, d_none = { 2027, 2, 30, 0, 0, 0 };
        static const log_time d_then = { 2026, 11, 13, 0, 0, 0 }, d_now = { 2026, 12, 13, 2, 17, 5 };
        long a = 1, b = 1;
        CHECK(log_day(&d_feb28, &a) && log_day(&d_mar1, &b) && b - a == 2 && log_day(&c_feb28, &a) &&
              log_day(&c_mar1, &b) && b - a == 1,
              "the days between two dates: over the end of February, in a leap year and in another");
        CHECK(log_day(&d_dec31, &a) && log_day(&d_jan1, &b) && b - a == 1 && log_day(&d_then, &a) &&
              log_day(&d_now, &b) && b - a == 30, "... over the end of a year, and a month of thirty days back");
        CHECK(log_day(&d_epoch, &a) && a == 0, "... counted from 1970-01-01");
        a = 7;
        CHECK(!log_day(&d_none, &a) && a == 0 && !log_day(&u_hour24, &a),
              "a date that does not exist (the 30th of February) has no day number");
    }
}

static void t_json(void)
{
    jc c;
    printf("== JSON\n");
    CHECK(jparse("\xEF\xBB\xBF{\"BaseFileName\":\"a\\u00e4\\ud83d\\ude00.docx\",\"Size\":123,\"x\":[1,{\"y\":null}],\"z\":-1.5e3}", &c) &&
          c.n == 4 && c.size == 123 && tis(&c.name, "a\xC3\xA4\xF0\x9F\x98\x80.docx"), "object, escapes, surrogate pair, BOM");
    str$free1_dx(&c.name);
    CHECK(!jparse("{\"a\":1} x", &c), "trailing data refused");
    CHECK(!jparse("{\"a\":\"\\ud800\"}", &c), "lone surrogate refused");
    CHECK(!jparse("{\"a\":\"x\ty\"}", &c), "raw control character refused");
    CHECK(!jparse("{\"a\":01}", &c), "leading zero refused");
    CHECK(!jparse("{\"a\":\"\\u0000\"}", &c), "NUL in string refused");
    CHECK(!jparse("[1]", &c), "top level must be an object");
    {
        char deep[200];
        int i;
        strcpy(deep, "{\"a\":");
        for (i = 0; i < 40; i++) strcat(deep, "[");
        for (i = 0; i < 40; i++) strcat(deep, "]");
        strcat(deep, "}");
        CHECK(!jparse(deep, &c), "nesting deeper than 32 refused");
    }
    CHECK(!jparse("{\"a\":\"\xC3\x28\"}", &c), "invalid UTF-8 refused");
}

static int up(const char *z, url_t *u)
{
    struct dsc$descriptor s = tv(z);
    $DESCRIPTOR_D(why);
    int r;
    url_init(u);
    r = url_parse(u, &s, &why);
    /* a refused address leaves in u the parts that were parsed before the
     * refusal; whoever called url_parse() frees them, and so must this
     * helper - its callers free only what was accepted */
    if (!r) url_free(u);
    str$free1_dx(&why);
    return r;
}

/* the size of the pool of warm workers (app.c, app_warm_size): at least the
 * minimum, the share of the open documents rounded up, never more than the
 * pool holds, none when both are 0 */
static void t_warm_size(void)
{
    printf("== warm workers: how many\n");
    CHECK(app_warm_size(0, 3, 10) == 3 && app_warm_size(30, 3, 10) == 3 && app_warm_size(31, 3, 10) == 4 &&
              app_warm_size(100, 3, 10) == 10 && app_warm_size(256, 3, 10) == 26,
          "the defaults: three, and one for every ten documents beyond thirty (rounded up)");
    CHECK(app_warm_size(1, 0, 10) == 1 && app_warm_size(3, 1, 50) == 2 && app_warm_size(0, 0, 10) == 0,
          "a share alone: one document is reason for one; half of three is two");
    CHECK(app_warm_size(1000, 3, 10) == APP_WARM_MAX && app_warm_size(10, 200, 0) == APP_WARM_MAX,
          "never more than the pool holds (APP_WARM_MAX)");
    CHECK(app_warm_size(50, 0, 0) == 0, "WarmWorkers 0 and WarmWorkersPercent 0: none");
}

static void t_url(void)
{
    url_t u;
    printf("== URL parsing\n");
    CHECK(up("https://SP.Contoso.com/_vti_bin/wopi.ashx/files/abc", &u) && u.https && tis(&u.host, "sp.contoso.com") &&
          u.port == 443 && tis(&u.path, "/_vti_bin/wopi.ashx/files/abc") && tis(&u.origin, "https://sp.contoso.com"),
          "SharePoint WOPISrc");
    url_free(&u);
    CHECK(up("https://mail.contoso.com:8443/owa/wopi/files/x@contoso.com/y?a=1", &u) && u.port == 8443 &&
          tis(&u.origin, "https://mail.contoso.com:8443") && tis(&u.query, "a=1"), "port, '@' in the path, query");
    url_free(&u);
    CHECK(up("http://[::1]:80/x", &u) && u.host_is_ip == 6 && tis(&u.host, "::1") && tis(&u.origin, "http://[::1]"), "IPv6 literal");
    url_free(&u);
    CHECK(up("https://10.1.2.3/x", &u) && u.host_is_ip == 4, "IPv4 literal");
    url_free(&u);
    CHECK(!up("https://user@sp.contoso.com/x", &u), "user-info refused");
    CHECK(!up("https://sp.contoso.com/x#f", &u), "fragment refused");
    CHECK(!up("https://2130706433/x", &u), "decimal IP refused");
    CHECK(!up("https://0x7f.1/x", &u), "hex IP refused");
    CHECK(!up("https://127.1/x", &u), "short IP refused");
    CHECK(!up("https://010.0.0.1/x", &u), "octal-looking IP refused");
    CHECK(!up("https://sp.contoso.com./x", &u), "trailing dot refused");
    CHECK(!up("https://sp.contoso.com\\@evil/x", &u), "backslash refused");
    CHECK(!up("https://sp.contoso.com/a b", &u), "space refused");
    CHECK(!up("https://sp.cont\xC3\xB6so.com/", &u), "raw non-ASCII refused");
    CHECK(!up("ftp://h/x", &u), "other schemes refused");
    CHECK(!up("https://h:0/", &u) && !up("https://h:65536/", &u), "port range");
    CHECK(up("HTTPS://h/", &u), "scheme case-insensitive");
    url_free(&u);
}

static void t_policy(void)
{
    config c;
    $DESCRIPTOR_D(err);
    url_t u;
    unsigned char ip[16];
    printf("== configuration and host policy\n");
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com/");
    tset(&c.allowed_hosts, "contoso.com; *.fabrikam.net,sp.example.org");
    tset(&c.lo_program_dir, "/usr/lib/libreoffice/program");
    tset(&c.data_dir, "/tmp");
    tset(&c.worker_path, "/bin/true");
    CHECK(config_finish(&c, &err) && c.nallowed == 3, "config with three allowed hosts");
    CHECK(up("https://sp.contoso.com/x", &u) && policy_host_allowed(&c, &u), "subdomain allowed");
    url_free(&u);
    CHECK(up("https://contoso.com/x", &u) && policy_host_allowed(&c, &u), "domain itself allowed");
    url_free(&u);
    CHECK(up("https://evilcontoso.com/x", &u) && !policy_host_allowed(&c, &u), "suffix without dot refused");
    url_free(&u);
    CHECK(up("https://contoso.com.evil.net/x", &u) && !policy_host_allowed(&c, &u), "prefix trick refused");
    url_free(&u);
    CHECK(up("http://sp.contoso.com/x", &u) && !policy_host_allowed(&c, &u), "plain http refused");
    url_free(&u);
    CHECK(up("https://a.sp.example.org/x", &u) && policy_host_allowed(&c, &u), "subdomain of exact entry");
    url_free(&u);
    {
        /* an address in the list allows that address and nothing that
         * merely ends in it: "evil.10.0.0.5" is a host name */
        static config ci;
        config_init(&ci);
        tset(&ci.external_url, "https://oos.contoso.com/");
        tset(&ci.allowed_hosts, "10.0.0.5;[fd00::5]");
        tset(&ci.viewer_hosts, "10.0.0.5");
        tset(&ci.lo_program_dir, "/usr/lib/libreoffice/program");
        tset(&ci.data_dir, "/tmp");
        tset(&ci.worker_path, "/bin/true");
        CHECK(config_finish(&ci, &err) && ci.nallowed == 2, "config with two addresses as allowed hosts");
        CHECK(up("https://10.0.0.5/x", &u) && policy_host_allowed(&ci, &u), "the listed address is allowed");
        url_free(&u);
        CHECK(up("https://[fd00::5]/x", &u) && policy_host_allowed(&ci, &u), "... and the listed IPv6 address");
        url_free(&u);
        CHECK(up("https://evil.10.0.0.5/x", &u) && u.host_is_ip == 0 && !policy_host_allowed(&ci, &u),
              "a host name that ends in a listed address is refused");
        CHECK(!policy_viewer_host(&ci, &u.host, u.host_is_ip), "... for the Online Viewers as well");
        url_free(&u);
        CHECK(up("https://a.b.10.0.0.5/x", &u) && !policy_host_allowed(&ci, &u), "... however many labels it has");
        url_free(&u);
        CHECK(tis(&ci.frame_ancestors, "https://10.0.0.5 https://[fd00::5]"),
              "CSP frame-ancestors: an address gets no wildcard either");
        config_free(&ci);
    }
    {
        /* the reading view's limit, and the LibreOffice for workbooks, which
         * goes into a command line inside quotes as the other paths do */
        static config cr;
        int ok;
        config_init(&cr);
        tset(&cr.external_url, "https://oos.contoso.com/");
        tset(&cr.allowed_hosts, "contoso.com");
        tset(&cr.lo_program_dir, "/usr/lib/libreoffice/program");
        tset(&cr.data_dir, "/tmp");
        tset(&cr.worker_path, "/bin/true");
        ok = cr.reading_docs == 16 && cr.lo_book_dir.dsc$w_length == 0 && config_finish(&cr, &err);
        cr.reading_docs = 257;
        ok = ok && !config_finish(&cr, &err) && tis(&err, "ReadingViewDocuments must be 0..256");
        cr.reading_docs = 0;
        tset(&cr.lo_book_dir, "C:\\LibreOffice \"25.2\"\\program");
        ok = ok && !config_finish(&cr, &err) && tis(&err, "paths must not contain quotes");
        tset(&cr.lo_book_dir, "C:\\LibreOffice 25.2\\program");
        CHECK(ok && config_finish(&cr, &err),
              "ReadingViewDocuments: 16 by default, 0..256; WorkbookLibreOfficeProgramDir: empty by default, no quotes");
        config_free(&cr);
    }
    CHECK(tis(&c.frame_ancestors, "https://contoso.com https://*.contoso.com https://fabrikam.net https://*.fabrikam.net "
                                 "https://sp.example.org https://*.sp.example.org"), "CSP frame-ancestors list");
    ip[0] = 127; ip[1] = 0; ip[2] = 0; ip[3] = 1;
    CHECK(!policy_ip_allowed(&c, 4, T64(ip, sizeof ip)), "loopback refused");
    ip[0] = 169; ip[1] = 254; ip[2] = 169; ip[3] = 254;
    CHECK(!policy_ip_allowed(&c, 4, T64(ip, sizeof ip)), "metadata/link-local refused");
    ip[0] = 10; ip[1] = 1;
    CHECK(policy_ip_allowed(&c, 4, T64(ip, sizeof ip)), "private range allowed");
    mem_fill(ip, 0, 16); ip[10] = 0xFF; ip[11] = 0xFF; ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "IPv4-mapped loopback refused");
    mem_fill(ip, 0, 16); ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "::1 refused");
    ip[0] = 0xFE; ip[1] = 0x80; ip[15] = 5;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "fe80::/10 refused");
    /* the same IPv4 addresses in the other IPv6 forms that carry one */
    mem_fill(ip, 0, 16); ip[1] = 0x64; ip[2] = 0xFF; ip[3] = 0x9B; ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "64:ff9b::127.0.0.1 (NAT64) refused");
    ip[12] = 169; ip[13] = 254; ip[14] = 169; ip[15] = 254;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "64:ff9b::169.254.169.254 refused");
    ip[12] = 10; ip[13] = 1; ip[14] = 2; ip[15] = 3;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "64:ff9b::10.1.2.3 allowed, as 10.1.2.3 is");
    mem_fill(ip, 0, 16); ip[0] = 0x20; ip[1] = 0x02; ip[2] = 127; ip[5] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "2002:7f00:1:: (6to4 to 127.0.0.1) refused");
    ip[2] = 169; ip[3] = 254; ip[4] = 169; ip[5] = 254;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "2002:a9fe:a9fe:: (6to4 to 169.254.169.254) refused");
    ip[2] = 192; ip[3] = 0; ip[4] = 2; ip[5] = 7;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "2002:c000:207:: (6to4 to a public address) allowed");
    mem_fill(ip, 0, 16); ip[12] = 127; ip[15] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "::127.0.0.1 (IPv4-compatible) refused");
    ip[12] = 10; ip[13] = 1;
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "::10.1.0.1 refused: nothing has such an address");
    mem_fill(ip, 0, 16);
    CHECK(!policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), ":: refused");
    mem_fill(ip, 0, 16); ip[0] = 0x20; ip[1] = 0x01; ip[2] = 0x0d; ip[3] = 0xb8; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "an ordinary global IPv6 address allowed");
    mem_fill(ip, 0, 16); ip[0] = 0xFD; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "a unique local IPv6 address (fd00::/8) allowed, like a private IPv4 one");
    c.allow_loopback = 1;
    mem_fill(ip, 0, 16); ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "::1 allowed with AllowLoopbackHosts (tests)");
    mem_fill(ip, 0, 16); ip[1] = 0x64; ip[2] = 0xFF; ip[3] = 0x9B; ip[12] = 127; ip[15] = 1;
    CHECK(policy_ip_allowed(&c, 6, T64(ip, sizeof ip)), "... and so is 127.0.0.1 in any of its forms");
    c.allow_loopback = 0;
    {
        /* WOPISrc: only the address of a WOPI file */
        static const char *good[] = {
            "/_vti_bin/wopi.ashx/files/8c2f6a1d0b7e4c0f9a3d5e6f7a8b9c0d",
            "/sites/team/_vti_bin/wopi.ashx/files/abc",
            "/owa/user@contoso.com/wopi/files/@/owaatt",
            "/DataCollabWeb/wopi/files/42",
            "/wopi/files/x",
            "/WOPI/Files/x",
            "/index.php/apps/richdocuments/wopi/files/17_oc1/contents",
        };
        static const char *bad[] = {
            "/",
            "/_layouts/15/start.aspx",
            "/wopi/files",                       /* no id                          */
            "/wopi/files/",
            "/files/abc",                        /* no wopi segment before          */
            "/mywopi/files/abc",                 /* does not begin with wopi        */
            "/wopi/folders/abc",
            "/wopi/x/files/abc",                 /* files does not follow directly  */
            "/wopi/files/../../_layouts/15/x.aspx",
            "/wopi/files/a/./b",
            "/wopi/files/a/%2e%2e/b",
            "/wopi/files/a/.%2E/b",
            "/wopi/files/a%2Fb",
            "/wopi/files/a%5cb",
            "/x/..%2f/wopi/files/a",
            "wopi/files/x",                      /* not a path                     */
        };
        unsigned k;
        int ok = 1;
        for (k = 0; k < sizeof good / sizeof good[0]; k++) {
            struct dsc$descriptor v = tv(good[k]);
            if (!policy_wopisrc_path(&v)) { ok = 0; printf("       not accepted: %s\n", good[k]); }
        }
        CHECK(ok, "WOPISrc paths of SharePoint, Exchange, Skype for Business and others accepted");
        ok = 1;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            struct dsc$descriptor v = tv(bad[k]);
            if (policy_wopisrc_path(&v)) { ok = 0; printf("       not refused: %s\n", bad[k]); }
        }
        CHECK(ok, "other paths refused: no wopi.../files/<id>, dot segments, hidden slashes");
    }
    {
        /* LogDirectory: setup replaces the folder's access control list, so
         * it must be a folder below a root, written fully qualified */
        static const char *const good[] = {
            "D:\\Logs",
            "D:\\Logs\\",                        /* a trailing separator, as a folder dialog leaves it */
            "d:/logs/oos",                       /* either separator, either case of the drive letter  */
            "E:\\\\Logs\\\\OOS",                 /* doubled separators count once                      */
            "D:\\Open Office\\logs.d",           /* blanks and periods inside a name                   */
            "\\\\fileserver\\oos$\\logs",        /* a share, and a folder below it                     */
            "\\\\fileserver\\oos$\\logs\\",
            "D:\\\xC3\x9C" "bung",               /* UTF-8 beyond ASCII                                 */
        };
        static const char *const bad[] = {
            "",
            "D:\\",                              /* the root of a drive                                */
            "D:",
            "D:\\\\",
            "D:/",
            "\\\\fileserver\\oos$",              /* the root of a share                                */
            "\\\\fileserver\\oos$\\",
            "\\\\fileserver",
            "\\\\",
            "logs",                              /* relative                                           */
            "D:logs",                            /* relative to the drive's current directory          */
            "\\logs",                            /* relative to the current drive                      */
            "D:\\.",                             /* the root again                                     */
            "D:\\..",
            "D:\\Logs\\..",
            "D:\\. ",                            /* cut away when Windows normalises the path          */
            "D:\\ ",
            "D:\\Logs\\ \\x",
            "\\\\fileserver\\oos$\\..",
            "\\\\?\\D:\\Logs",                   /* extended-length: the root is one name further in   */
            "\\\\?\\UNC\\fileserver\\oos$",
            "\\\\.\\D:\\Logs",                   /* a device path                                      */
            "1D:\\Logs",                         /* no drive letter                                    */
        };
        unsigned k;
        int ok = 1;
        for (k = 0; k < sizeof good / sizeof good[0]; k++) {
            struct dsc$descriptor v = tv(good[k]);
            if (!policy_log_dir(&v)) { ok = 0; printf("       not accepted: %s\n", good[k]); }
        }
        CHECK(ok, "LogDirectory: a folder below a drive or a share accepted");
        ok = 1;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            struct dsc$descriptor v = tv(bad[k]);
            if (policy_log_dir(&v)) { ok = 0; printf("       not refused: %s\n", bad[k]); }
        }
        CHECK(ok, "LogDirectory: roots, relative paths, dot names and device paths refused");
    }
    {
        /* the entropy daemon's settings, as the installation takes them */
        static const char *const hosts[] = { "ntp.metas.ch", "10.1.2.3", "2001:db8::1", "time-a.example", "A" };
        static const char *const no_hosts[] = { "", "-ntp.example", "ntp example", "ntp\"x", "ntp;x", "ntp/x",
                                                "ntp\\x", "ntp_x", "n\tp", "ntp.example --feed-kernel" };
        static const char *const pipes[] = { "entropyd", "entropyd-2", "rng_1.test", "E" };
        static const char *const no_pipes[] = { "", "-pipe", "a b", "a\\b", "\\\\.\\pipe\\entropyd", "a:b", "a\"b",
                                                "a/b" };
        char long_[300];
        struct dsc$descriptor lv;
        unsigned k;
        int ok = 1;
        for (k = 0; k < sizeof hosts / sizeof hosts[0]; k++) {
            struct dsc$descriptor v = tv(hosts[k]);
            if (!policy_entd_host(&v)) { ok = 0; printf("       not accepted: %s\n", hosts[k]); }
        }
        for (k = 0; k < sizeof no_hosts / sizeof no_hosts[0]; k++) {
            struct dsc$descriptor v = tv(no_hosts[k]);
            if (policy_entd_host(&v)) { ok = 0; printf("       not refused: %s\n", no_hosts[k]); }
        }
        CHECK(ok, "the entropy daemon's NTP server: a name or an address of letters, digits, full stops, hyphens "
                  "and colons; nothing with a blank, a quotation mark, a slash or a hyphen first");
        ok = 1;
        for (k = 0; k < sizeof pipes / sizeof pipes[0]; k++) {
            struct dsc$descriptor v = tv(pipes[k]);
            if (!policy_entd_pipe(&v)) { ok = 0; printf("       not accepted: %s\n", pipes[k]); }
        }
        for (k = 0; k < sizeof no_pipes / sizeof no_pipes[0]; k++) {
            struct dsc$descriptor v = tv(no_pipes[k]);
            if (policy_entd_pipe(&v)) { ok = 0; printf("       not refused: %s\n", no_pipes[k]); }
        }
        CHECK(ok, "the entropy daemon's pipe: a name of letters, digits, full stops, hyphens and underscores; no "
                  "backslash, no blank, no colon");
        mem_fill(long_, 'a', sizeof long_);
        dsc_view(&lv, long_, 255);
        ok = policy_entd_host(&lv);
        dsc_view(&lv, long_, 256);
        ok = ok && !policy_entd_host(&lv);
        dsc_view(&lv, long_, 100);
        ok = ok && policy_entd_pipe(&lv);
        dsc_view(&lv, long_, 101);
        CHECK(ok && !policy_entd_pipe(&lv), "... a server of 255 characters and a pipe of 100, and none longer");
        {
            static const char *const lists[] = { "ntp.metas.ch", "ntp.metas.ch;10.1.2.3", "a;b;c", "a;b;2001:db8::1;d" };
            static const char *const no_lists[] = { "", "a;b;c;d;e", "a;;b", ";a", "a;", "a; b", "a,b", "a;-b",
                                                    "a;b c" };
            ok = 1;
            for (k = 0; k < sizeof lists / sizeof lists[0]; k++) {
                struct dsc$descriptor v = tv(lists[k]);
                if (!policy_entd_hosts(&v)) { ok = 0; printf("       not accepted: %s\n", lists[k]); }
            }
            for (k = 0; k < sizeof no_lists / sizeof no_lists[0]; k++) {
                struct dsc$descriptor v = tv(no_lists[k]);
                if (policy_entd_hosts(&v)) { ok = 0; printf("       not refused: %s\n", no_lists[k]); }
            }
            dsc_view(&lv, long_, 255);
            ok = ok && policy_entd_hosts(&lv);
            long_[100] = ';';
            long_[255] = ';';
            dsc_view(&lv, long_, 257);
            ok = ok && !policy_entd_hosts(&lv);
            long_[100] = long_[255] = 'a';
            CHECK(ok, "the entropy daemon's NTP servers: one to four hosts, separated by single semicolons, 255 "
                      "characters in all; no fifth, no empty name, no blank");
        }
    }
    {
        struct dsc$descriptor f = tv("Report.Final.DOCX");
        $DESCRIPTOR_D(e);
        CHECK(policy_app_for(&f, &e) == APP_WORD && tis(&e, "docx"), "extension lookup");
        f = tv("tool.exe");
        CHECK(policy_app_for(&f, &e) == APP_NONE, "unsupported extension");
        str$free1_dx(&e);
    }
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com/wopi");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err), "ExternalUrl with a path refused");
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "http://oos.contoso.com");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err), "plain http ExternalUrl refused");
    config_free(&c);
    /* what a tile request, a key and a mouse event may be (wframe.h): the
     * bounds themselves, and the numbers that would wrap if they were
     * narrowed or multiplied before being checked */
    CHECK(wf_tile_ok(0, 0, 3840, 3840, 256, 256) && wf_tile_ok(0, 0, 7680, 7680, 1024, 1024) &&
          wf_tile_ok(WF_COORD_MAX, WF_COORD_MAX, 15, 15, 1, 1),
          "a tile as the page asks for it, the largest one, and one at the far end are taken");
    CHECK(!wf_tile_ok(0, 0, 1, 1, 4096, 4096) && !wf_tile_ok(0, 0, 1, 1, 1024, 1024) &&
          !wf_tile_ok(0, 0, 15360, 15360, 1025, 1024) && !wf_tile_ok(0, 0, 15360, 15360, 1024, 1025) &&
          !wf_tile_ok(0, 0, 0, 0, 0, 0) && !wf_tile_ok(0, 0, 15, 15, 0, 1),
          "the tile that ended the worker - one twip on 4096 pixels - is refused, as is any side over 1024 or of 0");
    CHECK(wf_tile_ok(0, 0, 1920, 1920, 1024, 1024) && !wf_tile_ok(0, 0, 1919, 1920, 1024, 1024) &&
          !wf_tile_ok(0, 0, 1920, 1919, 1024, 1024) && wf_tile_ok(0, 0, 1536000, 1536000, 1024, 1024) &&
          !wf_tile_ok(0, 0, 1536001, 1536000, 1024, 1024) && !wf_tile_ok(0, 0, 1536000, 1536001, 1024, 1024),
          "the zoom of a tile is bounded at 800 % and at 1 %, in each direction");
    CHECK(!wf_tile_ok((uint64_t) WF_COORD_MAX + 1, 0, 15, 15, 1, 1) && !wf_tile_ok(0, (uint64_t) WF_COORD_MAX + 1, 15, 15, 1, 1) &&
          !wf_tile_ok(0xFFFFFFFF00000000ull, 0, 15, 15, 1, 1) && !wf_tile_ok(0, 0, 0x2000000000000000ull, 15, 1, 1) &&
          !wf_tile_ok(0, 0, 15, 0xFFFFFFFFFFFFFFFFull, 1, 1) && !wf_tile_ok(0, 0, 15, 15, 0x100000001ull, 1),
          "positions and sizes that only fit after wrapping around are refused");
    CHECK(wf_key_ok(WF_KIND_TEXT, 0, 'a', 0) && wf_key_ok(WF_KIND_TEXT, 1, 0x10FFFF, 0) && wf_key_ok(WF_KIND_TEXT, 0, 0, 0x0FFF) &&
          !wf_key_ok(WF_KIND_TEXT, 2, 'a', 0) && !wf_key_ok(WF_KIND_TEXT, 0, 0x110000, 0) && !wf_key_ok(WF_KIND_TEXT, 0, 0xD800, 0) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0xDFFF, 0) && wf_key_ok(WF_KIND_TEXT, 0, 0xE000, 0) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0, 0x1000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 0x2000 | 1280) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0x100000061ull, 0),
          "a key is a character or a key code, without half a surrogate pair; a modifier alone or Ctrl with Return is none");
    CHECK(wf_key_ok(WF_KIND_TEXT, 0, 0, 1280 | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_SHEET, 0, 0, 1282 | WF_KEY_SHIFT) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, 1280 | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 1282 | WF_KEY_SHIFT | WF_KEY_CTRL) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 'x', 1280 | WF_KEY_SHIFT) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 1283 | WF_KEY_SHIFT),
          "Return and Tab may come with Shift - and with nothing else, and Backspace not at all");
    CHECK(wf_key_ok(WF_KIND_SHEET, 0, 0, WF_KEY_F2) && !wf_key_ok(WF_KIND_TEXT, 0, 0, WF_KEY_F2) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, 768) && !wf_key_ok(WF_KIND_SHEET, 0, 0, 793) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 779) &&
          !wf_key_ok(WF_KIND_SHEET, 0, 0, WF_KEY_F2 | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_TEXT, 0, 0, 767) &&
          wf_key_ok(WF_KIND_TEXT, 0, 0, 794) && wf_key_ok(WF_KIND_SLIDES, 0, 0, WF_KEY_F2) &&
          !wf_key_ok(WF_KIND_SLIDES, 0, 0, 768) && !wf_key_ok(WF_KIND_SLIDES, 0, 0, WF_KEY_F2 | WF_KEY_SHIFT),
          "of the function keys only F2 passes, in a spreadsheet and a presentation - it edits the cell, the shape's text");
    CHECK(wf_client_ok(512, 7680, 0, 0, 20000, 9000) && wf_client_ok(256, 480, 100, 200, 1, 1) &&
          !wf_client_ok(256, 480, 100, 200, 0, 1) && !wf_client_ok(256, 480, 100, 200, 1, 0) &&
          !wf_client_ok(512, 479, 0, 0, 1, 1) && !wf_client_ok(512, 768001, 0, 0, 1, 1) && !wf_client_ok(0, 15, 0, 0, 1, 1) &&
          !wf_client_ok(1025, 15375, 0, 0, 1, 1) && !wf_client_ok(512, 7680, WF_COORD_MAX, 0, 1, 1) &&
          wf_client_ok(512, 7680, WF_COORD_MAX - 1, 0, 1, 1) && !wf_client_ok(512, 7680, 0, 0x100000000ull, 1, 1) &&
          !wf_client_ok(512, 7680, 0, 0, 0xFFFFFFFFFFFFFFFFull, 2),
          "a spreadsheet's zoom is a tile's, and its area lies within what a document can have");
    CHECK(wf_mouse_ok(0, 10, 10, 1, 1, 0) && wf_mouse_ok(1, 10, 10, 3, 1, 0) && wf_mouse_ok(2, 10, 10, 1, 0, 0) &&
          !wf_mouse_ok(3, 10, 10, 1, 1, 0) && !wf_mouse_ok(0, 10, 10, 0, 1, 0) && !wf_mouse_ok(0, 10, 10, 4, 1, 0) &&
          !wf_mouse_ok(0, 10, 10, 1, 0, 0) && !wf_mouse_ok(0, 10, 10, 1, 2, 0) && !wf_mouse_ok(0, 10, 10, 1, 4, 0) &&
          !wf_mouse_ok(0, 10, 10, 1, 1, 8192) && !wf_mouse_ok(0, (uint64_t) WF_COORD_MAX + 1, 10, 1, 1, 0) &&
          !wf_mouse_ok(0, 10, 0x100000000ull, 1, 1, 0),
          "a mouse event is a click or a move with the left button, up to three times, and not with Ctrl");
    /* The keyed hash a lock id is made with (plat_hmac_sha256). On Windows
     * it is the system's; what runs here is the test platform's own, and
     * these are the test cases 1, 2, 3 and 6 of RFC 4231 - a short key, a
     * key shorter than the digest, data longer than a block and a key
     * longer than a block. */
    {
        static const struct { const char *key; size_t klen; const char *data; size_t n; const char *hex; } tc[] = {
            { "\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b", 20, "Hi There", 8,
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7" },
            { "Jefe", 4, "what do ya want for nothing?", 28,
              "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843" },
            { NULL, 20, NULL, 50, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe" },
            { NULL, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54,
              "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54" } };
        unsigned char aa[131], dd[50], mac[32];
        char hex[65];
        size_t i, k;
        int good = 0;
        mem_fill(aa, 0xaa, sizeof aa);
        mem_fill(dd, 0xdd, sizeof dd);
        for (i = 0; i < sizeof tc / sizeof tc[0]; i++) {
            if (!plat_hmac_sha256(T32(tc[i].key ? (const void *) tc[i].key : (const void *) aa, tc[i].klen), T32(tc[i].data ? (const void *) tc[i].data : (const void *) dd, tc[i].n), mac))
                continue;
            for (k = 0; k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", mac[k]);
            if (strcmp(hex, tc[i].hex) == 0) good++;
        }
        CHECK(good == 4, "HMAC-SHA-256 of the test platform: four test cases of RFC 4231");
    }
    /* the formats of editing (wframe.h): what the worker can save, and
     * the part of it that is offered */
    {
        static const $DESCRIPTOR(docx, "docx"); static const $DESCRIPTOR(odt, "odt");
        static const $DESCRIPTOR(xlsx, "xlsx"); static const $DESCRIPTOR(odp, "odp");
        static const $DESCRIPTOR(rtf, "rtf"); static const $DESCRIPTOR(doc, "doc");
        static const $DESCRIPTOR(docm, "docm"); static const $DESCRIPTOR(pdf, "pdf");
        static const $DESCRIPTOR(upper, "DOCX"); static const $DESCRIPTOR(longer, "docxx");
        static const $DESCRIPTOR(shorter, "doc"); static const $DESCRIPTOR(none, "");
        static const $DESCRIPTOR(f_docx, "MS Word 2007 XML"); static const $DESCRIPTOR(f_odt, "writer8");
        static const $DESCRIPTOR(f_docm, "MS Word 2007 XML VBA");
        const struct dsc$descriptor *f = wf_save_filter(&docx), *g = wf_save_filter(&odt), *m = wf_save_filter(&docm);
        CHECK(f && g && m && str$compare_eql(f, &f_docx) == 0 && str$compare_eql(g, &f_odt) == 0 &&
              str$compare_eql(m, &f_docm) == 0 && wf_editable(&docx) && wf_editable(&odt) && wf_editable(&docm) &&
              wf_editable(&upper),
              "docx, docm and odt are saved with their filters - docm with the one that keeps the macros - and "
              "editing is offered for them");
        static const $DESCRIPTOR(ods, "ods"); static const $DESCRIPTOR(xlsm, "xlsm");
        static const $DESCRIPTOR(f_xlsx, "Calc MS Excel 2007 XML"); static const $DESCRIPTOR(f_ods, "calc8");
        const struct dsc$descriptor *x = wf_save_filter(&xlsx), *o = wf_save_filter(&ods);
        CHECK(x && o && str$compare_eql(x, &f_xlsx) == 0 && str$compare_eql(o, &f_ods) == 0 && wf_editable(&xlsx) &&
              wf_editable(&ods) && !wf_editable(&xlsm) && !wf_save_filter(&xlsm),
              "xlsx and ods are saved with Calc's filters and are offered for editing (of one sheet); xlsm is not");
        static const $DESCRIPTOR(pptx, "pptx"); static const $DESCRIPTOR(pptm, "pptm"); static const $DESCRIPTOR(ppt, "ppt");
        static const $DESCRIPTOR(f_pptx, "Impress MS PowerPoint 2007 XML"); static const $DESCRIPTOR(f_odp, "impress8");
        const struct dsc$descriptor *px = wf_save_filter(&pptx), *op = wf_save_filter(&odp);
        CHECK(px && op && str$compare_eql(px, &f_pptx) == 0 && str$compare_eql(op, &f_odp) == 0 && wf_editable(&pptx) &&
              wf_editable(&odp) && !wf_editable(&pptm) && !wf_save_filter(&pptm) && !wf_editable(&ppt),
              "pptx and odp are saved with Impress's filters and are offered for editing (from 0.53.0); pptm and ppt are not");
        CHECK(wf_ext_kind(&docx) == WF_KIND_TEXT && wf_ext_kind(&docm) == WF_KIND_TEXT && wf_ext_kind(&odt) == WF_KIND_TEXT &&
              wf_ext_kind(&xlsx) == WF_KIND_SHEET && wf_ext_kind(&ods) == WF_KIND_SHEET && wf_ext_kind(&odp) == WF_KIND_SLIDES &&
              wf_ext_kind(&pptx) == WF_KIND_SLIDES && wf_ext_kind(&ppt) == -1 && wf_ext_kind(&rtf) == -1 &&
              wf_ext_kind(&none) == -1,
              "a format is edited as the kind of document LibreOffice has to find in it");
        CHECK(!wf_save_filter(&rtf) && !wf_save_filter(&doc) && !wf_save_filter(&pdf) &&
              !wf_editable(&rtf) && !wf_editable(&doc) && !wf_editable(&pdf) &&
              !wf_save_filter(&longer) && !wf_save_filter(&shorter) && !wf_save_filter(&none),
              "what has no filter is not offered: rtf, the binary formats, pdf, and no near miss");
    }
    /* each kind of worker has its own memory limit, and neither may be
     * set so low that LibreOffice cannot start */
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(c.worker_mem_mb == 2048 && c.edit_mem_mb == 2048 && config_finish(&c, &err),
          "both kinds of worker may have 2048 MB unless told otherwise");
    c.edit_mem_mb = 255;
    CHECK(!config_finish(&c, &err) && err.dsc$w_length >= 18 && memcmp(err.dsc$a_pointer, "EditWorkerMemoryMB", 18) == 0,
          "an EditWorkerMemoryMB below 256 is refused, by its name");
    config_free(&c);
    str$free1_dx(&err);
}

static void t_proof(void)
{
    buf b;
    struct dsc$descriptor tok = tv("tok"), url = tv("https://h/wopi/files/1?access_token=tok");
    $DESCRIPTOR_D(v);
    static const unsigned char want[] = {
        0, 0, 0, 3, 't', 'o', 'k', 0, 0, 0, 39,
        'H', 'T', 'T', 'P', 'S', ':', '/', '/', 'H', '/', 'W', 'O', 'P', 'I', '/', 'F', 'I', 'L', 'E', 'S',
        '/', '1', '?', 'A', 'C', 'C', 'E', 'S', 'S', '_', 'T', 'O', 'K', 'E', 'N', '=', 'T', 'O', 'K',
        0, 0, 0, 8, 0x08, 0xD8, 0xB3, 0x84, 0xE2, 0x00, 0x00, 0x00 };
    unsigned char mod[256], e[3] = { 1, 0, 1 };
    printf("== proof data\n");
    buf_init(&b, 0, 0);
    CHECK(proof_data(&b, &tok, &url, 0x08D8B384E2000000ULL) && D64N(b.d) == sizeof want && memcmp(D64P(b.d), want, D64N(b.d)) == 0,
          "proof bytes: lengths, upper-case URL, big-endian ticks");
    buf_free(&b);
    mem_fill(mod, 0xC3, sizeof mod);
    CHECK(proof_csp_blob(&v, T32(mod, sizeof mod), T32(e, 3)) && v.dsc$w_length >= 16 && memcmp(v.dsc$a_pointer, "BgIAAACkAABSU0Ex", 16) == 0,
          "CSP PUBLICKEYBLOB header (BgIAAACkAABSU0Ex)");
    str$free1_dx(&v);
}

/* unc_check on a C string; 1 = accepted */
static int unc(const char *z, const char *want_server, const char *want_file)
{
    struct dsc$descriptor s = tv(z);
    $DESCRIPTOR_D(srv);
    $DESCRIPTOR_D(f);
    $DESCRIPTOR_D(why);
    int ip = 0, ok = unc_check(&s, &srv, &ip, &f, &why);
    if (ok && want_server) ok = tis(&srv, want_server) && tis(&f, want_file);
    str$free1_dx(&srv); str$free1_dx(&f); str$free1_dx(&why);
    return ok;
}

static void t_viewer(void)
{
    config c;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(out);
    vsrc v;
    struct dsc$descriptor s;
    printf("== Online Viewers: UNC paths\n");
    CHECK(unc("\\\\FileServer\\Docs\\Plan 2026.docx", "fileserver", "Plan 2026.docx"), "plain UNC path; server in lower case");
    CHECK(unc("\\\\fs.contoso.com\\docs$\\x\\y.xlsx", "fs.contoso.com", "y.xlsx"), "hidden share (name$) allowed");
    CHECK(unc("\\\\10.1.2.3\\s\\a.docx", "10.1.2.3", "a.docx"), "IPv4 server");
    CHECK(!unc("\\\\?\\C:\\secret.docx", 0, 0) && !unc("\\\\.\\pipe\\x.docx", 0, 0), "device / long-path prefixes refused");
    CHECK(!unc("\\\\fs\\share\\..\\x.docx", 0, 0) && !unc("\\\\fs\\share\\.\\x.docx", 0, 0), "relative components refused");
    CHECK(!unc("\\\\fs\\share\\\\x.docx", 0, 0) && !unc("\\\\fs\\share\\x.docx\\", 0, 0), "empty components refused");
    CHECK(!unc("\\\\fs\\share\\x.docx:hidden", 0, 0), "alternate data stream refused");
    CHECK(!unc("\\\\fs\\share\\x.docx.", 0, 0) && !unc("\\\\fs\\share\\x.docx ", 0, 0), "trailing dot / blank refused");
    CHECK(!unc("\\\\fs\\share\\CON.docx", 0, 0) && !unc("\\\\fs\\share\\nul .docx", 0, 0) &&
          !unc("\\\\fs\\share\\COM1.xlsx", 0, 0) && !unc("\\\\fs\\share\\LPT\xc2\xb9.docx", 0, 0),
          "device names refused (CON, NUL with blank, COM1, LPT superscript 1)");
    CHECK(unc("\\\\fs\\share\\CONTRACT.docx", "fs", "CONTRACT.docx") && unc("\\\\fs\\share\\COM10.docx", "fs", "COM10.docx"),
          "names that only start like devices are fine");
    CHECK(!unc("\\\\fs\\C$\\x.docx", 0, 0) && !unc("\\\\fs\\ADMIN$\\x.docx", 0, 0) && !unc("\\\\fs\\ipc$\\x.docx", 0, 0),
          "administrative shares refused");
    CHECK(!unc("\\\\evil@SSL@8443\\dav\\x.docx", 0, 0) && !unc("\\\\evil@80\\x\\y.docx", 0, 0),
          "WebDAV forms (@SSL, @port) refused");
    CHECK(!unc("\\\\2130706433\\s\\x.docx", 0, 0) && !unc("\\\\127.1\\s\\x.docx", 0, 0), "numeric server spellings refused");
    CHECK(!unc("\\\\fs:445\\s\\x.docx", 0, 0) && !unc("\\\\[::1]\\s\\x.docx", 0, 0), "ports and IPv6 brackets refused");
    CHECK(!unc("\\\\fs\\share", 0, 0) && !unc("\\\\fs", 0, 0) && !unc("\\\\\\share\\x.docx", 0, 0), "incomplete paths refused");
    CHECK(!unc("\\\\fs\\s\\a\x01" "b.docx", 0, 0) && !unc("\\\\fs\\s\\a|b.docx", 0, 0) && !unc("\\\\fs\\s\\a/b.docx", 0, 0),
          "control and reserved characters refused");
    CHECK(!unc("\\\\fs\\s\\\xff.docx", 0, 0), "invalid UTF-8 refused");

    printf("== Online Viewers: addresses and links\n");
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(config_finish(&c, &err) && c.nviewer == 0, "no OnlineViewerHosts: viewers off");
    vsrc_init(&v);
    s = tv("https://intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OFF, "every address refused while off");
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.viewer_hosts, "intranet.contoso.com; fs01, 10.0.0.5");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(config_finish(&c, &err) && c.nviewer == 3, "three viewer hosts");
    CHECK(tis(&c.viewer_ancestors, "https://sp.contoso.com https://*.sp.contoso.com https://intranet.contoso.com "
                                  "https://*.intranet.contoso.com https://fs01 https://*.fs01 https://10.0.0.5"),
          "viewer frame-ancestors: WOPI hosts plus viewer hosts");
    s = tv("https://intranet.contoso.com/sites/x/Shared%20Documents/Q3%20Report.pptx?web=1");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK && v.kind == VSRC_URL && tis(&v.filename, "Q3 Report.pptx") &&
          tis(&v.ext, "pptx") && v.app == APP_POWERPOINT && tis(&v.server, "intranet.contoso.com"),
          "https address: file name decoded, query ignored");
    vsrc_free(&v);
    s = tv("https://www.intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK, "subdomain of a viewer host");
    vsrc_free(&v);
    s = tv("https://evil.example.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "other host refused");
    vsrc_free(&v);
    s = tv("https://sp.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "a WOPI host is not a viewer host by itself");
    vsrc_free(&v);
    s = tv("http://intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SCHEME, "plain http refused unless OnlineViewersAllowHttp");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/download.aspx?id=7");
    CHECK(viewer_check(&c, &s, &v, &why) == V_TYPE, "no file name with a type in the path: refused");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/a%2F..%2Fb.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "encoded separator in the file name refused");
    vsrc_free(&v);
    s = tv("https://user@intranet.contoso.com/a.docx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "user-info refused");
    vsrc_free(&v);
    s = tv("\\\\FS01\\Public\\Budget.xlsx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_OK && v.kind == VSRC_UNC && v.app == APP_EXCEL, "UNC path on a viewer host");
    vsrc_free(&v);
    s = tv("\\\\fs02\\Public\\Budget.xlsx");
    CHECK(viewer_check(&c, &s, &v, &why) == V_HOST, "UNC path on another server refused");
    vsrc_free(&v);
    s = tv("\\\\10.0.0.5\\p\\x.exe");
    CHECK(viewer_check(&c, &s, &v, &why) == V_TYPE, "unsupported type refused");
    vsrc_free(&v);
    s = tv("file:///etc/passwd");
    CHECK(viewer_check(&c, &s, &v, &why) == V_SYNTAX, "file: URL refused");
    vsrc_free(&v);
    s = tv("https://intranet.contoso.com/Shared Documents/Q3 Report.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "https://intranet.contoso.com/Shared%20Documents/Q3%20Report.docx"),
          "normalize: blanks in a URL become %20");
    s = tv("HTTPS://h/a b.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "HTTPS://h/a%20b.docx"), "normalize: scheme in any case");
    s = tv("\\\\fs\\Public Docs\\a b.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "\\\\fs\\Public Docs\\a b.docx"), "normalize: UNC path unchanged");
    s = tv("http://h/a\tb.docx");
    CHECK($VMS_STATUS_SUCCESS(viewer_normalize(&out, &s)) && tis(&out, "http://h/a\tb.docx"), "normalize: nothing but blanks rewritten");
    s = tv("\\\\servername\\path1\\path2\\file");
    CHECK($VMS_STATUS_SUCCESS(viewer_link(&out, &c, &s, 0)) &&
          tis(&out, "https://oos.contoso.com/op/view.aspx?src=%5C%5Cservername%5Cpath1%5Cpath2%5Cfile"),
          "view link as Office Online Server builds it");
    CHECK($VMS_STATUS_SUCCESS(viewer_link(&out, &c, &s, 1)) &&
          tis(&out, "https://oos.contoso.com/op/embed.aspx?src=%5C%5Cservername%5Cpath1%5Cpath2%5Cfile"), "embed link");
    {
        struct dsc$descriptor t = tv("a\"<b>.docx");
        char *z;
        z = $VMS_STATUS_SUCCESS(viewer_embed_code(&out, &c, 0, &s, &t)) ? tz(&out) : NULL;
        static const char head[] = "<iframe src=\"https://oos.contoso.com/op/embed.aspx?src=%5C%5Cservername";
        CHECK(z && strncmp(z, head, sizeof head - 1) == 0 &&
              strstr(z, "title=\"a&quot;&lt;b&gt;.docx\"") != NULL &&
              strstr(z, "width=\"476px\" height=\"288px\"") != NULL,
              "embed code: OOS size, title escaped");
        free(z);
    }
    config_free(&c);
    config_init(&c);
    tset(&c.external_url, "https://oos.contoso.com");
    tset(&c.allowed_hosts, "sp.contoso.com");
    tset(&c.viewer_hosts, "intranet.contoso.com:8080");
    tset(&c.lo_program_dir, "x"); tset(&c.data_dir, "x"); tset(&c.worker_path, "x");
    CHECK(!config_finish(&c, &err) && err.dsc$w_length >= 17 && memcmp(err.dsc$a_pointer, "OnlineViewerHosts", 17) == 0, "invalid viewer host entry named in the error");
    config_free(&c);
    str$free1_dx(&err); str$free1_dx(&why); str$free1_dx(&out);
}

/* what an editor's page shows of a tile's answer: the packed pixels
 * unpacked (tile.h) - written here a second time, as web/editor.js has it,
 * so that the packer is not tested against itself. Returns the pixels
 * written, or (size_t) -1 if the pieces do not end where data and room do. */
static size_t t_unpack(const unsigned char *in, size_t n, unsigned char *out, size_t room)
{
    size_t at = 0, o = 0, k, i;
    while (at < n) {
        unsigned c = in[at++];
        if (c < 0x40) {
            k = c + 1;
            if (at + 4 > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) memcpy(out + 4 * (o + i), in + at, 4);
            at += 4;
        } else if (c < 0x80) {
            k = c - 0x3F;
            if (o + k > room) return (size_t) -1;
            mem_fill(out + 4 * o, 0xFF, 4 * k);
        } else if (c < 0xC0) {
            k = c - 0x7F;
            if (at + 4 * k > n || o + k > room) return (size_t) -1;
            memcpy(out + 4 * o, in + at, 4 * k);
            at += 4 * k;
        } else {
            k = c - 0xBF;
            if (at + k > n || o + k > room) return (size_t) -1;
            for (i = 0; i < k; i++) {
                out[4 * (o + i)] = out[4 * (o + i) + 1] = out[4 * (o + i) + 2] = in[at + i];
                out[4 * (o + i) + 3] = 255;
            }
            at += k;
        }
        o += k;
    }
    return o;
}

/* the editor of 0.30: what its page may send (wframe.h) and how the tiles
 * travel (tile.h) */
static void t_editor(void)
{
    struct dsc$descriptor zn = tv("ED"), v, name;
    unsigned int zone;
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(args);
    $DESCRIPTOR_D(o);
    int i, ok;
    printf("== the editor: input with values, states, tiles\n");
    zone = app_new_zone(&zn);

    /* keys: Shift and Ctrl travel with the eight keys that move the cursor */
    ok = 1;
    for (i = 1024; i <= 1031; i++)
        ok = ok && wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | WF_KEY_SHIFT) && wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | WF_KEY_CTRL) &&
             wf_key_ok(WF_KIND_TEXT, 1, 0, (uint64_t) i | WF_KEY_SHIFT | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_TEXT, 0, 'a', (uint64_t) i | WF_KEY_SHIFT) &&
             !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x4000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x8000) &&
             !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x10000) && !wf_key_ok(WF_KIND_TEXT, 0, 0, (uint64_t) i | 0x100001000ull);
    CHECK(ok && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1023 | WF_KEY_SHIFT) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1032 | WF_KEY_CTRL) && !wf_key_ok(WF_KIND_TEXT, 0, 0, 1283 | WF_KEY_CTRL) &&
          !wf_key_ok(WF_KIND_TEXT, 0, 0, 'A' | WF_KEY_SHIFT),
          "Shift and Ctrl go with the keys that move the cursor - with no other key, no character, no other modifier");
    CHECK(wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_SHIFT) && wf_mouse_ok(0, 10, 10, 2, 1, 0) && !wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_CTRL) &&
          !wf_mouse_ok(0, 10, 10, 1, 1, WF_KEY_SHIFT | WF_KEY_CTRL) && !wf_mouse_ok(0, 10, 10, 1, 1, 0x100001000ull),
          "a click may come with Shift, and with nothing else");
    /* what can change a document */
    CHECK(wf_key_edits(WF_KIND_TEXT, 'a', 0) && wf_key_edits(WF_KIND_TEXT, 0, 1280) && wf_key_edits(WF_KIND_TEXT, 0, 1282) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1283) && wf_key_edits(WF_KIND_TEXT, 0, 1286) && wf_key_edits(WF_KIND_TEXT, 0, 1023) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1032) && !wf_key_edits(WF_KIND_TEXT, 0, 1024) && !wf_key_edits(WF_KIND_TEXT, 0, 1031) &&
          !wf_key_edits(WF_KIND_TEXT, 0, 1026 | WF_KEY_SHIFT) && !wf_key_edits(WF_KIND_TEXT, 0, 1029 | WF_KEY_CTRL | WF_KEY_SHIFT) &&
          !wf_key_edits(WF_KIND_TEXT, 0, 1281),
          "a character, Return, Tab and the keys that delete change a document; the keys that move the cursor and Escape do not");
    CHECK(wf_key_edits(WF_KIND_SHEET, 'a', 0) && wf_key_edits(WF_KIND_SHEET, 0, 1283) && wf_key_edits(WF_KIND_SHEET, 0, 1286) &&
          !wf_key_edits(WF_KIND_SHEET, 0, 1280) && !wf_key_edits(WF_KIND_SHEET, 0, 1282 | WF_KEY_SHIFT) &&
          !wf_key_edits(WF_KIND_SHEET, 0, WF_KEY_F2) && !wf_key_edits(WF_KIND_SHEET, 0, 1027) &&
          wf_key_edits(WF_KIND_TEXT, 0, 1280 | WF_KEY_SHIFT),
          "in a spreadsheet Return, Tab and F2 move or edit and change nothing; typing and deleting do");
    CHECK(wf_key_edits(WF_KIND_SLIDES, 'a', 0) && wf_key_edits(WF_KIND_SLIDES, 0, 1024) && wf_key_edits(WF_KIND_SLIDES, 0, 1027) &&
          wf_key_edits(WF_KIND_SLIDES, 0, 1025 | WF_KEY_SHIFT) && wf_key_edits(WF_KIND_SLIDES, 0, 1286) &&
          wf_key_edits(WF_KIND_SLIDES, 0, 1283) && wf_key_edits(WF_KIND_SLIDES, 0, 1280) &&
          !wf_key_edits(WF_KIND_SLIDES, 0, 1030) && !wf_key_edits(WF_KIND_SLIDES, 0, 1031) &&
          !wf_key_edits(WF_KIND_SLIDES, 0, 1028) && !wf_key_edits(WF_KIND_SLIDES, 0, 1029 | WF_KEY_CTRL) &&
          !wf_key_edits(WF_KIND_SLIDES, 0, 1281) && !wf_key_edits(WF_KIND_SLIDES, 0, 1282) &&
          !wf_key_edits(WF_KIND_SLIDES, 0, 1282 | WF_KEY_SHIFT) && !wf_key_edits(WF_KIND_SLIDES, 0, WF_KEY_F2),
          "in a presentation the arrows move a selected shape and count; going to another slide or shape, F2 and Escape do not");
    v = tv(".uno:SelectAll");
    ok = !wf_uno_edits(&v) && wf_uno_allowed(WF_KIND_TEXT, &v) && wf_uno_allowed(WF_KIND_SHEET, &v);
    v = tv(".uno:SelectColumn");
    ok = ok && !wf_uno_edits(&v);
    v = tv(".uno:SelectRow");
    ok = ok && !wf_uno_edits(&v);
    v = tv(".uno:Bold");
    ok = ok && wf_uno_edits(&v);
    v = tv(".uno:Undo");
    CHECK(ok && wf_uno_edits(&v), "every command changes a document but selecting all, a column or a row");
    {
        static const char *const both[] = { ".uno:Bold", ".uno:Italic", ".uno:Underline", ".uno:Undo", ".uno:Redo",
            ".uno:Strikeout", ".uno:ResetAttributes", ".uno:SelectAll" };
        static const char *const text[] = { ".uno:SuperScript", ".uno:SubScript", ".uno:LeftPara",
            ".uno:CenterPara", ".uno:RightPara", ".uno:JustifyPara", ".uno:DefaultBullet", ".uno:DefaultNumbering",
            ".uno:IncrementIndent", ".uno:DecrementIndent", ".uno:InsertPagebreak" };
        static const char *const sheet[] = { ".uno:AlignLeft", ".uno:AlignHorizontalCenter", ".uno:AlignRight",
            ".uno:AlignTop", ".uno:AlignVCenter", ".uno:AlignBottom", ".uno:WrapText", ".uno:ToggleMergeCells",
            ".uno:NumberFormatStandard", ".uno:NumberFormatCurrency", ".uno:NumberFormatPercent", ".uno:NumberFormatDate",
            ".uno:NumberFormatIncDecimals", ".uno:NumberFormatDecDecimals", ".uno:InsertRowsBefore",
            ".uno:InsertColumnsBefore", ".uno:DeleteRows", ".uno:DeleteColumns", ".uno:AutoSum", ".uno:SortAscending",
            ".uno:SortDescending", ".uno:SelectColumn", ".uno:SelectRow" };
        static const char *const never[] = { ".uno:CharFontName", ".uno:FontHeight", ".uno:Color", ".uno:StyleApply",
            ".uno:Paste", ".uno:Copy", ".uno:Cut", ".uno:Save", ".uno:SaveAs", ".uno:Print", ".uno:InsertGraphic",
            ".uno:HyperlinkDialog", ".uno:FontDialog", ".uno:SelectAll ", ".uno:selectall", ".uno:Bold=true",
            ".uno:InsertCell", ".uno:DeleteCell", ".uno:Delete", ".uno:EnterString", ".uno:GoToCell",
            ".uno:BackgroundColor", ".uno:NumberFormatThousands", ".uno:MergeCells", ".uno:InsertObjectChart",
            ".uno:DataFilterAutoFilter", ".uno:ModifiedStatus" };
        ok = 1;
        static const char *const slides[] = { ".uno:Bold", ".uno:Italic", ".uno:Underline", ".uno:Undo", ".uno:Redo",
            ".uno:Strikeout", ".uno:SelectAll", ".uno:SuperScript", ".uno:SubScript", ".uno:LeftPara", ".uno:CenterPara",
            ".uno:RightPara", ".uno:JustifyPara", ".uno:DefaultBullet", ".uno:DefaultNumbering", ".uno:SetDefault",
            ".uno:Grow", ".uno:Shrink", ".uno:InsertPage", ".uno:DuplicatePage", ".uno:DeletePage" };
        static const char *const not_slides[] = { ".uno:ResetAttributes", ".uno:IncrementIndent", ".uno:InsertPagebreak",
            ".uno:AlignLeft", ".uno:InsertRowsBefore", ".uno:SelectColumn", ".uno:InsertSlide", ".uno:DeleteSlide",
            ".uno:Presentation", ".uno:InsertPage ", ".uno:insertpage", ".uno:SetDefault=x", ".uno:SlideSorter",
            ".uno:ModifiedStatus" };
        for (i = 0; i < (int) (sizeof both / sizeof both[0]); i++) {
            v = tv(both[i]);
            ok = ok && wf_uno_allowed(WF_KIND_TEXT, &v) && wf_uno_allowed(WF_KIND_SHEET, &v) &&
                 !wf_uno_allowed(WF_KIND_DRAWING, &v) && !wf_uno_allowed(WF_KIND_OTHER, &v);
        }
        CHECK(ok, "the commands of both ribbons are allowed in texts and in spreadsheets, and not in drawings or others");
        for (i = 0; i < (int) (sizeof slides / sizeof slides[0]); i++) {
            v = tv(slides[i]);
            ok = ok && wf_uno_allowed(WF_KIND_SLIDES, &v);
        }
        for (i = 0; i < (int) (sizeof not_slides / sizeof not_slides[0]); i++) {
            v = tv(not_slides[i]);
            ok = ok && !wf_uno_allowed(WF_KIND_SLIDES, &v);
        }
        v = tv(".uno:InsertPage");
        ok = ok && wf_uno_edits(&v) && !wf_uno_allowed(WF_KIND_TEXT, &v) && !wf_uno_allowed(WF_KIND_SHEET, &v);
        v = tv(".uno:Grow");
        CHECK(ok && !wf_uno_allowed(WF_KIND_TEXT, &v),
              "a presentation's ribbon has its own list: the text's formatting, Impress's own and the slides' commands - and no other");
        for (i = 0; i < (int) (sizeof text / sizeof text[0]); i++) {
            v = tv(text[i]);
            ok = ok && wf_uno_allowed(WF_KIND_TEXT, &v) && !wf_uno_allowed(WF_KIND_SHEET, &v);
        }
        for (i = 0; i < (int) (sizeof sheet / sizeof sheet[0]); i++) {
            v = tv(sheet[i]);
            ok = ok && wf_uno_allowed(WF_KIND_SHEET, &v) && !wf_uno_allowed(WF_KIND_TEXT, &v);
        }
        CHECK(ok, "a text's commands are a text's and a spreadsheet's a spreadsheet's");
        for (i = 0; i < (int) (sizeof never / sizeof never[0]); i++) {
            v = tv(never[i]);
            ok = ok && !wf_uno_allowed(WF_KIND_TEXT, &v) && !wf_uno_allowed(WF_KIND_SHEET, &v);
        }
        CHECK(ok, "the commands that take a value, open a dialog or reach a file are not commands in either");
    }
    /* the states the page is told */
    ok = wf_state_name(WF_STATES) == NULL && wf_state_name(255) == NULL;
    for (i = 0; i < WF_STATES; i++) {
        const struct dsc$descriptor *n = wf_state_name((unsigned) i);
        ok = ok && n && n->dsc$w_length && wf_state_index(n) == i;
    }
    v = tv("Bold");
    name = tv("bold");
    ok = ok && wf_state_index(&v) == 0 && wf_state_index(&name) == -1;
    v = tv("StateWordCount");
    name = tv("Paste");
    CHECK(ok && wf_state_index(&v) >= 0 && wf_state_index(&name) == -1,
          "the table of command states: every index has a name that leads back to it, and other names lead nowhere");
    /* commands with a value: checked, and written as LibreOffice wants them */
    v = tv("Liberation Serif");
    ok = wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && wf_arg_command(WF_KIND_TEXT, WF_ARG_FONT, &v, &cmd, &args) && cmd.dsc$w_length == 18 &&
         !memcmp(cmd.dsc$a_pointer, ".uno:CharFontName", 18) && args.dsc$w_length == strlen(args.dsc$a_pointer) + 1 &&
         !strcmp(args.dsc$a_pointer, "{\"CharFontName.FamilyName\":{\"type\":\"string\",\"value\":\"Liberation Serif\"}}");
    CHECK(ok, "a font becomes .uno:CharFontName and its name as an argument, both ending in a NUL");
    v = tv("A \"quoted\\name\" \xC3\xA4");
    ok = wf_arg_command(WF_KIND_TEXT, WF_ARG_STYLE, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:StyleApply") &&
         !strcmp(args.dsc$a_pointer, "{\"Style\":{\"type\":\"string\",\"value\":\"A \\\"quoted\\\\name\\\" \xC3\xA4\"},"
                                     "\"FamilyName\":{\"type\":\"string\",\"value\":\"ParagraphStyles\"}}");
    CHECK(ok, "a name with quotation marks and a backslash stays inside its string in the arguments");
    v = tv("10.5");
    ok = wf_arg_command(WF_KIND_TEXT, WF_ARG_SIZE, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:FontHeight") &&
         !strcmp(args.dsc$a_pointer, "{\"FontHeight.Height\":{\"type\":\"float\",\"value\":\"10.5\"}}");
    v = tv("16711680");
    ok = ok && wf_arg_command(WF_KIND_TEXT, WF_ARG_COLOR, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Color") &&
         !strcmp(args.dsc$a_pointer, "{\"Color.Color\":{\"type\":\"long\",\"value\":16711680}}");
    v = tv("-1");
    ok = ok && wf_arg_command(WF_KIND_TEXT, WF_ARG_HIGHLIGHT, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:CharBackColor") &&
         !strcmp(args.dsc$a_pointer, "{\"CharBackColor.Color\":{\"type\":\"long\",\"value\":-1}}");
    CHECK(ok, "a size, a colour and \"no highlight\" become their commands with a number as the argument");
    {
        static const struct { unsigned what; const char *v; } bad[] = {
            { WF_ARG_FONT, "" }, { WF_ARG_FONT, "a\x01" "b" }, { WF_ARG_FONT, "a\x7f" }, { WF_ARG_FONT, "\xC3" }, { WF_ARG_FONT, "a\nb" },
            { WF_ARG_SIZE, "" }, { WF_ARG_SIZE, "0" }, { WF_ARG_SIZE, "012" }, { WF_ARG_SIZE, "1000" }, { WF_ARG_SIZE, "12." },
            { WF_ARG_SIZE, "12.55" }, { WF_ARG_SIZE, ".5" }, { WF_ARG_SIZE, "1e2" }, { WF_ARG_SIZE, "-1" }, { WF_ARG_SIZE, "12,5" },
            { WF_ARG_COLOR, "" }, { WF_ARG_COLOR, "16777216" }, { WF_ARG_COLOR, "-2" }, { WF_ARG_COLOR, "-01" }, { WF_ARG_COLOR, "007" },
            { WF_ARG_COLOR, "0x10" }, { WF_ARG_COLOR, "255}" }, { WF_ARG_COLOR, "123456789" }, { WF_ARG_HIGHLIGHT, "red" },
            { WF_ARG_STYLE, "" }, { WF_ARG_STYLE, "a\tb" }, { 0, "x" }, { 6, "x" }, { 255, "x" } };
        char long101[102];
        ok = 1;
        for (i = 0; i < (int) (sizeof bad / sizeof bad[0]); i++) {
            v = tv(bad[i].v);
            ok = ok && !wf_arg_ok(WF_KIND_TEXT, bad[i].what, &v) && !wf_arg_command(WF_KIND_TEXT, bad[i].what, &v, &cmd, &args);
        }
        mem_fill(long101, 'x', 101);
        long101[101] = 0;
        v = tv(long101);
        ok = ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_STYLE, &v);
        long101[100] = 0;
        v = tv(long101);
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_FONT, &v) && wf_arg_ok(WF_KIND_TEXT, WF_ARG_STYLE, &v);
        v = tv("999.9");
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_SIZE, &v);
        v = tv("0");
        ok = ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_COLOR, &v);
        v = tv("16777215");
        CHECK(ok && wf_arg_ok(WF_KIND_TEXT, WF_ARG_HIGHLIGHT, &v),
              "a value that is none for its command is none: control characters, broken UTF-8, numbers out of range or not numbers");
    }
    /* a spreadsheet's values: the cells' colour, a cell's content, where to go */
    v = tv("65280");
    ok = wf_arg_command(WF_KIND_SHEET, WF_ARG_FILL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:BackgroundColor") &&
         !strcmp(args.dsc$a_pointer, "{\"BackgroundColor.Color\":{\"type\":\"long\",\"value\":65280}}");
    v = tv("=SUM(A1:A3)*\"x\\y\" \xC3\xA4");
    ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_CELL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:EnterString") &&
         !strcmp(args.dsc$a_pointer, "{\"StringName\":{\"type\":\"string\",\"value\":\"=SUM(A1:A3)*\\\"x\\\\y\\\" \xC3\xA4\"}}");
    v = tv("b7:XFD1048576");
    ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_GOTO, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:GoToCell") &&
         !strcmp(args.dsc$a_pointer, "{\"ToPoint\":{\"type\":\"string\",\"value\":\"b7:XFD1048576\"}}");
    v = tv("Calibri");
    ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_FONT, &v);
    v = tv("12");
    ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_SIZE, &v) && wf_arg_ok(WF_KIND_SHEET, WF_ARG_COLOR, &v) &&
         !wf_arg_ok(WF_KIND_SHEET, WF_ARG_HIGHLIGHT, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_FILL, &v) &&
         wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SIZE, &v) && wf_arg_ok(WF_KIND_SLIDES, WF_ARG_HIGHLIGHT, &v) &&
         !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_FILL, &v) && !wf_arg_ok(WF_KIND_DRAWING, WF_ARG_SIZE, &v);
    v = tv("Heading");
    ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_STYLE, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_CELL, &v) &&
         wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
    v = tv("A1");
    CHECK(ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_GOTO, &v) && wf_arg_ok(WF_KIND_SHEET, WF_ARG_GOTO, &v),
          "a spreadsheet's fill, cell content and place to go become their commands; each value only in its kind of document");
    {
        static const char *const bad_goto[] = { "", "A", "1", "A0", "A01", "AAAA1", "A12345678", "A1:", ":A1", "A1:B",
            "A1:B2:C3", "$A$1", "Sheet1.A1", "A1 ", " A1", "A-1", "R1C1", "A1;B2", "\xC3\x84" "1" };
        char longer[WF_CELL_MAX + 2];
        ok = 1;
        for (i = 0; i < (int) (sizeof bad_goto / sizeof bad_goto[0]); i++) {
            v = tv(bad_goto[i]);
            ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_GOTO, &v);
        }
        v = tv("");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        v = tv("a\nb");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        v = tv("a\tb");
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        mem_fill(longer, 'x', WF_CELL_MAX + 1);
        longer[WF_CELL_MAX + 1] = 0;
        v = tv(longer);
        ok = ok && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v);
        longer[WF_CELL_MAX] = 0;
        v = tv(longer);
        ok = ok && wf_arg_ok(WF_KIND_SHEET, WF_ARG_CELL, &v) && wf_arg_command(WF_KIND_SHEET, WF_ARG_CELL, &v, &cmd, &args) &&
             args.dsc$w_length == WF_CELL_MAX + 44u;   /* 40 before the value, 3 and a NUL after it */
        CHECK(ok, "where to go is an address and nothing else; a cell's content is one line, of at most 8 KB, all of which arrives");
    }
    /* a workbook's sheets: named by place and name, renamed as Excel allows */
    {
        unsigned place = 99;
        struct dsc$descriptor name;
        static const char *const bad_ref[] = { "", ":x", "x", "1", "1:", "01:x", "256:x", "1000:x", "-1:x", "a:x",
                                               "1:a\tb", "1:\x01", "1:\xC3" };
        static const char *const bad_name[] = { "", "a:b", "a[b", "a]b", "a*b", "a?b", "a/b", "a\\b", "'ab", "ab'",
            "a\tb", "\xC3", "0123456789012345678901234567890123" };
        v = tv("12:Plan 2027: second");
        ok = wf_sheet_ref(&v, &place, &name) && place == 12 && name.dsc$w_length == 17 && !memcmp(name.dsc$a_pointer, "Plan 2027: second", 17);
        v = tv("0:\xC3\x9C" "bersicht");
        ok = ok && wf_sheet_ref(&v, &place, &name) && place == 0;
        v = tv("255:x");
        ok = ok && wf_sheet_ref(&v, &place, &name) && place == 255;
        for (i = 0; i < (int) (sizeof bad_ref / sizeof bad_ref[0]); i++) {
            v = tv(bad_ref[i]);
            ok = ok && !wf_sheet_ref(&v, &place, &name) && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_SHEET, &v);
        }
        CHECK(ok, "a sheet is named by its place, a number below 256 without leading zeros, a colon, and its name");
        v = tv("Plan 2027 (\xC3\xBC)");
        ok = wf_sheet_name_ok(&v);
        v = tv("0123456789012345678901234567890");
        ok = ok && wf_sheet_name_ok(&v);
        v = tv("\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4"
               "\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4"
               "\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4");
        ok = ok && wf_sheet_name_ok(&v);
        v = tv("it's");
        ok = ok && wf_sheet_name_ok(&v);
        for (i = 0; i < (int) (sizeof bad_name / sizeof bad_name[0]); i++) {
            v = tv(bad_name[i]);
            ok = ok && !wf_sheet_name_ok(&v) && !wf_arg_ok(WF_KIND_SHEET, WF_ARG_SHEET_NAME, &v);
        }
        CHECK(ok, "a sheet's new name is what Excel takes: 1 to 31 characters, none of []:*?/\\, no apostrophe at an end");
        v = tv("2:Third");
        ok = wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:JumpToTable") &&
             !strcmp(args.dsc$a_pointer, "{\"Nr\":{\"type\":\"unsigned short\",\"value\":3}}");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_NEW, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Insert") &&
             !strcmp(args.dsc$a_pointer, "{\"Name\":{\"type\":\"string\",\"value\":\"\"},\"Index\":{\"type\":\"long\",\"value\":4}}");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_DEL, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Remove") &&
             !strcmp(args.dsc$a_pointer, "{\"Index\":{\"type\":\"long\",\"value\":3}}");
        v = tv("Plan \"2027\"");
        ok = ok && wf_arg_command(WF_KIND_SHEET, WF_ARG_SHEET_NAME, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:RenameTable") &&
             !strcmp(args.dsc$a_pointer, "{\"Name\":{\"type\":\"string\",\"value\":\"Plan \\\"2027\\\"\"}}");
        v = tv("2:Third");
        CHECK(ok && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_SHEET, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_SHEET_DEL, &v),
              "a sheet is gone to, added after, deleted by LibreOffice's number for its place - from 1 - and renamed; "
              "only in a spreadsheet");
        /* a presentation's slide (from 0.53.0): named as a sheet is, and
         * gone to by the worker's setPart - there is no command for it */
        v = tv("2:Slide 3");
        ok = wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SLIDE, &v) && !wf_arg_command(WF_KIND_SLIDES, WF_ARG_SLIDE, &v, &cmd, &args) &&
             !wf_arg_ok(WF_KIND_SHEET, WF_ARG_SLIDE, &v) && !wf_arg_ok(WF_KIND_TEXT, WF_ARG_SLIDE, &v) &&
             !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SHEET, &v) && !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_STYLE, &v);
        v = tv("256:Slide 257");
        ok = ok && !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SLIDE, &v);
        v = tv("Slide 3");
        CHECK(ok && !wf_arg_ok(WF_KIND_SLIDES, WF_ARG_SLIDE, &v),
              "a slide is gone to by its place and its name, only in a presentation, and by no command of LibreOffice's");
        /* a presentation's ribbon (from 0.54.0): the values, the commands
         * built of them, and what is refused */
        {
            static const char *const good[][2] = {
                { "14", "textbox" }, { "14", "rectangle" }, { "14", "arrow" }, { "15", "1x1" }, { "15", "20x50" },
                { "16", "20" }, { "16", "34" }, { "17", "wide" }, { "17", "standard" }, { "18", "0" },
                { "18", "16777215" }, { "19", "pic1.png" }, { "19", "pic123456789.jpg" }, { "20", "0:3:Slide 4" },
                { "21", "1" }, { "21", "0" }, { "22", "0:0" }, { "22", "2:4" }, { "22", "10:0" }, { "22", "8:0" },
                { "23", "75" }, { "23", "6000" }, { "24", "click" }, { "24", "0" }, { "24", "250" }, { "25", "1" },
                { "26", "0:1" }, { "26", "1:8" }, { "26", "2:21" }, { "27", "2" }, { "28", "150" }, { "29", "0" },
                { "30", "63" }, { "31", "remove" }, { "31", "up" }, { "31", "down" }, { "32", "1" } };
            static const char *const bad[][2] = {
                { "14", "Rectangle" }, { "14", ".uno:BasicShapes.rectangle" }, { "14", "" }, { "15", "0x3" },
                { "15", "21x2" }, { "15", "3x51" }, { "15", "03x2" }, { "15", "3x" }, { "16", "2" }, { "16", "020" },
                { "17", "4:3" }, { "18", "-1" }, { "18", "16777216" }, { "19", "pic00.png" }, { "19", "pic1.svg" },
                { "19", "../pic1.png" }, { "19", "pic01.png" }, { "20", "256:0:x" }, { "20", "1:0" }, { "21", "2" },
                { "22", "16:0" }, { "22", "1:4" }, { "22", "0:1" }, { "22", "2" }, { "23", "0" }, { "23", "6001" },
                { "24", "Click" }, { "24", "-1" }, { "25", "0" }, { "26", "0:0" }, { "26", "0:21" }, { "26", "3:1" },
                { "26", "1:10" }, { "27", "3" }, { "28", "0" }, { "29", "6001" }, { "30", "64" }, { "30", "01" },
                { "31", "delete" }, { "32", "0" }, { "33", "1" } };
            size_t i;
            ok = 1;
            for (i = 0; i < sizeof good / sizeof good[0]; i++) {
                v = tv(good[i][1]);
                if (!wf_arg_ok(WF_KIND_SLIDES, (uint64_t) atoi(good[i][0]), &v) ||
                    wf_arg_ok(WF_KIND_TEXT, (uint64_t) atoi(good[i][0]), &v)) {
                    printf("       taken wrongly: %s %s\n", good[i][0], good[i][1]);
                    ok = 0;
                }
            }
            for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
                v = tv(bad[i][1]);
                if (wf_arg_ok(WF_KIND_SLIDES, (uint64_t) atoi(bad[i][0]), &v)) {
                    printf("       not refused: %s %s\n", bad[i][0], bad[i][1]);
                    ok = 0;
                }
            }
            CHECK(ok, "a presentation's ribbon: what to insert, a table, a layout, the size, the background, a picture, "
                      "a slide moved, the notes, transitions and animations - each value taken, and its neighbours "
                      "refused; none in a text");
            v = tv("textbox");
            ok = wf_arg_command(WF_KIND_SLIDES, WF_ARG_INSERT, &v, &cmd, &args) && !strcmp(cmd.dsc$a_pointer, ".uno:Text") &&
                 !strcmp(args.dsc$a_pointer, "{\"KeyModifier\":{\"type\":\"unsigned short\",\"value\":8192}}");
            v = tv("star5");
            ok = ok && wf_arg_command(WF_KIND_SLIDES, WF_ARG_INSERT, &v, &cmd, &args) &&
                 !strcmp(cmd.dsc$a_pointer, ".uno:StarShapes.star5") && args.dsc$a_pointer[0] == 0;
            v = tv("4x3");
            ok = ok && wf_arg_command(WF_KIND_SLIDES, WF_ARG_TABLE, &v, &cmd, &args) &&
                 !strcmp(cmd.dsc$a_pointer, ".uno:InsertTable") &&
                 !strcmp(args.dsc$a_pointer, "{\"Columns\":{\"type\":\"long\",\"value\":4},\"Rows\":{\"type\":\"long\",\"value\":3}}");
            v = tv("19");
            ok = ok && wf_arg_command(WF_KIND_SLIDES, WF_ARG_LAYOUT, &v, &cmd, &args) &&
                 !strcmp(args.dsc$a_pointer, "{\"WhatLayout\":{\"type\":\"long\",\"value\":19}}");
            v = tv("standard");
            ok = ok && wf_arg_command(WF_KIND_SLIDES, WF_ARG_SLIDE_SIZE, &v, &cmd, &args) &&
                 strstr(args.dsc$a_pointer, "\"value\":25400}") != NULL;
            v = tv("255");
            ok = ok && wf_arg_command(WF_KIND_SLIDES, WF_ARG_BACKGROUND, &v, &cmd, &args) &&
                 !strcmp(cmd.dsc$a_pointer, ".uno:FillPageColor") &&
                 !strcmp(args.dsc$a_pointer, "{\"FillColor\":{\"type\":\"long\",\"value\":255}}");
            v = tv("2:4");
            ok = ok && !wf_arg_command(WF_KIND_SLIDES, WF_ARG_TRANSITION, &v, &cmd, &args) && cmd.dsc$w_length == 0;
            v = tv("pic1.png");
            ok = ok && !wf_arg_command(WF_KIND_SLIDES, WF_ARG_PICTURE, &v, &cmd, &args);
            CHECK(ok && wf_arg_worker(WF_ARG_SLIDE_MOVE) && wf_arg_worker(WF_ARG_ANIM_DO) && !wf_arg_worker(WF_ARG_TABLE),
                  "... the commands built of them; the worker's own (moves, notes, sidebar, pictures) have none");
            v = tv(".uno:HideSlide");
            ok = wf_uno_allowed(WF_KIND_SLIDES, &v) && !wf_uno_allowed(WF_KIND_TEXT, &v);
            v = tv(".uno:ShowSlide");
            CHECK(ok && wf_uno_allowed(WF_KIND_SLIDES, &v), "a slide is hidden and shown again - in a presentation only");
            ok = wf_transition_variants(2) == 5 && wf_transition_variants(16) == 0 && wf_effect_rows(1) == 37 &&
                 wf_effect_rows(3) == 0 && wf_insert_name(0) && wf_insert_name(15) && !wf_insert_name(16);
            CHECK(ok, "the gallery's tables: variants, rows, the names to insert");
        }
    }
    /* text pasted into cells: a table of the worker's own making */
    {
        buf t;
        static const char want[] = "<html><head><meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\"></head>"
                                   "<body><table><tr><td>a&amp;b</td><td>&lt;img src=x&gt;</td></tr><tr><td>&quot;12.5&quot;"
                                   "</td><td></td><td>\xC3\xA4</td></tr></table></body></html>";
        buf_init(&t, zone, 0);
        v = tv("a&b\t<img src=x>\n\"12.5\"\t\t\xC3\xA4\n");
        ok = wf_paste_is_table(&v) && wf_paste_table(&t, &v) && D64N(t.d) == sizeof want - 1 && !memcmp(D64P(t.d), want, D64N(t.d));
        buf_free(&t);
        v = tv("one cell");
        ok = ok && !wf_paste_is_table(&v);
        v = tv("x\n");
        ok = ok && wf_paste_is_table(&v);
        buf_init(&t, zone, 0);
        CHECK(ok && wf_paste_table(&t, &v) && strstr((const char *) D64P(t.d), "<tr><td>x</td></tr></table>") != NULL &&
              strstr((const char *) D64P(t.d), "<tr><td></td></tr>") == NULL,
              "text of several cells becomes rows and cells of an HTML table, every character that means something escaped, "
              "and the line feed at its end begins no row");
        buf_free(&t);
    }
    /* pasted text */
    v = tv("line one\n\ttabbed \xC3\xA4 \xF0\x9F\x98\x80");
    ok = wf_paste_ok(&v);
    v = tv("");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\rb");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\x1b[31m");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\x7f");
    ok = ok && !wf_paste_ok(&v);
    v = tv("a\xFF");
    ok = ok && !wf_paste_ok(&v);
    dsc_view(&v, "a\0b", 3);
    CHECK(ok && !wf_paste_ok(&v), "pasted text is lines and tabs of well-formed UTF-8, with no other control character");
    /* text from the worker as the inside of a JSON string */
    v = tv("Say \"hi\" \\ there\x01\n\xC3\xA4\xE2\x80\xA8" "end\xFF");
    tset(&o, "[");
    CHECK($VMS_STATUS_SUCCESS(json_text_append(&o, &v, 100)) && tis(&o, "[Say \\\"hi\\\" \\\\ there??\xC3\xA4???end?"),
          "text for a JSON string: marks and backslashes escaped, control characters and broken UTF-8 replaced");
    v = tv("0123456789");
    tset(&o, "");
    CHECK($VMS_STATUS_SUCCESS(json_text_append(&o, &v, 4)) && tis(&o, "0123..."), "... and cut where it is longer than allowed");

    /* tiles: the packed pixels come out as they went in */
    {
        enum { W = 96, H = 70, N = W * H };
        static unsigned char px[N * 4], back[N * 4], white[512 * 32 * 4];
        static const unsigned char rgba[][4] = { {255, 255, 255, 255}, {0, 0, 0, 255}, {128, 128, 128, 255}, {200, 10, 10, 255},
                                                 {0, 0, 0, 0}, {128, 128, 128, 197}, {255, 255, 255, 254}, {255, 255, 254, 255} };
        unsigned seed = 12345;
        buf b, same;
        size_t at, got, n;
        uint64_t has[TILE_BANDS_MAX];
        int sent;
        /* every kind of piece: long and short rows of white, greys alone
         * and in rows, coloured and transparent pixels, rows that end at
         * 64 and at the end of the data */
        for (at = 0; at < N; ) {
            const unsigned char *c;
            seed = seed * 1103515245u + 12345u;
            c = rgba[(seed >> 16) % 8];
            n = (seed >> 20) % 5 == 0 ? 1 + (seed >> 8) % 200 : 1 + (seed >> 8) % 7;
            if ((seed >> 28) == 3) c = NULL;                      /* a grey of any value */
            for (; n && at < N; n--, at++) {
                if (c) memcpy(px + 4 * at, c, 4);
                else { seed = seed * 1103515245u + 12345u; mem_fill(px + 4 * at, (int) (seed >> 24), 3); px[4 * at + 3] = 255; }
            }
        }
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, T64(px, (size_t) (N) * 4));
        got = ok ? t_unpack(D64P(b.d), D64N(b.d), back, N) : 0;
        CHECK(ok && got == N && !memcmp(px, back, sizeof px) && D64N(b.d) < sizeof px,
              "packed pixels of every kind - white, greys, colours, transparent - unpack to what they were");
        buf_free(&b);
        mem_fill(white, 0xFF, sizeof white);
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, T64(white, (size_t) (512 * 32) * 4));
        CHECK(ok && D64N(b.d) == 256 && t_unpack(D64P(b.d), D64N(b.d), back, 0) == (size_t) -1,
              "a band of paper is 256 bytes for 65536; what does not fit its place is not unpacked");
        buf_free(&b);
        buf_init(&b, zone, 0);
        ok = tile_pack(&b, T64(px, (size_t) (1) * 4)) && D64N(b.d) >= 2 && tile_pack(&b, T64(px, (size_t) (0) * 4));
        CHECK(ok, "one pixel and none are packed");
        buf_free(&b);
        /* the answer for a tile: its bands, and of those only the ones asked for */
        buf_init(&b, zone, 0);
        sent = tile_bands(&b, T64(px, (size_t) (W) * (H) * 4), W, H, NULL);
        ok = sent == 3 && D64N(b.d) > 1 && D64P(b.d)[0] == 3;
        for (at = 1, i = 0; ok && i < 3; i++) {
            size_t rows = i < 2 ? 32 : H - 64, len;
            uint64_t h = 0;
            int k;
            for (k = 0; k < 8; k++) h = h << 8 | D64P(b.d)[at + k];
            has[i] = h;
            ok = h == tile_hash(T64(px + (size_t) i * 32 * W * 4, rows * W * 4)) && D64P(b.d)[at + 8] == 1;
            len = (size_t) D64P(b.d)[at + 9] << 24 | (size_t) D64P(b.d)[at + 10] << 16 | (size_t) D64P(b.d)[at + 11] << 8 | D64P(b.d)[at + 12];
            at += 13;
            ok = ok && at + len <= D64N(b.d) && t_unpack(D64P(b.d) + at, len, back, rows * W) == rows * W &&
                 !memcmp(back, px + (size_t) i * 32 * W * 4, rows * W * 4);
            at += len;
        }
        CHECK(ok && at == D64N(b.d), "a tile of 70 rows is answered in three bands - 32, 32 and 6 rows - each with its number and its pixels");
        buf_init(&same, zone, 0);
        CHECK(tile_bands(&same, T64(px, (size_t) (W) * (H) * 4), W, H, TA(has, 3)) == 0 && D64N(same.d) == 1 + 3 * 9,
              "asked for again with the three numbers, no band has pixels in the answer");
        buf_free(&same);
        px[4 * (40 * W + 5)] ^= 1;                                /* one pixel in the second band */
        buf_init(&same, zone, 0);
        sent = tile_bands(&same, T64(px, (size_t) (W) * (H) * 4), W, H, TA(has, 3));
        CHECK(sent == 1 && D64P(same.d)[1 + 8] == 0 && D64P(same.d)[1 + 9 + 8] == 1 && D64P(same.d)[D64N(same.d) - 1 - 8] != 1 && D64P(same.d)[D64N(same.d) - 1] == 0,
              "one pixel changed: the band it is in, and no other, is sent");
        buf_free(&same);
        buf_init(&same, zone, 0);
        CHECK(tile_bands(&same, T64(px, (size_t) (W) * (H) * 4), W, H, TA(has, 2)) == 2 && tile_bands(&same, T64(px, (size_t) (0) * (H) * 4), 0, H, NULL) == -1 &&
              tile_bands(&same, T64(px, (size_t) (W) * (1025) * 4), W, 1025, NULL) == -1 && tile_hash(T64(px, 0)) != 0 && tile_hash(T64(px, 8)) != tile_hash(T64(px, 9)),
              "fewer numbers than bands: the rest is sent; a tile without pixels or with too many rows is none");
        buf_free(&same);
        buf_free(&b);
    }
    str$free1_dx(&cmd);
    str$free1_dx(&args);
    str$free1_dx(&o);
    lib$delete_vm_zone(&zone);
}

static void t_wframe(void)
{
    buf b;
    unsigned int zone;
    wfrd r;
    struct dsc$descriptor s, got;
    const unsigned char *bytes;
    struct dsc$descriptor zn = tv("WF");
    printf("== wframe (editing RPC codec)\n");
    zone = app_new_zone(&zn);

    /* round trip: u8, i32 (negative), u32, string, raw bytes */
    buf_init(&b, zone, 4096);
    s = tv("Hello");
    wf_u8(&b, WF_TILEDATA);
    wf_i32(&b, -12345);
    wf_u32(&b, 0xDEADBEEFu);
    wf_str(&b, &s);
    wf_bytes(&b, T64("\x01\x02\x03\x04", 4));
    CHECK(!b.failed, "wframe writer: fields appended");

    /* read the type byte, then the payload with a cursor */
    wf_read_init(&r, &b.d);
    CHECK(wf_get_u8(&r) == WF_TILEDATA, "wf type byte");
    CHECK(wf_get_i32(&r) == -12345, "wf i32 negative round-trips (two's complement)");
    CHECK(wf_get_u32(&r) == 0xDEADBEEFu, "wf u32 round-trips big-endian");
    CHECK(wf_get_str(&r, &got) && tis(&got, "Hello"), "wf string round-trips");
    bytes = twf_bytes(&r, 4);
    CHECK(bytes && bytes[0] == 1 && bytes[3] == 4, "wf raw bytes round-trip");
    CHECK(wf_done(&r), "wf cursor fully consumed, no bad read");

    /* a short read sets bad and every later read yields zero, not a crash */
    wf_read_init(&r, T64(D64P(b.d), 3));
    (void) wf_get_u32(&r);         /* only 3 bytes: over-read */
    CHECK(!wf_ok(&r), "wf short read is detected (bad set)");
    CHECK(wf_get_u32(&r) == 0 && !twf_bytes(&r, 1), "wf reads after bad return zero/NULL");
    {
        /* a frame without payload: reading no bytes from it succeeds - there
         * is nothing wrong with the frame - and any byte is one too many.
         * (The reader handed out addresses once, and "no bytes of an empty
         * payload" had none: it would have read as a failure.) */
        static const $DESCRIPTOR64(k_no_payload, "");
        struct dsc64$descriptor none, got;
        wfrd e;
        dsc64_init(&none);
        wf_read_init(&e, &none);
        CHECK(wf_get_bytes(&e, 0, &got) && got.dsc64$q_length == 0 && wf_ok(&e) && wf_done(&e),
              "wf: no bytes out of an empty payload is a good read, and the frame is done");
        wf_read_init(&e, &k_no_payload);
        CHECK(wf_done(&e) && !wf_get_bytes(&e, 1, &got) && got.dsc64$q_length == 0 && !wf_ok(&e),
              "wf: one byte out of an empty payload is refused, and the view stays empty");
    }

    /* a string whose length claims more than remains: refused, not read */
    buf_free(&b);
    buf_init(&b, zone, 64);
    wf_u32(&b, 1000);              /* claims a 1000-byte string */
    wf_bytes(&b, T64("abc", 3));
    wf_read_init(&r, &b.d);
    CHECK(!wf_get_str(&r, &got) && got.dsc$w_length == 0, "wf string longer than the frame is refused");
    buf_free(&b);
    {
        /* a string that is all in the frame but longer than a descriptor
         * can say: refused as a failed read, not returned as an empty one */
        static unsigned char big[4 + 65536 + 4];
        big[1] = 1;                    /* length 0x00010000, big-endian */
        wf_read_init(&r, T64(big, sizeof big));
        CHECK(!wf_get_str(&r, &got) && got.dsc$w_length == 0 && !wf_ok(&r),
              "wf string of 65,536 bytes is refused: a descriptor cannot hold it");
        big[0] = 0; big[1] = 0; big[2] = 0xFF; big[3] = 0xFF;      /* 65,535: the longest that fits */
        wf_read_init(&r, T64(big, sizeof big));
        CHECK(wf_get_str(&r, &got) && got.dsc$w_length == 65535 && wf_ok(&r), "wf string of 65,535 bytes is read");
    }
    {
        /* the page rectangles of a text, as LibreOffice gives them
         * (wf_page_next): the reading view's "Page 2 of 7" */
        static const char lo[] = "284, 284, 12240, 15840; 284, 16408, 12240, 15840";
        static const char odd[] = "1, 2, 3, 4;5,6,0,8; -7, 99999999999999, 9, 10 ; 11, 12, 13";
        static const char junk[] = "1, 2, 3, 4; x, 2, 3, 4; 5, 6, 7, 8";
        wf_rect rc;
        size_t at = 0;
        int ok = wf_page_next(T64(lo, sizeof lo - 1), &at, &rc) && rc.x == 284 && rc.y == 284 && rc.w == 12240 &&
                 rc.h == 15840 && wf_page_next(T64(lo, sizeof lo - 1), &at, &rc) && rc.y == 16408 &&
                 !wf_page_next(T64(lo, sizeof lo - 1), &at, &rc) && !wf_page_next(T64(lo, sizeof lo - 1), &at, &rc);
        CHECK(ok, "wf_page_next: LibreOffice's page rectangles, one after the other, then none");
        at = 0;
        ok = wf_page_next(T64(odd, sizeof odd - 1), &at, &rc) && rc.x == 1 && rc.h == 4 &&
             wf_page_next(T64(odd, sizeof odd - 1), &at, &rc) && rc.x == 0 && rc.y == WF_COORD_MAX && rc.w == 9 &&
             rc.h == 10 && !wf_page_next(T64(odd, sizeof odd - 1), &at, &rc);
        CHECK(ok, "wf_page_next: an empty rectangle is skipped, a minus sign is 0, a number beyond WF_COORD_MAX is "
                  "WF_COORD_MAX, three numbers are no rectangle");
        at = 0;
        ok = wf_page_next(T64(junk, sizeof junk - 1), &at, &rc) && !wf_page_next(T64(junk, sizeof junk - 1), &at, &rc) &&
             at == sizeof junk - 1 && !wf_page_next(T64(junk, sizeof junk - 1), &at, &rc) && !wf_page_next(T64(NULL, 0), &at, &rc);
        at = 0;
        CHECK(ok && !wf_page_next(T64("", 0), &at, &rc), "wf_page_next: anything else ends the list, for good");
    }
    lib$delete_vm_zone(&zone);
}

/* ---- web fonts (src/common/webfont.c) ---------------------------------------
 * A font file made here, table by table, so that the test says what is in
 * it - and in which order: fontTools (test/webfont_check.py) writes a
 * directory sorted, and the writer has to cope with one that is not. */
static void tf_be(uint8_t *p, uint32_t v, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; i++) p[i] = (uint8_t) (v >> (8u * (n - 1u - i)));
}

/* the font: n tables with the tags and lengths given, in that order; every
 * table's bytes are its number, then what the tests read is written in.
 * fs_type and select go into OS/2, family is the name table's name 1. */
static size_t tf_font(uint8_t *out, const char *const *tags, const unsigned *lens, unsigned n, unsigned fs_type,
                      unsigned select, const char *family)
{
    size_t at = 12u + 16u * n, flen = strlen(family);
    unsigned i, k;
    tf_be(out, 0x00010000u, 4);
    tf_be(out + 4, n, 2);
    mem_fill(out + 6, 0, 6);
    for (i = 0; i < n; i++) {
        uint8_t *rec = out + 12u + 16u * i, *tab = out + at;
        memcpy(rec, tags[i], 4);
        tf_be(rec + 4, 0, 4);
        tf_be(rec + 8, (uint32_t) at, 4);
        tf_be(rec + 12, lens[i], 4);
        mem_fill(tab, (int) (0x40u + i), lens[i]);
        if (!memcmp(tags[i], "head", 4)) {
            tf_be(tab + 16, 0x0003u, 2);                    /* flags */
            tf_be(tab + 44, 0, 2);                          /* macStyle */
        } else if (!memcmp(tags[i], "OS/2", 4)) {
            tf_be(tab + 4, 400, 2);
            tf_be(tab + 8, fs_type, 2);
            tf_be(tab + 62, select, 2);
        } else if (!memcmp(tags[i], "cmap", 4)) {
            tf_be(tab, 0, 2);
            tf_be(tab + 2, 1, 2);
            tf_be(tab + 4, 3, 2);                           /* Windows, Unicode */
            tf_be(tab + 6, 1, 2);
            tf_be(tab + 8, 12, 4);
        } else if (!memcmp(tags[i], "name", 4)) {
            tf_be(tab, 0, 2);
            tf_be(tab + 2, 1, 2);
            tf_be(tab + 4, 18, 2);
            tf_be(tab + 6, 3, 2);                           /* Windows, Unicode, English (US) */
            tf_be(tab + 8, 1, 2);
            tf_be(tab + 10, 0x0409, 2);
            tf_be(tab + 12, 1, 2);                          /* name 1 */
            tf_be(tab + 14, (uint32_t) (2u * flen), 2);
            tf_be(tab + 16, 0, 2);
            for (k = 0; k < flen; k++) tf_be(tab + 18 + 2u * k, (uint8_t) family[k], 2);
        } else if (!memcmp(tags[i], "fvar", 4)) {
            /* a variable font's axes, two records of 20 bytes from byte 16
             * on: weights 300 to 700, widths 75.5 to 100 per cent - each
             * value 16 bits before the point and 16 after it */
            tf_be(tab, 0x00010000u, 4);
            tf_be(tab + 4, 16, 2);
            tf_be(tab + 6, 2, 2);
            tf_be(tab + 8, 2, 2);
            tf_be(tab + 10, 20, 2);
            tf_be(tab + 12, 0, 4);
            memcpy(tab + 16, "wght", 4);
            tf_be(tab + 20, 300u << 16, 4);
            tf_be(tab + 24, 400u << 16, 4);
            tf_be(tab + 28, 700u << 16, 4);
            tf_be(tab + 32, 0, 4);
            memcpy(tab + 36, "wdth", 4);
            tf_be(tab + 40, (75u << 16) | 0x8000u, 4);
            tf_be(tab + 44, 100u << 16, 4);
            tf_be(tab + 48, 100u << 16, 4);
            tf_be(tab + 52, 0, 4);
        }
        at += lens[i];
    }
    return at;
}

/* the next k bits (at most 24) of w from bit *bit on, the lowest first: 1 and
 * the bits in *v, or 0 where w ends before them */
static int tf_bits(const uint8_t *w, size_t len, size_t *bit, unsigned k, unsigned *v)
{
    unsigned i;
    *v = 0;
    for (i = 0; i < k; i++, (*bit)++) {
        if (*bit / 8u >= len) return 0;
        *v |= (unsigned) ((w[*bit / 8u] >> (*bit % 8u)) & 1u) << i;
    }
    return 1;
}

/* A WOFF2 file as webfont_woff2 writes it, read with a reader of this test:
 * the tags of its directory into tags (4 characters each, at most max), and
 * its stream - stored meta-blocks of Brotli - unpacked into data. The number
 * of tables, or -1 if anything is not as the format has it. */
static int tf_woff2(const uint8_t *w, size_t len, char *tags, unsigned max, uint8_t *data, size_t *dlen)
{
    static const char *const known[14] = { "cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post", "cvt ",
                                           "fpgm", "glyf", "loca", "prep", "CFF " };
    size_t at = 48, bit, sum = 0, got = 0, stream, packed;
    unsigned n, i, v, last = 0;
    if (len < 48 || memcmp(w, "wOF2", 4) || (len & 3u)) return -1;
    if ((((size_t) w[8] << 24) | ((size_t) w[9] << 16) | ((size_t) w[10] << 8) | w[11]) != len) return -1;
    packed = ((size_t) w[20] << 24) | ((size_t) w[21] << 16) | ((size_t) w[22] << 8) | w[23];
    n = ((unsigned) w[12] << 8) | w[13];
    if (n > max) return -1;
    for (i = 0; i < n; i++) {
        unsigned flag;
        if (at >= len) return -1;
        flag = w[at++];
        if ((flag & 63u) == 63u) {
            if (at + 4 > len) return -1;
            memcpy(tags + 4u * i, w + at, 4);
            at += 4;
        } else if ((flag & 63u) < 14u) {
            memcpy(tags + 4u * i, known[flag & 63u], 4);
        } else {
            return -1;
        }
        /* not transformed: 3 for glyf and loca, 0 for the others */
        if ((flag >> 6) != ((!memcmp(tags + 4u * i, "glyf", 4) || !memcmp(tags + 4u * i, "loca", 4)) ? 3u : 0u))
            return -1;
        v = 0;
        do {
            if (at >= len) return -1;
            v = (v << 7) | (w[at] & 0x7Fu);
        } while (w[at++] & 0x80u);
        sum += v;
    }
    stream = at;
    if (packed > len - stream) return -1;
    /* the window's bit (0), then meta-blocks: last? - then "empty" (1) and
     * the end; if not, how many half bytes the length takes (2 bits), the
     * length less one, stored? (1), zeros to the next byte, the bytes */
    bit = stream * 8u;
    if (!tf_bits(w, len, &bit, 1, &v) || v) return -1;
    while (!last) {
        unsigned half, mlen;
        if (!tf_bits(w, len, &bit, 1, &last)) return -1;
        if (last) {
            if (!tf_bits(w, len, &bit, 1, &v) || !v) return -1;
        } else {
            if (!tf_bits(w, len, &bit, 2, &half) || half > 2u) return -1;
            half += 4u;
            if (!tf_bits(w, len, &bit, half * 4u, &mlen)) return -1;
            if (half > 4u && !(mlen >> (4u * (half - 1u)))) return -1;     /* a longer form than needed */
            mlen++;
            if (!tf_bits(w, len, &bit, 1, &v) || !v) return -1;
            while (bit % 8u)
                if (!tf_bits(w, len, &bit, 1, &v) || v) return -1;
            if (bit / 8u + mlen > len || got + mlen > *dlen) return -1;
            memcpy(data + got, w + bit / 8u, mlen);
            got += mlen;
            bit += 8u * (size_t) mlen;
        }
    }
    at = (bit + 7u) / 8u;
    if (at - stream != packed || ((at + 3u) & ~(size_t) 3u) != len || got != sum) return -1;
    *dlen = got;
    return (int) n;
}

static void t_webfont(void)
{
    static const char *const tags[] = { "loca", "OS/2", "DSIG", "cmap", "glyf", "head", "maxp", "name" };
    static const unsigned lens[] = { 6, 78, 20, 24, 10, 54, 6, 60 };
    /* a variable font: the same, and the table of its axes last */
    static const char *const var[] = { "loca", "OS/2", "cmap", "glyf", "head", "maxp", "name", "fvar" };
    static const unsigned var_lens[] = { 6, 78, 24, 10, 54, 6, 60, 56 };
    size_t fvar;
    static const char *const cff[] = { "CFF ", "OS/2", "cmap", "head", "maxp", "name" };
    static const unsigned cff_lens[] = { 40, 78, 24, 54, 6, 60 };
    static uint8_t font[4096], data[4096], big[70000];
    char got[4 * 16];
    $DESCRIPTOR_D(family);
    $DESCRIPTOR_D(full);
    $DESCRIPTOR_D(ps);
    size_t len, dlen = sizeof data;
    uint32_t look;
    buf out;
    int n;
    printf("== web fonts: a font file read and written as WOFF2\n");
    CHECK(webfont_family_fits(T32("Arial", 5)) && webfont_family_fits(T32("LM Sans Quot 8", 14)) &&
          webfont_family_fits(T32("A_b-c 1", 7)) && webfont_family_fits(T32("SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS", 31)),
          "a family's name: letters, digits, spaces, hyphens, underscores, up to 31");
    CHECK(!webfont_family_fits(T32("", 0)) && !webfont_family_fits(T32("SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS", 32)) &&
          !webfont_family_fits(T32(" Arial", 6)) && !webfont_family_fits(T32("Arial ", 6)) &&
          !webfont_family_fits(T32("A&B", 3)) && !webfont_family_fits(T32("A.B", 3)) &&
          !webfont_family_fits(T32("A\"B", 3)) && !webfont_family_fits(T32("A;B", 3)) &&
          !webfont_family_fits(T32("A\\B", 3)) && !webfont_family_fits(T32("Sch\xC3\xB6n", 6)) &&
          !webfont_family_fits(T32("A\nB", 3)) && !webfont_family_fits(T32("A\0B", 3)),
          "... and nothing else: empty, 32, a space at an end, a character a stylesheet reads as its own");
    /* the names an installed font may have, from its family's: the three
     * ways a font's words are written (webfont.h) */
    {
        static const char *const fam[] = { "Arial", "Adelboden-Black", "Linotype Univers 320 CnLight", "Segoe UI",
                                           "A - B" };
        static const char *const want[] = {
            "Arial\nArial Regular\n",
            "Adelboden-Black\nAdelboden-Black Regular\nAdelboden Black\nAdelbodenBlack\n",
            "Linotype Univers 320 CnLight\nLinotype Univers 320 CnLight Regular\nLinotype-Univers320CnLight\n"
            "LinotypeUnivers-320CnLight\nLinotypeUnivers320-CnLight\nLinotypeUnivers320CnLight\n",
            "Segoe UI\nSegoe UI Regular\nSegoe-UI\nSegoeUI\n",
            "A - B\nA - B Regular\nA B\nA-B\nAB\n" };
        size_t k;
        int same = 1;
        for (k = 0; k < sizeof fam / sizeof fam[0]; k++) {
            buf_init(&out, 0, 0);
            same = same && webfont_spellings(T32(fam[k], strlen(fam[k])), &out) &&
                   out.d.dsc64$q_length == strlen(want[k]) && dsc64_eq(&out.d, T64(want[k], strlen(want[k])));
            buf_free(&out);
        }
        CHECK(same, "the names an installed font may have, guessed from its family's name: the name, with "
                    "\"Regular\", its words apart by blanks (a full name), together with a hyphen before each "
                    "word in turn and together (a PostScript name) - each once, and none for a name of one word");
    }
    CHECK(webfont_sum(T64("", 0)) == 0xCBF29CE484222325ull && webfont_sum(T64("a", 1)) == 0xAF63DC4C8601EC8Cull &&
          webfont_sum(T64("foobar", 6)) == 0x85944171F73967E8ull && webfont_sum(T64("foobas", 6)) != 0x85944171F73967E8ull,
          "the sum of a copy is FNV-1a in 64 bits (its published test values)");
    len = tf_font(font, tags, lens, 8, 8, 0x40, "Unit Font");
    look = webfont_face(T64(font, len), 0, &family, &full, &ps);
    CHECK(webfont_count(T64(font, len)) == 1 && (look & WEBFONT_IS) && WEBFONT_WEIGHT(look) == 400 &&
          !(look & (WEBFONT_ITALIC | WEBFONT_SYMBOL)) && (look & WEBFONT_EMBED) == WEBFONT_EMBED_EDIT &&
          str$compare_eql(&family, T32("Unit Font", 9)) == 0 && full.dsc$w_length == 0 && ps.dsc$w_length == 0 &&
          !webfont_face(T64(font, len), 1, &family, &full, &ps) && family.dsc$w_length == 0,
          "a font file: one font, its family, weight and style, what its maker allows; there is no second font");
    buf_init(&out, 0, 0);
    n = webfont_woff2(T64(font, len), 0, &out) ? tf_woff2((const uint8_t *) out.d.dsc64$pq_pointer,
                                                         (size_t) out.d.dsc64$q_length, got, 16, data, &dlen) : -2;
    CHECK(n == 7 && !memcmp(got, "OS/2cmapglyflocaheadmaxpname", 28),
          "its WOFF2 file reads back: the tables in the font's order, loca after glyf wherever it stood, the "
          "digital signature left out");
    /* the stream: the tables one after the other, as they are - but bit 11 of the head table's flags */
    {
        size_t at = 0, i, k, head = 0;
        int same = dlen == 78u + 24u + 10u + 6u + 54u + 6u + 60u;
        static const unsigned order[] = { 1, 3, 4, 0, 5, 6, 7 };
        for (i = 0; same && i < 7; i++) {
            size_t off = 12u + 16u * 8u;
            for (k = 0; k < order[i]; k++) off += lens[k];
            if (order[i] == 5) head = at;
            for (k = 0; same && k < lens[order[i]]; k++)
                same = data[at + k] == (order[i] == 5 && k == 16 ? (font[off + k] | 0x08) : font[off + k]);
            at += lens[order[i]];
        }
        CHECK(same && data[head + 16] == 0x08 && data[head + 17] == 0x03,
              "... and every table is the font's, byte for byte, but for the bit by which a copy says that it is one");
    }
    buf_free(&out);
    /* what its maker allows */
    len = tf_font(font, tags, lens, 8, 2, 0x40, "Unit Font");
    CHECK((webfont_face(T64(font, len), 0, &family, &full, &ps) & (WEBFONT_IS | WEBFONT_EMBED)) ==
              (WEBFONT_IS | WEBFONT_EMBED_NO), "a restricted font is a font, and not one to give away");
    len = tf_font(font, tags, lens, 8, 4, 0x21, "Unit Font");
    look = webfont_face(T64(font, len), 0, &family, &full, &ps);
    CHECK((look & WEBFONT_EMBED) == WEBFONT_EMBED_VIEW && (look & WEBFONT_ITALIC) && WEBFONT_WEIGHT(look) == 400,
          "preview and print is for showing; italic by the OS/2 table's bit");
    /* a font of many weights and widths says from where to where */
    len = tf_font(font, var, var_lens, 8, 0, 0x40, "Unit Variable");
    fvar = len - 56u;
    CHECK(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT) == (WEBFONT_AXIS_IS | (300u << 12) | 700u) &&
          WEBFONT_AXIS_LOW(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT)) == 300u &&
          WEBFONT_AXIS_HIGH(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT)) == 700u &&
          webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WIDTH) == (WEBFONT_AXIS_IS | (75u << 12) | 100u) &&
          webfont_axis(T64(font, len), 0, 0x6F70737Au) == 0 && webfont_axis(T64(font, len), 1, WEBFONT_AXIS_WEIGHT) == 0,
          "a variable font's axes: its weights and its widths from the least to the greatest, in whole numbers "
          "that leave nothing out (75.5 per cent is from 75); no range for an axis it has not, nor for no font");
    tf_be(font + fvar + 28, (700u << 16) | 1u, 4);
    CHECK(WEBFONT_AXIS_HIGH(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT)) == 701u,
          "... the greatest value rounded up");
    tf_be(font + fvar + 28, 300u << 16, 4);
    tf_be(font + fvar + 40, 0xFFFF0000u, 4);
    CHECK(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT) == 0 && webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WIDTH) == 0,
          "an axis of one value is no range, and neither is one that begins below zero");
    tf_be(font + fvar + 20, 0, 4);
    tf_be(font + fvar + 28, 1001u << 16, 4);
    tf_be(font + fvar + 40, 50u << 16, 4);
    tf_be(font + fvar + 48, 200u << 16, 4);
    CHECK(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT) == 0 &&
          webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WIDTH) == (WEBFONT_AXIS_IS | (50u << 12) | 200u),
          "a weight of 0 or over 1000 is none a stylesheet can say: no range; a width of 50 to 200 per cent is one");
    /* the table says more axes than it holds: only those inside it count */
    tf_be(font + fvar + 8, 9, 2);
    tf_be(font + 12u + 16u * 7u + 12u, 36, 4);
    CHECK(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WIDTH) == 0 && webfont_count(T64(font, len)) == 1,
          "a table of axes that ends after the first: the second is not read");
    len = tf_font(font, tags, lens, 8, 8, 0x40, "Unit Font");
    CHECK(webfont_axis(T64(font, len), 0, WEBFONT_AXIS_WEIGHT) == 0 && webfont_axis(T64("", 0), 0, WEBFONT_AXIS_WEIGHT) == 0,
          "a font of one weight has no range");
    /* names no page can carry, and a file that is no font */
    len = tf_font(font, tags, lens, 8, 0, 0x40, "A\";}x{");
    CHECK(!webfont_face(T64(font, len), 0, &family, &full, &ps) && family.dsc$w_length == 0,
          "a family whose name would end a stylesheet's string is no font of the pages");
    len = tf_font(font, tags, lens, 8, 0, 0x40, "Unit Font");
    CHECK(webfont_count(T64(font, len - 1)) == 0 && webfont_count(T64(font, 11)) == 0 && webfont_count(T64("", 0)) == 0 &&
          !webfont_face(T64(font, len - 1), 0, &family, &full, &ps),
          "a font file cut short is no font: a table of it would end outside the file");
    buf_init(&out, 0, 0);
    CHECK(!webfont_woff2(T64(font, len - 1), 0, &out) && !webfont_woff2(T64(font, len), 1, &out) &&
          out.d.dsc64$q_length == 0, "... and nothing is written of it, nor of a font the file does not have");
    /* two tables on the same bytes: the copy would be larger than the file */
    tf_be(font + 12 + 16 * 7 + 8, 12u + 16u * 8u, 4);
    tf_be(font + 12 + 16 * 7 + 12, (uint32_t) (len - (12u + 16u * 8u)), 4);
    CHECK(webfont_count(T64(font, len)) == 1 && !webfont_woff2(T64(font, len), 0, &out),
          "tables that lie over one another: no copy, which would be longer than the font");
    memcpy(font + 12 + 16, "loca", 4);
    CHECK(webfont_count(T64(font, len)) == 0, "a table named twice: no font");
    buf_free(&out);
    /* outlines as CFF, and a table longer than one stored block's short form */
    len = tf_font(font, cff, cff_lens, 6, 0, 0x40, "Unit CFF");
    font[0] = 'O'; font[1] = 'T'; font[2] = 'T'; font[3] = 'O';
    look = webfont_face(T64(font, len), 0, &family, &full, &ps);
    buf_init(&out, 0, 0);
    dlen = sizeof data;
    n = webfont_woff2(T64(font, len), 0, &out) ? tf_woff2((const uint8_t *) out.d.dsc64$pq_pointer,
                                                         (size_t) out.d.dsc64$q_length, got, 16, data, &dlen) : -2;
    CHECK((look & WEBFONT_IS) && n == 6 && !memcmp(got, "CFF OS/2cmapheadmaxpname", 24) &&
          !memcmp(out.d.dsc64$pq_pointer + 4, "OTTO", 4),
          "a font with CFF outlines: taken, and its file says 'OTTO'");
    buf_free(&out);
    {
        static const char *const one[] = { "OS/2", "cmap", "glyf", "head", "loca", "maxp", "name" };
        static const unsigned one_lens[] = { 78, 24, 66000, 54, 6, 6, 60 };
        static uint8_t back[70000];
        size_t blen = sizeof back;
        len = tf_font(big, one, one_lens, 7, 0, 0x40, "Unit Big");
        buf_init(&out, 0, 0);
        n = webfont_woff2(T64(big, len), 0, &out) ? tf_woff2((const uint8_t *) out.d.dsc64$pq_pointer,
                                                            (size_t) out.d.dsc64$q_length, got, 16, back, &blen) : -2;
        CHECK(n == 7 && blen == 78u + 24u + 66000u + 6u + 54u + 6u + 60u && back[78 + 24] == 0x42 &&
              back[78 + 24 + 65999] == 0x42 && back[78 + 24 + 66000] == 0x44,
              "a table of more than 65536 bytes: its block's length takes five half bytes, and reads back");
        buf_free(&out);
    }
    str$free1_dx(&family);
    str$free1_dx(&full);
    str$free1_dx(&ps);
}

static void t_font(void)
{
    int pos = 0;
    struct dsc$descriptor from, to, list;
    printf("== font validation and aliases\n");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "\x00\x01\x00\x00", 4)) == FONT_TTF, "TrueType magic");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "OTTO", 4)) == FONT_OTF, "OpenType/CFF magic");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "ttcf", 4)) == FONT_TTC, "TrueType collection magic");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "true", 4)) == FONT_LEGACY, "legacy sfnt magic");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "PK\x03\x04", 4)) == FONT_NONE, "a ZIP is not a font");
    CHECK(font_sfnt_kind(T32((const unsigned char *) "\x00\x01", 2)) == FONT_NONE, "too short is not a font");

    {
        struct dsc$descriptor a = tv("Bembo.ttf"), b = tv("FRUTIGER.TTF"), c2 = tv("x.OtF"), d = tv("many.ttc"),
                              e = tv(".ttf"), f = tv("font.ttf.txt"), g = tv("ttf"), h = tv("README");
        CHECK(font_file_name(&a) && font_file_name(&b) && font_file_name(&c2) && font_file_name(&d),
              "a file called .ttf, .otf or .ttc is called like a font, in any mix of upper and lower case");
        CHECK(!font_file_name(&e) && !font_file_name(&f) && !font_file_name(&g) && !font_file_name(&h),
              "the ending alone is no name, and it is the ending that counts");
    }

    /* entries trimmed, malformed ones skipped */
    list = tv("  Calibri = Carlito ; bad ; =x ; y= ; Cambria=Caladea ");
    CHECK(font_alias_next(&list, &pos, &from, &to) && tis(&from, "Calibri") && tis(&to, "Carlito"),
          "first alias parsed and trimmed");
    CHECK(font_alias_next(&list, &pos, &from, &to) && tis(&from, "Cambria") && tis(&to, "Caladea"),
          "malformed entries skipped, next alias parsed");
    CHECK(!font_alias_next(&list, &pos, &from, &to), "no more aliases");

    /* what of that goes into a LibreOffice profile, which is an XML file:
     * names that are text. An entry that is none is passed over, the
     * ones around it are taken. */
    {
        char longest[2 * FONT_PAIR_NAME_MAX + 64];
        size_t k = 0, i;
        unsigned n = 0;
        for (i = 0; i < FONT_PAIR_NAME_MAX; i++) longest[k++] = 'n';
        longest[k++] = '=';
        longest[k++] = 'A';
        longest[k++] = ';';
        for (i = 0; i < FONT_PAIR_NAME_MAX + 1; i++) longest[k++] = 'm';
        longest[k++] = '=';
        longest[k++] = 'B';
        dsc_view(&list, longest, k);
        pos = 0;
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && from.dsc$w_length == FONT_PAIR_NAME_MAX && tis(&to, "A") &&
              !font_pair_next(&list, &pos, &n, &from, &to) && n == 1,
              "a pair for LibreOffice: a name of 100 bytes is one, a name of 101 is not");
    }
    {
        unsigned n = 0;
        list = tv("A\tB=C; Fr\xc3\xbctiger=Adelboden; Bad\xff=X; Y=Tab\x01; D\x7f=E; a<b>&\"c'=d");
        pos = 0;
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && tis(&from, "Fr\xc3\xbctiger") && tis(&to, "Adelboden"),
              "a control character in a name: no pair for LibreOffice; letters beyond ASCII are");
        CHECK(font_pair_next(&list, &pos, &n, &from, &to) && tis(&from, "a<b>&\"c'") && tis(&to, "d") &&
              !font_pair_next(&list, &pos, &n, &from, &to) && n == 2,
              "what is not UTF-8 and the character DEL: neither; what XML has to escape is a name like any other");
    }
    {
        /* forty pairs: thirty-two are given, and the count says so */
        $DESCRIPTOR_D(many);
        static const $DESCRIPTOR(k_pair, "a=b;");
        unsigned n = 0, got = 0;
        int i;
        for (i = 0; i < 40; i++) str$append(&many, &k_pair);
        pos = 0;
        while (font_pair_next(&many, &pos, &n, &from, &to)) got++;
        CHECK(got == FONT_PAIRS_MAX && n == FONT_PAIRS_MAX, "of forty pairs the first thirty-two are LibreOffice's");
        str$free1_dx(&many);
    }
}

/* version.h carries the version twice, as a string and as four numbers
 * (the resource compiler needs both forms), and a pipeline build rewrites
 * both. If they disagreed, the file properties of wopisvc.exe would show one
 * version and Windows Installer would compare another. */
static void t_version(void)
{
    static const int rc[] = { WOPI_VERSION_RC };
    static const wchar_t ua[] = WOPI_USER_AGENT;
    static const char label[] = WOPI_VERSION_LABEL;
    size_t i, n = sizeof label - 1;
    int plain;
    char want[64];
    wchar_t wwant[96];
    printf("== version numbers\n");
    snprintf(want, sizeof want, "%d.%d.%d", rc[0], rc[1], rc[2]);
    CHECK(sizeof rc / sizeof rc[0] == 4 && strcmp(want, WOPI_VERSION_STR) == 0 && rc[3] == 0,
          "version.h: string and numbers agree, the fourth field is 0");
    CHECK(rc[0] >= 0 && rc[0] <= 255 && rc[1] >= 0 && rc[1] <= 255 && rc[2] >= 0 && rc[2] <= 65535,
          "version.h: fields within the limits of a Windows Installer product version");
    /* %s in a wide format takes a char string */
    swprintf(wwant, sizeof wwant / sizeof wwant[0], L"OpenOfficeOnlineServer/%s", WOPI_VERSION_STR);
    CHECK(wcscmp(ua, wwant) == 0, "version.h: the User-Agent is built from the same version");
    CHECK(strcmp(WOPI_VERSION_FULL, WOPI_VERSION_STR WOPI_VERSION_LABEL " (" WOPI_BUILD_COMMIT ")") == 0 &&
          strcmp(WOPI_VERSION_SHOWN, WOPI_VERSION_STR WOPI_VERSION_LABEL) == 0 && strlen(WOPI_BUILD_COMMIT) > 0,
          "version.h: a person is shown the number with the release's label, the full version names the commit too");
    /* The label is written into pages and log lines as it stands: a hyphen
     * and then lower-case letters, digits and dots mean nothing to HTML and
     * cannot be read as a part of the number. The empty label is the
     * release itself. */
    plain = n == 0 || (n >= 2 && n <= 16 && label[0] == '-');
    for (i = 1; i < n; i++)
        plain = plain && ((label[i] >= 'a' && label[i] <= 'z') || (label[i] >= '0' && label[i] <= '9') ||
                          label[i] == '.');
    CHECK(plain, "version.h: the release's label is empty, or a hyphen and lower-case letters, digits and dots");
}

/* http_get_init() is what keeps a caller that sets only some fields from
 * passing stack contents to the HTTP client (fetch_url() did, for the five
 * fields of the write path). Whatever the memory held: afterwards every
 * pointer is NULL, every number 0 and err an empty dynamic string. */
static void t_http_get(void)
{
    http_get g;
    int i, clean = 1;
    printf("== HTTP request structure\n");
    mem_fill(&g, 0xA5, sizeof g);
    http_get_init(&g);
    for (i = 0; i < HTTP_MAX_XHDR; i++)
        if (g.hname_[i] || g.hval_[i]) clean = 0;
    CHECK(!g.url && !g.full && g.nh == 0 && clean && g.max_body == 0 && !g.body && !g.file && g.plain_ok == 0,
          "http_get_init: the request fields are empty");
    clean = 1;
    for (i = 0; i < HTTP_MAX_WANT; i++)
        if (g.want_[i] || g.got_[i]) clean = 0;
    CHECK(!g.method && !g.req_file && g.req_len == 0 && g.nwant == 0 && clean,
          "http_get_init: the write path is off (a plain GET), no response header is asked for");
    CHECK(g.status == 0 && g.body_len == 0 && g.err.dsc$w_length == 0 && g.err.dsc$a_pointer == NULL &&
          g.err.dsc$b_class == DSC$K_CLASS_D,
          "http_get_init: no result yet, err is an empty dynamic string");
}

/* An access token with a CR LF in it, past every check, written into a
 * request's header table: the HTTP client reads it through http_hval to
 * join the header lines - and the process must stop there (security review
 * 2026-12-20, finding 1). */
static int fault_child(void (*checked_fn)(void), char *out, size_t cap);

static void hdr_crlf(void)
{
    static const $DESCRIPTOR(name, "Authorization");
    static const $DESCRIPTOR(value, "Bearer abc\r\nX-WOPI-Override: LOCK");
    http_get g;
    http_get_init(&g);
    g.hname_[0] = &name;
    g.hval_[0] = &value;
    g.nh = 1;
    (void) http_hval(&g, 0);
}

/* The rule a Bearer token is held to (wopi_token_ok, RFC 6750 b64token) and
 * the check of every header field before the wire (http_field_ok). */
static void t_token(void)
{
    static char report[8192];
    struct dsc$descriptor t;
    size_t at = 99;
    int sig;
    printf("== access tokens and header fields (security review 2026-12-20, finding 1)\n");
    t = tv("eyJhbGciOi.J9-_~+/AZaz09==");
    CHECK(wopi_token_ok(&t, &at), "a token of letters, digits, - . _ ~ + / and a closing \"=\" is a Bearer token");
    t = tv("abc");
    CHECK(wopi_token_ok(&t, &at), "... and one without \"=\"");
    t = tv("abc\r\nX: y");
    CHECK(!wopi_token_ok(&t, &at) && at == 3, "a CR in it is refused, at its place (3)");
    t = tv("ab\ncd");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "an LF in it is refused (2)");
    t = tv("ab cd");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "a space (2)");
    t = tv("ab\xc3\xbc");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "a byte beyond ASCII (2)");
    t = tv("ab=cd");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "an \"=\" before its end (2)");
    t = tv("ab:cd");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "a colon (2)");
    t = tv("ab\r==");
    CHECK(!wopi_token_ok(&t, &at) && at == 2, "a CR before the closing \"=\" (2)");
    t = tv("===");
    CHECK(!wopi_token_ok(&t, &at) && at == 3, "nothing but \"=\": refused, at its length (3)");
    t = tv("");
    CHECK(!wopi_token_ok(&t, &at) && at == 0, "an empty token: refused");

    t = tv("Bearer abc.def");
    CHECK(http_field_ok(&t, 0), "a header value of printable ASCII and spaces: may be sent");
    t = tv("");
    CHECK(http_field_ok(&t, 0) && !http_field_ok(&t, 1), "an empty value may be sent, an empty name not");
    t = tv("a\r\nb");
    CHECK(!http_field_ok(&t, 0), "a value with CR LF: not");
    t = tv("a\tb");
    CHECK(!http_field_ok(&t, 0), "a value with any other control character: not");
    t = tv("a\x7f");
    CHECK(!http_field_ok(&t, 0), "a value with DEL: not");
    t = tv("X-WOPI-Lock");
    CHECK(http_field_ok(&t, 1), "a name of printable ASCII: may be sent");
    t = tv("X-A: b");
    CHECK(!http_field_ok(&t, 1), "a name with a colon or a space: not");

    sig = fault_child(hdr_crlf, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BUGCHECK, program error at ") != NULL &&
              strstr(report, "http_hval: a header value with a control character") != NULL,
          "a header value with CR LF that reaches the HTTP client stops the process: a value not checked where it "
          "came in is a program error");
}

/* test platform (posix_plat.c): move the system time and the monotonic
 * clock, in milliseconds */
void plat_test_skew(int64_t wall_ms, int64_t mono_ms);

static int sess_alive(const session *s)
{
    struct dsc$descriptor id;
    session *g;
    dsc_view(&id, s->id, SID_LEN);
    g = sess_get(&id);
    if (g) sess_put(g);
    return g != NULL;
}

/* does the id still name a session - asked without touching the session:
 * sess_get() would mark it used and reset its idle time */
static int sess_listed(const char *idcopy)
{
    struct dsc$descriptor id;
    session *g;
    dsc_view(&id, idcopy, SID_LEN);
    g = sess_get(&id);
    if (g) sess_put(g);
    return g != NULL;
}

/*
 * The session table (session.h): Online Viewer sessions have a share of
 * their own and replace each other, a host's session is never the one to
 * go, and each time-out runs on the clock that fits it.
 */
/* A session's work taken in line (sess_work): one thread takes it again and
 * again, as a request that reads sections ahead does, and another asks for
 * it once. turns counts the first one's turns; asked and got are what the
 * count was when the second asked and when it had the work. */
typedef struct { session *s; int turns, asked, got; } work_turns;
#define WORK_TURNS 60

static void *work_again(void *arg)
{
    work_turns *w = (work_turns *) arg;
    int i;
    for (i = 0; i < WORK_TURNS; i++) {
        sess_work(w->s);
        __atomic_add_fetch(&w->turns, 1, __ATOMIC_RELAXED);
        usleep(2000);
        sess_work_done(w->s);
    }
    return NULL;
}

static void *work_once(void *arg)
{
    work_turns *w = (work_turns *) arg;
    usleep(7000);
    w->asked = __atomic_load_n(&w->turns, __ATOMIC_RELAXED);
    sess_work(w->s);
    w->got = __atomic_load_n(&w->turns, __ATOMIC_RELAXED);
    sess_work_done(w->s);
    return NULL;
}

static void t_sessions(void)
{
    static const $DESCRIPTOR(zn, "TEST$SESS");
    config c;
    unsigned int zone = 0;
    session *h[8], *a[4], *x;
    char id0[SID_LEN], id1[SID_LEN], id2[SID_LEN];
    int i, ok;
    printf("== session table\n");
    lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &zn, NULL, NULL);
    config_init(&c);
    c.max_sessions = 8;                 /* the viewers' share: 8 / 4 = 2 */
    c.session_idle_min = 30;
    CHECK(sess_start(&c, zone), "session table of 8");

    /* --- the share of the Online Viewers */
    a[0] = sess_new(1); a[1] = sess_new(1);
    CHECK(a[0] && a[1], "two viewer sessions fit into a quarter of eight");
    mem_move(id0, a[0]->id, SID_LEN); mem_move(id1, a[1]->id, SID_LEN);
    /* both are still held by "their request": nothing may be replaced */
    x = sess_new(1);
    CHECK(x == NULL, "a third is refused while the two are being served");
    sess_put(a[0]); sess_put(a[1]);
    plat_test_skew(0, 10);              /* a[1] ... a[2]: 10 ms apart */
    a[2] = sess_new(1);
    CHECK(a[2] != NULL && sess_take_evicted() == 1 && sess_count() == 2,
          "once they are idle, a third replaces one instead of being refused");
    mem_move(id2, a[2]->id, SID_LEN);
    sess_put(a[2]);
    CHECK(!sess_listed(id0) && sess_listed(id1), "the one replaced is the oldest whose document was never asked for");
    /* id1 has now been asked for (sess_listed used it), id2 has not: the
     * next one replaces id2 although id1 is older */
    plat_test_skew(0, 10);
    a[3] = sess_new(1);
    ok = a[3] != NULL;
    if (a[3]) sess_put(a[3]);
    CHECK(ok && sess_listed(id1) && !sess_listed(id2), "a session in use is kept before one that never was");

    /* --- sessions of hosts */
    for (i = 0; i < 6; i++) h[i] = sess_new(0);
    ok = 1;
    for (i = 0; i < 6; i++) ok = ok && h[i] != NULL;
    CHECK(ok && sess_count() == 8, "six sessions of hosts beside them: the table is full");
    h[6] = sess_new(0);
    h[7] = sess_new(0);
    CHECK(h[6] && h[7] && sess_count() == 8 && sess_take_evicted() == 3,
          "two more of hosts take the places of the two viewer sessions");
    CHECK(sess_new(0) == NULL && sess_new(1) == NULL, "a table full of hosts' sessions gives nothing away");
    for (i = 0; i < 8; i++) sess_put(h[i]);
    ok = 1;
    for (i = 0; i < 8; i++) ok = ok && sess_alive(h[i]);
    CHECK(ok, "none of the hosts' sessions was touched");

    /* --- clocks. The system time jumps ahead by an hour (a virtual
     * machine resumed): idle time has not passed, nothing expires. */
    plat_test_skew(3600 * 1000, 0);
    CHECK(sess_alive(h[0]) && sess_count() == 8, "the system time set ahead by an hour: no session has become idle");
    /* the host said when its token expires: that is a point in time */
    h[1]->expires_ms = plat_now_ms() + 600 * 1000u;
    plat_test_skew(601 * 1000, 0);
    CHECK(!sess_alive(h[1]) && sess_alive(h[2]), "a token's expiry follows the system time");
    /* 31 minutes pass without a request */
    plat_test_skew(0, 31 * 60 * 1000);
    sess_sweep();
    CHECK(sess_count() == 0, "31 idle minutes on the monotonic clock: all gone");

    /* --- a viewer session nobody follows up on */
    a[0] = sess_new(1); a[1] = sess_new(1);
    mem_move(id0, a[0]->id, SID_LEN); mem_move(id1, a[1]->id, SID_LEN);
    sess_put(a[0]); sess_put(a[1]);
    (void) sess_listed(id1);            /* its document is asked for */
    plat_test_skew(0, ANON_FIRST_USE_MS + 1000);
    sess_sweep();
    CHECK(!sess_listed(id0) && sess_listed(id1),
          "a viewer session whose document is never asked for goes after two minutes, one in use stays");
    h[0] = sess_new(0);
    sess_put(h[0]);
    plat_test_skew(0, ANON_FIRST_USE_MS + 1000);
    sess_sweep();
    CHECK(sess_alive(h[0]), "that deadline is for viewer sessions only");

    /* --- the work, taken in line. Without the line the platform's mutex
     * lets the thread that gives the work back have it again at once, and
     * the one that asked once has it when the other is through all its
     * turns (tried here, on Linux: after turn 200 of 200, and this check
     * fails). In line it has it after the turn under way - or the one
     * after, if it asked between two. */
    {
        work_turns w;
        pthread_t again, once;
        mem_fill(&w, 0, sizeof w);
        w.s = h[0];
        ok = pthread_create(&again, NULL, work_again, &w) == 0 && pthread_create(&once, NULL, work_once, &w) == 0;
        if (ok) {
            pthread_join(again, NULL);
            pthread_join(once, NULL);
        }
        CHECK(ok && w.turns == WORK_TURNS && w.asked >= 1 && w.asked < WORK_TURNS - 2 && w.got <= w.asked + 1,
              "a session's work is taken in line: who asks while another takes it again and again has it after "
              "the turn under way, not after all of them");
    }
    sess_stop();
    config_free(&c);
    lib$delete_vm_zone(&zone);
    /* the clocks stay skewed; nothing after this test depends on them */
}

/* the three small pieces every log line and error page now rests on */
/* the records a language DLL gives (plat_ui_load): number and length,
 * each 16 bits little-endian, then the bytes */
static void ui_record(FILE *f, unsigned id, const char *text)
{
    size_t n = strlen(text);
    unsigned char head[4] = { (unsigned char) (id & 255), (unsigned char) (id >> 8),
                              (unsigned char) (n & 255), (unsigned char) (n >> 8) };
    fwrite(head, 1, 4, f);
    fwrite(text, 1, n, f);
}

/* the buffer holds exactly z */
static int bis(const buf *b, const char *z)
{
    return !b->failed && b->d.dsc64$q_length == strlen(z) && memcmp(b->d.dsc64$pq_pointer, z, strlen(z)) == 0;
}

static void t_uitext(void)
{
    char dir[] = "/tmp/wopi-ui-XXXXXX", path[256];
    $DESCRIPTOR_D(report);
    $DESCRIPTOR_D(o);
    struct dsc$descriptor v, a, k;
    ui_choice c;
    buf b;
    int de = -1, i;
    FILE *f;
    printf("== texts in the browser's language (uitext.c)\n");
    CHECK(tis(ui_text(0, UI_BAR_SAVE), "Save") && tis(ui_text(7, UI_BAR_SAVE), "Save") &&
          ui_text(0, UI_COUNT)->dsc$w_length == 0,
          "before the languages are read every text is the English one; a number that is no text is empty");

    /* German as a DLL would give it: the fingerprint, two texts, one beyond
     * the catalog and one with a control character - and French made from
     * another catalog */
    CHECK(mkdtemp(dir) != NULL, "a folder for the language files");
    snprintf(path, sizeof path, "%s/de-DE.ui", dir);
    f = fopen(path, "wb");
    ui_record(f, UI_CATALOG_ID, UI_CATALOG);
    ui_record(f, UI_BAR_SAVE, "Speichern");
    ui_record(f, UI_BAR_READONLY, "Schreibgesch\xC3\xBCtzt: {1}");
    ui_record(f, UI_COUNT + 5, "beyond");
    ui_record(f, UI_BAR_CLOSE, "Schlie\x01en");
    ui_record(f, UI_JS_SAVED, "</script>&");
    fclose(f);
    setenv("WOPI_UI_DIR", dir, 1);
    CHECK(ui_init(0, &report) && tis(&report, "languages: en-US de-DE; texts left out: de-DE:2"),
          "the languages that are there are taken; a text beyond the catalog or with a control character is left "
          "out - and the log line says so");
    for (i = 0; i < UI_NLANG; i++)
        if (tis(ui_tag(i), "de-DE")) de = i;
    CHECK(de > 0 && ui_loaded(de) && ui_loaded(0) && !ui_loaded(UI_NLANG) && !ui_rtl(de),
          "German is there, English always");
    CHECK(tis(ui_text(de, UI_BAR_SAVE), "Speichern") && tis(ui_text(de, UI_BAR_CLOSE), "Close") &&
          tis(ui_text(de, UI_BAR_PRINT), "Print"),
          "a text the language has is its own; one it lacks, or that was left out, is English");

    /* the choice */
    v = tv("de");
    CHECK(ui_match(&v) == de, "de is de-DE");
    v = tv("DE-at");
    CHECK(ui_match(&v) == de, "a region that is not there: its language, in either case");
    v = tv("de-CH-1996");
    CHECK(ui_match(&v) == de, "subtags are taken off from the end (RFC 4647, lookup)");
    v = tv("fr");
    CHECK(ui_match(&v) == -1, "a language whose DLL was refused is not offered");
    v = tv("*");
    CHECK(ui_match(&v) == 0, "* is English");
    v = tv("en-AU");
    CHECK(ui_match(&v) == 0, "English of a region that is not there: English");
    v = tv("de_DE");
    CHECK(ui_match(&v) == -1, "a range of other characters asks for nothing");
    v = tv("x-klingon");
    CHECK(ui_match(&v) == -1, "a private range asks for nothing");
    ui_choice_init(&c);
    CHECK(ui_choice_lang(&c) == 0, "no header: English");
    v = tv("fr-FR, x-klingon;q=0.9, de ; q=0.5");
    ui_pick(&c, &v);
    CHECK(ui_choice_lang(&c) == de, "the first one there is, blanks around the weight allowed");
    ui_choice_init(&c);
    v = tv("en;q=0.4,de;Q=0.8");
    ui_pick(&c, &v);
    CHECK(ui_choice_lang(&c) == de, "by weight, not by order; Q in either case");
    ui_choice_init(&c);
    v = tv("en;q=0.5");
    ui_pick(&c, &v);
    v = tv("de;q=0.6");
    ui_pick(&c, &v);
    CHECK(ui_choice_lang(&c) == de, "a list spread over two header lines is one list");
    ui_choice_init(&c);
    v = tv("de;q=0, de-CH;q=1.001, de-AT;q=0.0001, de-LI;q=x");
    ui_pick(&c, &v);
    CHECK(ui_choice_lang(&c) == 0, "q=0 and weights that are none (above 1, four decimals, no number): English");
    ui_choice_init(&c);
    v = tv("en, de");
    ui_pick(&c, &v);
    CHECK(ui_choice_lang(&c) == 0, "two of the same weight: the first stays");

    /* into a page */
    buf_init(&b, 0, 0);
    a = tv("<x & \"y\">");
    ui_put(&b, de, UI_BAR_READONLY, &a, NULL, NULL);
    CHECK(bis(&b, "Schreibgesch\xC3\xBCtzt: &lt;x &amp; &quot;y&quot;&gt;"),
          "ui_put: the language's text, the argument escaped in place of {1}");
    buf_free(&b);
    buf_init(&b, 0, 0);
    a = tv("a<b");
    ui_put(&b, de, UI_PAGE_REF_HTML, &a, NULL, NULL);
    CHECK(bis(&b, "Reference for the administrator: <code>a&lt;b</code>"),
          "a .html text keeps its markup, its argument is escaped all the same");
    buf_free(&b);
    a = tv("<1>");
    CHECK($VMS_STATUS_SUCCESS(ui_fmt(&o, de, UI_BAR_READONLY, &a, NULL, NULL)) &&
          tis(&o, "Schreibgesch\xC3\xBCtzt: <1>"),
          "ui_fmt: the same, not escaped - for a routine that escapes");
    buf_init(&b, 0, 0);
    {
        static const char page[] = "<b title=\"{{bar.save}}\">{{one.more|7}}</b>{{no.such}}{{bar.print}";
        ui_expand(&b, de, T64(page, sizeof page - 1));
    }
    CHECK(bis(&b, "<b title=\"Speichern\">Pages not shown: 7 (a section shows at most 2000).</b>{{no.such}}"
                  "{{bar.print}"),
          "ui_expand: {{key}} and {{key|argument}} filled in; a key the catalog lacks, and a marker that is not "
          "closed, stay as they are");
    buf_free(&b);
    buf_init(&b, 0, 0);
    k = tv("js.");
    ui_json(&b, de, &k);
    {
        struct dsc$descriptor unsaved = tv("\"js.unsaved\":\"Unsaved changes\""),
                              saved = tv("\"js.saved\":\"\\u003c/script\\u003e\\u0026\""),
                              other = tv("bar.save");
        CHECK(!b.failed && b.d.dsc64$q_length > 2 && b.d.dsc64$pq_pointer[0] == '{' &&
              b.d.dsc64$pq_pointer[b.d.dsc64$q_length - 1] == '}' &&
              dsc64_find(&b.d, 0, &unsaved) != DSC64_NONE && dsc64_find(&b.d, 0, &other) == DSC64_NONE,
              "ui_json: the texts of the prefix as one object - English where the language has none - and no "
              "other");
        /* inside <script type="application/json">: the characters that
         * would end the element, or begin a reference, escaped as JSON */
        CHECK(dsc64_find(&b.d, 0, &saved) != DSC64_NONE,
              "ui_json: < > & of a text are \\u escapes, so no text can end the script element it is put in");
    }
    buf_free(&b);

    /* given back */
    ui_done();
    CHECK(!ui_loaded(de) && tis(ui_text(de, UI_BAR_SAVE), "Save"), "ui_done: every language is English again");

    /* a DLL made from another catalog: its numbers are another catalog's,
     * its texts would be shown under the wrong ones */
    snprintf(path, sizeof path, "%s/de-DE.ui", dir);
    f = fopen(path, "wb");
    ui_record(f, UI_BAR_SAVE, "Speichern");
    ui_record(f, UI_CATALOG_ID, "00000000");
    fclose(f);
    CHECK(ui_init(0, &report) && tis(&report, "languages: en-US; refused (not of this catalog, or damaged): de-DE") &&
          !ui_loaded(de) && tis(ui_text(de, UI_BAR_SAVE), "Save"),
          "a language DLL of another catalog is refused, and the log line says so");
    f = fopen(path, "wb");
    ui_record(f, UI_BAR_SAVE, "Speichern");
    fclose(f);
    CHECK(ui_init(0, &report) && tis(&report, "languages: en-US; refused (not of this catalog, or damaged): de-DE"),
          "... and one without the fingerprint");
    f = fopen(path, "wb");
    ui_record(f, UI_CATALOG_ID, UI_CATALOG);
    {
        /* number 5, then a length of 255 for the two bytes that follow */
        static const unsigned char cut[] = { 5, 0, 255, 0, 'a', 'b' };
        fwrite(cut, 1, sizeof cut, f);
    }
    fclose(f);
    CHECK(ui_init(0, &report) && tis(&report, "languages: en-US; refused (not of this catalog, or damaged): de-DE"),
          "... and one whose record claims more bytes than there are");
    ui_done();
    unlink(path);
    rmdir(dir);
    unsetenv("WOPI_UI_DIR");
    str$free1_dx(&report);
    str$free1_dx(&o);
}

static void t_diag(void)
{
    $DESCRIPTOR_D(o);
    $DESCRIPTOR_D(big);
    struct dsc$descriptor v;
    char seen[8][37];
    int i, j, ok;
    printf("== log lines: text from outside, exit codes in words, references\n");

    v = tv("a\nb\r\tc\x1b[0m\x7f" "d");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "a?b??c?[0m?d"),
          "log_clean: line breaks, tab, ESC and DEL become '?'");
    v = tv("x\xC2\x85y\xC2\x9Bz\xE2\x80\xA8w\xE2\x80\xA9.");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "x??y??z???w???."),
          "log_clean: NEL, CSI, LINE and PARAGRAPH SEPARATOR too - viewers break lines there");
    v = tv("Gr\xC3\xBC\xC3\x9F" "e \xE2\x82\xAC \xF0\x9F\x98\x80 \xC2\xA0\xE2\x80\xA7");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && str$compare_eql(&o, &v) == 0,
          "log_clean: other text passes unchanged (umlauts, euro sign, emoji, U+00A0, U+2027)");
    /* the cut: never inside a character, and marked */
    v = tv("ab\xC3\xA4" "cd");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 4)) && tis(&o, "ab\xC3\xA4..."), "log_clean: cut after a whole character");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 3)) && tis(&o, "ab..."), "log_clean: not in the middle of one");
    v = tv("\xF0\x9F\x98\x80");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 3)) && tis(&o, "..."), "log_clean: a character that does not fit is left out");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 4)) && str$compare_eql(&o, &v) == 0, "log_clean: exactly the limit is not cut");
    for (i = 0; i < 12000; i++) tadd_c(&big, i % 100 == 99 ? '\n' : 'x');
    ok = $VMS_STATUS_SUCCESS(log_clean(&o, &big, LOG_LINE_MAX)) && o.dsc$w_length == LOG_LINE_MAX + 3;
    for (i = 0; ok && i < o.dsc$w_length; i++) ok = o.dsc$a_pointer[i] != '\n';
    CHECK(ok, "log_clean: a 12000-byte message becomes one line of LOG_LINE_MAX bytes and three dots");
    /* bytes that are not UTF-8: a header of a host in an 8-bit character
     * set, or somebody trying. 0x9B alone is CSI to an 8-bit terminal. */
    v = tv("a\x9B" "31m b\xC3 c\xE2\x82 d\xC0\xAF e\xED\xA0\x80 f\xFF");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && tis(&o, "a?31m b? c?? d?? e??? f?") &&
          utf8_valid_dx64(T64((const unsigned char *) o.dsc$a_pointer, o.dsc$w_length)),
          "log_clean: a lone C1 byte, cut-off, overlong and surrogate sequences become '?', byte for byte");
    v = tv("ab\x80\x80\x80\x80\x80\x80" "c");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, 7)) && tis(&o, "ab??..."),
          "log_clean: a run of continuation bytes does not eat the message when it is cut");
    v = tv("");
    CHECK($VMS_STATUS_SUCCESS(log_clean(&o, &v, LOG_LINE_MAX)) && o.dsc$w_length == 0, "log_clean: empty stays empty");

    /* X-Forwarded-For for the log: addresses and nothing else */
    {
        static const struct { const char *in, *out; } good[] = {
            { "203.0.113.7", "203.0.113.7" },
            { "0.0.0.0", "0.0.0.0" },
            { "255.255.255.255", "255.255.255.255" },
            { "203.0.113.7:4711", "203.0.113.7" },
            { "2001:db8::7", "2001:db8::7" },
            { "2001:DB8::AbCd", "2001:db8::abcd" },
            { "[2001:db8::7]", "2001:db8::7" },
            { "[2001:db8::7]:443", "2001:db8::7" },
            { "::1", "::1" },
            { "::", "::" },
            { "1::", "1::" },
            { "1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8" },
            { "1:2:3:4:5:6:7::", "1:2:3:4:5:6:7::" },
            { "::ffff:192.0.2.1", "::ffff:192.0.2.1" },
            { "1:2:3:4:5:6:192.0.2.1", "1:2:3:4:5:6:192.0.2.1" },
            { "203.0.113.7, 198.51.100.2", "203.0.113.7, 198.51.100.2" },
            { " 203.0.113.7 ,\t2001:db8::7,198.51.100.2 ", "203.0.113.7, 2001:db8::7, 198.51.100.2" },
            { "10.0.0.1,10.0.0.2,10.0.0.3,10.0.0.4", "10.0.0.1, 10.0.0.2, 10.0.0.3, 10.0.0.4" },
            { "10.0.0.1,10.0.0.2,10.0.0.3,10.0.0.4,10.0.0.5,10.0.0.6", "..., 10.0.0.3, 10.0.0.4, 10.0.0.5, 10.0.0.6" },
        };
        static const char *const bad[] = {
            "", " ", "unknown", "203.0.113.7,", ",203.0.113.7", "203.0.113.7,,198.51.100.2",
            "203.0.113", "203.0.113.7.1", "203.0.113.256", "203.0.113.07", "203.0.113.7:", "203.0.113.7:123456",
            "203.0.113.7:80x", "203.0.113.7 198.51.100.2", "203.0.113.7\r\n[INFO] forged", "203.0.113.7\x1b[31m",
            "example.com", "1:2", ":1", "1:", "1:::2", "1::2::3", "12345::", "g::1", "1:2:3:4:5:6:7:8:9",
            "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8::", "::1.2.3", "1:2:3:4:5:6:7:192.0.2.1", "fe80::1%eth0",
            "[203.0.113.7]", "[2001:db8::7", "2001:db8::7]", "[2001:db8::7]443", "[2001:db8::7]:", "[]",
            "203.0.113.7, <script>", "203.0.113.7;198.51.100.2", "\"203.0.113.7\"",
        };
        char big[FWD_MAX + 16];
        size_t k, n = 0;
        int all = 1;
        for (k = 0; k < sizeof good / sizeof good[0]; k++) {
            v = tv(good[k].in);
            if (!(fwd_clients(&o, &v) == 1 && tis(&o, good[k].out))) {
                all = 0;
                printf("       fwd_clients: \"%s\" gave \"%.*s\"\n", good[k].in, (int) o.dsc$w_length, o.dsc$a_pointer);
            }
        }
        CHECK(all, "fwd_clients: IPv4 and IPv6 addresses, with ports and brackets, alone and in lists; of a long "
                   "list the last four");
        all = 1;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            v = tv(bad[k]);
            if (!(fwd_clients(&o, &v) == 0 && o.dsc$w_length == 0)) {
                all = 0;
                printf("       fwd_clients: \"%s\" was taken\n", bad[k]);
            }
        }
        CHECK(all, "fwd_clients: anything else in the header - names, empty entries, control characters, numbers "
                   "out of range, zones, wrong brackets - and nothing of it is shown");
        /* as long as it may be, and one entry longer */
        while (n + 8 <= FWD_MAX) { memcpy(big + n, "1.1.1.1,", 8); n += 8; }
        big[n - 1] = 0;
        v = tv(big);
        CHECK(n - 1 <= FWD_MAX && fwd_clients(&o, &v) == 1 && tis(&o, "..., 1.1.1.1, 1.1.1.1, 1.1.1.1, 1.1.1.1"),
              "fwd_clients: a header of the longest size that is looked at");
        big[n - 1] = ',';
        memcpy(big + n, "1.1.1.1", 8);
        v = tv(big);
        CHECK(strlen(big) > FWD_MAX && fwd_clients(&o, &v) == 0 && o.dsc$w_length == 0,
              "fwd_clients: a longer one is not looked at");
    }

    wx_text(&o, WX_LOAD_DOC, 0);
    CHECK(tis(&o, "worker exit code 14: LibreOffice could not load the document"), "wx_text: the worker's own codes in words");
    wx_text(&o, WX_ONE_READ, 0);
    CHECK(tis(&o, "worker exit code 17: the OneNote section could not be read (by the server's own reader, "
                  "not LibreOffice)"), "wx_text: a OneNote section the reader refused does not blame LibreOffice");
    wx_text(&o, 0xC0000142ul, 0);
    CHECK(tis(&o, "worker exit code 0xc0000142: a DLL failed to initialise - often the process may not use the "
                  "window station or desktop"), "wx_text: NTSTATUS in hex, as Windows documents it, with its meaning");
    wx_text(&o, 0xC0000FFFul, 0);
    CHECK(tis(&o, "worker exit code 0xc0000fff"), "wx_text: an unknown NTSTATUS is at least readable");
    wx_text(&o, 42, 0);
    CHECK(tis(&o, "worker exit code 42"), "wx_text: an unknown small code stays decimal");
    wx_text(&o, 1816, 0);
    v = tv("ConversionTimeoutSec");
    CHECK(str$position(&o, &v, NULL) > 0, "wx_text: the job limit names the setting");
    wx_text(&o, 0, 11);
    CHECK(tis(&o, "worker ended by signal 11"), "wx_text: a signal (test platform)");

    /* references: version 4 UUIDs, lower case, all different */
    ok = 1;
    for (i = 0; i < 8 && ok; i++) {
        ok = wopi_corr_new(&o) && o.dsc$w_length == 36;
        if (!ok) break;
        memcpy(seen[i], o.dsc$a_pointer, 36);
        seen[i][36] = 0;
        for (j = 0; j < 36 && ok; j++) {
            char c = seen[i][j];
            if (j == 8 || j == 13 || j == 18 || j == 23) ok = c == '-';
            else ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }
        ok = ok && seen[i][14] == '4' && strchr("89ab", seen[i][19]) != NULL;
        for (j = 0; j < i && ok; j++) ok = strcmp(seen[i], seen[j]) != 0;
    }
    CHECK(ok, "wopi_corr_new: xxxxxxxx-xxxx-4xxx-[89ab]xxx-xxxxxxxxxxxx, lower case, never twice");

    /* The cobalt request that reads a whole section (wopi.c, k_cobalt_query)
     * against the example request of [MS-FSSHTTP] 4.3.1 - a client's Query
     * Changes of a whole file, 88 bytes, given there in base64. The same
     * bytes field by field, but for the three this request makes its own:
     * the User Agent GUID (bytes 24 to 39) and version (44 to 47), which
     * name this client, and the Query Changes data constraint (69 to 76),
     * which the example sends and this request leaves to the host. */
    {
        static const unsigned char spec[88] = {
            0x0C, 0x00, 0x0B, 0x00, 0x9C, 0xCF, 0x29, 0xF3, 0x39, 0x94, 0x06, 0x9B,
            0x06, 0x02, 0x00, 0x00, 0xEE, 0x02, 0x00, 0x00, 0xAA, 0x02, 0x20, 0x00,
            0x7E, 0xB8, 0x31, 0xE7, 0x45, 0xDD, 0xAA, 0x44, 0xAB, 0x80, 0x0C, 0x75,
            0xFB, 0xD1, 0x53, 0x0E, 0x7A, 0x02, 0x08, 0x00, 0xF4, 0x27, 0x45, 0x1F,
            0x77, 0x01, 0x16, 0x02, 0x06, 0x00, 0x03, 0x05, 0x00, 0x8A, 0x02, 0x02,
            0x00, 0x00, 0xDA, 0x02, 0x06, 0x00, 0x03, 0x00, 0x00, 0xCA, 0x02, 0x08,
            0x00, 0x08, 0x00, 0x80, 0x03, 0x84, 0x00, 0x41, 0x0B, 0x01, 0xAC, 0x02,
            0x00, 0x55, 0x03, 0x01
        };
        struct dsc64$descriptor q;
        const unsigned char *b;
        wopi_cobalt_query(&q);
        b = (const unsigned char *) q.dsc64$pq_pointer;
        CHECK(q.dsc64$q_length == 80 && memcmp(b, spec, 24) == 0 && memcmp(b + 40, spec + 40, 4) == 0 &&
              memcmp(b + 48, spec + 48, 21) == 0 && memcmp(b + 69, spec + 77, 11) == 0,
              "the cobalt request is the example Query Changes of [MS-FSSHTTP] 4.3.1 but for the client's GUID and "
              "version and the data constraint");
    }

    /* The XML around a cobalt request (wopi.c, wopi_cobalt_body): MS-WOPI
     * says its body is MS-FSSHTTP's Body element. A payload of 7000 bytes
     * goes over the encoder's chunks of 3072 bytes, and its length is not a
     * multiple of 3 (the padding at the end); the address has a '&', which
     * the attribute must escape; the correlation id goes in braces and upper
     * case. The base64 between the data's tags must give the payload back. */
    {
        static const char head[] =
            "<RequestVersion Version=\"2\" MinorVersion=\"0\" xmlns=\"http://schemas.microsoft.com/sharepoint/soap/\"/>"
            "<RequestCollection CorrelationId=\"{0A1B2C3D-4E5F-4A6B-8C7D-8E9FA0B1C2D3}\" "
            "xmlns=\"http://schemas.microsoft.com/sharepoint/soap/\"><Request "
            "Url=\"https://sp.contoso.com/_vti_bin/wopi.ashx/files/a&amp;b\" RequestToken=\"1\"><SubRequest "
            "Type=\"Cell\" SubRequestToken=\"1\"><SubRequestData BinaryDataSize=\"7000\">";
        static const char tail[] = "</SubRequestData></SubRequest></Request></RequestCollection>";
        static unsigned char payload[7000], back[7000];
        static const char corr[] = "0a1b2c3d-4e5f-4a6b-8c7d-8e9fa0b1c2d3";
        url_t u;
        buf b;
        const char *x, *p;
        size_t i, n = 0, len;
        unsigned v = 0, bits = 0;
        int ok = 1;
        for (i = 0; i < sizeof payload; i++) payload[i] = (unsigned char) (i * 7u + 3u);
        buf_init(&b, 0, 0);
        CHECK(up("https://sp.contoso.com/_vti_bin/wopi.ashx/files/a&b", &u) &&
              wopi_cobalt_body(&b, &u, T64(payload, sizeof payload), T32(corr, sizeof corr - 1)),
              "wopi_cobalt_body builds the request's XML");
        x = (const char *) b.d.dsc64$pq_pointer;
        len = (size_t) b.d.dsc64$q_length;
        CHECK(len > sizeof head + sizeof tail && memcmp(x, head, sizeof head - 1) == 0 &&
              memcmp(x + len - (sizeof tail - 1), tail, sizeof tail - 1) == 0,
              "... RequestVersion 2.0, the CorrelationId in braces and upper case, the Url the WOPISrc as a full "
              "address, escaped, one Cell sub-request with BinaryDataSize the payload's length");
        /* the base64 back to bytes: four characters to three bytes, '='
         * only at the end */
        for (p = x + sizeof head - 1; ok && p < x + len - (sizeof tail - 1); p++) {
            const char *a = strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", *p);
            if (*p == '=') continue;
            if (!a || !*p || n == sizeof back) { ok = 0; continue; }
            v = (v << 6) | (unsigned) (a - "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
            bits += 6;
            if (bits >= 8) { bits -= 8; back[n++] = (unsigned char) (v >> bits); }
        }
        CHECK(ok && n == sizeof payload && memcmp(back, payload, n) == 0,
              "... and the base64 between the data's tags is the payload, across the encoder's chunks");
        url_free(&u);
        buf_free(&b);
        /* a port that is not the default stays in Url, a query does not:
         * the request's query is where the access token goes */
        {
            static const char want[] = "Url=\"https://sp.contoso.com:8443/_vti_bin/wopi.ashx/files/x\" RequestToken";
            buf_init(&b, 0, 0);
            CHECK(up("https://SP.contoso.com:8443/_vti_bin/wopi.ashx/files/x?sc=1", &u) &&
                  wopi_cobalt_body(&b, &u, T64(payload, 3), T32(corr, sizeof corr - 1)) &&
                  memmem(b.d.dsc64$pq_pointer, (size_t) b.d.dsc64$q_length, want, sizeof want - 1) != NULL &&
                  memmem(b.d.dsc64$pq_pointer, (size_t) b.d.dsc64$q_length, "sc=1", 4) == NULL,
                  "... with a port and a query in the WOPISrc: Url has the port and the host in lower case, "
                  "not the query");
            url_free(&u);
            buf_free(&b);
        }
    }
    str$free1_dx(&o);
    str$free1_dx(&big);
}

/* A child process that calls checked_fn - which hands a function of the
 * program something only wrong code can - with its standard error in a
 * pipe: the child's id, and the end of the pipe to read its report from in
 * *fd; -1 if no child could be started. In two steps (fault_end is the
 * second), so that children whose end takes time can run side by side. */
static pid_t fault_start(void (*checked_fn)(void), int *fd)
{
    int fds[2];
    pid_t pid;
    if (pipe(fds) != 0) return -1;
    pid = fork();
    if (pid == 0) {
        /* no core file for a fault that is the test's own */
        struct rlimit none;
        none.rlim_cur = 0;
        none.rlim_max = 0;
        setrlimit(RLIMIT_CORE, &none);
        dup2(fds[1], 2);
        close(fds[0]);
        checked_fn();
        _exit(0);                          /* reached only if nothing stopped it */
    }
    close(fds[1]);
    if (pid < 0) close(fds[0]);
    *fd = pid < 0 ? -1 : fds[0];
    return pid;
}

/* The report the child pid wrote, into out (NUL-terminated, cut to cap - 1
 * bytes); the signal that ended it, 0 if it ended otherwise (it must not
 * survive). */
static int fault_end(pid_t pid, int fd, char *out, size_t cap)
{
    int status = 0;
    size_t have = 0;
    for (;;) {
        ssize_t k = read(fd, out + have, cap - 1 - have);
        if (k <= 0) break;
        have += (size_t) k;
        if (have == cap - 1) break;
    }
    out[have] = 0;
    close(fd);
    waitpid(pid, &status, 0);
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

/* both steps for one child: its report into out, the signal that ended it */
static int fault_child(void (*checked_fn)(void), char *out, size_t cap)
{
    int fd = -1;
    pid_t pid = fault_start(checked_fn, &fd);
    if (pid < 0) {
        out[0] = 0;
        return 0;
    }
    return fault_end(pid, fd, out, cap);
}

static void bad_class(void)
{
    struct dsc$descriptor d;
    d = tv("abc");
    d.dsc$b_class = 99;
    (void) utf8_valid_dx(&d);
}

static void bad_null(void)
{
    (void) utf8_valid_dx(NULL);
}

/* VMSRT's program errors (vrt$routines.h): a class D string whose length
 * is not its block's, given to STR$COPY_DX and STR$FREE1_DX, and memory
 * without the 64-bit marks given to STR$ANALYZE_SDESC_64. With
 * dsc_fault_init they go into this program's own report (vrt_fatal). */
static void vrt_forged(int free_it)
{
    $DESCRIPTOR_D(dyn);
    $DESCRIPTOR_D(dst);
    struct dsc$descriptor forged;
    dsc_fault_init();
    if (tset(&dyn, "abcdef")) {
        forged = dyn;
        forged.dsc$w_length = 3;
        if (free_it) str$free1_dx(&forged);
        else str$copy_dx(&dst, &forged);
    }
}

static void vrt_forged_copy(void) { vrt_forged(0); }
static void vrt_forged_free(void) { vrt_forged(1); }

static void vrt_no_marks(void)
{
    static const char k[] = "abcdef";
    struct dsc64$descriptor d;
    uint64_t n = 0;
    void *p = NULL;
    dsc_fault_init();
    dsc64_view(&d, k, 6);
    d.dsc64$l_mbmo = 0;
    (void) str$analyze_sdesc_64(&d, &n, &p, NULL);
}

static void bad_64(void)
{
    struct dsc64$descriptor d;
    static const char k[] = "abc";
    dsc64_view(&d, k, 3);
    d.dsc64$l_mbmo = 0;
    (void) utf8_valid_dx64(&d);
}

/* control blocks (dsc.h): a block nobody made, a block of another type, no
 * block at all - each handed to a routine that checks its head */
static void blk_never_made(void)
{
    url_t u;
    mem_fill(&u, 0xFE, sizeof u);      /* the test builds' pattern for a local nobody set */
    url_free(&u);
}

static void blk_other_type(void)
{
    url_t u;
    url_init(&u);
    buf_free((buf *) (void *) &u);     /* a url_t where a buf belongs */
}

static void blk_none(void)
{
    url_free((url_t *) 0);
}

static void t_blk(void)
{
    char report[8192];
    url_t u;
    buf b;
    blk_head h;
    int sig;
    printf("== control blocks (dsc.h): the head of a block, checked\n");
    url_init(&u);
    buf_init(&b, 0, 0);
    CHECK(blk_ok(&u.blk, url_t_BID, sizeof u) && blk_ok(&b.blk, buf_BID, sizeof b),
          "a block that was made has its id and its length");
    CHECK(!blk_ok(&u.blk, buf_BID, sizeof u) && !blk_ok(&u.blk, url_t_BID, sizeof u + 1) && !blk_ok(NULL, url_t_BID, 8),
          "another id, another length, or no block: refused");
    blk_init(&h, url_t_BID, sizeof u);
    h.mbz = 1;
    CHECK(!blk_ok(&h, url_t_BID, sizeof u), "the half that must be zero is not: refused");
    mem_fill(&h, 0, sizeof h);
    CHECK(!blk_ok(&h, url_t_BID, 0) && !blk_ok(&h, buf_BID, 0) && BLK$K_URL != 0,
          "a head of zeros is no block of any type (no id is 0)");
    url_free(&u);
    buf_free(&b);
    dsc_set_fatal_output(NULL);
    sig = fault_child(blk_never_made, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BADBLK, invalid control block at ") != NULL &&
              strstr(report, "url.c:") != NULL && strstr(report, ": u\n") != NULL,
          "a url_t nobody made, freed: the process stops, and the report names the place and the parameter");
    CHECK(strstr(report, "-DSC-I-FIELDS, block id 65278, mbz 65278, block length 4278124286 - expected block id ") !=
              NULL && strstr(report, "-DSC-I-FRAME, #") != NULL,
          "... with what the head holds, what it should hold, and the stack");
    if (getenv("UNIT_SHOW_REPORT")) printf("%s", report);
    sig = fault_child(blk_other_type, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "buf.c:") != NULL &&
              strstr(report, "block id 1,") != NULL,
          "a block of another type: stopped, and the report shows the other type's id");
    sig = fault_child(blk_none, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "the block pointer is NULL") != NULL,
          "no block where one is required: stopped and reported as such");
}

/* A segmentation fault: reported with its stack, then the process ends by
 * the signal, as it would have without the report (dsc_fault_init). The
 * child writes (or reads) from the start of a zone block byte by byte up
 * to the guard page behind the block's area, and says first, on the
 * report's stream, where the guard begins as the kernel has it. */
static volatile int g_probe_write;
static volatile unsigned char g_probe_sink;

static void guard_probe(void)
{
    static const $DESCRIPTOR(k_zone, "UNIT_GUARD");
    unsigned int zone = 0;
    unsigned char *p = NULL;
    volatile unsigned char *q;
    int n = 100;
    unsigned long lo, hi = 0, a;
    char line[512];
    FILE *f;
    dsc_fault_init();
    if (lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &k_zone, NULL, NULL) != SS$_NORMAL ||
        lib$get_vm(&n, &p, &zone) != SS$_NORMAL)
        _exit(81);
    a = (unsigned long) (uintptr_t) p;
    f = fopen("/proc/self/maps", "r");
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) break;
    if (f) fclose(f);
    fprintf(stderr, "guard at 0x%016lx\n", hi);
    for (q = p; q <= (volatile unsigned char *) (uintptr_t) hi; q++) {
        if (g_probe_write) *q = 0x5A;
        else g_probe_sink = *q;
    }
    _exit(82);                                   /* no fault: the guard is missing */
}

static void guard_write(void) { g_probe_write = 1; guard_probe(); }
static void guard_read(void) { g_probe_write = 0; guard_probe(); }

/* a fault output that never comes back - as one would that waits for a
 * lock the faulting thread holds */
/* A report that hangs is not tested under ThreadSanitizer (make
 * check-tsan): it holds back a signal that arrives while a signal handler
 * of the program runs, until the handler returns - and the report that
 * hangs never returns, so the alarm that ends it would wait for ever, and
 * the test with it. The plain build (make check) tests it. */
#if defined(__SANITIZE_THREAD__)
#define UNIT_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define UNIT_TSAN 1
#endif
#endif
#ifndef UNIT_TSAN
static void stuck_output(const struct dsc$descriptor *line)
{
    (void) line;
    for (;;) pause();
}

static void stuck_report(void)
{
    dsc_fault_init();
    dsc_set_fatal_output(stuck_output);
    *(volatile int *) (uintptr_t) 16 = 1;
}
#endif

static void t_segv_report(void)
{
    static char report[16384];
    char want[64];
    const char *at;
    int sig;
    printf("== a segmentation fault: reported with its stack, then the process ends by the signal\n");
    dsc_set_fatal_output(NULL);
    sig = fault_child(guard_write, report, sizeof report);
    at = strstr(report, "guard at ");
    snprintf(want, sizeof want, "write to %.18s, instruction at ", at ? at + 9 : "?");
    CHECK(sig == SIGSEGV && at && strstr(report, "%DSC-F-ACCVIO, access violation (SIGSEGV): ") != NULL &&
              strstr(report, want) != NULL,
          "a write running into the guard page behind a zone's area: SIGSEGV, reported as a write to the "
          "guard's first byte");
    CHECK(strstr(report, "-DSC-I-FRAME, #0 ") != NULL && strstr(report, "-DSC-I-FRAME, #1 ") != NULL,
          "... with the faulting thread's stack, from the instruction that faulted on");
    {
        /* frame #0 is the instruction of the first line, not the handler */
        const char *ins = strstr(report, "instruction at "), *f0 = strstr(report, "-DSC-I-FRAME, #0 ");
        size_t k = 0;
        if (ins && f0) {
            ins += 15;
            f0 += 17;
            while (ins[k] && ins[k] != '\n' && ins[k] == f0[k]) k++;
        }
        CHECK(ins && f0 && k > 0 && (ins[k] == '\n' || ins[k] == 0),
              "... whose first frame is the faulting instruction itself");
    }
    if (getenv("UNIT_SHOW_REPORT")) printf("%s", report);
    sig = fault_child(guard_read, report, sizeof report);
    at = strstr(report, "guard at ");
    snprintf(want, sizeof want, "read from %.18s, instruction at ", at ? at + 9 : "?");
    CHECK(sig == SIGSEGV && at && strstr(report, want) != NULL,
          "a read running into it: the same, reported as a read - the guard allows no access at all");
    /* not under ThreadSanitizer (UNIT_TSAN, above) */
#ifdef UNIT_TSAN
    printf("  --   a report that hangs ends the process by SIGALRM: not under ThreadSanitizer (see unit.c)\n");
#else
    sig = fault_child(stuck_report, report, sizeof report);
    CHECK(sig == SIGALRM, "a report that hangs (its output waits for ever) still ends the process, by SIGALRM");
#endif
}

/* The reports of program errors have the same ten seconds (dsc.c,
 * report_begin): an invalid descriptor, an invalid control block, a check of
 * the code itself (PROGRAM_ERROR_IF) and a program error VMSRT found, each
 * with an output that never returns. A process that has found itself in a
 * state its code cannot be in must not go on running in it because its
 * report waits. */
#ifndef UNIT_TSAN
static void stuck_bad_class(void)
{
    dsc_set_fatal_output(stuck_output);
    bad_class();
}

static void stuck_blk(void)
{
    dsc_set_fatal_output(stuck_output);
    blk_never_made();
}

static void stuck_bugcheck(void)
{
    volatile int never = 1;            /* the condition of a check that cannot hold */
    dsc_set_fatal_output(stuck_output);
    PROGRAM_ERROR_IF(never, "the test's own program error");
}

static void stuck_vrt(void)
{
    dsc_set_fatal_output(stuck_output);
    vrt_forged(1);
}
#endif

static void t_report_limit(void)
{
    char report[8192];
    int sig;
    printf("== a fault report has ten seconds (dsc.c, report_begin)\n");
    dsc_set_fatal_output(NULL);
    sig = fault_child(bad_class, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BADDSC") != NULL &&
              strstr(report, "-DSC-I-FRAME, #") != NULL && strstr(report, "%DSC-F-NOREPORT") == NULL,
          "a report that is written to its end says nothing of a time limit");
#ifdef UNIT_TSAN
    printf("  --   reports of program errors that hang end the process after ten seconds: not under "
           "ThreadSanitizer (see unit.c)\n");
#else
    {
        /* the four at the same time: the test waits ten seconds, not forty */
        static void (*const stuck[4])(void) = { stuck_bad_class, stuck_blk, stuck_bugcheck, stuck_vrt };
        static const char *const what[4] = {
            "an invalid descriptor whose report hangs: after ten seconds %DSC-F-NOREPORT, and the process stops",
            "... an invalid control block: the same",
            "... a program error of the code itself (PROGRAM_ERROR_IF): the same",
            "... a program error VMSRT found: the same"
        };
        pid_t pid[4];
        int fd[4], i;
        for (i = 0; i < 4; i++) pid[i] = fault_start(stuck[i], &fd[i]);
        for (i = 0; i < 4; i++) {
            sig = pid[i] < 0 ? 0 : fault_end(pid[i], fd[i], report, sizeof report);
            CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-NOREPORT, ") != NULL, what[i]);
        }
    }
#endif
}

/* the faults of the accessors (dscacc.h), each in a child of its own */
static void acc_read_past(void)
{
    static const uint8_t k[4] = { 1, 2, 3, 4 };
    struct dsc64$descriptor s;
    dsc64_view(&s, k, sizeof k);
    (void) rd_le32(&s, 1);
}
static void acc_write_past(void)
{
    uint8_t b[2] = { 0, 0 };
    struct dsc64$descriptor d;
    dsc64_view(&d, b, sizeof b);
    wr_le16(&d, 1, 7);
}
static void acc_char_past(void)
{
    struct dsc$descriptor s = tv("abc");
    (void) ch_at(&s, 3);
}
static void acc_index_past(void)
{
    uint32_t st[3];
    struct dsc$descriptor_a a;
    ARR_OF(a, st);
    arr_set_u32(&a, 3, 1);
}
static void acc_wrong_type(void)
{
    uint32_t st[3];
    struct dsc$descriptor_a a;
    ARR_OF(a, st);
    (void) arr_u64(&a, 0);
}
static void acc_bad_array(void)
{
    uint32_t st[3];
    struct dsc$descriptor_a a;
    ARR_OF(a, st);
    a.dsc$l_arsize = 13;
    (void) arr_count(&a);
}

static void t_dscacc(void)
{
    static char report[8192];
    static const uint8_t k[8] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
    static const uint16_t tab_[] = { 10, 20, 30 };
    static const $ARRAY(tab, tab_);
    uint8_t out[8];
    uint32_t st[4];
    struct dsc64$descriptor s, d, e;
    struct dsc$descriptor t;
    struct dsc$descriptor_a a, z;
    int sig;
    printf("== accesses through descriptors (dscacc.h, coding standard 21)\n");

    dsc64_view(&s, k, sizeof k);
    CHECK(rd_u8(&s, 7) == 8 && rd_le16(&s, 0) == 0x0201u && rd_be16(&s, 0) == 0x0102u, "bytes and 16-bit numbers");
    CHECK(rd_le32(&s, 4) == 0x08070605u && rd_be32(&s, 4) == 0x05060708u, "32-bit numbers, both orders");
    CHECK(rd_le64(&s, 0) == 0x0807060504030201ull && rd_be64(&s, 0) == 0x0102030405060708ull,
          "64-bit numbers, both orders");
    dsc64_view(&e, k + 2, 3);
    CHECK(rd_eq(&s, 2, &e) && !rd_eq(&s, 3, &e) && !rd_eq(&s, 6, &e), "rd_eq: equal, different, cut short");
    dsc64_view(&d, out, sizeof out);
    wr_le32(&d, 0, 0x11223344u);
    wr_be32(&d, 4, 0x11223344u);
    CHECK(out[0] == 0x44 && out[3] == 0x11 && out[4] == 0x11 && out[7] == 0x44, "writes in both orders");
    wr_le64(&d, 0, 0x0102030405060708ull);
    wr_u8(&d, 7, 0x1FF);
    CHECK(out[0] == 0x08 && out[6] == 0x02 && out[7] == 0xFF, "a 64-bit write; a byte keeps its low 8 bits");

    t = tv("abc");
    CHECK(ch_at(&t, 0) == 'a' && ch_at(&t, 2) == 'c', "characters of a text");

    ARR_OF(a, st);
    CHECK(arr_count(&a) == 4 && a.dsc$w_length == 4 && a.dsc$l_arsize == 16, "ARR_OF: the compiler's count and length");
    arr_set_u32(&a, 0, 7);
    arr_set_u32(&a, 3, 9);
    CHECK(arr_u32(&a, 0) == 7 && arr_u32(&a, 3) == 9, "elements written and read by index");
    CHECK(arr_count(&tab) == 3 && arr_u16(&tab, 2) == 30, "$ARRAY: a constant table");

    arr_view(&z, NULL, sizeof(uint64_t), 0);
    CHECK(arr_count(&z) == 0, "an empty array");
    CHECK(arr_get1(&z, sizeof(uint64_t), 3, 0) == SS$_NORMAL && arr_count(&z) == 3 && arr_u64(&z, 2) == 0,
          "arr_get1: three zeros from the zone");
    arr_set_u64(&z, 1, 5);
    CHECK(arr_grow(&z, 10, 0) == SS$_NORMAL && arr_count(&z) == 10 && arr_u64(&z, 1) == 5 && arr_u64(&z, 9) == 0,
          "arr_grow: the elements kept, the new ones zero");
    arr_elem(&e, &z, 1);
    CHECK(e.dsc64$q_length == 8 && rd_le64(&e, 0) == 5, "arr_elem: one element as a 64-bit descriptor");
    arr_free1(&z, 0);
    CHECK(arr_count(&z) == 0 && z.dsc$a_pointer == NULL, "arr_free1 empties the descriptor");
    CHECK(arr_get1(&z, sizeof(uint64_t), (size_t) 0x80000000u, 0) == LIB$_BADBLOSIZ && arr_count(&z) == 0,
          "more than a 32-bit size can describe: refused, the array empty");

    /* every access outside its descriptor ends the process */
    dsc_set_fatal_output(NULL);
    sig = fault_child(acc_read_past, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BUGCHECK") && strstr(report, "a read outside"),
          "a read past the descriptor: a program error");
    sig = fault_child(acc_write_past, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "a write outside"),
          "a write past the descriptor: a program error");
    sig = fault_child(acc_char_past, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "a character outside"),
          "a character past the text: a program error");
    sig = fault_child(acc_index_past, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "an index outside"),
          "an index past the array: a program error");
    sig = fault_child(acc_wrong_type, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "another length"),
          "an element read as another type: a program error");
    sig = fault_child(acc_bad_array, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "an invalid array descriptor"),
          "a size that is not whole elements: an invalid array descriptor");
}

static void t_dsccheck(void)
{
    static char report[8192];
    struct dsc$descriptor s, forged;
    struct dsc64$descriptor s64;
    $DESCRIPTOR_D(dyn);
    $DESCRIPTOR_D(dst);
    static const char k[] = "abcdef";
    int sig;
    printf("== descriptor parameters: validity and the fault report (coding standard 15)\n");

    s = tv("abc");
    CHECK(dsc_ok(&s), "class S view: valid");
    dsc_view(&s, NULL, 0);
    CHECK(dsc_ok(&s), "class S, no pointer, length 0: valid (an empty string)");
    s.dsc$w_length = 3;
    CHECK(!dsc_ok(&s), "class S, no pointer, a length: invalid");
    s = tv("abc");
    s.dsc$b_dtype = DSC$K_DTYPE_BU;
    CHECK(!dsc_ok(&s), "a data type other than text: invalid");
    s = tv("abc");
    s.dsc$b_class = DSC$K_CLASS_VS;
    CHECK(!dsc_ok(&s), "a class other than S and D: invalid");
    CHECK(!dsc_ok(NULL), "no descriptor: invalid");

    CHECK(dsc_ok(&dyn), "class D, empty: valid");
    CHECK(tset(&dyn, "abcdef") && dsc_ok(&dyn), "class D from STR$: valid");
    forged = dyn;
    forged.dsc$w_length = 3;
    CHECK(!dsc_ok(&forged), "class D with a length that is not its block's: invalid");
    forged.dsc$w_length = 60000;
    CHECK(!dsc_ok(&forged), "class D with a length past its block: invalid (no read beyond it)");
    forged.dsc$w_length = 6;
    forged.dsc$a_pointer = dyn.dsc$a_pointer + 1;
    CHECK(!dsc_ok(&forged), "class D whose pointer is not a block of STR$: invalid");
    CHECK(dsc_ok(&dyn), "and asking dsc_ok left the string alone");
    str$free1_dx(&dyn);
    str$free1_dx(&dst);

    dsc64_view(&s64, k, 6);
    CHECK(dsc64_ok(&s64), "64-bit view: valid");
    s64.dsc64$w_mbo = 0;
    CHECK(!dsc64_ok(&s64), "64-bit, MBO not 1: invalid");
    dsc64_view(&s64, k, 6);
    s64.dsc64$l_mbmo = 0;
    CHECK(!dsc64_ok(&s64), "64-bit, MBMO not -1: invalid");
    dsc64_view(&s64, NULL, 0);
    s64.dsc64$q_length = 5;
    CHECK(!dsc64_ok(&s64), "64-bit, no pointer, a length: invalid");
    dsc64_view(&s64, k, 6);
    s64.dsc64$q_length = ~(uint64_t) 0;
    CHECK(!dsc64_ok(&s64), "64-bit, a length that wraps the address space: invalid");

    /* the report and the end of the process, in a child */
    dsc_set_fatal_output(NULL);
    sig = fault_child(bad_class, report, sizeof report);
    CHECK(sig == SIGILL || sig == SIGTRAP, "an invalid descriptor stops the process");
    CHECK(strstr(report, "%DSC-F-BADDSC, invalid descriptor at ") != NULL && strstr(report, "text.c:") != NULL &&
              strstr(report, ": s\n") != NULL,
          "the report names the file, line and parameter that refused it");
    CHECK(strstr(report, "-DSC-I-FIELDS, ") != NULL && strstr(report, "class 99") != NULL,
          "the report shows the fields of the descriptor");
    CHECK(strstr(report, "-DSC-I-FRAME, #") != NULL, "the report has a stack dump");
    if (getenv("UNIT_SHOW_REPORT")) printf("%s", report);
    sig = fault_child(bad_null, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "the descriptor pointer is NULL") != NULL,
          "a NULL descriptor: stopped and reported as such");
    sig = fault_child(bad_64, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "expected a 64-bit descriptor") != NULL,
          "a damaged 64-bit descriptor: stopped and reported with its marks");

    /* what VMSRT finds itself - a descriptor STR$ is given that is no string
     * it reads - is a program error there too, and comes into this
     * program's report (vrt_fatal): VMSRT's first line, the fields, the
     * stack, and the process stops as on any fault */
    sig = fault_child(vrt_forged_copy, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) &&
              strstr(report, "%LIB-F-BADBLOSIZ, bad block size - STR$COPY_DX: a dynamic string whose length is not "
                             "the size of its block\n") != NULL &&
              strstr(report, "-DSC-I-FIELDS, expected a 32-bit descriptor: length 3, dtype 14, class 2") != NULL &&
              strstr(report, "-DSC-I-FRAME, #") != NULL && strstr(report, "-VRT-I-") == NULL,
          "STR$COPY_DX of a class D string of the wrong length: stopped, in this program's report");
    if (getenv("UNIT_SHOW_REPORT")) printf("%s", report);
    sig = fault_child(vrt_forged_free, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%LIB-F-BADBLOSIZ, bad block size - STR$FREE1_DX") != NULL,
          "STR$FREE1_DX of it: stopped, not freed");
    sig = fault_child(vrt_no_marks, report, sizeof report);
    CHECK((sig == SIGILL || sig == SIGTRAP) &&
              strstr(report, "%LIB-F-INVSTRDES, invalid string descriptor - STR$ANALYZE_SDESC_64: no 64-bit "
                             "descriptor") != NULL &&
              strstr(report, "-DSC-I-FIELDS, expected a 64-bit descriptor: mbo 1, mbmo 0x0000000000000000") != NULL,
          "STR$ANALYZE_SDESC_64 of memory without the marks: stopped, with the descriptor in its 64-bit form");
}

/* json_elements: what EnumerateChildren is read with */
typedef struct { char seen[512]; size_t n; } elem_log;

static int log_elem(void *ctx, uint32_t index, const struct dsc$descriptor *key, const json_val *v)
{
    elem_log *l = (elem_log *) ctx;
    int k = snprintf(l->seen + l->n, sizeof l->seen - l->n, "%u.%.*s=%.*s;", (unsigned) index,
                     (int) key->dsc$w_length, key->dsc$a_pointer,
                     v->type == J_STR ? (int) v->str.dsc$w_length : 1, v->type == J_STR ? v->str.dsc$a_pointer : "#");
    if (k > 0 && (size_t) k < sizeof l->seen - l->n) l->n += (size_t) k;
    return 1;
}

/* raw and json_values: LibreOfficeKit's dialog reports, a document in a
 * document - {"control": {"entries": [...]}} - read level by level */
typedef struct { char seen[512]; size_t n; struct dsc64$descriptor control, entries; } nest_log;

static int nest_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    nest_log *l = (nest_log *) ctx;
    if (key->dsc$w_length == 7 && memcmp(key->dsc$a_pointer, "control", 7) == 0 && v->type == J_OBJ) l->control = v->raw;
    if (key->dsc$w_length == 7 && memcmp(key->dsc$a_pointer, "entries", 7) == 0 && v->type == J_ARR) l->entries = v->raw;
    return 1;
}

static int nest_value(void *ctx, uint32_t index, const json_val *v)
{
    nest_log *l = (nest_log *) ctx;
    int k = snprintf(l->seen + l->n, sizeof l->seen - l->n, "%u:%d:%.*s;", (unsigned) index, v->type,
                     (int) v->raw.dsc64$q_length, (const char *) v->raw.dsc64$pq_pointer);
    if (k > 0 && (size_t) k < sizeof l->seen - l->n) l->n += (size_t) k;
    return index < 9;
}

static void t_json_nested(void)
{
    static const char doc[] = "{\"jsontype\":\"sidebar\",\"action\":\"update\",\"control\": {\"id\":\"variant_list\","
                              "\"entries\": [ \"Top\" ,\"B\\u00e9\",{\"text\":\"x\",\"selected\":true},[1,2],-3.5,null ] } }";
    static const char ten[] = "[0,1,2,3,4,5,6,7,8,9]";
    static const char bad[] = "[1,2";
    static const char obj[] = "{\"a\":1}";
    static const $DESCRIPTOR(k_entries, "entries");
    struct dsc64$descriptor d;
    nest_log l;
    elem_log e;
    printf("== JSON in JSON: a value's own text, the elements of an array\n");
    mem_fill(&l, 0, sizeof l);
    dsc64_view(&d, doc, sizeof doc - 1);
    CHECK(json_members(&d, nest_member, &l) && l.control.dsc64$q_length > 0 &&
              memcmp(l.control.dsc64$pq_pointer, "{\"id\"", 5) == 0 &&
              ((const char *) l.control.dsc64$pq_pointer)[l.control.dsc64$q_length - 1] == '}',
          "raw: an object member's text, from its brace to its brace, without the space around it");
    CHECK(json_members(&l.control, nest_member, &l) && l.entries.dsc64$q_length > 0 &&
              ((const char *) l.entries.dsc64$pq_pointer)[0] == '[',
          "raw: the object read again as a document of its own, and its array member's text taken");
    CHECK(json_values(&l.entries, nest_value, &l) &&
              strcmp(l.seen, "0:4:\"Top\";1:4:\"B\\u00e9\";2:5:{\"text\":\"x\",\"selected\":true};3:6:[1,2];"
                             "4:3:-3.5;5:0:null;") == 0,
          "json_values: every element with its place and kind, strings, an object, an array, a number, null");
    if (strcmp(l.seen, "0:4:\"Top\";1:4:\"B\\u00e9\";2:5:{\"text\":\"x\",\"selected\":true};3:6:[1,2];4:3:-3.5;5:0:null;"))
        printf("       %s\n", l.seen);
    e.n = 0;
    e.seen[0] = 0;
    CHECK(json_elements(&l.control, &k_entries, log_elem, &e) && strcmp(e.seen, "2.text=x;2.selected=#;") == 0,
          "json_elements on a nested object: the members of the array's object, at its place");
    l.n = 0;
    dsc64_view(&d, ten, sizeof ten - 1);
    CHECK(!json_values(&d, nest_value, &l) && l.n > 0, "json_values: the callback stops it (the tenth element), 0");
    dsc64_view(&d, bad, sizeof bad - 1);
    CHECK(!json_values(&d, nest_value, &l), "json_values: an array cut short is refused");
    dsc64_view(&d, obj, sizeof obj - 1);
    CHECK(!json_values(&d, nest_value, &l), "json_values: a document that is an object and no array is refused");
}

static void t_onenote_host(void)
{
    static const char doc1[] = "{\"Size\":3,\"Children\":[{\"Name\":\"a.one\",\"Url\":\"u1\"},{\"Name\":\"b\"},5,"
                               "[1,{\"x\":1}],{\"Url\":\"u3\",\"Version\":\"7\"}],\"More\":{\"Children\":[1]}}";
    static const char doc2[] = "{\"Children\":[],\"Children\":[{\"Name\":\"x\"}]}";
    static const char doc3[] = "{\"Children\":[{\"Name\":\"x\"}";
    static const char doc4[] = "{\"ChildFiles\":[{\"Name\":\"c.one\"}]}";
    static const $DESCRIPTOR(k_children, "Children");
    struct dsc64$descriptor d;
    struct dsc$descriptor p;
    elem_log l;
    printf("== OneNote on the host: EnumerateChildren, folder addresses\n");
    l.n = 0;
    l.seen[0] = 0;
    dsc64_view(&d, doc1, sizeof doc1 - 1);
    CHECK(json_elements(&d, &k_children, log_elem, &l) &&
              strcmp(l.seen, "0.Name=a.one;0.Url=u1;1.Name=b;4.Url=u3;4.Version=7;") == 0,
          "json_elements: the members of each object of the array, with its place; other elements and other "
          "members passed over, and a nested member of the same name not taken");
    if (strcmp(l.seen, "0.Name=a.one;0.Url=u1;1.Name=b;4.Url=u3;4.Version=7;") != 0) printf("       %s\n", l.seen);
    l.n = 0;
    dsc64_view(&d, doc2, sizeof doc2 - 1);
    CHECK(!json_elements(&d, &k_children, log_elem, &l), "json_elements: the list given twice is refused");
    dsc64_view(&d, doc3, sizeof doc3 - 1);
    CHECK(!json_elements(&d, &k_children, log_elem, &l), "json_elements: a document cut short is refused");
    l.n = 0;
    l.seen[0] = 0;
    dsc64_view(&d, doc4, sizeof doc4 - 1);
    CHECK(json_elements(&d, &k_children, log_elem, &l) && l.n == 0,
          "json_elements: no such member, nothing reported, and the document is still valid");
    p = tv("/_vti_bin/wopi.ashx/folders/0f3e2b");
    CHECK(policy_wopisrc_kind(&p) == WOPISRC_FOLDER && !policy_wopisrc_path(&p),
          "a SharePoint folder (a notebook) is a folder, and no file");
    p = tv("/_vti_bin/wopi.ashx/files/0f3e2b");
    CHECK(policy_wopisrc_kind(&p) == WOPISRC_FILE && policy_wopisrc_path(&p), "a file is a file");
    p = tv("/wopi/FOLDERS/abc");
    CHECK(policy_wopisrc_kind(&p) == WOPISRC_FOLDER, "\"folders\" in any case");
    p = tv("/wopi/folders/");
    CHECK(policy_wopisrc_kind(&p) == 0, "a folder without an id is nothing");
    p = tv("/wopi/folders/x/%2e%2e/%2E%2E/files/y");
    CHECK(policy_wopisrc_kind(&p) == 0, "dots in escapes are refused for folders as for files");
    p = tv("/library/folders/x");
    CHECK(policy_wopisrc_kind(&p) == 0, "\"folders\" not after a wopi segment is nothing");
}

/* ---- UTF-8 <-> UTF-16 by the program itself (text.c) ---------------------- */

/* The reference: the two encodings of a character written the plainest way,
 * straight from their definitions - what the product's converters are
 * compared with, for every character there is. */
static size_t ref_utf8(unsigned cp, unsigned char *o)
{
    if (cp < 0x80) { o[0] = (unsigned char) cp; return 1; }
    if (cp < 0x800) {
        o[0] = (unsigned char) (0xC0 | (cp >> 6));
        o[1] = (unsigned char) (0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (unsigned char) (0xE0 | (cp >> 12));
        o[1] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
        o[2] = (unsigned char) (0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (unsigned char) (0xF0 | (cp >> 18));
    o[1] = (unsigned char) (0x80 | ((cp >> 12) & 0x3F));
    o[2] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
    o[3] = (unsigned char) (0x80 | (cp & 0x3F));
    return 4;
}

static size_t ref_utf16(unsigned cp, unsigned char *o)
{
    unsigned hi, lo;
    if (cp < 0x10000) { o[0] = (unsigned char) (cp & 0xFF); o[1] = (unsigned char) (cp >> 8); return 2; }
    cp -= 0x10000;
    hi = 0xD800 | (cp >> 10);
    lo = 0xDC00 | (cp & 0x3FF);
    o[0] = (unsigned char) (hi & 0xFF); o[1] = (unsigned char) (hi >> 8);
    o[2] = (unsigned char) (lo & 0xFF); o[3] = (unsigned char) (lo >> 8);
    return 4;
}

/* utf8_to_utf16_dx given a text that is the string to be made, or lies in
 * its memory (text.c): three calls no input can cause, only wrong code.
 * Each runs in a child process, which must not survive it. */
static void utf16_into_itself(void)
{
    $DESCRIPTOR_D(w);
    if (tset(&w, "abc")) (void) utf8_to_utf16_dx(&w, &w);
}

static void utf16_from_its_own_bytes(void)
{
    /* another descriptor and the same memory: a view of the middle of the
     * string, as dsc_part makes one */
    $DESCRIPTOR_D(w);
    struct dsc$descriptor part;
    if (tset(&w, "abcdef")) {
        dsc_part(&part, &w, 2, 3);
        (void) utf8_to_utf16_dx(&w, &part);
    }
}

static void utf16_empty_into_itself(void)
{
    /* no byte is shared - there is none -, and it is still one string for
     * the text and for the result */
    $DESCRIPTOR_D(w);
    (void) utf8_to_utf16_dx(&w, &w);
}

static void t_utf16(void)
{
    /* 4096 characters at a time: at most 16384 bytes in either encoding.
     * The UTF-16 stands one byte into its array, at an odd address: the
     * converters read it a byte at a time, and the sanitizer would report a
     * 16-bit load there. */
    static unsigned char u8[4 * 4096], u16raw[4 * 4096 + 2];
    unsigned char *u16 = u16raw + 1;
    static const $DESCRIPTOR(k_keep, "keep");
    $DESCRIPTOR_D(w);
    $DESCRIPTOR_D(back);
    struct dsc$descriptor s;
    struct dsc64$descriptor v;
    unsigned base, cp, bad8 = 0, bad16 = 0;
    size_t n8, n16, i;
    unsigned int st;

    printf("== UTF-8 <-> UTF-16 by the program itself\n");
    for (base = 0; base < 0x110000; base += 4096) {
        n8 = n16 = 0;
        for (cp = base; cp < base + 4096; cp++) {
            if (cp >= 0xD800 && cp <= 0xDFFF) continue;         /* no characters: the halves of a pair */
            n8 += ref_utf8(cp, u8 + n8);
            n16 += ref_utf16(cp, u16 + n16);
        }
        dsc_view(&s, u8, n8);
        st = utf8_to_utf16_dx(&w, &s);
        if (!$VMS_STATUS_SUCCESS(st) || w.dsc$w_length != n16 + 2 || memcmp(w.dsc$a_pointer, u16, n16) != 0 ||
            w.dsc$a_pointer[n16] != 0 || w.dsc$a_pointer[n16 + 1] != 0)
            bad8++;
        dsc64_view(&v, u16, n16);
        st = utf16_to_utf8_dx(&back, &v, 0);
        if (!$VMS_STATUS_SUCCESS(st) || back.dsc$w_length != n8 || memcmp(back.dsc$a_pointer, u8, n8) != 0) bad16++;
    }
    CHECK(bad8 == 0, "utf8_to_utf16_dx: each of the 1 112 064 characters becomes the code units of the reference, "
                     "with a unit of 0 at the end");
    CHECK(bad16 == 0, "utf16_to_utf8_dx: ... and each comes back as the bytes it was (the UTF-16 at an odd address)");

    {
        /* the text in the string that is made: the process ends with a
         * report that says so, and converts nothing */
        static const char k_why[] = "utf8_to_utf16_dx with a text that is the string to be made, or lies in its memory";
        char report[8192];
        int sig;
        dsc_set_fatal_output(NULL);
        sig = fault_child(utf16_into_itself, report, sizeof report);
        CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BUGCHECK, program error at ") != NULL &&
                  strstr(report, "text.c:") != NULL && strstr(report, k_why) != NULL,
              "utf8_to_utf16_dx with one string as text and as result: a program error, the process stops");
        sig = fault_child(utf16_from_its_own_bytes, report, sizeof report);
        CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BUGCHECK") != NULL &&
                  strstr(report, k_why) != NULL,
              "... with a text that is a part of the result's own memory: the same");
        sig = fault_child(utf16_empty_into_itself, report, sizeof report);
        CHECK((sig == SIGILL || sig == SIGTRAP) && strstr(report, "%DSC-F-BUGCHECK") != NULL &&
                  strstr(report, k_why) != NULL,
              "... and with one empty string for both: the same");
    }

    {
        /* what is not UTF-8 is refused, and the destination keeps what it had */
        static const char *const no[] = {
            "\xC0\x80", "\xC1\xBF", "\xE0\x80\x80", "\xE0\x9F\xBF", "\xF0\x80\x80\x80", "\xF0\x8F\xBF\xBF",
            /* (the six above: overlong forms) */
            "\xED\xA0\x80", "\xED\xBF\xBF",                                      /* a surrogate, encoded */
            "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFE", "\xFF",              /* beyond U+10FFFF */
            "\x80", "\xBF", "a\x80z",                                            /* a continuation byte alone */
            "\xC3", "\xE2\x82", "\xF0\x9F\x98", "ab\xC3",                        /* cut off by the end */
            "\xC3\x28", "\xE2\x28\xA1", "\xF0\x9F\x28\x80",                      /* cut off by another character */
        };
        unsigned refused = 0, kept = 0;
        for (i = 0; i < sizeof no / sizeof no[0]; i++) {
            str$copy_dx(&w, &k_keep);
            dsc_view(&s, no[i], strlen(no[i]));
            refused += utf8_to_utf16_dx(&w, &s) == SS$_BADPARAM;
            kept += str$compare_eql(&w, &k_keep) == 0;
        }
        CHECK(refused == sizeof no / sizeof no[0] && kept == refused,
              "utf8_to_utf16_dx: overlong forms, surrogates, values beyond U+10FFFF and sequences cut off are refused "
              "(SS$_BADPARAM), the destination unchanged");
    }
    {
        /* surrogates without their other half: refused, or U+FFFD where the
         * caller asks for it */
        static const unsigned char lone_hi[] = { 0x00, 0xD8 }, lone_lo[] = { 0x00, 0xDC },
            hi_then_a[] = { 0x00, 0xD8, 0x41, 0x00 }, lo_then_hi[] = { 0x00, 0xDC, 0x00, 0xD8 },
            a_then_hi[] = { 0x41, 0x00, 0x3D, 0xD8 }, pair[] = { 0x3D, 0xD8, 0x00, 0xDE }, odd[] = { 0x41, 0x00, 0x42 },
            /* a high half and behind it a unit that is no low half: another
             * high half, and a character from above the surrogates (U+E000,
             * U+FFFF) - "anything from DC00 up" is not a low half */
            hi_then_hi[] = { 0x00, 0xD8, 0x00, 0xD8 }, hi_then_e000[] = { 0x3D, 0xD8, 0x00, 0xE0 },
            hi_then_ffff[] = { 0xFF, 0xDB, 0xFF, 0xFF };
        static const struct { const unsigned char *p; size_t n; const char *lenient; } c[] = {
            { lone_hi, sizeof lone_hi, "\xEF\xBF\xBD" }, { lone_lo, sizeof lone_lo, "\xEF\xBF\xBD" },
            { hi_then_a, sizeof hi_then_a, "\xEF\xBF\xBD" "A" },
            { lo_then_hi, sizeof lo_then_hi, "\xEF\xBF\xBD\xEF\xBF\xBD" },
            { a_then_hi, sizeof a_then_hi, "A\xEF\xBF\xBD" },
            { hi_then_hi, sizeof hi_then_hi, "\xEF\xBF\xBD\xEF\xBF\xBD" },
            { hi_then_e000, sizeof hi_then_e000, "\xEF\xBF\xBD\xEE\x80\x80" },
            { hi_then_ffff, sizeof hi_then_ffff, "\xEF\xBF\xBD\xEF\xBF\xBF" },
        };
        unsigned strict = 0, lenient = 0, kept = 0;
        for (i = 0; i < sizeof c / sizeof c[0]; i++) {
            str$copy_dx(&back, &k_keep);
            dsc64_view(&v, c[i].p, c[i].n);
            strict += utf16_to_utf8_dx(&back, &v, 0) == SS$_BADPARAM;
            kept += str$compare_eql(&back, &k_keep) == 0;
            lenient += $VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&back, &v, 1)) &&
                       back.dsc$w_length == strlen(c[i].lenient) &&
                       memcmp(back.dsc$a_pointer, c[i].lenient, back.dsc$w_length) == 0;
        }
        CHECK(strict == sizeof c / sizeof c[0] && kept == strict,
              "utf16_to_utf8_dx: a surrogate without its other half is refused (SS$_BADPARAM), the destination "
              "unchanged");
        CHECK(lenient == sizeof c / sizeof c[0], "... and with lenient it is U+FFFD, the characters around it kept");
        dsc64_view(&v, pair, sizeof pair);
        CHECK($VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&back, &v, 0)) && back.dsc$w_length == 4 &&
              memcmp(back.dsc$a_pointer, "\xF0\x9F\x98\x80", 4) == 0,
              "a pair is one character of four bytes (U+1F600)");
        dsc64_view(&v, odd, sizeof odd);
        CHECK(utf16_to_utf8_dx(&back, &v, 0) == SS$_BADPARAM && utf16_to_utf8_dx(&back, &v, 1) == SS$_BADPARAM,
              "an odd number of bytes is no UTF-16, lenient or not");
    }
    {
        /* the ends: nothing, and what a string holds at most */
        static unsigned char big[2 * 40000];
        static char as[32767];
        dsc_view(&s, "", 0);
        CHECK($VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w, &s)) && w.dsc$w_length == 2 && w.dsc$a_pointer[0] == 0 &&
              w.dsc$a_pointer[1] == 0, "an empty string is the one unit of 0");
        str$copy_dx(&back, &k_keep);
        dsc64_view(&v, big, 0);
        CHECK($VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&back, &v, 0)) && back.dsc$w_length == 0,
              "no units: an empty string");
        mem_fill(as, 'a', sizeof as);
        dsc_view(&s, as, 32766);
        st = utf8_to_utf16_dx(&w, &s);
        dsc_view(&s, as, 32767);
        CHECK($VMS_STATUS_SUCCESS(st) && w.dsc$w_length == 65534 && utf8_to_utf16_dx(&w, &s) == STR$_STRTOOLON,
              "32766 units and the end fit a string; one more does not (STR$_STRTOOLON)");
        /* U+0800 is three bytes of UTF-8: 21845 of them are 65535 bytes */
        for (i = 0; i < 40000; i++) { big[2 * i] = 0x00; big[2 * i + 1] = 0x08; }
        dsc64_view(&v, big, 2 * 21845);
        st = utf16_to_utf8_dx(&back, &v, 0);
        dsc64_view(&v, big, 2 * 21846);
        CHECK($VMS_STATUS_SUCCESS(st) && back.dsc$w_length == 65535 && utf16_to_utf8_dx(&back, &v, 0) == STR$_STRTOOLON,
              "65535 bytes of UTF-8 fit a string; three more do not (STR$_STRTOOLON)");
        /* a source longer than a string can be: 80000 bytes of UTF-16 that are 40000 of UTF-8 */
        for (i = 0; i < 40000; i++) { big[2 * i] = 'x'; big[2 * i + 1] = 0; }
        dsc64_view(&v, big, sizeof big);
        CHECK($VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&back, &v, 0)) && back.dsc$w_length == 40000 &&
              back.dsc$a_pointer[0] == 'x' && back.dsc$a_pointer[39999] == 'x',
              "UTF-16 of more bytes than a string holds is converted when its UTF-8 fits");
    }
    str$free1_dx(&w);
    str$free1_dx(&back);
}

/* who wrote a paragraph of OneNote, as OneNote shows it (oneauthor.h):
 * the initials of a name and the colour of its bar */
static int initials_are(const char *name, const char *want)
{
    uint8_t out_[ONE_INITIALS_MAX];
    struct dsc64$descriptor nm, out;
    size_t n;
    dsc64_view(&nm, (void *) name, strlen(name));
    dsc64_view(&out, out_, sizeof out_);
    n = one_author_initials(&nm, &out);
    return n == strlen(want) && !memcmp(out_, want, n);
}

static void t_authors(void)
{
    struct dsc64$descriptor a, b;
    unsigned int k, c, seen = 0;
    char name[32];
    printf("== OneNote authors: initials and colour (oneauthor.h)\n");
    CHECK(initials_are("Martin Br\xc3\xbclisauer", "MB"), "\"Martin Brülisauer\": MB");
    CHECK(initials_are("Br\xc3\xbclisauer, Martin", "BM"), "\"Brülisauer, Martin\": BM, the comma parts words");
    CHECK(initials_are("test user", "TU"), "\"test user\": TU, ASCII letters as capitals");
    CHECK(initials_are("Administrator", "A"), "one word: one character");
    CHECK(initials_are("  Anna   Maria  Meier ", "AM"), "the first word's and the last word's, blanks around ignored");
    CHECK(initials_are("\xc3\x96lz \xc3\x89mile", "\xc3\x96\xc3\x89"), "characters of two bytes kept whole");
    CHECK(initials_are("\xe5\xbc\xa0 \xe4\xbc\x9f", "\xe5\xbc\xa0\xe4\xbc\x9f"), "characters of three bytes kept whole");
    CHECK(initials_are("", "") && initials_are(" ,  ", ""), "no word: no initials (shown as Unknown)");
    dsc64_view(&a, (void *) "Test User", 9);
    dsc64_view(&b, (void *) "Test User", 9);
    CHECK(one_author_colour(&a) == one_author_colour(&b) && one_author_colour(&a) < ONE_AUTHOR_COLOURS,
          "a name's colour is the same each time, and one of the style sheet's");
    for (k = 0; k < 64; k++) {
        snprintf(name, sizeof name, "Person %u", k);
        dsc64_view(&a, name, strlen(name));
        c = one_author_colour(&a);
        seen |= 1u << c;
    }
    CHECK(seen == (1u << ONE_AUTHOR_COLOURS) - 1u, "sixty-four names use every colour");
}

/* test platform (posix_plat.c): a played entropy daemon - 1 gives bytes,
 * all 0xA5; 2 gives none; 3 answers one request and then no more; 0 none.
 * How often it has been asked. */
int plat_test_entropyd(int play);

/* 1 if every one of the n bytes at p is 0xA5: the played daemon's */
static int from_daemon(const unsigned char *p, size_t n)
{
    size_t i, same = 0;
    for (i = 0; i < n; i++) same += p[i] == 0xA5;
    return same == n;
}

/* 1 if none of the stretches of 16 bytes at p is the played daemon's: a
 * block of the operating system's generator has no 16 bytes of 0xA5 */
static int from_system(const unsigned char *p, size_t n)
{
    size_t i;
    int ok = 1;
    for (i = 0; i + 16 <= n; i += 16) ok = ok && !from_daemon(p + i, 16);
    return ok;
}

static void t_rnd(void)
{
    static unsigned char a[5000];
    struct dsc$descriptor small, large;
    dsc_view(&small, a, 32);
    dsc_view(&large, a, sizeof a);
    printf("rnd: the entropy daemon first, the operating system's generator behind it\n");
    (void) plat_test_entropyd(1);
    mem_fill(a, 0, sizeof a);
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(1) == 0,
          "before the start: the operating system's generator, and the daemon is not asked");
    rnd_start();
    CHECK(plat_test_entropyd(1) == 1, "the start asks the daemon for the first bytes (the log says who gives them)");
    mem_fill(a, 0, sizeof a);
    CHECK(rnd_bytes(&small) && from_daemon(a, 32) && a[32] == 0 && plat_test_entropyd(1) == 2,
          "32 bytes: the daemon's, and no byte behind the block");
    CHECK(rnd_bytes(&large) && from_daemon(a, sizeof a) && plat_test_entropyd(1) == 4,
          "5000 bytes: the daemon's, in two requests - one gives 4096 at most");
    (void) plat_test_entropyd(3);
    CHECK(rnd_bytes(&large) && from_system(a, sizeof a) && plat_test_entropyd(2) == 6,
          "a daemon that gives the first part and not the second: the whole block from the operating system's "
          "generator, none of it part one and part the other");
    CHECK(rnd_bytes(&small) && from_system(a, 32) && rnd_bytes(&small) && plat_test_entropyd(2) == 6,
          "a daemon that gave none is not asked by the next requests: they do not wait for it");
    plat_test_skew(0, RND_RETRY_FIRST_MS - 1000);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 6, "nor four seconds later");
    plat_test_skew(0, 1001);
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(2) == 7 && rnd_bytes(&small) &&
          plat_test_entropyd(2) == 7,
          "five seconds after it gave none it is asked again - by one request, not by each");
    plat_test_skew(0, RND_RETRY_FIRST_MS + 1);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 7, "it gave none again: five more seconds are not enough now");
    plat_test_skew(0, RND_RETRY_FIRST_MS);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 8, "ten are");
    plat_test_skew(0, 4 * RND_RETRY_FIRST_MS + 1);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 9, "then twenty");
    plat_test_skew(0, 8 * RND_RETRY_FIRST_MS + 1);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 10, "forty");
    plat_test_skew(0, RND_RETRY_MS - 1000);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 10, "and from then on a minute, no longer: not after 59 seconds");
    plat_test_skew(0, 1001);
    CHECK(rnd_bytes(&small) && plat_test_entropyd(2) == 11, "... after 60");
    plat_test_skew(0, RND_RETRY_MS + 1);
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(1) == 12,
          "... and after 60 again, not 120");
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(1) == 12,
          "a daemon that is back is not noticed before its time is over");
    plat_test_skew(0, RND_RETRY_MS + 1);
    CHECK(rnd_bytes(&small) && from_daemon(a, 32) && plat_test_entropyd(1) == 13,
          "then it is asked, gives, and its bytes are used");
    CHECK(rnd_bytes(&small) && from_daemon(a, 32) && rnd_bytes(&small) && plat_test_entropyd(1) == 15,
          "and it is asked by every request again");
    (void) plat_test_entropyd(2);
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(1) == 16,
          "it gives none once more");
    plat_test_skew(0, RND_RETRY_FIRST_MS + 1);
    CHECK(rnd_bytes(&small) && from_daemon(a, 32) && plat_test_entropyd(1) == 17,
          "and is asked five seconds later, not a minute: the wait begins anew with every outage");
    rnd_stop();
    CHECK(rnd_bytes(&small) && from_system(a, 32) && plat_test_entropyd(0) == 17,
          "after the stop: the operating system's generator");
    mem_fill(a, 0, sizeof a);
}

int main(void)
{
    /* The runtime checks the trailer of every block of a zone, but by
     * default only reports damage as a status that hardly a caller looks
     * at. For the tests: verify the whole zone at every allocation and
     * release, and end the process at the first damaged block (tdsc.h
     * says why this, and not AddressSanitizer, watches the product's
     * memory). Read when a zone is created, so it is set before the first
     * one; a value from outside wins. */
    setenv("VRT_VM_CHECK", "full,abort", 0);
    t_ds();
    t_ds64();
    t_utf16();
    t_dsccheck();
    t_dscacc();
    t_segv_report();
    t_text();
    t_stamp();
    t_json();
    t_onenote_host();
    t_json_nested();
    t_url();
    t_warm_size();
    t_blk();
    t_report_limit();
    t_policy();
    t_proof();
    t_viewer();
    t_wframe();
    t_editor();
    t_font();
    t_webfont();
    t_version();
    t_http_get();
    t_token();
    t_sessions();
    t_diag();
    t_uitext();
    t_authors();
    t_rnd();
    /* Each test above frees what it allocated. What a zone still holds
     * now, the code under test has lost: this is the leak check of the
     * product code, which LeakSanitizer cannot do (tdsc.h). */
    printf("== memory\n");
    {
        unsigned long long left = tzones_in_use(NULL);
        CHECK(left == 0, "nothing is left in the zones after all tests");
        if (left) tzones_in_use(stdout);
    }
    printf("\n%d checks, %d failed\n", g_n, g_fail);
    return g_fail != 0;
}
