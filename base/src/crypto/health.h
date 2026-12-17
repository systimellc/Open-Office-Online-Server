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
 * health.h - the continuous health tests of a noise source (NIST SP 800-90B,
 * 4.4): the Repetition Count Test and the Adaptive Proportion Test, and the
 * start-up test of 4.3 made of them.
 *
 * What they catch: a noise source that breaks - a timer that stopped, a
 * counter the hypervisor freezes, a device stuck at one value - gives the
 * same sample over and over (Repetition Count Test) or one value far more
 * often than its assessed entropy allows (Adaptive Proportion Test, a
 * window of 512 samples). Either ends the source's output: what it gives
 * from then on is not used, nor what it gave since the last good window.
 *
 * The cutoffs follow from the min-entropy per sample H the source was
 * assessed with, given in quarter bits (hq 1 .. 32, H 0.25 .. 8 bits per
 * 8-bit sample), and a false alarm rate of 2^-20 (SP 800-90B's
 * recommendation): RCT C = 1 + ceil(20 / H); APT C = 1 + CRITBINOM(512,
 * 2^-H, 1 - 2^-20), from a table (health.c) computed exactly - e.g. 410 for
 * H = 0.5, 311 for 1, 177 for 2, 62 for 4, 13 for 8, the values of SP
 * 800-90B's own table.
 *
 * Start-up (4.3): the first 1024 samples after health_new or
 * health_restart go through both tests and are not used; health_ready says
 * when they have passed. A caller asks health_ready before it tests a
 * sample and uses the sample only if the answer was 1: the sample that
 * ends the start-up test is the 1024th of it, not the first usable one.
 *
 * Errors. A failure is a data error - the machine misbehaving, not the
 * code: health_sample answers CR$_NOISEFAIL from the failing sample on, until
 * health_restart. One false alarm in about a million windows is the price of
 * the rate; the caller restarts after a pause and counts the failures.
 * Program errors: hq outside 1 .. 32.
 */
#ifndef BASE_HEALTH_H
#define BASE_HEALTH_H

#include "dsc.h"
#include "cr.h"

#define HEALTH_STARTUP 1024u     /* samples of the start-up test */
#define HEALTH_WINDOW  512u      /* the window of the Adaptive Proportion Test */

/* New tests for a source of hq quarter bits per sample, into ctx (empty):
 * SS$_NORMAL, or the zone's failure with ctx left empty. */
unsigned int health_new(struct dsc$descriptor_a *ctx, unsigned int hq);

/* One 8-bit sample through both tests: SS$_NORMAL, or CR$_NOISEFAIL (and
 * from then on, until health_restart). */
unsigned int health_sample(const struct dsc$descriptor_a *ctx, unsigned int sample);

/* 1 once the start-up test has passed and the source has not failed */
int health_ready(const struct dsc$descriptor_a *ctx);

/* the cutoffs in use: 0 the Repetition Count Test's, 1 the Adaptive
 * Proportion Test's */
unsigned int health_cutoff(const struct dsc$descriptor_a *ctx, unsigned int which);

/* forgets the failure and the windows, starts the start-up test again */
void health_restart(const struct dsc$descriptor_a *ctx);

/* wipes the tests, gives them back, empties ctx */
void health_free(struct dsc$descriptor_a *ctx);

#endif
