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
 * starlet.h - system services implemented by VMSRT
 *
 * Every routine exists as lower-case C symbol (sys$enq) and as
 * upper-case linker symbol (SYS$ENQ). C callers get upper-case macros.
 */
#ifndef __STARLET_LOADED
#define __STARLET_LOADED 1

#include <stdint.h>
#include "vrtdef.h"
#include "descrip.h"
#include "lksbdef.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- lock management (11 arguments, as on OpenVMS) ---------------- */
unsigned int sys$enq(unsigned int efn, unsigned int lkmode,
                     struct _lksb *lksb, unsigned int flags,
                     const struct dsc$descriptor *resnam, unsigned int parid,
                     vrt$ast_rtn astadr, vms_arg_t astprm,
                     vrt$ast_rtn blkast, unsigned int acmode,
                     unsigned int rsdm_id);
unsigned int sys$enqw(unsigned int efn, unsigned int lkmode,
                      struct _lksb *lksb, unsigned int flags,
                      const struct dsc$descriptor *resnam, unsigned int parid,
                      vrt$ast_rtn astadr, vms_arg_t astprm,
                      vrt$ast_rtn blkast, unsigned int acmode,
                      unsigned int rsdm_id);
unsigned int sys$deq(unsigned int lkid, void *valblk, unsigned int acmode,
                     unsigned int flags);

/* ---- change mode ------------------------------------------------------ */
unsigned int sys$cmkrnl(vrt$cm_rtn routin, const vms_arg_t *arglst);
unsigned int sys$cmexec(vrt$cm_rtn routin, const vms_arg_t *arglst);
unsigned int sys$cmkrnl_64(vrt$cm_rtn routin, const vms_arg_t *arglst);
unsigned int sys$cmexec_64(vrt$cm_rtn routin, const vms_arg_t *arglst);
unsigned int sys$setprv(char enbflg, const uint64_t *prvadr, char prmflg,
                        uint64_t *prvprv);

/* ---- ASTs and event flags --------------------------------------------- */
unsigned int sys$dclast(vrt$ast_rtn astadr, vms_arg_t astprm,
                        unsigned int acmode);
unsigned int sys$setast(char enbflg);
unsigned int sys$setef(unsigned int efn);
unsigned int sys$clref(unsigned int efn);
unsigned int sys$readef(unsigned int efn, unsigned int *state);
unsigned int sys$waitfr(unsigned int efn);
unsigned int sys$wflor(unsigned int efn, unsigned int mask);
unsigned int sys$wfland(unsigned int efn, unsigned int mask);
unsigned int sys$hiber(void);
unsigned int sys$wake(const unsigned int *pidadr,
                      const struct dsc$descriptor *prcnam);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define SYS$ENQ       sys$enq
#define SYS$ENQW      sys$enqw
#define SYS$DEQ       sys$deq
#define SYS$CMKRNL    sys$cmkrnl
#define SYS$CMEXEC    sys$cmexec
#define SYS$CMKRNL_64 sys$cmkrnl_64
#define SYS$CMEXEC_64 sys$cmexec_64
#define SYS$SETPRV    sys$setprv
#define SYS$DCLAST    sys$dclast
#define SYS$SETAST    sys$setast
#define SYS$SETEF     sys$setef
#define SYS$CLREF     sys$clref
#define SYS$READEF    sys$readef
#define SYS$WAITFR    sys$waitfr
#define SYS$WFLOR     sys$wflor
#define SYS$WFLAND    sys$wfland
#define SYS$HIBER     sys$hiber
#define SYS$WAKE      sys$wake
#endif

#endif
