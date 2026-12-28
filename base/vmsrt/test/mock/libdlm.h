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
 * libdlm.h (TEST MOCK) - same declarations as the libdlm user-space API.
 * Used only by the VMSRT test build; production links the real -ldlm.
 */
#ifndef MOCK_LIBDLM_H
#define MOCK_LIBDLM_H

#include <stdint.h>
#include <sys/types.h>
#include <linux/dlmconstants.h>
#include <linux/dlm.h>

#ifndef DLM_USER_LVB_LEN
#define DLM_USER_LVB_LEN 32
#endif

typedef void *dlm_lshandle_t;

dlm_lshandle_t dlm_create_lockspace(const char *name, mode_t mode);
dlm_lshandle_t dlm_open_lockspace(const char *name);
int dlm_close_lockspace(dlm_lshandle_t ls);
int dlm_ls_pthread_init(dlm_lshandle_t ls);

int dlm_ls_lock(dlm_lshandle_t lockspace, uint32_t mode,
                struct dlm_lksb *lksb, uint32_t flags,
                const void *name, unsigned int namelen, uint32_t parent,
                void (*astaddr)(void *astarg), void *astarg,
                void (*bastaddr)(void *astarg), void *range);
int dlm_ls_unlock(dlm_lshandle_t lockspace, uint32_t lkid, uint32_t flags,
                  struct dlm_lksb *lksb, void *astarg);
int dlm_ls_unlock_wait(dlm_lshandle_t lockspace, uint32_t lkid,
                       uint32_t flags, struct dlm_lksb *lksb);

/* test helpers */
int dlm_mock_resource_count(void);
extern volatile int dlm_mock_lock_delay_ms;
/* the mock's alone (dlm_mock.c), not the farm's shim: what the lock manager
 * was handed - the name of the last new request's resource, the name of
 * the lock space asked for last and how often one was asked for */
extern char dlm_mock_last_name[];
extern unsigned int dlm_mock_last_namelen;
extern char dlm_mock_lockspace[];
extern int dlm_mock_lockspace_asked;

#endif
