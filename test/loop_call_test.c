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
 * loop_call_test.c - runs src/worker/loop_call.h, on Linux
 *
 * loop_call.h is how the worker has LibreOffice's main thread make its
 * calls, on Windows: it puts a window procedure in front of the one of
 * LibreOffice's main loop, posts a message per call and waits for an
 * event. It was written without a Windows to run it on, and it is the
 * path every conversion takes. So the part of it that is logic is run
 * here, against a stand-in for the part of Windows it uses:
 *
 *   windows that belong to a thread and have a procedure that can be
 *   replaced;
 *   a queue of posted messages per thread, and a loop that takes them
 *   out and calls the window's procedure - the main loop;
 *   messages sent from one thread to a window of another: the sender
 *   waits until the owner asks for messages, as on Windows;
 *   events that reset themselves, and the wait for an event or a sent
 *   message.
 *
 * The file under test is included as it is; its functions of user32 are
 * the stand-in's (it takes them as a table anyway), and the handful it
 * calls by name are defined here under those names.
 *
 * What is tried: which window is taken, among those of other processes;
 * a search that a window of another worker going away ends early, and a
 * window that is found only by a later search - each searched again, and
 * counted for the report of a step that hangs; what the watch thread
 * counts on the desktop then; everything that can keep the worker from
 * taking it, each with the reason it then gives; that a call runs in the loop's thread, once, with
 * its argument, and its result comes back - twenty thousand times in a
 * row, and with other threads posting and sending to the same window all
 * the while; that every other message reaches LibreOffice's procedure
 * unchanged and its answer the sender, a message with the call's own
 * number included; a call from inside a call; a loop run from inside a
 * call, as LibreOffice does while it loads; that the asking thread takes
 * delivery of what is sent to it while it waits; a wait that wakes for
 * nothing, and one that fails; a window that is gone.
 *
 * The program is built twice: with AddressSanitizer and
 * UndefinedBehaviorSanitizer, and with ThreadSanitizer - loop_call.h
 * shares memory between two threads without a lock, ordered by the
 * message and the event alone, and that is exactly what ThreadSanitizer
 * judges.
 *
 * What cannot be tried here: whether Windows does what the stand-in does.
 * That the window exists, belongs to the thread that runs LibreOffice's
 * main loop, and takes posted messages, the log of the first server has
 * shown (the worker of 0.2.440 found it and woke the loop through it).
 * That a thread may replace the procedure of a window of another thread
 * of its own process, and that a loop calls the procedure a window has
 * at that moment, is how Windows is documented. The first conversion on
 * Windows shows the rest.
 *
 * Test code: the C library is used freely here, the product rule against
 * it does not apply.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include "dsc.h"

/* ---- what <windows.h> would have supplied ------------------------------- */
typedef int BOOL;
typedef unsigned int UINT;
typedef uint32_t DWORD;
typedef DWORD *LPDWORD;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef intptr_t LONG_PTR;
typedef void *HANDLE;
typedef struct fake_wnd *HWND;
typedef const wchar_t *LPCWSTR;
typedef struct {
    HWND hwnd;
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
} MSG, *LPMSG;
#define WINAPI
#define CALLBACK
typedef LRESULT (CALLBACK *WNDPROC)(HWND, UINT, WPARAM, LPARAM);
#define FALSE 0
#define TRUE 1
#define WM_APP 0x8000
#define GWLP_WNDPROC (-4)
#define QS_SENDMESSAGE 0x0040
#define PM_NOREMOVE 0x0000
#define WAIT_OBJECT_0 0u
#define WAIT_FAILED 0xFFFFFFFFu
#define INFINITE 0xFFFFFFFFu

/* ---- checks -------------------------------------------------------------- */
static unsigned n_checks, n_failed;
static const char *g_scene = "";

static void check(int ok, const char *what, ...)
{
    va_list ap;
    n_checks++;
    if (ok) return;
    n_failed++;
    printf("  FAIL %s: ", g_scene);
    va_start(ap, what);
    vprintf(what, ap);
    va_end(ap);
    printf("\n");
}

/* ======================================================================== */
/* the stand-in
 *
 * One lock and one condition for all of it: every change of state wakes
 * every waiter, which looks again. Slow, simple, and no wake-up can be
 * lost in the stand-in - the ones under test are loop_call.h's.            */
static pthread_mutex_t S = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t C = PTHREAD_COND_INITIALIZER;

/* the threads of the play, by the numbers GetCurrentThreadId gives them */
enum {
    T_ASK = 1,                      /* the worker's thread: this program's own   */
    T_LOOP = 2,                     /* LibreOffice's main loop                   */
    T_WATCH = 3,                    /* the worker's watch thread                 */
    T_OTHER = 4,                    /* some other thread of LibreOffice          */
    T_MAX = 8
};
static _Thread_local DWORD t_tid;
#define MY_PID 4242u

struct fake_wnd {
    const wchar_t *cls;
    DWORD owner, pid;
    WNDPROC proc;
    int alive;
    int destroyed;                  /* gone: no search finds it, and one that
                                       is to go on after it fails             */
    unsigned vanish_after;          /* destroyed by the search after the one
                                       that found it this many times (0: no)  */
    unsigned appear_at;             /* there only from the search with this
                                       number on, counting from 1 (0: always) */
};
#define WND_MAX 8
static struct fake_wnd g_wnd[WND_MAX];
static unsigned g_nwnd;

/* posted messages, per thread that owns the window */
#define Q_MAX 1024u
typedef struct {
    MSG m[Q_MAX];
    unsigned head, n;
} fake_queue;
static fake_queue g_q[T_MAX];

/* sent messages that their receiver has not taken yet, per receiver; each
 * lives on the stack of its sender, who waits */
typedef struct fake_send {
    HWND h;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    LRESULT result;
    int done;
    struct fake_send *next;
} fake_send;
static fake_send *g_sent[T_MAX];

typedef struct fake_event {
    int set;
    struct fake_event *next;
} fake_event;
static fake_event *g_events;

/* messages of the stand-in's own */
#define SYS_QUIT 0x0012u            /* ends the loop                             */
#define MSG_MARK 0x7001u            /* "everything posted before this is done"   */
#define MSG_PROBE 0x7002u           /* posted from inside the replacement        */
#define MSG_GATE 0x7003u            /* keeps the loop busy until the gate opens  */

/* what happened, for the checks; all under S */
static unsigned g_finds, g_getlongs, g_setlongs, g_passes, g_bad_pass, g_posts, g_waits, g_peeks;
static unsigned g_events_made, g_event_sets, g_wfso, g_sleeps, g_bad_args, g_delivered;
static unsigned g_searches;         /* finds that began at the top: searches     */
static _Thread_local DWORD t_last_error;
static HWND g_setlong_wnd;
static unsigned g_mark_posted, g_mark_seen;
static int g_probe_seen, g_probe_orig;
static int g_gate_in, g_gate_open;
static LRESULT g_last_result;

/* what is to go wrong; all under S */
static int g_endless;               /* the list of windows never ends            */
static int g_fail_event, g_fail_getlong, g_fail_setlong, g_fail_post;
static unsigned g_wait_fail;        /* so many waits for "event or message" fail */
static unsigned g_wfso_fail;        /* so many plain waits for the event fail    */
static unsigned g_spurious;         /* so many waits wake with nothing there     */
static int g_probe;                 /* the loop uses the new procedure before
                                       the replacement returns                   */

/* what LibreOffice's procedure got */
typedef struct {
    HWND h;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    DWORD tid;
} seen_msg;
#define LOG_MAX 64u
static seen_msg g_orig_log[LOG_MAX];
static unsigned g_orig_n;
static unsigned g_orig_seq_bad;     /* traffic that arrived out of order         */
static uintptr_t g_orig_seq;

#define ORIG_RESULT(msg) ((LRESULT) (msg) + 0x100000)
#define MSG_TRAFFIC 0x0600u         /* posted in sequence by the traffic thread  */

/* the procedure LibreOffice gave its window */
static LRESULT CALLBACK orig_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    pthread_mutex_lock(&S);
    if (msg == MSG_MARK) {
        g_mark_seen++;
        pthread_cond_broadcast(&C);
    } else if (msg == MSG_PROBE) {
        g_probe_orig++;
    } else if (msg == MSG_GATE) {
        /* LibreOffice's main thread is busy with something of its own:
         * what is posted meanwhile queues up behind it */
        g_gate_in = 1;
        pthread_cond_broadcast(&C);
        while (!g_gate_open) pthread_cond_wait(&C, &S);
    } else {
        if (msg == MSG_TRAFFIC) {
            if (wp != g_orig_seq + 1) g_orig_seq_bad++;
            g_orig_seq = wp;
        }
        if (g_orig_n < LOG_MAX) {
            seen_msg *e = &g_orig_log[g_orig_n];
            e->h = h;
            e->msg = msg;
            e->wp = wp;
            e->lp = lp;
            e->tid = t_tid;
        }
        g_orig_n++;
    }
    pthread_mutex_unlock(&S);
    return ORIG_RESULT(msg);
}

static HWND sys_window(const wchar_t *cls, DWORD owner, DWORD pid)
{
    HWND w;
    if (g_nwnd >= WND_MAX) abort();
    w = &g_wnd[g_nwnd++];
    w->cls = cls;
    w->owner = owner;
    w->pid = pid;
    w->proc = orig_proc;
    w->alive = 1;
    return w;
}

/* called with S held: appends to the queue of the window's thread */
static int enqueue_locked(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    fake_queue *q = &g_q[h->owner];
    MSG *m;
    if (q->n >= Q_MAX) return 0;
    m = &q->m[(q->head + q->n) % Q_MAX];
    m->hwnd = h;
    m->message = msg;
    m->wParam = wp;
    m->lParam = lp;
    q->n++;
    pthread_cond_broadcast(&C);
    return 1;
}

/* called with S held, by a thread that asks for messages: what other
 * threads have sent to its windows is carried out now, each by the
 * procedure its window has at this moment */
static void deliver_locked(void)
{
    while (g_sent[t_tid]) {
        fake_send *s = g_sent[t_tid];
        WNDPROC p = s->h->proc;
        LRESULT r;
        g_sent[t_tid] = s->next;
        pthread_mutex_unlock(&S);
        r = p(s->h, s->msg, s->wp, s->lp);
        pthread_mutex_lock(&S);
        s->result = r;
        s->done = 1;
        g_delivered++;
        pthread_cond_broadcast(&C);
    }
}

/* SendMessage: to a window of the calling thread a plain call, to another
 * thread's a request the sender waits for */
static LRESULT sys_send(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    fake_send s, **pp;
    pthread_mutex_lock(&S);
    if (h->owner == t_tid) {
        WNDPROC p = h->proc;
        pthread_mutex_unlock(&S);
        return p(h, msg, wp, lp);
    }
    s.h = h;
    s.msg = msg;
    s.wp = wp;
    s.lp = lp;
    s.result = 0;
    s.done = 0;
    s.next = NULL;
    for (pp = &g_sent[h->owner]; *pp; pp = &(*pp)->next) {}
    *pp = &s;
    pthread_cond_broadcast(&C);
    while (!s.done) pthread_cond_wait(&C, &S);
    pthread_mutex_unlock(&S);
    return s.result;
}

/* GetMessage */
static void sys_get(MSG *m)
{
    fake_queue *q = &g_q[t_tid];
    pthread_mutex_lock(&S);
    for (;;) {
        deliver_locked();
        if (q->n) break;
        pthread_cond_wait(&C, &S);
    }
    *m = q->m[q->head];
    q->head = (q->head + 1) % Q_MAX;
    q->n--;
    pthread_cond_broadcast(&C);                   /* a poster may wait for room */
    pthread_mutex_unlock(&S);
}

/* DispatchMessage */
static void sys_dispatch(const MSG *m)
{
    WNDPROC p;
    LRESULT r;
    pthread_mutex_lock(&S);
    p = m->hwnd->proc;
    pthread_mutex_unlock(&S);
    r = p(m->hwnd, m->message, m->wParam, m->lParam);
    pthread_mutex_lock(&S);
    g_last_result = r;
    if (m->message == MSG_PROBE) g_probe_seen = 1;
    pthread_cond_broadcast(&C);
    pthread_mutex_unlock(&S);
}

/* a message for the window as some thread of LibreOffice would post it;
 * waits for room instead of failing, so that a test can post many */
static void sys_post(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    pthread_mutex_lock(&S);
    while (g_q[h->owner].n >= Q_MAX / 2) pthread_cond_wait(&C, &S);
    enqueue_locked(h, msg, wp, lp);
    pthread_mutex_unlock(&S);
}

/* returns when the loop has dealt with everything posted to h so far */
static void sys_sync(HWND h)
{
    unsigned mine;
    pthread_mutex_lock(&S);
    while (g_q[h->owner].n >= Q_MAX / 2) pthread_cond_wait(&C, &S);
    mine = ++g_mark_posted;
    enqueue_locked(h, MSG_MARK, 0, 0);
    while (g_mark_seen < mine) pthread_cond_wait(&C, &S);
    pthread_mutex_unlock(&S);
}

static unsigned counted(const unsigned *what)
{
    unsigned v;
    pthread_mutex_lock(&S);
    v = *what;
    pthread_mutex_unlock(&S);
    return v;
}

/* ---- the functions loop_call.h calls by name ------------------------------ */
static DWORD GetCurrentThreadId(void) { return t_tid; }
static DWORD GetCurrentProcessId(void) { return MY_PID; }

static HANDLE CreateEventW(void *security, BOOL manual, BOOL initial, LPCWSTR name)
{
    fake_event *e = NULL;
    pthread_mutex_lock(&S);
    /* loop_call.h relies on an event that resets itself and begins unset */
    if (security || manual || initial || name) g_bad_args++;
    if (!g_fail_event && (e = calloc(1, sizeof *e)) != NULL) {
        e->next = g_events;
        g_events = e;
        g_events_made++;
    }
    pthread_mutex_unlock(&S);
    return e;
}

static BOOL SetEvent(HANDLE h)
{
    pthread_mutex_lock(&S);
    ((fake_event *) h)->set = 1;
    g_event_sets++;
    pthread_cond_broadcast(&C);
    pthread_mutex_unlock(&S);
    return TRUE;
}

static DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    fake_event *e = (fake_event *) h;
    pthread_mutex_lock(&S);
    g_wfso++;
    if (ms != INFINITE) g_bad_args++;
    if (g_wfso_fail) {
        g_wfso_fail--;
        pthread_mutex_unlock(&S);
        return WAIT_FAILED;
    }
    while (!e->set) pthread_cond_wait(&C, &S);
    e->set = 0;
    pthread_mutex_unlock(&S);
    return WAIT_OBJECT_0;
}

static void nap(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long) (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void SetLastError(DWORD e) { t_last_error = e; }
static DWORD GetLastError(void) { return t_last_error; }

static void Sleep(DWORD ms)
{
    (void) ms;
    pthread_mutex_lock(&S);
    g_sleeps++;
    pthread_mutex_unlock(&S);
    nap(1);
}

/* ---- the functions it takes as a table ------------------------------------ */
/* FindWindowExW: the window of the class after the one given, in the
 * table's order. A search begins with no window given; a window that is
 * gone is skipped, and one that is to go on after it fails, with
 * ERROR_INVALID_WINDOW_HANDLE, as Windows does. Windows that are to
 * appear or go away do so as the searches are counted. */
static HWND WINAPI fake_find(HWND parent, HWND after, LPCWSTR cls, LPCWSTR title)
{
    HWND found = NULL;
    unsigned i;
    pthread_mutex_lock(&S);
    g_finds++;
    if (parent || title || !cls) g_bad_args++;
    if (!after) g_searches++;
    if (after && after->destroyed) {
        pthread_mutex_unlock(&S);
        t_last_error = 1400u;
        return NULL;
    }
    i = after ? (unsigned) (after - g_wnd) + 1 : 0;
    if (g_endless && g_nwnd) i %= g_nwnd;         /* the window after the last is the first */
    for (; i < g_nwnd && !found; i++)
        if (g_wnd[i].cls && cls && !wcscmp(g_wnd[i].cls, cls) && !g_wnd[i].destroyed &&
            (!g_wnd[i].appear_at || g_searches >= g_wnd[i].appear_at))
            found = &g_wnd[i];
    /* a worker that ends while the search is past its window: gone before
     * the next call asks for the window after it */
    if (found && found->vanish_after && g_searches >= found->vanish_after) found->destroyed = 1;
    pthread_mutex_unlock(&S);
    return found;
}

/* A window that is going away has no thread any more. What stands in the
 * process's place then is not promised - here it is the asking process's
 * own number, the one answer that would mislead. */
static DWORD WINAPI fake_owner(HWND h, LPDWORD pid)
{
    DWORD t;
    pthread_mutex_lock(&S);
    t = h->alive ? h->owner : 0;
    if (pid) *pid = h->alive ? h->pid : MY_PID;
    pthread_mutex_unlock(&S);
    return t;
}

static LONG_PTR WINAPI fake_getlong(HWND h, int index)
{
    LONG_PTR v;
    pthread_mutex_lock(&S);
    g_getlongs++;
    if (index != GWLP_WNDPROC) g_bad_args++;
    v = g_fail_getlong ? 0 : (LONG_PTR) h->proc;
    pthread_mutex_unlock(&S);
    return v;
}

static LONG_PTR WINAPI fake_setlong(HWND h, int index, LONG_PTR v)
{
    LONG_PTR prev = 0;
    pthread_mutex_lock(&S);
    g_setlongs++;
    g_setlong_wnd = h;
    if (index != GWLP_WNDPROC) g_bad_args++;
    if (!g_fail_setlong) {
        prev = (LONG_PTR) h->proc;
        h->proc = (WNDPROC) v;
        if (g_probe) {
            /* the other thread is quicker than this one: the loop calls
             * the new procedure before the caller has its answer */
            enqueue_locked(h, MSG_PROBE, 0, 0);
            while (!g_probe_seen) pthread_cond_wait(&C, &S);
        }
    }
    pthread_mutex_unlock(&S);
    return prev;
}

/* CallWindowProc; what loop_call.h passes on has to go to LibreOffice's
 * procedure and to nothing else */
static LRESULT WINAPI fake_callproc(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    pthread_mutex_lock(&S);
    g_passes++;
    if (p != orig_proc) g_bad_pass++;
    pthread_mutex_unlock(&S);
    return p == orig_proc ? p(h, msg, wp, lp) : 0;
}

static BOOL WINAPI fake_post(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    BOOL ok;
    pthread_mutex_lock(&S);
    g_posts++;
    ok = h->alive && !g_fail_post && enqueue_locked(h, msg, wp, lp);
    pthread_cond_broadcast(&C);                   /* someone may wait for the count */
    pthread_mutex_unlock(&S);
    return ok;
}

/* MsgWaitForMultipleObjects, as loop_call.h uses it: one event, or a
 * message sent to a window of the waiting thread. A sent message that is
 * waiting ends every such wait until it has been taken (fake_peek) - a
 * caller that does not take it spins here, and the test with it. The
 * message is looked for before the event: the less convenient order. */
static DWORD WINAPI fake_msgwait(DWORD n, const HANDLE *h, BOOL all, DWORD ms, DWORD mask)
{
    fake_event *e = (fake_event *) h[0];
    DWORD r;
    pthread_mutex_lock(&S);
    g_waits++;
    if (n != 1 || all || ms != INFINITE || mask != QS_SENDMESSAGE) g_bad_args++;
    if (g_wait_fail) {
        g_wait_fail--;
        r = WAIT_FAILED;
    } else if (g_spurious) {
        g_spurious--;
        r = WAIT_OBJECT_0 + 1;
    } else {
        for (;;) {
            if (g_sent[t_tid]) { r = WAIT_OBJECT_0 + 1; break; }
            if (e->set) { e->set = 0; r = WAIT_OBJECT_0; break; }
            pthread_cond_wait(&C, &S);
        }
    }
    pthread_mutex_unlock(&S);
    return r;
}

/* PeekMessage without taking a message out: delivers what was sent */
static BOOL WINAPI fake_peek(LPMSG m, HWND h, UINT lo, UINT hi, UINT flags)
{
    fake_queue *q = &g_q[t_tid];
    BOOL has;
    pthread_mutex_lock(&S);
    g_peeks++;
    if (!m || h || lo || hi || flags != PM_NOREMOVE) g_bad_args++;
    deliver_locked();
    has = q->n != 0;
    if (has && m) *m = q->m[q->head];
    pthread_mutex_unlock(&S);
    return has;
}

/* ======================================================================== */
/* the file under test */
typedef int (*loop_fn)(void *arg);
#include "loop_call.h"

static const loop_api fake_api = { fake_find, fake_owner, fake_getlong, fake_setlong,
                                   fake_callproc, fake_post, fake_msgwait, fake_peek };
static const wchar_t k_class[] = L"SALCOMWND";

/* ---- the play -------------------------------------------------------------- */
static pthread_t g_loop_thread;
static int g_loop_runs;

static void *loop_main(void *arg)
{
    (void) arg;
    t_tid = T_LOOP;
    for (;;) {
        MSG m;
        sys_get(&m);
        if (m.message == SYS_QUIT) break;
        sys_dispatch(&m);
    }
    return NULL;
}

static void loop_start(void)
{
    if (pthread_create(&g_loop_thread, NULL, loop_main, NULL)) abort();
    g_loop_runs = 1;
}

/* ends the loop of the scene, if it has one; the window may be "gone",
 * its thread's queue is not */
static void loop_stop(void)
{
    if (!g_loop_runs) return;
    pthread_mutex_lock(&S);
    {
        fake_queue *q = &g_q[T_LOOP];
        MSG *m = &q->m[(q->head + q->n) % Q_MAX];
        if (q->n >= Q_MAX) abort();
        m->hwnd = NULL;
        m->message = SYS_QUIT;
        m->wParam = 0;
        m->lParam = 0;
        q->n++;
        pthread_cond_broadcast(&C);
    }
    pthread_mutex_unlock(&S);
    pthread_join(g_loop_thread, NULL);
    g_loop_runs = 0;
}

/* a new scene: the stand-in empty, and loop_call.h as a process that has
 * just started finds it */
static void scene(const char *name)
{
    loop_stop();
    g_scene = name;
    while (g_events) {
        fake_event *e = g_events;
        g_events = e->next;
        free(e);
    }
    mem_fill(g_wnd, 0, sizeof g_wnd);
    g_nwnd = 0;
    mem_fill(g_q, 0, sizeof g_q);
    mem_fill(g_sent, 0, sizeof g_sent);
    g_finds = g_getlongs = g_setlongs = g_passes = g_bad_pass = g_posts = g_waits = g_peeks = 0;
    g_events_made = g_event_sets = g_wfso = g_sleeps = g_bad_args = g_delivered = 0;
    g_searches = 0;
    t_last_error = 0;
    g_setlong_wnd = NULL;
    g_mark_posted = g_mark_seen = 0;
    g_probe_seen = g_probe_orig = 0;
    g_gate_in = g_gate_open = 0;
    g_last_result = 0;
    g_endless = g_fail_event = g_fail_getlong = g_fail_setlong = g_fail_post = g_probe = 0;
    g_wait_fail = g_wfso_fail = g_spurious = 0;
    mem_fill(g_orig_log, 0, sizeof g_orig_log);
    g_orig_n = g_orig_seq_bad = 0;
    g_orig_seq = 0;

    mem_fill(&g_loop, 0, sizeof g_loop);
    g_loop_orig = NULL;
    g_loop_done = NULL;
    g_loop_wnd = NULL;
    g_loop_tid = 0;
    g_loop_why = NULL;
    g_loop_searches = g_loop_cut = g_loop_others = 0;
    g_loop_class = NULL;
    mem_fill(&g_loop_call, 0, sizeof g_loop_call);
}

/* what loop_take()'s searches saw, as the watch thread reads it */
static void stats_seen(unsigned *searches, unsigned *cut, unsigned *others)
{
    loop_stats(searches, cut, others);
}

/* is the reason loop_call.h gives for not handing calls over this one?
 * NULL: it gives none, the calls are handed over */
static int why_is(const char *text)
{
    DWORD tid;
    const struct dsc$descriptor *d = loop_seen(&tid);
    if (!text) return d == NULL;
    return d && d->dsc$w_length == strlen(text) && !memcmp(d->dsc$a_pointer, text, d->dsc$w_length);
}

static DWORD loop_thread_seen(void)
{
    DWORD tid;
    (void) loop_seen(&tid);
    return tid;
}

/* ---- what is handed over ---------------------------------------------------- */
typedef struct {
    int in;                         /* set by the asking thread               */
    DWORD ran_on;                   /* the rest by whichever thread runs it   */
    unsigned calls;
    int done;
    int inner_result;
    unsigned posts_during;
    HWND to;                        /* a window to send or post to            */
    unsigned sends, sends_ok;
} probe;

#define RESULT_OF(in) ((in) * 7 + 3)

static int fn_probe(void *arg)
{
    probe *p = arg;
    p->ran_on = GetCurrentThreadId();
    p->calls++;
    return RESULT_OF(p->in);
}

/* takes its time, so that a caller who does not wait is found out */
static int fn_slow(void *arg)
{
    probe *p = arg;
    p->ran_on = GetCurrentThreadId();
    nap(30);
    p->calls++;
    p->done = 1;
    return RESULT_OF(p->in);
}

/* makes a call from inside the call */
static int fn_nested(void *arg)
{
    probe *p = arg, inner;
    unsigned before = counted(&g_posts);
    mem_fill(&inner, 0, sizeof inner);
    inner.in = p->in + 1;
    p->ran_on = GetCurrentThreadId();
    p->calls++;
    p->inner_result = on_loop(fn_probe, &inner);
    p->done = inner.calls == 1 && inner.ran_on == p->ran_on;
    p->posts_during = counted(&g_posts) - before;
    return RESULT_OF(p->in);
}

/* sends to a window of the asking thread, which is waiting for this call:
 * LibreOffice's main thread asking the thread that started it for
 * something */
static int fn_sends(void *arg)
{
    probe *p = arg;
    unsigned i;
    p->ran_on = GetCurrentThreadId();
    p->calls++;
    for (i = 0; i < p->sends; i++)
        if (sys_send(p->to, 0x0500 + i, i, 0) == 4711) p->sends_ok++;
    return RESULT_OF(p->in);
}

/* Runs the loop from inside the call, as LibreOffice does while a
 * document loads - with two messages waiting that look like calls: one
 * with the call's own address, one with another. Neither may start a
 * call. A second run of this function would be the proof of the opposite,
 * and does nothing but count. */
static int fn_stray(void *arg)
{
    probe *p = arg;
    MSG m;
    p->ran_on = GetCurrentThreadId();
    if (p->calls++) return -1;
    sys_post(p->to, LOOP_CALL_MSG, 1, (LPARAM) (uintptr_t) &g_loop_call);
    sys_post(p->to, LOOP_CALL_MSG, 2, (LPARAM) (uintptr_t) p);
    sys_get(&m);
    sys_dispatch(&m);
    sys_get(&m);
    sys_dispatch(&m);
    p->done = 1;
    return RESULT_OF(p->in);
}

/* a window of the asking thread's own */
static unsigned g_mine_calls, g_mine_elsewhere;
static LRESULT CALLBACK mine_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    (void) h; (void) msg; (void) wp; (void) lp;
    pthread_mutex_lock(&S);
    g_mine_calls++;
    if (t_tid != T_ASK) g_mine_elsewhere++;
    pthread_mutex_unlock(&S);
    return 4711;
}

/* ---- more threads ----------------------------------------------------------- */
static int g_stop;                  /* under S */

static int stopping(void)
{
    int v;
    pthread_mutex_lock(&S);
    v = g_stop;
    pthread_mutex_unlock(&S);
    return v;
}

/* the watch thread: asks, whenever it likes, which thread the loop's is
 * and why calls are not handed over */
static unsigned g_watch_looks, g_watch_bad;
static void *watch_main(void *arg)
{
    unsigned looks = 0, bad = 0;
    (void) arg;
    t_tid = T_WATCH;
    while (!stopping()) {
        DWORD tid = 99;
        const struct dsc$descriptor *d = loop_seen(&tid);
        if (tid != 0 && tid != T_LOOP) bad++;
        if (d && (!d->dsc$w_length || !d->dsc$a_pointer)) bad++;
        looks++;
    }
    pthread_mutex_lock(&S);
    g_watch_looks = looks;
    g_watch_bad = bad;
    pthread_mutex_unlock(&S);
    return NULL;
}

/* some other thread of LibreOffice: posts to the main loop's window in
 * sequence, and sends to it now and then, as LibreOffice's threads do */
static HWND g_traffic_to;
static unsigned g_traffic_posted, g_traffic_sent, g_traffic_bad;
static void *traffic_main(void *arg)
{
    unsigned posted = 0, sent = 0, bad = 0;
    (void) arg;
    t_tid = T_OTHER;
    while (!stopping()) {
        sys_post(g_traffic_to, MSG_TRAFFIC, ++posted, 0);
        if (posted % 16 == 0) {
            if (sys_send(g_traffic_to, 0x0610, posted, 0) != ORIG_RESULT(0x0610)) bad++;
            sent++;
        }
    }
    pthread_mutex_lock(&S);
    g_traffic_posted = posted;
    g_traffic_sent = sent;
    g_traffic_bad = bad;
    pthread_mutex_unlock(&S);
    return NULL;
}

/* opens the gate once the asking thread has posted its call */
static void *opener_main(void *arg)
{
    (void) arg;
    t_tid = T_OTHER;
    pthread_mutex_lock(&S);
    while (!g_posts) pthread_cond_wait(&C, &S);
    g_gate_open = 1;
    pthread_cond_broadcast(&C);
    pthread_mutex_unlock(&S);
    return NULL;
}

/* ======================================================================== */
/* the scenes */

static const char y_window[] = "this process has no window of the main loop's class";
static const char y_own[] = "the main loop is the worker's own thread";
static const char y_event[] = "no event could be created";
static const char y_proc[] = "the window's procedure could not be replaced";
static const char y_gone[] = "a message to the main loop's window could not be posted";

/* a call that has to be made where it is asked for, without a message */
static void expect_direct(const char *when)
{
    probe p;
    unsigned posts = counted(&g_posts);
    mem_fill(&p, 0, sizeof p);
    p.in = 5;
    check(on_loop(fn_probe, &p) == RESULT_OF(5), "%s: the call returns its result", when);
    check(p.calls == 1 && p.ran_on == T_ASK, "%s: the call is made once, by the asking thread (thread %u, %u times)",
          when, (unsigned) p.ran_on, p.calls);
    check(counted(&g_posts) == posts, "%s: no message is posted for it", when);
}

static void t_no_window(void)
{
    scene("no window of the class");
    sys_window(L"SALFRAME", T_LOOP, MY_PID);      /* LibreOffice has windows, but not this one */
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == NULL, "nothing is taken");
    check(why_is(y_window), "the reason says that the window is missing");
    check(loop_thread_seen() == 0, "the loop's thread is not known");
    check(g_getlongs == 0 && g_setlongs == 0 && g_events_made == 0, "nothing is touched");
    {
        unsigned searches, cut, others;
        DWORD now;
        stats_seen(&searches, &cut, &others);
        check(searches == LOOP_SEARCHES && g_searches == LOOP_SEARCHES && cut == 0 && others == 0,
              "searched %u times, none cut short, no window of others seen (%u, %u, %u)", LOOP_SEARCHES,
              searches, cut, others);
        check(g_sleeps == LOOP_SEARCHES - 1, "with a pause between two searches, none before the first (%u)",
              g_sleeps);
        check(loop_census(&now) == 0 && now == 0, "the watch thread counts no window of the class now");
    }
    expect_direct("without a window");
}

static void t_cut_short(void)
{
    HWND a, b, ours;
    unsigned searches, cut, others;
    DWORD now;
    scene("a window of another worker goes away under the search");
    a = sys_window(k_class, 71, 1111);
    b = sys_window(k_class, 72, 2222);
    ours = sys_window(k_class, T_LOOP, MY_PID);
    b->vanish_after = 1;                          /* the worker ends while the first search is past it */
    loop_start();
    loop_take(&fake_api, k_class);
    stats_seen(&searches, &cut, &others);
    check(g_loop_wnd == ours && why_is(NULL), "the window is taken all the same: by the second search");
    check(searches == 2 && cut == 1 && others == 1,
          "two searches, the first cut short; the second passed one window of another worker (%u, %u, %u)",
          searches, cut, others);
    check(g_sleeps == 1 && a->proc == orig_proc, "one pause; the other worker's window keeps its procedure");
    check(loop_census(&now) == 2 && now == T_LOOP, "the watch thread counts two windows of the class now, one "
          "this process's, of the loop's thread");
}

static void t_late(void)
{
    HWND ours;
    unsigned searches, cut, others;
    scene("the window is found by a later search");
    sys_window(k_class, 71, 1111);
    ours = sys_window(k_class, T_LOOP, MY_PID);
    ours->appear_at = 4;
    loop_start();
    loop_take(&fake_api, k_class);
    stats_seen(&searches, &cut, &others);
    check(g_loop_wnd == ours && why_is(NULL) && loop_thread_seen() == T_LOOP,
          "the window is taken at the fourth search, and the calls are handed over");
    check(searches == 4 && cut == 0 && others == 1 && g_sleeps == 3,
          "four searches, three pauses, none cut short (%u, %u, %u, %u)", searches, cut, others, g_sleeps);
}

static void t_other_processes(void)
{
    HWND a, b, dying, ours, c;
    probe p;
    scene("windows of other workers");
    a = sys_window(k_class, 71, 1111);
    b = sys_window(k_class, 72, 2222);
    dying = sys_window(k_class, 73, 3333);
    dying->alive = 0;
    ours = sys_window(k_class, T_LOOP, MY_PID);
    c = sys_window(k_class, 74, 4444);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window of this process is taken, behind three of others");
    check(why_is(NULL), "no reason is given: the calls are handed over");
    check(loop_thread_seen() == T_LOOP, "the loop's thread is the window's");
    check(ours->proc == loop_proc && g_loop_orig == orig_proc, "its procedure is replaced, the old one kept");
    check(a->proc == orig_proc && b->proc == orig_proc && dying->proc == orig_proc && c->proc == orig_proc,
          "the other processes' windows keep their procedures");
    check(g_setlongs == 1 && g_setlong_wnd == ours, "one procedure is replaced, once (%u)", g_setlongs);
    check(g_finds == 4, "the search ends at the window (%u looked at)", g_finds);
    check(g_events_made == 1, "one event is created (%u)", g_events_made);
    mem_fill(&p, 0, sizeof p);
    p.in = 9;
    check(on_loop(fn_probe, &p) == RESULT_OF(9) && p.calls == 1 && p.ran_on == T_LOOP,
          "a call is made once, by the loop's thread (thread %u, %u times)", (unsigned) p.ran_on, p.calls);
    check(g_bad_args == 0, "every function of Windows got the arguments loop_call.h relies on (%u did not)",
          g_bad_args);
}

static void t_endless_list(void)
{
    scene("a list of windows that does not end");
    sys_window(k_class, 71, 1111);
    sys_window(k_class, 72, 2222);
    sys_window(k_class, 73, 3333);
    g_endless = 1;
    loop_take(&fake_api, k_class);
    check(g_finds == LOOP_SEARCHES * LOOP_WINDOWS_MAX, "each search gives up after %u windows, %u searches (%u)",
          LOOP_WINDOWS_MAX, LOOP_SEARCHES, g_finds);
    check(g_loop_wnd == NULL && why_is(y_window), "nothing is taken, and the reason says that the window is missing");
    expect_direct("after an endless list");
}

static void t_own_thread(void)
{
    HWND ours;
    scene("the window is the asking thread's");
    ours = sys_window(k_class, T_ASK, MY_PID);
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == NULL && why_is(y_own), "nothing is taken, and the reason says whose the loop is");
    check(loop_thread_seen() == T_ASK, "the loop's thread is known all the same");
    check(ours->proc == orig_proc && g_setlongs == 0 && g_events_made == 0, "the window is left alone");
    expect_direct("in the loop's own thread");
}

static void t_no_event(void)
{
    HWND ours;
    scene("no event");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    g_fail_event = 1;
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == NULL && why_is(y_event), "nothing is taken, and the reason names the event");
    check(loop_thread_seen() == T_LOOP, "the loop's thread is known all the same");
    check(ours->proc == orig_proc && g_setlongs == 0, "the window is left alone");
    expect_direct("without an event");
}

static void t_no_procedure(void)
{
    HWND ours;
    scene("the procedure cannot be read");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    g_fail_getlong = 1;
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == NULL && why_is(y_proc), "nothing is taken, and the reason names the procedure");
    check(ours->proc == orig_proc && g_setlongs == 0, "the window is left alone");
    expect_direct("without the old procedure");
}

static void t_refused(void)
{
    HWND ours;
    scene("the procedure cannot be replaced");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    g_fail_setlong = 1;
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == NULL && why_is(y_proc), "nothing is taken, and the reason names the procedure");
    check(ours->proc == orig_proc && g_setlongs == 1, "the window is as it was");
    expect_direct("after a refusal");
    /* and the loop goes on as before */
    sys_post(ours, 0x046F, 1, 2);
    sys_sync(ours);
    check(g_orig_n == 1 && g_passes == 0, "LibreOffice's procedure gets its messages directly");
}

/* the procedure is in use by the other thread before the replacement has
 * returned: all it reads has to be in place by then */
static void t_used_at_once(void)
{
    HWND ours;
    scene("the loop uses the new procedure at once");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    g_probe = 1;
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours && why_is(NULL), "the window is taken");
    check(g_probe_orig == 1 && g_bad_pass == 0,
          "a message that arrives during the replacement reaches LibreOffice's procedure (%u reached it, %u went astray)",
          (unsigned) g_probe_orig, g_bad_pass);
}

static void t_many_calls(void)
{
    enum { CALLS = 20000 };
    HWND ours;
    pthread_t watch;
    probe p;
    unsigned i, wrong = 0, elsewhere = 0, k, calls_seen = 0;
    scene("twenty thousand calls");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    g_stop = 0;
    if (pthread_create(&watch, NULL, watch_main, NULL)) abort();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    mem_fill(&p, 0, sizeof p);
    for (i = 0; i < CALLS; i++) {
        p.in = (int) i;
        p.ran_on = 0;
        if (on_loop(fn_probe, &p) != RESULT_OF((int) i)) wrong++;
        if (p.ran_on != T_LOOP) elsewhere++;
    }
    pthread_mutex_lock(&S);
    g_stop = 1;
    pthread_mutex_unlock(&S);
    pthread_join(watch, NULL);
    sys_sync(ours);
    check(wrong == 0, "every call returns its own result (%u did not)", wrong);
    check(elsewhere == 0, "every call is made by the loop's thread (%u were not)", elsewhere);
    check(p.calls == CALLS, "every call is made once (%u calls made for %u asked)", p.calls, (unsigned) CALLS);
    check(g_posts == CALLS && g_event_sets == CALLS, "a message and an event per call (%u, %u)", g_posts,
          g_event_sets);
    for (k = 0; k < g_orig_n && k < LOG_MAX; k++)
        if (g_orig_log[k].msg == LOOP_CALL_MSG) calls_seen++;
    check(calls_seen == 0 && g_orig_n == 0, "LibreOffice's procedure sees none of them (%u messages)", g_orig_n);
    check(g_watch_looks > 0 && g_watch_bad == 0,
          "a third thread that asks which thread the loop's is gets a sound answer (%u of %u were not)", g_watch_bad,
          g_watch_looks);
    check(g_bad_args == 0, "every function of Windows got the arguments loop_call.h relies on (%u did not)",
          g_bad_args);
}

static void t_other_messages(void)
{
    HWND ours;
    probe p;
    LRESULT r;
    scene("the window's other messages");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    mem_fill(&p, 0, sizeof p);

    sys_post(ours, 0x046F, 11, 22);               /* one of LibreOffice's own */
    sys_sync(ours);
    check(g_orig_n == 1 && g_orig_log[0].h == ours && g_orig_log[0].msg == 0x046F && g_orig_log[0].wp == 11 &&
              g_orig_log[0].lp == 22 && g_orig_log[0].tid == T_LOOP,
          "a posted message reaches LibreOffice's procedure as it was posted, in the loop's thread");
    check(g_bad_pass == 0 && g_passes >= 1, "it is passed on to that procedure and no other");

    r = sys_send(ours, 0x0470, 5, 6);             /* another thread asks the main thread */
    check(r == ORIG_RESULT(0x0470), "a message sent from another thread gets the answer of LibreOffice's procedure");
    check(g_orig_n == 2 && g_orig_log[1].msg == 0x0470 && g_orig_log[1].wp == 5 && g_orig_log[1].lp == 6 &&
              g_orig_log[1].tid == T_LOOP,
          "and reaches it unchanged, in the loop's thread");

    sys_post(ours, LOOP_CALL_MSG, 0, (LPARAM) (uintptr_t) &p);
    sys_sync(ours);
    check(g_orig_n == 3 && g_orig_log[2].msg == LOOP_CALL_MSG && g_orig_log[2].lp == (LPARAM) (uintptr_t) &p,
          "a message with the call's number and another address is passed on like any other");

    sys_post(ours, LOOP_CALL_MSG, 0, (LPARAM) (uintptr_t) &g_loop_call);
    sys_sync(ours);
    check(g_orig_n == 4 && g_orig_log[3].msg == LOOP_CALL_MSG,
          "so is one with the call's address when no call is under way");
    check(g_event_sets == 0, "neither makes a call or sets the event");

    p.in = 3;
    check(on_loop(fn_probe, &p) == RESULT_OF(3) && p.calls == 1 && p.ran_on == T_LOOP,
          "and a call after all that is made as ever");
}

/* A message with the call's number that is not the call's, in the queue
 * ahead of the call's own and at a time when a call is waiting to be
 * made: the one moment at which only the address tells the two apart. */
static void t_strangers_message(void)
{
    HWND ours;
    pthread_t opener;
    probe p;
    int r;
    scene("a stranger's message ahead of a call");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    mem_fill(&p, 0, sizeof p);
    p.in = 70;
    sys_post(ours, MSG_GATE, 0, 0);
    pthread_mutex_lock(&S);
    while (!g_gate_in) pthread_cond_wait(&C, &S);
    pthread_mutex_unlock(&S);
    sys_post(ours, LOOP_CALL_MSG, 7, (LPARAM) (uintptr_t) &p);
    if (pthread_create(&opener, NULL, opener_main, NULL)) abort();
    r = on_loop(fn_probe, &p);
    pthread_join(opener, NULL);
    sys_sync(ours);
    check(r == RESULT_OF(70) && p.calls == 1 && p.ran_on == T_LOOP, "the call is made once, by the loop's thread");
    check(g_orig_n == 1 && g_orig_log[0].msg == LOOP_CALL_MSG && g_orig_log[0].wp == 7 &&
              g_orig_log[0].lp == (LPARAM) (uintptr_t) &p,
          "the stranger's message is passed on to LibreOffice's procedure, and the call's own is not (%u passed on)",
          g_orig_n);
}

static void t_call_in_call(void)
{
    HWND ours;
    probe p;
    scene("a call from inside a call");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    mem_fill(&p, 0, sizeof p);
    p.in = 20;
    check(on_loop(fn_nested, &p) == RESULT_OF(20) && p.calls == 1 && p.ran_on == T_LOOP,
          "the outer call is made by the loop's thread");
    check(p.inner_result == RESULT_OF(21) && p.done, "the inner call is made there too, once, and returns its result");
    check(p.posts_during == 0 && g_posts == 1, "without a message of its own (%u posted in all)", g_posts);
}

static void t_loop_in_call(void)
{
    HWND ours;
    probe p;
    scene("the loop runs inside a call");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    mem_fill(&p, 0, sizeof p);
    p.in = 30;
    p.to = ours;
    check(on_loop(fn_stray, &p) == RESULT_OF(30) && p.done, "the call comes back with its result");
    check(p.calls == 1, "it is made once, though a message with its address was waiting (%u times)", p.calls);
    check(g_orig_n == 2 && g_orig_log[0].msg == LOOP_CALL_MSG && g_orig_log[0].wp == 1 &&
              g_orig_log[1].msg == LOOP_CALL_MSG && g_orig_log[1].wp == 2,
          "both stray messages are passed on to LibreOffice's procedure (%u)", g_orig_n);
    check(g_event_sets == 1, "the event is set once (%u)", g_event_sets);
    sys_post(ours, LOOP_CALL_MSG, 3, (LPARAM) (uintptr_t) &g_loop_call);
    sys_sync(ours);
    check(p.calls == 1 && g_orig_n == 3 && g_event_sets == 1, "a message for a call that is over starts nothing");
    p.in = 31;
    p.calls = 0;
    p.done = 0;
    check(on_loop(fn_probe, &p) == RESULT_OF(31) && p.calls == 1, "the next call is made as ever");
}

static void t_asked_while_waiting(void)
{
    enum { ROUNDS = 2000, SENDS = 3 };
    HWND ours, mine;
    probe p;
    unsigned i, wrong = 0;
    scene("the asking thread is asked while it waits");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    mine = sys_window(L"OleMainThreadWndClass", T_ASK, MY_PID);
    mine->proc = mine_proc;
    g_mine_calls = g_mine_elsewhere = 0;
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    mem_fill(&p, 0, sizeof p);
    p.to = mine;
    p.sends = SENDS;
    for (i = 0; i < ROUNDS; i++) {
        p.in = (int) i;
        if (on_loop(fn_sends, &p) != RESULT_OF((int) i)) wrong++;
    }
    check(wrong == 0 && p.calls == ROUNDS,
          "every call comes back, though it waits for the thread that waits for it (%u did not)", wrong);
    check(p.sends_ok == ROUNDS * SENDS && g_mine_calls == ROUNDS * SENDS,
          "everything sent to the asking thread's window is carried out and answered (%u of %u)", g_mine_calls,
          (unsigned) (ROUNDS * SENDS));
    check(g_mine_elsewhere == 0, "by the asking thread itself");
    check(g_peeks >= 1 && g_peeks <= g_waits,
          "it asks for messages only when the wait says there is one (%u of %u waits)", g_peeks, g_waits);
}

static void t_woken_for_nothing(void)
{
    HWND ours;
    probe p;
    int r;
    scene("a wait that wakes for nothing");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    mem_fill(&p, 0, sizeof p);
    p.in = 40;
    g_spurious = 5;
    r = on_loop(fn_slow, &p);
    check(p.done, "the asking thread goes on waiting until the call has been made");
    check(r == RESULT_OF(40) && p.ran_on == T_LOOP && p.calls == 1, "and gets its result");
    check(g_peeks == 5 && g_waits == 6, "it asks for messages each time and waits again (%u, %u)", g_peeks, g_waits);
}

static void t_wait_fails(void)
{
    HWND ours;
    probe p;
    int r;
    scene("a wait that fails");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");

    mem_fill(&p, 0, sizeof p);
    p.in = 50;
    g_wait_fail = 1;
    r = on_loop(fn_slow, &p);
    check(p.done, "the asking thread still waits until the call has been made");
    check(r == RESULT_OF(50) && p.ran_on == T_LOOP && p.calls == 1, "and gets its result");
    check(g_wfso == 1 && g_sleeps == 0, "by the plain wait for the event (%u waits, %u pauses)", g_wfso, g_sleeps);

    mem_fill(&p, 0, sizeof p);
    p.in = 51;
    g_wait_fail = 1;
    g_wfso_fail = 3;
    r = on_loop(fn_slow, &p);
    check(p.done, "with that wait failing too, it does not go on before the call has been made");
    check(r == RESULT_OF(51) && p.calls == 1, "and gets its result");
    check(g_wfso == 5 && g_sleeps == 3, "it tries again after a pause (%u waits, %u pauses)", g_wfso, g_sleeps);

    mem_fill(&p, 0, sizeof p);
    p.in = 52;
    check(on_loop(fn_probe, &p) == RESULT_OF(52) && p.ran_on == T_LOOP, "the next call is handed over as ever");
}

static void t_window_gone(void)
{
    HWND ours;
    probe p;
    scene("the window is gone");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    mem_fill(&p, 0, sizeof p);
    p.in = 60;
    check(on_loop(fn_probe, &p) == RESULT_OF(60) && p.ran_on == T_LOOP, "a first call is handed over");
    pthread_mutex_lock(&S);
    ours->alive = 0;
    pthread_mutex_unlock(&S);
    p.in = 61;
    p.calls = 0;
    check(on_loop(fn_probe, &p) == RESULT_OF(61), "a call that cannot be posted still returns its result");
    check(p.calls == 1 && p.ran_on == T_ASK, "made once, by the asking thread (thread %u, %u times)",
          (unsigned) p.ran_on, p.calls);
    check(g_loop_wnd == NULL && why_is(y_gone), "from then on no window is held, and the reason says so");
    check(g_loop_call.fn == NULL, "nothing is left for a message that might still come");
    check(g_posts == 2, "one message was tried for it (%u in all)", g_posts);
    expect_direct("after the window is gone");
    check(loop_thread_seen() == T_LOOP, "the loop's thread is still known");
}

static void t_with_traffic(void)
{
    enum { CALLS = 4000 };
    HWND ours;
    pthread_t traffic;
    probe p;
    unsigned i, wrong = 0, elsewhere = 0;
    scene("calls among the window's traffic");
    ours = sys_window(k_class, T_LOOP, MY_PID);
    loop_start();
    loop_take(&fake_api, k_class);
    check(g_loop_wnd == ours, "the window is taken");
    g_stop = 0;
    g_traffic_to = ours;
    if (pthread_create(&traffic, NULL, traffic_main, NULL)) abort();
    mem_fill(&p, 0, sizeof p);
    for (i = 0; i < CALLS; i++) {
        p.in = (int) i;
        p.ran_on = 0;
        if (on_loop(fn_probe, &p) != RESULT_OF((int) i)) wrong++;
        if (p.ran_on != T_LOOP) elsewhere++;
    }
    pthread_mutex_lock(&S);
    g_stop = 1;
    pthread_mutex_unlock(&S);
    pthread_join(traffic, NULL);
    sys_sync(ours);
    check(wrong == 0 && elsewhere == 0 && p.calls == CALLS,
          "every call is made once, by the loop's thread, and returns its own result (%u wrong, %u elsewhere, %u made)",
          wrong, elsewhere, p.calls);
    check(g_traffic_posted > 0 && g_orig_n == g_traffic_posted + g_traffic_sent,
          "LibreOffice's procedure gets every other message, once (%u of %u posted and %u sent)", g_orig_n,
          g_traffic_posted, g_traffic_sent);
    check(g_orig_seq_bad == 0 && g_orig_seq == g_traffic_posted,
          "the posted ones in the order they were posted (%u out of order)", g_orig_seq_bad);
    check(g_traffic_bad == 0, "and every sender its answer (%u did not)", g_traffic_bad);
    check(g_bad_pass == 0 && g_bad_args == 0, "nothing is passed on to anything but that procedure");
}

int main(void)
{
    t_tid = T_ASK;
    /* a scene that hangs is a failed test, not a build that stands still */
    alarm(300);
    t_no_window();
    t_other_processes();
    t_cut_short();
    t_late();
    t_endless_list();
    t_own_thread();
    t_no_event();
    t_no_procedure();
    t_refused();
    t_used_at_once();
    t_many_calls();
    t_other_messages();
    t_strangers_message();
    t_call_in_call();
    t_loop_in_call();
    t_asked_while_waiting();
    t_woken_for_nothing();
    t_wait_fails();
    t_window_gone();
    t_with_traffic();
    scene("");                                    /* ends the last loop, frees the events */
    printf("loop_call: %u checks, %u failed\n", n_checks, n_failed);
    return n_failed ? 1 : 0;
}
