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
 * prehash.c - the pre-hash functions of HashML-DSA (FIPS 204, 5.4) and
 * HashSLH-DSA (FIPS 205, 10.2): which may be used, their object
 * identifiers, the digest of a message under each. Internal to the
 * library (cr_int.h).
 *
 * The signature then covers M' = 1 || |ctx| || ctx || OID || PH(M): the
 * OID names the function, so a signature over a SHA-256 digest cannot pass
 * as one over a SHA-512 digest. The OID is the full DER encoding of the
 * OBJECT IDENTIFIER, tag and length included, as both standards write it
 * (FIPS 204, Algorithm 4; FIPS 205, Algorithm 23): 06 09 60 86 48 01 65 03
 * 04 02 nn for 2.16.840.1.101.3.4.2.nn. SHAKE128 gives 256 bits and
 * SHAKE256 512 bits as pre-hash.
 *
 * The functions are the twelve the two standards allow: SHA-224, SHA-256,
 * SHA-384, SHA-512, SHA-512/224, SHA-512/256, SHA3-224, SHA3-256,
 * SHA3-384, SHA3-512, SHAKE128, SHAKE256 - by their HASH$K_ and SHA3$K_
 * ids. Another id (MD5, SHA-1, an unknown one) is a program error.
 */
#include "hash.h"
#include "sha3.h"
#include "cr_int.h"

/* one row per function: the id, the digest length, the last byte of the
 * OID */
#define PH_ID   0
#define PH_LEN  1
#define PH_OID  2
#define PH_N    3
#define PH_ROWS 12
static const unsigned int k_ph[PH_ROWS * PH_N] = {
    HASH$K_SHA256, 32, 0x01,
    HASH$K_SHA384, 48, 0x02,
    HASH$K_SHA512, 64, 0x03,
    HASH$K_SHA224, 28, 0x04,
    HASH$K_SHA512_224, 28, 0x05,
    HASH$K_SHA512_256, 32, 0x06,
    SHA3$K_224, 28, 0x07,
    SHA3$K_256, 32, 0x08,
    SHA3$K_384, 48, 0x09,
    SHA3$K_512, 64, 0x0a,
    SHA3$K_SHAKE128, 32, 0x0b,
    SHA3$K_SHAKE256, 64, 0x0c
};
CR$TABLE(k_ph_d, DSC$K_DTYPE_LU, 4, k_ph);

/* the DER encoding of 2.16.840.1.101.3.4.2 with its tag and length; the
 * last arc follows */
static const unsigned char k_oid[10] = { 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02 };
CR$TABLE(k_oid_d, DSC$K_DTYPE_BU, 1, k_oid);

/*
* Function: ph_col
*
* Description: Column col of the row of ph in the table of pre-hash functions;
*              an id that is not one of the twelve is a program error. Every
*              row is looked at.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       ph         unsigned int  -               IN
*       col        unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the pre-hash functions of FIPS 204 and FIPS 205
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int ph_col(unsigned int ph, unsigned int col)
{
    size_t r, row = PH_ROWS;
    for (r = 0; r < PH_ROWS; r++) {
        if (cr_l(&k_ph_d, PH_N * r + PH_ID) == ph) row = r;
    }
    PROGRAM_ERROR_IF(row == PH_ROWS, "not a pre-hash function FIPS 204 and FIPS 205 allow");
    return cr_l(&k_ph_d, PH_N * row + col);
}

/*
* Function: ph_len
*
* Description: The length of PH(M) for the pre-hash function ph.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       ph         unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the pre-hash functions of FIPS 204 and FIPS 205
*
* Copyright: (C) Bruli, 2026
*
*/
size_t ph_len(unsigned int ph)
{
    return ph_col(ph, PH_LEN);
}

/*
* Function: ph_oid
*
* Description: The 11 bytes of the DER-encoded OID of ph into the byte array
*              dst at off.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ph         unsigned int        -               IN
*       dst        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the pre-hash functions of FIPS 204 and FIPS 205
*
* Copyright: (C) Bruli, 2026
*
*/
void ph_oid(unsigned int ph, const struct dsc$descriptor_a *dst, size_t off)
{
    cr_copy(dst, off, &k_oid_d, 0, 10);
    cr_bs(dst, off + 10, ph_col(ph, PH_OID));
}

/*
* Function: ph_digest
*
* Description: PH(msg) into the ph_len bytes of the byte array dst at off, with
*              a digest context of its own (hash.c or sha3.c). SS$_NORMAL, or
*              the zone's failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ph         unsigned int        -               IN
*       msg        dsc64$descriptor *  const           IN
*       dst        dsc$descriptor_a *  const           IN
*       off        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the pre-hash functions of FIPS 204 and FIPS 205
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int ph_digest(unsigned int ph, const struct dsc64$descriptor *msg, const struct dsc$descriptor_a *dst,
                       size_t off)
{
    DSC64_IN(msg);
    size_t n = ph_len(ph);
    struct dsc$descriptor d32;
    struct dsc64$descriptor d64;
    unsigned int st;
    if (ph >= SHA3$K_224) {
        cr_view64(&d64, dst, off, n);
        st = sha3_digest(ph, msg, &d64);
    } else {
        cr_view(&d32, dst, off, n);
        st = hash_digest(ph, msg, &d32);
    }
    return st;
}
