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
#include "dscacc.h"   /* every byte through its descriptor (rule 21) */
#include "plat.h"

/*
* Function: be32
*
* Description: big-endian, byte by byte: the proof's layout is the same on
*              every machine and no buffer is read or written through a wider
*              pointer
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int be32(buf *b, uint32_t v)
{
    BLK_IN(b, buf);
    unsigned char t_[4];
    struct dsc64$descriptor four;      /* the four bytes, written through it */
    dsc64_view(&four, t_, sizeof t_);
    wr_be32(&four, 0, v);
    return buf_append64(b, &four);
}

/*
* Function: proof_data
*
* Description: The signed bytes:
*                4-byte big-endian length of the access token, the token (UTF-8),
*                4-byte big-endian length of the URL, the URL in upper case,
*                4-byte big-endian 8, the timestamp as 8-byte big-endian .NET ticks.
*              url is the complete request URL, access_token parameter
*              included.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        buf *             -               IN/OUT
*       token      dsc$descriptor *  const           IN
*       url        dsc$descriptor *  const           IN
*       ticks      uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token or url
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int proof_data(buf *out, const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks)
{
    BLK_IN(out, buf);
    DSC_IN(token);
    DSC_IN(url);
    $DESCRIPTOR_D(up);
    unsigned char t_[8];
    struct dsc64$descriptor eight;     /* the ticks' eight bytes, through it */
    size_t i;
    int ok;
    /* The host computes the same bytes from the URL it received, upper-
     * cased with .NET ToUpperInvariant. Our URLs are pure ASCII (every
     * other byte is percent-encoded), where that is plain A-Z folding -
     * which STR$UPCASE does for ASCII. It also folds the DEC Multinational
     * set (0xE0-0xFD), which would corrupt UTF-8: a URL with such bytes is
     * refused instead of signed wrongly. */
    for (i = 0; i < url->dsc$w_length; i++)
        if (ch_at(url, i) >= 0x80) return 0;
    if (!$VMS_STATUS_SUCCESS(str$upcase(&up, url))) return 0;
    dsc64_view(&eight, t_, sizeof t_);
    wr_be64(&eight, 0, ticks);
    ok = be32(out, (uint32_t) token->dsc$w_length) && buf_append(out, token) &&
         be32(out, (uint32_t) up.dsc$w_length) && buf_append(out, &up) &&
         be32(out, 8) && buf_append64(out, &eight);
    str$free1_dx(&up);
    return ok;
}

/*
* Function: proof_sign
*
* Description: The values of the X-WOPI-Proof and X-WOPI-ProofOld headers for a
*              call with the access token token to url at ticks (the time in
*              .NET ticks): the proof data signed with the current and with the
*              old proof key, base64, into proof and proof_old. 1, or 0 if a
*              signature could not be made.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       token      dsc$descriptor *  const           IN
*       url        dsc$descriptor *  const           IN
*       ticks      uint64_t          -               IN
*       zone       unsigned int      -               IN
*       proof      dsc$descriptor *  -               IN/OUT
*       proof_old  dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if token, url,
*               proof or proof_old are not a valid descriptor.
*               Can give the memory of proof and proof_old back (they are empty
*               then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int proof_sign(const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks,
               unsigned int zone, struct dsc$descriptor *proof, struct dsc$descriptor *proof_old)
{
    DSC_IN(token);
    DSC_IN(url);
    DSC_IN(proof);
    DSC_IN(proof_old);
    buf data;
    /* the signature's bytes: a class D string the platform fills - no
     * array of a guessed size (512 bytes held keys of up to 4096 bits) */
    $DESCRIPTOR_D(sig);
    int ok = 0;
    buf_init(&data, zone, 0);
    if (!proof_data(&data, token, url, ticks)) goto done;
    if (!plat_proof_sign(0, &data.d, &sig)) goto done;
    /* STR$FREE1_DX empties the class D string the base64 is appended to */
    str$free1_dx(proof);
    if (!$VMS_STATUS_SUCCESS(b64_append(proof, &sig, 0))) goto done;
    if (!plat_proof_sign(1, &data.d, &sig)) goto done;
    str$free1_dx(proof_old);
    if (!$VMS_STATUS_SUCCESS(b64_append(proof_old, &sig, 0))) goto done;
    ok = 1;
done:
    str$free1_dx(&sig);
    buf_free(&data);
    return ok;
}

/*
* Function: proof_csp_blob
*
* Description: PUBLICKEYBLOB of the old CryptoAPI, which is what
*              "value"/"oldvalue" in discovery hold (hosts such as SharePoint
*              2013 import it with RSACryptoServiceProvider.ImportCspBlob):
*                BLOBHEADER  bType 0x06 (PUBLICKEYBLOB), bVersion 2, reserved 0,
*                            aiKeyAlg 0x0000A400 (CALG_RSA_KEYX), little-endian
*                RSAPUBKEY   magic "RSA1", bitlen, pubexp (32-bit little-endian)
*                modulus     little-endian, bitlen/8 bytes
*              Hence every such value starts with "BgIAAACkAABSU0Ex".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       modulus    dsc$descriptor *  const           IN
*       exponent   dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out, modulus
*               or exponent are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int proof_csp_blob(struct dsc$descriptor *out, const struct dsc$descriptor *modulus,
                   const struct dsc$descriptor *exponent)
{
    DSC_IN(out);
    DSC_IN(modulus);
    DSC_IN(exponent);
    /* the two numbers' bytes are read through their descriptors (ch_at:
     * unsigned, because they are shifted into numbers); skip and len say
     * where each begins and how long it is without its leading zeros */
    size_t modskip = 0, modlen = modulus->dsc$w_length, expskip = 0, explen = exponent->dsc$w_length;
    unsigned char blob_[20 + 512];
    struct dsc64$descriptor blob;      /* the blob's bytes, written through it */
    struct dsc$descriptor whole;       /* what of it is filled, for base64 */
    uint32_t e = 0, bits;
    size_t i;
    /* leading zero bytes of the big-endian numbers are not part of them */
    while (modlen > 0 && ch_at(modulus, modskip) == 0) { modskip++; modlen--; }
    while (explen > 0 && ch_at(exponent, expskip) == 0) { expskip++; explen--; }
    if (modlen == 0 || modlen > 512 || explen == 0 || explen > 4) return 0;
    for (i = 0; i < explen; i++) e = (e << 8) | ch_at(exponent, expskip + i);
    bits = (uint32_t) modlen * 8u;
    dsc64_view(&blob, blob_, sizeof blob_);
    /* BLOBHEADER: PUBLICKEYBLOB (6), version 2, reserved 0, CALG_RSA_KEYX
     * (0x0000A400, little-endian); RSAPUBKEY: magic "RSA1", bit length
     * and public exponent, both little-endian */
    wr_le32(&blob, 0, 0x00000206u);
    wr_le32(&blob, 4, 0x0000A400u);
    wr_le32(&blob, 8, 0x31415352u);
    wr_le32(&blob, 12, bits);
    wr_le32(&blob, 16, e);
    /* the modulus, little-endian: its bytes in the other order */
    for (i = 0; i < modlen; i++) wr_u8(&blob, 20 + i, ch_at(modulus, modskip + modlen - 1 - i));
    str$free1_dx(out);
    dsc_view(&whole, blob_, 20 + modlen);
    return $VMS_STATUS_SUCCESS(b64_append(out, &whole, 0));
}

/*
* Function: proof_key_attrs
*
* Description: The three attributes discovery carries for one proof key: the
*              key as a CSP blob (what .NET hosts import) and its modulus and
*              exponent on their own (what the others use), all base64. The
*              public key comes from the platform; the private one never leaves
*              it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       old        int               -               IN
*       value      dsc$descriptor *  -               IN/OUT
*       modulus    dsc$descriptor *  -               IN/OUT
*       exponent   dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value,
*               modulus or exponent are not a valid descriptor.
*               Can give the memory of exponent and modulus back (they are
*               empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int proof_key_attrs(int old, struct dsc$descriptor *value, struct dsc$descriptor *modulus,
                    struct dsc$descriptor *exponent)
{
    DSC_IN(value);
    DSC_IN(modulus);
    DSC_IN(exponent);
    $DESCRIPTOR_D(m);
    $DESCRIPTOR_D(e);
    int ok;
    str$free1_dx(modulus);
    str$free1_dx(exponent);
    ok = plat_proof_public(old, &m, &e) &&
         proof_csp_blob(value, &m, &e) &&
         $VMS_STATUS_SUCCESS(b64_append(modulus, &m, 0)) &&
         $VMS_STATUS_SUCCESS(b64_append(exponent, &e, 0));
    str$free1_dx(&m);
    str$free1_dx(&e);
    return ok;
}
