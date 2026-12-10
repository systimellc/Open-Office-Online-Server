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
 * vrt_sys.h - the operating-system primitives of the parts of VMSRT that
 * run threads of their own: ASTs and event flags (ast.c), $ENQ/$DEQ
 * (enq.c) and the farm lock manager (farm*.c). One implementation for
 * POSIX (Linux), one for Windows, as in vrt_plat.h.
 *
 * Why a header of its own and not more of vrt_plat.h: vrt_plat.h is what
 * the core (zones, descriptors, STR$) needs, and the core is also built
 * against the Win32 emulation of test/winsim, which knows only the calls
 * the core makes. Condition variables, threads, a monotonic clock and
 * random bytes are needed only here; keeping them apart keeps the core's
 * dependencies - and the emulation - as small as they were.
 *
 *   pthread_cond_t     -> CONDITION_VARIABLE with an SRW lock (vrt$$mutex);
 *                         timed waits on the monotonic clock on both
 *   pthread_create     -> CreateThread; threads are never joined
 *   CLOCK_MONOTONIC    -> GetTickCount64 (milliseconds, never goes back)
 *   getrandom          -> BCryptGenRandom with the system's preferred RNG
 */
#ifndef VRT_SYS_H
#define VRT_SYS_H

#include "vrt_plat.h"

#ifdef _WIN32
#  include <bcrypt.h>

typedef CONDITION_VARIABLE vrt$$cond;

/* a thread routine: declared with this macro, it has the signature the
 * system wants (DWORD WINAPI f(LPVOID) / void *f(void *)); VRT$THREAD_END
 * is its return statement */
#  define VRT$THREAD_RTN(name, arg) DWORD WINAPI name(LPVOID arg)
#  define VRT$THREAD_END return 0
typedef LPTHREAD_START_ROUTINE vrt$$thread_rtn;

/*
* Function: vrt$$cond_init
*
* Description: Makes c a condition variable no thread waits on (Windows:
*              InitializeConditionVariable).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_init(vrt$$cond *c) { InitializeConditionVariable(c); }

/*
* Function: vrt$$cond_wait
*
* Description: Releases m, waits until c is signalled, takes m again (Windows:
*              SleepConditionVariableSRW, exclusive). As with every condition
*              variable the wait can end without a signal: the caller loops on
*              its predicate.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          vrt$$cond *   -               IN/OUT
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_wait(vrt$$cond *c, vrt$$mutex *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }

/*
* Function: vrt$$cond_wait_ms
*
* Description: As vrt$$cond_wait, at most ms milliseconds. 1 if the time ran
*              out, 0 otherwise (a signal, or a spurious wake-up).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          vrt$$cond *   -               IN/OUT
*       m          vrt$$mutex *  -               IN/OUT
*       ms         uint32_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$cond_wait_ms(vrt$$cond *c, vrt$$mutex *m, uint32_t ms)
{
    if (SleepConditionVariableSRW(c, m, ms, 0)) return 0;
    return GetLastError() == ERROR_TIMEOUT;
}

/*
* Function: vrt$$cond_signal
*
* Description: Wakes one thread waiting on c, if any.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: Signals events or other threads (WakeConditionVariable).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_signal(vrt$$cond *c) { WakeConditionVariable(c); }

/*
* Function: vrt$$cond_broadcast
*
* Description: Wakes every thread waiting on c.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: Signals events or other threads (WakeAllConditionVariable).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_broadcast(vrt$$cond *c) { WakeAllConditionVariable(c); }

/*
* Function: vrt$$thread_start
*
* Description: Starts rtn(arg) in a thread of its own, which nobody joins (its
*              handle is closed at once). 1 if it runs, 0 if it could not be
*              started.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       rtn        vrt$$thread_rtn  -               IN
*       arg        void *           -               IN/OUT
*
* Side effects: Starts threads (CreateThread).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$thread_start(vrt$$thread_rtn rtn, void *arg)
{
    HANDLE h = CreateThread(NULL, 0, rtn, arg, 0, NULL);
    if (!h) return 0;
    CloseHandle(h);
    return 1;
}

/*
* Function: vrt$$mono_ms
*
* Description: Milliseconds on a clock that never goes back and does not follow
*              changes of the time of day (GetTickCount64): what timeouts,
*              heartbeats and leases are measured with.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t vrt$$mono_ms(void) { return (uint64_t) GetTickCount64(); }

/*
* Function: vrt$$sleep_ms
*
* Description: Lets the calling thread sleep ms milliseconds.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ms         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$sleep_ms(uint32_t ms) { Sleep(ms); }

/*
* Function: vrt$$random
*
* Description: Fills n bytes at p from the system's cryptographic random number
*              generator (BCryptGenRandom, the system-preferred RNG). 1 if all
*              n bytes are random, 0 if the system could not give them - the
*              caller then fails instead of going on with predictable bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's nonces and keys)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$random(void *p, size_t n)
{
    return n <= 0xFFFFFFFFu &&
           BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR) p, (ULONG) n, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

#else /* POSIX */
#  include <pthread.h>
#  include <time.h>
#  include <errno.h>
#  include <sys/random.h>
#  include <signal.h>

typedef pthread_cond_t vrt$$cond;

#  define VRT$THREAD_RTN(name, arg) void *name(void *arg)
#  define VRT$THREAD_END return NULL
typedef void *(*vrt$$thread_rtn)(void *);

/*
* Function: vrt$$cond_init
*
* Description: Makes c a condition variable no thread waits on, whose timed
*              waits run on CLOCK_MONOTONIC: a change of the time of day must
*              not shorten or lengthen a heartbeat or a lease.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_init(vrt$$cond *c)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}

/*
* Function: vrt$$cond_wait
*
* Description: Releases m, waits until c is signalled, takes m again
*              (pthread_cond_wait). The caller loops on its predicate.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          vrt$$cond *   -               IN/OUT
*       m          vrt$$mutex *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_wait(vrt$$cond *c, vrt$$mutex *m) { pthread_cond_wait(c, m); }

/*
* Function: vrt$$cond_wait_ms
*
* Description: As vrt$$cond_wait, at most ms milliseconds on CLOCK_MONOTONIC (c
*              must come from vrt$$cond_init). 1 if the time ran out, 0
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          vrt$$cond *   -               IN/OUT
*       m          vrt$$mutex *  -               IN/OUT
*       ms         uint32_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$cond_wait_ms(vrt$$cond *c, vrt$$mutex *m, uint32_t ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += (time_t) (ms / 1000u);
    ts.tv_nsec += (long) (ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(c, m, &ts) == ETIMEDOUT;
}

/*
* Function: vrt$$cond_signal
*
* Description: Wakes one thread waiting on c, if any.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: Signals events or other threads (pthread_cond_signal).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_signal(vrt$$cond *c) { pthread_cond_signal(c); }

/*
* Function: vrt$$cond_broadcast
*
* Description: Wakes every thread waiting on c.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          vrt$$cond *  -               IN/OUT
*
* Side effects: Signals events or other threads (pthread_cond_broadcast).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$cond_broadcast(vrt$$cond *c) { pthread_cond_broadcast(c); }

/*
* Function: vrt$$thread_start
*
* Description: Starts rtn(arg) in a detached thread of its own, with every
*              signal blocked (signals belong to the program's own threads, as
*              in ast.c). 1 if it runs, 0 if it could not be started.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       rtn        vrt$$thread_rtn  -               IN
*       arg        void *           -               IN/OUT
*
* Side effects: Starts threads (pthread_create).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$thread_start(vrt$$thread_rtn rtn, void *arg)
{
    pthread_attr_t a;
    pthread_t t;
    sigset_t all, old;
    int rc;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    rc = pthread_create(&t, &a, rtn, arg);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&a);
    return rc == 0;
}

/*
* Function: vrt$$mono_ms
*
* Description: Milliseconds on CLOCK_MONOTONIC: never goes back, does not
*              follow changes of the time of day.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline uint64_t vrt$$mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) ts.tv_nsec / 1000000u;
}

/*
* Function: vrt$$sleep_ms
*
* Description: Lets the calling thread sleep ms milliseconds (nanosleep, again
*              after an interruption).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ms         uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (threads of their own on Windows)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline void vrt$$sleep_ms(uint32_t ms)
{
    struct timespec ts, rem;
    ts.tv_sec = (time_t) (ms / 1000u);
    ts.tv_nsec = (long) (ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &rem) != 0 && errno == EINTR) ts = rem;
}

/*
* Function: vrt$$random
*
* Description: Fills n bytes at p from the kernel's random number generator
*              (getrandom, blocking until it is seeded). 1 if all n bytes are
*              random, 0 if not - the caller then fails instead of going on
*              with predictable bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's nonces and keys)
*
* Copyright: (C) Bruli, 2026
*
*/
static inline int vrt$$random(void *p, size_t n)
{
    unsigned char *b = (unsigned char *) p;
    while (n) {
        ssize_t k = getrandom(b, n, 0);
        if (k < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        b += k;
        n -= (size_t) k;
    }
    return 1;
}
#endif

#endif
