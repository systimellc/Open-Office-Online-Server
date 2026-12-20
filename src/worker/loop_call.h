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
 * loop_call.h - has a function run in the thread of LibreOffice's main loop
 *
 * Why the worker's calls into LibreOffice are made in that thread is told
 * in lokworker.c ("where the calls into LibreOffice are made"). This file
 * is how: the main loop's window gets a window procedure of the worker's
 * in front of its own; a call is a message posted to that window, and the
 * thread that asks waits for an event the procedure sets.
 *
 * Part of lokworker.c, kept in a file of its own for one reason: it was
 * written without a Windows to run it on, and what can be wrong in it
 * without Windows being wrong - a call made twice or not at all, a wait
 * that ends early or never, a result read before it is written, the wrong
 * window taken - can be found without Windows. test/loop_call_test.c
 * includes this file with a stand-in for the few functions of Windows it
 * uses: windows that belong to threads, a message loop, events. What has
 * to be there before the #include:
 *
 *   the types and constants of <windows.h> used below (the test brings
 *   its own), and GetCurrentThreadId, GetCurrentProcessId, CreateEventW,
 *   SetEvent, WaitForSingleObject, Sleep, SetLastError, GetLastError;
 *   dsc.h;
 *   typedef int (*loop_fn)(void *arg) - what can be handed over.
 *
 * The functions of user32 are not called by name: the worker does not
 * link to user32 and looks them up when LibreOffice has loaded it. They
 * come in a loop_api.
 *
 * Three threads meet here, and each piece of the state below says whose
 * it is:
 *
 *   the asking thread - the worker's own, the only one that calls
 *   loop_take() and, from outside a call, on_loop();
 *   the loop's thread - LibreOffice's main thread, which runs loop_proc()
 *   and the calls;
 *   the worker's watch thread, which only wants to know, at a time of its
 *   own choosing, which thread the loop's is and why calls are not handed
 *   over (loop_seen()).
 */
#ifndef WOPI_LOOP_CALL_H
#define WOPI_LOOP_CALL_H

/* a number from the range Windows leaves to applications; the procedure
 * goes by the address in the message as well, so that a message with
 * this number that is somebody else's is passed on like any other */
#define LOOP_CALL_MSG (WM_APP + 0x2A7)

/* how many windows of the class one search looks at before it gives up:
 * every worker on the desktop has one, and the service runs a handful of
 * workers at a time */
#define LOOP_WINDOWS_MAX 256u

/* How often loop_take() searches for the window, and how long it waits
 * between two searches: at most two seconds, and only when the first
 * search misses. Seen on Windows Server 2025 (1.0.1430): right after the
 * service had started - the first workers on a new desktop, the warm
 * workers starting LibreOffice beside them - a worker found no window of
 * its own of the class, made its calls itself, and its spreadsheet hung
 * as the first server's did; the same worker a few minutes later, and
 * every edit session, found it. LibreOffice creates the window before
 * LibreOfficeKit returns (vcl/win/app/salinst.cxx, CreateSalInstance,
 * from the main thread's InitVCL; desktop/source/lib/init.cxx waits for
 * the main thread to be ready), so the window was there. A search goes
 * from window to window in the desktop's order and can miss one while the
 * windows change under it - a window of another worker that goes away
 * ends it early (loop_search); which it was is not known yet. Searching
 * again costs nothing when the first search finds the window, and what
 * the searches saw is kept for the report of a step that hangs
 * (loop_stats; lokworker.c, watch_search). */
#define LOOP_SEARCHES   20u
#define LOOP_SEARCH_MS  100u

/* what FindWindowExW reports when the window to search after is gone */
#define LOOP_ERROR_INVALID_WINDOW 1400u

typedef HWND (WINAPI *u_find_fn)(HWND, HWND, LPCWSTR, LPCWSTR);
typedef DWORD (WINAPI *u_owner_fn)(HWND, LPDWORD);
typedef LONG_PTR (WINAPI *u_getlong_fn)(HWND, int);
typedef LONG_PTR (WINAPI *u_setlong_fn)(HWND, int, LONG_PTR);
typedef LRESULT (WINAPI *u_callproc_fn)(WNDPROC, HWND, UINT, WPARAM, LPARAM);
typedef BOOL (WINAPI *u_post_fn)(HWND, UINT, WPARAM, LPARAM);
typedef DWORD (WINAPI *u_msgwait_fn)(DWORD, const HANDLE *, BOOL, DWORD, DWORD);
typedef BOOL (WINAPI *u_peek_fn)(LPMSG, HWND, UINT, UINT, UINT);

typedef struct loop_api {
    u_find_fn find;                 /* FindWindowExW                        */
    u_owner_fn owner;               /* GetWindowThreadProcessId             */
    u_getlong_fn getlong;           /* GetWindowLongPtrW                    */
    u_setlong_fn setlong;           /* SetWindowLongPtrW                    */
    u_callproc_fn pass;             /* CallWindowProcW                      */
    u_post_fn post;                 /* PostMessageW                         */
    u_msgwait_fn wait;              /* MsgWaitForMultipleObjects            */
    u_peek_fn peek;                 /* PeekMessageW                         */
} loop_api;

/* Set by the asking thread in loop_take() before the window's procedure is
 * replaced, and not changed afterwards: the loop's thread reads them from
 * the first message on. */
static loop_api g_loop;             /* as loop_take() was given it          */
static WNDPROC g_loop_orig;         /* the procedure LibreOffice gave the
                                       window                               */
static HANDLE g_loop_done;          /* set when a call has been made        */

/* The asking thread's: the main loop's window, once its procedure is
 * loop_proc; NULL: the calls are made where they are asked for. The
 * loop's thread reads it only inside a call (a call made from inside a
 * call), which the asking thread is waiting for at that time. */
static HWND g_loop_wnd;

/* Written by the asking thread and read by all three. Single words, set
 * and read as such (loop_because, loop_seen), because the watch thread
 * reads them when it pleases. */
static DWORD g_loop_tid;            /* the thread that owns the window;
                                       0: no window found (yet)             */
static const struct dsc$descriptor *g_loop_why; /* why the calls are not
                                       handed over, for a look at a step
                                       that hangs; NULL while they are      */
static unsigned g_loop_searches;    /* the searches loop_take() made        */
static unsigned g_loop_cut;         /* ... of them ended early, by a window
                                       that went away under them            */
static unsigned g_loop_others;      /* windows of the class of other
                                       processes the last of them saw       */
/* the class searched for, once g_loop holds what the search calls - set
 * last, with release order, and read with acquire order: the watch thread
 * may search too (loop_census), and finds g_loop complete when it finds
 * this set */
static const wchar_t *g_loop_class;

/* The call that is on its way. One at a time: only the asking thread
 * hands calls over, and it waits for each. Written by that thread before
 * it posts the message and read by the loop's thread when it gets the
 * message; the result goes the other way before the event is set. Posting
 * a message and waiting for an event are system calls, and they are what
 * orders the two threads' views of this memory - there is no lock. */
static struct {
    loop_fn fn;                     /* NULL: none under way                 */
    void *arg;
    int result;
} g_loop_call;

/*
* Function: loop_because
*
* Description: Records why the calls into LibreOffice are not handed to its
*              main loop (why: a constant), for a look at a step that hangs;
*              NULL when they are.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       why        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why is not a
*               valid descriptor.
*               Changes g_loop_why.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void loop_because(const struct dsc$descriptor *why)
{
    DSC_IN_OPT(why);
    __atomic_store_n(&g_loop_why, why, __ATOMIC_RELAXED);
}

/*
* Function: loop_seen
*
* Description: For the watch thread: the thread of the main loop (0: not known)
*              and, returned, why calls are not handed over to it (NULL: they
*              are). The two are read one after the other, not as a pair - they
*              are for a line of text about a process that stands still.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tid        DWORD *   -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *loop_seen(DWORD *tid)
{
    *tid = __atomic_load_n(&g_loop_tid, __ATOMIC_RELAXED);
    return __atomic_load_n(&g_loop_why, __ATOMIC_RELAXED);
}

/*
* Function: loop_stats
*
* Description: For the watch thread: how loop_take()'s search for the window
*              went - how many searches it made (0: none yet), how many of them
*              a window that went away ended early, how many windows of the
*              class of other processes the last one saw. Read one after the
*              other, as loop_seen's are.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       searches   unsigned *  -               OUT
*       cut        unsigned *  -               OUT
*       others     unsigned *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (how the searches went, for the report of a step that hangs)
*
* Copyright: (C) Bruli, 2026
*
*/
static void loop_stats(unsigned *searches, unsigned *cut, unsigned *others)
{
    *searches = __atomic_load_n(&g_loop_searches, __ATOMIC_RELAXED);
    *cut = __atomic_load_n(&g_loop_cut, __ATOMIC_RELAXED);
    *others = __atomic_load_n(&g_loop_others, __ATOMIC_RELAXED);
}

/*
* Function: loop_search
*
* Description: One search through the top-level windows of class class_name on
*              the desktop, in their order, for the one of this process: its
*              handle into *found and its thread into *tid (NULL and 0: none),
*              the windows of other processes it passed into *others, and into
*              *cut whether the search ended early - FindWindowExW finds the
*              window after the one it is given, and fails with
*              ERROR_INVALID_WINDOW_HANDLE when that one has gone meanwhile, as
*              a worker's does when the worker ends. The last error is set to 0
*              before each call, so that a 0 after a NULL is the end of the
*              windows and nothing else. At most LOOP_WINDOWS_MAX windows are
*              looked at: a guard against a list that does not end. g_loop
*              holds the functions.
*
* Parameters:
*
*       Parameter   Datatype    const/volatile  Input/Output/Both
*       class_name  wchar_t *   const           IN
*       found       HWND *      -               OUT
*       tid         DWORD *     -               OUT
*       others      unsigned *  -               OUT
*       cut         int *       -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (one search; a search cut short by a window that went away told)
*
* Copyright: (C) Bruli, 2026
*
*/
static void loop_search(const wchar_t *class_name, HWND *found, DWORD *tid, unsigned *others, int *cut)
{
    DWORD me = GetCurrentProcessId(), pid, t;
    HWND h = NULL;
    unsigned seen = 0;
    int more = 1;
    *found = NULL;
    *tid = 0;
    *others = 0;
    *cut = 0;
    while (more && !*found && seen < LOOP_WINDOWS_MAX) {
        SetLastError(0);
        h = g_loop.find(NULL, h, class_name, NULL);
        seen++;
        more = h != NULL;
        if (!more) {
            *cut = GetLastError() == LOOP_ERROR_INVALID_WINDOW;
        } else {
            pid = 0;
            t = g_loop.owner(h, &pid);
            if (t && pid == me) {
                *found = h;
                *tid = t;
            } else {
                (*others)++;
            }
        }
    }
}

/*
* Function: loop_census
*
* Description: For the watch thread, at a step that hangs: the windows of the
*              main loop's class on the desktop now (returned; one search, as
*              loop_search makes it), and in *tid the thread of the one of this
*              process, 0 if there is none - which tells a window that was not
*              there when loop_take() looked from one it did not find. 0 and 0
*              before loop_take() has been given its functions.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tid        DWORD *   -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the windows of the class now, for the report of a step that hangs)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned loop_census(DWORD *tid)
{
    const wchar_t *cls = __atomic_load_n(&g_loop_class, __ATOMIC_ACQUIRE);
    HWND found = NULL;
    unsigned others = 0;
    int cut = 0;
    *tid = 0;
    if (cls) loop_search(cls, &found, tid, &others, &cut);
    return others + (found ? 1u : 0u);
}

/*
* Function: loop_proc
*
* Description: The window procedure in front of LibreOffice's: runs in the
*              loop's thread, called by the loop for each message of that
*              window - and by Windows for each message another thread sends to
*              it, which is how LibreOffice's other threads ask its main thread
*              for things. All of them go to LibreOffice's procedure as they
*              came.
*
*              The call is taken out of g_loop_call before it is made. A call
*              can last long, and LibreOffice runs its loop inside it (it waits
*              that way for a document's parts to load): a second message for
*              the same call, if one ever came, would find nothing to do and be
*              passed on.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          HWND      -               IN
*       msg        UINT      -               IN
*       wp         WPARAM    -               IN
*       lp         LPARAM    -               IN
*
* Side effects: Changes g_loop_call.
*               Signals events or other threads (SetEvent).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static LRESULT CALLBACK loop_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == LOOP_CALL_MSG && lp == (LPARAM) (uintptr_t) &g_loop_call && g_loop_call.fn) {
        loop_fn fn = g_loop_call.fn;
        g_loop_call.fn = NULL;                    /* one message, one call */
        g_loop_call.result = fn(g_loop_call.arg);
        SetEvent(g_loop_done);
        return 0;
    }
    return g_loop.pass(g_loop_orig, h, msg, wp, lp);
}

/*
* Function: loop_take
*
* Description: Finds the main loop's window - the one of class class_name that
*              belongs to this process - and puts loop_proc in front of its
*              procedure. Called once, by the asking thread. Up to
*              LOOP_SEARCHES searches (loop_search), LOOP_SEARCH_MS apart,
*              until one finds the window; what they saw is kept for the watch
*              thread (loop_stats). Whatever fails leaves g_loop_wnd NULL and
*              on_loop() calling directly, with the reason in g_loop_why.
*
* Parameters:
*
*       Parameter   Datatype    const/volatile  Input/Output/Both
*       api         loop_api *  const           IN
*       class_name  wchar_t *   const           IN
*
* Side effects: Changes g_loop, g_loop_class, g_loop_cut, g_loop_done,
*               g_loop_orig, g_loop_others, g_loop_searches, g_loop_tid and
*               g_loop_wnd.
*               Through loop_because: changes g_loop_why.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-20  Bruli       Claude       Up to LOOP_SEARCHES searches, 100 ms apart; what they saw kept (loop_stats)
*
* Copyright: (C) Bruli, 2026
*
*/
static void loop_take(const loop_api *api, const wchar_t *class_name)
{
    static const $DESCRIPTOR(y_window, "this process has no window of the main loop's class");
    static const $DESCRIPTOR(y_own, "the main loop is the worker's own thread");
    static const $DESCRIPTOR(y_event, "no event could be created");
    static const $DESCRIPTOR(y_proc, "the window's procedure could not be replaced");
    DWORD tid = 0;
    HWND found = NULL;
    LONG_PTR orig, prev;
    unsigned searches = 0, cuts = 0, others = 0;
    int cut = 0;
    mem_move(&g_loop, api, sizeof g_loop);
    __atomic_store_n(&g_loop_class, class_name, __ATOMIC_RELEASE);
    loop_because(&y_window);
    /* the top-level windows of that class - other workers share the
     * desktop, and theirs are of the same class - searched again a little
     * later while the window is not found (LOOP_SEARCHES) */
    while (!found && searches < LOOP_SEARCHES) {
        if (searches) Sleep(LOOP_SEARCH_MS);
        loop_search(class_name, &found, &tid, &others, &cut);
        searches++;
        cuts += cut ? 1u : 0u;
        __atomic_store_n(&g_loop_searches, searches, __ATOMIC_RELAXED);
        __atomic_store_n(&g_loop_cut, cuts, __ATOMIC_RELAXED);
        __atomic_store_n(&g_loop_others, others, __ATOMIC_RELAXED);
    }
    if (!found) return;
    /* known from here on, whatever follows: it is what tells the watch
     * thread which of the threads is LibreOffice's main loop */
    __atomic_store_n(&g_loop_tid, tid, __ATOMIC_RELAXED);
    loop_because(&y_own);
    if (tid == GetCurrentThreadId()) return;
    loop_because(&y_event);
    g_loop_done = CreateEventW(NULL, FALSE, FALSE, NULL);     /* resets itself, not set */
    if (!g_loop_done) return;
    /* From the moment the procedure is replaced, loop_proc is called by
     * the other thread, at any time: what it reads has to be in place
     * before, the window's own procedure above all. */
    loop_because(&y_proc);
    orig = g_loop.getlong(found, GWLP_WNDPROC);
    if (!orig) return;
    g_loop_orig = (WNDPROC) orig;
    prev = g_loop.setlong(found, GWLP_WNDPROC, (LONG_PTR) loop_proc);
    if (!prev) return;                            /* refused: the window is as it was */
    g_loop_wnd = found;
    loop_because(NULL);
}

/*
* Function: on_loop
*
* Description: Runs fn(arg) in the thread of LibreOffice's main loop and
*              returns what it returned; in the calling thread if there is no
*              such loop to ask (see loop_take), or if the caller is that
*              thread already - a call made from inside a call. It does not
*              return before the call has been made: whatever fn works on is
*              the caller's, often on its stack.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       fn         loop_fn   -               IN
*       arg        void *    -               IN/OUT
*
* Side effects: Changes g_loop_call and g_loop_wnd.
*               Calls fn, which the caller passed: what that does is the
*               caller's.
*               Through loop_because: changes g_loop_why.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int on_loop(loop_fn fn, void *arg)
{
    if (!g_loop_wnd || GetCurrentThreadId() == g_loop_tid) return fn(arg);
    g_loop_call.arg = arg;
    g_loop_call.result = 0;
    g_loop_call.fn = fn;
    if (!g_loop.post(g_loop_wnd, LOOP_CALL_MSG, 0, (LPARAM) (uintptr_t) &g_loop_call)) {
        /* not posted, so the loop will not make this call: it is made
         * here, as are the ones after it. A window that takes no message
         * is gone, or its thread's queue is full - there is no loop left
         * that could be asked. */
        static const $DESCRIPTOR(y_gone, "a message to the main loop's window could not be posted");
        g_loop_call.fn = NULL;
        g_loop_wnd = NULL;
        loop_because(&y_gone);
        return fn(arg);
    }
    /* No time limit here: the service has one for the worker as a whole,
     * and a worker that gave up waiting could do nothing but end.
     *
     * While it waits, this thread takes delivery of what other threads
     * send to its windows - the very thing whose absence, the other way
     * round, is why the call is not made here. Whether this thread owns a
     * window at all is LibreOffice's business: it was this thread that
     * started LibreOffice. PM_NOREMOVE takes nothing out of the queue;
     * asking is what lets the system deliver. */
    for (;;) {
        DWORD w = g_loop.wait(1, &g_loop_done, FALSE, INFINITE, QS_SENDMESSAGE);
        if (w == WAIT_OBJECT_0) break;
        if (w == WAIT_OBJECT_0 + 1) {
            MSG m;
            g_loop.peek(&m, NULL, 0, 0, PM_NOREMOVE);
            continue;
        }
        /* The wait itself failed. Without it, then, but not without
         * waiting: the call is under way in the other thread and works on
         * what this thread gave it. A wait that keeps failing is a worker
         * that stands still until the service ends it - the better of the
         * two ways this can go. */
        while (WaitForSingleObject(g_loop_done, INFINITE) != WAIT_OBJECT_0)
            Sleep(50);
        break;
    }
    return g_loop_call.result;
}

#endif
