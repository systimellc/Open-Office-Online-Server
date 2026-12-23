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
 * winrnd.c - the entropy daemon as the server's source of random bytes: the
 * client of its pipe (plat.h: plat_entropyd_open, plat_entropyd,
 * plat_entropyd_close; rnd.c decides when it is asked)
 *
 * The daemon (base\entropyd: the service entropyd) answers one request a
 * connection on its pipe (base\entropyd\src\proto.h): four bytes there -
 * 'E', the protocol's version 1, the number of bytes wanted, big-endian,
 * 1 to 4096 - and back one status byte, 0 for "here they are", and behind a
 * 0 the bytes. That is all of the protocol, and it is written out here: the
 * server links nothing of the daemon.
 *
 * What stands between the server and a pipe of that name is checked here,
 * because the name is all a client has:
 *
 * - The name comes from the daemon's own setting (its service key, value
 *   Pipe; entropyd where there is none) and is taken only if it is a
 *   pipe's name (policy_entd_pipe): a setting with a backslash in it
 *   would be a path to somewhere else.
 * - The pipe is opened for anonymous use (SECURITY_SQOS_PRESENT,
 *   SECURITY_ANONYMOUS). The server of a pipe may act as its client -
 *   that is what a pipe's default allows -, and the client here is the
 *   service.
 * - The pipe's owner must be LocalService, SYSTEM or the administrators.
 *   While the daemon runs, nobody else can have a pipe of its name (it
 *   makes the first instance, and only one). While it does not, anybody
 *   can - and would be asked for the random numbers of the server's
 *   session ids and keys. An unprivileged program cannot make a pipe
 *   that belongs to one of those three: Windows lets a program give an
 *   object only an owner it is itself.
 * - Every read and write has two seconds. A daemon that hangs costs the
 *   request that asks it those seconds, once: rnd.c then leaves it alone
 *   for a minute.
 *
 * Whatever fails, the caller has the reason as a text for the log, and
 * takes its random bytes from Windows.
 */
#include "winutil.h"
#include "config.h"
#include "text.h"
#include "dscacc.h"
#include <aclapi.h>

/* how long a read or a write may take, and how long a pipe that is busy
 * with another client is waited for */
#define ENTD_WAIT_MS 2000u

/* the protocol (base\entropyd\src\proto.h; check_projects.py holds these to
 * that file) */
#define ENTD_REQLEN    4u
#define ENTD_VERSION   1u
#define ENTD_MAXREQ    4096u
#define ENTD_OK        0u
#define ENTD_UNHEALTHY 1u

/* \\.\pipe\ and the daemon's pipe name, UTF-16 with its NUL: made by
 * plat_entropyd_open, read by every request after it. Empty: the daemon's
 * setting names no pipe. */
static struct dsc$descriptor g_entd_pipe_w = { 0, DSC$K_DTYPE_T, DSC$K_CLASS_D, NULL };

/*
* Function: plat_entropyd_open
*
* Description: plat_entropyd_open() - plat.h: the daemon's pipe name from its
*              service key (value Pipe; entropyd if the key or the value is not
*              there), checked, and \\.\pipe\ before it. where is that name, or
*              - for a setting that is not a pipe's name - says so: the daemon
*              is then not asked. 1: Windows has a daemon to ask.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       where      dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if where is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_entropyd_open(struct dsc$descriptor *where)
{
    DSC_IN(where);
    static const DESCRIPTOR_W(w_key, L"SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters");
    static const DESCRIPTOR_W(w_pipe, L"Pipe");
    static const $DESCRIPTOR(k_default, "entropyd");
    static const $DESCRIPTOR(k_prefix, "\\\\.\\pipe\\");
    static const $DESCRIPTOR(m_bad, "no pipe: its setting Pipe (HKLM\\SYSTEM\\CurrentControlSet\\Services\\entropyd\\"
                                    "Parameters) is not a pipe's name");
    $DESCRIPTOR_D(name);
    HKEY k = NULL;
    str$free1_dx(&g_entd_pipe_w);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_key), 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
        reg_get_str(k, &w_pipe, &name);
        RegCloseKey(k);
    }
    if (!name.dsc$w_length) str$copy_dx(&name, &k_default);
    if (policy_entd_pipe(&name) && $VMS_STATUS_SUCCESS(str$concat(where, &k_prefix, &name, DSC_END))) {
        if (!$VMS_STATUS_SUCCESS(dsc_to_w(&g_entd_pipe_w, where))) str$free1_dx(&g_entd_pipe_w);
    } else {
        str$copy_dx(where, &m_bad);
    }
    str$free1_dx(&name);
    return 1;
}

/*
* Function: plat_entropyd_close
*
* Description: plat_entropyd_close() - plat.h: the pipe's name given back.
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
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_entropyd_close(void)
{
    str$free1_dx(&g_entd_pipe_w);
}

/*
* Function: entd_move
*
* Description: All of the block d written to the pipe h (write 1) or read from
*              it (write 0), each read or write within ENTD_WAIT_MS: 1. Or 0
*              with Windows' error in *err - WAIT_TIMEOUT where the two seconds
*              passed (the read or write is cancelled, and its end awaited:
*              Windows writes into the OVERLAPPED until then), and
*              ERROR_NO_DATA where one ended without an error and without a
*              byte. The handle is opened for overlapped use with no event:
*              Windows then signals the handle itself when its one read or
*              write is done, and there is never more than one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       h          HANDLE            -               IN
*       write      int               -               IN
*       d          dsc$descriptor *  const           IN
*       err        DWORD *           -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Writes files, pipes or devices (WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int entd_move(HANDLE h, int write, const struct dsc$descriptor *d, DWORD *err)
{
    DSC_IN(d);
    struct dsc$descriptor rest;
    OVERLAPPED ov;
    DWORD n = d->dsc$w_length, done = 0, got, waited;
    BOOL ok = TRUE;
    *err = ERROR_SUCCESS;
    while (ok && done < n) {
        dsc_part(&rest, d, done, n - done);
        mem_fill(&ov, 0, sizeof ov);
        got = 0;
        ok = write ? WriteFile(h, rest.dsc$a_pointer, rest.dsc$w_length, NULL, &ov)
                   : ReadFile(h, rest.dsc$a_pointer, rest.dsc$w_length, NULL, &ov);
        if (ok || GetLastError() == ERROR_IO_PENDING) {
            waited = ok ? WAIT_OBJECT_0 : WaitForSingleObject(h, ENTD_WAIT_MS);
            if (waited != WAIT_OBJECT_0) CancelIoEx(h, &ov);
            ok = GetOverlappedResult(h, &ov, &got, waited != WAIT_OBJECT_0);
            if (waited != WAIT_OBJECT_0) {
                *err = WAIT_TIMEOUT;
                ok = FALSE;
            } else if (!ok) {
                *err = GetLastError();
            } else if (got == 0) {
                *err = ERROR_NO_DATA;
                ok = FALSE;
            }
            done += got;
        } else {
            *err = GetLastError();
        }
    }
    return ok != FALSE;
}

/*
* Function: plat_entropyd
*
* Description: plat_entropyd() - plat.h: one request to the daemon (the
*              protocol and the checks: this file's head). The pipe opened - a
*              pipe that is busy with another client waited for once, two
*              seconds -, its owner checked, the request written, the status
*              byte read and, behind a 0, the bytes; the pipe closed. 1 with
*              out filled; 0 with why the step that failed, with Windows' error
*              where it is one. A length of out the protocol does not have is
*              the caller's error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       why        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or why
*               are not a valid descriptor.
*               Opens or creates files (CreateFileW).
*               Through entd_move: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the server takes its random bytes from the entropy daemon)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_entropyd(struct dsc$descriptor *out, struct dsc$descriptor *why)
{
    DSC_IN(out);
    DSC_IN(why);
    static const $DESCRIPTOR(m_name, "its setting Pipe is not a pipe's name");
    static const $DESCRIPTOR(m_absent, "its pipe is not there, the service entropyd does not run: CreateFile");
    static const $DESCRIPTOR(m_open, "its pipe cannot be opened: CreateFile");
    static const $DESCRIPTOR(m_security, "the owner of the pipe cannot be read: GetSecurityInfo");
    static const $DESCRIPTOR(m_owner, "the pipe of its name was not made by LocalService, SYSTEM or an administrator: "
                                      "whatever serves it is not the daemon, and is not asked");
    static const $DESCRIPTOR(m_write, "the request could not be written to its pipe: WriteFile");
    static const $DESCRIPTOR(m_read, "its answer could not be read: ReadFile");
    static const $DESCRIPTOR(m_slow, "it did not answer within two seconds");
    static const $DESCRIPTOR(m_unhealthy, "it serves nothing now: its noise source failed a health test (its events "
                                          "in the Application log, source entropyd, say more)");
    static const $DESCRIPTOR(m_refused, "it refused the request (an answer that is not of its protocol's version 1)");
    unsigned char io_[ENTD_REQLEN + 1];
    struct dsc$descriptor all, req, status;  /* the block; the request's four bytes; the answer's first, behind them */
    struct dsc64$descriptor io;              /* the block again, to write and read its bytes through */
    PSECURITY_DESCRIPTOR sd = NULL;
    PSID owner = NULL;
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD err = ERROR_SUCCESS, n = out->dsc$w_length;
    int ok = 0;
    PROGRAM_ERROR_IF(n < 1 || n > ENTD_MAXREQ, "a request to the entropy daemon for 0 or more than 4096 bytes");
    mem_fill(io_, 0, sizeof io_);
    dsc64_view(&io, io_, sizeof io_);
    dsc_view(&all, io_, sizeof io_);
    dsc_part(&req, &all, 0, ENTD_REQLEN);
    dsc_part(&status, &all, ENTD_REQLEN, 1);
    wr_u8(&io, 0, 'E');
    wr_u8(&io, 1, ENTD_VERSION);
    wr_u8(&io, 2, n >> 8);
    wr_u8(&io, 3, n & 0xFFu);
    /* the status byte's place: behind the request, set to "no answer" */
    wr_u8(&io, ENTD_REQLEN, 0xFFu);
    if (!g_entd_pipe_w.dsc$w_length) {
        str$copy_dx(why, &m_name);
    } else {
        h = CreateFileW(W(&g_entd_pipe_w), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY &&
            WaitNamedPipeW(W(&g_entd_pipe_w), ENTD_WAIT_MS)) {
            h = CreateFileW(W(&g_entd_pipe_w), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) {
            err = GetLastError();
            win_error(why, err == ERROR_FILE_NOT_FOUND ? &m_absent : &m_open, err);
        }
    }
    if (h != INVALID_HANDLE_VALUE) {
        err = GetSecurityInfo(h, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd);
        if (err != ERROR_SUCCESS || owner == NULL) {
            win_error(why, &m_security, err);
        } else if (!IsWellKnownSid(owner, WinLocalServiceSid) && !IsWellKnownSid(owner, WinLocalSystemSid) &&
                   !IsWellKnownSid(owner, WinBuiltinAdministratorsSid)) {
            str$copy_dx(why, &m_owner);
        } else if (!entd_move(h, 1, &req, &err)) {
            if (err == WAIT_TIMEOUT) str$copy_dx(why, &m_slow);
            else win_error(why, &m_write, err);
        } else if (!entd_move(h, 0, &status, &err)) {
            if (err == WAIT_TIMEOUT) str$copy_dx(why, &m_slow);
            else win_error(why, &m_read, err);
        } else if (rd_u8(&io, ENTD_REQLEN) != ENTD_OK) {
            str$copy_dx(why, rd_u8(&io, ENTD_REQLEN) == ENTD_UNHEALTHY ? &m_unhealthy : &m_refused);
        } else if (!entd_move(h, 0, out, &err)) {
            if (err == WAIT_TIMEOUT) str$copy_dx(why, &m_slow);
            else win_error(why, &m_read, err);
        } else {
            ok = 1;
        }
        if (sd) LocalFree(sd);
        CloseHandle(h);
    }
    mem_fill(io_, 0, sizeof io_);
    return ok;
}
