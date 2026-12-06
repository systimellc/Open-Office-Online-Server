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
 * vrt_plat.h - the few operating-system primitives the VMSRT core needs,
 * with one implementation for POSIX (Linux) and one for Windows.
 *
 * Why a header of inline wrappers and not a platform file: the core uses
 * only mutexes, one-time initialisation and thread-local storage. On Linux
 * these stay exactly the pthread calls the code used before the port, so
 * the Linux build behaves as before; on Windows they map to the native
 * primitives with the same semantics:
 *
 *   pthread_mutex_t (default, not recursive)  -> SRWLOCK (exclusive mode,
 *        not recursive either: a second lock by the same thread deadlocks
 *        on both systems, so lock-order bugs show up the same way)
 *   pthread_once                              -> InitOnceExecuteOnce
 *   __thread                                  -> __declspec(thread)
 *        where _MSC_VER is defined (cl.exe, clang-cl); __thread with GCC,
 *        MinGW included, which ignores __declspec(thread)
 *
 * Page mapping (mmap/VirtualAlloc) and the random key are used only by
 * vm_zone.c and live there, next to the code that depends on their exact
 * behaviour.
 */
#ifndef VRT_PLAT_H
#define VRT_PLAT_H

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN 1
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX 1              /* no min/max macros from windows.h */
#  endif
#  include <windows.h>

typedef SRWLOCK vrt$$mutex;
#  define VRT$MUTEX_INITIALIZER SRWLOCK_INIT
/*
* Function: vrt$$mutex_init
*
* Description: Makes m an unlocked mutex (Windows: an SRW lock).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_init(vrt$$mutex *m)    { InitializeSRWLock(m); }
/*
* Function: vrt$$mutex_lock
*
* Description: Locks the mutex m, waiting until it is free (Windows: exclusive
*              SRW lock).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_lock(vrt$$mutex *m)    { AcquireSRWLockExclusive(m); }
/*
* Function: vrt$$mutex_unlock
*
* Description: Unlocks the mutex m (Windows: releases the SRW lock).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_unlock(vrt$$mutex *m)  { ReleaseSRWLockExclusive(m); }
/*
* Function: vrt$$mutex_destroy
*
* Description: Nothing to do on Windows: an SRW lock owns no kernel object.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_destroy(vrt$$mutex *m) { (void) m; }

typedef INIT_ONCE vrt$$once_t;
#  define VRT$ONCE_INIT INIT_ONCE_STATIC_INIT

/* The routine travels in a small box rather than as the context pointer
 * itself: converting a function pointer to PVOID is not portable C. */
typedef struct { void (*fn)(void); } vrt$$once_box;

/*
* Function: vrt$$once_tramp
*
* Description: The InitOnceExecuteOnce callback: calls the function in the box
*              param. Inline, so that files that never call vrt$$once get no
*              unused copy.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       once       PINIT_ONCE  -               IN
*       param      PVOID       -               IN
*       ctx        PVOID *     -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline BOOL CALLBACK vrt$$once_tramp(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void) once;
    (void) ctx;
    ((vrt$$once_box *) param)->fn();
    return TRUE;
}

/*
* Function: vrt$$once
*
* Description: Runs fn once per process for the control word once, however many
*              threads ask (Windows: InitOnceExecuteOnce, with fn carried in a
*              box through the trampoline vrt$$once_tramp).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       once       vrt$$once_t *   -               IN/OUT
*       fn         void (*)(void)  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$once(vrt$$once_t *once, void (*fn)(void))
{
    vrt$$once_box box;
    box.fn = fn;
    InitOnceExecuteOnce(once, vrt$$once_tramp, &box, NULL);
}

#  if defined(_MSC_VER)
#    define VRT$TLS __declspec(thread)
#  else
#    define VRT$TLS __thread
#  endif

#else /* POSIX */
#  include <pthread.h>

typedef pthread_mutex_t vrt$$mutex;
#  define VRT$MUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER
/*
* Function: vrt$$mutex_init
*
* Description: Makes m an unlocked mutex (POSIX: pthread_mutex_init with
*              default attributes).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_init(vrt$$mutex *m)    { pthread_mutex_init(m, NULL); }
/*
* Function: vrt$$mutex_lock
*
* Description: Locks the mutex m, waiting until it is free (POSIX).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_lock(vrt$$mutex *m)    { pthread_mutex_lock(m); }
/*
* Function: vrt$$mutex_unlock
*
* Description: Unlocks the mutex m (POSIX).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_unlock(vrt$$mutex *m)  { pthread_mutex_unlock(m); }
/*
* Function: vrt$$mutex_destroy
*
* Description: Releases what the system holds for the mutex m (POSIX:
*              pthread_mutex_destroy).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$mutex_destroy(vrt$$mutex *m) { pthread_mutex_destroy(m); }

typedef pthread_once_t vrt$$once_t;
#  define VRT$ONCE_INIT PTHREAD_ONCE_INIT
/*
* Function: vrt$$once
*
* Description: Runs fn once per process for the control word once, however many
*              threads ask (POSIX: pthread_once).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       once       vrt$$once_t *   -               IN/OUT
*       fn         void (*)(void)  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Author      Implementor  What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$once(vrt$$once_t *once, void (*fn)(void)) { pthread_once(once, fn); }

#  define VRT$TLS __thread
#endif

/* printf-style format checking where the compiler offers it */
#if defined(__GNUC__) || defined(__clang__)
#  define VRT$PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#  define VRT$PRINTF(fmt, args)
#endif

#endif
