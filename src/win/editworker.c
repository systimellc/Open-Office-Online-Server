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
 * editworker.c - plat_edit_* : the long-lived LibreOfficeKit edit worker.
 *
 * Same sandbox as the one-shot converter (src/win/sandbox.c): it reuses
 * make_job() and sandbox_open() so the job object (one process, no
 * children, memory limit, kill-on-close) and the privilege-free, restricted
 * low-integrity token are made by the same code. What differs here, for an interactive
 * session rather than a one-shot conversion:
 *   - stdin and stdout are pipes to the service (the frames of wframe.h);
 *   - stderr goes to NUL, so LibreOffice diagnostics cannot corrupt the
 *     frame stream on stdout;
 *   - only the three std handles are inherited (PROC_THREAD_ATTRIBUTE_
 *     HANDLE_LIST), nothing else;
 *   - no limit on time, neither on the clock nor on the processor: the
 *     process is meant to live as long as the edit does, and its job is
 *     made without the converter's limit on processor time (make_job with
 *     for_edit). Each reply is awaited with a deadline (plat_edit_recv),
 *     and a worker that misses it is terminated with its job
 *     (plat_edit_stop); closing the job handle (the service exiting)
 *     kills it too. The job limits its memory to EditWorkerMemoryMB -
 *     a setting of its own, because what an edit worker holds grows for
 *     as long as its users type.
 *
 * The environment and the quoted command line mirror plat_run_worker()
 * (the security-critical token and job are shared, not copied); kept in
 * step with sandbox.c by hand.
 */
#include "winutil.h"

#ifndef PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY
#define PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY 0x0002000E
#endif
#ifndef PROCESS_CREATION_CHILD_PROCESS_RESTRICTED
#define PROCESS_CREATION_CHILD_PROCESS_RESTRICTED 0x01
#endif

struct edit_worker {
    HANDLE job;    /* closing it kills the worker (KILL_ON_JOB_CLOSE)      */
    HANDLE proc;
    HANDLE wr;     /* service -> worker stdin                             */
    HANDLE rd;     /* worker stdout -> service                            */
};

/*
* Function: add_arg
*
* Description: append "arg" quoted; our paths contain no quotes and do not end
*              in a backslash (config_finish, wincfg strip_slash, job paths) -
*              mirror of sandbox.c add_arg()
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       cmd        dsc$descriptor *  -               IN/OUT
*       a          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd or a are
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
static int add_arg(struct dsc$descriptor *cmd, const struct dsc$descriptor *a)
{
    DSC_IN(cmd);
    DSC_IN(a);
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_blank_quote, " \"");
    size_t n = a->dsc$w_length;
    if (str$find_first_in_set(a, &k_quote)) return 0;
    if (n && ch_at(a, n - 1) == '\\') return 0;
    return $VMS_STATUS_SUCCESS(
        str$concat(cmd, cmd, cmd->dsc$w_length ? &k_blank_quote : &k_quote, a, &k_quote, DSC_END));
}

/*
* Function: build_env
*
* Description: the minimal environment LibreOffice needs - mirror of
*              plat_run_worker()
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       lodir      dsc$descriptor *  const           IN
*       tmp        dsc$descriptor *  const           IN
*       env        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir, tmp
*               or env are not a valid descriptor.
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
static int build_env(const struct dsc$descriptor *lodir, const struct dsc$descriptor *tmp, struct dsc$descriptor *env)
{
    DSC_IN(lodir);
    DSC_IN(tmp);
    DSC_IN(env);
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_system32, "\\System32");
    static const $DESCRIPTOR(e_path, "PATH=");
    static const $DESCRIPTOR(e_drive, "SystemDrive=");
    static const $DESCRIPTOR(e_root, "SystemRoot=");
    static const $DESCRIPTOR(e_temp, "TEMP=");
    static const $DESCRIPTOR(e_tmp, "TMP=");
    $DESCRIPTOR_D(sysroot);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(sr);
    struct dsc$descriptor drive;
    UINT n = 0;
    int ok = 0;
    /* the Windows directory from the system, not from this process's own
     * environment: the worker's environment is built from nothing, so that
     * no variable of the service's - a PATH with other directories, a
     * proxy setting, a profile location - reaches LibreOffice. n is the
     * length without the NUL; n >= the buffer means it did not fit. */
    if ($VMS_STATUS_SUCCESS(dsc_get_w(&sr, MAX_PATH + 1))) n = GetSystemWindowsDirectoryW(WBUF(&sr), WCHARS(&sr));
    if (n == 0 || n >= WCHARS(&sr) || !$VMS_STATUS_SUCCESS(dsc_from_wd(&sysroot, &sr, (int) n))) goto out;
    /* PATH: LibreOffice's program directory and System32, nothing else */
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, lodir, &k_semi, &sysroot, &k_system32, DSC_END))) goto out;
    dsc_part(&drive, &sysroot, 0, 2);                 /* "C:" of "C:\Windows" */
    /* an environment block: NAME=value, each ended by a NUL, and one more
     * NUL after the last (CreateProcess). TEMP and TMP point into the
     * worker's job directory, which is where it may write (plat.h). */
    ok = $VMS_STATUS_SUCCESS(str$concat(env, &e_path, &path, &dsc_nul, &e_drive, &drive, &dsc_nul, &e_root, &sysroot,
                                        &dsc_nul, &e_temp, tmp, &dsc_nul, &e_tmp, tmp, &dsc_nul, &dsc_nul, DSC_END));
out:
    str$free1_dx(&sysroot);
    str$free1_dx(&path);
    str$free1_dx(&sr);
    return ok;
}

/*
* Function: plat_edit_start
*
* Description: start the worker in edit mode on the already-fetched document
*              in, with a prepared profile directory, with the LibreOffice in
*              lodir (its program directory: c->lo_program_dir, or for a
*              workbook c->lo_book_dir where that is set); NULL on failure (err
*              set). The caller holds the only pipe to it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       lodir      dsc$descriptor *  const           IN
*       profile    dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if lodir,
*               profile, in or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Ends the process.
*               Opens or creates files (CreateFileW).
*               Starts, ends or controls processes and jobs
*               (AssignProcessToJobObject, CreateProcessAsUserW, ResumeThread,
*               TerminateJobObject, TerminateProcess).
*               Through build_env, make_job, plat_mkdir, sandbox_open,
*               sandbox_started: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in
*               and 1 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; changes security settings of
*               objects; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       in NULL: a warm worker (mode warm), its document named later
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
edit_worker *plat_edit_start(const config *c, const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                             const struct dsc$descriptor *in, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(lodir);
    DSC_IN(profile);
    DSC_IN_OPT(in);
    DSC_IN(err);
    static const $DESCRIPTOR(k_edit, "edit");
    static const $DESCRIPTOR(k_warm, "warm");
    static const $DESCRIPTOR(k_none, "-");
    static const $DESCRIPTOR(k_tmp, "\\tmp");
    static const DESCRIPTOR_W(w_nul_dev, L"NUL");
    static const $DESCRIPTOR(m_pipe, "cannot create the worker pipes");
    static const $DESCRIPTOR(m_start, "cannot start the edit worker");
    static const $DESCRIPTOR(m_setup, "cannot set up the edit worker");
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(env);
    $DESCRIPTOR_D(jobdir);
    $DESCRIPTOR_D(tmp);
    $DESCRIPTOR_D(wcmd);
    $DESCRIPTOR_D(wexe);
    $DESCRIPTOR_D(wenv);
    $DESCRIPTOR_D(wdir);
    struct dsc$descriptor sub;
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    SIZE_T asz = 0;
    HANDLE in_rd = INVALID_HANDLE_VALUE, in_wr = INVALID_HANDLE_VALUE;
    HANDLE out_rd = INVALID_HANDLE_VALUE, out_wr = INVALID_HANDLE_VALUE;
    HANDLE nul = INVALID_HANDLE_VALUE, inherit_[3];
    struct dsc$descriptor_a inherit;   /* the handles the child gets, by place */
    HANDLE job = NULL;
    sandbox sb;
    DWORD64 mitigation;
    DWORD child = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    int nattr = c->sandbox_mitigations ? 3 : 1, cut;
    edit_worker *w = NULL;
    int ok = 0;

    mem_fill(&pi, 0, sizeof pi);
    mem_fill(&sb, 0, sizeof sb);
    /* job directory = parent of the profile directory; a <job>\tmp for the
     * worker's temp files (as plat_run_worker does) */
    cut = dsc_rposition(profile, '\\');
    if (cut <= 1) { str$copy_dx(err, &m_setup); goto done; }
    dsc_part(&sub, profile, 0, (size_t) (cut - 1));
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&jobdir, &sub)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&tmp, &jobdir, &k_tmp, DSC_END)) || !plat_mkdir(&tmp)) {
        str$copy_dx(err, &m_setup);
        goto done;
    }
    /* "worker" "lodir" "profile" edit "input" - or, for a warm worker,
     * warm and a placeholder: the input comes with the first frame */
    if (!add_arg(&cmd, &c->worker_path) || !add_arg(&cmd, lodir) || !add_arg(&cmd, profile) ||
        !add_arg(&cmd, in ? &k_edit : &k_warm) || !add_arg(&cmd, in ? in : &k_none) || !build_env(lodir, &tmp, &env)) {
        str$copy_dx(err, &m_setup);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wcmd, &cmd)) || !$VMS_STATUS_SUCCESS(dsc_to_w(&wexe, &c->worker_path)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wenv, &env)) || !$VMS_STATUS_SUCCESS(dsc_to_w(&wdir, &jobdir))) {
        str$copy_dx(err, &m_setup);
        goto done;
    }

    /* pipes: the child's ends inheritable, our ends not. stderr -> NUL so
     * the worker's frames on stdout stay clean */
    mem_fill(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0) || !CreatePipe(&out_rd, &out_wr, &sa, 0)) {
        str$copy_dx(err, &m_pipe);
        goto done;
    }
    nul = CreateFileW(W(&w_nul_dev), GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    if (nul == INVALID_HANDLE_VALUE ||
        !SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0)) {
        str$copy_dx(err, &m_pipe);
        goto done;
    }

    job = make_job(c, 1);
    if (!job) { str$copy_dx(err, &m_setup); goto done; }
    if (!sandbox_open(c, &wdir, &sb, err)) goto done;

    mem_fill(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput = in_rd;
    si.StartupInfo.hStdOutput = out_wr;
    si.StartupInfo.hStdError = nul;
    InitializeProcThreadAttributeList(NULL, (DWORD) nattr, 0, &asz);
    attrs = (LPPROC_THREAD_ATTRIBUTE_LIST) zalloc(0, asz);
    if (!attrs || !InitializeProcThreadAttributeList(attrs, (DWORD) nattr, 0, &asz)) { str$copy_dx(err, &m_setup); goto done; }
    si.lpAttributeList = attrs;
    ARR_OF(inherit, inherit_);
    arr_set_ptr(&inherit, 0, in_rd);
    arr_set_ptr(&inherit, 1, out_wr);
    arr_set_ptr(&inherit, 2, nul);
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit_, sizeof inherit_, NULL,
                                   NULL)) {
        str$copy_dx(err, &m_setup);
        goto done;
    }
    if (c->sandbox_mitigations) {
        mitigation = PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON;
        if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigation,
                                       sizeof mitigation, NULL, NULL) ||
            !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &child, sizeof child,
                                       NULL, NULL)) {
            str$copy_dx(err, &m_setup);
            goto done;
        }
    }

    /* DETACHED_PROCESS: no console, for the reasons given at the same
     * call in plat_run_worker (sandbox.c) - a console would be a child
     * process, conhost.exe, which the sandbox does not let live. The
     * pipes are not a console's: they arrive through STARTF_USESTDHANDLES
     * and the handle list either way. */
    if (!CreateProcessAsUserW(sb.tok, W(&wexe), WBUF(&wcmd), sandbox_attrs(&sb), sandbox_attrs(&sb), TRUE,
                              CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS |
                              EXTENDED_STARTUPINFO_PRESENT,
                              WBUF(&wenv), W(&wdir), &si.StartupInfo, &pi)) {
        win_error(err, &m_start, GetLastError());
        goto done;
    }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        str$copy_dx(err, &m_start);
        goto done;
    }
    sandbox_started(&sb, pi.hProcess);
    ResumeThread(pi.hThread);
    w = (edit_worker *) zalloc(0, sizeof *w);
    if (!w) { TerminateJobObject(job, 1); str$copy_dx(err, &m_setup); goto done; }
    w->job = job;
    w->proc = pi.hProcess;
    w->wr = in_wr;
    w->rd = out_rd;
    in_wr = out_rd = INVALID_HANDLE_VALUE;   /* owned by w now */
    job = NULL;
    ok = 1;
done:
    if (pi.hThread) CloseHandle(pi.hThread);
    if (!ok && pi.hProcess) CloseHandle(pi.hProcess);
    if (attrs) { DeleteProcThreadAttributeList(attrs); zfree(0, attrs); }
    /* the child's ends are not needed in the service once it has them */
    if (in_rd != INVALID_HANDLE_VALUE) CloseHandle(in_rd);
    if (out_wr != INVALID_HANDLE_VALUE) CloseHandle(out_wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok && in_wr != INVALID_HANDLE_VALUE) CloseHandle(in_wr);
    if (!ok && out_rd != INVALID_HANDLE_VALUE) CloseHandle(out_rd);
    if (job) CloseHandle(job);
    sandbox_close(&sb);
    str$free1_dx(&cmd); str$free1_dx(&env); str$free1_dx(&jobdir); str$free1_dx(&tmp);
    str$free1_dx(&wcmd); str$free1_dx(&wexe); str$free1_dx(&wenv); str$free1_dx(&wdir);
    return w;
}

/*
* Function: write_all
*
* Description: a pipe takes what fits: WriteFile may write less than asked, so
*              it is called until all is written; 0 bytes written is the worker
*              gone. The block is passed as its descriptor: the address and the
*              count WriteFile is given are the two halves of it, and the
*              loop's offset is tested against its length. (At most 1 GiB a
*              call: the count is a DWORD.)
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       h          HANDLE              -               IN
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
static int write_all(HANDLE h, const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    uint64_t n = data->dsc64$pq_pointer ? data->dsc64$q_length : 0, put = 0;
    struct dsc64$descriptor rest;      /* what is still to be written */
    while (put < n) {
        DWORD k = 0;
        DWORD ask = n - put > 0x40000000u ? 0x40000000u : (DWORD) (n - put);
        dsc64_part(&rest, data, put, ask);
        if (!WriteFile(h, rest.dsc64$pq_pointer, ask, &k, NULL) || k == 0) return 0;
        put += k;
    }
    return 1;
}

/* (older SDK headers do not have the flag; Windows 10 1803 / Server 2019
 * and later know it) */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/*
* Function: wait_readable
*
* Description: wait until the pipe holds data, the worker is gone, or the
*              deadline (on the plat_mono_ms clock) passes: 1 data, 0 closed or
*              failed, -1 too late. An anonymous pipe cannot be waited on with
*              a timeout (no overlapped I/O), so this polls PeekNamedPipe,
*              which also fails with ERROR_BROKEN_PIPE as soon as the worker
*              has exited (the service holds no copy of the worker's end - see
*              plat_edit_start). A service that is stopping does not wait for
*              replies any more (plat_stopping): to the caller the worker has
*              failed, and its request thread returns.
*
*              How it waits between two looks decides what every call to the
*              worker costs on top of the worker's own time - two calls for a
*              key, one for every tile of a repaint:
*
*                first        for about a millisecond it only yields the processor.
*                             The acknowledgement of a key is there within that.
*                then         naps that grow from 1 to 10 ms, on a high-resolution
*                             timer. Sleep(1) lasts until the next tick of the system
*                             clock, and by default that comes every 15.6 ms: with it,
*                             every call cost up to a tick - some 0.4 s for the tiles
*                             of one repaint (review E11; reasoned, not measured). The
*                             timer does not depend on the tick. Where Windows has
*                             none (before 1803) the nap is the Sleep it used to be.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          HANDLE    -               IN
*       deadline   uint64_t  -               IN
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
static int wait_readable(HANDLE h, uint64_t deadline)
{
    LARGE_INTEGER freq, t0, t;
    HANDLE timer = NULL;
    DWORD nap = 1;
    int spin = QueryPerformanceFrequency(&freq) && QueryPerformanceCounter(&t0), ret;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) { ret = 0; break; }
        if (avail) { ret = 1; break; }
        if (plat_stopping()) { ret = 0; break; }
        if (plat_mono_ms() >= deadline) { ret = -1; break; }
        if (spin) {
            if (QueryPerformanceCounter(&t) && (t.QuadPart - t0.QuadPart) * 1000 < freq.QuadPart) {
                SwitchToThread();
                continue;
            }
            spin = 0;                            /* a millisecond has passed */
            timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        }
        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG) nap * 10000;      /* relative, in 100 ns */
            /* (the wait has an end of its own, should the timer never fire) */
            if (!SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE) ||
                WaitForSingleObject(timer, nap + 100) == WAIT_FAILED)
                Sleep(nap);
        } else {
            Sleep(nap);
        }
        if (nap < 10) nap++;
    }
    if (timer) CloseHandle(timer);
    return ret;
}

/*
* Function: read_all_dl
*
* Description: Fill the block that into describes - all of it - before the
*              deadline: 1 done, 0 closed/failed, -1 too late. ReadFile on a
*              pipe returns once some data is there, and wait_readable has seen
*              data, so the ReadFile below does not block. As in write_all, the
*              address and the count are the descriptor's own.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       h          HANDLE              -               IN
*       into       dsc64$descriptor *  -               IN/OUT
*       deadline   uint64_t            -               IN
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
static int read_all_dl(HANDLE h, struct dsc64$descriptor *into, uint64_t deadline)
{
    DSC64_IN(into);
    uint64_t n = into->dsc64$pq_pointer ? into->dsc64$q_length : 0, got = 0;
    struct dsc64$descriptor rest;      /* what is still to be filled */
    while (got < n) {
        DWORD k = 0;
        DWORD ask = n - got > 0x40000000u ? 0x40000000u : (DWORD) (n - got);
        int rdy = wait_readable(h, deadline);
        if (rdy <= 0) return rdy;
        dsc64_part(&rest, into, got, ask);
        if (!ReadFile(h, rest.dsc64$pq_pointer, ask, &k, NULL) || k == 0) return 0;
        got += k;
    }
    return 1;
}

/*
* Function: plat_edit_send
*
* Description: One frame to the worker: length (of type and payload), type,
*              payload - the length big-endian and byte by byte, as wframe.h
*              has it. Two writes, not one buffer: a payload can be large and
*              is not copied only to put five bytes in front of it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          edit_worker *       -               IN/OUT
*       type       unsigned char       -               IN
*       payload    dsc64$descriptor *  const           IN
*       err        dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if payload or
*               err are not a valid descriptor.
*               Through write_all: writes files, pipes or devices.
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
int plat_edit_send(edit_worker *w, unsigned char type, const struct dsc64$descriptor *payload,
                   struct dsc$descriptor *err)
{
    DSC64_IN(payload);
    DSC_IN(err);
    static const $DESCRIPTOR(m_write, "edit worker write failed");
    static const $DESCRIPTOR(m_big, "edit worker frame too large");
    unsigned char head[5];
    struct dsc64$descriptor head_d;    /* the five bytes, written through it */
    uint64_t n = payload->dsc64$pq_pointer ? payload->dsc64$q_length : 0;
    uint32_t len;
    /* the frame's length is 32 bits and counts the type byte: a payload
     * that does not fit is refused, not sent with a length that wrapped */
    if (n > 0xFFFFFFFEu) { str$copy_dx(err, &m_big); return 0; }
    len = (uint32_t) (n + 1);
    dsc64_view(&head_d, head, sizeof head);
    wr_be32(&head_d, 0, len);
    wr_u8(&head_d, 4, type);
    /* two writes: the five bytes in front, then the payload as it is */
    if (!write_all(w->wr, &head_d) || !write_all(w->wr, payload)) {
        str$copy_dx(err, &m_write);
        return 0;
    }
    return 1;
}

/*
* Function: plat_edit_recv
*
* Description: receive one frame: the type byte into *type, the payload
*              appended to body (emptied first). 1 on success, 0 on worker
*              exit, error, or when the whole frame has not arrived within
*              timeout_ms (err says which). max caps the payload so a runaway
*              worker cannot exhaust memory.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       w           edit_worker *     -               IN/OUT
*       type        unsigned char *   -               IN/OUT
*       body        buf *             -               IN/OUT
*       max         size_t            -               IN
*       timeout_ms  unsigned          -               IN
*       err         dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if body is not
*               a valid buf.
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
int plat_edit_recv(edit_worker *w, unsigned char *type, buf *body, size_t max, unsigned timeout_ms,
                   struct dsc$descriptor *err)
{
    BLK_IN(body, buf);
    DSC_IN(err);
    static const $DESCRIPTOR(m_read, "edit worker closed or failed");
    static const $DESCRIPTOR(m_late, "edit worker did not answer in time");
    static const $DESCRIPTOR(m_big, "edit worker frame too large");
    static const $DESCRIPTOR(m_mem, "out of memory");
    unsigned char len4[4];
    struct dsc64$descriptor part;   /* the block a read fills, as its descriptor */
    struct dsc64$descriptor mem;    /* the payload: a 64-bit string of its size */
    uint32_t len;
    size_t paylen;
    uint64_t deadline = plat_mono_ms() + timeout_ms;   /* one deadline for the whole frame */
    int k;
    dsc64_view(&part, len4, sizeof len4);
    if ((k = read_all_dl(w->rd, &part, deadline)) <= 0) goto fail;
    len = rd_be32(&part, 0);
    if (len < 1 || len - 1 > max) { str$copy_dx(err, &m_big); return 0; }
    dsc64_view(&part, type, 1);
    if ((k = read_all_dl(w->rd, &part, deadline)) <= 0) goto fail;
    paylen = len - 1;
    if (paylen) {
        /* read into a string of exactly the payload's length from
         * LIB$GET_VM_64 in the body's zone (dsc64_get1: vmsrt's guards stand
         * around what the worker sends), then appended to the body and
         * given back */
        int took;
        dsc64_init(&mem);
        if (!$VMS_STATUS_SUCCESS(dsc64_get1(&mem, paylen, body->zone))) { str$copy_dx(err, &m_mem); return 0; }
        if ((k = read_all_dl(w->rd, &mem, deadline)) <= 0) { dsc64_free1(&mem, body->zone); goto fail; }
        took = buf_append64(body, &mem);
        dsc64_free1(&mem, body->zone);
        if (!took) { str$copy_dx(err, &m_mem); return 0; }
    }
    return 1;
fail:
    str$copy_dx(err, k < 0 ? &m_late : &m_read);
    return 0;
}

/*
* Function: plat_edit_alive
*
* Description: 0 once the worker process has exited (it crashed or was killed),
*              else 1; never blocks. The handle stays valid - plat_edit_stop
*              still frees it.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       w          edit_worker *  -               IN/OUT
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
int plat_edit_alive(edit_worker *w)
{
    /* the process handle is signalled once the process has exited */
    return !w->proc || WaitForSingleObject(w->proc, 0) == WAIT_TIMEOUT;
}

/*
* Function: plat_edit_stop
*
* Description: kill the worker, wait (bounded) until it has exited, and free
*              the handle. No polite WF_QUIT first: the worker holds nothing
*              that needs an orderly LibreOffice shutdown (the caller removes
*              its job directory), and writing to the pipe of a hung worker
*              could block. Waiting for the exit matters on Windows, where a
*              dying process may still hold files in the job directory.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       w          edit_worker *  -               IN/OUT
*
* Side effects: Can give the memory of w back (it is empty then).
*               Starts, ends or controls processes and jobs
*               (TerminateJobObject).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_edit_stop(edit_worker *w)
{
    if (!w) return;
    /* terminate every process of the job, then wait (bounded) until the
     * worker has really exited, so the caller can remove its job directory;
     * closing the job handle afterwards would kill it anyway
     * (KILL_ON_JOB_CLOSE) */
    if (w->job) TerminateJobObject(w->job, 1);
    if (w->proc) WaitForSingleObject(w->proc, 10000);
    if (w->wr != INVALID_HANDLE_VALUE) CloseHandle(w->wr);
    if (w->rd != INVALID_HANDLE_VALUE) CloseHandle(w->rd);
    if (w->job) CloseHandle(w->job);
    if (w->proc) CloseHandle(w->proc);
    zfree(0, w);
}
