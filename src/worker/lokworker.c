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
#include "fsshttp.h"
#include "onemodel.h"
#include "onehtml.h"
#include "onetoc.h"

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
 * Strings for C APIs (LibreOfficeKit, GetProcAddress, dlopen, open): these
 * take a pointer and read up to a NUL, so a descriptor has to be taken
 * apart for them - and this is the only place in the worker where one is.
 * It is done through accessors that check the NUL is there (dsc.h):
 *
 *   dsc_zk(&k)   a $DESCRIPTOR constant: the C literal behind it ends in a
 *                NUL the length does not count;
 *   dsc_z(&z)    a string built to end in one: with_nul, or STR$CONCAT /
 *                STR$APPEND with dsc_nul as the last piece - the names of
 *                such strings begin with z, or the place that builds them
 *                says so;
 *   WZ(&w)       UTF-16 for Windows, made by to_utf16, which writes the
 *                terminator and counts it.
 *
 * Each returns an empty string for a descriptor that does not end in a NUL,
 * so a mistake at a call site makes LibreOffice or the system fail on an
 * empty name; it cannot make them read past the string.
 *
 * The other direction - text LibreOffice hands back (a callback's payload,
 * getCommandValues, getError) - is its memory, NUL-terminated by it and of
 * any length: a list of fonts or of page rectangles passes the 65535 bytes
 * a 32-bit descriptor counts. At the place it arrives it is given a 64-bit
 * descriptor (dsc64_from_z, dsc.h: measured there, once) and from then on
 * it goes to the readers below as that descriptor, by reference - never as
 * an address with a length beside it. The descriptor is a class S view:
 * the memory stays LibreOffice's, is never written through the view, and
 * goes back through LibreOffice's own freeError (LO_FREE).
 */
#ifdef _WIN32
#define WZ(d) ((const wchar_t *) dsc_z16(d))
#endif

/* ---- what went wrong, for the service's log ------------------------------
 * Collected in g_diag while the worker runs and written to <profile>.err
 * when it exits (quit). One line of text, the parts separated by "; ". It
 * is read by the service as text from a process it does not trust: cut to
 * a length there, cleaned for the log, and never shown to a user.          */
static struct dsc$descriptor g_diag_path;   /* empty: nowhere to write     */
static struct dsc$descriptor g_diag;
#define DIAG_PART_MAX 600                   /* of one detail, bytes        */

/*
* Function: diag
*
* Description: what: the step; detail: what LibreOffice or the system said
*              about it (a view made with dsc64_from_z where their C string
*              arrived), or NULL
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       what       dsc$descriptor *    const           IN
*       detail     dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what or
*               detail are not a valid descriptor.
*               Changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag(const struct dsc$descriptor *what, const struct dsc64$descriptor *detail)
{
    DSC_IN(what);
    DSC64_IN_OPT(detail);
    static const $DESCRIPTOR(k_join, "; ");
    static const $DESCRIPTOR(k_sep, ": ");
    /* diagnostics: a failed STR$ call only makes the text shorter */
    if (g_diag.dsc$w_length) str$append(&g_diag, &k_join);
    str$append(&g_diag, what);
    if (detail && detail->dsc64$q_length) {
        struct dsc$descriptor d;
        /* the first DIAG_PART_MAX bytes of it: dsc64_text clamps to the text */
        dsc64_text(&d, detail, 0, DIAG_PART_MAX);
        str$concat(&g_diag, &g_diag, &k_sep, &d, DSC_END);
    }
}

/*
* Function: diag_z
*
* Description: the same for a C string as it arrives (dlerror, getError): the
*              one place such a detail gets its descriptor
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*       detail     char *            const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Through diag: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_z(const struct dsc$descriptor *what, const char *detail)
{
    DSC_IN(what);
    struct dsc64$descriptor d;
    dsc64_from_z(&d, detail);
    diag(what, &d);
}

#ifdef _WIN32
static int to_utf16(struct dsc$descriptor *w, const struct dsc$descriptor *s);
#else
static int with_nul(struct dsc$descriptor *z, const struct dsc$descriptor *s);
#endif

/*
* Function: file_put_at
*
* Description: (re)writes one of the worker's files with text. A failure is not
*              reported: there is nobody to report it to, and the service copes
*              without.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or text
*               are not a valid descriptor.
*               Writes files, pipes or devices (WriteFile, write).
*               Opens or creates files (CreateFileW, open).
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void file_put_at(const struct dsc$descriptor *path, const struct dsc$descriptor *text)
{
    DSC_IN(path);
    DSC_IN(text);
    if (!text->dsc$w_length || !path->dsc$w_length) return;
#ifdef _WIN32
    {
        $DESCRIPTOR_D(w);
        HANDLE h;
        DWORD done = 0;
        if (!to_utf16(&w, path)) return;
        h = CreateFileW(WZ(&w), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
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
        fd = open(dsc_z(&z), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            ssize_t k = write(fd, text->dsc$a_pointer, text->dsc$w_length);
            (void) k;
            close(fd);
        }
        str$free1_dx(&z);
    }
#endif
}

/*
* Function: file_put
*
* Description: Writes text as the whole content of the worker's diagnosis file
*              (<job>.err), which the service reads when the worker has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*               Through file_put_at: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void file_put(const struct dsc$descriptor *text)
{
    DSC_IN(text);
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
/*
* Function: prog_lock
*
* Description: Takes the lock of the progress note, which the watch thread and
*              the main thread both write (Windows: an SRW lock).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void prog_lock(void) { AcquireSRWLockExclusive(&g_prog_lock); }
/*
* Function: prog_unlock
*
* Description: Gives the lock of the progress note back.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void prog_unlock(void) { ReleaseSRWLockExclusive(&g_prog_lock); }
/*
* Function: mono_ms
*
* Description: Milliseconds of a monotonic clock (GetTickCount64).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t mono_ms(void) { return GetTickCount64(); }
#else
/*
* Function: prog_lock
*
* Description: Nothing to do: outside Windows there is no watch thread that
*              writes the progress note.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void prog_lock(void) {}
/*
* Function: prog_unlock
*
* Description: Nothing to do (see prog_lock).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void prog_unlock(void) {}
/*
* Function: mono_ms
*
* Description: Milliseconds of the monotonic clock (CLOCK_MONOTONIC).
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: prog_write
*
* Description: the text for the file, from the state; called with the lock
*              held. Like all diagnostics: a failed STR$ call only makes it
*              shorter.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_before and g_seen.
*               Through file_put: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: step
*
* Description: The worker begins a step: now is what it does from here on, done
*              what the step is called once it is over (both constants).
*              watched: the step is one that ends by itself - an edit session,
*              which lasts as long as its users stay, is not, and nobody looks
*              into why it "takes so long".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       now        dsc$descriptor *  const           IN
*       done       dsc$descriptor *  const           IN
*       watched    int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if now or done
*               are not a valid descriptor.
*               Changes g_before, g_seen, g_step_at, g_step_done, g_step_no,
*               g_step_now and g_step_watched.
*               Through prog_write: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void step(const struct dsc$descriptor *now, const struct dsc$descriptor *done, int watched)
{
    DSC_IN(now);
    DSC_IN(done);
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

/*
* Function: diag_write
*
* Description: the reason for a failure replaces the progress when the worker
*              exits
*
* Parameters:
*
*       None
*
* Side effects: Through file_put: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_write(void)
{
    if (!g_diag.dsc$w_length) return;
    /* the lock: the watch thread may be writing the file this moment, and
     * a second writer finds it in use. It is never given back - the
     * process ends with the next statement of the caller. */
    prog_lock();
    file_put(&g_diag);
}

/*
* Function: fatal_to_note
*
* Description: The report of an invalid descriptor or of a segmentation fault
*              (dsc.h, dsc_fatal, dsc_fault_init), line by line, into the
*              reason the service reads when the worker has ended (the .err
*              note: "the worker says: ..."). Each line replaces what g_diag
*              held so far with the report up to it, and the note is written at
*              once - the process stops after the last line, with no exit path
*              that would write it. The first line is followed by the step the
*              worker was in (-DSC-I-STEP), which the report replaces in the
*              note: a fault inside LibreOffice says little without it. The
*              lock is not taken: the fault may have been found by the watch
*              thread while it holds it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Changes g_diag.
*               Through file_put: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Segmentation faults too; the step named after the first line
*
* Copyright: (C) Bruli, 2026
*
*/
static void fatal_to_note(const struct dsc$descriptor *line)
{
    static const $DESCRIPTOR(k_join, "; ");
    static const $DESCRIPTOR(k_step, "; -DSC-I-STEP, ");
    static int lines;
    if (lines++ == 0) {
        str$free1_dx(&g_diag);
        str$append(&g_diag, line);
        if (g_step_now) str$concat(&g_diag, &g_diag, &k_step, g_step_now, DSC_END);
    } else {
        str$append(&g_diag, &k_join);
        str$append(&g_diag, line);
    }
    file_put(&g_diag);
}

/*
* Function: quit
*
* Description: The only way out of the worker. The reason is written first;
*              then the process is ended without running exit handlers or
*              unloading libraries - LibreOffice's shutdown can hang or crash,
*              and by now the result is on disk (see the note on
*              TerminateProcess/_exit at the top of this file).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       code       int       -               IN
*
* Side effects: Ends the process.
*               Starts, ends or controls processes and jobs (TerminateProcess,
*               _exit).
*               Through diag_write: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void quit(int code)
{
    diag_write();
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT) code);
#endif
    _exit(code);
}

/*
* Function: file_url
*
* Description: file:// URL of a local path, for LibreOffice: backslashes become
*              slashes, every byte outside the unreserved set (and '/', ':') is
*              percent-encoded, so blanks, '#', '%' or non-ASCII names survive.
*                C:\Jobs\a b\in.docx  ->  file:///C:/Jobs/a%20b/in.docx
*                /tmp/x/in.docx       ->  file:///tmp/x/in.docx
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or path
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_url(struct dsc$descriptor *out, const struct dsc$descriptor *path)
{
    DSC_IN(out);
    DSC_IN_OPT(path);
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

/*
* Function: with_nul
*
* Description: a NUL-terminated copy of s in STR$ memory (z), for a C API
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       z          dsc$descriptor *  -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if z or s are
*               not a valid descriptor.
*               Changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int with_nul(struct dsc$descriptor *z, const struct dsc$descriptor *s)
{
    DSC_IN(z);
    DSC_IN(s);
    return $VMS_STATUS_SUCCESS(str$concat(z, s, &dsc_nul, DSC_END));
}

#ifdef _WIN32
/*
* Function: to_utf16
*
* Description: UTF-8 to NUL-terminated UTF-16, in a class D string
*              (STR$GET1_DX), so vmsrt's guard checks cover it; the length
*              counts the terminator
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w or s are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       Own conversion (text.c); MultiByteToWideChar is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
static int to_utf16(struct dsc$descriptor *w, const struct dsc$descriptor *s)
{
    DSC_IN(w);
    DSC_IN(s);
    /* the program's own conversion (text.c, "UTF-8 <-> UTF-16"): no call
     * into Windows for it, and text that is not UTF-8 is refused */
    return $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(w, s));
}

/* Why LibreOffice did not load: the Windows error code of each of the two
 * libraries tried (0: not tried), and of setting up the search order. Kept
 * at the moment of the failure - by the time the worker reports, later
 * calls have replaced what GetLastError() says. */
static DWORD g_load_err[2];
static DWORD g_load_dirs_err;

/*
* Function: load_lo
*
* Description: DLL search order: the program's own directory, System32 and the
*              LibreOffice program directory only
*              (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS plus AddDllDirectory). Neither
*              the current directory nor PATH nor the job directory is
*              searched, so a DLL planted next to the input cannot be loaded.
*              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR lets mergedlo.dll find its
*              dependencies beside it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lodir      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir is not
*               a valid descriptor.
*               Changes g_load_dirs_err and g_load_err.
*               Loads libraries into the process (LoadLibraryExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void *load_lo(const struct dsc$descriptor *lodir)
{
    DSC_IN(lodir);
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
        !AddDllDirectory(WZ(&wdir))) {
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
            h = LoadLibraryExW(WZ(&wp), NULL,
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

/*
* Function: sym
*
* Description: The address of the entry point name of the loaded library lib
*              (GetProcAddress), or NULL. name is one of the $DESCRIPTOR
*              constants of this file, which are NUL-terminated (dsc_zk checks
*              it).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lib        void *            -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void *sym(void *lib, const struct dsc$descriptor *name)
{
    DSC_IN(name);
    /* name is always one of the $DESCRIPTOR constants above */
    return (void *) GetProcAddress((HMODULE) lib, dsc_zk(name));
}

/*
* Function: diag_code
*
* Description: appends " <code> (<what it usually means>)", with words for the
*              codes that loading a DLL commonly fails with
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       e          DWORD     -               IN
*
* Side effects: Changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: diag_load
*
* Description: why no library loaded, for each of the two that were tried:
*                LibreOffice library not loaded: mergedlo.dll 1114 (a DLL failed ...),
*                sofficeapp.dll 126 (the DLL, or one it needs, was not found)
*              Both, because the second is tried only after the first has
*              failed and may fail for another reason.
*
*              Error 1114 does not say which DLL failed to initialise:
*              LibreOffice brings dozens with it. The usual one is user32, when
*              the process may not use the window station or desktop it was
*              started on - so user32 is then loaded on its own, and the report
*              says how that went:
*                ..., user32.dll alone: 1114 (...)      the window station or desktop
*                ..., user32.dll alone: loads           another DLL; not those two
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Changes g_diag.
*               Loads libraries into the process (LoadLibraryExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_load(const struct dsc$descriptor *what)
{
    DSC_IN(what);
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
            HMODULE h = LoadLibraryExW(WZ(&w), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
            DWORD e = h ? 0 : GetLastError();
            str$append(&g_diag, &k_alone);
            if (h) str$append(&g_diag, &k_loads);
            else diag_code(e);
        }
        str$free1_dx(&w);
    }
}
#else
/*
* Function: load_lo
*
* Description: LibreOffice's library by its full path - never by a bare name,
*              which the dynamic linker would look for along its search path.
*              Two names: a build has either the merged library or the
*              application library. RTLD_LOCAL: its symbols are not offered to
*              anything loaded later.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lodir      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir is not
*               a valid descriptor.
*               Changes dsc_nul.
*               Loads libraries into the process (dlopen).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void *load_lo(const struct dsc$descriptor *lodir)
{
    DSC_IN(lodir);
    static const $DESCRIPTOR(k_merged, "/libmergedlo.so");
    static const $DESCRIPTOR(k_app, "/libsofficeapp.so");
    static const struct dsc$descriptor *const names[] = { &k_merged, &k_app };
    unsigned i;
    for (i = 0; i < 2; i++) {
        $DESCRIPTOR_D(p);
        void *h = NULL;
        if ($VMS_STATUS_SUCCESS(str$concat(&p, lodir, names[i], &dsc_nul, DSC_END)))
            h = dlopen(dsc_z(&p), RTLD_NOW | RTLD_LOCAL);
        str$free1_dx(&p);
        if (h) return h;
    }
    return NULL;
}

/*
* Function: sym
*
* Description: The address of the entry point name of the loaded library lib
*              (dlsym), or NULL. name is one of the $DESCRIPTOR constants of
*              this file, which are NUL-terminated (dsc_zk checks it).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lib        void *            -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void *sym(void *lib, const struct dsc$descriptor *name)
{
    DSC_IN(name);
    /* name is always one of the $DESCRIPTOR constants of this file */
    return dlsym(lib, dsc_zk(name));
}

/*
* Function: diag_load
*
* Description: why the last library did not load, in the dynamic linker's words
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Through diag_z: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_load(const struct dsc$descriptor *what)
{
    DSC_IN(what);
    diag_z(what, dlerror());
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
static const $DESCRIPTOR(d_open, "a warm worker got no document of its job directory (WF_OPEN)");
static const $DESCRIPTOR(d_export, "export failed");
static const $DESCRIPTOR(d_version, "LibreOffice");

/* the steps of a worker, as step() takes them: what it is doing, and what
 * that is called when it is done */
static const $DESCRIPTOR(s_lib, "loading LibreOffice's library");
static const $DESCRIPTOR(s_lib_done, "library loaded");
static const $DESCRIPTOR(s_start, "starting LibreOffice");
static const $DESCRIPTOR(s_start_done, "LibreOffice started");
static const $DESCRIPTOR(s_wait, "waiting for its document (a warm worker)");
static const $DESCRIPTOR(s_wait_done, "its document named");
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

/*
* Function: loop_attach
*
* Description: Called once, by the worker's thread, when LibreOffice has
*              started: looks up what loop_call.h needs of user32 and has it
*              take the main loop's window. user32 is not among the worker's
*              imports - LibreOffice has loaded it by now, and a worker that
*              linked to it would start with a part of Windows it has no use
*              for until then. Whatever fails leaves the calls where they are
*              asked for; a look at a step that hangs says why (loop_seen). The
*              two strings stay allocated: there is one of each per process.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
    u = GetModuleHandleW(WZ(&w_user32));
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
    loop_take(&api, WZ(&w_class));
}
#else
/*
* Function: loop_attach
*
* Description: Nothing to do: outside Windows the calls into LibreOffice are
*              made on the thread that asks for them.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void loop_attach(void) {}
/*
* Function: on_loop
*
* Description: Calls fn with arg where it is asked for and returns its result:
*              outside Windows there is no main loop to hand the call to.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       fn         loop_fn   -               IN
*       arg        void *    -               IN/OUT
*
* Side effects: Calls fn, which the caller passed: what that does is the
*               caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
    LO_THUMB,                       /* doc: a presentation's view for the pictures
                                       of its slides (g_thumb) -> view            */
    LO_SETPART,                     /* doc, view, part: the view goes to the slide */
    LO_FREE                         /* office, text: a string LibreOffice returned */
} lo_op;

typedef struct lo_call {
    lo_op op;
    lok_office *office;
    lok_doc *doc;
    const char *text, *more;
    int view;
    int n[6];
    int part;                       /* LO_TILE: the slide to paint, -1: none;
                                       LO_SETPART: the slide to go to        */
    int alt;                        /* LO_TILE: an editor's view of a
                                       presentation - the view that paints a
                                       slide the editor's view is not on
                                       (g_thumb); -1: none (a reading view's,
                                       which paints every slide as the part
                                       it is)                                */
    /* A block of ours that LibreOffice reads or writes, as its descriptor:
     * LO_TILE paints into it (and lo_do checks first that it is as large
     * as the tile's width and height say), LO_PASTE reads it. The address
     * and the length LibreOffice is given are this one descriptor's. */
    struct dsc64$descriptor *data;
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
/* What the document is (LOK_DOCTYPE_*, which are the WF_KIND_* numbers),
 * for LibreOffice's thread: edit_cb reads a presentation's reports
 * otherwise than the others'. Stored by LO_EDIT_BEGIN before it registers
 * the first callback, and read with an atomic load - g_kind is the frame
 * loop's, which sets it after the reports have begun. -1: not known. */
static int g_cb_kind = -1;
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

/*
* Function: lo_do
*
* Description: makes the call c describes; 1 if it did what was asked. Runs in
*              the thread of LibreOffice's main loop where there is one to hand
*              it to.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          void *    -               IN/OUT
*
* Side effects: Changes g_cb_kind.
*               Calls LibreOfficeKit (createView, destroyView,
*               documentLoadWithOptions, freeError, getCommandValues,
*               getDocumentSize, getDocumentType, getError, getPart,
*               getPartName, getPartPageRectangles, getParts, getTextSelection,
*               getVersionInfo, getView, initializeForRendering, paintPartTile,
*               paintTile, paste, postKeyEvent, postMouseEvent, postUnoCommand,
*               registerCallback, saveAs, setClientVisibleArea, setClientZoom,
*               setOptionalFeatures, setPart, setTextSelection, setView), which
*               changes the document or LibreOffice's state.
*               Through sheets_fill: changes g_sheets.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: slides painted by the right view; LO_THUMB, LO_SETPART
*
* Copyright: (C) Bruli, 2026
*
*/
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
        /* A presentation's reports of changed areas name the slide
         * ("x, y, w, h, part, mode") once this is set - which LibreOffice
         * reads whenever it reports, so after the load is not too late
         * (tried with 24.2). Without it an area says nothing of the slide
         * it is on (edit_cb). Only for a presentation: the feature is
         * LibreOffice's own client's, and nobody has looked at what it does
         * to the reports of a workbook. setOptionalFeatures sets all the
         * features at once; this worker sets no other. */
        __atomic_store_n(&g_cb_kind, c->doc->pClass->getDocumentType(c->doc), __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_cb_kind, __ATOMIC_ACQUIRE) == WF_KIND_SLIDES &&
            LOK_HAS(c->office, lok_office_class, setOptionalFeatures))
            c->office->pClass->setOptionalFeatures(c->office, LOK_FEATURE_PART_IN_INVALIDATION_CALLBACK);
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
        /* paintTile takes an address and writes width x height x 4 bytes
         * to it - it is given no length. So the length is checked here,
         * against the descriptor of the block: a tile whose numbers ask for
         * more than the block holds is not painted. (Both are positive and
         * at most a tile's limits, wf_tile_ok; the product fits 64 bits.) */
        if (!c->data || !c->data->dsc64$pq_pointer || c->n[0] <= 0 || c->n[1] <= 0 ||
            (uint64_t) c->n[0] * (uint64_t) c->n[1] * 4u > c->data->dsc64$q_length)
            return 0;
        /* An editor's slide - one of those there are now: another editor
         * may have deleted the one the page asked for a moment ago, and
         * g_parts is only as fresh as the last WF_SYNC - is painted by the
         * editor's own view where that is on it, so that the text being
         * typed, which only that view has, is in the picture. Any other
         * slide - the pictures beside it - by the view that is there for
         * them (g_thumb), which paintPartTile moves there and back. */
        if (c->part >= 0 && c->alt >= 0) {
            if (c->part >= c->doc->pClass->getParts(c->doc)) return 0;
            if (c->doc->pClass->getPart(c->doc) == c->part) {
                c->doc->pClass->paintTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->n[0], c->n[1],
                                          c->n[2], c->n[3], c->n[4], c->n[5]);
                return 1;
            }
            c->doc->pClass->setView(c->doc, c->alt);
        }
        if (c->part >= 0)
            c->doc->pClass->paintPartTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->part, 0, c->n[0],
                                          c->n[1], c->n[2], c->n[3], c->n[4], c->n[5]);
        else
            c->doc->pClass->paintTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->n[0], c->n[1], c->n[2],
                                      c->n[3], c->n[4], c->n[5]);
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
        /* paste() takes the data with its length and reads no further, so
         * no terminator is needed: the address and the length are those of
         * the one descriptor */
        if (!c->data) return 0;
        return c->doc->pClass->paste(c->doc, c->more ? c->more : "text/plain;charset=utf-8", c->data->dsc64$pq_pointer,
                                     (size_t) c->data->dsc64$q_length);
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
    case LO_THUMB:
        /* as an editor's view (LO_VIEW_NEW), with the load-time view's
         * callback, whose reports of areas are not taken (edit_cb): the
         * view is moved from slide to slide, and that changes nothing. A
         * callback all the same, as every view has one here: paintPartTile
         * switches the reports of the view it is called on off and on
         * again, and a view without a callback has not been tried. */
        c->view = c->doc->pClass->createView(c->doc);
        if (c->view < 0) return 0;
        c->doc->pClass->initializeForRendering(c->doc, c->text);
        c->doc->pClass->registerCallback(c->doc, edit_cb, NULL);
        return 1;
    case LO_SETPART:
        /* only to a slide there is now: another editor may have deleted
         * the one the page named (WF_ARG_SLIDE checks the name before) */
        c->doc->pClass->setView(c->doc, c->view);
        if (c->part < 0 || c->part >= c->doc->pClass->getParts(c->doc)) return 0;
        if (c->doc->pClass->getPart(c->doc) != c->part) c->doc->pClass->setPart(c->doc, c->part);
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

/*
* Function: lo_init
*
* Description: Makes c a fresh LibreOfficeKit call of kind op on office and
*              doc, every other field zero and no part (-1), ready for its own
*              fields to be set.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       c          lo_call *     -               OUT
*       op         lo_op         -               IN
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       No alternate view to begin with
*
* Copyright: (C) Bruli, 2026
*
*/
static void lo_init(lo_call *c, lo_op op, lok_office *office, lok_doc *doc)
{
    mem_fill(c, 0, sizeof *c);
    c->part = -1;
    c->alt = -1;
    c->op = op;
    c->office = office;
    c->doc = doc;
}

/*
* Function: lo
*
* Description: Makes the call into LibreOffice that c describes, on
*              LibreOffice's main loop where there is one (on_loop, lo_do).
*              Returns lo_do's result: 1 if the call was made and succeeded.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       c          lo_call *  -               IN/OUT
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

/*
* Function: fonts_cb
*
* Description: LibreOffice's callback for the fonts a document asks for and
*              does not have (LOKCB_FONTS_MISSING), taken once per process: the
*              names between the brackets of the payload, cut to whole names
*              where they are too long for a log line, are kept in g_fonts for
*              fonts_ask. Other callbacks are ignored.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       int       -               IN
*       payload    char *    const           IN
*       data       void *    -               IN/OUT
*
* Side effects: Changes g_fonts_n and g_fonts_state.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void fonts_cb(int type, const char *payload, void *data)
{
    int none = 0;
    struct dsc64$descriptor pay;    /* the payload, measured once (dsc64_from_z) */
    size_t n, a, b;
    (void) data;
    if (type != LOKCB_FONTS_MISSING || !payload) return;
    if (!__atomic_compare_exchange_n(&g_fonts_state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    dsc64_from_z(&pay, payload);
    n = (size_t) pay.dsc64$q_length;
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
        static const $DESCRIPTOR(more, ", ...");
        size_t k;
        n = FONTS_MAX;
        for (k = n; k > 1 && !(payload[a + k - 1] == '"' && payload[a + k] == ','); k--) {}
        if (k > 1) n = k;
        else
            while (n && ((unsigned char) payload[a + n] & 0xC0) == 0x80) n--;
        /* n bytes of the payload from offset a: dsc64_get checks both
         * against the payload's length */
        dsc64_get(g_fonts, n, &pay, a);
        /* g_fonts has room for the mark behind FONTS_MAX bytes (its
         * declaration); dsc_copy_out is given what is left of it all the same */
        n += dsc_copy_out(g_fonts + n, sizeof g_fonts - n, &more);
    } else {
        dsc64_get(g_fonts, n, &pay, a);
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

/*
* Function: file_there
*
* Description: 1 if a file or directory exists at path, else 0 (also for an
*              empty path or one that cannot be converted).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_there(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    int there = 0;
#ifdef _WIN32
    $DESCRIPTOR_D(w);
    if (path->dsc$w_length && to_utf16(&w, path))
        there = GetFileAttributesW(WZ(&w)) != INVALID_FILE_ATTRIBUTES;
    str$free1_dx(&w);
#else
    $DESCRIPTOR_D(z);
    if (path->dsc$w_length && with_nul(&z, path)) there = access(dsc_z(&z), F_OK) == 0;
    str$free1_dx(&z);
#endif
    return there;
}

/*
* Function: fontlist_names
*
* Description: The names out of LibreOffice's answer, into out (class D), one
*              per line. A name is a string that is followed by a colon, in the
*              object inside the outer one, outside every array. A backslash in
*              a string takes the next character with it; of the escapes only
*              the three that stand for themselves are undone (\", \\, \/).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       answer     dsc64$descriptor *  const           IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if answer or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fontlist_names(const struct dsc64$descriptor *answer, struct dsc$descriptor *out)
{
    DSC64_IN(answer);
    DSC_IN(out);
    static const $DESCRIPTOR(k_eol, "\n");
    /* the answer's bytes, read in this function only, every index against n */
    const char *json = answer->dsc64$pq_pointer;
    size_t n = json ? (size_t) answer->dsc64$q_length : 0, i = 0;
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

/*
* Function: file_get
*
* Description: The first bytes of a small file into the block that into
*              describes (a view of the caller's memory): at most as many as it
*              is long. Returns how many were read; 0 if there is no such file.
*              The address and the count the system's read is given are the
*              descriptor's own.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       into       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or into
*               are not a valid descriptor.
*               Opens or creates files (CreateFileW, open).
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t file_get(const struct dsc$descriptor *path, struct dsc$descriptor *into)
{
    DSC_IN(path);
    DSC_IN(into);
    char *p = into->dsc$a_pointer;
    size_t max = into->dsc$w_length;
    size_t got = 0;
    if (!path->dsc$w_length || !p) return 0;
#ifdef _WIN32
    {
        $DESCRIPTOR_D(w);
        HANDLE h;
        DWORD done = 0;
        if (!to_utf16(&w, path)) return 0;
        h = CreateFileW(WZ(&w), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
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
        fd = open(dsc_z(&z), O_RDONLY | O_CLOEXEC);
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
/*
* Function: font_lower
*
* Description: ch in lower case, for the ASCII letters A-Z; any other byte as
*              it is.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ch         char      -               IN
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
static char font_lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (char) (ch - 'A' + 'a') : ch;
}

/*
* Function: font_same
*
* Description: 1 if the font names x and y are the same as LibreOffice compares
*              them: the same letters in any case, with blanks and hyphens left
*              out, and at least one letter. Else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       x          dsc$descriptor *  const           IN
*       y          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if x or y are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_same(const struct dsc$descriptor *x, const struct dsc$descriptor *y)
{
    DSC_IN(x);
    DSC_IN(y);
    const char *a = x->dsc$a_pointer, *b = y->dsc$a_pointer;
    size_t an = x->dsc$w_length, bn = y->dsc$w_length, i = 0, j = 0, same = 0;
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

/*
* Function: font_listed
*
* Description: is there a font of that name in list (a name per line)?
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list or name
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_listed(const struct dsc$descriptor *list, const struct dsc$descriptor *name)
{
    DSC_IN(list);
    DSC_IN(name);
    const char *p = list->dsc$a_pointer;
    size_t len = list->dsc$w_length, from = 0, i;
    for (i = 0; i <= len; i++) {
        struct dsc$descriptor line;
        if (i < len && p[i] != '\n') continue;
        /* one line of the list as a string of its own */
        dsc_part(&line, list, from, i - from);
        if (i > from && font_same(&line, name)) return 1;
        from = i + 1;
    }
    return 0;
}

/*
* Function: font_aliased
*
* Description: has the administrator named a font to draw name with, and is
*              that font there? aliases: the text of FontAliases, "From=To;
*              From2=To2"
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       aliases    dsc$descriptor *  const           IN
*       list       dsc$descriptor *  const           IN
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if aliases,
*               list or name are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_aliased(const struct dsc$descriptor *aliases, const struct dsc$descriptor *list,
                        const struct dsc$descriptor *name)
{
    DSC_IN(aliases);
    DSC_IN(list);
    DSC_IN(name);
    struct dsc$descriptor from, to;
    unsigned pairs = 0;
    int pos = 0;
    /* the pairs LibreOffice was given, and of those the first for this
     * name: it applies the first, and that one once */
    while (font_pair_next(aliases, &pos, &pairs, &from, &to))
        if (font_same(&from, name))
            return font_listed(list, &to);
    return 0;
}

/* asks LibreOffice which fonts doc had to do without and writes down the
 * ones that are missing. Called once the document is loaded; the PDF is
 * made whatever comes of this. */
#define ALIAS_NOTE_MAX 8192u
static char g_alias_text[ALIAS_NOTE_MAX];

/*
* Function: fonts_ask
*
* Description: Writes the note of the fonts the document asked for and
*              LibreOffice did not have (the .fonts note the service reads):
*              the names fonts_cb kept, less those LibreOffice has under that
*              name or through a FontAliases entry (the .alias note), each
*              once. Nothing when no font was missing.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*
* Side effects: Through file_get, file_put_at: changes dsc_nul; writes files,
*               pipes or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
    struct dsc$descriptor alias_room, aliases, said, tail;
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
        c.text = dsc_zk(&k_cmd);
        if (lo(&c)) {
            const char *said = c.said;
            struct dsc64$descriptor answer;
            dsc64_from_z(&answer, said);
            fontlist_names(&answer, &have);
            /* given back to LibreOffice, by its own function (LO_FREE):
             * an editing worker lives on after this */
            lo_init(&c, LO_FREE, office, doc);
            c.text = said;
            (void) lo(&c);
        }
    }
    /* the note's block as a string, read into, then cut to what was read */
    if ($VMS_STATUS_SUCCESS(dsc_view(&alias_room, g_alias_text, sizeof g_alias_text)))
        alias_n = file_get(&g_alias_path, &alias_room);
    else
        alias_n = 0;
    dsc_part(&aliases, &alias_room, 0, alias_n);
    /* The list is "name", "name", ... - and LibreOffice writes a name
     * as it is, with whatever is in it, a quotation mark included (seen
     * with LibreOffice 24.2). So a name does not end at the next
     * quotation mark; it ends where the next one begins, at the four
     * characters between two names, or at the end of the list. Behind
     * the list there may be the ", ..." fonts_cb puts where it had to
     * cut. A text that is not of that form goes on as it came. */
    /* g_fonts is a byte array filled by fonts_cb; from here on it is looked
     * at as a string. Should it ever not fit a descriptor the view is
     * empty, nothing below matches, and the text goes to the file as it
     * came (the !list branch). */
    if (!$VMS_STATUS_SUCCESS(dsc_view(&said, g_fonts, n))) n = 0;
    dsc_part(&tail, &said, n >= k_more.dsc$w_length ? n - k_more.dsc$w_length : 0, k_more.dsc$w_length);
    if (str$compare_eql(&tail, &k_more) == 0) {
        cut = 1;
        n -= k_more.dsc$w_length;
    }
    if (n >= 2 && g_fonts[0] == '"' && g_fonts[n - 1] == '"') {
        size_t a = 1, end = n - 1;
        list = 1;
        while (a <= end) {
            struct dsc$descriptor name, sep;
            size_t b = a, first;
            /* b moves on to where the four characters between two names
             * begin, or to the end; the candidate is cut out with dsc_part,
             * which cannot reach past the list */
            for (; b < end; b++) {
                if (b + k_next.dsc$w_length > end) continue;
                dsc_part(&sep, &said, b, k_next.dsc$w_length);
                if (str$compare_eql(&sep, &k_next) == 0) break;
            }
            for (first = a; first < b && g_fonts[first] != ';'; first++) {}
            dsc_part(&name, &said, a, first - a);
            /* taken off: a font LibreOffice has under that name, in its
             * own way of comparing, or has another for by FontAliases */
            if (first > a &&
                !(have.dsc$w_length && (font_listed(&have, &name) ||
                                        font_aliased(&aliases, &have, &name))) &&
                /* one font, one mention: a name with and without its
                 * alternative is on LibreOffice's list twice */
                !font_listed(&kept, &name)) {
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
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor room;     /* where the names go: g_gdi_names, as a
                                       string of its whole size            */
    size_t n;                       /* how much of it is written           */
    wchar_t last[LF_FACESIZE];
} gdi_list;
#define gdi_list_BID BLK$K_GDI_LIST
static char g_gdi_names[FONTLIST_MAX];

/*
* Function: gdi_family
*
* Description: One font family as GDI enumerates them, appended to the list as
*              UTF-8, a name per line. GDI reports a family once per script it
*              covers, one after the other: the name last written is remembered
*              and a repetition passed over. Names beginning with @ are the
*              vertical variants of East Asian fonts, not fonts of their own. A
*              name that no longer fits the list is dropped; the enumeration
*              goes on (return 1) either way.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       lf         LOGFONTW *     const           IN
*       tm         TEXTMETRICW *  const           IN
*       type       DWORD          -               IN
*       lp         LPARAM         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The name by the program's own conversion (text.c), not WideCharToMultiByte
*
* Copyright: (C) Bruli, 2026
*
*/
static int CALLBACK gdi_family(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
    gdi_list *l = (gdi_list *) lp;
    const wchar_t *name = lf->lfFaceName;
    unsigned k;
    int same = 1;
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
    {
        /* The name as UTF-8, by the program's own conversion (text.c,
         * "UTF-8 <-> UTF-16") - strictly: a family whose name is not UTF-16
         * (a surrogate without its other half) is left out, where
         * WideCharToMultiByte put U+FFFD for it.
         *
         * The name and its line feed are stored with dsc_put - which checks
         * each against the room's length, whatever the test before it
         * says. */
        static const $DESCRIPTOR(k_lf, "\n");
        $DESCRIPTOR_D(u8);
        struct dsc64$descriptor units;
        if ($VMS_STATUS_SUCCESS(dsc64_view(&units, name, (size_t) k * sizeof(wchar_t))) &&
            $VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&u8, &units, 0)) && u8.dsc$w_length &&
            l->n + (size_t) u8.dsc$w_length + 1 <= FONTLIST_MAX && dsc_put(&l->room, l->n, &u8) &&
            dsc_put(&l->room, l->n + u8.dsc$w_length, &k_lf))
            l->n += (size_t) u8.dsc$w_length + 1;
        str$free1_dx(&u8);
    }
    return 1;
}

typedef HDC (WINAPI *g_newdc_fn)(HDC);
typedef BOOL (WINAPI *g_enddc_fn)(HDC);
typedef int (WINAPI *g_enumfonts_fn)(HDC, LPLOGFONTW, FONTENUMPROCW, LPARAM, DWORD);

/*
* Function: gdilist_write
*
* Description: gdi32 is not among the worker's imports either; LibreOffice has
*              loaded it long before a document is open
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       profile    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile is
*               not a valid descriptor.
*               Through file_put_at: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*
* Copyright: (C) Bruli, 2026
*
*/
static void gdilist_write(const struct dsc$descriptor *profile)
{
    DSC_IN(profile);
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
    if (to_utf16(&w, &k_gdi32)) g = GetModuleHandleW(WZ(&w));
    str$free1_dx(&w);
    if (!g) return;
    newdc = (g_newdc_fn) sym((void *) g, &k_newdc);
    enddc = (g_enddc_fn) sym((void *) g, &k_enddc);
    enumfonts = (g_enumfonts_fn) sym((void *) g, &k_enum);
    if (!newdc || !enddc || !enumfonts) return;
    dc = newdc(NULL);                             /* like the screen: every font there is */
    if (!dc) return;
    mem_fill(&l, 0, sizeof l);
    blk_init(&l.blk, gdi_list_BID, sizeof l);
    if (!$VMS_STATUS_SUCCESS(dsc_view(&l.room, g_gdi_names, sizeof g_gdi_names))) { enddc(dc); return; }
    mem_fill(&lf, 0, sizeof lf);
    lf.lfCharSet = DEFAULT_CHARSET;               /* no name, every script: all families */
    enumfonts(dc, &lf, (FONTENUMPROCW) gdi_family, (LPARAM) &l, 0);
    enddc(dc);
    /* what was written: the first l.n bytes of the room, as a part of it */
    dsc_part(&text, &l.room, 0, l.n);
    if (l.n && $VMS_STATUS_SUCCESS(str$concat(&path, profile, &k_suffix, DSC_END)))
        file_put_at(&path, &text);
    str$free1_dx(&path);
}
#endif

/*
* Function: fontlist_ask
*
* Description: writes the lists if the service has asked for them; the PDF is
*              made whatever comes of this
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       profile    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile is
*               not a valid descriptor.
*               Through file_put_at, file_there, gdilist_write: changes
*               dsc_nul; writes files, pipes or devices; opens or creates
*               files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fontlist_ask(lok_office *office, lok_doc *doc, const struct dsc$descriptor *profile)
{
    DSC_IN(profile);
    static const $DESCRIPTOR(k_cmd, ".uno:CharFontName");
    $DESCRIPTOR_D(names);
    lo_call c;
    if (!file_there(&g_want_path)) return;
    if (LOK_HAS(doc, lok_doc_class, getCommandValues)) {
        lo_init(&c, LO_FONTLIST, office, doc);
        c.text = dsc_zk(&k_cmd);
        if (lo(&c)) {
            const char *said = c.said;
            struct dsc64$descriptor answer;
            dsc64_from_z(&answer, said);
            fontlist_names(&answer, &names);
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

/*
* Function: fonts_take
*
* Description: Hands every font file the service put into <profile>\user\fonts
*              to Windows for this process alone (AddFontResourceExW,
*              FR_PRIVATE), before LibreOffice starts (see the comment above).
*              A file Windows does not take is passed over; without the
*              directory nothing is done.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       profile    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile is
*               not a valid descriptor.
*               Loads libraries into the process (LoadLibraryExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fonts_take(const struct dsc$descriptor *profile)
{
    DSC_IN(profile);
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
        f = FindFirstFileW(WZ(&wpat), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        if (to_utf16(&wgdi, &k_gdi32))
            g = LoadLibraryExW(WZ(&wgdi), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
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
                wdir.dsc$w_length >= sizeof(wchar_t) &&
                (dsc_part(&head, &wdir, 0, (size_t) wdir.dsc$w_length - sizeof(wchar_t)), 1) &&
                $VMS_STATUS_SUCCESS(dsc_view(&name, (const char *) fd.cFileName, (k + 1) * sizeof(wchar_t))) &&
                $VMS_STATUS_SUCCESS(str$concat(&wpath, &head, &name, DSC_END)))
                add(WZ(&wpath), FR_PRIVATE, NULL);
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
/*
* Function: fonts_take
*
* Description: Nothing to do outside Windows: LibreOffice finds the fonts where
*              the service has put them.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       profile    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fonts_take(const struct dsc$descriptor *profile)
{
    DSC_IN(profile);
}
#endif

/*
* Function: diag_lo
*
* Description: what LibreOffice itself says about the failure, and which
*              LibreOffice it is (getVersionInfo returns a small JSON object).
*              Neither string is freed: the process ends right after.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       what       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Through diag_z: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_lo(lok_office *office, const struct dsc$descriptor *what)
{
    DSC_IN(what);
    lo_call c;
    lo_init(&c, LO_WHY, office, NULL);
    lo(&c);
    diag_z(what, c.said);
    if (c.version) diag_z(&d_version, c.version);
}

/*
* Function: run
*
* Description: The conversion of one document: loads LibreOffice from lodir
*              with the profile profile, loads the document in (Batch=true:
*              LibreOffice must never wait for an answer nobody can give),
*              exports it as PDF to out and returns the worker's exit code -
*              WX_OK, or the WX_ code of the step that failed, with the reason
*              in the diagnostics.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lodir      dsc$descriptor *  const           IN
*       profile    dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir,
*               profile, in or out are not a valid descriptor.
*               Through diag, diag_lo, diag_load, fontlist_ask, fonts_ask,
*               fonts_take and 3 more: changes dsc_nul, g_before, g_diag,
*               g_load_dirs_err, g_load_err, g_seen, g_step_at, g_step_done and
*               3 more; writes files, pipes or devices; opens or creates files;
*               loads libraries into the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int run(const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
               const struct dsc$descriptor *in, const struct dsc$descriptor *out)
{
    DSC_IN(lodir);
    DSC_IN(profile);
    DSC_IN(in);
    DSC_IN(out);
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
    office = hook(dsc_z(&zdir), dsc_z(&zprof));
    if (!office) { diag(&d_init, NULL); return WX_INIT; }
    /* LibreOffice has set its own crash handling while it started: the
     * report of a segmentation fault is set again, so that it is ours */
    dsc_fault_init();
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
    c.text = dsc_z(&zin);
    c.more = dsc_zk(&k_batch);
    if (!lo(&c)) { diag_lo(office, &d_doc); return WX_LOAD_DOC; }
    doc = c.doc;
    if (!LOK_HAS(doc, lok_doc_class, saveAs)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    fonts_ask(office, doc);
    fontlist_ask(office, doc, profile);
    step(&s_pdf, &s_pdf_done, 1);
    lo_init(&c, LO_SAVE, office, doc);
    c.text = dsc_z(&zout);
    c.more = dsc_zk(&k_pdf);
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
/* A presentation's (from 0.53.0): the slide of each area, as LibreOffice
 * names it (LOK_FEATURE_PART_IN_INVALIDATION_CALLBACK, LO_EDIT_BEGIN); -1
 * where it named none. And for every slide a count of the areas reported
 * for it - the page paints the picture of a slide beside the slide again
 * when its count has moved (wframe.h, WF_SYNCED). Counted by place: a
 * slide that is added or deleted moves the places of the ones after it,
 * and the page then paints all of them again anyway (editor.js). */
static int g_rect_part[MAX_RECT];
static uint32_t g_slide_chg[WF_PARTS_MAX];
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
/* A presentation's view for the pictures of the slides beside the one an
 * editor works on (from 0.53.0; -1: none yet). paintPartTile paints a
 * slide that the current view is not on by moving a view there and back
 * for the moment of the painting - and not always the current one: it
 * takes the last view, in the order they were made, that is not editing a
 * text (LibreOffice 24.2, doc_paintPartTile). Painted from the load-time
 * view, that was an editor's: the shape the editor had selected was
 * deselected by the move, and the next arrow key moved nothing (tried).
 * And setPart on a view of ours, which would leave the editors alone,
 * takes the focus from the editor who is typing - LibreOffice reports the
 * cursor as hidden to them (tried). So the pictures are painted from a
 * view that is the last one made: paintPartTile then paints with a view
 * that is on the slide already and is not editing a text, where there is
 * one - nothing is moved -, and else with this view itself, which it
 * moves there without the focus and back. A new editor's
 * view comes after it - it is closed then (WF_VIEW) and made again when
 * the next picture is painted. Never listed in g_views: no page names it. */
static int g_thumb = -1;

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

/*
* Function: view_known
*
* Description: 1 if v is one of the views the service opened (WF_VIEW), else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          uint32_t  -               IN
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
static int view_known(uint32_t v)
{
    int i;
    for (i = 0; i < g_nviews; i++)
        if ((uint32_t) g_views[i] == v) return 1;
    return 0;
}

/*
* Function: view_forget
*
* Description: Takes the view v out of the list of the service's views (its
*              place is taken by the last one); nothing if it is not there.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          uint32_t  -               IN
*
* Side effects: Changes g_nviews and g_views.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
    /* the number of the workbook's sheets - or of a presentation's slides
     * and their counts of changes - as this view last saw them
     * (sheets_take): when it is another one, the state has changed */
    uint64_t sheets_hash;
    /* the view is a reading view's (WF_VIEW_READ): of a presentation, the
     * one view all its readers share, which paints every slide as the
     * part it is and is told nothing of slides (WF_TILE, WF_SYNC). Set by
     * the frame loop after the view is made, read only by it. */
    int read;
    /* a presentation's selected shape: its frame, as LibreOffice reports
     * it (LOKCB_GRAPHIC_SELECTION) - "EMPTY" when none is */
    int gsel_set;
    int gsel[4];                         /* x, y, w, h in twips of the slide   */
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

/*
* Function: input_mark
*
* Description: before input is posted: from here on LibreOffice's reports are
*              about it. Once for a row of events - a click is two, and what it
*              changes is reported after the first of them.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_cb_mark and g_cb_marked.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
#define LOKCB_GRAPHIC_SELECTION 6   /* a presentation's selected shape: "x, y, w, h,
                                       angle, {handles}", or "EMPTY"                  */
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
/*
* Function: fine_ms
*
* Description: Milliseconds of the performance counter (finer than the tick
*              count), or of GetTickCount64 where there is none.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t fine_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart && !QueryPerformanceFrequency(&freq)) freq.QuadPart = 0;
    if (!freq.QuadPart || !QueryPerformanceCounter(&t)) return GetTickCount64();
    return (uint64_t) (t.QuadPart / freq.QuadPart) * 1000u + (uint64_t) (t.QuadPart % freq.QuadPart) * 1000u / (uint64_t) freq.QuadPart;
}

/*
* Function: sleep_ms
*
* Description: Waits ms milliseconds - with a high-resolution waitable timer
*              where Windows has one (a plain Sleep waits a whole timer tick,
*              about 16 ms, however short the wait asked for), with Sleep
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ms         unsigned  -               IN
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
/*
* Function: fine_ms
*
* Description: Milliseconds of the monotonic clock (mono_ms): outside Windows
*              it is fine enough.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t fine_ms(void) { return mono_ms(); }

/*
* Function: sleep_ms
*
* Description: Waits ms milliseconds (nanosleep).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ms         unsigned  -               IN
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
static void sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t) (ms / 1000);
    ts.tv_nsec = (long) (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

/*
* Function: uno_failed
*
* Description: did a UNO command result report failure? The payload is
*              LibreOffice's JSON, e.g. {"commandName": ".uno:SaveAs",
*              "success": false}; the spacing is not fixed, so skip blanks and
*              the colon after the key. A result without a "success" field did
*              not report a failure.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       result     dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if result is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int uno_failed(const struct dsc64$descriptor *result)
{
    DSC64_IN(result);
    static const $DESCRIPTOR(key, "\"success\"");
    static const $DESCRIPTOR(k_false, "false");
    struct dsc$descriptor val;
    const char *p = result->dsc64$pq_pointer;
    size_t n = p ? (size_t) result->dsc64$q_length : 0, i;
    /* the key, searched for in the 64-bit text (dsc64_find) */
    uint64_t at = dsc64_find(result, 0, &key);
    if (at == DSC64_NONE) return 0;
    i = (size_t) at + key.dsc$w_length;
    while (i < n && (p[i] == ' ' || p[i] == ':')) i++;
    /* the bytes after the colon as a string of the constant's length:
     * dsc64_text clamps to the text, so a shorter rest compares unequal */
    dsc64_text(&val, result, i, k_false.dsc$w_length);
    return str$compare_eql(&val, &k_false) == 0;
}

/*
* Function: info_hidden
*
* Description: Is a sheet hidden, by what LibreOffice says of it - getPartInfo:
*              { "visible": "0", "selected": "0", "rtllayout": "0" } (24.2)?
*              The value after the key, with or without quotation marks;
*              whatever is not plainly "0" or false is taken for shown.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       info       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if info is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int info_hidden(const struct dsc64$descriptor *info)
{
    DSC64_IN(info);
    static const $DESCRIPTOR(key, "\"visible\"");
    const char *s = info->dsc64$pq_pointer;
    size_t n = s ? (size_t) info->dsc64$q_length : 0, i;
    uint64_t at = dsc64_find(info, 0, &key);
    if (at == DSC64_NONE) return 0;
    for (i = (size_t) at + key.dsc$w_length; i < n && (s[i] == ' ' || s[i] == ':' || s[i] == '"'); i++) {}
    return i < n && (s[i] == '0' || s[i] == 'f');
}

/*
* Function: sheets_fill
*
* Description: The workbook's sheets as view c->view sees them, into g_sheets:
*              one call into LibreOffice's thread for all of them (lo_do,
*              LO_PARTS) - each call there is a message to another thread on
*              Windows, and this is done for every poll of a workbook's editor.
*              The names and the answers of getPartInfo are LibreOffice's
*              strings and go back to it at once. A LibreOffice without
*              getPartInfo has no hidden sheets here.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       c          lo_call *  -               IN/OUT
*
* Side effects: Changes g_sheets.
*               Calls LibreOfficeKit (freeError, getPart, getPartInfo,
*               getPartName, getParts, setView), which changes the document or
*               LibreOffice's state.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
        /* LibreOffice's two strings get their descriptors here, where they
         * arrive; they go back to it at the end of this pass of the loop */
        struct dsc64$descriptor name_d, info_d;
        size_t k;
        dsc64_from_z(&name_d, name);
        dsc64_from_z(&info_d, info);
        k = (size_t) name_d.dsc64$q_length;
        if (k > WF_SHEET_NAME_MAX) {
            k = WF_SHEET_NAME_MAX;
            while (k && ((unsigned char) name[k] & 0xC0) == 0x80) k--;
        }
        /* k is at most the name's length and at most the slot's size */
        if (k) dsc64_get(g_sheets.name[i], k, &name_d, 0);
        g_sheets.len[i] = (unsigned char) k;
        g_sheets.hidden[i] = (unsigned char) (info && info_hidden(&info_d));
        if (give && name) c->office->pClass->freeError(name);
        if (give && info) c->office->pClass->freeError(info);
    }
}

/*
* Function: sheets_take
*
* Description: g_sheets for a view, fresh; and a number for what it holds
*              (FNV-1a over the sheet shown, the names and which are hidden),
*              by which a change is seen without keeping the last one
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       view       uint32_t      -               IN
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
* Function: chg_hash
*
* Description: h, the number for a presentation's slides (sheets_take), carried
*              on over the counts of changes of its first n slides
*              (g_slide_chg), by FNV-1a as there. Called with g_rect_lock held:
*              the counts are written by LibreOffice's reports.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          uint64_t  -               IN
*       n          unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       Written for the editing of presentations
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t chg_hash(uint64_t h, unsigned n)
{
    unsigned i, k;
    if (n > WF_PARTS_MAX) n = WF_PARTS_MAX;
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++) h = (h ^ (unsigned char) (g_slide_chg[i] >> (8 * k))) * 1099511628211ull;
    return h;
}

/*
* Function: rect_mine
*
* Description: Is the reported area i one of the view v's (WF_SYNC)? In a text
*              every area is every view's; in a spreadsheet only those reported
*              to the view itself - its twips are its own (wframe.h); in a
*              presentation's editor those of the slide the view is on
*              (g_sheets.cur, as sheets_take found it for v just before), and
*              those LibreOffice named no slide for. Called with g_rect_lock
*              held.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       i          unsigned      -               IN
*       sheet      int           -               IN
*       deck       int           -               IN
*       v          view_state *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       Written for the editing of presentations
*
* Copyright: (C) Bruli, 2026
*
*/
static int rect_mine(unsigned i, int sheet, int deck, const view_state *v)
{
    if (sheet) return g_rect_who[i] == (const void *) v;
    if (deck) return g_rect_part[i] < 0 || g_rect_part[i] == g_sheets.cur;
    return 1;
}

/*
 * A new sheet, made sure of (from 0.30.650). "+" added none on the first
 * Windows server, with LibreOffice 25.2 - and nothing anywhere said so:
 * the page sent the command, the worker passed it on, LibreOffice did
 * what it did with it, and the tabs stayed as they were. Here the number
 * of sheets is looked at after the command, for a moment (LibreOffice may
 * carry out a command a little later, in its main loop - postUnoCommand
 * is fired without bNotifyWhenFinished and does not wait); where it did
 * not grow, the sheet is asked for once more with a name of the worker's,
 * and failing that with a second command (".uno:Add" in place of
 * ".uno:Insert"). The reason for three tries is that LibreOffice 25.2 was
 * seen to ignore the first silently: a different name and then a different
 * command are the levers that might still take where the first did not.
 *
 * Each try runs only after the one before it waited the full window and
 * saw no new sheet, so the tries do not stack - the one caveat being that
 * an insert LibreOffice finally carries out *after* the window would let
 * the next try add a second sheet; the window is set long enough that a
 * queued insert lands inside it in practice. 1 if there is a new sheet; 0
 * is told to the service, which says so in its log (app.c, h_edit_input) -
 * a workbook whose structure is protected takes no new sheet at all.
 */
#define SHEET_WAIT_MS 1500u
#ifdef WOPI_TEST_DEAF
static int g_test_nosheet;                  /* see WF_ARG (the test build) */
#endif
/*
* Function: sheets_grew
*
* Description: After an insert of a sheet: asks LibreOffice for the sheets
*              again until there are more than had, for at most SHEET_WAIT_MS.
*              1 if a sheet was added, else 0.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       view       uint32_t      -               IN
*       had        unsigned      -               IN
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

/*
* Function: sheet_new_name
*
* Description: A fresh "Sheet<n>" the workbook does not already hold. Why not
*              just ask for an empty name again (as the first command did): a
*              name LibreOffice already uses would make the insert fail on a
*              clash, and an empty name is the one it was seen to ignore - so
*              the retry hands it a concrete, free name instead. n starts at
*              had + 1 (what LibreOffice itself would number the next sheet)
*              and climbs past any clash; the comparison ignores case because
*              Calc's sheet names are case-insensitive, and the names here are
*              ASCII so a byte-wise fold is enough. The search is bounded
*              because there are at most WF_PARTS_MAX sheets, so one of
*              WF_PARTS_MAX + 1 candidates is always free. out is a class D
*              string; 1 if it holds the name, 0 if STR$ had no memory for it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       had        unsigned          -               IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int sheet_new_name(unsigned had, struct dsc$descriptor *out)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_sheet, "Sheet");
    unsigned n, i;
    for (n = had + 1; n < had + 1 + WF_PARTS_MAX + 1; n++) {
        int taken = 0;
        if (!$VMS_STATUS_SUCCESS(str$copy_dx(out, &k_sheet)) || !$VMS_STATUS_SUCCESS(dsc_append_u64(out, n)))
            return 0;
        for (i = 0; i < g_sheets.n && !taken; i++) {
            struct dsc$descriptor have;
            dsc_view(&have, g_sheets.name[i], g_sheets.len[i]);
            /* STR$CASE_BLIND_COMPARE with the length test beside it, as
             * dsc.h asks: the candidate is ASCII, so the folding of bytes
             * above 0x7F in a sheet's name cannot produce a match */
            taken = have.dsc$w_length == out->dsc$w_length && str$case_blind_compare(&have, out) == 0;
        }
        if (!taken) return 1;
    }
    return 0;       /* not reached (see above); the caller then answers with an error */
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
/*
* Function: sheet_drawn
*
* Description: A presentation's first slide is tried the same way, from
*              0.30.640: how a slide is painted on Windows has not been seen
*              yet, and a slide that came out black would be a show of black
*              slides. (A slide whose corner is black has a black first pixel,
*              and is taken as drawn.)
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       view       int           -               IN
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
static int sheet_drawn(lok_office *office, lok_doc *doc, int view)
{
    /* static: no initialised array on the stack (README, "Strings and
     * memory"); one probe a worker */
    static unsigned char px[PROBE_PX * PROBE_PX * 4];
    struct dsc64$descriptor px_d;      /* the block above, as LO_TILE takes it */
    lo_call c;
    size_t i;
    mem_fill(px, 0, sizeof px);
    dsc64_view(&px_d, px, sizeof px);
    lo_init(&c, LO_TILE, office, doc);
    c.view = view;
    c.data = &px_d;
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

/*
* Function: pages_take
*
* Description: The rectangles of the pages of a text document of the size dw x
*              dh, from LibreOffice (getPartPageRectangles), into g_prect -
*              asked again only when the size has changed. A list whose pages
*              do not go downwards is discarded. The string is given back to
*              LibreOffice.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       dw         long          -               IN
*       dh         long          -               IN
*
* Side effects: Changes g_nprect, g_prect, g_prect_h and g_prect_w.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void pages_take(lok_office *office, lok_doc *doc, long dw, long dh)
{
    lo_call c;
    const char *said;
    struct dsc64$descriptor list;      /* LibreOffice's string, measured once */
    size_t at = 0;
    uint32_t rc[4];
    if (dw == g_prect_w && dh == g_prect_h) return;
    g_prect_w = dw;
    g_prect_h = dh;
    g_nprect = 0;
    lo_init(&c, LO_PAGES, office, doc);
    if (!lo(&c)) return;
    said = c.said;
    dsc64_from_z(&list, said);
    while (g_nprect < WF_PAGES_MAX && wf_page_next(&list, &at, rc)) {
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

/*
* Function: outside_clear
*
* Description: the tile of tw x th twips at tx, ty in cw x ch pixels: the
*              pixels that lie wholly outside every one of the n pages rect
*              made transparent. A slide is one page: the slide's own size
*              (WF_TILE).
*
* Parameters:
*
*       Parameter                 Datatype                  const/volatile  Input/Output/Both
*       const int32_t (*rect)[4]  const int32_t (*rect)[4]  -               IN
*       n                         unsigned                  -               IN
*       pixels                    dsc64$descriptor *        -               IN/OUT
*       cw                        int                       -               IN
*       ch                        int                       -               IN
*       tx                        int                       -               IN
*       ty                        int                       -               IN
*       tw                        int                       -               IN
*       th                        int                       -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void outside_clear(const int32_t (*rect)[4], unsigned n, struct dsc64$descriptor *pixels, int cw, int ch, int tx,
                          int ty, int tw, int th)
{
    DSC64_IN(pixels);
    unsigned char *px = (unsigned char *) pixels->dsc64$pq_pointer;
    unsigned p = 0;
    int row, from, to;
    if (!n || cw <= 0 || ch <= 0) return;
    /* the rows and columns below are computed from cw and ch: they must lie
     * inside the block, whose size the descriptor says */
    if (!px || (uint64_t) cw * (uint64_t) ch * 4u > pixels->dsc64$q_length) return;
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

/*
* Function: cb_int
*
* Description: a decimal integer out of a callback's payload ("x, y, w, h"),
*              from offset *at on, which is moved past it. The payload is
*              passed as its descriptor and read against its length - the
*              cursor is an offset into it, not a pointer that could be moved
*              past its end. A number of more digits than an int holds stays at
*              999999999: no position LibreOffice reports comes near it, and a
*              longer row of digits is no reason to overflow.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       pay        dsc64$descriptor *  const           IN
*       at         size_t *            -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pay is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Saturates instead of overflowing
*
* Copyright: (C) Bruli, 2026
*
*/
static int cb_int(const struct dsc64$descriptor *pay, size_t *at)
{
    DSC64_IN(pay);
    const char *s = pay->dsc64$pq_pointer;
    size_t n = s ? (size_t) pay->dsc64$q_length : 0, i = *at;
    int v = 0, neg = 0;
    while (i < n && (s[i] == ' ' || s[i] == ',')) i++;
    if (i < n && s[i] == '-') { neg = 1; i++; }
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        /* signed overflow is undefined in C: the value stops growing
         * before it could happen (the digits are still read past) */
        v = v < 100000000 ? v * 10 + (s[i] - '0') : 999999999;
        i++;
    }
    *at = i;
    return neg ? -v : v;
}

/*
* Function: view_slot
*
* Description: the slot of a view, or NULL; and the opening of one for a view
*              that is about to register (lo_do, LO_VIEW_NEW)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       id         uint32_t  -               IN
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
static view_state *view_slot(uint32_t id)
{
    int i;
    for (i = 0; i < MAX_VIEWS; i++)
        if (g_vs[i].id >= 0 && (uint32_t) g_vs[i].id == id) return &g_vs[i];
    return NULL;
}

/*
* Function: view_open
*
* Description: A view's state before LibreOffice reports anything for it. seq
*              starts at 1, so a page that has seen nothing (it names 0) is
*              told everything on its first poll; every command state starts as
*              "none yet" (NO_STATE), which is not the same as an empty value.
*              Under the lock the callbacks take: they may fire for this view
*              as soon as it is registered.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       slot       void *    -               IN/OUT
*       id         int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: no reading view, no shape selected to begin with
*
* Copyright: (C) Bruli, 2026
*
*/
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
    v->read = 0;
    v->gsel_set = 0;
    v->id = id;
    RECT_UNLOCK();
}

/*
* Function: view_read
*
* Description: 1 if the view v is a reading view's (WF_VIEW_READ), else 0 -
*              also for a view that is not known.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       v          uint32_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       Written for the editing of presentations
*
* Copyright: (C) Bruli, 2026
*
*/
static int view_read(uint32_t v)
{
    view_state *slot = view_slot(v);
    int read;
    if (!slot) return 0;
    RECT_LOCK();
    read = slot->read;
    RECT_UNLOCK();
    return read;
}

/*
* Function: thumb_view
*
* Description: The view that paints the slides of a presentation an editor's
*              view is not on (g_thumb, which says why there is one): made when
*              there is none - the first picture, or the first after a new
*              editor's view was made after it (WF_VIEW). Where LibreOffice
*              makes none, the load-time view paints them, as it did before
*              there was this one; it may deselect an editor's shape (see
*              g_thumb), which is better than no pictures.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       Written for the editing of presentations
*
* Copyright: (C) Bruli, 2026
*
*/
static int thumb_view(lok_office *office, lok_doc *doc)
{
    static const $DESCRIPTOR(k_args, "{}");     /* as an editor's view (edit_loop) */
    lo_call c;
    if (g_thumb >= 0) return g_thumb;
    lo_init(&c, LO_THUMB, office, doc);
    c.text = dsc_zk(&k_args);
    if (lo(&c) && c.view >= 0) g_thumb = c.view;
    return g_thumb >= 0 ? g_thumb : g_view0;
}

/*
* Function: edit_cb
*
* Description: What LibreOffice reports while a document is edited.
*
*              To every view that has a callback: the areas to paint again
*              (type 0, "x, y, w, h" in twips or "EMPTY" for all of it) and the
*              document's new size. They are taken from every view - the one
*              the document was loaded with (data is NULL for it) and the
*              editors' - although each change is then reported once per view:
*              an area that is in the list twice is painted again once all the
*              same, and the size is the same number. Up to 0.30.500 they were
*              taken from the load-time view alone, and on the first Windows
*              server that ran the editor that view was told nothing: text that
*              was typed was in the document and on no page. (Why it is told
*              nothing there is not known; that it costs nothing to listen to
*              all views is.)
*
*              To a view about itself: its cursor, its selection, the states of
*              the commands. Those go into the view's slot.
*
*              A payload is LibreOffice's text and is read as that: numbers are
*              taken digit by digit until something else comes, a state's name
*              is looked up in the list of the ones the page shows, and its
*              value is cut where the slot ends.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       int       -               IN
*       payload    char *    const           IN
*       data       void *    -               IN/OUT
*
* Side effects: Changes g_all, g_cb_seen, g_doc_h, g_doc_w, g_nrect, g_rect,
*               g_rect_part, g_rect_who, g_save_done, g_save_ok and
*               g_slide_chg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: each area's slide and count, the selected shape
*
* Copyright: (C) Bruli, 2026
*
*/
static void edit_cb(int type, const char *payload, void *data)
{
    view_state *v = (view_state *) data;
    /* The payload is LibreOffice's C string. It gets its descriptor here,
     * at the door (measured once), and is read below through it: numbers by
     * cb_int at the offset "at", pieces as views (dsc64_text), single
     * characters by index against its length. */
    struct dsc64$descriptor pay;
    const char *p;                  /* its bytes, for the loops of this function */
    size_t len, at = 0;
    char first;                     /* its first character; 0 if it is empty */
    int x = 0, y = 0, w = 0, h = 0, whole;
    dsc64_from_z(&pay, payload);
    p = pay.dsc64$pq_pointer;
    len = (size_t) pay.dsc64$q_length;
    first = len ? p[0] : 0;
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
        static const $DESCRIPTOR(k_saveas_cmd, ".uno:SaveAs");
        if (len && dsc64_find(&pay, 0, &k_saveas_cmd) != DSC64_NONE) {
            int ok = !uno_failed(&pay);
            RECT_LOCK();
            g_save_ok = ok;
            g_save_done = 1;
            RECT_UNLOCK();
        }
        return;
    }
    switch (type) {
    case LOKCB_INVALIDATE_TILES: {
        int part = -1;
        /* A presentation's areas are taken from the editors' views alone.
         * The load-time view and the view of the slides' pictures (g_thumb)
         * are moved from slide to slide by the painting of those pictures,
         * and what they report of that is no change; every change an
         * editor makes is reported to the editor's own view - and to every
         * other view on that slide (seen with 24.2). */
        int slides = __atomic_load_n(&g_cb_kind, __ATOMIC_ACQUIRE) == WF_KIND_SLIDES;
        if (slides && !v) return;
        /* parse outside the lock: the payload belongs to this call only.
         * "x, y, w, h" - and after them the slide and the mode where
         * LibreOffice names the part (a presentation's, LO_EDIT_BEGIN):
         * "x, y, w, h, part, mode", "EMPTY, part, mode" */
        whole = !payload || first == 'E';
        if (whole) at = len >= 5 ? 5u : len;      /* past "EMPTY" */
        else { x = cb_int(&pay, &at); y = cb_int(&pay, &at); w = cb_int(&pay, &at); h = cb_int(&pay, &at); }
        if (slides) {
            while (at < len && (p[at] == ' ' || p[at] == ',')) at++;
            if (at < len && p[at] >= '0' && p[at] <= '9') part = cb_int(&pay, &at);
        }
        RECT_LOCK();
        if (part >= 0 && part < (int) WF_PARTS_MAX) g_slide_chg[part]++;
        if (slides && part >= 0 && whole && g_nrect < MAX_RECT) {
            /* all of one slide: an area as large as it - not the whole
             * document, which is every slide (WF_SYNC) */
            g_rect[g_nrect][0] = 0; g_rect[g_nrect][1] = 0;
            g_rect[g_nrect][2] = (int) g_doc_w; g_rect[g_nrect][3] = (int) g_doc_h;
            g_rect_who[g_nrect] = v;
            g_rect_part[g_nrect] = part;
            g_nrect++;
        } else if (whole || g_all || g_nrect >= MAX_RECT) {
            g_all = 1;                            /* whole document, or too many: repaint all */
        } else {
            g_rect[g_nrect][0] = x; g_rect[g_nrect][1] = y;
            g_rect[g_nrect][2] = w; g_rect[g_nrect][3] = h;
            g_rect_who[g_nrect] = v;
            g_rect_part[g_nrect] = part;
            g_nrect++;
        }
        RECT_UNLOCK();
        break;
    }
    case LOKCB_DOC_SIZE:
        /* a spreadsheet says "" after a cell was cleared: nothing to take */
        w = cb_int(&pay, &at); h = cb_int(&pay, &at);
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
        int hidden = first == 'E';
        if (!v) return;
        if (!hidden) { x = cb_int(&pay, &at); y = cb_int(&pay, &at); w = cb_int(&pay, &at); h = cb_int(&pay, &at); }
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
        size_t n = len, room = type == LOKCB_CELL_FORMULA ? WF_FX_MAX : WF_ADDR_MAX;
        int cut = n > room;
        if (!v) return;
        if (cut) {
            n = room;
            while (n && ((unsigned char) p[n] & 0xC0) == 0x80) n--;
        }
        RECT_LOCK();
        if (type == LOKCB_CELL_FORMULA) {
            /* n is at most the payload's length and at most the room */
            dsc64_get(v->fx, n, &pay, 0);
            v->fx_len = (unsigned short) n;
            v->fx_cut = cut;
        } else {
            dsc64_get(v->addr, n, &pay, 0);
            v->addr_len = (unsigned short) n;
        }
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    case LOKCB_CURSOR:
        if (!v) return;
        x = cb_int(&pay, &at); y = cb_int(&pay, &at); w = cb_int(&pay, &at); h = cb_int(&pay, &at);
        RECT_LOCK();
        v->cur[0] = x; v->cur[1] = y; v->cur[2] = w; v->cur[3] = h;
        v->cur_set = 1;
        v->seq++;
        RECT_UNLOCK();
        break;
    case LOKCB_GRAPHIC_SELECTION:
        /* "x, y, w, h, angle, {...}" - the frame of the selected shape,
         * also while its text is edited - or "EMPTY". The angle and the
         * handles that follow are LibreOffice's own client's; the page
         * draws the frame and its handles where they are on every shape */
        if (!v) return;
        if (first != 'E') { x = cb_int(&pay, &at); y = cb_int(&pay, &at); w = cb_int(&pay, &at); h = cb_int(&pay, &at); }
        RECT_LOCK();
        v->gsel_set = first != 'E' && len > 0;
        if (v->gsel_set) { v->gsel[0] = x; v->gsel[1] = y; v->gsel[2] = w; v->gsel[3] = h; }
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
        v->cur_hidden = first != 't';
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
            while (at < len && (p[at] == ' ' || p[at] == ';')) at++;
            if (at >= len || ((p[at] < '0' || p[at] > '9') && p[at] != '-')) break;
            v->sel[n][0] = cb_int(&pay, &at); v->sel[n][1] = cb_int(&pay, &at);
            v->sel[n][2] = cb_int(&pay, &at); v->sel[n][3] = cb_int(&pay, &at);
            n++;
        }
        v->nsel = n;
        v->seq++;
        RECT_UNLOCK();
        break;
    }
    case LOKCB_STATE: {
        static const $DESCRIPTOR(uno, ".uno:");
        struct dsc$descriptor head, name;
        struct dsc64$descriptor value;
        size_t k = uno.dsc$w_length, eq, n = len, vn;
        int idx;
        if (!v) return;
        /* the payload must BEGIN with ".uno:": its first bytes, as a string
         * of the constant's length, are the constant (a shorter payload
         * gives a shorter view, which is not equal) */
        dsc64_text(&head, &pay, 0, k);
        if (str$compare_eql(&head, &uno) != 0) return;     /* the JSON form: none of ours */
        for (eq = k; eq < n && p[eq] != '='; eq++) {}
        if (eq == n || !$VMS_STATUS_SUCCESS(dsc64_text(&name, &pay, k, eq - k))) return;
        idx = wf_state_index(&name);
        if (idx < 0) return;
        vn = n - eq - 1;
        if (vn > WF_STATE_VALUE_MAX) vn = WF_STATE_VALUE_MAX;
        /* the value as a part of the payload, copied into the slot with the
         * slot's size as the bound (dsc64_get) */
        dsc64_part(&value, &pay, eq + 1, vn);
        RECT_LOCK();
        dsc64_get(v->sval[idx], vn, &value, 0);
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
/*
* Function: settle
*
* Description: Waits, after input, until LibreOffice's callbacks have come to
*              rest: while callbacks keep arriving, until none came for
*              SETTLE_QUIET_MS; if none comes at all, SETTLE_FIRST_MS; never
*              longer than wait_ms. Nothing if no input was marked.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       wait_ms    unsigned  -               IN
*
* Side effects: Changes g_cb_marked.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
/*
* Function: style_names
*
* Description: Appends the paragraph style names of LibreOffice's answer (the
*              "ParagraphStyles" list of getCommandValues) to out, one per
*              line; names longer than 100 bytes are passed over, and the list
*              stops at STYLES_MAX bytes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       answer     dsc64$descriptor *  const           IN
*       out        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if answer or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void style_names(const struct dsc64$descriptor *answer, struct dsc$descriptor *out)
{
    DSC64_IN(answer);
    DSC_IN(out);
    static const $DESCRIPTOR(key, "\"ParagraphStyles\"");
    static const $DESCRIPTOR(k_eol, "\n");
    /* the bytes of LibreOffice's answer (getCommandValues), read in this
     * function only, with every index checked against n */
    const char *json = answer->dsc64$pq_pointer;
    size_t n = json ? (size_t) answer->dsc64$q_length : 0, i;
    uint64_t at = dsc64_find(answer, 0, &key);
    if (at == DSC64_NONE) return;
    for (i = (size_t) at + key.dsc$w_length; i < n && json[i] != '['; i++)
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

/*
* Function: hdr_skip
*
* Description: One list of a spreadsheet's headers out of LibreOffice's answer
*              to ".uno:ViewRowColumnHeaders?x=..&y=..&width=..&height=.." -
*
*                { "commandName": ".uno:ViewRowColumnHeaders",
*                  "rows": [ { "text": 6, "size": 66, "groupLevels": 0 },
*                            { "text": "7", "size": 77 }, { "text": "8", "size": 88 }, ... ],
*                  "columns": [ ... ] }
*
*              (LibreOffice 24.2): the first entry of a list has a number for
*              its text
*              - the index of the first column or row in the area - and where that one
*              begins; every further entry is a label and where that one ends,
*              in pixels of the view's zoom. Appended to b as wframe.h has it
*              (WF_HEADERS): u32 first, i32 start, u32 n, n * (str label, i32
*              end), with at most WF_HDR_MAX entries and labels of at most
*              WF_HDR_LABEL_MAX bytes - longer ones are cut, a label is "XFD"
*              or "1048576". Members other than text and size are passed over,
*              whatever their value. 0 if there is no such list, or it is not
*              made as above.
*
*              Read as style_names reads: a character at a time, with the
*              bounds of the answer checked at each - the answer is
*              LibreOffice's, about a document from outside, and a hand-written
*              reader for this one shape is shorter than the JSON reader of the
*              service (which the worker does not have) would be to use.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       text       dsc64$descriptor *  const           IN
*       i          size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t hdr_skip(const struct dsc64$descriptor *text, size_t i)
{
    DSC64_IN(text);
    const char *s = text->dsc64$pq_pointer;
    size_t n = s ? (size_t) text->dsc64$q_length : 0;
    while (i < n && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t' || s[i] == ',')) i++;
    return i;
}

/*
* Function: header_list
*
* Description: The column or row headers (key: "columns" or "rows") of
*              LibreOffice's answer for the visible area of a sheet, appended
*              to the frame b: a count, then for each header its size and its
*              label. 1, or 0 for an answer that is not of that form (or a
*              frame that failed).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          buf *               -               IN/OUT
*       text       dsc64$descriptor *  const           IN
*       key        dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text or key
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int header_list(buf *b, const struct dsc64$descriptor *text, const struct dsc$descriptor *key)
{
    BLK_IN(b, buf);
    DSC64_IN(text);
    DSC_IN(key);
    /* the answer's bytes, read in this function with every index against n */
    const char *s = text->dsc64$pq_pointer;
    size_t n = s ? (size_t) text->dsc64$q_length : 0, i, at_n = 0;
    uint64_t found = dsc64_find(text, 0, key);
    uint32_t count = 0;
    int first = 1;
    if (found == DSC64_NONE) return 0;
    i = hdr_skip(text, (size_t) found + key->dsc$w_length);
    if (i >= n || s[i] != ':') return 0;
    i = hdr_skip(text, i + 1);
    if (i >= n || s[i] != '[') return 0;
    for (i++;;) {
        char label[WF_HDR_LABEL_MAX];
        size_t llen = 0;
        int have_text = 0, have_size = 0, text_num = 0;
        int64_t num = 0, size = 0;
        i = hdr_skip(text, i);
        if (i >= n) return 0;
        if (s[i] == ']') break;
        if (s[i] != '{') return 0;
        for (i++;;) {
            /* a member: "name": value */
            size_t k0, k1;
            int is_text, is_size;
            i = hdr_skip(text, i);
            if (i >= n) return 0;
            if (s[i] == '}') { i++; break; }
            if (s[i] != '"') return 0;
            for (k0 = ++i; i < n && s[i] != '"'; i++)
                if (s[i] == '\\') i++;
            if (i >= n) return 0;
            k1 = i++;
            is_text = k1 - k0 == 4 && s[k0] == 't' && s[k0 + 1] == 'e' && s[k0 + 2] == 'x' && s[k0 + 3] == 't';
            is_size = k1 - k0 == 4 && s[k0] == 's' && s[k0 + 1] == 'i' && s[k0 + 2] == 'z' && s[k0 + 3] == 'e';
            i = hdr_skip(text, i);
            if (i >= n || s[i] != ':') return 0;
            i = hdr_skip(text, i + 1);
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
            at_n = (size_t) b->d.dsc64$q_length;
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
    {
        unsigned char c4[4];
        struct dsc64$descriptor c4_d;
        c4[0] = (unsigned char) (count >> 24); c4[1] = (unsigned char) (count >> 16);
        c4[2] = (unsigned char) (count >> 8);  c4[3] = (unsigned char) count;
        dsc64_view(&c4_d, c4, sizeof c4);
        /* dsc64_put checks that the four bytes lie inside the buffer */
        return dsc64_put(&b->d, at_n, &c4_d);
    }
}

/* Exactly the bytes a descriptor covers from the service, and exactly those
 * to it - or 0. The frames come through pipes (the worker's standard input
 * and output), and a pipe hands over what is there: a read or a write of
 * fewer bytes than asked is normal and is continued; 0 bytes or an error is
 * the other end gone, which ends the worker. The system's read and write
 * are called directly - a buffered stream of the C library would hold a
 * frame back.
 *
 * Both take the block as its descriptor: the address and the count the
 * system is given are the two halves of one descriptor, and the loop's
 * offset is tested against that descriptor's length. */
#ifdef _WIN32
/*
* Function: read_dx
*
* Description: Fills the block into describes from the standard input (the
*              frames from the service): all of it, reads of at most 1 GiB at a
*              time. 1, or 0 when the service is gone.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       into       dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if into is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_dx(struct dsc64$descriptor *into)
{
    DSC64_IN(into);
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    uint64_t n = into->dsc64$q_length, got = 0;
    while (got < n) {
        DWORD k = 0;
        /* a pipe read is asked for at most 1 GiB at a time: the count is a
         * DWORD */
        DWORD ask = n - got > 0x40000000u ? 0x40000000u : (DWORD) (n - got);
        if (!ReadFile(h, into->dsc64$pq_pointer + got, ask, &k, NULL) || k == 0) return 0;
        got += k;
    }
    return 1;
}
/*
* Function: write_dx
*
* Description: Writes the block data describes to the standard output (the
*              frames to the service): all of it, writes of at most 1 GiB at a
*              time. 1, or 0 when the service is gone.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Writes files, pipes or devices (WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_dx(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    uint64_t n = data->dsc64$q_length, put = 0;
    while (put < n) {
        DWORD k = 0;
        DWORD ask = n - put > 0x40000000u ? 0x40000000u : (DWORD) (n - put);
        if (!WriteFile(h, data->dsc64$pq_pointer + put, ask, &k, NULL) || k == 0) return 0;
        put += k;
    }
    return 1;
}
#else
/*
* Function: read_dx
*
* Description: Fills the block into describes from the standard input (the
*              frames from the service): all of it. 1, or 0 when the service is
*              gone.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       into       dsc64$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if into is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_dx(struct dsc64$descriptor *into)
{
    DSC64_IN(into);
    uint64_t n = into->dsc64$q_length, got = 0;
    while (got < n) {
        ssize_t k = read(0, into->dsc64$pq_pointer + got, (size_t) (n - got));
        if (k <= 0) return 0;
        got += (uint64_t) k;
    }
    return 1;
}
/*
* Function: write_dx
*
* Description: Writes the block data describes to the standard output (the
*              frames to the service): all of it. 1, or 0 when the service is
*              gone.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Writes files, pipes or devices (write).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_dx(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    uint64_t n = data->dsc64$q_length, put = 0;
    while (put < n) {
        ssize_t k = write(1, data->dsc64$pq_pointer + put, (size_t) (n - put));
        if (k <= 0) return 0;
        put += (uint64_t) k;
    }
    return 1;
}
#endif

/*
* Function: frame_read_bulk
*
* Description: One frame: u32 length (type + payload), then the bytes. The
*              payload is read into a 64-bit string of exactly its length,
*              allocated with LIB$GET_VM_64 in the frame's zone (dsc64_get1):
*              vmsrt's guards stand around it, and the zone's reset before the
*              next frame gives it back - it is not freed one by one
*              (edit_loop). A frame without payload leaves payload empty.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       zone       unsigned int        -               IN
*       type       unsigned char *     -               IN/OUT
*       payload    dsc64$descriptor *  -               OUT
*       max        size_t              -               IN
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
static int frame_read_bulk(unsigned int zone, unsigned char *type, struct dsc64$descriptor *payload, size_t max)
{
    unsigned char len4[4];
    struct dsc64$descriptor part;
    uint32_t len;
    dsc64_init(payload);
    dsc64_view(&part, len4, sizeof len4);
    if (!read_dx(&part)) return 0;
    len = ((uint32_t) len4[0] << 24) | ((uint32_t) len4[1] << 16) | ((uint32_t) len4[2] << 8) | len4[3];
    if (len < 1 || len - 1 > max) return 0;
    dsc64_view(&part, type, 1);
    if (!read_dx(&part)) return 0;
    len--;
    if (!len) return 1;
    if (!$VMS_STATUS_SUCCESS(dsc64_get1(payload, len, zone))) return 0;
    return read_dx(payload);
}

/*
* Function: frame_write
*
* Description: one frame to the service: the length big-endian and byte by
*              byte, then the payload as it is - two writes, the payload is not
*              copied
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       payload    buf *     const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if payload is
*               not a valid buf.
*               Through write_dx: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int frame_write(const buf *payload)
{
    BLK_IN(payload, buf);
    unsigned char len4[4];
    struct dsc64$descriptor head;
    uint32_t len = (uint32_t) payload->d.dsc64$q_length;
    len4[0] = (unsigned char) (len >> 24); len4[1] = (unsigned char) (len >> 16);
    len4[2] = (unsigned char) (len >> 8);  len4[3] = (unsigned char) len;
    dsc64_view(&head, len4, sizeof len4);
    return write_dx(&head) && write_dx(&payload->d);
}

/*
* Function: reply_simple
*
* Description: Sends the service a reply frame that is only the one-byte type.
*              1 if it was written, else 0.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       zone       unsigned int   -               IN
*       type       unsigned char  -               IN
*
* Side effects: Through frame_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/* the reasons a frame is answered with WF_ERR (reply_err) */
static const $DESCRIPTOR(e_bad_tile, "bad tile");
static const $DESCRIPTOR(e_client_memory, "client memory");
static const $DESCRIPTOR(e_client_refused, "client refused");
static const $DESCRIPTOR(e_command_refused, "command refused");
static const $DESCRIPTOR(e_key_refused, "key refused");
static const $DESCRIPTOR(e_mouse_event_refused, "mouse event refused");
static const $DESCRIPTOR(e_no_headers, "no headers");
static const $DESCRIPTOR(e_no_such_slide, "no such slide");
static const $DESCRIPTOR(e_no_view, "no view");
static const $DESCRIPTOR(e_pages, "pages");
static const $DESCRIPTOR(e_paste_memory, "paste memory");
static const $DESCRIPTOR(e_paste_refused, "paste refused");
static const $DESCRIPTOR(e_selection_refused, "selection refused");
static const $DESCRIPTOR(e_sheet_name, "sheet name");
static const $DESCRIPTOR(e_tile_memory, "tile memory");
static const $DESCRIPTOR(e_too_many_views, "too many views");
static const $DESCRIPTOR(e_unknown_frame, "unknown frame");
static const $DESCRIPTOR(e_unknown_view, "unknown view");

/*
* Function: reply_err
*
* Description: WF_ERR and why, in a few words for the service's log. The
*              reasons are the e_* constants above: strings like every other,
*              so none is measured at run time and none can be handed over
*              without its length.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*               Through frame_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int reply_err(unsigned int zone, const struct dsc$descriptor *msg)
{
    DSC_IN(msg);
    buf b;
    int ok;
    buf_init(&b, zone, 1024);
    wf_u8(&b, WF_ERR);
    wf_str(&b, msg);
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

/*
* Function: save_args
*
* Description: the JSON arguments of .uno:SaveAs, NUL-terminated. The URL comes
*              from file_url, which percent-encodes everything but
*              [A-Za-z0-9-._~/:], and the filter names are our own constants
*              (wframe.c), so neither can contain a quote or backslash and no
*              JSON escaping is needed. Overwrite: the save file
*              (<jobdir>/out.<ext>, app.c) is the same for every save of the
*              document, and the barrier in WF_SAVE writes it twice. SaveTo:
*              store a copy ("save to"), so the open document stays bound to
*              its original file.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       url        dsc$descriptor *  const           IN
*       filter     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out, url or
*               filter are not a valid descriptor.
*               Changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int save_args(struct dsc$descriptor *out, const struct dsc$descriptor *url,
                     const struct dsc$descriptor *filter)
{
    DSC_IN(out);
    DSC_IN(url);
    DSC_IN(filter);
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
/*
* Function: save_view
*
* Description: The view a save is made in: the first view the service has open,
*              or the first view of the document when it has none.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int save_view(void)
{
    int k;
    for (k = 0; k < MAX_VIEWS; k++)
        if (g_vs[k].id >= 0) return g_vs[k].id;
    return g_view0;
}

/*
* Function: uno_save
*
* Description: Saves the document with .uno:SaveAs and the arguments args
*              (save_args), asking LibreOffice to tell when it is done, and
*              waits for that for at most SAVE_NOTIFY_MS. SAVE_DONE,
*              SAVE_REFUSED when LibreOffice said it failed, SAVE_SILENT when
*              it said nothing in time.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       doc        lok_doc *         -               IN/OUT
*       args       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if args is not
*               a valid descriptor.
*               Changes g_save_done and g_save_ok.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int uno_save(lok_doc *doc, const struct dsc$descriptor *args)
{
    DSC_IN(args);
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
    c.text = dsc_zk(&k_saveas);
    c.more = dsc_z(args);                         /* save_args ends it in dsc_nul */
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

/*
* Function: direct_save
*
* Description: The save without the dispatcher: LibreOfficeKit's own saveAs,
*              which stores a copy (storeToURL; the open document stays bound
*              to its file) and answers when it is done - the call the
*              conversions make. It is made where LibreOffice is not heard to
*              tell the end of a dispatched save (SAVE_NOTIFY_MS).
*
*              The dispatcher was chosen for its order (WF_SAVE): a dispatched
*              save is queued behind the keys posted before it, a direct one
*              runs at once. On Windows a direct save is queued too: every call
*              into LibreOffice is a message to its main thread (lo, "where the
*              calls into LibreOffice are made"), and a posted key is one as
*              well (a user event of LibreOffice's), in the same queue, taken
*              in the order they were posted. The pause before it (SETTLE_MS)
*              is for Writer's flush of typed characters, as in WF_SAVE. The
*              format is the file's extension (docx, docm, odt), which saveAs
*              maps to the filter itself, as wf_save_filter does.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       url        dsc$descriptor *  const           IN
*       fmt        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if url or fmt
*               are not a valid descriptor.
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int direct_save(lok_office *office, lok_doc *doc, const struct dsc$descriptor *url,
                       const struct dsc$descriptor *fmt)
{
    DSC_IN(url);
    DSC_IN(fmt);
    $DESCRIPTOR_D(zurl);
    $DESCRIPTOR_D(zfmt);
    lo_call c;
    int ok = 0;
    if (with_nul(&zurl, url) && with_nul(&zfmt, fmt)) {
        if (g_input_pending) sleep_ms(SETTLE_MS);
        lo_init(&c, LO_SAVE, office, doc);
        c.text = dsc_z(&zurl);
        c.more = dsc_z(&zfmt);
        ok = lo(&c);
    }
    str$free1_dx(&zurl);
    str$free1_dx(&zfmt);
    return ok;
}

/*
* Function: edit_loop
*
* Description: The editing worker's loop: opens the document for rendering,
*              then reads one frame of the service after the other (wframe.h)
*              and answers each - load, views, tiles, text selection, keys,
*              mouse, commands, save, sync, lists, pages, selection, paste, the
*              visible area of a sheet, quit - with the frame memory in the
*              zone zone, reset before each frame. Returns 0 when the service
*              is gone, asks it to quit, or an answer cannot be written.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       zone       unsigned int  -               IN
*
* Side effects: Changes dsc_nul, g_all, g_doc_h, g_doc_w, g_drawn,
*               g_input_pending, g_kind, g_nrect, g_nviews, g_part_name_len,
*               g_parts, g_save_direct, g_test_nosheet, g_thumb, g_view0,
*               g_views and g_vs.
*               Through direct_save, frame_write, input_mark, pages_take,
*               reply_err, reply_simple and 5 more: changes g_cb_mark,
*               g_cb_marked, g_nprect, g_prect, g_prect_h, g_prect_w,
*               g_save_done and g_save_ok; writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: pictures' view, slides, slide to go to, last slide kept
*   2026-12-12  Bruli       Claude       A pixel channel no longer hides the frame buffer b (check_dsc, control blocks)
*
* Copyright: (C) Bruli, 2026
*
*/
static int edit_loop(lok_office *office, lok_doc *doc, unsigned int zone)
{
    static const $DESCRIPTOR(k_render_args, "{}");
    static const $DESCRIPTOR(k_delpage, ".uno:DeletePage");
    static const $DESCRIPTOR(k_newpage, ".uno:InsertPage");
    static const $DESCRIPTOR(k_duppage, ".uno:DuplicatePage");
    /* the options of a reading view's view: no online spelling (WF_VIEW) */
    static const $DESCRIPTOR(k_read_args, "{\".uno:SpellOnline\":{\"type\":\"boolean\",\"value\":\"false\"}}");
    lo_call c;
    long dw, dh;
    int k;
    for (k = 0; k < MAX_VIEWS; k++) g_vs[k].id = -1;
    lo_init(&c, LO_EDIT_BEGIN, office, doc);
    c.text = dsc_zk(&k_render_args);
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
        struct dsc64$descriptor name;
        size_t n;
        dsc64_from_z(&name, said);
        n = (size_t) name.dsc64$q_length;
        if (n > sizeof g_part_name) {
            n = sizeof g_part_name;
            while (n && ((unsigned char) said[n] & 0xC0) == 0x80) n--;
        }
        /* n is at most the name's length and at most the array's size */
        dsc64_get(g_part_name, n, &name, 0);
        g_part_name_len = n;
        lo_init(&c, LO_FREE, office, doc);
        c.text = said;
        lo(&c);
    }
    if (g_kind == WF_KIND_SHEET || g_kind == WF_KIND_SLIDES) g_drawn = sheet_drawn(office, doc, g_view0);
    for (;;) {
        unsigned char type = 0;
        struct dsc64$descriptor pl;     /* the frame's payload: zone memory */
        wfrd r;
        /* Everything a request allocates - its payload, a tile, the reply -
         * lives in this zone until the reply has been written, and one
         * reset gives all of it back. No path through the switch below can
         * forget a block that way. One did: the tile buffer was never
         * freed, 262 KB for every tile of every repaint, until the job's
         * memory limit ended the worker and with it the session of
         * everybody editing the document. Nothing else uses the zone. */
        lib$reset_vm_zone(&zone);
        if (!frame_read_bulk(zone, &type, &pl, 64u * 1024u * 1024u)) return 0;
        wf_read_init(&r, &pl);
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
            if (g_nviews == MAX_VIEWS || !slot) { if (!reply_err(zone, &e_too_many_views)) return 0; break; }
            /* The view of a presentation's pictures has to be the last one
             * made (g_thumb): it is closed before the new view is made, and
             * made again when the next picture is painted (thumb_view) */
            if (g_thumb >= 0) {
                lo_init(&c, LO_VIEW_END, office, doc);
                c.view = g_thumb;
                lo(&c);
                g_thumb = -1;
            }
            lo_init(&c, LO_VIEW_NEW, office, doc);
            /* From 0.30.620 a byte may come with it: WF_VIEW_READ, a view of
             * the reading view, which underlines no word it cannot spell -
             * a reader can correct none (wframe.h) */
            c.text = pl.dsc64$q_length >= 1 && (pl.dsc64$pq_pointer[0] & WF_VIEW_READ) ? dsc_zk(&k_read_args) : dsc_zk(&k_render_args);
            c.slot = slot;
            if (!lo(&c)) { if (!reply_err(zone, &e_no_view)) return 0; break; }
            id = c.view;
            RECT_LOCK();
            slot->read = pl.dsc64$q_length >= 1 && (pl.dsc64$pq_pointer[0] & WF_VIEW_READ);
            RECT_UNLOCK();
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
            /* the tile's pixels: a 64-bit string of px bytes from
             * LIB$GET_VM_64 in the frame's zone (given back by the zone's
             * reset), passed on as its descriptor; buf0 is its address for
             * the pixel loops of this case, which run to px */
            struct dsc64$descriptor pixels;
            unsigned char *buf0;
            buf b;
            int alt = -1;
            /* the service has checked the request; checked again here,
             * so that nothing else that could write to this pipe gets
             * values to LibreOffice that no page would send (wframe.h) */
            if (!wf_ok(&r) || tx < 0 || ty < 0 || tw < 0 || th < 0 ||
                !wf_tile_ok((uint64_t) tx, (uint64_t) ty, (uint64_t) tw, (uint64_t) th, cw, ch)) {
                reply_err(zone, &e_bad_tile);
                break;
            }
            if (!view_known(view)) { reply_err(zone, &e_unknown_view); break; }
            /* a presentation's slide, one of those there are; in the
             * other documents the part is not used (one view, one part) */
            if (g_kind == WF_KIND_SLIDES && part >= g_parts) { reply_err(zone, &e_no_such_slide); break; }
            dsc64_init(&pixels);
            if (!px || !$VMS_STATUS_SUCCESS(dsc64_get1(&pixels, px, zone))) { reply_err(zone, &e_tile_memory); break; }
            buf0 = (unsigned char *) pixels.dsc64$pq_pointer;
            /* an editor's slide, or the picture of one: the view for the
             * pictures (thumb_view) is made first, outside the call that
             * paints; a reading view's view paints every slide itself */
            if (g_kind == WF_KIND_SLIDES && !view_read(view)) alt = thumb_view(office, doc);
            lo_init(&c, LO_TILE, office, doc);
            c.view = (int) view;
            c.data = &pixels;
            c.n[0] = (int) cw; c.n[1] = (int) ch;
            c.n[2] = tx; c.n[3] = ty; c.n[4] = tw; c.n[5] = th;
            if (g_kind == WF_KIND_SLIDES) c.part = (int) part;
            c.alt = alt;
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
                    outside_clear((const int32_t (*)[4]) g_prect, g_nprect, &pixels, (int) cw, (int) ch, tx, ty, tw, th);
                } else {
                    /* a slide is a page of its own size, at 0,0 */
                    static int32_t slide[1][4];
                    slide[0][0] = 0; slide[0][1] = 0;
                    slide[0][2] = (int32_t) dw; slide[0][3] = (int32_t) dh;
                    outside_clear((const int32_t (*)[4]) slide, 1, &pixels, (int) cw, (int) ch, tx, ty, tw, th);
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
                    /* the channels by their own names: "b" is the frame's
                     * buffer of this case, which a channel named so hid */
                    unsigned bl = buf0[i], g = buf0[i + 1], rr = buf0[i + 2], a = buf0[i + 3];
                    if (a != 0 && a != 255) {
                        rr = (rr * 255 + a / 2) / a; if (rr > 255) rr = 255;
                        g = (g * 255 + a / 2) / a;   if (g > 255) g = 255;
                        bl = (bl * 255 + a / 2) / a; if (bl > 255) bl = 255;
                    }
                    buf0[i] = (unsigned char) rr; buf0[i + 1] = (unsigned char) g; buf0[i + 2] = (unsigned char) bl;
                }
            }
            buf_init(&b, zone, px + 16);
            wf_u8(&b, WF_TILEDATA);
            wf_u32(&b, cw);
            wf_u32(&b, ch);
            wf_bytes(&b, &pixels);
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
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, &e_unknown_view)) return 0; break; }
            if (x < 0 || y < 0 || !wf_textsel_ok(what, (uint64_t) x, (uint64_t) y)) {
                if (!reply_err(zone, &e_selection_refused)) return 0;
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
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, &e_unknown_view)) return 0; break; }
            if (cc < 0 || kc < 0 || !wf_key_ok(g_kind, kt, (uint64_t) cc, (uint64_t) kc)) {
                if (!reply_err(zone, &e_key_refused)) return 0;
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
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, &e_unknown_view)) return 0; break; }
            if (x < 0 || y < 0 || cnt < 0 || btn < 0 || mod < 0 ||
                !wf_mouse_ok(mt, (uint64_t) x, (uint64_t) y, (uint64_t) cnt, (uint64_t) btn, (uint64_t) mod)) {
                if (!reply_err(zone, &e_mouse_event_refused)) return 0;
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
                if (!reply_err(zone, &e_command_refused)) return 0;
                break;
            }
            /* A presentation keeps a slide: the last one is not deleted.
             * LibreOffice itself refuses that (its command is disabled with
             * one slide left); the worker does not count on it - a
             * presentation without slides is one the service would no longer
             * open (app.c, doc_start). Taken, and nothing done. */
            if (g_kind == WF_KIND_SLIDES && str$compare_eql(&cmd, &k_delpage) == 0) {
                (void) sheets_take(office, doc, view);
                if (g_sheets.n <= 1) {
                    if (!reply_simple(zone, WF_ACK)) return 0;
                    break;
                }
            }
            /* ... and does not grow beyond what the page is told of
             * (WF_PARTS_MAX, wframe.h): a new or a duplicated slide is not
             * made there - the service would no longer open the
             * presentation for editing either (app.c, doc_start). Taken, and
             * nothing done. (sheets_take says none at all beyond it.) */
            if (g_kind == WF_KIND_SLIDES &&
                (str$compare_eql(&cmd, &k_newpage) == 0 || str$compare_eql(&cmd, &k_duppage) == 0)) {
                (void) sheets_take(office, doc, view);
                if (g_sheets.n == 0 || g_sheets.n >= WF_PARTS_MAX) {
                    if (!reply_simple(zone, WF_ACK)) return 0;
                    break;
                }
            }
            {
                $DESCRIPTOR_D(z);
                if ($VMS_STATUS_SUCCESS(str$concat(&z, &cmd, &dsc_nul, DSC_END))) {
                    input_mark();
                    lo_init(&c, LO_UNO, office, doc);
                    c.view = (int) view;
                    c.text = dsc_z(&z);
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
            int whole, sheet = g_kind == WF_KIND_SHEET, deck;
            long sw, sh;
            uint64_t sheets = 0;
            if (!v) { if (!reply_err(zone, &e_unknown_view)) return 0; break; }
            /* a presentation's editor (a reader's view is told nothing of
             * slides: its page shows them otherwise, web/slides.js) */
            deck = g_kind == WF_KIND_SLIDES && !v->read;
            if (wait) settle(wait > WF_SYNC_WAIT_MAX ? WF_SYNC_WAIT_MAX : wait);
            /* a workbook's sheets, as this view sees them now (wframe.h) -
             * and a presentation's slides, of which there may be more or
             * fewer now: a tile is asked for a slide there is (WF_TILE) */
            if (sheet || deck) sheets = sheets_take(office, doc, view);
            if (deck && g_sheets.n) g_parts = g_sheets.n;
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
                               (size_t) WF_PARTS_MAX * (WF_SHEET_NAME_MAX + 9));
            RECT_LOCK();
            /* a slide whose count of changes moved is a change of the
             * view's state: the page paints its picture again */
            if (deck) sheets = chg_hash(sheets, g_sheets.n);
            if ((sheet || deck) && v->sheets_hash != sheets) {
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
             * own, once it has been told one. A presentation's areas are
             * those of the slide the view is on (rect_mine): the areas of
             * the others are their pictures', whose counts of changes the
             * page is sent below. */
            for (n = 0, i = 0; i < (unsigned) g_nrect; i++) n += rect_mine(i, sheet, deck, v);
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
                    if (!rect_mine(i, sheet, deck, v)) continue;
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
                /* a spreadsheet's cell, a presentation's slides (wframe.h) -
                 * as far as there are some to tell: of more than
                 * WF_PARTS_MAX (sheets_fill takes none of them; New slide
                 * stops before, Undo may go beyond) the page is told
                 * nothing new and keeps the slides it has */
                if (deck && (g_sheets.n == 0 || g_sheets.cur < 0 || (unsigned) g_sheets.cur >= g_sheets.n)) deck = 0;
                wf_u8(&b, sheet ? 1u : deck ? 2u : 0u);
                if (deck) {
                    struct dsc$descriptor t;
                    wf_u8(&b, (unsigned) v->gsel_set);
                    wf_i32(&b, v->gsel[0]); wf_i32(&b, v->gsel[1]); wf_i32(&b, v->gsel[2]); wf_i32(&b, v->gsel[3]);
                    wf_u32(&b, g_sheets.cur >= 0 ? (uint32_t) g_sheets.cur : 0u);
                    wf_u32(&b, g_sheets.n);
                    for (i = 0; i < g_sheets.n; i++) {
                        dsc_view(&t, g_sheets.name[i], g_sheets.len[i]);
                        wf_str(&b, &t);
                        wf_u8(&b, g_sheets.hidden[i]);
                        wf_u32(&b, g_slide_chg[i]);
                    }
                }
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
                (what == WF_ARG_SLIDE ? !wf_arg_ok(g_kind, what, &value)
                                      : !wf_arg_command(g_kind, what, &value, &cmd, &args))) {
                if (!reply_err(zone, &e_command_refused)) return 0;
                break;
            }
            /* A slide to go to (WF_ARG_SLIDE), by its place and its name
             * as a sheet below: gone to only if the slide at that place has
             * that name as this view sees the presentation now - another
             * editor may have added or deleted one meanwhile; the request is
             * then let go, and the page shows the slides as they are with
             * its next poll. Hidden slides are gone to as well: an editor
             * works on them as PowerPoint's does. No command: the view's
             * part is set (LO_SETPART). */
            if (what == WF_ARG_SLIDE) {
                unsigned place = 0;
                struct dsc$descriptor name, have;
                int go;
                (void) wf_sheet_ref(&value, &place, &name);
                (void) sheets_take(office, doc, view);
                go = place < g_sheets.n;
                if (go) {
                    dsc_view(&have, g_sheets.name[place], g_sheets.len[place]);
                    go = str$compare_eql(&have, &name) == 0;
                }
                if (go) {
                    input_mark();
                    lo_init(&c, LO_SETPART, office, doc);
                    c.view = (int) view;
                    c.part = (int) place;
                    lo(&c);
                }
                if (!reply_simple(zone, WF_ACK)) return 0;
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
            c.text = dsc_z(&cmd);
            c.more = dsc_z(&args);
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
                /* the first command added nothing: try again with a
                 * concrete name, then with .uno:Add (see the note on
                 * sheets_grew above) */
                static const $DESCRIPTOR(k_ins, ".uno:Insert");
                static const $DESCRIPTOR(k_add, ".uno:Add");
                static const $DESCRIPTOR(k_name, "{\"Name\":{\"type\":\"string\",\"value\":\"");
                static const $DESCRIPTOR(k_index, "\"},\"Index\":{\"type\":\"long\",\"value\":");
                static const $DESCRIPTOR(k_end_num, "}}");
                static const $DESCRIPTOR(k_end_str, "\"}}");
                $DESCRIPTOR_D(nm);
                $DESCRIPTOR_D(json);
                buf b;
                int grew;
                /* The arguments are built as a string and end in dsc_nul:
                 * postUnoCommand takes C strings. Index is 1-based; `at` is
                 * the 0-based index of the shown sheet the "+" sat on, so
                 * at + 2 is the slot right after it. That is the same Index
                 * wf_arg_command put in the first command (place + 2
                 * there), so a retry never lands the sheet in a different
                 * place than the user asked. The name is "Sheet" and
                 * digits, so it needs no JSON escaping. */
                if (!sheet_new_name(had, &nm) ||
                    !$VMS_STATUS_SUCCESS(str$concat(&json, &k_name, &nm, &k_index, DSC_END)) ||
                    !$VMS_STATUS_SUCCESS(dsc_append_u64(&json, (uint64_t) at + 2u)) ||
                    !$VMS_STATUS_SUCCESS(str$concat(&json, &json, &k_end_num, &dsc_nul, DSC_END))) {
                    str$free1_dx(&nm);
                    str$free1_dx(&json);
                    if (!reply_err(zone, &e_sheet_name)) return 0;
                    break;
                }
                lo_init(&c, LO_UNO, office, doc);
                c.view = (int) view;
                c.text = dsc_zk(&k_ins);
                c.more = dsc_z(&json);              /* ends in dsc_nul (above) */
#ifdef WOPI_TEST_DEAF
                if (!g_test_nosheet)
#endif
                lo(&c);
                grew = sheets_grew(office, doc, view, had);
                if (!grew &&
                    /* .uno:Add takes the name alone and appends the sheet */
                    $VMS_STATUS_SUCCESS(str$concat(&json, &k_name, &nm, &k_end_str, &dsc_nul, DSC_END))) {
                    lo_init(&c, LO_UNO, office, doc);
                    c.view = (int) view;
                    c.text = dsc_zk(&k_add);
                    c.more = dsc_z(&json);
#ifdef WOPI_TEST_DEAF
                    if (!g_test_nosheet)
#endif
                    lo(&c);
                    grew = sheets_grew(office, doc, view, had);
                }
                /* freed once lo() has returned, exactly as cmd and args of
                 * the first command are: postUnoCommand does not keep the
                 * caller's strings */
                str$free1_dx(&nm);
                str$free1_dx(&json);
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
            struct dsc64$descriptor answer;   /* each answer, measured once */
            lo_init(&c, LO_FONTLIST, office, doc);
            c.text = dsc_zk(&k_fonts);
            if (lo(&c)) {
                said = c.said;
                dsc64_from_z(&answer, said);
                fontlist_names(&answer, &fonts);
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            lo_init(&c, LO_FONTLIST, office, doc);
            c.text = dsc_zk(&k_styles);
            if (lo(&c)) {
                said = c.said;
                dsc64_from_z(&answer, said);
                style_names(&answer, &styles);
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
            struct dsc64$descriptor list;   /* it, measured once; empty if none */
            size_t at;
            uint32_t rect[4], pages = 0, i;
            int sent;
            buf b;
            lo_init(&c, LO_PAGES, office, doc);
            if (lo(&c)) said = c.said;
            dsc64_from_z(&list, said);
            at = 0;
            while (pages < WF_PAGES_MAX && wf_page_next(&list, &at, rect)) pages++;
            buf_init(&b, zone, 16u + (size_t) pages * 16u);
            wf_u8(&b, WF_PAGERECTS);
            wf_u32(&b, pages);
            at = 0;
            for (i = 0; i < pages && wf_page_next(&list, &at, rect); i++) {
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
                if (!reply_err(zone, &e_pages)) return 0;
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
            struct dsc64$descriptor sel, head;   /* the text, and what of it is sent */
            size_t n;
            int sent;
            buf b;
            if (!wf_ok(&r) || !view_known(view)) { if (!reply_err(zone, &e_unknown_view)) return 0; break; }
            lo_init(&c, LO_SELTEXT, office, doc);
            c.view = (int) view;
            if (lo(&c)) said = c.said;
            dsc64_from_z(&sel, said);
            n = (size_t) sel.dsc64$q_length;
            if (n > WF_TEXT_MAX) {
                /* not in the middle of a character */
                n = WF_TEXT_MAX;
                while (n && ((unsigned char) said[n] & 0xC0) == 0x80) n--;
            }
            /* the first n bytes of the selection, as a part of it */
            dsc64_part(&head, &sel, 0, n);
            buf_init(&b, zone, n + 16);
            wf_u8(&b, WF_TEXT);
            wf_u32(&b, (uint32_t) n);
            wf_bytes(&b, &head);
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
            struct dsc64$descriptor plain;
            view_state *v;
            int table = 0;
            buf html;
            if (!wf_get_str(&r, &text) || !wf_ok(&r) || !view_known(view) || !wf_paste_ok(&text)) {
                if (!reply_err(zone, &e_paste_refused)) return 0;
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
                if (!reply_err(zone, &e_paste_memory)) return 0;
                break;
            }
            input_mark();
            lo_init(&c, LO_PASTE, office, doc);
            c.view = (int) view;
            /* the data goes to LO_PASTE as a descriptor - the table's
             * buffer, or the text widened to the 64-bit form - and lo_do
             * hands paste() that descriptor's address and length */
            if (table) {
                c.data = &html.d;
            } else {
                dsc64_of(&plain, &text);
                c.data = &plain;
            }
            c.more = table ? dsc_zk(&k_html) : NULL;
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
            static const $DESCRIPTOR(k_rows, "\"rows\"");
            static const $DESCRIPTOR(k_cols, "\"columns\"");
            uint32_t view = wf_get_u32(&r), tpx = wf_get_u32(&r), ttw = wf_get_u32(&r);
            int x = wf_get_i32(&r), y = wf_get_i32(&r), w = wf_get_i32(&r), h = wf_get_i32(&r);
            view_state *v = wf_ok(&r) && view_known(view) ? view_slot(view) : NULL;
            $DESCRIPTOR_D(cmd);
            buf b;
            const char *said;
            struct dsc64$descriptor answer;   /* LibreOffice's answer, measured once */
            int ok;
            uint64_t hx, hy, hw, hh;
            if (!v || g_kind != WF_KIND_SHEET || x < 0 || y < 0 || w < 0 || h < 0 ||
                !wf_client_ok(tpx, ttw, (uint64_t) x, (uint64_t) y, (uint64_t) w, (uint64_t) h)) {
                if (!reply_err(zone, &e_client_refused)) return 0;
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
                if (!reply_err(zone, &e_client_memory)) return 0;
                break;
            }
            lo_init(&c, LO_CLIENT, office, doc);
            c.view = (int) view;
            if (v->zoom_px != tpx || v->zoom_tw != ttw) { c.n[0] = (int) tpx; c.n[1] = (int) ttw; }
            c.n[2] = x; c.n[3] = y; c.n[4] = w; c.n[5] = h;
            c.text = dsc_z(&cmd);
            ok = lo(&c);
            str$free1_dx(&cmd);
            v->zoom_px = tpx;
            v->zoom_tw = ttw;
            said = ok ? c.said : NULL;
            dsc64_from_z(&answer, said);
            buf_init(&b, zone, 0);
            wf_u8(&b, WF_HEADERS);
            ok = said && header_list(&b, &answer, &k_cols) && header_list(&b, &answer, &k_rows);
            if (said) {
                lo_init(&c, LO_FREE, office, doc);
                c.text = said;
                lo(&c);
            }
            if (!ok) {
                buf_free(&b);
                if (!reply_err(zone, &e_no_headers)) return 0;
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
            if (!reply_err(zone, &e_unknown_frame)) return 0;
            break;
        }
    }
}

/*
* Function: warm_open
*
* Description: The document of a warm worker (wframe.h, WF_OPEN): reads the one
*              frame that names it and gives its path into out (class D). The
*              path is taken only if it names a file of the job directory, the
*              directory the profile is in - that directory, one separator, a
*              name without a separator that is neither "." nor "..": the
*              service puts the document there, and a path anywhere else is no
*              document of this worker's, whoever sent it. 0 if no frame comes
*              (the service closed the pipe: a warm worker it does not need any
*              more), if it is another frame, or if it names another file.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       profile    dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile or
*               out are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a warm worker waits for its document
*
* Copyright: (C) Bruli, 2026
*
*/
static int warm_open(unsigned int zone, const struct dsc$descriptor *profile, struct dsc$descriptor *out)
{
    DSC_IN(profile);
    DSC_IN(out);
    static const $DESCRIPTOR(k_seps, "/\\");
    static const $DESCRIPTOR(k_dot, ".");
    static const $DESCRIPTOR(k_dotdot, "..");
    unsigned char type = 0;
    struct dsc64$descriptor pl;
    struct dsc$descriptor path, dir, head, name;
    wfrd r;
    int cut, ok;
    /* the job directory with its separator: the profile up to the last
     * separator of either kind (the service's own: \ on Windows, / in the
     * test build) - dsc_rposition is 1-based, so cut bytes include it. A
     * separator at the very front would make the root the job directory:
     * no profile is there, and cut > 1 refuses it */
    cut = dsc_rposition(profile, '/');
    if (dsc_rposition(profile, '\\') > cut) cut = dsc_rposition(profile, '\\');
    dsc_part(&dir, profile, 0, cut > 0 ? (size_t) cut : 0);
    ok = cut > 1 && frame_read_bulk(zone, &type, &pl, WF_PATH_MAX + 4u) && type == WF_OPEN;
    if (ok) {
        wf_read_init(&r, &pl);
        ok = wf_get_str(&r, &path) && wf_done(&r) && path.dsc$w_length > dir.dsc$w_length;
    }
    if (ok) {
        /* what is left after the directory's length: at least one byte,
         * as checked above */
        dsc_part(&head, &path, 0, dir.dsc$w_length);
        dsc_part(&name, &path, dir.dsc$w_length, (size_t) path.dsc$w_length - dir.dsc$w_length);
        ok = str$compare_eql(&head, &dir) == 0 && str$find_first_in_set(&name, &k_seps) == 0 &&
             str$compare_eql(&name, &k_dot) != 0 && str$compare_eql(&name, &k_dotdot) != 0 &&
             $VMS_STATUS_SUCCESS(str$copy_dx(out, &path));
    }
    return ok;
}

/*
* Function: run_edit
*
* Description: edit mode: lokworker <lodir> <profile> edit <input> - load the
*              document and serve the edit loop. The input is given as a fourth
*              path so the same fetched job file the viewer uses is edited.
*              warm mode, in NULL: lokworker <lodir> <profile> warm - - start
*              LibreOffice first, then wait for the frame that names the
*              document (warm_open), and go on as in edit mode.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lodir      dsc$descriptor *  const           IN
*       profile    dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir,
*               profile or in are not a valid descriptor.
*               Through diag, diag_lo, diag_load, edit_loop, fonts_take,
*               load_lo and 2 more: changes dsc_nul, g_all, g_before,
*               g_cb_mark, g_cb_marked, g_diag, g_doc_h, g_doc_w and 27 more;
*               writes files, pipes or devices; opens or creates files; loads
*               libraries into the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       in NULL: a warm worker - LibreOffice started, the document from WF_OPEN
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_edit(const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                    const struct dsc$descriptor *in)
{
    DSC_IN(lodir);
    DSC_IN(profile);
    DSC_IN_OPT(in);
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
    $DESCRIPTOR_D(opened);
    lo_call c;
    unsigned int zone = 0;
    if (!file_url(&prof_url, profile)) return WX_ARGS;
    if (!with_nul(&zdir, lodir) || !with_nul(&zprof, &prof_url)) return WX_ARGS;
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
    office = hook(dsc_z(&zdir), dsc_z(&zprof));
    if (!office) { diag(&d_init, NULL); return WX_INIT; }
    /* LibreOffice has set its own crash handling while it started: the
     * report of a segmentation fault is set again, so that it is ours */
    dsc_fault_init();
    loop_attach();
    if (!LOK_HAS(office, lok_office_class, documentLoadWithOptions)) { diag_lo(office, &d_old); return WX_OLD_LO; }
    /* A warm worker (in is NULL) has done what takes the time of a start
     * and now waits, unwatched - the wait is the service's, not
     * LibreOffice's - for the frame that names its document (warm_open). */
    if (!in) {
        step(&s_wait, &s_wait_done, 0);
        if (!warm_open(zone, profile, &opened)) { diag(&d_open, NULL); return WX_ARGS; }
        in = &opened;
    }
    if (!file_url(&in_url, in) || !with_nul(&zin, &in_url)) return WX_ARGS;
    step(&s_doc, &s_doc_done, 1);
    lo_init(&c, LO_LOAD, office, NULL);
    c.text = dsc_z(&zin);
    c.more = dsc_zk(&k_batch);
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

/*
* Function: peek
*
* Description: n bytes of this process's memory, without a fault where there is
*              none
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       at         DWORD64   -               IN
*       to         void *    -               IN/OUT
*       n          size_t    -               IN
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

/*
* Function: in_image
*
* Description: is the address in a mapped program file (and not in memory that
*              was allocated and filled at run time)? Asks the kernel, takes no
*              lock.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       at         DWORD64   -               IN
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
static int in_image(DWORD64 at)
{
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery((LPCVOID) (uintptr_t) at, &mbi, sizeof mbi) == sizeof mbi && mbi.Type == MEM_IMAGE;
}

/*
* Function: stack_of
*
* Description: The return addresses of a thread, innermost first: at most max
*              of them, the number is returned. See above for what may be
*              called in here.
*
*              The walk follows the unwind data and nothing else. A function
*              without unwind data is a leaf by the rules of the platform: it
*              has not moved the stack pointer, and its return address is on
*              top of the stack. That is taken at its word in one place only -
*              the innermost frame, inside a program file: a thread that waits
*              is in one of the system call stubs of ntdll or win32u, which are
*              such functions. Code without unwind data anywhere else - further
*              out, or generated at run time (LibreOffice's UNO bridge makes
*              such code) - keeps no rules that could be followed, and a guess
*              would walk on through whatever the stack holds: the walk ends
*              there, and the text shows "?" for the place.
*
*              Two more precautions, because the unwinder reads the stack at
*              the places the registers point to, and a register that holds
*              nonsense is a fault in this thread - the end of a worker that
*              might have finished its conversion. A caller's frame lies above
*              its callee's: a stack pointer that does not move up, or is not
*              aligned, ends the walk before the next step is taken from it.
*              And the walk runs under an exception handler that does nothing
*              but end it: the thread is resumed, and what was found up to
*              there is kept. (The system finds the handler through the unwind
*              data, as the walk finds its frames, and allocates nothing for
*              it. What can fault in here is called, not inlined: the handlers
*              clang makes cover calls.)
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       th         HANDLE      -               IN
*       at         watch_pc *  -               OUT
*       max        unsigned    -               IN
*
* Side effects: Starts, ends or controls processes and jobs (ResumeThread).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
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

/*
* Function: mod_of
*
* Description: The module an address lies in (base 0: none). Asked of the
*              memory manager - an address inside a mapped image belongs to the
*              allocation that begins at the image's base - and not of the
*              loader, whose list of modules is behind a lock that the thread
*              being looked at may hold.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          pe_mod *  -               IN/OUT
*       pc         DWORD64   -               IN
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
static void mod_of(pe_mod *m, DWORD64 pc)
{
    MEMORY_BASIC_INFORMATION mbi;
    DWORD64 base = 0;
    if (VirtualQuery((LPCVOID) (uintptr_t) pc, &mbi, sizeof mbi) == sizeof mbi && mbi.Type == MEM_IMAGE)
        base = (DWORD64) (uintptr_t) mbi.AllocationBase;
    pe_open(m, base);
}

/*
* Function: stack_text
*
* Description: a stack as text, innermost place first.
*
*              With names: "module!function+0x12 < module+0x3456 < ..." for the
*              first WATCH_NAMED places - a function's name where the address
*              is known to be in that function (pe_nearest), otherwise the
*              address within the module, which can be looked up in the symbol
*              files of that LibreOffice or Windows - and for the places
*              further out the modules the stack passes through, each run of
*              addresses in one module named once: who called, down to this
*              program.
*
*              Without names: the modules only, from the first place on.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       at         watch_pc *        const           IN
*       n          unsigned          -               IN
*       named      int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void stack_text(struct dsc$descriptor *out, const watch_pc *at, unsigned n, int named)
{
    DSC_IN(out);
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

/*
* Function: other_threads
*
* Description: the threads of this process other than the main thread and the
*              caller: their ids, at most max; the number found. *listed: 0 if
*              the system did not give the list. Taken before any thread is
*              suspended - the snapshot allocates.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tid        DWORD *   -               OUT
*       max        unsigned  -               IN
*       listed     int *     -               OUT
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

/*
* Function: watch_threads
*
* Description: Where the threads are, in two pieces.
*
*              named: "worker's thread in <stack>; LibreOffice's main loop in
*              <stack>"
*              - the two that matter when a call into LibreOffice does not return: the
*              thread that asked for it and waits, and the thread that makes
*              it. The second is known by the window loop_attach() found. If
*              the calls could not be handed over, the first thread makes them,
*              and the text says so and why.
*
*              others: "9 other threads in <modules>; 2 in <modules>; ...",
*              empty if there are none.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       named      dsc$descriptor *  -               IN/OUT
*       others     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if named or
*               others are not a valid descriptor.
*               Through stack_of: starts, ends or controls processes and jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void watch_threads(struct dsc$descriptor *named, struct dsc$descriptor *others)
{
    DSC_IN(named);
    DSC_IN(others);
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

/*
* Function: win_top
*
* Description: A top-level window: kept if it is this process's, and is shown
*              or has a title. That leaves out the windows nobody ever sees and
*              that say nothing - every thread that uses windows has a few of
*              the system's, and LibreOffice has helpers of its own.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          HWND      -               IN
*       p          LPARAM    -               IN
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

/*
* Function: win_child
*
* Description: EnumChildWindows callback: adds the window h to the list p, up
*              to WATCH_WINDOWS windows; returns FALSE (stop) when the list is
*              full.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          HWND      -               IN
*       p          LPARAM    -               IN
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
static BOOL CALLBACK win_child(HWND h, LPARAM p)
{
    win_list *l = (win_list *) p;
    if (l->n < WATCH_WINDOWS) l->h[l->n++] = h;
    return l->n < WATCH_WINDOWS;
}

/*
* Function: add_w
*
* Description: appends UTF-16 text as UTF-8 (what cannot be converted is left
*              out)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       w          wchar_t *         const           IN
*       n          int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       Own conversion (text.c), lenient; WideCharToMultiByte is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_w(struct dsc$descriptor *out, const wchar_t *w, int n)
{
    DSC_IN(out);
    $DESCRIPTOR_D(u8);
    struct dsc64$descriptor units;
    if (n <= 0) return;
    /* The program's own conversion (text.c, "UTF-8 <-> UTF-16"), lenient:
     * this is text for a report, and a title that was cut in the middle of
     * a surrogate pair still shows what is left of it (U+FFFD for the
     * half), as it did with WideCharToMultiByte. */
    if ($VMS_STATUS_SUCCESS(dsc64_view(&units, w, (size_t) n * sizeof(wchar_t))) &&
        $VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&u8, &units, 1)))
        str$append(out, &u8);
    str$free1_dx(&u8);
}

/*
* Function: watch_windows
*
* Description: Which windows the process has. The ones that are shown: for each
*              its class, its title, and for a dialog the texts inside it -
*              "#32770 "Error" ("The file ..." / "OK")". Then the ones that are
*              not shown but have a title, class and title only: the frame of
*              the document, and whatever LibreOffice has built and not yet
*              shown - on the first server a step hung while a window was on
*              its way to the screen, and which one it was could not be told.
*
*              A window's text is taken with InternalGetWindowText, which reads
*              what the system holds for the window and asks nobody:
*              GetWindowText would send a message to the thread that owns the
*              window, and that thread is the one that hangs.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void watch_windows(struct dsc$descriptor *out)
{
    DSC_IN(out);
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
    HMODULE u = g_w_user32.dsc$w_length ? GetModuleHandleW(WZ(&g_w_user32)) : NULL;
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

/*
* Function: watch_look
*
* Description: One look: the threads, written to the file at once, then the
*              windows. A second look at a step that finds the two named
*              threads where the first look found them says so in a few words:
*              nothing has moved.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       step_no    unsigned  -               IN
*       secs       uint64_t  -               IN
*
* Side effects: Changes g_seen and g_watch_first.
*               Through prog_write, watch_threads: changes dsc_nul and
*               g_before; writes files, pipes or devices; opens or creates
*               files; starts, ends or controls processes and jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: watch_main
*
* Description: The watch thread: once a second it looks at how long the current
*              step has lasted. A step that is watched and has lasted long is
*              looked at (watch_look) - once after WATCH_FIRST_MS and once more
*              after WATCH_SECOND_MS, then no more: two looks show whether the
*              threads moved in between, a third would add nothing. A new step
*              starts the count again. The step's number and time are read
*              under the lock the main thread writes them under.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        LPVOID    -               IN
*
* Side effects: Changes g_watch_first.
*               Through watch_look: changes dsc_nul, g_before and g_seen;
*               writes files, pipes or devices; opens or creates files; starts,
*               ends or controls processes and jobs.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: watch_start
*
* Description: called once, by the worker's thread before it does anything
*              else. Whatever fails here leaves a worker that converts as
*              before and says less.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_exe_base, g_main_thread, g_main_tid, g_w_user32 and
*               g_watch_first.
*               Starts threads (CreateThread).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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
/*
* Function: watch_start
*
* Description: Nothing to do: the watch thread reads the main thread's stack,
*              which is done for x86-64 only; on other machines the worker
*              converts without it and says less about a step that hangs.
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
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void watch_start(void) {}
#endif
#endif

/* the largest section the worker reads. The service refuses a larger
 * document (MaxFileSizeMB) before it fetches it; this is the worker's own
 * bound, should it be handed more than that */
#define ONE_FILE_MAX (1024u * 1024u * 1024u)

/*
* Function: file_get64
*
* Description: Reads the whole file path into the buffer into, a piece at a
*              time (a section is far larger than a 32-bit descriptor holds,
*              and its size is not asked for beforehand: what is read is what
*              counts). 1, or 0 if the file cannot be opened or read, or does
*              not fit into.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       into       buf *             -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if into is not
*               a valid buf.
*               Opens or creates files (CreateFileW, open).
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_get64(const struct dsc$descriptor *path, buf *into)
{
    DSC_IN(path);
    BLK_IN(into, buf);
    static uint8_t part[65536];       /* one piece; the worker reads one file */
    struct dsc64$descriptor v;
#ifdef _WIN32
    $DESCRIPTOR_D(w);
    HANDLE h;
    int ok = 1;
    if (!to_utf16(&w, path)) return 0;
    h = CreateFileW(WZ(&w), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    for (;;) {
        DWORD k = 0;
        if (!ReadFile(h, part, (DWORD) sizeof part, &k, NULL)) { ok = 0; break; }
        if (k == 0) break;
        if (!$VMS_STATUS_SUCCESS(dsc64_view(&v, part, k)) || !buf_append64(into, &v)) { ok = 0; break; }
    }
    CloseHandle(h);
    return ok && !into->failed;
#else
    $DESCRIPTOR_D(z);
    int fd, ok = 1;
    if (!with_nul(&z, path)) return 0;
    fd = open(dsc_z(&z), O_RDONLY | O_CLOEXEC);
    str$free1_dx(&z);
    if (fd < 0) return 0;
    for (;;) {
        ssize_t k = read(fd, part, sizeof part);
        if (k < 0) { ok = 0; break; }
        if (k == 0) break;
        if (!$VMS_STATUS_SUCCESS(dsc64_view(&v, part, (size_t) k)) || !buf_append64(into, &v)) { ok = 0; break; }
    }
    close(fd);
    return ok && !into->failed;
#endif
}

/*
* Function: file_put64
*
* Description: Writes data as the whole content of the file path, made new, in
*              pieces of at most 1 MiB (one call of the system each). 1 only if
*              every byte was written; a file written in part is a failure, and
*              the service then shows no page made of it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or data
*               are not a valid descriptor.
*               Writes files, pipes or devices (WriteFile, write).
*               Opens or creates files (CreateFileW, open).
*               Through with_nul: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_put64(const struct dsc$descriptor *path, const struct dsc64$descriptor *data)
{
    DSC_IN(path);
    DSC64_IN(data);
    const char *p = data->dsc64$pq_pointer;
    uint64_t n = p ? data->dsc64$q_length : 0, off = 0;
#ifdef _WIN32
    $DESCRIPTOR_D(w);
    HANDLE h;
    if (!to_utf16(&w, path)) return 0;
    h = CreateFileW(WZ(&w), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    while (off < n) {
        DWORD k = 0, ask = (DWORD) (n - off > 1048576u ? 1048576u : n - off);
        if (!WriteFile(h, p + off, ask, &k, NULL) || k == 0) break;
        off += k;
    }
    CloseHandle(h);
#else
    $DESCRIPTOR_D(z);
    int fd;
    if (!with_nul(&z, path)) return 0;
    fd = open(dsc_z(&z), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    str$free1_dx(&z);
    if (fd < 0) return 0;
    while (off < n) {
        ssize_t k = write(fd, p + off, (size_t) (n - off > 1048576u ? 1048576u : n - off));
        if (k <= 0) break;
        off += (uint64_t) k;
    }
    close(fd);
#endif
    return off == n;
}

/*
* Function: one_note
*
* Description: What the reading of a OneNote section met, as the worker's note
*              (diag, "OneNote: read: ..."), which the service puts into its
*              log line for the section: the form the section was in; for the
*              server packaging how many data elements (and fragments among
*              them), object spaces, objects and file data objects it held and
*              how many of those had their bytes; and how many pictures were
*              shown, were of a kind not shown (with their first bytes, which
*              say what they are), or had no bytes; and how many strokes of ink
*              there were and how many of them could not be drawn (a path that
*              did not decode). When a picture or a drawing is missing from a
*              page this line says which of those it was.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       info       one_doc_info *  const           IN
*
* Side effects: Through diag: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (server packaging)
*   2026-12-06  Bruli       Claude       Ink strokes counted
*   2026-12-12  Bruli       Claude       Says when the section came through cobalt
*
* Copyright: (C) Bruli, 2026
*
*/
static void one_note(const one_doc_info *info)
{
    static const $DESCRIPTOR(d_read, "OneNote: read");
    static const $DESCRIPTOR(k_store, "revision store");
    static const $DESCRIPTOR(k_pkg, "server packaging, data elements ");
    /* the same data elements, from SharePoint's answer to a cobalt Query
     * Changes (onepkg.h): the log says which way the section came */
    static const $DESCRIPTOR(k_cobalt, "cobalt (MS-FSSHTTPB), data elements ");
    static const $DESCRIPTOR(k_frag, " (fragments ");
    static const $DESCRIPTOR(k_spaces, "), object spaces ");
    static const $DESCRIPTOR(k_objects, ", objects ");
    static const $DESCRIPTOR(k_excl, " (data left out ");
    static const $DESCRIPTOR(k_files, "), file data objects ");
    static const $DESCRIPTOR(k_bytes, " (with bytes ");
    static const $DESCRIPTOR(k_pieced, ", of these from fragments ");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(k_pics, "; pictures ");
    static const $DESCRIPTOR(k_shown, ": shown ");
    static const $DESCRIPTOR(k_other, ", of a kind not shown ");
    static const $DESCRIPTOR(k_head, " (first bytes ");
    static const $DESCRIPTOR(k_none, ", without bytes ");
    static const $DESCRIPTOR(k_ink, "; ink strokes ");
    static const $DESCRIPTOR(k_ink_none, ", not drawn ");
    $DESCRIPTOR_D(t);
    struct dsc64$descriptor d;
    /* a note for the log: STR$ statuses are not checked (dsc.h) - a failed
     * call only makes it shorter */
    if (info->packaged) {
        str$copy_dx(&t, info->cobalt ? &k_cobalt : &k_pkg);
        dsc_append_u64(&t, info->pkg.elements);
        str$append(&t, &k_frag);
        dsc_append_u64(&t, info->pkg.fragments);
        str$append(&t, &k_spaces);
        dsc_append_u64(&t, info->pkg.spaces);
        str$append(&t, &k_objects);
        dsc_append_u64(&t, info->pkg.objects);
        str$append(&t, &k_excl);
        dsc_append_u64(&t, info->pkg.excluded);
        str$append(&t, &k_files);
        dsc_append_u64(&t, info->pkg.files);
        str$append(&t, &k_bytes);
        dsc_append_u64(&t, info->pkg.files_bytes);
        str$append(&t, &k_pieced);
        dsc_append_u64(&t, info->pkg.files_pieced);
        str$append(&t, &k_close);
    } else {
        str$copy_dx(&t, &k_store);
    }
    str$append(&t, &k_pics);
    dsc_append_u64(&t, info->pictures);
    str$append(&t, &k_shown);
    dsc_append_u64(&t, info->pictures_shown);
    str$append(&t, &k_other);
    dsc_append_u64(&t, info->pictures_other);
    if (info->other_len) {
        struct dsc$descriptor head;
        dsc_view(&head, info->other_head, info->other_len);
        str$append(&t, &k_head);
        dsc_append_hex(&t, &head);
        str$append(&t, &k_close);
    }
    str$append(&t, &k_none);
    dsc_append_u64(&t, info->pictures_none);
    str$append(&t, &k_ink);
    dsc_append_u64(&t, info->strokes);
    str$append(&t, &k_ink_none);
    dsc_append_u64(&t, info->strokes_none);
    dsc64_of(&d, &t);
    diag(&d_read, &d);
    str$free1_dx(&t);
}

/* the most bytes of a notebook index the worker reads: an index lists the
 * sections and groups of one folder, a few KiB in every notebook seen */
#define ONE_TOC_MAX (16u * 1024u * 1024u)

/*
* Function: run_onetoc
*
* Description: The worker's work for a notebook's index (in names a .onetoc2
*              file): its entries - the sections and section groups of the
*              folder it is in - as lines of plain text into out, one an entry,
*              in the index's order: "S" for a section or "G" for a group, the
*              entry's number in the notebook's order (decimal), its colour (8
*              hex digits, ffffffff for none), and its file or folder name,
*              each separated by one space and the line ended by a newline. The
*              service orders the notebook's tabs by them (app.c,
*              nb_index_parse). An entry whose name could not be a file's or a
*              folder's - empty, longer than 255 bytes, with a control
*              character, a slash or a backslash - is left out: the service
*              matches the names against the files the host lists, and never
*              uses them as paths. The index is read here, in the sandboxed
*              worker, for the reason a section is (run_onenote). Exit codes as
*              run_onenote's.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*               Through diag, file_get64, file_put64: changes dsc_nul and
*               g_diag; writes files, pipes or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups and their order)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onetoc(const struct dsc$descriptor *in, const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    static const $DESCRIPTOR(d_read, "OneNote: the notebook index could not be read");
    static const $DESCRIPTOR(d_write, "OneNote: the notebook index could not be written");
    static const $DESCRIPTOR(k_s, "S ");
    static const $DESCRIPTOR(k_g, "G ");
    static const $DESCRIPTOR(k_sp, " ");
    static const $DESCRIPTOR(k_nl, "\n");
    static const $DESCRIPTOR(k_hexd, "0123456789abcdef");
    buf file, list;
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor detail;
    one_toc *toc;
    size_t i, n, k;
    int rc = WX_OK;
    buf_init(&file, 0, ONE_TOC_MAX);
    buf_init(&list, 0, 0);
    if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    toc = one_toc_open(0, &file.d, &why);
    if (!toc) {
        if (why) dsc64_of(&detail, why);
        diag(&d_read, why ? &detail : NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    n = one_toc_count(toc);
    for (i = 0; i < n; i++) {
        const one_register *e = one_toc_reg(toc, i);
        const struct dsc$descriptor *name = &e->filename;
        char col[8];
        struct dsc$descriptor v;
        int ok = name->dsc$w_length > 0 && name->dsc$w_length <= 255;
        for (k = 0; ok && k < name->dsc$w_length; k++) {
            unsigned char c = (unsigned char) name->dsc$a_pointer[k];
            if (c < 0x20 || c == 0x7F || c == '/' || c == '\\') ok = 0;
        }
        if (!ok) continue;
        for (k = 0; k < 8; k++) col[k] = k_hexd.dsc$a_pointer[(e->colour >> (28u - 4u * k)) & 0xFu];
        if (!$VMS_STATUS_SUCCESS(dsc_view(&v, col, sizeof col)) ||
            !(buf_append(&list, e->group ? &k_g : &k_s) && buf_append_u64(&list, e->order) &&
              buf_append(&list, &k_sp) && buf_append(&list, &v) && buf_append(&list, &k_sp) &&
              buf_append(&list, name) && buf_append(&list, &k_nl))) {
            diag(&d_write, NULL);
            rc = WX_ONE_WRITE;
            goto done;
        }
    }
    if (!file_put64(out, &list.d)) {
        diag(&d_write, NULL);
        rc = WX_ONE_WRITE;
    }
done:
    buf_free(&list);
    buf_free(&file);
    return rc;
}

/*
* Function: cobalt_binary
*
* Description: What the service fetched through cobalt arrives as the host sent
*              it: MS-WOPI says a cobalt answer is MS-FSSHTTP's XML Body
*              element, which holds the binary answer as base64 text or names
*              it as a MIME part (fsshttp.h). Such an answer has its binary
*              taken out into *bin - allocated in the default zone, *owned set
*              (dsc64_free1(bin, 0)). Anything else - a section file, whose
*              first bytes are its file type's GUID, or a bare binary answer
*              - is *bin as it is: a view of file, *owned 0. Returns as
*              fsshttp_unwrap does: ONE_S_OK; ONE_E_REJECTED where the host's
*              XML reports an error (its code's text in code); ONE_E_CORRUPT,
*              ONE_E_NOMEM; with the reason in *why.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       file       dsc64$descriptor *  const           IN
*       bin        dsc64$descriptor *  -               OUT
*       owned      int *               -               OUT
*       code       dsc$descriptor *    -               IN/OUT
*       why        dsc$descriptor **   const           OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if file or code
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (MS-FSSHTTP around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cobalt_binary(const struct dsc64$descriptor *file, struct dsc64$descriptor *bin, int *owned,
                                  struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN_OPT(file);
    DSC_IN(code);
    unsigned int st = ONE_S_OK;
    *owned = 0;
    if (one_cobalt_is(file) || !fsshttp_is_answer(file)) {
        dsc64_part(bin, file, 0, file->dsc64$q_length);
    } else {
        st = fsshttp_unwrap(0, file, bin, code, why);
        *owned = st == ONE_S_OK;
    }
    return st;
}

/*
* Function: diag_host
*
* Description: A diagnostic for the service's log: what, and as its detail the
*              reason why (if any) followed by the host's error code in
*              parentheses (if code has one).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*       why        dsc$descriptor *  const           IN
*       code       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what, why or
*               code are not a valid descriptor.
*               Through diag: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (MS-FSSHTTP around a cobalt answer)
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_host(const struct dsc$descriptor *what, const struct dsc$descriptor *why,
                      const struct dsc$descriptor *code)
{
    DSC_IN(what);
    DSC_IN_OPT(why);
    DSC_IN(code);
    static const $DESCRIPTOR(k_open, " (");
    static const $DESCRIPTOR(k_close, ")");
    $DESCRIPTOR_D(text);
    struct dsc64$descriptor detail;
    if (why) str$copy_dx(&text, why);
    if (code->dsc$w_length) {
        str$append(&text, &k_open);
        str$append(&text, code);
        str$append(&text, &k_close);
    }
    dsc64_of(&detail, &text);
    diag(what, text.dsc$w_length ? &detail : NULL);
    str$free1_dx(&text);
}

/* how many of a file's first bytes diag_begin shows: enough for any form's
 * opening (an XML declaration, MIME headers, a binary's versions and
 * signature, a OneNote file's GUID), too few to carry what a page says */
#define BEGIN_SHOWN 24u

/*
* Function: diag_begin
*
* Description: A diagnostic for the service's log for a file this worker could
*              not take apart: what, and as its detail the reason why (if any),
*              the file's size, and its first bytes (at most BEGIN_SHOWN), in
*              hexadecimal and as text - printable ASCII as it is, any other
*              byte as a point. A host's answer in a form the reader does not
*              know is identified by that line alone, without the file, which
*              the worker's job directory does not keep.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       what       dsc$descriptor *    const           IN
*       why        dsc$descriptor *    const           IN
*       file       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what, why or
*               file are not a valid descriptor.
*               Through diag: changes g_diag.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (an answer of SharePoint the reader did not know)
*
* Copyright: (C) Bruli, 2026
*
*/
static void diag_begin(const struct dsc$descriptor *what, const struct dsc$descriptor *why,
                       const struct dsc64$descriptor *file)
{
    DSC_IN(what);
    DSC_IN_OPT(why);
    DSC64_IN(file);
    static const $DESCRIPTOR(k_has, "; the file has ");
    static const $DESCRIPTOR(k_begins, " bytes, beginning ");
    static const $DESCRIPTOR(k_open, " (\"");
    static const $DESCRIPTOR(k_close, "\")");
    $DESCRIPTOR_D(text);
    struct dsc64$descriptor detail, head;
    struct dsc$descriptor shown;
    char asc[BEGIN_SHOWN];
    uint8_t c;
    uint64_t i;
    if (why) str$copy_dx(&text, why);
    str$append(&text, &k_has);
    dsc_append_u64(&text, file->dsc64$q_length);
    if (file->dsc64$q_length) {
        /* the first bytes as a view (clamped to the file), then the same
         * bytes as a 32-bit string for the hex digits; asc is filled from
         * that view byte by byte, so nothing is read past what the file has */
        dsc64_part(&head, file, 0, BEGIN_SHOWN);
        (void) dsc64_text(&shown, &head, 0, head.dsc64$q_length);
        str$append(&text, &k_begins);
        dsc_append_hex(&text, &shown);
        for (i = 0; i < head.dsc64$q_length; i++) {
            (void) dsc64_get(&c, 1u, &head, i);
            asc[i] = c >= 0x20u && c < 0x7Fu ? (char) c : '.';
        }
        dsc_view(&shown, asc, (size_t) head.dsc64$q_length);
        str$append(&text, &k_open);
        str$append(&text, &shown);
        str$append(&text, &k_close);
    }
    dsc64_of(&detail, &text);
    diag(what, &detail);
    str$free1_dx(&text);
}

/*
* Function: run_onenote
*
* Description: The worker's work for a OneNote section (in names a .one file):
*              its pages as HTML into out (onehtml.c), without LibreOffice -
*              the section is read by this program's own reader (src/one). The
*              reading happens here, in the sandboxed worker, and not in the
*              service, for the reason LibreOffice runs here: a file from
*              outside is taken apart by the process that can do the least harm
*              should a damaged one get the better of the reader. Exit codes
*              are the reader's own (wframe.h): WX_ONE_READ for a file that is
*              not a section this reader can open, WX_ONE_WRITE for pages that
*              could not be written - not LibreOffice's 14 and 15, whose log
*              text names LibreOffice, which took no part.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*               Through diag, diag_begin, diag_host, file_get64, file_put64,
*               one_note: changes dsc_nul and g_diag; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-06  Bruli       Claude       Exit codes of its own (WX_ONE_*)
*   2026-12-06  Bruli       Claude       Notes what the reading met (one_note)
*   2026-12-12  Bruli       Claude       A section fetched through cobalt taken out of MS-FSSHTTP's XML
*   2026-12-13  Bruli       Claude       An unreadable answer logged with its size and first bytes (diag_begin)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onenote(const struct dsc$descriptor *in, const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_html, "OneNote: the pages could not be written");
    buf file, html;
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor image;
    $DESCRIPTOR_D(code);
    one_doc *doc;
    int rc = WX_OK, owned = 0;
    /* the default zone: the worker does this one thing and ends, and the
     * zone goes with the process */
    buf_init(&file, 0, ONE_FILE_MAX);
    buf_init(&html, 0, 0);
    dsc64_init(&image);
    if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    /* a section fetched through cobalt: its binary out of the XML first */
    if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
        goto done;
    }
    doc = one_doc_open(0, &image, &why);
    if (!doc) {
        /* with the size and the first bytes: an answer in a form the reader
         * does not know is named by the log line itself */
        diag_begin(&d_open, why, &image);
        rc = WX_ONE_READ;
        goto done;
    }
    if (!one_html_pages(doc, &html) || !file_put64(out, &html.d)) {
        diag(&d_html, NULL);
        rc = WX_ONE_WRITE;
    } else {
        one_doc_info info;
        one_doc_info_get(doc, &info);
        /* a section that was read but shows less than it holds is a note
         * for the log, which the service writes beside the section's name;
         * and the server packaging always is, while its reader is new */
        if (info.packaged || info.pictures_other || info.pictures_none) one_note(&info);
    }
done:
    if (owned) dsc64_free1(&image, 0);
    str$free1_dx(&code);
    buf_free(&html);
    buf_free(&file);
    return rc;
}

/* ---- a OneNote section saved (run_onesave) --------------------------------
 *
 * The service hands over the section as the host has it now (GetFile, just
 * before), and beside the profile a file of edits ("<profile>.edits", in the
 * job directory, the worker's own): its first line "onesave 1", its second
 * the random bytes of the save in hexadecimal - the writer needs fresh GUIDs,
 * and the worker has no source of randomness of its own, so the service draws
 * them (plat_random) - and then four lines an edit:
 *
 *   the page, 1 for the section's first (the number the view gave it)
 *   the run's identity, as the view wrote it (onehtml.c, key_attr):
 *     32 hexadecimal digits of the GUID, a point, the number
 *   the run's text as the editor saw it, the view's form of it: up to a NUL,
 *     trailing blanks, tabs and line breaks left out (onehtml.c, shown_len)
 *   the text it is to have
 *
 * A text has no line feed: a run is one paragraph ([MS-ONE] 2.2.23), and the
 * service refuses a line feed or a carriage return before it writes the file.
 * The worker writes the saved section to out and a word into
 * "<profile>.result": "saved"; "conflict" - a run is not on its page, or its
 * text is not what the editor saw: somebody changed the section meanwhile,
 * and saving would undo their change; or "refused" - the model cannot save
 * that text there (one_node_set_text: a character Windows-1252 lacks in a
 * run of one-byte text, a text that ends before the run's formatting does).
 * Anything else ends with an exit code and a reason in the note, as a view
 * does. */
#define ONESAVE_EDITS_MAX (64u * 1024u * 1024u)   /* the edits file, at most    */
#define ONESAVE_RND_MAX   4096u                   /* random bytes, at most      */

static uint8_t  g_rnd_bytes[ONESAVE_RND_MAX];     /* the service's random bytes */
static size_t   g_rnd_n, g_rnd_at;

/*
* Function: onesave_rnd
*
* Description: The writer's random source in the worker (one_rand_fn): the next
*              bytes the service handed over, as many as out holds. 0 when they
*              are used up - the save then fails, which a save of fewer edits
*              than the service sends bytes for never does (a GUID takes 16,
*              and the service sends 4096).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Changes g_rnd_at.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_rnd(struct dsc$descriptor *out)
{
    DSC_IN(out);
    struct dsc$descriptor piece;
    size_t n = out->dsc$w_length;
    if (g_rnd_n - g_rnd_at < n) return 0;
    if (!$VMS_STATUS_SUCCESS(dsc_view(&piece, g_rnd_bytes + g_rnd_at, n)) || !dsc_put(out, 0, &piece)) return 0;
    g_rnd_at += n;
    return 1;
}

/*
* Function: onesave_line
*
* Description: The next line of the edits file d from *at on, without its line
*              feed, as a 32-bit view in line (a line longer than a 32-bit
*              string - 65535 bytes - is refused: no paragraph a person edits
*              in a browser is that long); *at moves past the line feed. 1, or
*              0 at the end of the file or for a line too long or without its
*              feed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t *          -               IN/OUT
*       line       dsc$descriptor *    -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_line(const struct dsc64$descriptor *d, uint64_t *at, struct dsc$descriptor *line)
{
    DSC64_IN(d);
    static const $DESCRIPTOR(k_nl, "\n");
    uint64_t nl = dsc64_find(d, *at, &k_nl);
    if (nl == DSC64_NONE || nl - *at > 65535u) return 0;
    if (!$VMS_STATUS_SUCCESS(dsc64_text(line, d, *at, nl - *at))) return 0;
    *at = nl + 1;
    return 1;
}

/*
* Function: onesave_key
*
* Description: Reads a run's identity as the view writes it (32 hexadecimal
*              digits, a point, a decimal number) from s into guid and *num. 1,
*              or 0 for anything else.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       guid       uint8_t[16]       -               IN/OUT
*       num        uint32_t *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_key(const struct dsc$descriptor *s, uint8_t guid[16], uint32_t *num)
{
    DSC_IN(s);
    struct dsc$descriptor digits;
    uint64_t v;
    unsigned i;
    if (s->dsc$w_length < 34u || s->dsc$a_pointer[32] != '.') return 0;
    for (i = 0; i < 32u; i++) {
        char c = s->dsc$a_pointer[i];
        unsigned h = c >= '0' && c <= '9' ? (unsigned) (c - '0') : c >= 'a' && c <= 'f' ? (unsigned) (c - 'a' + 10) : 16u;
        if (h == 16u) return 0;
        if (i & 1u) guid[i / 2u] = (uint8_t) (guid[i / 2u] | h);
        else guid[i / 2u] = (uint8_t) (h << 4);
    }
    dsc_part(&digits, s, 33, s->dsc$w_length - 33u);
    if (!dsc_to_u64(&digits, &v) || v > 0xFFFFFFFFu) return 0;
    *num = (uint32_t) v;
    return 1;
}

/*
* Function: onesave_find
*
* Description: The run of the identity (guid, num) in the subtree n - the first
*              in the order the view writes a page's runs - or NULL. Bounded in
*              depth as the view's walk is: the tree comes from a file.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       n          one_node *   -               IN/OUT
*       guid       uint8_t[16]  const           IN
*       num        uint32_t     -               IN
*       depth      int          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *onesave_find(one_node *n, const uint8_t guid[16], uint32_t num, int depth)
{
    one_node *c, *r;
    if (!n || depth > 64) return (one_node *) 0;
    if (n->kind == ONE_RICH_TEXT && n->oid_n == num && mem_eq(n->oid_guid, guid, 16)) return n;
    for (c = n->first_child; c; c = c->next)
        if ((r = onesave_find(c, guid, num, depth + 1)) != (one_node *) 0) return r;
    return (one_node *) 0;
}

/*
* Function: onesave_shown
*
* Description: 1 if the run's text, in the form the view shows it, is s: the
*              text up to a NUL, without the blanks, tabs and line breaks at
*              its end (onehtml.c, shown_len) - what the editor saw and sends
*              back as the text it changed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       n          one_node *        const           IN
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_shown(const one_node *n, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    const uint8_t *p = (const uint8_t *) n->text.dsc64$pq_pointer;
    uint64_t len = p ? n->text.dsc64$q_length : 0, k = 0;
    struct dsc64$descriptor shown, want;
    while (k < len && p[k] != 0) k++;
    while (k > 0 && (p[k - 1] == ' ' || p[k - 1] == '\t' || p[k - 1] == '\r' || p[k - 1] == '\n' ||
                     p[k - 1] == 0x0B))
        k--;
    dsc64_part(&shown, &n->text, 0, k);
    dsc64_of(&want, s);
    return dsc64_eq(&shown, &want);
}

/*
* Function: onesave_result
*
* Description: Writes the word of a save's outcome ("saved", "conflict",
*              "refused") into "<profile>.result", where the service reads it
*              (app.c, h_onenote_save). 1, or 0 if it could not be written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prof       dsc$descriptor *  const           IN
*       word       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prof or word
*               are not a valid descriptor.
*               Through file_put64: changes dsc_nul; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_result(const struct dsc$descriptor *prof, const struct dsc$descriptor *word)
{
    DSC_IN(prof);
    DSC_IN(word);
    static const $DESCRIPTOR(k_result, ".result");
    $DESCRIPTOR_D(path);
    struct dsc64$descriptor w;
    int ok;
    dsc64_of(&w, word);
    ok = $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_result, DSC_END)) && file_put64(&path, &w);
    str$free1_dx(&path);
    return ok;
}

/*
* Function: rnd_from_hex
*
* Description: The service's random bytes (onesave_rnd hands them to the
*              writer), from a line of lower-case hexadecimal digits - an even
*              number of them, at most twice ONESAVE_RND_MAX. 1, or 0 for a
*              line that is not that (nothing is kept then).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*               Changes g_rnd_at and g_rnd_n.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: out of run_onesave, for a new section too
*
* Copyright: (C) Bruli, 2026
*
*/
static int rnd_from_hex(const struct dsc$descriptor *line)
{
    DSC_IN(line);
    unsigned short i, n = line->dsc$w_length;
    int ok = !(n & 1u) && n / 2u <= ONESAVE_RND_MAX;
    g_rnd_n = 0;
    g_rnd_at = 0;
    for (i = 0; ok && i < n; i++) {
        char c = line->dsc$a_pointer[i];
        unsigned h = c >= '0' && c <= '9' ? (unsigned) (c - '0') : c >= 'a' && c <= 'f' ? (unsigned) (c - 'a' + 10) : 16u;
        if (h == 16u) ok = 0;
        else if (i & 1u) g_rnd_bytes[i / 2u] = (uint8_t) (g_rnd_bytes[i / 2u] | h);
        else g_rnd_bytes[i / 2u] = (uint8_t) (h << 4);
    }
    if (ok) g_rnd_n = n / 2u;
    else mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    return ok;
}

/*
* Function: run_onesave
*
* Description: The worker's work for a OneNote section that is saved (in names
*              the section as the host has it now, out the saved section, both
*              .one; the edits are in "<profile>.edits" - see above for the
*              file and the outcome). The section is read and written by this
*              program's own model and writers (src/one: onemodel.c, which
*              saves in the section's own form - the server packaging as
*              SharePoint keeps it, or the revision store), here in the
*              sandboxed worker for the reason a view is read here
*              (run_onenote). Every edit is checked before any is made: the run
*              must be on its page and read what the editor saw, so that a
*              change made elsewhere meanwhile is never overwritten. Exit codes
*              as run_onenote's.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in, prof or
*               out are not a valid descriptor.
*               Through diag, diag_begin, diag_host, file_get64, file_put64,
*               onesave_result and 1 more: changes dsc_nul, g_diag, g_rnd_at
*               and g_rnd_n; writes files, pipes or devices; opens or creates
*               files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-12  Bruli       Claude       A section fetched through cobalt taken out of MS-FSSHTTP's XML
*   2026-12-13  Bruli       Claude       An unreadable answer logged with its size and first bytes (diag_begin)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onesave(const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                       const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_edits, "OneNote: the edits could not be read");
    static const $DESCRIPTOR(d_save, "OneNote: the section could not be saved");
    static const $DESCRIPTOR(d_write, "OneNote: the saved section could not be written");
    static const $DESCRIPTOR(k_edits, ".edits");
    static const $DESCRIPTOR(k_head, "onesave 1");
    static const $DESCRIPTOR(w_saved, "saved");
    static const $DESCRIPTOR(w_conflict, "conflict");
    static const $DESCRIPTOR(w_refused, "refused");
    buf file, edits;
    $DESCRIPTOR_D(epath);
    struct dsc$descriptor line, key, old, text;
    struct dsc64$descriptor detail, saved, t64, image;
    $DESCRIPTOR_D(code);
    const struct dsc$descriptor *why = NULL;
    one_doc *doc;
    uint64_t at = 0, page, pass;
    uint8_t guid[16];
    uint32_t num;
    int rc = WX_OK, owned = 0;

    buf_init(&file, 0, ONE_FILE_MAX);
    buf_init(&edits, 0, ONESAVE_EDITS_MAX);
    dsc64_init(&saved);
    dsc64_init(&image);
    if (!$VMS_STATUS_SUCCESS(str$concat(&epath, prof, &k_edits, DSC_END)) || !file_get64(&epath, &edits) ||
        !onesave_line(&edits.d, &at, &line) || str$compare_eql(&line, &k_head) != 0 ||
        !onesave_line(&edits.d, &at, &line)) {
        diag(&d_edits, NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    if (!rnd_from_hex(&line)) {
        diag(&d_edits, NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
        goto done;
    }
    /* a section fetched through cobalt: its binary out of the XML first;
     * the document borrows it until the save is written */
    if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
        goto done;
    }
    doc = one_doc_open(0, &image, &why);
    if (!doc) {
        /* with the size and the first bytes: an answer in a form the reader
         * does not know is named by the log line itself */
        diag_begin(&d_open, why, &image);
        rc = WX_ONE_READ;
        goto done;
    }
    /* two passes over the edits: the first checks every one - its run is on
     * its page and reads what the editor saw - the second makes them. A
     * conflict anywhere saves nothing, so that a save is all of what the
     * editor sent or none of it. */
    {
        uint64_t start = at;
        for (pass = 0; pass < 2u; pass++) {
            at = start;
            while (at < edits.d.dsc64$q_length) {
                one_node *run;
                if (!onesave_line(&edits.d, &at, &line) || !dsc_to_u64(&line, &page) ||
                    !onesave_line(&edits.d, &at, &key) || !onesave_key(&key, guid, &num) ||
                    !onesave_line(&edits.d, &at, &old) || !onesave_line(&edits.d, &at, &text)) {
                    diag(&d_edits, NULL);
                    rc = WX_ONE_READ;
                    goto done;
                }
                run = page >= 1u && page <= one_doc_page_count(doc)
                      ? onesave_find(one_doc_page(doc, (size_t) (page - 1u)), guid, num, 0) : (one_node *) 0;
                if (pass == 0) {
                    if (!run || !onesave_shown(run, &old)) {
                        if (!onesave_result(prof, &w_conflict)) rc = WX_ONE_WRITE;
                        goto done;
                    }
                    continue;
                }
                dsc64_of(&t64, &text);
                if (one_node_set_text(doc, run, &t64) != ONE_S_OK) {
                    if (!onesave_result(prof, &w_refused)) rc = WX_ONE_WRITE;
                    goto done;
                }
            }
        }
    }
    {
        unsigned int st = one_doc_save(doc, onesave_rnd, &saved, &why);
        if (st == ONE_E_UNSUPPORTED) {
            if (!onesave_result(prof, &w_refused)) rc = WX_ONE_WRITE;
            goto done;
        }
        if (st != ONE_S_OK) {
            if (why) dsc64_of(&detail, why);
            diag(&d_save, why ? &detail : NULL);
            rc = WX_ONE_WRITE;
            goto done;
        }
    }
    if (!file_put64(out, &saved) || !onesave_result(prof, &w_saved)) {
        diag(&d_write, NULL);
        rc = WX_ONE_WRITE;
    }
done:
    /* the random bytes are not left in memory a later fault report could
     * show (they made the identities of what was just written) */
    mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    if (owned) dsc64_free1(&image, 0);
    str$free1_dx(&code);
    str$free1_dx(&epath);
    buf_free(&edits);
    buf_free(&file);
    return rc;
}

/* the host's answer to a Put Changes is a short message (an envelope, a
 * sub-response, the host's knowledge of the section): a megabyte is far
 * more than one holds, and caps what the worker takes in */
#define ONEPUT_ANSWER_MAX (1024u * 1024u)

/*
* Function: run_oneput
*
* Description: The worker's work for the host's answer to a cobalt Put Changes
*              (in, a file ending ".cobalt"; app.c, onesave_cobalt): it is read
*              here, in the sandbox, as every answer from the host is
*              (onepkg.h, one_cobalt_put_result), and its outcome is the word
*              beside the profile, as a save's is: "applied" - the host took
*              the change; "coherency" - the section changed after it was read
*              (Cell Error 12), so the service reads it again and redoes the
*              edits; "rejected" - the host refused it for another reason,
*              which the diagnostic names with the error's code. An answer that
*              cannot be read is an exit code and a diagnostic, not a word.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or prof
*               are not a valid descriptor.
*               Through diag, diag_begin, diag_host, file_get64,
*               onesave_result: changes dsc_nul and g_diag; writes files, pipes
*               or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*   2026-12-12  Bruli       Claude       The answer taken out of MS-FSSHTTP's XML; a refusal in it
*   2026-12-13  Bruli       Claude       An unreadable answer logged with its size and first bytes (diag_begin)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_oneput(const struct dsc$descriptor *in, const struct dsc$descriptor *prof)
{
    DSC_IN(in);
    DSC_IN(prof);
    static const $DESCRIPTOR(d_read, "OneNote: the host's answer to the change could not be read");
    static const $DESCRIPTOR(d_refused, "OneNote: the host did not take the change");
    static const $DESCRIPTOR(k_code, ", error code ");
    static const $DESCRIPTOR(w_applied, "applied");
    static const $DESCRIPTOR(w_coherency, "coherency");
    static const $DESCRIPTOR(w_rejected, "rejected");
    buf file;
    $DESCRIPTOR_D(text);
    $DESCRIPTOR_D(xcode);
    struct dsc64$descriptor detail, image;
    const struct dsc$descriptor *why = NULL;
    uint32_t code = 0;
    unsigned int st, xst;
    int rc = WX_OK, owned = 0;

    buf_init(&file, 0, ONEPUT_ANSWER_MAX);
    dsc64_init(&image);
    if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
    } else if ((xst = cobalt_binary(&file.d, &image, &owned, &xcode, &why)) == ONE_E_REJECTED) {
        /* the host refused the change in its XML (MS-FSSHTTP): a refusal
         * like a Cell Error, with the code it gave */
        diag_host(&d_refused, why, &xcode);
        if (!onesave_result(prof, &w_rejected)) rc = WX_ONE_WRITE;
    } else if (xst != ONE_S_OK) {
        diag_host(&d_read, why, &xcode);
        rc = WX_ONE_READ;
    } else {
        st = one_cobalt_put_result(&image, &code, &why);
        if (st == ONE_E_CORRUPT || st == ONE_E_BADARG) {
            /* the size and the first bytes, as for a section (diag_begin) */
            diag_begin(&d_read, why, &image);
            rc = WX_ONE_READ;
        } else {
            if (st != ONE_S_OK) {
                /* the reason and the code, for the log line of the save */
                if (why) str$copy_dx(&text, why);
                str$append(&text, &k_code);
                dsc_append_u64(&text, code);
                dsc64_of(&detail, &text);
                diag(&d_refused, &detail);
            }
            if (!onesave_result(prof, st == ONE_S_OK ? &w_applied : st == ONE_E_COHERENCY ? &w_coherency
                                                                                          : &w_rejected))
                rc = WX_ONE_WRITE;
        }
    }
    if (owned) dsc64_free1(&image, 0);
    str$free1_dx(&xcode);
    str$free1_dx(&text);
    buf_free(&file);
    return rc;
}

/* ---- a new OneNote section (run_onenew) -----------------------------------
 *
 * The service asks for the request that makes a new section in a notebook's
 * folder (onepkg.h, one_pkg_new_section) with a file of its own in the job
 * directory, named "<something>.onenew": its first line "onenew 1", then, a
 * line each, the random bytes in hexadecimal (as a save's: the writer needs
 * fresh GUIDs, and the worker has no randomness of its own), the time of the
 * request as a FILETIME in decimal (the worker reads no clock: the time is
 * the service's), the section's colour as six hexadecimal digits (a
 * COLORREF, 0x00BBGGRR), and the file name in UTF-8 with its extension. The
 * worker writes the request to out; the service sends it and has the
 * host's answer read as a save's is (run_oneput). The name goes into the
 * request only as its CRC (Header.crcName); the service has checked it, and
 * here it must be valid UTF-8 and end in ".one". */
#define ONENEW_MAX 8192u   /* the parameters file, at most                    */

/*
* Function: run_onenew
*
* Description: The request that makes a new section, from the parameters file
*              in (above) to out. WX_OK; WX_ONE_READ for parameters that are
*              not what the service writes, WX_ONE_WRITE for a request not made
*              or not written - each with a reason in the note.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in or out
*               are not a valid descriptor.
*               Through diag, file_get64, file_put64, rnd_from_hex: changes
*               dsc_nul, g_diag, g_rnd_at and g_rnd_n; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onenew(const struct dsc$descriptor *in, const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "onenew 1");
    static const $DESCRIPTOR(k_one, ".one");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a new section are not what the service writes");
    static const $DESCRIPTOR(d_make, "OneNote: the request for a new section could not be made");
    static const $DESCRIPTOR(d_write, "OneNote: the request for a new section could not be written");
    buf params;
    struct dsc$descriptor line, tail;
    struct dsc64$descriptor name16, req, detail;
    $DESCRIPTOR_D(w16);
    const struct dsc$descriptor *why = NULL;
    uint64_t at = 0, created = 0;
    uint32_t colour = 0;
    unsigned short i;
    int rc = WX_OK, ok;

    buf_init(&params, 0, ONENEW_MAX);
    dsc64_init(&req);
    ok = file_get64(in, &params) && onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && rnd_from_hex(&line) && onesave_line(&params.d, &at, &line) &&
         dsc_to_u64(&line, &created) && onesave_line(&params.d, &at, &line) && line.dsc$w_length == 6u;
    /* the colour: six hexadecimal digits */
    for (i = 0; ok && i < 6u; i++) {
        char c = line.dsc$a_pointer[i];
        unsigned h = c >= '0' && c <= '9' ? (unsigned) (c - '0') : c >= 'a' && c <= 'f' ? (unsigned) (c - 'a' + 10) : 16u;
        if (h == 16u) ok = 0;
        else colour = (colour << 4) | h;
    }
    /* the name: UTF-8 with its extension, to UTF-16LE for its CRC */
    ok = ok && onesave_line(&params.d, &at, &line) && line.dsc$w_length > k_one.dsc$w_length;
    if (ok) {
        dsc_part(&tail, &line, line.dsc$w_length - k_one.dsc$w_length, k_one.dsc$w_length);
        ok = str$case_blind_compare(&tail, &k_one) == 0 && $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, &line));
    }
    /* utf8_to_utf16_dx ends the text with a code unit of 0, as Windows
     * takes it; the writer takes the name without one and adds the null
     * character the CRC is taken over itself */
    ok = ok && w16.dsc$w_length >= 4u;
    if (!ok) {
        diag(&d_params, NULL);
        rc = WX_ONE_READ;
    } else {
        dsc64_of(&name16, &w16);
        name16.dsc64$q_length -= 2u;
        if (one_pkg_new_section(0, onesave_rnd, &name16, created, colour, &req, &why) != ONE_S_OK) {
            if (why) dsc64_of(&detail, why);
            diag(&d_make, why ? &detail : NULL);
            rc = WX_ONE_WRITE;
        } else if (!file_put64(out, &req)) {
            diag(&d_write, NULL);
            rc = WX_ONE_WRITE;
        }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    str$free1_dx(&w16);
    buf_free(&params);
    return rc;
}

/* ---- a new OneNote page (run_onepage) -------------------------------------
 *
 * The service asks for the request that adds a page at the end of a section
 * (onepkg.h, one_pkg_new_page) with the section as the host's cobalt Query
 * Changes answer gave it (in, a ".one" - its MS-FSSHTTP wrapping is taken
 * off as for a section shown, cobalt_binary) and the output's name ending in
 * ".onepage", where the request goes. Its parameters are in a file beside
 * the profile, "<profile>.page", as a save's edits are: its first line
 * "onepage 1", then, a line each, the random bytes in hexadecimal (the
 * writer needs fresh GUIDs, and the worker has no randomness of its own),
 * the time of the request as a FILETIME in decimal (the worker reads no
 * clock), and the title in UTF-8 (the line may be empty: a page without a
 * title). The service sends the request and has the host's answer read as a
 * save's is (run_oneput). */
#define ONEPAGE_MAX 8192u   /* the parameters file, at most                   */

/*
* Function: run_onepage
*
* Description: The request adding a page to the section in (see above): the
*              parameters read from the file beside the profile prof, the
*              section unwrapped (cobalt_binary), the request made
*              (one_pkg_new_page) and written to out. Exit codes as for a
*              section: WX_ONE_READ (parameters, or a section that cannot be
*              read), WX_ONE_WRITE (no request made or written), with the
*              reason in the note.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       in         dsc$descriptor *  const           IN
*       prof       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if in, prof or
*               out are not a valid descriptor.
*               Through diag, diag_host, file_get64, file_put64, rnd_from_hex:
*               changes dsc_nul, g_diag, g_rnd_at and g_rnd_n; writes files,
*               pipes or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onepage(const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                       const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "onepage 1");
    static const $DESCRIPTOR(k_page, ".page");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a new page are not what the service writes");
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_make, "OneNote: the request for a new page could not be made");
    static const $DESCRIPTOR(d_write, "OneNote: the request for a new page could not be written");
    buf params, file;
    struct dsc$descriptor line;
    struct dsc64$descriptor title16, image, req, detail;
    $DESCRIPTOR_D(ppath);
    $DESCRIPTOR_D(w16);
    $DESCRIPTOR_D(code);
    const struct dsc$descriptor *why = NULL;
    uint64_t at = 0, created = 0;
    int rc = WX_OK, ok, owned = 0;

    buf_init(&params, 0, ONEPAGE_MAX);
    buf_init(&file, 0, ONE_FILE_MAX);
    dsc64_init(&image);
    dsc64_init(&req);
    ok = $VMS_STATUS_SUCCESS(str$concat(&ppath, prof, &k_page, DSC_END)) && file_get64(&ppath, &params) &&
         onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && rnd_from_hex(&line) && onesave_line(&params.d, &at, &line) &&
         dsc_to_u64(&line, &created) && onesave_line(&params.d, &at, &line);
    /* the title: UTF-8 to UTF-16LE. utf8_to_utf16_dx ends the text with a
     * code unit of 0, as Windows takes it; the writer takes the title
     * without one and adds the null OneNote stores itself */
    if (ok && line.dsc$w_length) ok = $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, &line)) && w16.dsc$w_length >= 2u;
    if (!ok) {
        diag(&d_params, NULL);
        rc = WX_ONE_READ;
    } else if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
    } else if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
    } else {
        dsc64_of(&title16, &w16);
        if (title16.dsc64$q_length >= 2u) title16.dsc64$q_length -= 2u;
        if (one_pkg_new_page(0, &image, onesave_rnd, &title16, created, &req, &why) != ONE_S_OK) {
            if (why) dsc64_of(&detail, why);
            diag(&d_make, why ? &detail : NULL);
            rc = WX_ONE_WRITE;
        } else if (!file_put64(out, &req)) {
            diag(&d_write, NULL);
            rc = WX_ONE_WRITE;
        }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (owned) dsc64_free1(&image, 0);
    mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    str$free1_dx(&w16);
    str$free1_dx(&ppath);
    str$free1_dx(&code);
    buf_free(&file);
    buf_free(&params);
    return rc;
}

/*
* Function: is_page_request
*
* Description: 1 if the name s ends in ".onepage" (in any case): the output of
*              a new page's request (run_onepage).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_page_request(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    static const $DESCRIPTOR(k_onepage, ".onepage");
    struct dsc$descriptor tail;
    if (s->dsc$w_length < k_onepage.dsc$w_length) return 0;
    dsc_part(&tail, s, s->dsc$w_length - k_onepage.dsc$w_length, k_onepage.dsc$w_length);
    return str$case_blind_compare(&tail, &k_onepage) == 0;
}

/*
* Function: is_new_request
*
* Description: 1 if the worker's input s names the parameters of a new section
*              (run_onenew): a name the service gives such a file, ending in
*              ".onenew".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_new_request(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    static const $DESCRIPTOR(k_onenew, ".onenew");
    struct dsc$descriptor tail;
    if (s->dsc$w_length < k_onenew.dsc$w_length) return 0;
    dsc_part(&tail, s, s->dsc$w_length - k_onenew.dsc$w_length, k_onenew.dsc$w_length);
    return str$case_blind_compare(&tail, &k_onenew) == 0;
}

/*
* Function: is_put_answer
*
* Description: 1 if the name s ends in ".cobalt" (in any case): the service
*              names so the host's answer to a Put Changes it sent, for the
*              worker to read (run_oneput).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (saving through cobalt)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_put_answer(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    static const $DESCRIPTOR(k_cobalt, ".cobalt");
    struct dsc$descriptor tail;
    if (s->dsc$w_length < k_cobalt.dsc$w_length) return 0;
    dsc_part(&tail, s, s->dsc$w_length - k_cobalt.dsc$w_length, k_cobalt.dsc$w_length);
    return str$case_blind_compare(&tail, &k_cobalt) == 0;
}

/*
* Function: is_index
*
* Description: 1 if s names a notebook index (ends in ".onetoc2", in any case)
*              - the file the worker reads with run_onetoc; else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (section groups and their order)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_index(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    static const $DESCRIPTOR(k_toc, ".onetoc2");
    struct dsc$descriptor tail;
    if (s->dsc$w_length < k_toc.dsc$w_length) return 0;
    dsc_part(&tail, s, s->dsc$w_length - k_toc.dsc$w_length, k_toc.dsc$w_length);
    return str$case_blind_compare(&tail, &k_toc) == 0;
}

/*
* Function: is_section
*
* Description: 1 if the name s ends in ".one" (in any case): the service names
*              the section it hands over in.one (app.c, convert_onenote)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*
* Copyright: (C) Bruli, 2026
*
*/
static int is_section(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    static const $DESCRIPTOR(k_one, ".one");
    struct dsc$descriptor tail;
    if (s->dsc$w_length < 4) return 0;
    dsc_part(&tail, s, s->dsc$w_length - 4u, 4u);
    return str$case_blind_compare(&tail, &k_one) == 0;
}

/*
* Function: main_utf8
*
* Description: The worker's work, with its arguments as strings: argv[1] the
*              LibreOffice directory, argv[2] the profile (the diagnostics and
*              notes go beside it); for a conversion argv[3] the document and
*              argv[4] the PDF to write (run) - or, for a document whose name
*              ends in ".one", the HTML of the OneNote section's pages
*              (run_onenote, without LibreOffice) - or, where argv[4] ends in
*              ".one" as well, that section saved with the edits beside the
*              profile (run_onesave); for an editing session argv[3] "edit" and
*              argv[4] the document (run_edit). Sets up the notes' paths and
*              the fault report's output, starts the watch thread on Windows,
*              and returns the exit code of the conversion or the editing
*              session (WX_ARGS for a wrong number of arguments).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       argc       int               -               IN
*       argv       dsc$descriptor *  -               IN/OUT
*
* Side effects: Changes g_alias_path, g_before, g_diag, g_diag_path,
*               g_fonts_path, g_list_path, g_seen, g_t0 and g_want_path.
*               Through dsc_set_fatal_output, run, run_edit, run_onenew,
*               run_onenote, run_onepage and 4 more: changes dsc_nul, g_all,
*               g_cb_mark, g_cb_marked, g_doc_h, g_doc_w, g_drawn, g_exe_base
*               and 32 more; writes files, pipes or devices; opens or creates
*               files; starts threads; loads libraries into the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       A .one section goes to run_onenote
*   2026-12-06  Bruli       Claude       A .onetoc2 index goes to run_onetoc
*   2026-12-08  Bruli       Claude       A section to a section is a save (run_onesave)
*   2026-12-11  Bruli       Claude       Mode warm: a worker that starts LibreOffice before its document is known
*   2026-12-12  Bruli       Claude       The answer to a Put Changes read (run_oneput)
*   2026-12-13  Bruli       Claude       A section to a ".onepage": a new page's request (run_onepage)
*
* Copyright: (C) Bruli, 2026
*
*/
static int main_utf8(int argc, struct dsc$descriptor *argv)
{
    static const $DESCRIPTOR(k_edit, "edit");
    static const $DESCRIPTOR(k_warm, "warm");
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
    /* a fault report goes to the note, where the service looks */
    dsc_set_fatal_output(fatal_to_note);
#ifdef _WIN32
    watch_start();
#endif
    if (str$compare_eql(&argv[3], &k_edit) == 0)
        return run_edit(&argv[1], &argv[2], &argv[4]);
    /* a warm worker: LibreOffice first, its document later (wframe.h,
     * WF_OPEN); the fifth argument is a placeholder */
    if (str$compare_eql(&argv[3], &k_warm) == 0)
        return run_edit(&argv[1], &argv[2], NULL);
    /* a OneNote section is read by this program, not by LibreOffice, which
     * cannot read one; a section to a section is a save of the edits beside
     * the profile (run_onesave) */
    if (is_section(&argv[3]) && is_section(&argv[4])) return run_onesave(&argv[3], &argv[2], &argv[4]);
    /* a section to a new page's request: the page added to it, its
     * parameters beside the profile (run_onepage) */
    if (is_section(&argv[3]) && is_page_request(&argv[4])) return run_onepage(&argv[3], &argv[2], &argv[4]);
    /* the host's answer to a cobalt Put Changes the service sent: its
     * outcome beside the profile (run_oneput); the output name is unused */
    if (is_put_answer(&argv[3])) return run_oneput(&argv[3], &argv[2]);
    /* the parameters of a new section: the request that makes it, to the
     * output (run_onenew) */
    if (is_new_request(&argv[3])) return run_onenew(&argv[3], &argv[4]);
    if (is_section(&argv[3])) return run_onenote(&argv[3], &argv[4]);
    if (is_index(&argv[3])) return run_onetoc(&argv[3], &argv[4]);
    return run(&argv[1], &argv[2], &argv[3], &argv[4]);
}

#ifdef _WIN32
/* The longest argument that is looked at, in UTF-16 code units: a command
 * line holds 32767 characters (CreateProcess), so no argument of one has
 * more. */
#define WX_ARG_MAX 32768u

/*
* Function: wmain
*
* Description: The worker's entry on Windows: converts its five arguments from
*              UTF-16 to UTF-8 class D strings and ends the process with the
*              exit code of main_utf8 (quit). A wrong number of arguments, or
*              one that is not valid UTF-16, ends it with WX_ARGS.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       argc       int         -               IN
*       argv       wchar_t **  -               IN/OUT
*
* Side effects: Through main_utf8, quit: changes dsc_nul, g_alias_path, g_all,
*               g_before, g_cb_mark, g_cb_marked, g_diag, g_diag_path and 41
*               more; writes files, pipes or devices; opens or creates files;
*               starts, ends or controls processes and jobs; starts threads;
*               loads libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Arguments by the program's own conversion (text.c); their length is bounded
*
* Copyright: (C) Bruli, 2026
*
*/
int wmain(int argc, wchar_t **argv)
{
    struct dsc$descriptor a[5];
    int i;
    /* a segmentation fault is reported with its stack (in the note for the
     * service, once main_utf8 has set it), then ends the worker as ever */
    dsc_fault_init();
    if (argc != 5) quit(WX_ARGS);
    for (i = 0; i < 5; i++) {
        /* Arguments arrive as UTF-16; LibreOffice wants UTF-8 URLs. The
         * conversion is the program's own (text.c, "UTF-8 <-> UTF-16"),
         * strict: an argument that is empty, is not UTF-16 or does not fit
         * a string ends the worker.
         *
         * Where an argument ends is Windows' word - the 0 it put there. It
         * is looked for no further than a command line can be long (32767
         * characters, CreateProcess); an argument without an end by then is
         * none. */
        struct dsc64$descriptor units;
        size_t n = 0;
        while (n < WX_ARG_MAX && argv[i][n]) n++;
        dsc_init(&a[i]);
        if (n == 0 || n == WX_ARG_MAX ||
            !$VMS_STATUS_SUCCESS(dsc64_view(&units, argv[i], n * sizeof(wchar_t))) ||
            !$VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&a[i], &units, 0)))
            quit(WX_ARGS);
    }
    quit(main_utf8(argc, a));
    return 0;
}
#else
/*
* Function: main
*
* Description: The arguments are the system's strings (NUL-terminated, measured
*              with z_len): each is copied into a class D string here, at the
*              door, and from then on the worker has descriptors only.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       int       -               IN
*       argv       char **   -               IN/OUT
*
* Side effects: Through main_utf8, quit: changes dsc_nul, g_alias_path, g_all,
*               g_before, g_cb_mark, g_cb_marked, g_diag, g_diag_path and 41
*               more; writes files, pipes or devices; opens or creates files;
*               starts, ends or controls processes and jobs; starts threads;
*               loads libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int main(int argc, char **argv)
{
    struct dsc$descriptor a[5];
    int i;
    /* as on Windows (wmain) */
    dsc_fault_init();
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
