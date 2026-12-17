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
 * lms.c - LMS and HSS (RFC 8554, NIST SP 800-208). lms.h says what they are
 * for, the private key's format, who keeps the counter, and what is a data
 * error.
 *
 * The pieces, with their sections of RFC 8554:
 *   - LM-OTS (4): a one-time signature. p chains of hash values; the
 *     message digest Q and its checksum, read w bits at a time, say how far
 *     each chain is walked. Every hash call is keyed by the tree's
 *     identifier I, the leaf q and the place in the chain;
 *   - LMS (5): 2^h LM-OTS keys under a Merkle tree, nodes numbered from 1
 *     (the root) to 2^(h+1) - 1, the leaves 2^h + q; a signature is the
 *     one-time signature of leaf q and the path of siblings to the root;
 *   - HSS (6): L trees, each signing the public key of the one below.
 * Every hash is H(I || u32(q or r) || u16(i or D) || ...) with one of four
 * domain constants D (D_PBLC, D_MESG, D_LEAF, D_INTR) or the chain number
 * i and a step j; the private values put 0xFF where j stands.
 *
 * Trees are computed as in slhdsa.c: tree walks the leaves from the left
 * and merges equal heights on a stack (LF_STACK, LF_HT), keeping the
 * siblings of the path to leaf q on the way (LF_PATH).
 *
 * The work context of one call (cr.h), made at its start and freed - wiped
 * - before it returns; one layout for all types, sized for the largest
 * (n 32, h 25):
 *
 *   LF_VARS   quadwords: the level's parameters (LV_...) - set_level puts
 *             them there - and which key slot the hash calls use
 *   LF_SUB    context descriptors: two SHA-256 digests or two SHAKE256
 *             sponges - KS_A for the hash in hand, KS_B for the public
 *             key of a one-time key, which is added to while KS_A walks
 *             the chains. Between two uses each is empty: hash_end leaves a
 *             digest so, and fin resets a sponge after it squeezes
 *   LF_I0, LF_SEED0, LF_I1, LF_SEED1  bytes: two key slots, I and SEED;
 *             HSS signing keeps a level in one and the level below in the
 *             other (level j in slot j mod 2), as the one-time signature of
 *             level j - 1 signs the public key of level j
 *   LF_PRE    bytes: the head of a hash, I || u32 || u16 || u8
 *   LF_TMP    bytes: the value walked along a chain
 *   LF_HASH   bytes: a SHA-256 digest before it is cut to n
 *   LF_QC     bytes: Q and its two-byte checksum
 *   LF_STACK  bytes: 26 nodes of tree's stack
 *   LF_HT     longwords: their heights
 *   LF_NODE   bytes: two nodes side by side
 *   LF_PATH   bytes: the 25 siblings of a path
 *   LF_ROOT   bytes: a tree's root, a node climbed to the root
 *   LF_LEAF   bytes: a one-time public key K
 *   LF_C      bytes: the randomiser C
 *   LF_W      bytes: four bytes of a number being written
 */
#include "lms.h"
#include "hash.h"
#include "sha3.h"
#include "cr_int.h"

#define LF_VARS  1
#define LF_SUB   2
#define LF_I0    3
#define LF_SEED0 4
#define LF_I1    5
#define LF_SEED1 6
#define LF_PRE   7
#define LF_TMP   8
#define LF_HASH  9
#define LF_QC    10
#define LF_STACK 11
#define LF_HT    12
#define LF_NODE  13
#define LF_PATH  14
#define LF_ROOT  15
#define LF_LEAF  16
#define LF_C     17
#define LF_W     18

/* the elements of LF_VARS */
#define LV_SHA2 0             /* 1 SHA-256, 0 SHAKE256 */
#define LV_N    1             /* n = m, the hash length */
#define LV_H    2
#define LV_W    3
#define LV_P    4             /* the number of chains */
#define LV_LS   5             /* the checksum's left shift */
#define LV_LT   6             /* the LMS type */
#define LV_OT   7             /* the LM-OTS type */
#define LV_SLOT 8             /* the key slot of the hash calls */

#define KS_A 0
#define KS_B 1

/* the domain constants (RFC 8554, 4.3 and 5.3), the derivations' j values */
#define D_PBLC 0x8080u
#define D_MESG 0x8181u
#define D_LEAF 0x8282u
#define D_INTR 0x8383u
#define J_RAND 0xFFFDu
#define J_SEED 0xFFFEu
#define J_I    0xFFFFu

#define HMAX 25

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 9, 0,             /* LF_VARS  */
    DSC$K_DTYPE_DSC, 2, 0,            /* LF_SUB   */
    DSC$K_DTYPE_BU, 16, 0,            /* LF_I0    */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_SEED0 */
    DSC$K_DTYPE_BU, 16, 0,            /* LF_I1    */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_SEED1 */
    DSC$K_DTYPE_BU, 23, 0,            /* LF_PRE   */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_TMP   */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_HASH  */
    DSC$K_DTYPE_BU, 34, 0,            /* LF_QC    */
    DSC$K_DTYPE_BU, (HMAX + 1) * 32, 0, /* LF_STACK */
    DSC$K_DTYPE_LU, HMAX + 1, 0,      /* LF_HT    */
    DSC$K_DTYPE_BU, 64, 0,            /* LF_NODE  */
    DSC$K_DTYPE_BU, HMAX * 32, 0,     /* LF_PATH  */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_ROOT  */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_LEAF  */
    DSC$K_DTYPE_BU, 32, 0,            /* LF_C     */
    DSC$K_DTYPE_BU, 4, 0              /* LF_W     */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* the LM-OTS types (RFC 8554, 4.1; SP 800-208, 4.1 - 4.4): type, SHA-256
 * (1) or SHAKE256 (0), n, w, p, ls */
#define OC_T   0
#define OC_SHA 1
#define OC_N   2
#define OC_W   3
#define OC_P   4
#define OC_LS  5
#define OC_NUM 6
#define OTS_ROWS 16
static const unsigned int k_ots[OTS_ROWS * OC_NUM] = {
    LMOTS$K_SHA256_N32_W1, 1, 32, 1, 265, 7,
    LMOTS$K_SHA256_N32_W2, 1, 32, 2, 133, 6,
    LMOTS$K_SHA256_N32_W4, 1, 32, 4, 67, 4,
    LMOTS$K_SHA256_N32_W8, 1, 32, 8, 34, 0,
    LMOTS$K_SHA256_N24_W1, 1, 24, 1, 200, 8,
    LMOTS$K_SHA256_N24_W2, 1, 24, 2, 101, 6,
    LMOTS$K_SHA256_N24_W4, 1, 24, 4, 51, 4,
    LMOTS$K_SHA256_N24_W8, 1, 24, 8, 26, 0,
    LMOTS$K_SHAKE_N32_W1, 0, 32, 1, 265, 7,
    LMOTS$K_SHAKE_N32_W2, 0, 32, 2, 133, 6,
    LMOTS$K_SHAKE_N32_W4, 0, 32, 4, 67, 4,
    LMOTS$K_SHAKE_N32_W8, 0, 32, 8, 34, 0,
    LMOTS$K_SHAKE_N24_W1, 0, 24, 1, 200, 8,
    LMOTS$K_SHAKE_N24_W2, 0, 24, 2, 101, 6,
    LMOTS$K_SHAKE_N24_W4, 0, 24, 4, 51, 4,
    LMOTS$K_SHAKE_N24_W8, 0, 24, 8, 26, 0
};
CR$TABLE(k_ots_d, DSC$K_DTYPE_LU, 4, k_ots);

/* the LMS types (RFC 8554, 5.1; SP 800-208, 4.1 - 4.4): type, SHA-256 (1)
 * or SHAKE256 (0), m, h */
#define LC_T   0
#define LC_SHA 1
#define LC_M   2
#define LC_H   3
#define LC_NUM 4
#define LMS_ROWS 20
static const unsigned int k_lms[LMS_ROWS * LC_NUM] = {
    LMS$K_SHA256_M32_H5, 1, 32, 5,
    LMS$K_SHA256_M32_H10, 1, 32, 10,
    LMS$K_SHA256_M32_H15, 1, 32, 15,
    LMS$K_SHA256_M32_H20, 1, 32, 20,
    LMS$K_SHA256_M32_H25, 1, 32, 25,
    LMS$K_SHA256_M24_H5, 1, 24, 5,
    LMS$K_SHA256_M24_H10, 1, 24, 10,
    LMS$K_SHA256_M24_H15, 1, 24, 15,
    LMS$K_SHA256_M24_H20, 1, 24, 20,
    LMS$K_SHA256_M24_H25, 1, 24, 25,
    LMS$K_SHAKE_M32_H5, 0, 32, 5,
    LMS$K_SHAKE_M32_H10, 0, 32, 10,
    LMS$K_SHAKE_M32_H15, 0, 32, 15,
    LMS$K_SHAKE_M32_H20, 0, 32, 20,
    LMS$K_SHAKE_M32_H25, 0, 32, 25,
    LMS$K_SHAKE_M24_H5, 0, 24, 5,
    LMS$K_SHAKE_M24_H10, 0, 24, 10,
    LMS$K_SHAKE_M24_H15, 0, 24, 15,
    LMS$K_SHAKE_M24_H20, 0, 24, 20,
    LMS$K_SHAKE_M24_H25, 0, 24, 25
};
CR$TABLE(k_lms_d, DSC$K_DTYPE_LU, 4, k_lms);

/*
* Function: ots_row
*
* Description: The row of the LM-OTS type t in k_ots, or OTS_ROWS if t is none
*              of them. Every row is looked at.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t ots_row(uint32_t t)
{
    size_t r, row = OTS_ROWS;
    for (r = 0; r < OTS_ROWS; r++) {
        if (cr_l(&k_ots_d, OC_NUM * r + OC_T) == t) row = r;
    }
    return row;
}

/*
* Function: lms_row
*
* Description: The row of the LMS type t in k_lms, or LMS_ROWS if t is none of
*              them.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t lms_row(uint32_t t)
{
    size_t r, row = LMS_ROWS;
    for (r = 0; r < LMS_ROWS; r++) {
        if (cr_l(&k_lms_d, LC_NUM * r + LC_T) == t) row = r;
    }
    return row;
}

/*
* Function: ots_col
*
* Description: Column c of the LM-OTS type of row r.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          size_t        -               IN
*       c          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t ots_col(size_t r, unsigned int c)
{
    return cr_l(&k_ots_d, OC_NUM * r + c);
}

/*
* Function: lms_col
*
* Description: Column c of the LMS type of row r.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       r          size_t        -               IN
*       c          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t lms_col(size_t r, unsigned int c)
{
    return cr_l(&k_lms_d, LC_NUM * r + c);
}

/*
* Function: pair_ok
*
* Description: 1 if lt and ot are known types of the same hash and length - a
*              pair one tree may have (SP 800-208, section 4) - 0 otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lt         uint32_t  -               IN
*       ot         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pair_ok(uint32_t lt, uint32_t ot)
{
    size_t lr = lms_row(lt), orow = ots_row(ot);
    int ok = 0;
    if (lr < LMS_ROWS && orow < OTS_ROWS) {
        ok = lms_col(lr, LC_SHA) == ots_col(orow, OC_SHA) && lms_col(lr, LC_M) == ots_col(orow, OC_N);
    }
    return ok;
}

/*
* Function: same_hash
*
* Description: 1 if the LMS types a and b are known and of the same hash and
*              length - what SP 800-208 (section 4) asks of the levels of one
*              HSS key, whose lower levels must use the hash of level 0; 0
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          uint32_t  -               IN
*       b          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static int same_hash(uint32_t a, uint32_t b)
{
    size_t ra = lms_row(a), rb = lms_row(b);
    int ok = 0;
    if (ra < LMS_ROWS && rb < LMS_ROWS) {
        ok = lms_col(ra, LC_SHA) == lms_col(rb, LC_SHA) && lms_col(ra, LC_M) == lms_col(rb, LC_M);
    }
    return ok;
}

/*
* Function: pub_len
*
* Description: The length of an LMS public key of type lt (known): its two
*              types, I and the root, 24 + m bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lt         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t pub_len(uint32_t lt)
{
    return 24u + lms_col(lms_row(lt), LC_M);
}

/*
* Function: ots_len
*
* Description: The length of the LM-OTS signature of type ot (known): its type,
*              C and p values, 4 + n (p + 1) bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ot         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t ots_len(uint32_t ot)
{
    size_t r = ots_row(ot);
    return 4u + ots_col(r, OC_N) * (ots_col(r, OC_P) + 1u);
}

/*
* Function: lsig_len
*
* Description: The length of an LMS signature of the pair lt, ot (known): q,
*              the LM-OTS signature, the LMS type and the path of h nodes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lt         uint32_t  -               IN
*       ot         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t lsig_len(uint32_t lt, uint32_t ot)
{
    size_t r = lms_row(lt);
    return 8u + ots_len(ot) + lms_col(r, LC_H) * lms_col(r, LC_M);
}

/*
* Function: d_get
*
* Description: The big-endian number of the nb bytes (up to 8) of s from off;
*              every byte checked to lie inside s.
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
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
* Function: types_levels
*
* Description: The L of the types array types (two longwords per level),
*              checked: an even number of elements, 1 to 8 levels, every pair
*              known and of one hash and length, all levels alike in both.
*              Anything else is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       types      dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t types_levels(const struct dsc$descriptor_a *types)
{
    size_t cnt = cr_count1(types, DSC$K_DTYPE_LU, 4), lv, l = cnt / 2;
    PROGRAM_ERROR_IF(cnt % 2 != 0 || l < 1 || l > HSS_LMAX, "HSS types not 1 to 8 pairs of longwords");
    for (lv = 0; lv < l; lv++) {
        PROGRAM_ERROR_IF(!pair_ok(cr_l(types, 2 * lv), cr_l(types, 2 * lv + 1)),
                         "HSS level of unknown types or of types of two hashes");
        PROGRAM_ERROR_IF(lms_col(lms_row(cr_l(types, 2 * lv)), LC_SHA) != lms_col(lms_row(cr_l(types, 0)), LC_SHA) ||
                             lms_col(lms_row(cr_l(types, 2 * lv)), LC_M) != lms_col(lms_row(cr_l(types, 0)), LC_M),
                         "HSS levels of different hashes");
    }
    return l;
}

/*
* Function: hss_pk_len
*
* Description: The length of an HSS public key of the types: L and the top
*              tree's LMS public key.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       types      dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t hss_pk_len(const struct dsc$descriptor_a *types)
{
    (void) types_levels(types);
    return 4u + pub_len(cr_l(types, 0));
}

/*
* Function: hss_sk_len
*
* Description: The length of an HSS private key of the types (lms.h): counter,
*              L, the types, SEED and I.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       types      dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t hss_sk_len(const struct dsc$descriptor_a *types)
{
    size_t l = types_levels(types);
    return 12u + 8u * l + lms_col(lms_row(cr_l(types, 0)), LC_M) + 16u;
}

/*
* Function: hss_sig_len
*
* Description: The length of an HSS signature of the types (RFC 8554, 6.1): the
*              number of signed public keys, then for each level its LMS
*              signature and, but for the last, the public key of the level
*              below.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       types      dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t hss_sig_len(const struct dsc$descriptor_a *types)
{
    size_t l = types_levels(types), lv, len = 4;
    for (lv = 0; lv < l; lv++) {
        len += lsig_len(cr_l(types, 2 * lv), cr_l(types, 2 * lv + 1));
        if (lv + 1 < l) len += pub_len(cr_l(types, 2 * lv + 2));
    }
    return len;
}

/*
* Function: fld
*
* Description: The array f (LF_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_LMS, f);
}

/*
* Function: sub
*
* Description: The digest or sponge i (KS_...) of the work context ctx.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_LMS, LF_SUB), i);
}

/*
* Function: lv
*
* Description: The level parameter v (LV_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t lv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return (uint32_t) cr_q(fld(ctx, LF_VARS), v);
}

/*
* Function: set_level
*
* Description: The parameters of the level of types lt and ot (known, one hash)
*              into LF_VARS, for the calls that follow.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       lt         uint32_t            -               IN
*       ot         uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_level(const struct dsc$descriptor_a *ctx, uint32_t lt, uint32_t ot)
{
    const struct dsc$descriptor_a *v = fld(ctx, LF_VARS);
    size_t lr = lms_row(lt), orow = ots_row(ot);
    cr_qs(v, LV_SHA2, lms_col(lr, LC_SHA));
    cr_qs(v, LV_N, lms_col(lr, LC_M));
    cr_qs(v, LV_H, lms_col(lr, LC_H));
    cr_qs(v, LV_W, ots_col(orow, OC_W));
    cr_qs(v, LV_P, ots_col(orow, OC_P));
    cr_qs(v, LV_LS, ots_col(orow, OC_LS));
    cr_qs(v, LV_LT, lt);
    cr_qs(v, LV_OT, ot);
}

/*
* Function: use_slot
*
* Description: Chooses the key slot (0 or 1) whose I and SEED the hash calls
*              that follow use.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       s          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void use_slot(const struct dsc$descriptor_a *ctx, unsigned int s)
{
    cr_qs(fld(ctx, LF_VARS), LV_SLOT, s);
}

/*
* Function: key_i
*
* Description: I of the key slot in use.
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *key_i(const struct dsc$descriptor_a *ctx)
{
    return fld(ctx, lv(ctx, LV_SLOT) ? LF_I1 : LF_I0);
}

/*
* Function: key_seed
*
* Description: SEED of the key slot in use.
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *key_seed(const struct dsc$descriptor_a *ctx)
{
    return fld(ctx, lv(ctx, LV_SLOT) ? LF_SEED1 : LF_SEED0);
}

/*
* Function: add_arr
*
* Description: len bytes of the array a from off added to the digest or sponge
*              k.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       k          size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       len        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_arr(const struct dsc$descriptor_a *ctx, size_t k, const struct dsc$descriptor_a *a, size_t off,
                    size_t len)
{
    struct dsc64$descriptor v;
    cr_view64(&v, a, off, len);
    if (lv(ctx, LV_SHA2)) {
        hash_add(sub(ctx, k), &v);
    } else {
        sha3_add(sub(ctx, k), &v);
    }
}

/*
* Function: add_str
*
* Description: The caller's string s added to the digest or sponge k.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       k          size_t              -               IN
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_str(const struct dsc$descriptor_a *ctx, size_t k, const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    if (lv(ctx, LV_SHA2)) {
        hash_add(sub(ctx, k), s);
    } else {
        sha3_add(sub(ctx, k), s);
    }
}

/*
* Function: fin
*
* Description: Ends the hash of the digest or sponge k: its n bytes into the
*              array out at off (SHA-256 cut to n: SHA-256/192 for n 24;
*              SHAKE256 squeezed for n bytes), and k left empty for the next
*              hash.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       k          size_t              -               IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fin(const struct dsc$descriptor_a *ctx, size_t k, const struct dsc$descriptor_a *out, size_t off)
{
    size_t n = lv(ctx, LV_N);
    struct dsc$descriptor d;
    struct dsc64$descriptor v;
    if (lv(ctx, LV_SHA2)) {
        cr_view(&d, fld(ctx, LF_HASH), 0, 32);
        hash_end(sub(ctx, k), &d);
        cr_copy(out, off, fld(ctx, LF_HASH), 0, n);
    } else {
        cr_view64(&v, out, off, n);
        sha3_squeeze(sub(ctx, k), &v);
        sha3_reset(sub(ctx, k));
    }
}

/*
* Function: head
*
* Description: The head I || u32(q) || u16(d) of a hash, I from the key slot in
*              use, added to k - and u8(j) behind it when j is below 256 (a
*              chain step or 0xFF for a private value; 256 for a head of 22
*              bytes).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       k          size_t              -               IN
*       q          uint32_t            -               IN
*       d          uint32_t            -               IN
*       j          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void head(const struct dsc$descriptor_a *ctx, size_t k, uint32_t q, uint32_t d, uint32_t j)
{
    const struct dsc$descriptor_a *pre = fld(ctx, LF_PRE);
    cr_copy(pre, 0, key_i(ctx), 0, 16);
    cr_sbe32(pre, 16, q);
    cr_bs(pre, 20, (d >> 8) & 0xFFu);
    cr_bs(pre, 21, d & 0xFFu);
    cr_bs(pre, 22, j & 0xFFu);
    add_arr(ctx, k, pre, 0, j < 256 ? 23 : 22);
}

/*
* Function: derive
*
* Description: A value derived from SEED into the array out at off: H(I ||
*              u32(q) || u16(i) || 0xFF || SEED) - the private value x_q[i] of
*              a one-time key (RFC 8554, Appendix A), and with i = J_RAND,
*              J_SEED, J_I the randomiser and a lower tree's SEED and I
*              (lms.h). n bytes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       i          uint32_t            -               IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void derive(const struct dsc$descriptor_a *ctx, uint32_t q, uint32_t i, const struct dsc$descriptor_a *out,
                   size_t off)
{
    head(ctx, KS_A, q, i, 0xFF);
    add_arr(ctx, KS_A, key_seed(ctx), 0, lv(ctx, LV_N));
    fin(ctx, KS_A, out, off);
}

/*
* Function: chain
*
* Description: Walks the value in LF_TMP along chain i of one-time key q, from
*              step from to step to: tmp = H(I || u32(q) || u16(i) || u8(j) ||
*              tmp) for j = from .. to - 1 (RFC 8554, Algorithms 1, 3 and 4b).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       i          uint32_t            -               IN
*       from       uint32_t            -               IN
*       to         uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void chain(const struct dsc$descriptor_a *ctx, uint32_t q, uint32_t i, uint32_t from, uint32_t to)
{
    const struct dsc$descriptor_a *tmp = fld(ctx, LF_TMP);
    size_t n = lv(ctx, LV_N);
    uint32_t j;
    for (j = from; j < to; j++) {
        head(ctx, KS_A, q, i, j);
        add_arr(ctx, KS_A, tmp, 0, n);
        fin(ctx, KS_A, tmp, 0);
    }
}

/*
* Function: coef
*
* Description: Coefficient i of the w-bit digits of LF_QC (coef, RFC 8554
*              3.1.3): the bytes read from the most significant bits down.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t coef(const struct dsc$descriptor_a *ctx, uint32_t i)
{
    uint32_t w = lv(ctx, LV_W), b = cr_b(fld(ctx, LF_QC), (i * w) / 8u);
    return (b >> (8u - (w * (i % (8u / w)) + w))) & ((1u << w) - 1u);
}

/*
* Function: q_digest
*
* Description: Q = H(I || u32(q) || D_MESG || C || msg) of one-time key q into
*              LF_QC, C in LF_C, and its checksum behind it (Cksm, RFC 8554
*              4.4): the sum of 2^w - 1 - digit over the 8n/w digits of Q,
*              shifted left by ls, two bytes big-endian.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void q_digest(const struct dsc$descriptor_a *ctx, uint32_t q, const struct dsc64$descriptor *msg)
{
    DSC64_IN(msg);
    const struct dsc$descriptor_a *qc = fld(ctx, LF_QC);
    size_t n = lv(ctx, LV_N);
    uint32_t w = lv(ctx, LV_W), i, sum = 0;
    head(ctx, KS_A, q, D_MESG, 256);
    add_arr(ctx, KS_A, fld(ctx, LF_C), 0, n);
    add_str(ctx, KS_A, msg);
    fin(ctx, KS_A, qc, 0);
    for (i = 0; i < 8u * n / w; i++) sum += (1u << w) - 1u - coef(ctx, i);
    sum <<= lv(ctx, LV_LS);
    cr_bs(qc, n, (sum >> 8) & 0xFFu);
    cr_bs(qc, n + 1, sum & 0xFFu);
}

/*
* Function: ots_pub
*
* Description: The public key K of one-time key q into LF_LEAF (RFC 8554,
*              Algorithm 1): each chain from its private value walked to its
*              end, 2^w - 1 steps, the ends hashed with I || u32(q) || D_PBLC
*              in front - added to KS_B one by one, so that they are never all
*              held.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ots_pub(const struct dsc$descriptor_a *ctx, uint32_t q)
{
    const struct dsc$descriptor_a *tmp = fld(ctx, LF_TMP);
    size_t n = lv(ctx, LV_N);
    uint32_t p = lv(ctx, LV_P), w = lv(ctx, LV_W), i;
    head(ctx, KS_B, q, D_PBLC, 256);
    for (i = 0; i < p; i++) {
        derive(ctx, q, i, tmp, 0);
        chain(ctx, q, i, 0, (1u << w) - 1u);
        add_arr(ctx, KS_B, tmp, 0, n);
    }
    fin(ctx, KS_B, fld(ctx, LF_LEAF), 0);
}

/*
* Function: ots_sign
*
* Description: The one-time signature of msg by key q into sig at off (RFC
*              8554, Algorithm 3): the LM-OTS type, C (derived, lms.h), and
*              each chain walked from its private value as far as its digit of
*              Q || Cksm(Q) says.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       msg        dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg or sig
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ots_sign(const struct dsc$descriptor_a *ctx, uint32_t q, const struct dsc64$descriptor *msg,
                     const struct dsc64$descriptor *sig, uint64_t off)
{
    DSC64_IN(msg);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *tmp = fld(ctx, LF_TMP);
    size_t n = lv(ctx, LV_N);
    uint32_t p = lv(ctx, LV_P), i;
    derive(ctx, q, J_RAND, fld(ctx, LF_C), 0);
    q_digest(ctx, q, msg);
    d_put(sig, off, 4, lv(ctx, LV_OT));
    cr_out(sig, off + 4, fld(ctx, LF_C), 0, n);
    for (i = 0; i < p; i++) {
        derive(ctx, q, i, tmp, 0);
        chain(ctx, q, i, 0, coef(ctx, i));
        cr_out(sig, off + 4 + n + i * n, tmp, 0, n);
    }
}

/*
* Function: ots_pub_from_sig
*
* Description: The public key K that the one-time signature at off of sig
*              implies for msg and key q, into LF_LEAF (RFC 8554, Algorithm
*              4b): each value walked from its digit to the chain's end. The
*              signature's length and type have been checked.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*       msg        dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg or sig
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ots_pub_from_sig(const struct dsc$descriptor_a *ctx, uint32_t q, const struct dsc64$descriptor *msg,
                             const struct dsc64$descriptor *sig, uint64_t off)
{
    DSC64_IN(msg);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *tmp = fld(ctx, LF_TMP);
    size_t n = lv(ctx, LV_N);
    uint32_t p = lv(ctx, LV_P), w = lv(ctx, LV_W), i;
    cr_in(fld(ctx, LF_C), 0, sig, off + 4, n);
    q_digest(ctx, q, msg);
    head(ctx, KS_B, q, D_PBLC, 256);
    for (i = 0; i < p; i++) {
        cr_in(tmp, 0, sig, off + 4 + n + i * n, n);
        chain(ctx, q, i, coef(ctx, i), (1u << w) - 1u);
        add_arr(ctx, KS_B, tmp, 0, n);
    }
    fin(ctx, KS_B, fld(ctx, LF_LEAF), 0);
}

/*
* Function: leaf
*
* Description: The leaf of node r into the array out at off: H(I || u32(r) ||
*              D_LEAF || K), K in LF_LEAF (RFC 8554, Algorithm 6a and 5.3).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          uint32_t            -               IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void leaf(const struct dsc$descriptor_a *ctx, uint32_t r, const struct dsc$descriptor_a *out, size_t off)
{
    head(ctx, KS_A, r, D_LEAF, 256);
    add_arr(ctx, KS_A, fld(ctx, LF_LEAF), 0, lv(ctx, LV_N));
    fin(ctx, KS_A, out, off);
}

/*
* Function: inner
*
* Description: The inner node r from its two children in LF_NODE into the array
*              out at off: H(I || u32(r) || D_INTR || left || right).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       r          uint32_t            -               IN
*       out        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void inner(const struct dsc$descriptor_a *ctx, uint32_t r, const struct dsc$descriptor_a *out, size_t off)
{
    head(ctx, KS_A, r, D_INTR, 256);
    add_arr(ctx, KS_A, fld(ctx, LF_NODE), 0, 2 * lv(ctx, LV_N));
    fin(ctx, KS_A, out, off);
}

/*
* Function: tree
*
* Description: The root of the tree of the key slot in use into LF_ROOT, and
*              the path of leaf q - the sibling of its ancestor on each height
*              j, node (q >> j) xor 1 - into LF_PATH. The leaves are computed
*              from the left and pushed; while the two top nodes have one
*              height they are replaced by their parent, numbered (2^h + leaf)
*              >> its height. A node is kept for the path when it is the
*              sibling the path needs on its height.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       q          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void tree(const struct dsc$descriptor_a *ctx, uint32_t q)
{
    const struct dsc$descriptor_a *st = fld(ctx, LF_STACK), *ht = fld(ctx, LF_HT), *node = fld(ctx, LF_NODE),
                                  *path = fld(ctx, LF_PATH);
    size_t n = lv(ctx, LV_N), sp = 0;
    uint32_t h = lv(ctx, LV_H), t, z;
    for (t = 0; t < (1u << h); t++) {
        ots_pub(ctx, t);
        leaf(ctx, (1u << h) + t, st, sp * n);
        cr_ls(ht, sp, 0);
        if (t == (q ^ 1u)) cr_copy(path, 0, st, sp * n, n);
        sp++;
        while (sp >= 2 && cr_l(ht, sp - 1) == cr_l(ht, sp - 2)) {
            z = cr_l(ht, sp - 1) + 1u;
            cr_copy(node, 0, st, (sp - 2) * n, n);
            cr_copy(node, n, st, (sp - 1) * n, n);
            inner(ctx, ((1u << h) + t) >> z, st, (sp - 2) * n);
            cr_ls(ht, sp - 2, z);
            sp--;
            if (z < h && (t >> z) == ((q >> z) ^ 1u)) cr_copy(path, z * n, st, (sp - 1) * n, n);
        }
    }
    cr_copy(fld(ctx, LF_ROOT), 0, st, 0, n);
}

/*
* Function: lms_free
*
* Description: Ends the work context ctx, which may be only partly made: each
*              digest or sponge that exists is freed, then the context - wiped,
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static void lms_free(struct dsc$descriptor_a *ctx)
{
    size_t i;
    for (i = 0; i < 2; i++) {
        if (!cr_ctx_empty(sub(ctx, i))) {
            if (lv(ctx, LV_SHA2)) {
                hash_free(sub(ctx, i));
            } else {
                sha3_free(sub(ctx, i));
            }
        }
    }
    cr_ctx_free(ctx, BLK$K_LMS);
}

/*
* Function: lms_new
*
* Description: The work context of one call, described into ctx (empty before),
*              its level parameters those of lt and ot (known, one hash) and
*              its digests of their hash - two SHA-256 digests or two SHAKE256
*              sponges. SS$_NORMAL, or the zone's failure - then nothing is
*              left behind and ctx is empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       lt         uint32_t            -               IN
*       ot         uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int lms_new(struct dsc$descriptor_a *ctx, uint32_t lt, uint32_t ot)
{
    unsigned int st = cr_ctx_new(ctx, BLK$K_LMS, &k_layout_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        set_level(ctx, lt, ot);
        use_slot(ctx, 0);
        if (lv(ctx, LV_SHA2)) {
            st = hash_new(sub(ctx, KS_A), HASH$K_SHA256);
            if ($VMS_STATUS_SUCCESS(st)) st = hash_new(sub(ctx, KS_B), HASH$K_SHA256);
        } else {
            st = sha3_new(sub(ctx, KS_A), SHA3$K_SHAKE256);
            if ($VMS_STATUS_SUCCESS(st)) st = sha3_new(sub(ctx, KS_B), SHA3$K_SHAKE256);
        }
        if (!$VMS_STATUS_SUCCESS(st)) lms_free(ctx);
    }
    return st;
}

/*
* Function: hss_keygen
*
* Description: An HSS key pair (RFC 8554, Algorithm 7, with the private key of
*              lms.h): the top tree's root from SEED and I of seed; pk = u32(L)
*              || LMS type || LM-OTS type || I || root. Types that are not of
*              the standard, strings of other lengths than the types give and
*              overlapping strings are program errors. SS$_NORMAL, or the
*              zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       types      dsc$descriptor_a *  const           IN
*       seed       dsc$descriptor *    const           IN
*       pk         dsc$descriptor *    -               IN/OUT
*       sk         dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, pk or
*               sk are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int hss_keygen(const struct dsc$descriptor_a *types, const struct dsc$descriptor *seed,
                        struct dsc$descriptor *pk, struct dsc$descriptor *sk)
{
    DSC_IN(seed);
    DSC_IN(pk);
    DSC_IN(sk);
    size_t l = types_levels(types), n = lms_col(lms_row(cr_l(types, 0)), LC_M), i;
    CR$CONTEXT(w);
    struct dsc64$descriptor s64, p64, k64;
    unsigned int st;
    PROGRAM_ERROR_IF(seed->dsc$w_length != n + 16, "HSS seed not n + 16 bytes");
    PROGRAM_ERROR_IF(pk->dsc$w_length != hss_pk_len(types) || sk->dsc$w_length != hss_sk_len(types),
                     "HSS key string not of the types' length");
    dsc64_of(&s64, seed);
    dsc64_of(&p64, pk);
    dsc64_of(&k64, sk);
    cr_dapart(&s64, &p64);
    cr_dapart(&s64, &k64);
    cr_dapart(&p64, &k64);
    st = lms_new(&w, cr_l(types, 0), cr_l(types, 1));
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_in(fld(&w, LF_SEED0), 0, &s64, 0, n);
        cr_in(fld(&w, LF_I0), 0, &s64, n, 16);
        tree(&w, 0);
        d_put(&k64, 0, 8, 0);
        d_put(&k64, 8, 4, l);
        for (i = 0; i < 2 * l; i++) d_put(&k64, 12 + 4 * i, 4, cr_l(types, i));
        cr_out(&k64, 12 + 8 * l, fld(&w, LF_SEED0), 0, n);
        cr_out(&k64, 12 + 8 * l + n, fld(&w, LF_I0), 0, 16);
        d_put(&p64, 0, 4, l);
        d_put(&p64, 4, 4, cr_l(types, 0));
        d_put(&p64, 8, 4, cr_l(types, 1));
        cr_out(&p64, 12, fld(&w, LF_I0), 0, 16);
        cr_out(&p64, 28, fld(&w, LF_ROOT), 0, n);
        lms_free(&w);
    }
    return st;
}

/*
* Function: sk_lt
*
* Description: The LMS type of level lvl of the private key s.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       lvl        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t sk_lt(const struct dsc64$descriptor *s, uint64_t lvl)
{
    DSC64_IN(s);
    return (uint32_t) d_get(s, 12 + 8 * lvl, 4);
}

/*
* Function: sk_ot
*
* Description: The LM-OTS type of level lvl of the private key s.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       lvl        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t sk_ot(const struct dsc64$descriptor *s, uint64_t lvl)
{
    DSC64_IN(s);
    return (uint32_t) d_get(s, 16 + 8 * lvl, 4);
}

/*
* Function: sk_ok
*
* Description: 1 if the private key s is well formed (lms.h): long enough for
*              its L, L from 1 to 8, every level's types known and all of one
*              hash and length, the length that of its types; 0 otherwise.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sk_ok(const struct dsc64$descriptor *s)
{
    DSC64_IN(s);
    uint64_t len = cr_dspan(s, 0, 0), l = 0, i;
    int ok = len >= 12;
    if (ok) {
        l = d_get(s, 8, 4);
        ok = l >= 1 && l <= HSS_LMAX && len >= 12 + 8 * l;
    }
    for (i = 0; ok && i < l; i++) {
        ok = pair_ok(sk_lt(s, i), sk_ot(s, i)) &&
             lms_col(lms_row(sk_lt(s, i)), LC_SHA) == lms_col(lms_row(sk_lt(s, 0)), LC_SHA) &&
             lms_col(lms_row(sk_lt(s, i)), LC_M) == lms_col(lms_row(sk_lt(s, 0)), LC_M);
    }
    if (ok) ok = len == 12 + 8 * l + lms_col(lms_row(sk_lt(s, 0)), LC_M) + 16;
    return ok;
}

/*
* Function: level_q
*
* Description: The leaf index of level lvl for the counter c (HSS: the
*              counter's bits from the top level down, h bits per level): c
*              shifted right by the heights of the levels below, its low h
*              bits. Levels whose index lies above bit 63 stay at leaf 0. The
*              types are those of the private key s, L levels.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       l          uint64_t            -               IN
*       lvl        uint64_t            -               IN
*       c          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t level_q(const struct dsc64$descriptor *s, uint64_t l, uint64_t lvl, uint64_t c)
{
    DSC64_IN(s);
    uint64_t below = 0, i, h = lms_col(lms_row(sk_lt(s, lvl)), LC_H), q = 0;
    for (i = lvl + 1; i < l; i++) below += lms_col(lms_row(sk_lt(s, i)), LC_H);
    if (below < 64) q = (c >> below) & (((uint64_t) 1 << h) - 1u);
    return (uint32_t) q;
}

/*
* Function: hss_sign
*
* Description: HSS signing (RFC 8554, Algorithm 8, with the private key of
*              lms.h and no state between calls): CR$_BADKEY for a private key
*              that is not well formed, CR$_KEYUSED when its counter has
*              reached 2^(sum of the heights) (or 2^64 - 1, where that sum is
*              64 or more). Otherwise the top level's SEED and I are taken,
*              then the counter advanced in sk - and on the last one-time key
*              SEED wiped from sk - before the signature is made: from the top,
*              for each level i: its SEED and I - the top's from sk, a lower
*              one's derived from the level above and the leaf that signs it;
*              its tree computed, which gives its root and the path of its leaf
*              q_i, put into its LMS signature with q_i and its type; below the
*              top, its public key put behind the LMS signature of level i - 1,
*              whose one-time key q_(i-1) then signs it. Last, the bottom
*              level's one-time key signs msg. A sig of another length than the
*              key's types give is a program error. SS$_NORMAL, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int hss_sign(struct dsc$descriptor *sk, const struct dsc64$descriptor *msg, struct dsc64$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC64_IN(sig);
    CR$CONTEXT(w);
    struct dsc64$descriptor k64, pv;
    uint64_t l = 0, c = 0, sumh = 0, i, n = 0, off = 4, prev = 0, siglen = 4;
    uint32_t lt, ot;
    unsigned int st = CR$_BADKEY;
    dsc64_of(&k64, sk);
    cr_dapart(&k64, sig);
    cr_dapart(msg, sig);
    if (sk_ok(&k64)) {
        l = d_get(&k64, 8, 4);
        c = d_get(&k64, 0, 8);
        n = lms_col(lms_row(sk_lt(&k64, 0)), LC_M);
        for (i = 0; i < l; i++) {
            sumh += lms_col(lms_row(sk_lt(&k64, i)), LC_H);
            siglen += lsig_len(sk_lt(&k64, i), sk_ot(&k64, i)) + (i + 1 < l ? pub_len(sk_lt(&k64, i + 1)) : 0);
        }
        PROGRAM_ERROR_IF(cr_dspan(sig, 0, 0) != siglen, "HSS signature string not of the key's length");
        st = (sumh < 64 ? c >= ((uint64_t) 1 << sumh) : c == UINT64_MAX) ? CR$_KEYUSED : SS$_NORMAL;
    }
    if (st == SS$_NORMAL) st = lms_new(&w, sk_lt(&k64, 0), sk_ot(&k64, 0));
    if (st == SS$_NORMAL) {
        cr_in(fld(&w, LF_SEED0), 0, &k64, 12 + 8 * l, n);
        cr_in(fld(&w, LF_I0), 0, &k64, 12 + 8 * l + n, 16);
        d_put(&k64, 0, 8, c + 1);
        if (sumh < 64 && c + 1 == ((uint64_t) 1 << sumh)) {
            cr_dview64(&pv, &k64, 12 + 8 * l, n);
            cr_dfill(&pv, 0);
        }
        d_put(sig, 0, 4, l - 1);
        for (i = 0; i < l; i++) {
            if (i > 0) {
                /* SEED and I of level i from level i - 1 (in slot (i - 1) mod 2) and its leaf */
                use_slot(&w, (unsigned int) ((i - 1) % 2));
                derive(&w, level_q(&k64, l, i - 1, c), J_SEED, fld(&w, i % 2 ? LF_SEED1 : LF_SEED0), 0);
                derive(&w, level_q(&k64, l, i - 1, c), J_I, fld(&w, LF_HASH), 0);
                cr_copy(fld(&w, i % 2 ? LF_I1 : LF_I0), 0, fld(&w, LF_HASH), 0, 16);
            }
            lt = sk_lt(&k64, i);
            ot = sk_ot(&k64, i);
            set_level(&w, lt, ot);
            use_slot(&w, (unsigned int) (i % 2));
            tree(&w, level_q(&k64, l, i, c));
            d_put(sig, off, 4, level_q(&k64, l, i, c));
            d_put(sig, off + 4 + ots_len(ot), 4, lt);
            cr_out(sig, off + 8 + ots_len(ot), fld(&w, LF_PATH), 0, lms_col(lms_row(lt), LC_H) * n);
            if (i > 0) {
                /* the public key of level i, right in front of its signature, signed by level i - 1 */
                d_put(sig, off - pub_len(lt), 4, lt);
                d_put(sig, off - pub_len(lt) + 4, 4, ot);
                cr_out(sig, off - pub_len(lt) + 8, fld(&w, i % 2 ? LF_I1 : LF_I0), 0, 16);
                cr_out(sig, off - pub_len(lt) + 24, fld(&w, LF_ROOT), 0, n);
                cr_dview64(&pv, sig, off - pub_len(lt), pub_len(lt));
                set_level(&w, sk_lt(&k64, i - 1), sk_ot(&k64, i - 1));
                use_slot(&w, (unsigned int) ((i - 1) % 2));
                ots_sign(&w, level_q(&k64, l, i - 1, c), &pv, sig, prev + 4);
            }
            prev = off;
            off += lsig_len(lt, ot) + (i + 1 < l ? pub_len(sk_lt(&k64, i + 1)) : 0);
        }
        set_level(&w, sk_lt(&k64, l - 1), sk_ot(&k64, l - 1));
        use_slot(&w, (unsigned int) ((l - 1) % 2));
        ots_sign(&w, level_q(&k64, l, l - 1, c), msg, sig, prev + 4);
        lms_free(&w);
    }
    return st;
}

/*
* Function: sig_extent
*
* Description: The length that the LMS signature from off of s gives itself
*              through its types (lsig_len), when s holds its q, LM-OTS
*              signature and LMS type and the types are known and of one hash;
*              0 otherwise. Whether the whole of it lies inside s is the
*              caller's to check.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t sig_extent(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    uint64_t len = cr_dspan(s, 0, 0), ext = 0;
    uint32_t ot = 0, lt;
    if (off + 8 <= len) {
        ot = (uint32_t) d_get(s, off + 4, 4);
        if (ots_row(ot) < OTS_ROWS && off + 8 + ots_len(ot) <= len) {
            lt = (uint32_t) d_get(s, off + 4 + ots_len(ot), 4);
            if (pair_ok(lt, ot)) ext = lsig_len(lt, ot);
        }
    }
    return ext;
}

/*
* Function: lms_check
*
* Description: LMS verification (RFC 8554, Algorithm 6a) of sig on msg under
*              key, both strings of exactly their lengths: keyerr (CR$_BADKEY
*              for a key the caller was given, CR$_BADSIG for one taken from an
*              HSS signature) for a key of unknown types, of types of two
*              hashes or of the wrong length; CR$_BADSIG for a signature of the
*              wrong length, of other types than the key's, of a leaf beyond
*              the tree, or whose one-time public key and path do not lead to
*              the key's root; SS$_NORMAL if they do; or the zone's failure.
*              The path is climbed from node 2^h + q: the node is the right
*              child where its number is odd.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       key        dsc64$descriptor *  const           IN
*       msg        dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       keyerr     unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key, msg or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int lms_check(const struct dsc64$descriptor *key, const struct dsc64$descriptor *msg,
                              const struct dsc64$descriptor *sig, unsigned int keyerr)
{
    DSC64_IN(key);
    DSC64_IN(msg);
    DSC64_IN(sig);
    CR$CONTEXT(w);
    const struct dsc$descriptor_a *node, *root;
    struct dsc64$descriptor v;
    uint64_t klen = cr_dspan(key, 0, 0), slen = cr_dspan(sig, 0, 0), path = 0;
    uint32_t lt = 0, ot = 0, q = 0, h = 0, m = 0, r, i;
    unsigned int st = keyerr;
    if (klen >= 8) {
        lt = (uint32_t) d_get(key, 0, 4);
        ot = (uint32_t) d_get(key, 4, 4);
        if (pair_ok(lt, ot) && klen == pub_len(lt)) st = SS$_NORMAL;
    }
    if (st == SS$_NORMAL) {
        h = lms_col(lms_row(lt), LC_H);
        m = lms_col(lms_row(lt), LC_M);
        st = CR$_BADSIG;
        if (slen == lsig_len(lt, ot) && d_get(sig, 4, 4) == ot && d_get(sig, 4 + ots_len(ot), 4) == lt) {
            q = (uint32_t) d_get(sig, 0, 4);
            path = 8 + ots_len(ot);
            if (q < (1u << h)) st = SS$_NORMAL;
        }
    }
    if (st == SS$_NORMAL) st = lms_new(&w, lt, ot);
    if (st == SS$_NORMAL) {
        node = fld(&w, LF_NODE);
        root = fld(&w, LF_ROOT);
        cr_in(fld(&w, LF_I0), 0, key, 8, 16);
        ots_pub_from_sig(&w, q, msg, sig, 4);
        r = (1u << h) + q;
        leaf(&w, r, root, 0);
        for (i = 0; i < h; i++) {
            if (r % 2 == 1) {
                cr_in(node, 0, sig, path + i * m, m);
                cr_copy(node, m, root, 0, m);
            } else {
                cr_copy(node, 0, root, 0, m);
                cr_in(node, m, sig, path + i * m, m);
            }
            r /= 2;
            inner(&w, r, root, 0);
        }
        cr_dview64(&v, key, 24, m);
        st = cr_eq_ct(root, 0, &v) ? SS$_NORMAL : CR$_BADSIG;
        lms_free(&w);
    }
    return st;
}

/*
* Function: lms_verify
*
* Description: LMS verification of sig on msg under the LMS public key pk
*              (lms_check): SS$_NORMAL, CR$_BADSIG, CR$_BADKEY, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lms_verify(const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                        const struct dsc64$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC64_IN(sig);
    struct dsc64$descriptor p64;
    dsc64_of(&p64, pk);
    return lms_check(&p64, msg, sig, CR$_BADKEY);
}

/*
* Function: hss_verify
*
* Description: HSS verification (RFC 8554, Algorithm 9): CR$_BADKEY for a pk
*              shorter than its L or with L outside 1 .. 8 (and lms_check's for
*              its LMS key); CR$_BADSIG unless sig holds L - 1 signed public
*              keys - each an LMS signature, as long as its types say, and the
*              public key behind it, of the hash and length of the top key's
*              type (SP 800-208, section 4) - then the LMS signature of msg, up
*              to its end. Each level's key checks the signature on the next
*              public key, the last one the signature on msg; the first failure
*              is the answer. SS$_NORMAL, or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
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
*   2026-12-17  Bruli       Claude       New: LMS and HSS (RFC 8554, SP 800-208)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int hss_verify(const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                        const struct dsc64$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC64_IN(sig);
    struct dsc64$descriptor p64, key, sv, pv;
    uint64_t slen = cr_dspan(sig, 0, 0), l = 0, i = 0, off = 4, ext = 0, plen = 0;
    uint32_t top = 0;
    unsigned int st = CR$_BADKEY;
    dsc64_of(&p64, pk);
    cr_dview64(&key, &p64, 0, 0);
    if (pk->dsc$w_length >= 4) {
        l = d_get(&p64, 0, 4);
        cr_dview64(&key, &p64, 4, pk->dsc$w_length - 4u);
        if (pk->dsc$w_length >= 8) top = (uint32_t) d_get(&p64, 4, 4);
        if (l >= 1 && l <= HSS_LMAX) st = SS$_NORMAL;
    }
    if (st == SS$_NORMAL) {
        st = CR$_BADSIG;
        if (slen >= 4 && d_get(sig, 0, 4) + 1 == l) st = SS$_NORMAL;
    }
    while (st == SS$_NORMAL && i + 1 < l) {
        ext = sig_extent(sig, off);
        st = CR$_BADSIG;
        if (ext != 0 && off + ext + 8 <= slen && same_hash((uint32_t) d_get(sig, off + ext, 4), top)) {
            plen = pub_len((uint32_t) d_get(sig, off + ext, 4));
            if (off + ext + plen <= slen) st = SS$_NORMAL;
        }
        if (st == SS$_NORMAL) {
            cr_dview64(&sv, sig, off, ext);
            cr_dview64(&pv, sig, off + ext, plen);
            st = lms_check(&key, &pv, &sv, i == 0 ? CR$_BADKEY : CR$_BADSIG);
            cr_dview64(&key, sig, off + ext, plen);
            off += ext + plen;
            i++;
        }
    }
    if (st == SS$_NORMAL) {
        cr_dview64(&sv, sig, off, slen - off);
        st = lms_check(&key, msg, &sv, l == 1 ? CR$_BADKEY : CR$_BADSIG);
    }
    return st;
}
