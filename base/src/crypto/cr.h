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
 * cr.h - what every program that uses the cryptography calls first, and
 * the model all of it follows.
 *
 * DESCRIPTORS, AND NOTHING ELSE. Every routine of the cryptography takes
 * its arguments as descriptors passed by reference - the data it reads,
 * the strings it writes, the contexts it works in - or as plain numbers
 * passed by value (an algorithm id, an iteration count, a flag word),
 * which point nowhere. No routine takes a pointer, and no routine of the
 * cryptography reads the data pointer of a descriptor except the access
 * primitives of cr_int.h, which check every index against the descriptor
 * first. test/check_crypto_mem.py checks this on every build.
 *
 * NO STRUCTURES. A context - a digest, a MAC, an AES key, a GCM key, the
 * work of a key derivation - is not a C structure but a set of arrays:
 * bytes (DSC$K_DTYPE_BU), longwords (LU), quadwords (QU), and quadword
 * matrices where the data is two-dimensional (the bit planes and round
 * keys of AES). Each array has its own contiguous array descriptor
 * (DSC$K_CLASS_A), and every element is reached through it, each
 * dimension checked against its bounds. All arrays of a context are in
 * one block of the crypto zone, together with their descriptors.
 *
 * The caller holds one descriptor per context: a contiguous array
 * descriptor (CLASS_A, DSC$K_DTYPE_DSC) whose elements are the
 * descriptors of the context's arrays. It is declared with CR$CONTEXT,
 * which makes it empty, filled by the context's _new routine, passed by
 * reference to every routine, and emptied again by _free:
 *
 *     CR$CONTEXT(h);
 *     st = hash_new(&h, HASH$K_SHA256);
 *     hash_add(&h, &data);
 *     hash_end(&h, &digest);
 *     hash_free(&h);
 *
 * Non-contiguous array descriptors (CLASS_NCA, with strides) are not used:
 * every array here is contiguous, and strides would only add a way to get
 * an address wrong.
 *
 * MEMORY. The crypto zone ("CRYPTO", created by cr_init) holds every
 * context and nothing else:
 *   - a keyed header in front of each block and a keyed trailer directly
 *     behind it, a guard page behind each area, no execute permission;
 *   - zeros on the way in and on the way out (LIB$M_VM_GET_FILL0,
 *     LIB$M_VM_FREE_FILL0), after the context's own wipe;
 *   - its own zone, so that keys never share memory with message text or
 *     protocol buffers.
 * The functions of the cryptography hold only scalars and descriptors on
 * the stack: no array, so no stack buffer an index could run past.
 *
 * OWNERSHIP. _new wants an empty descriptor (CR$CONTEXT), _free wipes the
 * context, gives it back to the zone and empties the descriptor. Every
 * routine checks the descriptor and the head array of the context it
 * describes - the context's type, its array count, and a check value made
 * of the block's own address - before anything else. So:
 *   - use after free through the owner: the descriptor is empty, the check
 *     ends the process;
 *   - use after free through a copy of the descriptor: the block is zeros,
 *     the check ends the process; if the zone has given the memory to
 *     another context, the check finds that context's type, or no head at
 *     all, and ends the process all the same - unless a context of the same
 *     type starts at the very same address (below);
 *   - double free: the same two cases;
 *   - a block that is no context (a caller's own memory, even holding a
 *     copy of a real context): the check value does not match its address;
 *   - an index outside an array: the access primitive ends the process.
 * What remains: a stale copy of a descriptor whose memory the zone has
 * given to a new context of the same type passes the checks. The rule
 * against it: a context descriptor is not copied into a second variable
 * that outlives the first.
 *
 * PROGRAM ERRORS AND DATA ERRORS. Every fault of the calling code ends the
 * process with a report (%DSC-F-BUGCHECK, %DSC-F-BADDSC): a wrong
 * descriptor, a wrong length, an index outside its array, a context of the
 * wrong type. Data errors are returned as a status: CR$_BADTAG for a
 * forged or damaged message, a MAC or a checksum that does not match;
 * CR$_BADLEN for a ciphertext of a length its mode cannot produce (CBC not
 * in whole blocks, CTS shorter than a block, a Kerberos message shorter
 * than its confounder and MAC, a KEM ciphertext of the wrong length);
 * CR$_BADKEY for a key that fails the checks its standard prescribes (an
 * ML-KEM encapsulation key with a coefficient not below q, a decapsulation
 * key whose hash does not match, a public key of the wrong length, an RSA
 * key whose parts do not fit together);
 * CR$_BADSIG for a signature that does not verify, malformed ones
 * included; CR$_KEYUSED for a stateful hash-based private key (LMS, HSS,
 * XMSS) whose one-time keys are all used - a key that has signed as often
 * as it can is data the program read from its store, not a mistake in
 * the program; CR$_RESEED for a DRBG that has generated as often as its
 * reseed interval allows (drbg.h); CR$_NOISEFAIL for a noise source whose
 * samples failed the health tests of SP 800-90B (health.h, noise.h) - the
 * machine misbehaving, not the code; CR$_DECRYPT for an RSA ciphertext
 * that does not decrypt (rsa.h: OAEP's one "decryption error", which
 * tells no failure from another); the zone's status when it has no
 * memory.
 * The length of a ciphertext is a data error and not a program error
 * because it comes from the sender: the decrypting routine is the first
 * place that knows which lengths the mode can have.
 *
 * PROCESSOR INSTRUCTIONS. Where the processor has them (x64: AES-NI,
 * PCLMULQDQ and SSSE3, asked of CPUID by cr_init), AES and the GHASH of
 * GCM use them: they work in constant time, and AES-GCM ran fifty to
 * eighty times faster on them than on the portable code where this was
 * measured. The portable code stays: it is the
 * reference the instructions are tested against, and it runs where they
 * are missing or where the program asks for it (CR$M_PORTABLE). cr_init
 * tests the path it chose against published vectors before it returns; a
 * wrong answer is a program error and ends the process.
 *
 * START. cr_init creates the crypto zone and chooses the path. A program
 * calls it once, at start-up, before it starts threads. A second call,
 * and any use of the cryptography before the first, is a program error.
 */
#ifndef BASE_CR_H
#define BASE_CR_H

#include "dsc.h"

/* Condition values of the cryptography's data errors. The facility is
 * 0x801: facility 1 with the customer bit (bit 27 of a condition value,
 * the top bit of its facility field) set, as OpenVMS reserves for
 * facilities outside its own. Severity error. */
#define CR$_FACILITY 0x801
#define CR$_BADTAG   ((CR$_FACILITY << STS$V_FAC_NO) | (1 << STS$V_MSG_NO) | STS$K_ERROR)  /* authentication failed */
#define CR$_BADLEN   ((CR$_FACILITY << STS$V_FAC_NO) | (2 << STS$V_MSG_NO) | STS$K_ERROR)  /* ciphertext of a length its mode cannot have */
#define CR$_BADKEY   ((CR$_FACILITY << STS$V_FAC_NO) | (3 << STS$V_MSG_NO) | STS$K_ERROR)  /* a public or private key that fails its check */
#define CR$_BADSIG   ((CR$_FACILITY << STS$V_FAC_NO) | (4 << STS$V_MSG_NO) | STS$K_ERROR)  /* a signature that does not verify */
#define CR$_KEYUSED  ((CR$_FACILITY << STS$V_FAC_NO) | (5 << STS$V_MSG_NO) | STS$K_ERROR)  /* a stateful private key with no signature left */
#define CR$_RESEED   ((CR$_FACILITY << STS$V_FAC_NO) | (6 << STS$V_MSG_NO) | STS$K_ERROR)  /* a DRBG whose reseed interval is used up */
#define CR$_NOISEFAIL ((CR$_FACILITY << STS$V_FAC_NO) | (7 << STS$V_MSG_NO) | STS$K_ERROR) /* a noise source that failed its health tests */
#define CR$_DECRYPT  ((CR$_FACILITY << STS$V_FAC_NO) | (8 << STS$V_MSG_NO) | STS$K_ERROR)  /* an RSA ciphertext that does not decrypt */

/* flags of cr_init */
#define CR$M_PORTABLE 0x1u    /* use the portable code even where the processor has instructions */

/* A context descriptor, declared and made empty: every field of Block 1
 * zero, no Block 2 or 3 (aflags 0). _new fills it, _free empties it.
 * The fields are cleared one by one (cr_ctx_clear) rather than by an
 * initialiser of zeros, which compilers turn into a memset call at -O0
 * (coding standard 11). */
#define CR$CONTEXT(name)                                                                    \
    struct dsc$descriptor_a name;                                                           \
    cr_ctx_clear(&name)

/*
* Function: cr_ctx_clear
*
* Description: Makes ctx an empty context descriptor, field by field (the flags
*              byte as a byte: descrip.h declares it as bit-fields).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ctx        dsc$descriptor_a *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: contexts as arrays with descriptors
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void cr_ctx_clear(struct dsc$descriptor_a *ctx)
{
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

/* creates the crypto zone, chooses the path, tests it: SS$_NORMAL, or the
 * status of LIB$CREATE_VM_ZONE or LIB$GET_VM */
unsigned int cr_init(unsigned int flags);

/* 1 if AES and GHASH run on processor instructions, 0 if on the portable code */
unsigned int cr_hardware(void);

#endif
