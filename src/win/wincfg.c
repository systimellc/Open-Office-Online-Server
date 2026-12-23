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
 * wincfg.c - configuration from HKLM\SOFTWARE\Systime\Open Office Online Server
 *
 *   ExternalUrl            REG_SZ     https://oos.contoso.com   (required)
 *   InternalUrl            REG_SZ     for the internal-https zone (optional)
 *   AllowedHosts           REG_SZ     contoso.com;fabrikam.net  (required)
 *   OnlineViewerHosts      REG_SZ     hosts Online Viewers may open documents
 *                                     from (web servers, file servers);
 *                                     empty: Online Viewers off (default)
 *   OnlineViewersAllowHttp REG_DWORD  0   documents from http:// addresses
 *   Port                   REG_DWORD  443
 *   MaxFileSizeMB          REG_DWORD  100
 *   ConversionTimeoutSec   REG_DWORD  120
 *   Threads                REG_DWORD  16
 *   MaxSessions            REG_DWORD  500
 *   SessionIdleMinutes     REG_DWORD  30
 *   WorkerMemoryMB         REG_DWORD  2048
 *   SandboxLowIntegrity    REG_DWORD  1
 *   SandboxMitigations     REG_DWORD  1
 *   SandboxRestrictedSids  REG_DWORD  1
 *   LibreOfficeProgramDir  REG_SZ     default: from LibreOffice's own
 *                                     HKLM\SOFTWARE\LibreOffice\UNO\InstallPath
 *   DataDir                REG_SZ     default: %ProgramData%\Systime\Open Office Online Server
 *   LogDirectory           REG_SZ     where the logs are kept; empty = DataDir\logs
 *   LogRetentionDays       REG_DWORD  30   days of rotated logs kept; 0 = keep forever
 *   AllowHttp              REG_DWORD  0   (tests only)
 *   AllowLoopbackHosts     REG_DWORD  0   (tests only)
 *
 * Written by "wopisvc install" (the MSI) and editable with regedit or
 * PowerShell; the service reads it at start.
 */
#include "winutil.h"
#include <shlobj.h>

/* the value names (winutil.h) */
const DESCRIPTOR_W(rv_external_url, L"ExternalUrl");
const DESCRIPTOR_W(rv_internal_url, L"InternalUrl");
const DESCRIPTOR_W(rv_allowed_hosts, L"AllowedHosts");
const DESCRIPTOR_W(rv_viewer_hosts, L"OnlineViewerHosts");
const DESCRIPTOR_W(rv_viewer_http, L"OnlineViewersAllowHttp");
const DESCRIPTOR_W(rv_port, L"Port");
const DESCRIPTOR_W(rv_max_file_mb, L"MaxFileSizeMB");
const DESCRIPTOR_W(rv_conv_timeout, L"ConversionTimeoutSec");
/* developer debug switch (1..5); not written by the installer, so it is
 * present only when a developer sets it by hand (config_finish defaults an
 * absent or out-of-range value to 3) */
const DESCRIPTOR_W(rv_logging_level, L"LoggingLevel");
/* how many days of rotated logs to keep (0 = keep forever); and where the
 * logs are kept (empty = <DataDir>\logs). Both are written by the installer. */
const DESCRIPTOR_W(rv_log_keep_days, L"LogRetentionDays");
const DESCRIPTOR_W(rv_log_dir, L"LogDirectory");
const DESCRIPTOR_W(rv_threads, L"Threads");
const DESCRIPTOR_W(rv_max_sessions, L"MaxSessions");
const DESCRIPTOR_W(rv_idle_min, L"SessionIdleMinutes");
const DESCRIPTOR_W(rv_worker_mem, L"WorkerMemoryMB");
const DESCRIPTOR_W(rv_edit_mem, L"EditWorkerMemoryMB");
const DESCRIPTOR_W(rv_lowil, L"SandboxLowIntegrity");
const DESCRIPTOR_W(rv_mitigations, L"SandboxMitigations");
const DESCRIPTOR_W(rv_sids, L"SandboxRestrictedSids");
const DESCRIPTOR_W(rv_allow_http, L"AllowHttp");
const DESCRIPTOR_W(rv_allow_loopback, L"AllowLoopbackHosts");
const DESCRIPTOR_W(rv_lo_dir, L"LibreOfficeProgramDir");
const DESCRIPTOR_W(rv_data_dir, L"DataDir");
const DESCRIPTOR_W(rv_cert_thumbprint, L"CertThumbprint");
/* the thumbprint of the certificate setup made itself (self-signed), for
 * as long as that certificate exists: the one setup renews and removes */
const DESCRIPTOR_W(rv_cert_self, L"CertSelfSigned");
const DESCRIPTOR_W(rv_cert_host, L"CertBindingHost");
const DESCRIPTOR_W(rv_cert_host_int, L"CertBindingHostInternal");
const DESCRIPTOR_W(rv_proof_current, L"ProofKeyCurrent");
const DESCRIPTOR_W(rv_start_urls, L"StartPageUrls");
const DESCRIPTOR_W(rv_editing, L"EnableEditing");
const DESCRIPTOR_W(rv_edit_timeout, L"EditTimeoutSec");
const DESCRIPTOR_W(rv_fonts_dir, L"FontsDir");
const DESCRIPTOR_W(rv_font_aliases, L"FontAliases");
/* not read any more (the farm edit lock of a shared folder, before 0.53.0):
 * named only so that install can delete a value an earlier version left */
const DESCRIPTOR_W(rv_cluster_dir, L"ClusterLockDir");
const DESCRIPTOR_W(rv_broadcast, L"EnableBroadcast");
/* announce the OneNote app in discovery (discovery.c, onenote_app); 0 unless
 * the installer is told otherwise (install --onenote=1, setup.c) */
const DESCRIPTOR_W(rv_onenote, L"EnableOneNote");
/* the OneNote view's edit action edits text (app.c, h_onenote_save); 0 unless
 * the installer is told otherwise (install --onenote-editing=1, setup.c) */
const DESCRIPTOR_W(rv_onenote_edit, L"EnableOneNoteEditing");
/* the pages of a OneNote view are given the server's fonts (app.c, "web
 * fonts"); 1 unless the value says otherwise */
const DESCRIPTOR_W(rv_one_webfonts, L"OneNoteWebFonts");
const DESCRIPTOR_W(rv_reading, L"ReadingViewDocuments");
const DESCRIPTOR_W(rv_warm, L"WarmWorkers");
const DESCRIPTOR_W(rv_warm_pct, L"WarmWorkersPercent");
const DESCRIPTOR_W(rv_lo_book_dir, L"WorkbookLibreOfficeProgramDir");
/* The entropy daemon (base/entropyd), which the package installs as a
 * service of its own beside the server. Neither service reads any of
 * these. The daemon's settings are the values of its own service's key
 * (HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters), which it
 * reads at every start; the six names here are where the installation
 * keeps those settings while there is no service to hold them - what
 * "wopisvc uninstall" saves before it removes the service, and what 1.0.1800
 * to 1.0.1820 wrote, when the settings were the service's command line.
 * "wopisvc install" takes them over into the service's key and removes
 * them here (setup.c, entd_settings, entd_keep). EntropydService: 1 where
 * this installation made the service, and may therefore change and remove
 * it. */
const DESCRIPTOR_W(rv_entd_credit, L"EntropydCredit");
const DESCRIPTOR_W(rv_entd_rdseed, L"EntropydRdseed");
const DESCRIPTOR_W(rv_entd_every, L"EntropydReseedEvery");
const DESCRIPTOR_W(rv_entd_ntp, L"EntropydNtpServer");
const DESCRIPTOR_W(rv_entd_pipe, L"EntropydPipe");
const DESCRIPTOR_W(rv_entd_logreq, L"EntropydLogRequests");
const DESCRIPTOR_W(rv_entd_service, L"EntropydService");

/*
* Function: reg_get_str
*
* Description: The value is read into a class D buffer of the size the registry
*              reports (RRF_RT_REG_SZ guarantees the terminating NUL), so the
*              API can never write past it. name NULL: the default value of the
*              key.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or out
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
int reg_get_str(HKEY k, const struct dsc$descriptor *name, struct dsc$descriptor *out)
{
    DSC_IN_OPT(name);
    DSC_IN(out);
    $DESCRIPTOR_D(w);
    DWORD sz = 0;
    int ok = 0;
    LPCWSTR wn = name ? W(name) : NULL;
    if (RegGetValueW(k, NULL, wn, RRF_RT_REG_SZ, NULL, NULL, &sz) != ERROR_SUCCESS || sz < sizeof(wchar_t))
        return 0;
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&w, sz / sizeof(wchar_t)))) return 0;
    sz = w.dsc$w_length;
    if (RegGetValueW(k, NULL, wn, RRF_RT_REG_SZ, NULL, WBUF(&w), &sz) == ERROR_SUCCESS)
        ok = $VMS_STATUS_SUCCESS(dsc_from_wd(out, &w, -1));
    str$free1_dx(&w);
    return ok;
}

/*
* Function: reg_dw
*
* Description: The DWORD value name of the registry key k into *out; *out is
*              left as it is when the value is missing or of another type.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       out        unsigned *        -               OUT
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
static void reg_dw(HKEY k, const struct dsc$descriptor *name, unsigned *out)
{
    DSC_IN(name);
    DWORD v, sz = sizeof v;
    if (RegGetValueW(k, NULL, W(name), RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS) *out = v;
}

/*
* Function: reg_flag
*
* Description: The DWORD value name of the registry key k as a flag (not 0: 1)
*              into *out; *out is left as it is when the value is missing.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       out        int *             -               IN/OUT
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
static void reg_flag(HKEY k, const struct dsc$descriptor *name, int *out)
{
    DSC_IN(name);
    unsigned v = (unsigned) *out;
    reg_dw(k, name, &v);
    *out = v != 0;
}

/*
* Function: strip_slash
*
* Description: a trailing backslash would escape the closing quote of the
*              worker's command line ("C:\dir\" is read as C:\dir"), so it is
*              removed
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if d is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The first n by STR$LEN_EXTR: the manual says what a length of 0 gives
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void strip_slash(struct dsc$descriptor *d)
{
    DSC_IN(d);
    static const int k_first = 1;              /* STR$ positions count from 1 */
    int n = d->dsc$w_length;
    while (n > 0 && (ch_at(d, (size_t) n - 1u) == '\\' || ch_at(d, (size_t) n - 1u) == '/')) n--;
    /* The first n characters. STR$LEN_EXTR copies before it stores, so
     * source and destination may be the same string. STR$LEN_EXTR and not
     * STR$LEFT, because n may be 0 (a path of slashes only): for a length
     * of 0 the OpenVMS manual says what is copied, the null string; for an
     * end position of 0 it has a status and no word about what is copied. */
    if (n != d->dsc$w_length) str$len_extr(d, d, &k_first, &n);
}

/*
* Function: win_load_config
*
* Description: registry configuration -> config (raw values); 0 + err on
*              failure
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       ClusterLockDir not read any more
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-21  Bruli       Claude       A path that could not be put together is none, not its first part
*   2026-12-23  Bruli       Claude       OneNoteWebFonts (the pages of OneNote views get the server's fonts)
*   2026-12-23  Bruli       Claude       OneNoteWebFonts is a number: 0, 1, or 2 (own fonts by their makers too)
*   2026-12-23  Bruli       Claude       OneNoteWebFonts is a switch again: one rule for every font
*
* Copyright: (C) Bruli, 2026
*
*/
int win_load_config(config *c, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(err);
    static const $DESCRIPTOR(m_key, "configuration key HKLM\\SOFTWARE\\Systime\\Open Office Online Server missing");
    static const DESCRIPTOR_W(w_lo_key, L"SOFTWARE\\LibreOffice\\UNO\\InstallPath");
    static const $DESCRIPTOR(k_data, "\\Systime\\Open Office Online Server");
    static const $DESCRIPTOR(k_worker, "lokworker.exe");
    HKEY k;
    LSTATUS rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_reg_key), 0, KEY_READ | KEY_WOW64_64KEY, &k);
    if (rc != ERROR_SUCCESS) {
        win_error(err, &m_key, (DWORD) rc);
        return 0;
    }
    reg_get_str(k, &rv_external_url, &c->external_url);
    reg_get_str(k, &rv_internal_url, &c->internal_url);
    reg_get_str(k, &rv_allowed_hosts, &c->allowed_hosts);
    reg_get_str(k, &rv_viewer_hosts, &c->viewer_hosts);
    reg_flag(k, &rv_viewer_http, &c->viewer_http);
    reg_dw(k, &rv_port, &c->port);
    reg_dw(k, &rv_max_file_mb, &c->max_file_mb);
    reg_dw(k, &rv_conv_timeout, &c->conv_timeout_s);
    reg_dw(k, &rv_logging_level, &c->logging_level);   /* 0 if absent; config_finish defaults it */
    reg_dw(k, &rv_log_keep_days, &c->log_keep_days);   /* absent keeps the config_init default (30) */
    reg_dw(k, &rv_threads, &c->threads);
    reg_dw(k, &rv_max_sessions, &c->max_sessions);
    reg_dw(k, &rv_idle_min, &c->session_idle_min);
    reg_dw(k, &rv_worker_mem, &c->worker_mem_mb);
    reg_dw(k, &rv_edit_mem, &c->edit_mem_mb);
    reg_flag(k, &rv_lowil, &c->sandbox_lowil);
    reg_flag(k, &rv_mitigations, &c->sandbox_mitigations);
    reg_flag(k, &rv_sids, &c->sandbox_sids);
    reg_flag(k, &rv_allow_http, &c->allow_http);
    reg_flag(k, &rv_allow_loopback, &c->allow_loopback);
    reg_flag(k, &rv_editing, &c->editing);
    reg_dw(k, &rv_edit_timeout, &c->edit_timeout_s);
    reg_flag(k, &rv_broadcast, &c->broadcast);
    reg_flag(k, &rv_onenote, &c->onenote);
    reg_flag(k, &rv_onenote_edit, &c->onenote_edit);
    reg_flag(k, &rv_one_webfonts, &c->one_webfonts);   /* absent keeps the config_init default (1) */
    reg_dw(k, &rv_reading, &c->reading_docs);
    reg_dw(k, &rv_warm, &c->warm_min);
    reg_dw(k, &rv_warm_pct, &c->warm_pct);
    reg_get_str(k, &rv_lo_dir, &c->lo_program_dir);
    reg_get_str(k, &rv_lo_book_dir, &c->lo_book_dir);
    reg_get_str(k, &rv_data_dir, &c->data_dir);
    reg_get_str(k, &rv_log_dir, &c->log_dir);   /* empty: win_log_open uses <data_dir>\logs */
    reg_get_str(k, &rv_fonts_dir, &c->fonts_dir);
    reg_get_str(k, &rv_font_aliases, &c->font_aliases);
    RegCloseKey(k);

    if (!c->lo_program_dir.dsc$w_length) {
        /* LibreOffice's installer records its program directory here (the
         * default value of the key) */
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_lo_key), 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
            reg_get_str(k, NULL, &c->lo_program_dir);
            RegCloseKey(k);
        }
    }
    strip_slash(&c->lo_program_dir);
    strip_slash(&c->lo_book_dir);

    if (!c->data_dir.dsc$w_length) {
        PWSTR pd = NULL;    /* COM's memory: CoTaskMemFree, also after a failure (dsc.h, "Memory") */
        /* both or none: without the second part the service would keep its
         * data in ProgramData itself; none is refused by cfg_check */
        if (SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &pd) == S_OK &&
            $VMS_STATUS_SUCCESS(dsc_from_w(&c->data_dir, pd, -1)) &&
            !$VMS_STATUS_SUCCESS(str$append(&c->data_dir, &k_data)))
            str$free1_dx(&c->data_dir);
        CoTaskMemFree(pd);
    }
    strip_slash(&c->data_dir);
    strip_slash(&c->log_dir);

    {
        /* the worker sits next to the service executable. The path is read
         * into a class D buffer; 32767 characters is the longest path
         * Windows has. A result that fills the buffer was cut off. */
        $DESCRIPTOR_D(path);
        DWORD n = 0;
        if ($VMS_STATUS_SUCCESS(dsc_get_w(&path, 32767))) n = GetModuleFileNameW(NULL, WBUF(&path), WCHARS(&path));
        if (n > 0 && n < WCHARS(&path)) {
            /* unit by unit through w_at: n is below WCHARS(&path) (tested
             * above), and w_at tests every index against the buffer */
            while (n > 0 && w_at(&path, n - 1) != L'\\') n--;
            /* the whole path or none: a folder is no program to start */
            if ($VMS_STATUS_SUCCESS(dsc_from_wd(&c->worker_path, &path, (int) n)) &&
                !$VMS_STATUS_SUCCESS(str$append(&c->worker_path, &k_worker)))
                str$free1_dx(&c->worker_path);
        }
        str$free1_dx(&path);
    }
    return 1;
}
