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
 * pool.c - the entropy pool (pool.h).
 *
 * The context (cr.h, entd.h):
 *
 *   PF_VARS   quadwords (PV_...): hq, RDSEED on, healthy, the reseed
 *             interval in requests, the requests since the last reseed, the
 *             requests served, the reseeds, the failures
 *   PF_SUB    context descriptors: the jitter source, the Hash_DRBG
 *   PF_ENT    bytes: the entropy input of a reseed - the conditioned block
 *             and the RDSEED words behind it
 *   PF_CNT    longwords: the counts of the 256 sample values of the start
 *             check
 *   PF_RAW    bytes: raw samples of the start check
 */
#include "pool.h"
#include "noise.h"
#include "drbg.h"
#include "hash.h"
#include "cr_int.h"

#define PF_VARS 1
#define PF_SUB  2
#define PF_ENT  3
#define PF_CNT  4
#define PF_RAW  5

#define PV_HQ     0
#define PV_RDSEED 1
#define PV_OK     2           /* 1: healthy, serving */
#define PV_EVERY  3
#define PV_SINCE  4
#define PV_REQ    5
#define PV_RESEED 6
#define PV_FAIL   7

#define KS_NOISE 0
#define KS_DRBG  1

#define RDBYTES   32u          /* RDSEED bytes behind each conditioned block */
#define CHECKN    100000u      /* raw samples of the start check */
#define CHUNK     50000u
#define INTERVAL  1048576u     /* the DRBG's reseed interval in generate calls */

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 8, 0,                       /* PF_VARS */
    DSC$K_DTYPE_DSC, 2, 0,                      /* PF_SUB  */
    DSC$K_DTYPE_BU, NOISE_BLOCK + RDBYTES, 0,   /* PF_ENT  */
    DSC$K_DTYPE_LU, 256, 0,                     /* PF_CNT  */
    DSC$K_DTYPE_BU, CHUNK, 0                    /* PF_RAW  */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* 2^(-k/4) for k = 1 .. 32: the probability of the most common value that a
 * min-entropy of k quarter bits allows */
static const double k_pmax[32] = {
    0.84089641525371454, 0.70710678118654752, 0.59460355750136054, 0.5, 0.42044820762685727, 0.35355339059327376,
    0.29730177875068027, 0.25, 0.21022410381342863, 0.17677669529663688, 0.14865088937534013, 0.125,
    0.10511205190671432, 0.088388347648318441, 0.074325444687670066, 0.0625, 0.052556025953357159,
    0.044194173824159220, 0.037162722343835033, 0.03125, 0.026278012976678580, 0.022097086912079610,
    0.018581361171917516, 0.015625, 0.013139006488339290, 0.011048543456039805, 0.0092906805859587582,
    0.0078125, 0.0065695032441696448, 0.0055242717280199025, 0.0046453402929793791, 0.00390625
};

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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_ENT_POOL, f);
}

/*
* Function: sub
*
* Description: The sub-context i (KS_...).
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_ENT_POOL, PF_SUB), i);
}

/*
* Function: pv
*
* Description: Variable v (PV_...).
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t pv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, PF_VARS), v);
}

/*
* Function: ps
*
* Description: Sets variable v to x.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void ps(const struct dsc$descriptor_a *ctx, unsigned int v, uint64_t x)
{
    cr_qs(fld(ctx, PF_VARS), v, x);
}

/*
* Function: start_check
*
* Description: The start check (pool.h): 100,000 raw samples counted by value;
*              with p the share of the most common, its 99% upper bound p +
*              2.576 sqrt(p (1 - p) / (n - 1)) must not exceed 2^(-hq/4) -
*              tested squared, without a square root: 2.576^2 p (1 - p) / (n -
*              1) <= (2^(-hq/4) - p)^2 with p below the bound. What it saw goes
*              into seen (pool.h): the count of the most common value, the
*              samples, and the highest rate that same test passes on them -
*              the bound falls as the rate rises, so the rates that pass are
*              the ones up to it. SS$_NORMAL or ENT$_LOWENT.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       seen       dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       What it saw is left for the caller (the log said only "less")
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int start_check(const struct dsc$descriptor_a *ctx, const struct dsc$descriptor_a *seen)
{
    const struct dsc$descriptor_a *cnt = fld(ctx, PF_CNT), *raw = fld(ctx, PF_RAW);
    struct dsc64$descriptor v;
    uint32_t i, k, max = 0, holds = 0;
    double p, t, z;
    cr_wipe(cnt);
    cr_view64(&v, raw, 0, CHUNK);
    for (k = 0; k < CHECKN / CHUNK; k++) {
        noise_raw(sub(ctx, KS_NOISE), &v);
        for (i = 0; i < CHUNK; i++) cr_ls(cnt, cr_b(raw, i), cr_l(cnt, cr_b(raw, i)) + 1u);
    }
    for (i = 0; i < 256; i++) {
        if (cr_l(cnt, i) > max) max = cr_l(cnt, i);
    }
    p = (double) max / CHECKN;
    t = k_pmax[pv(ctx, PV_HQ) - 1];
    z = 2.576 * 2.576 * p * (1.0 - p) / (CHECKN - 1.0);
    for (i = 0; i < 32; i++) {
        if (p < k_pmax[i] && z <= (k_pmax[i] - p) * (k_pmax[i] - p)) holds = i + 1u;
    }
    cr_ls(seen, POOL_SEEN_MOST, max);
    cr_ls(seen, POOL_SEEN_SAMPLES, CHECKN);
    cr_ls(seen, POOL_SEEN_HQ, holds);
    cr_wipe(raw);
    return p < t && z <= (t - p) * (t - p) ? SS$_NORMAL : ENT$_LOWENT;
}

/*
* Function: entropy_input
*
* Description: The entropy input of a reseed into PF_ENT: one conditioned
*              block, and behind it RDSEED's 32 bytes when RDSEED is in use
*              (zeros when it fails this time - its failure does not stop the
*              pool, which does not count on it). The length used, 64 or 96, is
*              returned through the view e. SS$_NORMAL, or CR$_NOISEFAIL: the
*              jitter source failed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       e          dsc64$descriptor *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int entropy_input(const struct dsc$descriptor_a *ctx, struct dsc64$descriptor *e)
{
    const struct dsc$descriptor_a *ent = fld(ctx, PF_ENT);
    struct dsc64$descriptor b, r;
    unsigned int st;
    cr_view64(e, ent, 0, NOISE_BLOCK);
    cr_view64(&b, ent, 0, NOISE_BLOCK);
    cr_view64(&r, ent, NOISE_BLOCK, RDBYTES);
    st = noise_harvest(sub(ctx, KS_NOISE), &b);
    if (st == SS$_NORMAL && pv(ctx, PV_RDSEED)) {
        (void) noise_rdseed(&r);
        cr_view64(e, ent, 0, NOISE_BLOCK + RDBYTES);
    }
    return st;
}

/*
* Function: pool_free
*
* Description: Frees the pool, which may be only partly made: the DRBG and the
*              jitter source where they exist, then the context - wiped, given
*              back, ctx emptied.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void pool_free(struct dsc$descriptor_a *ctx)
{
    if (!cr_ctx_empty(sub(ctx, KS_DRBG))) drbg_free(sub(ctx, KS_DRBG));
    if (!cr_ctx_empty(sub(ctx, KS_NOISE))) noise_free(sub(ctx, KS_NOISE));
    cr_ctx_free(ctx, BLK$K_ENT_POOL);
}

/*
* Function: pool_new
*
* Description: A new pool (pool.h): the jitter source, the start check, then
*              the DRBG instantiated with Hash_DRBG over SHA-512 - entropy
*              input the first conditioned block (and RDSEED's bytes), nonce
*              the first 32 bytes of a second block, the personalization string
*              perso. hq outside 1 .. 32 and every outside 1 .. 65536 are
*              program errors. seen (pool.h) is zeroed first and filled by the
*              start check, whatever it finds. SS$_NORMAL, ENT$_LOWENT,
*              CR$_NOISEFAIL, or the zone's failure; ctx is left empty on any
*              failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       hq         unsigned int        -               IN
*       rdseed     unsigned int        -               IN
*       every      unsigned int        -               IN
*       perso      dsc64$descriptor *  const           IN
*       seen       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if perso is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       What the start check saw is handed out (seen)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pool_new(struct dsc$descriptor_a *ctx, unsigned int hq, unsigned int rdseed, unsigned int every,
                      const struct dsc64$descriptor *perso, const struct dsc$descriptor_a *seen)
{
    DSC64_IN(perso);
    struct dsc64$descriptor e, nonce;
    unsigned int st, i;
    PROGRAM_ERROR_IF(hq < 1 || hq > 32, "entropy pool credit outside 1 .. 32 quarter bits");
    PROGRAM_ERROR_IF(every < 1 || every > 65536, "entropy pool reseed interval outside 1 .. 65536");
    for (i = 0; i < POOL_SEEN; i++) cr_ls(seen, i, 0);
    st = cr_ctx_new(ctx, BLK$K_ENT_POOL, &k_layout_d);
    if (st == SS$_NORMAL) {
        ps(ctx, PV_HQ, hq);
        ps(ctx, PV_RDSEED, rdseed == 1 && noise_has_rdseed());
        ps(ctx, PV_EVERY, every);
        st = noise_new(sub(ctx, KS_NOISE), hq);
        if (st == SS$_NORMAL) st = start_check(ctx, seen);
        if (st == SS$_NORMAL) st = entropy_input(ctx, &e);
        if (st == SS$_NORMAL) {
            cr_view64(&nonce, fld(ctx, PF_RAW), 0, NOISE_BLOCK);
            st = noise_harvest(sub(ctx, KS_NOISE), &nonce);
            cr_view64(&nonce, fld(ctx, PF_RAW), 0, 32);
        }
        if (st == SS$_NORMAL) st = drbg_new(sub(ctx, KS_DRBG), HASH$K_SHA512, &e, &nonce, perso, INTERVAL);
        cr_wipe(fld(ctx, PF_ENT));
        cr_wipe(fld(ctx, PF_RAW));
        if (st == SS$_NORMAL) {
            ps(ctx, PV_OK, 1);
        } else {
            pool_free(ctx);
        }
    }
    return st;
}

/*
* Function: reseed
*
* Description: A reseed of the DRBG with a fresh entropy input and the
*              additional input addin. On a failure of the jitter source the
*              pool stops serving and the failure is counted. SS$_NORMAL or
*              CR$_NOISEFAIL.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       addin      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if addin is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int reseed(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *addin)
{
    DSC64_IN(addin);
    struct dsc64$descriptor e;
    unsigned int st = entropy_input(ctx, &e);
    if (st == SS$_NORMAL) {
        drbg_reseed(sub(ctx, KS_DRBG), &e, addin);
        ps(ctx, PV_SINCE, 0);
        ps(ctx, PV_RESEED, pv(ctx, PV_RESEED) + 1);
    } else {
        ps(ctx, PV_OK, 0);
        ps(ctx, PV_FAIL, pv(ctx, PV_FAIL) + 1);
    }
    cr_wipe(fld(ctx, PF_ENT));
    return st;
}

/*
* Function: pool_get
*
* Description: Random bytes (pool.h): nothing while the pool is unhealthy; a
*              reseed with addin when the interval is reached (every request by
*              default) - the additional input goes into the reseed then, else
*              into the generate call; the generate call reseeds once more if
*              the DRBG asks (CR$_RESEED). A request of 0 or more than 65536
*              bytes is a program error. SS$_NORMAL, or CR$_NOISEFAIL with out
*              zeroed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*       addin      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or addin
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pool_get(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out,
                      const struct dsc64$descriptor *addin)
{
    DSC64_IN(out);
    DSC64_IN(addin);
    struct dsc64$descriptor none;
    unsigned int st = pool_healthy(ctx) ? SS$_NORMAL : CR$_NOISEFAIL;
    cr_view64(&none, fld(ctx, PF_ENT), 0, 0);
    if (st == SS$_NORMAL && pv(ctx, PV_SINCE) + 1 >= pv(ctx, PV_EVERY)) {
        st = reseed(ctx, addin);
        if (st == SS$_NORMAL) st = drbg_generate(sub(ctx, KS_DRBG), out, &none);
    } else if (st == SS$_NORMAL) {
        st = drbg_generate(sub(ctx, KS_DRBG), out, addin);
        ps(ctx, PV_SINCE, pv(ctx, PV_SINCE) + 1);
    }
    if (st == CR$_RESEED) {
        st = reseed(ctx, addin);
        if (st == SS$_NORMAL) st = drbg_generate(sub(ctx, KS_DRBG), out, &none);
    }
    if (st == SS$_NORMAL) {
        ps(ctx, PV_REQ, pv(ctx, PV_REQ) + 1);
    } else {
        cr_dfill(out, 0);
    }
    return st;
}

/*
* Function: pool_block
*
* Description: A fresh conditioned block for the kernel's pool, straight from
*              the jitter source: nothing while the pool is unhealthy.
*              SS$_NORMAL, or CR$_NOISEFAIL with out zeroed (the failure stops
*              the pool too).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pool_block(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    unsigned int st = pool_healthy(ctx) ? noise_harvest(sub(ctx, KS_NOISE), out) : CR$_NOISEFAIL;
    if (st != SS$_NORMAL) {
        cr_dfill(out, 0);
        if (pool_healthy(ctx)) {
            ps(ctx, PV_OK, 0);
            ps(ctx, PV_FAIL, pv(ctx, PV_FAIL) + 1);
        }
    }
    return st;
}

/*
* Function: pool_retry
*
* Description: After a failure: the jitter source's start-up test again,
*              through a reseed with addin; when it passes the pool serves
*              again. SS$_NORMAL or CR$_NOISEFAIL.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       addin      dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if addin is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int pool_retry(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *addin)
{
    DSC64_IN(addin);
    unsigned int st;
    noise_restart(sub(ctx, KS_NOISE));
    st = reseed(ctx, addin);
    if (st == SS$_NORMAL) ps(ctx, PV_OK, 1);
    return st;
}

/*
* Function: pool_healthy
*
* Description: 1 if the pool serves.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
int pool_healthy(const struct dsc$descriptor_a *ctx)
{
    return pv(ctx, PV_OK) == 1;
}

/*
* Function: pool_rdseed
*
* Description: 1 if RDSEED is in use.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
int pool_rdseed(const struct dsc$descriptor_a *ctx)
{
    return pv(ctx, PV_RDSEED) == 1;
}

/*
* Function: pool_stat
*
* Description: The counter which (POOL_...): requests served, reseeds,
*              failures, or the jitter source's samples; another which is a
*              program error.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t pool_stat(const struct dsc$descriptor_a *ctx, unsigned int which)
{
    PROGRAM_ERROR_IF(which > POOL_SAMPLES, "pool_stat of no counter");
    return which == POOL_SAMPLES ? noise_count(sub(ctx, KS_NOISE), 0)
                                 : pv(ctx, which == POOL_REQUESTS ? PV_REQ : which == POOL_RESEEDS ? PV_RESEED : PV_FAIL);
}
