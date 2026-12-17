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
 * vm_zone.c - LIB$ virtual memory zones on Linux and Windows
 *
 * Every zone is a set of "areas" obtained with mmap(PROT_READ|PROT_WRITE)
 * on Linux and VirtualAlloc(PAGE_READWRITE) on Windows - never with
 * execute permission, so all pages carry the NX bit. On Linux each area is
 * named in the kernel (PR_SET_VMA_ANON_NAME, visible as [anon:VMS:<zone>]
 * in /proc/<pid>/maps); Windows has no names for private memory. On both
 * systems every mapping VMSRT makes - a zone's areas, its control block,
 * the pages of LIB$GET_VM_PAGE - is followed by a guard page that allows
 * no access at all: PROT_NONE on Linux, reserved and never committed on
 * Windows. The CPU's page translation has no valid entry for it, so the
 * first byte written (or read) past the end of a mapping faults in the
 * MMU: SIGSEGV on Linux, an access violation on Windows - an ordinary
 * one, which nothing in VMSRT catches. A write there is a software fault
 * to be found and fixed, and the process ends as with any other: the
 * program's fault report if it has one (the WOPI server's dsc.c writes
 * the stack), else the default action, a core dump. The guard allows no
 * reads either, rather than being read-only: a read running past the end
 * of a buffer is the same fault as a write and would otherwise go on,
 * unseen, into whatever lies behind the guard. (Windows' PAGE_GUARD is
 * not used for it: that raises one exception and then turns into an
 * ordinary page - a guard that is gone after its first hit.) The one
 * exception: a zone with its own get_page routine gets its memory from
 * that routine, with whatever protection the routine gives it.
 *
 * Allocator: boundary-tag first fit with immediate coalescing; QUICK_FIT,
 * FREQ_SIZES and FIXED add lookaside lists on top. No malloc is used:
 * also the zone control blocks live in named mmap pages.
 *
 * Every allocated block is framed by a HEADER and a TRAILER:
 *   header  (32 bytes before the user data, more if the zone's alignment
 *           is larger): block size and flags, zone id, magic, requested
 *           size, checksum over these fields keyed with a random
 *           per-zone secret and the block address;
 *   trailer (16 bytes directly after the requested bytes): two keyed
 *           canary words.
 * They are verified by every memory function that touches the block:
 * LIB$FREE_VM (block and its neighbours), LIB$GET_VM (neighbours of the
 * new block), LIB$VERIFY_VM_ZONE (all blocks), LIB$SHOW_VM_ZONE,
 * VRT$VM_CHECK, and the STR$ routines for dynamic strings. A damaged
 * header or trailer yields LIB$_BADTAGVAL and the block is not touched.
 * VRT_VM_CHECK=full verifies the whole zone on every LIB$GET/FREE_VM,
 * VRT_VM_CHECK=abort aborts the process on the first damaged block.
 *
 * Why this design, compared with OpenVMS and with malloc:
 *
 *  - On OpenVMS a zone is an administrative unit: its memory comes from P0
 *    space with the protection of the process, and an overrun damages the
 *    next block silently until some later LIB$FREE_VM trips over it. Here
 *    a zone is also a protection unit: its own mappings, never executable,
 *    guard pages at the end, a name in the kernel's view of the process.
 *    A buffer overflow cannot plant code in zone memory, cannot run past
 *    an area into foreign memory, and shows up with its zone name in
 *    /proc/<pid>/maps, in core dumps and in pmap.
 *  - Damage is detected where it is cheapest to explain: at the next call
 *    that touches the block or its neighbours, not at exit or never. The
 *    caller gets a VMS status (LIB$_BADTAGVAL), so programs written for
 *    OpenVMS handle it like any other condition value.
 *  - The checks are keyed (random secret per zone, block address). Random
 *    data, a stale copy of a header or a header moved to another address
 *    do not pass; this is detection of accidents, not a cryptographic
 *    protection against an attacker who can already read the process.
 *  - Nothing comes from malloc. A program that corrupts the libc heap does
 *    not reach the zone metadata, and zone damage does not corrupt the libc
 *    heap; both fail separately and can be told apart.
 *  - Sizes in the interface stay in VMS units (pagelets of 512 bytes), so
 *    code ported from OpenVMS passes its arguments unchanged.
 */
#include "vrt_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>

#ifdef _WIN32
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt")       /* MinGW: link with -lbcrypt */
#endif
#else
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <sys/random.h>

#ifndef PR_SET_VMA
#define PR_SET_VMA            0x53564d41
#define PR_SET_VMA_ANON_NAME  0
#endif
#endif

/*
 * PAGELET: OpenVMS sizes extend, initial size, page limit and page routines
 * in 512-byte pagelets on every architecture; the kernel page size only
 * matters inside this file (areas are rounded up to it).
 * MAX_ZONES: a zone id is an index into g_zones, not a pointer. An id from
 * the caller is checked against the registry, so a stale or forged id
 * returns LIB$_BADZONE instead of dereferencing garbage.
 * F_CINUSE / F_PINUSE: boundary tags (this block / the previous block in
 * use). PINUSE lets free() find out in O(1) whether it can merge backwards
 * without a footer in allocated blocks: only free blocks carry a footer.
 * F_LOOKASIDE: the block sits on a lookaside list. For the boundary tags it
 * is still in use (it never merges); the flag tells free(), get() and the
 * verifier that it belongs to no caller.
 * HDR_MIN: the header occupies at least the zone alignment, so the user
 * data that follows it keeps that alignment.
 * TRAILER_LEN: two keyed words directly after the requested bytes. One
 * word could match a user pattern by chance; two dependent words cannot.
 */
#define PAGELET        512u
#define MAX_ZONES      1024
#define ZNAME_MAX      64
#define BLK_MAGIC      0x564D5A42u        /* "VMZB" */
#define F_CINUSE       ((size_t) 1)
#define F_PINUSE       ((size_t) 2)
#define F_LOOKASIDE    ((size_t) 4)
#define F_MASK         ((size_t) 15)
#define MAX_LISTS      128
#define HDR_MIN        32                 /* header bytes (>= alignment) */
#define TRAILER_LEN    16
#define CHK_FULL       1
#define CHK_ABORT      2

/*
 * nbytes keeps the size the caller asked for, not the block size: the
 * trailer starts right after the requested bytes (an overrun of one byte
 * hits it, not the alignment padding), and LIB$FREE_VM can refuse a wrong
 * size with LIB$_BADBLOSIZ as OpenVMS does.
 */
typedef struct blkhdr {
    size_t   head;                /* block size | flags                 */
    uint32_t zone;
    uint32_t magic;
    uint64_t nbytes;              /* requested size (allocated blocks)  */
    uint64_t hcheck;              /* keyed checksum of the header       */
} blkhdr;

/*
 * A free block reuses its own data area for the list links and ends with a
 * footer (its size), so the next block can find its start when merging.
 */
typedef struct fblk {             /* free block in the first-fit list   */
    size_t       head;
    uint32_t     zone;
    uint32_t     magic;
    struct fblk *next;
    struct fblk *prev;
} fblk;                           /* + size_t footer at the block end    */

/*
 * An area is one mapping. Its control data sits at the start of the mapping
 * itself, so a zone needs no memory outside its own mappings.
 */
typedef struct area {
    struct area *next;
    char        *map;             /* mapping base (== this header)      */
    size_t       len;             /* usable mapping length (no guard)   */
    size_t       maplen;          /* including guard page               */
    char        *first;           /* first block                        */
    char        *end;             /* sentinel header                    */
    int          user_pages;      /* obtained through get_page routine  */
    int          named;           /* kernel knows the zone name         */
} area;

typedef struct lalist {
    size_t   bsize;               /* block size held by this list       */
    char    *head;
    uint64_t count;
} lalist;

/*
 * The zone control block lives in its own named, non-executable mapping
 * ("<zone>:CTL"), not in malloc memory. Each zone has its own mutex: zones
 * are independent, only the registry (g_reg) is shared.
 */
typedef struct zone {
    uint32_t        id;
    char            name[ZNAME_MAX + 1];
    char            kname[81];
    int             alg, alg_arg;
    unsigned int    flags;
    size_t          extend, initial, qsize, align, hdr, minblk, page_limit;
    size_t          fixed_bs;
    lib$vm_page_rtn get_page, free_page;
    area           *areas;
    fblk           *free_head;
    lalist          la[MAX_LISTS];
    int             nla;
    uint64_t        mapped, inuse_bytes, inuse_blocks, gets, frees;
    uint64_t        secret;           /* key for header/trailer checks  */
    uint64_t        bad_tags;         /* damaged blocks detected        */
    char           *last_bad;
    int             check;            /* CHK_FULL / CHK_ABORT           */
    size_t          ctl_len;
    vrt$$mutex      mtx;
} zone;

static zone           *g_zones[MAX_ZONES + 1];
static vrt$$mutex      g_reg = VRT$MUTEX_INITIALIZER;
static size_t          g_pagesize;

/* ================================================================== */
/* low level helpers                                                  */
/* ================================================================== */
#define HEAD(b)     (((blkhdr *) (b))->head)
#define BSIZE(b)    (HEAD(b) & ~F_MASK)
#define FOOT(b, s)  (*(size_t *) ((char *) (b) + (s) - sizeof(size_t)))

/* ---- header / trailer --------------------------------------------- */
/*
* Function: mix64
*
* Description: 64-bit finalizer (MurmurHash3/splitmix): every input bit changes
*              about half of the output bits. It is fast enough to run on every
*              LIB$GET_VM and LIB$FREE_VM; its purpose is that damaged or
*              copied tags do not verify by chance, not secrecy.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint64_t  -               IN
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
static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

/*
 * PINUSE and LOOKASIDE are left out of the checksum: PINUSE is changed by
 * the neighbour (when the previous block is allocated or freed), and
 * including it would mean rewriting the checksum of a block that the
 * current operation does not otherwise touch. LOOKASIDE is set and cleared
 * while the block belongs to no caller, and its checksum is 0 then anyway
 * (cleared by LIB$FREE_VM, rewritten by LIB$GET_VM).
 */
#define TAGGED_FLAGS (~(F_PINUSE | F_LOOKASIDE))

static uint64_t hdr_sum(const struct zone *z, const char *b);
static void trailer_vals(const struct zone *z, const char *b, uint64_t n,
                         uint64_t t[2]);

/*
* Function: pagesize
*
* Description: The size of a memory page of the system, asked for once and then
*              kept.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t pagesize(void)
{
#ifdef _WIN32
    if (!g_pagesize) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        g_pagesize = (size_t) si.dwPageSize;
    }
#else
    if (!g_pagesize) g_pagesize = (size_t) sysconf(_SC_PAGESIZE);
#endif
    return g_pagesize;
}

/*
* Function: make_kname
*
* Description: The kernel name of a zone ("VMS:<zone>") appears in
*              /proc/<pid>/maps, pmap and core dumps, so memory can be
*              attributed to a zone with standard Linux tools.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        char *    -               IN/OUT
*       name       char *    const           IN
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
static void make_kname(char *out, const char *name)
{
    /* the kernel accepts printable ASCII except \ ` $ [ ]             */
    size_t i, n = 4;
    vrt$$move(out, "VMS:", 4);
    for (i = 0; name[i] && n < 79; i++) {
        unsigned char c = (unsigned char) name[i];
        if (c < 0x20 || c > 0x7e || c == '\\' || c == '`' || c == '$' ||
            c == '[' || c == ']')
            c = '_';
        out[n++] = (char) c;
    }
    out[n] = '\0';
}

#ifdef _WIN32
/*
* Function: nx_map
*
* Description: Windows: the same layout as on Linux. The whole range (usable
*              part + guard) is reserved in one VirtualAlloc(MEM_RESERVE,
*              PAGE_NOACCESS), then only the usable part is committed
*              PAGE_READWRITE. Because the guard is part of the same
*              reservation, nothing else can ever be placed directly behind the
*              area, and touching it raises an access violation - the
*              counterpart of the PROT_NONE page on Linux. PAGE_READWRITE never
*              includes execute permission, and DEP is always on for 64-bit
*              processes, so every committed page is NX.
*
*              Windows has no per-mapping names (nothing like [anon:...] in
*              /proc/<pid>/maps), so `named` stays 0 and kname is unused; zone
*              names are still shown by LIB$SHOW_VM_ZONE. Reservations start on
*              64 KiB boundaries (the allocation granularity), so the rest of
*              the last 64 KiB unit after the guard can never be allocated by
*              anyone; it only widens the inaccessible gap behind the area.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       len        size_t    -               IN
*       guard      size_t    -               IN
*       kname      char *    const           IN
*       named      int *     -               OUT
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
static void *nx_map(size_t len, size_t guard, const char *kname, int *named)
{
    char *m;
    (void) kname;
    if (named) *named = 0;
    m = (char *) VirtualAlloc(NULL, len + guard, MEM_RESERVE, PAGE_NOACCESS);
    if (!m) return NULL;
    if (!VirtualAlloc(m, len, MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(m, 0, MEM_RELEASE);
        return NULL;
    }
    return m;
}

/*
* Function: nx_unmap
*
* Description: MEM_RELEASE frees the whole reservation, guard included; it
*              requires the base address and a size of 0. Every caller passes
*              the start of a mapping it obtained from nx_map(), never a part
*              of one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          void *    -               IN/OUT
*       maplen     size_t    -               IN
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
static void nx_unmap(void *m, size_t maplen)
{
    (void) maplen;
    VirtualFree(m, 0, MEM_RELEASE);
}

#else /* Linux */
/*
 * Zone memory is never mapped with PROT_EXEC. The mapping is named
 * for the kernel: PR_SET_VMA_ANON_NAME ([anon:VMS:<zone>], Linux >= 5.17
 * with CONFIG_ANON_VMA_NAME) or, where that is unavailable, a private
 * mapping of a memfd (/memfd:VMS:<zone>, sealed non-executable where the
 * kernel supports MFD_NOEXEC_SEAL). A PROT_NONE guard of `guard` bytes
 * follows the usable range.
 */
enum { NAME_UNKNOWN, NAME_PRCTL, NAME_MEMFD, NAME_NONE };
static int g_naming = NAME_UNKNOWN;
static pthread_once_t g_naming_once = PTHREAD_ONCE_INIT;

/*
* Function: naming_probe
*
* Description: Probed once per process: which naming the kernel supports does
*              not change at run time, and a failing prctl() on every mapping
*              would be wasted work. VRT_ZONE_NAMING=memfd|none forces a
*              variant (used by the tests).
*
* Parameters:
*
*       None
*
* Side effects: Changes g_naming.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void naming_probe(void)
{
    const char *e = getenv("VRT_ZONE_NAMING");
    size_t ps = pagesize();
    void *m;
    int fd;
    if (e && vrt$$streq(e, "memfd")) { g_naming = NAME_MEMFD; return; }
    if (e && vrt$$streq(e, "none")) { g_naming = NAME_NONE; return; }
    m = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m != MAP_FAILED &&
        prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long) m, ps,
              (unsigned long) "VMS:PROBE") == 0) {
        g_naming = NAME_PRCTL;
    } else if ((fd = memfd_create("VMS:PROBE", MFD_CLOEXEC)) >= 0) {
        close(fd);
        g_naming = NAME_MEMFD;
    } else {
        g_naming = NAME_NONE;
    }
    if (m != MAP_FAILED) munmap(m, ps);
}

/*
* Function: memfd_nx
*
* Description: An anonymous memory file named kname for the zone's areas,
*              closed on exec; sealed against execution (MFD_NOEXEC_SEAL) where
*              the kernel knows that flag, plainly otherwise. The file
*              descriptor, or -1.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kname      char *    const           IN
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
static int memfd_nx(const char *kname)
{
    int fd = -1;
#ifdef MFD_NOEXEC_SEAL
    fd = memfd_create(kname, MFD_CLOEXEC | MFD_NOEXEC_SEAL);
#endif
    if (fd < 0) fd = memfd_create(kname, MFD_CLOEXEC);
    return fd;
}

/*
* Function: nx_map
*
* Description: The whole range (usable part + guard) is reserved PROT_NONE in
*              one call first, then the usable part is made read/write. Because
*              the guard is part of the same reservation, nothing else can be
*              mapped directly behind the area. The memfd variant maps
*              MAP_PRIVATE: the pages stay private to the process
*              (copy-on-write after fork), as P0 space is on OpenVMS.
*              MFD_NOEXEC_SEAL (Linux >= 6.3) creates the memfd without execute
*              permission and seals it so that it cannot get one later: the
*              file can never be run as a program (fexecve). The NX property of
*              the mapping itself comes, as for the anonymous variant, from
*              never asking for PROT_EXEC.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       len        size_t    -               IN
*       guard      size_t    -               IN
*       kname      char *    const           IN
*       named      int *     -               OUT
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
static void *nx_map(size_t len, size_t guard, const char *kname, int *named)
{
    char *m;
    pthread_once(&g_naming_once, naming_probe);
    if (named) *named = 0;
    m = (char *) mmap(NULL, len + guard, PROT_NONE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return NULL;
    if (g_naming == NAME_MEMFD) {
        int fd = memfd_nx(kname);
        if (fd >= 0 && ftruncate(fd, (off_t) len) == 0 &&
            mmap(m, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED,
                 fd, 0) != MAP_FAILED) {
            close(fd);
            if (named) *named = 1;
            return m;
        }
        if (fd >= 0) close(fd);
    }
    /* read/write, no execute => NX on every page */
    if (mprotect(m, len, PROT_READ | PROT_WRITE) != 0) {
        munmap(m, len + guard);
        return NULL;
    }
    if (g_naming == NAME_PRCTL &&
        prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long) m, len,
              (unsigned long) kname) == 0 && named)
        *named = 1;
    return m;
}

/*
* Function: nx_unmap
*
* Description: Gives the mapping of an area back to the system (munmap of
*              maplen bytes).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          void *    -               IN/OUT
*       maplen     size_t    -               IN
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
static void nx_unmap(void *m, size_t maplen)
{
    munmap(m, maplen);
}
#endif

/*
* Function: hdr_sum
*
* Description: Keyed with the zone secret (a header from another zone or
*              another run does not verify) and with the block address (a
*              header copied or moved to another place does not verify). Each
*              field gets its own multiplier, so that swapping or offsetting
*              two fields does not cancel out.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    const           IN
*       b          char *    const           IN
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
static uint64_t hdr_sum(const zone *z, const char *b)
{
    const blkhdr *h = (const blkhdr *) b;
    return mix64((uint64_t) (uintptr_t) b ^ z->secret ^
                 ((uint64_t) (h->head & TAGGED_FLAGS) * 0x9E3779B97F4A7C15ULL) ^
                 ((uint64_t) h->zone << 32) ^ h->magic ^
                 (h->nbytes * 0xD6E8FEB86659FD93ULL));
}

/*
* Function: trailer_vals
*
* Description: trailer depends on address and requested size: a trailer copied
*              from a block of another size or position does not match
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       z          zone *       const           IN
*       b          char *       const           IN
*       n          uint64_t     -               IN
*       t          uint64_t[2]  -               OUT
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
static void trailer_vals(const zone *z, const char *b, uint64_t n, uint64_t t[2])
{
    t[0] = mix64((uint64_t) (uintptr_t) b ^ z->secret ^ 0x5452414C45522121ULL ^ n);
    t[1] = ~t[0] ^ (n << 1);
}

/*
* Function: set_tags
*
* Description: Writes the header fields and the trailer of the allocated block
*              at b of zone z for a request of n bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       nbytes     uint64_t  -               IN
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
static void set_tags(zone *z, char *b, uint64_t nbytes)
{
    blkhdr *h = (blkhdr *) b;
    uint64_t t[2];
    h->nbytes = nbytes;
    h->hcheck = hdr_sum(z, b);
    trailer_vals(z, b, nbytes, t);
    vrt$$move(b + z->hdr + nbytes, t, TRAILER_LEN);
}

/*
 * Order matters: magic, zone and checksum first; then nbytes is checked
 * against the block size BEFORE it is used to locate the trailer, so a
 * damaged size can never make us read outside the block. The comparison
 * is written without an addition on nbytes, so a huge value cannot wrap
 * around and pass.
 */
/*
* Function: tags_bad
*
* Description: 0 if the header and the trailer of the allocated block at b are
*              intact, 1 if the header is damaged, 2 if the trailer is.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    const           IN
*       b          char *    const           IN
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
static int tags_bad(const zone *z, const char *b)
{
    const blkhdr *h = (const blkhdr *) b;
    size_t bs = h->head & ~F_MASK;
    uint64_t t[2], have[2];
    if (h->magic != BLK_MAGIC || h->zone != z->id || !(h->head & F_CINUSE) ||
        h->hcheck != hdr_sum(z, b) || bs < z->hdr + TRAILER_LEN ||
        h->nbytes > bs - z->hdr - TRAILER_LEN)
        return 1;
    trailer_vals(z, b, h->nbytes, t);
    vrt$$move(have, b + z->hdr + h->nbytes, TRAILER_LEN);
    return (have[0] != t[0] || have[1] != t[1]) ? 2 : 0;
}

/*
* Function: report_bad
*
* Description: Damage is counted and remembered, never repaired: a repaired
*              block would hide the bug. CHK_ABORT (VRT_VM_CHECK=abort) stops
*              at the moment of detection, so the core dump shows the call that
*              found it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    const           IN
*       kind       int       -               IN
*
* Side effects: Ends the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void report_bad(zone *z, const char *b, int kind)
{
    z->bad_tags++;
    z->last_bad = (char *) b;
    if (z->check & CHK_ABORT) {
        fprintf(stderr, "%%VRT-F-BADTAGVAL, zone \"%s\": %s of block %p damaged\n",
                z->name, kind == 2 ? "trailer" : "header", (void *) (b + z->hdr));
        abort();
    }
}

/*
* Function: set_hdr
*
* Description: Writes the header of the block at b: the size of what lies in
*              front of the caller's bytes (head), the id of zone z and the
*              magic number that marks a live block.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       head       size_t    -               IN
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
static void set_hdr(zone *z, char *b, size_t head)
{
    blkhdr *h = (blkhdr *) b;
    h->head = head;
    h->zone = z->id;
    h->magic = BLK_MAGIC;
}

/*
* Function: link_free
*
* Description: Puts the free block at b at the head of zone z's list of free
*              blocks.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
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
static void link_free(zone *z, char *b)
{
    fblk *f = (fblk *) b;
    f->prev = NULL;
    f->next = z->free_head;
    if (z->free_head) z->free_head->prev = f;
    z->free_head = f;
}

/*
* Function: unlink_free
*
* Description: Takes the free block at b out of zone z's list of free blocks.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               OUT
*       b          char *    -               IN/OUT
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
static void unlink_free(zone *z, char *b)
{
    fblk *f = (fblk *) b;
    if (f->prev) f->prev->next = f->next;
    else z->free_head = f->next;
    if (f->next) f->next->prev = f->prev;
}

/*
* Function: block_size_for
*
* Description: QUICK_FIT rounds the request to multiples of the zone's block
*              size, so neighbouring sizes share one lookaside list (OpenVMS
*              semantics). The minimum block must be able to hold the free-list
*              node and footer once it is freed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       nbytes     uint64_t  -               IN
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
static size_t block_size_for(zone *z, uint64_t nbytes)
{
    size_t n = (size_t) nbytes;
    if (z->alg == LIB$K_VM_QUICK_FIT)
        n = VRT$ALIGN_UP(n, z->qsize);
    n = VRT$ALIGN_UP(n + z->hdr + TRAILER_LEN, z->align);
    if (n < z->minblk) n = z->minblk;
    return n;
}

/* ================================================================== */
/* areas                                                              */
/* ================================================================== */
/*
* Function: area_new
*
* Description: A new area is at least the extend size, so a zone grows in a few
*              large mappings (area_of() walks them linearly). With a
*              caller-supplied get_page routine (OpenVMS allows one) the
*              mapping is not ours: no guard page, no kernel name. The page
*              limit fails with ENOSPC, which the caller turns into
*              LIB$_PAGLIMEXC as on OpenVMS.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       need       size_t    -               IN
*
* Side effects: Calls z->get_page, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static area *area_new(zone *z, size_t need)
{
    size_t ps = pagesize();
    size_t ahdr = VRT$ALIGN_UP(sizeof(area), z->align);
    size_t want = ahdr + need + z->hdr;
    size_t bsz;
    char *m;
    area *a;
    int user = 0, named = 0;

    if (want < z->extend) want = z->extend;
    want = VRT$ALIGN_UP(want, ps);
    if (z->page_limit && z->mapped + want > z->page_limit) {
        errno = ENOSPC;
        return NULL;
    }
    if (z->get_page) {
        unsigned int np = (unsigned int) (want / PAGELET);
        void *b = NULL;
        if (!VRT$OK(z->get_page(&np, &b)) || !b) return NULL;
        m = (char *) b;
        user = 1;
    } else {
        m = (char *) nx_map(want, ps, z->kname, &named);   /* + guard */
        if (!m) return NULL;
    }
    a = (area *) m;
    a->map = m;
    a->len = want;
    a->maplen = user ? want : want + ps;
    a->user_pages = user;
    a->named = named;
    a->first = m + ahdr;
    bsz = (want - ahdr - z->hdr) & ~(z->align - 1);
    a->end = a->first + bsz;
    set_hdr(z, a->first, bsz | F_PINUSE);
    FOOT(a->first, bsz) = bsz;
    /* the sentinel at the end looks allocated: free() never merges past
     * the end of the area, and the verifier knows where the walk ends   */
    set_hdr(z, a->end, F_CINUSE);                     /* sentinel        */
    link_free(z, a->first);
    a->next = z->areas;
    z->areas = a;
    z->mapped += want;
    return a;
}

/*
* Function: area_release
*
* Description: Gives the memory of area a back: to the zone's free-page routine
*              for pages that routine supplied, to the system otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       a          area *    -               IN/OUT
*
* Side effects: Calls z->free_page, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void area_release(zone *z, area *a)
{
    if (a->user_pages) {
        unsigned int np = (unsigned int) (a->len / PAGELET);
        void *b = a->map;
        if (z->free_page) z->free_page(&np, &b);
    } else {
        nx_unmap(a->map, a->maplen);
    }
}

/*
* Function: area_of
*
* Description: Called before any header is read: a pointer that lies in no area
*              of this zone is rejected without touching the memory it points
*              to, so a wild pointer passed to LIB$FREE_VM returns
*              LIB$_BADBLOADR instead of faulting.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       p          char *    const           IN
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
static area *area_of(zone *z, const char *p)
{
    area *a;
    for (a = z->areas; a; a = a->next)
        if (p >= a->first && p < a->end) return a;
    return NULL;
}

/* ================================================================== */
/* first fit                                                          */
/* ================================================================== */
/*
* Function: ff_alloc
*
* Description: First fit as LIB$K_VM_FIRST_FIT on OpenVMS. A block is split
*              only if the remainder can still be a block of its own; otherwise
*              the caller gets the whole block. This wastes a few bytes but
*              never leaves fragments that no request can use.
*              LIB$M_VM_NO_EXTEND: no new area after the first one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       bs         size_t    -               IN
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
static char *ff_alloc(zone *z, size_t bs)
{
    for (;;) {
        fblk *f;
        for (f = z->free_head; f; f = f->next) {
            size_t fs = f->head & ~F_MASK;
            size_t pin = f->head & F_PINUSE;
            char *b = (char *) f;
            if (fs < bs) continue;
            unlink_free(z, b);
            if (fs - bs >= z->minblk) {
                char *r = b + bs;
                size_t rest = fs - bs;
                set_hdr(z, r, rest | F_PINUSE);
                FOOT(r, rest) = rest;
                link_free(z, r);
                set_hdr(z, b, bs | pin | F_CINUSE);
            } else {
                set_hdr(z, b, fs | pin | F_CINUSE);
                HEAD(b + fs) |= F_PINUSE;
            }
            return b;
        }
        if ((z->flags & LIB$M_VM_NO_EXTEND) && z->areas) return NULL;
        if (!area_new(z, bs)) return NULL;
    }
}

/*
* Function: ff_free
*
* Description: Immediate coalescing with both neighbours: two free blocks are
*              never adjacent. The verifier relies on this invariant (two
*              adjacent free blocks mean damage).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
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
static void ff_free(zone *z, char *b)
{
    size_t sz = BSIZE(b);
    size_t pin = HEAD(b) & F_PINUSE;
    char *n = b + sz;

    if (!(HEAD(n) & F_CINUSE)) {                       /* merge next     */
        unlink_free(z, n);
        sz += BSIZE(n);
    }
    if (!pin) {                                        /* merge previous */
        size_t psz = *(size_t *) (b - sizeof(size_t));
        char *p = b - psz;
        unlink_free(z, p);
        sz += psz;
        pin = HEAD(p) & F_PINUSE;
        b = p;
    }
    set_hdr(z, b, sz | pin);
    FOOT(b, sz) = sz;
    HEAD(b + sz) &= ~F_PINUSE;
    link_free(z, b);
}

/* ================================================================== */
/* lookaside lists                                                    */
/* ================================================================== */
/*
* Function: la_find
*
* Description: Lookaside lists trade memory for speed, as on OpenVMS: a parked
*              block is reused for the same size in O(1) and never merges.
*                QUICK_FIT:  one list per multiple of the block size, 1..alg_arg.
*                FREQ_SIZES: the first alg_arg distinct block sizes seen get a list.
*                FIXED:      one list. A block can be a little larger than the fixed
*                            size (ff_alloc() hands out a whole free block when the
*                            rest would be too small to split off); it serves every
*                            request just as well, so it goes to the same list.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       bs         size_t    -               IN
*       create     int       -               IN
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
static lalist *la_find(zone *z, size_t bs, int create)
{
    int i;
    if (z->alg == LIB$K_VM_FIRST_FIT) return NULL;
    if (z->alg == LIB$K_VM_FIXED) return bs >= z->fixed_bs ? &z->la[0] : NULL;
    if (z->alg == LIB$K_VM_QUICK_FIT) {
        size_t k = (bs - z->hdr - TRAILER_LEN) / z->qsize;  /* 1..alg_arg */
        if (k < 1 || k > (size_t) z->alg_arg) return NULL;
        if (!z->la[k - 1].bsize) z->la[k - 1].bsize = bs;
        return z->la[k - 1].bsize == bs ? &z->la[k - 1] : NULL;
    }
    for (i = 0; i < z->nla; i++)
        if (z->la[i].bsize == bs) return &z->la[i];
    if (create && z->nla < z->alg_arg && z->nla < MAX_LISTS) {
        z->la[z->nla].bsize = bs;
        return &z->la[z->nla++];
    }
    return NULL;
}

/* ================================================================== */
/* zone registry                                                      */
/* ================================================================== */
static zone *zone_get(const unsigned int *zone_id, unsigned int *status);

static unsigned int g_default_zone;
static vrt$$once_t g_default_once = VRT$ONCE_INIT;

/*
* Function: default_zone_init
*
* Description: Zone id 0 means the default zone, as on OpenVMS. It is created
*              on first use: a program that never calls LIB$GET_VM with zone 0
*              never maps it.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_default_zone.
*               Through lib$create_vm_zone: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and g_zones; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void default_zone_init(void)
{
    int alg = LIB$K_VM_QUICK_FIT, arg = 32;
    unsigned int ext = 128;
    $DESCRIPTOR(name, "DEFAULT_ZONE");
    lib$create_vm_zone(&g_default_zone, &alg, &arg, NULL, &ext, NULL, NULL,
                       NULL, NULL, NULL, &name, NULL, NULL);
}

/*
* Function: zone_get
*
* Description: The registry lock is held only for the lookup. Deleting a zone
*              while another thread still uses it is the caller's error, as on
*              OpenVMS; the registry only guarantees that a deleted id is not
*              found again.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*       status     unsigned int *  -               OUT
*
* Side effects: Changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static zone *zone_get(const unsigned int *zone_id, unsigned int *status)
{
    unsigned int id = zone_id ? *zone_id : 0;
    zone *z = NULL;

    if (id == 0) {
        vrt$$once(&g_default_once, default_zone_init);
        id = g_default_zone;
    }
    vrt$$mutex_lock(&g_reg);
    if (id >= 1 && id <= MAX_ZONES) z = g_zones[id];
    vrt$$mutex_unlock(&g_reg);
    if (!z && status) *status = LIB$_BADZONE;
    return z;
}

/*
* Function: desc_text
*
* Description: The string that d describes as a C string in out (n bytes of
*              room, the text cut to n - 1 bytes), for the zone name the system
*              sees; an empty string if d is NULL or not a string STR$ can
*              read.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       out        char *            -               IN/OUT
*       n          size_t            -               IN
*
* Side effects: Through str$analyze_sdesc: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor STR$ does not read ends the process (was: no text)
*
* Copyright: (C) Bruli, 2026
*
*/
static void desc_text(const struct dsc$descriptor *d, char *out, size_t n)
{
    unsigned short len = 0;
    char *p = NULL;
    /* no descriptor: no text. One that is no string STR$ reads ends the
     * process in STR$ANALYZE_SDESC (vrt$routines.h, "program errors"). */
    if (d) (void) str$analyze_sdesc(d, &len, &p);
    if (len >= n) len = (unsigned short) (n - 1);
    if (len) vrt$$move(out, p, len);
    out[len] = '\0';
}

/*
* Function: lib$create_vm_zone
*
* Description: LIB$CREATE_VM_ZONE: creates a zone with the given algorithm
*              (first fit, quick fit, frequent sizes, fixed size), flags,
*              sizes, alignment, page limit, name and page routines - each
*              argument optional, with OpenVMS's defaults - and returns its id
*              in zone_id. The zone's checking level comes from VRT_VM_CHECK.
*              SS$_NORMAL; LIB$_WRONUMARG without zone_id, LIB$_INVARG for an
*              algorithm argument, a flag combination, an alignment or a pair
*              of page routines that do not fit together, LIB$_INSVIRMEM when
*              the zone cannot be made.
*
* Parameters:
*
*       Parameter            Datatype          const/volatile  Input/Output/Both
*       zone_id              unsigned int *    -               OUT
*       algorithm            int *             const           IN
*       algorithm_argument   int *             const           IN
*       flags                unsigned int *    const           IN
*       extend_size          unsigned int *    const           IN
*       initial_size         unsigned int *    const           IN
*       block_size           unsigned int *    const           IN
*       alignment            unsigned int *    const           IN
*       page_limit           unsigned int *    const           IN
*       smallest_block_size  unsigned int *    const           IN
*       zone_name            dsc$descriptor *  const           IN
*       get_page             lib$vm_page_rtn   -               IN
*       free_page            lib$vm_page_rtn   -               IN
*
* Side effects: Changes g_reg and g_zones.
*               Through desc_text: changes g_default_once, g_fatal_entered and
*               g_strzone_once; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       A guard page behind the control block
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$create_vm_zone(unsigned int *zone_id,
                                const int *algorithm,
                                const int *algorithm_argument,
                                const unsigned int *flags,
                                const unsigned int *extend_size,
                                const unsigned int *initial_size,
                                const unsigned int *block_size,
                                const unsigned int *alignment,
                                const unsigned int *page_limit,
                                const unsigned int *smallest_block_size,
                                const struct dsc$descriptor *zone_name,
                                lib$vm_page_rtn get_page,
                                lib$vm_page_rtn free_page)
{
    int alg = algorithm ? *algorithm : LIB$K_VM_FIRST_FIT;
    int arg = algorithm_argument ? *algorithm_argument : 0;
    unsigned int fl = flags ? *flags : 0;
    size_t align = alignment ? *alignment : 16;
    size_t qs = block_size ? *block_size : 16;
    size_t ctl_len;
    char name[ZNAME_MAX + 1], kname[81];
    zone *z;
    unsigned int id;

    /* smallest_block_size is accepted and ignored: header and trailer already
     * set the minimum block. Alignment is at least 16 bytes, the guarantee of
     * malloc on x86_64 (long double, SSE), so code ported to zones keeps the
     * alignment it had. */
    (void) smallest_block_size;
    if (!zone_id) return LIB$_WRONUMARG;
    if (alg < LIB$K_VM_FIRST_FIT || alg > LIB$K_VM_FIXED) return LIB$_INVARG;
    if (alg == LIB$K_VM_QUICK_FIT && (arg < 1 || arg > 128)) return LIB$_INVARG;
    if (alg == LIB$K_VM_FREQ_SIZES && (arg < 1 || arg > 16)) return LIB$_INVARG;
    if (alg == LIB$K_VM_FIXED && arg < 1) return LIB$_INVARG;
    if ((fl & LIB$M_VM_GET_FILL0) && (fl & LIB$M_VM_GET_FILL1)) return LIB$_INVARG;
    if ((fl & LIB$M_VM_FREE_FILL0) && (fl & LIB$M_VM_FREE_FILL1)) return LIB$_INVARG;
    if (align == 0 || (align & (align - 1)) || align > 65536) return LIB$_INVARG;
    if (align < 16) align = 16;
    if (qs == 0) return LIB$_INVARG;
    qs = VRT$ALIGN_UP(qs, 16);
    if ((get_page == NULL) != (free_page == NULL)) return LIB$_INVARG;

    ctl_len = VRT$ALIGN_UP(sizeof(zone), pagesize());
    desc_text(zone_name, name, sizeof name);

    vrt$$mutex_lock(&g_reg);
    for (id = 1; id <= MAX_ZONES && g_zones[id]; id++)
        ;
    if (id > MAX_ZONES) {
        vrt$$mutex_unlock(&g_reg);
        return LIB$_INSVIRMEM;
    }
    if (!name[0]) snprintf(name, sizeof name, "ZONE_%u", id);
    make_kname(kname, name);
    {
        /* "<kname, at most 70 bytes>:CTL" - assembled with MOVC, not snprintf:
         * this is a string copy, and every string copy goes through MOVC5 */
        char ckname[81];
        size_t kl = vrt$$strlen(kname);
        if (kl > 70) kl = 70;
        vrt$$move(ckname, kname, kl);
        vrt$$move(ckname + kl, ":CTL", 5);       /* 5: including the NUL */
        /* a guard behind the control block too: like every other mapping
         * of ours, it is followed by a page nothing may touch */
        z = (zone *) nx_map(ctl_len, pagesize(), ckname, NULL);
    }
    if (!z) {
        vrt$$mutex_unlock(&g_reg);
        return LIB$_INSVIRMEM;
    }
    vrt$$fill(z, 0, sizeof *z);
    z->ctl_len = ctl_len;
    z->id = id;
    vrt$$move(z->name, name, vrt$$strlen(name) + 1);
    vrt$$move(z->kname, kname, vrt$$strlen(kname) + 1);
    z->alg = alg;
    z->alg_arg = arg;
    z->flags = fl;
    z->align = align;
    z->hdr = align > HDR_MIN ? align : HDR_MIN;
    z->minblk = VRT$ALIGN_UP(z->hdr + TRAILER_LEN, align);
    if (z->minblk < VRT$ALIGN_UP(sizeof(fblk) + sizeof(size_t), align))
        z->minblk = VRT$ALIGN_UP(sizeof(fblk) + sizeof(size_t), align);
    /* GRND_NONBLOCK: a process must not stall at start-up for this key. If
     * no entropy is available yet (very early boot) or getrandom() is
     * missing or filtered, address and time still make the key differ
     * between zones and runs, which is what damage detection needs.
     * Windows: BCryptGenRandom with the system-preferred RNG, which does
     * not block either; the same fallback applies if it fails. */
#ifdef _WIN32
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR) &z->secret, (ULONG) sizeof z->secret,
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        z->secret = mix64((uint64_t) (uintptr_t) z ^ (uint64_t) time(NULL));
#else
    if (getrandom(&z->secret, sizeof z->secret, GRND_NONBLOCK) != (ssize_t) sizeof z->secret)
        z->secret = mix64((uint64_t) (uintptr_t) z ^ (uint64_t) time(NULL));
#endif
    {
        const char *c = getenv("VRT_VM_CHECK");
        if (c && vrt$$contains(c, "full")) z->check |= CHK_FULL;
        if (c && vrt$$contains(c, "abort")) z->check |= CHK_ABORT;
    }
    z->qsize = qs;
    z->extend = (size_t) (extend_size && *extend_size ? *extend_size : 16) * PAGELET;
    z->initial = (size_t) (initial_size ? *initial_size : 0) * PAGELET;
    z->page_limit = (size_t) (page_limit ? *page_limit : 0) * PAGELET;
    z->get_page = get_page;
    z->free_page = free_page;
    vrt$$mutex_init(&z->mtx);
    if (alg == LIB$K_VM_FIXED) {
        z->fixed_bs = block_size_for(z, (uint64_t) arg);
        z->la[0].bsize = z->fixed_bs;
        z->nla = 1;
    }
    g_zones[id] = z;
    vrt$$mutex_unlock(&g_reg);

    /* area_new() adds area header and sentinel to what it is asked for;
     * asking for a little less keeps the first mapping at about
     * initial_size instead of one page more */
    if (z->initial) {
        vrt$$mutex_lock(&z->mtx);
        area_new(z, z->initial > z->hdr * 4 ? z->initial - z->hdr * 4 : z->hdr);
        vrt$$mutex_unlock(&z->mtx);
    }
    *zone_id = id;
    return SS$_NORMAL;
}

/*
* Function: zone_clear
*
* Description: Gives every area of zone z back and makes the zone empty: no
*              free list, no lookaside lists, nothing mapped or in use. The
*              zone itself stays.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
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
static void zone_clear(zone *z)
{
    area *a = z->areas, *n;
    while (a) {
        n = a->next;
        area_release(z, a);
        a = n;
    }
    z->areas = NULL;
    z->free_head = NULL;
    if (z->alg == LIB$K_VM_FIXED) {
        z->la[0].head = NULL;
        z->la[0].count = 0;
    } else {
        vrt$$fill(z->la, 0, sizeof z->la);
        z->nla = 0;
    }
    z->mapped = z->inuse_bytes = z->inuse_blocks = 0;
}

/*
* Function: lib$delete_vm_zone
*
* Description: The zone leaves the registry first, so no new call can find it;
*              then its areas are released under its own mutex.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Changes g_reg and g_zones.
*               Through zone_get: changes g_default_once.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Unmaps the control block's guard page too
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$delete_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z;
    if (!zone_id || *zone_id == 0) return LIB$_BADZONE;
    z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&g_reg);
    g_zones[z->id] = NULL;
    vrt$$mutex_unlock(&g_reg);
    vrt$$mutex_lock(&z->mtx);
    zone_clear(z);
    vrt$$mutex_unlock(&z->mtx);
    vrt$$mutex_destroy(&z->mtx);
    nx_unmap(z, z->ctl_len + pagesize());              /* + guard */
    return SS$_NORMAL;
}

/*
* Function: lib$reset_vm_zone
*
* Description: LIB$RESET_VM_ZONE: frees every block of the zone at once and
*              gives its areas back; a zone with an initial size gets a fresh
*              initial area. SS$_NORMAL, or the status for an unknown zone id.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$reset_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    zone_clear(z);
    if (z->initial) area_new(z, z->initial > z->hdr * 4 ? z->initial - z->hdr * 4 : z->hdr);
    vrt$$mutex_unlock(&z->mtx);
    return SS$_NORMAL;
}

/* ================================================================== */
/* allocation                                                         */
/* ================================================================== */
static unsigned int verify_locked(zone *z);

/*
 * Checking the neighbours on every get and free catches an overrun close
 * to the call that caused it: an overflow of block A damages the header of
 * the block after A, which is checked when either is used. The free
 * predecessor is checked because ff_free() would merge with it: a damaged
 * footer would otherwise make us merge with a wrong address.
 */
/*
* Function: neighbours_ok
*
* Description: neighbours of block b: next allocated block must be intact, a
*              free predecessor must carry a valid header and footer
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: Through report_bad: may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int neighbours_ok(zone *z, char *b)
{
    char *n = b + BSIZE(b);
    area *a = area_of(z, b);
    int k;
    if (!a) return LIB$_BADBLOADR;
    if (n < a->end && (HEAD(n) & F_CINUSE) && !(HEAD(n) & F_LOOKASIDE) &&
        (k = tags_bad(z, n)) != 0) {
        report_bad(z, n, k);
        return LIB$_BADTAGVAL;
    }
    if (!(HEAD(b) & F_PINUSE)) {
        size_t psz = *(size_t *) (b - sizeof(size_t));
        char *pb = b - psz;
        if (pb < a->first || ((blkhdr *) pb)->magic != BLK_MAGIC ||
            BSIZE(pb) != psz || (HEAD(pb) & F_CINUSE)) {
            report_bad(z, pb, 1);
            return LIB$_BADTAGVAL;
        }
    }
    return SS$_NORMAL;
}

/*
 * The lookaside link is stored in the header (offset 16, the nbytes slot,
 * unused while the block is parked), not in the data: the free fill
 * pattern stays intact, and a write into a freed block's data cannot
 * redirect the list.
 */
/*
* Function: release_block
*
* Description: give a block back (lookaside or first fit); z->mtx held
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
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
static void release_block(zone *z, char *b)
{
    lalist *l = la_find(z, BSIZE(b), 1);
    if (l) {
        HEAD(b) |= F_LOOKASIDE;
        *(char **) (b + 16) = l->head;
        l->head = b;
        l->count++;
    } else {
        ff_free(z, b);
    }
}

/*
* Function: get_common
*
* Description: The common part of LIB$GET_VM and LIB$GET_VM_64: a block of
*              nbytes in the zone (the default zone for no zone id), its
*              address stored at base. The size is checked before any size
*              arithmetic (at most 2^46 bytes, and the fixed size of a
*              fixed-size zone); with full checking the zone is verified first.
*              The block comes from a lookaside list where one has it, from the
*              free list or a new area otherwise, and gets its header and
*              trailer. SS$_NORMAL or the failure status (LIB$_BADBLOSIZ,
*              LIB$_INSVIRMEM, the verification's).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       nbytes     uint64_t        -               IN
*       base       void *          -               IN/OUT
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through neighbours_ok, report_bad, verify_locked, zone_get:
*               changes g_default_once and g_reg; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int get_common(uint64_t nbytes, void *base,
                               const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    size_t bs;
    char *b = NULL;
    lalist *l;

    if (!z) return st;
    /* 2^46 (64 TiB) caps the size before any size arithmetic, so the block
     * size computation cannot overflow */
    if (nbytes == 0 || nbytes > ((uint64_t) 1 << 46)) return LIB$_BADBLOSIZ;
    if (z->alg == LIB$K_VM_FIXED && nbytes > (uint64_t) z->alg_arg)
        return LIB$_BADBLOSIZ;
    vrt$$mutex_lock(&z->mtx);
    if ((z->check & CHK_FULL) && !VRT$OK(st = verify_locked(z))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    bs = z->alg == LIB$K_VM_FIXED ? z->fixed_bs : block_size_for(z, nbytes);
    l = la_find(z, bs, 0);
    if (l && l->head) {
        b = l->head;
        /* check the parked block before following its link: a damaged list
         * entry must not route the allocator to an arbitrary address. The
         * area test comes first, so a wild link is refused without reading
         * the memory it points to */
        if (((uintptr_t) b & (z->align - 1)) || !area_of(z, b) ||
            ((blkhdr *) b)->magic != BLK_MAGIC || !(HEAD(b) & F_LOOKASIDE)) {
            report_bad(z, b, 1);
            vrt$$mutex_unlock(&z->mtx);
            return LIB$_BADTAGVAL;
        }
        l->head = *(char **) (b + 16);
        l->count--;
        HEAD(b) &= ~F_LOOKASIDE;
    } else {
        errno = 0;
        b = ff_alloc(z, bs);
    }
    if (!b) {
        vrt$$mutex_unlock(&z->mtx);
        return (z->page_limit && errno == ENOSPC) ? LIB$_PAGLIMEXC
                                                  : LIB$_INSVIRMEM;
    }
    /* never hand out a block next to damage: put it back and report */
    if (!VRT$OK(st = neighbours_ok(z, b))) {
        release_block(z, b);
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    set_tags(z, b, nbytes);
    z->gets++;
    z->inuse_blocks++;
    z->inuse_bytes += BSIZE(b);
    vrt$$mutex_unlock(&z->mtx);
    /* the fill runs after the unlock: it can be large and touches only the
     * caller's new block */
    if (z->flags & LIB$M_VM_GET_FILL0) vrt$$fill(b + z->hdr, 0, (size_t) nbytes);
    else if (z->flags & LIB$M_VM_GET_FILL1) vrt$$fill(b + z->hdr, 0xFF, (size_t) nbytes);
    *(void **) base = b + z->hdr;
    return SS$_NORMAL;
}

/*
 * Alignment and area membership are checked before the header is read (a
 * wild pointer must not fault). A parked or free block yields
 * LIB$_MEMALRFRE: double free is reported, not executed.
 */
/*
* Function: block_of
*
* Description: locate and validate an allocated block; z->mtx held
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       p          char *    const           IN
*       pb         char **   -               OUT
*
* Side effects: Through report_bad: may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int block_of(zone *z, const char *p, char **pb)
{
    char *b;
    int k;
    if (!p) return LIB$_BADBLOADR;
    b = (char *) p - z->hdr;
    if (((uintptr_t) p & (z->align - 1)) || !area_of(z, b) ||
        ((blkhdr *) b)->magic != BLK_MAGIC || ((blkhdr *) b)->zone != z->id)
        return LIB$_BADBLOADR;
    if (!(HEAD(b) & F_CINUSE) || (HEAD(b) & F_LOOKASIDE)) return LIB$_MEMALRFRE;
    if ((k = tags_bad(z, b)) != 0) {
        report_bad(z, b, k);
        return LIB$_BADTAGVAL;
    }
    *pb = b;
    return SS$_NORMAL;
}

/*
* Function: free_common
*
* Description: The common part of LIB$FREE_VM and LIB$FREE_VM_64: gives the
*              block at base back to its zone. The block's header, trailer,
*              zone and size are checked against nbytes and zone_id first - a
*              block that does not match is refused, not freed - and with full
*              checking the whole zone is verified. SS$_NORMAL, or
*              LIB$_BADBLOADR, LIB$_BADBLOSIZ, LIB$_WRONUMARG or the
*              verification's status.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       nbytes     uint64_t        -               IN
*       base       void *          const           IN
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through block_of, neighbours_ok, verify_locked, zone_get:
*               changes g_default_once and g_reg; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int free_common(uint64_t nbytes, const void *base,
                                const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    char *b = NULL;
    size_t bs;

    if (!z) return st;
    if (!base) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&z->mtx);
    if ((z->check & CHK_FULL) && !VRT$OK(st = verify_locked(z))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    if (!VRT$OK(st = block_of(z, *(char * const *) base, &b)) ||
        !VRT$OK(st = neighbours_ok(z, b))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    /* as on OpenVMS, the size given to LIB$FREE_VM must be the size that was
     * allocated; 0 (or no argument) skips the comparison for callers that do
     * not know it */
    if (nbytes && nbytes != ((blkhdr *) b)->nbytes) {
        vrt$$mutex_unlock(&z->mtx);
        return LIB$_BADBLOSIZ;
    }
    bs = BSIZE(b);
    /* the free fill covers the whole block including the old trailer, and the
     * checksum is cleared: a freed block can never verify as allocated again,
     * so use after free and double free are detected */
    if (z->flags & LIB$M_VM_FREE_FILL0) vrt$$fill(b + z->hdr, 0, bs - z->hdr);
    else if (z->flags & LIB$M_VM_FREE_FILL1) vrt$$fill(b + z->hdr, 0xFF, bs - z->hdr);
    ((blkhdr *) b)->nbytes = 0;
    ((blkhdr *) b)->hcheck = 0;
    z->frees++;
    z->inuse_blocks--;
    z->inuse_bytes -= bs;
    release_block(z, b);
    vrt$$mutex_unlock(&z->mtx);
    return SS$_NORMAL;
}

/*
* Function: check_common
*
* Description: The common part of VRT$VM_CHECK and vrt$$zcheck_len: verifies
*              the header and the trailer of the allocated block whose address
*              is stored at base_address, and its neighbours, under the zone's
*              lock; with nbytes not 0 also that the block was allocated with
*              exactly nbytes bytes (LIB$_BADBLOSIZ otherwise).
*
* Parameters:
*
*       Parameter     Datatype        const/volatile  Input/Output/Both
*       base_address  void *          const           IN
*       zone_id       unsigned int *  const           IN
*       nbytes        uint64_t        -               IN
*
* Side effects: Through block_of, neighbours_ok, zone_get: changes
*               g_default_once and g_reg; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Taken out of vrt$vm_check, size comparison added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int check_common(const void *base_address, const unsigned int *zone_id, uint64_t nbytes)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    char *b;
    if (!z) return st;
    if (!base_address) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&z->mtx);
    st = block_of(z, *(char * const *) base_address, &b);
    if (VRT$OK(st)) st = neighbours_ok(z, b);
    /* A descriptor whose length is larger than its block would let a reader
     * run past the block, and the trailer check would not notice: the
     * trailer lies where the block ends, not where the descriptor says. So
     * a caller that knows the length a block must have (STR$, for a class D
     * string: its length is the size it was allocated with) has it compared
     * with what the header recorded. */
    if (VRT$OK(st) && nbytes && nbytes != ((blkhdr *) b)->nbytes) st = LIB$_BADBLOSIZ;
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/*
* Function: vrt$vm_check
*
* Description: Verify header and trailer of one allocated block (base_address
*              is the address of the pointer, as for LIB$FREE_VM).
*              LIB$_BADTAGVAL if the block or a neighbour is damaged.
*
* Parameters:
*
*       Parameter     Datatype        const/volatile  Input/Output/Both
*       base_address  void *          const           IN
*       zone_id       unsigned int *  const           IN
*
* Side effects: Through check_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Body moved to check_common
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$vm_check(const void *base_address, const unsigned int *zone_id)
{
    return check_common(base_address, zone_id, 0);
}

/*
* Function: vrt$$zcheck
*
* Description: Checks the header and the trailer of the block p of zone zone_id
*              (vrt$vm_check). SS$_NORMAL or the damage found.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        const           IN
*
* Side effects: Through vrt$vm_check: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$zcheck(unsigned int zone_id, const void *p)
{
    return vrt$vm_check(&p, &zone_id);
}

/*
* Function: vrt$$zcheck_len
*
* Description: Checks the header and the trailer of the block p of zone zone_id
*              and that it was allocated with exactly n bytes. SS$_NORMAL,
*              LIB$_BADBLOSIZ for another size, or the damage found.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        const           IN
*       n          uint64_t      -               IN
*
* Side effects: Through check_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New: the length of a class D string is checked
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$zcheck_len(unsigned int zone_id, const void *p, uint64_t n)
{
    /* n of 0 would mean "do not compare" to check_common; a class D string
     * of length 0 has no block, so a block asked about here is never 0 */
    if (n == 0) return LIB$_BADBLOSIZ;
    return check_common(&p, &zone_id, n);
}

/*
* Function: lib$get_vm
*
* Description: LIB$GET_VM: a block of *number_of_bytes bytes in the zone
*              *zone_id (the default zone if none), its address stored at
*              base_address - the address of a pointer, as on OpenVMS (see
*              get_common).
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  int *           const           IN
*       base_address     void *          -               IN/OUT
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through get_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$get_vm(const int *number_of_bytes, void *base_address,
                        const unsigned int *zone_id)
{
    if (!number_of_bytes || !base_address) return LIB$_WRONUMARG;
    if (*number_of_bytes <= 0) return LIB$_BADBLOSIZ;
    return get_common((uint64_t) *number_of_bytes, base_address, zone_id);
}

/*
* Function: lib$free_vm
*
* Description: LIB$FREE_VM: gives the block whose address is stored at
*              base_address back to the zone *zone_id; the size must be the one
*              it was allocated with (see free_common).
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  int *           const           IN
*       base_address     void *          const           IN
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through free_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$free_vm(const int *number_of_bytes, const void *base_address,
                         const unsigned int *zone_id)
{
    if (number_of_bytes && *number_of_bytes < 0) return LIB$_BADBLOSIZ;
    return free_common(number_of_bytes ? (uint64_t) *number_of_bytes : 0,
                       base_address, zone_id);
}

/*
* Function: lib$get_vm_64
*
* Description: LIB$GET_VM_64: as LIB$GET_VM, with a quadword size.
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  uint64_t *      const           IN
*       base_address     void *          -               IN/OUT
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through get_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$get_vm_64(const uint64_t *number_of_bytes, void *base_address,
                           const unsigned int *zone_id)
{
    if (!number_of_bytes || !base_address) return LIB$_WRONUMARG;
    return get_common(*number_of_bytes, base_address, zone_id);
}

/*
* Function: lib$free_vm_64
*
* Description: LIB$FREE_VM_64: as LIB$FREE_VM, with a quadword size.
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  uint64_t *      const           IN
*       base_address     void *          const           IN
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through free_common: changes g_default_once and g_reg; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$free_vm_64(const uint64_t *number_of_bytes,
                            const void *base_address,
                            const unsigned int *zone_id)
{
    return free_common(number_of_bytes ? *number_of_bytes : 0, base_address,
                       zone_id);
}

/* ================================================================== */
/* page allocation (LIB$GET_VM_PAGE)                                  */
/* ================================================================== */
/*
 * LIB$GET_VM_PAGE mappings are recorded, so LIB$FREE_VM_PAGE unmaps only
 * what it handed out, with the same length (an munmap of a caller-supplied
 * range could remove foreign mappings). If the table is full the pages are
 * still returned but cannot be freed: a leak, never an unmap of the wrong
 * range.
 */
#define MAX_PAGEMAPS 4096
static struct { char *p; size_t len; } g_pages[MAX_PAGEMAPS];
static vrt$$mutex g_pmtx = VRT$MUTEX_INITIALIZER;

/*
* Function: lib$get_vm_page
*
* Description: LIB$GET_VM_PAGE: *number_of_pagelets pagelets (512 bytes each,
*              rounded up to whole pages) in a mapping of their own, not
*              executable, named VMS:LIB_VM_PAGE and followed by a guard page,
*              their address stored at base_address. LIB$_WRONUMARG,
*              LIB$_BADBLOSIZ for 0 pagelets, LIB$_INSVIRMEM.
*
* Parameters:
*
*       Parameter           Datatype        const/volatile  Input/Output/Both
*       number_of_pagelets  unsigned int *  const           IN
*       base_address        void *          -               IN/OUT
*
* Side effects: Changes g_pages and g_pmtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       A guard page behind the pages
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$get_vm_page(const unsigned int *number_of_pagelets,
                             void *base_address)
{
    size_t len;
    char *m;
    int i;
    if (!number_of_pagelets || !base_address) return LIB$_WRONUMARG;
    if (*number_of_pagelets == 0) return LIB$_BADBLOSIZ;
    len = VRT$ALIGN_UP((size_t) *number_of_pagelets * PAGELET, pagesize());
    /* the pages end exactly at the guard: a caller that writes past the
     * pagelets it asked for (beyond the rounding to whole pages) faults at
     * once instead of writing into whatever the system mapped next */
    m = (char *) nx_map(len, pagesize(), "VMS:LIB_VM_PAGE", NULL);
    if (!m) return LIB$_INSVIRMEM;
    vrt$$mutex_lock(&g_pmtx);
    for (i = 0; i < MAX_PAGEMAPS && g_pages[i].p; i++)
        ;
    if (i < MAX_PAGEMAPS) {
        g_pages[i].p = m;
        g_pages[i].len = len;
    }
    vrt$$mutex_unlock(&g_pmtx);
    *(void **) base_address = m;
    return SS$_NORMAL;
}

/*
* Function: lib$free_vm_page
*
* Description: LIB$FREE_VM_PAGE: gives back the pagelets that LIB$GET_VM_PAGE
*              stored at base_address; the count must be the one they were
*              allocated with (LIB$_BADBLOADR otherwise).
*
* Parameters:
*
*       Parameter           Datatype        const/volatile  Input/Output/Both
*       number_of_pagelets  unsigned int *  const           IN
*       base_address        void *          const           IN
*
* Side effects: Changes g_pages and g_pmtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Unmaps the guard page too
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$free_vm_page(const unsigned int *number_of_pagelets,
                              const void *base_address)
{
    char *p;
    size_t len;
    int i;
    if (!number_of_pagelets || !base_address) return LIB$_WRONUMARG;
    p = *(char * const *) base_address;
    len = VRT$ALIGN_UP((size_t) *number_of_pagelets * PAGELET, pagesize());
    vrt$$mutex_lock(&g_pmtx);
    for (i = 0; i < MAX_PAGEMAPS; i++)
        if (g_pages[i].p == p) break;
    if (i == MAX_PAGEMAPS || g_pages[i].len != len) {
        vrt$$mutex_unlock(&g_pmtx);
        return LIB$_BADBLOADR;
    }
    g_pages[i].p = NULL;
    vrt$$mutex_unlock(&g_pmtx);
    nx_unmap(p, len + pagesize());                     /* + guard */
    return SS$_NORMAL;
}

/* ================================================================== */
/* verify, find, show, statistics                                     */
/* ================================================================== */
/*
* Function: verify_locked
*
* Description: Invariants of a zone, checked area by area:
*                every block: magic, zone id, size >= minimum, aligned, inside the area;
*                PINUSE matches the state of the previous block;
*                no two adjacent free blocks (coalescing is immediate);
*                a free block's footer equals its size;
*                the walk ends exactly at the sentinel;
*                the free list holds as many blocks as the walk found, all in the zone;
*                lookaside lists hold parked blocks of their size, counts match;
*                the number of allocated blocks matches the statistics.
*              Broken structure returns LIB$_BADZONE (the zone cannot be
*              trusted any more); intact structure with damaged tags returns
*              LIB$_BADTAGVAL (some block was overrun). The list walks check
*              every entry against the areas before reading it and stop after
*              as many entries as the area walk found blocks, so a damaged link
*              can neither fault nor loop.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*
* Side effects: Through report_bad: may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int verify_locked(zone *z)
{
    unsigned int st = SS$_NORMAL, tag = SS$_NORMAL;
    area *a;
    fblk *f;
    uint64_t nfree_walk = 0, nfree_list = 0, inuse = 0, nblocks = 0;
    int i, k;

    for (a = z->areas; a && VRT$OK(st); a = a->next) {
        char *b = a->first;
        int prev_inuse = 1;
        while (b < a->end) {
            size_t sz = BSIZE(b);
            int inuse_b = (HEAD(b) & F_CINUSE) != 0;
            if (((blkhdr *) b)->magic != BLK_MAGIC || ((blkhdr *) b)->zone != z->id ||
                sz < z->minblk || (sz & (z->align - 1)) || b + sz > a->end ||
                (((HEAD(b) & F_PINUSE) != 0) != prev_inuse) ||
                (!inuse_b && !prev_inuse) ||
                (!inuse_b && FOOT(b, sz) != sz)) {
                report_bad(z, b, 1);
                st = LIB$_BADZONE;
                break;
            }
            if (inuse_b && !(HEAD(b) & F_LOOKASIDE)) {
                inuse++;
                if ((k = tags_bad(z, b)) != 0) {
                    report_bad(z, b, k);
                    tag = LIB$_BADTAGVAL;
                }
            }
            if (!inuse_b) nfree_walk++;
            nblocks++;
            prev_inuse = inuse_b;
            b += sz;
        }
        if (VRT$OK(st) && (b != a->end || !(HEAD(a->end) & F_CINUSE)))
            st = LIB$_BADZONE;
    }
    for (f = z->free_head; f && VRT$OK(st); f = f->next) {
        if (!area_of(z, (char *) f) || (f->head & F_CINUSE) || ++nfree_list > nblocks)
            st = LIB$_BADZONE;
    }
    for (i = 0; i < MAX_LISTS && VRT$OK(st); i++) {
        char *b;
        uint64_t n = 0;
        for (b = z->la[i].head; b; b = *(char **) (b + 16)) {
            if (!area_of(z, b) || !(HEAD(b) & F_LOOKASIDE) ||
                BSIZE(b) < z->la[i].bsize || ++n > nblocks) {
                st = LIB$_BADZONE;
                break;
            }
        }
        if (n != z->la[i].count) st = LIB$_BADZONE;
    }
    if (VRT$OK(st) && (nfree_walk != nfree_list || inuse != z->inuse_blocks))
        st = LIB$_BADZONE;
    return VRT$OK(st) ? tag : st;
}

/*
* Function: lib$verify_vm_zone
*
* Description: LIB$VERIFY_VM_ZONE: checks every block of the zone (headers,
*              trailers, free lists) under the zone's lock. SS$_NORMAL, or the
*              status of the first damage found or of an unknown zone id.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through verify_locked, zone_get: changes g_default_once and
*               g_reg; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$verify_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    st = verify_locked(z);
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/*
* Function: lib$find_vm_zone
*
* Description: LIB$FIND_VM_ZONE: the next zone after the one context names (0
*              to start): its id into zone_id and context. LIB$_NOTFOU (context
*              reset to 0) when there is none, LIB$_WRONUMARG for a missing
*              argument.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       context    unsigned int *  -               IN/OUT
*       zone_id    unsigned int *  -               OUT
*
* Side effects: Changes g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$find_vm_zone(unsigned int *context, unsigned int *zone_id)
{
    unsigned int i;
    if (!context || !zone_id) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&g_reg);
    for (i = *context + 1; i <= MAX_ZONES; i++)
        if (g_zones[i]) break;
    vrt$$mutex_unlock(&g_reg);
    if (i > MAX_ZONES) {
        *context = 0;
        return LIB$_NOTFOU;
    }
    *context = i;
    *zone_id = i;
    return SS$_NORMAL;
}

static unsigned int show_line(lib$vm_action_rtn act, void *arg,
                              const char *fmt, ...)
    VRT$PRINTF(3, 4);

/*
* Function: show_line
*
* Description: One line of LIB$SHOW_VM_ZONE, formatted like printf: to the
*              action routine act (with arg) as a string, or to the standard
*              output if there is none. The line is cut to 255 characters.
*              Returns the action routine's status.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       act        lib$vm_action_rtn  -               IN
*       arg        void *             -               IN/OUT
*       fmt        char *             const           IN
*       ...        ...                -               IN
*
* Side effects: Calls act, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int show_line(lib$vm_action_rtn act, void *arg,
                              const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    struct dsc$descriptor d;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > (int) sizeof buf - 1) n = sizeof buf - 1;
    if (!act) {
        fprintf(stdout, "%s\n", buf);
        return SS$_NORMAL;
    }
    d.dsc$w_length = (unsigned short) n;
    d.dsc$b_dtype = DSC$K_DTYPE_T;
    d.dsc$b_class = DSC$K_CLASS_S;
    d.dsc$a_pointer = buf;
    return act(&d, arg);
}

/*
* Function: lib$show_vm_zone
*
* Description: LIB$SHOW_VM_ZONE: describes the zone - its name, algorithm,
*              sizes and, at higher detail levels, its areas and blocks - line
*              by line to the action routine act, or to the standard output.
*              SS$_NORMAL or the action routine's failure status.
*
* Parameters:
*
*       Parameter     Datatype           const/volatile  Input/Output/Both
*       zone_id       unsigned int *     const           IN
*       detail_level  int *              const           IN
*       act           lib$vm_action_rtn  -               IN
*       arg           void *             -               IN/OUT
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int lib$show_vm_zone(const unsigned int *zone_id,
                              const int *detail_level,
                              lib$vm_action_rtn act, void *arg)
{
    static const char *algn[] = { "?", "FIRST_FIT", "QUICK_FIT",
                                  "FREQ_SIZES", "FIXED" };
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    int lvl = detail_level ? *detail_level : 1, i;
    area *a;

    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    show_line(act, arg, "Zone Id = %u, Zone name = \"%s\" (kernel name %s)",
              z->id, z->name, z->kname);
    if (lvl >= 1) {
        show_line(act, arg, "  Algorithm = LIB$K_VM_%s (argument %d), "
                  "flags = %%X%02X, alignment = %zu",
                  algn[z->alg], z->alg_arg, z->flags, z->align);
        show_line(act, arg, "  Extend = %zu pagelets, initial = %zu, "
                  "page limit = %zu, protection = RW, no execute",
                  z->extend / PAGELET, z->initial / PAGELET,
                  z->page_limit / PAGELET);
        show_line(act, arg, "  Bytes mapped = %llu, in use = %llu in %llu blocks, "
                  "gets = %llu, frees = %llu",
                  (unsigned long long) z->mapped,
                  (unsigned long long) z->inuse_bytes,
                  (unsigned long long) z->inuse_blocks,
                  (unsigned long long) z->gets, (unsigned long long) z->frees);
        show_line(act, arg, "  Block header %zu bytes, trailer %d bytes, damaged "
                  "blocks detected = %llu%s", z->hdr, TRAILER_LEN,
                  (unsigned long long) z->bad_tags,
                  (z->check & CHK_FULL) ? " (full check on every call)" : "");
        /* the walk trusts a block size only after magic and bounds, so a
         * damaged zone is reported, never walked out of its area */
        for (a = z->areas; a; a = a->next) {
            char *b;
            for (b = a->first; b < a->end; b += BSIZE(b)) {
                int k;
                if (((blkhdr *) b)->magic != BLK_MAGIC || BSIZE(b) < z->minblk ||
                    b + BSIZE(b) > a->end) {
                    show_line(act, arg, "  DAMAGED structure at %p: walk of this area stopped",
                              (void *) b);
                    break;
                }
                if (!(HEAD(b) & F_CINUSE) || (HEAD(b) & F_LOOKASIDE)) continue;
                if ((k = tags_bad(z, b)) != 0)
                    show_line(act, arg, "  DAMAGED block %p: %s", (void *) (b + z->hdr),
                              k == 2 ? "trailer overwritten" : "header overwritten");
            }
        }
    }
    if (lvl >= 2)
        for (a = z->areas; a; a = a->next)
            show_line(act, arg, "  Area %p, %zu bytes%s", (void *) a->map,
                      a->len, a->user_pages ? " (user get_page)" : " + guard page");
    if (lvl >= 3) {
        /* bounded like the verifier: at most one entry per possible block */
        uint64_t max = z->mapped / z->minblk + 1, n = 0;
        fblk *f;
        for (f = z->free_head; f && area_of(z, (char *) f) && n++ < max; f = f->next)
            show_line(act, arg, "  Free block %p, %zu bytes", (void *) f,
                      (size_t) (f->head & ~F_MASK));
        for (i = 0; i < MAX_LISTS; i++)
            if (z->la[i].count)
                show_line(act, arg, "  Lookaside list %d: block size %zu, %llu blocks",
                          i, z->la[i].bsize, (unsigned long long) z->la[i].count);
    }
    vrt$$mutex_unlock(&z->mtx);
    return SS$_NORMAL;
}

/*
* Function: vrt$zone_stats
*
* Description: The usage of zone zone_id - bytes mapped from the system, bytes
*              and blocks in use - into the arguments given. SS$_NORMAL, or the
*              status for an unknown zone.
*
* Parameters:
*
*       Parameter      Datatype        const/volatile  Input/Output/Both
*       zone_id        unsigned int *  const           IN
*       bytes_mapped   uint64_t *      -               OUT
*       bytes_in_use   uint64_t *      -               OUT
*       blocks_in_use  uint64_t *      -               OUT
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$zone_stats(const unsigned int *zone_id, uint64_t *bytes_mapped,
                            uint64_t *bytes_in_use, uint64_t *blocks_in_use)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    if (bytes_mapped) *bytes_mapped = z->mapped;
    if (bytes_in_use) *bytes_in_use = z->inuse_bytes;
    if (blocks_in_use) *blocks_in_use = z->inuse_blocks;
    vrt$$mutex_unlock(&z->mtx);
    return SS$_NORMAL;
}

#ifdef _WIN32
/*
* Function: vrt$zone_check_nx
*
* Description: Asks the memory manager, not our own bookkeeping. Every area,
*              and the zone's control block, must be committed with exactly
*              PAGE_READWRITE (no execute, no other modifier) as one region of
*              its own reservation that ends where the guard begins, and the
*              page behind it must be reserved but not committed, as part of
*              that same reservation. The last condition is stricter than
*              "inaccessible": a free page behind the area would be
*              inaccessible now, but anything could be mapped there later, so
*              it would not be a guard. Areas from a user get_page routine have
*              no guard of ours and are only checked for "committed, no
*              execute". Evidence for tests and audits that the NX promise
*              holds, as the /proc/self/maps check is on Linux.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The control block and the guard's exact start checked too
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$zone_check_nx(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    area *a;
    int areas = 0, ok = 0;
    const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    /* the control block: read/write, its own reservation, and the guard
     * behind it (areas++ counts it as one more mapping to pass) */
    {
        MEMORY_BASIC_INFORMATION mi, gi;
        areas++;
        if (VirtualQuery(z, &mi, sizeof mi) == sizeof mi && mi.State == MEM_COMMIT &&
            mi.Protect == PAGE_READWRITE && mi.AllocationBase == (PVOID) z && mi.RegionSize == z->ctl_len &&
            VirtualQuery((char *) z + z->ctl_len, &gi, sizeof gi) == sizeof gi &&
            gi.State == MEM_RESERVE && gi.AllocationBase == (PVOID) z)
            ok++;
    }
    for (a = z->areas; a; a = a->next) {
        MEMORY_BASIC_INFORMATION mi, gi;
        areas++;
        if (VirtualQuery(a->map, &mi, sizeof mi) != sizeof mi) continue;
        if (mi.State != MEM_COMMIT || (mi.Protect & exec)) continue;
        if (a->user_pages) { ok++; continue; }
        /* the committed part ends exactly at the guard: RegionSize is the
         * run of pages with the same state and protection from a->map on */
        if (mi.Protect != PAGE_READWRITE || mi.AllocationBase != (PVOID) a->map ||
            mi.RegionSize != a->len)
            continue;
        if (VirtualQuery(a->map + a->len, &gi, sizeof gi) != sizeof gi) continue;
        if (gi.State == MEM_RESERVE && gi.AllocationBase == (PVOID) a->map) ok++;
    }
    vrt$$mutex_unlock(&z->mtx);
    return (areas == ok) ? SS$_NORMAL : SS$_ABORT;
}
#else
/*
* Function: maps_line
*
* Description: The line of /proc/self/maps whose range holds addr: its start
*              and end, its permissions ("rw-p", "---p" ...) and the whole line
*              (for the name at its end). 1 if there is one, 0 if addr is not
*              mapped.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          FILE *           -               IN/OUT
*       addr       unsigned long    -               IN
*       lo         unsigned long *  -               IN/OUT
*       hi         unsigned long *  -               IN/OUT
*       perms      char *           -               IN/OUT
*       line       char *           -               IN/OUT
*       len        int              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the guard checked on Linux too)
*
* Copyright: (C) Bruli, 2026
*
*/
static int maps_line(FILE *f, unsigned long addr, unsigned long *lo, unsigned long *hi,
                     char *perms, char *line, int len)
{
    rewind(f);
    while (fgets(line, len, f)) {
        if (sscanf(line, "%lx-%lx %7s", lo, hi, perms) != 3) continue;
        if (addr >= *lo && addr < *hi) return 1;
    }
    return 0;
}

/*
* Function: guarded_rw
*
* Description: Whether the kernel has [base, base+len) as we mapped it: one
*              private read/write mapping, no execute, that ends exactly at
*              base+len, carrying name where name is given; and, with guard
*              set, behind it at least one page that allows no access at all
*              ("---p"). The guard is looked at in the kernel's table, not in
*              our bookkeeping: an mprotect, munmap or MAP_FIXED of someone
*              else's over it would show here.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       f          FILE *    -               IN/OUT
*       base       char *    const           IN
*       len        size_t    -               IN
*       name       char *    const           IN
*       guard      int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the guard checked on Linux too)
*
* Copyright: (C) Bruli, 2026
*
*/
static int guarded_rw(FILE *f, const char *base, size_t len, const char *name, int guard)
{
    char line[512], perms[8];
    unsigned long lo, hi, end = (unsigned long) base + len;
    if (!maps_line(f, (unsigned long) base, &lo, &hi, perms, line, sizeof line)) return 0;
    if (perms[0] != 'r' || perms[1] != 'w' || perms[2] != '-' || perms[3] != 'p') return 0;
    if (name && !vrt$$contains(line, name)) return 0;
    if (!guard) return 1;
    /* the usable part ends where the guard begins - a read/write mapping
     * that went on past base+len would mean there is no guard at all */
    if (hi != end) return 0;
    if (!maps_line(f, end, &lo, &hi, perms, line, sizeof line)) return 0;
    return perms[0] == '-' && perms[1] == '-' && perms[2] == '-' && hi - end >= pagesize();
}

/*
* Function: vrt$zone_check_nx
*
* Description: Asks the kernel, not our own bookkeeping, whether every mapping
*              of the zone is as it was made: each area and the control block
*              mapped rw- (no x), the areas carrying the zone name, and behind
*              each of them a guard page with no access (---) - the counterpart
*              of the VirtualQuery check on Windows. Areas from a user get_page
*              routine have no guard of ours and are only checked for
*              "read/write, no execute". Evidence for tests and audits that the
*              NX and the guard promises hold.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The guard pages and the control block checked too
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$zone_check_nx(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    FILE *f;
    area *a;
    int areas = 0, ok = 0;

    if (!z) return st;
    f = fopen("/proc/self/maps", "r");
    if (!f) return SS$_NOPRIV;
    vrt$$mutex_lock(&z->mtx);
    /* the control block counts as one more mapping that must pass */
    areas++;
    if (guarded_rw(f, (const char *) z, z->ctl_len, NULL, 1)) ok++;
    for (a = z->areas; a; a = a->next) {
        areas++;
        if (guarded_rw(f, a->map, a->len, a->named ? z->kname : NULL, !a->user_pages)) ok++;
    }
    vrt$$mutex_unlock(&z->mtx);
    fclose(f);
    return (areas == ok) ? SS$_NORMAL : SS$_ABORT;
}
#endif

/* ================================================================== */
/* internal helpers for the runtime                                   */
/* ================================================================== */
static vrt$$mutex g_named = VRT$MUTEX_INITIALIZER;

/*
* Function: vrt$$named_zone
*
* Description: Find-or-create by name for the runtime's own zones
*              (STR$STRING_ZONE, VRT$AST_ZONE, VRT$LOCK_ZONE). g_named
*              serializes the whole find-or-create, so two threads never create
*              two zones with the same name; lib$create_vm_zone() takes g_reg
*              itself after we released it (lock order g_named -> g_reg).
*
* Parameters:
*
*       Parameter        Datatype      const/volatile  Input/Output/Both
*       name             char *        const           IN
*       algorithm        int           -               IN
*       argument         int           -               IN
*       extend_pagelets  unsigned int  -               IN
*
* Side effects: Changes g_named and g_reg.
*               Through lib$create_vm_zone: changes g_default_once,
*               g_fatal_entered, g_strzone_once and g_zones; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$named_zone(const char *name, int algorithm, int argument,
                             unsigned int extend_pagelets)
{
    unsigned int i, id = 0;
    vrt$$mutex_lock(&g_named);
    vrt$$mutex_lock(&g_reg);
    for (i = 1; i <= MAX_ZONES; i++)
        if (g_zones[i] && vrt$$streq(g_zones[i]->name, name)) {
            id = i;
            break;
        }
    vrt$$mutex_unlock(&g_reg);
    if (!id) {
        struct dsc$descriptor d;
        d.dsc$w_length = (unsigned short) vrt$$strlen(name);
        d.dsc$b_dtype = DSC$K_DTYPE_T;
        d.dsc$b_class = DSC$K_CLASS_S;
        d.dsc$a_pointer = (char *) name;
        if (!VRT$OK(lib$create_vm_zone(&id, &algorithm,
                                       argument ? &argument : NULL, NULL,
                                       &extend_pagelets, NULL, NULL, NULL,
                                       NULL, NULL, &d, NULL, NULL)))
            id = 0;
    }
    vrt$$mutex_unlock(&g_named);
    return id;
}

/* status of the last internal allocation of this thread: lets callers tell
 * "out of memory" from "damage found next to the new block"            */
static VRT$TLS unsigned int t_zstatus = SS$_NORMAL;

/*
* Function: vrt$$zstatus
*
* Description: The status of the calling thread's last vrt$$zalloc: why it
*              returned NULL.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$zstatus(void)
{
    return t_zstatus;
}

/*
* Function: vrt$$zalloc
*
* Description: calloc-like helper for the runtime: zeroed memory, and a size of
*              0 becomes 1 because LIB$GET_VM refuses 0. The status stays in
*              t_zstatus, so callers that only see NULL can still report damage
*              as damage (vrt$$zstatus()).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       n          size_t        -               IN
*
* Side effects: Changes t_zstatus.
*               Through lib$get_vm_64: changes g_default_once and g_reg; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void *vrt$$zalloc(unsigned int zone_id, size_t n)
{
    void *p = NULL;
    uint64_t nb = n ? n : 1;
    t_zstatus = lib$get_vm_64(&nb, &p, &zone_id);
    if (!VRT$OK(t_zstatus)) return NULL;
    vrt$$fill(p, 0, (size_t) nb);
    return p;
}

/*
* Function: vrt$$zfree
*
* Description: Gives the block p of n bytes (0 counts as 1, as vrt$$zalloc
*              allocated it) back to zone zone_id; nothing for NULL.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        -               IN/OUT
*       n          size_t        -               IN
*
* Side effects: Can give the memory of p back (it is empty then).
*               Through lib$free_vm_64: changes g_default_once and g_reg; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$zfree(unsigned int zone_id, void *p, size_t n)
{
    uint64_t nb = n ? n : 1;
    if (p) lib$free_vm_64(&nb, &p, &zone_id);
}

/*
 * OpenVMS linkers are case-insensitive; C code ported from OpenVMS may call
 * either spelling. Both names are the same function (VRT$UPPER is an
 * alias, not a wrapper).
 */
/* ---- upper-case linker symbols ------------------------------------------ */
VRT$UPPER(lib$create_vm_zone, LIB$CREATE_VM_ZONE);
VRT$UPPER(lib$delete_vm_zone, LIB$DELETE_VM_ZONE);
VRT$UPPER(lib$reset_vm_zone,  LIB$RESET_VM_ZONE);
VRT$UPPER(lib$verify_vm_zone, LIB$VERIFY_VM_ZONE);
VRT$UPPER(lib$find_vm_zone,   LIB$FIND_VM_ZONE);
VRT$UPPER(lib$show_vm_zone,   LIB$SHOW_VM_ZONE);
VRT$UPPER(lib$get_vm,         LIB$GET_VM);
VRT$UPPER(lib$free_vm,        LIB$FREE_VM);
VRT$UPPER(lib$get_vm_64,      LIB$GET_VM_64);
VRT$UPPER(lib$free_vm_64,     LIB$FREE_VM_64);
VRT$UPPER(lib$get_vm_page,    LIB$GET_VM_PAGE);
VRT$UPPER(lib$free_vm_page,   LIB$FREE_VM_PAGE);
VRT$UPPER(vrt$zone_check_nx,  VRT$ZONE_CHECK_NX);
VRT$UPPER(vrt$zone_stats,     VRT$ZONE_STATS);
VRT$UPPER(vrt$vm_check,       VRT$VM_CHECK);
