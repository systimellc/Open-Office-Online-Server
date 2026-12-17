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
 * aes_x64.c - AES encryption and decryption, CBC, and the GHASH
 * multiplication of GCM on the processor's own instructions (x64: AES-NI,
 * PCLMULQDQ, SSSE3). cr_init
 * chooses this path when CPUID reports all three (cr_cpu_aes) and tests it
 * against published vectors before anything else runs on it; the whole
 * test suite runs on this path and on the portable one.
 *
 * Why these instructions may be used where tables may not: AESENC and
 * AESENCLAST compute a round in the processor's own circuit, PCLMULQDQ a
 * carry-less product, in a time that does not depend on the operands and
 * without a memory access the operands choose (Intel, "Advanced Encryption
 * Standard (AES) New Instructions Set", 2010, and "Intel Carry-Less
 * Multiplication Instruction and its Usage for Computing the GCM Mode",
 * 2014). They are compiler intrinsics, not a library.
 *
 * The instructions take addresses. This file is the one place that gets
 * an address from a descriptor - through cr_addr and cr_daddr, which check
 * the range first - and hands it to an intrinsic; check_crypto_mem.py
 * refuses those two calls anywhere else. Every load and store here lies
 * inside a range checked just before it (16 bytes, or the 64 of a batch);
 * the last partial block of a message is read and written a byte at a time
 * through the primitives, never as a 16-byte access past the end of the
 * caller's string.
 *
 * The round keys are the key schedule of FIPS 197, 5.2, as bytes (the AES
 * context's AF_RKB): AESENC takes the round key in that byte order. They
 * are loaded into fifteen registers once per call. AESDEC implements the
 * equivalent inverse cipher of FIPS 197, 5.3.5, whose round keys are the
 * schedule in reverse with InvMixColumns applied to all but the first and
 * the last (AESIMC); aesx_decrypt_keys makes them once per key, into the
 * context's AF_DKB.
 *
 * GHASH: Y and H are held as in gcm.c, two quadwords read big-endian from
 * the block. Loaded into a register as (high, low) - _mm_set_epi64x(high,
 * low) - that is exactly the byte-reversed block, the form in which Intel's
 * paper (Algorithm 5, gfmul) multiplies: a block from the caller is
 * byte-reversed with PSHUFB, and the product comes back in the same form.
 */
#include "cr_int.h"

#if defined(__x86_64__) || defined(_M_X64)

/* the three headers directly: in MSVC mode (ClangCL) <immintrin.h> leaves
 * out the AES and carry-less multiply intrinsics unless the whole file is
 * compiled for them, and only the functions below may use them */
#include <emmintrin.h>   /* SSE2: loads, stores, xor, shifts        */
#include <tmmintrin.h>   /* SSSE3: PSHUFB                          */
#include <wmmintrin.h>   /* AES-NI and PCLMULQDQ                   */

/* the instructions of this file for the functions that use them, so that
 * the rest of the library is compiled for the plain x64 instruction set */
#define CRX __attribute__((target("aes,pclmul,ssse3")))

/* the round keys of one call: fifteen registers, k0 .. k14 (a 128-bit key
 * uses k0 .. k10; the rest are loaded from the schedule array all the same,
 * whose 240 bytes hold all fifteen) */
#define LOAD_KEYS(rkb)                                                                      \
    __m128i k0 = KEY(rkb, 0), k1 = KEY(rkb, 1), k2 = KEY(rkb, 2), k3 = KEY(rkb, 3);           \
    __m128i k4 = KEY(rkb, 4), k5 = KEY(rkb, 5), k6 = KEY(rkb, 6), k7 = KEY(rkb, 7);           \
    __m128i k8 = KEY(rkb, 8), k9 = KEY(rkb, 9), k10 = KEY(rkb, 10), k11 = KEY(rkb, 11);       \
    __m128i k12 = KEY(rkb, 12), k13 = KEY(rkb, 13), k14 = KEY(rkb, 14)
#define KEY(rkb, r) _mm_loadu_si128((const __m128i *) (const void *) cr_addr((rkb), 16u * (r), 16))

/* one round on four blocks at once, so that the processor's AES unit has
 * four independent operations in flight */
#define ROUND4(k)                                                                           \
    do {                                                                                    \
        a = _mm_aesenc_si128(a, (k));                                                       \
        b = _mm_aesenc_si128(b, (k));                                                       \
        c = _mm_aesenc_si128(c, (k));                                                       \
        d = _mm_aesenc_si128(d, (k));                                                       \
    } while (0)
#define LAST4(k)                                                                            \
    do {                                                                                    \
        a = _mm_aesenclast_si128(a, (k));                                                   \
        b = _mm_aesenclast_si128(b, (k));                                                   \
        c = _mm_aesenclast_si128(c, (k));                                                   \
        d = _mm_aesenclast_si128(d, (k));                                                   \
    } while (0)

/* FIPS 197, 5.1, on the four blocks a, b, c, d: AddRoundKey with k0, nr - 1
 * full rounds (AESENC), the last round without MixColumns (AESENCLAST) */
#define ENCRYPT4(nr)                                                                        \
    do {                                                                                    \
        a = _mm_xor_si128(a, k0);                                                           \
        b = _mm_xor_si128(b, k0);                                                           \
        c = _mm_xor_si128(c, k0);                                                           \
        d = _mm_xor_si128(d, k0);                                                           \
        ROUND4(k1); ROUND4(k2); ROUND4(k3); ROUND4(k4); ROUND4(k5);                         \
        ROUND4(k6); ROUND4(k7); ROUND4(k8); ROUND4(k9);                                     \
        if ((nr) == 10) {                                                                   \
            LAST4(k10);                                                                     \
        } else if ((nr) == 12) {                                                            \
            ROUND4(k10); ROUND4(k11);                                                       \
            LAST4(k12);                                                                     \
        } else {                                                                            \
            ROUND4(k10); ROUND4(k11); ROUND4(k12); ROUND4(k13);                             \
            LAST4(k14);                                                                     \
        }                                                                                   \
    } while (0)

/* one block, in a alone: CBC encryption, whose blocks depend on each
 * other, has no second block to keep the AES unit busy with */
#define ENCRYPT1(nr)                                                                        \
    do {                                                                                    \
        a = _mm_xor_si128(a, k0);                                                           \
        a = _mm_aesenc_si128(a, k1); a = _mm_aesenc_si128(a, k2); a = _mm_aesenc_si128(a, k3);   \
        a = _mm_aesenc_si128(a, k4); a = _mm_aesenc_si128(a, k5); a = _mm_aesenc_si128(a, k6);   \
        a = _mm_aesenc_si128(a, k7); a = _mm_aesenc_si128(a, k8); a = _mm_aesenc_si128(a, k9);   \
        if ((nr) == 10) {                                                                   \
            a = _mm_aesenclast_si128(a, k10);                                               \
        } else if ((nr) == 12) {                                                            \
            a = _mm_aesenc_si128(a, k10); a = _mm_aesenc_si128(a, k11);                     \
            a = _mm_aesenclast_si128(a, k12);                                               \
        } else {                                                                            \
            a = _mm_aesenc_si128(a, k10); a = _mm_aesenc_si128(a, k11);                     \
            a = _mm_aesenc_si128(a, k12); a = _mm_aesenc_si128(a, k13);                     \
            a = _mm_aesenclast_si128(a, k14);                                               \
        }                                                                                   \
    } while (0)

/* decryption: the same shape with AESDEC and AESDECLAST, k0 .. k14 loaded
 * from the decryption round keys (aesx_decrypt_keys) */
#define DROUND4(k)                                                                          \
    do {                                                                                    \
        a = _mm_aesdec_si128(a, (k));                                                       \
        b = _mm_aesdec_si128(b, (k));                                                       \
        c = _mm_aesdec_si128(c, (k));                                                       \
        d = _mm_aesdec_si128(d, (k));                                                       \
    } while (0)
#define DLAST4(k)                                                                           \
    do {                                                                                    \
        a = _mm_aesdeclast_si128(a, (k));                                                   \
        b = _mm_aesdeclast_si128(b, (k));                                                   \
        c = _mm_aesdeclast_si128(c, (k));                                                   \
        d = _mm_aesdeclast_si128(d, (k));                                                   \
    } while (0)
#define DECRYPT4(nr)                                                                        \
    do {                                                                                    \
        a = _mm_xor_si128(a, k0);                                                           \
        b = _mm_xor_si128(b, k0);                                                           \
        c = _mm_xor_si128(c, k0);                                                           \
        d = _mm_xor_si128(d, k0);                                                           \
        DROUND4(k1); DROUND4(k2); DROUND4(k3); DROUND4(k4); DROUND4(k5);                    \
        DROUND4(k6); DROUND4(k7); DROUND4(k8); DROUND4(k9);                                 \
        if ((nr) == 10) {                                                                   \
            DLAST4(k10);                                                                    \
        } else if ((nr) == 12) {                                                            \
            DROUND4(k10); DROUND4(k11);                                                     \
            DLAST4(k12);                                                                    \
        } else {                                                                            \
            DROUND4(k10); DROUND4(k11); DROUND4(k12); DROUND4(k13);                         \
            DLAST4(k14);                                                                    \
        }                                                                                   \
    } while (0)
#define DECRYPT1(nr)                                                                        \
    do {                                                                                    \
        a = _mm_xor_si128(a, k0);                                                           \
        a = _mm_aesdec_si128(a, k1); a = _mm_aesdec_si128(a, k2); a = _mm_aesdec_si128(a, k3);   \
        a = _mm_aesdec_si128(a, k4); a = _mm_aesdec_si128(a, k5); a = _mm_aesdec_si128(a, k6);   \
        a = _mm_aesdec_si128(a, k7); a = _mm_aesdec_si128(a, k8); a = _mm_aesdec_si128(a, k9);   \
        if ((nr) == 10) {                                                                   \
            a = _mm_aesdeclast_si128(a, k10);                                               \
        } else if ((nr) == 12) {                                                            \
            a = _mm_aesdec_si128(a, k10); a = _mm_aesdec_si128(a, k11);                     \
            a = _mm_aesdeclast_si128(a, k12);                                               \
        } else {                                                                            \
            a = _mm_aesdec_si128(a, k10); a = _mm_aesdec_si128(a, k11);                     \
            a = _mm_aesdec_si128(a, k12); a = _mm_aesdec_si128(a, k13);                     \
            a = _mm_aesdeclast_si128(a, k14);                                               \
        }                                                                                   \
    } while (0)

/* a 16-byte load from or store to an address the primitives have checked */
#define LD(p)     _mm_loadu_si128((const __m128i *) (const void *) (p))
#define ST(p, x)  _mm_storeu_si128((__m128i *) (void *) (p), (x))

/*
* Function: bswap128
*
* Description: x with its 16 bytes in reverse order (PSHUFB with the indices 15
*              .. 0): a counter block or a GHASH block between its order in
*              memory and the order its arithmetic needs.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          __m128i   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX static inline __m128i bswap128(__m128i x)
{
    return _mm_shuffle_epi8(x, _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}

/*
* Function: gfmul
*
* Description: a * b in GF(2^128), GCM's field, both in the byte-reversed form,
*              the result in the same form - Intel's gfmul (the carry-less
*              multiplication paper, Algorithm 5, as its figure gives it): four
*              64-bit carry-less products for the 256-bit product, a shift left
*              by one bit for GCM's reflected bit order, and the reduction
*              modulo x^128 + x^7 + x^2 + x + 1 by shifts and xors.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          __m128i   -               IN
*       b          __m128i   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX static inline __m128i gfmul(__m128i a, __m128i b)
{
    __m128i tmp2, tmp3, tmp4, tmp5, tmp6, tmp7, tmp8, tmp9;
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    tmp3 = _mm_xor_si128(tmp3, tmp5);
    tmp6 = _mm_xor_si128(tmp6, tmp4);             /* tmp6:tmp3 = the 256-bit product */
    tmp7 = _mm_srli_epi32(tmp3, 31);
    tmp8 = _mm_srli_epi32(tmp6, 31);
    tmp3 = _mm_slli_epi32(tmp3, 1);
    tmp6 = _mm_slli_epi32(tmp6, 1);
    tmp9 = _mm_srli_si128(tmp7, 12);
    tmp8 = _mm_slli_si128(tmp8, 4);
    tmp7 = _mm_slli_si128(tmp7, 4);
    tmp3 = _mm_or_si128(tmp3, tmp7);
    tmp6 = _mm_or_si128(tmp6, tmp8);
    tmp6 = _mm_or_si128(tmp6, tmp9);              /* shifted left by one bit     */
    tmp7 = _mm_slli_epi32(tmp3, 31);
    tmp8 = _mm_slli_epi32(tmp3, 30);
    tmp9 = _mm_slli_epi32(tmp3, 25);
    tmp7 = _mm_xor_si128(tmp7, tmp8);
    tmp7 = _mm_xor_si128(tmp7, tmp9);
    tmp8 = _mm_srli_si128(tmp7, 4);
    tmp7 = _mm_slli_si128(tmp7, 12);
    tmp3 = _mm_xor_si128(tmp3, tmp7);             /* first phase of the reduction */
    tmp2 = _mm_srli_epi32(tmp3, 1);
    tmp4 = _mm_srli_epi32(tmp3, 2);
    tmp5 = _mm_srli_epi32(tmp3, 7);
    tmp2 = _mm_xor_si128(tmp2, tmp4);
    tmp2 = _mm_xor_si128(tmp2, tmp5);
    tmp2 = _mm_xor_si128(tmp2, tmp8);
    tmp3 = _mm_xor_si128(tmp3, tmp2);             /* second phase                 */
    return _mm_xor_si128(tmp6, tmp3);
}

/*
* Function: aesx_encrypt_batch
*
* Description: Encrypts the four blocks of io (64 bytes) in place with the
*              round keys rkb and nr rounds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_encrypt_batch(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *io)
{
    LOAD_KEYS(rkb);
    unsigned char *p = cr_addr(io, 0, 64);
    __m128i a = _mm_loadu_si128((const __m128i *) (const void *) p);
    __m128i b = _mm_loadu_si128((const __m128i *) (const void *) (p + 16));
    __m128i c = _mm_loadu_si128((const __m128i *) (const void *) (p + 32));
    __m128i d = _mm_loadu_si128((const __m128i *) (const void *) (p + 48));
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    ENCRYPT4(nr);
    _mm_storeu_si128((__m128i *) (void *) p, a);
    _mm_storeu_si128((__m128i *) (void *) (p + 16), b);
    _mm_storeu_si128((__m128i *) (void *) (p + 32), c);
    _mm_storeu_si128((__m128i *) (void *) (p + 48), d);
}

/*
* Function: aesx_gctr
*
* Description: GCTR (SP 800-38D, 6.5) from inc32(j0): in xored with the key
*              stream into out (the same length; it may be the same string).
*              The counter block is kept byte-reversed, so that its last four
*              bytes, a big-endian number, are the low 32-bit lane as a number:
*              adding 1 to that lane alone (PADDD) is inc32 exactly, the
*              wrap-around modulo 2^32 included. Four blocks per pass while 64
*              bytes are left, then single blocks, then the last partial block
*              byte by byte.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       j0         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_gctr(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *j0,
                   const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    LOAD_KEYS(rkb);
    uint64_t len = cr_dspan(in, 0, 0), off = 0, i, lo, hi;
    const __m128i one = _mm_set_epi32(0, 0, 0, 1);
    __m128i ctr = bswap128(_mm_loadu_si128((const __m128i *) (const void *) cr_addr(j0, 0, 16)));
    __m128i a, b, c, d;
    const unsigned char *s;
    unsigned char *t;
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != len, "GCTR output not of the input's length");
    while (len - off >= 64) {
        ctr = _mm_add_epi32(ctr, one);
        a = bswap128(ctr);
        ctr = _mm_add_epi32(ctr, one);
        b = bswap128(ctr);
        ctr = _mm_add_epi32(ctr, one);
        c = bswap128(ctr);
        ctr = _mm_add_epi32(ctr, one);
        d = bswap128(ctr);
        ENCRYPT4(nr);
        s = cr_daddr(in, off, 64);
        t = cr_daddr(out, off, 64);
        a = _mm_xor_si128(a, _mm_loadu_si128((const __m128i *) (const void *) s));
        b = _mm_xor_si128(b, _mm_loadu_si128((const __m128i *) (const void *) (s + 16)));
        c = _mm_xor_si128(c, _mm_loadu_si128((const __m128i *) (const void *) (s + 32)));
        d = _mm_xor_si128(d, _mm_loadu_si128((const __m128i *) (const void *) (s + 48)));
        _mm_storeu_si128((__m128i *) (void *) t, a);
        _mm_storeu_si128((__m128i *) (void *) (t + 16), b);
        _mm_storeu_si128((__m128i *) (void *) (t + 32), c);
        _mm_storeu_si128((__m128i *) (void *) (t + 48), d);
        off += 64;
    }
    while (off < len) {
        /* one block, encrypted in lane a; b, c, d carry copies and are not used */
        ctr = _mm_add_epi32(ctr, one);
        a = bswap128(ctr);
        b = a;
        c = a;
        d = a;
        ENCRYPT4(nr);
        if (len - off >= 16) {
            s = cr_daddr(in, off, 16);
            t = cr_daddr(out, off, 16);
            _mm_storeu_si128((__m128i *) (void *) t, _mm_xor_si128(a, _mm_loadu_si128((const __m128i *) (const void *) s)));
            off += 16;
        } else {
            /* the key stream's bytes in memory order: byte i of the register
             * is byte i of the low quadword (i < 8) or of the high one */
            lo = (uint64_t) _mm_cvtsi128_si64(a);
            hi = (uint64_t) _mm_cvtsi128_si64(_mm_unpackhi_epi64(a, a));
            for (i = 0; off + i < len; i++) {
                cr_dbs(out, off + i, cr_db(in, off + i) ^ (unsigned int) ((i < 8 ? lo >> (8 * i) : hi >> (8 * (i - 8))) & 0xffu));
            }
            off = len;
        }
    }
}

/*
* Function: aesx_ghash
*
* Description: GHASH over the bytes of data, padded with zeros to whole blocks,
*              into Y of hy (H in elements 0 and 1, Y in 2 and 3, each as high
*              and low quadword). Whole blocks are loaded from the caller's
*              string and byte-reversed; the last partial block is composed
*              from its bytes into the same two numbers, the missing bytes
*              zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       hy         dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_ghash(const struct dsc$descriptor_a *hy, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    uint64_t len = cr_dspan(data, 0, 0), off = 0, i, hi, lo, v;
    __m128i h = _mm_set_epi64x((long long) cr_q(hy, 0), (long long) cr_q(hy, 1));
    __m128i y = _mm_set_epi64x((long long) cr_q(hy, 2), (long long) cr_q(hy, 3));
    __m128i x;
    while (len - off >= 16) {
        x = bswap128(_mm_loadu_si128((const __m128i *) (const void *) cr_daddr(data, off, 16)));
        y = gfmul(_mm_xor_si128(y, x), h);
        off += 16;
    }
    if (off < len) {
        hi = 0;
        lo = 0;
        for (i = 0; off + i < len; i++) {
            v = cr_db(data, off + i);
            if (i < 8) {
                hi |= v << (56 - 8 * i);
            } else {
                lo |= v << (56 - 8 * (i - 8));
            }
        }
        y = gfmul(_mm_xor_si128(y, _mm_set_epi64x((long long) hi, (long long) lo)), h);
    }
    cr_qs(hy, 2, (uint64_t) _mm_cvtsi128_si64(_mm_unpackhi_epi64(y, y)));
    cr_qs(hy, 3, (uint64_t) _mm_cvtsi128_si64(y));
}

/*
* Function: aesx_decrypt_keys
*
* Description: The round keys of the equivalent inverse cipher (FIPS 197,
*              5.3.5) into dkb, from the key schedule rkb of nr rounds: dkb key
*              0 is schedule key nr, dkb key i is InvMixColumns (AESIMC) of
*              schedule key nr - i for i = 1 .. nr - 1, dkb key nr is schedule
*              key 0. A round of InvCipher adds the round key and then applies
*              InvMixColumns; AESDEC applies InvMixColumns and then adds the
*              key. InvMixColumns is linear - InvMixColumns(s xor k) =
*              InvMixColumns(s) xor InvMixColumns(k) - so the keys of the
*              middle rounds go through it once here to make up for the order.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       dkb        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_decrypt_keys(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *dkb)
{
    unsigned int i;
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    ST(cr_addr(dkb, 0, 16), KEY(rkb, nr));
    for (i = 1; i < nr; i++) ST(cr_addr(dkb, 16u * i, 16), _mm_aesimc_si128(KEY(rkb, nr - i)));
    ST(cr_addr(dkb, 16u * nr, 16), KEY(rkb, 0));
}

/*
* Function: aesx_decrypt_batch
*
* Description: Decrypts the four blocks of io (64 bytes) in place with the
*              decryption round keys dkb and nr rounds.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_decrypt_batch(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *io)
{
    LOAD_KEYS(dkb);
    unsigned char *p = cr_addr(io, 0, 64);
    __m128i a = LD(p), b = LD(p + 16), c = LD(p + 32), d = LD(p + 48);
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    DECRYPT4(nr);
    ST(p, a);
    ST(p + 16, b);
    ST(p + 32, c);
    ST(p + 48, d);
}

/*
* Function: aesx_cbc_encrypt
*
* Description: CBC encryption (SP 800-38A, 6.2) of in into out (the same
*              length, whole blocks; it may be the same string), with the round
*              keys rkb of nr rounds, from the chaining value in cv (16 bytes:
*              the IV), which is left holding the last ciphertext block. One
*              block after the other: C_j = CIPH(P_j xor C_(j-1)), each block
*              read before its own output is written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       cv         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_cbc_encrypt(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                          const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    LOAD_KEYS(rkb);
    uint64_t len = cr_dspan(in, 0, 0), off;
    __m128i a = LD(cr_addr(cv, 0, 16));
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    PROGRAM_ERROR_IF(len % 16 != 0 || cr_dspan(out, 0, 0) != len, "CBC not in whole blocks, or output not of the input's length");
    for (off = 0; off < len; off += 16) {
        a = _mm_xor_si128(a, LD(cr_daddr(in, off, 16)));
        ENCRYPT1(nr);
        ST(cr_daddr(out, off, 16), a);
    }
    ST(cr_addr(cv, 0, 16), a);
}

/*
* Function: aesx_cbc_decrypt
*
* Description: CBC decryption (SP 800-38A, 6.2) of in into out (the same
*              length, whole blocks; it may be the same string), with the
*              decryption round keys dkb of nr rounds, from the chaining value
*              in cv (the IV), which is left holding the last ciphertext block:
*              P_j = CIPH^-1(C_j) xor C_(j-1). The blocks do not depend on each
*              other's results, so four are decrypted at once. The ciphertext
*              blocks are loaded into registers before anything is stored, and
*              the chaining takes them from there: in place, the caller's copy
*              is overwritten, the registers are not.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       cv         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
CRX void aesx_cbc_decrypt(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                          const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    LOAD_KEYS(dkb);
    uint64_t len = cr_dspan(in, 0, 0), off = 0;
    __m128i prev = LD(cr_addr(cv, 0, 16)), a, b, c, d, c0, c1, c2, c3;
    const unsigned char *s;
    unsigned char *t;
    PROGRAM_ERROR_IF(nr != 10 && nr != 12 && nr != 14, "AES with a number of rounds FIPS 197 does not have");
    PROGRAM_ERROR_IF(len % 16 != 0 || cr_dspan(out, 0, 0) != len, "CBC not in whole blocks, or output not of the input's length");
    while (len - off >= 64) {
        s = cr_daddr(in, off, 64);
        c0 = LD(s);
        c1 = LD(s + 16);
        c2 = LD(s + 32);
        c3 = LD(s + 48);
        a = c0;
        b = c1;
        c = c2;
        d = c3;
        DECRYPT4(nr);
        t = cr_daddr(out, off, 64);
        ST(t, _mm_xor_si128(a, prev));
        ST(t + 16, _mm_xor_si128(b, c0));
        ST(t + 32, _mm_xor_si128(c, c1));
        ST(t + 48, _mm_xor_si128(d, c2));
        prev = c3;
        off += 64;
    }
    while (off < len) {
        c0 = LD(cr_daddr(in, off, 16));
        a = c0;
        DECRYPT1(nr);
        ST(cr_daddr(out, off, 16), _mm_xor_si128(a, prev));
        prev = c0;
        off += 16;
    }
    ST(cr_addr(cv, 0, 16), prev);
}

#else

/* No such instructions on this processor: cr_cpu_aes reports 0, cr_init
 * keeps the portable code, and these are never called. A call is a program
 * error. (The instructions of ARMv8 come with their own file, once they can
 * be tested on ARM.) */

/*
* Function: aesx_encrypt_batch
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_encrypt_batch(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *io)
{
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

/*
* Function: aesx_gctr
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       j0         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_gctr(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *j0,
               const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

/*
* Function: aesx_ghash
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       hy         dsc$descriptor_a *  const           IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New (the base library's cryptography)
*   2026-12-16  Bruli       Claude       Contexts as arrays with descriptors; the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_ghash(const struct dsc$descriptor_a *hy, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    PROGRAM_ERROR_IF(1, "carry-less multiplication used on a processor without it");
}

/*
* Function: aesx_decrypt_keys
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       dkb        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_decrypt_keys(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *dkb)
{
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

/*
* Function: aesx_decrypt_batch
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       io         dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_decrypt_batch(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *io)
{
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

/*
* Function: aesx_cbc_encrypt
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       cv         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_cbc_encrypt(const struct dsc$descriptor_a *rkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                      const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

/*
* Function: aesx_cbc_decrypt
*
* Description: Not on this processor: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dkb        dsc$descriptor_a *  const           IN
*       nr         unsigned int        -               IN
*       cv         dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC on the processor's instructions
*
* Copyright: (C) Bruli, 2026
*
*/
void aesx_cbc_decrypt(const struct dsc$descriptor_a *dkb, unsigned int nr, const struct dsc$descriptor_a *cv,
                      const struct dsc64$descriptor *in, const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    PROGRAM_ERROR_IF(1, "AES instructions used on a processor without them");
}

#endif
