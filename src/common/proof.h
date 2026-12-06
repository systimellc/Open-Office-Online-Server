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
 * proof.h - WOPI proof keys ([MS-WOPI], "proof keys")
 *
 * Every request the server sends to a WOPI host is signed, so the host can
 * tell that it comes from the server listed in discovery and not from
 * someone who merely holds an access token. Two keys are published: the
 * current one and the previous one, so that keys can be rotated without
 * breaking requests signed a moment before.
 */
#ifndef WOPI_PROOF_H
#define WOPI_PROOF_H

#include "dsc.h"
#include "buf.h"

/*
 * The signed bytes:
 *   4-byte big-endian length of the access token, the token (UTF-8),
 *   4-byte big-endian length of the URL, the URL in upper case,
 *   4-byte big-endian 8, the timestamp as 8-byte big-endian .NET ticks.
 * url is the complete request URL, access_token parameter included.
 */
int proof_data(buf *out, const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks);

/* X-WOPI-Proof and X-WOPI-ProofOld values (base64 signatures) */
int proof_sign(const struct dsc$descriptor *token, const struct dsc$descriptor *url, uint64_t ticks, unsigned int zone,
               struct dsc$descriptor *proof, struct dsc$descriptor *proof_old);

/* discovery attributes for one key: value (a CSP PUBLICKEYBLOB, the form
 * older hosts read), modulus and exponent (base64 of the big-endian
 * numbers, the form newer hosts read) */
int proof_key_attrs(int old, struct dsc$descriptor *value, struct dsc$descriptor *modulus,
                    struct dsc$descriptor *exponent);

/* the CSP PUBLICKEYBLOB for a modulus/exponent pair (big-endian bytes, as
 * plat_proof_public gives them), base64 encoded                           */
int proof_csp_blob(struct dsc$descriptor *out, const struct dsc$descriptor *mod, const struct dsc$descriptor *exp);

#endif
