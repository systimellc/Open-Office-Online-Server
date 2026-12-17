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
 * xmss.c - XMSS and XMSS^MT (RFC 8391, NIST SP 800-208). xmss.h says what
 * they are for, the formats, who keeps the index, and what is a data error.
 *
 * The pieces, with their sections of RFC 8391:
 *   - the hash functions (5.1, SP 800-208 section 5): one hash H - SHA-256
 *     (cut to 24 bytes for n 24), SHA-512, SHAKE128 or SHAKE256 with n
 *     bytes of output - over toByte(x, pad) || KEY || M, x telling them
 *     apart: 0 F, 1 H, 2 H_msg, 3 PRF, 4 PRF_keygen; pad is n bytes, but 4
 *     for n 24 (SP 800-208);
 *   - the tweakable hashes (4.1.4, 4.1.5): F and H keyed and masked by
 *     PRF(PUB_SEED, ADRS) with the address's keyAndMask word 0, 1 and 2;
 *   - WOTS+ (3.1) with w 16, len = 2n + 3 chains; its private values
 *     PRF_keygen(SK_SEED, PUB_SEED || ADRS);
 *   - the L-tree (4.1.5), which hashes the len chain ends to one leaf, an
 *     odd node lifted to the next height unhashed;
 *   - the tree (4.1.6), its authentication paths, and the layers of
 *     XMSS^MT (4.2), each signing the root of the one below.
 * The order of the hash calls and the use of the three addresses - one for
 * the WOTS+ chains, one for the L-tree, one for the tree's nodes - follow
 * the reference implementation of RFC 8391's authors, the source of the
 * published test vectors.
 *
 * The work context of one call (cr.h), made at its start and freed - wiped
 * - before it returns, one layout for every set, sized for n 64, len 131
 * and a tree of height 20:
 *
 *   XF_VARS   quadwords: the set's parameters (XV_...)
 *   XF_SUB    context descriptors: the one digest or sponge of H; every
 *             call of H is whole - begun, added to and ended - before the
 *             next begins, so one suffices; between calls it is empty
 *   XF_SKSEED, XF_SKPRF, XF_ROOT, XF_PUBSEED  bytes: the keys' parts
 *   XF_AOTS, XF_ALT, XF_ANODE  bytes: the three addresses, 32 bytes each:
 *             layer (word 0), tree (words 1 - 2), type (3), then OTS or
 *             L-tree index (4), chain or tree height (5), hash step or
 *             tree index (6), keyAndMask (7), all big-endian
 *   XF_PAD    bytes: toByte(x, pad), zeros and x in the last byte
 *   XF_KEY    bytes: the n-byte key of F or H
 *   XF_MASK   bytes: their masked input, up to 2 n
 *   XF_BM     bytes: the mask itself
 *   XF_WOTS   bytes: the len chain values; the L-tree works in place on them
 *   XF_MSG    bytes: the len base-16 digits of a WOTS+ message
 *   XF_STACK  bytes: 21 nodes of treehash's stack
 *   XF_HT     longwords: their heights
 *   XF_NODE   bytes: two nodes side by side
 *   XF_M      bytes: the n-byte message of a layer: the message digest,
 *             then the root of the layer below
 *   XF_R      bytes: the randomiser r
 *   XF_IDX    bytes: an index as toByte(idx, 32) or toByte(idx, n)
 *   XF_HASH   bytes: a SHA-2 digest before it is cut to n
 *   XF_LEAF   bytes: a leaf
 */
#include "xmss.h"
#include "hash.h"
#include "sha3.h"
#include "cr_int.h"

#define XF_VARS    1
#define XF_SUB     2
#define XF_SKSEED  3
#define XF_SKPRF   4
#define XF_ROOT    5
#define XF_PUBSEED 6
#define XF_AOTS    7
#define XF_ALT     8
#define XF_ANODE   9
#define XF_PAD     10
#define XF_KEY     11
#define XF_MASK    12
#define XF_BM      13
#define XF_WOTS    14
#define XF_MSG     15
#define XF_STACK   16
#define XF_HT      17
#define XF_NODE    18
#define XF_M       19
#define XF_R       20
#define XF_IDX     21
#define XF_HASH    22
#define XF_LEAF    23

/* the elements of XF_VARS: the columns of k_sets (XV_PARAM .. XV_D), then
 * what follows from them */
#define XV_PARAM 0
#define XV_FUNC  1            /* 0 SHA-2, 1 SHAKE128, 2 SHAKE256 */
#define XV_N     2
#define XV_H     3            /* the height of the whole (hyper)tree */
#define XV_D     4            /* the number of layers */
#define XV_HP    5            /* the height of one tree, h / d */
#define XV_LEN   6            /* the WOTS+ chains, 2n + 3 */
#define XV_PADL  7            /* the length of toByte(x, pad) */
#define XV_IDXB  8            /* the bytes of idx */

/* the address types (RFC 8391, 2.5) and the domains of H */
#define AT_OTS   0
#define AT_LTREE 1
#define AT_TREE  2
#define HF_F      0
#define HF_H      1
#define HF_MSG    2
#define HF_PRF    3
#define HF_KEYGEN 4

#define NMAX   64
#define LENMAX (2 * NMAX + 3)
#define HPMAX  20

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 9, 0,                   /* XF_VARS    */
    DSC$K_DTYPE_DSC, 1, 0,                  /* XF_SUB     */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_SKSEED  */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_SKPRF   */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_ROOT    */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_PUBSEED */
    DSC$K_DTYPE_BU, 32, 0,                  /* XF_AOTS    */
    DSC$K_DTYPE_BU, 32, 0,                  /* XF_ALT     */
    DSC$K_DTYPE_BU, 32, 0,                  /* XF_ANODE   */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_PAD     */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_KEY     */
    DSC$K_DTYPE_BU, 2 * NMAX, 0,            /* XF_MASK    */
    DSC$K_DTYPE_BU, 2 * NMAX, 0,            /* XF_BM      */
    DSC$K_DTYPE_BU, LENMAX * NMAX, 0,       /* XF_WOTS    */
    DSC$K_DTYPE_BU, LENMAX, 0,              /* XF_MSG     */
    DSC$K_DTYPE_BU, (HPMAX + 1) * NMAX, 0,  /* XF_STACK   */
    DSC$K_DTYPE_LU, HPMAX + 1, 0,           /* XF_HT      */
    DSC$K_DTYPE_BU, 2 * NMAX, 0,            /* XF_NODE    */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_M       */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_R       */
    DSC$K_DTYPE_BU, NMAX, 0,                /* XF_IDX     */
    DSC$K_DTYPE_BU, 64, 0,                  /* XF_HASH    */
    DSC$K_DTYPE_BU, NMAX, 0                 /* XF_LEAF    */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* the parameter sets (RFC 8391 5.3 and 5.4, SP 800-208 5.1 - 5.4): param,
 * the hash (0 SHA-2, 1 SHAKE128, 2 SHAKE256), n, h, d */
#define PC_PARAM 0
#define PC_FUNC  1
#define PC_N     2
#define PC_H     3
#define PC_D     4
#define PC_NUM   5
#define ROWS     77
static const unsigned int k_sets[ROWS * PC_NUM] = {
    XMSS$K_SHA2_10_256, 0, 32, 10, 1,
    XMSS$K_SHA2_16_256, 0, 32, 16, 1,
    XMSS$K_SHA2_20_256, 0, 32, 20, 1,
    XMSS$K_SHA2_10_512, 0, 64, 10, 1,
    XMSS$K_SHA2_16_512, 0, 64, 16, 1,
    XMSS$K_SHA2_20_512, 0, 64, 20, 1,
    XMSS$K_SHAKE_10_256, 1, 32, 10, 1,
    XMSS$K_SHAKE_16_256, 1, 32, 16, 1,
    XMSS$K_SHAKE_20_256, 1, 32, 20, 1,
    XMSS$K_SHAKE_10_512, 2, 64, 10, 1,
    XMSS$K_SHAKE_16_512, 2, 64, 16, 1,
    XMSS$K_SHAKE_20_512, 2, 64, 20, 1,
    XMSS$K_SHA2_10_192, 0, 24, 10, 1,
    XMSS$K_SHA2_16_192, 0, 24, 16, 1,
    XMSS$K_SHA2_20_192, 0, 24, 20, 1,
    XMSS$K_SHAKE256_10_256, 2, 32, 10, 1,
    XMSS$K_SHAKE256_16_256, 2, 32, 16, 1,
    XMSS$K_SHAKE256_20_256, 2, 32, 20, 1,
    XMSS$K_SHAKE256_10_192, 2, 24, 10, 1,
    XMSS$K_SHAKE256_16_192, 2, 24, 16, 1,
    XMSS$K_SHAKE256_20_192, 2, 24, 20, 1,
    XMSSMT$K_SHA2_20_2_256, 0, 32, 20, 2,
    XMSSMT$K_SHA2_20_4_256, 0, 32, 20, 4,
    XMSSMT$K_SHA2_40_2_256, 0, 32, 40, 2,
    XMSSMT$K_SHA2_40_4_256, 0, 32, 40, 4,
    XMSSMT$K_SHA2_40_8_256, 0, 32, 40, 8,
    XMSSMT$K_SHA2_60_3_256, 0, 32, 60, 3,
    XMSSMT$K_SHA2_60_6_256, 0, 32, 60, 6,
    XMSSMT$K_SHA2_60_12_256, 0, 32, 60, 12,
    XMSSMT$K_SHA2_20_2_512, 0, 64, 20, 2,
    XMSSMT$K_SHA2_20_4_512, 0, 64, 20, 4,
    XMSSMT$K_SHA2_40_2_512, 0, 64, 40, 2,
    XMSSMT$K_SHA2_40_4_512, 0, 64, 40, 4,
    XMSSMT$K_SHA2_40_8_512, 0, 64, 40, 8,
    XMSSMT$K_SHA2_60_3_512, 0, 64, 60, 3,
    XMSSMT$K_SHA2_60_6_512, 0, 64, 60, 6,
    XMSSMT$K_SHA2_60_12_512, 0, 64, 60, 12,
    XMSSMT$K_SHAKE_20_2_256, 1, 32, 20, 2,
    XMSSMT$K_SHAKE_20_4_256, 1, 32, 20, 4,
    XMSSMT$K_SHAKE_40_2_256, 1, 32, 40, 2,
    XMSSMT$K_SHAKE_40_4_256, 1, 32, 40, 4,
    XMSSMT$K_SHAKE_40_8_256, 1, 32, 40, 8,
    XMSSMT$K_SHAKE_60_3_256, 1, 32, 60, 3,
    XMSSMT$K_SHAKE_60_6_256, 1, 32, 60, 6,
    XMSSMT$K_SHAKE_60_12_256, 1, 32, 60, 12,
    XMSSMT$K_SHAKE_20_2_512, 2, 64, 20, 2,
    XMSSMT$K_SHAKE_20_4_512, 2, 64, 20, 4,
    XMSSMT$K_SHAKE_40_2_512, 2, 64, 40, 2,
    XMSSMT$K_SHAKE_40_4_512, 2, 64, 40, 4,
    XMSSMT$K_SHAKE_40_8_512, 2, 64, 40, 8,
    XMSSMT$K_SHAKE_60_3_512, 2, 64, 60, 3,
    XMSSMT$K_SHAKE_60_6_512, 2, 64, 60, 6,
    XMSSMT$K_SHAKE_60_12_512, 2, 64, 60, 12,
    XMSSMT$K_SHA2_20_2_192, 0, 24, 20, 2,
    XMSSMT$K_SHA2_20_4_192, 0, 24, 20, 4,
    XMSSMT$K_SHA2_40_2_192, 0, 24, 40, 2,
    XMSSMT$K_SHA2_40_4_192, 0, 24, 40, 4,
    XMSSMT$K_SHA2_40_8_192, 0, 24, 40, 8,
    XMSSMT$K_SHA2_60_3_192, 0, 24, 60, 3,
    XMSSMT$K_SHA2_60_6_192, 0, 24, 60, 6,
    XMSSMT$K_SHA2_60_12_192, 0, 24, 60, 12,
    XMSSMT$K_SHAKE256_20_2_256, 2, 32, 20, 2,
    XMSSMT$K_SHAKE256_20_4_256, 2, 32, 20, 4,
    XMSSMT$K_SHAKE256_40_2_256, 2, 32, 40, 2,
    XMSSMT$K_SHAKE256_40_4_256, 2, 32, 40, 4,
    XMSSMT$K_SHAKE256_40_8_256, 2, 32, 40, 8,
    XMSSMT$K_SHAKE256_60_3_256, 2, 32, 60, 3,
    XMSSMT$K_SHAKE256_60_6_256, 2, 32, 60, 6,
    XMSSMT$K_SHAKE256_60_12_256, 2, 32, 60, 12,
    XMSSMT$K_SHAKE256_20_2_192, 2, 24, 20, 2,
    XMSSMT$K_SHAKE256_20_4_192, 2, 24, 20, 4,
    XMSSMT$K_SHAKE256_40_2_192, 2, 24, 40, 2,
    XMSSMT$K_SHAKE256_40_4_192, 2, 24, 40, 4,
    XMSSMT$K_SHAKE256_40_8_192, 2, 24, 40, 8,
    XMSSMT$K_SHAKE256_60_3_192, 2, 24, 60, 3,
    XMSSMT$K_SHAKE256_60_6_192, 2, 24, 60, 6,
    XMSSMT$K_SHAKE256_60_12_192, 2, 24, 60, 12
};
CR$TABLE(k_sets_d, DSC$K_DTYPE_LU, 4, k_sets);

/*
* Function: prm
*
* Description: Column col of the row of param in k_sets; a param that is none
*              of the sets is a program error. Every row is looked at.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*       col        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int prm(unsigned int param, unsigned int col)
{
    size_t r, row = ROWS;
    for (r = 0; r < ROWS; r++) {
        if (cr_l(&k_sets_d, PC_NUM * r + PC_PARAM) == param) row = r;
    }
    PROGRAM_ERROR_IF(row == ROWS, "not an XMSS or XMSS^MT parameter set");
    return cr_l(&k_sets_d, PC_NUM * row + col);
}

/*
* Function: idx_bytes
*
* Description: The bytes of idx for param: 4 for XMSS, ceil(h / 8) for XMSS^MT
*              (RFC 8391, 4.1.8 and 4.2.3).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t idx_bytes(unsigned int param)
{
    return prm(param, PC_D) == 1 ? 4u : (prm(param, PC_H) + 7u) / 8u;
}

/*
* Function: xmss_n
*
* Description: n of param: 24, 32 or 64.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t xmss_n(unsigned int param)
{
    return prm(param, PC_N);
}

/*
* Function: xmss_pk_len
*
* Description: The public key length of param: OID, root and PUB_SEED, 4 + 2 n.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t xmss_pk_len(unsigned int param)
{
    return 4u + 2u * prm(param, PC_N);
}

/*
* Function: xmss_sk_len
*
* Description: The private key length of param (xmss.h): OID, idx, and four
*              n-byte parts.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t xmss_sk_len(unsigned int param)
{
    return 4u + idx_bytes(param) + 4u * prm(param, PC_N);
}

/*
* Function: xmss_sig_len
*
* Description: The signature length of param: idx, r, and per layer len WOTS+
*              values and h / d path nodes - idx_bytes + n + d (len + h / d) n,
*              len = 2n + 3.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t xmss_sig_len(unsigned int param)
{
    size_t n = prm(param, PC_N), d = prm(param, PC_D);
    return idx_bytes(param) + n + d * (2u * n + 3u + prm(param, PC_H) / d) * n;
}

/*
* Function: oid_of
*
* Description: The OID of param, as its keys carry it.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       param      unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t oid_of(unsigned int param)
{
    return param & 0xFFu;
}

/*
* Function: d_get
*
* Description: The big-endian number of the nb bytes (up to 8) of s from off.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       nb         unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t d_get(const struct dsc64$descriptor *s, uint64_t off, unsigned int nb)
{
    DSC64_IN(s);
    uint64_t v = 0;
    unsigned int i;
    for (i = 0; i < nb; i++) v = (v << 8) | cr_db(s, off + i);
    return v;
}

/*
* Function: d_put
*
* Description: v into the nb bytes (up to 8) of s from off, big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       nb         unsigned int        -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void d_put(const struct dsc64$descriptor *s, uint64_t off, unsigned int nb, uint64_t v)
{
    DSC64_IN(s);
    unsigned int i;
    for (i = 0; i < nb; i++) cr_dbs(s, off + i, (unsigned int) ((v >> (8 * (nb - 1u - i))) & 0xFFu));
}

/*
* Function: fld
*
* Description: The array f (XF_...) of the work context ctx.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_XMSS, f);
}

/*
* Function: hsub
*
* Description: The digest or sponge of H.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *hsub(const struct dsc$descriptor_a *ctx)
{
    return cr_sub(cr_fld(ctx, BLK$K_XMSS, XF_SUB), 0);
}

/*
* Function: xv
*
* Description: The parameter v (XV_...) of the work context ctx.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t xv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return (uint32_t) cr_q(fld(ctx, XF_VARS), v);
}

/*
* Function: h_arr
*
* Description: len bytes of the array a from off added to H.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       len        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_arr(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a, size_t off, size_t len)
{
    struct dsc64$descriptor v;
    cr_view64(&v, a, off, len);
    if (xv(ctx, XV_FUNC) == 0) {
        hash_add(hsub(ctx), &v);
    } else {
        sha3_add(hsub(ctx), &v);
    }
}

/*
* Function: h_str
*
* Description: The caller's string s added to H.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_str(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    if (xv(ctx, XV_FUNC) == 0) {
        hash_add(hsub(ctx), s);
    } else {
        sha3_add(hsub(ctx), s);
    }
}

/*
* Function: h_begin
*
* Description: Begins a call of H with toByte(x, pad): pad - 1 zero bytes and
*              x.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       x          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_begin(const struct dsc$descriptor_a *ctx, unsigned int x)
{
    const struct dsc$descriptor_a *pad = fld(ctx, XF_PAD);
    size_t pl = xv(ctx, XV_PADL);
    cr_wipe(pad);
    cr_bs(pad, pl - 1, x);
    h_arr(ctx, pad, 0, pl);
}

/*
* Function: h_end
*
* Description: Ends a call of H: its n bytes into the array out at off -
*              SHA-256 cut to n (n 24 or 32) or SHA-512 (n 64); SHAKE squeezed
*              for n bytes and reset.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_end(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *out, size_t off)
{
    size_t n = xv(ctx, XV_N);
    struct dsc$descriptor d;
    struct dsc64$descriptor v;
    if (xv(ctx, XV_FUNC) == 0) {
        cr_view(&d, fld(ctx, XF_HASH), 0, n == 64 ? 64 : 32);
        hash_end(hsub(ctx), &d);
        cr_copy(out, off, fld(ctx, XF_HASH), 0, n);
    } else {
        cr_view64(&v, out, off, n);
        sha3_squeeze(hsub(ctx), &v);
        sha3_reset(hsub(ctx));
    }
}

/*
* Function: prf
*
* Description: PRF(KEY, M) = H(toByte(3, pad) || KEY || M) into out at ooff:
*              KEY the n bytes of the array key, M the 32 bytes of the array m
*              (an address, or toByte(idx, 32)).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void prf(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *key,
                const struct dsc$descriptor_a *m, const struct dsc$descriptor_a *out, size_t ooff)
{
    h_begin(ctx, HF_PRF);
    h_arr(ctx, key, 0, xv(ctx, XV_N));
    h_arr(ctx, m, 0, 32);
    h_end(ctx, out, ooff);
}

/*
* Function: a_kam
*
* Description: The keyAndMask word of the address a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_kam(const struct dsc$descriptor_a *a, uint32_t v)
{
    cr_sbe32(a, 28, v);
}

/*
* Function: th_f
*
* Description: F (RFC 8391, 3.1.2 and 5.1) on the n bytes of the array io at
*              off, in place, under the address a: KEY = PRF(PUB_SEED, a with
*              keyAndMask 0), BM = PRF(PUB_SEED, a with keyAndMask 1),
*              H(toByte(0, pad) || KEY || (in xor BM)).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       io         dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void th_f(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a,
                 const struct dsc$descriptor_a *io, size_t off)
{
    const struct dsc$descriptor_a *mask = fld(ctx, XF_MASK), *bm = fld(ctx, XF_BM);
    size_t n = xv(ctx, XV_N), i;
    a_kam(a, 0);
    prf(ctx, fld(ctx, XF_PUBSEED), a, fld(ctx, XF_KEY), 0);
    a_kam(a, 1);
    prf(ctx, fld(ctx, XF_PUBSEED), a, bm, 0);
    for (i = 0; i < n; i++) cr_bs(mask, i, cr_b(io, off + i) ^ cr_b(bm, i));
    h_begin(ctx, HF_F);
    h_arr(ctx, fld(ctx, XF_KEY), 0, n);
    h_arr(ctx, mask, 0, n);
    h_end(ctx, io, off);
}

/*
* Function: th_h
*
* Description: H, the tree hash (RFC 8391, 4.1.4 and 5.1), on the 2 n bytes of
*              the array in at ioff into out at ooff (which may overlap them)
*              under the address a: KEY and the two halves of the mask from
*              PRF(PUB_SEED, a) with keyAndMask 0, 1, 2; H(toByte(1, pad) ||
*              KEY || (in xor BM)).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       in         dsc$descriptor_a *  const           IN
*       ioff       size_t              -               IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void th_h(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a,
                 const struct dsc$descriptor_a *in, size_t ioff, const struct dsc$descriptor_a *out, size_t ooff)
{
    const struct dsc$descriptor_a *mask = fld(ctx, XF_MASK), *bm = fld(ctx, XF_BM);
    size_t n = xv(ctx, XV_N), i;
    a_kam(a, 0);
    prf(ctx, fld(ctx, XF_PUBSEED), a, fld(ctx, XF_KEY), 0);
    a_kam(a, 1);
    prf(ctx, fld(ctx, XF_PUBSEED), a, bm, 0);
    a_kam(a, 2);
    prf(ctx, fld(ctx, XF_PUBSEED), a, bm, n);
    for (i = 0; i < 2 * n; i++) cr_bs(mask, i, cr_b(in, ioff + i) ^ cr_b(bm, i));
    h_begin(ctx, HF_H);
    h_arr(ctx, fld(ctx, XF_KEY), 0, n);
    h_arr(ctx, mask, 0, 2 * n);
    h_end(ctx, out, ooff);
}

/*
* Function: addr_one
*
* Description: Starts the address a for the tree t of layer l and the type y:
*              layer, tree and type set, the rest zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       l          uint32_t            -               IN
*       t          uint64_t            -               IN
*       y          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void addr_one(const struct dsc$descriptor_a *a, uint32_t l, uint64_t t, uint32_t y)
{
    cr_wipe(a);
    cr_sbe32(a, 0, l);
    cr_sbe64(a, 4, t);
    cr_sbe32(a, 12, y);
}

/*
* Function: addr_init
*
* Description: Starts the three addresses for the tree t of layer l: the OTS,
*              L-tree and tree address (addr_one).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       l          uint32_t            -               IN
*       t          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void addr_init(const struct dsc$descriptor_a *ctx, uint32_t l, uint64_t t)
{
    addr_one(fld(ctx, XF_AOTS), l, t, AT_OTS);
    addr_one(fld(ctx, XF_ALT), l, t, AT_LTREE);
    addr_one(fld(ctx, XF_ANODE), l, t, AT_TREE);
}

/*
* Function: wots_expand
*
* Description: The len WOTS+ private values of the OTS address into XF_WOTS (SP
*              800-208, section 5; the reference implementation's expand_seed):
*              for chain i, PRF_keygen(SK_SEED, PUB_SEED || ADRS) = H(toByte(4,
*              pad) || SK_SEED || PUB_SEED || ADRS), ADRS with chain i, hash
*              step 0, keyAndMask 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_expand(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *a = fld(ctx, XF_AOTS);
    size_t n = xv(ctx, XV_N), len = xv(ctx, XV_LEN), i;
    cr_sbe32(a, 24, 0);
    a_kam(a, 0);
    for (i = 0; i < len; i++) {
        cr_sbe32(a, 20, (uint32_t) i);
        h_begin(ctx, HF_KEYGEN);
        h_arr(ctx, fld(ctx, XF_SKSEED), 0, n);
        h_arr(ctx, fld(ctx, XF_PUBSEED), 0, n);
        h_arr(ctx, a, 0, 32);
        h_end(ctx, fld(ctx, XF_WOTS), i * n);
    }
}

/*
* Function: wots_chain
*
* Description: Walks chain value i of XF_WOTS steps times from step start (RFC
*              8391, Algorithm 2): F under the OTS address with chain i and
*              hash step j, for j = start .. start + steps - 1.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*       start      uint32_t            -               IN
*       steps      uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_chain(const struct dsc$descriptor_a *ctx, uint32_t i, uint32_t start, uint32_t steps)
{
    const struct dsc$descriptor_a *a = fld(ctx, XF_AOTS);
    uint32_t j;
    cr_sbe32(a, 20, i);
    for (j = start; j < start + steps; j++) {
        cr_sbe32(a, 24, j);
        th_f(ctx, a, fld(ctx, XF_WOTS), i * xv(ctx, XV_N));
    }
}

/*
* Function: wots_digits
*
* Description: The len base-16 digits of the n-byte message in XF_M, with its
*              checksum, into XF_MSG (RFC 8391, Algorithm 5): base_w(M, 16,
*              2n), then the checksum sum(15 - digit) shifted left by 4 and
*              read as three digits from its two bytes - as slhdsa.c does.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_digits(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *m = fld(ctx, XF_M), *msg = fld(ctx, XF_MSG);
    size_t n = xv(ctx, XV_N), i;
    uint32_t csum = 0, b;
    for (i = 0; i < n; i++) {
        b = cr_b(m, i);
        cr_bs(msg, 2 * i, b >> 4);
        cr_bs(msg, 2 * i + 1, b & 15u);
        csum += 30u - (b >> 4) - (b & 15u);
    }
    csum <<= 4;
    cr_bs(msg, 2 * n, (csum >> 12) & 15u);
    cr_bs(msg, 2 * n + 1, (csum >> 8) & 15u);
    cr_bs(msg, 2 * n + 2, (csum >> 4) & 15u);
}

/*
* Function: wots_sign_out
*
* Description: The WOTS+ signature (RFC 8391, Algorithm 5) of the message whose
*              digits are in XF_MSG, from the private values in XF_WOTS, into
*              sig at off: chain i walked as many steps as digit i says.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_sign_out(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *sig, uint64_t off)
{
    DSC64_IN(sig);
    size_t n = xv(ctx, XV_N), len = xv(ctx, XV_LEN), i;
    for (i = 0; i < len; i++) {
        wots_chain(ctx, (uint32_t) i, 0, cr_b(fld(ctx, XF_MSG), i));
        cr_out(sig, off + i * n, fld(ctx, XF_WOTS), i * n, n);
    }
}

/*
* Function: l_tree
*
* Description: The L-tree (RFC 8391, Algorithm 8) over the len values of
*              XF_WOTS, in place, under the L-tree address: pairs hashed with H
*              at each height, index i the pair's number, an odd last node
*              lifted unhashed; the leaf into out at off.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void l_tree(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *out, size_t off)
{
    const struct dsc$descriptor_a *a = fld(ctx, XF_ALT), *wv = fld(ctx, XF_WOTS);
    size_t n = xv(ctx, XV_N), l = xv(ctx, XV_LEN), i;
    uint32_t height = 0;
    cr_sbe32(a, 20, height);
    while (l > 1) {
        for (i = 0; i < l / 2; i++) {
            cr_sbe32(a, 24, (uint32_t) i);
            th_h(ctx, a, wv, 2 * i * n, wv, i * n);
        }
        if (l % 2 == 1) cr_copy(wv, (l / 2) * n, wv, (l - 1) * n, n);
        l = l / 2 + l % 2;
        height++;
        cr_sbe32(a, 20, height);
    }
    cr_copy(out, off, wv, 0, n);
}

/*
* Function: gen_leaf
*
* Description: The leaf idx of the tree the addresses name into out at off: the
*              WOTS+ public key (private values walked 15 steps), then its
*              L-tree.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       idx        uint32_t            -               IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void gen_leaf(const struct dsc$descriptor_a *ctx, uint32_t idx, const struct dsc$descriptor_a *out,
                     size_t off)
{
    uint32_t i;
    cr_sbe32(fld(ctx, XF_AOTS), 16, idx);
    cr_sbe32(fld(ctx, XF_ALT), 16, idx);
    wots_expand(ctx);
    for (i = 0; i < xv(ctx, XV_LEN); i++) wots_chain(ctx, i, 0, 15);
    l_tree(ctx, out, off);
}

/*
* Function: treehash
*
* Description: treehash of the tree the addresses name (the reference
*              implementation's treehash; RFC 8391, Algorithms 9 and 10): its
*              root into XF_M and, when path is 1, the authentication path of
*              leaf q into sig at poff (key generation passes 0 and writes no
*              path). The leaves are made from the left and pushed; while the
*              two top nodes have one height they are replaced by H of them
*              under the tree address with the lower height and the new node's
*              index; a node is written to the path when it is the sibling of
*              q's ancestor on its height.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       poff       uint64_t            -               IN
*       path       int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void treehash(const struct dsc$descriptor_a *ctx, uint32_t q, const struct dsc64$descriptor *sig, uint64_t poff,
                     int path)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *st = fld(ctx, XF_STACK), *ht = fld(ctx, XF_HT), *a = fld(ctx, XF_ANODE);
    size_t n = xv(ctx, XV_N), sp = 0;
    uint32_t hp = xv(ctx, XV_HP), t, z;
    for (t = 0; t < (1u << hp); t++) {
        gen_leaf(ctx, t, st, sp * n);
        cr_ls(ht, sp, 0);
        if (path && t == (q ^ 1u)) cr_out(sig, poff, st, sp * n, n);
        sp++;
        while (sp >= 2 && cr_l(ht, sp - 1) == cr_l(ht, sp - 2)) {
            z = cr_l(ht, sp - 1);
            cr_sbe32(a, 20, z);
            cr_sbe32(a, 24, t >> (z + 1u));
            th_h(ctx, a, st, (sp - 2) * n, st, (sp - 2) * n);
            cr_ls(ht, sp - 2, z + 1u);
            sp--;
            if (path && z + 1u < hp && (t >> (z + 1u)) == ((q >> (z + 1u)) ^ 1u)) {
                cr_out(sig, poff + (z + 1u) * n, st, (sp - 1) * n, n);
            }
        }
    }
    cr_copy(fld(ctx, XF_M), 0, st, 0, n);
}

/*
* Function: root_from_sig
*
* Description: The root that the WOTS+ signature at off of sig and the path
*              behind it imply for the message in XF_M and leaf q of the tree
*              the addresses name, into XF_M (RFC 8391, Algorithms 6, 13): each
*              chain walked from its digit to 15, the L-tree, then up the path
*              - at height j the parent under the tree address with height j
*              and index q >> (j + 1), the node left where bit j of q is 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void root_from_sig(const struct dsc$descriptor_a *ctx, uint32_t q, const struct dsc64$descriptor *sig,
                          uint64_t off)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *node = fld(ctx, XF_NODE), *lf = fld(ctx, XF_LEAF), *a = fld(ctx, XF_ANODE);
    size_t n = xv(ctx, XV_N), len = xv(ctx, XV_LEN);
    uint32_t hp = xv(ctx, XV_HP), i, d;
    wots_digits(ctx);
    cr_sbe32(fld(ctx, XF_AOTS), 16, q);
    cr_sbe32(fld(ctx, XF_ALT), 16, q);
    for (i = 0; i < len; i++) {
        d = cr_b(fld(ctx, XF_MSG), i);
        cr_in(fld(ctx, XF_WOTS), i * n, sig, off + i * n, n);
        wots_chain(ctx, i, d, 15u - d);
    }
    l_tree(ctx, lf, 0);
    for (i = 0; i < hp; i++) {
        if (((q >> i) & 1u) == 0) {
            cr_copy(node, 0, lf, 0, n);
            cr_in(node, n, sig, off + (len + i) * n, n);
        } else {
            cr_in(node, 0, sig, off + (len + i) * n, n);
            cr_copy(node, n, lf, 0, n);
        }
        cr_sbe32(a, 20, i);
        cr_sbe32(a, 24, q >> (i + 1u));
        th_h(ctx, a, node, 0, lf, 0);
    }
    cr_copy(fld(ctx, XF_M), 0, lf, 0, n);
}

/*
* Function: h_msg
*
* Description: H_msg(r || root || toByte(idx, n), M) = H(toByte(2, pad) || r ||
*              root || toByte(idx, n) || M) into XF_M (RFC 8391, 5.1), r in
*              XF_R, root in XF_ROOT.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       idx        uint64_t            -               IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_msg(const struct dsc$descriptor_a *ctx, uint64_t idx, const struct dsc64$descriptor *msg)
{
    DSC64_IN(msg);
    const struct dsc$descriptor_a *ix = fld(ctx, XF_IDX);
    size_t n = xv(ctx, XV_N);
    cr_wipe(ix);
    cr_sbe64(ix, n - 8, idx);
    h_begin(ctx, HF_MSG);
    h_arr(ctx, fld(ctx, XF_R), 0, n);
    h_arr(ctx, fld(ctx, XF_ROOT), 0, n);
    h_arr(ctx, ix, 0, n);
    h_str(ctx, msg);
    h_end(ctx, fld(ctx, XF_M), 0);
}

/*
* Function: xmss_free
*
* Description: Ends the work context ctx, which may be only partly made: the
*              digest or sponge freed if it exists, then the context - wiped,
*              given back, ctx emptied.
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
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xmss_free(struct dsc$descriptor_a *ctx)
{
    if (!cr_ctx_empty(hsub(ctx))) {
        if (xv(ctx, XV_FUNC) == 0) {
            hash_free(hsub(ctx));
        } else {
            sha3_free(hsub(ctx));
        }
    }
    cr_ctx_free(ctx, BLK$K_XMSS);
}

/*
* Function: xmss_new
*
* Description: The work context of one call for param, described into ctx
*              (empty before): the set's parameters into XF_VARS and the digest
*              or sponge of H - SHA-256 (n 24, 32) or SHA-512 (n 64), SHAKE128
*              or SHAKE256. SS$_NORMAL, or the zone's failure - then nothing is
*              left behind and ctx is empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       param      unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int xmss_new(struct dsc$descriptor_a *ctx, unsigned int param)
{
    const struct dsc$descriptor_a *v;
    unsigned int st = cr_ctx_new(ctx, BLK$K_XMSS, &k_layout_d), f, n;
    if ($VMS_STATUS_SUCCESS(st)) {
        v = fld(ctx, XF_VARS);
        f = prm(param, PC_FUNC);
        n = prm(param, PC_N);
        cr_qs(v, XV_PARAM, param);
        cr_qs(v, XV_FUNC, f);
        cr_qs(v, XV_N, n);
        cr_qs(v, XV_H, prm(param, PC_H));
        cr_qs(v, XV_D, prm(param, PC_D));
        cr_qs(v, XV_HP, prm(param, PC_H) / prm(param, PC_D));
        cr_qs(v, XV_LEN, 2u * n + 3u);
        cr_qs(v, XV_PADL, n == 24 ? 4u : n);
        cr_qs(v, XV_IDXB, idx_bytes(param));
        if (f == 0) {
            st = hash_new(hsub(ctx), n == 64 ? HASH$K_SHA512 : HASH$K_SHA256);
        } else {
            st = sha3_new(hsub(ctx), f == 1 ? SHA3$K_SHAKE128 : SHA3$K_SHAKE256);
        }
        if (!$VMS_STATUS_SUCCESS(st)) xmss_free(ctx);
    }
    return st;
}

/*
* Function: xmss_keygen
*
* Description: An XMSS or XMSS^MT key pair from seed = SK_SEED || SK_PRF ||
*              PUB_SEED (the reference implementation's seed_keypair): the root
*              of the top layer's tree 0; pk = OID || root || PUB_SEED, sk =
*              OID || idx 0 || SK_SEED || SK_PRF || root || PUB_SEED. Strings
*              of other lengths than param gives and overlapping strings are
*              program errors. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       param      unsigned int      -               IN
*       seed       dsc$descriptor *  const           IN
*       pk         dsc$descriptor *  -               IN/OUT
*       sk         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, pk or
*               sk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int xmss_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                         struct dsc$descriptor *sk)
{
    DSC_IN(seed);
    DSC_IN(pk);
    DSC_IN(sk);
    size_t n = xmss_n(param), ib = idx_bytes(param);
    CR$CONTEXT(w);
    struct dsc64$descriptor s64, p64, k64;
    unsigned int st;
    PROGRAM_ERROR_IF(seed->dsc$w_length != 3 * n, "XMSS seed not 3 n bytes");
    PROGRAM_ERROR_IF(pk->dsc$w_length != xmss_pk_len(param) || sk->dsc$w_length != xmss_sk_len(param),
                     "XMSS key string not of its parameter set's length");
    dsc64_of(&s64, seed);
    dsc64_of(&p64, pk);
    dsc64_of(&k64, sk);
    cr_dapart(&s64, &p64);
    cr_dapart(&s64, &k64);
    cr_dapart(&p64, &k64);
    st = xmss_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_in(fld(&w, XF_SKSEED), 0, &s64, 0, n);
        cr_in(fld(&w, XF_SKPRF), 0, &s64, n, n);
        cr_in(fld(&w, XF_PUBSEED), 0, &s64, 2 * n, n);
        addr_init(&w, xv(&w, XV_D) - 1u, 0);
        treehash(&w, 0, &p64, 0, 0);
        d_put(&p64, 0, 4, oid_of(param));
        cr_out(&p64, 4, fld(&w, XF_M), 0, n);
        cr_out(&p64, 4 + n, fld(&w, XF_PUBSEED), 0, n);
        d_put(&k64, 0, 4, oid_of(param));
        d_put(&k64, 4, (unsigned int) ib, 0);
        cr_out(&k64, 4 + ib, fld(&w, XF_SKSEED), 0, n);
        cr_out(&k64, 4 + ib + n, fld(&w, XF_SKPRF), 0, n);
        cr_out(&k64, 4 + ib + 2 * n, fld(&w, XF_M), 0, n);
        cr_out(&k64, 4 + ib + 3 * n, fld(&w, XF_PUBSEED), 0, n);
        xmss_free(&w);
    }
    return st;
}

/*
* Function: xmss_sign
*
* Description: XMSS and XMSS^MT signing (RFC 8391, Algorithms 12 and 16, as the
*              reference implementation does them): CR$_BADKEY for an sk of
*              another OID, CR$_KEYUSED for an index past the last one-time key
*              (2^h - 1). Otherwise the key's parts are taken, then sk's index
*              advanced - and on the last one-time key SK_SEED and SK_PRF wiped
*              from sk - before the signature is made: idx, r = PRF(SK_PRF,
*              toByte(idx, 32)), M' = H_msg(r, root, idx, msg); then on each
*              layer from the bottom, with leaf idx mod 2^(h/d) of tree idx >>
*              (h/d) (idx shifted on), the WOTS+ signature of M' and the
*              authentication path, M' becoming the layer's root. Strings of
*              other lengths than param gives are program errors. SS$_NORMAL,
*              or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    -               IN/OUT
*       msg        dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int xmss_sign(unsigned int param, struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                       struct dsc64$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC64_IN(sig);
    size_t n = xmss_n(param), ib = idx_bytes(param), len = 2 * n + 3;
    CR$CONTEXT(w);
    struct dsc64$descriptor k64, sv;
    uint64_t idx = 0, t, off;
    uint32_t hp, q, l;
    unsigned int st = SS$_NORMAL;
    PROGRAM_ERROR_IF(sk->dsc$w_length != xmss_sk_len(param) || cr_dspan(sig, 0, 0) != xmss_sig_len(param),
                     "XMSS private key or signature string not of its parameter set's length");
    dsc64_of(&k64, sk);
    cr_dapart(&k64, sig);
    cr_dapart(msg, sig);
    if (d_get(&k64, 0, 4) != oid_of(param)) st = CR$_BADKEY;
    if (st == SS$_NORMAL) {
        idx = d_get(&k64, 4, (unsigned int) ib);
        if (idx >= ((uint64_t) 1 << prm(param, PC_H))) st = CR$_KEYUSED;
    }
    if (st == SS$_NORMAL) st = xmss_new(&w, param);
    if (st == SS$_NORMAL) {
        cr_in(fld(&w, XF_SKSEED), 0, &k64, 4 + ib, n);
        cr_in(fld(&w, XF_SKPRF), 0, &k64, 4 + ib + n, n);
        cr_in(fld(&w, XF_ROOT), 0, &k64, 4 + ib + 2 * n, n);
        cr_in(fld(&w, XF_PUBSEED), 0, &k64, 4 + ib + 3 * n, n);
        d_put(&k64, 4, (unsigned int) ib, idx + 1);
        if (idx + 1 == ((uint64_t) 1 << prm(param, PC_H))) {
            cr_dview64(&sv, &k64, 4 + ib, 2 * n);
            cr_dfill(&sv, 0);
        }
        d_put(sig, 0, (unsigned int) ib, idx);
        cr_wipe(fld(&w, XF_IDX));
        cr_sbe64(fld(&w, XF_IDX), 24, idx);
        prf(&w, fld(&w, XF_SKPRF), fld(&w, XF_IDX), fld(&w, XF_R), 0);
        cr_out(sig, ib, fld(&w, XF_R), 0, n);
        h_msg(&w, idx, msg);
        hp = xv(&w, XV_HP);
        t = idx;
        off = ib + n;
        for (l = 0; l < xv(&w, XV_D); l++) {
            q = (uint32_t) (t & ((1u << hp) - 1u));
            t >>= hp;
            addr_init(&w, l, t);
            cr_sbe32(fld(&w, XF_AOTS), 16, q);
            wots_digits(&w);
            wots_expand(&w);
            wots_sign_out(&w, sig, off);
            treehash(&w, q, sig, off + len * n, 1);
            off += (len + hp) * n;
        }
        xmss_free(&w);
    }
    return st;
}

/*
* Function: xmss_verify
*
* Description: XMSS and XMSS^MT verification (RFC 8391, Algorithms 14 and 17):
*              CR$_BADKEY for a pk of the wrong length or of another OID than
*              param's; CR$_BADSIG for a sig of the wrong length or an index of
*              2^h or more. Otherwise M' = H_msg(r, root, idx, msg), and on
*              each layer from the bottom the root that the WOTS+ signature and
*              path imply for M' becomes M'; SS$_NORMAL if the last one is the
*              key's root, CR$_BADSIG if not; or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: XMSS and XMSS^MT (RFC 8391, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int xmss_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                         const struct dsc64$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC64_IN(sig);
    size_t n = xmss_n(param), ib = idx_bytes(param), len = 2 * n + 3;
    CR$CONTEXT(w);
    struct dsc64$descriptor p64, v;
    uint64_t idx = 0, t, off;
    uint32_t hp, q, l;
    unsigned int st = SS$_NORMAL;
    dsc64_of(&p64, pk);
    if (pk->dsc$w_length != xmss_pk_len(param) || d_get(&p64, 0, 4) != oid_of(param)) st = CR$_BADKEY;
    if (st == SS$_NORMAL && cr_dspan(sig, 0, 0) != xmss_sig_len(param)) st = CR$_BADSIG;
    if (st == SS$_NORMAL) {
        idx = d_get(sig, 0, (unsigned int) ib);
        if (idx >= ((uint64_t) 1 << prm(param, PC_H))) st = CR$_BADSIG;
    }
    if (st == SS$_NORMAL) st = xmss_new(&w, param);
    if (st == SS$_NORMAL) {
        cr_in(fld(&w, XF_ROOT), 0, &p64, 4, n);
        cr_in(fld(&w, XF_PUBSEED), 0, &p64, 4 + n, n);
        cr_in(fld(&w, XF_R), 0, sig, ib, n);
        h_msg(&w, idx, msg);
        hp = xv(&w, XV_HP);
        t = idx;
        off = ib + n;
        for (l = 0; l < xv(&w, XV_D); l++) {
            q = (uint32_t) (t & ((1u << hp) - 1u));
            t >>= hp;
            addr_init(&w, l, t);
            root_from_sig(&w, q, sig, off);
            off += (len + hp) * n;
        }
        cr_view64(&v, fld(&w, XF_M), 0, n);
        st = cr_eq_ct(fld(&w, XF_ROOT), 0, &v) ? SS$_NORMAL : CR$_BADSIG;
        xmss_free(&w);
    }
    return st;
}
