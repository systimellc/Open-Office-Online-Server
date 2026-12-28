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
 * test/winsim/winsim.c - the Win32 emulation behind test/winsim/windows.h.
 *
 * This is test code: it may use the C library freely. It is linked only
 * into test/vrt_core_test_winsim and never into libvmsrt.
 *
 * Memory model emulated:
 *   - a reservation (MEM_RESERVE) is an mmap(PROT_NONE) range whose base
 *     is aligned to the 64 KiB allocation granularity, like on Windows;
 *   - each page of a reservation is either reserved (protection 0) or
 *     committed with a PAGE_* protection; committing maps it with the
 *     matching mprotect() flags, and fresh committed pages read as zero;
 *   - VirtualQuery reports runs of pages with equal state, with State,
 *     Protect, AllocationBase and RegionSize as documented;
 *   - VirtualFree(MEM_RELEASE) is accepted only with the reservation's
 *     base address and dwSize 0 - anything else fails, as on Windows, and
 *     is counted as a rule violation.
 */
#define _DEFAULT_SOURCE
#include "windows.h"
#include "bcrypt.h"
#include "vrt_int.h"      /* vrt$$fill: VMSRT's fill, not the C library's memset */

#include <sys/mman.h>
#include <sys/random.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#define GRANULARITY ((size_t) 65536)
#define MAX_RES     8192

typedef struct {
    char  *base;               /* NULL: slot unused                         */
    size_t size;               /* page-rounded reservation size             */
    DWORD  aprot;              /* protection given at reservation time      */
    DWORD *prot;               /* per page: 0 = reserved, else PAGE_* value */
} reservation;

static reservation      g_res[MAX_RES];
static pthread_mutex_t  g_m = PTHREAD_MUTEX_INITIALIZER;
static int              g_errors;
static __thread DWORD   t_lasterr;

static size_t page(void)
{
    static size_t ps;
    if (!ps) ps = (size_t) sysconf(_SC_PAGESIZE);
    return ps;
}

static size_t up(size_t v, size_t a)   { return (v + a - 1) / a * a; }
static size_t down(size_t v, size_t a) { return v / a * a; }

static void rule(const char *what)
{
    __atomic_add_fetch(&g_errors, 1, __ATOMIC_RELAXED);
    fprintf(stderr, "winsim: Win32 rule violated: %s\n", what);
}

int winsim_errors(void) { return __atomic_load_n(&g_errors, __ATOMIC_RELAXED); }

int winsim_reservations(void)
{
    int i, n = 0;
    pthread_mutex_lock(&g_m);
    for (i = 0; i < MAX_RES; i++)
        if (g_res[i].base) n++;
    pthread_mutex_unlock(&g_m);
    return n;
}

DWORD WINAPI GetLastError(void)   { return t_lasterr; }
void  WINAPI SetLastError(DWORD e) { t_lasterr = e; }

void WINAPI GetSystemInfo(LPSYSTEM_INFO si)
{
    vrt$$fill(si, 0, sizeof *si);
    si->dwPageSize = (DWORD) page();
    si->dwAllocationGranularity = (DWORD) GRANULARITY;
    si->dwNumberOfProcessors = (DWORD) sysconf(_SC_NPROCESSORS_ONLN);
}

/* caller holds g_m */
static reservation *res_of(const char *p)
{
    int i;
    for (i = 0; i < MAX_RES; i++)
        if (g_res[i].base && p >= g_res[i].base && p < g_res[i].base + g_res[i].size)
            return &g_res[i];
    return NULL;
}

static int posix_prot(DWORD p)
{
    switch (p & 0xFFu) {
    case PAGE_NOACCESS:          return PROT_NONE;
    case PAGE_READONLY:          return PROT_READ;
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:         return PROT_READ | PROT_WRITE;
    case PAGE_EXECUTE:           return PROT_EXEC;
    case PAGE_EXECUTE_READ:      return PROT_READ | PROT_EXEC;
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default:                     return -1;
    }
}

/* caller holds g_m. Map size + one granule, then trim, so the base is
 * aligned to 64 KiB as every Windows reservation is. */
static reservation *reserve(size_t size, DWORD prot)
{
    size_t len = up(size, page()), span = len + GRANULARITY;
    char *m, *b;
    int i;
    for (i = 0; i < MAX_RES && g_res[i].base; i++)
        ;
    if (i == MAX_RES) return NULL;
    m = (char *) mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return NULL;
    b = (char *) up((size_t) (uintptr_t) m, GRANULARITY);
    if (b > m) munmap(m, (size_t) (b - m));
    if (m + span > b + len) munmap(b + len, (size_t) ((m + span) - (b + len)));
    g_res[i].prot = (DWORD *) calloc(len / page(), sizeof(DWORD));
    if (!g_res[i].prot) {
        munmap(b, len);
        return NULL;
    }
    g_res[i].base = b;
    g_res[i].size = len;
    g_res[i].aprot = prot;
    return &g_res[i];
}

LPVOID WINAPI VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD prot)
{
    reservation *r = NULL;
    char *start, *end;
    size_t i;
    int pp = posix_prot(prot);

    if (size == 0 || pp < 0 || (type & ~(MEM_COMMIT | MEM_RESERVE)) || !(type & (MEM_COMMIT | MEM_RESERVE))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        rule("VirtualAlloc: invalid size, type or protection");
        return NULL;
    }
    pthread_mutex_lock(&g_m);
    if ((type & MEM_RESERVE) || !addr) {
        /* MEM_COMMIT alone with lpAddress NULL reserves and commits too */
        if (addr) {
            pthread_mutex_unlock(&g_m);
            SetLastError(ERROR_INVALID_ADDRESS);
            rule("VirtualAlloc: winsim supports system-chosen reservation addresses only");
            return NULL;
        }
        r = reserve(size, prot);
        if (!r) {
            pthread_mutex_unlock(&g_m);
            SetLastError(8 /* ERROR_NOT_ENOUGH_MEMORY */);
            return NULL;
        }
        if (!(type & MEM_COMMIT)) {
            pthread_mutex_unlock(&g_m);
            return r->base;
        }
        addr = r->base;
    }
    r = res_of((const char *) addr);
    start = (char *) down((size_t) (uintptr_t) addr, page());
    end = (char *) up((size_t) (uintptr_t) addr + size, page());
    if (!r || end > r->base + r->size) {
        pthread_mutex_unlock(&g_m);
        SetLastError(ERROR_INVALID_ADDRESS);
        rule("VirtualAlloc(MEM_COMMIT): range not inside one reservation");
        return NULL;
    }
    if (mprotect(start, (size_t) (end - start), pp) != 0) {
        pthread_mutex_unlock(&g_m);
        SetLastError(8);
        return NULL;
    }
    for (i = (size_t) (start - r->base) / page(); i < (size_t) (end - r->base) / page(); i++)
        r->prot[i] = prot;
    pthread_mutex_unlock(&g_m);
    return start;
}

BOOL WINAPI VirtualFree(LPVOID addr, SIZE_T size, DWORD type)
{
    reservation *r;
    pthread_mutex_lock(&g_m);
    r = res_of((const char *) addr);
    if (type == MEM_RELEASE) {
        if (!r || r->base != (char *) addr) {
            pthread_mutex_unlock(&g_m);
            SetLastError(ERROR_INVALID_ADDRESS);
            rule("VirtualFree(MEM_RELEASE): not the base address of a reservation");
            return FALSE;
        }
        if (size != 0) {
            pthread_mutex_unlock(&g_m);
            SetLastError(ERROR_INVALID_PARAMETER);
            rule("VirtualFree(MEM_RELEASE): dwSize must be 0");
            return FALSE;
        }
        munmap(r->base, r->size);
        free(r->prot);
        r->base = NULL;
        r->prot = NULL;
        pthread_mutex_unlock(&g_m);
        return TRUE;
    }
    if (type == MEM_DECOMMIT && r && size) {
        char *start = (char *) down((size_t) (uintptr_t) addr, page());
        char *end = (char *) up((size_t) (uintptr_t) addr + size, page());
        size_t i;
        if (end <= r->base + r->size) {
            mmap(start, (size_t) (end - start), PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
            for (i = (size_t) (start - r->base) / page(); i < (size_t) (end - r->base) / page(); i++)
                r->prot[i] = 0;
            pthread_mutex_unlock(&g_m);
            return TRUE;
        }
    }
    pthread_mutex_unlock(&g_m);
    SetLastError(ERROR_INVALID_PARAMETER);
    rule("VirtualFree: invalid free type or range");
    return FALSE;
}

SIZE_T WINAPI VirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION mbi, SIZE_T len)
{
    char *pg = (char *) down((size_t) (uintptr_t) addr, page());
    reservation *r;
    size_t i, j, n;
    if (len < sizeof *mbi) {
        SetLastError(24 /* ERROR_BAD_LENGTH */);
        return 0;
    }
    vrt$$fill(mbi, 0, sizeof *mbi);
    mbi->BaseAddress = pg;
    pthread_mutex_lock(&g_m);
    r = res_of(pg);
    if (!r) {
        pthread_mutex_unlock(&g_m);
        mbi->RegionSize = page();
        mbi->State = MEM_FREE;
        mbi->Protect = PAGE_NOACCESS;
        return sizeof *mbi;
    }
    n = r->size / page();
    i = (size_t) (pg - r->base) / page();
    for (j = i; j < n && r->prot[j] == r->prot[i]; j++)
        ;
    mbi->AllocationBase = r->base;
    mbi->AllocationProtect = r->aprot;
    mbi->RegionSize = (j - i) * page();
    mbi->State = r->prot[i] ? MEM_COMMIT : MEM_RESERVE;
    mbi->Protect = r->prot[i];          /* undefined (0 here) when reserved */
    mbi->Type = MEM_PRIVATE;
    pthread_mutex_unlock(&g_m);
    return sizeof *mbi;
}

/* ---- SRW locks ---------------------------------------------------------- */
/*
 * The lock word holds the owning thread's tag (address of a thread-local
 * byte, never NULL) while held. A second acquisition by the owner would
 * deadlock on Windows; here it is reported and aborts, so the test fails
 * instead of hanging. Releasing a lock the thread does not hold is
 * reported too: on Windows that silently corrupts the lock state.
 */
static void *self_tag(void)
{
    static __thread char tag;
    return &tag;
}

void WINAPI InitializeSRWLock(PSRWLOCK l) { l->Ptr = NULL; }

void WINAPI AcquireSRWLockExclusive(PSRWLOCK l)
{
    void *me = self_tag();
    if (__atomic_load_n(&l->Ptr, __ATOMIC_RELAXED) == me) {
        rule("SRWLOCK acquired twice by the same thread (deadlock on Windows)");
        abort();
    }
    for (;;) {
        void *expect = NULL;
        if (__atomic_compare_exchange_n(&l->Ptr, &expect, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
        sched_yield();
    }
}

void WINAPI ReleaseSRWLockExclusive(PSRWLOCK l)
{
    void *expect = self_tag();
    if (!__atomic_compare_exchange_n(&l->Ptr, &expect, NULL, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        rule("SRWLOCK released by a thread that does not hold it");
        abort();
    }
}

/* ---- one-time initialisation ------------------------------------------- */
/* Ptr: NULL = not run, 1 = running, 2 = done. A routine that returns FALSE
 * leaves the block not run, so a later call tries again (as documented). */
BOOL WINAPI InitOnceExecuteOnce(PINIT_ONCE once, PINIT_ONCE_FN fn, PVOID param, LPVOID *ctx)
{
    for (;;) {
        void *expect = NULL;
        if (__atomic_compare_exchange_n(&once->Ptr, &expect, (void *) 1, 0, __ATOMIC_ACQUIRE,
                                        __ATOMIC_ACQUIRE)) {
            PVOID c = NULL;
            if (fn(once, param, &c)) {
                __atomic_store_n(&once->Ptr, (void *) 2, __ATOMIC_RELEASE);
                if (ctx) *ctx = c;
                return TRUE;
            }
            __atomic_store_n(&once->Ptr, NULL, __ATOMIC_RELEASE);
            return FALSE;
        }
        if (expect == (void *) 2) {
            if (ctx) *ctx = NULL;
            return TRUE;
        }
        sched_yield();
    }
}

/* ---- random numbers ------------------------------------------------------ */
NTSTATUS WINAPI BCryptGenRandom(BCRYPT_ALG_HANDLE alg, PUCHAR buf, ULONG len, ULONG flags)
{
    ULONG done = 0;
    if (flags & ~BCRYPT_USE_SYSTEM_PREFERRED_RNG) {
        rule("BCryptGenRandom: unknown flags");
        return STATUS_INVALID_PARAMETER;
    }
    /* documented: with BCRYPT_USE_SYSTEM_PREFERRED_RNG the handle must be
     * NULL; without it a handle from BCryptOpenAlgorithmProvider is needed */
    if ((flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG) && alg) {
        rule("BCryptGenRandom: handle given together with BCRYPT_USE_SYSTEM_PREFERRED_RNG");
        return STATUS_INVALID_PARAMETER;
    }
    if (!(flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG) && !alg) {
        rule("BCryptGenRandom: no algorithm handle");
        return STATUS_INVALID_HANDLE;
    }
    while (done < len) {
        ssize_t r = getrandom(buf + done, len - done, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return STATUS_INVALID_PARAMETER;
        }
        done += (ULONG) r;
    }
    return STATUS_SUCCESS;
}

/* ---- threads (test only) ------------------------------------------------ */
typedef struct {
    pthread_t              t;
    LPTHREAD_START_ROUTINE fn;
    LPVOID                 arg;
    int                    joined;
} sim_thread;

static void *thread_tramp(void *p)
{
    sim_thread *s = (sim_thread *) p;
    s->fn(s->arg);
    return NULL;
}

HANDLE WINAPI CreateThread(void *attr, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg,
                           DWORD flags, DWORD *tid)
{
    sim_thread *s = (sim_thread *) calloc(1, sizeof *s);
    (void) attr;
    (void) stack;
    if (!s || flags) {
        free(s);
        return NULL;
    }
    s->fn = fn;
    s->arg = arg;
    if (pthread_create(&s->t, NULL, thread_tramp, s) != 0) {
        free(s);
        return NULL;
    }
    if (tid) *tid = 0;
    return s;
}

DWORD WINAPI WaitForSingleObject(HANDLE h, DWORD ms)
{
    sim_thread *s = (sim_thread *) h;
    if (ms != INFINITE) rule("winsim: WaitForSingleObject supports INFINITE only");
    if (!s->joined) {
        pthread_join(s->t, NULL);
        s->joined = 1;
    }
    return 0;                          /* WAIT_OBJECT_0 */
}

BOOL WINAPI CloseHandle(HANDLE h)
{
    sim_thread *s = (sim_thread *) h;
    if (!s->joined) pthread_detach(s->t);
    free(s);
    return TRUE;
}

/* ---- the standard streams, and the environment --------------------------- */
/* A standard handle is the address of one of these: nothing else is a
 * handle WriteFile takes here, so a write to anything but a standard
 * stream - VMSRT has no other file - breaks a rule. */
static const int g_std_fd[2] = { 1, 2 };
static int    g_std_none;
static DWORD  g_std_chunk;
static char  *g_std_buf;
static size_t g_std_cap, g_std_len;
static int    g_std_last;

void winsim_std_keep(char *buf, size_t cap)
{
    g_std_buf = buf;
    g_std_cap = cap;
    g_std_len = 0;
    g_std_last = 0;
}

size_t winsim_std_taken(int *stream)
{
    if (stream) *stream = g_std_last;
    return g_std_len;
}

void winsim_std_none(int none) { g_std_none = none; }
void winsim_std_chunk(DWORD most) { g_std_chunk = most; }

/* The handle of the standard output or the standard error stream. NULL
 * where the process has none (a service): not an error of the caller, who
 * has to expect it. Any other number is not asked for by VMSRT. */
HANDLE WINAPI GetStdHandle(DWORD nStdHandle)
{
    if (nStdHandle != STD_OUTPUT_HANDLE && nStdHandle != STD_ERROR_HANDLE) {
        rule("GetStdHandle for the standard output or the standard error stream");
        return INVALID_HANDLE_VALUE;
    }
    if (g_std_none) return NULL;
    return (HANDLE) &g_std_fd[nStdHandle == STD_OUTPUT_HANDLE ? 0 : 1];
}

/* A synchronous write: the count of bytes written has to be asked for when
 * there is no OVERLAPPED (the documented rule: lpNumberOfBytesWritten may
 * be NULL only with one), and VMSRT gives none. */
BOOL WINAPI WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
                      LPDWORD lpNumberOfBytesWritten, void *lpOverlapped)
{
    const int *fd = (const int *) hFile;
    DWORD n = nNumberOfBytesToWrite;
    if (fd != &g_std_fd[0] && fd != &g_std_fd[1]) {
        rule("WriteFile to a handle GetStdHandle gave");
        return FALSE;
    }
    if (lpOverlapped || !lpNumberOfBytesWritten) {
        rule("WriteFile without OVERLAPPED, with a place for the count");
        return FALSE;
    }
    if (g_std_chunk && n > g_std_chunk) n = g_std_chunk;
    g_std_last = *fd;
    if (g_std_buf) {
        DWORD i;
        for (i = 0; i < n && g_std_len < g_std_cap; i++) g_std_buf[g_std_len++] = ((const char *) lpBuffer)[i];
    } else {
        ssize_t w = write(*fd, lpBuffer, n);
        if (w < 0) return FALSE;
        n = (DWORD) w;
    }
    *lpNumberOfBytesWritten = n;
    return TRUE;
}

/* The value of a variable into the caller's buffer: its length without the
 * NUL - or, when it does not fit, the room it needs with the NUL, and the
 * buffer's content is then not the value (the documentation calls it
 * undefined; here it is filled with '#' and no NUL, so that a caller who
 * used it would be seen). 0 with ERROR_ENVVAR_NOT_FOUND for no variable. */
DWORD WINAPI GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize)
{
    const char *v = lpName ? getenv(lpName) : NULL;
    size_t len;
    DWORD i;
    if (!lpName || (!lpBuffer && nSize)) {
        rule("GetEnvironmentVariableA with a name, and a buffer for the size given");
        return 0;
    }
    if (!v) {
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        return 0;
    }
    len = strlen(v);
    if (len >= nSize) {
        for (i = 0; i < nSize; i++) lpBuffer[i] = '#';
        return (DWORD) len + 1;
    }
    for (i = 0; i <= len; i++) lpBuffer[i] = v[i];
    return (DWORD) len;
}

/* the test's: a variable set, or with a NULL value removed */
BOOL WINAPI SetEnvironmentVariableA(LPCSTR lpName, LPCSTR lpValue)
{
    if (!lpName) return FALSE;
    return (lpValue ? setenv(lpName, lpValue, 1) : unsetenv(lpName)) == 0;
}

/* The process ends at once, no handler of the program runs: abort, as the
 * POSIX build ends - a test of a program error sees SIGABRT on both. A
 * record or a context is never given by VMSRT; one would break the rule
 * the emulation checks: VMSRT has no exception of its own to hand on. */
void WINAPI RaiseFailFastException(void *pExceptionRecord, void *pContextRecord, DWORD dwFlags)
{
    if (pExceptionRecord || pContextRecord || dwFlags) rule("RaiseFailFastException without record, context or flags");
    abort();
}
