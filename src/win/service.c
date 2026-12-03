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
 * service.c - wopisvc.exe: the Windows service and its command line
 *
 *   wopisvc                      run as service (started by the SCM)
 *   wopisvc console              run in the foreground (Ctrl+C stops)
 *   wopisvc install [options]    register service, keys, URL ACLs, firewall;
 *                                without options a first installation takes
 *                                the computer's names and makes itself a
 *                                certificate (setup.c)
 *   wopisvc uninstall [--purge]  remove all of that (--purge: also the
 *                                configuration and the data directory)
 *   wopisvc start                start the service (MSI commit action)
 *   wopisvc rotate-proof-keys    new proof key; old one stays as "old"
 *   wopisvc status               build, service state and configuration
 *   wopisvc selftest             has the running service test itself and
 *                                shows the result
 *
 * install/uninstall/start are what the MSI custom actions run (as SYSTEM);
 * an administrator can run them as well.
 *
 * The self-test: does a conversion work on this server, as configured,
 * under the service account and inside the sandbox - and is the worker's
 * network block in effect? Only the service itself can answer that (a
 * command run by an administrator has another account, another integrity
 * level, another window station), so it does: once at every start, and
 * again when "wopisvc selftest" asks for it with a service control code.
 * The result goes to the log, to the Application event log (a failure as
 * an error) and to <data>\logs\selftest.txt, which the command prints.
 */
#include "winutil.h"
#include "app.h"
#include "text.h"
#include "version.h"

static SERVICE_STATUS_HANDLE g_ssh;
static SERVICE_STATUS        g_ss;
static HANDLE                g_stop;
static config                g_cfg;
/* the self-test thread and the auto-reset event that makes it run once */
static HANDLE                g_selftest_thread;
static HANDLE                g_selftest_ev;

/* How long the request threads get to end once the service stops. Nothing
 * they wait for should outlast a stop by more than a minute (see
 * httpsys_stop); two and a half are allowed before the service leaves
 * without them. That stays inside what Windows grants a service that asked
 * to be told of a system shutdown early (SERVICE_ACCEPT_PRESHUTDOWN: three
 * minutes unless configured otherwise). */
#define STOP_LIMIT_MS (150u * 1000u)

HANDLE win_stop_event(void)
{
    return g_stop;
}

int plat_stopping(void)
{
    return g_stop && WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0;
}

static void report(DWORD state, DWORD exit_code, DWORD wait_hint)
{
    static DWORD checkpoint = 1;
    if (!g_ssh) return;
    g_ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_ss.dwCurrentState = state;
    g_ss.dwWin32ExitCode = exit_code ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    g_ss.dwServiceSpecificExitCode = exit_code;
    g_ss.dwWaitHint = wait_hint;
    /* PRESHUTDOWN instead of SHUTDOWN: at a system shutdown the service is
     * then told before the others and is given minutes, not the few
     * seconds all services share afterwards - time to end the workers and
     * remove the job directories with their documents */
    g_ss.dwControlsAccepted = state == SERVICE_RUNNING
        ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN | SERVICE_ACCEPT_PARAMCHANGE : 0;
    g_ss.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : checkpoint++;
    SetServiceStatus(g_ssh, &g_ss);
}

/* message [": " detail] to the log; start and stop also to the Event Log
 * (a log text: STR$ statuses not checked, see dsc.h) */
static void event_msg(int level, const struct dsc$descriptor *msg, const struct dsc$descriptor *detail)
{
    static const $DESCRIPTOR(k_sep, ": ");
    $DESCRIPTOR_D(m);
    if (detail && detail->dsc$w_length)
        str$concat(&m, msg, &k_sep, detail, DSC_END);
    else
        str$copy_dx(&m, msg);
    plat_log(level, &m);
    if (level == LOG_INFO) win_event(LOG_INFO, &m);
    str$free1_dx(&m);
}

/* Old job directories hold documents of users: whatever a crash left
 * behind is removed before the first request. */
static void clean_jobs(const config *c)
{
    static const $DESCRIPTOR(k_jobs, "\\jobs");
    $DESCRIPTOR_D(j);
    if ($VMS_STATUS_SUCCESS(str$concat(&j, &c->data_dir, &k_jobs, DSC_END))) {
        plat_remove_tree(&j);
        plat_mkdir(&j);
    }
    str$free1_dx(&j);
}

/* called every few seconds while the request threads are waited for: the
 * Service Control Manager takes a service that stays in STOP_PENDING
 * without a new checkpoint for hung */
static void stop_tick(void)
{
    report(SERVICE_STOP_PENDING, 0, 30000);
}

/* the result of a self-test as <data>\logs\selftest.txt, for "wopisvc
 * selftest": the lines about the fonts that go before every test (which
 * of Windows' the session has, which are the server's own, which names
 * are drawn with other fonts, which fonts a worker ends up with), then
 * the test's two. A line that is empty is
 * left out. Written under another name and then renamed, so the command
 * never reads half a file. Best effort: the log has all of it as well. */
static void selftest_file(const struct dsc$descriptor *const *lines, unsigned n, int passed)
{
    static const $DESCRIPTOR(k_head, WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL "\r\n");
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const $DESCRIPTOR(k_passed, SELFTEST_PASSED "\r\n");
    static const $DESCRIPTOR(k_failed, "result: FAILED\r\n");
    static const $DESCRIPTOR(k_tmp, "\\logs\\selftest.tmp");
    static const $DESCRIPTOR(k_final, SELFTEST_FILE);
    $DESCRIPTOR_D(text);
    $DESCRIPTOR_D(tmp);
    $DESCRIPTOR_D(final);
    $DESCRIPTOR_D(wtmp);
    $DESCRIPTOR_D(wfinal);
    unsigned i;
    int ok = $VMS_STATUS_SUCCESS(str$copy_dx(&text, &k_head));
    /* as in the log: what the worker and LibreOffice said is in these
     * lines, and the names of font files, and each stays one line of
     * printable text (the command shows the file on an administrator's
     * console) */
    for (i = 0; ok && i < n; i++) {
        $DESCRIPTOR_D(one);
        if (lines[i]->dsc$w_length)
            ok = $VMS_STATUS_SUCCESS(log_clean(&one, lines[i], LOG_LINE_MAX)) &&
                 $VMS_STATUS_SUCCESS(str$concat(&text, &text, &one, &k_crlf, DSC_END));
        str$free1_dx(&one);
    }
    if (ok && $VMS_STATUS_SUCCESS(str$append(&text, passed ? &k_passed : &k_failed)) &&
        $VMS_STATUS_SUCCESS(str$concat(&tmp, &g_cfg.data_dir, &k_tmp, DSC_END)) &&
        $VMS_STATUS_SUCCESS(str$concat(&final, &g_cfg.data_dir, &k_final, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_to_w(&wtmp, &tmp)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wfinal, &final))) {
        /* plat_write_file creates a file and never writes into one that
         * exists: what an interrupted run left behind has to go first */
        DeleteFileW(W(&wtmp));
        if (plat_write_file(&tmp, text.dsc$a_pointer, text.dsc$w_length))
            MoveFileExW(W(&wtmp), W(&wfinal), MOVEFILE_REPLACE_EXISTING);
    }
    str$free1_dx(&text);
    str$free1_dx(&tmp);
    str$free1_dx(&final);
    str$free1_dx(&wtmp);
    str$free1_dx(&wfinal);
}

static void selftest_once(void)
{
    $DESCRIPTOR_D(conv);
    $DESCRIPTOR_D(net);
    $DESCRIPTOR_D(fonts);       /* which fonts of Windows the session has    */
    $DESCRIPTOR_D(own);         /* which font files are the server's own     */
    $DESCRIPTOR_D(alias);       /* which names are drawn with other fonts    */
    $DESCRIPTOR_D(has);         /* which fonts a worker ends up with         */
    const struct dsc$descriptor *lines[SELFTEST_LINES];
    int fw, ok;
    /* Before the test, so that it and the documents after it find them:
     * the fonts that were installed for all users since Windows started -
     * or since this last ran, which makes "wopisvc selftest" the way to
     * give a running service a font without stopping it
     * (setup_fonts_session). In this thread and not before the service
     * reports that it runs: loading a font that is new takes a moment,
     * and nobody is to wait for that. */
    setup_fonts_session(&fonts);
    if (fonts.dsc$w_length && !plat_stopping()) plat_log(LOG_INFO, &fonts);
    /* and the other way a worker gets fonts, which asks nothing of
     * Windows: the font files the server keeps and hands to each (app.c,
     * "the fonts the server keeps for its documents") */
    app_fonts(&g_cfg, &own);
    if (own.dsc$w_length && !plat_stopping()) plat_log(LOG_INFO, &own);
    app_font_aliases(&g_cfg, &alias);
    if (alias.dsc$w_length && !plat_stopping()) plat_log(LOG_INFO, &alias);
    ok = app_selftest(&g_cfg, &conv, &has);
    /* A stop ends the test conversion like every other one. That is not a
     * finding: nothing is reported, and the file keeps the last result. */
    if (plat_stopping()) goto done;
    /* what came of both: the fonts a worker has, counted, with their
     * names in a file of their own - before the verdict */
    if (has.dsc$w_length) plat_log(LOG_INFO, &has);
    /* passed: one line in the log and the Event Log - after an upgrade
     * this is the entry that says the new build works; failed: an error
     * in both (plat_log sends errors to the Event Log) */
    if (ok) event_msg(LOG_INFO, &conv, NULL);
    else plat_log(LOG_ERROR, &conv);
    /* The network block. While Windows is starting, the firewall service
     * may not answer yet although all is well; "cannot tell" is therefore
     * asked a second time half a minute later before it is reported. */
    fw = setup_fw_check(&g_cfg.worker_path, &net);
    if (fw < 0 && WaitForSingleObject(g_stop, 30000) == WAIT_TIMEOUT)
        fw = setup_fw_check(&g_cfg.worker_path, &net);
    if (plat_stopping()) goto done;
    plat_log(fw > 0 ? LOG_INFO : fw == 0 ? LOG_ERROR : LOG_WARN, &net);
    lines[0] = &fonts;
    lines[1] = &own;
    lines[2] = &alias;
    lines[3] = &has;
    lines[4] = &conv;
    lines[5] = &net;
    selftest_file(lines, SELFTEST_LINES, ok && fw != 0);
done:
    str$free1_dx(&fonts);
    str$free1_dx(&own);
    str$free1_dx(&alias);
    str$free1_dx(&has);
    str$free1_dx(&conv);
    str$free1_dx(&net);
}

/* runs the self-test whenever g_selftest_ev is set - it is created set,
 * so once at start - until the service stops. A thread of its own: the
 * test takes as long as a conversion, and a server whose LibreOffice
 * hangs still has to answer the Service Control Manager and its clients. */
static DWORD WINAPI selftest_main(LPVOID arg)
{
    HANDLE ev[2];
    (void) arg;
    /* the stop event first: when both are set, stopping wins */
    ev[0] = g_stop;
    ev[1] = g_selftest_ev;
    while (WaitForMultipleObjects(2, ev, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) selftest_once();
    return 0;
}

/* shared by service and console mode; returns 0 when stopped cleanly */
static DWORD run_server(int service)
{
    static const $DESCRIPTOR(m_config, "configuration error");
    static const $DESCRIPTOR(m_keys, "proof keys");
    static const $DESCRIPTOR(m_client, "HTTP client");
    static const $DESCRIPTOR(m_start, "start");
    static const $DESCRIPTOR(m_listener, "HTTP listener");
    /* with version and commit: the Event Log and the log file then say which
     * build has been running since when - the question after every upgrade */
    static const $DESCRIPTOR(m_started, WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL " started, discovery at");
    static const $DESCRIPTOR(m_stopping, "Open Office Online Server stopping");
    static const $DESCRIPTOR(m_running, "running - press Ctrl+C to stop\r\n");
    static const $DESCRIPTOR(m_hung, "request threads did not end within 150 seconds of the stop; the service "
                                     "leaves without them. Job directories that remain are removed at the next "
                                     "start");
    static const $DESCRIPTOR(k_crlf, "\r\n");
    $DESCRIPTOR_D(err);
    DWORD rc = 0;


    config_init(&g_cfg);
    if (!win_load_config(&g_cfg, &err) || !config_finish(&g_cfg, &err)) {
        event_msg(LOG_ERROR, &m_config, &err);
        rc = 2;
        goto out;
    }
    win_log_open(&g_cfg.data_dir);
    clean_jobs(&g_cfg);
    /* before any worker exists: no worker may open this process
     * (sandbox.c). The service runs without it as well - it is one of
     * several layers - so a failure is a warning, not the end. */
    if (!sandbox_protect_self(&err)) {
        plat_log(LOG_WARN, &err);
        str$free1_dx(&err);
    }
    /* a worker with restricting SIDs or at low integrity has to be able
     * to use the window station and desktop it is started on; without
     * either restriction they are left as Windows made them */
    if (g_cfg.sandbox_sids || g_cfg.sandbox_lowil) sandbox_prepare_desktop(&g_cfg);
    if (!proofkeys_load(&err)) { event_msg(LOG_ERROR, &m_keys, &err); rc = 3; goto out; }
    if (!httpclient_start(&err)) { event_msg(LOG_ERROR, &m_client, &err); rc = 4; goto out; }
    if (!app_start(&g_cfg, &err)) { event_msg(LOG_ERROR, &m_start, &err); rc = 5; goto out; }
    if (!httpsys_start(&g_cfg, &err)) { event_msg(LOG_ERROR, &m_listener, &err); rc = 6; goto out; }

    if (service) report(SERVICE_RUNNING, 0, 0);
    event_msg(LOG_INFO, &m_started, &g_cfg.ext.origin);
    if (!service) out_dsc(&m_running);
    /* the self-test: once now, and whenever "wopisvc selftest" asks. The
     * service is already running and serving - a failed test is reported,
     * it does not stop a server that may only be missing its LibreOffice */
    g_selftest_ev = CreateEventW(NULL, FALSE, TRUE, NULL);
    if (g_selftest_ev) g_selftest_thread = CreateThread(NULL, 0, selftest_main, NULL, 0, NULL);
    /* wake once a minute: a rendered document must not stay on disk
     * longer than its session, even when no request comes in */
    while (WaitForSingleObject(g_stop, 60000) == WAIT_TIMEOUT) app_tick();
    if (service) report(SERVICE_STOP_PENDING, 0, 30000);
    event_msg(LOG_INFO, &m_stopping, NULL);
out:
    /* also when the start failed half way: whatever already waits for a
     * worker or a host gives up (plat_stopping) */
    SetEvent(g_stop);
    if (g_selftest_thread) {
        /* its conversion has just been ended by the stop event */
        while (WaitForSingleObject(g_selftest_thread, 2000) == WAIT_TIMEOUT) stop_tick();
        CloseHandle(g_selftest_thread);
        g_selftest_thread = NULL;
    }
    if (g_selftest_ev) CloseHandle(g_selftest_ev);
    g_selftest_ev = NULL;
    if (!httpsys_stop(stop_tick, STOP_LIMIT_MS)) {
        /* Threads are still inside requests. Freeing the sessions, the
         * configuration and the HTTP client under them would crash the
         * service in the middle of its stop; ending the process does what
         * is needed - the job objects close, which ends every worker. The
         * documents on disk are removed here and again at the next start. */
        plat_log(LOG_ERROR, &m_hung);
        clean_jobs(&g_cfg);
        win_log_close();
        str$free1_dx(&err);
        /* the stop itself was asked for and happens: no error code for the
         * Service Control Manager, which would count it as a failure of
         * the service - what went wrong is in the log */
        return rc;
    }
    app_stop();              /* removes the job directories of all sessions */
    httpclient_stop();
    proofkeys_unload();
    if (rc && !service) {
        out_dsc(&err);
        out_dsc(&k_crlf);
    }
    win_log_close();
    str$free1_dx(&err);
    config_free(&g_cfg);
    return rc;
}

static DWORD WINAPI ctrl(DWORD code, DWORD type, LPVOID data, LPVOID ctx)
{
    (void) type; (void) data; (void) ctx;
    switch (code) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_PRESHUTDOWN:
    case SERVICE_CONTROL_SHUTDOWN:
        report(SERVICE_STOP_PENDING, 0, 30000);
        SetEvent(g_stop);
        return NO_ERROR;
    case SELFTEST_CONTROL:
        /* "wopisvc selftest": the thread does the work, this handler must
         * return at once */
        if (g_selftest_ev) SetEvent(g_selftest_ev);
        return NO_ERROR;
    case SERVICE_CONTROL_PARAMCHANGE: {
        /* sent by "wopisvc rotate-proof-keys": reopen the keys and
         * republish discovery, without a restart */
        static const $DESCRIPTOR(m_reloaded, "proof keys reloaded");
        static const $DESCRIPTOR(m_failed, "proof key reload failed");
        $DESCRIPTOR_D(err);
        if (proofkeys_load(&err) && app_reload_keys())
            event_msg(LOG_INFO, &m_reloaded, NULL);
        else
            event_msg(LOG_ERROR, &m_failed, &err);
        str$free1_dx(&err);
        return NO_ERROR;
    }
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static void WINAPI svc_main(DWORD argc, LPWSTR *argv)
{
    DWORD rc;
    (void) argc; (void) argv;
    g_ssh = RegisterServiceCtrlHandlerExW(W(&w_svc_name), ctrl, NULL);
    if (!g_ssh) return;
    report(SERVICE_START_PENDING, 0, 30000);
    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    rc = g_stop ? run_server(1) : 1;
    report(SERVICE_STOPPED, rc, 0);
}

static BOOL WINAPI on_ctrl_c(DWORD type)
{
    (void) type;
    SetEvent(g_stop);
    return TRUE;
}

/* a command-line word (UTF-16 from wmain) equal to an ASCII constant */
static int arg_is(const wchar_t *a, const struct dsc$descriptor *k)
{
    $DESCRIPTOR_D(u);
    int r = $VMS_STATUS_SUCCESS(dsc_from_w(&u, a, -1)) && str$compare_eql(&u, k) == 0;
    str$free1_dx(&u);
    return r;
}

static void usage(void)
{
    static const $DESCRIPTOR(m_usage,
        "usage: wopisvc console | install [--external-url=URL] [--internal-url=URL|none]\r\n"
        "               [--allowed-hosts=LIST] [--cert=THUMBPRINT] [--port=N]\r\n"
        "               [--viewer-hosts=LIST|none] [--viewer-http=0|1] |\r\n"
        "               uninstall [--purge] | start | rotate-proof-keys | status |\r\n"
        "               selftest\r\n"
        "install without options: a first installation uses https://<DNS name of\r\n"
        "this computer>, its DNS domain as allowed hosts, port 443 and a self-signed\r\n"
        "certificate it makes; a later one keeps what is set.\r\n");
    out_dsc(&m_usage);
}

int wmain(int argc, wchar_t **argv)
{
    static const $DESCRIPTOR(c_console, "console");
    static const $DESCRIPTOR(c_install, "install");
    static const $DESCRIPTOR(c_uninstall, "uninstall");
    static const $DESCRIPTOR(c_purge, "--purge");
    static const $DESCRIPTOR(c_start, "start");
    static const $DESCRIPTOR(c_rotate, "rotate-proof-keys");
    static const $DESCRIPTOR(c_status, "status");
    static const $DESCRIPTOR(c_selftest, "selftest");
    if (argc < 2) {
        SERVICE_TABLE_ENTRYW t[2];
        t[0].lpServiceName = WBUF(&w_svc_name);
        t[0].lpServiceProc = svc_main;
        t[1].lpServiceName = NULL;
        t[1].lpServiceProc = NULL;
        if (StartServiceCtrlDispatcherW(t)) return 0;
        /* not started by the SCM: someone ran the program by hand */
        usage();
        return 1;
    }
    if (arg_is(argv[1], &c_console)) {
        g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        SetConsoleCtrlHandler(on_ctrl_c, TRUE);
        return (int) run_server(0);
    }
    if (arg_is(argv[1], &c_install)) return setup_install(argc - 2, argv + 2);
    if (arg_is(argv[1], &c_uninstall)) return setup_uninstall(argc > 2 && arg_is(argv[2], &c_purge));
    if (arg_is(argv[1], &c_start)) return setup_start();
    if (arg_is(argv[1], &c_rotate)) return setup_rotate();
    if (arg_is(argv[1], &c_status)) return setup_status();
    if (arg_is(argv[1], &c_selftest)) return setup_selftest();
    usage();
    return 1;
}
