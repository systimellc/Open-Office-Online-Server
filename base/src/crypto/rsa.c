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
 * rsa.c - RSA (RFC 8017): keys, the public and the private operation,
 * PKCS #1 v1.5 and PSS signatures, OAEP and PKCS #1 v1.5 encryption with
 * implicit rejection. rsa.h says what each call does and why.
 *
 * The private operation (rsadp): the input x, below n, is blinded with the
 * factor vi = r^e, split into x mod p and x mod q, raised to dp and dq in
 * the contexts of p and q (bn.h: constant time), and put together again by
 * Garner's formula (RFC 8017, 5.1.2): h = qinv (m1 - m2) mod p, m = m2 +
 * q h - which is below n, so that the arithmetic modulo n gives it
 * exactly. Then the factor vf = r^-1 takes the blinding out, m^e is
 * compared with x (rsa.h: the fault check), and vi and vf are squared for
 * the next use. r^-1 is made once, from its CRT parts: r^(p-2) mod p and
 * r^(q-2) mod q (Fermat; p and q are prime) put together the same way.
 *
 * Numbers move between the three moduli as byte strings (bn_store, then
 * bn_load or bn_load_lt), through work arrays of this context that are
 * wiped after each operation.
 *
 * Constant time. The private operation is bn's, and nothing around it
 * looks at a secret byte with a branch: OAEP's and PKCS #1 v1.5's checks of
 * the decrypted block or-together masks; the message is moved to the front
 * of the output by shifting the whole block by 1, 2, 4, ... bytes under
 * masks (an index into it would show the length); the implicit rejection
 * chooses between the real and the synthetic message by masks. What the
 * time does depend on is public: the key's lengths, the hash, the length
 * of a message that is given in (signatures, encryption), and whether a
 * signature verifies; and, where cr_declassify says so, whether a new key
 * is good and whether a private operation passed its fault check.
 *
 * The context (cr.h) is a set of arrays in the crypto zone, sized for an
 * 8192-bit key:
 *
 *   RF_VARS  quadwords: private key?, k, the modulus's bits, e's bits, the
 *            bytes of p and of q, the last decryption's message length,
 *            the algorithms the two hash contexts are made for
 *   RF_SUB   context descriptors: numbers modulo n, p, q (bn.h); the hash
 *            and MGF1's hash; the HMAC of the implicit rejection
 *   RF_E     bytes: e, right-aligned in k bytes
 *   RF_D     bytes: d, the same (I2OSP(d, k))
 *   RF_DP, RF_DQ, RF_P, RF_Q   bytes: dp, dq, p, q in the bytes of p or q
 *   RF_EM    bytes: the block of the operation (EM, the signature, ...)
 *   RF_DB    bytes: the expected block of a PKCS #1 v1.5 verification
 *   RF_W, RF_WP, RF_WQ   bytes: numbers on their way between the moduli
 *   RF_X     bytes: SHAKE256 output of a seed; the synthetic message
 *   RF_L     bytes: the 128 candidate lengths of the implicit rejection
 *   RF_HB    bytes: a digest, a MAC
 *   RF_DH    bytes: SHA-256 of I2OSP(d, k), the implicit rejection's key
 *   RF_CTR   bytes: what a counter and a label add to a hash input
 */
#include "rsa.h"
#include "bn.h"
#include "hmac.h"
#include "cr_int.h"

#define RF_VARS 1
#define RF_SUB  2
#define RF_E    3
#define RF_D    4
#define RF_DP   5
#define RF_DQ   6
#define RF_P    7
#define RF_Q    8
#define RF_EM   9
#define RF_DB   10
#define RF_W    11
#define RF_WP   12
#define RF_WQ   13
#define RF_X    14
#define RF_L    15
#define RF_HB   16
#define RF_DH   17
#define RF_CTR  18

#define RV_PRIV 0
#define RV_K    1
#define RV_BITS 2
#define RV_EB   3
#define RV_PB   4
#define RV_QB   5
#define RV_OUT  6
#define RV_HALG 7
#define RV_GALG 8
#define RV_N    9

#define KS_N 0
#define KS_P 1
#define KS_Q 2
#define KS_H 3
#define KS_G 4
#define KS_M 5
#define KS_COUNT 6

/* the registers modulo n (5), p (4) and q (2) */
#define N_VI 0           /* blinding factor r^e          */
#define N_VF 1           /* blinding factor r^-1         */
#define N_X  2           /* the input of an operation    */
#define N_A  3
#define N_B  4
#define N_REGS 5
#define P_0  0
#define P_1  1
#define P_2  2
#define P_QI 3           /* qinv, for the key's life     */
#define P_REGS 4
#define Q_0  0
#define Q_1  1
#define Q_REGS 2

#define CANDIDATES 128   /* the candidate lengths of the implicit rejection */

static const unsigned int k_rsa_layout[] = {
    DSC$K_DTYPE_QU, RV_N, 0,                     /* RF_VARS */
    DSC$K_DTYPE_DSC, KS_COUNT, 0,                /* RF_SUB  */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_E    */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_D    */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_DP   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_DQ   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_P    */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_Q    */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_EM   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_DB   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_W    */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_WP   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_WQ   */
    DSC$K_DTYPE_BU, RSA_MAXBYTES, 0,             /* RF_X    */
    DSC$K_DTYPE_BU, 2 * CANDIDATES, 0,           /* RF_L    */
    DSC$K_DTYPE_BU, HASH_MAX, 0,                 /* RF_HB   */
    DSC$K_DTYPE_BU, 32, 0,                       /* RF_DH   */
    DSC$K_DTYPE_BU, 16, 0                        /* RF_CTR  */
};
CR$TABLE(k_rsa_lay, DSC$K_DTYPE_LU, 4, k_rsa_layout);

/* The hashes of PKCS #1 v1.5 signatures: the algorithm, its digest length,
 * the last arc of its OID under 2.16.840.1.101.3.4.2 (NIST's hashes); 0
 * for SHA-1, whose OID is 1.3.14.3.2.26. */
#define DC_ALG 0
#define DC_LEN 1
#define DC_ARC 2
#define DC_N   3
#define D_ROWS 11
static const unsigned int k_dinfo[D_ROWS * DC_N] = {
    HASH$K_SHA1,       20, 0,
    HASH$K_SHA224,     28, 4,
    HASH$K_SHA256,     32, 1,
    HASH$K_SHA384,     48, 2,
    HASH$K_SHA512,     64, 3,
    HASH$K_SHA512_224, 28, 5,
    HASH$K_SHA512_256, 32, 6,
    SHA3$K_224,        28, 7,
    SHA3$K_256,        32, 8,
    SHA3$K_384,        48, 9,
    SHA3$K_512,        64, 10
};
CR$TABLE(k_dinfo_d, DSC$K_DTYPE_LU, 4, k_dinfo);

/* The constant bytes: DigestInfo's DER up to the digest for SHA-1 (RFC
 * 8017, 9.2, note 1), the part of it for NIST's hashes from the SEQUENCE
 * to the OID's arc before the last; the two labels of the implicit
 * rejection's PRF; the eight zero bytes in front of PSS's M'. */
#define TX_SHA1     0
#define TX_SHA1LEN  15
#define TX_NIST     15
#define TX_NISTLEN  12
#define TX_LENGTH   27
#define TX_LENGTHN  6
#define TX_MESSAGE  33
#define TX_MESSAGEN 7
#define TX_ZEROS    40
#define TX_ZEROSN   8
static const unsigned char k_text[48] = {
    0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14,
    0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02,
    'l', 'e', 'n', 'g', 't', 'h',
    'm', 'e', 's', 's', 'a', 'g', 'e',
    0, 0, 0, 0, 0, 0, 0, 0
};
CR$TABLE(k_text_d, DSC$K_DTYPE_BU, 1, k_text);

/*
* Function: fld
*
* Description: Array f of the context.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_RSA, f);
}

/*
* Function: sub
*
* Description: Sub-context i (KS_...).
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_RSA, RF_SUB), i);
}

/*
* Function: rv
*
* Description: Variable v of RF_VARS.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t rv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, RF_VARS), v);
}

/*
* Function: rs
*
* Description: Variable v of RF_VARS set to x.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       v          unsigned int        -               IN
*       x          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void rs(const struct dsc$descriptor_a *ctx, unsigned int v, uint64_t x)
{
    cr_qs(fld(ctx, RF_VARS), v, x);
}

/*
* Function: bview
*
* Description: A 64-bit view of bytes off .. off + len - 1 of array f.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       off        size_t              -               IN
*       len        size_t              -               IN
*       v          dsc64$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void bview(const struct dsc$descriptor_a *ctx, unsigned int f, size_t off, size_t len,
                  struct dsc64$descriptor *v)
{
    cr_view64(v, fld(ctx, f), off, len);
}

/*
* Function: mask_eq
*
* Description: All ones if a = b, else zero - arithmetic, behind cr_barrier, so
*              that the compiler makes no branch of it.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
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
* Function: mask_lt
*
* Description: All ones if a < b, else zero (both below 2^63: the borrow of a -
*              b is then its top bit).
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t mask_lt(uint64_t a, uint64_t b)
{
    return cr_barrier(0u - ((a - b) >> 63));
}

/*
* Function: dinfo_row
*
* Description: The row of k_dinfo for a hash of PKCS #1 v1.5 signatures - a
*              program error for another.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       alg        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t dinfo_row(unsigned int alg)
{
    size_t row = 0;
    while (row < D_ROWS && cr_l(&k_dinfo_d, DC_N * row + DC_ALG) != alg) row++;
    PROGRAM_ERROR_IF(row == D_ROWS, "not a hash of RSA PKCS #1 v1.5 signatures");
    return row;
}

/*
* Function: pss_hlen
*
* Description: The digest length of a hash of PSS, OAEP or MGF1 (SHA-1 and
*              SHA-2) - a program error for another.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       alg        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t pss_hlen(unsigned int alg)
{
    PROGRAM_ERROR_IF(alg < HASH$K_SHA1 || alg > HASH$K_SHA512_256, "not a hash of RSA-PSS, RSA-OAEP or MGF1");
    return hash_len(alg);
}

/*
* Function: use_hash
*
* Description: The hash context in slot (KS_H or KS_G, its algorithm kept in
*              variable var) made for alg, unless it is already: SS$_NORMAL or
*              the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       slot       size_t              -               IN
*       var        unsigned int        -               IN
*       alg        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int use_hash(const struct dsc$descriptor_a *ctx, size_t slot, unsigned int var, unsigned int alg)
{
    unsigned int st = SS$_NORMAL;
    if (!cr_ctx_empty(sub(ctx, slot)) && rv(ctx, var) != alg) hash_free(sub(ctx, slot));
    if (cr_ctx_empty(sub(ctx, slot))) {
        st = hash_new(sub(ctx, slot), alg);
        rs(ctx, var, alg);
    }
    return st;
}

/*
* Function: fit
*
* Description: x right-aligned into the first size bytes of array f, zeros in
*              front. 1 if x fits - each byte of x before its last size bytes
*              zero; they are or-ed together rather than tested one by one, so
*              that a secret's leading bytes take no branch - else 0.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       size       size_t              -               IN
*       x          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static int fit(const struct dsc$descriptor_a *ctx, unsigned int f, size_t size, const struct dsc64$descriptor *x)
{
    DSC64_IN(x);
    const struct dsc$descriptor_a *a = fld(ctx, f);
    uint64_t len = cr_dspan(x, 0, 0), i, over = 0;
    for (i = 0; i < size; i++) cr_bs(a, (size_t) i, 0);
    for (i = 0; i < len; i++) {
        if (i + size < len) over |= cr_db(x, i);
        if (i + size >= len) cr_bs(a, (size_t) (i + size - len), cr_db(x, i));
    }
    return (int) (mask_eq(over, 0) & 1u);
}

/*
* Function: pub_bits
*
* Description: The length in bits of a public number x (n or e), its leading
*              zero bytes skipped; 0 for zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       x          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int pub_bits(const struct dsc64$descriptor *x)
{
    DSC64_IN(x);
    uint64_t len = cr_dspan(x, 0, 0), first = 0;
    unsigned int bits = 0, top;
    while (first < len && cr_db(x, first) == 0) first++;
    if (first < len) {
        bits = (unsigned int) (8 * (len - first - 1));
        for (top = cr_db(x, first); top != 0; top >>= 1) bits++;
    }
    return bits;
}

/*
* Function: minus_two
*
* Description: The big-endian number in the first size bytes of array f, less
*              2, into array g - the borrow carried through every byte, since p
*              and q are secret (p - 2 and q - 2 are Fermat's exponents of the
*              inverse).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       g          unsigned int        -               IN
*       size       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void minus_two(const struct dsc$descriptor_a *ctx, unsigned int f, unsigned int g, size_t size)
{
    const struct dsc$descriptor_a *a = fld(ctx, f), *b = fld(ctx, g);
    unsigned int borrow = 2, v;
    size_t i;
    for (i = size; i > 0; i--) {
        v = cr_b(a, i - 1) - borrow;
        cr_bs(b, i - 1, v & 0xffu);
        borrow = (v >> 31) & 1u;
    }
}

/*
* Function: crt
*
* Description: Garner's formula (rsa.c's head): from m1 in P_1 and m2 in Q_1 to
*              m2 + q (qinv (m1 - m2) mod p) in N_A, through RF_WP and RF_WQ.
*              N_B is used.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void crt(const struct dsc$descriptor_a *ctx)
{
    struct dsc$descriptor_a *n = sub(ctx, KS_N), *p = sub(ctx, KS_P), *q = sub(ctx, KS_Q);
    struct dsc64$descriptor wp, wq, qv;
    size_t pb = (size_t) rv(ctx, RV_PB), qb = (size_t) rv(ctx, RV_QB);
    bview(ctx, RF_WP, 0, pb, &wp);
    bview(ctx, RF_WQ, 0, qb, &wq);
    bview(ctx, RF_Q, 0, qb, &qv);
    bn_store(q, Q_1, &wq);                               /* m2                 */
    bn_load(p, P_2, &wq);                                /* m2 mod p           */
    bn_sub(p, P_2, P_1, P_2);                            /* m1 - m2 mod p      */
    bn_mul(p, P_2, P_2, P_QI);                           /* h                  */
    bn_store(p, P_2, &wp);
    (void) bn_load_lt(n, N_A, &wp);                      /* h < p < n          */
    (void) bn_load_lt(n, N_B, &qv);                      /* q < n              */
    bn_mul(n, N_A, N_A, N_B);                            /* q h < q p = n      */
    (void) bn_load_lt(n, N_B, &wq);                      /* m2 < q < n         */
    bn_add(n, N_A, N_A, N_B);                            /* m2 + q h < n       */
}

/*
* Function: forget_work
*
* Description: The work registers and arrays of a private operation zeroed.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void forget_work(const struct dsc$descriptor_a *ctx)
{
    struct dsc$descriptor_a *n = sub(ctx, KS_N), *p = sub(ctx, KS_P), *q = sub(ctx, KS_Q);
    bn_set(n, N_X, 0);
    bn_set(n, N_A, 0);
    bn_set(n, N_B, 0);
    bn_set(p, P_0, 0);
    bn_set(p, P_1, 0);
    bn_set(p, P_2, 0);
    bn_set(q, Q_0, 0);
    bn_set(q, Q_1, 0);
    cr_wipe(fld(ctx, RF_W));
    cr_wipe(fld(ctx, RF_WP));
    cr_wipe(fld(ctx, RF_WQ));
}

/*
* Function: rsadp
*
* Description: The private operation on the block in RF_EM (k bytes, below n:
*              the caller's check), the result written back (rsa.c's head):
*              blinded, through the CRT, unblinded, checked against the input
*              by e, the blinding factors squared. 1 if the check held. When
*              strict, a failed check is a program error - the fault check of
*              every operation; the test of a new key (rsa_private_new) asks
*              without, since there a failure is a key whose parts do not fit.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       strict     int                 -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static int rsadp(const struct dsc$descriptor_a *ctx, int strict)
{
    struct dsc$descriptor_a *n = sub(ctx, KS_N), *p = sub(ctx, KS_P), *q = sub(ctx, KS_Q);
    struct dsc64$descriptor em, w, dp, dq, e;
    size_t k = (size_t) rv(ctx, RV_K), pb = (size_t) rv(ctx, RV_PB), qb = (size_t) rv(ctx, RV_QB);
    int ok;
    PROGRAM_ERROR_IF(rv(ctx, RV_PRIV) == 0, "RSA private operation on a public key");
    bview(ctx, RF_EM, 0, k, &em);
    bview(ctx, RF_W, 0, k, &w);
    bview(ctx, RF_DP, 0, pb, &dp);
    bview(ctx, RF_DQ, 0, qb, &dq);
    bview(ctx, RF_E, 0, k, &e);
    (void) bn_load_lt(n, N_X, &em);
    bn_mul(n, N_A, N_X, N_VI);                           /* x r^e                 */
    bn_store(n, N_A, &w);
    bn_load(p, P_0, &w);
    bn_exp(p, P_1, P_0, &dp, bn_bits(p));                /* m1                    */
    bn_load(q, Q_0, &w);
    bn_exp(q, Q_1, Q_0, &dq, bn_bits(q));                /* m2                    */
    crt(ctx);                                            /* (x r^e)^d = x^d r     */
    bn_mul(n, N_A, N_A, N_VF);                           /* x^d                   */
    bn_exp(n, N_B, N_A, &e, (unsigned int) rv(ctx, RV_EB));
    ok = (int) cr_declassify((uint64_t) bn_eq(n, N_B, N_X));   /* told: a fault, or a bad key */
    PROGRAM_ERROR_IF(strict && !ok, "RSA private operation failed its check: a fault; the result is not given out");
    bn_mul(n, N_VI, N_VI, N_VI);
    bn_mul(n, N_VF, N_VF, N_VF);
    bn_store(n, N_A, &em);
    forget_work(ctx);
    return ok;
}

/*
* Function: below_n
*
* Description: 1 if the k bytes of in, a public number, are below n - the range
*              check of a signature and a ciphertext (RFC 8017, 5.1.1 and
*              5.2.2, step 1).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static int below_n(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in)
{
    DSC64_IN(in);
    struct dsc$descriptor_a *n = sub(ctx, KS_N);
    int lt = bn_load_lt(n, N_A, in);
    bn_set(n, N_A, 0);
    return lt;
}

/*
* Function: rsaep
*
* Description: The public operation: in (k bytes, below n - the caller's check,
*              or an encoding whose first byte is zero) raised to e into RF_EM.
*              No branch on in: an encryption's block is secret.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       in         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void rsaep(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in)
{
    DSC64_IN(in);
    struct dsc$descriptor_a *n = sub(ctx, KS_N);
    struct dsc64$descriptor em, e;
    size_t k = (size_t) rv(ctx, RV_K);
    bview(ctx, RF_EM, 0, k, &em);
    bview(ctx, RF_E, 0, k, &e);
    (void) bn_load_lt(n, N_A, in);
    bn_exp(n, N_B, N_A, &e, (unsigned int) rv(ctx, RV_EB));
    bn_store(n, N_B, &em);
    bn_set(n, N_A, 0);
    bn_set(n, N_B, 0);
}

/*
* Function: drop
*
* Description: Every sub-context that exists freed - the end of a key, or of
*              one that failed half way; the caller frees the context itself.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void drop(struct dsc$descriptor_a *ctx)
{
    if (!cr_ctx_empty(sub(ctx, KS_N))) bn_free(sub(ctx, KS_N));
    if (!cr_ctx_empty(sub(ctx, KS_P))) bn_free(sub(ctx, KS_P));
    if (!cr_ctx_empty(sub(ctx, KS_Q))) bn_free(sub(ctx, KS_Q));
    if (!cr_ctx_empty(sub(ctx, KS_H))) hash_free(sub(ctx, KS_H));
    if (!cr_ctx_empty(sub(ctx, KS_G))) hash_free(sub(ctx, KS_G));
    if (!cr_ctx_empty(sub(ctx, KS_M))) hmac_free(sub(ctx, KS_M));
}

/*
* Function: make_public
*
* Description: The public half of a key, in a context made by the caller: n's
*              checks (its length here, odd and at least 3 in bn_new), e's
*              (odd, at least 3, below n), e and the lengths stored.
*              SS$_NORMAL, CR$_BADKEY or the zone's failure; on a failure the
*              caller frees what was made.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       n          dsc64$descriptor *  const           IN
*       e          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if n or e are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int make_public(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                                const struct dsc64$descriptor *e)
{
    DSC64_IN(n);
    DSC64_IN(e);
    struct dsc64$descriptor ev;
    unsigned int bits = pub_bits(n), ebits = pub_bits(e), st = CR$_BADKEY;
    size_t k = (bits + 7) / 8;
    uint64_t elen = cr_dspan(e, 0, 0);
    if (bits >= RSA_MINBITS && bits <= RSA_MAXBITS) st = bn_new(sub(ctx, KS_N), n, N_REGS);
    if ($VMS_STATUS_SUCCESS(st)) {
        rs(ctx, RV_K, k);
        rs(ctx, RV_BITS, bits);
        rs(ctx, RV_EB, ebits);
        st = ebits >= 2 && (cr_db(e, elen - 1) & 1u) == 1u && fit(ctx, RF_E, k, e) ? SS$_NORMAL : CR$_BADKEY;
    }
    if ($VMS_STATUS_SUCCESS(st)) {
        bview(ctx, RF_E, 0, k, &ev);
        st = below_n(ctx, &ev) ? SS$_NORMAL : CR$_BADKEY;
    }
    return st;
}

/*
* Function: rsa_public_new
*
* Description: A public key (rsa.h): the context and make_public; on a failure
*              nothing is left behind.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       n          dsc64$descriptor *  const           IN
*       e          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if n or e are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_public_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                            const struct dsc64$descriptor *e)
{
    DSC64_IN(n);
    DSC64_IN(e);
    unsigned int st = cr_ctx_new(ctx, BLK$K_RSA, &k_rsa_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        st = make_public(ctx, n, e);
        if (!$VMS_STATUS_SUCCESS(st)) {
            drop(ctx);
            cr_ctx_free(ctx, BLK$K_RSA);
        }
    }
    return st;
}

/*
* Function: parts_fit
*
* Description: Whether the private parts fit together (rsa.h), after their
*              lengths: p, q, d, dp, dq, qinv fit into their arrays (qinv below
*              p); qinv q = 1 (mod p) - so p and q have no common factor; n mod
*              p = n mod q = 0 - so p q divides n; p q mod n = 0 - so n divides
*              p q: p q = n. The checks or-ed together, each run, since the
*              parts are secret. 1 if they all hold.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       n          dsc64$descriptor *  const           IN
*       d          dsc64$descriptor *  const           IN
*       pv         dsc64$descriptor *  const           IN
*       qv         dsc64$descriptor *  const           IN
*       dp         dsc64$descriptor *  const           IN
*       dq         dsc64$descriptor *  const           IN
*       qinv       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if n, d, pv,
*               qv, dp, dq or qinv are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static int parts_fit(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                     const struct dsc64$descriptor *d, const struct dsc64$descriptor *pv,
                     const struct dsc64$descriptor *qv, const struct dsc64$descriptor *dp,
                     const struct dsc64$descriptor *dq, const struct dsc64$descriptor *qinv)
{
    DSC64_IN(n);
    DSC64_IN(d);
    DSC64_IN(pv);
    DSC64_IN(qv);
    DSC64_IN(dp);
    DSC64_IN(dq);
    DSC64_IN(qinv);
    struct dsc$descriptor_a *nc = sub(ctx, KS_N), *p = sub(ctx, KS_P), *q = sub(ctx, KS_Q);
    struct dsc64$descriptor v;
    size_t k = (size_t) rv(ctx, RV_K), pb = (size_t) rv(ctx, RV_PB), qb = (size_t) rv(ctx, RV_QB);
    int ok = fit(ctx, RF_P, pb, pv) & fit(ctx, RF_Q, qb, qv) & fit(ctx, RF_D, k, d);
    ok &= fit(ctx, RF_DP, pb, dp) & fit(ctx, RF_DQ, qb, dq) & fit(ctx, RF_WP, pb, qinv);
    bview(ctx, RF_WP, 0, pb, &v);
    ok &= bn_load_lt(p, P_QI, &v);                       /* qinv < p              */
    bview(ctx, RF_Q, 0, qb, &v);
    bn_load(p, P_0, &v);                                 /* q mod p               */
    bn_mul(p, P_0, P_0, P_QI);
    bn_set(p, P_1, 1);
    ok &= bn_eq(p, P_0, P_1);                            /* qinv q = 1 (mod p)    */
    bn_load(p, P_0, n);
    ok &= bn_is_zero(p, P_0);                            /* p divides n           */
    bn_load(q, Q_0, n);
    ok &= bn_is_zero(q, Q_0);                            /* q divides n           */
    bview(ctx, RF_P, 0, pb, &v);
    (void) bn_load_lt(nc, N_A, &v);                      /* p < n: by the lengths */
    bview(ctx, RF_Q, 0, qb, &v);
    (void) bn_load_lt(nc, N_B, &v);
    bn_mul(nc, N_A, N_A, N_B);
    ok &= bn_is_zero(nc, N_A);                           /* n divides p q         */
    forget_work(ctx);
    return (int) cr_declassify((uint64_t) ok);           /* told: the key is good */
}

/*
* Function: blinding
*
* Description: The blinding factors from seed (rsa.c's head): r =
*              SHAKE256(seed), k bytes, mod n; vf = r^-1 by Fermat modulo p and
*              q and Garner's formula; vi = r^e. SS$_NORMAL; CR$_BADKEY if r vf
*              is not 1 (a p or q that is no prime); or the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       seed       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int blinding(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *seed)
{
    DSC64_IN(seed);
    struct dsc$descriptor_a *n = sub(ctx, KS_N), *p = sub(ctx, KS_P), *q = sub(ctx, KS_Q);
    struct dsc64$descriptor x, pm2, qm2, e;
    size_t k = (size_t) rv(ctx, RV_K), pb = (size_t) rv(ctx, RV_PB), qb = (size_t) rv(ctx, RV_QB);
    unsigned int st;
    bview(ctx, RF_X, 0, k, &x);
    st = sha3_digest(SHA3$K_SHAKE256, seed, &x);
    if ($VMS_STATUS_SUCCESS(st)) {
        bn_load(n, N_X, &x);                             /* r                     */
        bn_load(p, P_0, &x);
        bn_load(q, Q_0, &x);
        minus_two(ctx, RF_P, RF_WP, pb);
        minus_two(ctx, RF_Q, RF_WQ, qb);
        bview(ctx, RF_WP, 0, pb, &pm2);
        bview(ctx, RF_WQ, 0, qb, &qm2);
        bn_exp(p, P_1, P_0, &pm2, bn_bits(p));          /* r^-1 mod p            */
        bn_exp(q, Q_1, Q_0, &qm2, bn_bits(q));          /* r^-1 mod q            */
        crt(ctx);                                        /* r^-1 mod n            */
        bn_copy(n, N_VF, N_A);
        bview(ctx, RF_E, 0, k, &e);
        bn_exp(n, N_VI, N_X, &e, (unsigned int) rv(ctx, RV_EB));
        bn_mul(n, N_A, N_X, N_VF);
        bn_set(n, N_B, 1);
        st = cr_declassify((uint64_t) bn_eq(n, N_A, N_B)) ? SS$_NORMAL : CR$_BADKEY;
        forget_work(ctx);
        cr_wipe(fld(ctx, RF_X));
    }
    return st;
}

/*
* Function: rsa_private_new
*
* Description: A private key (rsa.h): the public half; the contexts of p and q;
*              the lengths of p and q adding up to n's; parts_fit; the
*              blinding; a test of the private operation on a random number
*              (vi), which must come back by e; SHA-256 of I2OSP(d, k) for the
*              implicit rejection. A check that fails is CR$_BADKEY; on any
*              failure nothing is left behind.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       n          dsc64$descriptor *  const           IN
*       e          dsc64$descriptor *  const           IN
*       d          dsc64$descriptor *  const           IN
*       p          dsc64$descriptor *  const           IN
*       q          dsc64$descriptor *  const           IN
*       dp         dsc64$descriptor *  const           IN
*       dq         dsc64$descriptor *  const           IN
*       qinv       dsc64$descriptor *  const           IN
*       seed       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if n, e, d, p,
*               q, dp, dq, qinv or seed are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_private_new(struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *n,
                             const struct dsc64$descriptor *e, const struct dsc64$descriptor *d,
                             const struct dsc64$descriptor *p, const struct dsc64$descriptor *q,
                             const struct dsc64$descriptor *dp, const struct dsc64$descriptor *dq,
                             const struct dsc64$descriptor *qinv, const struct dsc64$descriptor *seed)
{
    DSC64_IN(n);
    DSC64_IN(e);
    DSC64_IN(d);
    DSC64_IN(p);
    DSC64_IN(q);
    DSC64_IN(dp);
    DSC64_IN(dq);
    DSC64_IN(qinv);
    DSC64_IN(seed);
    struct dsc64$descriptor v;
    struct dsc$descriptor dh;
    size_t k = 0;
    unsigned int st, sum;
    PROGRAM_ERROR_IF(cr_dspan(seed, 0, 0) < RSA_MINSEED, "RSA blinding seed shorter than 32 bytes");
    st = cr_ctx_new(ctx, BLK$K_RSA, &k_rsa_lay);
    if ($VMS_STATUS_SUCCESS(st)) {
        st = make_public(ctx, n, e);
        if ($VMS_STATUS_SUCCESS(st)) st = bn_new(sub(ctx, KS_P), p, P_REGS);
        if ($VMS_STATUS_SUCCESS(st)) st = bn_new(sub(ctx, KS_Q), q, Q_REGS);
        if ($VMS_STATUS_SUCCESS(st)) {
            k = (size_t) rv(ctx, RV_K);
            rs(ctx, RV_PB, bn_bytes(sub(ctx, KS_P)));
            rs(ctx, RV_QB, bn_bytes(sub(ctx, KS_Q)));
            rs(ctx, RV_PRIV, 1);
            sum = bn_bits(sub(ctx, KS_P)) + bn_bits(sub(ctx, KS_Q));
            st = sum == rv(ctx, RV_BITS) || sum == rv(ctx, RV_BITS) + 1 ? SS$_NORMAL : CR$_BADKEY;
        }
        if ($VMS_STATUS_SUCCESS(st)) st = parts_fit(ctx, n, d, p, q, dp, dq, qinv) ? SS$_NORMAL : CR$_BADKEY;
        if ($VMS_STATUS_SUCCESS(st)) st = blinding(ctx, seed);
        if ($VMS_STATUS_SUCCESS(st)) {
            bview(ctx, RF_EM, 0, k, &v);
            bn_store(sub(ctx, KS_N), N_VI, &v);
            st = rsadp(ctx, 0) ? SS$_NORMAL : CR$_BADKEY;
            cr_wipe(fld(ctx, RF_EM));
        }
        if ($VMS_STATUS_SUCCESS(st)) {
            bview(ctx, RF_D, 0, k, &v);
            cr_view(&dh, fld(ctx, RF_DH), 0, 32);
            st = hash_digest(HASH$K_SHA256, &v, &dh);
        }
        if (!$VMS_STATUS_SUCCESS(st)) {
            drop(ctx);
            cr_ctx_free(ctx, BLK$K_RSA);
        }
    }
    return st;
}

/*
* Function: rsa_len
*
* Description: k, the modulus's length in bytes (rsa.h).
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
size_t rsa_len(const struct dsc$descriptor_a *ctx)
{
    return (size_t) rv(ctx, RV_K);
}

/*
* Function: rsa_bits
*
* Description: The modulus's length in bits (rsa.h).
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_bits(const struct dsc$descriptor_a *ctx)
{
    return (unsigned int) rv(ctx, RV_BITS);
}

/*
* Function: rsa_out_len
*
* Description: The length of the message the last decryption wrote (rsa.h).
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
size_t rsa_out_len(const struct dsc$descriptor_a *ctx)
{
    return (size_t) rv(ctx, RV_OUT);
}

/*
* Function: encode_pkcs1
*
* Description: EMSA-PKCS1-v1_5 (RFC 8017, 9.2) of digest (hash alg) into array
*              f, k bytes: 00 01, FF up to the 00, DigestInfo's DER, the
*              digest. A digest of another length, and a key with no room for
*              eight bytes of FF, are program errors (the second cannot happen
*              above 1024 bits).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       alg        unsigned int        -               IN
*       digest     dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void encode_pkcs1(const struct dsc$descriptor_a *ctx, unsigned int f, unsigned int alg,
                         const struct dsc$descriptor *digest)
{
    DSC_IN(digest);
    const struct dsc$descriptor_a *a = fld(ctx, f);
    struct dsc64$descriptor dg;
    size_t row = dinfo_row(alg), h = cr_l(&k_dinfo_d, DC_N * row + DC_LEN);
    unsigned int arc = cr_l(&k_dinfo_d, DC_N * row + DC_ARC);
    size_t k = (size_t) rv(ctx, RV_K), tlen = (arc == 0 ? TX_SHA1LEN : TX_NISTLEN + 7) + h, at, i;
    PROGRAM_ERROR_IF(digest->dsc$w_length != h, "digest not of its hash's length");
    PROGRAM_ERROR_IF(k < tlen + 11, "RSA key too short for this hash");
    at = k - tlen;
    cr_bs(a, 0, 0);
    cr_bs(a, 1, 1);
    for (i = 2; i < at - 1; i++) cr_bs(a, i, 0xff);
    cr_bs(a, at - 1, 0);
    if (arc == 0) {
        cr_copy(a, at, &k_text_d, TX_SHA1, TX_SHA1LEN);
    } else {
        cr_bs(a, at, 0x30);                              /* SEQUENCE, its length  */
        cr_bs(a, at + 1, (unsigned int) (TX_NISTLEN + 5 + h));
        cr_copy(a, at + 2, &k_text_d, TX_NIST, TX_NISTLEN);
        cr_bs(a, at + 2 + TX_NISTLEN, arc);              /* the OID's last arc    */
        cr_bs(a, at + 3 + TX_NISTLEN, 0x05);             /* NULL                  */
        cr_bs(a, at + 4 + TX_NISTLEN, 0x00);
        cr_bs(a, at + 5 + TX_NISTLEN, 0x04);             /* OCTET STRING, length  */
        cr_bs(a, at + 6 + TX_NISTLEN, (unsigned int) h);
    }
    dsc64_of(&dg, digest);
    cr_in(a, k - h, &dg, 0, h);
}

/*
* Function: rsa_pkcs1_sign
*
* Description: RSASSA-PKCS1-v1_5 signing (rsa.h): the encoding into RF_EM, the
*              private operation, the block out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       digest     dsc$descriptor *    const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pkcs1_sign(const struct dsc$descriptor_a *ctx, unsigned int alg, const struct dsc$descriptor *digest,
                            const struct dsc64$descriptor *sig)
{
    DSC_IN(digest);
    DSC64_IN(sig);
    size_t k = (size_t) rv(ctx, RV_K);
    PROGRAM_ERROR_IF(cr_dspan(sig, 0, 0) != k, "RSA signature output not of the modulus's length");
    encode_pkcs1(ctx, RF_EM, alg, digest);
    (void) rsadp(ctx, 1);
    cr_out(sig, 0, fld(ctx, RF_EM), 0, k);
    cr_wipe(fld(ctx, RF_EM));
    return SS$_NORMAL;
}

/*
* Function: rsa_pkcs1_verify
*
* Description: RSASSA-PKCS1-v1_5 verification (rsa.h): the signature's length
*              and range, the public operation, the block compared with the
*              encoding made here - rebuilt, never parsed, so that no forged
*              padding passes (Bleichenbacher 2006).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       digest     dsc$descriptor *    const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pkcs1_verify(const struct dsc$descriptor_a *ctx, unsigned int alg,
                              const struct dsc$descriptor *digest, const struct dsc64$descriptor *sig)
{
    DSC_IN(digest);
    DSC64_IN(sig);
    struct dsc64$descriptor db;
    size_t k = (size_t) rv(ctx, RV_K);
    unsigned int st = CR$_BADSIG;
    encode_pkcs1(ctx, RF_DB, alg, digest);
    if (cr_dspan(sig, 0, 0) == k && below_n(ctx, sig)) {
        rsaep(ctx, sig);
        bview(ctx, RF_DB, 0, k, &db);
        if (cr_eq_ct(fld(ctx, RF_EM), 0, &db)) st = SS$_NORMAL;
    }
    cr_wipe(fld(ctx, RF_EM));
    cr_wipe(fld(ctx, RF_DB));
    return st;
}

/*
* Function: mgf_xor
*
* Description: MGF1 (RFC 8017, B.2.1) of seed with the hash in slot (KS_H or
*              KS_G), xored into bytes off .. off + len - 1 of array f:
*              Hash(seed || C) for C = 0, 1, .., the counter four bytes big-
*              endian in RF_CTR. seed must not overlap the bytes it masks.
*              RF_HB and RF_CTR are wiped after.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       slot       size_t              -               IN
*       seed       dsc64$descriptor *  const           IN
*       f          unsigned int        -               IN
*       off        size_t              -               IN
*       len        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void mgf_xor(const struct dsc$descriptor_a *ctx, size_t slot, const struct dsc64$descriptor *seed,
                    unsigned int f, size_t off, size_t len)
{
    DSC64_IN(seed);
    const struct dsc$descriptor_a *a = fld(ctx, f), *hb = fld(ctx, RF_HB), *ctr = fld(ctx, RF_CTR);
    struct dsc64$descriptor cv;
    struct dsc$descriptor hv;
    size_t h = hash_len((unsigned int) rv(ctx, slot == KS_H ? RV_HALG : RV_GALG)), done = 0, i, take;
    uint32_t c = 0;
    cr_view(&hv, hb, 0, h);
    bview(ctx, RF_CTR, 0, 4, &cv);
    while (done < len) {
        cr_sbe32(ctr, 0, c);
        hash_add(sub(ctx, slot), seed);
        hash_add(sub(ctx, slot), &cv);
        hash_end(sub(ctx, slot), &hv);
        take = len - done < h ? len - done : h;
        for (i = 0; i < take; i++) cr_bs(a, off + done + i, cr_b(a, off + done + i) ^ cr_b(hb, i));
        done += take;
        c++;
    }
    cr_wipe(hb);
    cr_wipe(ctr);
}

/*
* Function: pss_hash
*
* Description: PSS's H = Hash(00 x 8 || mHash || salt) (RFC 8017, 9.1.1, steps
*              5 and 6) into RF_HB, with the hash in KS_H.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       digest     dsc$descriptor *    const           IN
*       salt       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest or
*               salt are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void pss_hash(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *digest,
                     const struct dsc64$descriptor *salt)
{
    DSC_IN(digest);
    DSC64_IN(salt);
    struct dsc64$descriptor z;
    struct dsc$descriptor hv;
    cr_view64(&z, &k_text_d, TX_ZEROS, TX_ZEROSN);
    cr_view(&hv, fld(ctx, RF_HB), 0, hash_len((unsigned int) rv(ctx, RV_HALG)));
    hash_add(sub(ctx, KS_H), &z);
    hash_add_dx(sub(ctx, KS_H), digest);
    hash_add(sub(ctx, KS_H), salt);
    hash_end(sub(ctx, KS_H), &hv);
}

/*
* Function: rsa_pss_sign
*
* Description: RSASSA-PSS signing (rsa.h; RFC 8017, 9.1.1): emBits = modBits -
*              1; the encoding at the end of RF_EM (a zero byte in front when
*              emLen is k - 1): DB = PS || 01 || salt masked by MGF1(H), its
*              top bits cleared, H, BC; then the private operation.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       mgf        unsigned int        -               IN
*       digest     dsc$descriptor *    const           IN
*       salt       dsc64$descriptor *  const           IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest, salt
*               or sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pss_sign(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                          const struct dsc$descriptor *digest, const struct dsc64$descriptor *salt,
                          const struct dsc64$descriptor *sig)
{
    DSC_IN(digest);
    DSC64_IN(salt);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM);
    struct dsc64$descriptor hv;
    size_t k = (size_t) rv(ctx, RV_K), h = pss_hlen(alg), slen = cr_dspan(salt, 0, 0);
    unsigned int embits = (unsigned int) rv(ctx, RV_BITS) - 1, st;
    size_t emlen = (embits + 7) / 8, off = k - emlen, dblen = emlen - h - 1;
    (void) pss_hlen(mgf);
    PROGRAM_ERROR_IF(digest->dsc$w_length != h, "digest not of its hash's length");
    PROGRAM_ERROR_IF(slen > emlen || emlen - slen < h + 2, "RSA key too short for this hash and salt");
    PROGRAM_ERROR_IF(cr_dspan(sig, 0, 0) != k, "RSA signature output not of the modulus's length");
    st = use_hash(ctx, KS_H, RV_HALG, alg);
    if ($VMS_STATUS_SUCCESS(st)) st = use_hash(ctx, KS_G, RV_GALG, mgf);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_wipe(em);
        pss_hash(ctx, digest, salt);
        cr_copy(em, off + dblen, fld(ctx, RF_HB), 0, h);     /* H                   */
        cr_bs(em, off + dblen - slen - 1, 1);                 /* PS || 01 || salt    */
        cr_in(em, off + dblen - slen, salt, 0, slen);
        bview(ctx, RF_EM, off + dblen, h, &hv);
        mgf_xor(ctx, KS_G, &hv, RF_EM, off, dblen);
        cr_bs(em, off, cr_b(em, off) & (0xffu >> (8 * emlen - embits)));
        cr_bs(em, off + emlen - 1, 0xbc);
        (void) rsadp(ctx, 1);
        cr_out(sig, 0, em, 0, k);
        cr_wipe(em);
    }
    return st;
}

/*
* Function: rsa_pss_verify
*
* Description: RSASSA-PSS verification (rsa.h; RFC 8017, 9.1.2): the
*              signature's length and range, the public operation; then EMSA-
*              PSS-VERIFY step by step - the byte in front zero, BC, the top
*              bits zero, DB unmasked, PS zero and the 01, H' = H. The data is
*              public: the checks may branch.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       mgf        unsigned int        -               IN
*       digest     dsc$descriptor *    const           IN
*       slen       size_t              -               IN
*       sig        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if digest or
*               sig are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pss_verify(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                            const struct dsc$descriptor *digest, size_t slen, const struct dsc64$descriptor *sig)
{
    DSC_IN(digest);
    DSC64_IN(sig);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM);
    struct dsc64$descriptor hv, salt, h2;
    size_t k = (size_t) rv(ctx, RV_K), h = pss_hlen(alg), i;
    unsigned int embits = (unsigned int) rv(ctx, RV_BITS) - 1, st, mask = 0xffu;
    size_t emlen = (embits + 7) / 8, off = k - emlen, dblen = emlen - h - 1;
    int ok;
    (void) pss_hlen(mgf);
    PROGRAM_ERROR_IF(digest->dsc$w_length != h, "digest not of its hash's length");
    st = use_hash(ctx, KS_H, RV_HALG, alg);
    if ($VMS_STATUS_SUCCESS(st)) st = use_hash(ctx, KS_G, RV_GALG, mgf);
    if ($VMS_STATUS_SUCCESS(st)) {
        mask >>= 8 * emlen - embits;
        ok = slen <= emlen && emlen - slen >= h + 2 && cr_dspan(sig, 0, 0) == k && below_n(ctx, sig);
        if (ok) rsaep(ctx, sig);
        ok = ok && (off == 0 || cr_b(em, 0) == 0) && cr_b(em, off + emlen - 1) == 0xbc &&
             (cr_b(em, off) & ~mask) == 0;
        if (ok) {
            bview(ctx, RF_EM, off + dblen, h, &hv);
            mgf_xor(ctx, KS_G, &hv, RF_EM, off, dblen);
            cr_bs(em, off, cr_b(em, off) & mask);
            for (i = 0; i < dblen - slen - 1; i++) ok = ok && cr_b(em, off + i) == 0;
            ok = ok && cr_b(em, off + dblen - slen - 1) == 1;
        }
        if (ok) {
            bview(ctx, RF_EM, off + dblen - slen, slen, &salt);
            pss_hash(ctx, digest, &salt);
            bview(ctx, RF_HB, 0, h, &h2);
            ok = cr_eq_ct(em, off + dblen, &h2);
        }
        st = ok ? SS$_NORMAL : CR$_BADSIG;
        cr_wipe(em);
        cr_wipe(fld(ctx, RF_HB));
    }
    return st;
}

/*
* Function: shift_left
*
* Description: Bytes 0 .. len - 1 of array f moved s bytes to the left (0 <= s
*              <= len), zeros coming in at the end - without an index that
*              depends on s: for each power of two up to len, a shift by it,
*              taken or not under the mask of that bit of s (rsa.c's head).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       len        size_t              -               IN
*       s          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void shift_left(const struct dsc$descriptor_a *ctx, unsigned int f, size_t len, uint64_t s)
{
    const struct dsc$descriptor_a *a = fld(ctx, f);
    size_t step, i;
    uint64_t take, v;
    for (step = 1; step <= len; step <<= 1) {
        take = mask_eq(s & step, step);
        for (i = 0; i < len; i++) {
            v = i + step < len ? cr_b(a, i + step) : 0u;
            cr_bs(a, i, (unsigned int) ((v & take) | (cr_b(a, i) & ~take)));
        }
    }
}

/*
* Function: give_out
*
* Description: The first len bytes of array f into out, which must have room
*              for max bytes at least (a program error if not): byte i where i
*              < len, zero after - by masks, since len is secret until the
*              caller is given it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          unsigned int        -               IN
*       len        uint64_t            -               IN
*       max        size_t              -               IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void give_out(const struct dsc$descriptor_a *ctx, unsigned int f, uint64_t len, size_t max,
                     const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *a = fld(ctx, f);
    uint64_t room = cr_dspan(out, 0, 0), i;
    PROGRAM_ERROR_IF(room < max, "RSA decryption output with less room than the longest message");
    for (i = 0; i < room; i++) cr_dbs(out, i, i < max ? (unsigned int) (cr_b(a, (size_t) i) & mask_lt(i, len)) : 0u);
}

/*
* Function: rsa_oaep_encrypt
*
* Description: RSAES-OAEP encryption (rsa.h; RFC 8017, 7.1.1): DB = lHash || PS
*              || 01 || M, the seed, the two masks, EM = 00 || maskedSeed ||
*              maskedDB, the public operation - EM is below n, its first byte
*              being zero.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       mgf        unsigned int        -               IN
*       label      dsc64$descriptor *  const           IN
*       seed       dsc64$descriptor *  const           IN
*       msg        dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if label, seed,
*               msg or ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_oaep_encrypt(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                              const struct dsc64$descriptor *label, const struct dsc64$descriptor *seed,
                              const struct dsc64$descriptor *msg, const struct dsc64$descriptor *ct)
{
    DSC64_IN(label);
    DSC64_IN(seed);
    DSC64_IN(msg);
    DSC64_IN(ct);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM);
    struct dsc64$descriptor sv, dv, ev;
    struct dsc$descriptor lh;
    size_t k = (size_t) rv(ctx, RV_K), h = pss_hlen(alg), mlen = cr_dspan(msg, 0, 0), dblen = k - h - 1;
    unsigned int st;
    (void) pss_hlen(mgf);
    PROGRAM_ERROR_IF(k < 2 * h + 2, "RSA key too short for this OAEP hash");
    PROGRAM_ERROR_IF(mlen > k - 2 * h - 2, "message too long for this RSA key and OAEP hash");
    PROGRAM_ERROR_IF(cr_dspan(seed, 0, 0) != h, "OAEP seed not of its hash's length");
    PROGRAM_ERROR_IF(cr_dspan(ct, 0, 0) != k, "RSA ciphertext output not of the modulus's length");
    st = use_hash(ctx, KS_H, RV_HALG, alg);
    if ($VMS_STATUS_SUCCESS(st)) st = use_hash(ctx, KS_G, RV_GALG, mgf);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_wipe(em);
        cr_view(&lh, em, 1 + h, h);                           /* lHash, DB's front   */
        hash_add(sub(ctx, KS_H), label);
        hash_end(sub(ctx, KS_H), &lh);
        cr_bs(em, k - mlen - 1, 1);
        cr_in(em, k - mlen, msg, 0, mlen);
        cr_in(em, 1, seed, 0, h);
        bview(ctx, RF_EM, 1, h, &sv);
        mgf_xor(ctx, KS_G, &sv, RF_EM, 1 + h, dblen);         /* maskedDB            */
        bview(ctx, RF_EM, 1 + h, dblen, &dv);
        mgf_xor(ctx, KS_G, &dv, RF_EM, 1, h);                 /* maskedSeed          */
        bview(ctx, RF_EM, 0, k, &ev);
        rsaep(ctx, &ev);
        cr_out(ct, 0, em, 0, k);
        cr_wipe(em);
    }
    return st;
}

/*
* Function: ct_in
*
* Description: The checks a decryption starts with: ct of k bytes (else
*              CR$_BADLEN), copied into RF_EM, below n (else CR$_DECRYPT) -
*              both public.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int ct_in(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct)
{
    DSC64_IN(ct);
    struct dsc64$descriptor ev;
    size_t k = (size_t) rv(ctx, RV_K);
    unsigned int st = CR$_BADLEN;
    if (cr_dspan(ct, 0, 0) == k) {
        cr_in(fld(ctx, RF_EM), 0, ct, 0, k);
        bview(ctx, RF_EM, 0, k, &ev);
        st = below_n(ctx, &ev) ? SS$_NORMAL : CR$_DECRYPT;
    }
    return st;
}

/*
* Function: rsa_oaep_decrypt
*
* Description: RSAES-OAEP decryption (rsa.h; RFC 8017, 7.1.2): out zeroed
*              first, so that every failure leaves zeros; the private
*              operation; seed and DB unmasked; then, by masks over every byte,
*              Y = 0, lHash' = lHash, PS zeros up to the 01; the message moved
*              to the front and given out - or, if a check failed, zeros, and
*              CR$_DECRYPT. Even the status is made from the mask, without a
*              branch.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       alg        unsigned int        -               IN
*       mgf        unsigned int        -               IN
*       label      dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if label, ct or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_oaep_decrypt(const struct dsc$descriptor_a *ctx, unsigned int alg, unsigned int mgf,
                              const struct dsc64$descriptor *label, const struct dsc64$descriptor *ct,
                              const struct dsc64$descriptor *out)
{
    DSC64_IN(label);
    DSC64_IN(ct);
    DSC64_IN(out);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM);
    struct dsc64$descriptor sv, dv, lv;
    struct dsc$descriptor hv;
    size_t k = (size_t) rv(ctx, RV_K), h = pss_hlen(alg), dblen = k - h - 1, i;
    unsigned int st;
    uint64_t good, looking = ~(uint64_t) 0, z, one, hit, start = 0, mlen;
    (void) pss_hlen(mgf);
    PROGRAM_ERROR_IF(k < 2 * h + 2, "RSA key too short for this OAEP hash");
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) < k - 2 * h - 2, "RSA decryption output with less room than the longest message");
    cr_dfill(out, 0);                                         /* zeros, whatever fails */
    rs(ctx, RV_OUT, 0);
    st = ct_in(ctx, ct);
    if ($VMS_STATUS_SUCCESS(st)) st = use_hash(ctx, KS_H, RV_HALG, alg);
    if ($VMS_STATUS_SUCCESS(st)) st = use_hash(ctx, KS_G, RV_GALG, mgf);
    if ($VMS_STATUS_SUCCESS(st)) {
        (void) rsadp(ctx, 1);
        bview(ctx, RF_EM, 1 + h, dblen, &dv);
        mgf_xor(ctx, KS_G, &dv, RF_EM, 1, h);                 /* seed                */
        bview(ctx, RF_EM, 1, h, &sv);
        mgf_xor(ctx, KS_G, &sv, RF_EM, 1 + h, dblen);         /* DB                  */
        cr_view(&hv, fld(ctx, RF_HB), 0, h);
        hash_add(sub(ctx, KS_H), label);
        hash_end(sub(ctx, KS_H), &hv);                        /* lHash               */
        bview(ctx, RF_HB, 0, h, &lv);
        good = mask_eq(cr_b(em, 0), 0) & (0u - (uint64_t) cr_eq_ct(em, 1 + h, &lv));
        for (i = 1 + 2 * h; i < k; i++) {                     /* PS, the 01          */
            z = mask_eq(cr_b(em, i), 0);
            one = mask_eq(cr_b(em, i), 1);
            hit = looking & one;
            start = (hit & (i + 1)) | (~hit & start);
            good &= ~(looking & ~z & ~one);
            looking &= z;
        }
        good &= ~looking;
        mlen = (k - start) & good;
        shift_left(ctx, RF_EM, k, start & good);
        give_out(ctx, RF_EM, mlen, k - 2 * h - 2, out);
        rs(ctx, RV_OUT, mlen);
        st = (unsigned int) ((SS$_NORMAL & good) | (CR$_DECRYPT & ~good));
        cr_wipe(em);
        cr_wipe(fld(ctx, RF_HB));
    }
    return st;
}

/*
* Function: rsa_pkcs1_encrypt
*
* Description: RSAES-PKCS1-v1_5 encryption (rsa.h; RFC 8017, 7.2.1): EM = 00 02
*              PS 00 M, PS's bytes 1 + (x mod 255) for the bytes x of
*              SHAKE256(seed) - so never zero; the public operation.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       seed       dsc64$descriptor *  const           IN
*       msg        dsc64$descriptor *  const           IN
*       ct         dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if seed, msg or
*               ct are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pkcs1_encrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *seed,
                               const struct dsc64$descriptor *msg, const struct dsc64$descriptor *ct)
{
    DSC64_IN(seed);
    DSC64_IN(msg);
    DSC64_IN(ct);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM), *x = fld(ctx, RF_X);
    struct dsc64$descriptor xv, ev;
    size_t k = (size_t) rv(ctx, RV_K), mlen = cr_dspan(msg, 0, 0), i;
    unsigned int st;
    PROGRAM_ERROR_IF(mlen > k - 11, "message too long for this RSA key");
    PROGRAM_ERROR_IF(cr_dspan(seed, 0, 0) < RSA_MINSEED, "RSA padding seed shorter than 32 bytes");
    PROGRAM_ERROR_IF(cr_dspan(ct, 0, 0) != k, "RSA ciphertext output not of the modulus's length");
    bview(ctx, RF_X, 0, k, &xv);
    st = sha3_digest(SHA3$K_SHAKE256, seed, &xv);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_bs(em, 0, 0);
        cr_bs(em, 1, 2);
        for (i = 2; i < k - mlen - 1; i++) cr_bs(em, i, 1u + cr_b(x, i) % 255u);
        cr_bs(em, k - mlen - 1, 0);
        cr_in(em, k - mlen, msg, 0, mlen);
        bview(ctx, RF_EM, 0, k, &ev);
        rsaep(ctx, &ev);
        cr_out(ct, 0, em, 0, k);
        cr_wipe(em);
        cr_wipe(x);
    }
    return st;
}

/*
* Function: irprf
*
* Description: IRPRF of draft-irtf-cfrg-rsa-guidance (7.2), keyed by the HMAC
*              in KS_M: HMAC-SHA256(KDK, I2OSP(i, 2) || label || I2OSP(bits,
*              2)) for i = 0, 1, .., concatenated into array f until len bytes
*              (bits = 8 len). The label is bytes lo .. lo + ln - 1 of k_text.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       lo         size_t              -               IN
*       ln         size_t              -               IN
*       f          unsigned int        -               IN
*       len        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
static void irprf(const struct dsc$descriptor_a *ctx, size_t lo, size_t ln, unsigned int f, size_t len)
{
    const struct dsc$descriptor_a *a = fld(ctx, f), *hb = fld(ctx, RF_HB), *ctr = fld(ctx, RF_CTR);
    struct dsc64$descriptor cv;
    struct dsc$descriptor hv;
    size_t done = 0, take, bits = 8 * len;
    unsigned int i = 0;
    cr_view(&hv, hb, 0, 32);
    bview(ctx, RF_CTR, 0, ln + 4, &cv);
    cr_copy(ctr, 2, &k_text_d, lo, ln);
    cr_bs(ctr, 2 + ln, (unsigned int) (bits >> 8) & 0xffu);
    cr_bs(ctr, 3 + ln, (unsigned int) bits & 0xffu);
    while (done < len) {
        cr_bs(ctr, 0, i >> 8);
        cr_bs(ctr, 1, i & 0xffu);
        hmac_add(sub(ctx, KS_M), &cv);
        hmac_end(sub(ctx, KS_M), &hv);
        take = len - done < 32 ? len - done : 32;
        cr_copy(a, done, hb, 0, take);
        done += take;
        i++;
    }
    cr_wipe(hb);
    cr_wipe(ctr);
}

/*
* Function: rsa_pkcs1_decrypt
*
* Description: RSAES-PKCS1-v1_5 decryption with implicit rejection (rsa.h;
*              draft-irtf-cfrg-rsa-guidance, 7.2): out zeroed first (a
*              ciphertext of another length or not below n leaves zeros); KDK =
*              HMAC-SHA256(DH, ct); 128 candidate lengths and a synthetic
*              message from it; the private operation; the last candidate below
*              k - 10 (each masked to the bits of k - 10) is the synthetic
*              length; the padding checked by masks (00 02, eight nonzero
*              bytes, a zero after them); the real or the synthetic block
*              chosen byte by byte, the message moved to the front and given
*              out.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       ct         dsc64$descriptor *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ct or out
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int rsa_pkcs1_decrypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *ct,
                               const struct dsc64$descriptor *out)
{
    DSC64_IN(ct);
    DSC64_IN(out);
    const struct dsc$descriptor_a *em = fld(ctx, RF_EM), *x = fld(ctx, RF_X), *l = fld(ctx, RF_L);
    struct dsc$descriptor dh, kdk;
    size_t k = (size_t) rv(ctx, RV_K), maxsep = k - 10, i, c, w;
    unsigned int st, lbits = 0;
    uint64_t lmask, v, sel, al = 0, err, looking = ~(uint64_t) 0, z, hit, start = 0, mlen;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) < k - 11, "RSA decryption output with less room than the longest message");
    cr_dfill(out, 0);                                         /* zeros, whatever fails */
    rs(ctx, RV_OUT, 0);
    st = ct_in(ctx, ct);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view(&dh, fld(ctx, RF_DH), 0, 32);
        cr_view(&kdk, fld(ctx, RF_HB), 0, 32);
        st = hmac_digest(HASH$K_SHA256, &dh, ct, &kdk);
        if ($VMS_STATUS_SUCCESS(st)) st = hmac_new(sub(ctx, KS_M), HASH$K_SHA256, &kdk);
        cr_wipe(fld(ctx, RF_HB));
    }
    if ($VMS_STATUS_SUCCESS(st)) {
        irprf(ctx, TX_LENGTH, TX_LENGTHN, RF_L, 2 * CANDIDATES);
        irprf(ctx, TX_MESSAGE, TX_MESSAGEN, RF_X, k);
        hmac_free(sub(ctx, KS_M));
        (void) rsadp(ctx, 1);
        for (w = maxsep; w != 0; w >>= 1) lbits++;
        lmask = ((uint64_t) 1 << lbits) - 1u;
        for (c = 0; c < CANDIDATES; c++) {
            v = ((uint64_t) cr_b(l, 2 * c) << 8 | cr_b(l, 2 * c + 1)) & lmask;
            sel = mask_lt(v, maxsep);
            al = (v & sel) | (al & ~sel);
        }
        err = ~mask_eq(cr_b(em, 0), 0) | ~mask_eq(cr_b(em, 1), 2);
        for (i = 2; i < k; i++) {
            z = mask_eq(cr_b(em, i), 0);
            if (i < 10) err |= z;                             /* PS: eight nonzero    */
            if (i >= 10) {                                    /* the first zero after */
                hit = looking & z;
                start = (hit & (i + 1)) | (~hit & start);
                looking &= ~z;
            }
        }
        err |= looking;
        for (i = 0; i < k; i++) cr_bs(em, i, (unsigned int) ((cr_b(x, i) & err) | (cr_b(em, i) & ~err)));
        start = ((k - al) & err) | (start & ~err);
        mlen = k - start;
        shift_left(ctx, RF_EM, k, start);
        give_out(ctx, RF_EM, mlen, k - 11, out);
        rs(ctx, RV_OUT, mlen);
        cr_wipe(em);
        cr_wipe(x);
        cr_wipe(l);
    }
    return st;
}

/*
* Function: rsa_free
*
* Description: Wipes the key and gives it back (rsa.h): the sub-contexts freed,
*              then the context, whose arrays cr_ctx_free wipes.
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
*   2026-12-17  Bruli       Claude       New: RSA - PKCS #1 v1.5 and PSS signatures, OAEP, PKCS #1 v1.5 encryption with implicit rejection, blinding
*
* Copyright: (C) Bruli, 2026
*
*/
void rsa_free(struct dsc$descriptor_a *ctx)
{
    drop(ctx);
    cr_ctx_free(ctx, BLK$K_RSA);
}
