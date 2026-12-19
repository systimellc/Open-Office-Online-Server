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
 * pe_names.h - names out of a module as Windows has mapped it
 *
 * The worker's watch thread (lokworker.c) turns the addresses a thread is
 * at into "module!function+offset". It takes both names from the module's
 * export directory, read from memory: the loader, which could be asked,
 * may be what the thread being looked at is stuck in.
 *
 * Part of lokworker.c, kept in a file of its own for one reason: this is
 * arithmetic on a file format, written without a Windows to run it on,
 * and here it can be run - test/pe_names_test.c includes this file, lays
 * a DLL out in memory the way the loader does and asks for the names
 * ("make check" has lld-link build that DLL, and llvm-readobj say what is
 * in it). What has to be there before the #include:
 *
 *   the PE structures and integer types of <windows.h> (the test brings
 *   its own, with the layout the format prescribes);
 *   dsc.h and dscacc.h (every byte of a local table through its
 *   descriptor: README, coding standard 21);
 *   static int peek(DWORD64 at, void *to, size_t n) - n bytes of the
 *   mapped image at an address, 0 where there are none. Every read goes
 *   through it: a module may be unloaded while it is read, and what is
 *   read is trusted for nothing but being printed.
 */
#ifndef WOPI_PE_NAMES_H
#define WOPI_PE_NAMES_H

#define PE_NAME_MAX   64u           /* of a module or exported name, bytes  */
#define PE_CHUNK      512u          /* entries of an export table per read  */
#define PE_LEAF_MAX   0x20u         /* see pe_nearest()                     */

/* a module as it is mapped, and its export directory if it has one */
typedef struct pe_mod {
    DWORD64 base;                   /* 0: the address is in no module       */
    int has;                        /* ed is valid                          */
    DWORD dir_rva, dir_size;        /* where the export directory lies      */
    IMAGE_EXPORT_DIRECTORY ed;
} pe_mod;

/*
* Function: pe_open
*
* Description: Reads a mapped module's headers far enough to find its export
*              directory. Every structure is copied out with peek() and checked
*              before a field of it is used as an offset: the module may be
*              unloaded while it is read, and a field that is used unchecked
*              would send the next read anywhere. Whatever does not check out
*              leaves m->has 0 - an address without a name, not an error.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          pe_mod *  -               OUT
*       base       DWORD64   -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void pe_open(pe_mod *m, DWORD64 base)
{
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    m->base = base;
    m->has = 0;
    m->dir_rva = m->dir_size = 0;
    if (!base) return;
    if (!peek(base, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 0x100000)
        return;
    if (!peek(base + (DWORD64) dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
        return;
    m->dir_rva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    m->dir_size = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
    if (!m->dir_rva || m->dir_size < sizeof m->ed) return;
    m->has = peek(base + m->dir_rva, &m->ed, sizeof m->ed);
}

/*
* Function: pe_text
*
* Description: appends the printable ASCII text at an address, at most max
*              bytes: a name from an export table. Byte by byte - the text may
*              end at the last byte of a page.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       at         DWORD64           -               IN
*       max        size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void pe_text(struct dsc$descriptor *out, DWORD64 at, size_t max)
{
    DSC_IN(out);
    char t_[PE_NAME_MAX];
    struct dsc$descriptor t, v;
    size_t n = 0;
    char c = 0;
    int more = 1;
    dsc_view(&t, t_, sizeof t_);
    if (max > sizeof t_) max = sizeof t_;
    /* printable ASCII, a byte at a time, into t through its descriptor */
    while (more && n < max) {
        c = 0;
        more = peek(at + n, &c, 1) && c > 0x20 && c < 0x7F;
        if (more) ch_put(&t, n++, (unsigned char) c);
    }
    if (n) {
        dsc_part(&v, &t, 0, (unsigned short) n);
        str$append(out, &v);
    }
}

/*
* Function: add_hex
*
* Description: appends v in hexadecimal, without leading zeros
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       v          DWORD64           -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_hex(struct dsc$descriptor *out, DWORD64 v)
{
    DSC_IN(out);
    static const $DESCRIPTOR(hx, "0123456789abcdef");
    char t_[16];
    struct dsc$descriptor t, d;
    size_t k = sizeof t_;
    /* the digits from the last place back, through t's descriptor */
    dsc_view(&t, t_, sizeof t_);
    do {
        ch_put(&t, --k, ch_at(&hx, (size_t) (v & 15u)));
        v >>= 4;
    } while (v && k);
    dsc_part(&d, &t, k, sizeof t_ - k);
    str$append(out, &d);
}

/*
* Function: pe_modname
*
* Description: appends the module's name as its export directory has it,
*              without the extension ("KERNELBASE", "mergedlo"); "lokworker"
*              for the module at exe_base - a program exports nothing, so the
*              caller says which one it is -, "?" for an address in no module
*              or a module without exports
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       m          pe_mod *          const           IN
*       exe_base   DWORD64           -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void pe_modname(struct dsc$descriptor *out, const pe_mod *m, DWORD64 exe_base)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_exe, "lokworker");
    static const $DESCRIPTOR(k_none, "?");
    $DESCRIPTOR_D(name);
    struct dsc$descriptor stem;
    int dot;
    if (m->base && m->base == exe_base) {
        str$append(out, &k_exe);
        return;
    }
    if (m->has && m->ed.Name) pe_text(&name, m->base + m->ed.Name, PE_NAME_MAX);
    if (!name.dsc$w_length) {
        str$append(out, &k_none);
        return;
    }
    dot = dsc_rposition(&name, '.');
    dsc_part(&stem, &name, 0, dot > 1 ? (size_t) (dot - 1) : name.dsc$w_length);
    str$append(out, &stem);
    str$free1_dx(&name);
}

/*
* Function: pe_nearest
*
* Description: Appends "<name>+0x<offset>" if the address rva of m lies in a
*              function that m exports by name, and returns 1; otherwise
*              appends nothing and returns 0, and the caller shows the address
*              as a number.
*
*              begin is where the function that holds rva begins according to
*              the unwind data (an RVA; 0: the unwinder knows no function
*              there).
*
*              Why it is not simply "the nearest export at or before the
*              address": between two exported functions lie the ones that are
*              not exported - most of a library - and that rule names the
*              export in front of them, with an offset that looks plausible. A
*              name in a stack that is read from far away, once, by someone who
*              cannot ask again, must be right or absent. So the nearest export
*              is used only where it is known to be the function:
*
*                - it lies at or after begin: the function the unwinder found there
*                  starts no later than the export, and the address is behind both;
*                - there is no unwind data, and the address is within PE_LEAF_MAX
*                  bytes of the export. A function without unwind data is a leaf, and
*                  the ones a thread is found in are the system call stubs of ntdll
*                  and win32u - 32 bytes each, exported one after the other. That is
*                  where a thread that waits is, and the first place of its stack. A
*                  longer leaf (ntdll's memcpy is one) is named only in its first 32
*                  bytes: beyond them, what follows an export may be another leaf
*                  that is not exported.
*
*              A function that the compiler has laid out in several pieces has
*              unwind data for each; an address in a later piece gets no name
*              here.
*
*              The three tables of an export directory: the functions'
*              addresses, by ordinal; the names; and for each name the ordinal
*              it belongs to. Forwarders - entries that point into the
*              directory itself, at the name of a function elsewhere - are not
*              code. The counts are 16-bit in the format; they are capped here
*              because they are read from memory.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       m          pe_mod *          const           IN
*       rva        DWORD             -               IN
*       begin      DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pe_nearest(struct dsc$descriptor *out, const pe_mod *m, DWORD rva, DWORD begin)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_plus, "+0x");
    DWORD funcs_[PE_CHUNK];
    WORD ords_[PE_CHUNK];
    struct dsc$descriptor_a funcs, ords;   /* each entry read by index */
    DWORD nf, nn, i, k, n, f, best = 0, best_i = 0xFFFFFFFFu, name_rva = 0;
    int found;
    if (!m->has) return 0;
    ARR_OF(funcs, funcs_);
    ARR_OF(ords, ords_);
    nf = m->ed.NumberOfFunctions > 0x10000u ? 0x10000u : m->ed.NumberOfFunctions;
    nn = m->ed.NumberOfNames > 0x10000u ? 0x10000u : m->ed.NumberOfNames;
    for (i = 0; i < nf; i += n) {
        n = nf - i > PE_CHUNK ? PE_CHUNK : nf - i;
        if (!peek(m->base + m->ed.AddressOfFunctions + (DWORD64) i * sizeof(DWORD), funcs_, n * sizeof(DWORD)))
            return 0;
        /* the nearest function at or below rva that is no forwarder (whose
         * address lies in the export directory) */
        for (k = 0; k < n; k++) {
            f = (DWORD) arr_u32(&funcs, k);
            if (f && f <= rva && !(f >= m->dir_rva && f - m->dir_rva < m->dir_size) &&
                (best_i == 0xFFFFFFFFu || f > best)) {
                best = f;
                best_i = i + k;
            }
        }
    }
    if (best_i == 0xFFFFFFFFu) return 0;
    if (begin ? best < begin : rva - best >= PE_LEAF_MAX) return 0;
    for (i = 0; i < nn && !name_rva; i += n) {
        n = nn - i > PE_CHUNK ? PE_CHUNK : nn - i;
        if (!peek(m->base + m->ed.AddressOfNameOrdinals + (DWORD64) i * sizeof(WORD), ords_, n * sizeof(WORD)))
            return 0;
        /* the name whose ordinal is that function's */
        found = 0;
        for (k = 0; !found && k < n; k++) {
            found = arr_u16(&ords, k) == best_i;
            if (found && !peek(m->base + m->ed.AddressOfNames + (DWORD64) (i + k) * sizeof(DWORD), &name_rva,
                               sizeof name_rva))
                return 0;
        }
    }
    if (!name_rva) return 0;                      /* exported by number only */
    pe_text(out, m->base + name_rva, PE_NAME_MAX);
    str$append(out, &k_plus);
    add_hex(out, rva - best);
    return 1;
}

#endif
