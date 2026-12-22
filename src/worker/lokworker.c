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
#include "dscacc.h"   /* every byte and element through its descriptor (rule 21) */
#include "wopiblk.h"   /* the server's control block ids */
#include "buf.h"
#include "wframe.h"
#include "font.h"
#include "text.h"
#include "json.h"     /* the sidebar's reports (sb_report) */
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
*   2026-12-13  Bruli       Claude       Its check of path strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_url(struct dsc$descriptor *out, const struct dsc$descriptor *path)
{
    DSC_IN(out);
    DSC_IN(path);
    static const $DESCRIPTOR(k_scheme, "file://");
    static const $DESCRIPTOR(k_slash, "/");
    static const $DESCRIPTOR(hx, "0123456789ABCDEF");
    char t_[96];
    struct dsc$descriptor t, piece;
    size_t i, k = 0;
    unsigned int c;
    /* a Windows path ("C:\...") gets the third slash of file:///C:/ */
    int lead = path->dsc$w_length && ch_at(path, 0) != '/' && ch_at(path, 0) != '\\';
    if (!$VMS_STATUS_SUCCESS(lead ? str$concat(out, &k_scheme, &k_slash, DSC_END) : str$copy_dx(out, &k_scheme)))
        return 0;
    /* collected in t and appended in pieces, not one STR$APPEND per byte;
     * every character read and written through its descriptor */
    dsc_view(&t, t_, sizeof t_);
    for (i = 0; i < path->dsc$w_length; i++) {
        c = ch_at(path, i);
        if (k + 3 > sizeof t_) {
            dsc_part(&piece, &t, 0, (unsigned short) k);
            if (!$VMS_STATUS_SUCCESS(str$append(out, &piece))) return 0;
            k = 0;
        }
        if (c == '\\') c = '/';
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
            c == '_' || c == '~' || c == '/' || c == ':') {
            ch_put(&t, k++, c);
        } else {
            ch_put(&t, k++, '%');
            ch_put(&t, k++, ch_at(&hx, c >> 4));
            ch_put(&t, k++, ch_at(&hx, c & 15u));
        }
    }
    dsc_part(&piece, &t, 0, (unsigned short) k);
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
static DWORD g_load_err_[2];
static const $ARRAY(g_load_err, g_load_err_);   /* each code by index */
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
*               Changes g_load_dirs_err and g_load_err_.
*               Loads libraries into the process (LoadLibraryExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void *load_lo(const struct dsc$descriptor *lodir)
{
    DSC_IN(lodir);
    static const $DESCRIPTOR(k_merged, "\\mergedlo.dll");
    static const $DESCRIPTOR(k_app, "\\sofficeapp.dll");
    static const struct dsc$descriptor *const names_[] = { &k_merged, &k_app };
    static const $ARRAY(names, names_);
    $DESCRIPTOR_D(wdir);
    HMODULE h = NULL;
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
    /* the libraries in order, the first that loads; why each did not is
     * kept by its place (diag_load) */
    for (i = 0; !h && i < 2u; i++) {
        $DESCRIPTOR_D(p);
        $DESCRIPTOR_D(wp);
        if ($VMS_STATUS_SUCCESS(str$concat(&p, lodir, (const struct dsc$descriptor *) arr_ptr(&names, i), DSC_END)) &&
            to_utf16(&wp, &p)) {
            h = LoadLibraryExW(WZ(&wp), NULL,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!h) arr_set_u32(&g_load_err, i, (uint32_t) GetLastError());
        } else {
            arr_set_u32(&g_load_err, i, ERROR_NOT_ENOUGH_MEMORY);
        }
        str$free1_dx(&p);
        str$free1_dx(&wp);
    }
    return (void *) h;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    typedef struct { DWORD code; const struct dsc$descriptor *text; } known_t;
    static const known_t known_[] = {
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
    static const $ARRAY(known, known_);
    known_t k;
    unsigned i;
    int found = 0;
    str$append(&g_diag, &k_blank);
    dsc_append_u64(&g_diag, e);
    /* the code's words, where it is one of the known */
    for (i = 0; !found && i < arr_count(&known); i++) {
        arr_get(&k, sizeof k, &known, i);
        found = k.code == e;
        if (found) str$concat(&g_diag, &g_diag, &k_open, k.text, &k_close, DSC_END);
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
    static const struct dsc$descriptor *const names_[] = { &n_merged, &n_app };
    static const $ARRAY(names, names_);
    unsigned i, shown = 0;
    if (g_diag.dsc$w_length) str$append(&g_diag, &k_join);
    str$concat(&g_diag, &g_diag, what, &k_sep, DSC_END);
    if (g_load_dirs_err) {
        str$append(&g_diag, &n_dirs);
        diag_code(g_load_dirs_err);
        return;
    }
    for (i = 0; i < 2u; i++) {
        if (arr_u32(&g_load_err, i)) {
            if (shown++) str$append(&g_diag, &k_comma);
            str$append(&g_diag, (const struct dsc$descriptor *) arr_ptr(&names, i));
            diag_code(arr_u32(&g_load_err, i));
        }
    }
    if (arr_u32(&g_load_err, 0) == ERROR_DLL_INIT_FAILED || arr_u32(&g_load_err, 1) == ERROR_DLL_INIT_FAILED) {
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void *load_lo(const struct dsc$descriptor *lodir)
{
    DSC_IN(lodir);
    static const $DESCRIPTOR(k_merged, "/libmergedlo.so");
    static const $DESCRIPTOR(k_app, "/libsofficeapp.so");
    static const struct dsc$descriptor *const names_[] = { &k_merged, &k_app };
    static const $ARRAY(names, names_);
    unsigned i;
    void *h = NULL;
    /* the libraries in order, the first that loads */
    for (i = 0; !h && i < 2u; i++) {
        $DESCRIPTOR_D(p);
        if ($VMS_STATUS_SUCCESS(str$concat(&p, lodir, (const struct dsc$descriptor *) arr_ptr(&names, i), &dsc_nul,
                                           DSC_END)))
            h = dlopen(dsc_z(&p), RTLD_NOW | RTLD_LOCAL);
        str$free1_dx(&p);
    }
    return h;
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
 * and why. It is searched for more than once before that (loop_call.h,
 * LOOP_SEARCHES): right after the service had started, a worker's search
 * missed it, and that worker's spreadsheet hung.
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
* Side effects: Through loop_because, loop_take: changes g_loop, g_loop_class,
*               g_loop_cut, g_loop_done, g_loop_orig, g_loop_others,
*               g_loop_searches, g_loop_tid and 2 more.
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
                                       or NULL, n0: tell when it is done           */
    LO_SELTEXT,                     /* doc, view -> said: the selected text        */
    LO_PASTE,                       /* doc, view, text: data, n0: bytes, more: its
                                       type (NULL: plain text)                     */
    LO_PARTS,                       /* office, doc, view: the workbook's sheets ->
                                       g_sheets (sheets_take)                      */
    LO_CLIENT,                      /* doc, view, n[0..1]: the zoom (0: unchanged),
                                       n[2..5]: the area, text: the headers' command
                                       -> said: the headers                         */
    LO_PAGES,                       /* doc -> said: the page rectangles            */
    LO_TEXTSEL,                     /* doc, view, n[0..2]: what, x, y              */
    LO_DOCSIZE,                     /* doc, alt: the view to ask (-1: the current
                                       one) -> wide, high                          */
    LO_THUMB,                       /* doc: a presentation's view for the pictures
                                       of its slides (g_thumb) -> view            */
    LO_SETPART,                     /* doc, view, part: the view goes to the slide */
    LO_PARTMODE,                    /* doc, view, n0: the view shows its slides (0)
                                       or their notes pages (1, LOK_PARTMODE_NOTES) */
    LO_DIALOG,                      /* doc, view, text: an event for a widget of the
                                       view's sidebar (sendDialogEvent, window 0) */
    LO_FREE                         /* office, text: a string LibreOffice returned */
} lo_op;

typedef struct lo_call {
    lo_op op;
    lok_office *office;
    lok_doc *doc;
    const char *text, *more;
    int view;
    int n0, n1, n2, n3, n4, n5;     /* the call's numbers, in the order its
                                       LibreOffice function takes them (lo_do):
                                       six fields of their own, not an array a
                                       place could be computed into           */
    int part;                       /* LO_TILE: the slide to paint, -1: none;
                                       LO_SETPART: the slide to go to        */
    int alt;                        /* LO_TILE: an editor's view of a
                                       presentation - the view that paints a
                                       slide the editor's view is not on
                                       (g_thumb); -1: none (a reading view's,
                                       which paints every slide as the part
                                       it is)                                */
    int slide_only;                 /* LO_TILE: the editor's view shows the notes
                                       page of its slide (WF_ARG_NOTES): its slide
                                       is painted as the others are, by g_thumb */
    int other;                      /* LO_UNO: another view of the document,
                                       to switch from (lo, uno_other); -1:
                                       there is none                         */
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
typedef struct {
    unsigned char hidden;            /* hidden, as LibreOffice says           */
    unsigned char len;               /* bytes of its name                     */
    char name[WF_SHEET_NAME_MAX];
} wsheet;
static struct {
    int cur;
    unsigned n;
    wsheet sheet_[WF_PARTS_MAX];     /* each by index: g_sheet              */
} g_sheets;
static const $ARRAY(g_sheet, g_sheets.sheet_);
static void sheets_fill(lo_call *c);
static int uno_other(int view);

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
*               registerCallback, saveAs, sendDialogEvent,
*               setClientVisibleArea, setClientZoom, setOptionalFeatures,
*               setPart, setPartMode, setTextSelection, setView), which changes
*               the document or LibreOffice's state.
*               Through sheets_fill: changes g_sheets.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: slides painted by the right view; LO_THUMB, LO_SETPART
*   2026-12-17  Bruli       Claude       Commands: the view switched to from another; LibreOffice's error text
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       Notes pages and the sidebar (LO_PARTMODE, LO_DIALOG); the size of a named view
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
        if (!c->data || !c->data->dsc64$pq_pointer || c->n0 <= 0 || c->n1 <= 0 ||
            (uint64_t) c->n0 * (uint64_t) c->n1 * 4u > c->data->dsc64$q_length)
            return 0;
        /* An editor's slide - one of those there are now: another editor
         * may have deleted the one the page asked for a moment ago, and
         * g_parts is only as fresh as the last WF_SYNC - is painted by the
         * editor's own view where that is on it, so that the text being
         * typed, which only that view has, is in the picture. Any other
         * slide - the pictures beside it - by the view that is there for
         * them (g_thumb), which paintPartTile moves there and back - and
         * so is the editor's slide while the editor's view shows the
         * slide's notes page (c->slide_only, WF_ARG_NOTES): that view
         * would paint the notes page in the picture of the slide. */
        if (c->part >= 0 && c->alt >= 0) {
            if (c->part >= c->doc->pClass->getParts(c->doc)) return 0;
            if (c->doc->pClass->getPart(c->doc) == c->part && !c->slide_only) {
                c->doc->pClass->paintTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->n0, c->n1,
                                          c->n2, c->n3, c->n4, c->n5);
                return 1;
            }
            c->doc->pClass->setView(c->doc, c->alt);
        }
        if (c->part >= 0)
            c->doc->pClass->paintPartTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->part, 0, c->n0,
                                          c->n1, c->n2, c->n3, c->n4, c->n5);
        else
            c->doc->pClass->paintTile(c->doc, (unsigned char *) c->data->dsc64$pq_pointer, c->n0, c->n1, c->n2,
                                      c->n3, c->n4, c->n5);
        return 1;
    case LO_KEY:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postKeyEvent(c->doc, c->n0, c->n1, c->n2);
        return 1;
    case LO_MOUSE:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postMouseEvent(c->doc, c->n0, c->n1, c->n2, c->n3, c->n4, c->n5);
        return 1;
    case LO_FONTS:
        c->doc->pClass->registerCallback(c->doc, fonts_cb, NULL);
        return 1;
    case LO_FONTLIST:
        c->said = c->doc->pClass->getCommandValues(c->doc, c->text);
        return c->said != NULL;
    case LO_UNO:
        /* postUnoCommand does not send the command to the current view: it
         * dispatches it to the desktop's active frame, and to the desktop
         * itself - which takes none of the editors' commands - where there
         * is no active frame (comphelper::dispatchCommand, LibreOffice
         * 25.8). setView makes the view's frame the active one, but only
         * when it switches: for the view that is current already it returns
         * before that step (SfxLokHelper::setView). And an editor's view is
         * current from its creation on (LO_VIEW_NEW), which does not take
         * the step either - createView does not set the active frame. So
         * the view is switched to from another one (c->other: the load-time
         * view, which no editor has, or another editor's), and setView
         * makes its frame the active one. On Linux the commands arrived
         * without it (LibreOffice 24.2, every test); on the Windows server
         * no command did anything - Bold, Italic, the font - while typing
         * worked, and the dispatcher's save was never answered (README,
         * "Where LibreOffice does not say that a save is done"): a command
         * that went to the desktop is what that looks like. */
        if (c->other >= 0 && c->doc->pClass->getView(c->doc) == c->view)
            c->doc->pClass->setView(c->doc, c->other);
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->postUnoCommand(c->doc, c->text, c->more, c->n0 != 0);
        /* LibreOffice's word on the dispatch: an empty text, or "Failed to
         * dispatch <command>" - doc_postUnoCommand empties the text first
         * (LibreOffice 25.8). A string of LibreOffice's: the caller gives it
         * back (uno_refused). Only where the caller named the office. */
        if (c->office && LOK_HAS(c->office, lok_office_class, getError)) c->said = c->office->pClass->getError(c->office);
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
        if (c->n0) c->doc->pClass->setClientZoom(c->doc, c->n0, c->n0, c->n1, c->n1);
        c->doc->pClass->setClientVisibleArea(c->doc, c->n2, c->n3, c->n4, c->n5);
        c->said = c->doc->pClass->getCommandValues(c->doc, c->text);
        return c->said != NULL;
    case LO_PAGES:
        /* of the document, not of a view: every view shows the same
         * layout of a text */
        c->said = c->doc->pClass->getPartPageRectangles(c->doc);
        return c->said != NULL;
    case LO_TEXTSEL:
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->setTextSelection(c->doc, c->n0, c->n1, c->n2);
        return 1;
    case LO_DOCSIZE:
        /* of the current view - a presentation's view, set first where
         * the caller named one (c->alt): its size is the notes page's
         * while it shows them (WF_ARG_NOTES), the slides' otherwise */
        if (c->alt >= 0) c->doc->pClass->setView(c->doc, c->alt);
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
    case LO_PARTMODE:
        /* per view: the view's document becomes the notes pages, of their
         * own size, and the other views keep the slides (LibreOffice 24.2,
         * two views tried); LOK_PARTMODE_NOTES is 1 */
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->setPartMode(c->doc, c->n0);
        return 1;
    case LO_DIALOG:
        /* window 0: the sidebar of the view that is current - so the view
         * is made current first (lokworker.c, "The sidebar"). A LibreOffice
         * without the member takes no event, and the caller refuses the
         * command. */
        if (!LOK_HAS(c->doc, lok_doc_class, sendDialogEvent)) return 0;
        c->doc->pClass->setView(c->doc, c->view);
        c->doc->pClass->sendDialogEvent(c->doc, 0ULL, c->text);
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
*   2026-12-17  Bruli       Claude       other = -1
*
* Copyright: (C) Bruli, 2026
*
*/
static void lo_init(lo_call *c, lo_op op, lok_office *office, lok_doc *doc)
{
    mem_fill(c, 0, sizeof *c);
    c->part = -1;
    c->alt = -1;
    c->other = -1;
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
*   2026-12-17  Bruli       Claude       LO_UNO: the view to switch from (uno_other)
*
* Copyright: (C) Bruli, 2026
*
*/
static int lo(lo_call *c)
{
    /* the view a command's view is switched from (lo_do, LO_UNO): chosen
     * here, in the frame loop's thread, which keeps the list of views */
    if (c->op == LO_UNO) c->other = uno_other(c->view);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fonts_cb(int type, const char *payload, void *data)
{
    int none = 0;
    struct dsc64$descriptor pay;    /* the payload, measured once (dsc64_from_z) */
    struct dsc64$descriptor fonts, part, more64;
    size_t n, a, b;
    (void) data;
    if (type != LOKCB_FONTS_MISSING || !payload) return;
    if (!__atomic_compare_exchange_n(&g_fonts_state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    /* every byte of the payload read through its descriptor, the result
     * written through g_fonts' */
    dsc64_from_z(&pay, payload);
    dsc64_view(&fonts, g_fonts, sizeof g_fonts);
    n = (size_t) pay.dsc64$q_length;
    /* the names are what stands between the brackets; a text without
     * them is taken as it is */
    for (a = 0; a < n && rd_u8(&pay, a) != '['; a++) {}
    for (b = n; b > a && rd_u8(&pay, b - 1u) != ']'; b--) {}
    if (a < n && b > a + 1) {
        a++;
        b--;
    } else {
        a = 0;
        b = n;
    }
    while (a < b && rd_u8(&pay, a) == ' ') a++;
    while (b > a && rd_u8(&pay, b - 1u) == ' ') b--;
    n = b - a;
    if (n > FONTS_MAX) {
        /* too long for a log line: whole names only, as far as they fit -
         * back to the end of a name (a quotation mark before a comma), or
         * failing that to the start of a character */
        static const $DESCRIPTOR(more, ", ...");
        size_t k;
        n = FONTS_MAX;
        for (k = n; k > 1 && !(rd_u8(&pay, a + k - 1u) == '"' && rd_u8(&pay, a + k) == ','); k--) {}
        if (k > 1) n = k;
        else
            while (n && (rd_u8(&pay, a + n) & 0xC0u) == 0x80u) n--;
        /* n bytes of the payload from offset a, then the mark: g_fonts has
         * room for it behind FONTS_MAX bytes (its declaration), and wr_set
         * checks both stores against it */
        dsc64_part(&part, &pay, a, n);
        wr_set(&fonts, 0, &part);
        dsc64_of(&more64, &more);
        wr_set(&fonts, n, &more64);
        n += more.dsc$w_length;
    } else {
        dsc64_part(&part, &pay, a, n);
        wr_set(&fonts, 0, &part);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void fontlist_names(const struct dsc64$descriptor *answer, struct dsc$descriptor *out)
{
    DSC64_IN(answer);
    DSC_IN(out);
    static const $DESCRIPTOR(k_eol, "\n");
    /* the answer's bytes, each read through its descriptor (rd_u8), every
     * index against n; a name gathered in t through t's */
    size_t n = answer->dsc64$pq_pointer ? (size_t) answer->dsc64$q_length : 0, i = 0, k, j;
    char t_[256];
    struct dsc$descriptor t, name;
    unsigned int ch, e;
    int objects = 0, arrays = 0, full = 0;
    dsc_view(&t, t_, sizeof t_);
    while (!full && i < n) {
        ch = rd_u8(answer, i++);
        if (ch == '{') objects++;
        else if (ch == '}') objects--;
        else if (ch == '[') arrays++;
        else if (ch == ']') arrays--;
        else if (ch == '"') {
            k = 0;
            while (i < n && rd_u8(answer, i) != '"') {
                if (rd_u8(answer, i) == '\\' && i + 1 < n) {
                    e = rd_u8(answer, i + 1u);
                    if (e == '"' || e == '\\' || e == '/') {
                        if (k < sizeof t_) ch_put(&t, k++, e);
                    } else if (k + 1 < sizeof t_) {
                        ch_put(&t, k++, '\\');
                        ch_put(&t, k++, e);
                    }
                    i += 2;
                } else {
                    if (k < sizeof t_) ch_put(&t, k++, rd_u8(answer, i));
                    i++;
                }
            }
            if (i < n) i++;                                   /* the closing mark */
            for (j = i; j < n && (rd_u8(answer, j) == ' ' || rd_u8(answer, j) == '\t' || rd_u8(answer, j) == '\r' ||
                                  rd_u8(answer, j) == '\n'); j++) {}
            /* a key of the font list's object (two objects deep, in no
             * array) is a name: appended while the list has room */
            if (objects == 2 && arrays == 0 && j < n && rd_u8(answer, j) == ':' && k) {
                full = (size_t) out->dsc$w_length + k + 1 > FONTLIST_MAX;
                if (!full) {
                    dsc_part(&name, &t, 0, (unsigned short) k);
                    str$concat(out, out, &name, &k_eol, DSC_END);
                }
            }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_same(const struct dsc$descriptor *x, const struct dsc$descriptor *y)
{
    DSC_IN(x);
    DSC_IN(y);
    size_t an = x->dsc$w_length, bn = y->dsc$w_length, i = 0, j = 0, same = 0;
    int differ = 0;
    /* both names read through their descriptors, character by character,
     * blanks and hyphens left out, until one ends or two differ */
    while (!differ && (i < an || j < bn)) {
        while (i < an && (ch_at(x, i) == ' ' || ch_at(x, i) == '-')) i++;
        while (j < bn && (ch_at(y, j) == ' ' || ch_at(y, j) == '-')) j++;
        if (i < an && j < bn) {
            differ = font_lower((char) ch_at(x, i)) != font_lower((char) ch_at(y, j));
            i++;
            j++;
            same++;
        } else {
            differ = i < an || j < bn;
        }
    }
    /* a name of blanks and hyphens alone is nobody's name */
    return !differ && same > 0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_listed(const struct dsc$descriptor *list, const struct dsc$descriptor *name)
{
    DSC_IN(list);
    DSC_IN(name);
    struct dsc$descriptor line;
    size_t len = list->dsc$w_length, from = 0, i;
    int found = 0;
    /* each line of the list as a string of its own, up to its line feed
     * (read through the list's descriptor) or the end */
    for (i = 0; !found && i <= len; i++) {
        if (i == len || ch_at(list, i) == '\n') {
            dsc_part(&line, list, from, i - from);
            found = i > from && font_same(&line, name);
            from = i + 1;
        }
    }
    return found;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    if (n >= 2 && ch_at(&said, 0) == '"' && ch_at(&said, n - 1u) == '"') {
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
            for (first = a; first < b && ch_at(&said, first) != ';'; first++) {}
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
    static const $DESCRIPTOR(k_lf, "\n");
    struct dsc64$descriptor name, last, units;
    unsigned k, c;
    int same = 1, end = 0;
    (void) tm;
    (void) type;
    /* the face name and the one before it, each code unit read and written
     * through its field's descriptor (both are LF_FACESIZE units long) */
    dsc64_view(&name, lf->lfFaceName, sizeof lf->lfFaceName);
    dsc64_view(&last, l->last, sizeof l->last);
    /* the family again (it comes once per script): the same units up to
     * the end of the name or of the field */
    for (k = 0; same && !end && k < LF_FACESIZE; k++) {
        c = rd_le16(&name, 2u * k);
        same = c == rd_le16(&last, 2u * k);
        end = c == 0;
    }
    /* a vertical variant ("@") or the family again tells nothing new */
    if (rd_le16(&name, 0) != L'@' && !same) {
        for (k = 0; k < LF_FACESIZE - 1 && rd_le16(&name, 2u * k); k++) wr_le16(&last, 2u * k, rd_le16(&name, 2u * k));
        wr_le16(&last, 2u * k, 0);
        if (k) {
            /* The name as UTF-8, by the program's own conversion (text.c,
             * "UTF-8 <-> UTF-16") - strictly: a family whose name is not
             * UTF-16 (a surrogate without its other half) is left out,
             * where WideCharToMultiByte put U+FFFD for it.
             *
             * The name and its line feed are stored with dsc_put - which
             * checks each against the room's length, whatever the test
             * before it says. */
            $DESCRIPTOR_D(u8);
            dsc64_part(&units, &name, 0, (uint64_t) k * sizeof(wchar_t));
            if ($VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&u8, &units, 0)) && u8.dsc$w_length &&
                l->n + (size_t) u8.dsc$w_length + 1 <= FONTLIST_MAX && dsc_put(&l->room, l->n, &u8) &&
                dsc_put(&l->room, l->n + u8.dsc$w_length, &k_lf))
                l->n += (size_t) u8.dsc$w_length + 1;
            str$free1_dx(&u8);
        }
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
            struct dsc64$descriptor file;
            $DESCRIPTOR_D(wpath);
            size_t k = 0;
            /* a file, not a folder nor a link: its name's length, read a
             * code unit at a time through the field's descriptor */
            if (add && !(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                dsc64_view(&file, fd.cFileName, sizeof fd.cFileName);
                while (k < MAX_PATH && rd_le16(&file, 2u * k)) k++;
                /* <directory>\ and the name, both as Windows has them: the
                 * directory without its terminator, the name with one */
                if (k < MAX_PATH &&
                    wdir.dsc$w_length >= sizeof(wchar_t) &&
                    (dsc_part(&head, &wdir, 0, (size_t) wdir.dsc$w_length - sizeof(wchar_t)), 1) &&
                    $VMS_STATUS_SUCCESS(dsc64_text(&name, &file, 0, (k + 1) * sizeof(wchar_t))) &&
                    $VMS_STATUS_SUCCESS(str$concat(&wpath, &head, &name, DSC_END)))
                    add(WZ(&wpath), FR_PRIVATE, NULL);
                str$free1_dx(&wpath);
            }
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
*               fonts_take and 4 more: changes dsc_nul, g_before, g_diag,
*               g_load_dirs_err, g_load_err_, g_loop, g_loop_class, g_loop_cut
*               and 13 more; writes files, pipes or devices; opens or creates
*               files; loads libraries into the process.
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

/* a rectangle LibreOffice reports, in twips: where it begins and how large
 * it is - four numbers by name, not an array a place could be computed into
 * (README, coding standard 21) */
typedef struct {
    int x, y, w, h;
} vrect;

/*
* Function: wf_rect4
*
* Description: The rectangle r into the frame b: its four numbers, x, y, w and
*              h, each as WF_SYNCED has them (wframe.h).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       r          vrect *   const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (every access through its descriptor)
*   2026-12-18  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void wf_rect4(buf *b, const vrect *r)
{
    BLK_IN(b, buf);
    wf_i32(b, r->x);
    wf_i32(b, r->y);
    wf_i32(b, r->w);
    wf_i32(b, r->h);
}

/* an invalidated area: where (twips), the slot of the view it was reported
 * to - NULL for the load-time view (a spreadsheet's are the view's own:
 * WF_SYNC) - and a presentation's slide (below) */
typedef struct {
    vrect r;
    const void *who;
    int part;
} varea;

#define MAX_RECT 256
static varea g_rect_[MAX_RECT];
static const $ARRAY(g_rect, g_rect_);    /* each area read and written by index */
static int g_nrect;
static int g_all;                   /* the whole document was invalidated  */
/* A presentation's (from 0.53.0): the slide of each area (varea.part), as
 * LibreOffice names it (LOK_FEATURE_PART_IN_INVALIDATION_CALLBACK,
 * LO_EDIT_BEGIN); -1 where it named none. And for every slide a count of the areas reported
 * for it - the page paints the picture of a slide beside the slide again
 * when its count has moved (wframe.h, WF_SYNCED). Counted by place: a
 * slide that is added or deleted moves the places of the ones after it,
 * and the page then paints all of them again anyway (editor.js). */
static uint32_t g_slide_chg_[WF_PARTS_MAX];
static const $ARRAY(g_slide_chg, g_slide_chg_);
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
static int g_views_[MAX_VIEWS];
static const $ARRAY(g_views, g_views_);   /* each id read and written by index */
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int view_known(uint32_t v)
{
    int i, known = 0;
    for (i = 0; !known && i < g_nviews; i++) known = (uint32_t) arr_int(&g_views, (size_t) i) == v;
    return known;
}

/*
* Function: uno_other
*
* Description: A view of the document other than view, for a command's view to
*              be switched to from (lo_do, LO_UNO): the load-time view, which
*              no editor has; for the load-time view itself the first editor's
*              view, or a presentation's view for its pictures; -1 if the
*              document has no other view.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       view       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: the view a command's view is switched from
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int uno_other(int view)
{
    int i, other = -1;
    if (view != g_view0) other = g_view0;
    for (i = 0; other < 0 && i < g_nviews; i++)
        if (arr_int(&g_views, (size_t) i) != view) other = arr_int(&g_views, (size_t) i);
    if (other < 0 && g_thumb >= 0 && g_thumb != view) other = g_thumb;
    return other;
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
* Side effects: Changes g_nviews and g_views_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void view_forget(uint32_t v)
{
    int i, found = -1;
    for (i = 0; found < 0 && i < g_nviews; i++)
        if ((uint32_t) arr_int(&g_views, (size_t) i) == v) found = i;
    /* the last one takes its place */
    if (found >= 0) {
        g_nviews--;
        arr_set_int(&g_views, (size_t) found, arr_int(&g_views, (size_t) g_nviews));
    }
}

/* set when input (key, mouse, UNO command) was posted since the last save,
 * so the next save has to make sure LibreOffice has applied it (WF_SAVE).
 * Only the frame loop thread touches it, so it needs no lock. */
static int g_input_pending;

/* the state of one command as a view was last told it: its bytes, and how
 * many (NO_STATE: none yet) */
typedef struct {
    unsigned short len;
    char val[WF_STATE_VALUE_MAX];
} vstate;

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
    vrect cur;                           /* in twips                           */
    unsigned nsel;
    vrect sel_[WF_SEL_MAX];              /* the selection, rectangle by rectangle
                                            (each by index: ARR_OF)            */
    vstate st_[WF_STATES];               /* the commands' states (ARR_OF)      */
    /* a spreadsheet's (wframe.h, WF_SYNCED): the cell cursor - "hidden"
     * while the cell is being edited, when LibreOffice reports it as
     * EMPTY and the text cursor is the one to show -, the address and
     * the content of the cell, as the name box and the formula bar of a
     * spreadsheet show them */
    int cell_set, cell_hidden;
    vrect cell;                          /* in the view's twips                */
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
    vrect gsel;                          /* in twips of the slide              */
    /* a presentation's, from 0.54.0. The view shows its slide's notes page
     * (WF_ARG_NOTES): set by the frame loop under the lock before the view
     * is switched, so that the size LibreOffice then reports is taken as
     * this view's alone (edit_cb, LOKCB_DOC_SIZE). */
    int notes;
    /* The view's sidebar ("The sidebar", below): the deck that is open in
     * it, SBD_NONE, SBD_TRANSITIONS or SBD_ANIMATIONS - the frame loop's
     * alone - and what LibreOffice last reported of the widgets that are
     * looked at (sb_report, under the lock): sb_seq moves with every report
     * of the view's sidebar, and each widget keeps the sb_seq of its last
     * report, so that a wait can tell a report that came after an event
     * from one that came before it. */
    int sb_deck;
    uint32_t sb_seq;
    int vl_n;                            /* variant_list: its entries          */
    uint32_t vl_seq;
    int el_n;                            /* effect_list: its rows              */
    uint32_t el_seq;
    int ae_on;                           /* add_effect: enabled                */
    uint32_t ae_seq;
    unsigned an_n;                       /* custom_animation_list: its entries, */
    int an_sel;                          /* the one selected (-1: none)        */
    uint32_t an_seq;
    unsigned short an_len_[WF_ANIMS_MAX];/* each one's text: its bytes in      */
    char an_txt_[WF_ANIMS_MAX * WF_ANIM_TEXT_MAX];  /* its slot of WF_ANIM_TEXT_MAX */
} view_state;
static view_state g_vs_[MAX_VIEWS];
static const $ARRAY(g_vs, g_vs_);        /* a slot by index: arr_ref (a slot is
                                            some 15 KB, and its address is the
                                            one LibreOffice's reports name)   */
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
/* a widget of a window LibreOffice describes as JSON - for the worker the
 * view's sidebar ("The sidebar"): a whole window's tree, or
 * {"jsontype": "sidebar", "action": "update", "id": 0, "control": {...}} */
#define LOKCB_JSDIALOG         46

/* the decks of a view's sidebar that are opened ("The sidebar") */
enum { SBD_NONE = 0, SBD_TRANSITIONS = 1, SBD_ANIMATIONS = 2 };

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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    size_t n = result->dsc64$pq_pointer ? (size_t) result->dsc64$q_length : 0, i;
    /* the key, searched for in the 64-bit text (dsc64_find) */
    uint64_t at = dsc64_find(result, 0, &key);
    if (at == DSC64_NONE) return 0;
    i = (size_t) at + key.dsc$w_length;
    while (i < n && (rd_u8(result, i) == ' ' || rd_u8(result, i) == ':')) i++;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int info_hidden(const struct dsc64$descriptor *info)
{
    DSC64_IN(info);
    static const $DESCRIPTOR(key, "\"visible\"");
    size_t n = info->dsc64$pq_pointer ? (size_t) info->dsc64$q_length : 0, i;
    uint64_t at = dsc64_find(info, 0, &key);
    int hidden = 0;
    /* past the key, the blanks, the colon and a quotation mark: "0" or
     * "false" - each character read through the descriptor */
    if (at != DSC64_NONE) {
        for (i = (size_t) at + key.dsc$w_length;
             i < n && (rd_u8(info, i) == ' ' || rd_u8(info, i) == ':' || rd_u8(info, i) == '"'); i++) {}
        hidden = i < n && (rd_u8(info, i) == '0' || rd_u8(info, i) == 'f');
    }
    return hidden;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sheets_fill(lo_call *c)
{
    lok_doc *d = c->doc;
    int n, i, info_ok = LOK_HAS(d, lok_doc_class, getPartInfo);
    int give = LOK_HAS(c->office, lok_office_class, freeError);
    struct dsc64$descriptor name_d, info_d, room, part;
    wsheet sh;
    size_t k;
    char *name, *info;
    d->pClass->setView(d, c->view);
    g_sheets.cur = d->pClass->getPart(d);
    n = d->pClass->getParts(d);
    if (n < 0 || (unsigned) n > WF_PARTS_MAX) n = 0;
    g_sheets.n = (unsigned) n;
    for (i = 0; i < n; i++) {
        name = d->pClass->getPartName(d, i);
        info = info_ok ? d->pClass->getPartInfo(d, i) : NULL;
        /* LibreOffice's two strings get their descriptors here, where they
         * arrive, and are read through them; they go back to it at the end
         * of this pass of the loop. The sheet is made in sh and stored into
         * its place in the table */
        dsc64_from_z(&name_d, name);
        dsc64_from_z(&info_d, info);
        k = (size_t) name_d.dsc64$q_length;
        if (k > WF_SHEET_NAME_MAX) {
            k = WF_SHEET_NAME_MAX;
            while (k && (rd_u8(&name_d, k) & 0xC0u) == 0x80u) k--;
        }
        /* k is at most the name's length and at most the field's size */
        mem_fill(&sh, 0, sizeof sh);
        dsc64_view(&room, sh.name, sizeof sh.name);
        dsc64_part(&part, &name_d, 0, k);
        wr_set(&room, 0, &part);
        sh.len = (unsigned char) k;
        sh.hidden = (unsigned char) (info && info_hidden(&info_d));
        arr_put(&g_sheet, (size_t) i, &sh, sizeof sh);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t sheets_take(lok_office *office, lok_doc *doc, uint32_t view)
{
    lo_call c;
    uint64_t h = 1469598103934665603ull;
    struct dsc64$descriptor name;
    wsheet sh;
    unsigned i, k;
    lo_init(&c, LO_PARTS, office, doc);
    c.view = (int) view;
    lo(&c);
#define FNV(b) (h = (h ^ (unsigned char) (b)) * 1099511628211ull)
    FNV(g_sheets.cur); FNV(g_sheets.cur >> 8); FNV(g_sheets.n); FNV(g_sheets.n >> 8);
    for (i = 0; i < g_sheets.n; i++) {
        /* each sheet copied out of the table, its name read through a view */
        arr_get(&sh, sizeof sh, &g_sheet, i);
        dsc64_view(&name, sh.name, sh.len);
        FNV(sh.hidden);
        FNV(sh.len);
        for (k = 0; k < sh.len; k++) FNV(rd_u8(&name, k));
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t chg_hash(uint64_t h, unsigned n)
{
    unsigned i, k;
    uint32_t chg;
    if (n > WF_PARTS_MAX) n = WF_PARTS_MAX;
    for (i = 0; i < n; i++) {
        chg = arr_u32(&g_slide_chg, i);
        for (k = 0; k < 4; k++) h = (h ^ (unsigned char) (chg >> (8 * k))) * 1099511628211ull;
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rect_mine(unsigned i, int sheet, int deck, const view_state *v)
{
    varea a;
    arr_get(&a, sizeof a, &g_rect, i);
    return sheet ? a.who == (const void *) v : deck ? a.part < 0 || a.part == g_sheets.cur : 1;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
            wsheet sh;
            arr_get(&sh, sizeof sh, &g_sheet, i);
            dsc_view(&have, sh.name, sh.len);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    int blank;
    mem_fill(px, 0, sizeof px);
    dsc64_view(&px_d, px, sizeof px);
    lo_init(&c, LO_TILE, office, doc);
    c.view = view;
    c.data = &px_d;
    c.n0 = PROBE_PX; c.n1 = PROBE_PX;
    c.n2 = 0; c.n3 = 0;
    c.n4 = PROBE_PX * 15; c.n5 = PROBE_PX * 15;
    if (g_kind == WF_KIND_SLIDES) c.part = 0;
    if (!lo(&c)) return 1;                 /* nothing to tell from */
#ifdef WOPI_TEST_BLANK
    /* Only in a build for the tests (test/Makefile, lokworker-blank): the
     * tile as LibreOffice 25.8 and later paint it on Windows */
    for (i = 0; i < sizeof px; i += 4) wr_le32(&px_d, i, 0xFF000000u);
    wr_le32(&px_d, 0, 0xFFFFFFFFu);
#endif
    /* every pixel but the first opaque black, the first one not black: the
     * blank tile - each pixel read through the block's descriptor as the
     * 32-bit number of its four bytes B, G, R, A */
    blank = (rd_le32(&px_d, 0) & 0x00FFFFFFu) != 0u;
    for (i = 4; blank && i < sizeof px; i += 4) blank = rd_le32(&px_d, i) == 0xFF000000u;
    return !blank;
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
static wf_rect g_prect_[WF_PAGES_MAX];      /* x, y, w, h of each page    */
static const $ARRAY(g_prect, g_prect_);     /* each read and written by index */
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
* Side effects: Changes g_prect_, g_prect_h and g_prect_w.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    wf_rect rc, prev;
    int down = 1;
    if (dw == g_prect_w && dh == g_prect_h) return;
    g_prect_w = dw;
    g_prect_h = dh;
    g_nprect = 0;
    lo_init(&c, LO_PAGES, office, doc);
    if (!lo(&c)) return;
    said = c.said;
    dsc64_from_z(&list, said);
    while (down && g_nprect < WF_PAGES_MAX && wf_page_next(&list, &at, &rc)) {
        /* the pages go down the document; one above the one before is a
         * list this code does not understand, and none is taken */
        if (g_nprect) arr_get(&prev, sizeof prev, &g_prect, g_nprect - 1u);
        down = !g_nprect || rc.y >= prev.y;
        if (down) arr_put(&g_prect, g_nprect++, &rc, sizeof rc);
        else g_nprect = 0;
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rects      dsc$descriptor_a *  const           IN
*       pixels     dsc64$descriptor *  -               IN/OUT
*       cw         int                 -               IN
*       ch         int                 -               IN
*       tx         int                 -               IN
*       ty         int                 -               IN
*       tw         int                 -               IN
*       th         int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pixels is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The pixels' check made once, not twice
*
* Copyright: (C) Bruli, 2026
*
*/
static void outside_clear(const struct dsc$descriptor_a *rects, struct dsc64$descriptor *pixels, int cw, int ch, int tx,
                          int ty, int tw, int th)
{
    DSC64_IN(pixels);
    ARR_IN(rects);
    struct dsc64$descriptor line, part;
    wf_rect pg;
    unsigned p = 0, n = (unsigned) arr_count(rects);
    int row, from, to, have;
    /* the rows and columns below are computed from cw and ch: they must lie
     * inside the block, whose size the descriptor says; each row is a part
     * of it, and what is cleared a part of the row (dsc64_part, dsc64_fill) */
    if (n && cw > 0 && ch > 0 && pixels->dsc64$pq_pointer &&
        (uint64_t) cw * (uint64_t) ch * 4u <= pixels->dsc64$q_length) {
        for (row = 0; row < ch; row++) {
            /* the twips the row covers: [y0, y1) */
            int64_t y0 = ty + (int64_t) row * th / ch, y1 = ty + (int64_t) (row + 1) * th / ch;
            dsc64_part(&line, pixels, (uint64_t) row * (uint64_t) cw * 4u, (uint64_t) cw * 4u);
            /* the rows go down, and so do the pages: the ones that end above
             * this row are passed for good */
            have = 0;
            while (!have && p < n) {
                arr_get(&pg, sizeof pg, rects, p);
                have = (int64_t) pg.y + pg.h > y0;
                if (!have) p++;
            }
            if (!have || (int64_t) pg.y >= y1) {
                dsc64_fill(&line, 0);
            } else {
                /* within the row: the columns before the page's left edge
                 * and from its right edge on */
                for (from = 0; from < cw && tx + (int64_t) (from + 1) * tw / cw <= (int64_t) pg.x; from++) {}
                for (to = from; to < cw && tx + (int64_t) to * tw / cw < (int64_t) pg.x + pg.w; to++) {}
                if (from > 0) {
                    dsc64_part(&part, &line, 0, (uint64_t) from * 4u);
                    dsc64_fill(&part, 0);
                }
                if (to < cw) {
                    dsc64_part(&part, &line, (uint64_t) to * 4u, (uint64_t) (cw - to) * 4u);
                    dsc64_fill(&part, 0);
                }
            }
        }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int cb_int(const struct dsc64$descriptor *pay, size_t *at)
{
    DSC64_IN(pay);
    size_t n = pay->dsc64$pq_pointer ? (size_t) pay->dsc64$q_length : 0, i = *at;
    int v = 0, neg = 0;
    /* each character read through the payload's descriptor */
    while (i < n && (rd_u8(pay, i) == ' ' || rd_u8(pay, i) == ',')) i++;
    if (i < n && rd_u8(pay, i) == '-') { neg = 1; i++; }
    while (i < n && rd_u8(pay, i) >= '0' && rd_u8(pay, i) <= '9') {
        /* signed overflow is undefined in C: the value stops growing
         * before it could happen (the digits are still read past) */
        v = v < 100000000 ? v * 10 + (int) (rd_u8(pay, i) - '0') : 999999999;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static view_state *view_slot(uint32_t id)
{
    view_state *v = (view_state *) 0, *s;
    size_t i;
    /* each slot in its place in the table (arr_ref: its address is the one
     * LibreOffice's reports name) */
    for (i = 0; !v && i < MAX_VIEWS; i++) {
        s = (view_state *) arr_ref(&g_vs, i, sizeof(view_state));
        if (s->id >= 0 && (uint32_t) s->id == id) v = s;
    }
    return v;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A presentation's notes page and sidebar: none to begin with
*
* Copyright: (C) Bruli, 2026
*
*/
static void view_open(void *slot, int id)
{
    view_state *v = (view_state *) slot;
    struct dsc$descriptor_a st;
    vstate none;
    int i;
    /* every command's state: none yet */
    mem_fill(&none, 0, sizeof none);
    none.len = NO_STATE;
    ARR_OF(st, v->st_);
    RECT_LOCK();
    v->seq = 1;
    v->cur_set = v->cur_hidden = 0;
    v->nsel = 0;
    for (i = 0; i < WF_STATES; i++) arr_put(&st, (size_t) i, &none, sizeof none);
    v->cell_set = v->cell_hidden = 0;
    v->addr_len = v->fx_len = 0;
    v->fx_cut = 0;
    v->doc_w = v->doc_h = 0;
    v->zoom_px = v->zoom_tw = 0;
    v->sheets_hash = 0;
    v->read = 0;
    v->gsel_set = 0;
    v->notes = 0;
    v->sb_deck = SBD_NONE;
    v->sb_seq = v->vl_seq = v->el_seq = v->ae_seq = v->an_seq = 0;
    v->vl_n = v->el_n = v->ae_on = 0;
    v->an_n = 0;
    v->an_sel = -1;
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
 * The sidebar (from 0.54.0). A slide's transition and its animations are
 * set in LibreOffice's sidebar and nowhere else: no command takes them
 * (sd/sdi has none, 24.2 to 25.8), and LibreOffice's own pages drive the
 * sidebar for it - each view has one, described to the view as JSON
 * (LOKCB_JSDIALOG) and worked by events for its widgets (sendDialogEvent,
 * window 0: the sidebar of the current view). The worker does the same
 * for the editor's view, with a handful of widgets and fixed events of
 * its own (sb_event); the page never names a widget or an event.
 *
 * What the worker reads of the reports is what tells it that an event
 * did what it was meant to: how many variants the list of the chosen
 * transition has, how many rows the list of effects of a category, whether
 * an animation can be added - and, for the page, the slide's animations
 * as LibreOffice lists them. A report of one widget is
 *     {"jsontype": "sidebar", "action": "update", "id": 0,
 *      "control": {"id": "variant_list", "type": "listbox", "enabled": true,
 *                  "entries": ["Left to Right", ...], ...}}
 * (24.2); the lists of animations and effects have objects as entries,
 * {"text": "Shape 'Title': First slide", "selected": true, "row": 0}. A
 * whole window's tree comes when a deck opens and is not read: the
 * widgets that matter report themselves right after it (seen with 24.2).
 * The JSON is read by the strict reader of the host's answers (json.h):
 * the nested parts each as a document of its own (json_val.raw).
 */

/* what sb_report gathers of one report: whether it is an update and its
 * control's text (a view of the payload, given by address: a descriptor
 * stays out of the struct, README coding standard 6) */
typedef struct sb_top {
    int update;
    int has_control;
    struct dsc64$descriptor *control;
} sb_top;

/* ... of the control: its id, whether it is enabled, and its entries */
typedef struct sb_ctl {
    char id_[40];
    unsigned id_len;
    int enabled;
    int has_entries;
    struct dsc64$descriptor *entries;
} sb_ctl;

/* ... and of a list of animations, before it goes into the view's slot */
typedef struct sb_list {
    unsigned n;
    int sel;
    unsigned short len_[WF_ANIMS_MAX];
    char txt_[WF_ANIMS_MAX * WF_ANIM_TEXT_MAX];
    int cur_sel;                    /* the entry being read: "selected"     */
} sb_list;

/*
* Function: sb_top_member
*
* Description: json_members callback for a report of the sidebar: notes an
*              "action" of "update" and takes the text of its "control". Other
*              members are passed over. Always 1: the reader goes on.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_top_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    static const $DESCRIPTOR(k_action, "action");
    static const $DESCRIPTOR(k_update, "update");
    static const $DESCRIPTOR(k_control, "control");
    sb_top *t = (sb_top *) ctx;
    if (str$compare_eql(key, &k_action) == 0 && v->type == J_STR) t->update = str$compare_eql(&v->str, &k_update) == 0;
    if (str$compare_eql(key, &k_control) == 0 && v->type == J_OBJ) {
        dsc64_part(t->control, &v->raw, 0, v->raw.dsc64$q_length);
        t->has_control = 1;
    }
    return 1;
}

/*
* Function: sb_ctl_member
*
* Description: json_members callback for a report's control: its "id" (if it
*              fits the field: the ids looked at are short), "enabled" and the
*              text of its "entries". Always 1.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_ctl_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    static const $DESCRIPTOR(k_id, "id");
    static const $DESCRIPTOR(k_enabled, "enabled");
    static const $DESCRIPTOR(k_entries, "entries");
    sb_ctl *c = (sb_ctl *) ctx;
    struct dsc64$descriptor field, from;
    if (str$compare_eql(key, &k_id) == 0 && v->type == J_STR && v->str.dsc$w_length <= sizeof c->id_) {
        dsc64_view(&field, c->id_, sizeof c->id_);
        dsc64_of(&from, &v->str);
        wr_set(&field, 0, &from);
        c->id_len = v->str.dsc$w_length;
    }
    if (str$compare_eql(key, &k_enabled) == 0) c->enabled = v->type == J_TRUE;
    if (str$compare_eql(key, &k_entries) == 0 && v->type == J_ARR) {
        dsc64_part(c->entries, &v->raw, 0, v->raw.dsc64$q_length);
        c->has_entries = 1;
    }
    return 1;
}

/*
* Function: sb_count
*
* Description: json_values callback that counts the elements of an array.
*              Always 1.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       ctx        void *      -               IN/OUT
*       index      uint32_t    -               IN
*       v          json_val *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*   2026-12-19  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_count(void *ctx, uint32_t index, const json_val *v)
{
    BLK_IN(v, json_val);
    (void) index;
    (void) v;
    (*(int *) ctx)++;
    return 1;
}

/*
* Function: sb_anim_member
*
* Description: json_members callback for one entry of the list of animations:
*              its "text" into the next slot of the list (cut at
*              WF_ANIM_TEXT_MAX bytes between two characters), and whether it
*              is "selected". Always 1.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ctx        void *            -               IN/OUT
*       key        dsc$descriptor *  const           IN
*       v          json_val *        const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_anim_member(void *ctx, const struct dsc$descriptor *key, const json_val *v)
{
    DSC_IN(key);
    BLK_IN(v, json_val);
    static const $DESCRIPTOR(k_text, "text");
    static const $DESCRIPTOR(k_selected, "selected");
    sb_list *l = (sb_list *) ctx;
    struct dsc64$descriptor all, slot, from;
    struct dsc$descriptor_a lens;
    size_t n;
    ARR_OF(lens, l->len_);
    if (str$compare_eql(key, &k_text) == 0 && v->type == J_STR) {
        /* the bytes that fit, ending where a character ends */
        dsc64_of(&from, &v->str);
        n = v->str.dsc$w_length;
        if (n > WF_ANIM_TEXT_MAX) {
            n = WF_ANIM_TEXT_MAX;
            while (n && (rd_u8(&from, n) & 0xC0u) == 0x80u) n--;
        }
        dsc64_part(&from, &from, 0, n);
        dsc64_view(&all, l->txt_, sizeof l->txt_);
        dsc64_part(&slot, &all, (uint64_t) l->n * WF_ANIM_TEXT_MAX, WF_ANIM_TEXT_MAX);
        wr_set(&slot, 0, &from);
        arr_set_u16(&lens, l->n, (uint32_t) n);
    }
    if (str$compare_eql(key, &k_selected) == 0) l->cur_sel = v->type == J_TRUE;
    return 1;
}

/*
* Function: sb_anim_entry
*
* Description: json_values callback for the entries of the list of animations:
*              each object read into the next slot (sb_anim_member) as long as
*              there is one - WF_ANIMS_MAX are passed on, the rest counted out.
*              0 for an entry that is not an object or not one JSON object.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       ctx        void *      -               IN/OUT
*       index      uint32_t    -               IN
*       v          json_val *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if v is not a
*               valid json_val.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*   2026-12-21  Bruli       Claude       One course: an entry past the last slot is no early return (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_anim_entry(void *ctx, uint32_t index, const json_val *v)
{
    BLK_IN(v, json_val);
    sb_list *l = (sb_list *) ctx;
    struct dsc$descriptor_a lens;
    int ok = v->type == J_OBJ;
    (void) index;
    ARR_OF(lens, l->len_);
    /* one more than fit is an entry like the others, only not kept */
    if (ok && l->n < WF_ANIMS_MAX) {
        arr_set_u16(&lens, l->n, 0u);
        l->cur_sel = 0;
        ok = json_members(&v->raw, sb_anim_member, l);
        if (ok && l->cur_sel) l->sel = (int) l->n;
        l->n++;
    }
    return ok;
}

/* the widgets of the sidebar the worker looks at (sb_report) */
enum { SB_OTHER, SB_VARIANTS, SB_EFFECTS, SB_ADD, SB_ANIMS };

/*
* Function: sb_store
*
* Description: What a report said of the sidebar's widget what (SB_*, not
*              SB_OTHER) into the slot of view v, with the next sb_seq: the
*              number of a list's entries (count), whether the button that adds
*              an effect is enabled, or the slide's animations (list), of which
*              the page is told (WF_SYNCED). Under the lock, which it takes.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       v          view_state *  -               IN/OUT
*       what       int           -               IN
*       count      int           -               IN
*       enabled    int           -               IN
*       list       sb_list *     const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New: out of sb_report
*
* Copyright: (C) Bruli, 2026
*
*/
static void sb_store(view_state *v, int what, int count, int enabled, const sb_list *list)
{
    struct dsc64$descriptor all, slot, from;
    struct dsc$descriptor_a lens, vlens;
    unsigned i;
    RECT_LOCK();
    v->sb_seq++;
    if (what == SB_VARIANTS) {
        v->vl_n = count;
        v->vl_seq = v->sb_seq;
    } else if (what == SB_EFFECTS) {
        v->el_n = count;
        v->el_seq = v->sb_seq;
    } else if (what == SB_ADD) {
        v->ae_on = enabled;
        v->ae_seq = v->sb_seq;
    } else {
        /* the list, slot by slot, and a change of the view's state: the
         * page shows it (WF_SYNCED) */
        ARR_OF(lens, list->len_);
        ARR_OF(vlens, v->an_len_);
        dsc64_view(&all, v->an_txt_, sizeof v->an_txt_);
        for (i = 0; i < list->n; i++) {
            dsc64_view(&from, list->txt_, sizeof list->txt_);
            dsc64_part(&from, &from, (uint64_t) i * WF_ANIM_TEXT_MAX, arr_u16(&lens, i));
            dsc64_part(&slot, &all, (uint64_t) i * WF_ANIM_TEXT_MAX, WF_ANIM_TEXT_MAX);
            wr_set(&slot, 0, &from);
            arr_set_u16(&vlens, i, arr_u16(&lens, i));
        }
        v->an_n = list->n;
        v->an_sel = list->sel;
        v->an_seq = v->sb_seq;
        v->seq++;
    }
    RECT_UNLOCK();
}

/*
* Function: sb_report
*
* Description: A report of view v's sidebar (LOKCB_JSDIALOG, its payload in
*              pay): an update of one of the widgets the worker looks at goes
*              into the view's slot with the next sb_seq - the number of a
*              list's entries, whether a button is enabled, the slide's
*              animations. Anything else, and JSON that does not read, is
*              passed over. Called in LibreOffice's thread; the slot is written
*              under the lock.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       v          view_state *        -               IN/OUT
*       pay        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pay is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*   2026-12-21  Bruli       Claude       One course, the view's slot written by sb_store (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sb_report(view_state *v, const struct dsc64$descriptor *pay)
{
    DSC64_IN(pay);
    static const $DESCRIPTOR(k_variants, "variant_list");
    static const $DESCRIPTOR(k_effects, "effect_list");
    static const $DESCRIPTOR(k_add, "add_effect");
    static const $DESCRIPTOR(k_anims, "custom_animation_list");
    struct dsc64$descriptor control, entries;
    struct dsc$descriptor id;
    sb_top top;
    sb_ctl ctl;
    sb_list list;
    int ok, count = 0, what = SB_OTHER;
    dsc64_init(&control);
    dsc64_init(&entries);
    mem_fill(&top, 0, sizeof top);
    mem_fill(&ctl, 0, sizeof ctl);
    top.control = &control;
    ctl.entries = &entries;
    ok = json_members(pay, sb_top_member, &top) && top.update && top.has_control &&
         json_members(&control, sb_ctl_member, &ctl);
    if (ok) {
        dsc_view(&id, ctl.id_, ctl.id_len);
        if (str$compare_eql(&id, &k_variants) == 0) what = SB_VARIANTS;
        else if (str$compare_eql(&id, &k_effects) == 0) what = SB_EFFECTS;
        else if (str$compare_eql(&id, &k_add) == 0) what = SB_ADD;
        else if (str$compare_eql(&id, &k_anims) == 0) what = SB_ANIMS;
    }
    /* the entries read before the lock is taken: the reader allocates */
    if (what == SB_VARIANTS || what == SB_EFFECTS) {
        ok = !ctl.has_entries || json_values(&entries, sb_count, &count);
    } else if (what == SB_ANIMS) {
        mem_fill(&list, 0, sizeof list);
        list.sel = -1;
        ok = !ctl.has_entries || json_values(&entries, sb_anim_entry, &list);
    }
    if (ok && what != SB_OTHER) sb_store(v, what, count, ctl.enabled, &list);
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
* Side effects: Changes g_all, g_cb_seen, g_doc_h, g_doc_w, g_nrect, g_rect_,
*               g_save_done, g_save_ok and g_slide_chg_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: each area's slide and count, the selected shape
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       The sidebar's reports (sb_report); a notes page's size is its view's alone
*
* Copyright: (C) Bruli, 2026
*
*/
static void edit_cb(int type, const char *payload, void *data)
{
    view_state *v = (view_state *) data;
    /* The payload is LibreOffice's C string. It gets its descriptor here,
     * at the door (measured once), and is read below through it: numbers by
     * cb_int at the offset "at", pieces as views (dsc64_text, dsc64_part),
     * single characters by rd_u8 against its length. */
    struct dsc64$descriptor pay, field, part;
    struct dsc$descriptor_a sel, st;
    size_t len, at = 0;
    unsigned int first;             /* its first character; 0 if it is empty */
    int x = 0, y = 0, w = 0, h = 0, whole;
    varea area;
    vrect rect;
    vstate state;
    dsc64_from_z(&pay, payload);
    len = (size_t) pay.dsc64$q_length;
    first = len ? rd_u8(&pay, 0) : 0u;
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
            while (at < len && (rd_u8(&pay, at) == ' ' || rd_u8(&pay, at) == ',')) at++;
            if (at < len && rd_u8(&pay, at) >= '0' && rd_u8(&pay, at) <= '9') part = cb_int(&pay, &at);
        }
        area.who = v;
        area.part = part;
        RECT_LOCK();
        if (part >= 0 && part < (int) WF_PARTS_MAX)
            arr_set_u32(&g_slide_chg, (size_t) part, arr_u32(&g_slide_chg, (size_t) part) + 1u);
        if (slides && part >= 0 && whole && g_nrect < MAX_RECT) {
            /* all of one slide: an area as large as it - not the whole
             * document, which is every slide (WF_SYNC) */
            area.r.x = 0;
            area.r.y = 0;
            area.r.w = (int) g_doc_w;
            area.r.h = (int) g_doc_h;
            arr_put(&g_rect, (size_t) g_nrect++, &area, sizeof area);
        } else if (whole || g_all || g_nrect >= MAX_RECT) {
            g_all = 1;                            /* whole document, or too many: repaint all */
        } else {
            area.r.x = x;
            area.r.y = y;
            area.r.w = w;
            area.r.h = h;
            arr_put(&g_rect, (size_t) g_nrect++, &area, sizeof area);
        }
        RECT_UNLOCK();
        break;
    }
    case LOKCB_DOC_SIZE:
        /* a spreadsheet says "" after a cell was cleared: nothing to take.
         * The size of a view that shows the notes pages (WF_ARG_NOTES) is
         * that view's alone: the slides stay the size they are for every
         * other view, and for the pictures beside them. */
        w = cb_int(&pay, &at); h = cb_int(&pay, &at);
        if (w <= 0 || h <= 0) return;
        RECT_LOCK();
        if (!v || !v->notes) {
            g_doc_w = w;
            g_doc_h = h;
        }
        if (v) { v->doc_w = w; v->doc_h = h; }
        RECT_UNLOCK();
        break;
    case LOKCB_JSDIALOG:
        /* the view's sidebar ("The sidebar"); the load-time view and the
         * view of the pictures open none */
        if (v) sb_report(v, &pay);
        break;
    case LOKCB_CELL_CURSOR: {
        /* "x, y, w, h, column, row" - the last two are not needed: the
         * address comes on its own (LOKCB_CELL_ADDRESS) */
        int hidden = first == 'E';
        if (!v) return;
        if (!hidden) { x = cb_int(&pay, &at); y = cb_int(&pay, &at); w = cb_int(&pay, &at); h = cb_int(&pay, &at); }
        RECT_LOCK();
        v->cell_hidden = hidden;
        if (!hidden) {
            v->cell.x = x;
            v->cell.y = y;
            v->cell.w = w;
            v->cell.h = h;
        }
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
            while (n && (rd_u8(&pay, n) & 0xC0u) == 0x80u) n--;
        }
        /* n bytes of the payload into the slot's field: both through their
         * descriptors (n is at most the payload's length and at most the
         * room; wr_set checks the second) */
        dsc64_part(&part, &pay, 0, n);
        RECT_LOCK();
        if (type == LOKCB_CELL_FORMULA) {
            dsc64_view(&field, v->fx, sizeof v->fx);
            wr_set(&field, 0, &part);
            v->fx_len = (unsigned short) n;
            v->fx_cut = cut;
        } else {
            dsc64_view(&field, v->addr, sizeof v->addr);
            wr_set(&field, 0, &part);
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
        v->cur.x = x;
        v->cur.y = y;
        v->cur.w = w;
        v->cur.h = h;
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
        if (v->gsel_set) {
            v->gsel.x = x;
            v->gsel.y = y;
            v->gsel.w = w;
            v->gsel.h = h;
        }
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
        int more = 1;
        if (!v) return;
        ARR_OF(sel, v->sel_);
        RECT_LOCK();
        /* rectangle after rectangle, a semicolon between two; one without
         * a digit in it ends the list, and so does the room for them */
        while (more && n < WF_SEL_MAX) {
            while (at < len && (rd_u8(&pay, at) == ' ' || rd_u8(&pay, at) == ';')) at++;
            more = at < len && ((rd_u8(&pay, at) >= '0' && rd_u8(&pay, at) <= '9') || rd_u8(&pay, at) == '-');
            if (more) {
                rect.x = cb_int(&pay, &at);
                rect.y = cb_int(&pay, &at);
                rect.w = cb_int(&pay, &at);
                rect.h = cb_int(&pay, &at);
                arr_put(&sel, n++, &rect, sizeof rect);
            }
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
        for (eq = k; eq < n && rd_u8(&pay, eq) != '='; eq++) {}
        if (eq == n || !$VMS_STATUS_SUCCESS(dsc64_text(&name, &pay, k, eq - k))) return;
        idx = wf_state_index(&name);
        if (idx < 0) return;
        vn = n - eq - 1;
        if (vn > WF_STATE_VALUE_MAX) vn = WF_STATE_VALUE_MAX;
        /* the value as a part of the payload, copied into the state's field
         * (wr_set: the field's size as the bound), and the state into its
         * place in the slot's table */
        dsc64_part(&value, &pay, eq + 1, vn);
        dsc64_view(&field, state.val, sizeof state.val);
        wr_set(&field, 0, &value);
        state.len = (unsigned short) vn;
        ARR_OF(st, v->st_);
        RECT_LOCK();
        arr_put(&st, (size_t) idx, &state, sizeof state);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
     * function through its descriptor (rd_u8), every index checked against
     * n; a name gathered through t's */
    size_t n = answer->dsc64$pq_pointer ? (size_t) answer->dsc64$q_length : 0, i, k;
    uint64_t at = dsc64_find(answer, 0, &key);
    char t_[100];
    struct dsc$descriptor t, name;
    int longer, list = at != DSC64_NONE;
    dsc_view(&t, t_, sizeof t_);
    /* the array after the key - not past the object the key is in */
    for (i = list ? (size_t) at + key.dsc$w_length : n; list && i < n && rd_u8(answer, i) != '['; i++)
        list = rd_u8(answer, i) != '{' && rd_u8(answer, i) != '}';
    for (i++; list && i < n && rd_u8(answer, i) != ']'; i++) {
        if (rd_u8(answer, i) == '"') {
            k = 0;
            longer = 0;
            for (i++; i < n && rd_u8(answer, i) != '"'; i++) {
                if (rd_u8(answer, i) == '\\' && i + 1 < n) i++;
                if (k < sizeof t_) ch_put(&t, k++, rd_u8(answer, i));
                else longer = 1;
            }
            if (k && !longer && (size_t) out->dsc$w_length + k + 1 <= STYLES_MAX) {
                dsc_part(&name, &t, 0, (unsigned short) k);
                str$concat(out, out, &name, &k_eol, DSC_END);
            }
        }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t hdr_skip(const struct dsc64$descriptor *text, size_t i)
{
    DSC64_IN(text);
    size_t n = text->dsc64$pq_pointer ? (size_t) text->dsc64$q_length : 0;
    /* each character read through the text's descriptor */
    while (i < n && (rd_u8(text, i) == ' ' || rd_u8(text, i) == '\n' || rd_u8(text, i) == '\r' ||
                     rd_u8(text, i) == '\t' || rd_u8(text, i) == ',')) i++;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int header_list(buf *b, const struct dsc64$descriptor *text, const struct dsc$descriptor *key)
{
    BLK_IN(b, buf);
    DSC64_IN(text);
    DSC_IN(key);
    /* the answer's bytes, read in this function through its descriptor
     * (rd_u8), every index against n; a label gathered through lab's */
    size_t n = text->dsc64$pq_pointer ? (size_t) text->dsc64$q_length : 0, i, at_n = 0;
    uint64_t found = dsc64_find(text, 0, key);
    uint32_t count = 0;
    int first = 1;
    if (found == DSC64_NONE) return 0;
    i = hdr_skip(text, (size_t) found + key->dsc$w_length);
    if (i >= n || rd_u8(text, i) != ':') return 0;
    i = hdr_skip(text, i + 1);
    if (i >= n || rd_u8(text, i) != '[') return 0;
    for (i++;;) {
        char label[WF_HDR_LABEL_MAX];
        struct dsc$descriptor lab;
        size_t llen = 0;
        int have_text = 0, have_size = 0, text_num = 0;
        int64_t num = 0, size = 0;
        dsc_view(&lab, label, sizeof label);
        i = hdr_skip(text, i);
        if (i >= n) return 0;
        if (rd_u8(text, i) == ']') break;
        if (rd_u8(text, i) != '{') return 0;
        for (i++;;) {
            /* a member: "name": value */
            size_t k0, k1;
            int is_text, is_size;
            i = hdr_skip(text, i);
            if (i >= n) return 0;
            if (rd_u8(text, i) == '}') { i++; break; }
            if (rd_u8(text, i) != '"') return 0;
            for (k0 = ++i; i < n && rd_u8(text, i) != '"'; i++)
                if (rd_u8(text, i) == '\\') i++;
            if (i >= n) return 0;
            k1 = i++;
            is_text = k1 - k0 == 4 && rd_u8(text, k0) == 't' && rd_u8(text, k0 + 1) == 'e' && rd_u8(text, k0 + 2) == 'x' && rd_u8(text, k0 + 3) == 't';
            is_size = k1 - k0 == 4 && rd_u8(text, k0) == 's' && rd_u8(text, k0 + 1) == 'i' && rd_u8(text, k0 + 2) == 'z' && rd_u8(text, k0 + 3) == 'e';
            i = hdr_skip(text, i);
            if (i >= n || rd_u8(text, i) != ':') return 0;
            i = hdr_skip(text, i + 1);
            if (i >= n) return 0;
            if (rd_u8(text, i) == '"') {
                /* a string: a label is kept, backslash and all that it
                 * stands before taken as the character itself */
                for (i++; i < n && rd_u8(text, i) != '"'; i++) {
                    if (rd_u8(text, i) == '\\' && i + 1 < n) i++;
                    if (is_text && llen < sizeof label) ch_put(&lab, llen++, rd_u8(text, i));
                }
                if (i >= n) return 0;
                i++;
                if (is_text) { have_text = 1; text_num = 0; }
            } else if (rd_u8(text, i) == '-' || (rd_u8(text, i) >= '0' && rd_u8(text, i) <= '9')) {
                int neg = rd_u8(text, i) == '-';
                int64_t v = 0;
                for (i += neg; i < n && rd_u8(text, i) >= '0' && rd_u8(text, i) <= '9'; i++)
                    if (v < 0x7FFFFFFF) v = v * 10 + (rd_u8(text, i) - '0');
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
                while (i < n && (depth > 0 || (rd_u8(text, i) != ',' && rd_u8(text, i) != '}'))) {
                    if (rd_u8(text, i) == '"') {
                        for (i++; i < n && rd_u8(text, i) != '"'; i++)
                            if (rd_u8(text, i) == '\\') i++;
                    } else if (rd_u8(text, i) == '[' || rd_u8(text, i) == '{') {
                        if (++depth > 32) return 0;
                    } else if (rd_u8(text, i) == ']' || rd_u8(text, i) == '}') {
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
                /* a number where a label was expected: its digits (the
                 * label is far longer than the ten digits of 2^31) */
                $DESCRIPTOR_D(digits);
                dsc_append_u64(&digits, num < 0 ? 0u : (uint64_t) num);
                llen = digits.dsc$w_length < sizeof label ? digits.dsc$w_length : sizeof label;
                dsc_part(&l, &digits, 0, llen);
                (void) dsc_put(&lab, 0, &l);
                str$free1_dx(&digits);
            }
            dsc_part(&l, &lab, 0, (unsigned short) llen);
            wf_str(b, &l);
            wf_i32(b, (int32_t) size);
            count++;
        }
    }
    if (first || b->failed) return 0;
    /* the number of entries, now that it is known, where it was left
     * room for (big-endian, as every number of a frame): written through
     * the buffer's descriptor, which checks that the four bytes lie in it */
    wr_be32(&b->d, at_n, count);
    return 1;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_dx(struct dsc64$descriptor *into)
{
    DSC64_IN(into);
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    struct dsc64$descriptor rest;
    uint64_t n = into->dsc64$q_length, got = 0;
    while (got < n) {
        DWORD k = 0;
        /* a pipe read is asked for at most 1 GiB at a time: the count is a
         * DWORD */
        DWORD ask = n - got > 0x40000000u ? 0x40000000u : (DWORD) (n - got);
        /* the part still to come, as a view: its address goes to the
         * system (no arithmetic on the address here) */
        dsc64_part(&rest, into, got, ask);
        if (!ReadFile(h, rest.dsc64$pq_pointer, ask, &k, NULL) || k == 0) return 0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_dx(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    struct dsc64$descriptor rest;
    uint64_t n = data->dsc64$q_length, put = 0;
    while (put < n) {
        DWORD k = 0;
        DWORD ask = n - put > 0x40000000u ? 0x40000000u : (DWORD) (n - put);
        /* the part still to go, as a view: its address goes to the system */
        dsc64_part(&rest, data, put, ask);
        if (!WriteFile(h, rest.dsc64$pq_pointer, ask, &k, NULL) || k == 0) return 0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_dx(struct dsc64$descriptor *into)
{
    DSC64_IN(into);
    struct dsc64$descriptor rest;
    uint64_t n = into->dsc64$q_length, got = 0;
    while (got < n) {
        ssize_t k;
        /* the part still to come, as a view: its address goes to the
         * system (no arithmetic on the address here) */
        dsc64_part(&rest, into, got, n - got);
        k = read(0, rest.dsc64$pq_pointer, (size_t) rest.dsc64$q_length);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_dx(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    struct dsc64$descriptor rest;
    uint64_t n = data->dsc64$q_length, put = 0;
    while (put < n) {
        ssize_t k;
        /* the part still to go, as a view: its address goes to the system */
        dsc64_part(&rest, data, put, n - put);
        k = write(1, rest.dsc64$pq_pointer, (size_t) rest.dsc64$q_length);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    len = rd_be32(&part, 0);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    /* the frame's length, big-endian, through the field's descriptor */
    dsc64_view(&head, len4, sizeof len4);
    wr_be32(&head, 0, len);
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

/*
* Function: reply_refused
*
* Description: The answer to a command LibreOffice said it did not carry out:
*              WF_ACK, the byte 2 and what LibreOffice said (wframe.h). The
*              command was taken - nothing about it is wrong -, and the service
*              writes LibreOffice's words into its log. 1 if written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       said       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if said is not
*               a valid descriptor.
*               Through frame_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: a command LibreOffice did not carry out, said
*
* Copyright: (C) Bruli, 2026
*
*/
static int reply_refused(unsigned int zone, const struct dsc$descriptor *said)
{
    DSC_IN(said);
    buf b;
    int ok;
    buf_init(&b, zone, (size_t) said->dsc$w_length + 16);
    wf_u8(&b, WF_ACK);
    wf_u8(&b, 2);
    wf_str(&b, said);
    ok = !b.failed && frame_write(&b);
    buf_free(&b);
    return ok;
}

/*
* Function: uno_refused
*
* Description: Whether LibreOffice said it did not carry out the command that c
*              posted (lo_do, LO_UNO, with the office named): its error text
*              after the command is not empty - "Failed to dispatch .uno:Bold".
*              The text into said where it is not empty and said is given, at
*              most DIAG_PART_MAX bytes of it. LibreOffice's string is given
*              back either way (LO_FREE), and c->said is NULL after.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          lo_call *         -               IN/OUT
*       said       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if said is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: LibreOffice's word on a command it was given
*
* Copyright: (C) Bruli, 2026
*
*/
static int uno_refused(lo_call *c, struct dsc$descriptor *said)
{
    DSC_IN_OPT(said);
    lo_call f;
    int refused = 0;
    if (c->said) {
        struct dsc64$descriptor text;
        dsc64_from_z(&text, c->said);
        refused = text.dsc64$q_length != 0;
        if (refused && said) {
            struct dsc$descriptor part;
            /* the first DIAG_PART_MAX bytes: dsc64_text clamps to the text;
             * a failed copy only leaves the log line without the words */
            dsc64_text(&part, &text, 0, DIAG_PART_MAX);
            str$copy_dx(said, &part);
        }
        lo_init(&f, LO_FREE, c->office, c->doc);
        f.text = c->said;
        lo(&f);
        c->said = NULL;
    }
    return refused;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int save_view(void)
{
    const view_state *s;
    size_t k;
    int view = -1;
    /* the first slot in use, each in its place in the table */
    for (k = 0; view < 0 && k < MAX_VIEWS; k++) {
        s = (const view_state *) arr_ref(&g_vs, k, sizeof(view_state));
        view = s->id;
    }
    return view >= 0 ? view : g_view0;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    c.n0 = 1;                                   /* tell when it is done */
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

/* ---- the sidebar, driven (see "The sidebar" above) ----------------------- */

#define SB_FIRST_MS  600u           /* the first report after an event        */
#define SB_QUIET_MS  150u           /* ... and then none for this long        */
#define SB_OPEN_MS  4000u           /* a deck that opens: at most this long   */
#define SB_EVENT_MS 1500u           /* an event's reports: at most this long  */
#define SB_LATE_MS   400u           /* the gallery of transitions fills itself */

/* the keys of LibreOffice's that move in the gallery of transitions
 * (vcl/keycodes.hxx): Home goes to its first effect, Down a row of three
 * further, Right to the next one */
#define KEY_HOME_  1028u
#define KEY_DOWN_  1024u
#define KEY_RIGHT_ 1027u

/*
* Function: sb_quiet
*
* Description: Waits until view v's sidebar has reported what came of an event:
*              for its first report at most first_ms, and from then on until
*              none came for SB_QUIET_MS - never longer than max_ms.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       v          view_state *  -               IN/OUT
*       first_ms   unsigned      -               IN
*       max_ms     unsigned      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sb_quiet(view_state *v, unsigned first_ms, unsigned max_ms)
{
    uint64_t start = fine_ms(), last = start, t;
    uint32_t seen, now;
    int moved = 0, done = 0;
    RECT_LOCK();
    seen = v->sb_seq;
    RECT_UNLOCK();
    while (!done && (t = fine_ms()) - start < max_ms) {
        RECT_LOCK();
        now = v->sb_seq;
        RECT_UNLOCK();
        if (now != seen) {
            seen = now;
            moved = 1;
            last = t;
        }
        done = moved ? t - last >= SB_QUIET_MS : t - start >= first_ms;
        if (!done) sleep_ms(5);
    }
}

/*
* Function: sb_event
*
* Description: An event for the widget id of view's sidebar: {"id": id, "cmd":
*              cmd, "data": data, "type": type} through sendDialogEvent
*              (LO_DIALOG). The four are the worker's own constants and numbers
*              - nothing of a page's - and need no escaping. 1 if LibreOffice
*              took it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       id         dsc$descriptor *  const           IN
*       cmd        dsc$descriptor *  const           IN
*       data       dsc$descriptor *  const           IN
*       type       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id, cmd,
*               data or type are not a valid descriptor.
*               Changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_event(lok_office *office, lok_doc *doc, uint32_t view, const struct dsc$descriptor *id,
                    const struct dsc$descriptor *cmd, const struct dsc$descriptor *data,
                    const struct dsc$descriptor *type)
{
    DSC_IN(id);
    DSC_IN(cmd);
    DSC_IN(data);
    DSC_IN(type);
    static const $DESCRIPTOR(k_id, "{\"id\":\"");
    static const $DESCRIPTOR(k_cmd, "\",\"cmd\":\"");
    static const $DESCRIPTOR(k_data, "\",\"data\":\"");
    static const $DESCRIPTOR(k_type, "\",\"type\":\"");
    static const $DESCRIPTOR(k_end, "\"}");
    $DESCRIPTOR_D(json);
    lo_call c;
    int ok = 0;
    if ($VMS_STATUS_SUCCESS(str$concat(&json, &k_id, id, &k_cmd, cmd, &k_data, data, &k_type, type, &k_end, &dsc_nul,
                                       DSC_END))) {
        lo_init(&c, LO_DIALOG, office, doc);
        c.view = (int) view;
        c.text = dsc_z(&json);
        ok = lo(&c);
    }
    str$free1_dx(&json);
    return ok;
}

/*
* Function: sb_number
*
* Description: An event whose data is a number, and a suffix after it: a key
*              code, a row of a list ("3"), an entry of a combo box ("3;"). 1
*              if LibreOffice took it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       id         dsc$descriptor *  const           IN
*       cmd        dsc$descriptor *  const           IN
*       n          unsigned          -               IN
*       suffix     dsc$descriptor *  const           IN
*       type       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id, cmd,
*               suffix or type are not a valid descriptor.
*               Through sb_event: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_number(lok_office *office, lok_doc *doc, uint32_t view, const struct dsc$descriptor *id,
                     const struct dsc$descriptor *cmd, unsigned n, const struct dsc$descriptor *suffix,
                     const struct dsc$descriptor *type)
{
    DSC_IN(id);
    DSC_IN(cmd);
    DSC_IN(suffix);
    DSC_IN(type);
    $DESCRIPTOR_D(data);
    int ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&data, n)) && $VMS_STATUS_SUCCESS(str$append(&data, suffix)) &&
             sb_event(office, doc, view, id, cmd, &data, type);
    str$free1_dx(&data);
    return ok;
}

/*
* Function: sb_seconds
*
* Description: An event that sets a field of seconds - a duration, a delay - to
*              n hundredths of a second: the data "<s>.<hh>", which LibreOffice
*              reads with a point whatever its language (o3tl::toDouble,
*              vcl/jsdialog/executor.cxx). 1 if taken.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       id         dsc$descriptor *  const           IN
*       n          unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if id is not a
*               valid descriptor.
*               Through sb_event: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_seconds(lok_office *office, lok_doc *doc, uint32_t view, const struct dsc$descriptor *id, unsigned n)
{
    DSC_IN(id);
    static const $DESCRIPTOR(k_value, "value");
    static const $DESCRIPTOR(k_spin, "spinfield");
    static const $DESCRIPTOR(k_point, ".");
    static const $DESCRIPTOR(k_zero, "0");
    $DESCRIPTOR_D(data);
    int ok = $VMS_STATUS_SUCCESS(dsc_append_u64(&data, n / 100u)) && $VMS_STATUS_SUCCESS(str$append(&data, &k_point)) &&
             (n % 100u >= 10u || $VMS_STATUS_SUCCESS(str$append(&data, &k_zero))) &&
             $VMS_STATUS_SUCCESS(dsc_append_u64(&data, n % 100u)) &&
             sb_event(office, doc, view, id, &k_value, &data, &k_spin);
    str$free1_dx(&data);
    return ok;
}

/*
* Function: sb_open
*
* Description: View's sidebar shows the deck (SBD_TRANSITIONS, SBD_ANIMATIONS):
*              opened with LibreOffice's commands for it where it is not the
*              deck that is open, and waited for until its widgets have
*              reported themselves. 1 if the deck is open.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       office     lok_office *  -               IN/OUT
*       doc        lok_doc *     -               IN/OUT
*       view       uint32_t      -               IN
*       v          view_state *  -               IN/OUT
*       deck       int           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_open(lok_office *office, lok_doc *doc, uint32_t view, view_state *v, int deck)
{
    static const $DESCRIPTOR(k_show, ".uno:SidebarShow");
    static const $DESCRIPTOR(k_trans, ".uno:SidebarDeck.SdSlideTransitionDeck");
    static const $DESCRIPTOR(k_anim, ".uno:SidebarDeck.SdCustomAnimationDeck");
    lo_call c;
    int ok = 1, opening = v->sb_deck != deck;
    /* the sidebar shown, then the deck in it (24.2: the deck alone opens
     * no sidebar); neither asks anything. The gallery of transitions is
     * filled by a timer of the panel (LateInitCallback), after the first
     * reports: so the wait is for the reports to come to rest. A deck
     * that is open already is left as it is. */
    if (opening && v->sb_deck == SBD_NONE) {
        lo_init(&c, LO_UNO, office, doc);
        c.view = (int) view;
        c.text = dsc_zk(&k_show);
        ok = lo(&c);
        (void) uno_refused(&c, NULL);
    }
    if (opening && ok) {
        lo_init(&c, LO_UNO, office, doc);
        c.view = (int) view;
        c.text = dsc_zk(deck == SBD_TRANSITIONS ? &k_trans : &k_anim);
        ok = lo(&c) && !uno_refused(&c, NULL);
    }
    if (opening && ok) {
        sb_quiet(v, SB_OPEN_MS, SB_OPEN_MS);
        /* the gallery's timer (200 ms in 24.2) may fire after the reports
         * of the opening came to rest: it is given its time, and its own
         * reports theirs */
        if (deck == SBD_TRANSITIONS) {
            sleep_ms(SB_LATE_MS);
            sb_quiet(v, SB_QUIET_MS, SB_EVENT_MS);
        }
        v->sb_deck = deck;
    }
    return ok;
}

/*
* Function: sb_transition
*
* Description: The transition of view's slide: the effect at place effect of
*              LibreOffice's gallery, by its keys - Home to the first, Down by
*              rows of three and Right to its column - and its variant from the
*              list beside the gallery. Each key is a choice the panel applies
*              at once (ValueSet without WB_NO_DIRECTSELECT, LibreOffice 24.2
*              to 25.8); the place is reached in at most seven of them. The
*              list's length, once the reports have come to rest, says whether
*              the gallery is the one the page knows (wf_transition_variants):
*              if it is not - after a second try, for a gallery that was not
*              yet filled - why says so and 0 is returned. 1 if the transition
*              was set.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       v          view_state *      -               IN/OUT
*       effect     unsigned          -               IN
*       variant    unsigned          -               IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why is not a
*               valid descriptor.
*               Through sb_number: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_transition(lok_office *office, lok_doc *doc, uint32_t view, view_state *v, unsigned effect,
                         unsigned variant, struct dsc$descriptor *why)
{
    DSC_IN(why);
    static const $DESCRIPTOR(k_icons, "transitions_icons");
    static const $DESCRIPTOR(k_keypress, "keypress");
    static const $DESCRIPTOR(k_area, "drawingarea");
    static const $DESCRIPTOR(k_variants, "variant_list");
    static const $DESCRIPTOR(k_selected, "selected");
    static const $DESCRIPTOR(k_combo, "combobox");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(m_gallery, "the gallery of transitions is not the one of LibreOffice 24.2: the effect at "
                                        "place ");
    static const $DESCRIPTOR(m_has, " has variants: ");
    static const $DESCRIPTOR(m_not, ", not ");
    unsigned k, want = wf_transition_variants(effect), tries;
    int ok, have = -1;
    ok = sb_open(office, doc, view, v, SBD_TRANSITIONS);
    /* Twice at most: keys that reached a gallery not yet filled did
     * nothing, and the same keys again do what they are meant to; in a
     * gallery that is another one they land where they landed the first
     * time, and the list's length says so again. */
    for (tries = 0; ok && (unsigned) have != want && tries < 2; tries++) {
        if (tries) sleep_ms(SB_LATE_MS);
        ok = sb_number(office, doc, view, &k_icons, &k_keypress, KEY_HOME_, &k_none, &k_area);
        for (k = 0; ok && k < effect / 3u; k++)
            ok = sb_number(office, doc, view, &k_icons, &k_keypress, KEY_DOWN_, &k_none, &k_area);
        for (k = 0; ok && k < effect % 3u; k++)
            ok = sb_number(office, doc, view, &k_icons, &k_keypress, KEY_RIGHT_, &k_none, &k_area);
        if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
        RECT_LOCK();
        have = v->vl_n;
        RECT_UNLOCK();
    }
    if (!ok) return 0;
    if ((unsigned) have != want) {
        /* a log line (app.c): STR$ statuses are not checked (see dsc.h) */
        str$copy_dx(why, &m_gallery);
        dsc_append_u64(why, effect);
        str$append(why, &m_has);
        dsc_append_u64(why, (uint64_t) have);
        str$append(why, &m_not);
        dsc_append_u64(why, want);
        return 0;
    }
    /* the first variant is chosen with the effect (updateVariants) */
    if (variant > 0) {
        ok = sb_number(office, doc, view, &k_variants, &k_selected, variant, &k_semi, &k_combo);
        if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
    }
    return ok;
}

/*
* Function: sb_animation
*
* Description: An animation added to the shape selected in view: Add, which
*              gives it LibreOffice's first effect and makes it the chosen one;
*              the category; and the effect's row of the category's list
*              - which is first seen to have the rows the page knows
*              (wf_effect_rows); if it has not, the animation that was added is
*              removed again and why says so. 0 also where no shape is selected
*              that an animation could be added to. 1 if added.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       v          view_state *      -               IN/OUT
*       category   unsigned          -               IN
*       row        unsigned          -               IN
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if why is not a
*               valid descriptor.
*               Through sb_event, sb_number: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_animation(lok_office *office, lok_doc *doc, uint32_t view, view_state *v, unsigned category,
                        unsigned row, struct dsc$descriptor *why)
{
    DSC_IN(why);
    static const $DESCRIPTOR(k_add, "add_effect");
    static const $DESCRIPTOR(k_remove, "remove_effect");
    static const $DESCRIPTOR(k_click, "click");
    static const $DESCRIPTOR(k_button, "pushbutton");
    static const $DESCRIPTOR(k_category, "categorylb");
    static const $DESCRIPTOR(k_effects, "effect_list");
    static const $DESCRIPTOR(k_selected, "selected");
    static const $DESCRIPTOR(k_select, "select");
    static const $DESCRIPTOR(k_combo, "combobox");
    static const $DESCRIPTOR(k_tree, "treeview");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(m_shape, "no shape is selected that an animation can be added to");
    static const $DESCRIPTOR(m_list, "the list of effects is not the one of LibreOffice 24.2: the category ");
    static const $DESCRIPTOR(m_has, " has rows: ");
    static const $DESCRIPTOR(m_not, ", not ");
    unsigned want = wf_effect_rows(category);
    int ok, can, have;
    if (!sb_open(office, doc, view, v, SBD_ANIMATIONS)) return 0;
    RECT_LOCK();
    can = v->ae_on;
    RECT_UNLOCK();
    /* a shape selected a moment ago: the panel says that Add can be used
     * a little later than LibreOffice says that the shape is selected -
     * its report is waited for, once */
    if (!can) {
        sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
        RECT_LOCK();
        can = v->ae_on;
        RECT_UNLOCK();
    }
    if (!can) {
        str$copy_dx(why, &m_shape);
        return 0;
    }
    ok = sb_event(office, doc, view, &k_add, &k_click, &k_none, &k_button);
    if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
    if (ok) ok = sb_number(office, doc, view, &k_category, &k_selected, category, &k_semi, &k_combo);
    if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
    if (!ok) return 0;
    RECT_LOCK();
    have = v->el_n;
    RECT_UNLOCK();
    if ((unsigned) have != want) {
        (void) sb_event(office, doc, view, &k_remove, &k_click, &k_none, &k_button);
        sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
        str$copy_dx(why, &m_list);
        dsc_append_u64(why, category);
        str$append(why, &m_has);
        dsc_append_u64(why, (uint64_t) have);
        str$append(why, &m_not);
        dsc_append_u64(why, want);
        return 0;
    }
    ok = sb_number(office, doc, view, &k_effects, &k_select, row, &k_none, &k_tree);
    if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
    return ok;
}

/*
* Function: sb_command
*
* Description: The other widgets of the two decks, each set from a value
*              wf_arg_ok has taken (wframe.h): the transition's duration, how
*              the next slide comes, the transition for every slide; the chosen
*              animation's start, duration and delay, which animation is
*              chosen, its removal and its place in the order; the animation
*              pane, which is the deck open and nothing more. 1 if LibreOffice
*              took the events; 0 where the value names an animation the slide
*              does not have.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       v          view_state *      -               IN/OUT
*       what       unsigned          -               IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Through sb_event, sb_number, sb_seconds: changes dsc_nul.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the sidebar)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sb_command(lok_office *office, lok_doc *doc, uint32_t view, view_state *v, unsigned what,
                      const struct dsc$descriptor *value)
{
    DSC_IN(value);
    static const $DESCRIPTOR(k_duration, "transition_duration");
    static const $DESCRIPTOR(k_on_click, "rb_mouse_click");
    static const $DESCRIPTOR(k_after, "rb_auto_after");
    static const $DESCRIPTOR(k_after_value, "auto_after_value");
    static const $DESCRIPTOR(k_all, "apply_to_all");
    static const $DESCRIPTOR(k_start, "start_effect_list");
    static const $DESCRIPTOR(k_anim_time, "anim_duration");
    static const $DESCRIPTOR(k_delay, "delay_value");
    static const $DESCRIPTOR(k_list, "custom_animation_list");
    static const $DESCRIPTOR(k_remove_id, "remove_effect");
    static const $DESCRIPTOR(k_up_id, "move_up");
    static const $DESCRIPTOR(k_down_id, "move_down");
    static const $DESCRIPTOR(k_click, "click");
    static const $DESCRIPTOR(k_change, "change");
    static const $DESCRIPTOR(k_selected, "selected");
    static const $DESCRIPTOR(k_select, "select");
    static const $DESCRIPTOR(k_true, "true");
    static const $DESCRIPTOR(k_button, "pushbutton");
    static const $DESCRIPTOR(k_radio, "radiobutton");
    static const $DESCRIPTOR(k_combo, "combobox");
    static const $DESCRIPTOR(k_tree, "treeview");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(k_click_value, "click");
    static const $DESCRIPTOR(k_remove, "remove");
    static const $DESCRIPTOR(k_up, "up");
    unsigned n = 0;
    uint64_t row = 0;
    int ok, transitions = what >= WF_ARG_TRANSITION_TIME && what <= WF_ARG_TRANSITION_ALL;
    ok = sb_open(office, doc, view, v, transitions ? SBD_TRANSITIONS : SBD_ANIMATIONS);
    if (!ok) return 0;
    switch (what) {
    case WF_ARG_TRANSITION_TIME:
        (void) wf_hundredths(value, &n);
        ok = sb_seconds(office, doc, view, &k_duration, n);
        break;
    case WF_ARG_ADVANCE:
        if (str$compare_eql(value, &k_click_value) == 0) {
            ok = sb_event(office, doc, view, &k_on_click, &k_change, &k_true, &k_radio);
        } else {
            (void) wf_hundredths(value, &n);
            ok = sb_event(office, doc, view, &k_after, &k_change, &k_true, &k_radio) &&
                 sb_seconds(office, doc, view, &k_after_value, n);
        }
        break;
    case WF_ARG_TRANSITION_ALL:
        ok = sb_event(office, doc, view, &k_all, &k_click, &k_none, &k_button);
        break;
    case WF_ARG_ANIM_START:
        (void) dsc_to_u64(value, &row);            /* 0 to 2, checked */
        ok = sb_number(office, doc, view, &k_start, &k_selected, (unsigned) row, &k_semi, &k_combo);
        break;
    case WF_ARG_ANIM_TIME:
    case WF_ARG_ANIM_DELAY:
        (void) wf_hundredths(value, &n);
        ok = sb_seconds(office, doc, view, what == WF_ARG_ANIM_TIME ? &k_anim_time : &k_delay, n);
        break;
    case WF_ARG_ANIM_PICK:
        /* a row of the list as this view last saw it: one beyond it is
         * an animation that is gone (another editor removed it) */
        (void) dsc_to_u64(value, &row);            /* below WF_ANIMS_MAX, checked */
        RECT_LOCK();
        ok = row < v->an_n;
        RECT_UNLOCK();
        if (ok) ok = sb_number(office, doc, view, &k_list, &k_select, (unsigned) row, &k_none, &k_tree);
        break;
    case WF_ARG_ANIM_PANE:
        /* the deck open (above) is all: the slide's animations are told */
        break;
    default:                                       /* WF_ARG_ANIM_DO */
        ok = sb_event(office, doc, view, str$compare_eql(value, &k_remove) == 0 ? &k_remove_id
                                         : str$compare_eql(value, &k_up) == 0 ? &k_up_id : &k_down_id,
                      &k_click, &k_none, &k_button);
        break;
    }
    if (ok) sb_quiet(v, SB_FIRST_MS, SB_EVENT_MS);
    return ok;
}

/* The folder of the document being edited - the edit session's own
 * (app.c: <jobdir>/in.<ext>) - where the service puts the pictures that
 * are inserted (WF_ARG_PICTURE): taken from the path the worker loads,
 * up to its last separator (run_edit). */
static struct dsc$descriptor g_dir = { 0, DSC$K_DTYPE_T, DSC$K_CLASS_D, NULL };

/*
* Function: slide_named
*
* Description: Whether the slide at place has the name, as view sees the
*              presentation now (sheets_take) - the check every command on a
*              slide named by the page makes first: another editor may have
*              moved, added or deleted slides meanwhile. 1 if it has.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       place      unsigned          -               IN
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (moving slides)
*
* Copyright: (C) Bruli, 2026
*
*/
static int slide_named(lok_office *office, lok_doc *doc, uint32_t view, unsigned place,
                       const struct dsc$descriptor *name)
{
    DSC_IN(name);
    struct dsc$descriptor have;
    wsheet sh;
    int same = 0;
    (void) sheets_take(office, doc, view);
    if (place < g_sheets.n) {
        arr_get(&sh, sizeof sh, &g_sheet, place);
        dsc_view(&have, sh.name, sh.len);
        same = str$compare_eql(&have, name) == 0;
    }
    return same;
}

/*
* Function: uno_on
*
* Description: The command cmd - a constant of this file's - with the arguments
*              args (NULL: none; else a string that ends in a NUL, as
*              wf_arg_command makes them) dispatched to view, as WF_UNO does; 1
*              if LibreOffice did not say it refused it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       view       uint32_t          -               IN
*       cmd        dsc$descriptor *  const           IN
*       args       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd or args
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int uno_on(lok_office *office, lok_doc *doc, uint32_t view, const struct dsc$descriptor *cmd,
                  const struct dsc$descriptor *args)
{
    DSC_IN(cmd);
    DSC_IN_OPT(args);
    lo_call c;
    lo_init(&c, LO_UNO, office, doc);
    c.view = (int) view;
    /* postUnoCommand takes C strings: the constant's literal ends in a NUL
     * (dsc_zk), and so do the arguments (dsc_z checks it) */
    c.text = dsc_zk(cmd);
    c.more = args ? dsc_z(args) : NULL;
    lo(&c);
    return !uno_refused(&c, NULL);
}

/*
* Function: deck_arg
*
* Description: The arguments of a presentation the worker acts on itself
*              (wf_arg_worker), but for the slide to go to (WF_ARG_SLIDE, in
*              the frame loop): a picture of the session's folder inserted; a
*              slide moved to another place, by LibreOffice's commands that
*              move the view's slide a place at a time; the notes page shown or
*              left; the sidebar's transitions and animations (sb_*). The value
*              has been checked (wf_arg_ok). Answers the frame: WF_ACK, or
*              WF_ACK with the byte 2 and why where it was not done
*              (reply_refused - the service logs it). Returns 1 if the answer
*              was written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       office     lok_office *      -               IN/OUT
*       doc        lok_doc *         -               IN/OUT
*       zone       unsigned int      -               IN
*       view       uint32_t          -               IN
*       what       unsigned          -               IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*               Changes dsc_nul and g_input_pending.
*               Through input_mark, reply_err, reply_refused, reply_simple,
*               sb_animation, sb_command and 1 more: changes g_cb_mark and
*               g_cb_marked; writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int deck_arg(lok_office *office, lok_doc *doc, unsigned int zone, uint32_t view, unsigned what,
                    const struct dsc$descriptor *value)
{
    DSC_IN(value);
    static const $DESCRIPTOR(k_up, ".uno:MovePageUp");
    static const $DESCRIPTOR(k_down, ".uno:MovePageDown");
    static const $DESCRIPTOR(k_first, ".uno:MovePageFirst");
    static const $DESCRIPTOR(k_last, ".uno:MovePageLast");
    static const $DESCRIPTOR(k_graphic, ".uno:InsertGraphic");
    static const $DESCRIPTOR(k_file, "{\"FileName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(k_end, "\"}}");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(m_failed, "LibreOffice did not take the sidebar's events, or has no sidebar to take them");
    static const $DESCRIPTOR(m_picture, "the picture could not be named for LibreOffice");
    static const $DESCRIPTOR(m_moved, "the slide was moved only part of the way");
    view_state *v = view_slot(view);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(url);
    $DESCRIPTOR_D(args);
    struct dsc$descriptor name;
    unsigned to = 0, place = 0, a = 0, b = 0, k;
    lo_call c;
    int ok = 1, sent;
    if (!v) return reply_err(zone, &e_unknown_view);
    input_mark();
    switch (what) {
    case WF_ARG_PICTURE:
        /* <folder>/<name>: the name is the service's (wf_picture_name_ok),
         * the folder the session's; as a file URL it is percent-encoded
         * and needs no escaping in the JSON */
        ok = g_dir.dsc$w_length && $VMS_STATUS_SUCCESS(str$concat(&path, &g_dir, value, DSC_END)) &&
             file_url(&url, &path) &&
             $VMS_STATUS_SUCCESS(str$concat(&args, &k_file, &url, &k_end, &dsc_nul, DSC_END));
        if (!ok) str$copy_dx(&why, &m_picture);
        if (ok) ok = uno_on(office, doc, view, &k_graphic, &args);
        break;
    case WF_ARG_SLIDE_MOVE:
        /* the slide as the page named it, made the view's, and moved: to
         * the first or the last place at once, elsewhere a place at a time
         * (LibreOffice's own pages move slides with selectPart and
         * moveSelectedParts, which ended the process in 24.2 - lok_abi.h).
         * A slide that is no longer where it was named is let go, as
         * WF_ARG_SLIDE does: the page shows the slides as they are. */
        (void) wf_slide_move_ref(value, &to, &place, &name);
        if (slide_named(office, doc, view, place, &name) && to < g_sheets.n && to != place) {
            lo_init(&c, LO_SETPART, office, doc);
            c.view = (int) view;
            c.part = (int) place;
            ok = lo(&c);
            if (ok && to == 0) {
                ok = uno_on(office, doc, view, &k_first, NULL);
            } else if (ok && to + 1u == g_sheets.n) {
                ok = uno_on(office, doc, view, &k_last, NULL);
            } else {
                for (k = 0; ok && k < (to > place ? to - place : place - to); k++)
                    ok = uno_on(office, doc, view, to > place ? &k_down : &k_up, NULL);
            }
            if (!ok) str$copy_dx(&why, &m_moved);
        }
        break;
    case WF_ARG_NOTES:
        /* the flag first, so that the size LibreOffice reports when the
         * mode changes is taken as this view's (edit_cb); the view's
         * state has changed - the page is told (WF_SYNCED) */
        a = str$compare_eql(value, &k_one) == 0;
        RECT_LOCK();
        v->notes = (int) a;
        v->seq++;
        RECT_UNLOCK();
        lo_init(&c, LO_PARTMODE, office, doc);
        c.view = (int) view;
        c.n0 = (int) a;
        ok = lo(&c);
        /* the view's size now - the notes page's, or the slide's again:
         * asked, as LibreOffice 24.2 reports no size when the mode changes */
        lo_init(&c, LO_DOCSIZE, office, doc);
        c.alt = (int) view;
        if (ok && lo(&c) && c.wide > 0 && c.high > 0) {
            RECT_LOCK();
            v->doc_w = c.wide;
            v->doc_h = c.high;
            v->seq++;
            RECT_UNLOCK();
        }
        break;
    case WF_ARG_TRANSITION:
        (void) wf_transition_ref(value, &a, &b);
        ok = sb_transition(office, doc, view, v, a, b, &why);
        break;
    case WF_ARG_ANIMATION:
        (void) wf_animation_ok(value, &a, &b);
        ok = sb_animation(office, doc, view, v, a, b, &why);
        break;
    default:
        ok = sb_command(office, doc, view, v, what, value);
        break;
    }
    g_input_pending = 1;
    if (!ok && why.dsc$w_length == 0) str$copy_dx(&why, &m_failed);
    sent = ok ? reply_simple(zone, WF_ACK) : reply_refused(zone, &why);
    str$free1_dx(&why);
    str$free1_dx(&path);
    str$free1_dx(&url);
    str$free1_dx(&args);
    return sent;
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
*               g_parts, g_save_direct, g_test_nosheet, g_thumb, g_view0 and
*               g_views_.
*               Through deck_arg, direct_save, frame_write, input_mark,
*               pages_take, reply_err and 7 more: changes g_cb_mark,
*               g_cb_marked, g_prect_, g_prect_h, g_prect_w, g_save_done and
*               g_save_ok; writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: pictures' view, slides, slide to go to, last slide kept
*   2026-12-12  Bruli       Claude       A pixel channel no longer hides the frame buffer b (check_dsc, control blocks)
*   2026-12-17  Bruli       Claude       A command LibreOffice did not carry out answered WF_ACK 2
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       A presentation's ribbon (deck_arg); notes pages; the slides' size asked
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
    for (k = 0; k < MAX_VIEWS; k++) ((view_state *) arr_ref(&g_vs, (size_t) k, sizeof(view_state)))->id = -1;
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
        struct dsc64$descriptor name, field, part;
        size_t n;
        dsc64_from_z(&name, said);
        n = (size_t) name.dsc64$q_length;
        if (n > sizeof g_part_name) {
            n = sizeof g_part_name;
            while (n && (rd_u8(&name, n) & 0xC0u) == 0x80u) n--;
        }
        /* n is at most the name's length and at most the array's size:
         * the part of the name into the field, through both descriptors */
        dsc64_view(&field, g_part_name, sizeof g_part_name);
        dsc64_part(&part, &name, 0, n);
        wr_set(&field, 0, &part);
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
            view_state *slot = NULL, *s;
            for (k = 0; k < MAX_VIEWS && !slot; k++) {
                s = (view_state *) arr_ref(&g_vs, (size_t) k, sizeof(view_state));
                if (s->id < 0) slot = s;
            }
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
            arr_set_int(&g_views, (size_t) g_nviews++, id);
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
            /* the notes page of the editor's slide, or the slide itself
             * (wframe.h, WF_TILE_NOTES) */
            int notes_tile = (part & WF_TILE_NOTES) != 0;
            int tx = wf_get_i32(&r), ty = wf_get_i32(&r), tw = wf_get_i32(&r), th = wf_get_i32(&r);
            uint32_t cw = wf_get_u32(&r), ch = wf_get_u32(&r);
            size_t px = (size_t) cw * ch * 4;
            /* the tile's pixels: a 64-bit string of px bytes from
             * LIB$GET_VM_64 in the frame's zone (given back by the zone's
             * reset), passed on as its descriptor; every pixel is read and
             * written through it, four bytes at a time (rd_le32, wr_le32) */
            struct dsc64$descriptor pixels;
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
            part &= ~WF_TILE_NOTES;
            /* a presentation's slide, one of those there are; in the
             * other documents the part is not used (one view, one part) */
            if (g_kind == WF_KIND_SLIDES && part >= g_parts) { reply_err(zone, &e_no_such_slide); break; }
            dsc64_init(&pixels);
            if (!px || !$VMS_STATUS_SUCCESS(dsc64_get1(&pixels, px, zone))) { reply_err(zone, &e_tile_memory); break; }
            /* an editor's slide, or the picture of one: the view for the
             * pictures (thumb_view) is made first, outside the call that
             * paints; a reading view's view paints every slide itself */
            if (g_kind == WF_KIND_SLIDES && !view_read(view)) alt = thumb_view(office, doc);
            lo_init(&c, LO_TILE, office, doc);
            c.view = (int) view;
            c.data = &pixels;
            c.n0 = (int) cw; c.n1 = (int) ch;
            c.n2 = tx; c.n3 = ty; c.n4 = tw; c.n5 = th;
            if (g_kind == WF_KIND_SLIDES) c.part = (int) part;
            c.alt = alt;
            /* a view that shows the notes page paints it only where the
             * page asked for that; its slide, for the picture beside it,
             * is painted as the other slides are (lo_do, LO_TILE) */
            if (g_kind == WF_KIND_SLIDES && !notes_tile) {
                const view_state *vt = view_slot(view);
                c.slide_only = vt && vt->notes;
            }
            lo(&c);
            if (g_kind == WF_KIND_TEXT || g_kind == WF_KIND_SLIDES) {
                struct dsc$descriptor_a pages;
                wf_rect slide;
#ifdef WOPI_TEST_DEAF
                /* (the test build: what lies between the pages arrives
                 * opaque black, as on Windows - outside_clear) */
                size_t q;
                for (q = 0; q < px; q += 4)
                    if (rd_u8(&pixels, q + 3u) == 0) wr_le32(&pixels, q, 0xFF000000u);
#endif
                if (g_kind == WF_KIND_TEXT) {
                    /* the pages taken, as a part of their table */
                    pages_take(office, doc, dw, dh);
                    arr_head(&pages, &g_prect, g_nprect);
                } else {
                    /* a slide is a page of its own size, at 0,0: a table of
                     * one */
                    slide.x = 0;
                    slide.y = 0;
                    slide.w = (uint32_t) dw;
                    slide.h = (uint32_t) dh;
                    arr_view(&pages, &slide, sizeof slide, 1);
                }
                outside_clear(&pages, &pixels, (int) cw, (int) ch, tx, ty, tw, th);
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
                uint32_t v;
                unsigned bl, g, rr, a;
                for (i = 0; i < px; i += 4) {
                    /* the channels by their own names: "b" is the frame's
                     * buffer of this case, which a channel named so hid; a
                     * pixel is four bytes B, G, R, A - one little-endian
                     * number of 32 bits */
                    v = rd_le32(&pixels, i);
                    bl = v & 0xFFu;
                    g = (v >> 8) & 0xFFu;
                    rr = (v >> 16) & 0xFFu;
                    a = v >> 24;
                    if (a != 0 && a != 255) {
                        rr = (rr * 255 + a / 2) / a; if (rr > 255) rr = 255;
                        g = (g * 255 + a / 2) / a;   if (g > 255) g = 255;
                        bl = (bl * 255 + a / 2) / a; if (bl > 255) bl = 255;
                    }
                    wr_le32(&pixels, i, rr | (g << 8) | (bl << 16) | (a << 24));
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
            c.n0 = (int) what; c.n1 = x; c.n2 = y;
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
            c.n0 = (int) kt; c.n1 = cc; c.n2 = kc;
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
            c.n0 = (int) mt; c.n1 = x; c.n2 = y; c.n3 = cnt; c.n4 = btn; c.n5 = mod;
            lo(&c);
            g_input_pending = 1;
            if (!reply_simple(zone, WF_ACK)) return 0;
            break;
        }
        case WF_UNO: {
            uint32_t view = wf_get_u32(&r);
            struct dsc$descriptor cmd;
            int refused = 0, sent;
            $DESCRIPTOR_D(said);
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
                    refused = uno_refused(&c, &said);
                }
                str$free1_dx(&z);
            }
            /* taken either way; one LibreOffice did not carry out is said,
             * with its words, for the service's log */
            sent = refused ? reply_refused(zone, &said) : reply_simple(zone, WF_ACK);
            str$free1_dx(&said);
            if (!sent) return 0;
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
            int whole, sheet = g_kind == WF_KIND_SHEET, deck, notes;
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
            /* A presentation's slides change their size with Slide Size
             * (WF_ARG_SLIDE_SIZE), and LibreOffice 24.2 reports none: their
             * size is asked of the view that paints their pictures
             * (thumb_view), which shows slides and never notes pages. */
            if (g_kind == WF_KIND_TEXT || deck) {
                lo_init(&c, LO_DOCSIZE, office, doc);
                if (deck) c.alt = thumb_view(office, doc);
                if ((!deck || c.alt >= 0) && lo(&c) && c.wide > 0 && c.high > 0) {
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
                               (size_t) WF_PARTS_MAX * (WF_SHEET_NAME_MAX + 9) +
                               (size_t) WF_ANIMS_MAX * (WF_ANIM_TEXT_MAX + 5) + 32);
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
            /* A view that shows the notes page (WF_ARG_NOTES) has its own
             * size; and an area of its slide is taken as all of the page:
             * LibreOffice's reports of it are in the slide's twips or the
             * notes page's (by a mode in the report), and repainting the
             * whole page is the one answer right for both. */
            notes = deck && v->notes;
            whole = g_all || (sheet && g_nrect && !n) || (notes && n);
            sw = (sheet || notes) && v->doc_w > 0 ? v->doc_w : g_doc_w;
            sh = (sheet || notes) && v->doc_h > 0 ? v->doc_h : g_doc_h;
            wf_u8(&b, WF_SYNCED);
            wf_u32(&b, whole ? 1u : n);
            if (whole && sheet) {
                /* everything there can be: the page shows a sheet beyond
                 * the size LibreOffice names (editor.js) */
                wf_i32(&b, 0); wf_i32(&b, 0); wf_i32(&b, (int32_t) WF_COORD_MAX); wf_i32(&b, (int32_t) WF_COORD_MAX);
            } else if (whole) {
                wf_i32(&b, 0); wf_i32(&b, 0); wf_i32(&b, (int32_t) sw); wf_i32(&b, (int32_t) sh);
            } else {
                for (i = 0; i < (unsigned) g_nrect; i++) {
                    if (rect_mine(i, sheet, deck, v)) {
                        varea a;
                        arr_get(&a, sizeof a, &g_rect, i);
                        wf_rect4(&b, &a.r);
                    }
                }
            }
            g_all = 0; g_nrect = 0;
            wf_u32(&b, (uint32_t) sw);
            wf_u32(&b, (uint32_t) sh);
            wf_u32(&b, v->seq);
            wf_u8(&b, v->seq != have);
            if (v->seq != have) {
                /* the view's rectangles and states, each read out of its
                 * table by index */
                struct dsc$descriptor_a sel, st;
                struct dsc$descriptor val;
                vrect rect;
                vstate state;
                ARR_OF(sel, v->sel_);
                ARR_OF(st, v->st_);
                wf_u8(&b, v->cur_set && !v->cur_hidden);
                wf_rect4(&b, &v->cur);
                wf_u32(&b, v->nsel);
                for (i = 0; i < v->nsel; i++) {
                    arr_get(&rect, sizeof rect, &sel, i);
                    wf_rect4(&b, &rect);
                }
                for (n = 0, i = 0; i < WF_STATES; i++) {
                    arr_get(&state, sizeof state, &st, i);
                    n += state.len != NO_STATE;
                }
                wf_u32(&b, n);
                for (i = 0; i < WF_STATES; i++) {
                    arr_get(&state, sizeof state, &st, i);
                    if (state.len != NO_STATE) {
                        wf_u8(&b, i);
                        dsc_view(&val, state.val, state.len);
                        wf_str(&b, &val);
                    }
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
                    wsheet sh;
                    wf_u8(&b, (unsigned) v->gsel_set);
                    wf_rect4(&b, &v->gsel);
                    wf_u32(&b, g_sheets.cur >= 0 ? (uint32_t) g_sheets.cur : 0u);
                    wf_u32(&b, g_sheets.n);
                    for (i = 0; i < g_sheets.n; i++) {
                        arr_get(&sh, sizeof sh, &g_sheet, i);
                        dsc_view(&t, sh.name, sh.len);
                        wf_str(&b, &t);
                        wf_u8(&b, sh.hidden);
                        wf_u32(&b, arr_u32(&g_slide_chg, i));
                    }
                    /* from 0.54.0: the notes page, the slides' own size
                     * (the view's may be the notes page's), and the
                     * animation pane where the view uses it (wframe.h) */
                    wf_u8(&b, (unsigned) v->notes);
                    wf_u32(&b, (uint32_t) g_doc_w);
                    wf_u32(&b, (uint32_t) g_doc_h);
                    wf_u8(&b, v->sb_deck == SBD_ANIMATIONS);
                    if (v->sb_deck == SBD_ANIMATIONS) {
                        struct dsc$descriptor_a lens;
                        struct dsc64$descriptor all, one;
                        ARR_OF(lens, v->an_len_);
                        dsc64_view(&all, v->an_txt_, sizeof v->an_txt_);
                        wf_u8(&b, (unsigned) v->ae_on);
                        wf_u32(&b, v->an_n);
                        for (i = 0; i < v->an_n; i++) {
                            dsc64_part(&one, &all, (uint64_t) i * WF_ANIM_TEXT_MAX, arr_u16(&lens, i));
                            dsc64_text(&t, &one, 0, WF_ANIM_TEXT_MAX);
                            wf_str(&b, &t);
                            wf_u8(&b, v->an_sel >= 0 && (unsigned) v->an_sel == i);
                        }
                    }
                }
                if (sheet) {
                    struct dsc$descriptor t;
                    wsheet sh;
                    wf_u8(&b, v->cell_set && !v->cell_hidden);
                    wf_rect4(&b, &v->cell);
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
                        arr_get(&sh, sizeof sh, &g_sheet, i);
                        dsc_view(&t, sh.name, sh.len);
                        wf_str(&b, &t);
                        wf_u8(&b, sh.hidden);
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
            $DESCRIPTOR_D(said);                     /* LibreOffice's words where it refused */
            int refused = 0, sent;
            if (!wf_get_str(&r, &value) || !wf_ok(&r) || !view_known(view) ||
                (wf_arg_worker(what) ? !wf_arg_ok(g_kind, what, &value)
                                     : !wf_arg_command(g_kind, what, &value, &cmd, &args))) {
                if (!reply_err(zone, &e_command_refused)) return 0;
                break;
            }
            /* a presentation's ribbon that the worker acts on itself - a
             * slide moved, the notes, a picture, the sidebar (deck_arg) */
            if (wf_arg_worker(what) && what != WF_ARG_SLIDE) {
                if (!deck_arg(office, doc, zone, view, what, &value)) return 0;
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
                    wsheet sh;
                    arr_get(&sh, sizeof sh, &g_sheet, place);
                    dsc_view(&have, sh.name, sh.len);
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
                wsheet sh;
                for (i = 0; i < g_sheets.n; i++) {
                    arr_get(&sh, sizeof sh, &g_sheet, i);
                    shown += !sh.hidden;
                }
                go = place < g_sheets.n;
                if (go) {
                    arr_get(&sh, sizeof sh, &g_sheet, place);
                    dsc_view(&have, sh.name, sh.len);
                    go = !sh.hidden && str$compare_eql(&have, &name) == 0;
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
            /* a shape takes no arguments: its args are the NUL alone */
            c.more = args.dsc$w_length > 1 ? dsc_z(&args) : NULL;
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
            refused = uno_refused(&c, &said);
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
                    str$free1_dx(&said);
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
                (void) uno_refused(&c, NULL);       /* gives LibreOffice's text back */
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
                    (void) uno_refused(&c, NULL);
                    grew = sheets_grew(office, doc, view, had);
                }
                /* freed once lo() has returned, exactly as cmd and args of
                 * the first command are: postUnoCommand does not keep the
                 * caller's strings */
                str$free1_dx(&nm);
                str$free1_dx(&json);
                if (!grew) {
                    /* WF_ACK and a byte: 1, nothing was added (wframe.h) */
                    str$free1_dx(&said);
                    buf_init(&b, zone, 8);
                    wf_u8(&b, WF_ACK);
                    wf_u8(&b, 1);
                    if (b.failed || !frame_write(&b)) { buf_free(&b); return 0; }
                    buf_free(&b);
                    break;
                }
            }
            /* as WF_UNO: a command LibreOffice did not carry out is said */
            sent = refused ? reply_refused(zone, &said) : reply_simple(zone, WF_ACK);
            str$free1_dx(&said);
            if (!sent) return 0;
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
            wf_rect rect;
            uint32_t pages = 0, i;
            int sent;
            buf b;
            lo_init(&c, LO_PAGES, office, doc);
            if (lo(&c)) said = c.said;
            dsc64_from_z(&list, said);
            at = 0;
            while (pages < WF_PAGES_MAX && wf_page_next(&list, &at, &rect)) pages++;
            buf_init(&b, zone, 16u + (size_t) pages * 16u);
            wf_u8(&b, WF_PAGERECTS);
            wf_u32(&b, pages);
            at = 0;
            for (i = 0; i < pages && wf_page_next(&list, &at, &rect); i++) {
                wf_u32(&b, rect.x);
                wf_u32(&b, rect.y);
                wf_u32(&b, rect.w);
                wf_u32(&b, rect.h);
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
                while (n && (rd_u8(&sel, n) & 0xC0u) == 0x80u) n--;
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
            if (v->zoom_px != tpx || v->zoom_tw != ttw) { c.n0 = (int) tpx; c.n1 = (int) ttw; }
            c.n2 = x; c.n3 = y; c.n4 = w; c.n5 = h;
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
*               load_lo and 3 more: changes dsc_nul, g_all, g_before,
*               g_cb_mark, g_cb_marked, g_diag, g_doc_h, g_doc_w and 35 more;
*               writes files, pipes or devices; opens or creates files; loads
*               libraries into the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       in NULL: a warm worker - LibreOffice started, the document from WF_OPEN
*   2026-12-19  Bruli       Claude       The session's folder kept, for a presentation's pictures (g_dir)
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
    /* the session's folder, with its separator: the document's path up
     * to its last one (g_dir, WF_ARG_PICTURE); none without one */
    {
        size_t k = in->dsc$w_length, cut = 0;
        while (k > 0 && !cut) {
            k--;
            if (ch_at(in, k) == '/' || ch_at(in, k) == '\\') cut = k + 1;
        }
        if (cut) {
            struct dsc$descriptor dir;
            dsc_part(&dir, in, 0, cut);
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(&g_dir, &dir))) return WX_ARGS;
        }
    }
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       th         HANDLE              -               IN
*       at         dsc$descriptor_a *  const           IN
*
* Side effects: Starts, ends or controls processes and jobs (ResumeThread).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned stack_of(HANDLE th, const struct dsc$descriptor_a *at)
{
    ARR_IN(at);
    CONTEXT ctx;
    watch_pc place;
    unsigned n = 0, max = (unsigned) arr_count(at);
    if (SuspendThread(th) == (DWORD) -1) return 0;
    __try {
        mem_fill(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(th, &ctx)) {
            while (n < max && ctx.Rip) {
                DWORD64 base = 0, sp = ctx.Rsp;
                RUNTIME_FUNCTION head;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
                /* each place into the table by index (n is below its count:
                 * the loop's condition) */
                place.pc = ctx.Rip;
                place.begin = fn && peek((DWORD64) (uintptr_t) fn, &head, sizeof head) ? base + head.BeginAddress : 0;
                arr_put(at, n++, &place, sizeof place);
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
*       m          pe_mod *  -               OUT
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor *    -               IN/OUT
*       at         dsc$descriptor_a *  const           IN
*       n          unsigned            -               IN
*       named      int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void stack_text(struct dsc$descriptor *out, const struct dsc$descriptor_a *at, unsigned n, int named)
{
    DSC_IN(out);
    ARR_IN(at);
    static const $DESCRIPTOR(k_from, " < ");
    static const $DESCRIPTOR(k_bang, "!");
    static const $DESCRIPTOR(k_plus, "+0x");
    static const $DESCRIPTOR(k_more, " < ...");
    static const $DESCRIPTOR(k_nothing, "(not readable)");
    DWORD64 last = ~(DWORD64) 0;
    unsigned i, modules = 0;
    int full = 0;
    watch_pc place;
    if (!n) str$append(out, &k_nothing);
    /* each place copied out of the table by index; past WATCH_NAMED a
     * module is named once for the places in a row that are in it, and
     * after WATCH_MODULES of them the rest is "..." */
    for (i = 0; !full && i < n; i++) {
        pe_mod m;
        arr_get(&place, sizeof place, at, i);
        mod_of(&m, place.pc);
        if (named && i == WATCH_NAMED) named = 0;
        if (!named && m.base != last && modules++ == WATCH_MODULES) {
            str$append(out, &k_more);
            full = 1;
        } else if (named || m.base != last) {
            if (i) str$append(out, &k_from);
            pe_modname(out, &m, g_exe_base);
            if (named && m.base) {
                $DESCRIPTOR_D(fn);
                DWORD64 begin = place.begin > m.base && place.begin <= place.pc ? place.begin - m.base : 0;
                if (pe_nearest(&fn, &m, (DWORD) (place.pc - m.base), (DWORD) begin)) {
                    str$concat(out, out, &k_bang, &fn, DSC_END);
                } else {
                    str$append(out, &k_plus);
                    add_hex(out, place.pc - m.base);
                }
                str$free1_dx(&fn);
            }
            last = m.base;
        }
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       tid        dsc$descriptor_a *  const           IN
*       listed     int *               -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned other_threads(const struct dsc$descriptor_a *tid, int *listed)
{
    ARR_IN(tid);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    unsigned n = 0, max = (unsigned) arr_count(tid);
    *listed = snap != INVALID_HANDLE_VALUE;
    if (!*listed) return 0;
    mem_fill(&te, 0, sizeof te);
    te.dwSize = sizeof te;
    if (Thread32First(snap, &te)) {
        do {
            /* each number into the table by index, as far as it goes */
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && te.th32ThreadID != g_main_tid &&
                n < max)
                arr_set_u32(tid, n++, (uint32_t) te.th32ThreadID);
            te.dwSize = sizeof te;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}

/*
* Function: watch_search
*
* Description: How the searches for the main loop's window went where they
*              found none (loop_take, loop_stats), and what the desktop has now
*              (loop_census), appended to named: " (searched 20 times when
*              LibreOffice had started; the last search passed 6 windows of the
*              class of other workers; 2 searches were cut short by a window
*              that went away); now the desktop has 7 windows of the class, one
*              of them this process's". A window of this process there now and
*              not then tells a window that was not found from one that was not
*              there (1.0.1430: a worker right after the service started found
*              none, and its spreadsheet hung).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       named      dsc$descriptor *  -               IN/OUT
*       searches   unsigned          -               IN
*       cut        unsigned          -               IN
*       seen       unsigned          -               IN
*       census     unsigned          -               IN
*       own        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if named is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (how the searches went where they found no window, and now)
*
* Copyright: (C) Bruli, 2026
*
*/
static void watch_search(struct dsc$descriptor *named, unsigned searches, unsigned cut, unsigned seen,
                         unsigned census, int own)
{
    DSC_IN(named);
    static const $DESCRIPTOR(k_searched, " (searched ");
    static const $DESCRIPTOR(k_times, " times when LibreOffice had started; the last search passed ");
    static const $DESCRIPTOR(k_others, " windows of the class of other workers; ");
    static const $DESCRIPTOR(k_cut, " searches were cut short by a window that went away); now the desktop has ");
    static const $DESCRIPTOR(k_own, " windows of the class, one of them this process's");
    static const $DESCRIPTOR(k_none, " windows of the class, none of them this process's");
    /* a line of a report: the STR$ statuses are not checked (dsc.h) */
    str$append(named, &k_searched);
    dsc_append_u64(named, searches);
    str$append(named, &k_times);
    dsc_append_u64(named, seen);
    str$append(named, &k_others);
    dsc_append_u64(named, cut);
    str$append(named, &k_cut);
    dsc_append_u64(named, census);
    str$append(named, own ? &k_own : &k_none);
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
*              it. The second is known by the window loop_attach() found - or,
*              where that found none, by the window a search finds now
*              (loop_census), and the text says that it is there now. If the
*              calls could not be handed over, the first thread makes them, and
*              the text says so and why; where the window was not found, also
*              how the searches for it went and what the desktop has now
*              (watch_search) - which tells a window that was not there from
*              one that was not found.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The searches for the window and the desktop now; the loop found late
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
    static const $DESCRIPTOR(k_loop_late, "; LibreOffice's main loop - its window is there now - in ");
    static const $DESCRIPTOR(k_noloop, "; LibreOffice's main loop: thread not found");
    static const $DESCRIPTOR(k_direct, "; the calls are made by the worker's thread, because ");
    static const $DESCRIPTOR(k_others, " other threads in ");
    static const $DESCRIPTOR(k_other, " other thread in ");
    static const $DESCRIPTOR(k_in, " in ");
    static const $DESCRIPTOR(k_next, "; ");
    static const $DESCRIPTOR(k_rest, " more in other places");
    static const $DESCRIPTOR(k_closed, " other threads could not be opened");
    static const $DESCRIPTOR(k_unlisted, "the other threads could not be listed");
    /* every table of this function as an array descriptor of its storage:
     * the places of each thread's stack (WATCH_FRAMES a thread, one after
     * the other), the threads' numbers and how many places each has, the
     * different stacks of the others and how many threads have each */
    watch_pc pcs_[WATCH_THREADS * WATCH_FRAMES], mainpc_[WATCH_FRAMES];
    DWORD tid_[WATCH_THREADS];
    unsigned npc_[WATCH_THREADS], count_[WATCH_KINDS];
    struct dsc$descriptor kind_[WATCH_KINDS];
    struct dsc$descriptor_a pcs, mainpc, tid, npc, count, kind, stack, rest_of;
    struct dsc$descriptor *kd;
    DWORD pid = GetCurrentProcessId(), loop = 0, now_tid = 0;
    const struct dsc$descriptor *direct = loop_seen(&loop);
    unsigned nmain = 0, nt, i, k, nkinds = 0, rest = 0, closed = 0, searches = 0, cut = 0, seen = 0, census;
    int listed = 0, found, late = 0;
    ARR_OF(pcs, pcs_);
    ARR_OF(mainpc, mainpc_);
    ARR_OF(tid, tid_);
    ARR_OF(npc, npc_);
    ARR_OF(count, count_);
    ARR_OF(kind, kind_);

    /* 0. before any thread is held: how the search for the main loop's
     * window went, and the windows of its class now - where none was
     * found then, the one of this process now names the loop's thread */
    loop_stats(&searches, &cut, &seen);
    census = loop_census(&now_tid);
    if (!loop && now_tid) {
        loop = now_tid;
        late = 1;
    }

    /* 1. the addresses: no text, no allocation while a thread is held */
    nt = other_threads(&tid, &listed);
    if (g_main_thread) nmain = stack_of(g_main_thread, &mainpc);
    for (i = 0; i < nt; i++) {
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                               (DWORD) arr_u32(&tid, i));
        arr_set_u32(&npc, i, 0);
        if (!th) {
            closed++;
        } else {
            /* The list is a moment old. A thread of it may have ended since,
             * and its number may belong to a thread of another process now:
             * that one is not looked at. Its places: its part of pcs. */
            arr_tail(&rest_of, &pcs, (size_t) i * WATCH_FRAMES);
            arr_head(&stack, &rest_of, WATCH_FRAMES);
            if (GetProcessIdOfThread(th) == pid) arr_set_u32(&npc, i, stack_of(th, &stack));
            CloseHandle(th);
        }
    }

    /* 2. the text */
    str$append(named, &k_main);
    stack_text(named, &mainpc, nmain, 1);
    for (i = 0; i < nt && !(loop && (DWORD) arr_u32(&tid, i) == loop); i++) {}
    if (i < nt) {
        str$append(named, late ? &k_loop_late : &k_loop);
        arr_tail(&rest_of, &pcs, (size_t) i * WATCH_FRAMES);
        arr_head(&stack, &rest_of, WATCH_FRAMES);
        stack_text(named, &stack, arr_u32(&npc, i), 1);
        arr_set_u32(&npc, i, 0);                  /* not one of the others */
    } else {
        str$append(named, &k_noloop);
    }
    if (direct) str$concat(named, named, &k_direct, direct, DSC_END);
    if (direct && (late || !loop) && searches) watch_search(named, searches, cut, seen, census, now_tid != 0);
    for (k = 0; k < WATCH_KINDS; k++) {
        dsc_init((struct dsc$descriptor *) arr_ref(&kind, k, sizeof(struct dsc$descriptor)));
        arr_set_u32(&count, k, 0);
    }
    for (i = 0; i < nt; i++) {
        $DESCRIPTOR_D(seq);
        /* none: ended meanwhile, closed, or shown above */
        if (arr_u32(&npc, i)) {
            arr_tail(&rest_of, &pcs, (size_t) i * WATCH_FRAMES);
            arr_head(&stack, &rest_of, WATCH_FRAMES);
            stack_text(&seq, &stack, arr_u32(&npc, i), 0);
            found = 0;
            for (k = 0; !found && k < nkinds; k++) {
                kd = (struct dsc$descriptor *) arr_ref(&kind, k, sizeof(struct dsc$descriptor));
                found = str$compare_eql(&seq, kd) == 0;
            }
            if (found) {
                arr_set_u32(&count, k - 1u, arr_u32(&count, k - 1u) + 1u);
            } else if (nkinds < WATCH_KINDS &&
                       $VMS_STATUS_SUCCESS(str$copy_dx((struct dsc$descriptor *) arr_ref(&kind, nkinds,
                                                                                         sizeof(struct dsc$descriptor)),
                                                       &seq))) {
                arr_set_u32(&count, nkinds++, 1);
            } else {
                rest++;
            }
        }
        str$free1_dx(&seq);
    }
    for (k = 0; k < nkinds; k++) {
        kd = (struct dsc$descriptor *) arr_ref(&kind, k, sizeof(struct dsc$descriptor));
        if (others->dsc$w_length) str$append(others, &k_next);
        dsc_append_u64(others, arr_u32(&count, k));
        str$append(others, k ? &k_in : arr_u32(&count, k) == 1 ? &k_other : &k_others);
        str$append(others, kd);
        str$free1_dx(kd);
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
    HWND h_[WATCH_WINDOWS];             /* the windows, each by index (ARR_OF) */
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
    if (l->n < WATCH_WINDOWS) {
        struct dsc$descriptor_a hs;
        ARR_OF(hs, l->h_);
        arr_set_ptr(&hs, l->n++, h);
    } else {
        l->more++;
    }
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
    struct dsc$descriptor_a hs;
    ARR_OF(hs, l->h_);
    if (l->n < WATCH_WINDOWS) arr_set_ptr(&hs, l->n++, h);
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
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc$descriptor *    -               IN/OUT
*       field      dsc64$descriptor *  const           IN
*       n          int                 -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or field
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       Own conversion (text.c), lenient; WideCharToMultiByte is not called any more
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void add_w(struct dsc$descriptor *out, const struct dsc64$descriptor *field, int n)
{
    DSC_IN(out);
    DSC64_IN(field);
    $DESCRIPTOR_D(u8);
    struct dsc64$descriptor units;
    /* The program's own conversion (text.c, "UTF-8 <-> UTF-16"), lenient:
     * this is text for a report, and a title that was cut in the middle of
     * a surrogate pair still shows what is left of it (U+FFFD for the
     * half), as it did with WideCharToMultiByte. The n units the system
     * wrote are a part of the field it wrote them into (dsc64_part: no
     * further than the field, whatever n says). */
    if (n > 0) {
        dsc64_part(&units, field, 0, (uint64_t) n * sizeof(wchar_t));
        if ($VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&u8, &units, 1))) str$append(out, &u8);
    }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    struct dsc64$descriptor wv;         /* w, as the field the system writes into */
    struct dsc$descriptor_a tops, ins;
    HWND h;
    unsigned i, k, pass, listed;
    int n, shown;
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
    dsc64_view(&wv, w, sizeof w);
    ARR_OF(tops, top.h_);
    ARR_OF(ins, in.h_);
    /* first the windows that are shown, then the ones that are not */
    for (pass = 0; pass < 2; pass++) {
        for (i = 0, listed = 0; i < top.n; i++) {
            unsigned texts = 0;
            h = (HWND) arr_ptr(&tops, i);
            shown = top.visible(h) != 0;
            if (shown == (pass == 0)) {
                str$append(out, listed++ ? &k_next : pass ? &m_hidden : &m_shown);
                n = class_of(h, w, WATCH_TEXT_MAX);
                add_w(out, &wv, n);
                n = top.text(h, w, WATCH_TEXT_MAX);
                if (n > 0) {
                    str$append(out, &k_quote);
                    add_w(out, &wv, n);
                    str$append(out, &k_unquote);
                }
            }
            if (shown && pass == 0) {
                /* what stands in it: of a message box, the message and its
                 * buttons */
                in.owner = NULL;
                in.visible = NULL;
                in.text = NULL;
                in.pid = 0;
                in.n = in.more = 0;
                enum_child(h, win_child, (LPARAM) &in);
                for (k = 0; k < in.n; k++) {
                    n = top.text((HWND) arr_ptr(&ins, k), w, WATCH_TEXT_MAX);
                    if (n > 0) {
                        str$append(out, texts++ ? &k_mid : &k_open);
                        add_w(out, &wv, n);
                    }
                }
                if (texts) str$append(out, &k_close);
            }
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int file_put64(const struct dsc$descriptor *path, const struct dsc64$descriptor *data)
{
    DSC_IN(path);
    DSC64_IN(data);
    struct dsc64$descriptor rest;
    uint64_t n = data->dsc64$pq_pointer ? data->dsc64$q_length : 0, off = 0;
#ifdef _WIN32
    $DESCRIPTOR_D(w);
    HANDLE h;
    if (!to_utf16(&w, path)) return 0;
    h = CreateFileW(WZ(&w), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    while (off < n) {
        DWORD k = 0, ask = (DWORD) (n - off > 1048576u ? 1048576u : n - off);
        /* the next piece as a view: its address goes to the system */
        dsc64_part(&rest, data, off, ask);
        if (!WriteFile(h, rest.dsc64$pq_pointer, ask, &k, NULL) || k == 0) break;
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
        ssize_t k;
        /* the next piece as a view: its address goes to the system */
        dsc64_part(&rest, data, off, n - off > 1048576u ? 1048576u : n - off);
        k = write(fd, rest.dsc64$pq_pointer, (size_t) rest.dsc64$q_length);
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
        one_register e;
        char col_[8];
        struct dsc$descriptor v;
        /* the entry copied out of the index by its number, its name read
         * through its descriptor (README, coding standard 21) */
        int ok = one_toc_reg(toc, i, &e) && e.filename.dsc$w_length > 0 && e.filename.dsc$w_length <= 255;
        for (k = 0; ok && k < e.filename.dsc$w_length; k++) {
            unsigned int c = ch_at(&e.filename, k);
            ok = !(c < 0x20 || c == 0x7F || c == '/' || c == '\\');
        }
        /* an entry whose name could not be a file name is left out */
        if (ok) {
            /* the colour as eight hex digits, written through v */
            dsc_view(&v, col_, sizeof col_);
            for (k = 0; k < 8; k++) ch_put(&v, k, ch_at(&k_hexd, (e.colour >> (28u - 4u * k)) & 0xFu));
            if (!(buf_append(&list, e.group ? &k_g : &k_s) && buf_append_u64(&list, e.order) &&
                  buf_append(&list, &k_sp) && buf_append(&list, &v) && buf_append(&list, &k_sp) &&
                  buf_append(&list, &e.filename) && buf_append(&list, &k_nl))) {
                diag(&d_write, NULL);
                rc = WX_ONE_WRITE;
                goto done;
            }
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
*   2026-12-13  Bruli       Claude       Its check of file strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cobalt_binary(const struct dsc64$descriptor *file, struct dsc64$descriptor *bin, int *owned,
                                  struct dsc$descriptor *code, const struct dsc$descriptor **why)
{
    DSC64_IN(file);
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
*   2026-12-13  Bruli       Claude       A byte is shown only where it was read (dsc64_get asked)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    struct dsc$descriptor shown, asc_d;
    char asc[BEGIN_SHOWN];
    unsigned int c;
    uint64_t i;
    if (why) str$copy_dx(&text, why);
    str$append(&text, &k_has);
    dsc_append_u64(&text, file->dsc64$q_length);
    if (file->dsc64$q_length) {
        /* the first bytes as a view (clamped to the file), then the same
         * bytes as a 32-bit string for the hex digits; asc is filled from
         * that view byte by byte (rd_u8, ch_put), so nothing is read past
         * what the file has nor written past asc */
        dsc64_part(&head, file, 0, BEGIN_SHOWN);
        (void) dsc64_text(&shown, &head, 0, head.dsc64$q_length);
        str$append(&text, &k_begins);
        dsc_append_hex(&text, &shown);
        dsc_view(&asc_d, asc, sizeof asc);
        for (i = 0; i < head.dsc64$q_length; i++) {
            c = rd_u8(&head, i);
            ch_put(&asc_d, i, c >= 0x20u && c < 0x7Fu ? c : '.');
        }
        dsc_part(&shown, &asc_d, 0, (unsigned short) head.dsc64$q_length);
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
static const $BYTES64(g_rnd, g_rnd_bytes);         /* ... read and written through it */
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_rnd(struct dsc$descriptor *out)
{
    DSC_IN(out);
    struct dsc64$descriptor piece;
    struct dsc$descriptor part;
    size_t n = out->dsc$w_length;
    int ok = g_rnd_n - g_rnd_at >= n;
    /* the next n of the service's bytes, as a part of their descriptor */
    if (ok) {
        dsc64_part(&piece, &g_rnd, g_rnd_at, n);
        ok = $VMS_STATUS_SUCCESS(dsc64_text(&part, &piece, 0, n)) && dsc_put(out, 0, &part);
    }
    if (ok) g_rnd_at += n;
    return ok;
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
*       Parameter            Datatype             const/volatile  Input/Output/Both
*       s                    dsc$descriptor *     const           IN
*       uint8_t (*guid)[16]  uint8_t (*guid)[16]  -               IN
*       num                  uint32_t *           -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_key(const struct dsc$descriptor *s, uint8_t (*guid)[16], uint32_t *num)
{
    DSC_IN(s);
    struct dsc$descriptor digits;
    struct dsc64$descriptor g;
    uint64_t v;
    unsigned i, c, h;
    int ok = s->dsc$w_length >= 34u && ch_at(s, 32) == '.';
    /* 32 hex digits, two to a byte of the GUID: each read through the
     * key's descriptor and written through the GUID's */
    dsc64_view(&g, *guid, sizeof *guid);
    for (i = 0; ok && i < 32u; i++) {
        c = ch_at(s, i);
        h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16u;
        ok = h != 16u;
        if (ok && (i & 1u)) wr_u8(&g, i / 2u, rd_u8(&g, i / 2u) | h);
        else if (ok) wr_u8(&g, i / 2u, h << 4);
    }
    if (ok) {
        dsc_part(&digits, s, 33, s->dsc$w_length - 33u);
        ok = dsc_to_u64(&digits, &v) && v <= 0xFFFFFFFFu;
    }
    if (ok) *num = (uint32_t) v;
    return ok;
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
*       Parameter                  Datatype                   const/volatile  Input/Output/Both
*       n                          one_node *                 -               IN/OUT
*       const uint8_t (*guid)[16]  const uint8_t (*guid)[16]  -               IN
*       num                        uint32_t                   -               IN
*       depth                      int                        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *onesave_find(one_node *n, const uint8_t (*guid)[16], uint32_t num, int depth)
{
    one_node *c, *r = (one_node *) 0;
    if (n && depth <= 64) {
        if (n->kind == ONE_RICH_TEXT && n->oid_n == num && mem_eq(n->oid_guid, *guid, sizeof *guid)) r = n;
        for (c = n->first_child; !r && c; c = c->next) r = onesave_find(c, guid, num, depth + 1);
    }
    return r;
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int onesave_shown(const one_node *n, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    uint64_t len = n->text.dsc64$pq_pointer ? n->text.dsc64$q_length : 0, k = 0;
    struct dsc64$descriptor shown, want;
    unsigned c;
    int blank = 1;
    /* the text up to its first zero, without the blanks at its end - each
     * byte read through its descriptor */
    while (k < len && rd_u8(&n->text, k) != 0) k++;
    while (blank && k > 0) {
        c = rd_u8(&n->text, k - 1u);
        blank = c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0x0B;
        if (blank) k--;
    }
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
*               Changes g_rnd_at, g_rnd_bytes and g_rnd_n.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New: out of run_onesave, for a new section too
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int rnd_from_hex(const struct dsc$descriptor *line)
{
    DSC_IN(line);
    unsigned short i, n = line->dsc$w_length;
    unsigned c, h;
    int ok = !(n & 1u) && n / 2u <= ONESAVE_RND_MAX;
    g_rnd_n = 0;
    g_rnd_at = 0;
    /* two hex digits to a byte: each read through the line's descriptor
     * and written through g_rnd */
    for (i = 0; ok && i < n; i++) {
        c = ch_at(line, i);
        h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16u;
        ok = h != 16u;
        if (ok && (i & 1u)) wr_u8(&g_rnd, i / 2u, rd_u8(&g_rnd, i / 2u) | h);
        else if (ok) wr_u8(&g_rnd, i / 2u, h << 4);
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
*               onesave_result and 1 more: changes dsc_nul, g_diag, g_rnd_at,
*               g_rnd_bytes and g_rnd_n; writes files, pipes or devices; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the OneNote view edits)
*   2026-12-12  Bruli       Claude       A section fetched through cobalt taken out of MS-FSSHTTP's XML
*   2026-12-13  Bruli       Claude       An unreadable answer logged with its size and first bytes (diag_begin)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
                    !onesave_line(&edits.d, &at, &key) || !onesave_key(&key, &guid, &num) ||
                    !onesave_line(&edits.d, &at, &old) || !onesave_line(&edits.d, &at, &text)) {
                    diag(&d_edits, NULL);
                    rc = WX_ONE_READ;
                    goto done;
                }
                run = page >= 1u && page <= one_doc_page_count(doc)
                      ? onesave_find(one_doc_page(doc, (size_t) (page - 1u)), &guid, num, 0) : (one_node *) 0;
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
*               dsc_nul, g_diag, g_rnd_at, g_rnd_bytes and g_rnd_n; writes
*               files, pipes or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-12  Bruli       Claude       New (a new section through cobalt)
*   2026-12-13  Bruli       Claude       The name without its end unit is a piece of the text (dsc64_part)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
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
    struct dsc64$descriptor text16, name16, req, detail;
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
        unsigned c = ch_at(&line, i);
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
        /* the name without the end: a piece of the text (dsc64_part),
         * its length never changed in place */
        dsc64_of(&text16, &w16);
        dsc64_part(&name16, &text16, 0, text16.dsc64$q_length - 2u);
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
 * "onepage 2", then, a line each, the random bytes in hexadecimal (the
 * writer needs fresh GUIDs, and the worker has no randomness of its own),
 * the time of the request as a FILETIME in decimal (the worker reads no
 * clock), the user's name in UTF-8 (from 1.0.1430, "onepage 1" had none;
 * empty where the host gave none: the title's author, as OneNote records
 * it, chg_author) and the title in UTF-8 (the line may be empty: a page
 * without a title). The service sends the request and has the host's
 * answer read as a save's is (run_oneput). */
#define ONEPAGE_MAX 8192u   /* the parameters file, at most                   */

/* the user's name of a request's parameters (below, with the changes) */
static void chg_author(const struct dsc$descriptor *line, struct dsc$descriptor *w16, struct dsc64$descriptor *author);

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
*               changes dsc_nul, g_diag, g_rnd_at, g_rnd_bytes and g_rnd_n;
*               writes files, pipes or devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (a new page through cobalt)
*   2026-12-13  Bruli       Claude       The title without its end unit is a piece of the text (dsc64_part)
*   2026-12-20  Bruli       Claude       onepage 2: the user's name as the title's author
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
    static const $DESCRIPTOR(k_head, "onepage 2");
    static const $DESCRIPTOR(k_page, ".page");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a new page are not what the service writes");
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_make, "OneNote: the request for a new page could not be made");
    static const $DESCRIPTOR(d_write, "OneNote: the request for a new page could not be written");
    buf params, file;
    struct dsc$descriptor line;
    struct dsc64$descriptor text16, title16, image, req, detail, author;
    $DESCRIPTOR_D(ppath);
    $DESCRIPTOR_D(w16);
    $DESCRIPTOR_D(who16);
    $DESCRIPTOR_D(code);
    const struct dsc$descriptor *why = NULL;
    uint64_t at = 0, created = 0;
    int rc = WX_OK, ok, owned = 0;

    buf_init(&params, 0, ONEPAGE_MAX);
    buf_init(&file, 0, ONE_FILE_MAX);
    dsc64_init(&image);
    dsc64_init(&req);
    dsc64_init(&author);
    ok = $VMS_STATUS_SUCCESS(str$concat(&ppath, prof, &k_page, DSC_END)) && file_get64(&ppath, &params) &&
         onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && rnd_from_hex(&line) && onesave_line(&params.d, &at, &line) &&
         dsc_to_u64(&line, &created) && onesave_line(&params.d, &at, &line);
    if (ok) chg_author(&line, &who16, &author);
    ok = ok && onesave_line(&params.d, &at, &line);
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
        /* the title without the end: a piece of the text (dsc64_part);
         * an empty title has no text at all */
        dsc64_of(&text16, &w16);
        dsc64_part(&title16, &text16, 0, text16.dsc64$q_length >= 2u ? text16.dsc64$q_length - 2u : 0u);
        if (one_pkg_new_page(0, &image, onesave_rnd, &title16, &author, created, &req, &why) != ONE_S_OK) {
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
    str$free1_dx(&who16);
    str$free1_dx(&ppath);
    str$free1_dx(&code);
    buf_free(&file);
    buf_free(&params);
    return rc;
}

/* ---- a change to a OneNote page (run_onechange) ---------------------------
 *
 * The editing page changes a page (web/onenote.js; app.c, h_onenote_change):
 * a new outline, an outline with new paragraphs, a new picture, an outline
 * or a picture taken away or moved, ink, the order of what lies on it. The service asks for the request that makes the
 * change (onepkg.h, "changes to a page through cobalt") with the section as
 * the host's Query Changes answer gave it (in, a ".one"; cobalt_binary takes
 * its wrapping off) and the output's name ending in ".onechange". The
 * parameters are in a file beside the profile, "<profile>.change": its first
 * line "onechange 2", then the random bytes in hexadecimal and the time as
 * a FILETIME (the worker has neither of its own), then the user's name in
 * UTF-8 (from 1.0.1430 - "onechange 1" had none; empty where the host gave
 * none: OneNote shows it beside the paragraphs the change writes, onepkg.c,
 * "Who wrote a paragraph"), then what the editing page sent, as the service
 * took it - one change, its first line saying which:
 *
 *   outline <page> <outline|new> <x> <y> <width>
 *     then the outline's formats, paragraphs and runs, a line each:
 *     fmt <flags> <size> <colour> <highlight> <font>
 *                   flags ONE_FMT_* in decimal, size in half-points (0 the
 *                   style's), colour and highlight as rrggbb or "-" (the
 *                   style's; none), the font's name to the line's end, "-"
 *                   for the style's
 *     para <level> <style> <list> [<content> | was <content>]
 *                   level from 1, style ONE_STYLE_*, list ONE_LIST_*; a
 *                   content's identity: the paragraph kept as it is; "was"
 *                   and one: the paragraph's runs follow, and the content
 *                   named is the one it had before its text was changed -
 *                   the paragraph keeps who wrote it first (from 1.0.1430)
 *     tagdef <identity>
 *     tagdef new <shape> <type> <colour> <label>
 *                   before the paragraphs, as the formats, numbered from 0
 *                   in their order (from 1.0.1620; onepkg.h, one_tagdef): the
 *                   definition of a note tag, by the identity the page has
 *                   it under, or by what it is - its shape and its number
 *                   among the user's tags in decimal, the colour it marks a
 *                   text with (rrggbb or "-"), its label to the line's end
 *     align <n>     of the paragraph above, before its runs: 1 centred, 2 at
 *                   the right (from 1.0.1610; left where the line is
 *                   missing) - of a new text only, a kept one keeps its own
 *     space <before> <after> <line>
 *                   of the paragraph above, before its runs: the room
 *                   around its lines (from 1.0.1670; onepkg.h, ONE_SPACE_*)
 *                   - each the 32 bits of its float of half-inches as a
 *                   decimal number, which is the value the section had,
 *                   bit for bit, or "-" for none; one at least is given -
 *                   of a new text only, a kept one keeps its own
 *     tag <tagdef> <done> <created> <completed>
 *                   a note tag of the paragraph or table above, before its
 *                   runs or cells, a line each (from 1.0.1620; onepkg.h,
 *                   one_tag_ref): whether it is done, and when it was put
 *                   there and done, seconds since 1980-01-01 UTC, 0 for now
 *     run <fmt> <text>
 *                   a run of the paragraph above, in format fmt (the
 *                   formats' order from 0), its text UTF-8 to the line's end
 *                   (a vertical tab a line break within the paragraph)
 *     table <level> <rows> <cols> <borders> <width> [<width> ...]
 *                   a paragraph that is a new table (from 1.0.1500;
 *                   onepkg.h, one_para): its size, its borders shown (1) or
 *                   not (0), each column's width in half-inches; then its
 *                   cells, row by row, each a line
 *     cell          followed by the cell's paragraphs and their runs as
 *                   above ("para", "run"), and at the table's end
 *     endtable
 *                   A table kept as it is is a "para" with its identity.
 *     picture <level> <w> <h> <nat_w> <nat_h> <ext> <bytes>
 *                   a paragraph that is a new picture (from 1.0.1510;
 *                   onepkg.h, one_para), at most one a change, in the
 *                   outline or a cell: shown w by h, of the size nat_w by
 *                   nat_h (half-inches), a PNG or JPEG (ext), its file
 *                   bytes long - the files beside the profile as for a
 *                   new picture below
 *   picture <page> <x> <y> <w> <h> <nat_w> <nat_h> <ext> <bytes>
 *     a new outline at x, y holding the picture, as OneNote inserts one
 *     (from 1.0.1510; before, the picture stood on the page itself); the
 *     picture's file beside the profile, "<profile>.pic", and its web
 *     version, "<profile>.web" (empty: none) - the service put them there
 *     from what the page uploaded (bytes is its count of the first)
 *   remove <page> <child>
 *   unpage <page>
 *     the page taken out of the section (from 1.0.1680): the page series
 *     that names it taken off the section node (one_pkg_remove on that
 *     node), as a section looks after OneNote deleted a page - the page's
 *     object space stays in the file, and nothing lists it. A page that
 *     shares its series (from 1.0.1730; before, it was refused) goes out
 *     of the series, which is written anew (onepkg.h, one_pkg_page_out): a
 *     subpage alone, a page with subpages so that these become the
 *     subpages of the page before it. Never the section's only page; and
 *     what the writer refuses - a page after which one would be left two
 *     levels below the page before it, the section's first page where it
 *     has subpages - is said in the log
 *   unversion <page> <context>
 *     a version of the page taken off the page's history (from 1.0.1710;
 *     onepkg.h, one_pkg_remove_version): the version whose page is in that
 *     context, as the page list names it (onehtml.c, data-c) - its proxy
 *     off the history's root, in the history's own cell of the page's
 *     space. The page is not touched; the version's own cell stays in the
 *     file, and nothing lists it. A version the page does not list any
 *     more: "gone"
 *   level <page> <in|out>
 *     the page made a level deeper ("in": a page becomes a subpage of the
 *     page before it, a subpage of level 2 one of level 3) or a level less
 *     deep ("out") - Increase Indent and Decrease Indent of the page list's
 *     menu (from 1.0.1720; onepkg.h, one_pkg_page_level). Only this page's
 *     level changes. What would leave a page more than one level below the
 *     page before it is refused by the writer, and the log says why; the
 *     view offers a change by the same rule (onehtml.c, data-i and data-d)
 *   move <page> <child> <x> <y>
 *     an outline or a picture of the page to x, y (from 1.0)
 *   ink <page>
 *     ink drawn, erased or moved (from 1.0.1480; onepkg.h, one_pkg_ink),
 *     then a line each:
 *     drop <container>
 *                   an ink container of the page to take off it
 *     pen <colour> <width> <height> <tip> <transparency> <rop>
 *                   a pen the strokes below use, numbered from 0 in their
 *                   order: rrggbb, the tip's sides in whole HIMETRIC, 0 or
 *                   1, 0 to 255, 0 or 9
 *     stroke <pen> <x> <y> [<x> <y> ...]
 *                   a stroke with that pen, its points in whole HIMETRIC
 *                   from the page's corner, each in a container of its own
 *                   after what the page has
 *   repair <page> <picture>
 *     the picture's files written anew, as OneNote for Windows finds them
 *     (from 1.0.1600; onepkg.h, one_pkg_refile) - wherever it is on the page
 *   arrange <page> <front|forward|backward|back>
 *     what is chosen moved in the order of the page's children, in which
 *     each lies on those before it - Bring to Front, Bring Forward, Send
 *     Backward, Send to Back (from 1.0.1490; onepkg.h, one_pkg_arrange),
 *     then a line each:
 *     child <child> an outline, a picture or an ink container of the page
 *
 * Identities are written as the view writes them (onehtml.c, id_attr): 32
 * hexadecimal digits of the GUID, a full stop, the number; places and sizes
 * in half-inches, a decimal number with up to six digits after its point.
 * The page is found by its identity in the section as it is now, and so is
 * an outline to be rewritten - with every content to be kept, which must be
 * one of that outline's own: where any of them is gone (someone changed
 * the page meanwhile), the worker makes no request and says so, "gone" in
 * "<profile>.result"; a request made says "made", and for an outline then
 * the identity of each paragraph's content after the change, a line each
 * in the paragraphs' order (from 1.0.1430): the page takes them as the
 * paragraphs' own, so that a paragraph saved once is kept as it is when
 * another of its outline changes. A content named after "was" that is not
 * the outline's any more makes its paragraph a new one. Anything else that
 * is not what the service writes is refused (WX_ONE_READ). */
#define ONECHANGE_MAX   (65536u + 1024u)   /* the parameters file, at most  */
#define CHG_PARAS_MAX   200u               /* onepkg.h: one_pkg_put_outline */
#define CHG_RUNS_MAX    2048u
#define CHG_FMTS_MAX    48u
#define CHG_WIDTHS_MAX  256u               /* columns of an outline's new
                                            * tables, at most: 16 tables of 16 */
#define CHG_TAGS_MAX    512u               /* note tags of an outline's change */
#define CHG_PIC_MAX     (64u * 1024u * 1024u)   /* a picture's file, at most */
#define CHG_INK_POINTS  16384u             /* points of one ink change, at
                                            * most: a point takes four bytes
                                            * of the parameters at least     */

/* the outline the page sent: the tables' storage, and each table as an
 * array descriptor of it, through which every element is read and written
 * (chg_outline_spec); the spec views the part of each that was filled */
static one_para g_chg_paras_[CHG_PARAS_MAX];
static one_run  g_chg_runs_[CHG_RUNS_MAX];
static one_fmt  g_chg_fmts_[CHG_FMTS_MAX];
static one_xguid g_chg_made_[CHG_PARAS_MAX];  /* each paragraph's content after the change */
static float    g_chg_widths_[CHG_WIDTHS_MAX];   /* the new tables' columns' widths */
static one_tagdef  g_chg_tagdefs_[ONE_TAGDEFS_MAX];  /* the note tags' definitions */
static one_tag_ref g_chg_tags_[CHG_TAGS_MAX];        /* the paragraphs' note tags  */
static const $ARRAY(g_chg_paras, g_chg_paras_);
static const $ARRAY(g_chg_runs, g_chg_runs_);
static const $ARRAY(g_chg_fmts, g_chg_fmts_);
static const $ARRAY(g_chg_made, g_chg_made_);
static const $ARRAY(g_chg_widths, g_chg_widths_);
static const $ARRAY(g_chg_tagdefs, g_chg_tagdefs_);
static const $ARRAY(g_chg_tags, g_chg_tags_);
/* an ink change (chg_ink_spec): its containers to take away, its pens, its
 * strokes and their points, each table an array descriptor of its storage */
static one_xguid      g_ink_drops_[ONE_INK_DROPS_MAX];
static one_pen        g_ink_pens_[ONE_INK_PENS_MAX];
static one_ink_stroke g_ink_strokes_[ONE_INK_STROKES_MAX];
static int32_t        g_ink_points_[2u * CHG_INK_POINTS];
static const $ARRAY(g_ink_drops, g_ink_drops_);
static const $ARRAY(g_ink_pens, g_ink_pens_);
static const $ARRAY(g_ink_strokes, g_ink_strokes_);
static const $ARRAY(g_ink_points, g_ink_points_);

/*
* Function: chg_word
*
* Description: The next word of line from *at on - up to the next blank or the
*              line's end - in word, and *at past it and the one blank after
*              it. 1, or 0 where nothing is left.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*       at         size_t *          -               IN/OUT
*       word       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One course: no early return (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_word(const struct dsc$descriptor *line, size_t *at, struct dsc$descriptor *word)
{
    DSC_IN(line);
    size_t from = *at, end = *at, n = line->dsc$w_length;
    int found = 0;
    if (from < n) {
        while (end < n && ch_at(line, end) != ' ') end++;
        dsc_part(word, line, from, end - from);
        *at = end < n ? end + 1u : end;
        found = end > from;
    }
    return found;
}

/*
* Function: chg_num
*
* Description: The decimal number s - digits, then at most a point and up to
*              six digits - as a float in *v; its whole part at most 1000000.
*              1, or 0 for anything else (no sign, no exponent: the page writes
*              neither).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       v          float *           -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One return (rule 17); the description says the bound is the whole part
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_num(const struct dsc$descriptor *s, float *v)
{
    DSC_IN(s);
    uint64_t whole = 0, frac = 0, scale = 1;
    size_t i, n = s->dsc$w_length;
    int point = 0, digits = 0, ok = n > 0;
    for (i = 0; ok && i < n; i++) {
        unsigned c = ch_at(s, i);
        if (c == '.' && !point) {
            point = 1;
        } else if (c >= '0' && c <= '9') {
            digits++;
            if (!point) {
                whole = whole * 10u + (uint64_t) (c - '0');
                ok = whole <= 1000000u;
            } else {
                frac = frac * 10u + (uint64_t) (c - '0');
                scale *= 10u;
                ok = scale <= 1000000u;
            }
        } else {
            ok = 0;
        }
    }
    ok = ok && digits > 0;
    if (ok) *v = (float) ((double) whole + (double) frac / (double) scale);
    return ok;
}

/*
* Function: chg_colour
*
* Description: The colour s - six hexadecimal digits, red, green and blue, as
*              CSS writes them - as a COLORREF (0x00BBGGRR) in *c, or "-" as
*              ONE_FMT_COLOUR_NONE. 1, or 0 for anything else.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       c          uint32_t *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One course: no early returns (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_colour(const struct dsc$descriptor *s, uint32_t *c)
{
    DSC_IN(s);
    uint32_t rgb = 0;
    size_t i;
    int ok;
    if (s->dsc$w_length == 1u && ch_at(s, 0) == '-') {
        *c = ONE_FMT_COLOUR_NONE;
        ok = 1;
    } else {
        /* six digits, each 0-9 or a-f (16 marks any other character) */
        ok = s->dsc$w_length == 6u;
        for (i = 0; ok && i < 6u; i++) {
            unsigned d = ch_at(s, i);
            unsigned h = d >= '0' && d <= '9' ? (unsigned) (d - '0') : d >= 'a' && d <= 'f' ? (unsigned) (d - 'a' + 10) : 16u;
            ok = h != 16u;
            rgb = (rgb << 4) | (h & 0xFu);
        }
        /* rrggbb to 0x00BBGGRR */
        if (ok) *c = ((rgb >> 16) & 0xFFu) | (rgb & 0xFF00u) | ((rgb & 0xFFu) << 16);
    }
    return ok;
}

/*
* Function: chg_space
*
* Description: One word of a "space" line: the length which (ONE_SPACE_BEFORE,
*              ONE_SPACE_AFTER or ONE_SPACE_LINE) of the room around a
*              paragraph's lines. s is the 32 bits of its float as a decimal
*              number - in *bits then, with its bit set in *has - or "-" for a
*              length the paragraph does not have, which leaves both as they
*              are. 1, or 0 for anything else: what is no number, and a number
*              that is no length (onepkg.h, ONE_SPACE_MAX_BITS).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       which      uint32_t          -               IN
*       has        uint32_t *        -               OUT
*       bits       uint32_t *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_space(const struct dsc$descriptor *s, uint32_t which, uint32_t *has, uint32_t *bits)
{
    DSC_IN(s);
    uint64_t v = 0;
    int ok = 1;
    if (!(s->dsc$w_length == 1u && ch_at(s, 0) == '-')) {
        ok = dsc_to_u64(s, &v) && v <= ONE_SPACE_MAX_BITS;
        if (ok) {
            *bits = (uint32_t) v;
            *has |= 1u << which;
        }
    }
    return ok;
}

/*
* Function: chg_key
*
* Description: The identity s (onesave_key: 32 hexadecimal digits, a full stop,
*              the number) as an Extended GUID in *x. 1, or 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       x          one_xguid *       -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_key(const struct dsc$descriptor *s, one_xguid *x)
{
    DSC_IN(s);
    return onesave_key(s, &x->guid, &x->n);
}

/*
* Function: chg_find
*
* Description: The node under n (n itself included) whose identity is x, of any
*              kind; NULL where there is none. At most 64 deep, as the model
*              builds.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       n          one_node *   -               IN/OUT
*       x          one_xguid *  const           IN
*       depth      int          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One course: the search ends by its condition (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *chg_find(one_node *n, const one_xguid *x, int depth)
{
    one_node *c, *found = (one_node *) 0;
    if (n && depth <= 64) {
        if (n->oid_n == x->n && mem_eq(n->oid_guid, x->guid, 16)) found = n;
        /* the children in order, until one of them holds it */
        for (c = n->first_child; !found && c; c = c->next) found = chg_find(c, x, depth + 1);
    }
    return found;
}

/*
* Function: chg_element
*
* Description: The element under n - an outline, or an element of it - that
*              holds the node whose identity is x as its content (a paragraph's
*              text, picture or table; not one of its own child elements), or
*              NULL where none does - also a paragraph of a table's cell, under
*              the table's rows and cells. At most 64 deep, as the model
*              builds.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       n          one_node *   -               IN/OUT
*       x          one_xguid *  const           IN
*       depth      int          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the element holding a paragraph's content)
*   2026-12-21  Bruli       Claude       Through tables' rows and cells to a cell's paragraph
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *chg_element(one_node *n, const one_xguid *x, int depth)
{
    one_node *c, *found = (one_node *) 0;
    if (n && depth <= 64) {
        /* its children in order, until one is the content sought (then n
         * holds it) or an element under which it is */
        for (c = n->first_child; !found && c; c = c->next) {
            if (n->kind == ONE_OUTLINE_ELEMENT && c->oid_n == x->n && mem_eq(c->oid_guid, x->guid, 16))
                found = n;
            else if (c->kind == ONE_OUTLINE_ELEMENT || c->kind == ONE_TABLE || c->kind == ONE_TABLE_ROW ||
                     c->kind == ONE_TABLE_CELL)
                found = chg_element(c, x, depth + 1);
        }
    }
    return found;
}

/*
* Function: chg_author
*
* Description: The user's name of a change's parameters (line, UTF-8; empty
*              where the host gave none) as the writer takes it: UTF-16LE
*              without a terminating null, in author, a view of w16 (which
*              holds the conversion and is the caller's to free). A name that
*              is no UTF-8, or longer than a name OneNote keeps
*              (ONE_AUTHOR_MAX), counts as none: who made a change is said
*              where it is known, and a change is not refused for a name.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       line       dsc$descriptor *    const           IN
*       w16        dsc$descriptor *    -               IN/OUT
*       author     dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if line or w16
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the user's name, from the parameters' second line)
*
* Copyright: (C) Bruli, 2026
*
*/
static void chg_author(const struct dsc$descriptor *line, struct dsc$descriptor *w16, struct dsc64$descriptor *author)
{
    DSC_IN(line);
    DSC_IN(w16);
    struct dsc64$descriptor all;
    dsc64_init(author);
    /* utf8_to_utf16_dx ends the text with a code unit of 0, as Windows
     * takes it; the writer adds the null OneNote stores itself */
    if (line->dsc$w_length && $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(w16, line)) && w16->dsc$w_length >= 4u &&
        w16->dsc$w_length - 2u <= ONE_AUTHOR_MAX) {
        dsc64_of(&all, w16);
        dsc64_part(author, &all, 0, all.dsc64$q_length - 2u);
    }
}

/*
* Function: chg_made
*
* Description: The word of a change that was made, for "<profile>.result" (run_
*              onechange): "made", and for an outline (n paragraphs: n of
*              g_chg_made) each paragraph's content after the change on a line
*              of its own, written as the view writes an identity - 32
*              hexadecimal digits of the GUID, a full stop, the number - into
*              word. 1, or 0 (no memory).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       n          size_t            -               IN
*       word       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if word is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the paragraphs' identities after the change, for the page)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_made(size_t n, struct dsc$descriptor *word)
{
    DSC_IN(word);
    static const $DESCRIPTOR(k_made, "made");
    static const $DESCRIPTOR(k_nl, "\n");
    static const $DESCRIPTOR(k_dot, ".");
    struct dsc$descriptor g;
    one_xguid x;
    size_t i;
    int ok = $VMS_STATUS_SUCCESS(str$copy_dx(word, &k_made));
    for (i = 0; ok && i < n; i++) {
        arr_get(&x, sizeof x, &g_chg_made, i);
        dsc_view(&g, x.guid, sizeof x.guid);
        ok = $VMS_STATUS_SUCCESS(str$append(word, &k_nl)) && $VMS_STATUS_SUCCESS(dsc_append_hex(word, &g)) &&
             $VMS_STATUS_SUCCESS(str$append(word, &k_dot)) && $VMS_STATUS_SUCCESS(dsc_append_u64(word, x.n));
    }
    return ok;
}

/*
* Function: chg_int
*
* Description: The whole number s - one to seven decimal digits, no sign - in
*              *v. 1, or 0 for anything else (the page writes points and pens
*              so: onepkg.h bounds them further).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       v          uint32_t *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (the numbers of an ink change)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_int(const struct dsc$descriptor *s, uint32_t *v)
{
    DSC_IN(s);
    uint32_t n = 0;
    size_t i, len = s->dsc$w_length;
    int ok = len >= 1u && len <= 7u;
    for (i = 0; ok && i < len; i++) {
        unsigned c = ch_at(s, i);
        ok = c >= '0' && c <= '9';
        if (ok) n = n * 10u + (c - '0');
    }
    if (ok) *v = n;
    return ok;
}

/*
* Function: chg_outline_spec
*
* Description: The outline's formats, paragraphs and runs (see above, "a change
*              to a OneNote page") read from the parameters d from *at to their
*              end into the worker's tables (g_chg_*) and spec; the runs' text
*              turned to UTF-16LE into text, which the spec's text then views.
*              The lines' order is the page's: the formats and the note tags'
*              definitions first, then each paragraph with its alignment, the
*              room around its lines, its tags and runs - a new table with its
*              cells' (table, cell, endtable: each cell's paragraphs name their
*              table and cell, one_para). What the writer checks itself -
*              levels, styles, lists, the runs' ends against their text, a
*              table's size, widths and cells - it checks
*              (one_pkg_put_outline); here the form and the tables' bounds. 1,
*              or 0 for anything that is not what the service writes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t *          -               IN/OUT
*       text       buf *               -               IN/OUT
*       spec       one_outline_spec *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if text is not
*               a valid buf.
*               Changes g_chg_fmts_, g_chg_paras_, g_chg_runs_, g_chg_tagdefs_,
*               g_chg_tags_ and g_chg_widths_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One return (rule 17)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       para ... was <content>: a changed paragraph names the one it was
*   2026-12-21  Bruli       Claude       table, cell, endtable: a new table and its cells' paragraphs
*   2026-12-21  Bruli       Claude       picture: a new picture among the paragraphs
*   2026-12-22  Bruli       Claude       align: a paragraph's alignment
*   2026-12-22  Bruli       Claude       tagdef, tag: note tags and their definitions
*   2026-12-22  Bruli       Claude       space: the room around a paragraph's lines
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_outline_spec(const struct dsc64$descriptor *d, uint64_t *at, buf *text, one_outline_spec *spec)
{
    DSC64_IN(d);
    BLK_IN(text, buf);
    static const $DESCRIPTOR(k_fmt, "fmt");
    static const $DESCRIPTOR(k_para, "para");
    static const $DESCRIPTOR(k_tagdef, "tagdef");
    static const $DESCRIPTOR(k_new, "new");
    static const $DESCRIPTOR(k_align, "align");
    static const $DESCRIPTOR(k_space, "space");
    static const $DESCRIPTOR(k_tag, "tag");
    static const $DESCRIPTOR(k_run, "run");
    static const $DESCRIPTOR(k_was, "was");
    static const $DESCRIPTOR(k_none, "-");
    static const $DESCRIPTOR(k_table, "table");
    static const $DESCRIPTOR(k_cell, "cell");
    static const $DESCRIPTOR(k_endtable, "endtable");
    static const $DESCRIPTOR(k_picture, "picture");
    struct dsc$descriptor line, word, rest, room, units, ext;
    $DESCRIPTOR_D(w16);
    one_fmt f;
    one_para p;
    one_run r;
    float wv;
    one_tagdef def;
    one_tag_ref tag;
    size_t np = 0, nr = 0, nf = 0, nw = 0, nd = 0, nt = 0, pos, k;
    uint64_t v;
    /* the table being read: its paragraph's place plus 1 (0: none), the
     * cells begun in it */
    uint32_t table = 0, cells = 0;
    int ok = 1, more;

    (void) dsc_view(&ext, (const void *) 0, 0);

    /* each element is built in a local copy and stored into its table by
     * index (arr_put); a run adds to the paragraph before it, which is
     * copied out, changed and stored back */
    while (ok && *at < d->dsc64$q_length) {
        ok = onesave_line(d, at, &line);
        pos = 0;
        ok = ok && chg_word(&line, &pos, &word);
        if (ok && str$compare_eql(&word, &k_fmt) == 0) {
            ok = np == 0 && nf < CHG_FMTS_MAX;
            if (ok) {
                mem_fill(&f, 0, sizeof f);
                ok = chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_FMT_ALL;
                f.flags = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= 0xFFFFu;
                f.size2 = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && chg_colour(&word, &f.colour);
                ok = ok && chg_word(&line, &pos, &word) && chg_colour(&word, &f.highlight);
                /* the font: the rest of the line, "-" for the style's */
                ok = ok && pos < line.dsc$w_length;
                if (ok) {
                    dsc_part(&rest, &line, pos, line.dsc$w_length - pos);
                    ok = rest.dsc$w_length < ONE_FMT_FONT_MAX;
                    if (ok && str$compare_eql(&rest, &k_none) != 0) {
                        /* into the format's field, through a descriptor of
                         * it: dsc_put checks the name against its room */
                        dsc_view(&room, f.font, sizeof f.font);
                        ok = dsc_put(&room, 0, &rest);
                    }
                }
                arr_put(&g_chg_fmts, nf++, &f, sizeof f);
            }
        } else if (ok && str$compare_eql(&word, &k_para) == 0) {
            ok = np < CHG_PARAS_MAX;
            if (ok) {
                mem_fill(&p, 0, sizeof p);
                ok = chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_LEVEL_MAX;
                p.level = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v < ONE_STYLE_COUNT;
                p.style = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_LIST_NUMBER;
                p.list = (uint32_t) v;
                /* a content kept, or the one a changed paragraph had
                 * ("was": its content is named, but not kept) - or
                 * nothing more on the line: a new paragraph */
                more = ok && chg_word(&line, &pos, &word);
                if (more && str$compare_eql(&word, &k_was) == 0) {
                    ok = chg_word(&line, &pos, &word) && chg_key(&word, &p.content) && pos >= line.dsc$w_length;
                } else if (more) {
                    ok = chg_key(&word, &p.content) && pos >= line.dsc$w_length;
                    p.keep = 1;
                }
                p.text_at = text->d.dsc64$q_length;
                p.run_at = (uint32_t) nr;
                /* in a table: of its cell begun last, which there must be */
                ok = ok && (!table || cells > 0);
                p.in_table = table;
                p.cell = table ? cells - 1u : 0u;
                arr_put(&g_chg_paras, np++, &p, sizeof p);
            }
        } else if (ok && str$compare_eql(&word, &k_table) == 0) {
            /* a new table, not in another: its level, size, borders and
             * columns' widths (the writer checks their bounds) */
            ok = !table && np < CHG_PARAS_MAX;
            if (ok) {
                mem_fill(&p, 0, sizeof p);
                ok = chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_LEVEL_MAX;
                p.level = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_TABLE_ROWS_MAX;
                p.rows = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_TABLE_COLS_MAX;
                p.cols = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= 1u;
                p.borders = (uint32_t) v;
                p.width_at = (uint32_t) nw;
                for (k = 0; ok && k < p.cols; k++) {
                    ok = nw < CHG_WIDTHS_MAX && chg_word(&line, &pos, &word) && chg_num(&word, &wv);
                    if (ok) arr_put(&g_chg_widths, nw++, &wv, sizeof wv);
                }
                ok = ok && p.rows > 0 && p.cols > 0 && pos >= line.dsc$w_length;
                p.text_at = text->d.dsc64$q_length;
                p.run_at = (uint32_t) nr;
                arr_put(&g_chg_paras, np++, &p, sizeof p);
                table = (uint32_t) np;
                cells = 0;
            }
        } else if (ok && str$compare_eql(&word, &k_picture) == 0) {
            /* a new picture, in the outline or a cell: its level, sizes and
             * extension, and its file's size (the service split the upload
             * there into the files the caller reads; the writer checks the
             * sizes' bounds and the extension) */
            ok = np < CHG_PARAS_MAX && !ext.dsc$w_length && (!table || cells > 0);
            if (ok) {
                mem_fill(&p, 0, sizeof p);
                p.pic = 1;
                ok = chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= ONE_LEVEL_MAX;
                p.level = (uint32_t) v;
                ok = ok && chg_word(&line, &pos, &word) && chg_num(&word, &p.pic_w) && chg_word(&line, &pos, &word) &&
                     chg_num(&word, &p.pic_h) && chg_word(&line, &pos, &word) && chg_num(&word, &p.nat_w) &&
                     chg_word(&line, &pos, &word) && chg_num(&word, &p.nat_h) && chg_word(&line, &pos, &ext) &&
                     ext.dsc$w_length > 0 && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v > 0 &&
                     pos >= line.dsc$w_length;
                p.text_at = text->d.dsc64$q_length;
                p.run_at = (uint32_t) nr;
                p.in_table = table;
                p.cell = table ? cells - 1u : 0u;
                arr_put(&g_chg_paras, np++, &p, sizeof p);
            }
        } else if (ok && str$compare_eql(&word, &k_cell) == 0) {
            ok = table && pos >= line.dsc$w_length;
            cells++;
        } else if (ok && str$compare_eql(&word, &k_endtable) == 0) {
            ok = table && pos >= line.dsc$w_length;
            table = 0;
        } else if (ok && str$compare_eql(&word, &k_tagdef) == 0) {
            /* a note tag's definition: by its identity, or by what it is -
             * its label into the outline's text, where the writer takes it
             * from (what it may be the writer checks) */
            ok = np == 0 && nd < ONE_TAGDEFS_MAX && chg_word(&line, &pos, &word);
            if (ok) {
                mem_fill(&def, 0, sizeof def);
                def.highlight = ONE_FMT_COLOUR_NONE;
                if (str$compare_eql(&word, &k_new) != 0) {
                    def.known = 1;
                    ok = chg_key(&word, &def.key) && pos >= line.dsc$w_length;
                } else {
                    ok = chg_word(&line, &pos, &word) && chg_int(&word, &def.shape) &&
                         chg_word(&line, &pos, &word) && chg_int(&word, &def.type) &&
                         chg_word(&line, &pos, &word) && chg_colour(&word, &def.highlight) && pos < line.dsc$w_length;
                    if (ok) {
                        /* UTF-8 to UTF-16LE, without the code unit of 0
                         * utf8_to_utf16_dx ends it with */
                        dsc_part(&rest, &line, pos, line.dsc$w_length - pos);
                        ok = $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, &rest)) && w16.dsc$w_length >= 4u;
                    }
                    if (ok) {
                        dsc_part(&units, &w16, 0, w16.dsc$w_length - 2u);
                        def.label_at = text->d.dsc64$q_length;
                        def.label_len = units.dsc$w_length;
                        ok = buf_append(text, &units);
                    }
                }
                arr_put(&g_chg_tagdefs, nd++, &def, sizeof def);
            }
        } else if (ok && str$compare_eql(&word, &k_tag) == 0) {
            /* a note tag of the paragraph or table before it, before its
             * text or cells */
            ok = np > 0 && nt < CHG_TAGS_MAX;
            if (ok) arr_get(&p, sizeof p, &g_chg_paras, np - 1u);
            ok = ok && !p.nruns && !(table && cells > 0 && !p.in_table) && chg_word(&line, &pos, &word) &&
                 dsc_to_u64(&word, &v) && v < nd;
            tag.def = (uint32_t) v;
            ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= 1u;
            tag.done = (uint32_t) v;
            ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= 0xFFFFFFFFu;
            tag.created = (uint32_t) v;
            ok = ok && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) && v <= 0xFFFFFFFFu &&
                 pos >= line.dsc$w_length;
            tag.completed = (uint32_t) v;
            if (ok) {
                if (!p.ntags) p.tag_at = (uint32_t) nt;
                p.ntags++;
                arr_put(&g_chg_tags, nt++, &tag, sizeof tag);
                arr_put(&g_chg_paras, np - 1u, &p, sizeof p);
            }
        } else if (ok && str$compare_eql(&word, &k_align) == 0) {
            /* of the paragraph before it, said once and before its text
             * (what may be aligned the writer checks) */
            ok = np > 0;
            if (ok) arr_get(&p, sizeof p, &g_chg_paras, np - 1u);
            ok = ok && p.align == ONE_ALIGN_LEFT && !p.nruns && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) &&
                 v > ONE_ALIGN_LEFT && v <= ONE_ALIGN_RIGHT && pos >= line.dsc$w_length;
            if (ok) {
                p.align = (uint32_t) v;
                arr_put(&g_chg_paras, np - 1u, &p, sizeof p);
            }
        } else if (ok && str$compare_eql(&word, &k_space) == 0) {
            /* of the paragraph before it, said once and before its text:
             * three words, each the bits of a float or "-" for none - and
             * one of them at least is given, or the line would say nothing
             * (which paragraph may have room the writer checks) */
            ok = np > 0;
            if (ok) arr_get(&p, sizeof p, &g_chg_paras, np - 1u);
            ok = ok && !p.has_space && !p.nruns &&
                 chg_word(&line, &pos, &word) && chg_space(&word, ONE_SPACE_BEFORE, &p.has_space, &p.space_before) &&
                 chg_word(&line, &pos, &word) && chg_space(&word, ONE_SPACE_AFTER, &p.has_space, &p.space_after) &&
                 chg_word(&line, &pos, &word) && chg_space(&word, ONE_SPACE_LINE, &p.has_space, &p.space_line) &&
                 p.has_space && pos >= line.dsc$w_length;
            if (ok) arr_put(&g_chg_paras, np - 1u, &p, sizeof p);
        } else if (ok && str$compare_eql(&word, &k_run) == 0) {
            ok = np > 0;
            if (ok) arr_get(&p, sizeof p, &g_chg_paras, np - 1u);
            ok = ok && !p.keep && nr < CHG_RUNS_MAX && chg_word(&line, &pos, &word) && dsc_to_u64(&word, &v) &&
                 v < nf && pos < line.dsc$w_length;
            if (ok) {
                /* the text, UTF-8 to UTF-16LE: utf8_to_utf16_dx ends it with
                 * a code unit of 0, which is not the paragraph's */
                dsc_part(&rest, &line, pos, line.dsc$w_length - pos);
                ok = $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, &rest)) && w16.dsc$w_length >= 4u;
                if (ok) {
                    dsc_part(&units, &w16, 0, w16.dsc$w_length - 2u);
                    ok = buf_append(text, &units);
                    p.text_len += units.dsc$w_length;
                    r.end = (uint32_t) (p.text_len / 2u);
                    r.fmt = (uint32_t) v;
                    arr_put(&g_chg_runs, nr++, &r, sizeof r);
                    p.nruns++;
                    arr_put(&g_chg_paras, np - 1u, &p, sizeof p);
                }
            }
        } else {
            ok = 0;
        }
    }
    str$free1_dx(&w16);
    /* an outline of no paragraph is no outline; a table must have ended */
    ok = ok && np > 0 && !table;
    if (ok) {
        /* the spec views the filled part of each table */
        mem_fill(spec, 0, sizeof *spec);
        blk_init(&spec->blk, one_outline_spec_BID, sizeof *spec);
        dsc64_part(&spec->text, &text->d, 0, text->d.dsc64$q_length);
        arr_head(&spec->paras, &g_chg_paras, np);
        arr_head(&spec->runs, &g_chg_runs, nr);
        arr_head(&spec->fmts, &g_chg_fmts, nf);
        arr_head(&spec->widths, &g_chg_widths, nw);
        arr_head(&spec->tagdefs, &g_chg_tagdefs, nd);
        arr_head(&spec->tags, &g_chg_tags, nt);
        /* a new picture's files are the caller's to read (run_onechange) */
        dsc64_init(&spec->pic);
        dsc64_init(&spec->web);
        mem_move(&spec->ext, &ext, sizeof spec->ext);
    }
    return ok;
}

/*
* Function: chg_page
*
* Description: The page of doc whose page node is key: its object space and
*              page node in *space and *node (one_doc_page_ids) and the page
*              itself; NULL where the section has no such page now.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       key        one_xguid *  const           IN
*       space      one_xguid *  -               OUT
*       node       one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       One course: the search ends by its condition (rule 17)
*
* Copyright: (C) Bruli, 2026
*
*/
static one_node *chg_page(const one_doc *doc, const one_xguid *key, one_xguid *space, one_xguid *node)
{
    one_node *found = (one_node *) 0;
    size_t i;
    for (i = 0; !found && i < one_doc_page_count(doc); i++) {
        one_node *pg = one_doc_page(doc, i);
        if (pg && pg->oid_n == key->n && mem_eq(pg->oid_guid, key->guid, 16) &&
            one_doc_page_ids(doc, i, space, node))
            found = pg;
    }
    return found;
}

/*
* Function: chg_series
*
* Description: Where the page pg of doc is listed (onemodel.h,
*              one_doc_page_series): the section node in *section, its object
*              space in *space, the page series that names the page in *series.
*              How many pages that series names; 0 - with nothing set
*              - where pg is no page of doc or the section does not say.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       pg         one_node *   const           IN
*       space      one_xguid *  -               OUT
*       section    one_xguid *  -               OUT
*       series     one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page taken out of a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint32_t chg_series(const one_doc *doc, const one_node *pg, one_xguid *space, one_xguid *section,
                           one_xguid *series)
{
    size_t i, n = one_doc_page_count(doc), at = n;
    for (i = 0; at == n && i < n; i++) {
        if (one_doc_page(doc, i) == pg) at = i;
    }
    return at < n ? one_doc_page_series(doc, at, space, section, series) : 0u;
}

/*
* Function: chg_version
*
* Description: What lists the version of the page pg of doc whose page is in
*              the context ctx (onemodel.h, one_doc_version_ids): the page's
*              object space, the history's context, the history's root and the
*              version's proxy. The version is found by its context, not by its
*              number, which changes when a version before it goes. 1, or 0
*              where the page has no such version (any more).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       doc        one_doc *    const           IN
*       pg         one_node *   const           IN
*       ctx        one_xguid *  const           IN
*       space      one_xguid *  -               OUT
*       hctx       one_xguid *  -               OUT
*       root       one_xguid *  -               OUT
*       proxy      one_xguid *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a version of a page deleted)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_version(const one_doc *doc, const one_node *pg, const one_xguid *ctx, one_xguid *space,
                       one_xguid *hctx, one_xguid *root, one_xguid *proxy)
{
    size_t i, n = one_doc_page_count(doc), at = n, k, nv;
    struct dsc64$descriptor who;
    one_xguid vs, vc;
    uint64_t when = 0;
    int found = 0;
    for (i = 0; at == n && i < n; i++) {
        if (one_doc_page(doc, i) == pg) at = i;
    }
    nv = at < n ? one_doc_version_count(doc, at) : 0u;
    for (k = 0; !found && k < nv; k++) {
        found = one_doc_version(doc, at, k, &when, &who, &vs, &vc) && vc.n == ctx->n &&
                mem_eq(vc.guid, ctx->guid, sizeof vc.guid) && one_doc_version_ids(doc, at, k, space, hctx, root, proxy);
    }
    return found;
}

/* ---- a version of a page (run_oneversion) ----------------------------------
 *
 * A page's earlier states are in the section itself (onemodel.h,
 * one_doc_version): the page of a section lists them, and the editing page
 * asks for one when its entry is chosen (app.c, h_onenote_version). The
 * service hands over the section as the host has it now and, beside the
 * profile, "<profile>.version": its first line "oneversion 1", its second
 * the page's identity as the view writes it, its third the page's place
 * among the section's pages (from 1: the address the version's article gets
 * is built from it), its fourth the version's number, the oldest 1 - as the
 * page list names it. The output is the version's article (onehtml.h,
 * one_html_version) - or nothing, an empty file, where the page or the
 * version is not there any more: someone changed the section meanwhile. */

/*
* Function: run_oneversion
*
* Description: Writes one version of a page of the section in to out, as above:
*              the parameters read, the section opened, the page found by its
*              identity and the version by its number - counted from the
*              oldest, where the history lists the newest first -, the
*              version's cell read as a document of its own
*              (one_doc_open_version) and written as its article. An empty out
*              where the page or the version is gone. WX_OK, WX_ONE_READ or
*              WX_ONE_WRITE.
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
*               Through diag, diag_begin, diag_host, file_get64, file_put64:
*               changes dsc_nul and g_diag; writes files, pipes or devices;
*               opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page's versions)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_oneversion(const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                          const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "oneversion 1");
    static const $DESCRIPTOR(k_version, ".version");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a version are not what the service writes");
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_version, "OneNote: the version of the page could not be opened");
    static const $DESCRIPTOR(d_html, "OneNote: the version could not be written");
    buf params, file, html;
    const struct dsc$descriptor *why = NULL;
    struct dsc64$descriptor image, who;
    struct dsc$descriptor line;
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(code);
    one_doc *doc = (one_doc *) 0, *vd = (one_doc *) 0;
    one_node *pg;
    one_xguid pkey, space, node, vspace, vctx;
    uint64_t at = 0, place = 0, ver = 0, when = 0;
    size_t i, n, pi, nv;
    int rc = WX_OK, owned = 0, ok;
    buf_init(&params, 0, 1024u);
    buf_init(&file, 0, ONE_FILE_MAX);
    buf_init(&html, 0, 0);
    dsc64_init(&image);
    ok = $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_version, DSC_END)) && file_get64(&path, &params) &&
         onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && chg_key(&line, &pkey) &&
         onesave_line(&params.d, &at, &line) && dsc_to_u64(&line, &place) && place >= 1u &&
         onesave_line(&params.d, &at, &line) && dsc_to_u64(&line, &ver) && ver >= 1u;
    if (!ok) {
        diag(&d_params, NULL);
        rc = WX_ONE_READ;
    } else if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
    } else if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
    } else if ((doc = one_doc_open(0, &image, &why)) == (one_doc *) 0) {
        diag_begin(&d_open, why, &image);
        rc = WX_ONE_READ;
    } else {
        /* the page by its identity, and which of the section's it is */
        pg = chg_page(doc, &pkey, &space, &node);
        n = one_doc_page_count(doc);
        pi = n;
        for (i = 0; pg && pi == n && i < n; i++) {
            if (one_doc_page(doc, i) == pg) pi = i;
        }
        nv = pi < n ? one_doc_version_count(doc, pi) : 0u;
        /* the history lists the newest first; the number counts from the
         * oldest */
        if (ver <= nv && one_doc_version(doc, pi, nv - (size_t) ver, &when, &who, &vspace, &vctx)) {
            vd = one_doc_open_version(0, &image, &vspace, &vctx, &why);
            if (!vd) {
                diag_begin(&d_version, why, &image);
                rc = WX_ONE_READ;
            } else if (one_doc_page_count(vd) && !one_html_version(vd, (size_t) place, (size_t) ver, &html)) {
                diag(&d_html, NULL);
                rc = WX_ONE_WRITE;
            }
        }
        /* written also where it is empty: the page or the version is gone */
        if (rc == WX_OK && !file_put64(out, &html.d)) {
            diag(&d_html, NULL);
            rc = WX_ONE_WRITE;
        }
    }
    if (owned) dsc64_free1(&image, 0);
    str$free1_dx(&path);
    str$free1_dx(&code);
    buf_free(&html);
    buf_free(&file);
    buf_free(&params);
    return rc;
}

/* ---- a page copied into a section (run_onecopy) -----------------------------
 *
 * Move/copy of the page list's menu (web/onenote.js; app.c, h_onenote_copy):
 * the service asks for the request that adds to a section a page with the
 * content of a page of that section or of another (onepkg.h,
 * one_pkg_copy_page), with the section the page goes to as the host's
 * cobalt Query Changes answer gave it (in, a ".one") and the output's name
 * ending in ".onecopy", where the request goes. Its parameters are in
 * "<profile>.copy": the first line "onecopy 1", then, a line each, the
 * random bytes in hexadecimal (the writer needs fresh GUIDs), the time of
 * the request as a FILETIME in decimal, the page's identity as the view of
 * its section writes it, "keep" or "new" - whether the copy is named by the
 * GUID its page is named by (a page that is moved: it is taken out of its
 * section afterwards) or by one of its own -, and "same" or "other": where
 * the page is - in the section itself, or in another, which is then the
 * file "<profile>.from" as the host gave it (a cobalt answer, or the
 * section's file).
 *
 * The copy's title is the name the page list gives the page (onehtml.h,
 * one_html_page_name), its first 255 characters: what the reader saw when
 * choosing the page, and nothing the request brings along. The worker's
 * word goes into "<profile>.result" (onesave_result): "made", or "gone"
 * where the page is not in its section any more - someone took it away
 * meanwhile - and no request is written. */
#define ONECOPY_MAX 8192u   /* the parameters file, at most                   */

/*
* Function: utf8_units_cut
*
* Description: How many bytes of the UTF-8 text t hold its first characters
*              that make max UTF-16 code units at most - whole characters only
*              (one of four bytes is two units, any other one): where a title
*              is cut that may have 255 characters.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       t          dsc64$descriptor *  const           IN
*       max        size_t              -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t utf8_units_cut(const struct dsc64$descriptor *t, size_t max)
{
    DSC64_IN(t);
    size_t n = (size_t) t->dsc64$q_length, i = 0, units = 0, len, u;
    int more = 1;
    while (more && i < n) {
        unsigned c = rd_u8(t, i);
        len = c < 0x80u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u;
        u = len == 4u ? 2u : 1u;
        more = units + u <= max && len <= n - i;
        if (more) {
            units += u;
            i += len;
        }
    }
    return i;
}

/*
* Function: run_onecopy
*
* Description: The request that adds to the section in a copy of a page (see
*              above): the parameters read from the file beside the profile
*              prof, the section unwrapped (cobalt_binary), the section the
*              page is in read - the same, or the file beside the profile - and
*              opened, the page found by its identity (chg_page) and named as
*              the page list names it, the request made (one_pkg_copy_page) and
*              written to out, with the word "made" beside the profile - or
*              "gone" and no request where the page is not there any more. Exit
*              codes as for a section: WX_ONE_READ (parameters, or a section
*              that cannot be read), WX_ONE_WRITE (no request made or written),
*              with the reason in the note.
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
*               onesave_result and 1 more: changes dsc_nul, g_diag, g_rnd_at,
*               g_rnd_bytes and g_rnd_n; writes files, pipes or devices; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-22  Bruli       Claude       New (a page copied into a section)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onecopy(const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                       const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "onecopy 1");
    static const $DESCRIPTOR(k_copy, ".copy");
    static const $DESCRIPTOR(k_from, ".from");
    static const $DESCRIPTOR(k_keep, "keep");
    static const $DESCRIPTOR(k_new, "new");
    static const $DESCRIPTOR(k_same, "same");
    static const $DESCRIPTOR(k_other, "other");
    static const $DESCRIPTOR(w_made, "made");
    static const $DESCRIPTOR(w_gone, "gone");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a page's copy are not what the service writes");
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_from, "OneNote: the section the page is copied from could not be read");
    static const $DESCRIPTOR(d_from_open, "OneNote: the section the page is copied from could not be opened");
    static const $DESCRIPTOR(d_make, "OneNote: the request for a page's copy could not be made");
    static const $DESCRIPTOR(d_write, "OneNote: the request for a page's copy could not be written");
    buf params, file, from;
    struct dsc$descriptor line, name8;
    struct dsc64$descriptor image, source, req, detail, name, text16, title16;
    $DESCRIPTOR_D(ppath);
    $DESCRIPTOR_D(fpath);
    $DESCRIPTOR_D(w16);
    $DESCRIPTOR_D(code);
    const struct dsc$descriptor *why = NULL;
    one_doc *doc = (one_doc *) 0;
    one_node *pg;
    one_xguid pkey, space, node;
    uint64_t at = 0, created = 0;
    size_t i, n, pi;
    unsigned int st = ONE_S_OK;
    int rc = WX_OK, ok, owned = 0, sowned = 0, keep = 0, other = 0, gone = 0;

    buf_init(&params, 0, ONECOPY_MAX);
    buf_init(&file, 0, ONE_FILE_MAX);
    buf_init(&from, 0, ONE_FILE_MAX);
    dsc64_init(&image);
    dsc64_init(&source);
    dsc64_init(&req);
    ok = $VMS_STATUS_SUCCESS(str$concat(&ppath, prof, &k_copy, DSC_END)) &&
         $VMS_STATUS_SUCCESS(str$concat(&fpath, prof, &k_from, DSC_END)) && file_get64(&ppath, &params) &&
         onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && rnd_from_hex(&line) && onesave_line(&params.d, &at, &line) &&
         dsc_to_u64(&line, &created) && onesave_line(&params.d, &at, &line) && chg_key(&line, &pkey) &&
         onesave_line(&params.d, &at, &line);
    if (ok) {
        keep = str$compare_eql(&line, &k_keep) == 0;
        ok = (keep || str$compare_eql(&line, &k_new) == 0) && onesave_line(&params.d, &at, &line);
    }
    if (ok) {
        other = str$compare_eql(&line, &k_other) == 0;
        ok = other || str$compare_eql(&line, &k_same) == 0;
    }
    if (!ok) {
        diag(&d_params, NULL);
        rc = WX_ONE_READ;
    } else if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
    } else if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
    } else if (other && !file_get64(&fpath, &from)) {
        diag(&d_from, NULL);
        rc = WX_ONE_READ;
    } else if (other && cobalt_binary(&from.d, &source, &sowned, &code, &why) != ONE_S_OK) {
        diag_host(&d_from_open, why, &code);
        rc = WX_ONE_READ;
    } else {
        /* the page's own section: the same bytes, a view of them */
        if (!other) dsc64_part(&source, &image, 0, image.dsc64$q_length);
        doc = one_doc_open(0, &source, &why);
        if (!doc) {
            diag_begin(&d_from_open, why, &source);
            rc = WX_ONE_READ;
        } else {
            /* the page by its identity, and which of the section's it is:
             * the list names it by its place */
            pg = chg_page(doc, &pkey, &space, &node);
            n = one_doc_page_count(doc);
            pi = n;
            for (i = 0; pg && pi == n && i < n; i++) {
                if (one_doc_page(doc, i) == pg) pi = i;
            }
            gone = pi == n;
            if (!gone) {
                /* its name in the list (a view of the document's text,
                 * which lives until the process ends), cut to what a title
                 * may hold, as UTF-16LE. utf8_to_utf16_dx ends the text
                 * with a code unit of 0; the writer takes the title
                 * without one (run_onepage) */
                one_html_page_name(doc, pi, &name);
                dsc64_init(&title16);
                ok = $VMS_STATUS_SUCCESS(dsc64_text(&name8, &name, 0, utf8_units_cut(&name, 255u)));
                if (ok && name8.dsc$w_length)
                    ok = $VMS_STATUS_SUCCESS(utf8_to_utf16_dx(&w16, &name8)) && w16.dsc$w_length >= 2u;
                if (ok && w16.dsc$w_length) {
                    dsc64_of(&text16, &w16);
                    dsc64_part(&title16, &text16, 0, text16.dsc64$q_length - 2u);
                }
                st = ok ? one_pkg_copy_page(0, &image, &source, onesave_rnd, &space, &node, &title16, keep, created,
                                            &req, &why)
                        : ONE_E_NOMEM;
                gone = st == ONE_E_GONE;
            }
            if (gone) {
                if (!onesave_result(prof, &w_gone)) rc = WX_ONE_WRITE;
            } else if (st != ONE_S_OK) {
                if (why) dsc64_of(&detail, why);
                diag(&d_make, why ? &detail : NULL);
                rc = WX_ONE_WRITE;
            } else if (!file_put64(out, &req) || !onesave_result(prof, &w_made)) {
                diag(&d_write, NULL);
                rc = WX_ONE_WRITE;
            }
        }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (sowned) dsc64_free1(&source, 0);
    if (owned) dsc64_free1(&image, 0);
    mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    str$free1_dx(&w16);
    str$free1_dx(&ppath);
    str$free1_dx(&fpath);
    str$free1_dx(&code);
    buf_free(&from);
    buf_free(&file);
    buf_free(&params);
    return rc;
}

/*
* Function: chg_ink_spec
*
* Description: An ink change's lines (see above, "a change to a OneNote page")
*              read from the parameters d from *at to their end into the
*              worker's tables (g_ink_*) and spec, which views what each holds:
*              "drop" with a container's identity, "pen" with its six values,
*              "stroke" with its pen's number and its points - in any order,
*              each table within its bound. What the writer checks itself - the
*              pens' values, a stroke's pen, the points' bounds, a container
*              named twice - it checks (one_pkg_ink); here the form. 1, or 0
*              for anything that is not what the service writes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t *          -               IN/OUT
*       spec       one_ink_spec *      -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Changes g_ink_drops_, g_ink_pens_, g_ink_points_ and
*               g_ink_strokes_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-20  Bruli       Claude       New (an ink change's lines)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_ink_spec(const struct dsc64$descriptor *d, uint64_t *at, one_ink_spec *spec)
{
    DSC64_IN(d);
    static const $DESCRIPTOR(k_drop, "drop");
    static const $DESCRIPTOR(k_pen, "pen");
    static const $DESCRIPTOR(k_stroke, "stroke");
    struct dsc$descriptor line, op, word;
    size_t ndrop = 0, npen = 0, nst = 0, npt = 0, pos;
    uint32_t v, x, y;
    one_xguid g;
    one_pen pen;
    one_ink_stroke st;
    int ok = 1;
    while (ok && *at < d->dsc64$q_length) {
        pos = 0;
        ok = onesave_line(d, at, &line) && chg_word(&line, &pos, &op);
        if (ok && str$compare_eql(&op, &k_drop) == 0) {
            ok = ndrop < ONE_INK_DROPS_MAX && chg_word(&line, &pos, &word) && chg_key(&word, &g) &&
                 pos >= line.dsc$w_length;
            if (ok) arr_put(&g_ink_drops, ndrop++, &g, sizeof g);
        } else if (ok && str$compare_eql(&op, &k_pen) == 0) {
            mem_fill(&pen, 0, sizeof pen);
            ok = npen < ONE_INK_PENS_MAX && chg_word(&line, &pos, &word) && chg_colour(&word, &pen.colour) &&
                 pen.colour != ONE_FMT_COLOUR_NONE && chg_word(&line, &pos, &word) && chg_int(&word, &v);
            pen.width = (float) v;
            ok = ok && chg_word(&line, &pos, &word) && chg_int(&word, &v);
            pen.height = (float) v;
            ok = ok && chg_word(&line, &pos, &word) && chg_int(&word, &pen.tip) && chg_word(&line, &pos, &word) &&
                 chg_int(&word, &pen.transparency) && chg_word(&line, &pos, &word) && chg_int(&word, &pen.rop) &&
                 pos >= line.dsc$w_length;
            if (ok) arr_put(&g_ink_pens, npen++, &pen, sizeof pen);
        } else if (ok && str$compare_eql(&op, &k_stroke) == 0) {
            /* the pen's number, then the points to the line's end */
            ok = nst < ONE_INK_STROKES_MAX && chg_word(&line, &pos, &word) && chg_int(&word, &st.pen);
            st.point_at = (uint32_t) (2u * npt);
            st.npoints = 0;
            while (ok && pos < line.dsc$w_length) {
                ok = npt < CHG_INK_POINTS && chg_word(&line, &pos, &word) && chg_int(&word, &x) &&
                     chg_word(&line, &pos, &word) && chg_int(&word, &y);
                if (ok) {
                    arr_set_int(&g_ink_points, 2u * npt, (int) x);
                    arr_set_int(&g_ink_points, 2u * npt + 1u, (int) y);
                    npt++;
                    st.npoints++;
                }
            }
            ok = ok && st.npoints > 0;
            if (ok) arr_put(&g_ink_strokes, nst++, &st, sizeof st);
        } else {
            ok = 0;
        }
    }
    blk_init(&spec->blk, one_ink_spec_BID, sizeof *spec);
    arr_head(&spec->drop, &g_ink_drops, ndrop);
    arr_head(&spec->pens, &g_ink_pens, npen);
    arr_head(&spec->strokes, &g_ink_strokes, nst);
    arr_head(&spec->points, &g_ink_points, 2u * npt);
    return ok && ndrop + nst > 0;
}

/*
* Function: chg_child
*
* Description: The child of the page pg whose identity is x - an outline, a
*              picture, an ink container hanging off the page itself, where the
*              section has it now -, or NULL. The writer finds any node of the
*              page's space (a paragraph's picture too); which of them are the
*              page's own children the model says.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       pg         one_node *   const           IN
*       x          one_xguid *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (taken out of run_onechange, for Arrange too)
*
* Copyright: (C) Bruli, 2026
*
*/
static const one_node *chg_child(const one_node *pg, const one_xguid *x)
{
    const one_node *m = pg->first_child;
    while (m && !(m->oid_n == x->n && mem_eq(m->oid_guid, x->guid, 16))) m = m->next;
    return m;
}

/*
* Function: chg_way
*
* Description: The way of arranging the word w names (see above, "a change to a
*              OneNote page": front, forward, backward, back) in *how
*              (onepkg.h, ONE_ARRANGE_*). 1, or 0 for any other word.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  const           IN
*       how        unsigned int *    -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_way(const struct dsc$descriptor *w, unsigned int *how)
{
    DSC_IN(w);
    static const $DESCRIPTOR(k_front, "front");
    static const $DESCRIPTOR(k_forward, "forward");
    static const $DESCRIPTOR(k_backward, "backward");
    static const $DESCRIPTOR(k_back, "back");
    int ok = 1;
    if (str$compare_eql(w, &k_front) == 0) {
        *how = ONE_ARRANGE_FRONT;
    } else if (str$compare_eql(w, &k_forward) == 0) {
        *how = ONE_ARRANGE_FORWARD;
    } else if (str$compare_eql(w, &k_backward) == 0) {
        *how = ONE_ARRANGE_BACKWARD;
    } else if (str$compare_eql(w, &k_back) == 0) {
        *how = ONE_ARRANGE_BACK;
    } else {
        ok = 0;
    }
    return ok;
}

/*
* Function: chg_kids
*
* Description: An Arrange change's lines (see above, "a change to a OneNote
*              page": "child" with an identity) read from the parameters d from
*              *at to their end into the worker's table of identities
*              (g_ink_drops, which an ink change takes its containers to take
*              away in - a change is one or the other) and kids, which views
*              what it holds: at least one, at most ONE_INK_DROPS_MAX. Whether
*              each is a child of the page, and none named twice, is checked
*              where the section is read (run_onechange; one_pkg_arrange). 1,
*              or 0 for anything that is not what the service writes.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       d          dsc64$descriptor *  const           IN
*       at         uint64_t *          -               IN/OUT
*       kids       dsc$descriptor_a *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Changes g_ink_drops_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-21  Bruli       Claude       New (the page's order: Arrange)
*
* Copyright: (C) Bruli, 2026
*
*/
static int chg_kids(const struct dsc64$descriptor *d, uint64_t *at, struct dsc$descriptor_a *kids)
{
    DSC64_IN(d);
    static const $DESCRIPTOR(k_child, "child");
    struct dsc$descriptor line, op, word;
    size_t n = 0, pos;
    one_xguid g;
    int ok = 1;
    while (ok && *at < d->dsc64$q_length) {
        pos = 0;
        ok = onesave_line(d, at, &line) && chg_word(&line, &pos, &op) && str$compare_eql(&op, &k_child) == 0 &&
             n < ONE_INK_DROPS_MAX && chg_word(&line, &pos, &word) && chg_key(&word, &g) &&
             pos >= line.dsc$w_length;
        if (ok) arr_put(&g_ink_drops, n++, &g, sizeof g);
    }
    arr_head(kids, &g_ink_drops, n);
    return ok && n > 0;
}

/*
* Function: run_onechange
*
* Description: The request making the change described beside the profile prof
*              (see above, "a change to a OneNote page") to the section in: the
*              parameters read, the section unwrapped (cobalt_binary) and read
*              (one_doc_open), the page found by its identity (chg_page) - and
*              for a rewritten outline the outline and every content to be kept
*              (chg_find), for a move the child among the page's own
*              (chg_child), for ink and Arrange the children they name -, the
*              request made (one_pkg_put_outline, one_pkg_new_picture,
*              one_pkg_remove, one_pkg_move, one_pkg_ink, one_pkg_arrange,
*              one_pkg_remove_version, one_pkg_page_level, one_pkg_page_out)
*              and written to out, and "made" written to "<profile>.result";
*              "gone" there, and no request, where the page, the outline, a
*              content or the child is not there any more. Exit codes as for a
*              section: WX_ONE_READ (parameters that are not what the service
*              writes, a section or a picture that cannot be read),
*              WX_ONE_WRITE (no request made or written), with the reason in
*              the note.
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
*               Through chg_ink_spec, chg_kids, chg_outline_spec, diag,
*               diag_begin, diag_host and 5 more: changes dsc_nul, g_chg_fmts_,
*               g_chg_paras_, g_chg_runs_, g_chg_tagdefs_, g_chg_tags_,
*               g_chg_widths_, g_diag and 8 more; writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New (changes to a page through cobalt)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       An outline or a picture moved on its page (one_pkg_move)
*   2026-12-20  Bruli       Claude       onechange 2: the user's name; elements named; new identities answered
*   2026-12-20  Bruli       Claude       ink: containers taken away, strokes put on (one_pkg_ink)
*   2026-12-21  Bruli       Claude       arrange: the page's children in a new order (one_pkg_arrange)
*   2026-12-21  Bruli       Claude       A table kept by its identity
*   2026-12-21  Bruli       Claude       A picture paragraph's files; a new picture with its author
*   2026-12-22  Bruli       Claude       A picture's files written anew (repair)
*   2026-12-22  Bruli       Claude       unpage: a page taken out of the section (its series off the section node)
*   2026-12-22  Bruli       Claude       "unversion": a version taken off its page's history
*   2026-12-22  Bruli       Claude       "level": a page made a subpage, or a subpage a page
*   2026-12-22  Bruli       Claude       unpage: a page out of a series it shares (one_pkg_page_out)
*
* Copyright: (C) Bruli, 2026
*
*/
static int run_onechange(const struct dsc$descriptor *in, const struct dsc$descriptor *prof,
                         const struct dsc$descriptor *out)
{
    DSC_IN(in);
    DSC_IN(prof);
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "onechange 2");
    static const $DESCRIPTOR(k_change, ".change");
    static const $DESCRIPTOR(k_pic, ".pic");
    static const $DESCRIPTOR(k_web, ".web");
    static const $DESCRIPTOR(k_outline, "outline");
    static const $DESCRIPTOR(k_picture, "picture");
    static const $DESCRIPTOR(k_remove, "remove");
    static const $DESCRIPTOR(k_unpage, "unpage");
    static const $DESCRIPTOR(k_unversion, "unversion");
    static const $DESCRIPTOR(k_level, "level");
    static const $DESCRIPTOR(k_in, "in");
    static const $DESCRIPTOR(k_out, "out");
    static const $DESCRIPTOR(k_move, "move");
    static const $DESCRIPTOR(k_ink, "ink");
    static const $DESCRIPTOR(k_arrange, "arrange");
    static const $DESCRIPTOR(k_repair, "repair");
    static const $DESCRIPTOR(k_new, "new");
    static const $DESCRIPTOR(w_gone, "gone");
    static const $DESCRIPTOR(y_only, "the section's only page is not taken out of it");
    static const $DESCRIPTOR(y_unlisted, "no page series is known that lists the page");
    static const $DESCRIPTOR(d_params, "OneNote: the parameters of a change are not what the service writes");
    static const $DESCRIPTOR(d_read, "OneNote: the section file could not be read");
    static const $DESCRIPTOR(d_open, "OneNote: the section could not be opened");
    static const $DESCRIPTOR(d_pic, "OneNote: the picture could not be read");
    static const $DESCRIPTOR(d_make, "OneNote: the request for a change could not be made");
    static const $DESCRIPTOR(d_write, "OneNote: the request for a change could not be written");
    static const one_xguid k_nobody;    /* all zero: no identity */
    buf params, file, text, pic, web;
    struct dsc$descriptor line, op, word, ext;
    struct dsc64$descriptor image, req, detail, author;
    struct dsc$descriptor_a made, kids;
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(code);
    $DESCRIPTOR_D(who16);
    $DESCRIPTOR_D(result);
    const struct dsc$descriptor *why = NULL;
    one_xguid pkey, space, pnode, okey, child;
    one_outline_spec spec;
    one_ink_spec ink;
    one_node *pg = (one_node *) 0, *ol = (one_node *) 0;
    one_doc *doc = (one_doc *) 0;
    uint64_t at = 0, created = 0;
    size_t pos = 0, i;
    float x = 0, y = 0, w = 0, h = 0, nw = 0, nh = 0;
    unsigned int st = ONE_S_OK, how = 0;
    int rc = WX_OK, ok, owned = 0, fresh = 0, gone = 0, deeper = 0;

    buf_init(&params, 0, ONECHANGE_MAX);
    buf_init(&file, 0, ONE_FILE_MAX);
    buf_init(&text, 0, (size_t) CHG_PARAS_MAX * 16000u);
    buf_init(&pic, 0, CHG_PIC_MAX);
    buf_init(&web, 0, CHG_PIC_MAX);
    dsc64_init(&image);
    dsc64_init(&req);
    dsc64_init(&author);
    ok = $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_change, DSC_END)) && file_get64(&path, &params) &&
         onesave_line(&params.d, &at, &line) && str$compare_eql(&line, &k_head) == 0 &&
         onesave_line(&params.d, &at, &line) && rnd_from_hex(&line) && onesave_line(&params.d, &at, &line) &&
         dsc_to_u64(&line, &created) && onesave_line(&params.d, &at, &line);
    /* the user's name: who OneNote shows beside what the change writes */
    if (ok) chg_author(&line, &who16, &author);
    ok = ok && onesave_line(&params.d, &at, &line) && chg_word(&line, &pos, &op) && chg_word(&line, &pos, &word) &&
         chg_key(&word, &pkey);
    if (ok && str$compare_eql(&op, &k_outline) == 0) {
        ok = chg_word(&line, &pos, &word);
        fresh = ok && str$compare_eql(&word, &k_new) == 0;
        ok = ok && (fresh || chg_key(&word, &okey)) && chg_word(&line, &pos, &word) && chg_num(&word, &x) &&
             chg_word(&line, &pos, &word) && chg_num(&word, &y) && chg_word(&line, &pos, &word) &&
             chg_num(&word, &w) && pos >= line.dsc$w_length && chg_outline_spec(&params.d, &at, &text, &spec);
        /* a new picture among its paragraphs (its extension read): its
         * files beside the profile, as for "picture" */
        if (ok && spec.ext.dsc$w_length) {
            str$free1_dx(&path);
            ok = $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_pic, DSC_END)) && file_get64(&path, &pic);
            str$free1_dx(&path);
            ok = ok && $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_web, DSC_END)) && file_get64(&path, &web);
            if (ok) {
                dsc64_part(&spec.pic, &pic.d, 0, pic.d.dsc64$q_length);
                if (web.d.dsc64$q_length) dsc64_part(&spec.web, &web.d, 0, web.d.dsc64$q_length);
            } else {
                diag(&d_pic, NULL);
                rc = WX_ONE_READ;
            }
        }
    } else if (ok && str$compare_eql(&op, &k_picture) == 0) {
        /* the place, the sizes, the extension; the count of bytes is the
         * service's (it split the upload into the two files) */
        ok = chg_word(&line, &pos, &word) && chg_num(&word, &x) && chg_word(&line, &pos, &word) && chg_num(&word, &y) &&
             chg_word(&line, &pos, &word) && chg_num(&word, &w) && chg_word(&line, &pos, &word) && chg_num(&word, &h) &&
             chg_word(&line, &pos, &word) && chg_num(&word, &nw) && chg_word(&line, &pos, &word) &&
             chg_num(&word, &nh) && chg_word(&line, &pos, &ext) && at >= params.d.dsc64$q_length;
        if (ok) {
            str$free1_dx(&path);
            ok = $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_pic, DSC_END)) && file_get64(&path, &pic);
            str$free1_dx(&path);
            ok = ok && $VMS_STATUS_SUCCESS(str$concat(&path, prof, &k_web, DSC_END)) && file_get64(&path, &web);
            if (!ok) {
                diag(&d_pic, NULL);
                rc = WX_ONE_READ;
            }
        }
    } else if (ok && (str$compare_eql(&op, &k_remove) == 0 || str$compare_eql(&op, &k_repair) == 0 ||
                      str$compare_eql(&op, &k_unversion) == 0)) {
        /* "remove <page> <child>", "repair <page> <picture>", "unversion
         * <page> <context>": the context a version's page is in, as the
         * page list names the version (onehtml.c, data-c) */
        ok = chg_word(&line, &pos, &word) && chg_key(&word, &child) && pos >= line.dsc$w_length &&
             at >= params.d.dsc64$q_length;
    } else if (ok && str$compare_eql(&op, &k_unpage) == 0) {
        /* "unpage <page>": the page alone */
        ok = pos >= line.dsc$w_length && at >= params.d.dsc64$q_length;
    } else if (ok && str$compare_eql(&op, &k_level) == 0) {
        /* "level <page> <in|out>": the page and which way its level goes */
        ok = chg_word(&line, &pos, &word) && pos >= line.dsc$w_length && at >= params.d.dsc64$q_length;
        deeper = ok && str$compare_eql(&word, &k_in) == 0;
        ok = ok && (deeper || str$compare_eql(&word, &k_out) == 0);
    } else if (ok && str$compare_eql(&op, &k_move) == 0) {
        /* "move <page> <child> <x> <y>": the child and where it goes, in
         * half-inches from the page's corner (one_pkg_move bounds them) */
        ok = chg_word(&line, &pos, &word) && chg_key(&word, &child) && chg_word(&line, &pos, &word) &&
             chg_num(&word, &x) && chg_word(&line, &pos, &word) && chg_num(&word, &y) && pos >= line.dsc$w_length &&
             at >= params.d.dsc64$q_length;
    } else if (ok && str$compare_eql(&op, &k_ink) == 0) {
        /* "ink <page>", then its containers to take away, pens and strokes */
        ok = pos >= line.dsc$w_length && chg_ink_spec(&params.d, &at, &ink);
    } else if (ok && str$compare_eql(&op, &k_arrange) == 0) {
        /* "arrange <page> <way>", then what is to be moved */
        ok = chg_word(&line, &pos, &word) && chg_way(&word, &how) && pos >= line.dsc$w_length &&
             chg_kids(&params.d, &at, &kids);
    } else {
        ok = 0;
    }
    if (rc != WX_OK) {
        /* said above */
    } else if (!ok) {
        diag(&d_params, NULL);
        rc = WX_ONE_READ;
    } else if (!file_get64(in, &file)) {
        diag(&d_read, NULL);
        rc = WX_ONE_READ;
    } else if (cobalt_binary(&file.d, &image, &owned, &code, &why) != ONE_S_OK) {
        diag_host(&d_open, why, &code);
        rc = WX_ONE_READ;
    } else if ((doc = one_doc_open(0, &image, &why)) == (one_doc *) 0) {
        diag_begin(&d_open, why, &image);
        rc = WX_ONE_READ;
    } else {
        /* the page, by its identity, and for a rewrite the outline on it
         * and every content to be kept, which must be the outline's own */
        pg = chg_page(doc, &pkey, &space, &pnode);
        gone = !pg;
        if (!gone && str$compare_eql(&op, &k_outline) == 0 && !fresh) {
            ol = chg_find(pg, &okey, 0);
            gone = !ol || ol->kind != ONE_OUTLINE;
            for (i = 0; !gone && i < arr_count(&spec.paras); i++) {
                one_para p;
                one_node *e;
                arr_get(&p, sizeof p, &spec.paras, i);
                if (p.keep) {
                    one_node *c = chg_find(ol, &p.content, 0);
                    gone = !c || (c->kind != ONE_RICH_TEXT && c->kind != ONE_IMAGE && c->kind != ONE_TABLE);
                }
                /* the element that holds a kept or a changed paragraph's
                 * content now: who wrote the paragraph comes from it */
                e = !gone && !mem_eq(&p.content, &k_nobody, sizeof p.content) ? chg_element(ol, &p.content, 0)
                                                                                : (one_node *) 0;
                if (e) {
                    mem_move(p.element.guid, e->oid_guid, sizeof p.element.guid);
                    p.element.n = e->oid_n;
                    arr_put(&spec.paras, i, &p, sizeof p);
                }
            }
        }
        /* what is moved must be one of the page's own: an outline or a
         * picture among its children, where the section has it now - the
         * writer finds any node of the page's space (a paragraph's picture
         * too), the model says what hangs off the page itself (chg_child) */
        if (!gone && str$compare_eql(&op, &k_move) == 0) {
            const one_node *m = chg_child(pg, &child);
            gone = !m || (m->kind != ONE_OUTLINE && m->kind != ONE_IMAGE);
        }
        /* what is repaired must be a picture of the page, in an outline or
         * on the page itself */
        if (!gone && str$compare_eql(&op, &k_repair) == 0) {
            const one_node *m = chg_find(pg, &child, 0);
            gone = !m || m->kind != ONE_IMAGE;
        }
        /* what ink takes away must be ink containers among the page's
         * children - never an outline or a picture, which a removal of its
         * own takes away (and the writer takes away any child it names) */
        for (i = 0; !gone && str$compare_eql(&op, &k_ink) == 0 && i < arr_count(&ink.drop); i++) {
            const one_node *m;
            arr_get(&child, sizeof child, &ink.drop, i);
            m = chg_child(pg, &child);
            gone = !m || m->kind != ONE_INK;
        }
        /* what Arrange moves: what the editing page can choose - outlines,
         * pictures, ink containers among the page's children */
        for (i = 0; !gone && str$compare_eql(&op, &k_arrange) == 0 && i < arr_count(&kids); i++) {
            const one_node *m;
            arr_get(&child, sizeof child, &kids, i);
            m = chg_child(pg, &child);
            gone = !m || (m->kind != ONE_OUTLINE && m->kind != ONE_IMAGE && m->kind != ONE_INK);
        }
        if (!gone) {
            if (str$compare_eql(&op, &k_outline) == 0) {
                arr_head(&made, &g_chg_made, arr_count(&spec.paras));
                st = one_pkg_put_outline(0, &image, onesave_rnd, &space, &pnode, fresh ? (const one_xguid *) 0 : &okey,
                                         x, y, w, &spec, &author, created, &made, &req, &why);
            } else if (str$compare_eql(&op, &k_picture) == 0) {
                struct dsc64$descriptor p64, w64;
                dsc64_part(&p64, &pic.d, 0, pic.d.dsc64$q_length);
                dsc64_part(&w64, &web.d, 0, web.d.dsc64$q_length);
                st = one_pkg_new_picture(0, &image, onesave_rnd, &space, &pnode, x, y, w, h, nw, nh, &p64, &ext, &w64,
                                         &author, created, &req, &why);
            } else if (str$compare_eql(&op, &k_move) == 0) {
                st = one_pkg_move(0, &image, onesave_rnd, &space, &child, x, y, &req, &why);
            } else if (str$compare_eql(&op, &k_ink) == 0) {
                arr_head(&made, &g_chg_made, arr_count(&ink.strokes));
                st = one_pkg_ink(0, &image, onesave_rnd, &space, &pnode, &ink, created, &made, &req, &why);
            } else if (str$compare_eql(&op, &k_arrange) == 0) {
                st = one_pkg_arrange(0, &image, onesave_rnd, &space, &pnode, &kids, how, &req, &why);
            } else if (str$compare_eql(&op, &k_repair) == 0) {
                st = one_pkg_refile(0, &image, onesave_rnd, &space, &child, &req, &why);
            } else if (str$compare_eql(&op, &k_unpage) == 0) {
                /* the page out of the section. Where its series names it
                 * alone, the series goes off the section node, which is
                 * that node's child as an outline is a page's; where the
                 * series names others too - the page's subpages, or the
                 * page it is a subpage of -, the page goes out of the
                 * series, which is written anew (one_pkg_page_out reads
                 * where the page stands in the section as the host has it
                 * now). Never the last page: a section without one is read
                 * as a file that does not list its pages (onemodel.c,
                 * one_doc_open) */
                one_xguid sspace, section, series;
                uint32_t named = chg_series(doc, pg, &sspace, &section, &series);
                if (one_doc_page_count(doc) < 2u) {
                    st = ONE_E_UNSUPPORTED;
                    why = &y_only;
                } else if (named == 0u) {
                    st = ONE_E_UNSUPPORTED;
                    why = &y_unlisted;
                } else if (named == 1u) {
                    st = one_pkg_remove(0, &image, onesave_rnd, &sspace, &section, &series, &req, &why);
                } else {
                    st = one_pkg_page_out(0, &image, onesave_rnd, &space, created, &req, &why);
                }
            } else if (str$compare_eql(&op, &k_level) == 0) {
                /* the page a level deeper or less deep: the writer reads
                 * where the page stands in the section as the host has it
                 * now, and refuses a change that does not fit it */
                st = one_pkg_page_level(0, &image, onesave_rnd, &space, deeper, created, &req, &why);
            } else if (str$compare_eql(&op, &k_unversion) == 0) {
                /* the version off the page's history: its proxy off the
                 * history's root, in the history's own cell of the page's
                 * space - the page is not touched. A version the page does
                 * not list is gone: someone deleted it meanwhile */
                one_xguid vspace, hctx, root, proxy;
                st = chg_version(doc, pg, &child, &vspace, &hctx, &root, &proxy)
                         ? one_pkg_remove_version(0, &image, onesave_rnd, &vspace, &hctx, &root, &proxy, &req, &why)
                         : ONE_E_GONE;
            } else {
                st = one_pkg_remove(0, &image, onesave_rnd, &space, &pnode, &child, &req, &why);
            }
            gone = st == ONE_E_GONE;
        }
        if (gone) {
            if (!onesave_result(prof, &w_gone)) rc = WX_ONE_WRITE;
        } else if (st != ONE_S_OK) {
            if (why) dsc64_of(&detail, why);
            diag(&d_make, why ? &detail : NULL);
            rc = WX_ONE_WRITE;
        } else if (!file_put64(out, &req) ||
                   !chg_made(str$compare_eql(&op, &k_outline) == 0 ? arr_count(&spec.paras)
                             : str$compare_eql(&op, &k_ink) == 0 ? arr_count(&ink.strokes) : 0u, &result) ||
                   !onesave_result(prof, &result)) {
            diag(&d_write, NULL);
            rc = WX_ONE_WRITE;
        }
    }
    if (req.dsc64$pq_pointer) dsc64_free1(&req, 0);
    if (owned) dsc64_free1(&image, 0);
    mem_fill(g_rnd_bytes, 0, sizeof g_rnd_bytes);
    str$free1_dx(&path);
    str$free1_dx(&code);
    str$free1_dx(&who16);
    str$free1_dx(&result);
    buf_free(&web);
    buf_free(&pic);
    buf_free(&text);
    buf_free(&file);
    buf_free(&params);
    return rc;
}

/*
* Function: ends_in
*
* Description: 1 if the name s ends in suffix, its letters compared without
*              regard to case: what a file's name ends in says what the worker
*              is to do with it (main_utf8). suffix is an ASCII constant, and
*              what is compared with it is a piece of s of exactly its length -
*              the two conditions dsc.h sets for STR$CASE_BLIND_COMPARE, which
*              pads the shorter string with blanks. A name shorter than the
*              suffix does not end in it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*       suffix     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s or suffix
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: one test of a name's ending, where five functions had one each
*
* Copyright: (C) Bruli, 2026
*
*/
static int ends_in(const struct dsc$descriptor *s, const struct dsc$descriptor *suffix)
{
    DSC_IN(s);
    DSC_IN(suffix);
    struct dsc$descriptor tail;
    int ends = 0;
    if (s->dsc$w_length >= suffix->dsc$w_length) {
        dsc_part(&tail, s, (size_t) s->dsc$w_length - suffix->dsc$w_length, suffix->dsc$w_length);
        ends = str$case_blind_compare(&tail, suffix) == 0;
    }
    return ends;
}

/*
* Function: main_utf8
*
* Description: The worker's work, with its arguments as strings: argv[1] the
*              LibreOffice directory, argv[2] the profile (the diagnostics and
*              notes go beside it), argv[3] and argv[4] what to do. "edit" and
*              a document: an editing session (run_edit); "warm" and a
*              placeholder: the same, the document named later by the service.
*              A name ending in ".one" and another: the section saved with the
*              edits beside the profile (run_onesave); ".one" and ".onepage":
*              the request that adds a page to the section (run_onepage);
*              ".one" and ".onechange": the request that changes one of its
*              pages as described beside the profile (run_onechange); ".one"
*              and ".onever": a version of one of its pages (run_oneversion);
*              ".one" and ".onecopy": the request that adds a copy of a page to
*              it (run_onecopy); ".cobalt": the host's answer to a Put Changes
*              read (run_oneput); ".onenew": the request that makes a new
*              section (run_onenew); ".one" alone: the HTML of the section's
*              pages (run_onenote, without LibreOffice); ".onetoc2": a
*              notebook's table of contents (run_onetoc); anything else: the
*              document converted to argv[4], a PDF (run). Sets up the notes'
*              paths and the fault report's output, starts the watch thread on
*              Windows, and returns the exit code of the work (WX_ARGS for a
*              wrong number of arguments).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       argc       int                 -               IN
*       args       dsc$descriptor_a *  const           IN
*
* Side effects: Changes g_alias_path, g_before, g_diag, g_diag_path,
*               g_fonts_path, g_list_path, g_seen, g_t0 and g_want_path.
*               Through dsc_set_fatal_output, run, run_edit, run_onechange,
*               run_onecopy, run_onenew and 7 more: changes dsc_nul, g_all,
*               g_cb_mark, g_cb_marked, g_chg_fmts_, g_chg_paras_, g_chg_runs_,
*               g_chg_tagdefs_ and 52 more; writes files, pipes or devices;
*               opens or creates files; starts threads; loads libraries into
*               the process.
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
*   2026-12-13  Bruli       Claude       The work chosen in one chain to one return; name endings by ends_in
*   2026-12-18  Bruli       Claude       A section to a ".onechange": a change to a page (run_onechange)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-22  Bruli       Claude       A section to a ".onecopy": a page copied into it (run_onecopy)
*
* Copyright: (C) Bruli, 2026
*
*/
static int main_utf8(int argc, const struct dsc$descriptor_a *args)
{
    ARR_IN(args);
    static const $DESCRIPTOR(k_edit, "edit");
    static const $DESCRIPTOR(k_warm, "warm");
    static const $DESCRIPTOR(k_err, ".err");
    static const $DESCRIPTOR(k_fonts, ".fonts");
    static const $DESCRIPTOR(k_want, ".want");
    static const $DESCRIPTOR(k_list, ".fontlist");
    static const $DESCRIPTOR(k_alias, ".alias");
    static const $DESCRIPTOR(x_one, ".one");
    static const $DESCRIPTOR(x_toc, ".onetoc2");
    static const $DESCRIPTOR(x_page, ".onepage");
    static const $DESCRIPTOR(x_change, ".onechange");
    static const $DESCRIPTOR(x_version, ".onever");
    static const $DESCRIPTOR(x_copy, ".onecopy");
    static const $DESCRIPTOR(x_cobalt, ".cobalt");
    static const $DESCRIPTOR(x_new, ".onenew");
    struct dsc$descriptor a1, a2, a3, a4;
    int rc;
    if (argc != 5 || arr_count(args) != 5u) return WX_ARGS;
    /* the four arguments after the program's name, copied out of their
     * table (views of the strings the caller keeps) */
    arr_get(&a1, sizeof a1, args, 1);
    arr_get(&a2, sizeof a2, args, 2);
    arr_get(&a3, sizeof a3, args, 3);
    arr_get(&a4, sizeof a4, args, 4);
    /* diagnostics go beside the profile directory (a2), which is in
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
    str$concat(&g_diag_path, &a2, &k_err, DSC_END);
    str$concat(&g_fonts_path, &a2, &k_fonts, DSC_END);
    str$concat(&g_want_path, &a2, &k_want, DSC_END);
    str$concat(&g_list_path, &a2, &k_list, DSC_END);
    str$concat(&g_alias_path, &a2, &k_alias, DSC_END);
    /* a fault report goes to the note, where the service looks */
    dsc_set_fatal_output(fatal_to_note);
#ifdef _WIN32
    watch_start();
#endif
    /* What the work is, by the third argument or by what the names of the
     * input and the output end in (ends_in) - one of them, the first that
     * applies: */
    if (str$compare_eql(&a3, &k_edit) == 0) {
        rc = run_edit(&a1, &a2, &a4);
    } else if (str$compare_eql(&a3, &k_warm) == 0) {
        /* a warm worker: LibreOffice first, its document later (wframe.h,
         * WF_OPEN); the fifth argument is a placeholder */
        rc = run_edit(&a1, &a2, NULL);
    } else if (ends_in(&a3, &x_one) && ends_in(&a4, &x_one)) {
        /* a OneNote section is read by this program, not by LibreOffice,
         * which cannot read one; a section to a section is a save of the
         * edits beside the profile */
        rc = run_onesave(&a3, &a2, &a4);
    } else if (ends_in(&a3, &x_one) && ends_in(&a4, &x_page)) {
        /* a section to a new page's request: the page added to it, its
         * parameters beside the profile */
        rc = run_onepage(&a3, &a2, &a4);
    } else if (ends_in(&a3, &x_one) && ends_in(&a4, &x_change)) {
        /* a section to a change's request: an outline, a picture, a removal
         * on one of its pages, described beside the profile */
        rc = run_onechange(&a3, &a2, &a4);
    } else if (ends_in(&a3, &x_one) && ends_in(&a4, &x_version)) {
        /* a section to a version of one of its pages, named beside the
         * profile: the version's article */
        rc = run_oneversion(&a3, &a2, &a4);
    } else if (ends_in(&a3, &x_one) && ends_in(&a4, &x_copy)) {
        /* a section to the request that adds a copy of a page to it - a
         * page of its own or of the section beside the profile */
        rc = run_onecopy(&a3, &a2, &a4);
    } else if (ends_in(&a3, &x_cobalt)) {
        /* the host's answer to a cobalt Put Changes the service sent (it
         * names the file so): its outcome beside the profile; the output
         * name is unused */
        rc = run_oneput(&a3, &a2);
    } else if (ends_in(&a3, &x_new)) {
        /* the parameters of a new section: the request that makes it, to
         * the output */
        rc = run_onenew(&a3, &a4);
    } else if (ends_in(&a3, &x_one)) {
        /* a section: its pages as HTML */
        rc = run_onenote(&a3, &a4);
    } else if (ends_in(&a3, &x_toc)) {
        /* a notebook's table of contents: the order and colours of its
         * sections */
        rc = run_onetoc(&a3, &a4);
    } else {
        /* any other document: LibreOffice converts it */
        rc = run(&a1, &a2, &a3, &a4);
    }
    return rc;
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
*               g_before, g_cb_mark, g_cb_marked, g_chg_fmts_, g_chg_paras_ and
*               61 more; writes files, pipes or devices; opens or creates
*               files; starts, ends or controls processes and jobs; starts
*               threads; loads libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       Arguments by the program's own conversion (text.c); their length is bounded
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int wmain(int argc, wchar_t **argv)
{
    struct dsc$descriptor a_[5], arg;
    struct dsc$descriptor_a a, av;
    struct dsc64$descriptor probe, units;
    size_t n;
    int i;
    /* a segmentation fault is reported with its stack (in the note for the
     * service, once main_utf8 has set it), then ends the worker as ever */
    dsc_fault_init();
    if (argc != 5) quit(WX_ARGS);
    /* the arguments as Windows hands them (an array of five addresses),
     * and the strings made of them, each as an array descriptor */
    arr_view(&av, argv, sizeof(wchar_t *), 5);
    ARR_OF(a, a_);
    for (i = 0; i < 5; i++) {
        /* Arguments arrive as UTF-16; LibreOffice wants UTF-8 URLs. The
         * conversion is the program's own (text.c, "UTF-8 <-> UTF-16"),
         * strict: an argument that is empty, is not UTF-16 or does not fit
         * a string ends the worker.
         *
         * Where an argument ends is Windows' word - the 0 it put there. It
         * is looked for no further than a command line can be long (32767
         * characters, CreateProcess): the view probe is that bound, read a
         * code unit at a time up to the 0; an argument without an end by
         * then is none. */
        dsc64_view(&probe, arr_ptr(&av, (size_t) i), WX_ARG_MAX * sizeof(wchar_t));
        n = 0;
        while (n < WX_ARG_MAX && rd_le16(&probe, 2u * n) != 0) n++;
        dsc_init(&arg);
        if (n == 0 || n == WX_ARG_MAX) quit(WX_ARGS);
        dsc64_part(&units, &probe, 0, n * sizeof(wchar_t));
        if (!$VMS_STATUS_SUCCESS(utf16_to_utf8_dx(&arg, &units, 0))) quit(WX_ARGS);
        /* the string is the table's now (its descriptor, moved) */
        arr_put(&a, (size_t) i, &arg, sizeof arg);
    }
    quit(main_utf8(argc, &a));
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
*               g_before, g_cb_mark, g_cb_marked, g_chg_fmts_, g_chg_paras_ and
*               61 more; writes files, pipes or devices; opens or creates
*               files; starts, ends or controls processes and jobs; starts
*               threads; loads libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int main(int argc, char **argv)
{
    struct dsc$descriptor a_[5], arg, v;
    struct dsc$descriptor_a a, av;
    const char *z;
    int i;
    /* as on Windows (wmain): the system's five addresses, and the strings
     * made of them, each as an array descriptor */
    dsc_fault_init();
    if (argc != 5) quit(WX_ARGS);
    arr_view(&av, argv, sizeof(char *), 5);
    ARR_OF(a, a_);
    for (i = 0; i < 5; i++) {
        z = (const char *) arr_ptr(&av, (size_t) i);
        dsc_init(&arg);
        if (!$VMS_STATUS_SUCCESS(dsc_view(&v, z, z_len(z))) || !$VMS_STATUS_SUCCESS(str$copy_dx(&arg, &v)))
            quit(WX_ARGS);
        arr_put(&a, (size_t) i, &arg, sizeof arg);
    }
    quit(main_utf8(argc, &a));
    return 0;
}
#endif
