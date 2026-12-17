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
 * rc4.h - RC4 (the ARCFOUR of the drafts), for the two places the protocols
 * of an Exchange client still need it: NTLM's key exchange and its sealing
 * of messages (MS-NLMP, 3.4.3: the session key is RC4-encrypted under
 * the key exchange key, and with confidentiality every message is
 * RC4-encrypted under the sealing key, one stream per direction for the
 * whole session), and the Kerberos encryption type rc4-hmac (RFC 4757,
 * krb.h) that older domain controllers still hand out.
 *
 * RC4 is broken: its key stream is biased (RFC 7465 forbids it in TLS; RFC
 * 8429 deprecates rc4-hmac in Kerberos). It is here only for interoperation
 * - a peer that offers something better gets that - and nothing new uses
 * it.
 *
 * Timing. The usual RC4 indexes its table of 256 bytes with values that
 * depend on the key: the time of those accesses tells a process on the
 * same machine, through the caches, which entries were read - the key
 * schedule's and the stream's secret indices (aes.h says the same of
 * tables in AES). Here every access at a secret index reads, and where it
 * writes rewrites, the whole table, choosing the entry with masks; only
 * the accesses at the public counter i go straight to their entry. That
 * costs two passes over the table for every byte of the stream - some
 * megabytes a second, which NTLM's sealing of mail traffic can afford.
 *
 * A context is one stream: rc4_crypt continues where the call before ended,
 * as NTLM's sealing needs it. rc4_rekey starts a new stream in the same
 * context, without asking the zone for memory (krb.c keys one per message).
 *
 * Program errors: a key shorter than 1 byte or longer than 256, output not
 * of the input's length, input and output overlapping without being the
 * same string (cr_dinplace), a context rc4_new did not fill.
 */
#ifndef BASE_RC4_H
#define BASE_RC4_H

#include "cr.h"

#define RC4_MAXKEY 256        /* bytes of the longest key */

/* A new stream under key (1 .. 256 bytes), described into ctx, which must
 * be empty (CR$CONTEXT): SS$_NORMAL, or the zone's failure with ctx left
 * empty. */
unsigned int rc4_new(struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key);

/* A new stream under key in a context rc4_new made: what the old one had
 * is gone. */
void rc4_rekey(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor *key);

/* in xored with the next bytes of the stream, into out (the same length,
 * the same string or apart). */
void rc4_crypt(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *in,
               const struct dsc64$descriptor *out);

/* wipes the table and the counters, gives the context back, empties ctx */
void rc4_free(struct dsc$descriptor_a *ctx);

#endif
