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
 * test/winsim/bcrypt.h - BCryptGenRandom for the Win32 emulation
 * (see windows.h in this directory).
 */
#ifndef VRT_WINSIM_BCRYPT_H
#define VRT_WINSIM_BCRYPT_H

#include "windows.h"

typedef LONG  NTSTATUS;
typedef PVOID BCRYPT_ALG_HANDLE;

#define BCRYPT_SUCCESS(s)                ((NTSTATUS) (s) >= 0)
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG  0x00000002u
#define STATUS_SUCCESS                   ((NTSTATUS) 0)
#define STATUS_INVALID_PARAMETER         ((NTSTATUS) 0xC000000Du)
#define STATUS_INVALID_HANDLE            ((NTSTATUS) 0xC0000008u)

NTSTATUS WINAPI BCryptGenRandom(BCRYPT_ALG_HANDLE hAlgorithm, PUCHAR pbBuffer, ULONG cbBuffer,
                                ULONG dwFlags);

#endif
