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
 * ssdef.h - system service condition values used by VMSRT
 * (numeric values identical to OpenVMS)
 */
#ifndef __SSDEF_LOADED
#define __SSDEF_LOADED 1

#define SS$_NORMAL        0x0001
#define SS$_CONTINUE      0x0001
#define SS$_WASCLR        0x0001
#define SS$_WASSET        0x0009
#define SS$_REMEMBER      0x0001

#define SS$_ACCVIO        0x000C
#define SS$_BADPARAM      0x0014
#define SS$_EXQUOTA       0x001C
#define SS$_NOPRIV        0x0024
#define SS$_ABORT         0x002C
#define SS$_DUPLNAM       0x0094
#define SS$_ILLEFC        0x00EC
#define SS$_INSFARG       0x0114
#define SS$_INSFMEM       0x0124
#define SS$_IVCHAN        0x013C
#define SS$_IVLOGNAM      0x0154
#define SS$_IVSTSFLG      0x017C
#define SS$_PARTESCAPE    0x01FC
#define SS$_TIMEOUT       0x022C
#define SS$_UNASEFC       0x0234
#define SS$_NOSUCHNODE    0x028C
#define SS$_OPINCOMPL     0x02D4
#define SS$_IVBUFLEN      0x034C
#define SS$_IVMODE        0x0354
#define SS$_TOOMANYLNAM   0x0374
#define SS$_OPCDEC        0x043C
#define SS$_RADRMOD       0x044C
#define SS$_ROPRAND       0x0454
#define SS$_DEBUG         0x046C
#define SS$_INTOVF        0x047C
#define SS$_INTDIV        0x0484
#define SS$_FLTOVF        0x048C
#define SS$_FLTDIV        0x0494
#define SS$_FLTUND        0x049C
#define SS$_SUBRNG        0x04AC
#define SS$_HPARITH       0x0504
#define SS$_ALIGN         0x050C
#define SS$_FLTINV        0x0524
#define SS$_FLTINE        0x052C
#define SS$_BUFFEROVF     0x0601
#define SS$_CONTROLY      0x0611
#define SS$_CONTROLC      0x0651
#define SS$_NOTALLPRIV    0x0681
#define SS$_SYNCH         0x0689
#define SS$_ALRDYCLOSED   0x06A9
#define SS$_NOMOREITEMS   0x06F1
#define SS$_CANCEL        0x0830
#define SS$_DATAOVERUN    0x0838
#define SS$_ENDOFFILE     0x0870
#define SS$_NOSUCHDEV     0x0908
#define SS$_RESIGNAL      0x0918
#define SS$_UNWIND        0x0920
#define SS$_NOMOREFILES   0x0930
#define SS$_NOTQUEUED     0x09B8
#define SS$_VALNOTVALID   0x09F0
#define SS$_NOSUCHOBJECT  0x0A88
#define SS$_LINEABRT      0x0E02
#define SS$_DEADLOCK      0x0E0A
#define SS$_NOLOCKID      0x0E12
#define SS$_CANCELGRANT   0x0E2A
#define SS$_UNSUPPORTED   0x0E4A
#define SS$_IVLOCKID      0x2124
#define SS$_SUBLOCKS      0x212C
#define SS$_PARNOTGRANT   0x2134
#define SS$_CVTUNGRANT    0x213C
#define SS$_NOLISTENER    0x215C
#define SS$_BADCONTEXT    0x2324
#define SS$_EXENQLM       0x2A44

#endif
