/*
 * Copyright (C) Bruli, 2026
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/*
 * plat_win.c - the platform layer on Windows (plat.h). Windows 10 and
 * Windows Server 2016 or later; Winsock 2, CNG, the named pipes, the
 * service control manager, the event log, the registry (the daemon's
 * settings), the IP helper and the disk's performance counters.
 *
 * As in plat_posix.c: the system's interfaces are called here and nowhere
 * else, with their structures on the stack of the calling function, never
 * handed on; strings for the system are copied into the platform's context
 * first - the wide ones as UTF-16, from the ASCII the daemon's
 * configuration is written in (a byte above 127 is a program error).
 *
 * TESTED ON WINDOWS BY ITS USE: this file compiles and links in Visual
 * Studio 2022 (Base.sln, Release x64) and runs on Windows Server 2025 as
 * the service the Open Office Online Server's package installs, where the
 * project's owner tests it with every sprint. On 2026-12-23, at a
 * console, the daemon started and served; a request got no bytes, and the
 * service ended at its start. What was changed on that day - the wait
 * before the pipe is disconnected, the pipe reset after a client that
 * came and went, the settings from the registry, the service's states and
 * its error number, the events - went through a compiler's type check for
 * Windows, and on 2026-12-24 the project's owner saw the result there:
 * the service starts and serves, a request gets its bytes, and the server
 * is served (the daemon's README, Status, has the list). The daemon's own
 * test program (entd_test) is a POSIX program: it tests on Linux what the
 * two platforms share above this file - the protocol, the requests, the
 * settings.
 *
 * The context (entd.h): PL_A an ASCII string with its NUL (a host name),
 * PL_W a wide one (a pipe name, a path, a setting's name), PL_LINE a log
 * line (wide) - the wide ones as byte arrays of UTF-16 little-endian code
 * units (wput) -, PL_REG a value of the registry as Windows hands it
 * out, PL_END the byte a client may send behind its request.
 */
/* The Visual Studio projects define it on the command line
 * (projects/common.props), and clang warned of the second definition
 * here. Defined only where nobody did, as vrt_plat.h does: the file
 * compiles the same with the projects' settings and without them. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <sddl.h>
#include <winioctl.h>

#include "plat.h"
#include "cr_int.h"

#define PL_A    1
#define PL_W    2
#define PL_LINE 3
#define PL_REG  4             /* a value of the registry as Windows hands it out (plat_setting) */
#define PL_END  5             /* what a client sends behind its request: read only to see it go */

#define AMAX    255u
#define WMAX    300u
#define LINEMAX 512u
#define REGMAX  (2u * (AMAX + 1u))   /* a string of 255 characters and its NUL, as UTF-16 */

static const unsigned int k_layout[] = {
    DSC$K_DTYPE_BU, AMAX + 1, 0,             /* PL_A    */
    DSC$K_DTYPE_BU, 2 * (WMAX + 1), 0,       /* PL_W    */
    DSC$K_DTYPE_BU, 2 * (LINEMAX + 1), 0,    /* PL_LINE */
    DSC$K_DTYPE_BU, REGMAX, 0,               /* PL_REG  */
    DSC$K_DTYPE_BU, 8, 0                     /* PL_END  */
};
CR$TABLE(k_layout_d, DSC$K_DTYPE_LU, 4, k_layout);

/* the prefixes w_copy puts before a name: none (a file), a pipe's */
static const $DESCRIPTOR(k_noprefix, "");
static const $DESCRIPTOR(k_pipe, "\\\\.\\pipe\\");

static struct dsc$descriptor_a g_ctx;          /* the platform's context */
static volatile LONG g_stop;                   /* a stop was asked for */
static HANDLE g_pipe = INVALID_HANDLE_VALUE;   /* the daemon's pipe */
static HANDLE g_event;                         /* the event of its overlapped calls */
static HANDLE g_client = INVALID_HANDLE_VALUE; /* the client's connection */
static int g_server;                           /* 1: the open connection is the pipe's client */
static int g_answered;                         /* 1: the daemon has written to the open connection */
static int g_is_service;                       /* 1: running under the service control manager */
static SERVICE_STATUS_HANDLE g_svc;
static HANDLE g_log;                           /* the event log's source, opened at the first event */
/* the last call Windows refused, for plat_error: its name (a constant of
 * this file) and Windows' error number */
static const struct dsc$descriptor *g_err_call;
static DWORD g_err_no;

/*
* Function: fld
*
* Description: The array f of the platform's context.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor_a *fld(unsigned int f)
{
    return cr_fld(&g_ctx, BLK$K_ENT_PLAT, f);
}

/*
* Function: refused
*
* Description: Notes the call Windows has just refused - call, a constant of
*              this file - and Windows' error number no for plat_error; 0
*              stands for a read or a write that ended without an error and
*              moved nothing.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       call       dsc$descriptor *  const           IN
*       no         DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if call is not
*               a valid descriptor.
*               Changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
static void refused(const struct dsc$descriptor *call, DWORD no)
{
    DSC_IN(call);
    g_err_no = no;
    g_err_call = call;
}

/*
* Function: wput
*
* Description: The UTF-16 code unit c (little-endian, as Windows keeps them) at
*              position i of the wide array a.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       a          dsc$descriptor_a *  const           IN
*       i          unsigned int        -               IN
*       c          unsigned int        -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void wput(const struct dsc$descriptor_a *a, unsigned int i, unsigned int c)
{
    cr_bs(a, 2u * i, c & 0xFFu);
    cr_bs(a, 2u * i + 1u, (c >> 8) & 0xFFu);
}

/*
* Function: a_copy
*
* Description: The ASCII copy of s with its NUL in PL_A: its address, for the
*              system. A string longer than 255 bytes or holding a NUL is a
*              program error.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const char *a_copy(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    const struct dsc$descriptor_a *a = fld(PL_A);
    struct dsc64$descriptor v;
    unsigned int i;
    PROGRAM_ERROR_IF(s->dsc$w_length > AMAX, "string longer than the system's buffer for it");
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length; i++) {
        PROGRAM_ERROR_IF(cr_db(&v, i) == 0, "string with a NUL for the system");
        cr_bs(a, i, cr_db(&v, i));
    }
    cr_bs(a, s->dsc$w_length, 0);
    return (const char *) cr_addr(a, 0, s->dsc$w_length + 1u);
}

/*
* Function: w_put_ascii
*
* Description: The ASCII string s as UTF-16 into w from character at; a byte
*              above 127 or a NUL is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       w          dsc$descriptor_a *  const           IN
*       at         unsigned int        -               IN
*       s          dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static void w_put_ascii(const struct dsc$descriptor_a *w, unsigned int at, const struct dsc$descriptor *s)
{
    DSC_IN(s);
    struct dsc64$descriptor v;
    unsigned int i;
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length; i++) {
        PROGRAM_ERROR_IF(cr_db(&v, i) == 0 || cr_db(&v, i) > 127, "string for the system not of ASCII");
        wput(w, at + i, cr_db(&v, i));
    }
}

/*
* Function: w_copy
*
* Description: The UTF-16 copy of the ASCII prefix (a constant of this file)
*              and s, with its NUL, in PL_W: its address, for the system. A
*              byte above 127 or a NUL in either, and a result longer than 300
*              characters, are program errors (the command line lets only
*              printable ASCII through, entropyd.c).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       prefix     dsc$descriptor *  const           IN
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prefix or s
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static const wchar_t *w_copy(const struct dsc$descriptor *prefix, const struct dsc$descriptor *s)
{
    DSC_IN(prefix);
    DSC_IN(s);
    const struct dsc$descriptor_a *w = fld(PL_W);
    unsigned int plen = prefix->dsc$w_length;
    PROGRAM_ERROR_IF(plen + s->dsc$w_length > WMAX, "string longer than the system's buffer for it");
    w_put_ascii(w, 0, prefix);
    w_put_ascii(w, plen, s);
    wput(w, plen + s->dsc$w_length, 0);
    return (const wchar_t *) cr_addr(w, 0, 2u * (plen + s->dsc$w_length + 1u));
}

/*
* Function: on_console
*
* Description: The console's Ctrl+C, Ctrl+Break and close: a stop.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       DWORD     -               IN
*
* Side effects: Changes g_stop.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static BOOL WINAPI on_console(DWORD type)
{
    (void) type;
    InterlockedExchange(&g_stop, 1);
    return TRUE;
}

/*
* Function: plat_init
*
* Description: The platform prepared: its context, Winsock 2.2, the console's
*              stop events. SS$_NORMAL, the zone's failure, or ENT$_SYSERR.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ctx.
*               Changes the console, the desktop or windows
*               (SetConsoleCtrlHandler).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_init(void)
{
    WSADATA wsa;
    unsigned int st = cr_ctx_new(&g_ctx, BLK$K_ENT_PLAT, &k_layout_d);
    if (st == SS$_NORMAL && WSAStartup(MAKEWORD(2, 2), &wsa) != 0) st = ENT$_SYSERR;
    if (st == SS$_NORMAL) (void) SetConsoleCtrlHandler(on_console, TRUE);
    return st;
}

/*
* Function: svc_report
*
* Description: The service's state to the service control manager: state; for a
*              service that has stopped, code and - with
*              ERROR_SERVICE_SPECIFIC_ERROR - specific, the reason of its own
*              (PLAT_EXIT_..., plat.h). A service that is starting or stopping
*              says how long that may take: 30 seconds for the start, in which
*              the pool measures the machine; 10 for the stop.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       state      DWORD     -               IN
*       code       DWORD     -               IN
*       specific   DWORD     -               IN
*
* Side effects: Changes services or the service status (SetServiceStatus).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       A service-specific error; "starting" with its time
*
* Copyright: (C) Bruli, 2026
*
*/
static void svc_report(DWORD state, DWORD code, DWORD specific)
{
    SERVICE_STATUS ss;
    mem_fill(&ss, 0, sizeof ss);
    ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ss.dwCurrentState = state;
    ss.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    ss.dwWin32ExitCode = code;
    ss.dwServiceSpecificExitCode = specific;
    ss.dwCheckPoint = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING ? 1 : 0;
    ss.dwWaitHint = state == SERVICE_START_PENDING ? 30000 : state == SERVICE_STOP_PENDING ? 10000 : 0;
    if (g_svc != NULL) (void) SetServiceStatus(g_svc, &ss);
}

/*
* Function: svc_handler
*
* Description: The service's control handler: stop and shutdown ask the loop to
*              stop.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       ctl        DWORD     -               IN
*       type       DWORD     -               IN
*       data       LPVOID    -               IN
*       context    LPVOID    -               IN
*
* Side effects: Changes g_stop.
*               Through svc_report: changes services or the service status.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       svc_report has the service-specific error
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI svc_handler(DWORD ctl, DWORD type, LPVOID data, LPVOID context)
{
    (void) type;
    (void) data;
    (void) context;
    if (ctl == SERVICE_CONTROL_STOP || ctl == SERVICE_CONTROL_SHUTDOWN) {
        InterlockedExchange(&g_stop, 1);
        svc_report(SERVICE_STOP_PENDING, NO_ERROR, 0);
    }
    return NO_ERROR;
}

/*
* Function: svc_main
*
* Description: The service's main: the handler registered, "starting" reported,
*              the daemon's loop run - which reports "running" itself, through
*              plat_serving, once it serves -, its end reported: a loop that
*              failed ends the service with the error of its own that says
*              which of its checks refused (PLAT_EXIT_..., plat.h). Until
*              2026-12-23 "running" was reported before the loop had checked
*              anything, and a failure had no number: Windows said "started" of
*              a daemon that was gone a second later, and the installer could
*              only say that it had not stayed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       DWORD     -               IN
*       argv       LPWSTR *  -               IN/OUT
*
* Side effects: Changes g_svc.
*               Changes services or the service status
*               (RegisterServiceCtrlHandlerExW).
*               Through entd_serve, svc_report: changes g_answered, g_bound,
*               g_client, g_conn, g_err_call, g_err_no, g_event, g_listen and 4
*               more; writes files, pipes or devices; creates, moves or deletes
*               files and directories; opens or creates files; sends on the
*               network; writes the Event Log; signals events or other threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       "Starting" until the loop serves; a failed loop ends with its reason's number
*
* Copyright: (C) Bruli, 2026
*
*/
static void WINAPI svc_main(DWORD argc, LPWSTR *argv)
{
    unsigned int st;
    (void) argc;
    (void) argv;
    g_svc = RegisterServiceCtrlHandlerExW(L"entropyd", svc_handler, NULL);
    svc_report(SERVICE_START_PENDING, NO_ERROR, 0);
    st = entd_serve();
    svc_report(SERVICE_STOPPED, st == SS$_NORMAL ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR,
               st == SS$_NORMAL ? 0 : st == ENT$_LOWENT ? PLAT_EXIT_LOWENT : st == CR$_NOISEFAIL ? PLAT_EXIT_NOISE
               : st == ENT$_SYSERR ? PLAT_EXIT_SYSTEM : st == ENT$_BADCFG ? PLAT_EXIT_CONFIG : PLAT_EXIT_OTHER);
}

/*
* Function: plat_service
*
* Description: The daemon as a service (plat.h): the dispatcher returns once
*              the service has stopped; ENT$_NOTSUP when the process was not
*              started by the service control manager.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_is_service.
*               Changes services or the service status
*               (StartServiceCtrlDispatcherW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_service(void)
{
    SERVICE_TABLE_ENTRYW t[2];
    unsigned int st = ENT$_NOTSUP;
    t[0].lpServiceName = (LPWSTR) L"entropyd";
    t[0].lpServiceProc = svc_main;
    t[1].lpServiceName = NULL;
    t[1].lpServiceProc = NULL;
    g_is_service = 1;
    if (StartServiceCtrlDispatcherW(t)) st = SS$_NORMAL;
    if (st != SS$_NORMAL) g_is_service = 0;
    return st;
}

/*
* Function: plat_serving
*
* Description: The daemon serves from here on (plat.h): a service reports
*              "running" - now, and not before the pool was made and the
*              endpoint opened.
*
* Parameters:
*
*       None
*
* Side effects: Through svc_report: changes services or the service status.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (a service is "starting" until it serves)
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_serving(void)
{
    if (g_is_service) svc_report(SERVICE_RUNNING, NO_ERROR, 0);
}

/*
* Function: plat_stop_requested
*
* Description: 1 once a stop was asked for.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_stop.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_stop_requested(void)
{
    return InterlockedCompareExchange(&g_stop, 0, 0) != 0;
}

/*
* Function: plat_request_stop
*
* Description: Notes a stop.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_stop.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_request_stop(void)
{
    InterlockedExchange(&g_stop, 1);
}

/*
* Function: plat_log
*
* Description: msg to the log, as UTF-16 in PL_LINE. The Application event log
*              - its source entropyd opened at the first event - under the
*              service control manager, and for a process that has no standard
*              error: a service has none, also before it has reached the
*              service control manager, and what it says then (a setting it
*              cannot make sense of) must not be lost. Every event has the
*              number 1, whatever its level - the level is the event's type:
*              message 1 of the message file the server's installation
*              registers for the source (wopisvc.exe) is "%1", the event's own
*              text, and where no message file is registered Windows shows its
*              own text for the number, which for 1 ("Incorrect function.")
*              misleads less than for 2 or 3 ("The system cannot find the file
*              specified."). Else standard error, with "entropyd: " and the
*              level's word: a console as UTF-16; a file or a pipe as the bytes
*              they are (the text is ASCII) - WriteConsoleW writes to a console
*              only, and a redirected log was lost.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      unsigned int      -               IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*               Changes g_log.
*               Writes files, pipes or devices (WriteConsoleW, WriteFile).
*               Writes the Event Log (RegisterEventSourceW, ReportEventW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       Events also without the service manager; a redirected log; the level's word
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_log(unsigned int level, const struct dsc$descriptor *msg)
{
    DSC_IN(msg);
    static const $DESCRIPTOR(k_info, "entropyd: ");
    static const $DESCRIPTOR(k_warn, "entropyd: warning: ");
    static const $DESCRIPTOR(k_err, "entropyd: error: ");
    const struct dsc$descriptor *pre = level == PLAT_ERROR ? &k_err : level == PLAT_WARN ? &k_warn : &k_info;
    const struct dsc$descriptor_a *line = fld(PL_LINE);
    struct dsc64$descriptor v;
    unsigned int n = 0, i;
    LPCWSTR strs[1];
    DWORD wrote, mode;
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    int events = g_is_service || err == NULL || err == INVALID_HANDLE_VALUE;
    if (!events) {
        w_put_ascii(line, 0, pre);
        n = pre->dsc$w_length;
    }
    dsc64_of(&v, msg);
    for (i = 0; i < msg->dsc$w_length && n < LINEMAX - 2; i++) wput(line, n++, cr_db(&v, i) < 128 ? cr_db(&v, i) : '?');
    if (events) {
        if (g_log == NULL) g_log = RegisterEventSourceW(NULL, L"entropyd");
        wput(line, n, 0);
        strs[0] = (LPCWSTR) cr_addr(line, 0, 2u * (n + 1u));
        if (g_log != NULL) {
            (void) ReportEventW(g_log, level == PLAT_ERROR ? EVENTLOG_ERROR_TYPE
                                       : level == PLAT_WARN ? EVENTLOG_WARNING_TYPE : EVENTLOG_INFORMATION_TYPE,
                                0, 1, NULL, 1, 0, strs, NULL);
        }
    } else {
        wput(line, n++, '\r');
        wput(line, n++, '\n');
        if (GetConsoleMode(err, &mode)) {
            (void) WriteConsoleW(err, cr_addr(line, 0, 2u * n), n, &wrote, NULL);
        } else {
            /* each character's low byte moved down to its place: i is
             * never ahead of 2 i, so nothing is overwritten before it is
             * read */
            for (i = 0; i < n; i++) cr_bs(line, i, cr_b(line, 2u * i));
            (void) WriteFile(err, cr_addr(line, 0, n), n, &wrote, NULL);
        }
    }
}

/*
* Function: plat_os_random
*
* Description: BCryptGenRandom with the system's preferred generator into out
*              (up to 4096 bytes; more is a program error). SS$_NORMAL, or
*              ENT$_SYSERR with out zeroed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_os_random(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    uint64_t n = cr_dspan(out, 0, 0);
    unsigned int st = SS$_NORMAL;
    PROGRAM_ERROR_IF(n > 4096, "plat_os_random of more than 4096 bytes");
    if (n > 0 && BCryptGenRandom(NULL, cr_daddr(out, 0, n), (ULONG) n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        st = ENT$_SYSERR;
        cr_dfill(out, 0);
    }
    return st;
}

/*
* Function: plat_ntp_now
*
* Description: GetSystemTimePreciseAsFileTime (100 ns since 1601) as an NTP
*              timestamp: less the 9435484800 seconds from 1601 to 1900, the
*              rest scaled to 2^32.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_ntp_now(void)
{
    FILETIME ft;
    uint64_t t, sec, rem;
    GetSystemTimePreciseAsFileTime(&ft);
    t = ((uint64_t) ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    sec = t / 10000000u - 9435484800ull;
    rem = t % 10000000u;
    return (sec << 32) + ((rem << 32) / 10000000u);
}

/*
* Function: plat_mono_ms
*
* Description: GetTickCount64: milliseconds since the system started.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_mono_ms(void)
{
    return (uint64_t) GetTickCount64();
}

/*
* Function: put_dec
*
* Description: The decimal digits of v at off of out (as many as fit); the
*              offset after them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put_dec(const struct dsc64$descriptor *out, uint64_t off, uint64_t v)
{
    DSC64_IN(out);
    uint64_t div = 1, n = cr_dspan(out, 0, 0);
    while (v / div >= 10) div *= 10;
    while (div > 0 && off < n) {
        cr_dbs(out, off++, (unsigned int) ('0' + (v / div) % 10));
        div /= 10;
    }
    return off;
}

/*
* Function: put_text
*
* Description: The text s at off of out (as much as fits); the offset after it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       s          dsc$descriptor *    const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or s are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put_text(const struct dsc64$descriptor *out, uint64_t off, const struct dsc$descriptor *s)
{
    DSC64_IN(out);
    DSC_IN(s);
    struct dsc64$descriptor v;
    uint64_t n = cr_dspan(out, 0, 0), i;
    dsc64_of(&v, s);
    for (i = 0; i < s->dsc$w_length && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    return off;
}

/*
* Function: plat_error
*
* Description: What Windows refused last (plat.h): the call's name, ": Windows
*              error " and the number - or ": nothing was transferred" for a
*              read or a write that ended so without an error -, into out as
*              far as it reaches; the bytes written, 0 if no call was refused.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (what the system refused, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_error(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    static const $DESCRIPTOR(k_error, ": Windows error ");
    static const $DESCRIPTOR(k_nothing, ": nothing was transferred");
    uint64_t off = 0;
    if (g_err_call != NULL) {
        off = put_text(out, off, g_err_call);
        off = put_text(out, off, g_err_no != 0 ? &k_error : &k_nothing);
        if (g_err_no != 0) off = put_dec(out, off, g_err_no);
    }
    return off;
}

/*
* Function: plat_setting
*
* Description: The daemon's setting name (plat.h): the value of that name in
*              the service's key Parameters,
*              HKLM\\SYSTEM\\CurrentControlSet\\Services\\
*              entropyd\\Parameters, read into PL_REG - a REG_DWORD as its
*              decimal digits into out, a REG_SZ of printable ASCII as it is. 0
*              where there is no such key or value, or the string is empty.
*              PLAT_SETTING_BAD for everything else, with the call noted for
*              plat_error where Windows refused it: a value of another type
*              (Windows refuses those itself, asked for these two types only),
*              a string longer than 255 characters or than out, one not of
*              printable ASCII, a key that cannot be read. The key is the
*              service's own: only the administrators and SYSTEM write there,
*              and the daemon, which runs as LocalService, reads it and cannot
*              change it.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       name       dsc$descriptor *    const           IN
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
*               are not a valid descriptor.
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the settings are read from the registry at every start)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_setting(const struct dsc$descriptor *name, const struct dsc64$descriptor *out)
{
    DSC_IN(name);
    DSC64_IN(out);
    static const $DESCRIPTOR(c_get, "RegGetValueW");
    const struct dsc$descriptor_a *reg = fld(PL_REG);
    uint64_t room = cr_dspan(out, 0, 0), len = PLAT_SETTING_BAD;
    DWORD type = 0, size = REGMAX, i = 0;
    LSTATUS rc;
    int ok = 1;
    cr_wipe(reg);
    rc = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters",
                      w_copy(&k_noprefix, name), RRF_RT_REG_DWORD | RRF_RT_REG_SZ, &type, cr_addr(reg, 0, REGMAX),
                      &size);
    if (rc == ERROR_FILE_NOT_FOUND) {
        len = 0;
    } else if (rc != ERROR_SUCCESS) {
        refused(&c_get, (DWORD) rc);
    } else if (type == REG_DWORD && size == 4 && room >= 10) {
        len = put_dec(out, 0, cr_le32(reg, 0));
    } else if (type == REG_SZ) {
        /* UTF-16, little-endian, up to its NUL (RegGetValueW ends every
         * string with one) or the end of what was read */
        while (ok && 2u * i + 1u < size && (cr_b(reg, 2u * i) != 0 || cr_b(reg, 2u * i + 1u) != 0)) {
            ok = i < room && cr_b(reg, 2u * i + 1u) == 0 && cr_b(reg, 2u * i) >= 32 && cr_b(reg, 2u * i) <= 126;
            if (ok) cr_dbs(out, i, cr_b(reg, 2u * i));
            i++;
        }
        if (ok) len = i;
    }
    cr_wipe(reg);
    return len;
}

/*
* Function: plat_hostinfo
*
* Description: "host=" the DNS host name (GetComputerNameExA into PL_A) " pid="
*              the process id, into out as far as it reaches; the bytes
*              written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_hostinfo(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    const struct dsc$descriptor_a *a = fld(PL_A);
    uint64_t n = cr_dspan(out, 0, 0), off = 0;
    DWORD len = AMAX;
    unsigned int i;
    static const $DESCRIPTOR(k_host, "host=");
    static const $DESCRIPTOR(k_pid, " pid=");
    struct dsc64$descriptor v;
    cr_wipe(a);
    if (!GetComputerNameExA(ComputerNameDnsHostname, (LPSTR) cr_addr(a, 0, AMAX), &len)) cr_wipe(a);
    dsc64_of(&v, &k_host);
    for (i = 0; i < 5 && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    for (i = 0; i < AMAX && cr_b(a, i) != 0 && off < n; i++) cr_dbs(out, off++, cr_b(a, i));
    dsc64_of(&v, &k_pid);
    for (i = 0; i < 5 && off < n; i++) cr_dbs(out, off++, cr_db(&v, i));
    return put_dec(out, off, (uint64_t) GetCurrentProcessId());
}

/*
* Function: put64
*
* Description: The 8 bytes of v at off of out, big-endian, if they fit; the
*              offset after them.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*       off        uint64_t            -               IN
*       v          uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t put64(const struct dsc64$descriptor *out, uint64_t off, uint64_t v)
{
    DSC64_IN(out);
    unsigned int b;
    if (off + 8 <= cr_dspan(out, 0, 0)) {
        for (b = 0; b < 8; b++) cr_dbs(out, off + b, (unsigned int) ((v >> (56 - 8 * b)) & 0xFFu));
        off += 8;
    }
    return off;
}

/*
* Function: plat_counters
*
* Description: The counters (plat.h): each interface's octets and unicast
*              packets in and out (GetIfTable2), then the first disk's
*              performance counters (IOCTL_DISK_PERFORMANCE on
*              \\.\PhysicalDrive0: bytes, times, counts and its queue depth) -
*              8-byte values. The bytes written.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       out        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Creates, moves or deletes files and directories
*               (DeviceIoControl).
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_counters(const struct dsc64$descriptor *out)
{
    DSC64_IN(out);
    MIB_IF_TABLE2 *t = NULL;
    DISK_PERFORMANCE dp;
    DWORD got = 0;
    HANDLE disk;
    uint64_t off = 0;
    ULONG i;
    if (GetIfTable2(&t) == NO_ERROR && t != NULL) {
        for (i = 0; i < t->NumEntries; i++) {
            off = put64(out, off, t->Table[i].InOctets);
            off = put64(out, off, t->Table[i].OutOctets);
            off = put64(out, off, t->Table[i].InUcastPkts);
            off = put64(out, off, t->Table[i].OutUcastPkts);
        }
        FreeMibTable(t);
    }
    disk = CreateFileW(L"\\\\.\\PhysicalDrive0", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (disk != INVALID_HANDLE_VALUE) {
        mem_fill(&dp, 0, sizeof dp);
        if (DeviceIoControl(disk, IOCTL_DISK_PERFORMANCE, NULL, 0, &dp, sizeof dp, &got, NULL)) {
            off = put64(out, off, (uint64_t) dp.BytesRead.QuadPart);
            off = put64(out, off, (uint64_t) dp.BytesWritten.QuadPart);
            off = put64(out, off, (uint64_t) dp.ReadTime.QuadPart);
            off = put64(out, off, (uint64_t) dp.WriteTime.QuadPart);
            off = put64(out, off, (uint64_t) dp.IdleTime.QuadPart);
            off = put64(out, off, dp.ReadCount);
            off = put64(out, off, dp.WriteCount);
            off = put64(out, off, dp.QueueDepth);
        }
        CloseHandle(disk);
    }
    return off;
}

/*
* Function: plat_ntp_exchange
*
* Description: One NTP exchange (plat.h) through Winsock: getaddrinfo, a
*              connected UDP socket, req sent, WSAPoll for timeout_ms, the
*              answer into ans (room for 56 bytes), its arrival into bytes 48
*              .. 55. A req of another length than 48 or an ans of another than
*              56 is a program error. SS$_NORMAL, ENT$_BADNTP, ENT$_TIMEOUT or
*              ENT$_NETERR.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       host        dsc$descriptor *    const           IN
*       req         dsc64$descriptor *  const           IN
*       ans         dsc64$descriptor *  const           IN
*       timeout_ms  uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host, req or
*               ans are not a valid descriptor.
*               Sends on the network (connect, send).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_ntp_exchange(const struct dsc$descriptor *host, const struct dsc64$descriptor *req,
                               const struct dsc64$descriptor *ans, uint64_t timeout_ms)
{
    DSC_IN(host);
    DSC64_IN(req);
    DSC64_IN(ans);
    struct addrinfo hints, *res = NULL;
    WSAPOLLFD pf;
    SOCKET s = INVALID_SOCKET;
    int k = -1;
    uint64_t t4;
    unsigned int st = ENT$_NETERR, i;
    PROGRAM_ERROR_IF(cr_dspan(req, 0, 0) != 48 || cr_dspan(ans, 0, 0) != 56, "NTP strings not of 48 and 56 bytes");
    mem_fill(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(a_copy(host), "123", &hints, &res) == 0 && res != NULL) {
        s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s != INVALID_SOCKET && connect(s, res->ai_addr, (int) res->ai_addrlen) == 0 &&
            send(s, (const char *) cr_daddr(req, 0, 48), 48, 0) == 48) {
            pf.fd = s;
            pf.events = POLLRDNORM;
            pf.revents = 0;
            st = WSAPoll(&pf, 1, (INT) timeout_ms) > 0 ? SS$_NORMAL : ENT$_TIMEOUT;
            if (st == SS$_NORMAL) {
                k = recv(s, (char *) cr_daddr(ans, 0, 56), 56, 0);
                t4 = plat_ntp_now();
                st = k == 48 ? SS$_NORMAL : k < 0 ? ENT$_NETERR : ENT$_BADNTP;
                for (i = 0; i < 8; i++) cr_dbs(ans, 48 + i, (unsigned int) ((t4 >> (56 - 8 * i)) & 0xFFu));
            }
        }
        if (s != INVALID_SOCKET) closesocket(s);
        freeaddrinfo(res);
    }
    return st;
}

/*
* Function: plat_feed_kernel
*
* Description: Windows offers no way to add entropy to its generator from
*              outside: ENT$_NOTSUP.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       block      dsc64$descriptor *  const           IN
*       bits       unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if block is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_feed_kernel(const struct dsc64$descriptor *block, unsigned int bits)
{
    DSC64_IN(block);
    (void) bits;
    return ENT$_NOTSUP;
}

/*
* Function: write_all
*
* Description: Writes all of d to h; 1 if all went out (a handle without
*              overlapped I/O).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       h          HANDLE              -               IN
*       d          dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*               Writes files, pipes or devices (WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static int write_all(HANDLE h, const struct dsc64$descriptor *d)
{
    DSC64_IN(d);
    uint64_t n = cr_dspan(d, 0, 0), done = 0, part;
    DWORD k = 0;
    int ok = 1;
    while (ok && done < n) {
        part = n - done > 0x40000000u ? 0x40000000u : n - done;
        if (WriteFile(h, cr_daddr(d, done, part), (DWORD) part, &k, NULL) && k > 0) {
            done += k;
        } else {
            ok = 0;
        }
    }
    return ok;
}

/*
* Function: plat_write_file
*
* Description: data into a new file at path (created, or emptied), or appended
*              to it when append is 1. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       data       dsc64$descriptor *  const           IN
*       append     unsigned int        -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or data
*               are not a valid descriptor.
*               Opens or creates files (CreateFileW).
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data, unsigned int append)
{
    DSC_IN(path);
    DSC64_IN(data);
    unsigned int st = ENT$_SYSERR;
    HANDLE h = CreateFileW(w_copy(&k_noprefix, path), append == 1 ? FILE_APPEND_DATA : GENERIC_WRITE, 0, NULL,
                           append == 1 ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (write_all(h, data)) st = SS$_NORMAL;
        if (!CloseHandle(h)) st = ENT$_SYSERR;
    }
    return st;
}

/*
* Function: plat_stdout
*
* Description: data to standard output.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Through write_all: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_stdout(const struct dsc64$descriptor *data)
{
    DSC64_IN(data);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != NULL && h != INVALID_HANDLE_VALUE) (void) write_all(h, data);
}

/*
* Function: plat_listen
*
* Description: The daemon's endpoint: the named pipe \\\\.\\pipe\\<path>, one
*              instance, bytes, local clients only, overlapped; its security
*              descriptor (SDDL) lets the authenticated users read and write,
*              SYSTEM and the administrators everything.
*              FILE_FLAG_FIRST_PIPE_INSTANCE: a pipe of that name that exists -
*              another daemon's, or a program's that waits for our clients - is
*              not joined; Windows then refuses with error 5. The call Windows
*              refused is noted for plat_error. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Changes g_event and g_pipe.
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call Windows refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_listen(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(c_sddl, "ConvertStringSecurityDescriptorToSecurityDescriptorW");
    static const $DESCRIPTOR(c_pipe, "CreateNamedPipeW");
    static const $DESCRIPTOR(c_event, "CreateEventW");
    SECURITY_ATTRIBUTES sa;
    PSECURITY_DESCRIPTOR sd = NULL;
    unsigned int st = ENT$_SYSERR;
    mem_fill(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GRGW;;;AU)(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1,
                                                              &sd, NULL)) {
        refused(&c_sddl, GetLastError());
    } else {
        sa.lpSecurityDescriptor = sd;
        g_pipe = CreateNamedPipeW(w_copy(&k_pipe, path),
                                  PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 8192,
                                  8192, 0, &sa);
        if (g_pipe == INVALID_HANDLE_VALUE) refused(&c_pipe, GetLastError());
        LocalFree(sd);
        if (g_pipe != INVALID_HANDLE_VALUE) {
            g_event = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (g_event == NULL) refused(&c_event, GetLastError());
        }
        if (g_pipe != INVALID_HANDLE_VALUE && g_event != NULL) st = SS$_NORMAL;
    }
    return st;
}

/*
* Function: finish
*
* Description: Waits for the overlapped call on h to finish within timeout_ms;
*              the bytes it moved into got. On a timeout the call is cancelled
*              and its end awaited. SS$_NORMAL, ENT$_TIMEOUT or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter   Datatype      const/volatile  Input/Output/Both
*       h           HANDLE        -               IN
*       ov          OVERLAPPED *  -               IN/OUT
*       timeout_ms  uint64_t      -               IN
*       got         DWORD *       -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int finish(HANDLE h, OVERLAPPED *ov, uint64_t timeout_ms, DWORD *got)
{
    unsigned int st = SS$_NORMAL;
    DWORD w = WaitForSingleObject(ov->hEvent, (DWORD) timeout_ms);
    if (w == WAIT_TIMEOUT) {
        (void) CancelIoEx(h, ov);
        (void) GetOverlappedResult(h, ov, got, TRUE);
        st = ENT$_TIMEOUT;
    } else if (w != WAIT_OBJECT_0 || !GetOverlappedResult(h, ov, got, FALSE)) {
        st = ENT$_SYSERR;
    }
    return st;
}

/*
* Function: plat_accept
*
* Description: A client within timeout_ms: ConnectNamedPipe overlapped.
*              SS$_NORMAL with the connection open, ENT$_TIMEOUT, or
*              ENT$_SYSERR. A client that opened the pipe and closed it before
*              the daemon looked leaves the pipe "closing" (Windows error 232),
*              and so it stays, refusing every further client, until it is
*              disconnected: that is done here, and the call reports no client.
*              Until 2026-12-23 it was not, and one such client - any local
*              user's - ended the daemon's service for good, with the loop
*              spinning. Any other refusal disconnects as well and then waits
*              the timeout out, so that the caller's loop cannot spin on a pipe
*              that refuses at once.
*
* Parameters:
*
*       Parameter   Datatype  const/volatile  Input/Output/Both
*       timeout_ms  uint64_t  -               IN
*
* Side effects: Changes g_answered and g_server.
*               Signals events or other threads (ResetEvent).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call Windows refused is noted; no answer written yet
*   2026-12-23  Bruli       Claude       A client gone before the daemon looked no longer blocks the pipe for good
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_accept(uint64_t timeout_ms)
{
    static const $DESCRIPTOR(c_connect, "ConnectNamedPipe");
    OVERLAPPED ov;
    DWORD got = 0, e;
    unsigned int st = SS$_NORMAL;
    mem_fill(&ov, 0, sizeof ov);
    ov.hEvent = g_event;
    (void) ResetEvent(g_event);
    if (!ConnectNamedPipe(g_pipe, &ov)) {
        e = GetLastError();
        st = e == ERROR_PIPE_CONNECTED ? SS$_NORMAL : e == ERROR_IO_PENDING ? finish(g_pipe, &ov, timeout_ms, &got)
                                                                           : ENT$_SYSERR;
        if (st == ENT$_SYSERR) {
            if (e == ERROR_IO_PENDING) e = GetLastError();
            refused(&c_connect, e);
            (void) DisconnectNamedPipe(g_pipe);
            if (e == ERROR_NO_DATA) {
                st = ENT$_TIMEOUT;
            } else {
                (void) ResetEvent(g_event);
                (void) WaitForSingleObject(g_event, (DWORD) timeout_ms);
            }
        }
    }
    g_server = st == SS$_NORMAL;
    g_answered = 0;
    return st;
}

/*
* Function: plat_unlisten
*
* Description: The pipe and its event closed.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_event and g_pipe.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_unlisten(void)
{
    if (g_pipe != INVALID_HANDLE_VALUE) CloseHandle(g_pipe);
    if (g_event != NULL) CloseHandle(g_event);
    g_pipe = INVALID_HANDLE_VALUE;
    g_event = NULL;
}

/*
* Function: plat_done
*
* Description: The end (plat.h): the connection and the endpoint closed,
*              Winsock released, the event log's source closed, the platform's
*              context wiped and given back.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ctx and g_log.
*               Writes the Event Log (DeregisterEventSource).
*               Through plat_conn_close, plat_unlisten: changes g_answered,
*               g_client, g_event, g_pipe and g_server; signals events or other
*               threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The event log's source is closed here: it is opened at the first event
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_done(void)
{
    plat_conn_close();
    plat_unlisten();
    (void) WSACleanup();
    if (g_log != NULL) (void) DeregisterEventSource(g_log);
    g_log = NULL;
    if (!cr_ctx_empty(&g_ctx)) cr_ctx_free(&g_ctx, BLK$K_ENT_PLAT);
}

/*
* Function: plat_connect
*
* Description: Connects to the daemon's pipe \\.\pipe\<path>, waiting up to two
*              seconds once if it is busy with another client; as an anonymous
*              client, so that the pipe's server cannot act for the program
*              that asks. The call Windows refused is noted for plat_error.
*              SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Changes g_client, g_event and g_server.
*               Opens or creates files (CreateFileW).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call Windows refused is noted (plat_error)
*   2026-12-23  Bruli       Claude       Anonymous: the server of the pipe cannot act as its client
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_connect(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const $DESCRIPTOR(c_open, "CreateFileW");
    static const $DESCRIPTOR(c_event, "CreateEventW");
    const wchar_t *name = w_copy(&k_pipe, path);
    /* anonymous (SECURITY_SQOS_PRESENT with SECURITY_ANONYMOUS): the server
     * of a pipe may act as its client unless the client says otherwise,
     * and who serves a pipe of this name is not known here - while no
     * daemon runs, any program can make one */
    g_client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
    if (g_client == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(name, 2000)) {
        g_client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
    }
    if (g_client == INVALID_HANDLE_VALUE) refused(&c_open, GetLastError());
    if (g_client != INVALID_HANDLE_VALUE && g_event == NULL) {
        g_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (g_event == NULL) refused(&c_event, GetLastError());
    }
    g_server = 0;
    return g_client != INVALID_HANDLE_VALUE && g_event != NULL ? SS$_NORMAL : ENT$_SYSERR;
}

/*
* Function: conn
*
* Description: The handle of the open connection: the pipe for the daemon, the
*              client's file for the client.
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
*   2026-12-17  Bruli       Claude       New: entropy daemon
*
* Copyright: (C) Bruli, 2026
*
*/
static HANDLE conn(void)
{
    return g_server ? g_pipe : g_client;
}

/*
* Function: plat_conn_read
*
* Description: Exactly buf's length read from the connection within timeout_ms
*              in all, overlapped. SS$_NORMAL, ENT$_TIMEOUT, or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter   Datatype            const/volatile  Input/Output/Both
*       buf         dsc64$descriptor *  const           IN
*       timeout_ms  uint64_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if buf is not a
*               valid descriptor.
*               Signals events or other threads (ResetEvent).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call Windows refused is noted (plat_error)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_conn_read(const struct dsc64$descriptor *buf, uint64_t timeout_ms)
{
    DSC64_IN(buf);
    static const $DESCRIPTOR(c_read, "ReadFile");
    uint64_t n = cr_dspan(buf, 0, 0), done = 0, start = plat_mono_ms(), now;
    OVERLAPPED ov;
    DWORD got;
    unsigned int st = SS$_NORMAL;
    while (st == SS$_NORMAL && done < n) {
        now = plat_mono_ms();
        mem_fill(&ov, 0, sizeof ov);
        ov.hEvent = g_event;
        (void) ResetEvent(g_event);
        got = 0;
        if (now - start >= timeout_ms) {
            st = ENT$_TIMEOUT;
        } else if (ReadFile(conn(), cr_daddr(buf, done, n - done), (DWORD) (n - done), NULL, &ov) ||
                   GetLastError() == ERROR_IO_PENDING) {
            st = finish(conn(), &ov, timeout_ms - (now - start), &got);
            if (st == ENT$_SYSERR) {
                refused(&c_read, GetLastError());
            } else if (st == SS$_NORMAL && got == 0) {
                refused(&c_read, 0);
                st = ENT$_SYSERR;
            }
            done += got;
        } else {
            refused(&c_read, GetLastError());
            st = ENT$_SYSERR;
        }
    }
    return st;
}

/*
* Function: plat_conn_write
*
* Description: All of buf written to the connection, overlapped, within five
*              seconds. SS$_NORMAL or ENT$_SYSERR.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       buf        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if buf is not a
*               valid descriptor.
*               Changes g_answered.
*               Writes files, pipes or devices (WriteFile).
*               Signals events or other threads (ResetEvent).
*               Through refused: changes g_err_call and g_err_no.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The call Windows refused is noted; an answer was written
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int plat_conn_write(const struct dsc64$descriptor *buf)
{
    DSC64_IN(buf);
    static const $DESCRIPTOR(c_write, "WriteFile");
    uint64_t n = cr_dspan(buf, 0, 0), done = 0;
    OVERLAPPED ov;
    DWORD got;
    unsigned int st = SS$_NORMAL;
    while (st == SS$_NORMAL && done < n) {
        mem_fill(&ov, 0, sizeof ov);
        ov.hEvent = g_event;
        (void) ResetEvent(g_event);
        got = 0;
        if (WriteFile(conn(), cr_daddr(buf, done, n - done), (DWORD) (n - done), NULL, &ov) ||
            GetLastError() == ERROR_IO_PENDING) {
            st = finish(conn(), &ov, 5000, &got);
            if (st == ENT$_SYSERR) {
                refused(&c_write, GetLastError());
            } else if (st != SS$_NORMAL || got == 0) {
                /* five seconds and the other end has not taken it, or
                 * nothing moved: the connection is of no use */
                refused(&c_write, st == SS$_NORMAL ? 0 : WAIT_TIMEOUT);
                st = ENT$_SYSERR;
            }
            done += got;
        } else {
            refused(&c_write, GetLastError());
            st = ENT$_SYSERR;
        }
    }
    if (g_server && st == SS$_NORMAL) g_answered = 1;
    return st;
}

/*
* Function: plat_conn_peer
*
* Description: The client of the pipe's open connection (plat.h): its process
*              id as Windows noted it when the client opened the pipe; 0 for
*              the client's own side, and where Windows does not say.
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
*   2026-12-23  Bruli       Claude       New (who asked, for the log)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t plat_conn_peer(void)
{
    ULONG pid = 0;
    if (!g_server || !GetNamedPipeClientProcessId(g_pipe, &pid)) pid = 0;
    return pid;
}

/*
* Function: plat_conn_close
*
* Description: The connection closed: the client closes its handle; the daemon
*              disconnects the pipe's client (the pipe stays for the next) -
*              once the client has taken the answer. DisconnectNamedPipe throws
*              away what the other end has not read yet, and the client reads
*              its answer in two parts, the status byte and then the bytes:
*              disconnected at once, as it was until 2026-12-23, the pipe lost
*              the bytes between the two, and no request on Windows was ever
*              answered ("the daemon gave no random bytes"). So the daemon,
*              after an answer, reads on: that read ends when the client closes
*              its end - or sends something, which the protocol does not
*              provide for and which ends the connection as well. A client that
*              does neither has one second, then it is disconnected with what
*              it left unread: FlushFileBuffers would wait for it without end,
*              and one client could stop the daemon for all.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_answered, g_client and g_server.
*               Signals events or other threads (ResetEvent).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-17  Bruli       Claude       New: entropy daemon
*   2026-12-23  Bruli       Claude       The daemon waits for the client to take its answer (--get got nothing)
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_conn_close(void)
{
    OVERLAPPED ov;
    DWORD got = 0;
    if (g_server) {
        if (g_answered) {
            mem_fill(&ov, 0, sizeof ov);
            ov.hEvent = g_event;
            (void) ResetEvent(g_event);
            if (ReadFile(g_pipe, cr_addr(fld(PL_END), 0, 1), 1, NULL, &ov) || GetLastError() == ERROR_IO_PENDING) {
                (void) finish(g_pipe, &ov, 1000, &got);
            }
        }
        (void) DisconnectNamedPipe(g_pipe);
    } else if (g_client != INVALID_HANDLE_VALUE) {
        CloseHandle(g_client);
        g_client = INVALID_HANDLE_VALUE;
    }
    g_server = 0;
    g_answered = 0;
}
