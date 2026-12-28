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
 * test/winsim/windows.h - a tiny emulation of the Win32 calls the VMSRT
 * core uses, so that its _WIN32 code paths can be compiled and run on
 * Linux (make test/vrt_core_test_winsim).
 *
 * What this is for: the Windows branches of vm_zone.c, fatal.c and
 * vrt_plat.h would otherwise only be compiled, never executed, on the
 * build machine.
 * The emulation follows the documented rules of each call closely enough
 * to catch wrong use - above all VirtualFree(MEM_RELEASE), which on
 * Windows accepts only the base address of a reservation and a size of 0.
 * Every rule violation is counted (winsim_errors()) and makes the test
 * fail, the way the real call would fail.
 *
 * What it is not: a test of Windows itself. Page protection is emulated
 * with mmap/mprotect; the real check is running test/vrt_core_test.c on
 * Windows (CMakeLists.txt, "ctest").
 *
 * Only the declarations the core needs are here, with the Windows names,
 * values and (64-bit) sizes.
 */
#ifndef VRT_WINSIM_WINDOWS_H
#define VRT_WINSIM_WINDOWS_H

#include <stddef.h>
#include <stdint.h>

#define WINAPI
#define CALLBACK
#define TRUE  1
#define FALSE 0

typedef int            BOOL;
typedef uint32_t       DWORD;          /* 32 bits on Windows, LLP64 */
typedef uint16_t       WORD;
typedef uint32_t       ULONG;
typedef int32_t        LONG;
typedef size_t         SIZE_T;
typedef void          *PVOID;
typedef void          *LPVOID;
typedef const void    *LPCVOID;
typedef unsigned char *PUCHAR;
typedef void          *HANDLE;

/* ---- memory ------------------------------------------------------------ */
#define MEM_COMMIT     0x00001000u
#define MEM_RESERVE    0x00002000u
#define MEM_DECOMMIT   0x00004000u
#define MEM_RELEASE    0x00008000u
#define MEM_FREE       0x00010000u
#define MEM_PRIVATE    0x00020000u

#define PAGE_NOACCESS          0x01u
#define PAGE_READONLY          0x02u
#define PAGE_READWRITE         0x04u
#define PAGE_WRITECOPY         0x08u
#define PAGE_EXECUTE           0x10u
#define PAGE_EXECUTE_READ      0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_EXECUTE_WRITECOPY 0x80u

typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID  BaseAddress;
    PVOID  AllocationBase;
    DWORD  AllocationProtect;
    WORD   PartitionId;
    SIZE_T RegionSize;
    DWORD  State;
    DWORD  Protect;
    DWORD  Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

LPVOID WINAPI VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD flAllocationType,
                           DWORD flProtect);
BOOL   WINAPI VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD dwFreeType);
SIZE_T WINAPI VirtualQuery(LPCVOID lpAddress, PMEMORY_BASIC_INFORMATION lpBuffer,
                           SIZE_T dwLength);

typedef struct _SYSTEM_INFO {
    WORD   wProcessorArchitecture;
    WORD   wReserved;
    DWORD  dwPageSize;
    LPVOID lpMinimumApplicationAddress;
    LPVOID lpMaximumApplicationAddress;
    uintptr_t dwActiveProcessorMask;
    DWORD  dwNumberOfProcessors;
    DWORD  dwProcessorType;
    DWORD  dwAllocationGranularity;
    WORD   wProcessorLevel;
    WORD   wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;

void WINAPI GetSystemInfo(LPSYSTEM_INFO lpSystemInfo);

#define ERROR_INVALID_PARAMETER 87u
#define ERROR_INVALID_ADDRESS   487u
DWORD WINAPI GetLastError(void);
void  WINAPI SetLastError(DWORD e);

/* ---- slim reader/writer locks ------------------------------------------ */
/* One pointer, all zero when unlocked - as on Windows, where SRWLOCK_INIT
 * is {0} and a static SRWLOCK needs no initialisation call. */
typedef struct _RTL_SRWLOCK { PVOID Ptr; } SRWLOCK, *PSRWLOCK;
#define SRWLOCK_INIT { 0 }
void WINAPI InitializeSRWLock(PSRWLOCK l);
void WINAPI AcquireSRWLockExclusive(PSRWLOCK l);
void WINAPI ReleaseSRWLockExclusive(PSRWLOCK l);

/* ---- one-time initialisation ------------------------------------------- */
typedef union _RTL_RUN_ONCE { PVOID Ptr; } INIT_ONCE, *PINIT_ONCE;
#define INIT_ONCE_STATIC_INIT { 0 }
typedef BOOL (WINAPI *PINIT_ONCE_FN)(PINIT_ONCE InitOnce, PVOID Parameter, PVOID *Context);
BOOL WINAPI InitOnceExecuteOnce(PINIT_ONCE InitOnce, PINIT_ONCE_FN InitFn, PVOID Parameter,
                                LPVOID *Context);

/* ---- threads (used by the test only) ----------------------------------- */
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID);
#define INFINITE 0xFFFFFFFFu
HANDLE WINAPI CreateThread(void *attr, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg,
                           DWORD flags, DWORD *tid);
DWORD  WINAPI WaitForSingleObject(HANDLE h, DWORD ms);
BOOL   WINAPI CloseHandle(HANDLE h);

/* errhandlingapi.h: the end of the process after a program error (the
 * record and the context are not used by VMSRT, which passes NULL) */
void   WINAPI RaiseFailFastException(void *pExceptionRecord, void *pContextRecord, DWORD dwFlags);

/* processenv.h, fileapi.h: the standard streams of the process and a
 * write to one - the lines VMSRT says itself (fatal.c, vrt$$line_write) -
 * and the environment, where VRT_VM_CHECK is read (vm_zone.c, env_value).
 * SetEnvironmentVariableA is the test's: VMSRT sets no variable. */
typedef DWORD      *LPDWORD;
typedef const char *LPCSTR;
typedef char       *LPSTR;
#define STD_OUTPUT_HANDLE     ((DWORD) -11)
#define STD_ERROR_HANDLE      ((DWORD) -12)
#define INVALID_HANDLE_VALUE  ((HANDLE) (intptr_t) -1)
#define ERROR_ENVVAR_NOT_FOUND 203u
HANDLE WINAPI GetStdHandle(DWORD nStdHandle);
BOOL   WINAPI WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
                        LPDWORD lpNumberOfBytesWritten, void *lpOverlapped);
DWORD  WINAPI GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize);
BOOL   WINAPI SetEnvironmentVariableA(LPCSTR lpName, LPCSTR lpValue);

/* ---- emulation bookkeeping (not Windows API) --------------------------- */
int winsim_errors(void);         /* calls that broke a documented rule      */
int winsim_reservations(void);   /* VirtualAlloc reservations still alive   */
/* The standard streams, for a test of what is written to them. With a
 * buffer given, WriteFile keeps the bytes there (as many as fit) in place
 * of writing them, and winsim_std_taken says how many there are and which
 * stream the last write went to (1 or 2; 0: none yet); NULL ends that.
 * winsim_std_none(1): the process has no standard streams, as a service
 * has none - GetStdHandle returns NULL. winsim_std_chunk(n): one WriteFile
 * takes at most n bytes, as a pipe may (0: all of them). */
void   winsim_std_keep(char *buf, size_t cap);
size_t winsim_std_taken(int *stream);
void   winsim_std_none(int none);
void   winsim_std_chunk(DWORD most);

#endif
