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
 * descrip.h - OpenVMS argument descriptors for the VMSRT Linux runtime
 *
 * Field names, class and data type codes follow the OpenVMS calling
 * standard. Differences to OpenVMS (64-bit Linux):
 *   - dsc$a_pointer and dsc$a_a0 are native 64-bit pointers; the
 *     compiler inserts 4 bytes of padding after dsc$b_class, so the
 *     usual positional initialisers { len, dtype, class, ptr } work.
 *   - Array descriptors: Block 1 is 24 bytes, Block 2 (A0 followed by
 *     longword multipliers or strides) starts at offset 24, Block 3
 *     (longword bounds L1,U1 .. Ln,Un) follows Block 2.
 *
 * Why native pointers instead of the 32-bit OpenVMS layout: Linux has no
 * 32-bit P0/P1 space; memory (zones included) can lie anywhere in the
 * 64-bit address space, and a 32-bit dsc$a_pointer could not reach it.
 * Keeping the field names and the order of the fields means that code
 * written for OpenVMS compiles unchanged; only code that depends on the
 * descriptor being 8 bytes long needs attention. DSC64$ is provided for
 * code that already uses the 64-bit form.
 */
#ifndef __DESCRIP_LOADED
#define __DESCRIP_LOADED 1

#include <stddef.h>
#include <stdint.h>

/* ---- descriptor classes ------------------------------------------- */
#define DSC$K_CLASS_Z      0   /* unspecified                          */
#define DSC$K_CLASS_S      1   /* scalar / fixed-length string         */
#define DSC$K_CLASS_D      2   /* dynamic string                       */
#define DSC$K_CLASS_V      3   /* variable buffer (reserved)           */
#define DSC$K_CLASS_A      4   /* contiguous array                     */
#define DSC$K_CLASS_P      5   /* procedure                            */
#define DSC$K_CLASS_PI     6   /* procedure incarnation (obsolete)     */
#define DSC$K_CLASS_J      7   /* label                                */
#define DSC$K_CLASS_JI     8   /* label incarnation (obsolete)         */
#define DSC$K_CLASS_SD     9   /* decimal scalar string                */
#define DSC$K_CLASS_NCA   10   /* non-contiguous array                 */
#define DSC$K_CLASS_VS    11   /* varying string                       */
#define DSC$K_CLASS_VSA   12   /* varying string array                 */
#define DSC$K_CLASS_UBS   13   /* unaligned bit string                 */
#define DSC$K_CLASS_UBA   14   /* unaligned bit array                  */
#define DSC$K_CLASS_SB    15   /* string with bounds                   */
#define DSC$K_CLASS_UBSB  16   /* unaligned bit string with bounds     */
#define DSC$K_CLASS_BFA  191   /* BASIC file array                     */

/* ---- data types ----------------------------------------------------- */
#define DSC$K_DTYPE_Z      0
#define DSC$K_DTYPE_V      1
#define DSC$K_DTYPE_BU     2
#define DSC$K_DTYPE_WU     3
#define DSC$K_DTYPE_LU     4
#define DSC$K_DTYPE_QU     5
#define DSC$K_DTYPE_B      6
#define DSC$K_DTYPE_W      7
#define DSC$K_DTYPE_L      8
#define DSC$K_DTYPE_Q      9
#define DSC$K_DTYPE_F     10
#define DSC$K_DTYPE_D     11
#define DSC$K_DTYPE_FC    12
#define DSC$K_DTYPE_DC    13
#define DSC$K_DTYPE_T     14
#define DSC$K_DTYPE_NU    15
#define DSC$K_DTYPE_NL    16
#define DSC$K_DTYPE_NLO   17
#define DSC$K_DTYPE_NR    18
#define DSC$K_DTYPE_NRO   19
#define DSC$K_DTYPE_NZ    20
#define DSC$K_DTYPE_P     21
#define DSC$K_DTYPE_ZI    22
#define DSC$K_DTYPE_ZEM   23
#define DSC$K_DTYPE_DSC   24
#define DSC$K_DTYPE_OU    25
#define DSC$K_DTYPE_O     26
#define DSC$K_DTYPE_G     27
#define DSC$K_DTYPE_H     28
#define DSC$K_DTYPE_GC    29
#define DSC$K_DTYPE_HC    30
#define DSC$K_DTYPE_CIT   31
#define DSC$K_DTYPE_BPV   32
#define DSC$K_DTYPE_BLV   33
#define DSC$K_DTYPE_VU    34
#define DSC$K_DTYPE_ADT   35
#define DSC$K_DTYPE_VT    37
#define DSC$K_DTYPE_T2    38
#define DSC$K_DTYPE_FS    52
#define DSC$K_DTYPE_FT    53
#define DSC$K_DTYPE_FSC   54
#define DSC$K_DTYPE_FTC   55
#define DSC$K_DTYPE_FX    57
#define DSC$K_DTYPE_FXC   58

/* ---- array flag bits (dsc$b_aflags) ---------------------------------- */
#define DSC$V_FL_BINSCALE 3
#define DSC$V_FL_REDIM    4
#define DSC$V_FL_COLUMN   5
#define DSC$V_FL_COEFF    6
#define DSC$V_FL_BOUNDS   7
#define DSC$M_FL_BINSCALE 0x08
#define DSC$M_FL_REDIM    0x10
#define DSC$M_FL_COLUMN   0x20
#define DSC$M_FL_COEFF    0x40
#define DSC$M_FL_BOUNDS   0x80

/* The most dimensions an array descriptor has. OpenVMS names no such
 * limit: DSC$B_DIMCT is an unsigned byte - "number of dimensions, n" in the
 * calling standard, unsigned char in <descrip.h> - so 255 is what a
 * descriptor can say, and any number from 1 to 255 is one that another
 * language may hand over. (A language stops sooner: BASIC allows an array
 * 32 dimensions.) The name is VMSRT's own, for the arrays its routines size
 * by it. It read 31 up to the server's 1.0.1930: one fewer than BASIC
 * allows, so that an array BASIC can declare ended the process here. */
#define DSC$K_MAX_DIMCT   255

/* ---- scalar / string descriptor ------------------------------------- */
struct dsc$descriptor {
    unsigned short dsc$w_length;   /* length (S/D/T), maximum (VS)     */
    unsigned char  dsc$b_dtype;
    unsigned char  dsc$b_class;
    char          *dsc$a_pointer;
};
#define dsc$descriptor_s  dsc$descriptor
#define dsc$descriptor_d  dsc$descriptor
#define dsc$descriptor_vs dsc$descriptor   /* pointer -> varying string  */
#define dsc$descriptor_z  dsc$descriptor

/* body of a varying string (class VS): current length + text           */
/* dsc$t_body[1] is the pre-C99 idiom of OpenVMS headers; the real length
 * is the maximum in the descriptor's dsc$w_length */
struct dsc$varying {
    unsigned short dsc$w_curlen;
    char           dsc$t_body[1];
};

/* decimal string / scaled scalar */
struct dsc$descriptor_sd {
    unsigned short dsc$w_length;
    unsigned char  dsc$b_dtype;
    unsigned char  dsc$b_class;
    char          *dsc$a_pointer;
    signed char    dsc$b_scale;
    unsigned char  dsc$b_digits;
    unsigned char  dsc$b_rsvd[2];
};

/* procedure descriptor */
struct dsc$descriptor_p {
    unsigned short dsc$w_length;
    unsigned char  dsc$b_dtype;
    unsigned char  dsc$b_class;
    void         (*dsc$a_pointer)(void);
};

/* ---- array descriptors (A and NCA share Block 1) ------------------------ */
/* the bit-field struct exists for source compatibility; VMSRT itself reads
 * the byte with memcpy and the DSC$M_ masks (bit-field layout is up to the
 * compiler) */
struct dsc$aflags {
    unsigned char           : 3;
    unsigned char dsc$v_fl_binscale : 1;
    unsigned char dsc$v_fl_redim    : 1;
    unsigned char dsc$v_fl_column   : 1;
    unsigned char dsc$v_fl_coeff    : 1;
    unsigned char dsc$v_fl_bounds   : 1;
};

struct dsc$descriptor_a {
    unsigned short    dsc$w_length;    /* element length in bytes       */
    unsigned char     dsc$b_dtype;
    unsigned char     dsc$b_class;     /* DSC$K_CLASS_A or _NCA         */
    char             *dsc$a_pointer;   /* first byte of the array       */
    signed char       dsc$b_scale;
    unsigned char     dsc$b_digits;
    struct dsc$aflags dsc$b_aflags;
    unsigned char     dsc$b_dimct;     /* number of dimensions          */
    unsigned int      dsc$l_arsize;    /* total size in bytes           */
    /* Block 2: char *dsc$a_a0; int dsc$l_m[dimct] (A) or
     *          int dsc$l_s[dimct] (NCA, byte strides)
     * Block 3: int dsc$l_l1, dsc$l_u1, ... dsc$l_ln, dsc$l_un            */
};
#define dsc$descriptor_nca dsc$descriptor_a

/* For declaring a descriptor of a known dimension count. Code that gets a
 * descriptor from elsewhere must not assume this n: Block 3 follows the
 * actual dimct multipliers, so its offset depends on dsc$b_dimct. */
/* Complete array descriptor type for n dimensions (layout-compatible
 * with struct dsc$descriptor_a followed by Blocks 2 and 3).            */
#define DSC$DESCRIPTOR_A_TYPE(n)                                         \
    struct {                                                             \
        unsigned short    dsc$w_length;                                  \
        unsigned char     dsc$b_dtype;                                   \
        unsigned char     dsc$b_class;                                   \
        char             *dsc$a_pointer;                                 \
        signed char       dsc$b_scale;                                   \
        unsigned char     dsc$b_digits;                                  \
        struct dsc$aflags dsc$b_aflags;                                  \
        unsigned char     dsc$b_dimct;                                   \
        unsigned int      dsc$l_arsize;                                  \
        char             *dsc$a_a0;                                      \
        int               dsc$l_m[(n)];   /* multipliers or strides  */  \
        struct { int dsc$l_l, dsc$l_u; } dsc$bounds[(n)];                \
    }

/* bytes needed for an array descriptor with n dimensions */
#define DSC$K_A_SIZE(n) \
    (sizeof(struct dsc$descriptor_a) + sizeof(char *) + 12u * (unsigned)(n))

/* ---- 64-bit descriptors (DSC64$) -------------------------------------- */
struct dsc64$descriptor {
    unsigned short dsc64$w_mbo;      /* must be 1                          */
    unsigned char  dsc64$b_dtype;
    unsigned char  dsc64$b_class;
    int            dsc64$l_mbmo;     /* must be -1                         */
    uint64_t       dsc64$q_length;
    char          *dsc64$pq_pointer;
};
#define dsc64$descriptor_s dsc64$descriptor

/*
 * $IS_DESC64 - does this descriptor pointer address a 64-bit (DSC64$)
 * descriptor rather than a 32-bit one? It is the test the OpenVMS
 * $IS_DESC64 macro makes, and it is what lets one routine accept either
 * form: a 64-bit descriptor carries an MBO ("must be one") word of 1 where
 * a 32-bit descriptor keeps its length, and an MBMO ("must be minus one")
 * longword of -1 four bytes further on.
 *
 * WHAT IT CAN AND CANNOT TELL ON THIS PORT.
 *   - On OpenVMS the longword at offset 4 of a 32-bit descriptor is its
 *     data pointer, and a length of 1 with a pointer of 0xFFFFFFFF never
 *     denotes real data: the test is sound for both forms.
 *   - On this 64-bit port the data pointer is native (8 bytes) and offset 4
 *     of a 32-bit descriptor is 4 bytes of compiler PADDING (see the struct
 *     above). Padding has no defined content. Measured (x86-64): GCC -O0
 *     leaves stack contents there for $DESCRIPTOR_D, clang -O0 for
 *     $DESCRIPTOR_S, GCC -O1 for an initialiser with variables, and every
 *     compiler for a descriptor filled field by field; only a descriptor
 *     with static storage, or one zeroed as a whole before its fields are
 *     set, has zeros there. A 32-bit descriptor of length 1 whose padding
 *     happens to hold -1 - what a 64-bit descriptor leaves behind in a
 *     stack slot - satisfies this test.
 *   So: the macro is TRUE for every 64-bit descriptor, and for a 32-bit
 *   one its answer is only as good as that descriptor's padding. VMSRT's
 *   own routines therefore do NOT use it to decide how to read a descriptor
 *   they are given (str.c, src_of); the form is said by the routine that is
 *   called. Use it on descriptors whose construction you control.
 *
 * d is read only through the 64-bit overlay to reach the two marker fields
 * at their fixed offsets (0 and 4); it does not assume d is in fact 64-bit.
 * d is evaluated more than once, so pass a plain descriptor pointer.
 */
#define $IS_DESC64(d) \
    (((const struct dsc64$descriptor *) (const void *) (d))->dsc64$w_mbo == 1 \
  && ((const struct dsc64$descriptor *) (const void *) (d))->dsc64$l_mbmo == -1)

/* ---- initialisation macros ---------------------------------------------- */
#define $DESCRIPTOR(name, string) \
    struct dsc$descriptor name = { sizeof(string) - 1, DSC$K_DTYPE_T, \
                                   DSC$K_CLASS_S, (char *) (string) }
#define $DESCRIPTOR_S(name, ptr, len) \
    struct dsc$descriptor name = { (unsigned short) (len), DSC$K_DTYPE_T, \
                                   DSC$K_CLASS_S, (char *) (ptr) }
#define $DESCRIPTOR_D(name) \
    struct dsc$descriptor name = { 0, DSC$K_DTYPE_T, DSC$K_CLASS_D, 0 }
#define $DESCRIPTOR64(name, string) \
    struct dsc64$descriptor name = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, \
                                     sizeof(string) - 1, (char *) (string) }

#endif /* __DESCRIP_LOADED */
