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
 * pe_names_test.c - runs src/worker/pe_names.h, on Linux
 *
 * pe_names.h is the part of the worker's watch thread that reads a file
 * format: it turns an address in a loaded module into a name, from the
 * module's export directory as it lies in memory. On Windows it runs in a
 * process that is hanging, on a server nobody can look into, and its
 * output is all there is to go by - and it was written without a Windows
 * to try it on. So it is tried here:
 *
 *   pe_names_test <dll> <exports>
 *
 *   <dll>      a DLL that a real linker wrote (lld-link, from
 *              pe_names_dll.c). The test lays it out in memory the way
 *              the loader does - headers, then each section at its
 *              address - and gives pe_names.h a peek() into that.
 *   <exports>  what llvm-readobj --coff-exports reads from the same file:
 *              the second opinion. The expected names come from there and
 *              from the DLL's table of unwind data, not from the code
 *              under test.
 *
 * Then the same code is given a damaged image - counts and addresses that
 * point anywhere - because in the worker it reads a process that a
 * document may have taken over: whatever stands there, it has to come
 * back with "no name", and the sanitizers this is built with see every
 * byte it reads beyond the image.
 *
 * Test code: the C library is used freely here, the product rule against
 * it does not apply.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsc.h"
#include "dscacc.h"

/* ---- what <windows.h> would have supplied -------------------------------
 * The structures of a PE file as Microsoft's specification of the format
 * lays them out. A mistake in this transcription does not go unnoticed:
 * the file is a linker's, and the answers are compared with another
 * reader's.                                                                */
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef uint64_t DWORD64;

#define IMAGE_DOS_SIGNATURE             0x5A4D      /* "MZ"       */
#define IMAGE_NT_SIGNATURE              0x00004550  /* "PE\0\0"   */
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC   0x20B
#define IMAGE_DIRECTORY_ENTRY_EXPORT    0
#define IMAGE_DIRECTORY_ENTRY_EXCEPTION 3

typedef struct {
    WORD e_magic;
    WORD e_other[29];
    LONG e_lfanew;
} IMAGE_DOS_HEADER;

typedef struct {
    WORD Machine, NumberOfSections;
    DWORD TimeDateStamp, PointerToSymbolTable, NumberOfSymbols;
    WORD SizeOfOptionalHeader, Characteristics;
} IMAGE_FILE_HEADER;

typedef struct {
    DWORD VirtualAddress, Size;
} IMAGE_DATA_DIRECTORY;

typedef struct {
    WORD Magic;
    BYTE MajorLinkerVersion, MinorLinkerVersion;
    DWORD SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData, AddressOfEntryPoint, BaseOfCode;
    DWORD64 ImageBase;
    DWORD SectionAlignment, FileAlignment;
    WORD MajorOperatingSystemVersion, MinorOperatingSystemVersion, MajorImageVersion, MinorImageVersion;
    WORD MajorSubsystemVersion, MinorSubsystemVersion;
    DWORD Win32VersionValue, SizeOfImage, SizeOfHeaders, CheckSum;
    WORD Subsystem, DllCharacteristics;
    DWORD64 SizeOfStackReserve, SizeOfStackCommit, SizeOfHeapReserve, SizeOfHeapCommit;
    DWORD LoaderFlags, NumberOfRvaAndSizes;
    IMAGE_DATA_DIRECTORY DataDirectory[16];
} IMAGE_OPTIONAL_HEADER64;

typedef struct {
    DWORD Signature;
    IMAGE_FILE_HEADER FileHeader;
    IMAGE_OPTIONAL_HEADER64 OptionalHeader;
} IMAGE_NT_HEADERS64;

typedef struct {
    DWORD Characteristics, TimeDateStamp;
    WORD MajorVersion, MinorVersion;
    DWORD Name, Base, NumberOfFunctions, NumberOfNames;
    DWORD AddressOfFunctions, AddressOfNames, AddressOfNameOrdinals;
} IMAGE_EXPORT_DIRECTORY;

typedef struct {
    BYTE Name[8];
    DWORD VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData;
    DWORD PointerToRelocations, PointerToLinenumbers;
    WORD NumberOfRelocations, NumberOfLinenumbers;
    DWORD Characteristics;
} IMAGE_SECTION_HEADER;

/* one entry of the table of unwind data (x64) */
typedef struct {
    DWORD BeginAddress, EndAddress, UnwindInfoAddress;
} RUNTIME_FUNCTION;

_Static_assert(sizeof(IMAGE_DOS_HEADER) == 64, "DOS header");
_Static_assert(sizeof(IMAGE_FILE_HEADER) == 20, "file header");
_Static_assert(sizeof(IMAGE_OPTIONAL_HEADER64) == 240, "optional header");
_Static_assert(sizeof(IMAGE_NT_HEADERS64) == 264, "NT headers");
_Static_assert(sizeof(IMAGE_EXPORT_DIRECTORY) == 40, "export directory");
_Static_assert(sizeof(IMAGE_SECTION_HEADER) == 40, "section header");
_Static_assert(sizeof(RUNTIME_FUNCTION) == 12, "unwind table entry");

/* ---- the "process memory" pe_names.h reads ------------------------------ */
static uint8_t *g_img;              /* exactly g_size bytes: one more is an error */
static size_t g_size;
static DWORD64 g_base;              /* the address the image pretends to be at */

static int g_endless;               /* memory behind the image reads as zeros */
static unsigned long g_peeks;       /* reads asked for */

static int peek(DWORD64 at, void *to, size_t n)
{
    g_peeks++;
    if (g_endless && at >= g_base) {
        /* the part inside the image, then zeros: a process in which
         * everything behind the module happens to be readable */
        size_t off = at - g_base < g_size ? (size_t) (at - g_base) : g_size;
        size_t have = g_size - off < n ? g_size - off : n;
        mem_fill(to, 0, n);
        memcpy(to, g_img + off, have);
        return 1;
    }
    if (at < g_base || at - g_base > g_size || n > g_size - (at - g_base)) return 0;
    memcpy(to, g_img + (at - g_base), n);
    return 1;
}

#include "pe_names.h"

/* ---- checks -------------------------------------------------------------- */
static unsigned n_checks, n_failed;

static void check(int ok, const char *what, const char *detail)
{
    n_checks++;
    if (ok) return;
    n_failed++;
    printf("  FAIL %s%s%s\n", what, detail && *detail ? ": " : "", detail ? detail : "");
}

static void die(const char *what)
{
    printf("pe_names_test: %s\n", what);
    exit(2);
}

/* ---- the second opinion: llvm-readobj's list of the exports -------------- */
typedef struct {
    char name[160];                 /* "": exported by number only */
    DWORD rva;
    int forwarded;
} export;
static export *g_exp;
static unsigned g_nexp;

static void read_exports(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[512];
    export cur;
    int open = 0;
    if (!f) die("cannot open the list of exports");
    mem_fill(&cur, 0, sizeof cur);
    while (fgets(line, sizeof line, f)) {
        char *p = line + strspn(line, " \t");
        p[strcspn(p, "\r\n")] = 0;
        if (!strncmp(p, "Export {", 8)) {
            mem_fill(&cur, 0, sizeof cur);
            open = 1;
        } else if (open && !strncmp(p, "Name:", 5)) {
            p += 5;
            p += strspn(p, " ");
            snprintf(cur.name, sizeof cur.name, "%s", p);
        } else if (open && !strncmp(p, "RVA:", 4)) {
            cur.rva = (DWORD) strtoul(p + 4, NULL, 16);
        } else if (open && !strncmp(p, "ForwardedTo:", 12)) {
            cur.forwarded = 1;
        } else if (open && p[0] == '}') {
            g_exp = realloc(g_exp, (g_nexp + 1) * sizeof *g_exp);
            if (!g_exp) die("out of memory");
            g_exp[g_nexp++] = cur;
            open = 0;
        }
    }
    fclose(f);
}

/* ---- the image ----------------------------------------------------------- */
static RUNTIME_FUNCTION *g_fn;      /* the unwind table, as the file has it */
static unsigned g_nfn;

/* the file laid out as the loader lays it out: the headers, then every
 * section's bytes at the section's address, zeros in between */
static void map_dll(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t *file;
    long len;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    IMAGE_SECTION_HEADER sec;
    IMAGE_DATA_DIRECTORY ex;
    size_t at;
    unsigned i;
    if (!f) die("cannot open the DLL");
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    file = malloc((size_t) len);
    if (!file || fread(file, 1, (size_t) len, f) != (size_t) len) die("cannot read the DLL");
    fclose(f);
    if ((size_t) len < sizeof dos) die("the DLL is too short");
    memcpy(&dos, file, sizeof dos);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || (size_t) dos.e_lfanew + sizeof nt > (size_t) len) die("not a PE file");
    memcpy(&nt, file + dos.e_lfanew, sizeof nt);
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        die("not a 64-bit PE file");
    g_size = nt.OptionalHeader.SizeOfImage;
    g_base = nt.OptionalHeader.ImageBase;
    g_img = calloc(1, g_size);
    if (!g_img || nt.OptionalHeader.SizeOfHeaders > g_size || nt.OptionalHeader.SizeOfHeaders > (size_t) len)
        die("bad header sizes");
    memcpy(g_img, file, nt.OptionalHeader.SizeOfHeaders);
    at = (size_t) dos.e_lfanew + 4 + sizeof nt.FileHeader + nt.FileHeader.SizeOfOptionalHeader;
    for (i = 0; i < nt.FileHeader.NumberOfSections; i++, at += sizeof sec) {
        size_t n;
        if (at + sizeof sec > (size_t) len) die("bad section table");
        memcpy(&sec, file + at, sizeof sec);
        n = sec.SizeOfRawData < sec.VirtualSize ? sec.SizeOfRawData : sec.VirtualSize;
        if (!n) continue;
        if ((size_t) sec.VirtualAddress + n > g_size || (size_t) sec.PointerToRawData + n > (size_t) len)
            die("bad section");
        memcpy(g_img + sec.VirtualAddress, file + sec.PointerToRawData, n);
    }
    ex = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!ex.VirtualAddress || (size_t) ex.VirtualAddress + ex.Size > g_size) die("the DLL has no unwind data");
    g_nfn = ex.Size / sizeof *g_fn;
    g_fn = malloc(g_nfn * sizeof *g_fn);
    if (!g_fn) die("out of memory");
    memcpy(g_fn, g_img + ex.VirtualAddress, g_nfn * sizeof *g_fn);
    free(file);
}

/* what RtlLookupFunctionEntry tells the worker: the entry that holds rva */
static const RUNTIME_FUNCTION *fn_of(DWORD rva)
{
    unsigned i;
    for (i = 0; i < g_nfn; i++)
        if (g_fn[i].BeginAddress <= rva && rva < g_fn[i].EndAddress) return &g_fn[i];
    return NULL;
}

static const export *export_at(DWORD rva)
{
    unsigned i;
    for (i = 0; i < g_nexp; i++)
        if (!g_exp[i].forwarded && g_exp[i].rva == rva) return &g_exp[i];
    return NULL;
}

/* ---- asking pe_names.h --------------------------------------------------- */
/* the name for an address as the worker would print it, "" for none */
static const char *ask(DWORD rva, DWORD begin)
{
    static char text[256];
    pe_mod m;
    $DESCRIPTOR_D(d);
    int found;
    pe_open(&m, g_base);
    found = pe_nearest(&d, &m, rva, begin);
    snprintf(text, sizeof text, "%.*s", (int) d.dsc$w_length, d.dsc$w_length ? d.dsc$a_pointer : "");
    if (!found && d.dsc$w_length) snprintf(text, sizeof text, "(returned 0 but appended text)");
    if (found && !d.dsc$w_length) snprintf(text, sizeof text, "(returned 1 but appended nothing)");
    str$free1_dx(&d);
    return text;
}

static const char *modname(DWORD64 base, DWORD64 exe_base)
{
    static char text[256];
    pe_mod m;
    $DESCRIPTOR_D(d);
    pe_open(&m, base);
    pe_modname(&d, &m, exe_base);
    snprintf(text, sizeof text, "%.*s", (int) d.dsc$w_length, d.dsc$w_length ? d.dsc$a_pointer : "");
    str$free1_dx(&d);
    return text;
}

/* "<first PE_NAME_MAX bytes of name>+0x<off>" */
static const char *expected(const char *name, DWORD off)
{
    static char text[256];
    snprintf(text, sizeof text, "%.*s+0x%x", (int) PE_NAME_MAX, name, (unsigned) off);
    return text;
}

static void expect(DWORD rva, DWORD begin, const char *want, const char *what)
{
    char detail[600], got[256];
    snprintf(got, sizeof got, "%s", ask(rva, begin));
    snprintf(detail, sizeof detail, "at 0x%x (function begins 0x%x): got \"%s\", expected \"%s\"", (unsigned) rva,
             (unsigned) begin, got, want);
    check(!strcmp(got, want), what, detail);
}

/* ---- the intact image ---------------------------------------------------- */
static void intact(void)
{
    unsigned i, named_fn = 0, named_leaf = 0, hidden = 0, numbered = 0, forwarders = 0, long_names = 0;
    DWORD last_export = 0, first_export = 0xFFFFFFFFu;
    pe_mod m;

    check(!strcmp(modname(g_base, 0), "pe_names"), "the module's name, without its extension", modname(g_base, 0));
    check(!strcmp(modname(g_base, g_base), "lokworker"), "the program itself is called lokworker",
          modname(g_base, g_base));
    check(!strcmp(modname(0, 0), "?"), "an address in no module", modname(0, 0));
    check(!strcmp(modname(g_base + 0x1000, 0), "?"), "an address that is not a module's base",
          modname(g_base + 0x1000, 0));
    pe_open(&m, g_base);
    check(m.has && m.ed.NumberOfFunctions == g_nexp, "as many exports as llvm-readobj lists", "");
    check(g_nexp > 2 * PE_CHUNK, "the tables are longer than two reads", "");

    for (i = 0; i < g_nexp; i++) {
        const export *e = &g_exp[i];
        const RUNTIME_FUNCTION *fn;
        if (e->forwarded) {
            forwarders++;
            continue;
        }
        if (e->rva < first_export) first_export = e->rva;
        if (e->rva > last_export) last_export = e->rva;
        fn = fn_of(e->rva);
        if (!e->name[0]) {
            /* by number only: an address in it has no name - and must not
             * get the name of the export in front of it */
            numbered++;
            if (fn) {
                expect(e->rva, fn->BeginAddress, "", "export without a name: its first byte");
                expect(fn->EndAddress - 1, fn->BeginAddress, "", "export without a name: its last byte");
            }
            continue;
        }
        if (strlen(e->name) > PE_NAME_MAX) long_names++;
        if (fn) {
            /* a function with unwind data: named at every one of its bytes */
            check(fn->BeginAddress == e->rva, "an exported function begins where its unwind data says", e->name);
            expect(e->rva, fn->BeginAddress, expected(e->name, 0), "exported function: its first byte");
            expect(e->rva + 1, fn->BeginAddress, expected(e->name, 1), "exported function: its second byte");
            expect(fn->EndAddress - 1, fn->BeginAddress, expected(e->name, fn->EndAddress - 1 - e->rva),
                   "exported function: its last byte");
            named_fn++;
        } else {
            /* a leaf: named within PE_LEAF_MAX bytes, not beyond */
            expect(e->rva, 0, expected(e->name, 0), "exported leaf: its first byte");
            expect(e->rva + 0x14, 0, expected(e->name, 0x14), "exported leaf: where a system call returns to");
            expect(e->rva + PE_LEAF_MAX - 1, 0, expected(e->name, PE_LEAF_MAX - 1), "exported leaf: the last byte");
            named_leaf++;
        }
    }
    check(named_fn > 2 * PE_CHUNK, "the DLL has exported functions with unwind data", "");
    check(named_leaf == 2, "the DLL has two exported leaves", "");
    check(numbered == 1, "the DLL has an export without a name", "");
    check(forwarders == 1, "the DLL has a forwarder", "");
    check(long_names == 1, "the DLL has a name longer than is kept", "");

    /* functions that are not exported: no name, although a named export
     * lies in front of each (the rule "nearest export" would name it) */
    for (i = 0; i < g_nfn; i++) {
        const RUNTIME_FUNCTION *fn = &g_fn[i];
        if (export_at(fn->BeginAddress)) continue;
        hidden++;
        check(fn->BeginAddress > first_export, "a function that is not exported lies behind an export", "");
        expect(fn->BeginAddress, fn->BeginAddress, "", "function that is not exported: its first byte");
        expect(fn->BeginAddress + 3, fn->BeginAddress, "", "function that is not exported: inside");
        expect(fn->EndAddress - 1, fn->BeginAddress, "", "function that is not exported: its last byte");
    }
    check(hidden == 2, "the DLL has two functions that are not exported", "");

    /* the leaf that is not exported lies PE_LEAF_MAX bytes behind an
     * exported one: no name there, nor in the code that follows it */
    {
        const export *two = NULL;
        for (i = 0; i < g_nexp; i++)
            if (!strcmp(g_exp[i].name, "pe_stub_two")) two = &g_exp[i];
        check(two != NULL, "the DLL exports pe_stub_two", "");
        if (two) {
            expect(two->rva + PE_LEAF_MAX, 0, "", "leaf that is not exported: its first byte");
            expect(two->rva + PE_LEAF_MAX + 0x14, 0, "", "leaf that is not exported: inside");
            expect(two->rva + 0x90, 0, "", "code without unwind data, far behind an export");
        }
    }

    /* A forwarder's entry in the table of addresses points at text inside
     * the export directory - "other_module.SomeFunction" - and not at
     * code. Taken for an address it would be the export nearest to
     * anything that lies behind that text. */
    {
        static const char target[] = "other_module.SomeFunction";
        DWORD at = 0;
        size_t k;
        for (k = 0; k + sizeof target <= g_size && !at; k++)
            if (!memcmp(g_img + k, target, sizeof target)) at = (DWORD) k;
        check(at >= m.dir_rva && at - m.dir_rva < m.dir_size, "the forwarder's text is in the export directory", "");
        expect(at, 0, "", "a forwarder is not code: at its text");
        expect(at + 1, 0, "", "a forwarder is not code: behind it");
        expect(at + 1, at, "", "a forwarder is not code: as a function's begin");
    }

    /* outside the code */
    expect(0, 0, "", "the image's first byte");
    expect(first_export - 1, 0, "", "the byte in front of the first export");
    expect(m.dir_rva + 4, 0, "", "an address inside the export directory");
    expect((DWORD) g_size - 1, 0, "", "the image's last byte");
    expect(0xFFFFFFFFu, 0, "", "an address far behind the image");
    /* a begin that is behind the nearest export: never that export */
    expect(last_export + 2, last_export + 1, "", "a function that begins behind the last export");
}

/* ---- the damaged image ---------------------------------------------------
 * Each case changes the export directory of a fresh copy and asks for
 * every kind of address. What comes back is not compared with anything -
 * it may be a name or none; the test is that it comes back, having read
 * nothing outside the image (peek() refuses, the address sanitizer would
 * see anything that went around it) and nothing endlessly.                 */
typedef void (*damage_fn)(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva);

static void d_counts(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->NumberOfFunctions = 0xFFFFFFFFu;
    ed->NumberOfNames = 0xFFFFFFFFu;
}
static void d_functions(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->AddressOfFunctions = 0xFFFFFFF0u;
}
static void d_functions_end(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->AddressOfFunctions = (DWORD) g_size - 6;          /* the table runs off the image */
}
static void d_names(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->AddressOfNames = 0xFFFFFFF0u;
}
static void d_ordinals(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->AddressOfNameOrdinals = (DWORD) g_size - 3;
}
static void d_name(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    ed->Name = (DWORD) g_size - 2;                        /* two bytes, then the image ends */
}
static void d_self(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    /* all three tables are the directory itself */
    ed->AddressOfFunctions = ed->AddressOfNames = ed->AddressOfNameOrdinals = dir_rva;
}
static void d_zero(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    mem_fill(ed, 0, sizeof *ed);
}
static void d_ones(IMAGE_EXPORT_DIRECTORY *ed, DWORD dir_rva)
{
    (void) dir_rva;
    mem_fill(ed, 0xFF, sizeof *ed);
}

static void damaged(const uint8_t *good)
{
    static const struct {
        damage_fn fn;
        const char *what;
    } cases[] = {
        { d_counts, "counts of four thousand million" },
        { d_functions, "function table far outside the image" },
        { d_functions_end, "function table that runs off the image's end" },
        { d_names, "name table far outside the image" },
        { d_ordinals, "ordinal table that runs off the image's end" },
        { d_name, "module name at the image's last bytes" },
        { d_self, "tables that are the directory itself" },
        { d_zero, "a directory of zeros" },
        { d_ones, "a directory of ones" },
    };
    static const DWORD addresses[] = { 0, 1, 0x1000, 0x1014, 0x1125, 0x8280, 0xC004, 0x17000, 0xFFFFFFFFu };
    unsigned c, a, b;
    for (c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        IMAGE_EXPORT_DIRECTORY ed;
        pe_mod m;
        memcpy(g_img, good, g_size);
        pe_open(&m, g_base);
        if (!m.has) die("the copy has lost its export directory");
        memcpy(&ed, g_img + m.dir_rva, sizeof ed);
        cases[c].fn(&ed, m.dir_rva);
        memcpy(g_img + m.dir_rva, &ed, sizeof ed);
        for (a = 0; a < sizeof addresses / sizeof addresses[0]; a++)
            for (b = 0; b < 3; b++)                       /* no begin, an early one, the address itself */
                (void) ask(addresses[a], b == 0 ? 0 : b == 1 ? 0x1000 : addresses[a]);
        (void) modname(g_base, 0);
        check(1, cases[c].what, "");
    }

    /* Counts that are nonsense, in a process where the memory behind the
     * module is readable for as far as anyone asks: nothing stops the
     * reading but the reader itself. The format has room for 65536
     * exports - 128 reads of each table - and that is where it has to
     * stop, not after four thousand million entries. */
    {
        IMAGE_EXPORT_DIRECTORY ed;
        pe_mod m;
        unsigned long most = 0;
        memcpy(g_img, good, g_size);
        pe_open(&m, g_base);
        memcpy(&ed, g_img + m.dir_rva, sizeof ed);
        d_counts(&ed, m.dir_rva);
        memcpy(g_img + m.dir_rva, &ed, sizeof ed);
        g_endless = 1;
        for (a = 0; a < sizeof addresses / sizeof addresses[0]; a++) {
            g_peeks = 0;
            (void) ask(addresses[a], 0);
            if (g_peeks > most) most = g_peeks;
            g_peeks = 0;
            (void) ask(addresses[a], addresses[a]);
            if (g_peeks > most) most = g_peeks;
        }
        g_endless = 0;
        check(most > 128 && most <= 2 + 128 + 128 + 1 + PE_NAME_MAX + 1,
              "nonsense counts: the reading ends at what the format can hold", "");
    }

    /* the module's name: text up to the first byte that is not printable
     * ASCII, and up to the image's end if that comes first */
    {
        pe_mod m;
        IMAGE_EXPORT_DIRECTORY ed;
        memcpy(g_img, good, g_size);
        pe_open(&m, g_base);
        memcpy(&ed, g_img + m.dir_rva, sizeof ed);
        ed.Name = (DWORD) g_size - 3;
        memcpy(g_img + m.dir_rva, &ed, sizeof ed);
        memcpy(g_img + g_size - 3, "abc", 3);
        check(!strcmp(modname(g_base, 0), "abc"), "a name that ends with the image", modname(g_base, 0));
        memcpy(g_img + g_size - 3, "a\x01" "c", 3);
        check(!strcmp(modname(g_base, 0), "a"), "a name ends at a byte that is not text", modname(g_base, 0));
        memcpy(g_img + g_size - 3, "\x7f" "bc", 3);
        check(!strcmp(modname(g_base, 0), "?"), "a name that begins with such a byte is none", modname(g_base, 0));
        memcpy(g_img + g_size - 3, ".bc", 3);
        check(!strcmp(modname(g_base, 0), ".bc"), "a name that is all extension is kept", modname(g_base, 0));
    }

    /* headers that are not a module's: no export directory, no name.
     * e_lfanew, the place of the PE header, is the DOS header's last
     * field (offset 60). */
    {
        static const struct {
            int no_mz;
            LONG e_lfanew;
            const char *what;
        } heads[] = {
            { 1, 0, "no MZ at the base" },
            { 0, -1, "the PE header's place: negative" },
            { 0, 0, "the PE header's place: zero" },
            { 0, 0x2000, "the PE header's place: inside the image, where no header is" },
            { 0, 0x000F0000, "the PE header's place: behind the image" },
            { 0, 0x7FFFFFF0, "the PE header's place: two thousand million" },
        };
        for (c = 0; c < sizeof heads / sizeof heads[0]; c++) {
            pe_mod m;
            memcpy(g_img, good, g_size);
            if (heads[c].no_mz) g_img[0] = 'X';
            else memcpy(g_img + 60, &heads[c].e_lfanew, 4);
            pe_open(&m, g_base);
            check(!m.has, heads[c].what, "");
            check(!strcmp(ask(0x1125, 0x1120), ""), heads[c].what, "an address still got a name");
            check(!strcmp(modname(g_base, 0), "?"), heads[c].what, modname(g_base, 0));
        }
    }
    memcpy(g_img, good, g_size);
}

int main(int argc, char **argv)
{
    uint8_t *good;
    if (argc != 3) die("usage: pe_names_test <dll> <output of llvm-readobj --coff-exports dll>");
    map_dll(argv[1]);
    read_exports(argv[2]);
    if (!g_nexp) die("the list of exports is empty");
    good = malloc(g_size);
    if (!good) die("out of memory");
    memcpy(good, g_img, g_size);

    intact();
    damaged(good);
    intact();                           /* and the image is as it was */

    printf("pe_names: %u checks, %u failed (%u exports, %u functions with unwind data)\n", n_checks, n_failed, g_nexp,
           g_nfn);
    free(good);
    free(g_img);
    free(g_fn);
    free(g_exp);
    return n_failed ? 1 : 0;
}
