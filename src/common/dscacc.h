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
 * dscacc.h - every read and write of data, through its descriptor
 *
 * The server does no pointer arithmetic and indexes no pointer and no
 * array of its own (README, coding standard 21). An address and an index
 * next to it are two numbers that nothing ties together: a wrong one reads
 * or writes beyond the data, and C does not notice. A descriptor carries
 * its length with its address, so a routine handed one can check every
 * offset against it. The routines here are those checks, and the only
 * code of the server that turns a descriptor into an address and an
 * index into a byte:
 *
 *   - bytes of a 64-bit descriptor (a file, a request, a buffer): rd_u8,
 *     rd_le16/32/64, rd_be16/32/64 read a number at an offset; wr_u8,
 *     wr_le16/32/64, wr_be16/32/64 write one. Multi-byte values are put
 *     together and taken apart byte by byte: no word is read from an
 *     address that may not be aligned for it;
 *   - characters of a 32-bit descriptor (a text): ch_at, ch_put; the
 *     UTF-16 code units of a wide text (Windows' wchar_t, two bytes, the
 *     low one first): w_at, w_put; a wide text the system hands over with
 *     a NUL and no length is measured once, by wz_len; an address the
 *     system wrote into a block of ours is used only once dsc64_holds has
 *     found what it points to inside the block;
 *   - arrays: an array descriptor (DSC$K_CLASS_A, one dimension) holds the
 *     element length and the size of the whole array. arr_get and arr_put
 *     copy one element by its index; arr_u8 ... arr_u64, arr_int, arr_sz
 *     and arr_ptr read a scalar element, and their arr_set_ partners write
 *     one; arr_elem describes one element's bytes with a 64-bit descriptor
 *     (a GUID handed on as a descriptor). The memory of an array is either
 *     the caller's (arr_view, ARR_OF, $ARRAY: a local, a global, a field,
 *     a constant table) or the zone's (arr_get1, arr_grow, arr_free1,
 *     zeroed when it is handed out).
 *
 * An offset or an index outside the descriptor is a program error: the
 * caller checks what it reads against the data's length before it reads
 * (a data error is the caller's to find and to refuse), so an access that
 * still falls outside is code that is wrong, and it ends the process with
 * a report and a stack dump (PROGRAM_ERROR_IF, README coding standard 20).
 * So does an array descriptor that is not one (ARR_IN), and an element
 * copied with a length other than the array's own.
 *
 * clang checks the rule (-Wunsafe-buffer-usage, `make check-buffers` and
 * test/wincheck.sh): it reports every pointer arithmetic and every index
 * into a pointer or an array. The routines below are the code it is told
 * to accept - the region between the two unsafe_buffer_usage pragmas -
 * because each of them checks first; nothing else of the server is.
 */
#ifndef DSCACC_H
#define DSCACC_H

#include <stdint.h>
#include <stddef.h>
#include "dsc.h"
#include <libdef.h>
#include <ssdef.h>

/* An array descriptor for the storage of a local, a global or a field
 * declared as an array (not a pointer): its element length and count are
 * the compiler's own, so they cannot be typed wrong. */
#define ARR_OF(a, storage) \
    arr_view(&(a), (storage), sizeof (storage)[0], sizeof (storage) / sizeof (storage)[0])

/* The same as an initialiser, for a static or a constant table:
 *     static const uint8_t k_bits_[] = { ... };
 *     static const $ARRAY(k_bits, k_bits_);                                */
#define $ARRAY(name, storage)                                                                 \
    struct dsc$descriptor_a name = { (unsigned short) sizeof (storage)[0], DSC$K_DTYPE_Z,     \
                                     DSC$K_CLASS_A, (char *) (storage), 0, 0, { 0 }, 1,        \
                                     (unsigned int) sizeof (storage) }

/* An empty array of elements of type, valid from the start - for a table
 * that arr_get1 fills later and arr_free1 empties again:
 *     static $ARRAY_EMPTY(g_threads, HANDLE);                               */
#define $ARRAY_EMPTY(name, type)                                                              \
    struct dsc$descriptor_a name = { (unsigned short) sizeof(type), DSC$K_DTYPE_Z, DSC$K_CLASS_A, \
                                     (char *) 0, 0, 0, { 0 }, 1, 0 }

/* A 64-bit descriptor of the bytes of a constant, a local or a field declared
 * as an array - a GUID, a signature: its length is the compiler's sizeof.
 *     static const uint8_t k_sig_[8] = { ... };
 *     static const $BYTES64(k_sig, k_sig_);                                  */
#define $BYTES64(name, storage)                                                               \
    struct dsc64$descriptor name = { 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1,                     \
                                     (uint64_t) sizeof (storage), (char *) (storage) }

/* a: an array descriptor of one dimension that describes memory or nothing */
#define ARR_IN(a) PROGRAM_ERROR_IF(!arr_ok(a), "an invalid array descriptor: " #a)

#if defined(__clang__)
#pragma clang unsafe_buffer_usage begin
#endif

/*
* Function: arr_ok
*
* Description: 1 where a is an array descriptor this file reads and writes:
*              class A, one dimension, an element length, and either no memory
*              and size 0, or memory and a size that is a whole number of
*              elements. 0 for anything else, NULL included. What ARR_IN asks.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int arr_ok(const struct dsc$descriptor_a *a)
{
    return a && a->dsc$b_class == DSC$K_CLASS_A && a->dsc$b_dimct == 1u && a->dsc$w_length > 0u &&
           (a->dsc$a_pointer ? a->dsc$l_arsize % a->dsc$w_length == 0u : a->dsc$l_arsize == 0u);
}

/*
* Function: rd_bytes
*
* Description: The n bytes (1 to 8) of s from offset off, the first in bits 0
*              to 7 of the result, the next in 8 to 15 and so on -
*              little-endian order, put together byte by byte. A range outside
*              s is a program error. The worker of the rd_ routines.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t rd_bytes(const struct dsc64$descriptor *s, uint64_t off, unsigned int n)
{
    DSC64_IN(s);
    uint64_t have = s->dsc64$pq_pointer ? s->dsc64$q_length : 0, v = 0;
    const unsigned char *p = (const unsigned char *) s->dsc64$pq_pointer;
    unsigned int i;
    /* off and n against the length, written as what is left: no sum that
     * could wrap (README, coding standard 13) */
    PROGRAM_ERROR_IF(n == 0u || n > 8u || off > have || n > have - off, "a read outside its descriptor");
    for (i = 0; i < n; i++) v |= (uint64_t) p[off + i] << (8u * i);
    return v;
}

/*
* Function: wr_bytes
*
* Description: The n bytes (1 to 8) of v, bits 0 to 7 first, into d from offset
*              off - little-endian order, one byte at a time. A range outside d
*              is a program error. The worker of the wr_ routines. d must
*              describe memory that may be written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*       n          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_bytes(const struct dsc64$descriptor *d, uint64_t off, uint64_t v, unsigned int n)
{
    DSC64_IN(d);
    uint64_t have = d->dsc64$pq_pointer ? d->dsc64$q_length : 0;
    unsigned char *p = (unsigned char *) d->dsc64$pq_pointer;
    unsigned int i;
    PROGRAM_ERROR_IF(n == 0u || n > 8u || off > have || n > have - off, "a write outside its descriptor");
    for (i = 0; i < n; i++) p[off + i] = (unsigned char) (v >> (8u * i));
}

/*
* Function: rd_swap
*
* Description: v with its n low bytes (2, 4 or 8) in the opposite order: what
*              turns a little-endian value of rd_bytes into a big-endian one,
*              and back for wr_bytes.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       v          uint64_t      -               IN
*       n          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t rd_swap(uint64_t v, unsigned int n)
{
    uint64_t r = 0;
    unsigned int i;
    for (i = 0; i < n; i++) r |= ((v >> (8u * i)) & 0xFFu) << (8u * (n - 1u - i));
    return r;
}

/*
* Function: rd_u8
*
* Description: The byte of s at offset off (0 to 255). Outside s: a program
*              error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int rd_u8(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return (unsigned int) rd_bytes(s, off, 1u);
}
/*
* Function: rd_le16
*
* Description: The little-endian 16-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t rd_le16(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return (uint32_t) rd_bytes(s, off, 2u);
}
/*
* Function: rd_le32
*
* Description: The little-endian 32-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t rd_le32(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return (uint32_t) rd_bytes(s, off, 4u);
}
/*
* Function: rd_le64
*
* Description: The little-endian 64-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t rd_le64(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return rd_bytes(s, off, 8u);
}
/*
* Function: rd_be16
*
* Description: The big-endian 16-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t rd_be16(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return (uint32_t) rd_swap(rd_bytes(s, off, 2u), 2u);
}
/*
* Function: rd_be32
*
* Description: The big-endian 32-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t rd_be32(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return (uint32_t) rd_swap(rd_bytes(s, off, 4u), 4u);
}
/*
* Function: rd_be64
*
* Description: The big-endian 64-bit number of s at offset off. Outside s: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t rd_be64(const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    return rd_swap(rd_bytes(s, off, 8u), 8u);
}
/*
* Function: wr_u8
*
* Description: The byte v (its low 8 bits) into d at offset off. Outside d: a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_u8(const struct dsc64$descriptor *d, uint64_t off, unsigned int v)
{
    DSC64_IN(d);
    wr_bytes(d, off, (uint64_t) v, 1u);
}
/*
* Function: wr_le16
*
* Description: v as a little-endian 16-bit number into d at offset off. Outside
*              d: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_le16(const struct dsc64$descriptor *d, uint64_t off, uint32_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, (uint64_t) v, 2u);
}
/*
* Function: wr_le32
*
* Description: v as a little-endian 32-bit number into d at offset off. Outside
*              d: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_le32(const struct dsc64$descriptor *d, uint64_t off, uint32_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, (uint64_t) v, 4u);
}
/*
* Function: wr_le64
*
* Description: v as a little-endian 64-bit number into d at offset off. Outside
*              d: a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_le64(const struct dsc64$descriptor *d, uint64_t off, uint64_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, v, 8u);
}
/*
* Function: wr_be16
*
* Description: v as a big-endian 16-bit number into d at offset off. Outside d:
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_be16(const struct dsc64$descriptor *d, uint64_t off, uint32_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, rd_swap((uint64_t) v, 2u), 2u);
}
/*
* Function: wr_be32
*
* Description: v as a big-endian 32-bit number into d at offset off. Outside d:
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_be32(const struct dsc64$descriptor *d, uint64_t off, uint32_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, rd_swap((uint64_t) v, 4u), 4u);
}
/*
* Function: wr_be64
*
* Description: v as a big-endian 64-bit number into d at offset off. Outside d:
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_be64(const struct dsc64$descriptor *d, uint64_t off, uint64_t v)
{
    DSC64_IN(d);
    wr_bytes(d, off, rd_swap(v, 8u), 8u);
}

/*
* Function: rd_eq
*
* Description: 1 where the bytes of s from offset off are what - all of them,
*              inside s; 0 where they differ or would reach past s. A
*              comparison, not a read the caller has checked: a file whose
*              signature is cut short is simply not that file.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       what       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s or what
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int rd_eq(const struct dsc64$descriptor *s, uint64_t off, const struct dsc64$descriptor *what)
{
    DSC64_IN(s);
    DSC64_IN(what);
    uint64_t have = s->dsc64$pq_pointer ? s->dsc64$q_length : 0;
    uint64_t n = what->dsc64$pq_pointer ? what->dsc64$q_length : 0;
    return off <= have && n <= have - off &&
           (n == 0u || mem_eq(s->dsc64$pq_pointer + off, what->dsc64$pq_pointer, (size_t) n));
}

/*
* Function: rd_get
*
* Description: Copies the n bytes of s from offset off to dst - a local or a
*              field of n bytes, passed with its sizeof. A range the caller
*              checked: outside s, it is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        void *              -               OUT
*       n          size_t              -               IN
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void rd_get(void *dst, size_t n, const struct dsc64$descriptor *s, uint64_t off)
{
    DSC64_IN(s);
    int in = dsc64_get(dst, n, s, off);
    PROGRAM_ERROR_IF(!in, "a read outside its descriptor");
}

/*
* Function: wr_set
*
* Description: Copies the bytes of src into d from offset off. A range the
*              caller checked: one that does not fit in d is a program error. d
*              must describe memory that may be written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       src        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d or src are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void wr_set(const struct dsc64$descriptor *d, uint64_t off, const struct dsc64$descriptor *src)
{
    DSC64_IN(d);
    DSC64_IN(src);
    /* the descriptor is not changed, the memory it describes is: dsc64_put
     * takes it without const */
    int in = dsc64_put((struct dsc64$descriptor *) d, off, src);
    PROGRAM_ERROR_IF(!in, "a write outside its descriptor");
}

/*
* Function: ch_at
*
* Description: The character (byte, 0 to 255) at index i of the text s, which
*              has dsc$w_length of them. An index outside s is a program error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       i          size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int ch_at(const struct dsc$descriptor *s, size_t i)
{
    DSC_IN(s);
    PROGRAM_ERROR_IF(i >= (size_t) s->dsc$w_length, "a character outside its text");
    return (unsigned int) (unsigned char) s->dsc$a_pointer[i];
}

/*
* Function: ch_put
*
* Description: The character c (its low 8 bits) at index i of the text s, which
*              must describe memory that may be written. An index outside s is
*              a program error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       i          size_t            -               IN
*       c          unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void ch_put(const struct dsc$descriptor *s, size_t i, unsigned int c)
{
    DSC_IN(s);
    PROGRAM_ERROR_IF(i >= (size_t) s->dsc$w_length, "a character outside its text");
    s->dsc$a_pointer[i] = (char) (unsigned char) c;
}

/*
* Function: w_at
*
* Description: The UTF-16 code unit at index i of the wide text w (two bytes a
*              unit, the low byte first - what Windows' wchar_t holds; the
*              class D buffers of dsc_get_w and dsc_to_w). The unit is put
*              together from its two bytes: no read that needs an alignment. An
*              index outside w is a program error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  const           IN
*       i          size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int w_at(const struct dsc$descriptor *w, size_t i)
{
    DSC_IN(w);
    PROGRAM_ERROR_IF(i >= (size_t) w->dsc$w_length / 2u, "a code unit outside its text");
    return (unsigned int) (unsigned char) w->dsc$a_pointer[2u * i] |
           (unsigned int) (unsigned char) w->dsc$a_pointer[2u * i + 1u] << 8;
}

/*
* Function: w_put
*
* Description: The UTF-16 code unit c (its low 16 bits) at index i of the wide
*              text w, as w_at reads it; w must describe memory that may be
*              written. An index outside w is a program error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  const           IN
*       i          size_t            -               IN
*       c          unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void w_put(const struct dsc$descriptor *w, size_t i, unsigned int c)
{
    DSC_IN(w);
    PROGRAM_ERROR_IF(i >= (size_t) w->dsc$w_length / 2u, "a code unit outside its text");
    w->dsc$a_pointer[2u * i] = (char) (unsigned char) c;
    w->dsc$a_pointer[2u * i + 1u] = (char) (unsigned char) (c >> 8);
}

/*
* Function: dsc64_holds
*
* Description: 1 if the n bytes at p lie inside the memory s describes, else 0
*              (NULL, an empty s, or a place outside it). For an address the
*              system writes into a buffer of ours together with what it points
*              to - HTTP.sys's request, whose headers, URL and body are in the
*              same block: the system is not trusted (README, rule 18), and a
*              pointer of its that leaves the block is a request that is
*              refused, never memory that is read. The comparison is of
*              numbers: no pointer is formed outside s.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       p          void *              const           IN
*       n          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int dsc64_holds(const struct dsc64$descriptor *s, const void *p, uint64_t n)
{
    DSC64_IN(s);
    uint64_t base = (uint64_t) (uintptr_t) s->dsc64$pq_pointer, at = (uint64_t) (uintptr_t) p;
    return p && s->dsc64$pq_pointer && at >= base && at - base <= s->dsc64$q_length &&
           n <= s->dsc64$q_length - (at - base);
}

/* The longest wide text Windows has (a UNICODE_STRING counts its bytes in
 * 16 bits): no text the system hands over without a length is measured
 * past it. */
#define WZ_MAX 32767u

/*
* Function: wz_len
*
* Description: The number of code units of a wide text the system handed over
*              with a NUL at its end and without a length - a word of the
*              command line, a string the system allocated, the name in a
*              structure of its own (WIN32_FIND_DATAW.cFileName) - not counting
*              the NUL, and no more than max (the field's size, or WZ_MAX). The
*              one place where such a text is measured: from here on its length
*              travels with it (a view, dsc_from_w), as dsc64_from_z does for
*              the narrow texts of LibreOffice.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       z          wchar_t *  const           IN
*       max        size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t wz_len(const wchar_t *z, size_t max)
{
    size_t n = 0;
    PROGRAM_ERROR_IF(!z, "no wide text to measure");
    while (n < max && z[n]) n++;
    return n;
}

/*
* Function: arr_view
*
* Description: Makes a describe count elements of elen bytes each at p: memory
*              that is the caller's and stays the caller's (a local, a global,
*              a field). No elements and no memory make an empty array. Use
*              ARR_OF for storage declared as an array, so that the compiler
*              gives both numbers; an array larger than a 32-bit size can
*              describe is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  -               OUT
*       p          void *              const           IN
*       elen       size_t              -               IN
*       count      size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_view(struct dsc$descriptor_a *a, const void *p, size_t elen, size_t count)
{
    PROGRAM_ERROR_IF(elen == 0u || elen > 0xFFFFu || count > 0xFFFFFFFFu / elen,
                     "an array no array descriptor can describe");
    mem_fill(a, 0, sizeof *a);
    a->dsc$w_length = (unsigned short) elen;
    a->dsc$b_dtype = DSC$K_DTYPE_Z;
    a->dsc$b_class = DSC$K_CLASS_A;
    a->dsc$b_dimct = 1u;
    a->dsc$a_pointer = count && p ? (char *) p : (char *) 0;
    a->dsc$l_arsize = count && p ? (unsigned int) (elen * count) : 0u;
}

/*
* Function: arr_count
*
* Description: The number of elements of the array a: 0 for an empty one.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t arr_count(const struct dsc$descriptor_a *a)
{
    ARR_IN(a);
    return (size_t) a->dsc$l_arsize / a->dsc$w_length;
}

/*
* Function: arr_get1
*
* Description: Makes a describe count elements of elen bytes each, from the
*              zone, all zero. a must be empty (arr_view of nothing, or freed):
*              an array that still holds memory is not overwritten, because
*              that would lose the block. SS$_NORMAL, LIB$_INSVIRMEM where the
*              zone has no room, LIB$_BADBLOSIZ for more elements than a 32-bit
*              size can describe (a count that came with data); a is then
*              empty. count 0 makes an empty array. elen is a sizeof: 0 or more
*              than 65535 is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  -               IN/OUT
*       elen       size_t              -               IN
*       count      size_t              -               IN
*       zone       unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int arr_get1(struct dsc$descriptor_a *a, size_t elen, size_t count, unsigned int zone)
{
    ARR_IN(a);
    void *p = (void *) 0;
    unsigned int st = SS$_NORMAL;
    PROGRAM_ERROR_IF(a->dsc$a_pointer != (char *) 0, "an array that still holds memory");
    PROGRAM_ERROR_IF(elen == 0u || elen > 0xFFFFu, "an element length no array descriptor holds");
    if (count > 0xFFFFFFFFu / elen) {
        st = LIB$_BADBLOSIZ;
    } else if (count) {
        p = zalloc(zone, elen * count);
        if (p) mem_fill(p, 0, elen * count);
        else st = LIB$_INSVIRMEM;
    }
    arr_view(a, p, elen, p ? count : 0u);
    return st;
}

/*
* Function: arr_free1
*
* Description: Gives the memory of arr_get1 or arr_grow back to the zone,
*              zeroed first, and leaves a empty. An empty a is left alone. Only
*              for the zone's arrays, never a view.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  -               IN/OUT
*       zone       unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_free1(struct dsc$descriptor_a *a, unsigned int zone)
{
    ARR_IN(a);
    size_t elen = a->dsc$w_length;
    if (a->dsc$a_pointer) {
        mem_fill(a->dsc$a_pointer, 0, a->dsc$l_arsize);
        zfree(zone, a->dsc$a_pointer);
    }
    arr_view(a, (void *) 0, elen, 0u);
}

/*
* Function: arr_grow
*
* Description: Makes a, an array of the zone (or empty), count elements long:
*              its elements kept, the new ones zero. Shorter than it is,
*              nothing changes. SS$_NORMAL, LIB$_INSVIRMEM (a unchanged), or
*              LIB$_BADBLOSIZ for more than a 32-bit size can describe.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  -               IN/OUT
*       count      size_t              -               IN
*       zone       unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int arr_grow(struct dsc$descriptor_a *a, size_t count, unsigned int zone)
{
    ARR_IN(a);
    struct dsc$descriptor_a bigger;
    size_t elen = a->dsc$w_length, have = (size_t) a->dsc$l_arsize / elen;
    unsigned int st = SS$_NORMAL;
    if (count > have) {
        arr_view(&bigger, (void *) 0, elen, 0u);
        st = arr_get1(&bigger, elen, count, zone);
        if ($VMS_STATUS_SUCCESS(st)) {
            if (have) mem_move(bigger.dsc$a_pointer, a->dsc$a_pointer, a->dsc$l_arsize);
            arr_free1(a, zone);
            mem_move(a, &bigger, sizeof *a);
        }
    }
    return st;
}

/*
* Function: arr_get
*
* Description: Copies element i of a into the elen bytes at dst - a local of
*              the element's type, passed with its sizeof. An index outside a,
*              or an elen other than a's element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       dst        void *              -               OUT
*       elen       size_t              -               IN
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_get(void *dst, size_t elen, const struct dsc$descriptor_a *a, size_t i)
{
    ARR_IN(a);
    PROGRAM_ERROR_IF(elen != a->dsc$w_length, "an element copied with another length than its array's");
    PROGRAM_ERROR_IF(i >= (size_t) a->dsc$l_arsize / elen, "an index outside its array");
    mem_move(dst, a->dsc$a_pointer + i * elen, elen);
}

/*
* Function: arr_put
*
* Description: Copies the elen bytes at src - a local of the element's type,
*              passed with its sizeof - into element i of a, which must
*              describe memory that may be written. An index outside a, or an
*              elen other than a's element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       src        void *              const           IN
*       elen       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_put(const struct dsc$descriptor_a *a, size_t i, const void *src, size_t elen)
{
    ARR_IN(a);
    PROGRAM_ERROR_IF(elen != a->dsc$w_length, "an element copied with another length than its array's");
    PROGRAM_ERROR_IF(i >= (size_t) a->dsc$l_arsize / elen, "an index outside its array");
    mem_move(a->dsc$a_pointer + i * elen, src, elen);
}

/*
* Function: arr_elem
*
* Description: Makes v describe the bytes of element i of a (a view: a's
*              memory), to hand one element on as a descriptor or read it with
*              the rd_ routines. An index outside a is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_elem(struct dsc64$descriptor *v, const struct dsc$descriptor_a *a, size_t i)
{
    ARR_IN(a);
    size_t elen = a->dsc$w_length;
    PROGRAM_ERROR_IF(i >= (size_t) a->dsc$l_arsize / elen, "an index outside its array");
    (void) dsc64_view(v, a->dsc$a_pointer + i * elen, elen);
}

/*
* Function: arr_head
*
* Description: Makes v describe the first n elements of a (a view: a's memory)
*              - the part of a table that is in use, handed on without the room
*              behind it. n more than a holds is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor_a *  -               OUT
*       a          dsc$descriptor_a *  const           IN
*       n          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_head(struct dsc$descriptor_a *v, const struct dsc$descriptor_a *a, size_t n)
{
    ARR_IN(a);
    size_t elen = a->dsc$w_length;
    PROGRAM_ERROR_IF(n > (size_t) a->dsc$l_arsize / elen, "a part longer than its array");
    arr_view(v, a->dsc$a_pointer, elen, n);
}

/*
* Function: arr_tail
*
* Description: Makes v describe the elements of a from index from to its end (a
*              view: a's memory) - a part of a table handed on as an array of
*              its own. from past a's count is a program error; from equal to
*              it gives an empty array.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc$descriptor_a *  -               OUT
*       a          dsc$descriptor_a *  const           IN
*       from       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_tail(struct dsc$descriptor_a *v, const struct dsc$descriptor_a *a, size_t from)
{
    ARR_IN(a);
    size_t elen = a->dsc$w_length, n = (size_t) a->dsc$l_arsize / elen;
    PROGRAM_ERROR_IF(from > n, "a part that begins past its array");
    arr_view(v, from < n ? a->dsc$a_pointer + from * elen : (char *) 0, elen, n - from);
}

/*
* Function: arr_ref
*
* Description: The address of element i of a, whose elements are elen bytes
*              long: for a table of elements too large to copy out and back (an
*              object of a property set being built is some 45 KB), in memory
*              that is not moved or given back while the address is held (a
*              table of fixed room, never grown). The caller uses it as one
*              object of the element type - its fields by name, never for
*              arithmetic. An index outside a, or an elen other than a's
*              element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       elen       size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void *arr_ref(const struct dsc$descriptor_a *a, size_t i, size_t elen)
{
    ARR_IN(a);
    PROGRAM_ERROR_IF(elen != a->dsc$w_length, "an element taken with another length than its array's");
    PROGRAM_ERROR_IF(i >= (size_t) a->dsc$l_arsize / elen, "an index outside its array");
    return a->dsc$a_pointer + i * elen;
}

/*
* Function: arr_bytes
*
* Description: Makes v describe all the bytes of the array a (a view: a's
*              memory), for the rd_ and wr_ routines and the byte routines of
*              dsc.h.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          dsc64$descriptor *  -               OUT
*       a          dsc$descriptor_a *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_bytes(struct dsc64$descriptor *v, const struct dsc$descriptor_a *a)
{
    ARR_IN(a);
    (void) dsc64_view(v, a->dsc$a_pointer, a->dsc$l_arsize);
}

#if defined(__clang__)
#pragma clang unsafe_buffer_usage end
#endif

/* Scalar elements by index, through arr_get and arr_put: the element length
 * is the scalar's own, so an array of another type is refused there. */
/*
* Function: rd_try
*
* Description: The number of n bytes (1 to 8), least significant first, at off
*              in s, into *v - where they lie inside s. Where they do not, 0,
*              and *v is 0: for a place a file names, which may be wrong (a
*              data error, which the caller reports); rd_bytes is for a place
*              the code has already checked, where outside is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       s          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       n          unsigned int        -               IN
*       v          uint64_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int rd_try(const struct dsc64$descriptor *s, uint64_t off, unsigned int n, uint64_t *v)
{
    DSC64_IN(s);
    int in = n >= 1u && n <= 8u && off <= s->dsc64$q_length && n <= s->dsc64$q_length - off;
    *v = in ? rd_bytes(s, off, n) : 0u;
    return in;
}

/*
* Function: utf8_size
*
* Description: The number of bytes (1 to 4) the code point c takes in UTF-8:
*              what a first pass counts before the string is made.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int utf8_size(uint32_t c)
{
    return c < 0x80u ? 1u : c < 0x800u ? 2u : c < 0x10000u ? 3u : 4u;
}

/*
* Function: wr_utf8
*
* Description: The code point c (below 0x110000) as UTF-8 into d from offset
*              off, one byte at a time through the descriptor; the number of
*              bytes written (utf8_size). Room the caller did not count is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       c          uint32_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int wr_utf8(const struct dsc64$descriptor *d, uint64_t off, uint32_t c)
{
    DSC64_IN(d);
    unsigned int n = utf8_size(c);
    if (n == 1u) {
        wr_u8(d, off, c);
    } else if (n == 2u) {
        wr_u8(d, off, 0xC0u | (c >> 6));
        wr_u8(d, off + 1u, 0x80u | (c & 0x3Fu));
    } else if (n == 3u) {
        wr_u8(d, off, 0xE0u | (c >> 12));
        wr_u8(d, off + 1u, 0x80u | ((c >> 6) & 0x3Fu));
        wr_u8(d, off + 2u, 0x80u | (c & 0x3Fu));
    } else {
        wr_u8(d, off, 0xF0u | (c >> 18));
        wr_u8(d, off + 1u, 0x80u | ((c >> 12) & 0x3Fu));
        wr_u8(d, off + 2u, 0x80u | ((c >> 6) & 0x3Fu));
        wr_u8(d, off + 3u, 0x80u | (c & 0x3Fu));
    }
    return n;
}

/*
* Function: arr_u8
*
* Description: Element i of a, an array of bytes. An index outside a, or an
*              array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline unsigned int arr_u8(const struct dsc$descriptor_a *a, size_t i)
{
    uint8_t v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_u8
*
* Description: v (its low 8 bits) into element i of a, an array of bytes. An
*              index outside a, or an array of another element length, is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_u8(const struct dsc$descriptor_a *a, size_t i, unsigned int v)
{
    uint8_t b = (uint8_t) v;
    arr_put(a, i, &b, sizeof b);
}
/*
* Function: arr_u16
*
* Description: Element i of a, an array of 16-bit numbers. An index outside a,
*              or an array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t arr_u16(const struct dsc$descriptor_a *a, size_t i)
{
    uint16_t v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_u16
*
* Description: v (its low 16 bits) into element i of a, an array of 16-bit
*              numbers. An index outside a, or an array of another element
*              length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_u16(const struct dsc$descriptor_a *a, size_t i, uint32_t v)
{
    uint16_t b = (uint16_t) v;
    arr_put(a, i, &b, sizeof b);
}
/*
* Function: arr_u32
*
* Description: Element i of a, an array of 32-bit numbers. An index outside a,
*              or an array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint32_t arr_u32(const struct dsc$descriptor_a *a, size_t i)
{
    uint32_t v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_u32
*
* Description: v into element i of a, an array of 32-bit numbers. An index
*              outside a, or an array of another element length, is a program
*              error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          uint32_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_u32(const struct dsc$descriptor_a *a, size_t i, uint32_t v)
{
    arr_put(a, i, &v, sizeof v);
}
/*
* Function: arr_u64
*
* Description: Element i of a, an array of 64-bit numbers. An index outside a,
*              or an array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t arr_u64(const struct dsc$descriptor_a *a, size_t i)
{
    uint64_t v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_u64
*
* Description: v into element i of a, an array of 64-bit numbers. An index
*              outside a, or an array of another element length, is a program
*              error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          uint64_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_u64(const struct dsc$descriptor_a *a, size_t i, uint64_t v)
{
    arr_put(a, i, &v, sizeof v);
}
/*
* Function: arr_int
*
* Description: Element i of a, an array of int. An index outside a, or an array
*              of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int arr_int(const struct dsc$descriptor_a *a, size_t i)
{
    int v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_int
*
* Description: v into element i of a, an array of int. An index outside a, or
*              an array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          int                 -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_int(const struct dsc$descriptor_a *a, size_t i, int v)
{
    arr_put(a, i, &v, sizeof v);
}
/*
* Function: arr_sz
*
* Description: Element i of a, an array of size_t. An index outside a, or an
*              array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline size_t arr_sz(const struct dsc$descriptor_a *a, size_t i)
{
    size_t v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_sz
*
* Description: v into element i of a, an array of size_t. An index outside a,
*              or an array of another element length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_sz(const struct dsc$descriptor_a *a, size_t i, size_t v)
{
    arr_put(a, i, &v, sizeof v);
}
/*
* Function: arr_ptr
*
* Description: Element i of a, an array of addresses (of control blocks,
*              descriptors, functions): the address is copied, nothing is done
*              with it. An index outside a, or an array of another element
*              length, is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void *arr_ptr(const struct dsc$descriptor_a *a, size_t i)
{
    void *v;
    arr_get(&v, sizeof v, a, i);
    return v;
}
/*
* Function: arr_set_ptr
*
* Description: The address v into element i of a, an array of addresses. An
*              index outside a, or an array of another element length, is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       v          void *              const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void arr_set_ptr(const struct dsc$descriptor_a *a, size_t i, const void *v)
{
    arr_put(a, i, &v, sizeof v);
}

#endif
