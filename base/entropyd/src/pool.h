/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * pool.h - the entropy pool of the daemon: the noise sources, their health
 * tests and conditioning (noise.h, health.h), and the Hash_DRBG that serves
 * the requests (drbg.h).
 *
 * Credited entropy comes only from the CPU timing jitter source, at the
 * rate given (hq quarter bits per sample) - the rate an SP 800-90B
 * assessment on the target supports (the README says how; tools/ea.c is
 * our estimator) - and from RDSEED where the processor has it and it is
 * not switched off. Each reseed takes one conditioned block of 512 bits of
 * full entropy from the jitter source and 256 bits of RDSEED behind it. Zero
 * Trust: the 512 bits alone are twice the DRBG's security strength (256), so
 * the pool stands if RDSEED is broken or lies; RDSEED only adds.
 *
 * Everything else - the operating system's generator, the NTP offset, the
 * network and disk counters, the times of the requests - goes into the
 * additional input of the DRBG: mixed in, never counted.
 *
 * Prediction resistance: the DRBG is reseeded with fresh entropy before
 * every request (every 1, the default), or every n requests.
 *
 * At start, pool_new checks the credited rate against the machine it runs
 * on: 100,000 raw samples, their Most Common Value estimate (SP 800-90B,
 * 6.3.1) must reach the rate - a quick check, not the assessment, but it
 * refuses a rate this machine plainly does not deliver (ENT$_LOWENT). Being
 * an upper confidence bound from a sample, it cannot confirm more than
 * about 7.6 bits per sample even for perfect random bytes: a rate above 30
 * quarter bits never passes (the daemon's --credit stops at 30).
 *
 * Fail closed: when the jitter source fails its health tests the pool
 * serves nothing (CR$_NOISEFAIL) until pool_retry has seen it pass the
 * start-up test again and has reseeded from it.
 */
#ifndef ENTD_POOL_H
#define ENTD_POOL_H

#include "entd.h"

/* which counter pool_stat gives */
#define POOL_REQUESTS 0u
#define POOL_RESEEDS  1u
#define POOL_FAILURES 2u
#define POOL_SAMPLES  3u

/* What the start check saw: pool_new leaves it in seen, an array of
 * POOL_SEEN longwords of the caller - also, and above all, when it refuses
 * the rate: "less than claimed" does not tell the administrator what this
 * machine does deliver, and the pool that measured it is gone by then. */
#define POOL_SEEN_MOST    0u   /* how often the most common of the 256 values came */
#define POOL_SEEN_SAMPLES 1u   /* in this many samples (0: the check was not reached) */
#define POOL_SEEN_HQ      2u   /* the highest rate, in quarter bits, the check passes on that count (0: none) */
#define POOL_SEEN         3u

/* A new pool crediting hq quarter bits per jitter sample (1 .. 32), using
 * RDSEED when rdseed is 1 and the processor has it, reseeding every every
 * requests (1 .. 65536), perso the DRBG's personalization string (any
 * length; the host and the process), into ctx (empty); what the start
 * check saw into seen (above). SS$_NORMAL; ENT$_LOWENT when the start
 * check measures less than hq; CR$_NOISEFAIL; or the zone's failure - with
 * ctx left empty in every failure. */
unsigned int pool_new(struct dsc$descriptor_a *ctx, unsigned int hq, unsigned int rdseed, unsigned int every,
                      const struct dsc64$descriptor *perso, const struct dsc$descriptor_a *seen);

/* out's length of random bytes (1 .. 65536) with the additional input
 * addin: SS$_NORMAL, or CR$_NOISEFAIL with out zeroed (fail closed). */
unsigned int pool_get(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out,
                      const struct dsc64$descriptor *addin);

/* one fresh conditioned block of 64 bytes, not through the DRBG (for the
 * kernel's pool): SS$_NORMAL, or CR$_NOISEFAIL with out zeroed */
unsigned int pool_block(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out);

/* after a failure: the start-up test again; on success the DRBG reseeded
 * and the pool serving again. SS$_NORMAL or CR$_NOISEFAIL. */
unsigned int pool_retry(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *addin);

/* 1 if the pool serves */
int pool_healthy(const struct dsc$descriptor_a *ctx);

/* 1 if RDSEED is in use */
int pool_rdseed(const struct dsc$descriptor_a *ctx);

/* a counter (POOL_...) */
uint64_t pool_stat(const struct dsc$descriptor_a *ctx, unsigned int which);

/* wipes the pool - the DRBG's state with it - and gives it back */
void pool_free(struct dsc$descriptor_a *ctx);

#endif
