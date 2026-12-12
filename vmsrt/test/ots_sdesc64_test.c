/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Functional check of OTS$MOVE3/MOVE5 and STR$ANALYZE_SDESC_64, and that the
 * STR$ routines read a 32-bit descriptor as one whatever its padding holds. Plain C
 * harness (libc allowed here); links against libvmsrt_core.a. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "descrip.h"
#include "str$routines.h"
#include "ots$routines.h"
#include "ssdef.h"
#include "strdef.h"
#include "vrt_int.h"      /* vrt$$fill: VMSRT's fill, not the C library's memset */

#define OK(s) (((s) & 1u) != 0)

static struct dsc64$descriptor mk64(const void *p, uint64_t n)
{
    struct dsc64$descriptor d;
    d.dsc64$w_mbo = 1;
    d.dsc64$b_dtype = DSC$K_DTYPE_T;
    d.dsc64$b_class = DSC$K_CLASS_S;
    d.dsc64$l_mbmo = -1;
    d.dsc64$q_length = n;
    d.dsc64$pq_pointer = (char *) p;
    return d;
}

int main(void)
{
    /* ---- OTS$MOVE3: a move well past the 65535-byte word limit ------- */
    size_t big = 1000003;                       /* > 15 word-sized chunks */
    unsigned char *a = malloc(big), *b = malloc(big);
    size_t i;
    for (i = 0; i < big; i++) a[i] = (unsigned char) (i * 2654435761u >> 24);
    vrt$$fill(b, 0xAB, big);
    assert(OK(ots$move3((int) big, a, b)));
    assert(memcmp(a, b, big) == 0);             /* every byte copied      */
    printf("OTS$MOVE3: %zu bytes copied exactly (chunked past 64K)\n", big);

    /* OTS$MOVE3 edge cases */
    assert(ots$move3(0, a, b) == SS$_NORMAL);   /* zero length = no-op    */
    /* ... and nothing to move means the addresses are not looked at: no
     * access violation for a NULL that would not have been used */
    assert(ots$move3(0, NULL, NULL) == SS$_NORMAL);
    assert(!OK(ots$move3(-1, a, b)));           /* negative length error  */
    assert(!OK(ots$move3(5, NULL, b)));         /* bad source address     */

    /* ---- OTS$MOVE5: copy-with-fill, longword lengths ----------------- */
    {
        char pad = '.';
        char dst[32];
        /* source shorter than destination: copy then pad the tail */
        vrt$$fill(dst, '?', sizeof dst);
        assert(OK(ots$move5(3, "abc", &pad, 10, dst)));
        assert(memcmp(dst, "abc.......", 10) == 0);
        /* source longer than destination: truncate to dest length */
        assert(OK(ots$move5(10, "abcdefghij", &pad, 4, dst)));
        assert(memcmp(dst, "abcd", 4) == 0);
        /* pure fill (source length 0) */
        assert(OK(ots$move5(0, NULL, &pad, 5, dst)));
        /* a destination of no bytes: nothing is moved or filled, and the
         * addresses are not looked at */
        assert(ots$move5(0, NULL, &pad, 0, NULL) == SS$_NORMAL);
        assert(ots$move5(5, NULL, &pad, 0, NULL) == SS$_NORMAL);
        assert(memcmp(dst, ".....", 5) == 0);
        printf("OTS$MOVE5: pad, truncate and pure-fill all correct\n");
    }

    /* a fill spanning more than one word-sized chunk */
    {
        char pad = 'Z';
        size_t m = 200000;
        unsigned char *big2 = malloc(m);
        assert(OK(ots$move5(0, NULL, &pad, (int) m, big2)));
        for (i = 0; i < m; i++) assert(big2[i] == 'Z');
        free(big2);
        printf("OTS$MOVE5: %zu-byte fill correct across chunks\n", m);
    }

    /* ---- STR$ANALYZE_SDESC_64: the 64-bit form, said by the routine --- */
    {
        uint64_t len = 0;
        void *ptr = NULL;
        unsigned short dt = 99;

        /* 64-bit descriptor: dtype 1, full quadword length past 64K */
        size_t n = 300000;
        char *buf = malloc(n);
        struct dsc64$descriptor d64 = mk64(buf, n);
        assert(OK(str$analyze_sdesc_64(&d64, &len, &ptr, &dt)));
        assert(dt == 1 && len == n && ptr == (void *) buf);
        /* descriptor-type is optional: NULL must be accepted */
        assert(OK(str$analyze_sdesc_64(&d64, &len, &ptr, NULL)));
        /* a null pointer with the length 0 reads as an empty string */
        d64 = mk64(NULL, 0);
        assert(OK(str$analyze_sdesc_64(&d64, &len, &ptr, NULL)) && len == 0 && ptr != NULL);
        /* Memory without the two marks, a class this routine does not read,
         * no descriptor: program errors, which end the process with a
         * report - the core test runs them in a child (vrt_core_test.c,
         * test_program_errors). */
        free(buf);
        printf("STR$ANALYZE_SDESC_64: 64-bit (dt=1, len=%llu)\n", (unsigned long long) n);
    }

    /* ---- a 32-bit descriptor is read as one, whatever its padding holds --
     * On this port offset 4 of a 32-bit descriptor is compiler padding,
     * where OpenVMS has the pointer and the 64-bit form its MBMO longword
     * of -1. A one-character string whose padding holds -1 looked like a
     * 64-bit descriptor to a routine that told the forms apart by MBO and
     * MBMO: its pointer was taken for a length and eight bytes behind it
     * for its pointer. The padding is written here on purpose - it is what
     * a 64-bit descriptor leaves in a stack slot it used before - and every
     * STR$ routine must still read the one character. */
    {
        union {
            struct dsc$descriptor d;
            unsigned char raw[sizeof(struct dsc$descriptor)];
        } u;
        char one[1] = { 'x' };
        $DESCRIPTOR_D(dst);
        $DESCRIPTOR(x, "x");
        unsigned short n16 = 0;
        char *p16 = NULL;
        int start = 1;
        vrt$$fill(u.raw, 0xFF, sizeof u.raw);      /* padding: FF FF FF FF */
        u.d.dsc$w_length = 1;
        u.d.dsc$b_dtype = DSC$K_DTYPE_T;
        u.d.dsc$b_class = DSC$K_CLASS_S;
        u.d.dsc$a_pointer = one;
        /* the two marks of the 64-bit form ARE there - a length word of 1
         * and -1 in the four bytes after the class: the hazard. (Looked at
         * as bytes: $IS_DESC64 reads through the 64-bit type, which the
         * compiler rightly calls larger than this object.) */
        assert(u.raw[0] == 1 && u.raw[1] == 0 && u.raw[4] == 0xFF && u.raw[5] == 0xFF &&
               u.raw[6] == 0xFF && u.raw[7] == 0xFF);
        assert(OK(str$analyze_sdesc(&u.d, &n16, &p16)) && n16 == 1 && p16 == one);
        assert(OK(str$copy_dx(&dst, &u.d)) && dst.dsc$w_length == 1 && dst.dsc$a_pointer[0] == 'x');
        assert(str$compare_eql(&u.d, &x) == 0);
        assert(str$position(&u.d, &x, &start) == 1);
        str$free1_dx(&dst);
        printf("a 1-byte 32-bit descriptor with -1 in its padding is read as a 32-bit descriptor\n");
    }

    free(a);
    free(b);
    printf("\nALL CHECKS PASSED\n");
    return 0;
}
