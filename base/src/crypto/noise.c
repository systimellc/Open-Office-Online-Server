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
 * noise.c - the jitter source and RDSEED (noise.h).
 *
 * The walk: the table holds 65536 longwords (256 KiB). A sample reads the
 * counter, then 16 times reads the longword at idx, branches on its lowest
 * bit - mixing it into acc by a rotation or by a multiplication - writes
 * acc back and takes the next idx from acc's bits; reads the counter again.
 * The difference goes into the table at a place acc chooses, so the walk of
 * the next sample depends on this sample's timing. Every access goes
 * through the access primitives (cr_int.h), checked like every other.
 *
 * The context (cr.h):
 *
 *   NF_VARS   quadwords (NV_...): hq, the walk's idx and acc, the credited
 *             entropy collected for the block in hand (quarter bits), the
 *             samples taken, the failures counted
 *   NF_SUB    context descriptors: the health tests, the SHA-512 digest
 *   NF_WALK   longwords: the table
 *   NF_RAW    bytes: one difference, 8 bytes big-endian, for the digest
 *   NF_OUT    bytes: the digest
 */
#include "noise.h"
#include "health.h"
#include "hash.h"
#include "cr_int.h"

#if defined(__x86_64__) || defined(_M_X64)
#if defined(__clang__) || defined(__GNUC__)
#include <cpuid.h>
#else
#error "the x64 build needs clang (ClangCL in Visual Studio) or gcc"
#endif
#endif

#define NF_VARS 1
#define NF_SUB  2
#define NF_WALK 3
#define NF_RAW  4
#define NF_OUT  5

#define NV_HQ   0
#define NV_IDX  1
#define NV_ACC  2
#define NV_CRED 3            /* quarter bits credited to the block in hand */
#define NV_SAMP 4            /* samples taken */
#define NV_FAIL 5            /* failures counted */

#define KS_HEALTH 0
#define KS_HASH   1

#define WALK  65536u         /* longwords of the table */
#define STEPS 16u            /* steps of one sample */
#define NEED  (4u * (8u * NOISE_BLOCK + 64u))   /* 576 bits in quarter bits */

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_QU, 6, 0,              /* NF_VARS */
    DSC$K_DTYPE_DSC, 2, 0,             /* NF_SUB  */
    DSC$K_DTYPE_LU, WALK, 0,           /* NF_WALK */
    DSC$K_DTYPE_BU, 8, 0,              /* NF_RAW  */
    DSC$K_DTYPE_BU, 64, 0              /* NF_OUT  */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/*
* Function: noise_ticks
*
* Description: The processor's cycle counter: RDTSC on x64 (on a virtual
*              machine the host's counter, offset and possibly scaled),
*              CNTVCT_EL0 on ARM64 (the generic timer, readable from user mode
*              on macOS, Windows and Linux). Another processor is not supported
*              (a compile-time error).
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t noise_ticks(void)
{
    uint64_t v;
#if defined(__x86_64__) || defined(_M_X64)
    v = (uint64_t) __builtin_ia32_rdtsc();
#elif defined(__aarch64__) || defined(_M_ARM64)
    __asm__ __volatile__("isb\n\tmrs %0, cntvct_el0" : "=r"(v));
#else
#error "noise_ticks: no cycle counter known for this processor"
#endif
    return v;
}

/*
* Function: noise_has_rdseed
*
* Description: 1 if the processor has RDSEED (CPUID leaf 7, EBX bit 18); 0 on
*              any other processor.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
int noise_has_rdseed(void)
{
    int has = 0;
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) has = (int) ((ebx >> 18) & 1u);
#endif
    return has;
}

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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(const struct dsc$descriptor_a *ctx, unsigned int f)
{
    return cr_fld(ctx, BLK$K_NOISE, f);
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *sub(const struct dsc$descriptor_a *ctx, size_t i)
{
    return cr_sub(cr_fld(ctx, BLK$K_NOISE, NF_SUB), i);
}

/*
* Function: nv
*
* Description: Variable v (NV_...) of the context.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t nv(const struct dsc$descriptor_a *ctx, unsigned int v)
{
    return cr_q(fld(ctx, NF_VARS), v);
}

/*
* Function: ns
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static void ns(const struct dsc$descriptor_a *ctx, unsigned int v, uint64_t x)
{
    cr_qs(fld(ctx, NF_VARS), v, x);
}

/*
* Function: sample
*
* Description: One raw sample: the counter, the 16 steps of the walk (noise.c's
*              head comment), the counter again; the difference is folded into
*              the table at (acc >> 9) mod 65536 and returned.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t sample(const struct dsc$descriptor_a *ctx)
{
    const struct dsc$descriptor_a *walk = fld(ctx, NF_WALK);
    uint32_t idx = (uint32_t) nv(ctx, NV_IDX), acc = (uint32_t) nv(ctx, NV_ACC), v, k;
    uint64_t t0 = noise_ticks(), d;
    for (k = 0; k < STEPS; k++) {
        v = cr_l(walk, idx);
        if (v & 1u) {
            acc = cr_rol32(acc, 5) ^ v;
        } else {
            acc = (acc + v) * 0x9E3779B1u;
        }
        cr_ls(walk, idx, acc ^ (uint32_t) t0);
        idx = (acc >> 7) % WALK;
    }
    d = noise_ticks() - t0;
    cr_ls(walk, (acc >> 9) % WALK, cr_l(walk, (acc >> 9) % WALK) ^ (uint32_t) d);
    ns(ctx, NV_IDX, idx);
    ns(ctx, NV_ACC, acc ^ (uint32_t) (d >> 32));
    ns(ctx, NV_SAMP, nv(ctx, NV_SAMP) + 1);
    return d;
}

/*
* Function: noise_free
*
* Description: Frees the source, which may be only partly made: its health
*              tests and digest where they exist, then the context - wiped,
*              given back, ctx emptied.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
void noise_free(struct dsc$descriptor_a *ctx)
{
    if (!cr_ctx_empty(sub(ctx, KS_HEALTH))) health_free(sub(ctx, KS_HEALTH));
    if (!cr_ctx_empty(sub(ctx, KS_HASH))) hash_free(sub(ctx, KS_HASH));
    cr_ctx_free(ctx, BLK$K_NOISE);
}

/*
* Function: noise_new
*
* Description: A new jitter source crediting hq quarter bits per sample: its
*              health tests, its SHA-512 digest, the walk started from the
*              counter. hq outside 1 .. 32 is a program error (health_new).
*              SS$_NORMAL, or the zone's failure - then ctx is left empty.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int noise_new(struct dsc$descriptor_a *ctx, unsigned int hq)
{
    unsigned int st = cr_ctx_new(ctx, BLK$K_NOISE, &k_layout_d);
    if ($VMS_STATUS_SUCCESS(st)) {
        ns(ctx, NV_HQ, hq);
        ns(ctx, NV_ACC, noise_ticks());
        st = health_new(sub(ctx, KS_HEALTH), hq);
        if ($VMS_STATUS_SUCCESS(st)) st = hash_new(sub(ctx, KS_HASH), HASH$K_SHA512);
        if (!$VMS_STATUS_SUCCESS(st)) noise_free(ctx);
    }
    return st;
}

/*
* Function: noise_raw
*
* Description: out's length of raw samples, the low 8 bits of each, for the
*              entropy assessment - untested and unconditioned.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
void noise_raw(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    uint64_t n = cr_dspan(out, 0, 0), i;
    for (i = 0; i < n; i++) cr_dbs(out, i, (unsigned int) (sample(ctx) & 0xFFu));
}

/*
* Function: noise_harvest
*
* Description: A conditioned block (noise.h): samples are taken and tested
*              until the start-up test has passed and the usable ones carry 576
*              credited bits; each usable sample's 8-byte difference goes into
*              SHA-512; the digest is the block. On a failure the digest is
*              ended into the context and wiped, out is zeroed, the failure
*              counted, and CR$_NOISEFAIL returned - every harvest after it
*              too, until noise_restart. A string of another length than 64
*              bytes is a program error. SS$_NORMAL or CR$_NOISEFAIL.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int noise_harvest(const struct dsc$descriptor_a *ctx, const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *raw = fld(ctx, NF_RAW), *o = fld(ctx, NF_OUT);
    unsigned int st = SS$_NORMAL;
    int ready;
    uint64_t d;
    struct dsc64$descriptor v;
    struct dsc$descriptor dv;
    PROGRAM_ERROR_IF(cr_dspan(out, 0, 0) != NOISE_BLOCK, "noise_harvest into a string of another length than 64");
    ns(ctx, NV_CRED, 0);
    cr_view64(&v, raw, 0, 8);
    cr_view(&dv, o, 0, 64);
    while (st == SS$_NORMAL && nv(ctx, NV_CRED) < NEED) {
        /* readiness is taken before the sample is tested: the 1024th
         * sample of the start-up test ends it but is not used (SP 800-90B
         * 4.3) - only the samples after it are */
        ready = health_ready(sub(ctx, KS_HEALTH));
        d = sample(ctx);
        st = health_sample(sub(ctx, KS_HEALTH), (unsigned int) (d & 0xFFu));
        if (st == SS$_NORMAL && ready) {
            cr_sbe64(raw, 0, d);
            hash_add(sub(ctx, KS_HASH), &v);
            ns(ctx, NV_CRED, nv(ctx, NV_CRED) + nv(ctx, NV_HQ));
        }
    }
    hash_end(sub(ctx, KS_HASH), &dv);
    if (st == SS$_NORMAL) {
        cr_out(out, 0, o, 0, NOISE_BLOCK);
    } else {
        cr_dfill(out, 0);
        ns(ctx, NV_FAIL, nv(ctx, NV_FAIL) + 1);
    }
    cr_wipe(o);
    cr_wipe(raw);
    return st;
}

/*
* Function: noise_restart
*
* Description: Starts the health tests again (health_restart): the next harvest
*              runs the start-up test first.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
void noise_restart(const struct dsc$descriptor_a *ctx)
{
    health_restart(sub(ctx, KS_HEALTH));
}

/*
* Function: noise_count
*
* Description: The samples taken (which 0) or the failures counted (which 1)
*              since noise_new; another which is a program error.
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
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t noise_count(const struct dsc$descriptor_a *ctx, unsigned int which)
{
    PROGRAM_ERROR_IF(which > 1, "noise_count of neither samples nor failures");
    return nv(ctx, which == 0 ? NV_SAMP : NV_FAIL);
}

#if defined(__x86_64__) || defined(_M_X64)
/*
* Function: rdseed_put
*
* Description: One RDSEED word into bytes off .. off + 7 of out, big-endian: 1
*              if the processor delivered one within 100 tries (Intel's
*              guidance for RDSEED, whose source can run dry), 0 if not. The
*              instruction is written as inline assembly, so that no address is
*              handed to an intrinsic; the carry flag says whether the word is
*              valid. Runs only where noise_has_rdseed said yes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
static int rdseed_put(const struct dsc64$descriptor *out, uint64_t off)
{
    DSC64_IN(out);
    unsigned long long x = 0;
    unsigned char ok = 0;
    int tries, k;
    for (tries = 0; tries < 100 && !ok; tries++) {
        __asm__ __volatile__("rdseed %0\n\tsetc %1" : "=r"(x), "=qm"(ok) : : "cc");
    }
    for (k = 0; k < 8; k++) cr_dbs(out, off + (uint64_t) k, (unsigned int) ((x >> (56 - 8 * k)) & 0xFFu));
    x = 0;
    return ok;
}
#endif

/*
* Function: noise_rdseed
*
* Description: out's length (8 to 256 bytes, a multiple of 8) of RDSEED words:
*              CR$_NOISEFAIL with out zeroed on a processor without RDSEED,
*              when a word does not come within 100 tries, or when a word
*              repeats the one before - the repetition test of a 64-bit source,
*              whose false alarm rate is 2^-64. Another length is a program
*              error. SS$_NORMAL or CR$_NOISEFAIL.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: jitter noise source and RDSEED
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int noise_rdseed(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    uint64_t n = cr_dspan(out, 0, 0), i;
    unsigned int st = noise_has_rdseed() ? SS$_NORMAL : CR$_NOISEFAIL;
    PROGRAM_ERROR_IF(n == 0 || n > 256 || n % 8 != 0, "noise_rdseed of other than 8 to 256 bytes in words");
#if defined(__x86_64__) || defined(_M_X64)
    for (i = 0; st == SS$_NORMAL && i < n / 8; i++) {
        if (!rdseed_put(out, 8 * i) || (i > 0 && cr_dbe64(out, 8 * i) == cr_dbe64(out, 8 * i - 8))) st = CR$_NOISEFAIL;
    }
#else
    i = 0;
#endif
    if (st != SS$_NORMAL) cr_dfill(out, 0);
    return st;
}
