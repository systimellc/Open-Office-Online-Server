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
 * vrt_dlm.h - the lock manager interface $ENQ/$DEQ (enq.c) is written
 * against: the user-space API of the Linux DLM (libdlm), either the real
 * one or the farm lock manager of VMSRT (farm_lock.c), which offers the
 * same calls with the same semantics.
 *
 * Why the farm speaks libdlm: enq.c is the OpenVMS emulation around a
 * lock manager - name qualification, sub-locks, the LKSB, ASTs, event
 * flags, SYNCSTS - and it was built and tested against exactly these
 * calls. Giving the farm the same interface keeps that emulation as it is,
 * tested by the same test (test/vrt_test.c runs against the farm too), and
 * lets the same program run on corosync's DLM on Linux or on the farm of
 * workgroup servers on Windows.
 *
 * VRT_FARM_DLM selects the farm; Windows always uses it (there is no other
 * lock manager there). The names are mapped to the farm's routines with
 * macros, so that a Linux process could not mix up the two by linking.
 */
#ifndef VRT_DLM_H
#define VRT_DLM_H

#if defined(_WIN32) && !defined(VRT_FARM_DLM)
#  define VRT_FARM_DLM 1
#endif

#ifndef VRT_FARM_DLM
#  include <libdlm.h>
#else
#  include <stdint.h>
#  include <errno.h>

/* the lock status block, field by field as in <linux/dlm.h> */
struct dlm_lksb {
    int      sb_status;
    uint32_t sb_lkid;
    char     sb_flags;
    char    *sb_lvbptr;
};

typedef void *dlm_lshandle_t;

#  define DLM_LOCK_NL  0
#  define DLM_LOCK_CR  1
#  define DLM_LOCK_CW  2
#  define DLM_LOCK_PR  3
#  define DLM_LOCK_PW  4
#  define DLM_LOCK_EX  5

/* request flags: the values of <linux/dlmconstants.h> */
#  define DLM_LKF_NOQUEUE     0x00000001
#  define DLM_LKF_CANCEL      0x00000002
#  define DLM_LKF_CONVERT     0x00000004
#  define DLM_LKF_VALBLK      0x00000008
#  define DLM_LKF_QUECVT      0x00000010
#  define DLM_LKF_IVVALBLK    0x00000020
#  define DLM_LKF_CONVDEADLK  0x00000040
#  define DLM_LKF_PERSISTENT  0x00000080
#  define DLM_LKF_NODLCKWT    0x00000100
#  define DLM_LKF_NODLCKBLK   0x00000200
#  define DLM_LKF_EXPEDITE    0x00000400
#  define DLM_LKF_NOQUEUEBAST 0x00000800
#  define DLM_LKF_HEADQUE     0x00001000
#  define DLM_LKF_NOORDER     0x00002000
#  define DLM_LKF_ORPHAN      0x00004000
#  define DLM_LKF_ALTPR       0x00008000
#  define DLM_LKF_ALTCW       0x00010000
#  define DLM_LKF_FORCEUNLOCK 0x00020000
#  define DLM_LKF_TIMEOUT     0x00040000

#  define DLM_SBF_DEMOTED     0x01
#  define DLM_SBF_VALNOTVALID 0x02
#  define DLM_SBF_ALTMODE     0x04

#  define DLM_ECANCEL         0x10001
#  define DLM_EUNLOCK         0x10002

#  define DLM_RESNAME_MAXLEN  64
#  define DLM_LOCKSPACE_LEN   64
#  define DLM_USER_LVB_LEN    32

/* errno values the calls set; Windows' C runtime has all of them but
 * ENOTCONN in older SDKs */
#  ifndef ENOTCONN
#    define ENOTCONN 126
#  endif

#  define dlm_create_lockspace  vrt$$farm_create_lockspace
#  define dlm_open_lockspace    vrt$$farm_open_lockspace
#  define dlm_ls_pthread_init   vrt$$farm_ls_pthread_init
#  define dlm_ls_lock           vrt$$farm_ls_lock
#  define dlm_ls_unlock         vrt$$farm_ls_unlock
#  define dlm_ls_unlock_wait    vrt$$farm_ls_unlock_wait

dlm_lshandle_t vrt$$farm_create_lockspace(const char *name, unsigned int mode);
dlm_lshandle_t vrt$$farm_open_lockspace(const char *name);
int vrt$$farm_ls_pthread_init(dlm_lshandle_t ls);
int vrt$$farm_ls_lock(dlm_lshandle_t ls, uint32_t mode, struct dlm_lksb *lksb, uint32_t flags,
                      const void *name, unsigned int namelen, uint32_t parent,
                      void (*astaddr)(void *astarg), void *astarg,
                      void (*bastaddr)(void *astarg), void *range);
int vrt$$farm_ls_unlock(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb, void *astarg);
int vrt$$farm_ls_unlock_wait(dlm_lshandle_t ls, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb);
#endif

#endif
