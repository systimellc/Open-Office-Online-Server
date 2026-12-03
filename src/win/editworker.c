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

/* append "arg" quoted; our paths contain no quotes and do not end in a
 * backslash (config_finish, wincfg strip_slash, job paths) - mirror of
 * sandbox.c add_arg() */
static int add_arg(struct dsc$descriptor *cmd, const struct dsc$descriptor *a)
{
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_blank_quote, " \"");
    size_t n = a->dsc$w_length;
    if (str$find_first_in_set(a, &k_quote)) return 0;
    if (n && a->dsc$a_pointer[n - 1] == '\\') return 0;
    return $VMS_STATUS_SUCCESS(
        str$concat(cmd, cmd, cmd->dsc$w_length ? &k_blank_quote : &k_quote, a, &k_quote, DSC_END));
}

/* the minimal environment LibreOffice needs - mirror of plat_run_worker()*/
static int build_env(const struct dsc$descriptor *lodir, const struct dsc$descriptor *tmp, struct dsc$descriptor *env)
{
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
    if ($VMS_STATUS_SUCCESS(dsc_get_w(&sr, MAX_PATH + 1))) n = GetSystemWindowsDirectoryW(WBUF(&sr), WCHARS(&sr));
    if (n == 0 || n >= WCHARS(&sr) || !$VMS_STATUS_SUCCESS(dsc_from_w(&sysroot, W(&sr), (int) n))) goto out;
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, lodir, &k_semi, &sysroot, &k_system32, DSC_END))) goto out;
    dsc_part(&drive, &sysroot, 0, 2);
    ok = $VMS_STATUS_SUCCESS(str$concat(env, &e_path, &path, &dsc_nul, &e_drive, &drive, &dsc_nul, &e_root, &sysroot,
                                        &dsc_nul, &e_temp, tmp, &dsc_nul, &e_tmp, tmp, &dsc_nul, &dsc_nul, DSC_END));
out:
    str$free1_dx(&sysroot);
    str$free1_dx(&path);
    str$free1_dx(&sr);
    return ok;
}

edit_worker *plat_edit_start(const config *c, const struct dsc$descriptor *lodir, const struct dsc$descriptor *profile,
                             const struct dsc$descriptor *in, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(k_edit, "edit");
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
    HANDLE nul = INVALID_HANDLE_VALUE, inherit[3];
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
    /* "worker" "lodir" "profile" edit "input" */
    if (!add_arg(&cmd, &c->worker_path) || !add_arg(&cmd, lodir) || !add_arg(&cmd, profile) ||
        !add_arg(&cmd, &k_edit) || !add_arg(&cmd, in) || !build_env(lodir, &tmp, &env)) {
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
    inherit[0] = in_rd; inherit[1] = out_wr; inherit[2] = nul;
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL, NULL)) {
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

static int write_all(HANDLE h, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        DWORD k = 0;
        if (!WriteFile(h, c, (DWORD) n, &k, NULL) || k == 0) return 0;
        c += k;
        n -= k;
    }
    return 1;
}

/* (older SDK headers do not have the flag; Windows 10 1803 / Server 2019
 * and later know it) */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/* wait until the pipe holds data, the worker is gone, or the deadline (on
 * the plat_mono_ms clock) passes: 1 data, 0 closed or failed, -1 too late.
 * An anonymous pipe cannot be waited on with a timeout (no overlapped I/O),
 * so this polls PeekNamedPipe, which also fails with ERROR_BROKEN_PIPE as
 * soon as the worker has exited (the service holds no copy of the worker's
 * end - see plat_edit_start). A service that is stopping does not wait for
 * replies any more (plat_stopping): to the caller the worker has failed,
 * and its request thread returns.
 *
 * How it waits between two looks decides what every call to the worker
 * costs on top of the worker's own time - two calls for a key, one for
 * every tile of a repaint:
 *
 *   first        for about a millisecond it only yields the processor.
 *                The acknowledgement of a key is there within that.
 *   then         naps that grow from 1 to 10 ms, on a high-resolution
 *                timer. Sleep(1) lasts until the next tick of the system
 *                clock, and by default that comes every 15.6 ms: with it,
 *                every call cost up to a tick - some 0.4 s for the tiles
 *                of one repaint (review E11; reasoned, not measured). The
 *                timer does not depend on the tick. Where Windows has
 *                none (before 1803) the nap is the Sleep it used to be.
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

/* read exactly n bytes before the deadline: 1 done, 0 closed/failed, -1
 * too late. ReadFile on a pipe returns once some data is there, and
 * wait_readable has seen data, so the ReadFile below does not block. */
static int read_all_dl(HANDLE h, void *p, size_t n, uint64_t deadline)
{
    char *c = p;
    while (n) {
        DWORD k = 0;
        int rdy = wait_readable(h, deadline);
        if (rdy <= 0) return rdy;
        if (!ReadFile(h, c, n > 0x40000000u ? 0x40000000u : (DWORD) n, &k, NULL) || k == 0) return 0;
        c += k;
        n -= k;
    }
    return 1;
}

int plat_edit_send(edit_worker *w, unsigned char type, const void *payload, size_t n, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_write, "edit worker write failed");
    unsigned char len4[4];
    uint32_t len = (uint32_t) (n + 1);
    len4[0] = (unsigned char) (len >> 24); len4[1] = (unsigned char) (len >> 16);
    len4[2] = (unsigned char) (len >> 8);  len4[3] = (unsigned char) len;
    if (!write_all(w->wr, len4, 4) || !write_all(w->wr, &type, 1) || (n && !write_all(w->wr, payload, n))) {
        str$copy_dx(err, &m_write);
        return 0;
    }
    return 1;
}

int plat_edit_recv(edit_worker *w, unsigned char *type, buf *body, size_t max, unsigned timeout_ms,
                   struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_read, "edit worker closed or failed");
    static const $DESCRIPTOR(m_late, "edit worker did not answer in time");
    static const $DESCRIPTOR(m_big, "edit worker frame too large");
    static const $DESCRIPTOR(m_mem, "out of memory");
    unsigned char len4[4], *mem = NULL;
    uint32_t len;
    size_t paylen;
    uint64_t deadline = plat_mono_ms() + timeout_ms;   /* one deadline for the whole frame */
    int k;
    if ((k = read_all_dl(w->rd, len4, 4, deadline)) <= 0) goto fail;
    len = ((uint32_t) len4[0] << 24) | ((uint32_t) len4[1] << 16) | ((uint32_t) len4[2] << 8) | len4[3];
    if (len < 1 || len - 1 > max) { str$copy_dx(err, &m_big); return 0; }
    if ((k = read_all_dl(w->rd, type, 1, deadline)) <= 0) goto fail;
    paylen = len - 1;
    if (paylen) {
        mem = (unsigned char *) zalloc(0, paylen);
        if (!mem) { str$copy_dx(err, &m_mem); return 0; }
        if ((k = read_all_dl(w->rd, mem, paylen, deadline)) <= 0) { zfree(0, mem); goto fail; }
        if (!buf_add(body, mem, paylen)) { zfree(0, mem); str$copy_dx(err, &m_mem); return 0; }
        zfree(0, mem);
    }
    return 1;
fail:
    str$copy_dx(err, k < 0 ? &m_late : &m_read);
    return 0;
}

int plat_edit_alive(edit_worker *w)
{
    /* the process handle is signalled once the process has exited */
    return !w->proc || WaitForSingleObject(w->proc, 0) == WAIT_TIMEOUT;
}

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
