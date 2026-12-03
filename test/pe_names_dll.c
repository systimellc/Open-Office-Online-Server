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
 * pe_names_dll.c - a DLL for pe_names_test.c to read
 *
 * Never loaded and never run: "make check" has clang compile it for
 * Windows and lld-link make a DLL of it, and the test reads that file the
 * way the worker's watch thread reads a module in memory. It contains one
 * of everything src/worker/pe_names.h has to tell apart:
 *
 *   - exported functions with unwind data, and between them functions
 *     that are not exported - the case a "nearest export" rule gets wrong;
 *   - leaf functions without unwind data, 32 bytes apart like the system
 *     call stubs of ntdll, two exported and one not;
 *   - an export without a name (by number only) and a forwarder, both
 *     made by the linker's command line in the Makefile;
 *   - a name longer than the reader keeps;
 *   - more exports than the reader takes in one read (PE_CHUNK), so that
 *     the tables are read in pieces.
 *
 * No header: nothing here needs one, and the build has no Windows SDK.
 */
static volatile int sink;

/* not exported, and laid out between exported functions */
__declspec(noinline) static int hidden_one(int x)
{
    sink = x;
    return x * 3 + sink;
}

__declspec(dllexport) int pe_alpha(int x)
{
    return hidden_one(x) + 1;
}

__declspec(noinline) static int hidden_two(int x)
{
    sink = x + 1;
    return hidden_one(x) - sink;
}

__declspec(dllexport) int pe_beta(int x)
{
    return hidden_two(x) + hidden_one(x);
}

/* exported by number only: /export:pe_by_number,@40,NONAME */
int pe_by_number(int x)
{
    return hidden_two(x) * 2;
}

__declspec(dllexport) int pe_gamma_with_a_name_that_is_longer_than_sixty_four_characters_in_all_abcdefgh(int x)
{
    return hidden_two(x) + 7;
}

/* leaves without unwind data, at a distance of 32 bytes; the third is not
 * exported and is followed by more code that belongs to no export */
__asm__(".text\n"
        ".p2align 5\n"
        ".globl pe_stub_one\n"
        "pe_stub_one:\n movq %rcx, %r10\n movl $1, %eax\n ret\n"
        ".p2align 5\n"
        ".globl pe_stub_two\n"
        "pe_stub_two:\n movq %rcx, %r10\n movl $2, %eax\n ret\n"
        ".p2align 5\n"
        "pe_stub_hidden:\n movq %rcx, %r10\n movl $3, %eax\n ret\n"
        ".fill 200, 1, 0x90\n ret\n");

/* 1300 more exports: three reads of each table */
#define F(n) \
    __declspec(dllexport) int pe_many_##n(int x) \
    { \
        return hidden_one(x) + n; \
    }
#define F10(n) F(n##0) F(n##1) F(n##2) F(n##3) F(n##4) F(n##5) F(n##6) F(n##7) F(n##8) F(n##9)
#define F100(n) F10(n##0) F10(n##1) F10(n##2) F10(n##3) F10(n##4) F10(n##5) F10(n##6) F10(n##7) F10(n##8) F10(n##9)
F100(1) F100(2) F100(3) F100(4) F100(5) F100(6) F100(7) F100(8) F100(9) F100(10) F100(11) F100(12) F100(13)
