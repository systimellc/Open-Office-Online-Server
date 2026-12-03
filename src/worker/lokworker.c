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
 * lokworker.c - converts one document to PDF with LibreOfficeKit
 *
 *   lokworker <LibreOffice program dir> <profile dir> <input> <output.pdf>
 *
 * The service starts one worker per conversion, inside a job object and
 * at low integrity (src/win/sandbox.c). One process per document means a
 * crafted file that crashes or subverts LibreOffice affects nothing but
 * this short-lived process, which can only write to its job directory.
 *
 * Exit codes (read by the service): WX_* in wframe.h - 0 for success, 10
 * to 16 for the step that failed. A number alone does not say why
 * LibreOffice refused, so before a failed worker exits it writes what it
 * knows into <profile dir>.err, beside the profile directory: the step,
 * the reason the system or LibreOffice gave (LibreOfficeKit's getError),
 * and which LibreOffice it was. The service puts that into its log line.
 *
 * A worker that does not come back at all is ended by the service when
 * the time is up, and cannot say anything then. So it says it before:
 * the same file holds, while the worker runs, what it is doing and since
 * when ("where the worker is", below) - and on Windows, once a step has
 * lasted long, where its threads are waiting and which windows it shows.
 *
 * The process ends with TerminateProcess/_exit right after the export,
 * without destroying the document and the office: LibreOffice's teardown
 * is slow and has crashed in static destructors, and an orderly shutdown
 * buys nothing for a process that is thrown away with its directory.
 *
 * On Windows the worker does not call LibreOffice from its own thread
 * once LibreOffice runs: it has LibreOffice's main thread make each call
 * and waits for it ("where the calls into LibreOffice are made", below,
 * and loop_call.h). Called from any other thread, LibreOffice hung on
 * every spreadsheet and every presentation.
 */
#include "dsc.h"
#include "buf.h"
#include "wframe.h"
#include "font.h"
#include "text.h"
#include "lok_abi.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <stdlib.h>                 /* _exit */
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#endif

/*
 * Strings for C APIs (LibreOfficeKit, GetProcAddress, dlopen): constants
 * are $DESCRIPTOR constants, whose dsc$a_pointer is NUL-terminated because
 * it points at a C string literal; built strings get their NUL appended
 * in STR$ memory (STR$CONCAT with dsc_nul).
 */

/* ---- what went wrong, for the service's log ------------------------------
 * Collected in g_diag while the worker runs and written to <profile>.err
 * when it exits (quit). One line of text, the parts separated by "; ". It
 * is read by the service as text from a process it does not trust: cut to
 * a length there, cleaned for the log, and never shown to a user.          */
static struct dsc$descriptor g_diag_path;   /* empty: nowhere to write     */
static struct dsc$descriptor g_diag;
#define DIAG_PART_MAX 600                   /* of one detail, bytes        */

/* what: the step; detail: a NUL-terminated string from LibreOffice or the
 * system, or NULL */
static void diag(const struct dsc$descriptor *what, const char *detail)
{
    static const $DESCRIPTOR(k_join, "; ");
    static const $DESCRIPTOR(k_sep, ": ");
    /* diagnostics: a failed STR$ call only makes the text shorter */
    if (g_diag.dsc$w_length) str$append(&g_diag, &k_join);
    str$append(&g_diag, what);
    if (detail && detail[0]) {
        struct dsc$descriptor d;
        size_t n = z_len(detail);
        dsc_view(&d, detail, n > DIAG_PART_MAX ? DIAG_PART_MAX : n);
        str$concat(&g_diag, &g_diag, &k_sep, &d, DSC_END);
    }
}

#ifdef _WIN32
static int to_utf16(struct dsc$descriptor *w, const struct dsc$descriptor *s);
#else
static int with_nul(struct dsc$descriptor *z, const struct dsc$descriptor *s);
#endif

/* (re)writes one of the worker's files with text. A failure is not
 * reported: there is nobody to report it to, and the service copes
 * without. */
static void file_put_at(const struct dsc$descriptor *path, const struct dsc$descriptor *text)
{
    if (!text->dsc$w_length || !path->dsc$w_length) return;
#ifdef _WIN32
    {
        $DESCRIPTOR_D(w);
        HANDLE h;
        DWORD done = 0;
        if (!to_utf16(&w, path)) return;
        h = CreateFileW((const wchar_t *) w.dsc$a_pointer, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, text->dsc$a_pointer, text->dsc$w_length, &done, NULL);
            CloseHandle(h);
        }
        str$free1_dx(&w);
    }
#else
    {
        $DESCRIPTOR_D(z);
        int fd;
        if (!with_nul(&z, path)) return;
        fd = open(z.dsc$a_pointer, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            ssize_t k = write(fd, text->dsc$a_pointer, text->dsc$w_length);
            (void) k;
            close(fd);
        }
        str$free1_dx(&z);
    }
#endif
}

/* the file of the progress and of the reason for a failure */
static void file_put(const struct dsc$descriptor *text)
{
    file_put_at(&g_diag_path, text);
}

/* ---- where the worker is, for a service that has to end it ---------------
 * "Timed out" was all the service could say about a worker it had to end
 * - not whether LibreOffice was still starting, reading the document or
 * writing the PDF, which are three different faults. The worker therefore
 * writes down each step as it begins it:
 *
 *   <what it is doing>, begun <n> ms after its start; before that: <step>
 *   in <n> ms, <step> in <n> ms
 *
 * into the file its reason for a failure goes to. A worker that fails
 * replaces the text with that reason when it exits; one that succeeds
 * leaves it to be removed with the job; one that is ended leaves it to be
 * read.
 *
 * On Windows a second thread adds to it (watch, below), so the state is
 * guarded by a lock there. It is held for the few statements that change
 * the state or write the file, and never while LibreOffice is called.   */
#ifdef _WIN32
static SRWLOCK g_prog_lock = SRWLOCK_INIT;
static void prog_lock(void) { AcquireSRWLockExclusive(&g_prog_lock); }
static void prog_unlock(void) { ReleaseSRWLockExclusive(&g_prog_lock); }
static uint64_t mono_ms(void) { return GetTickCount64(); }
#else
static void prog_lock(void) {}
static void prog_unlock(void) {}
static uint64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t) t.tv_sec * 1000u + (uint64_t) t.tv_nsec / 1000000u;
}
#endif

static uint64_t g_t0;                             /* mono_ms() at the start    */
static uint64_t g_step_at;                        /* its begin, ms after g_t0  */
static unsigned g_step_no;                        /* 0: no step begun yet      */
static int g_step_watched;                        /* a step that has to end by
                                                     itself (not: a session)  */
static const struct dsc$descriptor *g_step_now;   /* "loading the document"    */
static const struct dsc$descriptor *g_step_done;  /* "document loaded"         */
static struct dsc$descriptor g_before;            /* the steps before it       */
static struct dsc$descriptor g_seen;              /* what the watch thread saw */

/* the text for the file, from the state; called with the lock held. Like
 * all diagnostics: a failed STR$ call only makes it shorter. */
static void prog_write(void)
{
    static const $DESCRIPTOR(k_begun, ", begun ");
    static const $DESCRIPTOR(k_after, " ms after its start");
    static const $DESCRIPTOR(k_before, "; before that: ");
    static const $DESCRIPTOR(k_join, "; ");
    $DESCRIPTOR_D(t);
    if (!g_step_now) return;
    str$copy_dx(&t, g_step_now);
    str$append(&t, &k_begun);
    dsc_append_u64(&t, g_step_at);
    str$append(&t, &k_after);
    if (g_before.dsc$w_length) str$concat(&t, &t, &k_before, &g_before, DSC_END);
    if (g_seen.dsc$w_length) str$concat(&t, &t, &k_join, &g_seen, DSC_END);
    file_put(&t);
    str$free1_dx(&t);
}

/* The worker begins a step: now is what it does from here on, done what
 * the step is called once it is over (both constants). watched: the step
 * is one that ends by itself - an edit session, which lasts as long as
 * its users stay, is not, and nobody looks into why it "takes so long". */
static void step(const struct dsc$descriptor *now, const struct dsc$descriptor *done, int watched)
{
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_ms, " ms");
    static const $DESCRIPTOR(k_next, ", ");
    uint64_t t = mono_ms() - g_t0;
    prog_lock();
    if (g_step_done) {
        if (g_before.dsc$w_length) str$append(&g_before, &k_next);
        str$append(&g_before, g_step_done);
        str$append(&g_before, &k_in);
        dsc_append_u64(&g_before, t - g_step_at);
        str$append(&g_before, &k_ms);
    }
    g_step_now = now;
    g_step_done = done;
    g_step_at = t;
    g_step_watched = watched;
    g_step_no++;
    str$free1_dx(&g_seen);                        /* it was about the step before */
    prog_write();
    prog_unlock();
}

/* the reason for a failure replaces the progress when the worker exits */
static void diag_write(void)
{
    if (!g_diag.dsc$w_length) return;
    /* the lock: the watch thread may be writing the file this moment, and
     * a second writer finds it in use. It is never given back - the
     * process ends with the next statement of the caller. */
    prog_lock();
    file_put(&g_diag);
}

static void quit(int code)
{
    diag_write();
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT) code);
#endif
    _exit(code);
}

/*
 * file:// URL of a local path, for LibreOffice: backslashes become
 * slashes, every byte outside the unreserved set (and '/', ':') is
 * percent-encoded, so blanks, '#', '%' or non-ASCII names survive.
 *   C:\Jobs\a b\in.docx  ->  file:///C:/Jobs/a%20b/in.docx
 *   /tmp/x/in.docx       ->  file:///tmp/x/in.docx
 */
static int file_url(struct dsc$descriptor *out, const struct dsc$descriptor *path)
{
    static const $DESCRIPTOR(k_scheme, "file://");
    static const $DESCRIPTOR(k_slash, "/");
    static const $DESCRIPTOR(hx, "0123456789ABCDEF");
    char t[96];
    size_t i, k = 0;
    struct dsc$descriptor piece;
    const char *p = path->dsc$a_pointer;
    /* a Windows path ("C:\...") gets the third slash of file:///C:/ */
    int lead = path->dsc$w_length && p[0] != '/' && p[0] != '\\';
    if (!$VMS_STATUS_SUCCESS(lead ? str$concat(out, &k_scheme, &k_slash, DSC_END) : str$copy_dx(out, &k_scheme)))
        return 0;
    /* collected in t and appended in pieces, not one STR$APPEND per byte */
    for (i = 0; i < path->dsc$w_length; i++) {
        unsigned char c = (unsigned char) p[i];
        if (k + 3 > sizeof t) {
            dsc_view(&piece, t, k);
            if (!$VMS_STATUS_SUCCESS(str$append(out, &piece))) return 0;
            k = 0;
        }
        if (c == '\\') c = '/';
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
            c == '_' || c == '~' || c == '/' || c == ':') {
            t[k++] = (char) c;
        } else {
            t[k++] = '%';
            t[k++] = hx.dsc$a_pointer[c >> 4];
            t[k++] = hx.dsc$a_pointer[c & 15];
        }
    }
    dsc_view(&piece, t, k);
    return $VMS_STATUS_SUCCESS(str$append(out, &piece));
}

/* a NUL-terminated copy of s in STR$ memory (z), for a C API */
static int with_nul(struct dsc$descriptor *z, const struct dsc$descriptor *s)
{
    return $VMS_STATUS_SUCCESS(str$concat(z, s, &dsc_nul, DSC_END));
}

#ifdef _WIN32
/* UTF-8 to NUL-terminated UTF-16, in a class D string (STR$GET1_DX), so
 * vmsrt's guard checks cover it; the length counts the terminator */
static int to_utf16(struct dsc$descriptor *w, const struct dsc$descriptor *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s->dsc$a_pointer, (int) s->dsc$w_length, NULL, 0);
    unsigned short bytes;
    if (n <= 0 && s->dsc$w_length) return 0;
    if ((size_t) (n + 1) * sizeof(wchar_t) > DSC_MAX) return 0;
    bytes = (unsigned short) ((size_t) (n + 1) * sizeof(wchar_t));
    if (!$VMS_STATUS_SUCCESS(str$get1_dx(&bytes, w))) return 0;
    if (s->dsc$w_length)
        MultiByteToWideChar(CP_UTF8, 0, s->dsc$a_pointer, (int) s->dsc$w_length, (wchar_t *) w->dsc$a_pointer, n);
    ((wchar_t *) w->dsc$a_pointer)[n] = 0;
    return 1;
}

/* Why LibreOffice did not load: the Windows error code of each of the two
 * libraries tried (0: not tried), and of setting up the search order. Kept
 * at the moment of the failure - by the time the worker reports, later
 * calls have replaced what GetLastError() says. */
static DWORD g_load_err[2];
static DWORD g_load_dirs_err;

/*
 * DLL search order: the program's own directory, System32 and the
 * LibreOffice program directory only (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS plus
 * AddDllDirectory). Neither the current directory nor PATH nor the job
 * directory is searched, so a DLL planted next to the input cannot be
 * loaded. LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR lets mergedlo.dll find its
 * dependencies beside it.
 */
static void *load_lo(const struct dsc$descriptor *lodir)
{
    static const $DESCRIPTOR(k_merged, "\\mergedlo.dll");
    static const $DESCRIPTOR(k_app, "\\sofficeapp.dll");
    static const struct dsc$descriptor *const names[] = { &k_merged, &k_app };
    $DESCRIPTOR_D(wdir);
    unsigned i;
    if (!to_utf16(&wdir, lodir)) {
        g_load_dirs_err = ERROR_NOT_ENOUGH_MEMORY;
        return NULL;
    }
    /* without the restricted search order nothing is loaded: the order
     * is the protection against planted DLLs */
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) ||
        !AddDllDirectory((const wchar_t *) wdir.dsc$a_pointer)) {
        g_load_dirs_err = GetLastError();
        str$free1_dx(&wdir);
        return NULL;
    }
    str$free1_dx(&wdir);
    for (i = 0; i < 2; i++) {
        $DESCRIPTOR_D(p);
        $DESCRIPTOR_D(wp);
        HMODULE h = NULL;
        if ($VMS_STATUS_SUCCESS(str$concat(&p, lodir, names[i], DSC_END)) && to_utf16(&wp, &p)) {
            h = LoadLibraryExW((const wchar_t *) wp.dsc$a_pointer, NULL,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!h) g_load_err[i] = GetLastError();
        } else {
            g_load_err[i] = ERROR_NOT_ENOUGH_MEMORY;
        }
        str$free1_dx(&p);
        str$free1_dx(&wp);
        if (h) return (void *) h;
    }
    return NULL;
}

static void *sym(void *lib, const struct dsc$descriptor *name)
{
    return (void *) GetProcAddress((HMODULE) lib, name->dsc$a_pointer);
}

/* appends " <code> (<what it usually means>)", with words for the codes
 * that loading a DLL commonly fails with */
static void diag_code(DWORD e)
{
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(h_denied, "access denied");
    static const $DESCRIPTOR(h_mem, "not enough memory");
    static const $DESCRIPTOR(h_missing, "the DLL, or one it needs, was not found");
    static const $DESCRIPTOR(h_entry, "a DLL lacks a function another one needs - versions that do not belong "
                                      "together?");
    static const $DESCRIPTOR(h_image, "not a 64-bit DLL");
    static const $DESCRIPTOR(h_init, "a DLL failed to initialise - often the process may not use the window "
                                     "station or desktop");
    static const $DESCRIPTOR(h_policy, "blocked by a software restriction or application control policy");
    static const struct { DWORD code; const struct dsc$descriptor *text; } known[] = {
        { ERROR_ACCESS_DENIED, &h_denied },       /* 5 */
        { ERROR_NOT_ENOUGH_MEMORY, &h_mem },      /* 8 */
        { ERROR_OUTOFMEMORY, &h_mem },            /* 14 */
        { ERROR_MOD_NOT_FOUND, &h_missing },      /* 126 */
        { ERROR_PROC_NOT_FOUND, &h_entry },       /* 127 */
        { ERROR_BAD_EXE_FORMAT, &h_image },       /* 193 */
        { ERROR_DLL_INIT_FAILED, &h_init },       /* 1114 */
        { ERROR_ACCESS_DISABLED_BY_POLICY, &h_policy },   /* 1260 */
        { ERROR_COMMITMENT_LIMIT, &h_mem },       /* 1455 */
        { 4551, &h_policy }                       /* ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION */
    };
    unsigned i;
    str$append(&g_diag, &k_blank);
    dsc_append_u64(&g_diag, e);
    for (i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (known[i].code == e) {
            str$concat(&g_diag, &g_diag, &k_open, known[i].text, &k_close, DSC_END);
            break;
        }
    }
}

/* why no library loaded, for each of the two that were tried:
 *   LibreOffice library not loaded: mergedlo.dll 1114 (a DLL failed ...),
 *   sofficeapp.dll 126 (the DLL, or one it needs, was not found)
 * Both, because the second is tried only after the first has failed and
 * may fail for another reason.
 *
 * Error 1114 does not say which DLL failed to initialise: LibreOffice
 * brings dozens with it. The usual one is user32, when the process may
 * not use the window station or desktop it was started on - so user32 is
 * then loaded on its own, and the report says how that went:
 *   ..., user32.dll alone: 1114 (...)      the window station or desktop
 *   ..., user32.dll alone: loads           another DLL; not those two */
static void diag_load(const struct dsc$descriptor *what)
{
    static const $DESCRIPTOR(k_join, "; ");
    static const $DESCRIPTOR(k_sep, ": ");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(n_merged, "mergedlo.dll");
    static const $DESCRIPTOR(n_app, "sofficeapp.dll");
    static const $DESCRIPTOR(n_dirs, "the DLL search order could not be set,");
    static const $DESCRIPTOR(n_user32, "user32.dll");
    static const $DESCRIPTOR(k_alone, ", user32.dll alone:");
    static const $DESCRIPTOR(k_loads, " loads");
    static const struct dsc$descriptor *const names[] = { &n_merged, &n_app };
    unsigned i, shown = 0;
    if (g_diag.dsc$w_length) str$append(&g_diag, &k_join);
    str$concat(&g_diag, &g_diag, what, &k_sep, DSC_END);
    if (g_load_dirs_err) {
        str$append(&g_diag, &n_dirs);
        diag_code(g_load_dirs_err);
        return;
    }
    for (i = 0; i < 2; i++) {
        if (!g_load_err[i]) continue;
        if (shown++) str$append(&g_diag, &k_comma);
        str$append(&g_diag, names[i]);
        diag_code(g_load_err[i]);
    }
    if (g_load_err[0] == ERROR_DLL_INIT_FAILED || g_load_err[1] == ERROR_DLL_INIT_FAILED) {
        $DESCRIPTOR_D(w);
        /* from System32 and nowhere else */
        if (to_utf16(&w, &n_user32)) {
            HMODULE h = LoadLibraryExW((const wchar_t *) w.dsc$a_pointer, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
            DWORD e = h ? 0 : GetLastError();
            str$append(&g_diag, &k_alone);
            if (h) str$append(&g_diag, &k_loads);
            else diag_code(e);
        }
        str$free1_dx(&w);
    }
}
#else
static void *load_lo(const struct dsc$descriptor *lodir)
{
    static const $DESCRIPTOR(k_merged, "/libmergedlo.so");
    static const $DESCRIPTOR(k_app, "/libsofficeapp.so");
    static const struct dsc$descriptor *const names[] = { &k_merged, &k_app };
    unsigned i;
    for (i = 0; i < 2; i++) {
        $DESCRIPTOR_D(p);
        void *h = NULL;
        if ($VMS_STATUS_SUCCESS(str$concat(&p, lodir, names[i], &dsc_nul, DSC_END)))
            h = dlopen(p.dsc$a_pointer, RTLD_NOW | RTLD_LOCAL);
        str$free1_dx(&p);
        if (h) return h;
    }
    return NULL;
}

static void *sym(void *lib, const struct dsc$descriptor *name)
{
    return dlsym(lib, name->dsc$a_pointer);
}

/* why the last library did not load, in the dynamic linker's words */
static void diag_load(const struct dsc$descriptor *what)
{
    diag(what, dlerror());
}
#endif

/*
 * Is member within the class structure this LibreOffice provides? Both
 * LibreOfficeKit classes only ever grow at the end, and nSize says how far
 * a given LibreOffice goes. A member beyond it is not a null pointer: it
 * is whatever lies behind the structure in LibreOffice's memory, and
 * calling it would be a jump to an arbitrary address. cls is the type
 * declared in lok_abi.h.
 */
#define LOK_HAS(obj, cls, member) \
    ((obj)->pClass->nSize >= offsetof(cls, member) + sizeof(((cls *) 0)->member))

static const $DESCRIPTOR(d_load, "LibreOffice library not loaded");
static const $DESCRIPTOR(d_hook, "no libreofficekit_hook_2 in the library");
static const $DESCRIPTOR(d_init, "libreofficekit_hook_2 returned no office");
static const $DESCRIPTOR(d_old, "LibreOfficeKit is older than the worker needs");
static const $DESCRIPTOR(d_doc, "document not loaded");
static const $DESCRIPTOR(d_export, "export failed");
static const $DESCRIPTOR(d_version, "LibreOffice");

/* the steps of a worker, as step() takes them: what it is doing, and what
 * that is called when it is done */
static const $DESCRIPTOR(s_lib, "loading LibreOffice's library");
static const $DESCRIPTOR(s_lib_done, "library loaded");
static const $DESCRIPTOR(s_start, "starting LibreOffice");
static const $DESCRIPTOR(s_start_done, "LibreOffice started");
static const $DESCRIPTOR(s_doc, "loading the document");
static const $DESCRIPTOR(s_doc_done, "document loaded");
static const $DESCRIPTOR(s_pdf, "writing the PDF");
static const $DESCRIPTOR(s_pdf_done, "PDF written");
static const $DESCRIPTOR(s_edit, "serving its edit session");
static const $DESCRIPTOR(s_edit_done, "edit session ended");

/* ======================================================================== */
/* where the calls into LibreOffice are made
 *
 * LibreOfficeKit starts LibreOffice's main loop in a thread of its own
 * and lets the program that loaded it call from any thread. On Windows
 * that freedom ends sooner than it says, and the first server showed
 * where: every spreadsheet hung, and the worker's look at itself (the
 * watch thread, below) found the same two threads each time -
 *
 *   the worker's, inside documentLoad, in SetWindowPos for a window that
 *   Calc builds while it sets up its view;
 *   LibreOffice's main loop, waiting for the SolarMutex - LibreOffice's
 *   one big lock, which the first thread holds for as long as the load
 *   lasts - in CoWaitForMultipleHandles, and beneath that in a plain
 *   WaitForMultipleObjectsEx.
 *
 * A window on Windows belongs to the thread that created it, and
 * LibreOffice creates its windows in the main loop's thread. A call such
 * as SetWindowPos from another thread is carried out by the owner: the
 * caller waits until the owner has taken delivery, and a thread takes
 * delivery only while it asks for messages. LibreOffice knows that, and
 * has its main thread wait for the SolarMutex in a way that is meant to
 * keep taking such deliveries (vcl/win/app/salinst.cxx). The wait it
 * uses for that - osl_waitCondition, which calls
 * sal::systools::WaitForMultipleObjects_COMDispatch - is COM's, and COM
 * takes deliveries for a thread in a single-threaded apartment. The main
 * thread of the desktop program is in one. The main thread that
 * LibreOfficeKit starts is not: it is created like every other thread of
 * LibreOffice, and those begin life in the multithreaded apartment
 * (oslWorkerWrapperFunction, sal/osl/w32/thread.cxx), where the
 * documented behaviour of CoWaitForMultipleHandles is to call
 * WaitForMultipleObjectsEx - what the look found. So the worker's thread
 * holds the lock and waits for the main thread, the main thread waits
 * for the lock, and neither moves. Text documents converted all the
 * same: loading one apparently makes no such call at a moment when the
 * main thread stands in that wait.
 *
 * None of that can be set right from outside LibreOffice. What can be
 * chosen is the thread the calls come from. Made in LibreOffice's main
 * thread they are what they are in the desktop program, where that
 * thread opens the documents: the windows are the caller's own, and the
 * lock is taken by the thread that is meant to hold it. So every call
 * into LibreOffice after its start is handed to that thread and waited
 * for - lo(), below.
 *
 * How a function gets to run there. The main loop is a message loop, and
 * LibreOffice gives it a window for exactly this purpose - to have
 * something done in the main thread (class "SALCOMWND", vcl/inc/win/
 * saldata.hxx). Once LibreOffice has started, the worker puts a window
 * procedure of its own in front of that window's - it is a window of this
 * process - posts it a message that stands for the call, and waits for an
 * event. The procedure makes the call when the main loop gets to the
 * message, as the loop gets to LibreOffice's own events, and passes
 * every other message on untouched.
 *
 * If the window is not found (a LibreOffice that names it otherwise), or
 * its procedure cannot be replaced, the calls are made from the worker's
 * own thread as they used to be, and a look at a step that hangs says so
 * and why.
 *
 * Elsewhere than on Windows there is nothing to hand over: the headless
 * backend LibreOfficeKit uses there has no windows that belong to
 * threads, and calls from any thread are what it is made for.
 *
 * The handing over itself - the procedure, the message, the wait - is in
 * loop_call.h, a file of its own so that it can be run without Windows
 * (test/loop_call_test.c).                                                */
typedef int (*loop_fn)(void *arg);

#ifdef _WIN32
#include "loop_call.h"

/* Called once, by the worker's thread, when LibreOffice has started: looks
 * up what loop_call.h needs of user32 and has it take the main loop's
 * window. user32 is not among the worker's imports - LibreOffice has
 * loaded it by now, and a worker that linked to it would start with a
 * part of Windows it has no use for until then. Whatever fails leaves
 * the calls where they are asked for; a look at a step that hangs says
 * why (loop_seen). The two strings stay allocated: there is one of each
 * per process. */
static void loop_attach(void)
{
    static const $DESCRIPTOR(k_user32, "user32.dll");
    static const $DESCRIPTOR(k_class, "SALCOMWND");
    static const $DESCRIPTOR(k_find, "FindWindowExW");
    static const $DESCRIPTOR(k_owner, "GetWindowThreadProcessId");
    static const $DESCRIPTOR(k_getlong, "GetWindowLongPtrW");
    static const $DESCRIPTOR(k_setlong, "SetWindowLongPtrW");
    static const $DESCRIPTOR(k_callproc, "CallWindowProcW");
    static const $DESCRIPTOR(k_post, "PostMessageW");
    static const $DESCRIPTOR(k_msgwait, "MsgWaitForMultipleObjects");
    static const $DESCRIPTOR(k_peek, "PeekMessageW");
    static const $DESCRIPTOR(y_user32, "user32 is not loaded, or lacks a function");
    $DESCRIPTOR_D(w_user32);
    $DESCRIPTOR_D(w_class);
    loop_api api;
    HMODULE u;
    loop_because(&y_user32);
    if (!to_utf16(&w_user32, &k_user32) || !to_utf16(&w_class, &k_class)) return;
    u = GetModuleHandleW((const wchar_t *) w_user32.dsc$a_pointer);
    if (!u) return;
    api.find = (u_find_fn) sym((void *) u, &k_find);
    api.owner = (u_owner_fn) sym((void *) u, &k_owner);
    api.getlong = (u_getlong_fn) sym((void *) u, &k_getlong);
    api.setlong = (u_setlong_fn) sym((void *) u, &k_setlong);
    api.pass = (u_callproc_fn) sym((void *) u, &k_callproc);
    api.post = (u_post_fn) sym((void *) u, &k_post);
    api.wait = (u_msgwait_fn) sym((void *) u, &k_msgwait);
    api.peek = (u_peek_fn) sym((void *) u, &k_peek);
    if (!api.find || !api.owner || !api.getlong || !api.setlong || !api.pass || !api.post || !api.wait || !api.peek)
        return;
    loop_take(&api, (const wchar_t *) w_class.dsc$a_pointer);
}
#else
static void loop_attach(void) {}
static int on_loop(loop_fn fn, void *arg) { return fn(arg); }
#endif

/* ---- the calls ------------------------------------------------------------
 * One structure for all of them, and one function that makes the call it
 * describes - so that there is one thing to hand to on_loop() and not a
 * dozen. The fields a call does not use stay zero. text and more are
 * NUL-terminated and live until the call returns; n[] holds a call's
 * numbers in the order of its parameters.                                  */
typedef enum lo_op {
    LO_LOAD,                        /* office, text: URL, more: options -> doc     */
    LO_SAVE,                        /* doc, text: URL, more: format                */
    LO_WHY,                         /* office -> said, version                     */
    LO_EDIT_BEGIN,                  /* doc, text: render options -> view, wide, high,
                                       kind, parts, said: the first part's name  */
    LO_VIEW_NEW,                    /* doc -> view                                 */
    LO_VIEW_END,                    /* doc, view                                   */
    LO_TILE,                        /* doc, view, pixels, n[0..5]                  */
    LO_KEY,                         /* doc, view, n[0..2]                          */
    LO_MOUSE,                       /* doc, view, n[0..5]                          */
    LO_FONTS,                       /* doc: tells fonts_cb what it did not find    */
    LO_FONTLIST,                    /* doc, text: the command -> said: all fonts   */
    LO_UNO,                         /* doc, view, text: command, more: arguments
                                       or NULL, n[0]: tell when it is done         */
    LO_SELTEXT,                     /* doc, view -> said: the selected text        */
    LO_PASTE,                       /* doc, view, text: data, n[0]: bytes, more: its
                                       type (NULL: plain text)                     */
    LO_PARTS,                       /* office, doc, view: the workbook's sheets ->
                                       g_sheets (sheets_take)                      */
    LO_CLIENT,                      /* doc, view, n[0..1]: the zoom (0: unchanged),
                                       n[2..5]: the area, text: the headers' command
                                       -> said: the headers                         */
    LO_PAGES,                       /* doc -> said: the page rectangles            */
    LO_TEXTSEL,                     /* doc, view, n[0..2]: what, x, y              */
    LO_DOCSIZE,                     /* doc -> wide, high                           */
    LO_FREE                         /* office, text: a string LibreOffice returned */
} lo_op;

typedef struct lo_call {
    lo_op op;
    lok_office *office;
    lok_doc *doc;
    const char *text, *more;
    int view;
    int n[6];
    int part;                       /* LO_TILE: the slide to paint, -1: none */
    unsigned char *pixels;
    long wide, high;                /* out: the document's size, twips      */
    int kind, parts;                /* out: LO_EDIT_BEGIN, what the document is
                                       (LOK_DOCTYPE_*: WF_KIND_*) and its parts */
    /* out: strings of LibreOffice's, in memory of its own C library.
     * Given back with LO_FREE (its freeError) - never with the runtime's
     * zfree, which did not allocate them, and never with a free() of this
     * program, whose C library on Windows need not be LibreOffice's. Left
     * alone only where the process ends right after (diag_lo, quit). */
    const char *said, *version;
    void *slot;                     /* LO_VIEW_NEW: where the view's state
                                       is kept (view_open)                  */
} lo_call;

static void edit_cb(int type, const char *payload, void *data);
static void view_open(void *slot, int id);
static void fonts_cb(int type, const char *payload, void *data);

/* A workbook's sheets as one view sees them (wframe.h, WF_SYNCED): which
 * one it shows, and the name of each and whether it is hidden. Written by
 * LO_PARTS - in LibreOffice's thread on Windows, while the frame loop
 * waits for that call - and read by the frame loop afterwards: never by
 * two threads at once. A name is cut between two characters at
 * WF_SHEET_NAME_MAX bytes; beyond WF_PARTS_MAX sheets none is taken (the
 * service does not edit such a workbook). */
static struct {
    int cur;
    unsigned n;
    unsigned char hidden[WF_PARTS_MAX];
    unsigned char len[WF_PARTS_MAX];
    char name[WF_PARTS_MAX][WF_SHEET_NAME_MAX];
} g_sheets;
static void sheets_fill(lo_call *c);

/* makes the call c describes; 1 if it did what was asked. Runs in the
 * thread of LibreOffice's main loop where there is one to hand it to. */
static int lo_do(void *p)
{
    lo_call *c = (lo_call *) p;
    switch (c->op) {
    case LO_LOAD:
        c->doc = c->office->pClass->documentLoadWithOptions(c->office, c->text, c->more);
        return c->doc != NULL;
    case LO_SAVE:
        return c->doc->pClass->saveAs(c->doc, c->text, c->more, NULL) != 0;
    case LO_WHY:
        if (LOK_HAS(c->office, lok_office_class, getError)) c->said = c->office->pClass->getError(c->office);
        if (LOK_HAS(c->office, lok_office_class, getVersionInfo))
            c->version = c->office->pClass->getVersionInfo(c->office);
        return 1;
    case LO_EDIT_BEGIN:
        c->doc->pClass->initializeForRendering(c->doc, c->text);
        /* registerCallback binds to the current view - the one created at
         * load; it is remembered, because results of commands posted with
         * "tell when done" are delivered only to a view that has a
         * callback (see WF_SAVE) */
        c->doc->pClass->registerCallback(c->doc, edit_cb, NULL);
        c->view = c->doc->pClass->getView(c->doc);
        c->doc->pClass->getDocumentSize(c->doc, &c->wide, &c->high);
        /* what the service needs to know of the document before it lets
         * anybody edit it (wframe.h, WF_LOADED): its kind and, for a
         * workbook, its sheets and the first one's name */
        c->kind = c->doc->pClass->getDocumentType(c->doc);
        c->parts = c->doc->pClass->getParts(c->doc);
        if (c->parts > 0) c->said = c->doc->pClass->getPartName(c->doc, 0);
        return 1;
    case LO_VIEW_NEW:
        /* A view for one editor. Three calls, and each is needed (seen
         * with LibreOffice 24.2): the new view is the current one after
         * createView; initializeForRendering is what has LibreOffice
         * report the states of the commands to it - without it a view is
         * told that the text became bold, but never that it can be undone
         * or which font it is in; and registerCallback binds to the
         * current view, so this view's cursor, selection and states come
         * with its own slot as their address. */
        c->view = c->doc->pClass->createView(c->doc);
        if (c->view < 0) return 0;
        view_open(c->slot, c->view);
        c->doc->pClass->initializeForRendering(c->doc, c->text);
        c->doc->pClass->registerCallback(c->doc, edit_cb, c->slot);
        return 1;
    case LO_VIEW_END:
        c->doc->pClass->destroyView(c->doc, c->view);
        return 1;
    case LO_TILE:
        c->doc->pClass->setView(c->doc, c->view);
        /* A slide of a presentation: painted as the part it is, without
         * the view going to it - paintPartTile goes to the slide, paints
         * and goes back, with the view's reports switched off meanwhile
         * (LibreOffice 24.2). A view that went there itself would report
         * the whole slide changed every time, and every page would be
         * told to paint it again, for ever. c->part < 0: no part. */
        if (c->part >= 0)
            c->doc->pClass->paintPartTile(c->doc, c->pixels, c->part, 0, c->n[0], c->n[1], c->n[2], c->n[3], c->n[4],
                                          c->n[5]);
        else
            c->doc->pClass->paintTile(c->doc, c->pixels, c->n[0], c->n[1], c->n[2], c->n[3], c->n[4], c->n[5]);
        return 1;
    case LO_KEY:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postKeyEvent(c->doc, c->n[0], c->n[1], c->n[2]);
        return 1;
    case LO_MOUSE:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postMouseEvent(c->doc, c->n[0], c->n[1], c->n[2], c->n[3], c->n[4], c->n[5]);
        return 1;
    case LO_FONTS:
        c->doc->pClass->registerCallback(c->doc, fonts_cb, NULL);
        return 1;
    case LO_FONTLIST:
        c->said = c->doc->pClass->getCommandValues(c->doc, c->text);
        return c->said != NULL;
    case LO_UNO:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postUnoCommand(c->doc, c->text, c->more, c->n[0] != 0);
        return 1;
    case LO_SELTEXT:
        c->doc->pClass->setView(c->doc, c->view);
        c->said = c->doc->pClass->getTextSelection(c->doc, "text/plain;charset=utf-8", NULL);
        return c->said != NULL;
    case LO_PASTE:
        c->doc->pClass->setView(c->doc, c->view);
        return c->doc->pClass->paste(c->doc, c->more ? c->more : "text/plain;charset=utf-8", c->text, (size_t) c->n[0]);
    case LO_PARTS:
        sheets_fill(c);
        return 1;
    case LO_CLIENT:
        /* the zoom only when it changed (the frame loop keeps track): it
         * has LibreOffice lay the sheet out again for this view */
        c->doc->pClass->setView(c->doc, c->view);
        if (c->n[0]) c->doc->pClass->setClientZoom(c->doc, c->n[0], c->n[0], c->n[1], c->n[1]);
        c->doc->pClass->setClientVisibleArea(c->doc, c->n[2], c->n[3], c->n[4], c->n[5]);
        c->said = c->doc->pClass->getCommandValues(c->doc, c->text);
        return c->said != NULL;
    case LO_PAGES:
        /* of the document, not of a view: every view shows the same
         * layout of a text */
        c->said = c->doc->pClass->getPartPageRectangles(c->doc);
        return c->said != NULL;
    case LO_TEXTSEL:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->setTextSelection(c->doc, c->n[0], c->n[1], c->n[2]);
        return 1;
    case LO_DOCSIZE:
        c->doc->pClass->getDocumentSize(c->doc, &c->wide, &c->high);
        return 1;
    case LO_FREE:
        /* A string LibreOffice returned is given back to LibreOffice, by
         * the one function it has for that - named for error texts, and
         * what it does is free(): the memory is of LibreOffice's C
         * library, which on Windows need not be anybody else's. A worker
         * that converts one document lets such strings go with the
         * process; one that edits is asked for the selected text again
         * and again. */
        if (!c->text || !LOK_HAS(c->office, lok_office_class, freeError)) return 0;
        c->office->pClass->freeError((char *) c->text);
        return 1;
    }
    return 0;
}

/* a call of kind op on doc, ready for its own fields to be set */
static void lo_init(lo_call *c, lo_op op, lok_office *office, lok_doc *doc)
{
    mem_fill(c, 0, sizeof *c);
    c->part = -1;
    c->op = op;
    c->office = office;
    c->doc = doc;
}

static int lo(lo_call *c)
{
    return on_loop(lo_do, c);
}

/* ---- the fonts the document asked for and LibreOffice did not have --------
 * A document names its fonts, and where LibreOffice has no font of that
 * name it draws the text with another: the page comes out with other
 * letters, other line breaks, sometimes another number of pages - and
 * nobody is told. On a server that is the usual reason for "it looks
 * different here", and the usual cause is a font that was installed for
 * the administrator's account alone, or after the last start of Windows:
 * the worker runs in the session of the services, which has neither
 * (README, "Fonts").
 *
 * LibreOffice keeps a list while it loads a document: the names it was
 * asked for and replaced, less the replacements it counts as equivalent
 * (Liberation Sans for Arial and the like). It hands the list to whoever
 * registers a callback for the document, once, at the registration:
 * callback number 57 (LOK_CALLBACK_FONTS_MISSING), with
 *
 *   { "fontsmissing": [ "Frutiger LT Com 45 Light", "Univers" ] }
 *
 * (seen with LibreOffice 24.2; a LibreOffice that does not keep the list
 * says nothing, and nothing is reported). The worker registers for that
 * one message and writes the names beside its other file, as
 * <profile>.fonts. The service puts them into its log line for the
 * document. The list is what LibreOffice met while loading - a font used
 * on a late page of a long text may not be on it.
 *
 * Not everything on that list is missing, and the worker takes off what
 * is not (fonts_ask, below): LibreOffice puts a name on it whenever the
 * font it drew with is not called exactly that, and it looks fonts up
 * less strictly than that.
 *
 * The names come out of the document. They are text from a process the
 * service does not trust in any case, and it treats them so: cut, cleaned
 * for the log, shown to no user.                                          */
#define LOKCB_FONTS_MISSING 57
#define FONTS_MAX 1000u             /* of the list of names, bytes          */
static struct dsc$descriptor g_fonts_path;  /* empty: nowhere to write      */
static char g_fonts[FONTS_MAX + 8]; /* the list, and room for ", ..."       */
static size_t g_fonts_n;
/* 0: nothing said; 1: being taken down; 2: g_fonts and g_fonts_n hold it.
 * LibreOffice calls back from its own threads when it pleases. This one
 * message comes while the registration is under way, but nothing is
 * staked on that: the first one is taken, by one thread, and read only
 * once it is complete. */
static int g_fonts_state;

static void fonts_cb(int type, const char *payload, void *data)
{
    int none = 0;
    size_t n, a, b;
    (void) data;
    if (type != LOKCB_FONTS_MISSING || !payload) return;
    if (!__atomic_compare_exchange_n(&g_fonts_state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    n = z_len(payload);
    /* the names are what stands between the brackets; a text without
     * them is taken as it is */
    for (a = 0; a < n && payload[a] != '['; a++) {}
    for (b = n; b > a && payload[b - 1] != ']'; b--) {}
    if (a < n && b > a + 1) {
        a++;
        b--;
    } else {
        a = 0;
        b = n;
    }
    while (a < b && payload[a] == ' ') a++;
    while (b > a && payload[b - 1] == ' ') b--;
    n = b - a;
    if (n > FONTS_MAX) {
        /* too long for a log line: whole names only, as far as they fit -
         * back to the end of a name (a quotation mark before a comma), or
         * failing that to the start of a character */
        static const char more[] = ", ...";
        size_t k, m;
        n = FONTS_MAX;
        for (k = n; k > 1 && !(payload[a + k - 1] == '"' && payload[a + k] == ','); k--) {}
        if (k > 1) n = k;
        else
            while (n && ((unsigned char) payload[a + n] & 0xC0) == 0x80) n--;
        mem_move(g_fonts, payload + a, n);
        for (m = 0; m < sizeof more - 1; m++) g_fonts[n++] = more[m];
    } else {
        mem_move(g_fonts, payload + a, n);
    }
    g_fonts_n = n;
    __atomic_store_n(&g_fonts_state, 2, __ATOMIC_RELEASE);
}

/* ---- which fonts there are in this worker ---------------------------------
 * The service wants to know, for its self-test: an administrator who is
 * told that a font was not found has to be able to look up what was there
 * (app.c, "which fonts a worker has"). It says so with a file,
 * <profile>.want; the answers are two more files beside the profile:
 *
 *   <profile>.fontlist  the fonts LibreOffice has, one name per line:
 *                       what it answers to ".uno:CharFontName", the list
 *                       its own font box shows -
 *                         { "commandName": ".uno:CharFontName",
 *                           "commandValues": { "Arial": [ "6", "7", ... ],
 *                                              "Bembo": [ ... ], ... } }
 *                       of which the names are the keys of the inner
 *                       object (seen with LibreOffice 24.2);
 *   <profile>.gdilist   on Windows, the font families Windows offers this
 *                       process, asked without LibreOffice: where a font
 *                       is in the second list and not in the first,
 *                       LibreOffice has left it out; where it is in
 *                       neither, Windows does not give it to the worker,
 *                       whatever it shows its administrator.
 *
 * Each list ends where FONTLIST_MAX bytes are full.                        */
#define FONTLIST_MAX 32000u
static struct dsc$descriptor g_want_path, g_list_path;
static struct dsc$descriptor g_alias_path;      /* <profile>.alias: see fonts_ask */

static int file_there(const struct dsc$descriptor *path)
{
    int there = 0;
#ifdef _WIN32
    $DESCRIPTOR_D(w);
    if (path->dsc$w_length && to_utf16(&w, path))
        there = GetFileAttributesW((const wchar_t *) w.dsc$a_pointer) != INVALID_FILE_ATTRIBUTES;
    str$free1_dx(&w);
#else
    $DESCRIPTOR_D(z);
    if (path->dsc$w_length && with_nul(&z, path)) there = access(z.dsc$a_pointer, F_OK) == 0;
    str$free1_dx(&z);
#endif
    return there;
}

/* The names out of LibreOffice's answer, into out (class D), one per
 * line. A name is a string that is followed by a colon, in the object
 * inside the outer one, outside every array. A backslash in a string
 * takes the next character with it; of the escapes only the three that
 * stand for themselves are undone (\", \\, \/). */
static void fontlist_names(const char *json, struct dsc$descriptor *out)
{
    static const $DESCRIPTOR(k_eol, "\n");
    size_t n = z_len(json), i = 0;
    int objects = 0, arrays = 0;
    while (i < n) {
        char ch = json[i++];
        if (ch == '{') objects++;
        else if (ch == '}') objects--;
        else if (ch == '[') arrays++;
        else if (ch == ']') arrays--;
        else if (ch == '"') {
            char t[256];
            size_t k = 0, j;
            struct dsc$descriptor name;
            while (i < n && json[i] != '"') {
                if (json[i] == '\\' && i + 1 < n) {
                    char e = json[i + 1];
                    if (e == '"' || e == '\\' || e == '/') {
                        if (k < sizeof t) t[k++] = e;
                    } else if (k + 1 < sizeof t) {
                        t[k++] = '\\';
                        t[k++] = e;
                    }
                    i += 2;
                } else {
                    if (k < sizeof t) t[k++] = json[i];
                    i++;
                }
            }
            if (i < n) i++;                                   /* the closing mark */
            for (j = i; j < n && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n'); j++) {}
            if (objects != 2 || arrays != 0 || j >= n || json[j] != ':' || !k) continue;
            if ((size_t) out->dsc$w_length + k + 1 > FONTLIST_MAX) return;
            if ($VMS_STATUS_SUCCESS(dsc_view(&name, t, k))) str$concat(out, out, &name, &k_eol, DSC_END);
        }
    }
}

/* the first max bytes of a small file; 0 if there is none */
static size_t file_get(const struct dsc$descriptor *path, char *p, size_t max)
{
    size_t got = 0;
    if (!path->dsc$w_length) return 0;
#ifdef _WIN32
    {
        $DESCRIPTOR_D(w);
        HANDLE h;
        DWORD done = 0;
        if (!to_utf16(&w, path)) return 0;
        h = CreateFileW((const wchar_t *) w.dsc$a_pointer, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            if (ReadFile(h, p, (DWORD) max, &done, NULL)) got = done;
            CloseHandle(h);
        }
        str$free1_dx(&w);
    }
#else
    {
        $DESCRIPTOR_D(z);
        int fd;
        if (!with_nul(&z, path)) return 0;
        fd = open(z.dsc$a_pointer, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t k = read(fd, p, max);
            if (k > 0) got = (size_t) k;
            close(fd);
        }
        str$free1_dx(&z);
    }
#endif
    return got;
}

/* ---- which of the fonts LibreOffice names are missing ----------------------
 * LibreOffice's list (above) holds every name for which it drew with a
 * font that is not called exactly that. Two kinds of them are no loss,
 * and an administrator who reads "did not find" for a font that is on
 * the page looks for a fault that is not there:
 *
 *   - A font found under another spelling of its name. LibreOffice looks
 *     a font up without regard to upper and lower case, blanks and
 *     hyphens - a font has several names, and they differ in just that:
 *     the family "Adelboden-Bold" is "Adelboden Bold" where Windows shows
 *     its full name and "AdelbodenBold" in a PDF. A document that asks
 *     for any of the three gets the font (tried with LibreOffice 24.2),
 *     and LibreOffice lists the two that are not the family's.
 *   - A font the administrator has given another one for (FontAliases:
 *     the service writes the pairs into the profile, where they are
 *     LibreOffice's replacement table, and beside the profile as
 *     <profile>.alias, in its own notation, for this). LibreOffice draws
 *     with the other font and lists the name all the same.
 *
 * Both are decided against the fonts LibreOffice has now, with the
 * document loaded - its answer to ".uno:CharFontName", as for the list
 * of the self-test. Without that answer nothing is taken off. A font the
 * document embeds is not in that answer (seen with LibreOffice 24.2) and
 * need not be: LibreOffice takes such a font in under the very name the
 * document has for it, and that name is not on its list. A second
 * spelling of it in the same document is, and stays there.
 *
 * LibreOffice compares more loosely than font_same() does: it leaves out
 * every character of ASCII that is neither letter nor digit. Blanks and
 * hyphens are the part of that which was tried; and a comparison that is
 * the stricter of the two errs to the safe side - it leaves a font on
 * the list that was found, never takes one off that was not.
 *
 * A name can be several: "Frutiger-Light;Calibri" is how the import of a
 * binary Word document passes on the alternative that file names for a
 * font. LibreOffice tries them in turn. The first is the font the
 * document wants, and it is the one that is looked at and reported.     */
static char font_lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (char) (ch - 'A' + 'a') : ch;
}

static int font_same(const char *a, size_t an, const char *b, size_t bn)
{
    size_t i = 0, j = 0, same = 0;
    for (;;) {
        while (i < an && (a[i] == ' ' || a[i] == '-')) i++;
        while (j < bn && (b[j] == ' ' || b[j] == '-')) j++;
        /* a name of blanks and hyphens alone is nobody's name */
        if (i == an || j == bn) return i == an && j == bn && same > 0;
        if (font_lower(a[i]) != font_lower(b[j])) return 0;
        i++;
        j++;
        same++;
    }
}

/* is there a font of that name in list (a name per line)? */
static int font_listed(const struct dsc$descriptor *list, const char *name, size_t n)
{
    const char *p = list->dsc$a_pointer;
    size_t len = list->dsc$w_length, from = 0, i;
    for (i = 0; i <= len; i++) {
        if (i < len && p[i] != '\n') continue;
        if (i > from && font_same(p + from, i - from, name, n)) return 1;
        from = i + 1;
    }
    return 0;
}

/* has the administrator named a font to draw name with, and is that font
 * there? aliases: the text of FontAliases, "From=To; From2=To2" */
static int font_aliased(const struct dsc$descriptor *aliases, const struct dsc$descriptor *list, const char *name,
                        size_t n)
{
    struct dsc$descriptor from, to;
    unsigned pairs = 0;
    int pos = 0;
    /* the pairs LibreOffice was given, and of those the first for this
     * name: it applies the first, and that one once */
    while (font_pair_next(aliases, &pos, &pairs, &from, &to))
        if (font_same(from.dsc$a_pointer, from.dsc$w_length, name, n))
            return font_listed(list, to.dsc$a_pointer, to.dsc$w_length);
    return 0;
}

/* asks LibreOffice which fonts doc had to do without and writes down the
 * ones that are missing. Called once the document is loaded; the PDF is
 * made whatever comes of this. */
#define ALIAS_NOTE_MAX 8192u
static char g_alias_text[ALIAS_NOTE_MAX];

static void fonts_ask(lok_office *office, lok_doc *doc)
{
    static const $DESCRIPTOR(k_cmd, ".uno:CharFontName");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_next, "\", \"");
    static const $DESCRIPTOR(k_more, ", ...");
    static const $DESCRIPTOR(k_more_only, "...");
    static const $DESCRIPTOR(k_eol, "\n");
    $DESCRIPTOR_D(have);                /* the fonts LibreOffice has, a name per line */
    $DESCRIPTOR_D(out);                 /* the names that stay                         */
    $DESCRIPTOR_D(kept);                /* the same, a name per line: for "said already" */
    struct dsc$descriptor aliases;
    lo_call c;
    size_t n, alias_n;
    int cut = 0, list = 0;
    if (!LOK_HAS(doc, lok_doc_class, registerCallback)) return;
    lo_init(&c, LO_FONTS, office, doc);
    lo(&c);
    if (__atomic_load_n(&g_fonts_state, __ATOMIC_ACQUIRE) != 2 || !g_fonts_n) return;
    n = g_fonts_n;
    if (LOK_HAS(doc, lok_doc_class, getCommandValues)) {
        lo_init(&c, LO_FONTLIST, office, doc);
        c.text = k_cmd.dsc$a_pointer;
        if (lo(&c)) {
            const char *said = c.said;
            fontlist_names(said, &have);
            /* given back to LibreOffice, by its own function (LO_FREE):
             * an editing worker lives on after this */
            lo_init(&c, LO_FREE, office, doc);
            c.text = said;
            (void) lo(&c);
        }
    }
    alias_n = file_get(&g_alias_path, g_alias_text, sizeof g_alias_text);
    if (!$VMS_STATUS_SUCCESS(dsc_view(&aliases, g_alias_text, alias_n))) dsc_view(&aliases, g_alias_text, 0);
    /* The list is "name", "name", ... - and LibreOffice writes a name
     * as it is, with whatever is in it, a quotation mark included (seen
     * with LibreOffice 24.2). So a name does not end at the next
     * quotation mark; it ends where the next one begins, at the four
     * characters between two names, or at the end of the list. Behind
     * the list there may be the ", ..." fonts_cb puts where it had to
     * cut. A text that is not of that form goes on as it came. */
    if (n >= k_more.dsc$w_length && mem_eq(g_fonts + n - k_more.dsc$w_length, k_more.dsc$a_pointer, k_more.dsc$w_length)) {
        cut = 1;
        n -= k_more.dsc$w_length;
    }
    if (n >= 2 && g_fonts[0] == '"' && g_fonts[n - 1] == '"') {
        size_t a = 1, end = n - 1;
        list = 1;
        while (a <= end) {
            struct dsc$descriptor name;
            size_t b = a, first;
            while (b < end && !(b + k_next.dsc$w_length <= end &&
                                mem_eq(g_fonts + b, k_next.dsc$a_pointer, k_next.dsc$w_length)))
                b++;
            for (first = a; first < b && g_fonts[first] != ';'; first++) {}
            /* taken off: a font LibreOffice has under that name, in its
             * own way of comparing, or has another for by FontAliases */
            if (first > a &&
                !(have.dsc$w_length && (font_listed(&have, g_fonts + a, first - a) ||
                                        font_aliased(&aliases, &have, g_fonts + a, first - a))) &&
                /* one font, one mention: a name with and without its
                 * alternative is on LibreOffice's list twice */
                !font_listed(&kept, g_fonts + a, first - a) &&
                $VMS_STATUS_SUCCESS(dsc_view(&name, g_fonts + a, first - a))) {
                str$concat(&out, &out, out.dsc$w_length ? &k_next : &k_quote, &name, DSC_END);
                str$concat(&kept, &kept, &name, &k_eol, DSC_END);
            }
            a = b + k_next.dsc$w_length;
        }
    }
    if (!list) {
        struct dsc$descriptor all;
        if ($VMS_STATUS_SUCCESS(dsc_view(&all, g_fonts, g_fonts_n))) file_put_at(&g_fonts_path, &all);
    } else {
        if (out.dsc$w_length) str$append(&out, &k_quote);
        if (cut) str$append(&out, out.dsc$w_length ? &k_more : &k_more_only);
        file_put_at(&g_fonts_path, &out);               /* writes nothing if nothing stays */
    }
    str$free1_dx(&have);
    str$free1_dx(&out);
    str$free1_dx(&kept);
}

#ifdef _WIN32
/* the families Windows has for this process, as EnumFontFamiliesEx gives
 * them: one call per family and script, so a name comes several times in
 * a row - and once more with an "@" in front for a font that can be set
 * vertically */
typedef struct gdi_list {
    char *p;
    size_t n;
    wchar_t last[LF_FACESIZE];
} gdi_list;
static char g_gdi_names[FONTLIST_MAX];

static int CALLBACK gdi_family(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
    gdi_list *l = (gdi_list *) lp;
    const wchar_t *name = lf->lfFaceName;
    char t[LF_FACESIZE * 3];
    unsigned k;
    int same = 1, m;
    (void) tm;
    (void) type;
    if (name[0] == L'@') return 1;
    for (k = 0; k < LF_FACESIZE; k++) {
        if (name[k] != l->last[k]) {
            same = 0;
            break;
        }
        if (!name[k]) break;
    }
    if (same) return 1;
    for (k = 0; k < LF_FACESIZE - 1 && name[k]; k++) l->last[k] = name[k];
    l->last[k] = 0;
    if (!k) return 1;
    m = WideCharToMultiByte(CP_UTF8, 0, name, (int) k, t, (int) sizeof t, NULL, NULL);
    if (m <= 0 || l->n + (size_t) m + 1 > FONTLIST_MAX) return 1;
    mem_move(l->p + l->n, t, (size_t) m);
    l->n += (size_t) m;
    l->p[l->n++] = '\n';
    return 1;
}

typedef HDC (WINAPI *g_newdc_fn)(HDC);
typedef BOOL (WINAPI *g_enddc_fn)(HDC);
typedef int (WINAPI *g_enumfonts_fn)(HDC, LPLOGFONTW, FONTENUMPROCW, LPARAM, DWORD);

/* gdi32 is not among the worker's imports either; LibreOffice has loaded
 * it long before a document is open */
static void gdilist_write(const struct dsc$descriptor *profile)
{
    static const $DESCRIPTOR(k_gdi32, "gdi32.dll");
    static const $DESCRIPTOR(k_newdc, "CreateCompatibleDC");
    static const $DESCRIPTOR(k_enddc, "DeleteDC");
    static const $DESCRIPTOR(k_enum, "EnumFontFamiliesExW");
    static const $DESCRIPTOR(k_suffix, ".gdilist");
    $DESCRIPTOR_D(w);
    $DESCRIPTOR_D(path);
    struct dsc$descriptor text;
    HMODULE g = NULL;
    g_newdc_fn newdc;
    g_enddc_fn enddc;
    g_enumfonts_fn enumfonts;
    gdi_list l;
    LOGFONTW lf;
    HDC dc;
    if (to_utf16(&w, &k_gdi32)) g = GetModuleHandleW((const wchar_t *) w.dsc$a_pointer);
    str$free1_dx(&w);
    if (!g) return;
    newdc = (g_newdc_fn) sym((void *) g, &k_newdc);
    enddc = (g_enddc_fn) sym((void *) g, &k_enddc);
    enumfonts = (g_enumfonts_fn) sym((void *) g, &k_enum);
    if (!newdc || !enddc || !enumfonts) return;
    dc = newdc(NULL);                             /* like the screen: every font there is */
    if (!dc) return;
    mem_fill(&l, 0, sizeof l);
    l.p = g_gdi_names;
    mem_fill(&lf, 0, sizeof lf);
    lf.lfCharSet = DEFAULT_CHARSET;               /* no name, every script: all families */
    enumfonts(dc, &lf, (FONTENUMPROCW) gdi_family, (LPARAM) &l, 0);
    enddc(dc);
    if (l.n && l.n <= 65535u && $VMS_STATUS_SUCCESS(dsc_view(&text, g_gdi_names, l.n)) &&
        $VMS_STATUS_SUCCESS(str$concat(&path, profile, &k_suffix, DSC_END)))
        file_put_at(&path, &text);
    str$free1_dx(&path);
}
#endif

/* writes the lists if the service has asked for them; the PDF is made
 * whatever comes of this */
static void fontlist_ask(lok_office *office, lok_doc *doc, const struct dsc$descriptor *profile)
{
    static const $DESCRIPTOR(k_cmd, ".uno:CharFontName");
    $DESCRIPTOR_D(names);
    lo_call c;
    if (!file_there(&g_want_path)) return;
    if (LOK_HAS(doc, lok_doc_class, getCommandValues)) {
        lo_init(&c, LO_FONTLIST, office, doc);
        c.text = k_cmd.dsc$a_pointer;
        if (lo(&c)) {
            const char *said = c.said;
            fontlist_names(said, &names);
            lo_init(&c, LO_FREE, office, doc);         /* LibreOffice's string, given back */
            c.text = said;
            (void) lo(&c);
        }
        file_put_at(&g_list_path, &names);
    }
    str$free1_dx(&names);
#ifdef _WIN32
    gdilist_write(profile);
#else
    (void) profile;
#endif
}

#ifdef _WIN32
/* ---- the server's own fonts ------------------------------------------------
 * The service has put the font files it keeps for its documents into the
 * profile of this job, as <profile>\user\fonts (app.c, "the fonts the
 * server keeps for its documents"). LibreOffice looks there by itself
 * where it is built to - and so that this does not hang on how a given
 * LibreOffice is built, the worker hands every file in that directory to
 * Windows first, for this process alone (FR_PRIVATE): the call LibreOffice
 * itself makes for the fonts a document embeds, which are the fonts that
 * were seen to arrive in a worker on the first server. Before LibreOffice
 * starts: it lists the fonts of the process once, early.
 *
 * Nothing is taken back; the fonts go with the process. A file Windows
 * does not take as a font is passed over - the service has looked at how
 * each begins, not further. Without the directory there is nothing to
 * do, and gdi32 is not even loaded for it.                                 */
typedef int (WINAPI *g_addfont_fn)(LPCWSTR, DWORD, PVOID);

static void fonts_take(const struct dsc$descriptor *profile)
{
    static const $DESCRIPTOR(k_dir, "\\user\\fonts\\");
    static const $DESCRIPTOR(k_all, "*");
    static const $DESCRIPTOR(k_gdi32, "gdi32.dll");
    static const $DESCRIPTOR(k_add, "AddFontResourceExW");
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(pat);
    $DESCRIPTOR_D(wdir);
    $DESCRIPTOR_D(wpat);
    $DESCRIPTOR_D(wgdi);
    WIN32_FIND_DATAW fd;
    HANDLE f = INVALID_HANDLE_VALUE;
    HMODULE g = NULL;
    g_addfont_fn add = NULL;
    if ($VMS_STATUS_SUCCESS(str$concat(&dir, profile, &k_dir, DSC_END)) &&
        $VMS_STATUS_SUCCESS(str$concat(&pat, &dir, &k_all, DSC_END)) && to_utf16(&wdir, &dir) && to_utf16(&wpat, &pat))
        f = FindFirstFileW((const wchar_t *) wpat.dsc$a_pointer, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        if (to_utf16(&wgdi, &k_gdi32))
            g = LoadLibraryExW((const wchar_t *) wgdi.dsc$a_pointer, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (g) add = (g_addfont_fn) sym((void *) g, &k_add);
        do {
            struct dsc$descriptor head, name;
            $DESCRIPTOR_D(wpath);
            size_t k = 0;
            if (!add || (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) continue;
            while (k < MAX_PATH && fd.cFileName[k]) k++;
            /* <directory>\ and the name, both as Windows has them: the
             * directory without its terminator, the name with one */
            if (k < MAX_PATH &&
                $VMS_STATUS_SUCCESS(dsc_view(&head, wdir.dsc$a_pointer, (size_t) wdir.dsc$w_length - sizeof(wchar_t))) &&
                $VMS_STATUS_SUCCESS(dsc_view(&name, (const char *) fd.cFileName, (k + 1) * sizeof(wchar_t))) &&
                $VMS_STATUS_SUCCESS(str$concat(&wpath, &head, &name, DSC_END)))
                add((const wchar_t *) wpath.dsc$a_pointer, FR_PRIVATE, NULL);
            str$free1_dx(&wpath);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    str$free1_dx(&dir);
    str$free1_dx(&pat);
    str$free1_dx(&wdir);
    str$free1_dx(&wpat);
    str$free1_dx(&wgdi);
}
#else
/* elsewhere LibreOffice finds them where the service has put them */
static void fonts_take(const struct dsc$descriptor *profile) { (void) profile; }
#endif

/* what LibreOffice itself says about the failure, and which LibreOffice it
 * is (getVersionInfo returns a small JSON object). Neither string is freed:
 * the process ends right after. */
static void diag_lo(lok_office *office, const struct dsc$descriptor *what)
{
    lo_call c;
    lo_init(&c, LO_WHY, office, NULL);
    lo(&c);
    diag(what, c.said);
    if (c.version) diag(&d_version, c.version);
}

static int run(const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
               const struct dsc$descriptor *in, const struct dsc$descriptor *out)
{
    /* constants: NUL-terminated as C literals, see above */
    static const $DESCRIPTOR(k_hook, "libreofficekit_hook_2");
    static const $DESCRIPTOR(k_batch, "Batch=true");
    static const $DESCRIPTOR(k_pdf, "pdf");
    $DESCRIPTOR_D(prof_url);
    $DESCRIPTOR_D(in_url);
    $DESCRIPTOR_D(out_url);
    $DESCRIPTOR_D(zdir);
    $DESCRIPTOR_D(zprof);
    $DESCRIPTOR_D(zin);
    $DESCRIPTOR_D(zout);
    void *lib;
    lok_hook2 hook;
    lok_office *office;
    lok_doc *doc;
    lo_call c;

    /* the strings stay allocated until the process ends (quit) */
    if (!file_url(&prof_url, profile) || !file_url(&in_url, in) || !file_url(&out_url, out)) return WX_ARGS;
    if (!with_nul(&zdir, lodir) || !with_nul(&zprof, &prof_url) || !with_nul(&zin, &in_url) ||
        !with_nul(&zout, &out_url))
        return WX_ARGS;

    step(&s_lib, &s_lib_done, 1);
    lib = load_lo(lodir);
    if (!lib) { diag_load(&d_load); return WX_LOAD_LO; }
    hook = (lok_hook2) sym(lib, &k_hook);
    if (!hook) { diag(&d_hook, NULL); return WX_NO_HOOK; }
    step(&s_start, &s_start_done, 1);
    fonts_take(profile);
    office = hook(zdir.dsc$a_pointer, zprof.dsc$a_pointer);
    if (!office) { diag(&d_init, NULL); return WX_INIT; }
    /* LibreOffice runs, and its main loop with it: from here on the calls
     * are made there (see "where the calls into LibreOffice are made") */
    loop_attach();
    if (!LOK_HAS(office, lok_office_class, documentLoadWithOptions)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    step(&s_doc, &s_doc_done, 1);
    /* Batch=true: LibreOffice must never wait for an answer. Without it a
     * damaged package (e.g. a ZIP that is not a valid document) makes it
     * ask whether to repair the file - and wait forever, since nobody can
     * answer; with it the load fails at once. Observed with LibreOffice
     * 24.2: 0 s with Batch=true, still waiting after 40 s without. */
    lo_init(&c, LO_LOAD, office, NULL);
    c.text = zin.dsc$a_pointer;
    c.more = k_batch.dsc$a_pointer;
    if (!lo(&c)) { diag_lo(office, &d_doc); return WX_LOAD_DOC; }
    doc = c.doc;
    if (!LOK_HAS(doc, lok_doc_class, saveAs)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    fonts_ask(office, doc);
    fontlist_ask(office, doc, profile);
    step(&s_pdf, &s_pdf_done, 1);
    lo_init(&c, LO_SAVE, office, doc);
    c.text = zout.dsc$a_pointer;
    c.more = k_pdf.dsc$a_pointer;
    if (!lo(&c)) {
        diag_lo(office, &d_export);
        return WX_EXPORT;
    }
    return WX_OK;
}

/* ======================================================================== */
/* edit mode: a long-lived process that holds one document open and is
 * driven by the service over stdin/stdout with the frames of wframe.h.
 *
 * Two threads are involved. This loop reads one frame at a time and has
 * the LibreOfficeKit call for it made (lo(): on Windows in LibreOffice's
 * main thread, elsewhere here). But libreofficekit_hook_2 starts
 * LibreOffice's own main loop on a thread of its own, and that thread is
 * where key events are processed (postKeyEvent only queues them) and where
 * LibreOffice's reports arrive (edit_cb is called from it): the areas to
 * paint again, and for every view its cursor, its selection and the
 * states of the commands. Verified against
 * LibreOffice 24.2: the save-result callback arrives while this thread is
 * still waiting inside WF_SAVE. This thread never waits for LibreOffice's
 * main loop inside a call it has handed over - the loop could not run to
 * end the wait: what is waited for (the end of a save, a pause for a
 * timer) is waited for here, between calls. The callback state is
 * guarded by g_rect_lock; the lock is held only for the few instructions
 * that touch that state, never across a LibreOfficeKit call or pipe I/O,
 * so neither thread can deadlock the other.                                */

#define MAX_RECT 256
static int g_rect[MAX_RECT][4];     /* invalidated areas, twips            */
static const void *g_rect_who[MAX_RECT];    /* the slot of the view each was
                                       reported to, NULL for the load-time
                                       view (a spreadsheet's are the view's
                                       own: WF_SYNC)                       */
static int g_nrect;
static int g_all;                   /* the whole document was invalidated  */
/* What the document is (WF_KIND_*, from LibreOffice), how many parts it
 * has - a workbook's sheets - and the first one's name: WF_LOADED. Set
 * once, before the frame loop reads its first frame; read only by it. */
static unsigned g_kind;
static unsigned g_parts;
static char g_part_name[WF_PART_NAME_MAX];
static size_t g_part_name_len;
static int g_drawn = 1;             /* a workbook's probe tile was drawn
                                       (sheet_drawn); 1 for every other kind */
static int g_save_done, g_save_ok;  /* completion of our .uno:SaveAs       */
static int g_view0;                 /* the load-time view: it holds our
                                       callback registration, so the save
                                       result is delivered for it          */

/* The views handed out by WF_VIEW, one per editor. Every frame that names a
 * view is checked against this list: LibreOfficeKit's setView does nothing
 * for an id it does not know (SfxLokHelper::setView only switches to a view
 * it finds), so the current view would stay selected, and a key arriving
 * for a view that was just closed (a page's close beacon races its last
 * requests) would otherwise be typed into another editor's view. g_view0 is
 * never listed - it is ours, not an editor's. Only the frame loop thread
 * touches the list. 64 editors on one document is far beyond what one
 * LibreOffice process serves well; a 65th open is refused. */
#define MAX_VIEWS 64
static int g_views[MAX_VIEWS];
static int g_nviews;

static int view_known(uint32_t v)
{
    int i;
    for (i = 0; i < g_nviews; i++)
        if ((uint32_t) g_views[i] == v) return 1;
    return 0;
}

static void view_forget(uint32_t v)
{
    int i;
    for (i = 0; i < g_nviews; i++)
        if ((uint32_t) g_views[i] == v) { g_views[i] = g_views[--g_nviews]; return; }
}

/* set when input (key, mouse, UNO command) was posted since the last save,
 * so the next save has to make sure LibreOffice has applied it (WF_SAVE).
 * Only the frame loop thread touches it, so it needs no lock. */
static int g_input_pending;

/* What LibreOffice tells a view about itself, kept until the page asks
 * (WF_SYNC): where the cursor is, what is selected, and the state of the
 * commands the ribbon shows (wframe.h has the list). Each view registers
 * its own callback with its slot here as the address, so a report says
 * whose it is. seq goes up with every change: the page names the number
 * it has and is sent the state only if that is no longer it.
 *
 * Written by LibreOffice's thread (edit_cb), read by the frame loop; both
 * under g_rect_lock. A slot is free while its id is negative.            */
typedef struct view_state {
    int id;                              /* LibreOffice's number of the view   */
    uint32_t seq;
    int cur_set, cur_hidden;             /* the cursor: a place was reported;
                                            LibreOffice said it is not shown   */
    int cur[4];                          /* x, y, w, h in twips                */
    unsigned nsel;
    int sel[WF_SEL_MAX][4];              /* the selection, rectangle by rectangle */
    unsigned short slen[WF_STATES];      /* bytes of a state; 0xFFFF: none yet  */
    char sval[WF_STATES][WF_STATE_VALUE_MAX];
    /* a spreadsheet's (wframe.h, WF_SYNCED): the cell cursor - "hidden"
     * while the cell is being edited, when LibreOffice reports it as
     * EMPTY and the text cursor is the one to show -, the address and
     * the content of the cell, as the name box and the formula bar of a
     * spreadsheet show them */
    int cell_set, cell_hidden;
    int cell[4];                         /* x, y, w, h in the view's twips     */
    unsigned short addr_len, fx_len;
    int fx_cut;                          /* the content is longer than fx      */
    char addr[WF_ADDR_MAX];
    char fx[WF_FX_MAX];
    /* the size of the document as LibreOffice tells this view: in a
     * spreadsheet it is the view's own, in twips of its zoom, and grows
     * as its cursor goes further (0: none told yet) */
    long doc_w, doc_h;
    /* the zoom this view was last given (WF_CLIENT), in the frame loop's
     * hands alone: the frame that brings it again tells LibreOffice
     * nothing new */
    uint32_t zoom_px, zoom_tw;
    /* the number of the workbook's sheets as this view last saw them
     * (sheets_take): when it is another one, the state has changed */
    uint64_t sheets_hash;
} view_state;
static view_state g_vs[MAX_VIEWS];
#define NO_STATE 0xFFFFu

static long g_doc_w, g_doc_h;            /* the document's size, twips: it grows
                                            and shrinks with its pages        */
/* Reports of LibreOffice, counted: the frame loop reads the count before
 * it posts the first input after a WF_SYNC (input_mark) and, for the next
 * WF_SYNC, waits for it to move and to come to rest (settle). An atomic
 * counter; the mark and its flag belong to the frame loop alone. */
static unsigned g_cb_seen, g_cb_mark;
static int g_cb_marked;

/* before input is posted: from here on LibreOffice's reports are about it.
 * Once for a row of events - a click is two, and what it changes is
 * reported after the first of them. */
static void input_mark(void)
{
    if (g_cb_marked) return;
    g_cb_mark = __atomic_load_n(&g_cb_seen, __ATOMIC_ACQUIRE);
    g_cb_marked = 1;
}

#define SETTLE_MS 100               /* > Writer's 20 ms input-buffer timer  */

/* callback types (LibreOfficeKitEnums.h, LibreOffice 24.2) */
#define LOKCB_INVALIDATE_TILES  0
#define LOKCB_CURSOR            1   /* this view's cursor: "x, y, w, h"               */
#define LOKCB_SELECTION         2   /* its selection: "x, y, w, h; x, y, w, h", or "" */
#define LOKCB_CURSOR_VISIBLE    5   /* "true" or "false"                              */
#define LOKCB_STATE             8   /* ".uno:Bold=true", or JSON for some commands    */
#define LOKCB_DOC_SIZE         13   /* "width, height"                                */
#define LOKCB_UNO_RESULT       16   /* payload: {"commandName": ..., "success": ...} */
/* a spreadsheet's */
#define LOKCB_CELL_CURSOR      17   /* "x, y, w, h, column, row", or "EMPTY" while the
                                       cell is being edited                           */
#define LOKCB_CELL_FORMULA     19   /* the cell's content as its formula bar shows it */
#define LOKCB_CELL_ADDRESS     34   /* "B7", "A1:C4"                                  */

/* How long a dispatched save waits to be told by LibreOffice that it is
 * done. Up to 0.30.550 this was 120 s, as a large document may take a
 * while; but the first Windows server never told at all (no
 * LOKCB_UNO_RESULT, as no changed areas - edit_cb), and every save took
 * two of those waits and then failed, with the page showing "Saving..."
 * for four minutes. A save that is not told in 10 s is now made once
 * more, directly (WF_SAVE), and the worker saves directly from then on. */
#define SAVE_NOTIFY_MS 10000u
static int g_save_direct;           /* this LibreOffice does not tell: save directly */

/* a static lock (no init call needed on either platform) for all of the
 * callback state above: g_rect, g_nrect, g_all, g_save_done, g_save_ok */
#ifdef _WIN32
static SRWLOCK g_rect_lock = SRWLOCK_INIT;
#define RECT_LOCK()   AcquireSRWLockExclusive(&g_rect_lock)
#define RECT_UNLOCK() ReleaseSRWLockExclusive(&g_rect_lock)
#else
#include <pthread.h>
static pthread_mutex_t g_rect_lock = PTHREAD_MUTEX_INITIALIZER;
#define RECT_LOCK()   pthread_mutex_lock(&g_rect_lock)
#define RECT_UNLOCK() pthread_mutex_unlock(&g_rect_lock)
#endif

/*
 * Short sleeps and the clock that measures them, for the waits between
 * calls into LibreOffice (settle, the save, the pause before it).
 *
 * The waits used to count their sleeps - "2 ms each" - as the time that
 * had passed. On Windows a Sleep(2) lasts until the next tick of the
 * system clock, which by default comes every 15.6 ms: a wait of "150 ms"
 * after a key took over a second, every key felt slow, and the save's
 * bound of 120 s would have been a quarter of an hour - past the
 * service's own bound for a save, so a hung save would have been ended by
 * the service killing the worker instead of the worker saying it failed.
 * Seen in the log of the first installation of 0.30 on Windows; on Linux,
 * where a sleep is what it is asked to be, the tests could not show it.
 *
 * So the waits now measure the time on fine_ms(), a clock in
 * milliseconds that does not depend on the tick (QueryPerformanceCounter;
 * CLOCK_MONOTONIC on Linux), and sleep_ms() sleeps on a high-resolution
 * timer on Windows, as the service's wait for the pipe does
 * (src/win/editworker.c, wait_readable). Where Windows has none (before
 * 1803) the sleep is the Sleep it used to be - and, measured on the
 * clock, the waits still end when they should.
 *
 * Both are called by the thread that reads the frames, and only by it:
 * the one timer is that thread's.
 */
#ifdef _WIN32
static uint64_t fine_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart && !QueryPerformanceFrequency(&freq)) freq.QuadPart = 0;
    if (!freq.QuadPart || !QueryPerformanceCounter(&t)) return GetTickCount64();
    return (uint64_t) (t.QuadPart / freq.QuadPart) * 1000u + (uint64_t) (t.QuadPart % freq.QuadPart) * 1000u / (uint64_t) freq.QuadPart;
}

static void sleep_ms(unsigned ms)
{
    static HANDLE timer;
    static int tried;
    LARGE_INTEGER due;
    if (!tried) {
        tried = 1;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    due.QuadPart = -(LONGLONG) ms * 10000;                /* relative, in 100 ns */
    /* (the wait has an end of its own, should the timer never fire) */
    if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE) ||
        WaitForSingleObject(timer, ms + 100) == WAIT_FAILED)
        Sleep(ms);
}
#else
static uint64_t fine_ms(void) { return mono_ms(); }

static void sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t) (ms / 1000);
    ts.tv_nsec = (long) (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

/* does hay (n bytes) contain needle? - the callback payloads are small, so
 * a plain scan is enough, and it keeps C-library string functions out */
static int z_has(const char *hay, size_t n, const char *needle)
{
    size_t m = z_len(needle), i, j;
    if (m == 0) return 1;
    for (i = 0; i + m <= n; i++) {
        for (j = 0; j < m && hay[i + j] == needle[j]; j++)
            ;
        if (j == m) return 1;
    }
    return 0;
}

/* did a UNO command result report failure? The payload is LibreOffice's
 * JSON, e.g. {"commandName": ".uno:SaveAs", "success": false}; the
 * spacing is not fixed, so skip blanks and the colon after the key. A
 * result without a "success" field did not report a failure. */
static int uno_failed(const char *p, size_t n)
{
    static const char key[] = "\"success\"";
    size_t m = sizeof key - 1, i, j;
    for (i = 0; i + m <= n; i++) {
        for (j = 0; j < m && p[i + j] == key[j]; j++)
            ;
        if (j == m) {
            i += m;
            while (i < n && (p[i] == ' ' || p[i] == ':')) i++;
            return i + 5 <= n && p[i] == 'f' && p[i + 1] == 'a' && p[i + 2] == 'l' && p[i + 3] == 's' &&
                   p[i + 4] == 'e';
        }
    }
    return 0;
}

/* Is a sheet hidden, by what LibreOffice says of it - getPartInfo:
 * { "visible": "0", "selected": "0", "rtllayout": "0" } (24.2)? The value
 * after the key, with or without quotation marks; whatever is not plainly
 * "0" or false is taken for shown. */
static int info_hidden(const char *s)
{
    static const char key[] = "\"visible\"";
    size_t n = z_len(s), m = sizeof key - 1, i, j;
    for (i = 0; i + m <= n; i++) {
        for (j = 0; j < m && s[i + j] == key[j]; j++) {}
        if (j < m) continue;
        for (i += m; i < n && (s[i] == ' ' || s[i] == ':' || s[i] == '"'); i++) {}
        return i < n && (s[i] == '0' || s[i] == 'f');
    }
    return 0;
}

/* The workbook's sheets as view c->view sees them, into g_sheets: one
 * call into LibreOffice's thread for all of them (lo_do, LO_PARTS) - each
 * call there is a message to another thread on Windows, and this is done
 * for every poll of a workbook's editor. The names and the answers of
 * getPartInfo are LibreOffice's strings and go back to it at once. A
 * LibreOffice without getPartInfo has no hidden sheets here. */
static void sheets_fill(lo_call *c)
{
    lok_doc *d = c->doc;
    int n, i, info_ok = LOK_HAS(d, lok_doc_class, getPartInfo);
    int give = LOK_HAS(c->office, lok_office_class, freeError);
    d->pClass->setView(d, c->view);
    g_sheets.cur = d->pClass->getPart(d);
    n = d->pClass->getParts(d);
    if (n < 0 || (unsigned) n > WF_PARTS_MAX) n = 0;
    g_sheets.n = (unsigned) n;
    for (i = 0; i < n; i++) {
        char *name = d->pClass->getPartName(d, i);
        char *info = info_ok ? d->pClass->getPartInfo(d, i) : NULL;
        size_t k = name ? z_len(name) : 0;
        if (k > WF_SHEET_NAME_MAX) {
            k = WF_SHEET_NAME_MAX;
            while (k && ((unsigned char) name[k] & 0xC0) == 0x80) k--;
        }
        if (k) mem_move(g_sheets.name[i], name, k);
        g_sheets.len[i] = (unsigned char) k;
        g_sheets.hidden[i] = (unsigned char) (info && info_hidden(info));
        if (give && name) c->office->pClass->freeError(name);
        if (give && info) c->office->pClass->freeError(info);
    }
}

/* g_sheets for a view, fresh; and a number for what it holds (FNV-1a over
 * the sheet shown, the names and which are hidden), by which a change is
 * seen without keeping the last one */
static uint64_t sheets_take(lok_office *office, lok_doc *doc, uint32_t view)
{
    lo_call c;
    uint64_t h = 1469598103934665603ull;
    unsigned i, k;
    lo_init(&c, LO_PARTS, office, doc);
    c.view = (int) view;
    lo(&c);
#define FNV(b) (h = (h ^ (unsigned char) (b)) * 1099511628211ull)
    FNV(g_sheets.cur); FNV(g_sheets.cur >> 8); FNV(g_sheets.n); FNV(g_sheets.n >> 8);
    for (i = 0; i < g_sheets.n; i++) {
        FNV(g_sheets.hidden[i]);
        FNV(g_sheets.len[i]);
        for (k = 0; k < g_sheets.len[i]; k++) FNV(g_sheets.name[i][k]);
    }
#undef FNV
    return h;
}

/*
 * A new sheet, made sure of (from 0.30.650). "+" added none on the first
 * Windows server, with LibreOffice 25.2 - and nothing anywhere said so:
 * the page sent the command, the worker passed it on, LibreOffice did
 * what it did with it, and the tabs stayed as they were. Here the number
 * of sheets is looked at after the command, for a moment (LibreOffice may
 * carry out a command a little later, in its main loop); where it did not
 * grow, the sheet is asked for once more with a name of the worker's -
 * the one LibreOffice gives a new sheet itself, "Sheet<n>" - and failing
 * that, once more at the end of the workbook (".uno:Add"). Each only
 * after the one before came to nothing, so that a sheet is never added
 * twice. 1 if there is a new sheet; 0 is told to the service, which says
 * so in its log (app.c, h_edit_input) - a workbook whose structure is
 * protected takes no new sheet at all.
 */
#define SHEET_WAIT_MS 1500u
#ifdef WOPI_TEST_DEAF
static int g_test_nosheet;                  /* see WF_ARG (the test build) */
#endif
static int sheets_grew(lok_office *office, lok_doc *doc, uint32_t view, unsigned had)
{
    uint64_t start = fine_ms();
    for (;;) {
        (void) sheets_take(office, doc, view);
        if (g_sheets.n > had) return 1;
        if (fine_ms() - start >= SHEET_WAIT_MS) return 0;
        sleep_ms(20);
    }
}

/* "Sheet<n>": the first n from had + 1 on that no sheet has (sheet names
 * are compared without regard to case, as Calc compares them; the names
 * here are ASCII) */
static void sheet_new_name(unsigned had, char *out, size_t cap)
{
    unsigned n, i;
    for (n = had + 1; n < had + 1 + WF_PARTS_MAX + 1; n++) {
        char num[12];
        size_t k = 0, len, j;
        unsigned v = n;
        int taken = 0;
        do { num[k++] = (char) ('0' + v % 10u); v /= 10u; } while (v && k < sizeof num);
        len = 5 + k;
        if (len + 1 > cap) return;
        mem_move(out, "Sheet", 5);
        for (j = 0; j < k; j++) out[5 + j] = num[k - 1 - j];
        out[len] = 0;
        for (i = 0; i < g_sheets.n && !taken; i++) {
            if (g_sheets.len[i] != len) continue;
            for (j = 0; j < len; j++) {
                char a = g_sheets.name[i][j], b = out[j];
                if (a >= 'a' && a <= 'z') a = (char) (a - 32);
                if (b >= 'a' && b <= 'z') b = (char) (b - 32);
                if (a != b) break;
            }
            taken = j == len;
        }
        if (!taken) return;
    }
}

/*
 * Does LibreOffice draw this workbook? LibreOffice 25.8 and later on
 * Windows do not: every tile of a spreadsheet comes back opaque black but
 * for its first pixel, while a text is drawn as it should be (seen on the
 * first Windows server; reported for 25.8.7, 26.2.7 and 26.8.1 as
 * tdf#174143, 25.2.7 draws them). The device a tile is painted on is sized
 * by a call (SetSizeUsingBuffer) that LibreOffice's devices for Windows no
 * longer carry out from 25.8 on; the painting of a text sizes the device
 * once more by itself, that of a spreadsheet does not, and draws into the
 * one pixel the device has.
 *
 * So the worker paints one small tile of the sheet's top left corner when
 * it has loaded a workbook - 32 pixels for 480 twips, 100 % - and looks
 * for exactly that: every pixel opaque black (B=G=R=0, A=255) but the
 * first, which is not. A sheet LibreOffice draws has its white cells and
 * grid lines there; one whose cells there are black has a black first
 * pixel as well, and is taken as drawn. 0: not drawn; the service then
 * does not edit the workbook and says why (wframe.h, WF_LOADED).
 */
#define PROBE_PX 32
/* A presentation's first slide is tried the same way, from 0.30.640: how
 * a slide is painted on Windows has not been seen yet, and a slide that
 * came out black would be a show of black slides. (A slide whose corner
 * is black has a black first pixel, and is taken as drawn.) */
static int sheet_drawn(lok_office *office, lok_doc *doc, int view)
{
    /* static: no initialised array on the stack (README, "Strings and
     * memory"); one probe a worker */
    static unsigned char px[PROBE_PX * PROBE_PX * 4];
    lo_call c;
    size_t i;
    mem_fill(px, 0, sizeof px);
    lo_init(&c, LO_TILE, office, doc);
    c.view = view;
    c.pixels = px;
    c.n[0] = PROBE_PX; c.n[1] = PROBE_PX;
    c.n[2] = 0; c.n[3] = 0;
    c.n[4] = PROBE_PX * 15; c.n[5] = PROBE_PX * 15;
    if (g_kind == WF_KIND_SLIDES) c.part = 0;
    if (!lo(&c)) return 1;                 /* nothing to tell from */
#ifdef WOPI_TEST_BLANK
    /* Only in a build for the tests (test/Makefile, lokworker-blank): the
     * tile as LibreOffice 25.8 and later paint it on Windows */
    for (i = 0; i < sizeof px; i += 4) { px[i] = px[i + 1] = px[i + 2] = 0; px[i + 3] = 255; }
    px[0] = px[1] = px[2] = 255;
#endif
    for (i = 4; i < sizeof px; i += 4)
        if (px[i] || px[i + 1] || px[i + 2] || px[i + 3] != 255) return 1;
    return !(px[0] || px[1] || px[2]);
}

/*
 * What of a text's tile is not a page is made transparent - the grey
 * between the pages and beside them is the page's own (editor.css).
 *
 * LibreOffice paints the pages of a text and leaves what lies between them
 * alone. On Linux that is the transparent device LibreOfficeKit paints on
 * (lokworker's buffer: 0,0,0,0). On Windows LibreOffice paints on a device
 * of its own and copies the pixels into the buffer afterwards, from a
 * device without transparency: what it left alone arrives opaque black,
 * and a text was shown with black bands between its pages and beside them
 * (seen on the first Windows server, 0.30.600). LibreOffice's shadow of a
 * page, which it draws just outside the page, comes out as dark smudge
 * there. So every pixel that lies wholly outside every page is set to
 * transparent here, on either system; the page draws a border around the
 * pages instead of the shadow (editor.js).
 *
 * Where the pages are, LibreOffice says (getPartPageRectangles, wframe.h):
 * asked again whenever the document's size has changed - pages come and
 * go then - and kept in between. They are one below the other, the topmost
 * first; a list that is not in that order is not used, and nothing is made
 * transparent.
 */
static int32_t g_prect[WF_PAGES_MAX][4];    /* x, y, w, h of each page    */
static unsigned g_nprect;
static long g_prect_w = -1, g_prect_h = -1; /* the size they belong to    */

static void pages_take(lok_office *office, lok_doc *doc, long dw, long dh)
{
    lo_call c;
    const char *said;
    size_t n, at = 0;
    uint32_t rc[4];
    if (dw == g_prect_w && dh == g_prect_h) return;
    g_prect_w = dw;
    g_prect_h = dh;
    g_nprect = 0;
    lo_init(&c, LO_PAGES, office, doc);
    if (!lo(&c)) return;
    said = c.said;
    n = z_len(said);
    while (g_nprect < WF_PAGES_MAX && wf_page_next(said, n, &at, rc)) {
        /* (each value is at most WF_COORD_MAX: an int32 holds it) */
        if (g_nprect && (int32_t) rc[1] < g_prect[g_nprect - 1][1]) { g_nprect = 0; break; }
        g_prect[g_nprect][0] = (int32_t) rc[0];
        g_prect[g_nprect][1] = (int32_t) rc[1];
        g_prect[g_nprect][2] = (int32_t) rc[2];
        g_prect[g_nprect][3] = (int32_t) rc[3];
        g_nprect++;
    }
    lo_init(&c, LO_FREE, office, doc);
    c.text = said;
    lo(&c);
}

/* the tile of tw x th twips at tx, ty in cw x ch pixels: the pixels that
 * lie wholly outside every one of the n pages rect made transparent. A
 * slide is one page: the slide's own size (WF_TILE). */
static void outside_clear(const int32_t (*rect)[4], unsigned n, unsigned char *px, int cw, int ch, int tx, int ty,
                          int tw, int th)
{
    unsigned p = 0;
    int row, from, to;
    if (!n || cw <= 0 || ch <= 0) return;
    for (row = 0; row < ch; row++) {
        /* the twips the row covers: [y0, y1) */
        int64_t y0 = ty + (int64_t) row * th / ch, y1 = ty + (int64_t) (row + 1) * th / ch;
        const int32_t *pg = NULL;
        unsigned char *line = px + (size_t) row * (size_t) cw * 4u;
        /* the rows go down, and so do the pages: the ones that end above
         * this row are passed for good */
        while (p < n && (int64_t) rect[p][1] + rect[p][3] <= y0) p++;
        if (p < n && rect[p][1] < y1) pg = rect[p];
        if (!pg) {
            mem_fill(line, 0, (size_t) cw * 4u);
            continue;
        }
        /* within the row: the columns before the page's left edge and from
         * its right edge on */
        for (from = 0; from < cw && tx + (int64_t) (from + 1) * tw / cw <= pg[0]; from++) {}
        for (to = from; to < cw && tx + (int64_t) to * tw / cw < (int64_t) pg[0] + pg[2]; to++) {}
        if (from > 0) mem_fill(line, 0, (size_t) from * 4u);
        if (to < cw) mem_fill(line + (size_t) to * 4u, 0, (size_t) (cw - to) * 4u);
    }
}

/* a decimal integer from a cursor over the callback payload ("x, y, w, h") */
static int cb_int(const char **p, const char *end)
{
    int v = 0, neg = 0;
    while (*p < end && (**p == ' ' || **p == ',')) (*p)++;
    if (*p < end && **p == '-') { neg = 1; (*p)++; }
    while (*p < end && **p >= '0' && **p <= '9') { v = v * 10 + (**p - '0'); (*p)++; }
    return neg ? -v : v;
}

/* the slot of a view, or NULL; and the opening of one for a view that is
 * about to register (lo_do, LO_VIEW_NEW) */
static view_state *view_slot(uint32_t id)
{
    int i;
    for (i = 0; i < MAX_VIEWS; i++)
        if (g_vs[i].id >= 0 && (uint32_t) g_vs[i].id == id) return &g_vs[i];
    return NULL;
}

static void view_open(void *slot, int id)
{
    view_state *v = (view_state *) slot;
    int i;
    RECT_LOCK();
    v->seq = 1;
    v->cur_set = v->cur_hidden = 0;
    v->nsel = 0;
    for (i = 0; i < WF_STATES; i++) v->slen[i] = NO_STATE;
    v->cell_set = v->cell_hidden = 0;
    v->addr_len = v->fx_len = 0;
    v->fx_cut = 0;
    v->doc_w = v->doc_h = 0;
    v->zoom_px = v->zoom_tw = 0;
    v->sheets_hash = 0;
    v->id = id;
    RECT_UNLOCK();
}

/* What LibreOffice reports while a document is edited.
 *
 * To every view that has a callback: the areas to paint again (type 0,
 * "x, y, w, h" in twips or "EMPTY" for all of it) and the document's new
 * size. They are taken from every view - the one the document was loaded
 * with (data is NULL for it) and the editors' - although each change is
 * then reported once per view: an area that is in the list twice is
 * painted again once all the same, and the size is the same number. Up
 * to 0.30.500 they were taken from the load-time view alone, and on the
 * first Windows server that ran the editor that view was told nothing:
 * text that was typed was in the document and on no page. (Why it is
 * told nothing there is not known; that it costs nothing to listen to
 * all views is.)
 *
 * To a view about itself: its cursor, its selection, the states of the
 * commands. Those go into the view's slot.
 *
 * A payload is LibreOffice's text and is read as that: numbers are taken
 * digit by digit until something else comes, a state's name is looked up
 * in the list of the ones the page shows, and its value is cut where the
 * slot ends.                                                              */
static void edit_cb(int type, const char *payload, void *data)
{
    view_state *v = (view_state *) data;
    const char *p = payload ? payload : "", *end = p + z_len(p);
    int x = 0, y = 0, w = 0, h = 0, whole;
#ifdef WOPI_TEST_DEAF
    /* Only in a build for the tests (test/Makefile, lokworker-deaf): the
     * load-time view is told nothing, and no view is told which areas
     * changed or that a save is done - as on the first Windows server that
     * ran the editor. The tests show with it that the editor works without
     * any of it, which they cannot show with a LibreOffice that says it
     * all. */
    if (!v || type == LOKCB_INVALIDATE_TILES || type == LOKCB_UNO_RESULT) return;
#endif
    if (type == LOKCB_UNO_RESULT) {
        /* we post only .uno:SaveAs with "notify when finished", so this
         * is the end of a save (WF_SAVE waits for it) */
        size_t n = payload ? z_len(payload) : 0;
        if (n && z_has(payload, n, ".uno:SaveAs")) {
            int ok = !uno_failed(payload, n);
            RECT_LOCK();
            g_save_ok = ok;
            g_save_done = 1;
            RECT_UNLOCK();
        }
        return;
    }
    switch (type) {
    case LOKCB_INVALIDATE_TILES:
        /* parse outside the lock: the payload belongs to this call only */
        whole = !payload || payload[0] == 'E';
        if (!whole) { x = cb_int(&p, end); y = cb_int(&p, end); w = cb_int(&p, end); h = cb_int(&p, end); }
        RECT_LOCK();
        if (whole || g_all || g_nrect >= MAX_RECT) {
            g_all = 1;                            /* whole document, or too many: repaint all */
        } else {
            g_rect[g_nrect][0] = x; g_rect[g_nrect][1] = y;
            g_rect[g_nrect][2] = w; g_rect[g_nrect][3] = h;
            g_rect_who[g_nrect] = v;
            g_nrect++;
        }
        RECT_UNLOCK();
        break;
    case LOKCB_DOC_SIZE:
        /* a spreadsheet says "" after a cell was cleared: nothing to take */
        w = cb_int(&p, end); h = cb_int(&p, end);
        if (w <= 0 || h <= 0) return;
        RECT_LOCK();
        g_doc_w = w;
        g_doc_h = h;
        if (v) { v->doc_w = w; v->doc_h = h; }
        RECT_UNLOCK();
        break;
    case LOKCB_CELL_CURSOR: {
        /* "x, y, w, h, column, row" - the last two are not needed: the
         * address comes on its own (LOKCB_CELL_ADDRESS) */
        int hidden = p[0] == 'E';
        if (!v) return;
        if (!hidden) { x = cb_int(&p, end); y = cb_int(&p, end); w = cb_int(&p, end); h = cb_int(&p, end); }
        RECT_LOCK();
        v->cell_hidden = hidden;
        if (!hidden) { v->cell[0] = x; v->cell[1] = y; v->cell[2] = w; v->cell[3] = h; }
        v->cell_set = 1;
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    case LOKCB_CELL_FORMULA:
    case LOKCB_CELL_ADDRESS: {
        /* text, kept as far as the room for it goes and cut between two
         * characters: an address is short, a cell may hold 32767
         * characters, of which the first WF_FX_MAX bytes travel - and the
         * page is told that there was more (wframe.h) */
        size_t n = (size_t) (end - p), room = type == LOKCB_CELL_FORMULA ? WF_FX_MAX : WF_ADDR_MAX;
        int cut = n > room;
        if (!v) return;
        if (cut) {
            n = room;
            while (n && ((unsigned char) p[n] & 0xC0) == 0x80) n--;
        }
        RECT_LOCK();
        if (type == LOKCB_CELL_FORMULA) {
            mem_move(v->fx, p, n);
            v->fx_len = (unsigned short) n;
            v->fx_cut = cut;
        } else {
            mem_move(v->addr, p, n);
            v->addr_len = (unsigned short) n;
        }
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    case LOKCB_CURSOR:
        if (!v) return;
        x = cb_int(&p, end); y = cb_int(&p, end); w = cb_int(&p, end); h = cb_int(&p, end);
        RECT_LOCK();
        v->cur[0] = x; v->cur[1] = y; v->cur[2] = w; v->cur[3] = h;
        v->cur_set = 1;
        v->seq++;
        RECT_UNLOCK();
        break;
    case LOKCB_CURSOR_VISIBLE:
        /* said when it changes - a picture is selected, and no longer -
         * and not for a new view, whose cursor is shown without a word
         * (seen with LibreOffice 24.2): shown is what was not called
         * hidden */
        if (!v) return;
        RECT_LOCK();
        v->cur_hidden = p[0] != 't';
        v->seq++;
        RECT_UNLOCK();
        break;
    case LOKCB_SELECTION: {
        unsigned n = 0;
        if (!v) return;
        RECT_LOCK();
        /* rectangle after rectangle, a semicolon between two; one without
         * a digit in it ends the list, and so does the room for them */
        while (n < WF_SEL_MAX) {
            while (p < end && (*p == ' ' || *p == ';')) p++;
            if (p >= end || ((*p < '0' || *p > '9') && *p != '-')) break;
            v->sel[n][0] = cb_int(&p, end); v->sel[n][1] = cb_int(&p, end);
            v->sel[n][2] = cb_int(&p, end); v->sel[n][3] = cb_int(&p, end);
            n++;
        }
        v->nsel = n;
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    case LOKCB_STATE: {
        static const char uno[] = ".uno:";
        struct dsc$descriptor name;
        size_t k = 0, eq, n = (size_t) (end - p), vn;
        int idx;
        if (!v) return;
        while (k < sizeof uno - 1 && k < n && p[k] == uno[k]) k++;
        if (k != sizeof uno - 1) return;              /* the JSON form: none of ours */
        for (eq = k; eq < n && p[eq] != '='; eq++) {}
        if (eq == n || !$VMS_STATUS_SUCCESS(dsc_view(&name, p + k, eq - k))) return;
        idx = wf_state_index(&name);
        if (idx < 0) return;
        vn = n - eq - 1;
        if (vn > WF_STATE_VALUE_MAX) vn = WF_STATE_VALUE_MAX;
        RECT_LOCK();
        mem_move(v->sval[idx], p + eq + 1, vn);
        v->slen[idx] = (unsigned short) vn;
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    default:
        return;
    }
    __atomic_add_fetch(&g_cb_seen, 1, __ATOMIC_RELEASE);
}

/* Waits for LibreOffice to have applied what was posted to it since the
 * last WF_SYNC, and for its reports about that to be in: until the first
 * report, then until none has come for a moment - at most wait_ms in all.
 * Input that changes nothing (an arrow key at the end of the text, the
 * release of a mouse button) brings no report; that is waited for
 * SETTLE_FIRST_MS, no longer. Nothing was posted: no wait.
 *
 * What it does not wait for is what LibreOffice reports late by design:
 * the states of the commands come from a timer of its own, a third of a
 * second to more than a second after the input (measured with LibreOffice
 * 24.2). The page asks again for those (.../events).
 *
 * A wait by looking again, with a sleep between two looks: it is on the
 * frame loop's thread, which must not wait for LibreOffice's loop in any
 * way that this loop could not end (see above), and a few milliseconds
 * are what the wait is about anyway. Writer buffers typed characters for
 * 20 ms before it applies them.                                           */
#define SETTLE_FIRST_MS 60u
#define SETTLE_QUIET_MS 12u
static void settle(unsigned wait_ms)
{
    unsigned seen = g_cb_mark, now;
    uint64_t start, last, t;
    int moved = 0;
    if (!g_cb_marked) return;
    g_cb_marked = 0;
    /* the time is the clock's, not the number of sleeps (sleep_ms) */
    start = last = fine_ms();
    while ((t = fine_ms()) - start < wait_ms) {
        now = __atomic_load_n(&g_cb_seen, __ATOMIC_ACQUIRE);
        if (now != seen) {
            seen = now;
            moved = 1;
            last = t;
        } else if (moved ? t - last >= SETTLE_QUIET_MS : t - start >= SETTLE_FIRST_MS) {
            break;
        }
        sleep_ms(2);
    }
}

/* the names of the paragraph styles out of LibreOffice's answer to
 * ".uno:StyleApply", a name per line in out (class D) -
 *   { "commandName": ".uno:StyleApply", "commandValues": {
 *       "CharacterStyles": [ ... ], "ParagraphStyles": [ "Text Body", ... ], ... } }
 * (seen with LibreOffice 24.2): the strings of the array that follows
 * the key. A backslash takes the next character with it, which undoes
 * the escapes that stand for themselves (LibreOffice writes \" and \\,
 * and everything beyond ASCII as it is). A name of more than 100 bytes
 * is left out: it could not be chosen (wframe.h, WF_ARG_STYLE). */
#define STYLES_MAX 16000u
static void style_names(const char *json, struct dsc$descriptor *out)
{
    static const char key[] = "\"ParagraphStyles\"";
    static const $DESCRIPTOR(k_eol, "\n");
    size_t n = z_len(json), i, m = sizeof key - 1, j;
    for (i = 0; i + m <= n; i++) {
        for (j = 0; j < m && json[i + j] == key[j]; j++) {}
        if (j == m) break;
    }
    if (i + m > n) return;
    for (i += m; i < n && json[i] != '['; i++)
        if (json[i] == '{' || json[i] == '}') return;
    for (i++; i < n && json[i] != ']'; i++) {
        char t[100];
        struct dsc$descriptor name;
        size_t k = 0;
        int longer = 0;
        if (json[i] != '"') continue;
        for (i++; i < n && json[i] != '"'; i++) {
            if (json[i] == '\\' && i + 1 < n) i++;
            if (k < sizeof t) t[k++] = json[i];
            else longer = 1;
        }
        if (!k || longer || (size_t) out->dsc$w_length + k + 1 > STYLES_MAX) continue;
        if ($VMS_STATUS_SUCCESS(dsc_view(&name, t, k))) str$concat(out, out, &name, &k_eol, DSC_END);
    }
}

/* One list of a spreadsheet's headers out of LibreOffice's answer to
 * ".uno:ViewRowColumnHeaders?x=..&y=..&width=..&height=.." -
 *
 *   { "commandName": ".uno:ViewRowColumnHeaders",
 *     "rows": [ { "text": 6, "size": 66, "groupLevels": 0 },
 *               { "text": "7", "size": 77 }, { "text": "8", "size": 88 }, ... ],
 *     "columns": [ ... ] }
 *
 * (LibreOffice 24.2): the first entry of a list has a number for its text
 * - the index of the first column or row in the area - and where that one
 * begins; every further entry is a label and where that one ends, in
 * pixels of the view's zoom. Appended to b as wframe.h has it (WF_HEADERS):
 * u32 first, i32 start, u32 n, n * (str label, i32 end), with at most
 * WF_HDR_MAX entries and labels of at most WF_HDR_LABEL_MAX bytes - longer
 * ones are cut, a label is "XFD" or "1048576". Members other than text and
 * size are passed over, whatever their value. 0 if there is no such list,
 * or it is not made as above.
 *
 * Read as style_names reads: a character at a time, with the bounds of
 * the answer checked at each - the answer is LibreOffice's, about a
 * document from outside, and a hand-written reader for this one shape
 * is shorter than the JSON reader of the service (which the worker does
 * not have) would be to use. */
static size_t hdr_skip(const char *s, size_t i, size_t n)
{
    while (i < n && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t' || s[i] == ',')) i++;
    return i;
}

static int header_list(buf *b, const char *s, size_t n, const char *key)
{
    size_t m = z_len(key), i, j, at_n = 0;
    uint32_t count = 0;
    int first = 1;
    for (i = 0; i + m <= n; i++) {
        for (j = 0; j < m && s[i + j] == key[j]; j++) {}
        if (j == m) break;
    }
    if (i + m > n) return 0;
    i = hdr_skip(s, i + m, n);
    if (i >= n || s[i] != ':') return 0;
    i = hdr_skip(s, i + 1, n);
    if (i >= n || s[i] != '[') return 0;
    for (i++;;) {
        char label[WF_HDR_LABEL_MAX];
        size_t llen = 0;
        int have_text = 0, have_size = 0, text_num = 0;
        int64_t num = 0, size = 0;
        i = hdr_skip(s, i, n);
        if (i >= n) return 0;
        if (s[i] == ']') break;
        if (s[i] != '{') return 0;
        for (i++;;) {
            /* a member: "name": value */
            size_t k0, k1;
            int is_text, is_size;
            i = hdr_skip(s, i, n);
            if (i >= n) return 0;
            if (s[i] == '}') { i++; break; }
            if (s[i] != '"') return 0;
            for (k0 = ++i; i < n && s[i] != '"'; i++)
                if (s[i] == '\\') i++;
            if (i >= n) return 0;
            k1 = i++;
            is_text = k1 - k0 == 4 && s[k0] == 't' && s[k0 + 1] == 'e' && s[k0 + 2] == 'x' && s[k0 + 3] == 't';
            is_size = k1 - k0 == 4 && s[k0] == 's' && s[k0 + 1] == 'i' && s[k0 + 2] == 'z' && s[k0 + 3] == 'e';
            i = hdr_skip(s, i, n);
            if (i >= n || s[i] != ':') return 0;
            i = hdr_skip(s, i + 1, n);
            if (i >= n) return 0;
            if (s[i] == '"') {
                /* a string: a label is kept, backslash and all that it
                 * stands before taken as the character itself */
                for (i++; i < n && s[i] != '"'; i++) {
                    if (s[i] == '\\' && i + 1 < n) i++;
                    if (is_text && llen < sizeof label) label[llen++] = s[i];
                }
                if (i >= n) return 0;
                i++;
                if (is_text) { have_text = 1; text_num = 0; }
            } else if (s[i] == '-' || (s[i] >= '0' && s[i] <= '9')) {
                int neg = s[i] == '-';
                int64_t v = 0;
                for (i += neg; i < n && s[i] >= '0' && s[i] <= '9'; i++)
                    if (v < 0x7FFFFFFF) v = v * 10 + (s[i] - '0');
                if (neg) v = -v;
                if (is_text) { have_text = 1; text_num = 1; num = v; }
                if (is_size) { have_size = 1; size = v; }
            } else {
                /* true, false, null, or the value of a member that is not
                 * read - also an array or an object, which another
                 * LibreOffice may have here (groups of rows): passed over
                 * to where the member ends, the brackets counted and the
                 * strings in them skipped as strings */
                int depth = 0;
                while (i < n && (depth > 0 || (s[i] != ',' && s[i] != '}'))) {
                    if (s[i] == '"') {
                        for (i++; i < n && s[i] != '"'; i++)
                            if (s[i] == '\\') i++;
                    } else if (s[i] == '[' || s[i] == '{') {
                        if (++depth > 32) return 0;
                    } else if (s[i] == ']' || s[i] == '}') {
                        depth--;
                    }
                    i++;
                }
                if (i >= n) return 0;
            }
        }
        if (!have_text || !have_size || size < -0x7FFFFFFF || size > 0x7FFFFFFF) return 0;
        if (first) {
            /* which one comes first, and where it begins */
            if (!text_num || num < 0) return 0;
            wf_u32(b, (uint32_t) num);
            wf_i32(b, (int32_t) size);
            at_n = b->len;
            wf_u32(b, 0);
            first = 0;
        } else if (count < WF_HDR_MAX) {
            struct dsc$descriptor l;
            if (text_num) {
                /* a number where a label was expected: its digits */
                char d[12];
                size_t k = sizeof d;
                uint64_t u = num < 0 ? 0u : (uint64_t) num;
                do { d[--k] = (char) ('0' + u % 10u); u /= 10u; } while (u && k);
                llen = sizeof d - k < sizeof label ? sizeof d - k : sizeof label;
                mem_move(label, d + k, llen);
            }
            dsc_view(&l, label, llen);
            wf_str(b, &l);
            wf_i32(b, (int32_t) size);
            count++;
        }
    }
    if (first || b->failed) return 0;
    /* the number of entries, now that it is known, where it was left
     * room for (big-endian, as every number of a frame) */
    b->p[at_n] = (unsigned char) (count >> 24); b->p[at_n + 1] = (unsigned char) (count >> 16);
    b->p[at_n + 2] = (unsigned char) (count >> 8); b->p[at_n + 3] = (unsigned char) count;
    return 1;
}

#ifdef _WIN32
static int read_n(void *p, size_t n)
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    size_t got = 0;
    while (got < n) {
        DWORD k = 0;
        if (!ReadFile(h, (char *) p + got, (DWORD) (n - got), &k, NULL) || k == 0) return 0;
        got += k;
    }
    return 1;
}
static int write_n(const void *p, size_t n)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    size_t put = 0;
    while (put < n) {
        DWORD k = 0;
        if (!WriteFile(h, (const char *) p + put, (DWORD) (n - put), &k, NULL) || k == 0) return 0;
        put += k;
    }
    return 1;
}
#else
static int read_n(void *p, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t k = read(0, (char *) p + got, n - got);
        if (k <= 0) return 0;
        got += (size_t) k;
    }
    return 1;
}
static int write_n(const void *p, size_t n)
{
    size_t put = 0;
    while (put < n) {
        ssize_t k = write(1, (const char *) p + put, n - put);
        if (k <= 0) return 0;
        put += (size_t) k;
    }
    return 1;
}
#endif

/* one frame: u32 length (type + payload), then the bytes, read in bulk
 * into a zone buffer */
static int frame_read_bulk(unsigned int zone, unsigned char *type, unsigned char **pp, uint32_t *plen, size_t max)
{
    /* where an empty payload "is": nothing is read from it, but the
     * address is handed out and has to outlive this function (it used to
     * be the address of a local variable) */
    static unsigned char none[1];
    unsigned char len4[4];
    uint32_t len;
    unsigned char *mem;
    if (!read_n(len4, 4)) return 0;
    len = ((uint32_t) len4[0] << 24) | ((uint32_t) len4[1] << 16) | ((uint32_t) len4[2] << 8) | len4[3];
    if (len < 1 || len - 1 > max) return 0;
    if (!read_n(type, 1)) return 0;
    len--;
    mem = len ? (unsigned char *) zalloc(zone, len) : none;
    if (len && !mem) return 0;
    if (len && !read_n(mem, len)) return 0;
    *pp = mem;
    *plen = len;
    return 1;
}

static int frame_write(const buf *payload)
{
    unsigned char len4[4];
    uint32_t len = (uint32_t) payload->len;
    len4[0] = (unsigned char) (len >> 24); len4[1] = (unsigned char) (len >> 16);
    len4[2] = (unsigned char) (len >> 8);  len4[3] = (unsigned char) len;
    return write_n(len4, 4) && write_n(payload->p, payload->len);
}

/* a one-byte-type reply with no payload, and an error reply */
static int reply_simple(unsigned int zone, unsigned char type)
{
    buf b;
    int ok;
    buf_init(&b, zone, 16);
    wf_u8(&b, type);
    ok = !b.failed && frame_write(&b);
    buf_free(&b);
    return ok;
}

static int reply_err(unsigned int zone, const char *msg)
{
    buf b;
    struct dsc$descriptor m;
    int ok;
    buf_init(&b, zone, 1024);
    dsc_view(&m, msg, z_len(msg));
    wf_u8(&b, WF_ERR);
    wf_str(&b, &m);
    ok = !b.failed && frame_write(&b);
    buf_free(&b);
    return ok;
}

/* The export filter for an extension comes from the table the service
 * decides by as well (wf_save_filter, wframe.h). WF_SAVE dispatches
 * .uno:SaveAs, whose FilterName argument is the filter NAME ("MS Word
 * 2007 XML"). (The direct saveAs call would instead take the format token
 * "docx" - passing it a filter name makes it fail, which is how the first
 * save bug showed up.) */

/* the JSON arguments of .uno:SaveAs, NUL-terminated. The URL comes from
 * file_url, which percent-encodes everything but [A-Za-z0-9-._~/:], and
 * the filter names are our own constants (wframe.c), so neither can contain a
 * quote or backslash and no JSON escaping is needed. Overwrite: the save
 * file (<jobdir>/out.<ext>, app.c) is the same for every save of the
 * document, and the barrier in WF_SAVE writes it twice. SaveTo: store a copy
 * ("save to"), so the open document stays bound to its original file. */
static int save_args(struct dsc$descriptor *out, const struct dsc$descriptor *url,
                     const struct dsc$descriptor *filter)
{
    static const $DESCRIPTOR(a1, "{\"URL\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a2, "\"},\"FilterName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a3, "\"},\"Overwrite\":{\"type\":\"boolean\",\"value\":true},"
                                 "\"SaveTo\":{\"type\":\"boolean\",\"value\":true}}");
    return $VMS_STATUS_SUCCESS(str$concat(out, &a1, url, &a2, filter, &a3, &dsc_nul, DSC_END));
}

/* One .uno:SaveAs with "notify when finished", then a wait for the
 * result: SAVE_DONE, SAVE_REFUSED (LibreOffice said it failed) or
 * SAVE_SILENT (no answer in time).
 *
 * The result is delivered only to the view the command was posted on, and
 * only if that view has a callback. It is posted on an editor's view, if
 * there is one: those have a callback for certain, registered right after
 * the view was made and made current (LO_VIEW_NEW). The load-time view
 * was the one up to 0.30.500, and on the first Windows server that ran
 * the editor it was told nothing - neither the changed areas (edit_cb) nor,
 * by every sign, the end of a save. A save with no editor left (none is
 * made so: the last editor's save comes before its view is closed) uses
 * the load-time view as before. */
enum { SAVE_DONE = 0, SAVE_REFUSED = 1, SAVE_SILENT = 2, SAVE_UNASKED = 3 };
static int save_view(void)
{
    int k;
    for (k = 0; k < MAX_VIEWS; k++)
        if (g_vs[k].id >= 0) return g_vs[k].id;
    return g_view0;
}

static int uno_save(lok_doc *doc, const struct dsc$descriptor *args)
{
    static const $DESCRIPTOR(k_saveas, ".uno:SaveAs");
    lo_call c;
    uint64_t start;
    int done = 0, ok = 0;
    RECT_LOCK();
    g_save_done = 0;
    g_save_ok = 0;
    RECT_UNLOCK();
    lo_init(&c, LO_UNO, NULL, doc);
    c.view = save_view();
    c.text = k_saveas.dsc$a_pointer;
    c.more = args->dsc$a_pointer;
    c.n[0] = 1;                                   /* tell when it is done */
    lo(&c);
    /* until the callback says it is done, or SAVE_NOTIFY_MS on the clock
     * (not counted in sleeps: sleep_ms) */
    for (start = fine_ms(); fine_ms() - start < SAVE_NOTIFY_MS;) {
        RECT_LOCK();
        done = g_save_done;
        ok = g_save_ok;
        RECT_UNLOCK();
        if (done) break;
        sleep_ms(2);
    }
    return !done ? SAVE_SILENT : ok ? SAVE_DONE : SAVE_REFUSED;
}

/* The save without the dispatcher: LibreOfficeKit's own saveAs, which
 * stores a copy (storeToURL; the open document stays bound to its file)
 * and answers when it is done - the call the conversions make. It is
 * made where LibreOffice is not heard to tell the end of a dispatched
 * save (SAVE_NOTIFY_MS).
 *
 * The dispatcher was chosen for its order (WF_SAVE): a dispatched save is
 * queued behind the keys posted before it, a direct one runs at once. On
 * Windows a direct save is queued too: every call into LibreOffice is a
 * message to its main thread (lo, "where the calls into LibreOffice are
 * made"), and a posted key is one as well (a user event of LibreOffice's),
 * in the same queue, taken in the order they were posted. The pause
 * before it (SETTLE_MS) is for Writer's flush of typed characters, as in
 * WF_SAVE. The format is the file's extension (docx, docm, odt), which
 * saveAs maps to the filter itself, as wf_save_filter does. */
static int direct_save(lok_office *office, lok_doc *doc, const struct dsc$descriptor *url,
                       const struct dsc$descriptor *fmt)
{
    $DESCRIPTOR_D(zurl);
    $DESCRIPTOR_D(zfmt);
    lo_call c;
    int ok = 0;
    if (with_nul(&zurl, url) && with_nul(&zfmt, fmt)) {
        if (g_input_pending) sleep_ms(SETTLE_MS);
        lo_init(&c, LO_SAVE, office, doc);
        c.text = zurl.dsc$a_pointer;
        c.more = zfmt.dsc$a_pointer;
        ok = lo(&c);
    }
    str$free1_dx(&zurl);
    str$free1_dx(&zfmt);
    return ok;
}

static int edit_loop(lok_office *office, lok_doc *doc, unsigned int zone)
{
    static const $DESCRIPTOR(k_render_args, "{}");
    /* the options of a reading view's view: no online spelling (WF_VIEW) */
    static const $DESCRIPTOR(k_read_args, "{\".uno:SpellOnline\":{\"type\":\"boolean\",\"value\":\"false\"}}");
    lo_call c;
    long dw, dh;
    int k;
    for (k = 0; k < MAX_VIEWS; k++) g_vs[k].id = -1;
    lo_init(&c, LO_EDIT_BEGIN, office, doc);
    c.text = k_render_args.dsc$a_pointer;
    lo(&c);
    g_view0 = c.view;
#ifdef WOPI_TEST_DEAF
    /* (the test build: a text as on Windows, of which LibreOffice has laid
     * out part when it is loaded - WF_SYNC asks again) */
    if (c.kind == WF_KIND_TEXT && c.high > 1) c.high /= 2;
#endif
    RECT_LOCK();
    g_doc_w = c.wide;
    g_doc_h = c.high;
    RECT_UNLOCK();
    /* a kind beyond the known ones is "other", which nobody edits */
    g_kind = c.kind >= 0 && c.kind <= WF_KIND_OTHER ? (unsigned) c.kind : WF_KIND_OTHER;
    g_parts = c.parts > 0 ? (unsigned) c.parts : 0;
    if (c.said) {
        /* the name, as far as it goes and cut between two characters; the
         * string is LibreOffice's and goes back to it */
        const char *said = c.said;
        size_t n = z_len(said);
        if (n > sizeof g_part_name) {
            n = sizeof g_part_name;
            while (n && ((unsigned char) said[n] & 0xC0) == 0x80) n--;
        }
        mem_move(g_part_name, said, n);
        g_part_name_len = n;
        lo_init(&c, LO_FREE, office, doc);
        c.text = said;
        lo(&c);
    }
    if (g_kind == WF_KIND_SHEET || g_kind == WF_KIND_SLIDES) g_drawn = sheet_drawn(office, doc, g_view0);
    for (;;) {
        unsigned char type = 0, *pl = NULL;
        uint32_t plen = 0;
        wfrd r;
        /* Everything a request allocates - its payload, a tile, the reply -
         * lives in this zone until the reply has been written, and one
         * reset gives all of it back. No path through the switch below can
         * forget a block that way. One did: the tile buffer was never
         * freed, 262 KB for every tile of every repaint, until the job's
         * memory limit ended the worker and with it the session of
         * everybody editing the document. Nothing else uses the zone. */
        lib$reset_vm_zone(&zone);
        if (!frame_read_bulk(zone, &type, &pl, &plen, 64u * 1024u * 1024u)) return 0;
        wf_read_init(&r, pl, plen);
        RECT_LOCK();
        dw = g_doc_w;
        dh = g_doc_h;
        RECT_UNLOCK();
        switch (type) {
        case WF_LOAD: {
            /* the document is already open (it was loaded before the loop);
             * LOAD asks for its size and what it is (wframe.h) */
            buf b;
            struct dsc$descriptor name;
            dsc_view(&name, g_part_name, g_part_name_len);
            buf_init(&b, zone, 32 + g_part_name_len);
            wf_u8(&b, WF_LOADED);
            wf_u32(&b, (uint32_t) dw);
            wf_u32(&b, (uint32_t) dh);
            wf_u8(&b, g_kind);
            wf_u32(&b, g_parts);
            wf_str(&b, &name);
            wf_u8(&b, g_drawn ? 1u : 0u);
            if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
            buf_free(&b);
            break;
        }
        case WF_VIEW: {
            /* a new editing view for another user (co-authoring) */
            int id;
            buf b;
            view_state *slot = NULL;
            for (k = 0; k < MAX_VIEWS && !slot; k++)
                if (g_vs[k].id < 0) slot = &g_vs[k];
            if (g_nviews == MAX_VIEWS || !slot) { if (!reply_err(zone, "too many views")) return 0; break; }
            lo_init(&c, LO_VIEW_NEW, office, doc);
            /* From 0.30.620 a byte may come with it: WF_VIEW_READ, a view of
             * the reading view, which underlines no word it cannot spell -
             * a reader can correct none (wframe.h) */
            c.text = plen >= 1 && (pl[0] & WF_VIEW_READ) ? k_read_args.dsc$a_pointer : k_render_args.dsc$a_pointer;
            c.slot = slot;
            if (!lo(&c)) { if (!reply_err(zone, "no view")) return 0; break; }
            id = c.view;
            g_views[g_nviews++] = id;
            buf_init(&b, zone, 16);
            wf_u8(&b, WF_VIEWID);
            wf_u32(&b, (uint32_t) id);
            if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
            buf_free(&b);
            break;
        }
        case WF_VCLOSE: {
            uint32_t view = wf_get_u32(&r);
            /* idempotent: closing an unknown or already closed view is
             * acknowledged without touching LibreOffice */
            if (wf_ok(&r) && view_known(view)) {
                view_state *slot = view_slot(view);
                view_forget(view);
                lo_init(&c, LO_VIEW_END, office, doc);
                c.view = (int) view;
                lo(&c);
                /* the slot is free again once LibreOffice has no view left
                 * that reports into it */
                if (slot) {
                    RECT_LOCK();
                    slot->id = -1;
                    RECT_UNLOCK();
                }
            }
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_TILE: {
            uint32_t view = wf_get_u32(&r);
            uint32_t part = wf_get_u32(&r);
            int tx = wf_get_i32(&r), ty = wf_get_i32(&r), tw = wf_get_i32(&r), th = wf_get_i32(&r);
            uint32_t cw = wf_get_u32(&r), ch = wf_get_u32(&r);
            size_t px = (size_t) cw * ch * 4;
            unsigned char *buf0;
            buf b;
            /* the service has checked the request; checked again here,
             * so that nothing else that could write to this pipe gets
             * values to LibreOffice that no page would send (wframe.h) */
            if (!wf_ok(&r) || tx < 0 || ty < 0 || tw < 0 || th < 0 ||
                !wf_tile_ok((uint64_t) tx, (uint64_t) ty, (uint64_t) tw, (uint64_t) th, cw, ch)) {
                reply_err(zone, "bad tile");
                break;
            }
            if (!view_known(view)) { reply_err(zone, "unknown view"); break; }
            /* a presentation's slide, one of those there are; in the
             * other documents the part is not used (one view, one part) */
            if (g_kind == WF_KIND_SLIDES && part >= g_parts) { reply_err(zone, "no such slide"); break; }
            buf0 = (unsigned char *) zalloc(zone, px);
            if (!buf0) { reply_err(zone, "tile memory"); break; }
            lo_init(&c, LO_TILE, office, doc);
            c.view = (int) view;
            c.pixels = buf0;
            c.n[0] = (int) cw; c.n[1] = (int) ch;
            c.n[2] = tx; c.n[3] = ty; c.n[4] = tw; c.n[5] = th;
            if (g_kind == WF_KIND_SLIDES) c.part = (int) part;
            lo(&c);
            if (g_kind == WF_KIND_TEXT || g_kind == WF_KIND_SLIDES) {
#ifdef WOPI_TEST_DEAF
                /* (the test build: what lies between the pages arrives
                 * opaque black, as on Windows - outside_clear) */
                size_t q;
                for (q = 0; q < px; q += 4)
                    if (buf0[q + 3] == 0) { buf0[q] = buf0[q + 1] = buf0[q + 2] = 0; buf0[q + 3] = 255; }
#endif
                if (g_kind == WF_KIND_TEXT) {
                    pages_take(office, doc, dw, dh);
                    outside_clear((const int32_t (*)[4]) g_prect, g_nprect, buf0, (int) cw, (int) ch, tx, ty, tw, th);
                } else {
                    /* a slide is a page of its own size, at 0,0 */
                    static int32_t slide[1][4];
                    slide[0][0] = 0; slide[0][1] = 0;
                    slide[0][2] = (int32_t) dw; slide[0][3] = (int32_t) dh;
                    outside_clear((const int32_t (*)[4]) slide, 1, buf0, (int) cw, (int) ch, tx, ty, tw, th);
                }
            }
            /* LibreOffice renders premultiplied BGRA: the page is opaque, the
             * area outside it is transparent (0,0,0,0), and anti-aliased page
             * edges are partly transparent (verified on 24.2). The browser's
             * putImageData expects straight (non-premultiplied) RGBA, so swap
             * B and R and, for the partly transparent pixels only, divide
             * the colour by alpha (rounded, capped at 255). Opaque and fully
             * transparent pixels need no division. */
            {
                size_t i;
                for (i = 0; i < px; i += 4) {
                    unsigned b = buf0[i], g = buf0[i + 1], rr = buf0[i + 2], a = buf0[i + 3];
                    if (a != 0 && a != 255) {
                        rr = (rr * 255 + a / 2) / a; if (rr > 255) rr = 255;
                        g = (g * 255 + a / 2) / a;   if (g > 255) g = 255;
                        b = (b * 255 + a / 2) / a;   if (b > 255) b = 255;
                    }
                    buf0[i] = (unsigned char) rr; buf0[i + 1] = (unsigned char) g; buf0[i + 2] = (unsigned char) b;
                }
            }
            buf_init(&b, zone, px + 16);
            wf_u8(&b, WF_TILEDATA);
            wf_u32(&b, cw);
            wf_u32(&b, ch);
            wf_bytes(&b, buf0, px);
            if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
            buf_free(&b);
            break;
        }
        case WF_TEXTSEL: {
            /* the reading view's selection (wframe.h): one end of it, or
             * the cursor, to a point - no mouse, nothing else */
            uint32_t view = wf_get_u32(&r);
            unsigned what = wf_get_u8(&r);
            int x = wf_get_i32(&r), y = wf_get_i32(&r);
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, "unknown view")) return 0; break; }
            if (x < 0 || y < 0 || !wf_textsel_ok(what, (uint64_t) x, (uint64_t) y)) {
                if (!reply_err(zone, "selection refused")) return 0;
                break;
            }
            input_mark();
            lo_init(&c, LO_TEXTSEL, office, doc);
            c.view = (int) view;
            c.n[0] = (int) what; c.n[1] = x; c.n[2] = y;
            lo(&c);
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_KEY: {
            uint32_t view = wf_get_u32(&r);
            unsigned kt = wf_get_u8(&r);
            int cc = wf_get_i32(&r), kc = wf_get_i32(&r);
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, "unknown view")) return 0; break; }
            if (cc < 0 || kc < 0 || !wf_key_ok(g_kind, kt, (uint64_t) cc, (uint64_t) kc)) {
                if (!reply_err(zone, "key refused")) return 0;
                break;
            }
            input_mark();
            lo_init(&c, LO_KEY, office, doc);
            c.view = (int) view;
            c.n[0] = (int) kt; c.n[1] = cc; c.n[2] = kc;
            lo(&c);
            g_input_pending = 1;
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_MOUSE: {
            uint32_t view = wf_get_u32(&r);
            unsigned mt = wf_get_u8(&r);
            int x = wf_get_i32(&r), y = wf_get_i32(&r), cnt = wf_get_i32(&r), btn = wf_get_i32(&r), mod = wf_get_i32(&r);
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, "unknown view")) return 0; break; }
            if (x < 0 || y < 0 || cnt < 0 || btn < 0 || mod < 0 ||
                !wf_mouse_ok(mt, (uint64_t) x, (uint64_t) y, (uint64_t) cnt, (uint64_t) btn, (uint64_t) mod)) {
                if (!reply_err(zone, "mouse event refused")) return 0;
                break;
            }
            input_mark();
            lo_init(&c, LO_MOUSE, office, doc);
            c.view = (int) view;
            c.n[0] = (int) mt; c.n[1] = x; c.n[2] = y; c.n[3] = cnt; c.n[4] = btn; c.n[5] = mod;
            lo(&c);
            g_input_pending = 1;
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_UNO: {
            uint32_t view = wf_get_u32(&r);
            struct dsc$descriptor cmd;
            /* the service only forwards allowed commands; checked again
             * here so that no other path to this pipe can dispatch more */
            if (!wf_get_str(&r, &cmd) || !view_known(view) || !wf_uno_allowed(g_kind, &cmd)) {
                if (!reply_err(zone, "command refused")) return 0;
                break;
            }
            {
                $DESCRIPTOR_D(z);
                if ($VMS_STATUS_SUCCESS(str$concat(&z, &cmd, &dsc_nul, DSC_END))) {
                    input_mark();
                    lo_init(&c, LO_UNO, office, doc);
                    c.view = (int) view;
                    c.text = z.dsc$a_pointer;
                    lo(&c);
                    g_input_pending = 1;
                }
                str$free1_dx(&z);
            }
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_SAVE: {
            /* Saved through the UNO dispatcher, not the direct saveAs call:
             * postKeyEvent only queues a key for LibreOffice's main thread,
             * but saveAs runs at once where it is called, so a save right after
             * typing could miss the last keys (measured on 24.2: 2 of 40
             * type-then-save rounds lost them). A dispatched .uno:SaveAs is
             * queued on that main thread behind the keys (measured: a save
             * posted right after 300 queued keystrokes contained all 300).
             * .uno:SaveAs with SaveTo=true stores a copy and leaves the open
             * document bound to its original file. (.uno:SaveACopy looks
             * like the obvious command, but its slot takes no URL argument:
             * traced on 24.2, it opened the interactive "Save a Copy" dialog,
             * which LibreOfficeKit closes at once, and reported failure.)
             *
             * Queuing is not quite enough. Writer keeps typed characters in
             * its edit window's input buffer while more input is pending
             * (SwEditWin::KeyInput: delayFlush = Application::AnyInput(
             * KEYBOARD)) and a 20 ms timer flushes them later - and a queued
             * save counts as pending input. So the last character could still
             * be buffered when the save ran (about 1 in 200 worst-case rounds:
             * a save between a key's press and its release). Hence, when input
             * was posted since the last save, two steps: a first SaveAs whose
             * completion proves every earlier key has been processed, then a
             * pause with nothing queued, so the 20 ms timer flushes the buffer
             * of every view, then the real SaveAs. (Forcing the flush with an
             * extra key was tried and dropped: a queued bare Shift press made
             * no difference in the measurements, and an unbound F24 once left
             * the save hanging.)                                              */
            struct dsc$descriptor path, fmt;
            int ok = 0, why = SAVE_UNASKED, was_direct = g_save_direct;
            if (wf_get_str(&r, &path) && wf_get_str(&r, &fmt)) {
                $DESCRIPTOR_D(purl);
                $DESCRIPTOR_D(args);
                const struct dsc$descriptor *filter = wf_save_filter(&fmt);
                if (filter && file_url(&purl, &path) && save_args(&args, &purl, filter)) {
                    if (!g_save_direct && g_input_pending) {
                        /* barrier: all keys processed */
                        if (uno_save(doc, &args) == SAVE_SILENT) g_save_direct = 1;
                        else sleep_ms(SETTLE_MS);      /* nothing queued: buffers flush */
                    }
                    if (!g_save_direct) {
                        why = uno_save(doc, &args);
                        if (why == SAVE_SILENT) g_save_direct = 1;
                    }
                    /* not told whether it was saved: saved again, directly
                     * (direct_save), and from now on only so - a save the
                     * dispatcher did make is only written twice */
                    if (g_save_direct) why = direct_save(office, doc, &purl, &fmt) ? SAVE_DONE : SAVE_REFUSED;
                    ok = why == SAVE_DONE;
                    if (ok) g_input_pending = 0;
                }
                str$free1_dx(&purl);
                str$free1_dx(&args);
            }
            /* WF_SAVED: whether it was saved, if not why, and whether the
             * worker has gone over to direct saves with this one (wframe.h) */
            { buf b; buf_init(&b, zone, 16); wf_u8(&b, WF_SAVED); wf_u8(&b, (unsigned) ok);
              wf_u8(&b, (unsigned) why); wf_u8(&b, g_save_direct && !was_direct ? 1u : 0u);
              if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; } buf_free(&b); }
            break;
        }
        case WF_SYNC: {
            /* what changed, how large the document is, and - if it is no
             * longer what the caller has - the state of its view; after
             * a wait for LibreOffice to have caught up with what was
             * posted (settle). The reply is built from a consistent
             * snapshot under the lock, which also empties the list of
             * areas, and is written with the lock released: the thread
             * of LibreOffice's reports must never wait for our pipe. */
            uint32_t view = wf_get_u32(&r), wait = wf_get_u32(&r), have = wf_get_u32(&r);
            view_state *v = wf_ok(&r) && view_known(view) ? view_slot(view) : NULL;
            buf b;
            unsigned i, n;
            int whole, sheet = g_kind == WF_KIND_SHEET;
            long sw, sh;
            uint64_t sheets = 0;
            if (!v) { if (!reply_err(zone, "unknown view")) return 0; break; }
            if (wait) settle(wait > WF_SYNC_WAIT_MAX ? WF_SYNC_WAIT_MAX : wait);
            /* a workbook's sheets, as this view sees them now (wframe.h) */
            if (sheet) sheets = sheets_take(office, doc, view);
            /* A text's size is asked for, and not only taken from what
             * LibreOffice reports. On Windows a text of several pages was
             * shown as one and a half (0.30.600): LibreOffice lays the
             * pages out after the load, a few at a time, and says so to
             * the view the document was loaded with - which is told
             * nothing there (edit_cb) - before any view of an editor or a
             * reader exists. A size that changed this way is a layout
             * that changed: all of it is to be painted again, as after a
             * report that names no area. */
            if (g_kind == WF_KIND_TEXT) {
                lo_init(&c, LO_DOCSIZE, office, doc);
                if (lo(&c) && c.wide > 0 && c.high > 0) {
                    RECT_LOCK();
                    if (c.wide != g_doc_w || c.high != g_doc_h) {
                        g_doc_w = c.wide;
                        g_doc_h = c.high;
                        g_all = 1;
                    }
                    RECT_UNLOCK();
                }
            }
            buf_init(&b, zone, (size_t) MAX_RECT * 16 + (size_t) WF_SEL_MAX * 16 +
                               (size_t) WF_STATES * (WF_STATE_VALUE_MAX + 8) + WF_ADDR_MAX + WF_FX_MAX + 96 +
                               (size_t) WF_PARTS_MAX * (WF_SHEET_NAME_MAX + 5));
            RECT_LOCK();
            if (sheet && v->sheets_hash != sheets) {
                v->sheets_hash = sheets;
                v->seq++;
            }
            /* The areas: in a text all that were reported - to any view,
             * in twips that are the same for all of them. In a spreadsheet
             * the twips are each view's own (wframe.h), and only the ones
             * reported to this view are its; if there were others but none
             * of those, all of it has changed as far as this view can say.
             * The others are dropped all the same: every other page sees
             * the document's generation move and asks for all it shows
             * (app.c, edit_sync). The size: in a spreadsheet the view's
             * own, once it has been told one. */
            for (n = 0, i = 0; i < (unsigned) g_nrect; i++) n += !sheet || g_rect_who[i] == v;
            whole = g_all || (sheet && g_nrect && !n);
            sw = sheet && v->doc_w > 0 ? v->doc_w : g_doc_w;
            sh = sheet && v->doc_h > 0 ? v->doc_h : g_doc_h;
            wf_u8(&b, WF_SYNCED);
            wf_u32(&b, whole ? 1u : n);
            if (whole && sheet) {
                /* everything there can be: the page shows a sheet beyond
                 * the size LibreOffice names (editor.js) */
                wf_i32(&b, 0); wf_i32(&b, 0); wf_i32(&b, (int32_t) WF_COORD_MAX); wf_i32(&b, (int32_t) WF_COORD_MAX);
            } else if (whole) {
                wf_i32(&b, 0); wf_i32(&b, 0); wf_i32(&b, (int32_t) g_doc_w); wf_i32(&b, (int32_t) g_doc_h);
            } else {
                for (i = 0; i < (unsigned) g_nrect; i++) {
                    if (sheet && g_rect_who[i] != v) continue;
                    wf_i32(&b, g_rect[i][0]); wf_i32(&b, g_rect[i][1]);
                    wf_i32(&b, g_rect[i][2]); wf_i32(&b, g_rect[i][3]);
                }
            }
            g_all = 0; g_nrect = 0;
            wf_u32(&b, (uint32_t) sw);
            wf_u32(&b, (uint32_t) sh);
            wf_u32(&b, v->seq);
            wf_u8(&b, v->seq != have);
            if (v->seq != have) {
                wf_u8(&b, v->cur_set && !v->cur_hidden);
                wf_i32(&b, v->cur[0]); wf_i32(&b, v->cur[1]); wf_i32(&b, v->cur[2]); wf_i32(&b, v->cur[3]);
                wf_u32(&b, v->nsel);
                for (i = 0; i < v->nsel; i++) {
                    wf_i32(&b, v->sel[i][0]); wf_i32(&b, v->sel[i][1]);
                    wf_i32(&b, v->sel[i][2]); wf_i32(&b, v->sel[i][3]);
                }
                for (n = 0, i = 0; i < WF_STATES; i++) n += v->slen[i] != NO_STATE;
                wf_u32(&b, n);
                for (i = 0; i < WF_STATES; i++) {
                    struct dsc$descriptor val;
                    if (v->slen[i] == NO_STATE) continue;
                    wf_u8(&b, i);
                    dsc_view(&val, v->sval[i], v->slen[i]);
                    wf_str(&b, &val);
                }
                /* a spreadsheet's cell (wframe.h) */
                wf_u8(&b, (unsigned) sheet);
                if (sheet) {
                    struct dsc$descriptor t;
                    wf_u8(&b, v->cell_set && !v->cell_hidden);
                    wf_i32(&b, v->cell[0]); wf_i32(&b, v->cell[1]); wf_i32(&b, v->cell[2]); wf_i32(&b, v->cell[3]);
                    dsc_view(&t, v->addr, v->addr_len);
                    wf_str(&b, &t);
                    dsc_view(&t, v->fx, v->fx_len);
                    wf_str(&b, &t);
                    wf_u8(&b, (unsigned) v->fx_cut);
                    /* the sheets (g_sheets is the frame loop's: taken
                     * above, not touched by LibreOffice's reports) */
                    wf_u32(&b, g_sheets.cur >= 0 ? (uint32_t) g_sheets.cur : 0u);
                    wf_u32(&b, g_sheets.n);
                    for (i = 0; i < g_sheets.n; i++) {
                        dsc_view(&t, g_sheets.name[i], g_sheets.len[i]);
                        wf_str(&b, &t);
                        wf_u8(&b, g_sheets.hidden[i]);
                    }
                }
            }
            RECT_UNLOCK();
            if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
            buf_free(&b);
            break;
        }
        case WF_ARG: {
            /* a command with a value: font, size, colour, style. What goes
             * to LibreOffice is built by wf_arg_command from a value it has
             * checked - the page names what to set, never a command. */
            uint32_t view = wf_get_u32(&r);
            unsigned what = wf_get_u8(&r);
            unsigned had = 0, at = 0;                /* a new sheet: how many there were, after which */
            struct dsc$descriptor value;
            $DESCRIPTOR_D(cmd);
            $DESCRIPTOR_D(args);
            if (!wf_get_str(&r, &value) || !wf_ok(&r) || !view_known(view) ||
                !wf_arg_command(g_kind, what, &value, &cmd, &args)) {
                if (!reply_err(zone, "command refused")) return 0;
                break;
            }
            /* A sheet named by its place and its name (wframe.h): acted on
             * only if the sheet at that place has that name and is shown,
             * as this view sees the workbook now - and deleted only if it
             * is not the last one shown. Anything else is what another
             * editor changed meanwhile, and the request is let go: taken,
             * and nothing done, the page shows the sheets as they are with
             * its next poll. */
            if (what == WF_ARG_SHEET || what == WF_ARG_SHEET_NEW || what == WF_ARG_SHEET_DEL) {
                unsigned place = 0, shown = 0, i;
                struct dsc$descriptor name, have;
                int go;
                (void) wf_sheet_ref(&value, &place, &name);
                (void) sheets_take(office, doc, view);
                had = g_sheets.n;
                at = place;
                for (i = 0; i < g_sheets.n; i++) shown += !g_sheets.hidden[i];
                go = place < g_sheets.n && !g_sheets.hidden[place];
                if (go) {
                    dsc_view(&have, g_sheets.name[place], g_sheets.len[place]);
                    go = str$compare_eql(&have, &name) == 0;
                }
                if (go && what == WF_ARG_SHEET_DEL) go = shown > 1;
                if (!go) {
                    str$free1_dx(&cmd);
                    str$free1_dx(&args);
                    if (!reply_simple(zone, WF_ACK)) return 0;
                    break;
                }
            }
            input_mark();
            lo_init(&c, LO_UNO, office, doc);
            c.view = (int) view;
            c.text = cmd.dsc$a_pointer;
            c.more = args.dsc$a_pointer;
#ifdef WOPI_TEST_DEAF
            /* Only in the test build "as on Windows" (lokworker-deaf): the
             * first way of adding a sheet does nothing, as "+" did on the
             * first Windows server - the other two are what is tested; and
             * after a sheet named "No new sheets" none of the three does
             * anything (the log line of the service is tested) */
            if (what == WF_ARG_SHEET_NEW) {
                static const $DESCRIPTOR(k_none, "No new sheets");
                struct dsc$descriptor nm;
                unsigned pl = 0;
                (void) wf_sheet_ref(&value, &pl, &nm);
                g_test_nosheet = str$compare_eql(&nm, &k_none) == 0;
            } else
#endif
            lo(&c);
            g_input_pending = 1;
            str$free1_dx(&cmd);
            str$free1_dx(&args);
            if (what == WF_ARG_SHEET_NEW && !sheets_grew(office, doc, view, had)) {
                /* no new sheet (sheets_grew): by a name of the worker's,
                 * at the same place; then at the end */
                static const char k_ins[] = ".uno:Insert", k_add[] = ".uno:Add";
                static const char k_name[] = "{\"Name\":{\"type\":\"string\",\"value\":\"";
                static const char k_index[] = "\"},\"Index\":{\"type\":\"long\",\"value\":";
                static const char k_end_num[] = "}}", k_end_str[] = "\"}}";
                static char nm[32], json[160];
                buf b;
                int grew;
                sheet_new_name(had, nm, sizeof nm);
                buf_init(&b, zone, sizeof json);
                /* the place counts from 1 and is the one after the
                 * sheet named, as wf_arg_command makes it */
                buf_add(&b, k_name, sizeof k_name - 1);
                buf_add(&b, nm, z_len(nm));
                buf_add(&b, k_index, sizeof k_index - 1);
                (void) buf_append_u64(&b, (uint64_t) at + 2u);
                buf_add(&b, k_end_num, sizeof k_end_num);      /* with the NUL */
                if (b.failed || b.len > sizeof json) { buf_free(&b); if (!reply_err(zone, "sheet name")) return 0; break; }
                mem_move(json, b.p, b.len);
                buf_free(&b);
                lo_init(&c, LO_UNO, office, doc);
                c.view = (int) view;
                c.text = k_ins;
                c.more = json;
#ifdef WOPI_TEST_DEAF
                if (!g_test_nosheet)
#endif
                lo(&c);
                grew = sheets_grew(office, doc, view, had);
                if (!grew) {
                    buf_init(&b, zone, sizeof json);
                    buf_add(&b, k_name, sizeof k_name - 1);
                    buf_add(&b, nm, z_len(nm));
                    buf_add(&b, k_end_str, sizeof k_end_str);  /* with the NUL */
                    if (!b.failed && b.len <= sizeof json) {
                        mem_move(json, b.p, b.len);
                        lo_init(&c, LO_UNO, office, doc);
                        c.view = (int) view;
                        c.text = k_add;
                        c.more = json;
#ifdef WOPI_TEST_DEAF
                        if (!g_test_nosheet)
#endif
                        lo(&c);
                        grew = sheets_grew(office, doc, view, had);
                    }
                    buf_free(&b);
                }
                if (!grew) {
                    /* WF_ACK and a byte: 1, nothing was added (wframe.h) */
                    buf_init(&b, zone, 8);
                    wf_u8(&b, WF_ACK);
                    wf_u8(&b, 1);
                    if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
                    buf_free(&b);
                    break;
                }
            }
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_LISTS: {
            /* the names the ribbon offers: the fonts LibreOffice has (the
             * list of the self-test, here for a document that is open) and
             * the paragraph styles of this document */
            static const $DESCRIPTOR(k_fonts, ".uno:CharFontName");
            static const $DESCRIPTOR(k_styles, ".uno:StyleApply");
            $DESCRIPTOR_D(fonts);
            $DESCRIPTOR_D(styles);
            buf b;
            const char *said;
            lo_init(&c, LO_FONTLIST, office, doc);
            c.text = k_fonts.dsc$a_pointer;
            if (lo(&c)) {
                said = c.said;
                fontlist_names(said, &fonts);
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            lo_init(&c, LO_FONTLIST, office, doc);
            c.text = k_styles.dsc$a_pointer;
            if (lo(&c)) {
                said = c.said;
                style_names(said, &styles);
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            buf_init(&b, zone, (size_t) fonts.dsc$w_length + styles.dsc$w_length + 16);
            wf_u8(&b, WF_NAMES);
            wf_str(&b, &fonts);
            wf_str(&b, &styles);
            str$free1_dx(&fonts);
            str$free1_dx(&styles);
            if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
            buf_free(&b);
            break;
        }
        case WF_PAGES: {
            /* where the pages of a text are (wframe.h, WF_PAGERECTS), for
             * the reading view's "Page 2 of 7": LibreOffice's string is
             * read twice - the count comes first in the frame */
            const char *said = NULL;
            size_t n = 0, at;
            uint32_t rect[4], pages = 0, i;
            int sent;
            buf b;
            lo_init(&c, LO_PAGES, office, doc);
            if (lo(&c)) {
                said = c.said;
                n = z_len(said);
            }
            at = 0;
            while (pages < WF_PAGES_MAX && wf_page_next(said, n, &at, rect)) pages++;
            buf_init(&b, zone, 16u + (size_t) pages * 16u);
            wf_u8(&b, WF_PAGERECTS);
            wf_u32(&b, pages);
            at = 0;
            for (i = 0; i < pages && wf_page_next(said, n, &at, rect); i++) {
                wf_u32(&b, rect[0]);
                wf_u32(&b, rect[1]);
                wf_u32(&b, rect[2]);
                wf_u32(&b, rect[3]);
            }
            if (said) {
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            /* the second reading finds what the first found - the string
             * is the same; a frame with fewer rectangles than it says
             * would be one the service refuses, and is not sent */
            if (i != pages || b.failed) {
                buf_free(&b);
                if (!reply_err(zone, "pages")) return 0;
                break;
            }
            sent = frame_write(&b);
            buf_free(&b);
            if (!sent) return 0;
            break;
        }
        case WF_SEL: {
            /* the selected text, for the browser's clipboard: plain text,
             * the first WF_TEXT_MAX bytes of it */
            uint32_t view = wf_get_u32(&r);
            const char *said = NULL;
            size_t n = 0;
            int sent;
            buf b;
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, "unknown view")) return 0; break; }
            lo_init(&c, LO_SELTEXT, office, doc);
            c.view = (int) view;
            if (lo(&c)) {
                said = c.said;
                n = z_len(said);
            }
            if (n > WF_TEXT_MAX) {
                /* not in the middle of a character */
                n = WF_TEXT_MAX;
                while (n && ((unsigned char) said[n] & 0xC0) == 0x80) n--;
            }
            buf_init(&b, zone, n + 16);
            wf_u8(&b, WF_TEXT);
            wf_u32(&b, (uint32_t) n);
            if (n) wf_bytes(&b, said, n);
            if (said) {
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            sent = !b.failed && frame_write(&b);
            buf_free(&b);
            if (!sent) return 0;
            break;
        }
        case WF_PASTE: {
            /* text from the browser's clipboard into the document, as
             * plain text and in one piece - LibreOffice does with it what
             * it does with text pasted "unformatted". Into the cells of a
             * spreadsheet, text of more than one cell goes as an HTML
             * table of the worker's making (wframe.h, wf_paste_table) -
             * not while a cell is being edited: then it is text in that
             * cell, line breaks and all. */
            static const $DESCRIPTOR(k_html, "text/html");
            uint32_t view = wf_get_u32(&r);
            struct dsc$descriptor text;
            view_state *v;
            int table = 0;
            buf html;
            if (!wf_get_str(&r, &text) || !wf_ok(&r) || !view_known(view) || !wf_paste_ok(&text)) {
                if (!reply_err(zone, "paste refused")) return 0;
                break;
            }
            if (g_kind == WF_KIND_SHEET && wf_paste_is_table(&text) && (v = view_slot(view)) != NULL) {
                RECT_LOCK();
                table = v->cell_set && !v->cell_hidden;
                RECT_UNLOCK();
            }
            buf_init(&html, zone, 0);
            if (table && !wf_paste_table(&html, &text)) {
                buf_free(&html);
                if (!reply_err(zone, "paste memory")) return 0;
                break;
            }
            input_mark();
            lo_init(&c, LO_PASTE, office, doc);
            c.view = (int) view;
            c.text = table ? (const char *) html.p : text.dsc$a_pointer;
            c.n[0] = table ? (int) html.len : (int) text.dsc$w_length;
            c.more = table ? k_html.dsc$a_pointer : NULL;
            lo(&c);
            g_input_pending = 1;
            buf_free(&html);
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_CLIENT: {
            /* a spreadsheet's zoom and area as its page shows them, and
             * the headers of that area (wframe.h). The values were checked
             * by the service and are checked again here, as those of a
             * tile are. */
            static const $DESCRIPTOR(k_cmd, ".uno:ViewRowColumnHeaders?x=");
            static const $DESCRIPTOR(k_y, "&y=");
            static const $DESCRIPTOR(k_w, "&width=");
            static const $DESCRIPTOR(k_h, "&height=");
            static const char k_rows[] = "\"rows\"", k_cols[] = "\"columns\"";
            uint32_t view = wf_get_u32(&r), tpx = wf_get_u32(&r), ttw = wf_get_u32(&r);
            int x = wf_get_i32(&r), y = wf_get_i32(&r), w = wf_get_i32(&r), h = wf_get_i32(&r);
            view_state *v = wf_ok(&r) && view_known(view) ? view_slot(view) : NULL;
            $DESCRIPTOR_D(cmd);
            buf b;
            const char *said;
            size_t n;
            int ok;
            uint64_t hx, hy, hw, hh;
            if (!v || g_kind != WF_KIND_SHEET || x < 0 || y < 0 || w < 0 || h < 0 ||
                !wf_client_ok(tpx, ttw, (uint64_t) x, (uint64_t) y, (uint64_t) w, (uint64_t) h)) {
                if (!reply_err(zone, "client refused")) return 0;
                break;
            }
            /* The headers of the area and of half a window more on every
             * side: what a page scrolls into next has its headers before
             * the answer for it has come. The area is in the document's
             * twips - LibreOffice takes it so at every zoom, and answers
             * with some columns and rows to spare (24.2). */
            hx = (uint64_t) x > (uint64_t) w / 2 ? (uint64_t) x - (uint64_t) w / 2 : 0;
            hy = (uint64_t) y > (uint64_t) h / 2 ? (uint64_t) y - (uint64_t) h / 2 : 0;
            hw = 2 * (uint64_t) w;
            hh = 2 * (uint64_t) h;
            if (hx + hw > WF_COORD_MAX) hw = WF_COORD_MAX - hx;
            if (hy + hh > WF_COORD_MAX) hh = WF_COORD_MAX - hy;
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(&cmd, &k_cmd)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&cmd, hx)) ||
                !$VMS_STATUS_SUCCESS(str$append(&cmd, &k_y)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&cmd, hy)) ||
                !$VMS_STATUS_SUCCESS(str$append(&cmd, &k_w)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&cmd, hw)) ||
                !$VMS_STATUS_SUCCESS(str$append(&cmd, &k_h)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(&cmd, hh)) ||
                !$VMS_STATUS_SUCCESS(str$append(&cmd, &dsc_nul))) {
                str$free1_dx(&cmd);
                if (!reply_err(zone, "client memory")) return 0;
                break;
            }
            lo_init(&c, LO_CLIENT, office, doc);
            c.view = (int) view;
            if (v->zoom_px != tpx || v->zoom_tw != ttw) { c.n[0] = (int) tpx; c.n[1] = (int) ttw; }
            c.n[2] = x; c.n[3] = y; c.n[4] = w; c.n[5] = h;
            c.text = cmd.dsc$a_pointer;
            ok = lo(&c);
            str$free1_dx(&cmd);
            v->zoom_px = tpx;
            v->zoom_tw = ttw;
            said = ok ? c.said : NULL;
            n = said ? z_len(said) : 0;
            buf_init(&b, zone, 0);
            wf_u8(&b, WF_HEADERS);
            ok = said && header_list(&b, said, n, k_cols) && header_list(&b, said, n, k_rows);
            if (said) {
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            if (!ok) {
                buf_free(&b);
                if (!reply_err(zone, "no headers")) return 0;
                break;
            }
            ok = !b.failed && frame_write(&b);
            buf_free(&b);
            if (!ok) return 0;
            break;
        }
        case WF_QUIT:
            return 0;
        default:
            if (!reply_err(zone, "unknown frame")) return 0;
            break;
        }
    }
}

/* edit mode: lokworker <lodir> <profile> edit <input> - load the document
 * and serve the edit loop. The input is given as a fourth path so the same
 * fetched job file the viewer uses is edited. */
static int run_edit(const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                    const struct dsc$descriptor *in)
{
    static const $DESCRIPTOR(k_hook, "libreofficekit_hook_2");
    static const $DESCRIPTOR(k_batch, "Batch=true");
    static const $DESCRIPTOR(k_zone, "EDIT");
    $DESCRIPTOR_D(prof_url);
    $DESCRIPTOR_D(in_url);
    $DESCRIPTOR_D(zdir);
    $DESCRIPTOR_D(zprof);
    $DESCRIPTOR_D(zin);
    void *lib;
    lok_hook2 hook;
    lok_office *office;
    lok_doc *doc;
    lo_call c;
    unsigned int zone = 0;
    if (!file_url(&prof_url, profile) || !file_url(&in_url, in)) return WX_ARGS;
    if (!with_nul(&zdir, lodir) || !with_nul(&zprof, &prof_url) || !with_nul(&zin, &in_url)) return WX_ARGS;
    if (!$VMS_STATUS_SUCCESS(lib$create_vm_zone(&zone, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                &k_zone, NULL, NULL)))
        return WX_INIT;
    step(&s_lib, &s_lib_done, 1);
    lib = load_lo(lodir);
    if (!lib) { diag_load(&d_load); return WX_LOAD_LO; }
    hook = (lok_hook2) sym(lib, &k_hook);
    if (!hook) { diag(&d_hook, NULL); return WX_NO_HOOK; }
    step(&s_start, &s_start_done, 1);
    fonts_take(profile);
    office = hook(zdir.dsc$a_pointer, zprof.dsc$a_pointer);
    if (!office) { diag(&d_init, NULL); return WX_INIT; }
    loop_attach();
    if (!LOK_HAS(office, lok_office_class, documentLoadWithOptions)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    step(&s_doc, &s_doc_done, 1);
    lo_init(&c, LO_LOAD, office, NULL);
    c.text = zin.dsc$a_pointer;
    c.more = k_batch.dsc$a_pointer;
    if (!lo(&c)) { diag_lo(office, &d_doc); return WX_LOAD_DOC; }
    doc = c.doc;
    /* getView is the last member of the document class the edit loop calls
     * (lok_abi.h lists them in order): a LibreOffice that has it has all
     * the others */
    if (!LOK_HAS(doc, lok_doc_class, getView)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    step(&s_edit, &s_edit_done, 0);
    edit_loop(office, doc, zone);
    return WX_OK;
}

#ifdef _WIN32
/* ======================================================================== */
/* what a step that does not end is doing (Windows)
 *
 * The first spreadsheet opened on a Windows server ran into the time limit,
 * and so did every one after it, while text documents converted. The log
 * had "timed out" and nothing else; whether LibreOffice waited for a
 * printer, for a dialog nobody could see, or for itself was guesswork, and
 * the first two guesses were wrong. A process that hangs cannot be asked -
 * but it can be looked at while it hangs, and the one that can look
 * without any risk to the service is the worker itself.
 *
 * So a second thread watches the steps. When one has lasted WATCH_FIRST_MS
 * (and once more after WATCH_SECOND_MS), it writes into the worker's file
 *
 *   - where the worker's own thread is: its return addresses, innermost
 *     first, each as module!function+offset where the function has a name
 *     that can be read from the module, and as module+address where it
 *     has none;
 *   - the same for the thread that runs LibreOffice's main loop - where
 *     LibreOffice does its own work, and where the worker has its calls
 *     made (lo(), above);
 *   - where the other threads are, as the modules they pass through;
 *   - which windows the process has. A hidden worker shows none; a
 *     dialog that waits for an answer on a desktop nobody sees is the
 *     classic way for a program to hang in a service, and its title and
 *     text say what it wanted. Windows that have a title and are not
 *     shown are listed too: what LibreOffice was about to show.
 *
 * It did what it was written for the first time it ran: the two stacks it
 * wrote on the first server are quoted at "where the calls into
 * LibreOffice are made", and are the reason for what stands there. (They
 * also ended an earlier remedy, which had this thread wake LibreOffice's
 * main loop ten times a second - for a cause that was guessed, and of
 * which the stacks showed nothing.)
 *
 * The service appends the file to its "timed out" line (worker_says in
 * app.c). It reads text there, cut and cleaned, from a process it does
 * not trust - which is the reason the looking is done here and not from
 * outside: the service would have to walk through the memory of a process
 * that a document may have taken over, with code that was never written
 * for hostile input (dbghelp, psapi). Here the worst a wrong pointer does
 * is to end this worker.
 *
 * What the thread may call. Threads are looked at one at a time,
 * suspended for the look. A suspended thread may hold any lock: the
 * heap's, the loader's. Between SuspendThread and ResumeThread nothing is
 * called that could need one - only the kernel (GetThreadContext), the
 * unwinder with its own tables, and memory reads; the addresses go into
 * arrays on the stack. Names are looked up and text is built (STR$, which
 * allocates) when the thread runs again. The names come from the modules'
 * export tables as they are mapped, and which module an address is in
 * from the memory manager - not from the loader: a hang inside the
 * loader is one of the things this is for. Memory of other modules is
 * read with ReadProcessMemory on the own process, which fails where a
 * plain read would fault (a module unloaded meanwhile). The window part
 * needs user32, which the worker does not import - LibreOffice has loaded
 * it by then; finding it asks the loader, so the stacks are written to
 * the file first.
 *
 * It can go wrong in one way that matters: the unwinder's table lock is
 * taken exclusively while a module is added or removed, and a thread
 * suspended in those few instructions would block the walk, and with it
 * the worker. That is why nothing is looked at before a step has lasted
 * long enough to be in doubt anyway: a worker that hangs then is ended by
 * the service as before.
 *
 * x64 only: the walk is the one of that architecture, and the programs
 * are built for no other.                                                  */
#if defined(_M_X64) || defined(__x86_64__)
/* The first look comes early enough to be in the file when a try of the
 * self-test is ended (APP_SELFTEST_TRY_S, 60 s, of which LibreOffice's
 * start takes its share before the step in question begins), and late
 * enough that a step which is merely slow has finished. */
#define WATCH_FIRST_MS   30000u     /* into a step: the first look          */
#define WATCH_SECOND_MS  90000u     /* the second: has anything moved?      */
#define WATCH_THREADS    48u        /* other threads looked at              */
#define WATCH_FRAMES     32u        /* return addresses taken per thread    */
#define WATCH_NAMED      22u        /* of them, shown with names            */
#define WATCH_MODULES    8u         /* beyond those: modules shown          */
#define WATCH_KINDS      5u         /* different stacks of other threads    */
#define WATCH_WINDOWS    10u        /* windows listed                       */
#define WATCH_TEXT_MAX   160        /* of a window's text, UTF-16 units     */

static HANDLE g_main_thread;        /* the worker's own thread              */
static DWORD g_main_tid;
static DWORD64 g_exe_base;          /* this program: it exports no name     */
static struct dsc$descriptor g_w_user32;    /* L"user32.dll"                */
static struct dsc$descriptor g_watch_first; /* the two stacks of the first look */

/* n bytes of this process's memory, without a fault where there is none */
static int peek(DWORD64 at, void *to, size_t n)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID) (uintptr_t) at, to, n, &got) && got == n;
}

/* one place of a stack: where the thread goes on, and where the function
 * that holds that place begins according to the unwind data (0: the
 * unwinder knows no function there) */
typedef struct watch_pc {
    DWORD64 pc, begin;
} watch_pc;

/* is the address in a mapped program file (and not in memory that was
 * allocated and filled at run time)? Asks the kernel, takes no lock. */
static int in_image(DWORD64 at)
{
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery((LPCVOID) (uintptr_t) at, &mbi, sizeof mbi) == sizeof mbi && mbi.Type == MEM_IMAGE;
}

/*
 * The return addresses of a thread, innermost first: at most max of them,
 * the number is returned. See above for what may be called in here.
 *
 * The walk follows the unwind data and nothing else. A function without
 * unwind data is a leaf by the rules of the platform: it has not moved
 * the stack pointer, and its return address is on top of the stack. That
 * is taken at its word in one place only - the innermost frame, inside a
 * program file: a thread that waits is in one of the system call stubs of
 * ntdll or win32u, which are such functions. Code without unwind data
 * anywhere else - further out, or generated at run time (LibreOffice's
 * UNO bridge makes such code) - keeps no rules that could be followed,
 * and a guess would walk on through whatever the stack holds: the walk
 * ends there, and the text shows "?" for the place.
 *
 * Two more precautions, because the unwinder reads the stack at the
 * places the registers point to, and a register that holds nonsense is a
 * fault in this thread - the end of a worker that might have finished its
 * conversion. A caller's frame lies above its callee's: a stack pointer
 * that does not move up, or is not aligned, ends the walk before the next
 * step is taken from it. And the walk runs under an exception handler
 * that does nothing but end it: the thread is resumed, and what was found
 * up to there is kept. (The system finds the handler through the unwind
 * data, as the walk finds its frames, and allocates nothing for it. What
 * can fault in here is called, not inlined: the handlers clang makes
 * cover calls.)
 */
static unsigned stack_of(HANDLE th, watch_pc *at, unsigned max)
{
    CONTEXT ctx;
    unsigned n = 0;
    if (SuspendThread(th) == (DWORD) -1) return 0;
    __try {
        mem_fill(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(th, &ctx)) {
            while (n < max && ctx.Rip) {
                DWORD64 base = 0, sp = ctx.Rsp;
                RUNTIME_FUNCTION head;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
                at[n].pc = ctx.Rip;
                at[n].begin = fn && peek((DWORD64) (uintptr_t) fn, &head, sizeof head) ? base + head.BeginAddress : 0;
                n++;
                if (fn) {
                    PVOID handler_data = NULL;
                    DWORD64 frame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler_data, &frame, NULL);
                } else {
                    DWORD64 ret = 0;
                    if (n != 1 || !in_image(ctx.Rip) || !peek(ctx.Rsp, &ret, sizeof ret)) break;
                    ctx.Rip = ret;
                    ctx.Rsp += sizeof ret;
                }
                if (ctx.Rsp <= sp || (ctx.Rsp & 7)) break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* nothing to do: n counts what was written before the fault */
    }
    ResumeThread(th);
    return n;
}

#include "pe_names.h"

/* The module an address lies in (base 0: none). Asked of the memory
 * manager - an address inside a mapped image belongs to the allocation
 * that begins at the image's base - and not of the loader, whose list of
 * modules is behind a lock that the thread being looked at may hold. */
static void mod_of(pe_mod *m, DWORD64 pc)
{
    MEMORY_BASIC_INFORMATION mbi;
    DWORD64 base = 0;
    if (VirtualQuery((LPCVOID) (uintptr_t) pc, &mbi, sizeof mbi) == sizeof mbi && mbi.Type == MEM_IMAGE)
        base = (DWORD64) (uintptr_t) mbi.AllocationBase;
    pe_open(m, base);
}

/* a stack as text, innermost place first.
 *
 * With names: "module!function+0x12 < module+0x3456 < ..." for the first
 * WATCH_NAMED places - a function's name where the address is known to be
 * in that function (pe_nearest), otherwise the address within the module,
 * which can be looked up in the symbol files of that LibreOffice or
 * Windows - and for the places further out the modules the stack passes
 * through, each run of addresses in one module named once: who called,
 * down to this program.
 *
 * Without names: the modules only, from the first place on. */
static void stack_text(struct dsc$descriptor *out, const watch_pc *at, unsigned n, int named)
{
    static const $DESCRIPTOR(k_from, " < ");
    static const $DESCRIPTOR(k_bang, "!");
    static const $DESCRIPTOR(k_plus, "+0x");
    static const $DESCRIPTOR(k_more, " < ...");
    static const $DESCRIPTOR(k_nothing, "(not readable)");
    DWORD64 last = ~(DWORD64) 0;
    unsigned i, modules = 0;
    if (!n) {
        str$append(out, &k_nothing);
        return;
    }
    for (i = 0; i < n; i++) {
        pe_mod m;
        mod_of(&m, at[i].pc);
        if (named && i == WATCH_NAMED) named = 0;
        if (!named) {
            if (m.base == last) continue;
            if (modules++ == WATCH_MODULES) {
                str$append(out, &k_more);
                break;
            }
        }
        if (i) str$append(out, &k_from);
        pe_modname(out, &m, g_exe_base);
        if (named && m.base) {
            $DESCRIPTOR_D(fn);
            /* a begin outside this module is no begin (it cannot be: the
             * unwind data that names it is the module's own) */
            DWORD64 begin = at[i].begin > m.base && at[i].begin <= at[i].pc ? at[i].begin - m.base : 0;
            if (pe_nearest(&fn, &m, (DWORD) (at[i].pc - m.base), (DWORD) begin)) {
                str$concat(out, out, &k_bang, &fn, DSC_END);
            } else {
                str$append(out, &k_plus);
                add_hex(out, at[i].pc - m.base);
            }
            str$free1_dx(&fn);
        }
        last = m.base;
    }
}

/* the threads of this process other than the main thread and the caller:
 * their ids, at most max; the number found. *listed: 0 if the system did
 * not give the list. Taken before any thread is suspended - the snapshot
 * allocates. */
static unsigned other_threads(DWORD *tid, unsigned max, int *listed)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    unsigned n = 0;
    *listed = snap != INVALID_HANDLE_VALUE;
    if (!*listed) return 0;
    mem_fill(&te, 0, sizeof te);
    te.dwSize = sizeof te;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && te.th32ThreadID != g_main_tid &&
                n < max)
                tid[n++] = te.th32ThreadID;
            te.dwSize = sizeof te;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}

/* Where the threads are, in two pieces.
 *
 * named: "worker's thread in <stack>; LibreOffice's main loop in <stack>"
 * - the two that matter when a call into LibreOffice does not return: the
 * thread that asked for it and waits, and the thread that makes it. The
 * second is known by the window loop_attach() found. If the calls could
 * not be handed over, the first thread makes them, and the text says so
 * and why.
 *
 * others: "9 other threads in <modules>; 2 in <modules>; ...", empty if
 * there are none. */
static void watch_threads(struct dsc$descriptor *named, struct dsc$descriptor *others)
{
    static const $DESCRIPTOR(k_main, "worker's thread in ");
    static const $DESCRIPTOR(k_loop, "; LibreOffice's main loop in ");
    static const $DESCRIPTOR(k_noloop, "; LibreOffice's main loop: thread not found");
    static const $DESCRIPTOR(k_direct, "; the calls are made by the worker's thread, because ");
    static const $DESCRIPTOR(k_others, " other threads in ");
    static const $DESCRIPTOR(k_other, " other thread in ");
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_next, "; ");
    static const $DESCRIPTOR(k_rest, " more in other places");
    static const $DESCRIPTOR(k_closed, " other threads could not be opened");
    static const $DESCRIPTOR(k_unlisted, "the other threads could not be listed");
    watch_pc pcs[WATCH_THREADS][WATCH_FRAMES], mainpc[WATCH_FRAMES];
    DWORD tid[WATCH_THREADS];
    unsigned npc[WATCH_THREADS], count[WATCH_KINDS];
    struct dsc$descriptor kind[WATCH_KINDS];
    DWORD pid = GetCurrentProcessId(), loop = 0;
    const struct dsc$descriptor *direct = loop_seen(&loop);
    unsigned nmain = 0, nt, i, k, nkinds = 0, rest = 0, closed = 0;
    int listed = 0;

    /* 1. the addresses: no text, no allocation while a thread is held */
    nt = other_threads(tid, WATCH_THREADS, &listed);
    if (g_main_thread) nmain = stack_of(g_main_thread, mainpc, WATCH_FRAMES);
    for (i = 0; i < nt; i++) {
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid[i]);
        npc[i] = 0;
        if (!th) {
            closed++;
            continue;
        }
        /* The list is a moment old. A thread of it may have ended since,
         * and its number may belong to a thread of another process now:
         * that one is not looked at. */
        if (GetProcessIdOfThread(th) == pid) npc[i] = stack_of(th, pcs[i], WATCH_FRAMES);
        CloseHandle(th);
    }

    /* 2. the text */
    str$append(named, &k_main);
    stack_text(named, mainpc, nmain, 1);
    for (i = 0; i < nt && !(loop && tid[i] == loop); i++) {}
    if (i < nt) {
        str$append(named, &k_loop);
        stack_text(named, pcs[i], npc[i], 1);
        npc[i] = 0;                               /* not one of the others */
    } else {
        str$append(named, &k_noloop);
    }
    if (direct) str$concat(named, named, &k_direct, direct, DSC_END);
    for (k = 0; k < WATCH_KINDS; k++) {
        dsc_init(&kind[k]);
        count[k] = 0;
    }
    for (i = 0; i < nt; i++) {
        $DESCRIPTOR_D(seq);
        if (!npc[i]) continue;                    /* ended meanwhile, closed, or shown above */
        stack_text(&seq, pcs[i], npc[i], 0);
        for (k = 0; k < nkinds; k++)
            if (str$compare_eql(&seq, &kind[k]) == 0) break;
        if (k < nkinds) {
            count[k]++;
        } else if (nkinds < WATCH_KINDS && $VMS_STATUS_SUCCESS(str$copy_dx(&kind[nkinds], &seq))) {
            count[nkinds++] = 1;
        } else {
            rest++;
        }
        str$free1_dx(&seq);
    }
    for (k = 0; k < nkinds; k++) {
        if (others->dsc$w_length) str$append(others, &k_next);
        dsc_append_u64(others, count[k]);
        str$append(others, k ? &k_in : count[k] == 1 ? &k_other : &k_others);
        str$append(others, &kind[k]);
        str$free1_dx(&kind[k]);
    }
    if (rest) {
        if (others->dsc$w_length) str$append(others, &k_next);
        dsc_append_u64(others, rest);
        str$append(others, &k_rest);
    }
    if (closed) {
        if (others->dsc$w_length) str$append(others, &k_next);
        dsc_append_u64(others, closed);
        str$append(others, &k_closed);
    }
    if (!listed) {
        if (others->dsc$w_length) str$append(others, &k_next);
        str$append(others, &k_unlisted);
    }
}

/* ---- the windows --------------------------------------------------------- */
typedef BOOL (WINAPI *u_enum_fn)(WNDENUMPROC, LPARAM);
typedef BOOL (WINAPI *u_enum_child_fn)(HWND, WNDENUMPROC, LPARAM);
typedef BOOL (WINAPI *u_visible_fn)(HWND);
typedef int (WINAPI *u_text_fn)(HWND, LPWSTR, int);

typedef struct win_list {
    u_owner_fn owner;
    u_visible_fn visible;
    u_text_fn text;
    DWORD pid;
    HWND h[WATCH_WINDOWS];
    unsigned n, more;
} win_list;

/* A top-level window: kept if it is this process's, and is shown or has a
 * title. That leaves out the windows nobody ever sees and that say
 * nothing - every thread that uses windows has a few of the system's,
 * and LibreOffice has helpers of its own. */
static BOOL CALLBACK win_top(HWND h, LPARAM p)
{
    win_list *l = (win_list *) p;
    wchar_t t[2];
    DWORD pid = 0;
    l->owner(h, &pid);
    if (pid != l->pid) return TRUE;
    if (!l->visible(h) && l->text(h, t, 2) <= 0) return TRUE;
    if (l->n < WATCH_WINDOWS) l->h[l->n++] = h;
    else l->more++;
    return TRUE;
}

/* a window inside a dialog: all of them, the text decides later */
static BOOL CALLBACK win_child(HWND h, LPARAM p)
{
    win_list *l = (win_list *) p;
    if (l->n < WATCH_WINDOWS) l->h[l->n++] = h;
    return l->n < WATCH_WINDOWS;
}

/* appends UTF-16 text as UTF-8 (what cannot be converted is left out) */
static void add_w(struct dsc$descriptor *out, const wchar_t *w, int n)
{
    char t[WATCH_TEXT_MAX * 3];
    struct dsc$descriptor v;
    int k;
    if (n <= 0) return;
    k = WideCharToMultiByte(CP_UTF8, 0, w, n, t, (int) sizeof t, NULL, NULL);
    if (k > 0 && $VMS_STATUS_SUCCESS(dsc_view(&v, t, (size_t) k))) str$append(out, &v);
}

/*
 * Which windows the process has. The ones that are shown: for each its
 * class, its title, and for a dialog the texts inside it - "#32770
 * "Error" ("The file ..." / "OK")". Then the ones that are not shown but
 * have a title, class and title only: the frame of the document, and
 * whatever LibreOffice has built and not yet shown - on the first server
 * a step hung while a window was on its way to the screen, and which one
 * it was could not be told.
 *
 * A window's text is taken with InternalGetWindowText, which reads what
 * the system holds for the window and asks nobody: GetWindowText would
 * send a message to the thread that owns the window, and that thread is
 * the one that hangs.
 */
static void watch_windows(struct dsc$descriptor *out)
{
    static const $DESCRIPTOR(k_enum, "EnumWindows");
    static const $DESCRIPTOR(k_enum_child, "EnumChildWindows");
    static const $DESCRIPTOR(k_owner, "GetWindowThreadProcessId");
    static const $DESCRIPTOR(k_visible, "IsWindowVisible");
    static const $DESCRIPTOR(k_class, "GetClassNameW");
    static const $DESCRIPTOR(k_text, "InternalGetWindowText");
    static const $DESCRIPTOR(m_unseen, "windows: not looked at (user32 is not loaded)");
    static const $DESCRIPTOR(m_none, "no window is shown");
    static const $DESCRIPTOR(m_shown, "windows shown: ");
    static const $DESCRIPTOR(m_hidden, "; not shown: ");
    static const $DESCRIPTOR(k_next, ", ");
    static const $DESCRIPTOR(k_quote, " \"");
    static const $DESCRIPTOR(k_unquote, "\"");
    static const $DESCRIPTOR(k_open, " (\"");
    static const $DESCRIPTOR(k_mid, "\" / \"");
    static const $DESCRIPTOR(k_close, "\")");
    static const $DESCRIPTOR(k_more, " and others");
    HMODULE u = g_w_user32.dsc$w_length ? GetModuleHandleW((const wchar_t *) g_w_user32.dsc$a_pointer) : NULL;
    u_enum_fn enum_top = u ? (u_enum_fn) sym((void *) u, &k_enum) : NULL;
    u_enum_child_fn enum_child = u ? (u_enum_child_fn) sym((void *) u, &k_enum_child) : NULL;
    u_text_fn class_of = u ? (u_text_fn) sym((void *) u, &k_class) : NULL;
    win_list top, in;
    wchar_t w[WATCH_TEXT_MAX];
    unsigned i, k, pass, listed;
    int n;
    top.owner = u ? (u_owner_fn) sym((void *) u, &k_owner) : NULL;
    top.visible = u ? (u_visible_fn) sym((void *) u, &k_visible) : NULL;
    top.text = u ? (u_text_fn) sym((void *) u, &k_text) : NULL;
    top.pid = GetCurrentProcessId();
    top.n = top.more = 0;
    if (!enum_top || !enum_child || !class_of || !top.text || !top.owner || !top.visible) {
        str$append(out, &m_unseen);
        return;
    }
    enum_top(win_top, (LPARAM) &top);
    /* first the windows that are shown, then the ones that are not */
    for (pass = 0; pass < 2; pass++) {
        for (i = 0, listed = 0; i < top.n; i++) {
            unsigned texts = 0;
            if ((top.visible(top.h[i]) != 0) != (pass == 0)) continue;
            str$append(out, listed++ ? &k_next : pass ? &m_hidden : &m_shown);
            n = class_of(top.h[i], w, WATCH_TEXT_MAX);
            add_w(out, w, n);
            n = top.text(top.h[i], w, WATCH_TEXT_MAX);
            if (n > 0) {
                str$append(out, &k_quote);
                add_w(out, w, n);
                str$append(out, &k_unquote);
            }
            if (pass) continue;
            /* what stands in it: of a message box, the message and its buttons */
            in.owner = NULL;
            in.visible = NULL;
            in.text = NULL;
            in.pid = 0;
            in.n = in.more = 0;
            enum_child(top.h[i], win_child, (LPARAM) &in);
            for (k = 0; k < in.n; k++) {
                n = top.text(in.h[k], w, WATCH_TEXT_MAX);
                if (n <= 0) continue;
                str$append(out, texts++ ? &k_mid : &k_open);
                add_w(out, w, n);
            }
            if (texts) str$append(out, &k_close);
        }
        if (!pass && !listed) str$append(out, &m_none);
    }
    if (top.more) str$append(out, &k_more);
}

/* One look: the threads, written to the file at once, then the windows.
 * A second look at a step that finds the two named threads where the
 * first look found them says so in a few words: nothing has moved. */
static void watch_look(unsigned step_no, uint64_t secs)
{
    static const $DESCRIPTOR(k_after, "after ");
    static const $DESCRIPTOR(k_secs, " s in this step: ");
    static const $DESCRIPTOR(k_same, "both threads where they were");
    static const $DESCRIPTOR(k_next, "; ");
    $DESCRIPTOR_D(named);
    $DESCRIPTOR_D(others);
    $DESCRIPTOR_D(text);
    int part;
    for (part = 0; part < 2; part++) {
        str$free1_dx(&text);
        if (part == 0) {
            int same;
            watch_threads(&named, &others);
            same = g_watch_first.dsc$w_length && str$compare_eql(&named, &g_watch_first) == 0;
            str$copy_dx(&text, &k_after);
            dsc_append_u64(&text, secs);
            str$append(&text, &k_secs);
            str$append(&text, same ? &k_same : &named);
            if (others.dsc$w_length) str$concat(&text, &text, &k_next, &others, DSC_END);
            if (!g_watch_first.dsc$w_length) str$copy_dx(&g_watch_first, &named);
        } else {
            watch_windows(&text);
        }
        prog_lock();
        if (g_step_no == step_no) {               /* still the step that was looked at */
            if (g_seen.dsc$w_length) str$append(&g_seen, &k_next);
            str$append(&g_seen, &text);
            prog_write();
        }
        prog_unlock();
    }
    str$free1_dx(&named);
    str$free1_dx(&others);
    str$free1_dx(&text);
}

static DWORD WINAPI watch_main(LPVOID arg)
{
    unsigned seen = 0, looks = 0;
    (void) arg;
    for (;;) {
        unsigned no;
        uint64_t at, now;
        int watched;
        Sleep(1000);
        prog_lock();
        no = g_step_no;
        at = g_step_at;
        watched = g_step_watched;
        prog_unlock();
        if (no != seen) {
            seen = no;
            looks = 0;
            str$free1_dx(&g_watch_first);
        }
        now = mono_ms() - g_t0;
        if (!no || !watched || looks >= 2 || now - at < (looks ? WATCH_SECOND_MS : WATCH_FIRST_MS)) continue;
        watch_look(no, (now - at) / 1000u);
        looks++;
    }
}

/* called once, by the worker's thread before it does anything else.
 * Whatever fails here leaves a worker that converts as before and says
 * less. */
static void watch_start(void)
{
    static const $DESCRIPTOR(k_user32, "user32.dll");
    HANDLE me = GetCurrentProcess(), th;
    dsc_init(&g_w_user32);
    dsc_init(&g_watch_first);
    to_utf16(&g_w_user32, &k_user32);
    g_main_tid = GetCurrentThreadId();
    g_exe_base = (DWORD64) (uintptr_t) GetModuleHandleW(NULL);
    if (!DuplicateHandle(me, GetCurrentThread(), me, &g_main_thread,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        g_main_thread = NULL;
    th = CreateThread(NULL, 0, watch_main, NULL, 0, NULL);
    if (th) CloseHandle(th);
}
#else
static void watch_start(void) {}
#endif
#endif

static int main_utf8(int argc, struct dsc$descriptor *argv)
{
    static const $DESCRIPTOR(k_edit, "edit");
    static const $DESCRIPTOR(k_err, ".err");
    static const $DESCRIPTOR(k_fonts, ".fonts");
    static const $DESCRIPTOR(k_want, ".want");
    static const $DESCRIPTOR(k_list, ".fontlist");
    static const $DESCRIPTOR(k_alias, ".alias");
    if (argc != 5) return WX_ARGS;
    /* diagnostics go beside the profile directory (argv[2]), which is in
     * the job directory - the one place the worker may write to */
    dsc_init(&g_diag);
    dsc_init(&g_diag_path);
    dsc_init(&g_fonts_path);
    dsc_init(&g_want_path);
    dsc_init(&g_list_path);
    dsc_init(&g_alias_path);
    dsc_init(&g_before);
    dsc_init(&g_seen);
    g_t0 = mono_ms();
    str$concat(&g_diag_path, &argv[2], &k_err, DSC_END);
    str$concat(&g_fonts_path, &argv[2], &k_fonts, DSC_END);
    str$concat(&g_want_path, &argv[2], &k_want, DSC_END);
    str$concat(&g_list_path, &argv[2], &k_list, DSC_END);
    str$concat(&g_alias_path, &argv[2], &k_alias, DSC_END);
#ifdef _WIN32
    watch_start();
#endif
    if (str$compare_eql(&argv[3], &k_edit) == 0)
        return run_edit(&argv[1], &argv[2], &argv[4]);
    return run(&argv[1], &argv[2], &argv[3], &argv[4]);
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
    struct dsc$descriptor a[5];
    int i;
    if (argc != 5) quit(WX_ARGS);
    for (i = 0; i < 5; i++) {
        /* arguments arrive as UTF-16; LibreOffice wants UTF-8 URLs. The
         * conversion writes into a class D string of the full size (with
         * the NUL WideCharToMultiByte adds), STR$LEFT keeps the text. */
        $DESCRIPTOR_D(t);
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, NULL, 0, NULL, NULL);
        int keep = n - 1;
        unsigned short len;
        if (n <= 1 || n > (int) DSC_MAX) quit(WX_ARGS);
        len = (unsigned short) n;
        if (!$VMS_STATUS_SUCCESS(str$get1_dx(&len, &t))) quit(WX_ARGS);
        WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, t.dsc$a_pointer, n, NULL, NULL);
        dsc_init(&a[i]);
        if (!$VMS_STATUS_SUCCESS(str$left(&a[i], &t, &keep))) quit(WX_ARGS);
        str$free1_dx(&t);
    }
    quit(main_utf8(argc, a));
    return 0;
}
#else
int main(int argc, char **argv)
{
    struct dsc$descriptor a[5];
    int i;
    if (argc != 5) quit(WX_ARGS);
    for (i = 0; i < 5; i++) {
        struct dsc$descriptor v;
        dsc_init(&a[i]);
        if (!$VMS_STATUS_SUCCESS(dsc_view(&v, argv[i], z_len(argv[i]))) ||
            !$VMS_STATUS_SUCCESS(str$copy_dx(&a[i], &v)))
            quit(WX_ARGS);
    }
    quit(main_utf8(argc, a));
    return 0;
}
#endif
