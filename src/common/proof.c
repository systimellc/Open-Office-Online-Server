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
 * proof.c - WOPI proof data and key publication (see proof.h)
 */
#include "proof.h"
#include "text.h"
#include "plat.h"

static int be32(buf *b, uint32_t v)
{
    unsigned char t[4];
    t[0] = (unsigned char) (v >> 24);
    t[1] = (unsigned char) (v >> 16);
    t[2] = (unsigned char) (v >> 8);
    t[3] = (unsigned char) v;
    return buf_add(b, t, 4);
}

int proof_data(buf *out, const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks)
{
    $DESCRIPTOR_D(up);
    unsigned char t[8];
    size_t i;
    int ok;
    /* The host computes the same bytes from the URL it received, upper-
     * cased with .NET ToUpperInvariant. Our URLs are pure ASCII (every
     * other byte is percent-encoded), where that is plain A-Z folding -
     * which STR$UPCASE does for ASCII. It also folds the DEC Multinational
     * set (0xE0-0xFD), which would corrupt UTF-8: a URL with such bytes is
     * refused instead of signed wrongly. */
    for (i = 0; i < url->dsc$w_length; i++)
        if ((unsigned char) url->dsc$a_pointer[i] >= 0x80) return 0;
    if (!$VMS_STATUS_SUCCESS(str$upcase(&up, url))) return 0;
    for (i = 0; i < 8; i++) t[i] = (unsigned char) (ticks >> (56 - 8 * i));
    ok = be32(out, (uint32_t) token->dsc$w_length) && buf_append(out, token) &&
         be32(out, (uint32_t) up.dsc$w_length) && buf_append(out, &up) &&
         be32(out, 8) && buf_add(out, t, 8);
    str$free1_dx(&up);
    return ok;
}

int proof_sign(const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks,
               unsigned int zone, struct dsc$descriptor *proof, struct dsc$descriptor *proof_old)
{
    buf data;
    unsigned char sig[512];               /* up to 4096-bit keys */
    size_t len;
    int ok = 0;
    buf_init(&data, zone, 0);
    if (!proof_data(&data, token, url, ticks)) goto done;
    if (!plat_proof_sign(0, data.p, data.len, sig, sizeof sig, &len)) goto done;
    /* STR$FREE1_DX empties the class D string the base64 is appended to */
    str$free1_dx(proof);
    if (!$VMS_STATUS_SUCCESS(b64_append(proof, sig, len, 0))) goto done;
    if (!plat_proof_sign(1, data.p, data.len, sig, sizeof sig, &len)) goto done;
    str$free1_dx(proof_old);
    if (!$VMS_STATUS_SUCCESS(b64_append(proof_old, sig, len, 0))) goto done;
    ok = 1;
done:
    buf_free(&data);
    return ok;
}

/*
 * PUBLICKEYBLOB of the old CryptoAPI, which is what "value"/"oldvalue" in
 * discovery hold (hosts such as SharePoint 2013 import it with
 * RSACryptoServiceProvider.ImportCspBlob):
 *   BLOBHEADER  bType 0x06 (PUBLICKEYBLOB), bVersion 2, reserved 0,
 *               aiKeyAlg 0x0000A400 (CALG_RSA_KEYX), little-endian
 *   RSAPUBKEY   magic "RSA1", bitlen, pubexp (32-bit little-endian)
 *   modulus     little-endian, bitlen/8 bytes
 * Hence every such value starts with "BgIAAACkAABSU0Ex".
 */
int proof_csp_blob(struct dsc$descriptor *out, const unsigned char *mod, size_t modlen,
                   const unsigned char *exp, size_t explen)
{
    unsigned char blob[20 + 512];
    uint32_t e = 0, bits;
    size_t i;
    /* leading zero bytes of the big-endian modulus are not part of it */
    while (modlen > 0 && mod[0] == 0) { mod++; modlen--; }
    while (explen > 0 && exp[0] == 0) { exp++; explen--; }
    if (modlen == 0 || modlen > 512 || explen == 0 || explen > 4) return 0;
    for (i = 0; i < explen; i++) e = (e << 8) | exp[i];
    bits = (uint32_t) modlen * 8u;
    blob[0] = 0x06; blob[1] = 0x02; blob[2] = 0; blob[3] = 0;
    blob[4] = 0x00; blob[5] = 0xA4; blob[6] = 0; blob[7] = 0;
    blob[8] = 'R'; blob[9] = 'S'; blob[10] = 'A'; blob[11] = '1';
    for (i = 0; i < 4; i++) blob[12 + i] = (unsigned char) (bits >> (8 * i));
    for (i = 0; i < 4; i++) blob[16 + i] = (unsigned char) (e >> (8 * i));
    for (i = 0; i < modlen; i++) blob[20 + i] = mod[modlen - 1 - i];
    str$free1_dx(out);
    return $VMS_STATUS_SUCCESS(b64_append(out, blob, 20 + modlen, 0));
}

int proof_key_attrs(int old, unsigned int zone, struct dsc$descriptor *value, struct dsc$descriptor *modulus,
                    struct dsc$descriptor *exponent)
{
    buf m, e;
    int ok;
    buf_init(&m, zone, 4096);
    buf_init(&e, zone, 64);
    str$free1_dx(modulus);
    str$free1_dx(exponent);
    ok = plat_proof_public(old, &m, &e) &&
         proof_csp_blob(value, m.p, m.len, e.p, e.len) &&
         $VMS_STATUS_SUCCESS(b64_append(modulus, m.p, m.len, 0)) &&
         $VMS_STATUS_SUCCESS(b64_append(exponent, e.p, e.len, 0));
    buf_free(&m);
    buf_free(&e);
    return ok;
}
