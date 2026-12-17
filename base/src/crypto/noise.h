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
 * noise.h - the noise sources of the entropy daemon that run inside the
 * processor: CPU timing jitter, and RDSEED where the processor has it.
 *
 * Timing jitter, the idea of HAVEGE (Seznec and Sendrier, 2003) and of the
 * haveged daemon - this is a new implementation of the idea, not their code:
 * how long a short piece of code takes depends on what the processor's
 * caches, translation buffers, branch predictors and pipelines hold, and
 * that depends on everything else the machine does - interrupts, other
 * processes, other virtual machines on the same host, the hypervisor. One
 * sample: read the processor's cycle counter, walk 16 steps through a table
 * of 256 KiB (larger than the first-level cache) with an index that each
 * step computes from what it read, and branch on what it read; read the
 * counter again. The difference, folded back into the table so that the
 * next walk depends on it, is the raw sample; its low 8 bits are what the
 * health tests (health.h) see.
 *
 * Entropy is credited only as assessed: hq, the min-entropy of one 8-bit
 * sample in quarter bits, comes from an SP 800-90B assessment of raw samples
 * on the target (noise_raw writes them; the daemon's README says how to run
 * the assessment). noise_harvest conditions with SHA-512 (a vetted
 * conditioning function, SP 800-90B 3.1.5.1.1): it hashes the whole 8-byte
 * differences of usable samples until their credited entropy reaches 576
 * bits - the 512 of the output and 64 more, which makes the output full
 * entropy (3.1.5.2).
 *
 * RDSEED (x64): the processor's own entropy source, conditioned. Zero
 * Trust: it is a third party's design whose inside nobody here can check,
 * so the daemon credits it only in part and never alone; noise_rdseed
 * applies a repetition test to its 64-bit words.
 *
 * Errors. CR$_NOISEFAIL when a source fails its tests (the jitter source's
 * health tests; RDSEED that keeps failing or repeats a word, or a processor
 * without it) - data errors: the machine misbehaving. noise_harvest leaves
 * its output wiped then; noise_restart runs the start-up test again.
 * Program errors: hq outside 1 .. 32, output strings of other lengths than
 * asked.
 */
#ifndef BASE_NOISE_H
#define BASE_NOISE_H

#include "dsc.h"
#include "cr.h"

#define NOISE_BLOCK 64u          /* bytes of a conditioned block */

/* the processor's cycle counter (RDTSC on x64, CNTVCT_EL0 on ARM64) */
uint64_t noise_ticks(void);

/* 1 if the processor has RDSEED */
int noise_has_rdseed(void);

/* A jitter source crediting hq quarter bits per sample, into ctx (empty):
 * SS$_NORMAL, or the zone's failure with ctx left empty. The start-up test
 * runs with the first harvest. */
unsigned int noise_new(struct dsc$descriptor_a *ctx, unsigned int hq);

/* Raw samples for the entropy assessment: the low 8 bits of out's length
 * of samples, one per byte, untested and unconditioned. */
void noise_raw(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out);

/* One conditioned block of 64 bytes, full entropy, into out: SS$_NORMAL, or
 * CR$_NOISEFAIL with out zeroed. */
unsigned int noise_harvest(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out);

/* after a failure: the start-up test again with the next harvest */
void noise_restart(const struct dsc$descriptor_a *ctx);

/* the samples taken and the failures counted since noise_new: which 0 the
 * samples, 1 the failures */
uint64_t noise_count(const struct dsc$descriptor_a *ctx, unsigned int which);

/* wipes the source, gives it back, empties ctx */
void noise_free(struct dsc$descriptor_a *ctx);

/* RDSEED's 64-bit words into out (a multiple of 8 bytes, up to 256):
 * SS$_NORMAL, or CR$_NOISEFAIL with out zeroed. */
unsigned int noise_rdseed(const struct dsc64$descriptor *out);

#endif
