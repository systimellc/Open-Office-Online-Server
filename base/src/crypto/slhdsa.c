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
 * slhdsa.c - SLH-DSA (FIPS 205). slhdsa.h says what it is for, what comes
 * from the caller, and what is a data error.
 *
 * The structure, bottom up, each with its section of FIPS 205:
 *   - WOTS+ (5): a one-time signature on n bytes; a message digit d moves
 *     a hash chain d steps from a secret start, the public key hashes the
 *     ends of all len = 2n + 3 chains together (w = 16, lg_w = 4);
 *   - XMSS (6): 2^h' WOTS+ keys under one Merkle tree; a signature is one
 *     WOTS+ signature and the authentication path to the root;
 *   - the hypertree (7): d layers of XMSS trees, each signing the root of
 *     the tree below; the top root is PK.root;
 *   - FORS (8): a few-time signature on the message digest - k trees of
 *     2^a secret leaves, one leaf revealed per tree - whose public key the
 *     hypertree signs;
 *   - SLH-DSA (9, 10): the digest chooses the FORS key and the hypertree
 *     path; R randomises it.
 * The trees are computed without recursion: tree_node walks the leaves of
 * a subtree from the left and merges equal heights on a stack (STACK, HT),
 * which gives the node the recursive xmss_node and fors_node (Algorithms
 * 9, 15) define.
 *
 * The tweakable hash functions (11): every call is keyed by PK.seed and an
 * address ADRS (4.2, 32 bytes: layer, tree, type, then three words whose
 * meaning the type decides). SHAKE sets: SHAKE256(PK.seed || ADRS || M).
 * SHA2 sets: SHA-256 or SHA-512 of PK.seed padded with zeros to the
 * block, the compressed address ADRSc (22 bytes), M - cut to n bytes; the
 * first block is the same for every call, so it is absorbed once into a
 * "seeded" digest and copied (hash_copy) for each call - one compression
 * instead of two for F. Category 1 uses SHA-256 throughout; categories 3
 * and 5 use SHA-512 for H, T, H_msg and PRF_msg, SHA-256 for F and PRF
 * (11.2.2).
 *
 * Bit order: base_2b (Algorithm 4) reads bytes most significant bit first -
 * unlike the lattice schemes - and every integer in an address or a digest
 * is big-endian.
 *
 * The work context (cr.h) of one call, made at its start and freed - wiped
 * - before it returns, sized for the parameter set (a table per n and
 * variant):
 *
 *   SF_VARS   quadwords: the parameter set, the form of M' (0 internal: the
 *             caller's string; 1 pure; 2 pre-hash), the pre-hash function,
 *             then the set's row of k_sets - looked up once by slh_new, as
 *             the inner loops ask for n and the like millions of times
 *   SF_SUB    context descriptors: SHAKE: the sponge; SHA2: SHA-256 seeded,
 *             SHA-256 working, and for n > 16 SHA-512 seeded and SHA-512
 *             working. Between two uses a working digest is always empty -
 *             hash_end leaves it so - and th starts it from its seeded copy
 *   SF_PKSEED, SF_SKSEED, SF_SKPRF, SF_ROOT  bytes: the keys' n-byte parts
 *   SF_ADRS   bytes: the address being used
 *   SF_ADRS2  bytes: a second address (the PRF and public-key addresses of
 *             WOTS+ and FORS are derived from the first)
 *   SF_ADRSC  bytes: the compressed address of the SHA2 sets
 *   SF_WOTS   bytes: the len chain ends of WOTS+
 *   SF_MSG    bytes: the len base-16 digits of a WOTS+ message
 *   SF_STACK  bytes: hmax + 1 nodes of tree_node's stack
 *   SF_HT     longwords: their heights
 *   SF_NODE   bytes: two nodes side by side, the input of H
 *   SF_N0     bytes: the running node of a path to the root
 *   SF_TMP    bytes: a chain value, a secret leaf
 *   SF_MA, SF_MB  bytes: the n-byte message of the hypertree layer and the
 *             root of the one below
 *   SF_DIGEST bytes: H_msg's m bytes
 *   SF_R      bytes: the randomizer R
 *   SF_ROOTS  bytes: the k roots of FORS
 *   SF_IDX    longwords: the k FORS indices
 *   SF_HASH   bytes: a SHA-2 digest before it is cut to n
 *   SF_MGF    bytes: the seed of MGF1 and its counter
 *   SF_PRE    bytes: the head of M' (domain byte, |ctx|, OID, PH(M)), as in
 *             mldsa.c
 */
#include "slhdsa.h"
#include "hash.h"
#include "hmac.h"
#include "sha3.h"
#include "cr_int.h"

#define SF_VARS   1
#define SF_SUB    2
#define SF_PKSEED 3
#define SF_SKSEED 4
#define SF_SKPRF  5
#define SF_ROOT   6
#define SF_ADRS   7
#define SF_ADRS2  8
#define SF_ADRSC  9
#define SF_WOTS   10
#define SF_MSG    11
#define SF_STACK  12
#define SF_HT     13
#define SF_NODE   14
#define SF_N0     15
#define SF_TMP    16
#define SF_MA     17
#define SF_MB     18
#define SF_DIGEST 19
#define SF_R      20
#define SF_ROOTS  21
#define SF_IDX    22
#define SF_HASH   23
#define SF_MGF    24
#define SF_PRE    25

/* the elements of SF_VARS: the set, the form of M', the pre-hash function,
 * then the set's PC_N columns of k_sets from SV_PRM */
#define SV_SET  0
#define SV_MODE 1
#define SV_PH   2
#define SV_PRM  3

/* the digests of SF_SUB */
#define KS_S256   0           /* SHA2: SHA-256 seeded; SHAKE: the sponge */
#define KS_W256   1
#define KS_S512   2
#define KS_W512   3

/* the address types (FIPS 205, 4.2) */
#define WOTS_HASH  0
#define WOTS_PK    1
#define TREE       2
#define FORS_TREE  3
#define FORS_ROOTS 4
#define WOTS_PRF   5
#define FORS_PRF   6

/* the tweakable hash functions */
#define TH_F   0
#define TH_H   1
#define TH_T   2
#define TH_PRF 3

#define SLH_LAYOUT(n, len, hmax, k, m)                                                      \
    DSC$K_DTYPE_QU, 13, 0,             /* SF_VARS   */                                      \
    DSC$K_DTYPE_DSC, 4, 0,             /* SF_SUB    */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_PKSEED */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_SKSEED */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_SKPRF  */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_ROOT   */                                      \
    DSC$K_DTYPE_BU, 32, 0,             /* SF_ADRS   */                                      \
    DSC$K_DTYPE_BU, 32, 0,             /* SF_ADRS2  */                                      \
    DSC$K_DTYPE_BU, 22, 0,             /* SF_ADRSC  */                                      \
    DSC$K_DTYPE_BU, (len) * (n), 0,    /* SF_WOTS   */                                      \
    DSC$K_DTYPE_BU, (len), 0,          /* SF_MSG    */                                      \
    DSC$K_DTYPE_BU, ((hmax) + 1) * (n), 0, /* SF_STACK */                                   \
    DSC$K_DTYPE_LU, (hmax) + 1, 0,     /* SF_HT     */                                      \
    DSC$K_DTYPE_BU, 2 * (n), 0,        /* SF_NODE   */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_N0     */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_TMP    */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_MA     */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_MB     */                                      \
    DSC$K_DTYPE_BU, (m), 0,            /* SF_DIGEST */                                      \
    DSC$K_DTYPE_BU, (n), 0,            /* SF_R      */                                      \
    DSC$K_DTYPE_BU, (k) * (n), 0,      /* SF_ROOTS  */                                      \
    DSC$K_DTYPE_LU, (k), 0,            /* SF_IDX    */                                      \
    DSC$K_DTYPE_BU, 64, 0,             /* SF_HASH   */                                      \
    DSC$K_DTYPE_BU, 2 * (n) + 68, 0,   /* SF_MGF    */                                      \
    DSC$K_DTYPE_BU, 80, 0              /* SF_PRE    */
static const unsigned int k_lay128s[] = { SLH_LAYOUT(16, 35, 12, 14, 30) };
static const unsigned int k_lay128f[] = { SLH_LAYOUT(16, 35, 6, 33, 34) };
static const unsigned int k_lay192s[] = { SLH_LAYOUT(24, 51, 14, 17, 39) };
static const unsigned int k_lay192f[] = { SLH_LAYOUT(24, 51, 8, 33, 42) };
static const unsigned int k_lay256s[] = { SLH_LAYOUT(32, 67, 14, 22, 47) };
static const unsigned int k_lay256f[] = { SLH_LAYOUT(32, 67, 9, 35, 49) };
CR$TABLE(k_lay128s_d, DSC$K_DTYPE_LU, 4, k_lay128s);
CR$TABLE(k_lay128f_d, DSC$K_DTYPE_LU, 4, k_lay128f);
CR$TABLE(k_lay192s_d, DSC$K_DTYPE_LU, 4, k_lay192s);
CR$TABLE(k_lay192f_d, DSC$K_DTYPE_LU, 4, k_lay192f);
CR$TABLE(k_lay256s_d, DSC$K_DTYPE_LU, 4, k_lay256s);
CR$TABLE(k_lay256f_d, DSC$K_DTYPE_LU, 4, k_lay256f);

/* the parameter sets (FIPS 205, 11, Table 2), one row each: SHA2 (1) or
 * SHAKE (0), n, h, d, h', a, k, m, and which layout (0 .. 5 for 128s ..
 * 256f) */
#define PC_SET  0
#define PC_SHA2 1
#define PC_NN   2
#define PC_H    3
#define PC_D    4
#define PC_HP   5
#define PC_A    6
#define PC_K    7
#define PC_M    8
#define PC_LAY  9
#define PC_N    10
#define ROWS    12
static const unsigned int k_sets[ROWS * PC_N] = {
    SLHDSA$K_SHA2_128S, 1, 16, 63, 7, 9, 12, 14, 30, 0,
    SLHDSA$K_SHAKE_128S, 0, 16, 63, 7, 9, 12, 14, 30, 0,
    SLHDSA$K_SHA2_128F, 1, 16, 66, 22, 3, 6, 33, 34, 1,
    SLHDSA$K_SHAKE_128F, 0, 16, 66, 22, 3, 6, 33, 34, 1,
    SLHDSA$K_SHA2_192S, 1, 24, 63, 7, 9, 14, 17, 39, 2,
    SLHDSA$K_SHAKE_192S, 0, 24, 63, 7, 9, 14, 17, 39, 2,
    SLHDSA$K_SHA2_192F, 1, 24, 66, 22, 3, 8, 33, 42, 3,
    SLHDSA$K_SHAKE_192F, 0, 24, 66, 22, 3, 8, 33, 42, 3,
    SLHDSA$K_SHA2_256S, 1, 32, 64, 8, 8, 14, 22, 47, 4,
    SLHDSA$K_SHAKE_256S, 0, 32, 64, 8, 8, 14, 22, 47, 4,
    SLHDSA$K_SHA2_256F, 1, 32, 68, 17, 4, 9, 35, 49, 5,
    SLHDSA$K_SHAKE_256F, 0, 32, 68, 17, 4, 9, 35, 49, 5
};
CR$TABLE(k_sets_d, DSC$K_DTYPE_LU, 4, k_sets);

/*
* Function: prm
*
* Description: Column col of the row of param in the table of parameter sets; a
*              param that is not one of the twelve is a program error. Every
*              row is looked at.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int prm(unsigned int param, unsigned int col)
{
    size_t r, row = ROWS;
    for (r = 0; r < ROWS; r++) {
        if (cr_l(&k_sets_d, PC_N * r + PC_SET) == param) row = r;
    }
    PROGRAM_ERROR_IF(row == ROWS, "not an SLH-DSA parameter set");
    return cr_l(&k_sets_d, PC_N * row + col);
}

/*
* Function: slhdsa_n
*
* Description: n of param: 16, 24 or 32.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t slhdsa_n(unsigned int param)
{
    return prm(param, PC_NN);
}

/*
* Function: slhdsa_pk_len
*
* Description: The public key length of param: PK.seed and PK.root, 2 n.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t slhdsa_pk_len(unsigned int param)
{
    return 2u * prm(param, PC_NN);
}

/*
* Function: slhdsa_sk_len
*
* Description: The private key length of param: SK.seed, SK.prf, PK.seed,
*              PK.root, 4 n.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t slhdsa_sk_len(unsigned int param)
{
    return 4u * prm(param, PC_NN);
}

/*
* Function: slhdsa_sig_len
*
* Description: The signature length of param (FIPS 205, Table 2): R, the k (1 +
*              a) nodes of FORS, the h nodes of the authentication paths and
*              the d WOTS+ signatures of len nodes - (1 + k (1 + a) + h + d
*              len) n, len = 2n + 3.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t slhdsa_sig_len(unsigned int param)
{
    size_t n = prm(param, PC_NN);
    return (1u + prm(param, PC_K) * (1u + prm(param, PC_A)) + prm(param, PC_H) + prm(param, PC_D) * (2u * n + 3u)) * n;
}

/*
* Function: fld
*
* Description: The array f (SF_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_SLHDSA, f);
}

/*
* Function: sub
*
* Description: The digest i (KS_...) of the work context ctx.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_SLHDSA, SF_SUB), i);
}

/*
* Function: cp
*
* Description: Column col of the parameter set of the work context ctx, from
*              the copy slh_new put into SF_VARS.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       col        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cp(const struct dsc$descriptor_a *ctx, unsigned int col)
{
    return (unsigned int) cr_q(fld(ctx, SF_VARS), SV_PRM + col);
}

/*
* Function: a_layer
*
* Description: setLayerAddress (FIPS 205, Table 1): bytes 0 - 3 of the address
*              a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       l          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_layer(const struct dsc$descriptor_a *a, uint32_t l)
{
    cr_sbe32(a, 0, l);
}

/*
* Function: a_tree
*
* Description: setTreeAddress: bytes 4 - 15 of a, the tree index as 12 bytes
*              big-endian (no index reaches 2^64: the four high bytes are
*              zero).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       t          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_tree(const struct dsc$descriptor_a *a, uint64_t t)
{
    cr_sbe32(a, 4, 0);
    cr_sbe64(a, 8, t);
}

/*
* Function: a_type
*
* Description: setTypeAndClear: the type into bytes 16 - 19 of a, bytes 20 - 31
*              zeroed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       y          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_type(const struct dsc$descriptor_a *a, uint32_t y)
{
    cr_sbe32(a, 16, y);
    cr_sbe32(a, 20, 0);
    cr_sbe32(a, 24, 0);
    cr_sbe32(a, 28, 0);
}

/*
* Function: a_keypair
*
* Description: setKeyPairAddress: bytes 20 - 23 of a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_keypair(const struct dsc$descriptor_a *a, uint32_t i)
{
    cr_sbe32(a, 20, i);
}

/*
* Function: a_chain
*
* Description: setChainAddress and setTreeHeight: bytes 24 - 27 of a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_chain(const struct dsc$descriptor_a *a, uint32_t i)
{
    cr_sbe32(a, 24, i);
}

/*
* Function: a_index
*
* Description: setHashAddress and setTreeIndex: bytes 28 - 31 of a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_index(const struct dsc$descriptor_a *a, uint32_t i)
{
    cr_sbe32(a, 28, i);
}

/*
* Function: a_get_keypair
*
* Description: getKeyPairAddress of a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t a_get_keypair(const struct dsc$descriptor_a *a)
{
    return cr_be32(a, 20);
}

/*
* Function: a_get_index
*
* Description: getTreeIndex of a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t a_get_index(const struct dsc$descriptor_a *a)
{
    return cr_be32(a, 28);
}

/*
* Function: a_derive
*
* Description: Starts the second address of ctx as the first with another type
*              and the first's key pair address - the skADRS, wotspkADRS and
*              forspkADRS of Algorithms 6, 7, 14 and 17.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       y          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void a_derive(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a, uint32_t y)
{
    const struct dsc$descriptor_a *a2 = fld(ctx, SF_ADRS2);
    uint32_t kp = a_get_keypair(a);
    cr_copy(a2, 0, a, 0, 32);
    a_type(a2, y);
    a_keypair(a2, kp);
}

/*
* Function: th
*
* Description: The tweakable hash kind (TH_F, TH_H, TH_T, TH_PRF; FIPS 205,
*              11.1 and 11.2) of in under the address a, into the n bytes of
*              out at ooff. SHAKE: SHAKE256(PK.seed || ADRS || in). SHA2: the
*              seeded digest copied, ADRSc and in added, the digest cut to n
*              bytes; SHA-512 for H and T when n > 16, SHA-256 otherwise. out
*              may be the array in describes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       kind       unsigned int        -               IN
*       a          dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void th(const struct dsc$descriptor_a *ctx, unsigned int kind, const struct dsc$descriptor_a *a,
               const struct dsc64$descriptor *in, const struct dsc$descriptor_a *out, size_t ooff)
{
    DSC64_IN(in);
    size_t n = cp(ctx, PC_NN);
    int wide = (kind == TH_H || kind == TH_T) && n > 16;
    const struct dsc$descriptor_a *ac = fld(ctx, SF_ADRSC), *hs = fld(ctx, SF_HASH);
    struct dsc64$descriptor v;
    struct dsc$descriptor dv;
    if (cp(ctx, PC_SHA2)) {
        hash_copy(sub(ctx, wide ? KS_W512 : KS_W256), sub(ctx, wide ? KS_S512 : KS_S256));
        cr_bs(ac, 0, cr_b(a, 3));
        cr_copy(ac, 1, a, 8, 8);
        cr_bs(ac, 9, cr_b(a, 19));
        cr_copy(ac, 10, a, 20, 12);
        cr_view64(&v, ac, 0, 22);
        hash_add(sub(ctx, wide ? KS_W512 : KS_W256), &v);
        hash_add(sub(ctx, wide ? KS_W512 : KS_W256), in);
        cr_view(&dv, hs, 0, wide ? 64 : 32);
        hash_end(sub(ctx, wide ? KS_W512 : KS_W256), &dv);
        cr_copy(out, ooff, hs, 0, n);
    } else {
        sha3_reset(sub(ctx, KS_S256));
        cr_view64(&v, fld(ctx, SF_PKSEED), 0, n);
        sha3_add(sub(ctx, KS_S256), &v);
        cr_view64(&v, a, 0, 32);
        sha3_add(sub(ctx, KS_S256), &v);
        sha3_add(sub(ctx, KS_S256), in);
        cr_view64(&v, out, ooff, n);
        sha3_squeeze(sub(ctx, KS_S256), &v);
    }
}

/*
* Function: th_arr
*
* Description: th on the n bytes of the array src at soff.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       kind       unsigned int        -               IN
*       a          dsc$descriptor_a *  const           IN
*       src        dsc$descriptor_a *  const           IN
*       soff       size_t              -               IN
*       len        size_t              -               IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void th_arr(const struct dsc$descriptor_a *ctx, unsigned int kind, const struct dsc$descriptor_a *a,
                   const struct dsc$descriptor_a *src, size_t soff, size_t len, const struct dsc$descriptor_a *out,
                   size_t ooff)
{
    struct dsc64$descriptor v;
    cr_view64(&v, src, soff, len);
    th(ctx, kind, a, &v, out, ooff);
}

/*
* Function: chain
*
* Description: chain (FIPS 205, Algorithm 5) on the n bytes of SF_TMP, in
*              place: s steps of F from step i, the hash address of a set to
*              each step.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*       s          uint32_t            -               IN
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void chain(const struct dsc$descriptor_a *ctx, uint32_t i, uint32_t s, const struct dsc$descriptor_a *a)
{
    size_t n = cp(ctx, PC_NN);
    uint32_t j;
    for (j = i; j < i + s; j++) {
        a_index(a, j);
        th_arr(ctx, TH_F, a, fld(ctx, SF_TMP), 0, n, fld(ctx, SF_TMP), 0);
    }
}

/*
* Function: wots_digits
*
* Description: The len base-16 digits of the n-byte WOTS+ message in the array
*              m at moff, with its checksum, into SF_MSG (FIPS 205, Algorithm 7
*              lines 1 - 9): base_2b(M, 4, 2n), then the checksum sum(15 -
*              digit) shifted left by 4 and read as three more digits from its
*              two bytes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       moff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_digits(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t moff)
{
    const struct dsc$descriptor_a *msg = fld(ctx, SF_MSG);
    size_t n = cp(ctx, PC_NN), i;
    uint32_t csum = 0, b;
    for (i = 0; i < n; i++) {
        b = cr_b(m, moff + i);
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
* Function: wots_pkgen
*
* Description: wots_pkGen (FIPS 205, Algorithm 6) for the address a (type
*              WOTS_HASH, key pair set) into the n bytes of out at ooff: each
*              chain's secret start PRF(PK.seed, SK.seed, skADRS), chained 15
*              steps, the ends hashed with T_len under wotspkADRS.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_pkgen(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a,
                       const struct dsc$descriptor_a *out, size_t ooff)
{
    const struct dsc$descriptor_a *a2 = fld(ctx, SF_ADRS2);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3, i;
    for (i = 0; i < len; i++) {
        a_derive(ctx, a, WOTS_PRF);
        a_chain(a2, (uint32_t) i);
        th_arr(ctx, TH_PRF, a2, fld(ctx, SF_SKSEED), 0, n, fld(ctx, SF_TMP), 0);
        a_chain(a, (uint32_t) i);
        chain(ctx, 0, 15, a);
        cr_copy(fld(ctx, SF_WOTS), i * n, fld(ctx, SF_TMP), 0, n);
    }
    a_derive(ctx, a, WOTS_PK);
    th_arr(ctx, TH_T, a2, fld(ctx, SF_WOTS), 0, len * n, out, ooff);
}

/*
* Function: wots_sign
*
* Description: wots_sign (FIPS 205, Algorithm 7) of the n-byte message in m at
*              moff for the address a, into the len n bytes of sig at soff:
*              chain i moved digit i steps from its secret start.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       moff       size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_sign(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t moff,
                      const struct dsc$descriptor_a *a, const struct dsc64$descriptor *sig, uint64_t soff)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *a2 = fld(ctx, SF_ADRS2);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3, i;
    wots_digits(ctx, m, moff);
    for (i = 0; i < len; i++) {
        a_derive(ctx, a, WOTS_PRF);
        a_chain(a2, (uint32_t) i);
        th_arr(ctx, TH_PRF, a2, fld(ctx, SF_SKSEED), 0, n, fld(ctx, SF_TMP), 0);
        a_chain(a, (uint32_t) i);
        chain(ctx, 0, cr_b(fld(ctx, SF_MSG), i), a);
        cr_out(sig, soff + i * n, fld(ctx, SF_TMP), 0, n);
    }
}

/*
* Function: wots_pk_from_sig
*
* Description: wots_pkFromSig (FIPS 205, Algorithm 8): the WOTS+ public key a
*              signature at soff of sig implies for the n-byte message in m at
*              moff, into the n bytes of out at ooff - each chain completed
*              from digit i to 15.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*       m          dsc$descriptor_a *  const           IN
*       moff       size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wots_pk_from_sig(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *sig, uint64_t soff,
                             const struct dsc$descriptor_a *m, size_t moff, const struct dsc$descriptor_a *a,
                             const struct dsc$descriptor_a *out, size_t ooff)
{
    DSC64_IN(sig);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3, i;
    uint32_t d;
    wots_digits(ctx, m, moff);
    for (i = 0; i < len; i++) {
        d = cr_b(fld(ctx, SF_MSG), i);
        cr_in(fld(ctx, SF_TMP), 0, sig, soff + i * n, n);
        a_chain(a, (uint32_t) i);
        chain(ctx, d, 15u - d, a);
        cr_copy(fld(ctx, SF_WOTS), i * n, fld(ctx, SF_TMP), 0, n);
    }
    a_derive(ctx, a, WOTS_PK);
    th_arr(ctx, TH_T, fld(ctx, SF_ADRS2), fld(ctx, SF_WOTS), 0, len * n, out, ooff);
}

/*
* Function: fors_skgen
*
* Description: fors_skGen (FIPS 205, Algorithm 14): the secret FORS leaf idx
*              for the address a (type FORS_TREE) into the n bytes of out at
*              ooff.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       idx        uint32_t            -               IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fors_skgen(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a, uint32_t idx,
                       const struct dsc$descriptor_a *out, size_t ooff)
{
    const struct dsc$descriptor_a *a2 = fld(ctx, SF_ADRS2);
    a_derive(ctx, a, FORS_PRF);
    a_index(a2, idx);
    th_arr(ctx, TH_PRF, a2, fld(ctx, SF_SKSEED), 0, cp(ctx, PC_NN), out, ooff);
}

/*
* Function: tree_node
*
* Description: The node of height z and index i of an XMSS tree (fors 0:
*              xmss_node, FIPS 205 Algorithm 9) or of the FORS trees (fors 1:
*              fors_node, Algorithm 15) for the address a, into the n bytes of
*              out at ooff. The 2^z leaves below it are computed from the left
*              - a WOTS+ public key, or F of a secret leaf - and pushed on
*              SF_STACK; while the two top nodes have the same height they are
*              popped and their parent H(left || right) pushed, the address set
*              to its height and index (leaf >> height). After the last leaf
*              the stack holds the one node of height z.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       i          uint32_t            -               IN
*       z          uint32_t            -               IN
*       fors       int                 -               IN
*       a          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void tree_node(const struct dsc$descriptor_a *ctx, uint32_t i, uint32_t z, int fors,
                      const struct dsc$descriptor_a *a, const struct dsc$descriptor_a *out, size_t ooff)
{
    const struct dsc$descriptor_a *st = fld(ctx, SF_STACK), *ht = fld(ctx, SF_HT), *node = fld(ctx, SF_NODE);
    size_t n = cp(ctx, PC_NN), sp = 0;
    uint32_t t, leaf, h;
    for (t = 0; t < (1u << z); t++) {
        leaf = (i << z) + t;
        if (fors) {
            fors_skgen(ctx, a, leaf, fld(ctx, SF_TMP), 0);
            a_chain(a, 0);
            a_index(a, leaf);
            th_arr(ctx, TH_F, a, fld(ctx, SF_TMP), 0, n, st, sp * n);
        } else {
            a_type(a, WOTS_HASH);
            a_keypair(a, leaf);
            wots_pkgen(ctx, a, st, sp * n);
        }
        cr_ls(ht, sp, 0);
        sp++;
        while (sp >= 2 && cr_l(ht, sp - 1) == cr_l(ht, sp - 2)) {
            h = cr_l(ht, sp - 1) + 1u;
            cr_copy(node, 0, st, (sp - 2) * n, n);
            cr_copy(node, n, st, (sp - 1) * n, n);
            if (!fors) a_type(a, TREE);
            a_chain(a, h);
            a_index(a, leaf >> h);
            th_arr(ctx, TH_H, a, node, 0, 2 * n, st, (sp - 2) * n);
            cr_ls(ht, sp - 2, h);
            sp--;
        }
    }
    cr_copy(out, ooff, st, 0, n);
}

/*
* Function: climb
*
* Description: Climbs from the leaf node in SF_N0 at index idx to the root of a
*              tree of height hgt, with the authentication path at aoff of sig
*              (FIPS 205, Algorithm 11 lines 6 - 15 and Algorithm 17 lines 8 -
*              17): at height j + 1 the parent of N0 and the path node, N0 left
*              where bit j of idx is 0; the address's index halves on the way.
*              The root is left in SF_N0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       idx        uint32_t            -               IN
*       hgt        uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       aoff       uint64_t            -               IN
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void climb(const struct dsc$descriptor_a *ctx, uint32_t idx, uint32_t hgt, const struct dsc64$descriptor *sig,
                  uint64_t aoff, const struct dsc$descriptor_a *a)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *node = fld(ctx, SF_NODE), *n0 = fld(ctx, SF_N0);
    size_t n = cp(ctx, PC_NN);
    uint32_t j;
    for (j = 0; j < hgt; j++) {
        a_chain(a, j + 1u);
        if (((idx >> j) & 1u) == 0) {
            a_index(a, a_get_index(a) / 2u);
            cr_copy(node, 0, n0, 0, n);
            cr_in(node, n, sig, aoff + j * n, n);
        } else {
            a_index(a, (a_get_index(a) - 1u) / 2u);
            cr_in(node, 0, sig, aoff + j * n, n);
            cr_copy(node, n, n0, 0, n);
        }
        th_arr(ctx, TH_H, a, node, 0, 2 * n, n0, 0);
    }
}

/*
* Function: xmss_sign
*
* Description: xmss_sign (FIPS 205, Algorithm 10) of the n-byte message in m at
*              moff with leaf idx, the address a (layer and tree set), into sig
*              at soff: the authentication path (node idx >> j xor 1 of each
*              height j) behind the WOTS+ signature.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       m          dsc$descriptor_a *  const           IN
*       moff       size_t              -               IN
*       idx        uint32_t            -               IN
*       a          dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xmss_sign(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *m, size_t moff, uint32_t idx,
                      const struct dsc$descriptor_a *a, const struct dsc64$descriptor *sig, uint64_t soff)
{
    DSC64_IN(sig);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3;
    uint32_t hp = cp(ctx, PC_HP), j;
    for (j = 0; j < hp; j++) {
        tree_node(ctx, (idx >> j) ^ 1u, j, 0, a, fld(ctx, SF_TMP), 0);
        cr_out(sig, soff + (len + j) * n, fld(ctx, SF_TMP), 0, n);
    }
    a_type(a, WOTS_HASH);
    a_keypair(a, idx);
    wots_sign(ctx, m, moff, a, sig, soff);
}

/*
* Function: xmss_pk_from_sig
*
* Description: xmss_pkFromSig (FIPS 205, Algorithm 11): the root implied by the
*              XMSS signature at soff of sig on the n-byte message in m at moff
*              with leaf idx, into the n bytes of out at ooff.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       idx        uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*       m          dsc$descriptor_a *  const           IN
*       moff       size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void xmss_pk_from_sig(const struct dsc$descriptor_a *ctx, uint32_t idx, const struct dsc64$descriptor *sig,
                             uint64_t soff, const struct dsc$descriptor_a *m, size_t moff,
                             const struct dsc$descriptor_a *a, const struct dsc$descriptor_a *out, size_t ooff)
{
    DSC64_IN(sig);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3;
    a_type(a, WOTS_HASH);
    a_keypair(a, idx);
    wots_pk_from_sig(ctx, sig, soff, m, moff, a, fld(ctx, SF_N0), 0);
    a_type(a, TREE);
    a_index(a, idx);
    climb(ctx, idx, cp(ctx, PC_HP), sig, soff + len * n, a);
    cr_copy(out, ooff, fld(ctx, SF_N0), 0, n);
}

/*
* Function: low_bits
*
* Description: The leaf index on the next layer up, from the tree index t (FIPS
*              205, Algorithm 12 line 9): its low h' bits. The tree index of
*              that layer is the rest, t >> h' (line 10), which the callers
*              shift themselves.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       t          uint64_t  -               IN
*       hp         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t low_bits(uint64_t t, uint32_t hp)
{
    return (uint32_t) (t & ((1u << hp) - 1u));
}

/*
* Function: ht_sign
*
* Description: ht_sign (FIPS 205, Algorithm 12) of the n-byte message in SF_MA
*              with the tree index it and leaf il, into sig at soff: an XMSS
*              signature on each layer, each signing the root of the one below
*              (kept in SF_MB, then moved to SF_MA).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       it         uint64_t            -               IN
*       il         uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ht_sign(const struct dsc$descriptor_a *ctx, uint64_t it, uint32_t il, const struct dsc64$descriptor *sig,
                    uint64_t soff)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *a = fld(ctx, SF_ADRS), *ma = fld(ctx, SF_MA), *mb = fld(ctx, SF_MB);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3;
    uint32_t hp = cp(ctx, PC_HP), d = cp(ctx, PC_D), j;
    uint64_t step = (hp + len) * n;
    cr_wipe(a);
    a_tree(a, it);
    xmss_sign(ctx, ma, 0, il, a, sig, soff);
    xmss_pk_from_sig(ctx, il, sig, soff, ma, 0, a, mb, 0);
    for (j = 1; j < d; j++) {
        cr_copy(ma, 0, mb, 0, n);
        il = low_bits(it, hp);
        it >>= hp;
        a_layer(a, j);
        a_tree(a, it);
        xmss_sign(ctx, ma, 0, il, a, sig, soff + j * step);
        if (j < d - 1u) xmss_pk_from_sig(ctx, il, sig, soff + j * step, ma, 0, a, mb, 0);
    }
}

/*
* Function: ht_verify
*
* Description: ht_verify (FIPS 205, Algorithm 13) of the hypertree signature at
*              soff of sig on the n-byte message in SF_MA with tree index it
*              and leaf il: 1 if the top root it implies is PK.root.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       it         uint64_t            -               IN
*       il         uint32_t            -               IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ht_verify(const struct dsc$descriptor_a *ctx, uint64_t it, uint32_t il, const struct dsc64$descriptor *sig,
                     uint64_t soff)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *a = fld(ctx, SF_ADRS), *ma = fld(ctx, SF_MA), *mb = fld(ctx, SF_MB);
    size_t n = cp(ctx, PC_NN), len = 2 * n + 3;
    uint32_t hp = cp(ctx, PC_HP), d = cp(ctx, PC_D), j;
    uint64_t step = (hp + len) * n;
    struct dsc64$descriptor v;
    cr_wipe(a);
    a_tree(a, it);
    xmss_pk_from_sig(ctx, il, sig, soff, ma, 0, a, mb, 0);
    for (j = 1; j < d; j++) {
        cr_copy(ma, 0, mb, 0, n);
        il = low_bits(it, hp);
        it >>= hp;
        a_layer(a, j);
        a_tree(a, it);
        xmss_pk_from_sig(ctx, il, sig, soff + j * step, ma, 0, a, mb, 0);
    }
    cr_view64(&v, mb, 0, n);
    return cr_eq_ct(fld(ctx, SF_ROOT), 0, &v);
}

/*
* Function: fors_indices
*
* Description: The k FORS indices of the message digest md (the first ceil(k a
*              / 8) bytes of SF_DIGEST) into SF_IDX: base_2b(md, a, k) (FIPS
*              205, Algorithm 4), a bits each, most significant bit first.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fors_indices(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *dg = fld(ctx, SF_DIGEST), *ix = fld(ctx, SF_IDX);
    size_t k = cp(ctx, PC_K), i, in = 0;
    uint32_t a = cp(ctx, PC_A), bits = 0;
    uint64_t total = 0;
    for (i = 0; i < k; i++) {
        while (bits < a) {
            total = (total << 8) | cr_b(dg, in);
            in++;
            bits += 8;
        }
        bits -= a;
        cr_ls(ix, i, (uint32_t) ((total >> bits) & ((1u << a) - 1u)));
    }
}

/*
* Function: fors_sign
*
* Description: fors_sign (FIPS 205, Algorithm 16) for the address a (type
*              FORS_TREE, key pair set) into sig at soff: for each tree its
*              revealed secret leaf and the authentication path.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       a          dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fors_sign(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *a,
                      const struct dsc64$descriptor *sig, uint64_t soff)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *ix = fld(ctx, SF_IDX), *tmp = fld(ctx, SF_TMP);
    size_t n = cp(ctx, PC_NN), k = cp(ctx, PC_K), i;
    uint32_t aa = cp(ctx, PC_A), j, s;
    fors_indices(ctx);
    for (i = 0; i < k; i++) {
        fors_skgen(ctx, a, ((uint32_t) i << aa) + cr_l(ix, i), tmp, 0);
        cr_out(sig, soff + i * (aa + 1u) * n, tmp, 0, n);
        for (j = 0; j < aa; j++) {
            s = (cr_l(ix, i) >> j) ^ 1u;
            tree_node(ctx, ((uint32_t) i << (aa - j)) + s, j, 1, a, tmp, 0);
            cr_out(sig, soff + (i * (aa + 1u) + 1u + j) * n, tmp, 0, n);
        }
    }
}

/*
* Function: fors_pk_from_sig
*
* Description: fors_pkFromSig (FIPS 205, Algorithm 17): the FORS public key the
*              signature at soff of sig implies for the indices in SF_IDX, into
*              the n bytes of out at ooff - each tree's root climbed from F of
*              the revealed leaf, the k roots hashed with T_k under forspkADRS.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sig        dsc64$descriptor *  const           IN
*       soff       uint64_t            -               IN
*       a          dsc$descriptor_a *  const           IN
*       out        dsc$descriptor_a *  const           IN
*       ooff       size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sig is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fors_pk_from_sig(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *sig, uint64_t soff,
                             const struct dsc$descriptor_a *a, const struct dsc$descriptor_a *out, size_t ooff)
{
    DSC64_IN(sig);
    const struct dsc$descriptor_a *ix = fld(ctx, SF_IDX), *n0 = fld(ctx, SF_N0), *roots = fld(ctx, SF_ROOTS);
    size_t n = cp(ctx, PC_NN), k = cp(ctx, PC_K), i;
    uint32_t aa = cp(ctx, PC_A), idx;
    struct dsc64$descriptor v;
    for (i = 0; i < k; i++) {
        idx = ((uint32_t) i << aa) + cr_l(ix, i);
        a_chain(a, 0);
        a_index(a, idx);
        cr_dview64(&v, sig, soff + i * (aa + 1u) * n, n);
        th(ctx, TH_F, a, &v, n0, 0);
        climb(ctx, cr_l(ix, i), aa, sig, soff + (i * (aa + 1u) + 1u) * n, a);
        cr_copy(roots, i * n, n0, 0, n);
    }
    a_derive(ctx, a, FORS_ROOTS);
    th_arr(ctx, TH_T, fld(ctx, SF_ADRS2), roots, 0, k * n, out, ooff);
}


/* the forms of M' */
#define MP_INTERNAL 0
#define MP_PURE     1
#define MP_PREHASH  2

/*
* Function: m_head
*
* Description: The head of M' into SF_PRE for the form mode (FIPS 205,
*              Algorithms 22, 23): the domain byte (0 pure, 1 pre-hash) and
*              |ctx|; for the pre-hash form the OID of ph and PH(msg) from byte
*              2. The form and ph are noted in SF_VARS. SS$_NORMAL, or the
*              zone's failure of the pre-hash.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       mode       unsigned int        -               IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ph         unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int m_head(const struct dsc$descriptor_a *ctx, unsigned int mode, const struct dsc$descriptor *cs,
                           const struct dsc64$descriptor *msg, unsigned int ph)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    const struct dsc$descriptor_a *pre = fld(ctx, SF_PRE);
    unsigned int st = SS$_NORMAL;
    cr_qs(fld(ctx, SF_VARS), SV_MODE, mode);
    cr_qs(fld(ctx, SF_VARS), SV_PH, ph);
    cr_bs(pre, 0, mode == MP_PREHASH);
    cr_bs(pre, 1, cs->dsc$w_length);
    if (mode == MP_PREHASH) {
        ph_oid(ph, pre, 2);
        st = ph_digest(ph, msg, pre, 13);
    }
    return st;
}

/*
* Function: m_body
*
* Description: The body of M' after its head: msg for the internal and pure
*              forms, the OID and PH(msg) in SF_PRE for the pre-hash form - as
*              a view in v.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       msg        dsc64$descriptor *  const           IN
*       v          dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void m_body(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *msg,
                   struct dsc64$descriptor *v)
{
    DSC64_IN(msg);
    if (cr_q(fld(ctx, SF_VARS), SV_MODE) == MP_PREHASH) {
        cr_view64(v, fld(ctx, SF_PRE), 2, 11u + ph_len((unsigned int) cr_q(fld(ctx, SF_VARS), SV_PH)));
    } else {
        cr_dview64(v, msg, 0, cr_dspan(msg, 0, 0));
    }
}

/*
* Function: mp_sponge
*
* Description: M' streamed into the sponge sp: the head's two bytes and ctx
*              unless the form is internal, then the body (m_body). M' is never
*              copied together.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sp         dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mp_sponge(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *sp,
                      const struct dsc$descriptor *cs, const struct dsc64$descriptor *msg)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    struct dsc64$descriptor v;
    if (cr_q(fld(ctx, SF_VARS), SV_MODE) != MP_INTERNAL) {
        cr_view64(&v, fld(ctx, SF_PRE), 0, 2);
        sha3_add(sp, &v);
        sha3_add_dx(sp, cs);
    }
    m_body(ctx, msg, &v);
    sha3_add(sp, &v);
}

/*
* Function: mp_hash
*
* Description: M' streamed into the digest hd, as mp_sponge.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       hd         dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mp_hash(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *hd,
                    const struct dsc$descriptor *cs, const struct dsc64$descriptor *msg)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    struct dsc64$descriptor v;
    if (cr_q(fld(ctx, SF_VARS), SV_MODE) != MP_INTERNAL) {
        cr_view64(&v, fld(ctx, SF_PRE), 0, 2);
        hash_add(hd, &v);
        hash_add_dx(hd, cs);
    }
    m_body(ctx, msg, &v);
    hash_add(hd, &v);
}

/*
* Function: mp_hmac
*
* Description: M' streamed into the MAC mc, as mp_sponge.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       mc         dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void mp_hmac(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *mc,
                    const struct dsc$descriptor *cs, const struct dsc64$descriptor *msg)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    struct dsc64$descriptor v;
    if (cr_q(fld(ctx, SF_VARS), SV_MODE) != MP_INTERNAL) {
        cr_view64(&v, fld(ctx, SF_PRE), 0, 2);
        hmac_add(mc, &v);
        hmac_add_dx(mc, cs);
    }
    m_body(ctx, msg, &v);
    hmac_add(mc, &v);
}

/*
* Function: prf_msg
*
* Description: PRF_msg(SK.prf, opt_rand, M') (FIPS 205, 11.1 and 11.2) into
*              SF_R: SHAKE: SHAKE256(SK.prf || opt_rand || M'); SHA2: HMAC-
*              SHA-256 (category 1) or HMAC-SHA-512 under SK.prf, cut to n -
*              with a MAC context of its own. SS$_NORMAL, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       opt        dsc64$descriptor *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if opt, cs or
*               msg are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int prf_msg(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *opt,
                            const struct dsc$descriptor *cs, const struct dsc64$descriptor *msg)
{
    DSC64_IN(opt);
    DSC_IN(cs);
    DSC64_IN(msg);
    size_t n = cp(ctx, PC_NN);
    unsigned int alg = n == 16 ? HASH$K_SHA256 : HASH$K_SHA512, st = SS$_NORMAL;
    CR$CONTEXT(mc);
    struct dsc64$descriptor v;
    struct dsc$descriptor k32, d32;
    if (cp(ctx, PC_SHA2)) {
        cr_view(&k32, fld(ctx, SF_SKPRF), 0, n);
        st = hmac_new(&mc, alg, &k32);
        if ($VMS_STATUS_SUCCESS(st)) {
            hmac_add(&mc, opt);
            mp_hmac(ctx, &mc, cs, msg);
            cr_view(&d32, fld(ctx, SF_HASH), 0, hash_len(alg));
            hmac_end(&mc, &d32);
            hmac_free(&mc);
            cr_copy(fld(ctx, SF_R), 0, fld(ctx, SF_HASH), 0, n);
        }
    } else {
        sha3_reset(sub(ctx, KS_S256));
        cr_view64(&v, fld(ctx, SF_SKPRF), 0, n);
        sha3_add(sub(ctx, KS_S256), &v);
        sha3_add(sub(ctx, KS_S256), opt);
        mp_sponge(ctx, sub(ctx, KS_S256), cs, msg);
        cr_view64(&v, fld(ctx, SF_R), 0, n);
        sha3_squeeze(sub(ctx, KS_S256), &v);
    }
    return st;
}

/*
* Function: h_msg
*
* Description: H_msg(R, PK.seed, PK.root, M') (FIPS 205, 11.1 and 11.2) into
*              the m bytes of SF_DIGEST, R in SF_R. SHAKE: SHAKE256(R ||
*              PK.seed || PK.root || M'). SHA2: MGF1 (RFC 8017, B.2.1) over R
*              || PK.seed || SHA-x(R || PK.seed || PK.root || M'), x = 256 for
*              category 1, 512 otherwise: the digests of that seed with a four-
*              byte big-endian counter 0, 1, ... put end to end and cut to m.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       cs         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cs or msg
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void h_msg(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *cs,
                  const struct dsc64$descriptor *msg)
{
    DSC_IN(cs);
    DSC64_IN(msg);
    const struct dsc$descriptor_a *mgf = fld(ctx, SF_MGF), *hs = fld(ctx, SF_HASH), *dg = fld(ctx, SF_DIGEST);
    size_t n = cp(ctx, PC_NN), m = cp(ctx, PC_M), dl = n == 16 ? 32 : 64, out = 0, take;
    const struct dsc$descriptor_a *w = sub(ctx, n == 16 ? KS_W256 : KS_W512);
    uint32_t counter = 0;
    struct dsc64$descriptor v;
    struct dsc$descriptor d32;
    if (cp(ctx, PC_SHA2)) {
        cr_view64(&v, fld(ctx, SF_R), 0, n);
        hash_add(w, &v);
        cr_view64(&v, fld(ctx, SF_PKSEED), 0, n);
        hash_add(w, &v);
        cr_view64(&v, fld(ctx, SF_ROOT), 0, n);
        hash_add(w, &v);
        mp_hash(ctx, w, cs, msg);
        cr_view(&d32, hs, 0, dl);
        hash_end(w, &d32);
        cr_copy(mgf, 0, fld(ctx, SF_R), 0, n);
        cr_copy(mgf, n, fld(ctx, SF_PKSEED), 0, n);
        cr_copy(mgf, 2 * n, hs, 0, dl);
        cr_view64(&v, mgf, 0, 2 * n + dl + 4);
        while (out < m) {
            cr_sbe32(mgf, 2 * n + dl, counter);
            hash_add(w, &v);
            hash_end(w, &d32);
            take = m - out < dl ? m - out : dl;
            cr_copy(dg, out, hs, 0, take);
            out += take;
            counter++;
        }
    } else {
        sha3_reset(sub(ctx, KS_S256));
        cr_view64(&v, fld(ctx, SF_R), 0, n);
        sha3_add(sub(ctx, KS_S256), &v);
        cr_view64(&v, fld(ctx, SF_PKSEED), 0, n);
        sha3_add(sub(ctx, KS_S256), &v);
        cr_view64(&v, fld(ctx, SF_ROOT), 0, n);
        sha3_add(sub(ctx, KS_S256), &v);
        mp_sponge(ctx, sub(ctx, KS_S256), cs, msg);
        cr_view64(&v, dg, 0, m);
        sha3_squeeze(sub(ctx, KS_S256), &v);
    }
}

/*
* Function: digest_int
*
* Description: The integer of the nb bytes of SF_DIGEST from off, big-endian,
*              taken modulo 2^bits (toInt, FIPS 205 Algorithm 2, and Algorithm
*              19 lines 10 - 11); bits up to 64.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*       nb         size_t              -               IN
*       bits       uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t digest_int(const struct dsc$descriptor_a *ctx, size_t off, size_t nb, uint32_t bits)
{
    const struct dsc$descriptor_a *dg = fld(ctx, SF_DIGEST);
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < nb; i++) v = (v << 8) | cr_b(dg, off + i);
    return bits >= 64 ? v : v & (((uint64_t) 1 << bits) - 1u);
}

/*
* Function: idx_tree
*
* Description: The tree index of the digest in SF_DIGEST (FIPS 205, Algorithm
*              19 lines 7 - 10): the ceil((h - h/d) / 8) bytes after the ceil(k
*              a / 8) of md, modulo 2^(h - h/d).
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t idx_tree(const struct dsc$descriptor_a *ctx)
{
    uint32_t h = cp(ctx, PC_H), hp = cp(ctx, PC_HP), ka = cp(ctx, PC_K) * cp(ctx, PC_A);
    return digest_int(ctx, (ka + 7u) / 8u, (h - hp + 7u) / 8u, h - hp);
}

/*
* Function: idx_leaf
*
* Description: The leaf index of the digest in SF_DIGEST (Algorithm 19 lines 8
*              - 11): the ceil(h' / 8) bytes after the tree index's, modulo
*              2^h'.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t idx_leaf(const struct dsc$descriptor_a *ctx)
{
    uint32_t h = cp(ctx, PC_H), hp = cp(ctx, PC_HP), ka = cp(ctx, PC_K) * cp(ctx, PC_A);
    return (uint32_t) digest_int(ctx, (ka + 7u) / 8u + (h - hp + 7u) / 8u, (hp + 7u) / 8u, hp);
}

/*
* Function: seed_digests
*
* Description: The SHA2 sets: the seeded digests (SHA-256 after PK.seed padded
*              with zeros to 64 bytes, and for n > 16 SHA-512 after PK.seed
*              padded to 128) from the PK.seed in SF_PKSEED. The zeros come
*              from SF_HASH, wiped first. The SHAKE sets need nothing.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void seed_digests(const struct dsc$descriptor_a *ctx)
{
    size_t n = cp(ctx, PC_NN);
    struct dsc64$descriptor v, z;
    if (cp(ctx, PC_SHA2)) {
        cr_wipe(fld(ctx, SF_HASH));
        cr_view64(&v, fld(ctx, SF_PKSEED), 0, n);
        hash_add(sub(ctx, KS_S256), &v);
        cr_view64(&z, fld(ctx, SF_HASH), 0, 64 - n);
        hash_add(sub(ctx, KS_S256), &z);
        if (n > 16) {
            hash_add(sub(ctx, KS_S512), &v);
            cr_view64(&z, fld(ctx, SF_HASH), 0, 64);
            hash_add(sub(ctx, KS_S512), &z);
            cr_view64(&z, fld(ctx, SF_HASH), 0, 64 - n);
            hash_add(sub(ctx, KS_S512), &z);
        }
    }
}

/*
* Function: slh_free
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static void slh_free(struct dsc$descriptor_a *ctx)
{
    int sha2 = cp(ctx, PC_SHA2);
    size_t i;
    for (i = 0; i < 4; i++) {
        if (!cr_ctx_empty(sub(ctx, i))) {
            if (sha2) {
                hash_free(sub(ctx, i));
            } else {
                sha3_free(sub(ctx, i));
            }
        }
    }
    cr_ctx_free(ctx, BLK$K_SLHDSA);
}

/*
* Function: slh_new
*
* Description: The work context of one call for param, described into ctx
*              (empty before): the layout of its n and variant, the set's
*              parameters copied into SF_VARS, and its digests - the SHAKE
*              sponge, or two SHA-256 digests and, for n > 16, two SHA-512
*              digests. SS$_NORMAL, or the zone's failure - then nothing is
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int slh_new(struct dsc$descriptor_a *ctx, unsigned int param)
{
    static const struct dsc$descriptor_a *const k_lays[6] = { &k_lay128s_d, &k_lay128f_d, &k_lay192s_d,
                                                              &k_lay192f_d, &k_lay256s_d, &k_lay256f_d };
    unsigned int lay = prm(param, PC_LAY), col, st;
    st = cr_ctx_new(ctx, BLK$K_SLHDSA, k_lays[lay]);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_qs(fld(ctx, SF_VARS), SV_SET, param);
        for (col = 0; col < PC_N; col++) cr_qs(fld(ctx, SF_VARS), SV_PRM + col, prm(param, col));
        if (prm(param, PC_SHA2)) {
            st = hash_new(sub(ctx, KS_S256), HASH$K_SHA256);
            if ($VMS_STATUS_SUCCESS(st)) st = hash_new(sub(ctx, KS_W256), HASH$K_SHA256);
            if ($VMS_STATUS_SUCCESS(st) && prm(param, PC_NN) > 16) st = hash_new(sub(ctx, KS_S512), HASH$K_SHA512);
            if ($VMS_STATUS_SUCCESS(st) && prm(param, PC_NN) > 16) st = hash_new(sub(ctx, KS_W512), HASH$K_SHA512);
        } else {
            st = sha3_new(sub(ctx, KS_S256), SHA3$K_SHAKE256);
        }
        if (!$VMS_STATUS_SUCCESS(st)) slh_free(ctx);
    }
    return st;
}

/*
* Function: slhdsa_keygen
*
* Description: slh_keygen_internal (FIPS 205, Algorithm 18) from seed = SK.seed
*              || SK.prf || PK.seed: PK.root = the root of the top XMSS tree
*              (layer d - 1, tree 0); pk = PK.seed || PK.root, sk = SK.seed ||
*              SK.prf || PK.seed || PK.root. Lengths and overlapping strings
*              are program errors. SS$_NORMAL, or the zone's failure.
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
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_keygen(unsigned int param, const struct dsc$descriptor *seed, struct dsc$descriptor *pk,
                           struct dsc$descriptor *sk)
{
    DSC_IN(seed);
    DSC_IN(pk);
    DSC_IN(sk);
    size_t n = prm(param, PC_NN);
    CR$CONTEXT(w);
    struct dsc64$descriptor s64, p64, k64;
    const struct dsc$descriptor_a *a;
    unsigned int st;
    PROGRAM_ERROR_IF(seed->dsc$w_length != 3 * n, "SLH-DSA seed not 3 n bytes");
    PROGRAM_ERROR_IF(pk->dsc$w_length != 2 * n || sk->dsc$w_length != 4 * n,
                     "SLH-DSA key string not of its parameter set's length");
    dsc64_of(&s64, seed);
    dsc64_of(&p64, pk);
    dsc64_of(&k64, sk);
    cr_dapart(&s64, &p64);
    cr_dapart(&s64, &k64);
    cr_dapart(&p64, &k64);
    st = slh_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_in(fld(&w, SF_SKSEED), 0, &s64, 0, n);
        cr_in(fld(&w, SF_SKPRF), 0, &s64, n, n);
        cr_in(fld(&w, SF_PKSEED), 0, &s64, 2 * n, n);
        seed_digests(&w);
        a = fld(&w, SF_ADRS);
        cr_wipe(a);
        a_layer(a, prm(param, PC_D) - 1u);
        tree_node(&w, 0, prm(param, PC_HP), 0, a, fld(&w, SF_ROOT), 0);
        cr_out(&p64, 0, fld(&w, SF_PKSEED), 0, n);
        cr_out(&p64, n, fld(&w, SF_ROOT), 0, n);
        cr_out(&k64, 0, fld(&w, SF_SKSEED), 0, n);
        cr_out(&k64, n, fld(&w, SF_SKPRF), 0, n);
        cr_out(&k64, 2 * n, fld(&w, SF_PKSEED), 0, n);
        cr_out(&k64, 3 * n, fld(&w, SF_ROOT), 0, n);
        slh_free(&w);
    }
    return st;
}

/*
* Function: sign_msg
*
* Description: slh_sign_internal (FIPS 205, Algorithm 19) with M' in the form
*              of mode (m_head), and the common checks of the three signing
*              calls: R = PRF_msg(SK.prf, opt_rand, M'), opt_rand = addrnd or
*              PK.seed; the digest H_msg chooses md, the tree and the leaf; the
*              FORS signature of md; the hypertree signature of the FORS public
*              key. Lengths, a ctx longer than 255 bytes and overlapping key
*              and signature are program errors. SS$_NORMAL, or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       cs         dsc$descriptor *    const           IN
*       mode       unsigned int        -               IN
*       ph         unsigned int        -               IN
*       addrnd     dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg, cs,
*               addrnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int sign_msg(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                             const struct dsc$descriptor *cs, unsigned int mode, unsigned int ph,
                             const struct dsc$descriptor *addrnd, struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(cs);
    DSC_IN(addrnd);
    DSC_IN(sig);
    size_t n = prm(param, PC_NN), k = prm(param, PC_K), aa = prm(param, PC_A);
    CR$CONTEXT(w);
    struct dsc64$descriptor k64, g64, opt;
    const struct dsc$descriptor_a *a;
    uint64_t it;
    uint32_t il;
    unsigned int st;
    PROGRAM_ERROR_IF(cs->dsc$w_length > SLHDSA_CTXMAX, "SLH-DSA context string longer than 255 bytes");
    PROGRAM_ERROR_IF(addrnd->dsc$w_length != 0 && addrnd->dsc$w_length != n, "SLH-DSA addrnd neither empty nor n bytes");
    PROGRAM_ERROR_IF(sk->dsc$w_length != 4 * n || sig->dsc$w_length != slhdsa_sig_len(param),
                     "SLH-DSA private key or signature string not of its length");
    dsc64_of(&k64, sk);
    dsc64_of(&g64, sig);
    cr_dapart(&k64, &g64);
    st = slh_new(&w, param);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_in(fld(&w, SF_SKSEED), 0, &k64, 0, n);
        cr_in(fld(&w, SF_SKPRF), 0, &k64, n, n);
        cr_in(fld(&w, SF_PKSEED), 0, &k64, 2 * n, n);
        cr_in(fld(&w, SF_ROOT), 0, &k64, 3 * n, n);
        seed_digests(&w);
        st = m_head(&w, mode, cs, msg, ph);
        if ($VMS_STATUS_SUCCESS(st)) {
            if (addrnd->dsc$w_length == n) {
                dsc64_of(&opt, addrnd);
            } else {
                cr_view64(&opt, fld(&w, SF_PKSEED), 0, n);
            }
            st = prf_msg(&w, &opt, cs, msg);
        }
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_out(&g64, 0, fld(&w, SF_R), 0, n);
            h_msg(&w, cs, msg);
            it = idx_tree(&w);
            il = idx_leaf(&w);
            a = fld(&w, SF_ADRS);
            cr_wipe(a);
            a_tree(a, it);
            a_type(a, FORS_TREE);
            a_keypair(a, il);
            fors_sign(&w, a, &g64, n);
            fors_pk_from_sig(&w, &g64, n, a, fld(&w, SF_MA), 0);
            ht_sign(&w, it, il, &g64, n + k * (1u + aa) * n);
        }
        slh_free(&w);
    }
    return st;
}

/*
* Function: verify_msg
*
* Description: slh_verify_internal (FIPS 205, Algorithm 20) with M' in the form
*              of mode, and the common checks of the three verifying calls:
*              CR$_BADKEY for a pk of the wrong length, CR$_BADSIG for a sig of
*              the wrong length or one whose FORS and hypertree signatures do
*              not lead to PK.root, SS$_NORMAL if they do; or the zone's
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       cs         dsc$descriptor *    const           IN
*       mode       unsigned int        -               IN
*       ph         unsigned int        -               IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, cs
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int verify_msg(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                               const struct dsc$descriptor *cs, unsigned int mode, unsigned int ph,
                               const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(cs);
    DSC_IN(sig);
    size_t n = prm(param, PC_NN), k = prm(param, PC_K), aa = prm(param, PC_A);
    CR$CONTEXT(w);
    struct dsc64$descriptor p64, g64;
    const struct dsc$descriptor_a *a;
    uint64_t it;
    uint32_t il;
    unsigned int st;
    PROGRAM_ERROR_IF(cs->dsc$w_length > SLHDSA_CTXMAX, "SLH-DSA context string longer than 255 bytes");
    dsc64_of(&p64, pk);
    dsc64_of(&g64, sig);
    if (pk->dsc$w_length != 2 * n) {
        st = CR$_BADKEY;
    } else if (sig->dsc$w_length != slhdsa_sig_len(param)) {
        st = CR$_BADSIG;
    } else {
        st = slh_new(&w, param);
        if ($VMS_STATUS_SUCCESS(st)) {
            cr_in(fld(&w, SF_PKSEED), 0, &p64, 0, n);
            cr_in(fld(&w, SF_ROOT), 0, &p64, n, n);
            seed_digests(&w);
            st = m_head(&w, mode, cs, msg, ph);
            if ($VMS_STATUS_SUCCESS(st)) {
                cr_in(fld(&w, SF_R), 0, &g64, 0, n);
                h_msg(&w, cs, msg);
                it = idx_tree(&w);
                il = idx_leaf(&w);
                a = fld(&w, SF_ADRS);
                cr_wipe(a);
                a_tree(a, it);
                a_type(a, FORS_TREE);
                a_keypair(a, il);
                fors_indices(&w);
                fors_pk_from_sig(&w, &g64, n, a, fld(&w, SF_MA), 0);
                st = ht_verify(&w, it, il, &g64, n + k * (1u + aa) * n) ? SS$_NORMAL : CR$_BADSIG;
            }
            slh_free(&w);
        }
    }
    return st;
}

/* the empty context string of the internal calls, which have none */
static const $DESCRIPTOR(k_none, "");

/*
* Function: slhdsa_sign
*
* Description: slh_sign (FIPS 205, Algorithm 22): sign_msg on the pure form of
*              M'.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       addrnd     dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg,
*               ctx, addrnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_sign(unsigned int param, const struct dsc$descriptor *sk, const struct dsc64$descriptor *msg,
                         const struct dsc$descriptor *ctx, const struct dsc$descriptor *addrnd,
                         struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(addrnd);
    DSC_IN(sig);
    return sign_msg(param, sk, msg, ctx, MP_PURE, 0, addrnd, sig);
}

/*
* Function: slhdsa_verify
*
* Description: slh_verify (FIPS 205, Algorithm 24): verify_msg on the pure
*              form.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, ctx
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_verify(unsigned int param, const struct dsc$descriptor *pk, const struct dsc64$descriptor *msg,
                           const struct dsc$descriptor *ctx, const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(sig);
    return verify_msg(param, pk, msg, ctx, MP_PURE, 0, sig);
}

/*
* Function: slhdsa_sign_prehash
*
* Description: hash_slh_sign (FIPS 205, Algorithm 23): sign_msg on the pre-hash
*              form with ph (ph_len checks it is allowed).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       addrnd     dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, msg,
*               ctx, addrnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_sign_prehash(unsigned int param, const struct dsc$descriptor *sk,
                                 const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx, unsigned int ph,
                                 const struct dsc$descriptor *addrnd, struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(addrnd);
    DSC_IN(sig);
    (void) ph_len(ph);
    return sign_msg(param, sk, msg, ctx, MP_PREHASH, ph, addrnd, sig);
}

/*
* Function: slhdsa_verify_prehash
*
* Description: hash_slh_verify (FIPS 205, Algorithm 25): verify_msg on the pre-
*              hash form with ph.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       msg        dsc64$descriptor *  const           IN
*       ctx        dsc$descriptor *    const           IN
*       ph         unsigned int        -               IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, msg, ctx
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_verify_prehash(unsigned int param, const struct dsc$descriptor *pk,
                                   const struct dsc64$descriptor *msg, const struct dsc$descriptor *ctx,
                                   unsigned int ph, const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(msg);
    DSC_IN(ctx);
    DSC_IN(sig);
    (void) ph_len(ph);
    return verify_msg(param, pk, msg, ctx, MP_PREHASH, ph, sig);
}

/*
* Function: slhdsa_sign_internal
*
* Description: slh_sign_internal (FIPS 205, Algorithm 19) on M' as the caller
*              formed it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       sk         dsc$descriptor *    const           IN
*       mprime     dsc64$descriptor *  const           IN
*       addrnd     dsc$descriptor *    const           IN
*       sig        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sk, mprime,
*               addrnd or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_sign_internal(unsigned int param, const struct dsc$descriptor *sk,
                                  const struct dsc64$descriptor *mprime, const struct dsc$descriptor *addrnd,
                                  struct dsc$descriptor *sig)
{
    DSC_IN(sk);
    DSC64_IN(mprime);
    DSC_IN(addrnd);
    DSC_IN(sig);
    return sign_msg(param, sk, mprime, &k_none, MP_INTERNAL, 0, addrnd, sig);
}

/*
* Function: slhdsa_verify_internal
*
* Description: slh_verify_internal (FIPS 205, Algorithm 20) on M' as the caller
*              formed it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       param      unsigned int        -               IN
*       pk         dsc$descriptor *    const           IN
*       mprime     dsc64$descriptor *  const           IN
*       sig        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pk, mprime
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SLH-DSA (FIPS 205)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int slhdsa_verify_internal(unsigned int param, const struct dsc$descriptor *pk,
                                    const struct dsc64$descriptor *mprime, const struct dsc$descriptor *sig)
{
    DSC_IN(pk);
    DSC64_IN(mprime);
    DSC_IN(sig);
    return verify_msg(param, pk, mprime, &k_none, MP_INTERNAL, 0, sig);
}
