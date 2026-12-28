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
 * health.c - the health tests of SP 800-90B, 4.4 (health.h).
 *
 * The context (cr.h):
 *
 *   HF_VARS   quadwords (HV_...): hq, the two cutoffs, the RCT's last sample
 *             and run length, the APT's first sample, its count and the
 *             position in the window, the start-up samples still to come,
 *             and the failure flag
 */
#include "health.h"
#include "cr_int.h"

#define HF_VARS 1

#define HV_HQ    0
#define HV_RCTC  1           /* the RCT cutoff */
#define HV_APTC  2           /* the APT cutoff */
#define HV_LAST  3           /* the RCT's last sample */
#define HV_RUN   4           /* how often it came in a row */
#define HV_FIRST 5           /* the APT window's first sample */
#define HV_CNT   6           /* how often it came in the window */
#define HV_POS   7           /* samples of the window seen */
#define HV_START 8           /* start-up samples still to pass */
#define HV_FAIL  9           /* 1 after a failure */

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 10, 0              /* HF_VARS */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* The cutoff of the Adaptive Proportion Test, W = 512 and alpha = 2^-20, for
 * H = hq / 4 bits (hq 1 .. 32): 1 + the smallest k with P(X <= k) >= 1 -
 * 2^-20 for X binomial(512, 2^-H), computed with 60-digit decimals. SP
 * 800-90B's Table 2 lists five of them: 410 (H 0.5), 311 (1), 177 (2), 62
 * (4), 13 (8). */
static const unsigned int k_apt[32] = {
    468, 410, 357, 311, 270, 234, 204, 177, 154, 135, 118, 103, 90, 80, 70, 62,
    55, 49, 43, 39, 35, 31, 28, 25, 23, 21, 19, 18, 16, 15, 14, 13
};
CR$TABLE(k_apt_d, DSC$K_DTYPE_LU, 4, k_apt);

/*
* Function: fld
*
* Description: The array f of the context ctx.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_HEALTH, f);
}

/*
* Function: hv
*
* Description: Variable v (HV_...) of the context.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t hv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, HF_VARS), v);
}

/*
* Function: hs
*
* Description: Sets variable v of the context to x.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
static void hs(const struct dsc$descriptor_a *ctx, unsigned int v, uint64_t x)
{
    cr_qs(fld(ctx, HF_VARS), v, x);
}

/*
* Function: health_restart
*
* Description: Starts the tests afresh: no run, no window, the start-up test's
*              1024 samples to come, no failure.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
void health_restart(const struct dsc$descriptor_a *ctx)
{
    hs(ctx, HV_RUN, 0);
    hs(ctx, HV_POS, 0);
    hs(ctx, HV_CNT, 0);
    hs(ctx, HV_START, HEALTH_STARTUP);
    hs(ctx, HV_FAIL, 0);
}

/*
* Function: health_new
*
* Description: New tests for hq quarter bits per sample: RCT cutoff 1 + ceil(20
*              / H) = 1 + ceil(80 / hq), APT cutoff from k_apt. hq outside 1 ..
*              32 is a program error. SS$_NORMAL, or the zone's failure - then
*              ctx is left empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       hq         unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int health_new(struct dsc$descriptor_a *ctx, unsigned int hq)
{
    unsigned int st;
    PROGRAM_ERROR_IF(hq < 1 || hq > 32, "health tests for a min-entropy outside 0.25 .. 8 bits");
    st = cr_ctx_new(ctx, BLK$K_HEALTH, &k_layout_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        hs(ctx, HV_HQ, hq);
        hs(ctx, HV_RCTC, 1u + (80u + hq - 1u) / hq);
        hs(ctx, HV_APTC, cr_l(&k_apt_d, hq - 1u));
        health_restart(ctx);
    }
    return st;
}

/*
* Function: health_sample
*
* Description: One 8-bit sample through the tests: CR$_NOISEFAIL if the source
*              has failed before. Repetition Count Test (SP 800-90B, 4.4.1):
*              the run of equal samples; a run of the cutoff fails. Adaptive
*              Proportion Test (4.4.2): the first sample of a window of 512,
*              counted over the window - itself included - fails when the count
*              reaches the cutoff; the next sample after the window starts the
*              next one. During the start-up test the count of samples to pass
*              goes down. SS$_NORMAL or CR$_NOISEFAIL. A sample above 255 is a
*              program error: the cutoffs are those of 8-bit samples, and a
*              caller that hands over more has not cut its measurement down to
*              the bits it credits.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       sample     unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*   2026-12-24  Bruli       Claude       A sample of more than eight bits is a program error, not cut in silence
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int health_sample(const struct dsc$descriptor_a *ctx, unsigned int sample)
{
    unsigned int st = SS$_NORMAL;
    uint64_t s = sample;
    /* The tests are those of 8-bit samples (health.h: the cutoffs follow
     * from H bits in a sample of eight). A wider value used to be cut to
     * its low byte here, in silence - and a caller that passed a whole
     * timer difference would have had its samples tested as something they
     * were not, with nobody told. The one caller cuts the sample itself
     * (noise.c: d & 0xFF); anything else is a mistake in the calling code. */
    PROGRAM_ERROR_IF(sample > 0xFFu, "health test sample of more than eight bits");
    if (hv(ctx, HV_FAIL) == 0) {
        if (hv(ctx, HV_RUN) > 0 && s == hv(ctx, HV_LAST)) {
            hs(ctx, HV_RUN, hv(ctx, HV_RUN) + 1);
        } else {
            hs(ctx, HV_LAST, s);
            hs(ctx, HV_RUN, 1);
        }
        if (hv(ctx, HV_POS) == 0) {
            hs(ctx, HV_FIRST, s);
            hs(ctx, HV_CNT, 1);
        } else if (s == hv(ctx, HV_FIRST)) {
            hs(ctx, HV_CNT, hv(ctx, HV_CNT) + 1);
        }
        hs(ctx, HV_POS, (hv(ctx, HV_POS) + 1) % HEALTH_WINDOW);
        if (hv(ctx, HV_RUN) >= hv(ctx, HV_RCTC) || hv(ctx, HV_CNT) >= hv(ctx, HV_APTC)) hs(ctx, HV_FAIL, 1);
        if (hv(ctx, HV_START) > 0) hs(ctx, HV_START, hv(ctx, HV_START) - 1);
    }
    if (hv(ctx, HV_FAIL) != 0) st = CR$_NOISEFAIL;
    return st;
}

/*
* Function: health_ready
*
* Description: 1 once the start-up samples have all passed and no failure came.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
int health_ready(const struct dsc$descriptor_a *ctx)
{
    return hv(ctx, HV_START) == 0 && hv(ctx, HV_FAIL) == 0;
}

/*
* Function: health_cutoff
*
* Description: The cutoff which: 0 the Repetition Count Test's, 1 the Adaptive
*              Proportion Test's; another which is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       which      unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int health_cutoff(const struct dsc$descriptor_a *ctx, unsigned int which)
{
    PROGRAM_ERROR_IF(which > 1, "health_cutoff of neither test");
    return (unsigned int) hv(ctx, which == 0 ? HV_RCTC : HV_APTC);
}

/*
* Function: health_free
*
* Description: Wipes the tests, gives them back, empties ctx.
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
*   2026-12-17  Bruli       Claude       New: SP 800-90B health tests
*
* Copyright: (C) Bruli, 2026
*
*/
void health_free(struct dsc$descriptor_a *ctx)
{
    cr_ctx_free(ctx, BLK$K_HEALTH);
}
