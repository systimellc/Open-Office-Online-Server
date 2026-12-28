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
 * cr_ctx.c - the crypto zone, the contexts in it, the choice between the
 * processor's instructions and the portable code, and the self-test that
 * proves the choice. cr.h has the model; cr_int.h the layout of a context.
 *
 * Every context is made by cr_ctx_new and ended by cr_ctx_free; no other
 * code of the cryptography calls LIB$GET_VM or LIB$FREE_VM. One place for
 * both is one place where the rules hold: the block is zeroed and its
 * descriptors and head are written before anybody sees it, it is wiped
 * before the zone gets it back, and the zone's verdict on the free is
 * never dropped. This file builds the descriptors of a context, so it is,
 * with the primitives of cr_int.h, the one place that writes data pointers
 * into descriptors.
 *
 * The block of a context:
 *
 *   slot 0 .. nf-1     the array descriptors, CR$K_SLOT bytes each;
 *                      slot 0 describes the head
 *   head               two quadwords: bid | nf << 16 | size << 32, and the
 *                      block's address xor CR$K_HEAD_KEY
 *   array 1 .. nf-1    each at a 16-byte boundary, in the order of the layout
 *
 * The owner's descriptor (the caller's, or a slot of a context that owns
 * this one) is a one-dimensional array descriptor of the slots: CLASS_A,
 * DSC$K_DTYPE_DSC, element length CR$K_SLOT, arsize nf * CR$K_SLOT.
 */
#include "cr_int.h"
#include "aes.h"
#include "gcm.h"
#include "cbc.h"
#include "libvmdef.h"

#if defined(__x86_64__) || defined(_M_X64)
#if defined(__clang__) || defined(__GNUC__)
#include <cpuid.h>
#else
#error "the x64 build needs clang (ClangCL in Visual Studio) or gcc for <cpuid.h>"
#endif
#endif

/* "CRYPTOZN": the key of the head's check value - not a secret, a pattern
 * no zeroed or copied block carries at its own address */
#define CR$K_HEAD_KEY 0x43525950544F5A4Eu

/* The largest block a context can be: LIB$GET_VM takes its length as a
 * signed longword, and the head keeps the size in 32 bits. A multiple of
 * 16, so that rounding an offset up to the next array's boundary cannot
 * pass it. */
#define CR$K_CTX_MAX 0x7FFFFFF0u

/* The most elements a dimension of an array can have - the limit a layout
 * has always had. It is what makes the product of two dimensions and an
 * element length (1, 4 or 8 bytes, or a descriptor's 24) a number that
 * array_bytes can hold in 64 bits: 2^16 * 2^16 * 24 is below 2^37. */
#define CR$K_DIM_MAX 65536u

static unsigned int g_zone;     /* the crypto zone; 0 until cr_init has made it */
static unsigned int g_hw;       /* 1: AES and GHASH on processor instructions   */

/*
* Function: align16
*
* Description: n rounded up to a multiple of 16.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t align16(size_t n)
{
    return (n + 15u) & ~(size_t) 15u;
}

/*
* Function: elen_of
*
* Description: The element length of an array of a context of data type dt: 1,
*              4, 8, or the size of a context descriptor for DSC. Any other
*              type in a layout is a program error.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       dt         unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int elen_of(unsigned int dt)
{
    unsigned int e = 0;
    if (dt == DSC$K_DTYPE_BU) {
        e = 1;
    } else if (dt == DSC$K_DTYPE_LU) {
        e = 4;
    } else if (dt == DSC$K_DTYPE_QU) {
        e = 8;
    } else if (dt == DSC$K_DTYPE_DSC) {
        e = (unsigned int) sizeof(struct dsc$descriptor_a);
    }
    PROGRAM_ERROR_IF(e == 0, "context layout with an array of an unknown type");
    return e;
}

/*
* Function: slot_of
*
* Description: The descriptor in slot f of the context whose owner descriptor
*              is ctx (already checked by the caller to describe nf slots, f
*              below nf).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor_a *slot_of(const struct dsc$descriptor_a *ctx, size_t f)
{
    PROGRAM_ERROR_IF(f >= ctx->dsc$l_arsize / CR$K_SLOT, "slot outside its context");
    return (struct dsc$descriptor_a *) (void *) (ctx->dsc$a_pointer + f * CR$K_SLOT);
}

/*
* Function: array_bytes
*
* Description: The bytes an array of a layout takes: n1 elements of data type
*              dt, or n1 rows of n2 (n2 == 0: one dimension). Computed in 64
*              bits, where the product of two dimensions of at most
*              CR$K_DIM_MAX and an element length cannot wrap, whatever the
*              width of size_t: on a machine of 32 bits a matrix of 65536 by
*              65536 quadwords is 2^35 bytes, which as a size_t is 0 - a
*              context of no memory behind descriptors that claim 32 GB. A
*              dimension of 0 or beyond CR$K_DIM_MAX is no layout of this
*              library: a program error.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       dt         unsigned int  -               IN
*       n1         unsigned int  -               IN
*       n2         unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-24  Bruli       Claude       New: the size of an array in 64 bits, for cr_ctx_new and make_array
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t array_bytes(unsigned int dt, unsigned int n1, unsigned int n2)
{
    PROGRAM_ERROR_IF(n1 == 0 || n1 > CR$K_DIM_MAX || n2 > CR$K_DIM_MAX,
                     "context layout with an array of no elements or of more than 65536 in a dimension");
    return (uint64_t) elen_of(dt) * n1 * (n2 ? n2 : 1u);
}

/*
* Function: make_array
*
* Description: Writes into slot f of the context ctx the descriptor of the
*              array at byte off of its block (already zeroed): one-dimensional
*              (n2 == 0, Block 1 alone) or a quadword matrix of n1 rows of n2
*              (Blocks 1 to 3, row order, lower bounds 0, multipliers n1 and
*              n2).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       f          size_t              -               IN
*       off        size_t              -               IN
*       dt         unsigned int        -               IN
*       n1         unsigned int        -               IN
*       n2         unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*   2026-12-24  Bruli       Claude       The size from array_bytes, held against the block limit before it is stored
*
* Copyright: (C) Bruli, 2026
*
*/
static void make_array(const struct dsc$descriptor_a *ctx, size_t f, size_t off, unsigned int dt, unsigned int n1,
                       unsigned int n2)
{
    struct dsc$descriptor_a *s = slot_of(ctx, f);
    cr_dsc_a2 *d = (cr_dsc_a2 *) (void *) s;
    char *data = ctx->dsc$a_pointer + off;
    unsigned int e = elen_of(dt);
    uint64_t bytes = array_bytes(dt, n1, n2);
    /* cr_ctx_new has held the whole block against this limit before it
     * asked for the memory. The check stands here as well because the
     * descriptor's size is a longword, and what is stored into it below
     * must be the number that was computed, not its low 32 bits. */
    PROGRAM_ERROR_IF(bytes > CR$K_CTX_MAX, "array of a context larger than a zone block");
    s->dsc$w_length = (unsigned short) e;
    s->dsc$b_dtype = (unsigned char) dt;
    s->dsc$b_class = DSC$K_CLASS_A;
    s->dsc$a_pointer = data;
    s->dsc$b_scale = 0;
    s->dsc$b_digits = 0;
    if (n2 == 0) {
        *(unsigned char *) &s->dsc$b_aflags = 0;
        s->dsc$b_dimct = 1;
        s->dsc$l_arsize = (unsigned int) bytes;
    } else {
        *(unsigned char *) &s->dsc$b_aflags = DSC$M_FL_COEFF | DSC$M_FL_BOUNDS;
        s->dsc$b_dimct = 2;
        s->dsc$l_arsize = (unsigned int) bytes;
        d->dsc$a_a0 = data;
        d->dsc$l_m[0] = (int) n1;
        d->dsc$l_m[1] = (int) n2;
        d->dsc$bounds[0].dsc$l_l = 0;
        d->dsc$bounds[0].dsc$l_u = (int) n1 - 1;
        d->dsc$bounds[1].dsc$l_l = 0;
        d->dsc$bounds[1].dsc$l_u = (int) n2 - 1;
    }
}

/*
* Function: cr_ctx_empty
*
* Description: 1 if ctx is an empty context descriptor (CR$CONTEXT, or one that
*              cr_ctx_free emptied): class, type, pointer and size all 0.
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
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
int cr_ctx_empty(const struct dsc$descriptor_a *ctx)
{
    PROGRAM_ERROR_IF(ctx == NULL, "no context descriptor at all");
    return ctx->dsc$b_class == 0 && ctx->dsc$b_dtype == 0 && ctx->dsc$a_pointer == NULL && ctx->dsc$l_arsize == 0;
}

/*
* Function: cr_ctx_new
*
* Description: A new context of block id bid with the arrays of layout
*              (cr_int.h) in the crypto zone, described into ctx, which must be
*              empty: a descriptor that still holds a context would lose it,
*              and an uninitialised one would be taken for one. The block is
*              zeroed, its slots and head written, then ctx is filled.
*              SS$_NORMAL, or LIB$GET_VM's status (LIB$_INSVIRMEM: no memory,
*              which is not a fault of the code) with ctx still empty. A layout
*              that is not one, and a use before cr_init, are program errors.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       bid        unsigned int        -               IN
*       layout     dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*   2026-12-17  Bruli       Claude       Longword matrices, for the polynomials of the lattice schemes
*   2026-12-24  Bruli       Claude       Array sizes in 64 bits, each held against what is left of the block limit
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int cr_ctx_new(struct dsc$descriptor_a *ctx, unsigned int bid, const struct dsc$descriptor_a *layout)
{
    size_t nl = cr_count1(layout, DSC$K_DTYPE_LU, 4);
    size_t nf, f, off, size, head_off;
    uint64_t bytes;
    unsigned int dt, n1, n2, st;
    int len;
    void *p = NULL;
    char *b;
    const struct dsc$descriptor_a *s;
    PROGRAM_ERROR_IF(g_zone == 0, "cryptography used before cr_init");
    PROGRAM_ERROR_IF(!cr_ctx_empty(ctx), "a context made into a descriptor that is not empty");
    PROGRAM_ERROR_IF(nl == 0 || nl % 3 != 0 || nl / 3 > 60, "context layout of no arrays or a broken table");
    PROGRAM_ERROR_IF(bid == 0 || bid > 0xFFFFu, "context block id outside 1 .. 65535");
    nf = nl / 3 + 1;
    head_off = align16(nf * CR$K_SLOT);
    off = head_off + 16;
    for (f = 1; f < nf; f++) {
        dt = cr_l(layout, 3 * (f - 1));
        n1 = cr_l(layout, 3 * (f - 1) + 1);
        n2 = cr_l(layout, 3 * (f - 1) + 2);
        PROGRAM_ERROR_IF(n2 != 0 && dt != DSC$K_DTYPE_QU && dt != DSC$K_DTYPE_LU,
                         "context layout with a matrix of another type than quadwords or longwords");
        /* The block's size is a sum, and a sum can wrap where size_t has 32
         * bits. So nothing is added before it is known to fit: off is at
         * most CR$K_CTX_MAX here - it began far below, and the limit is a
         * multiple of 16, which rounding up cannot pass -, and the array is
         * held against what is left of the limit (coding standard 13). */
        off = align16(off);
        bytes = array_bytes(dt, n1, n2);
        PROGRAM_ERROR_IF(bytes > CR$K_CTX_MAX - off, "context layout whose arrays do not fit a zone block");
        off += (size_t) bytes;
    }
    size = align16(off);
    /* true by the loop; said again where the size becomes a signed
     * longword, the form LIB$GET_VM takes it in */
    PROGRAM_ERROR_IF(size > CR$K_CTX_MAX, "context larger than a zone block");
    len = (int) size;
    st = lib$get_vm(&len, &p, &g_zone);
    if ($VMS_STATUS_SUCCESS(st)) {
        PROGRAM_ERROR_IF(p == NULL, "LIB$GET_VM succeeded without memory");
        b = (char *) p;
        mem_fill(b, 0, size);
        /* the owner's descriptor first: slot_of works from it */
        ctx->dsc$w_length = (unsigned short) CR$K_SLOT;
        ctx->dsc$b_dtype = DSC$K_DTYPE_DSC;
        ctx->dsc$b_class = DSC$K_CLASS_A;
        ctx->dsc$a_pointer = b;
        ctx->dsc$b_scale = 0;
        ctx->dsc$b_digits = 0;
        *(unsigned char *) &ctx->dsc$b_aflags = 0;
        ctx->dsc$b_dimct = 1;
        ctx->dsc$l_arsize = (unsigned int) (nf * CR$K_SLOT);
        make_array(ctx, 0, head_off, DSC$K_DTYPE_QU, 2, 0);
        off = head_off + 16;
        for (f = 1; f < nf; f++) {
            dt = cr_l(layout, 3 * (f - 1));
            n1 = cr_l(layout, 3 * (f - 1) + 1);
            n2 = cr_l(layout, 3 * (f - 1) + 2);
            off = align16(off);
            make_array(ctx, f, off, dt, n1, n2);
            off += (size_t) array_bytes(dt, n1, n2);        /* fits: the first pass added the same */
        }
        s = slot_of(ctx, 0);
        cr_qs(s, 0, (uint64_t) bid | ((uint64_t) nf << 16) | ((uint64_t) size << 32));
        cr_qs(s, 1, (uint64_t) (uintptr_t) b ^ CR$K_HEAD_KEY);
    }
    return st;
}

/*
* Function: cr_ctx_check
*
* Description: Checks that ctx describes a live context of block id bid: an
*              owner descriptor of the right form, a head in slot 0 whose check
*              value is the block's own address (a zeroed, freed, overwritten
*              or copied block fails here), the right block id and slot count.
*              Any failure is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       bid        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
void cr_ctx_check(const struct dsc$descriptor_a *ctx, unsigned int bid)
{
    const struct dsc$descriptor_a *head;
    uint64_t h0, h1;
    PROGRAM_ERROR_IF(ctx == NULL || ctx->dsc$b_class != DSC$K_CLASS_A || ctx->dsc$b_dtype != DSC$K_DTYPE_DSC ||
                     ctx->dsc$w_length != CR$K_SLOT || ctx->dsc$b_dimct != 1 ||
                     *(const unsigned char *) &ctx->dsc$b_aflags != 0 || ctx->dsc$a_pointer == NULL ||
                     ctx->dsc$l_arsize < 2 * CR$K_SLOT || ctx->dsc$l_arsize % CR$K_SLOT != 0 ||
                     ((uintptr_t) ctx->dsc$a_pointer & 15u) != 0,
                     "no context descriptor (empty, freed, or never made)");
    head = slot_of(ctx, 0);
    PROGRAM_ERROR_IF(head->dsc$b_class != DSC$K_CLASS_A || head->dsc$b_dtype != DSC$K_DTYPE_QU ||
                     head->dsc$l_arsize != 16,
                     "no context at this address (freed, overwritten, or never made)");
    h0 = cr_q(head, 0);
    h1 = cr_q(head, 1);
    PROGRAM_ERROR_IF(h1 != ((uint64_t) (uintptr_t) ctx->dsc$a_pointer ^ CR$K_HEAD_KEY),
                     "no context at this address (freed, overwritten, copied, or never made)");
    PROGRAM_ERROR_IF((h0 & 0xFFFFu) != bid, "context of another type");
    PROGRAM_ERROR_IF(((h0 >> 16) & 0xFFFFu) != ctx->dsc$l_arsize / CR$K_SLOT, "context descriptor does not match its block");
}

/*
* Function: cr_fld
*
* Description: The descriptor of array f (1 ..) of the context ctx of block id
*              bid, after cr_ctx_check.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  const           IN
*       bid        unsigned int        -               IN
*       f          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor_a *cr_fld(const struct dsc$descriptor_a *ctx, unsigned int bid, unsigned int f)
{
    cr_ctx_check(ctx, bid);
    PROGRAM_ERROR_IF(f == 0, "slot 0 is the head, no array of the module");
    return slot_of(ctx, f);
}

/*
* Function: cr_sub
*
* Description: Element i of field, an array of context descriptors (DSC): the
*              descriptor of a context the context of field owns, kept in the
*              owner's block. Empty until the owner makes it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       field      dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
struct dsc$descriptor_a *cr_sub(const struct dsc$descriptor_a *field, size_t i)
{
    size_t n = cr_count1(field, DSC$K_DTYPE_DSC, (unsigned int) sizeof(struct dsc$descriptor_a));
    PROGRAM_ERROR_IF(i >= n, "index outside its array");
    return (struct dsc$descriptor_a *) (void *) (field->dsc$a_pointer + i * sizeof(struct dsc$descriptor_a));
}

/*
* Function: cr_ctx_free
*
* Description: Ends the context ctx of block id bid (checked first): the block,
*              of the size its head carries, wiped through volatile stores and
*              given back to the crypto zone, which fills it with zeros again;
*              then ctx emptied. A refusal of LIB$FREE_VM is a program error
*              and ends the process: the block was freed before, overrun, or is
*              no block of the zone. Contexts this one owns are freed by its
*              module before.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               IN/OUT
*       bid        unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
void cr_ctx_free(struct dsc$descriptor_a *ctx, unsigned int bid)
{
    uint64_t h0;
    int len;
    void *p;
    unsigned int st;
    struct dsc$descriptor_a whole;
    cr_ctx_check(ctx, bid);
    h0 = cr_q(slot_of(ctx, 0), 0);
    len = (int) (h0 >> 32);
    p = ctx->dsc$a_pointer;
    /* the whole block, slots, head and arrays, as one byte array, wiped
     * through its descriptor like any array */
    whole.dsc$w_length = 1;
    whole.dsc$b_dtype = DSC$K_DTYPE_BU;
    whole.dsc$b_class = DSC$K_CLASS_A;
    whole.dsc$a_pointer = ctx->dsc$a_pointer;
    whole.dsc$b_scale = 0;
    whole.dsc$b_digits = 0;
    *(unsigned char *) &whole.dsc$b_aflags = 0;
    whole.dsc$b_dimct = 1;
    whole.dsc$l_arsize = (unsigned int) len;
    cr_wipe(&whole);
    st = lib$free_vm(&len, &p, &g_zone);
    PROGRAM_ERROR_IF(!$VMS_STATUS_SUCCESS(st), "LIB$FREE_VM refused a crypto context: freed twice, overrun, or not from the crypto zone");
    /* the owner's descriptor empty again, as CR$CONTEXT made it */
    ctx->dsc$w_length = 0;
    ctx->dsc$b_dtype = 0;
    ctx->dsc$b_class = 0;
    ctx->dsc$a_pointer = NULL;
    ctx->dsc$b_scale = 0;
    ctx->dsc$b_digits = 0;
    *(unsigned char *) &ctx->dsc$b_aflags = 0;
    ctx->dsc$b_dimct = 0;
    ctx->dsc$l_arsize = 0;
}

/* ---- the self-test ------------------------------------------------------ */

/* FIPS 197, C.1 and C.3 (both ways); the GCM specification's test cases 4
 * (AES-128, 60 bytes, AAD) and 16 (AES-256, the same message); SP 800-38A
 * F.2.1 and F.2.2, CBC-AES128 both ways (four blocks: the processor path
 * decrypts them in one pass) */
static const unsigned char k_st_pt[16] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                           0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
static const unsigned char k_st_k256[32] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
                                             16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 };
static const unsigned char k_st_c128[16] = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                             0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };
static const unsigned char k_st_c256[16] = { 0x8e, 0xa2, 0xb7, 0xca, 0x51, 0x67, 0x45, 0xbf,
                                             0xea, 0xfc, 0x49, 0x90, 0x4b, 0x49, 0x60, 0x89 };
static const unsigned char k_st_gk[32] = { 0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c, 0x6d, 0x6a, 0x8f, 0x94,
                                           0x67, 0x30, 0x83, 0x08, 0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c,
                                           0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08 };
static const unsigned char k_st_iv[12] = { 0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad, 0xde, 0xca, 0xf8, 0x88 };
static const unsigned char k_st_aad[20] = { 0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef, 0xfe, 0xed,
                                            0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef, 0xab, 0xad, 0xda, 0xd2 };
static const unsigned char k_st_gp[60] = {
    0xd9, 0x31, 0x32, 0x25, 0xf8, 0x84, 0x06, 0xe5, 0xa5, 0x59, 0x09, 0xc5, 0xaf, 0xf5, 0x26, 0x9a,
    0x86, 0xa7, 0xa9, 0x53, 0x15, 0x34, 0xf7, 0xda, 0x2e, 0x4c, 0x30, 0x3d, 0x8a, 0x31, 0x8a, 0x72,
    0x1c, 0x3c, 0x0c, 0x95, 0x95, 0x68, 0x09, 0x53, 0x2f, 0xcf, 0x0e, 0x24, 0x49, 0xa6, 0xb5, 0x25,
    0xb1, 0x6a, 0xed, 0xf5, 0xaa, 0x0d, 0xe6, 0x57, 0xba, 0x63, 0x7b, 0x39 };
static const unsigned char k_st_gc128[76] = {
    0x42, 0x83, 0x1e, 0xc2, 0x21, 0x77, 0x74, 0x24, 0x4b, 0x72, 0x21, 0xb7, 0x84, 0xd0, 0xd4, 0x9c,
    0xe3, 0xaa, 0x21, 0x2f, 0x2c, 0x02, 0xa4, 0xe0, 0x35, 0xc1, 0x7e, 0x23, 0x29, 0xac, 0xa1, 0x2e,
    0x21, 0xd5, 0x14, 0xb2, 0x54, 0x66, 0x93, 0x1c, 0x7d, 0x8f, 0x6a, 0x5a, 0xac, 0x84, 0xaa, 0x05,
    0x1b, 0xa3, 0x0b, 0x39, 0x6a, 0x0a, 0xac, 0x97, 0x3d, 0x58, 0xe0, 0x91,                     /* C */
    0x5b, 0xc9, 0x4f, 0xbc, 0x32, 0x21, 0xa5, 0xdb, 0x94, 0xfa, 0xe9, 0x5a, 0xe7, 0x12, 0x1a, 0x47 }; /* T */
static const unsigned char k_st_gc256[76] = {
    0x52, 0x2d, 0xc1, 0xf0, 0x99, 0x56, 0x7d, 0x07, 0xf4, 0x7f, 0x37, 0xa3, 0x2a, 0x84, 0x42, 0x7d,
    0x64, 0x3a, 0x8c, 0xdc, 0xbf, 0xe5, 0xc0, 0xc9, 0x75, 0x98, 0xa2, 0xbd, 0x25, 0x55, 0xd1, 0xaa,
    0x8c, 0xb0, 0x8e, 0x48, 0x59, 0x0d, 0xbb, 0x3d, 0xa7, 0xb0, 0x8b, 0x10, 0x56, 0x82, 0x88, 0x38,
    0xc5, 0xf6, 0x1e, 0x63, 0x93, 0xba, 0x7a, 0x0a, 0xbc, 0xc9, 0xf6, 0x62,                     /* C */
    0x76, 0xfc, 0x6e, 0xce, 0x0f, 0x4e, 0x17, 0x68, 0xcd, 0xdf, 0x88, 0x53, 0xbb, 0x2d, 0x55, 0x1b }; /* T */

static const unsigned char k_st_ck[16] = { 0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
                                           0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c };
static const unsigned char k_st_civ[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const unsigned char k_st_cp[64] = {
    0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
    0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
    0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
    0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10 };
static const unsigned char k_st_cc[64] = {
    0x76, 0x49, 0xab, 0xac, 0x81, 0x19, 0xb2, 0x46, 0xce, 0xe9, 0x8e, 0x9b, 0x12, 0xe9, 0x19, 0x7d,
    0x50, 0x86, 0xcb, 0x9b, 0x50, 0x72, 0x19, 0xee, 0x95, 0xdb, 0x11, 0x3a, 0x91, 0x76, 0x78, 0xb2,
    0x73, 0xbe, 0xd6, 0xb8, 0xe3, 0xc1, 0x74, 0x3b, 0x71, 0x16, 0xe6, 0x9e, 0x22, 0x22, 0x95, 0x16,
    0x3f, 0xf1, 0xca, 0xa1, 0x68, 0x1f, 0xac, 0x09, 0x12, 0x0e, 0xca, 0x30, 0x75, 0x86, 0xe1, 0xa7 };

/* the same tables as strings, for the routines under test */
static const struct dsc$descriptor k_d_pt = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_pt };
static const struct dsc$descriptor k_d_k128 = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_k256 };
static const struct dsc$descriptor k_d_k256 = { 32, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_k256 };
static const struct dsc$descriptor k_d_gk128 = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_gk };
static const struct dsc$descriptor k_d_gk256 = { 32, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_gk };
static const struct dsc$descriptor k_d_iv = { 12, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_iv };
static const struct dsc64$descriptor k_d_aad = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 20, (char *) k_st_aad };
static const struct dsc64$descriptor k_d_gp = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 60, (char *) k_st_gp };
static const struct dsc64$descriptor k_d_c128 = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 16, (char *) k_st_c128 };
static const struct dsc64$descriptor k_d_c256 = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 16, (char *) k_st_c256 };
static const struct dsc64$descriptor k_d_gc128 = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 76, (char *) k_st_gc128 };
static const struct dsc64$descriptor k_d_gc256 = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 76, (char *) k_st_gc256 };
static const struct dsc64$descriptor k_d_pt64 = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 16, (char *) k_st_pt };
static const struct dsc$descriptor k_d_c128s = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_c128 };
static const struct dsc$descriptor k_d_c256s = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_c256 };
static const struct dsc$descriptor k_d_ck = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_ck };
static const struct dsc$descriptor k_d_civ = { 16, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) k_st_civ };
static const struct dsc64$descriptor k_d_cp = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 64, (char *) k_st_cp };
static const struct dsc64$descriptor k_d_cc = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, 64, (char *) k_st_cc };

/* the self-test's own context: one byte array for every output */
static const unsigned int k_st_layout[] = { DSC$K_DTYPE_BU, 96, 0 };
CR$TABLE(k_st_lay, DSC$K_DTYPE_LU, 4, k_st_layout);

/*
* Function: self_aes
*
* Description: One AES block of the self-test: key, FIPS 197's plaintext, the
*              expected ciphertext; the result in the self-test's array is
*              compared, and a wrong one is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*       want       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key or want
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: the self-test of the chosen path
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int self_aes(const struct dsc$descriptor_a *out, const struct dsc$descriptor *key,
                             const struct dsc64$descriptor *want)
{
    DSC_IN(key);
    DSC64_IN(want);
    CR$CONTEXT(a);
    struct dsc$descriptor v;
    unsigned int st = aes_new(&a, key);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view(&v, out, 0, 16);
        aes_encrypt(&a, &k_d_pt, &v);
        aes_free(&a);
        PROGRAM_ERROR_IF(!cr_eq_ct(out, 0, want), "self-test: AES gives a wrong block on this path");
    }
    return st;
}

/*
* Function: self_gcm
*
* Description: One message of the self-test: sealed under key, compared with
*              the expected ciphertext and tag, then opened again; a wrong
*              result is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*       want       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key or want
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: the self-test of the chosen path
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int self_gcm(const struct dsc$descriptor_a *out, const struct dsc$descriptor *key,
                             const struct dsc64$descriptor *want)
{
    DSC_IN(key);
    DSC64_IN(want);
    CR$CONTEXT(g);
    struct dsc64$descriptor c, p;
    struct dsc$descriptor t;
    unsigned int st = gcm_new(&g, key);
    unsigned int ok = 0;
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view64(&c, out, 0, 60);
        cr_view(&t, out, 60, 16);
        gcm_seal(&g, &k_d_iv, &k_d_aad, &k_d_gp, &c, &t);
        PROGRAM_ERROR_IF(!cr_eq_ct(out, 0, want), "self-test: AES-GCM seals wrongly on this path");
        cr_view64(&p, out, 0, 60);
        ok = gcm_open(&g, &k_d_iv, &k_d_aad, &c, &t, &p) == SS$_NORMAL;   /* in place: p and c are the same bytes */
        gcm_free(&g);
        PROGRAM_ERROR_IF(!ok || !cr_eq_ct(out, 0, &k_d_gp), "self-test: AES-GCM opens wrongly on this path");
    }
    return st;
}

/*
* Function: self_aes_dec
*
* Description: One AES block of the self-test decrypted: key, the ciphertext
*              FIPS 197 gives for it, and back to FIPS 197's plaintext; a wrong
*              result is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor_a *  const           IN
*       key        dsc$descriptor *    const           IN
*       ct         dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key or ct
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC in the self-test
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int self_aes_dec(const struct dsc$descriptor_a *out, const struct dsc$descriptor *key,
                                 const struct dsc$descriptor *ct)
{
    DSC_IN(key);
    DSC_IN(ct);
    CR$CONTEXT(a);
    struct dsc$descriptor v;
    unsigned int st = aes_new(&a, key);
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view(&v, out, 0, 16);
        aes_decrypt(&a, ct, &v);
        aes_free(&a);
        PROGRAM_ERROR_IF(!cr_eq_ct(out, 0, &k_d_pt64), "self-test: AES decrypts wrongly on this path");
    }
    return st;
}

/*
* Function: self_cbc
*
* Description: SP 800-38A F.2.1 and F.2.2: four blocks encrypted with CBC,
*              compared, and decrypted again in place; a wrong result is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: AES decryption and CBC in the self-test
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int self_cbc(const struct dsc$descriptor_a *out)
{
    CR$CONTEXT(a);
    struct dsc64$descriptor v;
    unsigned int st = aes_new(&a, &k_d_ck);
    unsigned int ok = 0;
    if ($VMS_STATUS_SUCCESS(st)) {
        cr_view64(&v, out, 0, 64);
        aes_cbc_encrypt(&a, &k_d_civ, &k_d_cp, &v);
        PROGRAM_ERROR_IF(!cr_eq_ct(out, 0, &k_d_cc), "self-test: CBC encrypts wrongly on this path");
        ok = aes_cbc_decrypt(&a, &k_d_civ, &v, &v) == SS$_NORMAL;
        aes_free(&a);
        PROGRAM_ERROR_IF(!ok || !cr_eq_ct(out, 0, &k_d_cp), "self-test: CBC decrypts wrongly on this path");
    }
    return st;
}

/*
* Function: self_test
*
* Description: The vectors above on the path cr_init chose; any wrong answer
*              ends the process (self_aes, self_gcm, self_aes_dec, self_cbc).
*              The status of the zone is returned if it has no memory for the
*              contexts.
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
*   2026-12-16  Bruli       Claude       New: the self-test of the chosen path
*   2026-12-17  Bruli       Claude       AES decryption and CBC added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int self_test(void)
{
    CR$CONTEXT(w);
    unsigned int st = cr_ctx_new(&w, BLK$K_CRTEST, &k_st_lay);
    const struct dsc$descriptor_a *out;
    if ($VMS_STATUS_SUCCESS(st)) {
        out = cr_fld(&w, BLK$K_CRTEST, 1);
        st = self_aes(out, &k_d_k128, &k_d_c128);
        if ($VMS_STATUS_SUCCESS(st)) st = self_aes(out, &k_d_k256, &k_d_c256);
        if ($VMS_STATUS_SUCCESS(st)) st = self_gcm(out, &k_d_gk128, &k_d_gc128);
        if ($VMS_STATUS_SUCCESS(st)) st = self_gcm(out, &k_d_gk256, &k_d_gc256);
        if ($VMS_STATUS_SUCCESS(st)) st = self_aes_dec(out, &k_d_k128, &k_d_c128s);
        if ($VMS_STATUS_SUCCESS(st)) st = self_aes_dec(out, &k_d_k256, &k_d_c256s);
        if ($VMS_STATUS_SUCCESS(st)) st = self_cbc(out);
        cr_ctx_free(&w, BLK$K_CRTEST);
    }
    return st;
}

/*
* Function: cr_cpu_aes
*
* Description: 1 if the processor has the instructions aes_x64.c uses: AES-NI,
*              PCLMULQDQ and SSSE3 (CPUID leaf 1, ECX bits 25, 1 and 9). They
*              work on the XMM registers, which every x64 system saves, so no
*              question to the system is needed. 0 on any other processor.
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
*   2026-12-16  Bruli       Claude       New: the processor's AES instructions
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int cr_cpu_aes(void)
{
    unsigned int has = 0;
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
        has = ((ecx >> 25) & 1u) & ((ecx >> 1) & 1u) & ((ecx >> 9) & 1u);
    }
#endif
    return has;
}

/*
* Function: cr_init
*
* Description: Creates the crypto zone (first fit; memory zeroed when handed
*              out and when given back; named "CRYPTO", so its areas show as
*              [anon:VMS:CRYPTO] in /proc/<pid>/maps and in a dump), chooses
*              the processor's instructions where cr_cpu_aes finds them and
*              flags does not ask for the portable code, and runs the self-test
*              on that path. Called once, before the program starts threads; a
*              second call is a program error. SS$_NORMAL, or the zone's
*              status.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       flags      unsigned int  -               IN
*
* Side effects: Changes g_hw and g_zone.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-16  Bruli       Claude       New: every context of the cryptography in a zone of its own
*   2026-12-16  Bruli       Claude       The processor's AES instructions; the self-test
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int cr_init(unsigned int flags)
{
    static const $DESCRIPTOR(k_name, "CRYPTO");
    const int alg = LIB$K_VM_FIRST_FIT;
    const unsigned int zflags = LIB$M_VM_GET_FILL0 | LIB$M_VM_FREE_FILL0;
    unsigned int zone = 0;
    unsigned int st;
    PROGRAM_ERROR_IF(g_zone != 0, "cr_init called a second time");
    PROGRAM_ERROR_IF((flags & ~CR$M_PORTABLE) != 0, "cr_init with an unknown flag");
    st = lib$create_vm_zone(&zone, &alg, NULL, &zflags, NULL, NULL, NULL, NULL, NULL, NULL, &k_name, NULL, NULL);
    if ($VMS_STATUS_SUCCESS(st)) {
        PROGRAM_ERROR_IF(zone == 0, "LIB$CREATE_VM_ZONE succeeded without a zone id");
        g_zone = zone;
        g_hw = (flags & CR$M_PORTABLE) ? 0u : cr_cpu_aes();
        st = self_test();
    }
    return st;
}

/*
* Function: cr_hardware
*
* Description: 1 if AES and GHASH run on the processor's instructions, 0 if on
*              the portable code (cr_init has chosen).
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
*   2026-12-16  Bruli       Claude       New: the processor's AES instructions
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int cr_hardware(void)
{
    return g_hw;
}
