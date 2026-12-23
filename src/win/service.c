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

/*
* Function: win_stop_event
*
* Description: The event behind plat_stopping() (plat.h): signalled from the
*              moment the service is told to stop, and never reset. Everything
*              a request thread can wait for long looks at it - a running
*              conversion, a reply of an edit worker, a download - and gives
*              up, so the request threads come back and the service can stop in
*              order, without freeing what a request still uses (httpsys_stop).
*              For a wait on several objects; NULL in the setup commands, which
*              have nothing to stop.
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
HANDLE win_stop_event(void)
{
    return g_stop;
}

/*
* Function: plat_stopping
*
* Description: 1 from the moment the service has been told to stop. Waits of
*              the platform layer end then (a conversion is given up, a
*              download broken off); the core asks where it would otherwise
*              begin something long that nobody will wait for.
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
int plat_stopping(void)
{
    return g_stop && WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0;
}

/*
* Function: report
*
* Description: Tells the service control manager the service's state, with
*              exit_code as the service's own exit code (0: none) and
*              wait_hint. The controls the service takes - stop, pre-shutdown,
*              parameter change - are offered only while it runs; the
*              checkpoint counts up while it starts or stops.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       state      DWORD     -               IN
*       exit_code  DWORD     -               IN
*       wait_hint  DWORD     -               IN
*
* Side effects: Changes g_ss.
*               Changes services or the service status (SetServiceStatus).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: event_msg
*
* Description: message [": " detail] to the log; start and stop also to the
*              Event Log (a log text: STR$ statuses not checked, see dsc.h)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       msg        dsc$descriptor *  const           IN
*       detail     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg or
*               detail are not a valid descriptor.
*               Through plat_log, win_event: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void event_msg(int level, const struct dsc$descriptor *msg, const struct dsc$descriptor *detail)
{
    DSC_IN(msg);
    DSC_IN_OPT(detail);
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

/*
* Function: clean_jobs
*
* Description: Old job directories hold documents of users: whatever a crash
*              left behind is removed before the first request.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through plat_mkdir, plat_remove_tree: changes w_nul; creates,
*               moves or deletes files and directories.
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
static void clean_jobs(const config *c)
{
    BLK_IN(c, config);
    static const $DESCRIPTOR(k_jobs, "\\jobs");
    $DESCRIPTOR_D(j);
    if ($VMS_STATUS_SUCCESS(str$concat(&j, &c->data_dir, &k_jobs, DSC_END))) {
        plat_remove_tree(&j);
        plat_mkdir(&j);
    }
    str$free1_dx(&j);
}

/*
* Function: stop_tick
*
* Description: called every few seconds while the request threads are waited
*              for: the Service Control Manager takes a service that stays in
*              STOP_PENDING without a new checkpoint for hung
*
* Parameters:
*
*       None
*
* Side effects: Through report: changes g_ss; changes services or the service
*               status.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void stop_tick(void)
{
    report(SERVICE_STOP_PENDING, 0, 30000);
}

/*
* Function: selftest_file
*
* Description: the result of a self-test as <data>\logs\selftest.txt, for
*              "wopisvc selftest": the lines about the fonts that go before
*              every test (which of Windows' the session has, which are the
*              server's own, which names are drawn with other fonts, which
*              fonts a worker ends up with), then the test's two. A line that
*              is empty is left out. Written under another name and then
*              renamed, so the command never reads half a file. Best effort:
*              the log has all of it as well. lines: an array descriptor of
*              descriptor addresses, one a line.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       lines      dsc$descriptor_a *  const           IN
*       passed     int                 -               IN
*
* Side effects: Creates, moves or deletes files and directories (DeleteFileW,
*               MoveFileExW).
*               Through plat_write_text: writes files, pipes or devices; opens
*               or creates files.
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
static void selftest_file(const struct dsc$descriptor_a *lines, int passed)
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
    const struct dsc$descriptor *line;
    size_t i, n = arr_count(lines);
    int ok = $VMS_STATUS_SUCCESS(str$copy_dx(&text, &k_head));
    /* as in the log: what the worker and LibreOffice said is in these
     * lines, and the names of font files, and each stays one line of
     * printable text (the command shows the file on an administrator's
     * console) */
    for (i = 0; ok && i < n; i++) {
        $DESCRIPTOR_D(one);
        line = (const struct dsc$descriptor *) arr_ptr(lines, i);
        if (line->dsc$w_length)
            ok = $VMS_STATUS_SUCCESS(log_clean(&one, line, LOG_LINE_MAX)) &&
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
        if (plat_write_text(&tmp, &text))
            MoveFileExW(W(&wtmp), W(&wfinal), MOVEFILE_REPLACE_EXISTING);
    }
    str$free1_dx(&text);
    str$free1_dx(&tmp);
    str$free1_dx(&final);
    str$free1_dx(&wtmp);
    str$free1_dx(&wfinal);
}

/*
* Function: selftest_once
*
* Description: One self-test of the running service: makes the fonts installed
*              since the last run available, converts the test documents with
*              LibreOffice, counts the fonts a worker has, checks the network
*              block of the workers, and writes the result to its file, the log
*              and (passed or failed) the Event Log. A stop that ends the
*              conversion is not reported as a finding.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       installed  buf *     -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if installed is
*               not a valid buf.
*               Through app_fonts, app_selftest, app_webfonts, event_msg,
*               plat_log, selftest_file: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_one_fonts_set, g_rnd_ask_at, g_rnd_from, g_rnd_mtx
*               and 10 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; changes security settings
*               of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       The first run of a start makes the web fonts (app_webfonts)
*
* Copyright: (C) Bruli, 2026
*
*/
static void selftest_once(buf *installed)
{
    BLK_IN_OPT(installed, buf);
    $DESCRIPTOR_D(conv);
    $DESCRIPTOR_D(net);
    $DESCRIPTOR_D(fonts);       /* which fonts of Windows the session has    */
    $DESCRIPTOR_D(own);         /* which font files are the server's own     */
    $DESCRIPTOR_D(alias);       /* which names are drawn with other fonts    */
    $DESCRIPTOR_D(has);         /* which fonts a worker ends up with         */
    $DESCRIPTOR_D(web);         /* which fonts the pages of OneNote get      */
    const struct dsc$descriptor *lines_[SELFTEST_LINES];
    struct dsc$descriptor_a lines;     /* the lines of the file, in order */
    int fw, ok;
    /* Before the test, so that it and the documents after it find them:
     * the fonts that were installed for all users since Windows started -
     * or since this last ran, which makes "wopisvc selftest" the way to
     * give a running service a font without stopping it
     * (setup_fonts_session). In this thread and not before the service
     * reports that it runs: loading a font that is new takes a moment,
     * and nobody is to wait for that. */
    setup_fonts_session(&fonts, installed);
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
    /* The first run of a start: the copies of the server's fonts that the
     * pages of OneNote views are given (app.c, "web fonts"), made from the
     * font files that were loaded above. After the verdict, which nobody
     * is to wait for longer than the test takes, and before the look at
     * the firewall, which can take half a minute while Windows starts. */
    if (installed) {
        app_webfonts(&g_cfg, &installed->d, &web);
        if (web.dsc$w_length && !plat_stopping()) plat_log(LOG_INFO, &web);
    }
    /* The network block. While Windows is starting, the firewall service
     * may not answer yet although all is well; "cannot tell" is therefore
     * asked a second time half a minute later before it is reported. */
    fw = setup_fw_check(&g_cfg.worker_path, &net);
    if (fw < 0 && WaitForSingleObject(g_stop, 30000) == WAIT_TIMEOUT)
        fw = setup_fw_check(&g_cfg.worker_path, &net);
    if (plat_stopping()) goto done;
    plat_log(fw > 0 ? LOG_INFO : fw == 0 ? LOG_ERROR : LOG_WARN, &net);
    ARR_OF(lines, lines_);
    arr_set_ptr(&lines, 0, &fonts);
    arr_set_ptr(&lines, 1, &own);
    arr_set_ptr(&lines, 2, &alias);
    arr_set_ptr(&lines, 3, &has);
    arr_set_ptr(&lines, 4, &conv);
    arr_set_ptr(&lines, 5, &net);
    selftest_file(&lines, ok && fw != 0);
done:
    str$free1_dx(&fonts);
    str$free1_dx(&own);
    str$free1_dx(&alias);
    str$free1_dx(&has);
    str$free1_dx(&web);
    str$free1_dx(&conv);
    str$free1_dx(&net);
}

/*
* Function: selftest_main
*
* Description: runs the self-test whenever g_selftest_ev is set - it is created
*              set, so once at start - until the service stops. A thread of its
*              own: the test takes as long as a conversion, and a server whose
*              LibreOffice hangs still has to answer the Service Control
*              Manager and its clients.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       arg        LPVOID    -               IN
*
* Side effects: Through selftest_once: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_one_fonts_set, g_rnd_ask_at, g_rnd_from, g_rnd_mtx
*               and 10 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; starts,
*               ends or controls processes and jobs; changes security settings
*               of objects; writes the Event Log; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       Hands the first run a list for the font files it loads (web fonts)
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD WINAPI selftest_main(LPVOID arg)
{
    HANDLE ev_[2];
    struct dsc$descriptor_a ev;        /* what is waited for, by place */
    buf installed;                     /* the font files of the first run  */
    int first = 1;
    (void) arg;
    /* the stop event first: when both are set, stopping wins */
    ARR_OF(ev, ev_);
    arr_set_ptr(&ev, 0, g_stop);
    arr_set_ptr(&ev, 1, g_selftest_ev);
    /* the first run also makes the web fonts, from the font files it
     * loads into the session; their paths are needed for that run alone */
    buf_init(&installed, 0, 0);
    while (WaitForMultipleObjects(2, ev_, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        selftest_once(first ? &installed : NULL);
        if (first) buf_free(&installed);
        first = 0;
    }
    if (first) buf_free(&installed);
    return 0;
}

/*
* Function: run_server
*
* Description: shared by service and console mode; returns 0 when stopped
*              cleanly
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       service    int       -               IN
*
* Side effects: Changes g_cfg, g_selftest_ev and g_selftest_thread.
*               Starts threads (CreateThread).
*               Signals events or other threads (SetEvent).
*               Through app_start, app_stop, app_tick, clean_jobs,
*               config_finish, event_msg and 17 more: changes dsc_nul,
*               g_anon_max, g_data_, g_disc, g_disc_mtx, g_docs_mtx,
*               g_docs_ready, g_edit_busy and 66 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; starts, ends or controls processes and jobs;
*               changes services or the service status; changes the HTTP.sys
*               configuration; changes security settings of objects; writes the
*               Event Log; changes the console, the desktop or windows; loads
*               libraries into the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD run_server(int service)
{
    static const $DESCRIPTOR(m_config, "configuration error");
    static const $DESCRIPTOR(m_keys, "proof keys");
    static const $DESCRIPTOR(m_client, "HTTP client");
    static const $DESCRIPTOR(m_start, "start");
    static const $DESCRIPTOR(m_listener, "HTTP listener");
    static const $DESCRIPTOR(m_farm, "farm");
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
    win_log_open(&g_cfg.data_dir, &g_cfg.log_dir);
    win_log_cleanup();   /* prune logs that aged out while the service was stopped */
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
    /* a server that is a node of a farm serves only as one: its node
     * starts before the listener does (winfarm.c) */
    if (!farm_service_start(&err)) { event_msg(LOG_ERROR, &m_farm, &err); rc = 7; goto out; }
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
    farm_service_stop();     /* the node leaves the farm's circuits */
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

/*
* Function: ctrl
*
* Description: The service's control handler: stop, pre-shutdown and shutdown
*              report STOP_PENDING and signal the stop event; the self-test
*              control wakes the self-test thread; a parameter change ("wopisvc
*              rotate-proof-keys") reopens the proof keys and republishes
*              discovery; interrogate answers. Returns at once; other controls
*              are not implemented.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       code       DWORD     -               IN
*       type       DWORD     -               IN
*       data       LPVOID    -               IN
*       ctx        LPVOID    -               IN
*
* Side effects: Signals events or other threads (SetEvent).
*               Through app_reload_keys, event_msg, proofkeys_load, report:
*               changes g_disc, g_disc_mtx, g_evsrc, g_key_cur, g_key_old,
*               g_logdate, g_logfile, g_prov and 2 more; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; changes services or the service status;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: svc_main
*
* Description: What the service control manager calls. The control handler is
*              registered first - without it no status can be reported - and
*              "start pending" is reported before anything slow, so the manager
*              does not give up on a service that is still reading its
*              configuration. The stop event is manual-reset: every waiter must
*              see it, not just the first.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       argc       DWORD     -               IN
*       argv       LPWSTR *  -               IN/OUT
*
* Side effects: Changes g_ssh and g_stop.
*               Changes services or the service status
*               (RegisterServiceCtrlHandlerExW).
*               Through report, run_server: changes dsc_nul, g_anon_max, g_cfg,
*               g_data_, g_disc, g_disc_mtx, g_docs_mtx, g_docs_ready and 69
*               more; writes files, pipes or devices; creates, moves or deletes
*               files and directories; opens or creates files; starts, ends or
*               controls processes and jobs; starts threads; changes the
*               HTTP.sys configuration; changes security settings of objects;
*               writes the Event Log; changes the console, the desktop or
*               windows; signals events or other threads; loads libraries into
*               the process; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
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

/*
* Function: on_ctrl_c
*
* Description: Ctrl+C and the other console events of "wopisvc console": signal
*              the stop event, as a service stop does, and say the event is
*              handled.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       DWORD     -               IN
*
* Side effects: Signals events or other threads (SetEvent).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static BOOL WINAPI on_ctrl_c(DWORD type)
{
    (void) type;
    SetEvent(g_stop);
    return TRUE;
}

/*
* Function: arg_is
*
* Description: a command-line word (UTF-16 from wmain) equal to an ASCII
*              constant
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          wchar_t *         const           IN
*       k          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if k is not a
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
static int arg_is(const wchar_t *a, const struct dsc$descriptor *k)
{
    DSC_IN(k);
    $DESCRIPTOR_D(u);
    int r = $VMS_STATUS_SUCCESS(dsc_from_w(&u, a, -1)) && str$compare_eql(&u, k) == 0;
    str$free1_dx(&u);
    return r;
}

/*
* Function: usage
*
* Description: shown for a command line that is not understood
*
* Parameters:
*
*       None
*
* Side effects: Through out_dsc: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void usage(void)
{
    static const $DESCRIPTOR(m_usage,
        "usage: wopisvc console | install [--external-url=URL] [--internal-url=URL|none]\r\n"
        "               [--allowed-hosts=LIST] [--cert=THUMBPRINT] [--port=N]\r\n"
        "               [--viewer-hosts=LIST|none] [--viewer-http=0|1] |\r\n"
        "               uninstall [--purge] | start | rotate-proof-keys | status |\r\n"
        "               selftest | farm create|join|leave|show ...\r\n"
        "install without options: a first installation uses https://<DNS name of\r\n"
        "this computer>, its DNS domain as allowed hosts, port 443 and a self-signed\r\n"
        "certificate it makes; a later one keeps what is set.\r\n");
    out_dsc(&m_usage);
}

/*
* Function: wmain
*
* Description: The program's entry. Without arguments it runs as the service
*              (the SCM's dispatcher; 1 if not started by the SCM); "console"
*              runs the server in the console; install, uninstall [--purge],
*              start, rotate-proof-keys, status, selftest and farm are the
*              setup commands (setup.c). The exit code is the command's; 1 for
*              an unknown command.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       argc       int         -               IN
*       argv       wchar_t **  -               IN/OUT
*
* Side effects: Changes g_stop and w_svc_name.
*               Changes services or the service status
*               (StartServiceCtrlDispatcherW).
*               Changes the console, the desktop or windows
*               (SetConsoleCtrlHandler).
*               Through run_server, setup_farm, setup_install, setup_rotate,
*               setup_selftest, setup_start and 3 more: changes buf, dsc_nul,
*               g_anon_max, g_cfg, g_data_, g_disc, g_disc_mtx, g_docs_mtx and
*               71 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; changes
*               the registry; starts, ends or controls processes and jobs;
*               starts threads; changes the HTTP.sys configuration; changes
*               certificate stores or keys; changes security settings of
*               objects; writes the Event Log; signals events or other threads;
*               changes the firewall; loads libraries into the process; may end
*               the process.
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
    static const $DESCRIPTOR(c_farm, "farm");
    /* a segmentation fault anywhere in the program is reported with its
     * stack (in the log once it is open), then ends the process as ever */
    struct dsc$descriptor_a args, rest;    /* the words of the command line; those after the command */
    const wchar_t *cmd;
    dsc_fault_init();
    /* the words as the system hands them over, as a table: argc of them */
    arr_view(&args, argv, sizeof(wchar_t *), argc > 0 ? (size_t) argc : 0u);
    if (argc < 2) {
        SERVICE_TABLE_ENTRYW t_[2];
        struct dsc$descriptor_a t;     /* the table of services: this one, then the end */
        SERVICE_TABLE_ENTRYW *svc;
        mem_fill(t_, 0, sizeof t_);    /* the second entry, all NULL, ends it */
        ARR_OF(t, t_);
        svc = (SERVICE_TABLE_ENTRYW *) arr_ref(&t, 0, sizeof(SERVICE_TABLE_ENTRYW));
        svc->lpServiceName = WBUF(&w_svc_name);
        svc->lpServiceProc = svc_main;
        if (StartServiceCtrlDispatcherW(t_)) return 0;
        /* not started by the SCM: someone ran the program by hand */
        usage();
        return 1;
    }
    cmd = (const wchar_t *) arr_ptr(&args, 1);
    arr_tail(&rest, &args, 2);
    if (arg_is(cmd, &c_console)) {
        g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        SetConsoleCtrlHandler(on_ctrl_c, TRUE);
        return (int) run_server(0);
    }
    if (arg_is(cmd, &c_install)) return setup_install(&rest);
    if (arg_is(cmd, &c_uninstall))
        return setup_uninstall(argc > 2 && arg_is((const wchar_t *) arr_ptr(&args, 2), &c_purge));
    if (arg_is(cmd, &c_start)) return setup_start();
    if (arg_is(cmd, &c_rotate)) return setup_rotate();
    if (arg_is(cmd, &c_status)) return setup_status();
    if (arg_is(cmd, &c_selftest)) return setup_selftest();
    if (arg_is(cmd, &c_farm)) return setup_farm(&rest);
    usage();
    return 1;
}
