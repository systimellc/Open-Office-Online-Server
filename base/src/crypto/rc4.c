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
 * rc4.c - RC4: the key schedule and the stream, with every access at a
 * secret index going over the whole table (rc4.h says why).
 *
 *   key schedule:  S[k] = k; j = 0;
 *                  for i = 0 .. 255: j = j + S[i] + key[i mod len]; swap S[i], S[j]
 *   stream:        i = i + 1; j = j + S[i]; swap S[i], S[j];
 *                  out = in xor S[S[i] + S[j]]          (all modulo 256)
 *
 * i is public - it only counts - so S[i] is read and written directly. j
 * and S[i] + S[j] depend on the key: there the table is read, and for the
 * swap rewritten, entry by entry, and masks pick the one entry meant. The
 * table is held as 32 quadwords of 8 entries each (entry k in bits
 * 8 (k mod 8) .. of quadword k / 8), so that a pass is 32 reads (and 32
 * writes) instead of 256. A mask is made by arithmetic, never by a
 * comparison the compiler could turn into a branch, and the shifts by a
 * secret amount are the processors' shift instructions, whose time does
 * not depend on the amount. The masks pass cr_barrier, so that the
 * optimiser cannot turn them back into branches; ct_test.c checks the
 * compiled code under Valgrind.
 *
 * The context (cr.h) is a set of arrays in the crypto zone:
 *
 *   RF_S   quadwords: the table, 8 entries to a quadword
 *   RF_IJ  longwords: i, j
 */
#include "rc4.h"
#include "cr_int.h"

#define RF_S  1
#define RF_IJ 2

#define S_WORDS 32

static const unsigned int k_rc4_layout[] = {
    DSC$K_DTYPE_QU, S_WORDS, 0,               /* RF_S  */
    DSC$K_DTYPE_LU, 2, 0                      /* RF_IJ */
};
CR$TABLE(k_rc4_lay, DSC$K_DTYPE_LU, 4, k_rc4_layout);

/*
* Function: mask_eq
*
* Description: All ones if a and b are equal, else zero - by arithmetic, no
*              branch: d | -d has its top bit set exactly when d is not zero.
*              The result goes through cr_barrier: a compiler that knows it is
*              a mask makes branches of its selections (clang -O3 did).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint64_t  -               IN
*       b          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t mask_eq(uint64_t a, uint64_t b)
{
    uint64_t d = a ^ b;
    return cr_barrier(((d | (0u - d)) >> 63) - 1u);
}

/*
* Function: get_pub
*
* Description: Entry k of the table at a public index.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc$descriptor_a *  const           IN
*       k          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int get_pub(const struct dsc$descriptor_a *s, unsigned int k)
{
    return (unsigned int) (cr_q(s, k >> 3) >> (8 * (k & 7u))) & 0xffu;
}

/*
* Function: set_pub
*
* Description: Entry k of the table set to v, at a public index.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc$descriptor_a *  const           IN
*       k          unsigned int        -               IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_pub(const struct dsc$descriptor_a *s, unsigned int k, unsigned int v)
{
    unsigned int sh = 8 * (k & 7u);
    uint64_t q = cr_q(s, k >> 3);
    cr_qs(s, k >> 3, (q & ~((uint64_t) 0xff << sh)) | ((uint64_t) v << sh));
}

/*
* Function: get_secret
*
* Description: Entry k of the table at a secret index: every quadword read, the
*              one holding k picked by a mask.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc$descriptor_a *  const           IN
*       k          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int get_secret(const struct dsc$descriptor_a *s, unsigned int k)
{
    uint64_t got = 0;
    unsigned int w;
    for (w = 0; w < S_WORDS; w++) got |= cr_q(s, w) & mask_eq(w, k >> 3);
    return (unsigned int) (got >> (8 * (k & 7u))) & 0xffu;
}

/*
* Function: swap_secret
*
* Description: Entry k of the table at a secret index set to v, its old value
*              returned: every quadword read and written again, the one holding
*              k changed under a mask.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc$descriptor_a *  const           IN
*       k          unsigned int        -               IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int swap_secret(const struct dsc$descriptor_a *s, unsigned int k, unsigned int v)
{
    unsigned int sh = 8 * (k & 7u), w;
    uint64_t byte = (uint64_t) 0xff << sh, nv = (uint64_t) v << sh, got = 0, q, m;
    for (w = 0; w < S_WORDS; w++) {
        q = cr_q(s, w);
        m = mask_eq(w, k >> 3);
        got |= q & m;
        cr_qs(s, w, (q & ~(byte & m)) | (nv & m));
    }
    return (unsigned int) (got >> sh) & 0xffu;
}

/*
* Function: rc4_rekey
*
* Description: A new stream (rc4.h): the key schedule on the table, i and j
*              zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
void rc4_rekey(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    const struct dsc$descriptor_a *s = cr_fld(ctx, BLK$K_RC4, RF_S);
    const struct dsc$descriptor_a *ij = cr_fld(ctx, BLK$K_RC4, RF_IJ);
    struct dsc64$descriptor k;
    unsigned int kl = key->dsc$w_length, i, j = 0, si, b;
    uint64_t q;
    PROGRAM_ERROR_IF(kl < 1 || kl > RC4_MAXKEY, "RC4 key not of 1 .. 256 bytes");
    dsc64_of(&k, key);
    for (i = 0; i < S_WORDS; i++) {
        q = 0;
        for (b = 0; b < 8; b++) q |= (uint64_t) (8 * i + b) << (8 * b);
        cr_qs(s, i, q);
    }
    for (i = 0; i < 256; i++) {
        si = get_pub(s, i);
        j = (j + si + cr_db(&k, i % kl)) & 0xffu;
        set_pub(s, i, swap_secret(s, j, si));
    }
    cr_ls(ij, 0, 0);
    cr_ls(ij, 1, 0);
}

/*
* Function: rc4_new
*
* Description: A new context and its first stream (rc4.h).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       key        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rc4_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key)
{
    DSC_IN(key);
    unsigned int st;
    PROGRAM_ERROR_IF(key->dsc$w_length < 1 || key->dsc$w_length > RC4_MAXKEY, "RC4 key not of 1 .. 256 bytes");
    st = cr_ctx_new(ctx, BLK$K_RC4, &k_rc4_lay);
    if ($VMS_STATUS_SUCCESS(st)) rc4_rekey(ctx, key);
    return st;
}

/*
* Function: rc4_crypt
*
* Description: The stream on (rc4.h), byte by byte; i and j kept for the next
*              call.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
void rc4_crypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
               const struct dsc64$descriptor *out)
{
    DSC64_IN(in);
    DSC64_IN(out);
    const struct dsc$descriptor_a *s = cr_fld(ctx, BLK$K_RC4, RF_S);
    const struct dsc$descriptor_a *ij = cr_fld(ctx, BLK$K_RC4, RF_IJ);
    uint64_t len = cr_dspan(in, 0, 0), n;
    unsigned int i = cr_l(ij, 0), j = cr_l(ij, 1), a, b;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != len, "RC4 output not of the input's length");
    cr_dinplace(in, out);
    for (n = 0; n < len; n++) {
        i = (i + 1) & 0xffu;
        a = get_pub(s, i);
        j = (j + a) & 0xffu;
        b = swap_secret(s, j, a);            /* S[j] = S[i]; b = the old S[j] */
        set_pub(s, i, b);                    /* S[i] = b                     */
        cr_dbs(out, n, cr_db(in, n) ^ get_secret(s, (a + b) & 0xffu));
    }
    cr_ls(ij, 0, i);
    cr_ls(ij, 1, j);
}

/*
* Function: rc4_free
*
* Description: The end of a stream (rc4.h): table and counters wiped, the
*              context given back.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RC4 in constant time
*
* Copyright: (C) Bruli, 2026
*
*/
void rc4_free(struct dsc$descriptor_a *ctx)
{
    cr_wipe(cr_fld(ctx, BLK$K_RC4, RF_S));
    cr_wipe(cr_fld(ctx, BLK$K_RC4, RF_IJ));
    cr_ctx_free(ctx, BLK$K_RC4);
}
