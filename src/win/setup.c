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
 * setup.c - install / uninstall, run by the MSI custom actions as SYSTEM
 *
 * Everything beyond copying the files is done here, not in the installer
 * package (installer/wix), in code that can check and explain what it does:
 *
 *   configuration   HKLM\SOFTWARE\Systime\Open Office Online Server (values from the MSI properties)
 *   service         OpenOfficeOnlineServer, auto start, virtual account
 *                   NT SERVICE\OpenOfficeOnlineServer, only SeChangeNotifyPrivilege,
 *                   restart on failure, depends on HTTP (HTTP.sys)
 *   data directory  %ProgramData%\Systime\Open Office Online Server with a protected ACL:
 *                   SYSTEM, Administrators, the service - nobody else
 *   Event Log       source "OpenOfficeOnlineServer" (messages from
 *                   wopisvc.exe)
 *   URL ACLs        https://+:<port>/hosting/, /oo/ and /op/ for the
 *                   service; https://<own host name>:<port>/ for the
 *                   start page (root_acls)
 *   TLS             SNI binding <ExternalUrl host>:<port> -> certificate:
 *                   the one whose thumbprint was given, or one setup
 *                   makes itself (self-signed, see selfsigned_make)
 *   firewall        inbound TCP <port> allowed; ALL outbound traffic of
 *                   lokworker.exe blocked
 *   proof keys      two CNG machine keys (proofkeys.c)
 *
 * install can be run again (repair, upgrade, new settings): each step
 * replaces what it finds. Values not given on the command line keep what
 * the registry already holds.
 *
 * An installation that is told nothing at all - msiexec /i ... /qn - still
 * ends with a server that runs: where neither the command line nor the
 * registry has a value, setup takes the computer's own DNS name for
 * ExternalUrl, its DNS domain for AllowedHosts, port 443, and makes a
 * certificate for that name. It writes what it chose into the registry and
 * into install.log, so nothing about such a server has to be guessed.
 */
#include "winutil.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "app.h"
#include "font.h"
#include "text.h"
#include "version.h"
#include "vrt$routines.h"
#include <aclapi.h>
#include <sddl.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <http.h>
#include <wincrypt.h>
#include <ncrypt.h>
#include <shlobj.h>
#include <winioctl.h>   /* FSCTL_SET_COMPRESSION, for the compressed log folder */
#define COBJMACROS
#include <netfw.h>

/* {6A0C1D5E-2F4B-4C83-9E1A-57B2D0C4F801}: our AppId in the SSL bindings,
 * so uninstall removes only a binding we made */
static const GUID g_appid = { 0x6a0c1d5e, 0x2f4b, 0x4c83, { 0x9e, 0x1a, 0x57, 0xb2, 0xd0, 0xc4, 0xf8, 0x01 } };

/* Windows Firewall COM classes (netfw.h declares, uuid.lib may not define
 * them for C); values from the Windows SDK, checked against Wine/ReactOS */
static const CLSID clsid_NetFwPolicy2 = { 0xe2b3c97f, 0x6ae1, 0x41ac, { 0x81, 0x7a, 0xf6, 0xf9, 0x21, 0x66, 0xd7, 0xdd } };
static const IID   iid_INetFwPolicy2  = { 0x98325047, 0xc671, 0x4174, { 0x8d, 0x81, 0xde, 0xfc, 0xd3, 0xf0, 0x31, 0x86 } };
static const CLSID clsid_NetFwRule    = { 0x2c5bc43e, 0x3369, 0x4c33, { 0xab, 0x0c, 0xbe, 0x94, 0x69, 0x67, 0x7a, 0xf4 } };
static const IID   iid_INetFwRule     = { 0xaf230d27, 0xbaba, 0x4e42, { 0xac, 0xed, 0xf5, 0x24, 0xf2, 0x2c, 0xfc, 0xe2 } };

/* firewall rule names and their group, as Windows Firewall shows them */
static const DESCRIPTOR_W(w_fw_in, L"Open Office Online Server (HTTPS-In)");
static const DESCRIPTOR_W(w_fw_out, L"Open Office Online Server worker (block outbound)");
static const DESCRIPTOR_W(w_fw_grp, L"Open Office Online Server");
/* the farm's circuits (wopisvc farm): TCP in on the farm port */
static const DESCRIPTOR_W(w_fw_farm, L"Open Office Online Server (farm)");
static void farm_purge(void);

/* the certificate store of the SNI binding: LocalMachine\My */
static const DESCRIPTOR_W(w_store_my, L"MY");
/* the computer's trusted roots, for a certificate setup makes itself */
static const DESCRIPTOR_W(w_store_root, L"Root");

static const $DESCRIPTOR(k_crlf, "\r\n");

/* ======================================================================== */
/* log of the setup run: %ProgramData%\Systime\Open Office Online Server\install.log, plus the
 * console when run by hand. An MSI only shows "a program did not finish
 * as expected" - the log says what and why.                                */

static HANDLE g_ilog = INVALID_HANDLE_VALUE;

/*
* Function: say
*
* Description: A line to the console and to install.log. The log is what
*              remains of an install Windows Installer ran: there the console
*              is nobody's, and "why did the install fail" is answered by this
*              file.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       m          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if m is not a
*               valid descriptor.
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
static void say(const struct dsc$descriptor *m)
{
    DSC_IN(m);
    DWORD w;
    out_dsc(m);
    out_dsc(&k_crlf);
    if (g_ilog != INVALID_HANDLE_VALUE) {
        WriteFile(g_ilog, m->dsc$a_pointer, (DWORD) m->dsc$w_length, &w, NULL);
        WriteFile(g_ilog, k_crlf.dsc$a_pointer, (DWORD) k_crlf.dsc$w_length, &w, NULL);
    }
}

/*
* Function: say2
*
* Description: message + detail (a log text: status not checked, see dsc.h)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       m          dsc$descriptor *  const           IN
*       d          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if m or d are
*               not a valid descriptor.
*               Through say: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void say2(const struct dsc$descriptor *m, const struct dsc$descriptor *d)
{
    DSC_IN(m);
    DSC_IN(d);
    $DESCRIPTOR_D(t);
    str$concat(&t, m, d, DSC_END);
    say(&t);
    str$free1_dx(&t);
}

/*
* Function: vendor_dir
*
* Description: The vendor's folder below ProgramData, %ProgramData%\Systime,
*              into out: the folder the data directory is in (data_dir). 1, or
*              0 if Windows does not say where ProgramData is.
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
*   2026-12-19  Bruli       Claude       New (the data directory's folder, made first)
*
* Copyright: (C) Bruli, 2026
*
*/
static int vendor_dir(struct dsc$descriptor *out)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_vendor, "\\Systime");
    PWSTR pd = NULL;
    int ok = SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &pd) == S_OK &&
             $VMS_STATUS_SUCCESS(dsc_from_w(out, pd, -1)) && $VMS_STATUS_SUCCESS(str$append(out, &k_vendor));
    /* the path is COM's memory, to be given back with CoTaskMemFree also
     * when the call failed; what is kept was copied into STR$ memory
     * (dsc.h, "Memory") */
    CoTaskMemFree(pd);
    return ok;
}

/*
* Function: data_dir
*
* Description: The data directory of the server, %ProgramData%\Systime\Open
*              Office Online Server, into out. 1, or 0 if Windows does not say
*              where ProgramData is.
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
*   2026-12-19  Bruli       Claude       Below vendor_dir
*
* Copyright: (C) Bruli, 2026
*
*/
static int data_dir(struct dsc$descriptor *out)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_product, "\\Open Office Online Server");
    return vendor_dir(out) && $VMS_STATUS_SUCCESS(str$append(out, &k_product));
}

/*
* Function: make_dir
*
* Description: One folder made, its parent having to exist: ERROR_SUCCESS, also
*              when the folder is there already, or Windows' error code - taken
*              at once, before any other call can change it, so that the
*              message names the real cause (make_data_dir).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Creates, moves or deletes files and directories
*               (CreateDirectoryW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (the error code kept for the message)
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD make_dir(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    $DESCRIPTOR_D(w);
    DWORD e = ERROR_NOT_ENOUGH_MEMORY;
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) {
        e = CreateDirectoryW(W(&w), NULL) ? ERROR_SUCCESS : GetLastError();
        if (e == ERROR_ALREADY_EXISTS) e = ERROR_SUCCESS;
    }
    str$free1_dx(&w);
    return e;
}

/*
* Function: make_data_dir
*
* Description: The data directory, into dir, made where it is not yet: first
*              the vendor's folder (%ProgramData%\Systime), then the server's
*              in it. A computer that has never had a program of Systime's has
*              neither, and a folder whose parent is missing cannot be made;
*              before 1.0.1390 only the second was made, so that every first
*              installation on such a computer failed - without a word of why.
*              1, or 0 with the reason in err: no ProgramData, or the folder
*              that could not be made and Windows' words for why.
*
*              The vendor's folder keeps what it inherits from ProgramData, as
*              every vendor's folder there does; the data directory gets its
*              own access control list (protect_dir).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  -               IN/OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir or err
*               are not a valid descriptor.
*               Through make_dir: creates, moves or deletes files and
*               directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a first installation on a computer without the vendor's folder)
*
* Copyright: (C) Bruli, 2026
*
*/
static int make_data_dir(struct dsc$descriptor *dir, struct dsc$descriptor *err)
{
    DSC_IN(dir);
    DSC_IN(err);
    static const $DESCRIPTOR(m_where, "cannot find the ProgramData folder: Windows does not say where it is");
    static const $DESCRIPTOR(m_make, "cannot create the folder ");
    $DESCRIPTOR_D(vendor);
    $DESCRIPTOR_D(msg);
    const struct dsc$descriptor *failed = NULL;     /* the folder that could not be made */
    DWORD e = ERROR_SUCCESS;
    if (!vendor_dir(&vendor) || !data_dir(dir)) {
        str$copy_dx(err, &m_where);
        str$free1_dx(&vendor);
        return 0;
    }
    e = make_dir(&vendor);
    if (e != ERROR_SUCCESS) failed = &vendor;
    if (!failed) {
        e = make_dir(dir);
        if (e != ERROR_SUCCESS) failed = dir;
    }
    if (failed) {
        /* a log text: status not checked (dsc.h) */
        str$concat(&msg, &m_make, failed, DSC_END);
        win_error(err, &msg, e);
    }
    str$free1_dx(&msg);
    str$free1_dx(&vendor);
    return !failed;
}

/*
* Function: ilog_open
*
* Description: install.log in the data directory, appended to: every run leaves
*              its lines, the earlier ones stay. Opened first thing in an
*              install and an uninstall, so that a refusal is in it. Failing to
*              open it is not an error - setup then only speaks to the console.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ilog.
*               Opens or creates files (CreateFileW).
*               Through make_data_dir: creates, moves or deletes files and
*               directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-19  Bruli       Claude       The folders made as the install makes them (make_data_dir)
*
* Copyright: (C) Bruli, 2026
*
*/
static void ilog_open(void)
{
    static const $DESCRIPTOR(k_log, "\\install.log");
    $DESCRIPTOR_D(p);
    $DESCRIPTOR_D(w);
    $DESCRIPTOR_D(why);
    /* the folders made as the install makes them (make_data_dir), so that
     * the first installation on a computer has its install.log too; why
     * they could not be is said by the install itself, step 3 */
    if (make_data_dir(&p, &why)) {
        if ($VMS_STATUS_SUCCESS(str$append(&p, &k_log)) && $VMS_STATUS_SUCCESS(dsc_to_w(&w, &p)))
            g_ilog = CreateFileW(W(&w), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                 NULL);
    }
    str$free1_dx(&why);
    str$free1_dx(&w);
    str$free1_dx(&p);
}

/*
* Function: ilog_close
*
* Description: Closes the install log, if it is open.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_ilog.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void ilog_close(void)
{
    if (g_ilog != INVALID_HANDLE_VALUE) CloseHandle(g_ilog);
    g_ilog = INVALID_HANDLE_VALUE;
}

/* ======================================================================== */
/* registry                                                                 */

/*
* Function: open_cfg
*
* Description: The server's configuration key in the registry (64-bit view of
*              HKLM): created if needed and opened for writing when write is
*              set, opened for reading otherwise. NULL if it cannot be opened.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       write      int       -               IN
*
* Side effects: Changes the registry (RegCreateKeyExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static HKEY open_cfg(int write)
{
    HKEY k = NULL;
    if (write)
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, W(&w_reg_key), 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL, &k,
                        NULL);
    else
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_reg_key), 0, KEY_READ | KEY_WOW64_64KEY, &k);
    return k;
}

/*
* Function: set_str_t
*
* Description: a string value (REG_SZ or REG_EXPAND_SZ) from UTF-8; the size
*              given to the registry is the descriptor's length, i.e. text and
*              NUL
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          dsc$descriptor *  const           IN
*       type       DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or v
*               are not a valid descriptor.
*               Changes the registry (RegSetValueExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_str_t(HKEY k, const struct dsc$descriptor *name, const struct dsc$descriptor *v, DWORD type)
{
    DSC_IN(name);
    DSC_IN(v);
    $DESCRIPTOR_D(w);
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, v)))
        RegSetValueExW(k, W(name), 0, type, (const BYTE *) w.dsc$a_pointer, w.dsc$w_length);
    str$free1_dx(&w);
}

/*
* Function: set_str
*
* Description: Writes the string v as the REG_SZ value name of the key k
*              (set_str_t).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name or v
*               are not a valid descriptor.
*               Through set_str_t: changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_str(HKEY k, const struct dsc$descriptor *name, const struct dsc$descriptor *v)
{
    DSC_IN(name);
    DSC_IN(v);
    set_str_t(k, name, v, REG_SZ);
}

/*
* Function: set_dw
*
* Description: Writes v as the REG_DWORD value name of the key k.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Changes the registry (RegSetValueExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void set_dw(HKEY k, const struct dsc$descriptor *name, DWORD v)
{
    DSC_IN(name);
    RegSetValueExW(k, W(name), 0, REG_DWORD, (const BYTE *) &v, sizeof v);
}

/*
* Function: dflt_dw
*
* Description: default only if the value does not exist yet: an administrator's
*              change survives a repair or an upgrade
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Through set_dw: changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void dflt_dw(HKEY k, const struct dsc$descriptor *name, DWORD v)
{
    DSC_IN(name);
    if (RegQueryValueExW(k, W(name), NULL, NULL, NULL, NULL) != ERROR_SUCCESS) set_dw(k, name, v);
}

/*
* Function: get_dw
*
* Description: The REG_DWORD value name of the key k, or dflt if it is missing
*              or of another type.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       dflt       unsigned          -               IN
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
static unsigned get_dw(HKEY k, const struct dsc$descriptor *name, unsigned dflt)
{
    DSC_IN(name);
    DWORD v, sz = sizeof v;
    return RegGetValueW(k, NULL, W(name), RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS ? v : dflt;
}

/*
* Function: num_opt
*
* Description: An optional numeric setting from the command line (0.30.670).
*              Empty means the field was left at its default, so nothing is
*              written and whatever an upgrade found stays - the same "given
*              values win, the rest stays" rule the string settings follow. A
*              value that is not digits, or above max, is rejected rather than
*              written wrong; max only guards against a typo, the service
*              clamps each setting to its own real range at startup. The bad
*              value is named in *err for one message at the call site. 1
*              unless the value was present and invalid.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          dsc$descriptor *  const           IN
*       max        uint64_t          -               IN
*       label      dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, v,
*               label or err are not a valid descriptor.
*               Through set_dw: changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int num_opt(HKEY k, const struct dsc$descriptor *name, const struct dsc$descriptor *v, uint64_t max,
                   const struct dsc$descriptor *label, struct dsc$descriptor *err)
{
    DSC_IN(name);
    DSC_IN(v);
    DSC_IN(label);
    DSC_IN(err);
    static const $DESCRIPTOR(m_num, "invalid number for ");
    static const $DESCRIPTOR(m_colon, ": ");
    uint64_t n;
    if (!v->dsc$w_length) return 1;
    if (!dsc_to_u64(v, &n) || n > max) {
        str$concat(err, &m_num, label, &m_colon, v, DSC_END);
        return 0;
    }
    set_dw(k, name, (DWORD) n);
    return 1;
}

/*
* Function: bool_opt
*
* Description: An optional 0/1 setting from a checkbox (0.30.670): empty leaves
*              it, "0" or "1" is written, anything else is a mistake worth
*              stopping for.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       v          dsc$descriptor *  const           IN
*       label      dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, v,
*               label or err are not a valid descriptor.
*               Through set_dw: changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int bool_opt(HKEY k, const struct dsc$descriptor *name, const struct dsc$descriptor *v,
                    const struct dsc$descriptor *label, struct dsc$descriptor *err)
{
    DSC_IN(name);
    DSC_IN(v);
    DSC_IN(label);
    DSC_IN(err);
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(m_bool, "expected 0 or 1 for ");
    static const $DESCRIPTOR(m_colon, ": ");
    if (!v->dsc$w_length) return 1;
    if (str$compare_eql(v, &k_zero) != 0 && str$compare_eql(v, &k_one) != 0) {
        str$concat(err, &m_bool, label, &m_colon, v, DSC_END);
        return 0;
    }
    set_dw(k, name, str$compare_eql(v, &k_one) == 0);
    return 1;
}

/* ======================================================================== */
/* command line: --name=value; a token without "--" continues the previous
 * value, separated by a blank.
 *
 * The blank-continuation looks odd next to a parser that could just read
 * one argv token per option. It is here because the installer package
 * (installer/wix/Product.wxs) passes the settings UNQUOTED:
 * --log-dir=[LOGDIR], not --log-dir="[LOGDIR]". Quotes
 * would be the obvious way to keep a value with blanks in one piece, and
 * they break on the most ordinary directory there is: the C runtime that
 * splits this program's command line reads \" as a quote that is part of
 * the value, so "D:\Logs\" loses its closing quote and takes the options
 * behind it along. Without quotes there is nothing to lose: a thumbprint
 * copied from the certificate dialog ("a9 09 50 ...") or a path with a
 * blank arrives as several argv tokens, and stitching every "--"-less
 * token onto the previous value puts it back together. The price is that a
 * run of blanks inside a value becomes one blank - nothing a setting of
 * this server depends on. A hand-typed command line may quote as usual: a
 * quoted value arrives as one token, and nothing is stitched.
 *
 * An option that comes twice has the value that came last, empty or not.
 * (Earlier builds let a second, empty one leave the first standing, for a
 * package that passed each dialog field under two property names. The first
 * of the two was a placeholder that Visual Studio's dialog template fills
 * with "1" - which is how every field left empty, and in a quiet install
 * every field, came to be installed as 1. Both are gone, and so is that
 * package: the Visual Studio setup project has been retired.)               */

typedef struct opts {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc$descriptor external_url, internal_url, allowed_hosts, cert, port, viewer_hosts, viewer_http;
    struct dsc$descriptor editing, broadcast, onenote, onenote_edit, fonts, font_aliases;
    /* from 0.30.670: the rest of the registry settings, so the installer
     * (WiX) can set every one of them from its dialogs - each is written
     * only when it is given, so a field left at its default does not
     * disturb what an upgrade found (set_str/set_dw below). */
    struct dsc$descriptor reading, lo_dir, lo_book_dir, start_urls, cert_host;
    struct dsc$descriptor max_file_mb, max_sessions, edit_mem, edit_timeout;
    struct dsc$descriptor lowil, mitigations, sids;
    struct dsc$descriptor log_dir, log_keep;   /* where logs live; days kept */
    /* from 1.0.1800: the options of the entropy daemon's service */
    struct dsc$descriptor entd_credit, entd_rdseed, entd_every, entd_ntp, entd_pipe;
    struct dsc$descriptor entd_logreq;   /* from 1.0.1830 */
} opts;
#define opts_BID BLK$K_OPTS

/*
* Function: opts_init
*
* Description: every option as an empty class D string: "not given" is the
*              empty string, which the install code tells from a value
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          opts *    -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No cluster directory
*   2026-12-12  Bruli       Claude       The control block head first (dsc.h, "control blocks")
*   2026-12-23  Bruli       Claude       The entropy daemon's options
*
* Copyright: (C) Bruli, 2026
*
*/
static void opts_init(opts *o)
{
    blk_init(&o->blk, opts_BID, sizeof *o);
    dsc_init(&o->external_url); dsc_init(&o->internal_url); dsc_init(&o->allowed_hosts); dsc_init(&o->cert);
    dsc_init(&o->port);
    dsc_init(&o->viewer_hosts); dsc_init(&o->viewer_http);
    dsc_init(&o->editing); dsc_init(&o->broadcast); dsc_init(&o->onenote); dsc_init(&o->onenote_edit);
    dsc_init(&o->fonts); dsc_init(&o->font_aliases);
    dsc_init(&o->reading); dsc_init(&o->lo_dir); dsc_init(&o->lo_book_dir); dsc_init(&o->start_urls);
    dsc_init(&o->cert_host);
    dsc_init(&o->max_file_mb); dsc_init(&o->max_sessions); dsc_init(&o->edit_mem); dsc_init(&o->edit_timeout);
    dsc_init(&o->lowil); dsc_init(&o->mitigations); dsc_init(&o->sids);
    dsc_init(&o->log_dir); dsc_init(&o->log_keep);
    dsc_init(&o->entd_credit); dsc_init(&o->entd_rdseed); dsc_init(&o->entd_every); dsc_init(&o->entd_ntp);
    dsc_init(&o->entd_pipe); dsc_init(&o->entd_logreq);
}

/*
* Function: opts_free
*
* Description: Gives back every string of the options o. The list mirrors
*              opts_init: an option added there is added here.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       o          opts *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid opts.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No cluster directory
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-23  Bruli       Claude       The entropy daemon's options
*
* Copyright: (C) Bruli, 2026
*
*/
static void opts_free(opts *o)
{
    BLK_IN(o, opts);
    str$free1_dx(&o->external_url); str$free1_dx(&o->internal_url); str$free1_dx(&o->allowed_hosts);
    str$free1_dx(&o->cert);
    str$free1_dx(&o->port); str$free1_dx(&o->viewer_hosts); str$free1_dx(&o->viewer_http);
    str$free1_dx(&o->editing); str$free1_dx(&o->broadcast); str$free1_dx(&o->onenote);
    str$free1_dx(&o->onenote_edit);
    str$free1_dx(&o->fonts); str$free1_dx(&o->font_aliases);
    str$free1_dx(&o->reading); str$free1_dx(&o->lo_dir); str$free1_dx(&o->lo_book_dir); str$free1_dx(&o->start_urls);
    str$free1_dx(&o->cert_host);
    str$free1_dx(&o->max_file_mb); str$free1_dx(&o->max_sessions); str$free1_dx(&o->edit_mem); str$free1_dx(&o->edit_timeout);
    str$free1_dx(&o->lowil); str$free1_dx(&o->mitigations); str$free1_dx(&o->sids);
    str$free1_dx(&o->log_dir); str$free1_dx(&o->log_keep);
    str$free1_dx(&o->entd_credit); str$free1_dx(&o->entd_rdseed); str$free1_dx(&o->entd_every);
    str$free1_dx(&o->entd_ntp); str$free1_dx(&o->entd_pipe); str$free1_dx(&o->entd_logreq);
}

/*
* Function: unreplaced_property
*
* Description: "[NAME]" - capitals, digits, underscores between brackets - is
*              how a package writes a property into this command line
*              (--port=[PORT]). Windows Installer puts the property's value in
*              its place before the program is started, nothing if the property
*              is not set. So a value that still has this form when it arrives
*              was not replaced: the package was built in a way that keeps the
*              text literal. That is no setting anybody chose, and it must not
*              be written as one - the install stops instead. (An address in
*              brackets, "[::1]", has other characters and is a value.)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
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
static int unreplaced_property(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    size_t i, n = v->dsc$w_length;
    unsigned c;
    if (n < 3 || ch_at(v, 0) != '[' || ch_at(v, n - 1) != ']') return 0;
    for (i = 1; i + 1 < n; i++) {
        c = ch_at(v, i);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

/*
* Function: parse_opts
*
* Description: Reads the options of "wopisvc install" (the words of args) into
*              o: each "--key=value" for the known keys (external-url,
*              internal-url, allowed-hosts, cert, port, the viewer, editing,
*              broadcast, OneNote, fonts, reading view, LibreOffice, start
*              page, limit and log settings); arguments without "--" that
*              follow are joined to the value with blanks (a value with blanks
*              that arrived in pieces). An option given twice takes the later
*              value. 1, or 0 with a message for an argument that is not valid
*              Unicode, an unknown option, a value that is still an unreplaced
*              installer property, or an argument before the first option.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       args       dsc$descriptor_a *  const           IN
*       o          opts *              -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if o is not a
*               valid opts.
*               Through say, say2: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       No --cluster-dir any more: the farm edit lock of a shared folder is gone
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       The entropy daemon's five options (entropyd-...)
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_opts(const struct dsc$descriptor_a *args, opts *o)
{
    BLK_IN(o, opts);
    ARR_IN(args);
    BLK_IN(o, opts);
    static const $DESCRIPTOR(k_dashes, "--");
    static const $DESCRIPTOR(k_eq, "=");
    static const $DESCRIPTOR(k_blank, " ");
    static const $DESCRIPTOR(o_url, "external-url");
    static const $DESCRIPTOR(o_inturl, "internal-url");
    static const $DESCRIPTOR(o_hosts, "allowed-hosts");
    static const $DESCRIPTOR(o_cert, "cert");
    static const $DESCRIPTOR(o_port, "port");
    static const $DESCRIPTOR(o_vhosts, "viewer-hosts");
    static const $DESCRIPTOR(o_vhttp, "viewer-http");
    static const $DESCRIPTOR(o_editing, "editing");
    static const $DESCRIPTOR(o_broadcast, "broadcast");
    static const $DESCRIPTOR(o_onenote, "onenote");
    static const $DESCRIPTOR(o_onenote_edit, "onenote-editing");
    static const $DESCRIPTOR(o_fonts, "fonts");
    static const $DESCRIPTOR(o_aliases, "font-aliases");
    static const $DESCRIPTOR(o_reading, "reading-view-documents");
    static const $DESCRIPTOR(o_lodir, "libreoffice-dir");
    static const $DESCRIPTOR(o_booklodir, "workbook-libreoffice-dir");
    static const $DESCRIPTOR(o_starturls, "start-page-urls");
    static const $DESCRIPTOR(o_certhost, "cert-host");
    static const $DESCRIPTOR(o_maxfile, "max-file-mb");
    static const $DESCRIPTOR(o_maxsessions, "max-sessions");
    static const $DESCRIPTOR(o_editmem, "edit-worker-memory-mb");
    static const $DESCRIPTOR(o_edittimeout, "edit-timeout-sec");
    static const $DESCRIPTOR(o_lowil, "sandbox-low-integrity");
    static const $DESCRIPTOR(o_mitig, "sandbox-mitigations");
    static const $DESCRIPTOR(o_sids, "sandbox-restricted-sids");
    static const $DESCRIPTOR(o_logdir, "log-dir");
    static const $DESCRIPTOR(o_logkeep, "log-retention-days");
    static const $DESCRIPTOR(o_entd_credit, "entropyd-credit");
    static const $DESCRIPTOR(o_entd_rdseed, "entropyd-rdseed");
    static const $DESCRIPTOR(o_entd_every, "entropyd-reseed-every");
    static const $DESCRIPTOR(o_entd_ntp, "entropyd-ntp");
    static const $DESCRIPTOR(o_entd_pipe, "entropyd-pipe");
    static const $DESCRIPTOR(o_entd_logreq, "entropyd-log-requests");
    static const $DESCRIPTOR(m_novalue, "option without value: ");
    static const $DESCRIPTOR(m_unknown, "unknown option: ");
    static const $DESCRIPTOR(m_unreplaced, "the package passed the name of a property instead of its value: ");
    static const $DESCRIPTOR(m_unexpected, "unexpected argument: ");
    static const $DESCRIPTOR(m_bad, "argument is not valid Unicode");
    struct dsc$descriptor *cur = NULL;
    size_t i, argc = arr_count(args);
    int ok = 1;
    for (i = 0; i < argc && ok; i++) {
        $DESCRIPTOR_D(a);
        struct dsc$descriptor key, val;
        int eq;
        if (!$VMS_STATUS_SUCCESS(dsc_from_w(&a, (const wchar_t *) arr_ptr(args, i), -1))) {
            say(&m_bad);
            return 0;
        }
        if (str$position(&a, &k_dashes, NULL) == 1) {
            /* "--key=value": '=' at 1-based position eq; the key starts at
             * offset 2 and has eq - 3 bytes, the value starts at offset eq */
            eq = str$position(&a, &k_eq, NULL);
            if (eq == 0) { say2(&m_novalue, &a); ok = 0; goto next; }
            dsc_part(&key, &a, 2, (size_t) (eq - 3));
            if (str$compare_eql(&key, &o_url) == 0) cur = &o->external_url;
            else if (str$compare_eql(&key, &o_inturl) == 0) cur = &o->internal_url;
            else if (str$compare_eql(&key, &o_hosts) == 0) cur = &o->allowed_hosts;
            else if (str$compare_eql(&key, &o_cert) == 0) cur = &o->cert;
            else if (str$compare_eql(&key, &o_port) == 0) cur = &o->port;
            else if (str$compare_eql(&key, &o_vhosts) == 0) cur = &o->viewer_hosts;
            else if (str$compare_eql(&key, &o_vhttp) == 0) cur = &o->viewer_http;
            else if (str$compare_eql(&key, &o_editing) == 0) cur = &o->editing;
            else if (str$compare_eql(&key, &o_broadcast) == 0) cur = &o->broadcast;
            else if (str$compare_eql(&key, &o_onenote) == 0) cur = &o->onenote;
            else if (str$compare_eql(&key, &o_onenote_edit) == 0) cur = &o->onenote_edit;
            else if (str$compare_eql(&key, &o_fonts) == 0) cur = &o->fonts;
            else if (str$compare_eql(&key, &o_aliases) == 0) cur = &o->font_aliases;
            else if (str$compare_eql(&key, &o_reading) == 0) cur = &o->reading;
            else if (str$compare_eql(&key, &o_lodir) == 0) cur = &o->lo_dir;
            else if (str$compare_eql(&key, &o_booklodir) == 0) cur = &o->lo_book_dir;
            else if (str$compare_eql(&key, &o_starturls) == 0) cur = &o->start_urls;
            else if (str$compare_eql(&key, &o_certhost) == 0) cur = &o->cert_host;
            else if (str$compare_eql(&key, &o_maxfile) == 0) cur = &o->max_file_mb;
            else if (str$compare_eql(&key, &o_maxsessions) == 0) cur = &o->max_sessions;
            else if (str$compare_eql(&key, &o_editmem) == 0) cur = &o->edit_mem;
            else if (str$compare_eql(&key, &o_edittimeout) == 0) cur = &o->edit_timeout;
            else if (str$compare_eql(&key, &o_lowil) == 0) cur = &o->lowil;
            else if (str$compare_eql(&key, &o_mitig) == 0) cur = &o->mitigations;
            else if (str$compare_eql(&key, &o_sids) == 0) cur = &o->sids;
            else if (str$compare_eql(&key, &o_logdir) == 0) cur = &o->log_dir;
            else if (str$compare_eql(&key, &o_logkeep) == 0) cur = &o->log_keep;
            else if (str$compare_eql(&key, &o_entd_credit) == 0) cur = &o->entd_credit;
            else if (str$compare_eql(&key, &o_entd_rdseed) == 0) cur = &o->entd_rdseed;
            else if (str$compare_eql(&key, &o_entd_every) == 0) cur = &o->entd_every;
            else if (str$compare_eql(&key, &o_entd_ntp) == 0) cur = &o->entd_ntp;
            else if (str$compare_eql(&key, &o_entd_pipe) == 0) cur = &o->entd_pipe;
            else if (str$compare_eql(&key, &o_entd_logreq) == 0) cur = &o->entd_logreq;
            else { say2(&m_unknown, &a); ok = 0; goto next; }
            dsc_part(&val, &a, (size_t) eq, DSC_MAX);
            if (unreplaced_property(&val)) { say2(&m_unreplaced, &a); ok = 0; goto next; }
            /* given again: the later value replaces the earlier one, an
             * empty one included (see above for why not "first stands") */
            if (!$VMS_STATUS_SUCCESS(str$copy_dx(cur, &val))) ok = 0;
        } else if (cur) {
            if (!$VMS_STATUS_SUCCESS(cur->dsc$w_length ? str$concat(cur, cur, &k_blank, &a, DSC_END)
                                                       : str$copy_dx(cur, &a)))
                ok = 0;
        } else {
            say2(&m_unexpected, &a);
            ok = 0;
        }
    next:
        str$free1_dx(&a);
    }
    return ok;
}

/*
* Function: thumbprint
*
* Description: the 20 bytes of a SHA-1 thumbprint from hex with blanks or the
*              invisible marks Windows' certificate dialog copies along
*
* Parameters:
*
*       Parameter                 Datatype                  const/volatile  Input/Output/Both
*       s                         dsc$descriptor *          const           IN
*       unsigned char (*out)[20]  unsigned char (*out)[20]  -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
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
static int thumbprint(const struct dsc$descriptor *s, unsigned char (*out)[20])
{
    DSC_IN(s);
    struct dsc64$descriptor o;         /* the twenty bytes, written through it */
    size_t i, n = 0;
    int hi = -1, c, v;
    dsc64_view(&o, *out, sizeof *out);
    for (i = 0; i < s->dsc$w_length; i++) {
        c = (int) ch_at(s, i);
        v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
            (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) continue;
        if (n == 20) return 0;
        if (hi < 0) hi = v;
        else { wr_u8(&o, n++, (unsigned) (hi * 16 + v)); hi = -1; }
    }
    return n == 20 && hi < 0;
}

/* ======================================================================== */
/* service SID: "NT SERVICE\OpenOfficeOnlineServer" exists once the service exists      */

/*
* Function: service_sid
*
* Description: the SID as a UTF-16 descriptor (class D); the text Windows
*              returns in LocalAlloc memory is copied, the buffer freed at once
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       sid_w      dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sid_w is not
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
static int service_sid(struct dsc$descriptor *sid_w)
{
    DSC_IN(sid_w);
    /* a SID holds 32-bit numbers and Windows reads it as a structure, so
     * the buffer is an array of DWORDs (as in sandbox.c), not of bytes */
    DWORD sid[(SECURITY_MAX_SID_SIZE + 3) / 4];
    DWORD sz = sizeof sid, dsz;
    $DESCRIPTOR_D(dom);
    SID_NAME_USE use;
    LPWSTR text = NULL;
    int ok;
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&dom, 256))) return 0;
    dsz = WCHARS(&dom);
    ok = LookupAccountNameW(NULL, W(&w_svc_account), (PSID) sid, &sz, WBUF(&dom), &dsz, &use) &&
         ConvertSidToStringSidW((PSID) sid, &text);
    /* text is Windows' memory (LocalAlloc): copied into STR$ memory, then
     * given back with LocalFree (dsc.h, "Memory") */
    str$free1_dx(&dom);
    if (ok) {
        unsigned short bytes = (unsigned short) ((wz_len(text, WZ_MAX) + 1) * sizeof(wchar_t));
        ok = $VMS_STATUS_SUCCESS(str$copy_r(sid_w, &bytes, text));
    }
    if (text) LocalFree(text);
    return ok;
}

/*
* Function: sddl_with_sid
*
* Description: "<head><sid>)" as UTF-16: an SDDL string with the service SID
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  -               IN/OUT
*       head       dsc$descriptor *  const           IN
*       sid_w      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w, head or
*               sid_w are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of sid_w strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int sddl_with_sid(struct dsc$descriptor *w, const struct dsc$descriptor *head,
                                  const struct dsc$descriptor *sid_w)
{
    DSC_IN(w);
    DSC_IN(head);
    DSC_IN(sid_w);
    static const $DESCRIPTOR(k_close, ")");
    $DESCRIPTOR_D(sid);
    $DESCRIPTOR_D(sddl);
    unsigned int st = dsc_from_wd(&sid, sid_w, -1);
    if ($VMS_STATUS_SUCCESS(st)) st = str$concat(&sddl, head, &sid, &k_close, DSC_END);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_to_w(w, &sddl);
    str$free1_dx(&sid);
    str$free1_dx(&sddl);
    return st;
}

/*
* Function: protect_dir
*
* Description: Gives a directory of the server's the access control list of its
*              data: SYSTEM, Administrators and the service account, nobody
*              else, inherited by everything below. The directory has to exist.
*              "what" names it in the message when that fails ("cannot set the
*              ACL of the data directory") - two directories are protected this
*              way, and the message must not name the wrong one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       sid_w      dsc$descriptor *  const           IN
*       what       dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path, sid_w,
*               what or err are not a valid descriptor.
*               Changes security settings of objects (SetNamedSecurityInfoW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int protect_dir(const struct dsc$descriptor *path, const struct dsc$descriptor *sid_w,
                       const struct dsc$descriptor *what, struct dsc$descriptor *err)
{
    DSC_IN(path);
    DSC_IN(sid_w);
    DSC_IN(what);
    DSC_IN(err);
    /* P: protected, nothing inherited from the directory above (ProgramData
     * for the data directory, often the root of a data drive for the log
     * directory: as Windows sets them up, users may create files in both);
     * OICI: inherited by everything below */
    static const $DESCRIPTOR(k_head, "D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;");
    static const $DESCRIPTOR(m_acl, "cannot set the ACL of ");
    $DESCRIPTOR_D(msg);
    $DESCRIPTOR_D(w);
    $DESCRIPTOR_D(wp);
    PSECURITY_DESCRIPTOR sd = NULL;     /* Windows' memory: LocalFree at the end, whatever
                                           happened (dsc.h, "Memory") */
    PACL dacl = NULL;
    BOOL present = FALSE, dflt = FALSE;
    DWORD rc = ERROR_INVALID_PARAMETER;
    if ($VMS_STATUS_SUCCESS(sddl_with_sid(&w, &k_head, sid_w)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wp, path)) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&w), SDDL_REVISION_1, &sd, NULL) &&
        GetSecurityDescriptorDacl(sd, &present, &dacl, &dflt) && present)
        rc = SetNamedSecurityInfoW(WBUF(&wp), SE_FILE_OBJECT,
                                   DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL, dacl,
                                   NULL);
    if (sd) LocalFree(sd);
    str$free1_dx(&w);
    str$free1_dx(&wp);
    if (rc != ERROR_SUCCESS) {
        /* a log text: status not checked (dsc.h) - should it not come
         * together, the error number is reported without the name */
        str$concat(&msg, &m_acl, what, DSC_END);
        win_error(err, &msg, rc);
        str$free1_dx(&msg);
    }
    return rc == ERROR_SUCCESS;
}

/*
* Function: label_logs
*
* Description: <data>\logs: no reading from below.
*
*              The log names documents, addresses and users' hosts. The DACL of
*              the data directory keeps other accounts out, but the worker runs
*              as the service account; what keeps it out is the restricted
*              token (sandbox.c) - and, as a second lock that does not depend
*              on it, this label: medium integrity with "no read up" and "no
*              write up", inherited by the log files. A process at low
*              integrity, which is what the worker is, can then neither read
*              nor write them, whatever its token says.
*
*              Only this directory: the worker has no business in it. The
*              directories above the job directories stay as they were, so that
*              SandboxRestrictedSids=0 brings back exactly the previous sandbox
*              when LibreOffice should turn out to need it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       logs       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if logs is not
*               a valid descriptor.
*               Changes security settings of objects (SetNamedSecurityInfoW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int label_logs(const struct dsc$descriptor *logs)
{
    DSC_IN(logs);
    static const DESCRIPTOR_W(sddl, L"S:(ML;OICI;NWNR;;;ME)");
    $DESCRIPTOR_D(w);
    PSECURITY_DESCRIPTOR sd = NULL;     /* Windows' memory: LocalFree at the end, whatever
                                           happened (dsc.h, "Memory") */
    PACL sacl = NULL;
    BOOL present = FALSE, dflt = FALSE;
    DWORD rc = ERROR_INVALID_PARAMETER;
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, logs)) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&sddl), SDDL_REVISION_1, &sd, NULL) &&
        GetSecurityDescriptorSacl(sd, &present, &sacl, &dflt) && present)
        rc = SetNamedSecurityInfoW(WBUF(&w), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION, NULL, NULL, NULL, sacl);
    if (sd) LocalFree(sd);
    str$free1_dx(&w);
    return rc == ERROR_SUCCESS;
}

/*
* Function: make_compressed_dir
*
* Description: Create dir and, where the volume supports per-file compression,
*              mark the directory compressed so the rotated logs it will hold
*              (one file per day, growing without bound otherwise) take far
*              less room. Logs compress well, and a site that moved them off C:
*              for space still benefits.
*
*              The decision is read from the volume's capability, never guessed
*              from the filesystem name: GetVolumeInformationByHandle reports
*              FILE_FILE_COMPRESSION for a volume that can compress - which
*              modern ReFS can and older ReFS cannot, so the name "ReFS" (or
*              "NTFS") settles nothing. Where the flag is clear the directory
*              is left normal. Setting it on the directory is enough: NTFS
*              gives every file created inside a compressed directory the
*              compressed attribute, so each daily log is compressed as it is
*              written, with no per-file step.
*
*              Best effort throughout: the folder must exist (checked by the
*              caller via the label step and by the service at start), but a
*              volume that cannot compress, or a compression call the volume
*              refuses, is no reason to fail the install - the logs are simply
*              stored uncompressed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
*               Creates, moves or deletes files and directories
*               (DeviceIoControl).
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void make_compressed_dir(const struct dsc$descriptor *dir)
{
    DSC_IN(dir);
    $DESCRIPTOR_D(w);
    HANDLE h;
    DWORD vflags = 0, got;
    USHORT on = COMPRESSION_FORMAT_DEFAULT;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, dir))) return;
    /* create the whole path: a custom LogDirectory may be nested (E:\Logs\OOS)
     * with the parent absent, which plain CreateDirectory cannot make.
     * SHCreateDirectoryExW makes every level; an existing path is not an error */
    { int e = SHCreateDirectoryExW(NULL, W(&w), NULL);
      /* an existing folder (ERROR_ALREADY_EXISTS or ERROR_FILE_EXISTS, the two
       * SHCreateDirectoryExW returns for that) is the normal repair/upgrade
       * case - go on and (re)apply compression; any other error, give up */
      if (e != ERROR_SUCCESS && e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) { str$free1_dx(&w); return; } }
    /* FILE_FLAG_BACKUP_SEMANTICS is required to open a directory handle */
    h = CreateFileW(W(&w), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (GetVolumeInformationByHandleW(h, NULL, 0, NULL, NULL, &vflags, NULL, 0) && (vflags & FILE_FILE_COMPRESSION))
            DeviceIoControl(h, FSCTL_SET_COMPRESSION, &on, sizeof on, NULL, 0, &got, NULL);
        CloseHandle(h);
    }
    str$free1_dx(&w);
}

/* ======================================================================== */
/* service                                                                  */

/*
* Function: exe_path
*
* Description: the full path of wopisvc.exe as UTF-8, read through a class D
*              buffer of the longest path Windows has; a result that fills it
*              was cut off
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Changes buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int exe_path(struct dsc$descriptor *out)
{
    DSC_IN(out);
    $DESCRIPTOR_D(buf);
    DWORD n = 0;
    int ok;
    if ($VMS_STATUS_SUCCESS(dsc_get_w(&buf, 32767))) n = GetModuleFileNameW(NULL, WBUF(&buf), WCHARS(&buf));
    ok = n > 0 && n < WCHARS(&buf) && $VMS_STATUS_SUCCESS(dsc_from_wd(out, &buf, (int) n));
    str$free1_dx(&buf);
    return ok;
}

/*
* Function: sc_action
*
* Description: Recovery action i of the table acts: what the service control
*              manager does after a failure (type) and after how many
*              milliseconds (delay). An i outside the table is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       acts       dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       type       SC_ACTION_TYPE      -               IN
*       delay      DWORD               -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sc_action(const struct dsc$descriptor_a *acts, size_t i, SC_ACTION_TYPE type, DWORD delay)
{
    ARR_IN(acts);
    SC_ACTION *a = (SC_ACTION *) arr_ref(acts, i, sizeof(SC_ACTION));
    a->Type = type;
    a->Delay = delay;
}

/*
* Function: install_service
*
* Description: Creates the service name_w, or brings an existing one up to
*              date: own process, automatic start, the quoted path of the
*              program exe with args behind it (empty, or beginning with a
*              blank), its dependencies, account and description, an
*              unrestricted service SID, only the privilege every program
*              needs, and restart after a minute twice after a failure
*              (counters reset after a day). The server's own service and the
*              entropy daemon's are made here, alike. A service of that name
*              that exists is changed only where mine says it is this
*              installation's. 1; 2 where a service of that name is there and
*              is not this installation's - it is left as it is; 0 with the
*              reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name_w     dsc$descriptor *  const           IN
*       display_w  dsc$descriptor *  const           IN
*       desc_w     dsc$descriptor *  const           IN
*       exe        dsc$descriptor *  const           IN
*       args       dsc$descriptor *  const           IN
*       deps_w     dsc$descriptor *  const           IN
*       account_w  dsc$descriptor *  const           IN
*       mine       int               -               IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name_w,
*               display_w, desc_w, exe, args, deps_w, account_w or err are not
*               a valid descriptor.
*               Changes services or the service status (ChangeServiceConfig2W,
*               ChangeServiceConfigW, CreateServiceW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       Any service by its name: the server's and the entropy daemon's
*
* Copyright: (C) Bruli, 2026
*
*/
static int install_service(const struct dsc$descriptor *name_w, const struct dsc$descriptor *display_w,
                           const struct dsc$descriptor *desc_w, const struct dsc$descriptor *exe,
                           const struct dsc$descriptor *args, const struct dsc$descriptor *deps_w,
                           const struct dsc$descriptor *account_w, int mine, struct dsc$descriptor *err)
{
    DSC_IN(name_w);
    DSC_IN(display_w);
    DSC_IN(desc_w);
    DSC_IN(exe);
    DSC_IN(args);
    DSC_IN(deps_w);
    DSC_IN(account_w);
    DSC_IN(err);
    /* a REG_MULTI_SZ list: the literal's own NUL ends the list */
    static const DESCRIPTOR_W(w_privs, L"SeChangeNotifyPrivilege\0");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(m_scm, "OpenSCManager");
    static const $DESCRIPTOR(m_change, "ChangeServiceConfig");
    static const $DESCRIPTOR(m_create, "CreateService");
    static const $DESCRIPTOR(m_path, "cannot put the service's command line together");
    $DESCRIPTOR_D(bin);
    $DESCRIPTOR_D(wbin);
    SC_HANDLE scm, svc;
    SERVICE_DESCRIPTIONW desc;
    SERVICE_SID_INFO sidinfo;
    SERVICE_REQUIRED_PRIVILEGES_INFOW priv;
    SERVICE_FAILURE_ACTIONSW fa;
    SC_ACTION act[3];
    struct dsc$descriptor_a acts;      /* the recovery actions, by place */
    int ok = 0;
    /* quoted: the path contains blanks ("C:\Program Files\...") and an
     * unquoted service path with blanks is a classic privilege escalation */
    if (!$VMS_STATUS_SUCCESS(str$concat(&bin, &k_quote, exe, &k_quote, args, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wbin, &bin))) {
        str$copy_dx(err, &m_path);
        goto out;
    }
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm) { win_error(err, &m_scm, GetLastError()); goto out; }
    svc = CreateServiceW(scm, W(name_w), W(display_w), SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                         SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, W(&wbin), NULL, NULL, W(deps_w), W(account_w),
                         NULL);
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS) {
        if (!mine) {
            /* somebody else's service of that name: not taken over */
            CloseServiceHandle(scm);
            ok = 2;
            goto out;
        }
        svc = OpenServiceW(scm, W(name_w), SERVICE_ALL_ACCESS);
        if (svc && !ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                         W(&wbin), NULL, NULL, W(deps_w), W(account_w), NULL, W(display_w))) {
            win_error(err, &m_change, GetLastError());
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            goto out;
        }
    }
    if (!svc) {
        win_error(err, &m_create, GetLastError());
        CloseServiceHandle(scm);
        goto out;
    }
    desc.lpDescription = WBUF(desc_w);
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);
    /* the service SID appears in ACLs (data directory, keys, URL ACLs) */
    sidinfo.dwServiceSidType = SERVICE_SID_TYPE_UNRESTRICTED;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_SERVICE_SID_INFO, &sidinfo);
    /* every other privilege is removed from the service's token at start */
    priv.pmszRequiredPrivileges = WBUF(&w_privs);
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, &priv);
    /* restart after 1 min, twice; then stay down (a crash loop is a bug
     * to look at, not to hide); counters reset after a day */
    ARR_OF(acts, act);
    sc_action(&acts, 0, SC_ACTION_RESTART, 60000);
    sc_action(&acts, 1, SC_ACTION_RESTART, 60000);
    sc_action(&acts, 2, SC_ACTION_NONE, 0);
    mem_fill(&fa, 0, sizeof fa);
    fa.dwResetPeriod = 86400;
    fa.cActions = 3;
    fa.lpsaActions = act;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    ok = 1;
out:
    str$free1_dx(&bin);
    str$free1_dx(&wbin);
    return ok;
}

/*
* Function: stop_service
*
* Description: Stops the service name_w and waits until it has stopped, a
*              minute at most: the files cannot be replaced and the service
*              cannot be deleted while it runs, and a service that does not
*              stop within a minute is left to the caller's next step to fail
*              on, with Windows' own message. No such service is not an error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name_w     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name_w is
*               not a valid descriptor.
*               Changes services or the service status (ControlService).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       Any service by its name: the server's and the entropy daemon's
*
* Copyright: (C) Bruli, 2026
*
*/
static void stop_service(const struct dsc$descriptor *name_w)
{
    DSC_IN(name_w);
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), svc;
    SERVICE_STATUS st;
    int i;
    if (!scm) return;
    svc = OpenServiceW(scm, W(name_w), SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc) {
        ControlService(svc, SERVICE_CONTROL_STOP, &st);
        for (i = 0; i < 60 && QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_STOPPED; i++)
            Sleep(1000);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

/*
* Function: delete_service
*
* Description: Marks the service name_w for deletion; Windows removes it when
*              the last handle to it is closed. No such service is not an
*              error.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       name_w     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name_w is
*               not a valid descriptor.
*               Changes services or the service status (DeleteService).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       Any service by its name: the server's and the entropy daemon's
*
* Copyright: (C) Bruli, 2026
*
*/
static void delete_service(const struct dsc$descriptor *name_w)
{
    DSC_IN(name_w);
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), svc;
    if (!scm) return;
    svc = OpenServiceW(scm, W(name_w), DELETE);
    if (svc) {
        DeleteService(svc);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

/* ======================================================================== */
/* Event Log source                                                         */

/* the keys of the two sources this program is the message file of: the
 * server's, and the entropy daemon's (below) */
static const DESCRIPTOR_W(w_svc_events, L"SYSTEM\\CurrentControlSet\\Services\\EventLog\\Application\\OpenOfficeOnlineServer");
static const DESCRIPTOR_W(w_entd_events, L"SYSTEM\\CurrentControlSet\\Services\\EventLog\\Application\\entropyd");

/*
* Function: eventlog_source
*
* Description: Registers this program as the message file of the Event Log
*              source with the key key_w - the server's own,
*              OpenOfficeOnlineServer, or the entropy daemon's, entropyd, whose
*              events have the server's message numbers (add: the message file
*              and the event types written) -, or removes the registration (add
*              0).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       key_w      dsc$descriptor *  const           IN
*       add        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key_w is not
*               a valid descriptor.
*               Changes the registry (RegCreateKeyExW, RegDeleteKeyExW).
*               Through exe_path, set_dw, set_str_t: changes buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       Any source by its key: the server's and the entropy daemon's
*
* Copyright: (C) Bruli, 2026
*
*/
static void eventlog_source(const struct dsc$descriptor *key_w, int add)
{
    DSC_IN(key_w);
    static const DESCRIPTOR_W(w_msgfile, L"EventMessageFile");
    static const DESCRIPTOR_W(w_types, L"TypesSupported");
    $DESCRIPTOR_D(exe);
    HKEY k;
    if (!add) {
        RegDeleteKeyExW(HKEY_LOCAL_MACHINE, W(key_w), KEY_WOW64_64KEY, 0);
        return;
    }
    if (!exe_path(&exe)) return;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, W(key_w), 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL, &k, NULL) ==
        ERROR_SUCCESS) {
        set_str_t(k, &w_msgfile, &exe, REG_EXPAND_SZ);
        set_dw(k, &w_types, EVENTLOG_ERROR_TYPE | EVENTLOG_WARNING_TYPE | EVENTLOG_INFORMATION_TYPE);
        RegCloseKey(k);
    }
    str$free1_dx(&exe);
}

/* ---- the entropy daemon's service ------------------------------------------
 *
 * entropyd.exe (base/entropyd, the random number source of the base
 * library) is a file of the package, beside wopisvc.exe, and wopisvc
 * install makes it a service of its own: "entropyd" - the name the daemon
 * registers its control handler under (plat_win.c) -, started with
 * Windows, under NT AUTHORITY\LocalService. The daemon needs nothing an
 * account with rights has: it makes a pipe, reads the processor's timer
 * and a few counters, and may ask a time server. It serves every program
 * on the machine (its pipe is open to the authenticated users, and to no
 * other machine), so it is not the server's worker, and it runs whether
 * the server does or not.
 *
 * Its settings are the service's own, in the service's key:
 * HKLM\SYSTEM\CurrentControlSet\Services\entropyd\Parameters - Credit,
 * Rdseed, ReseedEvery, LogRequests (numbers), NtpServer, Pipe (strings).
 * The daemon reads them at every start (base/entropyd/src/entropyd.c,
 * settings; plat_win.c, plat_setting) and checks each: so the service has
 * no command line, and what an administrator changes there holds from the
 * next start of the service. Until 1.0.1830 the installation kept them
 * under the product's key and made the service's command line of them,
 * once: a change in the registry reached the daemon only through another
 * "wopisvc install". Only the administrators and SYSTEM write below
 * Services; the daemon, as LocalService, reads its settings and cannot
 * change them.
 *
 * The installation writes there what its options give, leaves what is
 * there and was not given, and writes the daemon's defaults for the
 * numbers that are missing, so that they can be found. The values under
 * the product's key (EntropydCredit and the others, wincfg.c) are where
 * these settings are kept while there is no service to hold them: what
 * 1.0.1800 to 1.0.1820 wrote there, and what "wopisvc uninstall" puts
 * there before it removes the service - whose key goes with it - so that
 * the configuration it keeps for a later installation is whole. An
 * installation takes them over into the service's key, where the key has
 * no value of that name yet, and removes them there.
 *
 * Its events (the Application log, source entropyd) are shown with the
 * message file of wopisvc.exe: the daemon writes them with event number 1,
 * which is "%1" there - the event's text is the daemon's line. Without
 * that registration the Event Viewer shows Windows' own text for number 1
 * ("Incorrect function.") and the daemon's line only under Details.
 *
 * Three rules.
 * - It never stops the server's installation. The daemon measures the
 *   machine when it starts and ends itself where it finds less entropy
 *   than it is told to credit; a machine may have a daemon of its own. In
 *   every such case install.log says what happened, and the server is
 *   installed.
 * - A service "entropyd" that this installation did not make is not
 *   touched: not changed, not restarted, not removed, and neither are its
 *   settings and its event source. EntropydService in the configuration
 *   is 1 from the moment this installation has made the service, and only
 *   then is one of that name changed or removed.
 * - "Started" is said of a daemon that serves: the service is "starting"
 *   until the daemon has measured the machine and opened its pipe
 *   (plat_win.c, svc_main), and one that does not get there ends with an
 *   error number of its own that says why (ENTD_EXIT_..., below). */
static const DESCRIPTOR_W(w_entd_name, L"entropyd");
static const DESCRIPTOR_W(w_entd_params, L"SYSTEM\\CurrentControlSet\\Services\\entropyd\\Parameters");
/* the daemon's settings in that key, by the names the daemon reads
 * (entropyd.c, settings) */
static const DESCRIPTOR_W(pv_credit, L"Credit");
static const DESCRIPTOR_W(pv_rdseed, L"Rdseed");
static const DESCRIPTOR_W(pv_every, L"ReseedEvery");
static const DESCRIPTOR_W(pv_logreq, L"LogRequests");
static const DESCRIPTOR_W(pv_ntp, L"NtpServer");
static const DESCRIPTOR_W(pv_pipe, L"Pipe");

/* The error number of its own a daemon's service ends with when it could
 * not start (base/entropyd/src/plat.h, PLAT_EXIT_...; check_projects.py
 * holds the two lists to each other). */
#define ENTD_EXIT_LOWENT 1u
#define ENTD_EXIT_NOISE  2u
#define ENTD_EXIT_SYSTEM 3u
#define ENTD_EXIT_CONFIG 4u

/*
* Function: entd_num
*
* Description: One number of the daemon's settings, value name of the service's
*              key p: what the option opt gives (checked by setup_install: a
*              number from min to max); else what the key has; else what the
*              product's key k keeps under kept, if that is such a number; else
*              the daemon's default dflt. What k kept is removed there: the
*              setting has one place.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       p          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       opt        dsc$descriptor *  const           IN
*       k          HKEY              -               IN
*       kept       dsc$descriptor *  const           IN
*       min        unsigned          -               IN
*       max        unsigned          -               IN
*       dflt       unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, opt or
*               kept are not a valid descriptor.
*               Changes the registry (RegDeleteValueW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the daemon reads its settings from its service's key)
*
* Copyright: (C) Bruli, 2026
*
*/
static void entd_num(HKEY p, const struct dsc$descriptor *name, const struct dsc$descriptor *opt, HKEY k,
                     const struct dsc$descriptor *kept, unsigned min, unsigned max, unsigned dflt)
{
    DSC_IN(name);
    DSC_IN(opt);
    DSC_IN(kept);
    uint64_t v = 0;
    unsigned was = get_dw(k, kept, max + 1u);
    if (opt->dsc$w_length && dsc_to_u64(opt, &v) && v >= min && v <= max) {
        set_dw(p, name, (DWORD) v);
    } else if (RegQueryValueExW(p, W(name), NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
        set_dw(p, name, was >= min && was <= max ? was : dflt);
    }
    RegDeleteValueW(k, W(kept));
}

/*
* Function: entd_str
*
* Description: One string of the daemon's settings, value name of the service's
*              key p - the NTP servers (host 1: one to four, separated by
*              semicolons) or the pipe's name (host 0): what the option opt
*              gives (checked by setup_install), where "none" takes the NTP
*              servers away; else what the key has; else what the product's key
*              k keeps under kept, if it is such a list, or a pipe's name. No
*              value is the daemon's default: no server, the pipe entropyd.
*              What k kept is removed there.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       p          HKEY              -               IN
*       name       dsc$descriptor *  const           IN
*       opt        dsc$descriptor *  const           IN
*       k          HKEY              -               IN
*       kept       dsc$descriptor *  const           IN
*       host       int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, opt or
*               kept are not a valid descriptor.
*               Changes the registry (RegDeleteValueW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the daemon reads its settings from its service's key)
*
* Copyright: (C) Bruli, 2026
*
*/
static void entd_str(HKEY p, const struct dsc$descriptor *name, const struct dsc$descriptor *opt, HKEY k,
                     const struct dsc$descriptor *kept, int host)
{
    DSC_IN(name);
    DSC_IN(opt);
    DSC_IN(kept);
    static const $DESCRIPTOR(k_none, "none");
    $DESCRIPTOR_D(was);
    if (host && opt->dsc$w_length == k_none.dsc$w_length && str$case_blind_compare(opt, &k_none) == 0) {
        RegDeleteValueW(p, W(name));
    } else if (opt->dsc$w_length) {
        set_str(p, name, opt);
    } else if (RegQueryValueExW(p, W(name), NULL, NULL, NULL, NULL) != ERROR_SUCCESS && reg_get_str(k, kept, &was) &&
               was.dsc$w_length && (host ? policy_entd_hosts(&was) : policy_entd_pipe(&was))) {
        set_str(p, name, &was);
    }
    RegDeleteValueW(k, W(kept));
    str$free1_dx(&was);
}

/*
* Function: entd_settings
*
* Description: The daemon's settings into its service's key (see above): what
*              the options o give, what is there, what the product's key k
*              kept, the defaults of the numbers. The service must exist: its
*              key is the service control manager's to make. 1, or 0 with
*              Windows' message in err if the key Parameters cannot be made.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       o          opts *            const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if o is not a
*               valid opts.
*               Changes the registry (RegCreateKeyExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the daemon reads its settings from its service's key)
*   2026-12-23  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static int entd_settings(HKEY k, const opts *o, struct dsc$descriptor *err)
{
    BLK_IN(o, opts);
    DSC_IN(err);
    static const $DESCRIPTOR(m_key, "RegCreateKeyEx (the service's key Parameters)");
    HKEY p = NULL;
    LSTATUS rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, W(&w_entd_params), 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL,
                                 &p, NULL);
    if (rc == ERROR_SUCCESS) {
        /* the last number of each line is the daemon's own default
         * (entropyd.c, defaults): one bit of entropy credited to a
         * sample, RDSEED mixed in where the processor has it, a reseed
         * before every request, the requests not logged one by one */
        entd_num(p, &pv_credit, &o->entd_credit, k, &rv_entd_credit, POLICY_ENTD_CREDIT_MIN, POLICY_ENTD_CREDIT_MAX, 4);
        entd_num(p, &pv_rdseed, &o->entd_rdseed, k, &rv_entd_rdseed, 0, 1, 1);
        entd_num(p, &pv_every, &o->entd_every, k, &rv_entd_every, 1, POLICY_ENTD_EVERY_MAX, 1);
        entd_num(p, &pv_logreq, &o->entd_logreq, k, &rv_entd_logreq, 0, 1, 0);
        entd_str(p, &pv_ntp, &o->entd_ntp, k, &rv_entd_ntp, 1);
        entd_str(p, &pv_pipe, &o->entd_pipe, k, &rv_entd_pipe, 0);
        RegCloseKey(p);
    } else {
        win_error(err, &m_key, (DWORD) rc);
    }
    return rc == ERROR_SUCCESS;
}

/*
* Function: entd_keep
*
* Description: The daemon's settings out of its service's key into the
*              product's key k, under the names they are kept by there
*              (EntropydCredit and the others): "wopisvc uninstall" removes the
*              service, and its key with it, and keeps the configuration for a
*              later installation - which takes them over again
*              (entd_settings). A setting the key does not have is not kept.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       k          HKEY      -               IN
*
* Side effects: Through set_dw, set_str: changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the daemon reads its settings from its service's key)
*
* Copyright: (C) Bruli, 2026
*
*/
static void entd_keep(HKEY k)
{
    $DESCRIPTOR_D(s);
    HKEY p = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_entd_params), 0, KEY_READ | KEY_WOW64_64KEY, &p) == ERROR_SUCCESS) {
        /* a number above every setting's range stands for "not there" */
        if (get_dw(p, &pv_credit, 0xFFFFFFFFu) != 0xFFFFFFFFu) set_dw(k, &rv_entd_credit, get_dw(p, &pv_credit, 0));
        if (get_dw(p, &pv_rdseed, 0xFFFFFFFFu) != 0xFFFFFFFFu) set_dw(k, &rv_entd_rdseed, get_dw(p, &pv_rdseed, 0));
        if (get_dw(p, &pv_every, 0xFFFFFFFFu) != 0xFFFFFFFFu) set_dw(k, &rv_entd_every, get_dw(p, &pv_every, 0));
        if (get_dw(p, &pv_logreq, 0xFFFFFFFFu) != 0xFFFFFFFFu) set_dw(k, &rv_entd_logreq, get_dw(p, &pv_logreq, 0));
        if (reg_get_str(p, &pv_ntp, &s) && s.dsc$w_length) set_str(k, &rv_entd_ntp, &s);
        if (reg_get_str(p, &pv_pipe, &s) && s.dsc$w_length) set_str(k, &rv_entd_pipe, &s);
        RegCloseKey(p);
    }
    str$free1_dx(&s);
}

/*
* Function: entropyd_install
*
* Description: The entropy daemon as a service (see above): entropyd.exe beside
*              the program exe, without a command line; its settings into the
*              service's key, from the options o and what the configuration k
*              kept; its event source; then started again so that it runs with
*              these settings. Every outcome is a line of install.log - where
*              the daemon did not start, with the reason its service ended
*              with; none is an error of the installation.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       exe        dsc$descriptor *  const           IN
*       o          opts *            const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if exe is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if o is not a
*               valid opts.
*               Changes services or the service status (StartServiceW).
*               Through entd_settings, eventlog_source, install_service, say,
*               say2, set_dw and 1 more: changes buf; writes files, pipes or
*               devices; changes the registry.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (the entropy daemon is installed with the server)
*   2026-12-23  Bruli       Claude       No command line: the settings in the service's key; why it did not start
*   2026-12-23  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
static void entropyd_install(HKEY k, const struct dsc$descriptor *exe, const opts *o)
{
    DSC_IN(exe);
    BLK_IN(o, opts);
    static const DESCRIPTOR_W(w_display, L"entropyd");
    static const DESCRIPTOR_W(w_desc, L"Random numbers for the programs on this computer: the processor's timing "
                                      L"jitter, health-tested (NIST SP 800-90B) and served by a Hash_DRBG (SP "
                                      L"800-90A). Installed with the Open Office Online Server.");
    /* no service it depends on: an empty list */
    static const DESCRIPTOR_W(w_nodeps, L"");
    static const DESCRIPTOR_W(w_account, L"NT AUTHORITY\\LocalService");
    static const $DESCRIPTOR(k_daemon, "entropyd.exe");
    /* no command line: the daemon reads its settings (above) */
    static const $DESCRIPTOR(k_noargs, "");
    static const $DESCRIPTOR(m_path, "WARNING: the random number service entropyd is not installed: the path of "
                                     "entropyd.exe beside wopisvc.exe could not be put together");
    static const $DESCRIPTOR(m_failed, "WARNING: the random number service entropyd is not installed: ");
    static const $DESCRIPTOR(m_other, "a service entropyd that this installation did not make is on this computer: "
                                      "it is left as it is, and the options given here do not reach it");
    static const $DESCRIPTOR(m_made, "random number service entropyd registered (NT AUTHORITY\\LocalService, no "
                                     "command line): its settings are the values of HKLM\\SYSTEM\\CurrentControlSet\\"
                                     "Services\\entropyd\\Parameters, read at every start of the service");
    static const $DESCRIPTOR(m_settings, "WARNING: the settings of the random number service entropyd could not be "
                                         "written - it runs with what is there, or its defaults: ");
    static const $DESCRIPTOR(m_started, "random number service entropyd started: it serves");
    static const $DESCRIPTOR(m_start, "WARNING: the random number service entropyd did not start: StartService");
    static const $DESCRIPTOR(m_lowent, "WARNING: the random number service entropyd did not start: it measured less "
                                       "entropy on this computer than its setting Credit claims (service-specific "
                                       "error 1)");
    static const $DESCRIPTOR(m_noise, "WARNING: the random number service entropyd did not start: its jitter source "
                                      "failed the start-up test (service-specific error 2)");
    static const $DESCRIPTOR(m_system, "WARNING: the random number service entropyd did not start: Windows refused "
                                       "it a call - its pipe could not be opened (service-specific error 3)");
    static const $DESCRIPTOR(m_config, "WARNING: the random number service entropyd did not start: one of its "
                                       "settings makes no sense (service-specific error 4)");
    static const $DESCRIPTOR(m_ended, "WARNING: the random number service entropyd did not start: it ended, or did "
                                      "not serve within 40 seconds");
    static const $DESCRIPTOR(m_see, "  the Application event log says more (source entropyd): what the daemon "
                                    "measured, the setting, or the call. The server is installed all the same");
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(err);
    struct dsc$descriptor dir;
    SC_HANDLE scm, svc = NULL;
    SERVICE_STATUS st;
    DWORD waited = 0, code, why;
    int at = dsc_rposition(exe, '\\'), made, asked;
    /* entropyd.exe next to wopisvc.exe: the directory ends at the last
     * backslash, at 1-based position at */
    dsc_part(&dir, exe, 0, (size_t) at);
    if (at == 0 || !$VMS_STATUS_SUCCESS(str$concat(&path, &dir, &k_daemon, DSC_END))) {
        say(&m_path);
    } else {
        made = install_service(&w_entd_name, &w_display, &w_desc, &path, &k_noargs, &w_nodeps, &w_account,
                               get_dw(k, &rv_entd_service, 0) != 0, &err);
        if (made == 2) {
            say(&m_other);
        } else if (made == 0) {
            say2(&m_failed, &err);
        } else {
            set_dw(k, &rv_entd_service, 1);
            say(&m_made);
            if (!entd_settings(k, o, &err)) say2(&m_settings, &err);
            eventlog_source(&w_entd_events, 1);
            /* stopped first: a daemon that runs goes on with the settings
             * it was started with */
            stop_service(&w_entd_name);
            scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
            if (scm) svc = OpenServiceW(scm, W(&w_entd_name), SERVICE_START | SERVICE_QUERY_STATUS);
            asked = svc && StartServiceW(svc, 0, NULL);
            code = asked ? NO_ERROR : GetLastError();
            mem_fill(&st, 0, sizeof st);
            /* while Windows says "starting": the daemon says "running"
             * only once it serves, and it gave Windows 30 seconds for it */
            while (asked && QueryServiceStatus(svc, &st) && waited < 40000 && st.dwCurrentState == SERVICE_START_PENDING) {
                Sleep(500);
                waited += 500;
            }
            why = st.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR ? st.dwServiceSpecificExitCode : 0;
            if (asked && st.dwCurrentState == SERVICE_RUNNING) {
                say(&m_started);
            } else if (asked) {
                say(why == ENTD_EXIT_LOWENT ? &m_lowent : why == ENTD_EXIT_NOISE ? &m_noise
                    : why == ENTD_EXIT_SYSTEM ? &m_system : why == ENTD_EXIT_CONFIG ? &m_config : &m_ended);
                say(&m_see);
            } else {
                /* Windows did not start it, and says why */
                str$free1_dx(&err);
                win_error(&err, &m_start, code);
                say(&err);
                say(&m_see);
            }
            if (svc) CloseServiceHandle(svc);
            if (scm) CloseServiceHandle(scm);
        }
    }
    str$free1_dx(&path);
    str$free1_dx(&err);
}

/* ======================================================================== */
/* HTTP.sys: URL ACLs and the SNI certificate binding                       */

/*
* Function: prefix_url
*
* Description: https://+:<port><path> (http://+: for the test configuration)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       u          dsc$descriptor *  -               IN/OUT
*       port       unsigned          -               IN
*       https      int               -               IN
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if u or path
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
static unsigned int prefix_url(struct dsc$descriptor *u, unsigned port, int https, const struct dsc$descriptor *path)
{
    DSC_IN(u);
    DSC_IN(path);
    static const $DESCRIPTOR(k_https, "https://+:");
    static const $DESCRIPTOR(k_http, "http://+:");
    unsigned int st = str$copy_dx(u, https ? &k_https : &k_http);
    if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(u, port);
    if ($VMS_STATUS_SUCCESS(st)) st = str$append(u, path);
    return st;
}

/*
* Function: listen_sddl
*
* Description: "D:(A;;GX;;;<sid>)": GX - listen on the prefix, nothing else
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  -               IN/OUT
*       sid_w      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w or sid_w
*               are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of sid_w strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int listen_sddl(struct dsc$descriptor *w, const struct dsc$descriptor *sid_w)
{
    DSC_IN(w);
    DSC_IN(sid_w);
    static const $DESCRIPTOR(k_head, "D:(A;;GX;;;");
    return sddl_with_sid(w, &k_head, sid_w);
}

/*
* Function: acl_one
*
* Description: reserve one URL prefix for wsddl, or (wsddl NULL) release it
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       u          dsc$descriptor *  const           IN
*       wsddl      dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if u, wsddl or
*               err are not a valid descriptor.
*               Changes the HTTP.sys configuration
*               (HttpDeleteServiceConfiguration, HttpSetServiceConfiguration).
*               Through say2: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int acl_one(const struct dsc$descriptor *u, const struct dsc$descriptor *wsddl, struct dsc$descriptor *err)
{
    DSC_IN(u);
    DSC_IN_OPT(wsddl);
    DSC_IN(err);
    static const $DESCRIPTOR(m_reserve, "cannot reserve the URL prefix");
    static const $DESCRIPTOR(m_reserved, "URL reserved for the service: ");
    HTTP_SERVICE_CONFIG_URLACL_SET set;
    $DESCRIPTOR_D(wu);
    ULONG rc;
    int ok = 1;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wu, u))) return 0;
    mem_fill(&set, 0, sizeof set);
    set.KeyDesc.pUrlPrefix = WBUF(&wu);
    /* replace whatever reservation exists for exactly this prefix */
    HttpDeleteServiceConfiguration(NULL, HttpServiceConfigUrlAclInfo, &set, sizeof set, NULL);
    if (wsddl) {
        set.ParamDesc.pStringSecurityDescriptor = WBUF(wsddl);
        rc = HttpSetServiceConfiguration(NULL, HttpServiceConfigUrlAclInfo, &set, sizeof set, NULL);
        if (rc != NO_ERROR) {
            win_error(err, &m_reserve, rc);
            ok = 0;
        } else {
            say2(&m_reserved, u);
        }
    }
    str$free1_dx(&wu);
    return ok;
}

/*
* Function: url_acl
*
* Description: The URL reservations of HTTP.sys for the three path prefixes the
*              server listens on, added for the service's SID or removed.
*              Reserved for that SID alone, so the service can listen without
*              being an administrator and no other account can take the
*              prefixes. All three are tried even after a failure: on removal,
*              as much as possible should be gone.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       port       unsigned          -               IN
*       https      int               -               IN
*       sid_w      dsc$descriptor *  const           IN
*       add        int               -               IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sid_w or err
*               are not a valid descriptor.
*               Through acl_one: writes files, pipes or devices; changes the
*               HTTP.sys configuration.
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
static int url_acl(unsigned port, int https, const struct dsc$descriptor *sid_w, int add, struct dsc$descriptor *err)
{
    DSC_IN_OPT(sid_w);
    DSC_IN(err);
    static const $DESCRIPTOR(p_hosting, "/hosting/");
    static const $DESCRIPTOR(p_oo, "/oo/");
    static const $DESCRIPTOR(p_op, "/op/");
    static const struct dsc$descriptor *const paths_[] = { &p_hosting, &p_oo, &p_op };
    static const $ARRAY(paths, paths_);
    $DESCRIPTOR_D(u);
    $DESCRIPTOR_D(wsddl);
    size_t i;
    int ok = 1, have = 0;
    if (sid_w && add) {
        if (!$VMS_STATUS_SUCCESS(listen_sddl(&wsddl, sid_w))) return 0;
        have = 1;
    }
    for (i = 0; i < arr_count(&paths); i++) {
        if (!$VMS_STATUS_SUCCESS(prefix_url(&u, port, https, (const struct dsc$descriptor *) arr_ptr(&paths, i))) ||
            !acl_one(&u, have ? &wsddl : NULL, err))
            ok = 0;
    }
    str$free1_dx(&wsddl);
    str$free1_dx(&u);
    return ok;
}

/*
* Function: release_roots
*
* Description: releases the reservations listed in StartPageUrls
*              (';'-separated); pos and next count from 1, as STR$POSITION does
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       list       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
*               a valid descriptor.
*               Through acl_one: writes files, pipes or devices; changes the
*               HTTP.sys configuration.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void release_roots(const struct dsc$descriptor *list)
{
    DSC_IN(list);
    static const $DESCRIPTOR(k_semi, ";");
    $DESCRIPTOR_D(err);
    int pos = 1, n = list->dsc$w_length;
    while (pos <= n) {
        int next = str$position(list, &k_semi, &pos);
        int end = next ? next : n + 1;
        struct dsc$descriptor item;
        dsc_part(&item, list, (size_t) (pos - 1), (size_t) (end - pos));
        if (item.dsc$w_length) acl_one(&item, NULL, &err);
        pos = end + 1;
    }
    str$free1_dx(&err);
}

/*
* Function: root_acls
*
* Description: The start page at "/": reserved for this server's own host names
*              (ExternalUrl, InternalUrl) as explicit-host prefixes,
*              https://oos.contoso.com:443/. HTTP.sys prefers those to weak
*              wildcards (an IIS site bound to "All Unassigned" registers the
*              weak wildcard, host "*" on port 443), and a site with another
*              host name is not affected - unlike a reservation of
*              https://+:443/, which would take the whole port from IIS. What
*              was reserved is kept in StartPageUrls, so a later install or the
*              uninstall releases exactly that, even after ExternalUrl has
*              changed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       port       unsigned          -               IN
*       https      int               -               IN
*       sid_w      dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sid_w or err
*               are not a valid descriptor.
*               Through acl_one, release_roots, set_str: writes files, pipes or
*               devices; changes the registry; changes the HTTP.sys
*               configuration.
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
static void root_acls(HKEY k, unsigned port, int https, const struct dsc$descriptor *sid_w,
                      struct dsc$descriptor *err)
{
    DSC_IN(sid_w);
    DSC_IN(err);
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_http, "http://");
    static const $DESCRIPTOR(k_lbr, "[");
    static const $DESCRIPTOR(k_rbr, "]");
    static const $DESCRIPTOR(k_none, "");
    static const $DESCRIPTOR(k_colon, ":");
    static const $DESCRIPTOR(k_slash, "/");
    static const $DESCRIPTOR(k_semi, ";");
    static const struct dsc$descriptor *const names_[] = { &rv_external_url, &rv_internal_url };
    static const $ARRAY(names, names_);    /* the two values, in this order */
    $DESCRIPTOR_D(old);
    $DESCRIPTOR_D(now);
    $DESCRIPTOR_D(u);
    $DESCRIPTOR_D(wsddl);
    int i, have;
    if (reg_get_str(k, &rv_start_urls, &old)) release_roots(&old);
    have = $VMS_STATUS_SUCCESS(listen_sddl(&wsddl, sid_w));
    for (i = 0; have && i < 2; i++) {
        $DESCRIPTOR_D(raw);
        $DESCRIPTOR_D(why);
        struct dsc$descriptor trimmed;
        url_t pu;
        url_init(&pu);
        if (reg_get_str(k, (const struct dsc$descriptor *) arr_ptr(&names, (size_t) i), &raw) && raw.dsc$w_length) {
            size_t n = raw.dsc$w_length;
            /* one trailing slash, as config_finish() tolerates it */
            dsc_part(&trimmed, &raw, 0, ch_at(&raw, n - 1) == '/' ? n - 1 : n);
            if (url_parse(&pu, &trimmed, &why)) {
                int v6 = pu.host_is_ip == 6;
                unsigned int st = str$concat(&u, https ? &k_https : &k_http, v6 ? &k_lbr : &k_none, &pu.host,
                                             v6 ? &k_rbr : &k_none, &k_colon, DSC_END);
                if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(&u, port);
                if ($VMS_STATUS_SUCCESS(st)) st = str$append(&u, &k_slash);
                /* InternalUrl with the same host: one reservation (now
                 * holds at most the ExternalUrl one at this point) */
                if ($VMS_STATUS_SUCCESS(st) && !(i == 1 && str$compare_eql(&now, &u) == 0) &&
                    acl_one(&u, &wsddl, err))
                    str$concat(&now, &now, now.dsc$w_length ? &k_semi : &k_none, &u, DSC_END);
            }
        }
        url_free(&pu);
        str$free1_dx(&raw);
        str$free1_dx(&why);
    }
    set_str(k, &rv_start_urls, &now);
    str$free1_dx(&wsddl);
    str$free1_dx(&old);
    str$free1_dx(&now);
    str$free1_dx(&u);
}

/*
* Function: net_port_put
*
* Description: Stores the port number port in the port field of a socket
*              address: its two bytes in network byte order, the high byte
*              first.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       field      USHORT *  -               IN/OUT
*       port       unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a port's byte order without a call into the socket library (htons)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void net_port_put(USHORT *field, unsigned port)
{
    /* written as the bytes they are, whatever the byte order of the
     * machine: a byte order is arithmetic, and no reason for a call into
     * the system (README, "Calls into the operating system") */
    struct dsc64$descriptor b;         /* the field's two bytes */
    dsc64_view(&b, field, sizeof *field);
    wr_be16(&b, 0, port & 0xFFFFu);
}

/*
* Function: net_port_get
*
* Description: The port number in the port field of a socket address, whose two
*              bytes are in network byte order (the high byte first).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       field      USHORT *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-11  Bruli       Claude       New: a port's byte order without a call into the socket library (ntohs)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned net_port_get(const USHORT *field)
{
    struct dsc64$descriptor b;         /* the field's two bytes */
    dsc64_view(&b, field, sizeof *field);
    return rd_be16(&b, 0);
}

/*
* Function: sni_key
*
* Description: The key of an SNI binding of HTTP.sys for host_w and port: the
*              host name and the IPv4 wildcard address with the port (the
*              address in sa, which k points into).
*
* Parameters:
*
*       Parameter  Datatype                           const/volatile  Input/Output/Both
*       k          HTTP_SERVICE_CONFIG_SSL_SNI_KEY *  -               OUT
*       sa         SOCKADDR_IN *                      -               OUT
*       port       unsigned                           -               IN
*       host_w     dsc$descriptor *                   const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host_w is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The port stored by net_port_put; htons is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
static void sni_key(HTTP_SERVICE_CONFIG_SSL_SNI_KEY *k, SOCKADDR_IN *sa, unsigned port,
                    const struct dsc$descriptor *host_w)
{
    DSC_IN(host_w);
    /* an SNI binding is keyed by host name and port; the address part is
     * the IPv4 wildcard */
    mem_fill(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    net_port_put(&sa->sin_port, port);
    mem_fill(k, 0, sizeof *k);
    mem_move(&k->IpPort, sa, sizeof *sa);
    k->Host = WBUF(host_w);
}

/*
* Function: cert_present
*
* Description: Is the certificate with this thumbprint in LocalMachine\My, with
*              a private key on this machine? Asked before anything is bound to
*              it: a server cannot answer a TLS handshake with a certificate
*              whose key it does not have, and the install should say so
*              instead of succeeding.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       hash       unsigned char[20]  const           IN
*       err        dsc$descriptor *   -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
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
static int cert_present(const unsigned char hash[20], struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const $DESCRIPTOR(m_store, "cannot open the LocalMachine\\My certificate store");
    static const $DESCRIPTOR(m_missing, "certificate not found in LocalMachine\\My");
    static const $DESCRIPTOR(m_key, "certificate has no private key on this machine");
    HCERTSTORE st = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                  CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_READONLY_FLAG | CERT_STORE_OPEN_EXISTING_FLAG,
                                  W(&w_store_my));
    CRYPT_HASH_BLOB blob;
    PCCERT_CONTEXT c;
    DWORD sz = 0;
    int ok = 0;
    if (!st) { str$copy_dx(err, &m_store); return 0; }
    blob.cbData = 20;
    blob.pbData = (BYTE *) hash;
    c = CertFindCertificateInStore(st, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SHA1_HASH, &blob, NULL);
    if (!c) str$copy_dx(err, &m_missing);
    else if (!CertGetCertificateContextProperty(c, CERT_KEY_PROV_INFO_PROP_ID, NULL, &sz)) str$copy_dx(err, &m_key);
    else ok = 1;
    if (c) CertFreeCertificateContext(c);
    CertCloseStore(st, 0);
    return ok;
}

/*
* Function: sni_bind
*
* Description: Binds the certificate with the SHA-1 hash hash to host:port in
*              HTTP.sys (SNI, the LocalMachine\My store, this product's
*              application id), replacing a binding of its own. 1 bound; 0
*              failed, the reason in err; -1 another application's binding
*              exists there (left alone, err says so).
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       host       dsc$descriptor *   const           IN
*       port       unsigned           -               IN
*       hash       unsigned char[20]  const           IN
*       err        dsc$descriptor *   -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host or err
*               are not a valid descriptor.
*               Changes the HTTP.sys configuration
*               (HttpDeleteServiceConfiguration, HttpSetServiceConfiguration).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int sni_bind(const struct dsc$descriptor *host, unsigned port, const unsigned char hash[20],
                    struct dsc$descriptor *err)
{
    DSC_IN(host);
    DSC_IN(err);
    static const $DESCRIPTOR(m_other, "an SSL binding of another application exists for this host name and port");
    static const $DESCRIPTOR(m_bind, "cannot bind the certificate");
    $DESCRIPTOR_D(wh);
    HTTP_SERVICE_CONFIG_SSL_SNI_SET set;
    HTTP_SERVICE_CONFIG_SSL_SNI_QUERY q;
    SOCKADDR_IN sa;
    /* the query result: a structure with its strings behind it, not text.
     * An array of 64-bit words, so that it is aligned for the structure
     * HTTP.sys writes into it and this code then reads through a pointer
     * of that type - a byte array promises no alignment at all */
    ULONGLONG out[512];
    ULONG got = 0, rc;
    int ret = 0;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wh, host))) return 0;
    mem_fill(&q, 0, sizeof q);
    q.QueryDesc = HttpServiceConfigQueryExact;
    sni_key(&q.KeyDesc, &sa, port, &wh);
    rc = HttpQueryServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &q, sizeof q, out, sizeof out, &got, NULL);
    if (rc == NO_ERROR) {
        const HTTP_SERVICE_CONFIG_SSL_SNI_SET *cur = (const HTTP_SERVICE_CONFIG_SSL_SNI_SET *) out;
        if (!mem_eq(&cur->ParamDesc.AppId, &g_appid, sizeof g_appid)) {
            /* IIS or another program serves this name: never taken over */
            str$copy_dx(err, &m_other);
            ret = -1;
            goto done;
        }
        mem_fill(&set, 0, sizeof set);
        sni_key(&set.KeyDesc, &sa, port, &wh);
        HttpDeleteServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &set, sizeof set, NULL);
    }
    mem_fill(&set, 0, sizeof set);
    sni_key(&set.KeyDesc, &sa, port, &wh);
    set.ParamDesc.SslHashLength = 20;
    set.ParamDesc.pSslHash = (PVOID) hash;
    set.ParamDesc.AppId = g_appid;
    set.ParamDesc.pSslCertStoreName = WBUF(&w_store_my);
    rc = HttpSetServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &set, sizeof set, NULL);
    if (rc != NO_ERROR) win_error(err, &m_bind, rc);
    else ret = 1;
done:
    str$free1_dx(&wh);
    return ret;
}

/*
* Function: sni_unbind
*
* Description: Removes the certificate binding for this name - but only one
*              this program made: the binding carries the application id of
*              whoever set it, and one with another id (IIS, another product)
*              is left alone.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       host       dsc$descriptor *  const           IN
*       port       unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host is not
*               a valid descriptor.
*               Changes the HTTP.sys configuration
*               (HttpDeleteServiceConfiguration).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void sni_unbind(const struct dsc$descriptor *host, unsigned port)
{
    DSC_IN(host);
    $DESCRIPTOR_D(wh);
    HTTP_SERVICE_CONFIG_SSL_SNI_SET set;
    HTTP_SERVICE_CONFIG_SSL_SNI_QUERY q;
    SOCKADDR_IN sa;
    ULONGLONG out[512];             /* 4096 bytes, aligned for the structure read from it */
    ULONG got = 0;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wh, host))) return;
    mem_fill(&q, 0, sizeof q);
    q.QueryDesc = HttpServiceConfigQueryExact;
    sni_key(&q.KeyDesc, &sa, port, &wh);
    if (HttpQueryServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &q, sizeof q, out, sizeof out, &got,
                                      NULL) == NO_ERROR &&
        mem_eq(&((const HTTP_SERVICE_CONFIG_SSL_SNI_SET *) out)->ParamDesc.AppId, &g_appid, sizeof g_appid)) {
        mem_fill(&set, 0, sizeof set);
        sni_key(&set.KeyDesc, &sa, port, &wh);
        HttpDeleteServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &set, sizeof set, NULL);
    }
    str$free1_dx(&wh);
}

/* ======================================================================== */
/* Windows Firewall                                                         */

/*
* Function: fw_remove
*
* Description: The firewall is a COM interface, and COM takes its strings as
*              BSTRs: allocated with SysAllocString, given back with
*              SysFreeString - the only allocator COM accepts for them, so not
*              the runtime's (dsc.h, "Memory"). Each one lives in the function
*              that made it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       rules      INetFwRules *     -               IN/OUT
*       name       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name is not
*               a valid descriptor.
*               Changes the firewall (INetFwRules_Remove).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void fw_remove(INetFwRules *rules, const struct dsc$descriptor *name)
{
    DSC_IN(name);
    BSTR b = SysAllocString(W(name));
    int i;
    /* Remove deletes one rule of that name per call */
    for (i = 0; i < 16 && b; i++) {
        INetFwRule *r = NULL;
        if (FAILED(INetFwRules_Item(rules, b, &r)) || !r) break;
        INetFwRule_Release(r);
        if (FAILED(INetFwRules_Remove(rules, b))) break;
    }
    SysFreeString(b);
}

/*
* Function: fw_add
*
* Description: inbound: allow TCP port; otherwise: block all outbound traffic
*              of program (a UTF-16 descriptor)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       rules      INetFwRules *     -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       desc       dsc$descriptor *  const           IN
*       inbound    int               -               IN
*       port       unsigned          -               IN
*       program    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, desc
*               or program are not a valid descriptor.
*               Changes the firewall (INetFwRules_Add).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int fw_add(INetFwRules *rules, const struct dsc$descriptor *name, const struct dsc$descriptor *desc,
                  int inbound, unsigned port, const struct dsc$descriptor *program)
{
    DSC_IN(name);
    DSC_IN(desc);
    DSC_IN_OPT(program);
    INetFwRule *r = NULL;
    BSTR bn = SysAllocString(W(name)), bd = SysAllocString(W(desc)), bg = SysAllocString(W(&w_fw_grp));
    BSTR bp = NULL, bport = NULL;
    HRESULT hr;
    int ok = 0;
    if (!bn || !bd || !bg) goto done;
    hr = CoCreateInstance(&clsid_NetFwRule, NULL, CLSCTX_INPROC_SERVER, &iid_INetFwRule, (void **) &r);
    if (FAILED(hr) || !r) goto done;
    INetFwRule_put_Name(r, bn);
    INetFwRule_put_Description(r, bd);
    INetFwRule_put_Grouping(r, bg);
    INetFwRule_put_Profiles(r, NET_FW_PROFILE2_ALL);
    if (inbound) {
        /* the port as text: decimal into UTF-8, then UTF-16 for the BSTR */
        $DESCRIPTOR_D(t);
        $DESCRIPTOR_D(wt);
        if ($VMS_STATUS_SUCCESS(dsc_append_u64(&t, port)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wt, &t)))
            bport = SysAllocString(W(&wt));
        str$free1_dx(&t);
        str$free1_dx(&wt);
        if (!bport) goto done;
        INetFwRule_put_Protocol(r, NET_FW_IP_PROTOCOL_TCP);
        INetFwRule_put_LocalPorts(r, bport);
        INetFwRule_put_Direction(r, NET_FW_RULE_DIR_IN);
        INetFwRule_put_Action(r, NET_FW_ACTION_ALLOW);
    } else {
        bp = SysAllocString(W(program));
        if (!bp) goto done;
        INetFwRule_put_ApplicationName(r, bp);
        /* no protocol set: a new rule applies to any protocol */
        INetFwRule_put_Direction(r, NET_FW_RULE_DIR_OUT);
        INetFwRule_put_Action(r, NET_FW_ACTION_BLOCK);
    }
    INetFwRule_put_Enabled(r, VARIANT_TRUE);
    ok = SUCCEEDED(INetFwRules_Add(rules, r));
done:
    if (r) INetFwRule_Release(r);
    SysFreeString(bn); SysFreeString(bd); SysFreeString(bg); SysFreeString(bp); SysFreeString(bport);
    return ok;
}

/*
* Function: firewall
*
* Description: The Windows Firewall rules of the server: the existing two
*              removed, and with add the two new ones - HTTPS in, on port, for
*              HTTP.sys, and the LibreOffice worker (lokworker.exe next to the
*              program) blocked from connecting anywhere. 1, or 0 with the
*              reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       add        int               -               IN
*       port       unsigned          -               IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Through exe_path, fw_add, fw_remove: changes buf; changes the
*               firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int firewall(int add, unsigned port, struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const DESCRIPTOR_W(w_in_desc, L"HTTPS for the Open Office Online Server (HTTP.sys)");
    static const DESCRIPTOR_W(w_out_desc, L"The LibreOffice worker must never connect anywhere");
    static const $DESCRIPTOR(k_worker, "lokworker.exe");
    static const $DESCRIPTOR(m_fw, "Windows Firewall not available");
    static const $DESCRIPTOR(m_add, "cannot add the firewall rules");
    INetFwPolicy2 *pol = NULL;
    INetFwRules *rules = NULL;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    $DESCRIPTOR_D(exe);
    $DESCRIPTOR_D(worker);
    $DESCRIPTOR_D(wworker);
    int ok = 0, dir;
    /* lokworker.exe next to wopisvc.exe: the directory ends at the last
     * backslash, at 1-based position dir */
    if (!exe_path(&exe) || (dir = dsc_rposition(&exe, '\\')) == 0) goto done;
    {
        struct dsc$descriptor d;
        dsc_part(&d, &exe, 0, (size_t) dir);
        if (!$VMS_STATUS_SUCCESS(str$concat(&worker, &d, &k_worker, DSC_END)) ||
            !$VMS_STATUS_SUCCESS(dsc_to_w(&wworker, &worker)))
            goto done;
    }
    if (FAILED(CoCreateInstance(&clsid_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &iid_INetFwPolicy2, (void **) &pol)) ||
        FAILED(INetFwPolicy2_get_Rules(pol, &rules))) {
        str$copy_dx(err, &m_fw);
        goto done;
    }
    fw_remove(rules, &w_fw_in);
    fw_remove(rules, &w_fw_out);
    if (add) {
        if (!fw_add(rules, &w_fw_in, &w_in_desc, 1, port, NULL) ||
            !fw_add(rules, &w_fw_out, &w_out_desc, 0, 0, &wworker)) {
            str$copy_dx(err, &m_add);
            goto done;
        }
    }
    ok = 1;
done:
    if (rules) INetFwRules_Release(rules);
    if (pol) INetFwPolicy2_Release(pol);
    if (SUCCEEDED(init)) CoUninitialize();
    str$free1_dx(&exe);
    str$free1_dx(&worker);
    str$free1_dx(&wworker);
    return ok;
}

/*
* Function: append_hresult
*
* Description: "0x" and eight hex digits: how COM errors are written and
*              searched for
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       hr         HRESULT           -               IN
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
static void append_hresult(struct dsc$descriptor *out, HRESULT hr)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_hex, "0x");
    unsigned char b_[4];
    struct dsc64$descriptor b;         /* the four bytes, the highest first */
    struct dsc$descriptor four;
    dsc64_view(&b, b_, sizeof b_);
    wr_be32(&b, 0, (uint32_t) (unsigned long) hr);
    str$append(out, &k_hex);
    dsc_view(&four, b_, sizeof b_);
    dsc_append_hex(out, &four);
}

/*
* Function: setup_fw_check
*
* Description: setup_fw_check() - is the worker cut off from the network right
*              now?
*
*              The block is a Windows Firewall rule on the worker program
*              (firewall() above), and a rule is only as good as the firewall
*              around it:
*                - the firewall can be switched off for the network profile in use;
*                - Group Policy can tell a server to ignore local rules, which is what
*                  ours is;
*                - the rule can be disabled or deleted, or the product moved.
*              In each case LibreOffice could again be made to fetch what a
*              document points to, and nothing would show it. The service asks
*              at every start.
*
*              Group Policy is taken into account where it can be: whether the
*              firewall is on is the policy's word if it has one
*              (EnableFirewall below
*              HKLM\SOFTWARE\Policies\Microsoft\WindowsFirewall), otherwise the
*              local setting - INetFwPolicy2 reports the local one only. What
*              cannot be seen is a rule with the same effect that comes from
*              Group Policy (the API reads the local rule store). Where policy
*              makes local rules ineffective the answer is therefore "cannot
*              tell" with the request to check the policy, not "no".
*
*              report: one line for the log. A log text: STR$ statuses are not
*              checked.
*
* Parameters:
*
*       Parameter    Datatype          const/volatile  Input/Output/Both
*       worker_path  dsc$descriptor *  const           IN
*       report       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if worker_path
*               or report are not a valid descriptor.
*               Can give the memory of report back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_fw_check(const struct dsc$descriptor *worker_path, struct dsc$descriptor *report)
{
    DSC_IN(worker_path);
    DSC_IN(report);
    static const $DESCRIPTOR(m_ok, "network block of the worker in effect: Windows Firewall is on for the active "
                                   "network profile and blocks all outbound traffic of ");
    static const $DESCRIPTOR(m_no, "network block of the worker NOT in effect: ");
    static const $DESCRIPTOR(m_unknown, "network block of the worker could not be verified: ");
    static const $DESCRIPTOR(m_ask, "Windows Firewall could not be asked (error ");
    static const $DESCRIPTOR(m_ask_end, ")");
    static const $DESCRIPTOR(m_off, "Windows Firewall is switched off for an active network profile. Switch it "
                                    "on - until then a document can make LibreOffice fetch from the network");
    static const $DESCRIPTOR(m_policy, "Group Policy controls the firewall of an active network profile, and local "
                                       "rules - such as the one this product installs - do not take effect "
                                       "there. The policy itself has to block all outbound traffic of ");
    static const DESCRIPTOR_W(w_pol_domain, L"SOFTWARE\\Policies\\Microsoft\\WindowsFirewall\\DomainProfile");
    static const DESCRIPTOR_W(w_pol_private, L"SOFTWARE\\Policies\\Microsoft\\WindowsFirewall\\PrivateProfile");
    static const DESCRIPTOR_W(w_pol_public, L"SOFTWARE\\Policies\\Microsoft\\WindowsFirewall\\PublicProfile");
    static const DESCRIPTOR_W(w_enable, L"EnableFirewall");
    static const $DESCRIPTOR(m_missing, "the firewall rule \"Open Office Online Server worker (block outbound)\" "
                                        "is missing");
    static const $DESCRIPTOR(m_disabled, "the firewall rule \"Open Office Online Server worker (block outbound)\" "
                                         "is disabled");
    static const $DESCRIPTOR(m_changed, "the firewall rule \"Open Office Online Server worker (block outbound)\" "
                                        "has been changed and no longer blocks outbound traffic on every active "
                                        "network profile");
    static const $DESCRIPTOR(m_program, "the firewall rule \"Open Office Online Server worker (block outbound)\" "
                                        "is for another program than the worker in use, ");
    static const $DESCRIPTOR(m_repair, ". Run \"wopisvc install\" (or repair the installation) to restore it");
    INetFwPolicy2 *pol = NULL;
    INetFwRules *rules = NULL;
    INetFwRule *rule = NULL;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED), hr;
    BSTR name = SysAllocString(W(&w_fw_out)), app = NULL;
    $DESCRIPTOR_D(wworker);
    long active = 0, rule_profiles = 0;
    NET_FW_MODIFY_STATE ms = NET_FW_MODIFY_STATE_OK;
    NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_IN;
    NET_FW_ACTION act = NET_FW_ACTION_ALLOW;
    VARIANT_BOOL on = VARIANT_FALSE;
    const struct dsc$descriptor *fault = NULL;
    int result = -1, bit;

    str$free1_dx(report);
    hr = name && $VMS_STATUS_SUCCESS(dsc_to_w(&wworker, worker_path)) ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr))
        hr = CoCreateInstance(&clsid_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &iid_INetFwPolicy2, (void **) &pol);
    if (SUCCEEDED(hr)) hr = INetFwPolicy2_get_CurrentProfileTypes(pol, &active);
    if (SUCCEEDED(hr)) hr = INetFwPolicy2_get_LocalPolicyModifyState(pol, &ms);
    if (SUCCEEDED(hr)) hr = INetFwPolicy2_get_Rules(pol, &rules);
    if (FAILED(hr)) {
        str$concat(report, &m_unknown, &m_ask, DSC_END);
        append_hresult(report, hr);
        str$append(report, &m_ask_end);
        goto done;
    }
    /* the firewall itself: on for every profile that is active (a server
     * with two networks can have two) */
    for (bit = NET_FW_PROFILE2_DOMAIN; bit <= NET_FW_PROFILE2_PUBLIC; bit <<= 1) {
        const struct dsc$descriptor *pk = bit == NET_FW_PROFILE2_DOMAIN ? &w_pol_domain :
                                          bit == NET_FW_PROFILE2_PRIVATE ? &w_pol_private : &w_pol_public;
        HKEY k = NULL;
        unsigned by_policy = 2;                    /* 2: the policy says nothing */
        if (!(active & bit)) continue;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(pk), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
            by_policy = get_dw(k, &w_enable, 2);
            RegCloseKey(k);
        }
        on = VARIANT_FALSE;
        if (by_policy == 0 ||
            (by_policy == 2 && (FAILED(INetFwPolicy2_get_FirewallEnabled(pol, (NET_FW_PROFILE_TYPE2) bit, &on)) ||
                                on == VARIANT_FALSE))) {
            str$concat(report, &m_no, &m_off, DSC_END);
            result = 0;
            goto done;
        }
    }
    if (ms == NET_FW_MODIFY_STATE_GP_OVERRIDE) {
        str$concat(report, &m_unknown, &m_policy, worker_path, DSC_END);
        goto done;
    }
    /* our rule: there, enabled, outbound, blocking, on the active profiles,
     * and for the program the service starts */
    if (FAILED(INetFwRules_Item(rules, name, &rule)) || !rule) fault = &m_missing;
    else if (FAILED(INetFwRule_get_Enabled(rule, &on)) || on == VARIANT_FALSE) fault = &m_disabled;
    else if (FAILED(INetFwRule_get_Direction(rule, &dir)) || dir != NET_FW_RULE_DIR_OUT ||
             FAILED(INetFwRule_get_Action(rule, &act)) || act != NET_FW_ACTION_BLOCK ||
             FAILED(INetFwRule_get_Profiles(rule, &rule_profiles)) || (rule_profiles & active) != active)
        fault = &m_changed;
    else if (FAILED(INetFwRule_get_ApplicationName(rule, &app)) || !app ||
             CompareStringOrdinal(app, -1, W(&wworker), -1, TRUE) != CSTR_EQUAL)
        fault = &m_program;
    if (fault) {
        str$concat(report, &m_no, fault, DSC_END);
        if (fault == &m_program) str$append(report, worker_path);
        str$append(report, &m_repair);
        result = 0;
        goto done;
    }
    str$concat(report, &m_ok, worker_path, DSC_END);
    result = 1;
done:
    SysFreeString(app);
    SysFreeString(name);
    if (rule) INetFwRule_Release(rule);
    if (rules) INetFwRules_Release(rules);
    if (pol) INetFwPolicy2_Release(pol);
    if (SUCCEEDED(init)) CoUninitialize();
    str$free1_dx(&wworker);
    return result;
}

/*
* Function: http_cfg_begin
*
* Description: HttpSetServiceConfiguration & co. need the HTTP API initialised
*              for configuration (not for serving)
*
* Parameters:
*
*       None
*
* Side effects: Changes the HTTP.sys configuration (HttpInitialize).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int http_cfg_begin(void)
{
    HTTPAPI_VERSION v = HTTPAPI_VERSION_2;
    return HttpInitialize(v, HTTP_INITIALIZE_CONFIG, NULL) == NO_ERROR;
}

/*
* Function: http_cfg_end
*
* Description: Ends the use of HTTP.sys's configuration interface
*              (HttpTerminate).
*
* Parameters:
*
*       None
*
* Side effects: Changes the HTTP.sys configuration (HttpTerminate).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void http_cfg_end(void)
{
    HttpTerminate(HTTP_INITIALIZE_CONFIG, NULL);
}

/* ======================================================================== */
/* fonts: install admin-provided font files so documents render with the
 * fonts they name, and set GDI font substitutes for ones not installed    */

static const DESCRIPTOR_W(w_fonts_key, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts");
static const DESCRIPTOR_W(w_subst_key, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes");

/*
* Function: font_file_ok
*
* Description: true if the file begins with an sfnt font signature
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path_w     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path_w is
*               not a valid descriptor.
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int font_file_ok(const struct dsc$descriptor *path_w)
{
    DSC_IN(path_w);
    HANDLE h = CreateFileW(W(path_w), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    unsigned char head[16];
    struct dsc$descriptor first;
    DWORD got = 0;
    int ok = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    /* what was read, as a string: the count ReadFile returned, checked
     * against the block it was given */
    if (ReadFile(h, head, sizeof head, &got, NULL) && got <= sizeof head &&
        $VMS_STATUS_SUCCESS(dsc_view(&first, head, got)))
        ok = font_sfnt_kind(&first) != FONT_NONE;
    CloseHandle(h);
    return ok;
}

/*
* Function: install_fonts
*
* Description: copy every real font file from the admin's directory into the
*              system font store, register it so it survives a reboot, and load
*              it now. Best effort: a bad file is skipped, never fatal to the
*              install.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
*               Creates, moves or deletes files and directories (CopyFileW).
*               Changes the registry (RegSetValueExW).
*               Through font_file_ok, say, say2: writes files, pipes or
*               devices; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The cases of an entry are branches; no jumps to the end of the loop
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void install_fonts(const struct dsc$descriptor *dir)
{
    DSC_IN(dir);
    static const $DESCRIPTOR(k_sep, "\\");
    static const $DESCRIPTOR(k_glob, "\\*");
    static const $DESCRIPTOR(m_none, "no FontsDir configured: documents use the fonts already on the server");
    static const $DESCRIPTOR(m_opendir, "fonts: cannot read FontsDir");
    static const $DESCRIPTOR(m_skip, "fonts: skipped (not a font file): ");
    static const $DESCRIPTOR(m_count, "fonts installed: ");
    static const $DESCRIPTOR(k_marker, " (Open Office Online Server)");
    $DESCRIPTOR_D(glob);
    $DESCRIPTOR_D(wglob);
    $DESCRIPTOR_D(destdir);
    WIN32_FIND_DATAW fd;
    HANDLE find;
    HKEY fk = NULL;
    PWSTR fonts = NULL;
    int n = 0;

    if (!dir->dsc$w_length) { say(&m_none); return; }
    /* the system Fonts directory (FOLDERID_Fonts) - COM's memory, given
     * back with CoTaskMemFree on both paths, also after a failure (the
     * function may have allocated); dsc.h, "Memory" */
    if (SHGetKnownFolderPath(&FOLDERID_Fonts, 0, NULL, &fonts) != S_OK ||
        !$VMS_STATUS_SUCCESS(dsc_from_w(&destdir, fonts, -1))) {
        CoTaskMemFree(fonts);
        say(&m_opendir);
        return;
    }
    CoTaskMemFree(fonts);
    RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_fonts_key), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &fk);
    if (!$VMS_STATUS_SUCCESS(str$concat(&glob, dir, &k_glob, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wglob, &glob))) {
        if (fk) RegCloseKey(fk);
        str$free1_dx(&destdir); str$free1_dx(&glob); str$free1_dx(&wglob);
        return;
    }
    find = FindFirstFileW(W(&wglob), &fd);
    if (find == INVALID_HANDLE_VALUE) say(&m_opendir);
    else {
        do {
            $DESCRIPTOR_D(name);
            $DESCRIPTOR_D(src);
            $DESCRIPTOR_D(wsrc);
            $DESCRIPTOR_D(dest);
            $DESCRIPTOR_D(wdest);
            /* a folder is not looked into; an entry whose name or path
             * cannot be had is passed over */
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                $VMS_STATUS_SUCCESS(dsc_from_w(&name, fd.cFileName, -1)) &&
                $VMS_STATUS_SUCCESS(str$concat(&src, dir, &k_sep, &name, DSC_END)) &&
                $VMS_STATUS_SUCCESS(dsc_to_w(&wsrc, &src))) {
                if (!font_file_ok(&wsrc)) {
                    say2(&m_skip, &name);
                } else if ($VMS_STATUS_SUCCESS(str$concat(&dest, &destdir, &k_sep, &name, DSC_END)) &&
                           $VMS_STATUS_SUCCESS(dsc_to_w(&wdest, &dest)) && CopyFileW(W(&wsrc), W(&wdest), FALSE)) {
                    AddFontResourceW(W(&wdest));
                    /* registry value "<file> (Open Office Online Server)" =
                     * filename, so the font is loaded again at every boot */
                    if (fk) {
                        $DESCRIPTOR_D(vn);
                        $DESCRIPTOR_D(wvn);
                        if ($VMS_STATUS_SUCCESS(str$concat(&vn, &name, &k_marker, DSC_END)) &&
                            $VMS_STATUS_SUCCESS(dsc_to_w(&wvn, &vn)))
                            RegSetValueExW(fk, W(&wvn), 0, REG_SZ, (const BYTE *) fd.cFileName,
                                           (DWORD) ((wz_len(fd.cFileName, sizeof fd.cFileName / sizeof(wchar_t)) + 1) *
                                                    sizeof(wchar_t)));
                        str$free1_dx(&vn); str$free1_dx(&wvn);
                    }
                    n++;
                }
            }
            str$free1_dx(&name); str$free1_dx(&src); str$free1_dx(&wsrc);
            str$free1_dx(&dest); str$free1_dx(&wdest);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (fk) RegCloseKey(fk);
    /* tell running programs the font set changed (no reboot needed to use
     * the fonts this session) */
    if (n) SendMessageTimeoutW(HWND_BROADCAST, WM_FONTCHANGE, 0, 0, SMTO_ABORTIFHUNG, 1000, NULL);
    { $DESCRIPTOR_D(c); dsc_append_u64(&c, (uint64_t) n); say2(&m_count, &c); str$free1_dx(&c); }
    str$free1_dx(&destdir); str$free1_dx(&glob); str$free1_dx(&wglob);
}

/*
* Function: install_font_aliases
*
* Description: GDI FontSubstitutes: map a named font to a substitute (add), or
*              remove the mappings we set (uninstall). aliases is "From=To;
*              From2=To2".
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       aliases    dsc$descriptor *  const           IN
*       add        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if aliases is
*               not a valid descriptor.
*               Changes the registry (RegDeleteValueW, RegSetValueExW).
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
static void install_font_aliases(const struct dsc$descriptor *aliases, int add)
{
    DSC_IN(aliases);
    HKEY sk = NULL;
    int pos = 0;
    struct dsc$descriptor from, to;
    if (!aliases->dsc$w_length) return;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_subst_key), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &sk) != ERROR_SUCCESS)
        return;
    while (font_alias_next(aliases, &pos, &from, &to)) {
        $DESCRIPTOR_D(wf);
        $DESCRIPTOR_D(wt);
        if ($VMS_STATUS_SUCCESS(dsc_to_w(&wf, &from))) {
            if (add) {
                if ($VMS_STATUS_SUCCESS(dsc_to_w(&wt, &to)))
                    RegSetValueExW(sk, W(&wf), 0, REG_SZ, (const BYTE *) W(&wt),
                                   (DWORD) ((wz_len(W(&wt), WZ_MAX) + 1) * sizeof(wchar_t)));
            } else {
                RegDeleteValueW(sk, W(&wf));
            }
        }
        str$free1_dx(&wf); str$free1_dx(&wt);
    }
    RegCloseKey(sk);
}

/*
 * setup_fonts_session() - the fonts of this server, in the session of the
 * service
 *
 * A program can draw with a font that Windows has loaded into its
 * session - and Windows loads the fonts that are installed for all users
 * (the files in its Fonts directory, listed under ...\CurrentVersion\Fonts
 * in HKEY_LOCAL_MACHINE) into a session when the session begins. The
 * session of the services begins when Windows starts. A font that an
 * administrator installs for all users afterwards is loaded into his own
 * session, by the program he installs it with, and into no other: he
 * sees it in every program he starts, LibreOffice included, and the
 * workers, which run in the session of the service, do not have it until
 * Windows has been started again ("Font Installation and Deletion" in
 * Microsoft's documentation of GDI says so in its own words: available in
 * the current session, in other sessions after a reboot).
 *
 * So the service asks for them itself: before each self-test - at its
 * start, and when "wopisvc selftest" asks for one - it has Windows load
 * every font file of that list into its own session. For a font that is
 * loaded already this adds a count and nothing else; for one that is
 * not, it is what the next start of Windows would have done. The same
 * goes for the fonts "wopisvc install" copied from FontsDir, which it
 * could only load into the session it ran in.
 *
 * What this does not reach: a font installed for one user ("Install" in
 * the menu of a font file, as opposed to "Install for all users"). It is
 * listed in that user's part of the registry and kept in his profile,
 * neither of which is the service's to read. README, "Fonts".
 *
 * Nothing is taken back, neither when the service stops nor before the
 * list is gone through again: the session holds what it would hold after
 * a start of Windows, each font counted once more per time.
 *
 * report (class D): one line for the log. paths, where it is given,
 * receives the path of every font file that was loaded, a line feed
 * after each: the service's first run hands them to app_webfonts(), which
 * makes the copies the pages of OneNote views are given - the same fonts
 * the workers have, and no second walk through the registry. Callable
 * from the service: it reads the list and loads fonts, it changes nothing
 * that stays.
 */
#define FONTS_SESSION_MAX 8192u     /* entries looked at: a guard, not a limit
                                       a server comes near                  */
#define FONTS_SESSION_NAMED 5u      /* files named in the line if they could
                                       not be loaded                        */
/*
* Function: setup_fonts_session
*
* Description: Has Windows load the fonts that are installed for all users into
*              the session of the caller - for the service, whose session has
*              only those that were installed when Windows started. report
*              (class D): one line for the log. paths, if given: the path of
*              each file that was loaded is appended, a line feed after it.
*              Callable from the service, any number of times.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       report     dsc$descriptor *  -               IN/OUT
*       paths      buf *             -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if paths is not
*               a valid buf.
*               Can give the memory of report back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       An entry without a file name is a branch; no jump to the end of the loop
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       Can say which files it loaded (paths): the web fonts are made from them
*
* Copyright: (C) Bruli, 2026
*
*/
void setup_fonts_session(struct dsc$descriptor *report, buf *paths)
{
    DSC_IN(report);
    BLK_IN_OPT(paths, buf);
    static const $DESCRIPTOR(k_nl, "\n");
    static const $DESCRIPTOR(k_sep, "\\");
    static const $DESCRIPTOR(k_fontsdir, "\\Fonts");
    static const $DESCRIPTOR(k_pathchars, "\\/:");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(m_key, "fonts: the list of the fonts installed on this server cannot be read; "
                                    "the workers have the fonts Windows loaded when it started");
    static const $DESCRIPTOR(m_lead, "fonts: ");
    static const $DESCRIPTOR(m_have, " font files are installed for all users of this server; the workers "
                                     "can use them");
    static const $DESCRIPTOR(m_failed, " more are listed and could not be loaded: ");
    static const $DESCRIPTOR(m_others, " and others");
    static const $DESCRIPTOR(k_semi, "; ");
    HKEY fk = NULL;
    $DESCRIPTOR_D(wdir);
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(wname);
    $DESCRIPTOR_D(wfile);
    $DESCRIPTOR_D(bad);
    DWORD i;
    UINT n;
    unsigned loaded = 0, failed = 0;

    str$free1_dx(report);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_fonts_key), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &fk) !=
        ERROR_SUCCESS) {
        str$copy_dx(report, &m_key);
        return;
    }
    /* <Windows>\Fonts: where a file is that the list names without a
     * path. The directory of this Windows, not one that a session of
     * Remote Desktop Services may be given in its place. */
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&wdir, 300))) goto out;
    n = GetSystemWindowsDirectoryW(WBUF(&wdir), WCHARS(&wdir));
    if (!n || n >= WCHARS(&wdir) || !$VMS_STATUS_SUCCESS(dsc_from_wd(&dir, &wdir, (int) n)) ||
        !$VMS_STATUS_SUCCESS(str$append(&dir, &k_fontsdir)))
        goto out;
    /* An entry is the name of a font and its file: "Arial (TrueType)" and
     * "arial.ttf". The buffers hold more than Windows writes there; an
     * entry that does not fit is not a font's. */
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&wname, 512)) || !$VMS_STATUS_SUCCESS(dsc_get_w(&wfile, 1024))) goto out;
    for (i = 0; i < FONTS_SESSION_MAX && !plat_stopping(); i++) {
        DWORD nn = WCHARS(&wname), nb = (WCHARS(&wfile) - 1) * (DWORD) sizeof(wchar_t), type = 0;
        LONG r = RegEnumValueW(fk, i, WBUF(&wname), &nn, NULL, &type, (BYTE *) WBUF(&wfile), &nb);
        $DESCRIPTOR_D(file);
        $DESCRIPTOR_D(path);
        $DESCRIPTOR_D(wpath);
        int own_path, ok = 0;
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r == ERROR_MORE_DATA) continue;
        if (r != ERROR_SUCCESS) break;
        if (type != REG_SZ || nb < sizeof(wchar_t)) continue;
        /* a string in the registry need not end in a NUL; there is room
         * for one behind what was read */
        w_put(&wfile, nb / sizeof(wchar_t), 0);
        /* an entry that names no file, or whose file name cannot be had, is
         * passed over */
        if ($VMS_STATUS_SUCCESS(dsc_from_wd(&file, &wfile, -1)) && file.dsc$w_length) {
            /* a file that is elsewhere is listed with its path */
            own_path = str$find_first_in_set(&file, &k_pathchars) != 0;
            if (own_path ? $VMS_STATUS_SUCCESS(str$copy_dx(&path, &file))
                         : $VMS_STATUS_SUCCESS(str$concat(&path, &dir, &k_sep, &file, DSC_END)))
                ok = $VMS_STATUS_SUCCESS(dsc_to_w(&wpath, &path)) && AddFontResourceW(W(&wpath)) > 0;
            if (ok) {
                loaded++;
                /* where the font's file is, for whoever asked (the web
                 * fonts of the OneNote page, app_webfonts) */
                if (paths) {
                    buf_append(paths, &path);
                    buf_append(paths, &k_nl);
                }
            } else {
                /* a file that is gone, or not a font Windows takes: the
                 * list has such entries on many machines, and the start of
                 * Windows skips them the same way */
                if (failed < FONTS_SESSION_NAMED) {
                    if (bad.dsc$w_length) str$append(&bad, &k_comma);
                    str$append(&bad, &file);
                }
                failed++;
            }
        }
        str$free1_dx(&file);
        str$free1_dx(&path);
        str$free1_dx(&wpath);
    }
    str$copy_dx(report, &m_lead);
    dsc_append_u64(report, loaded);
    str$append(report, &m_have);
    if (failed) {
        str$append(report, &k_semi);
        dsc_append_u64(report, failed);
        str$concat(report, report, &m_failed, &bad, DSC_END);
        if (failed > FONTS_SESSION_NAMED) str$append(report, &m_others);
    }
out:
    RegCloseKey(fk);
    if (!report->dsc$w_length) str$copy_dx(report, &m_key);
    str$free1_dx(&wdir);
    str$free1_dx(&dir);
    str$free1_dx(&wname);
    str$free1_dx(&wfile);
    str$free1_dx(&bad);
}

/*
* Function: fonts_user_note
*
* Description: The fonts Windows has for the user who runs this command and for
*              nobody else - said by "wopisvc selftest", after what the service
*              found.
*
*              They are the ones setup_fonts_session() cannot reach, and the
*              service cannot even know of: listed in that user's part of the
*              registry, kept in his profile. This command can. It runs as the
*              administrator who types it - who is, more often than not, the
*              one who installed the fonts a moment ago, sees them in every
*              program he starts, and wonders why the server draws with others.
*              So it looks into its own HKEY_CURRENT_USER and says how many
*              there are, the first few by name, and the two ways out: for all
*              users, or as files in the server's own directory of fonts
*              (app.c, "the fonts the server keeps for its documents").
*
*              Nothing is printed where there are none - which is every run by
*              another account, the installer's included.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Through say: writes files, pipes or devices.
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
static void fonts_user_note(const config *c)
{
    BLK_IN(c, config);
    static const $DESCRIPTOR(m_lead, "fonts: ");
    static const $DESCRIPTOR(m_one, " font is installed only for the user who runs this command, and the service "
                                    "does not have it: ");
    static const $DESCRIPTOR(m_many, " fonts are installed only for the user who runs this command, and the "
                                     "service does not have them: ");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_next, "\", \"");
    static const $DESCRIPTOR(m_others, " and others");
    static const $DESCRIPTOR(m_how, ". Windows does that with \"Install\"; \"Install for all users\" is the other "
                                    "one. Install them that way, or copy their files - they are in "
                                    "%LOCALAPPDATA%\\Microsoft\\Windows\\Fonts - into ");
    HKEY k = NULL;
    $DESCRIPTOR_D(wname);
    $DESCRIPTOR_D(line);
    $DESCRIPTOR_D(dir);
    DWORD i, values = 0;
    unsigned named = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, W(&w_fonts_key), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    if (RegQueryInfoKeyW(k, NULL, NULL, NULL, NULL, NULL, NULL, &values, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
        values = 0;
    if (!values || !$VMS_STATUS_SUCCESS(dsc_get_w(&wname, 512))) goto out;
    str$copy_dx(&line, &m_lead);
    dsc_append_u64(&line, values);
    str$append(&line, values == 1 ? &m_one : &m_many);
    /* an entry is the name of a font, as in the list for all users:
     * "Bembo (TrueType)" */
    for (i = 0; i < values && named < FONTS_SESSION_NAMED; i++) {
        DWORD nn = WCHARS(&wname);
        $DESCRIPTOR_D(name);
        $DESCRIPTOR_D(clean);
        if (RegEnumValueW(k, i, WBUF(&wname), &nn, NULL, NULL, NULL, NULL) == ERROR_SUCCESS && nn &&
            $VMS_STATUS_SUCCESS(dsc_from_wd(&name, &wname, (int) nn)) &&
            $VMS_STATUS_SUCCESS(log_clean(&clean, &name, 120))) {
            str$concat(&line, &line, named ? &k_next : &k_quote, &clean, DSC_END);
            named++;
        }
        str$free1_dx(&name);
        str$free1_dx(&clean);
    }
    if (named) str$append(&line, &k_quote);
    if (values > named) str$append(&line, &m_others);
    str$append(&line, &m_how);
    if (app_fonts_dir(c, &dir)) str$append(&line, &dir);
    say(&line);
out:
    RegCloseKey(k);
    str$free1_dx(&wname);
    str$free1_dx(&line);
    str$free1_dx(&dir);
}

/* ======================================================================== */

/* an installation nobody configured: its names and its certificate         */

/* the friendly name the certificate dialog of Windows shows */
static const DESCRIPTOR_W(w_tls_friendly, L"Open Office Online Server (self-signed)");
/* the key of such a certificate: "<this><time of creation, hex>". The
 * name is also how setup knows a certificate of its own making again
 * (selfsigned_own). */
static const $DESCRIPTOR(k_tls_keyname, "Open Office Online Server TLS ");
#define SELFSIGNED_DAYS  730u      /* valid for two years                  */
#define SELFSIGNED_RENEW 30u       /* install makes a new one this many
                                      days before the end                  */

/*
* Function: https_url
*
* Description: "https://<name>", with ":<port>" for another port than 443
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       port       unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or name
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
static unsigned int https_url(struct dsc$descriptor *out, const struct dsc$descriptor *name, unsigned port)
{
    DSC_IN(out);
    DSC_IN(name);
    static const $DESCRIPTOR(k_https, "https://");
    static const $DESCRIPTOR(k_colon, ":");
    unsigned int st = str$concat(out, &k_https, name, DSC_END);
    if ($VMS_STATUS_SUCCESS(st) && port != 443) st = str$append(out, &k_colon);
    if ($VMS_STATUS_SUCCESS(st) && port != 443) st = dsc_append_u64(out, port);
    return st;
}

/*
* Function: name_usable
*
* Description: Is this a name the server can work with: what the URL parser
*              takes as the host of a URL (ASCII letters, digits, '-', '_' and
*              dots), and not an address? Windows allows more in a computer
*              name than that - other letters, for one - and neither a setting
*              nor a certificate is made from such a name.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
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
static int name_usable(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    $DESCRIPTOR_D(u);
    $DESCRIPTOR_D(why);
    url_t t;
    int ok;
    url_init(&t);
    ok = name->dsc$w_length && $VMS_STATUS_SUCCESS(https_url(&u, name, 443)) && url_parse(&t, &u, &why) &&
         !t.host_is_ip;
    url_free(&t);
    str$free1_dx(&u); str$free1_dx(&why);
    return ok;
}

/*
* Function: computer_name
*
* Description: One of the computer's DNS names, in lower case as the server
*              compares names; "" if Windows has none or the server cannot work
*              with it (name_usable). ComputerNameDnsFullyQualified is host
*              name and domain ("oos1.contoso.com"; the host name alone on a
*              computer without a domain), ComputerNameDnsDomain the domain
*              ("contoso.com" or "").
*
* Parameters:
*
*       Parameter  Datatype              const/volatile  Input/Output/Both
*       which      COMPUTER_NAME_FORMAT  -               IN
*       out        dsc$descriptor *      -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Can give the memory of out back (it is empty then).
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
static void computer_name(COMPUTER_NAME_FORMAT which, struct dsc$descriptor *out)
{
    DSC_IN(out);
    $DESCRIPTOR_D(w);
    DWORD n;
    size_t i;
    str$free1_dx(out);
    if (!$VMS_STATUS_SUCCESS(dsc_get_w(&w, 512))) return;
    n = WCHARS(&w);
    if (GetComputerNameExW(which, WBUF(&w), &n) && n > 0 && $VMS_STATUS_SUCCESS(dsc_from_wd(out, &w, -1))) {
        for (i = 0; i < out->dsc$w_length; i++) {
            unsigned c = ch_at(out, i);
            if (c >= 'A' && c <= 'Z') ch_put(out, i, c - 'A' + 'a');
        }
        if (!name_usable(out)) str$free1_dx(out);
    }
    str$free1_dx(&w);
}

/*
* Function: date_text
*
* Description: The date t as YYYY-MM-DD into out.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       t          SYSTEMTIME *      const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of out strict: NULL passed it, and no caller hands it one
*
* Copyright: (C) Bruli, 2026
*
*/
static void date_text(struct dsc$descriptor *out, const SYSTEMTIME *t)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_dash, "-");
    static const $DESCRIPTOR(k_zero, "0");
    str$free1_dx(out);
    dsc_append_u64(out, t->wYear);
    str$append(out, &k_dash);
    if (t->wMonth < 10) str$append(out, &k_zero);
    dsc_append_u64(out, t->wMonth);
    str$append(out, &k_dash);
    if (t->wDay < 10) str$append(out, &k_zero);
    dsc_append_u64(out, t->wDay);
}

/*
* Function: cert_find
*
* Description: The certificate with this thumbprint in one of the computer's
*              stores (w_store_my, w_store_root), or NULL. The caller frees the
*              context (or deletes the certificate) and then closes *store.
*
* Parameters:
*
*       Parameter   Datatype           const/volatile  Input/Output/Both
*       store_w     dsc$descriptor *   const           IN
*       hash        unsigned char[20]  const           IN
*       for_change  int                -               IN
*       store       HCERTSTORE *       -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if store_w is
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
static PCCERT_CONTEXT cert_find(const struct dsc$descriptor *store_w, const unsigned char hash[20], int for_change,
                                HCERTSTORE *store)
{
    DSC_IN(store_w);
    CRYPT_HASH_BLOB blob;
    *store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                           CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_OPEN_EXISTING_FLAG |
                               (for_change ? 0 : CERT_STORE_READONLY_FLAG),
                           W(store_w));
    if (!*store) return NULL;
    blob.cbData = 20;
    blob.pbData = (BYTE *) hash;
    return CertFindCertificateInStore(*store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SHA1_HASH, &blob,
                                      NULL);
}

/*
* Function: cert_ending
*
* Description: The last day of the certificate with this thumbprint, as text
*              and as the answer to "does it end within this many days?".
*              Returns 1 if the certificate is gone or ends that soon, 0 if it
*              lasts longer; until (may be NULL) is "" for a certificate that
*              is gone.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       hash       unsigned char[20]  const           IN
*       days       unsigned           -               IN
*       until      dsc$descriptor *   -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if until is not
*               a valid descriptor.
*               Can give the memory of until back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int cert_ending(const unsigned char hash[20], unsigned days, struct dsc$descriptor *until)
{
    DSC_IN_OPT(until);
    HCERTSTORE store = NULL;
    PCCERT_CONTEXT c = cert_find(&w_store_my, hash, 0, &store);
    int ending = 1;
    if (until) str$free1_dx(until);
    if (c) {
        FILETIME now;
        SYSTEMTIME st;
        ULARGE_INTEGER limit, end;
        GetSystemTimeAsFileTime(&now);
        limit.LowPart = now.dwLowDateTime;
        limit.HighPart = now.dwHighDateTime;
        limit.QuadPart += (ULONGLONG) days * 24u * 3600u * 10000000ull;
        end.LowPart = c->pCertInfo->NotAfter.dwLowDateTime;
        end.HighPart = c->pCertInfo->NotAfter.dwHighDateTime;
        ending = end.QuadPart < limit.QuadPart;
        if (until && FileTimeToSystemTime(&c->pCertInfo->NotAfter, &st)) date_text(until, &st);
        CertFreeCertificateContext(c);
    }
    if (store) CertCloseStore(store, 0);
    return ending;
}

/*
* Function: tls_bound
*
* Description: Is a certificate already bound where the clients of this server
*              arrive: by name (an SNI binding for host:port, whoever made it)
*              or by address (any IP:port binding on that port - an IIS site on
*              "All Unassigned", netsh http add sslcert ipport=...)?
*
*              Setup makes a certificate of its own only where the answer is
*              no. A binding that exists was made by somebody for a reason. One
*              for this very name is the administrator's certificate for this
*              server, bound by hand. Behind one by address there may be a
*              certificate that serves this name already - for this server and
*              for whatever else runs on the port; HTTP.sys prefers a binding
*              by name to one for all addresses, so a self-signed certificate
*              bound by name would take that certificate's place for every
*              program on the port.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       host       dsc$descriptor *  const           IN
*       port       unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The ports read by net_port_get; ntohs is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
static int tls_bound(const struct dsc$descriptor *host, unsigned port)
{
    DSC_IN(host);
    $DESCRIPTOR_D(wh);
    HTTP_SERVICE_CONFIG_SSL_SNI_QUERY sq;
    HTTP_SERVICE_CONFIG_SSL_QUERY q;
    SOCKADDR_IN sa;
    ULONGLONG out[512];                          /* aligned for the structure in it */
    ULONG got = 0, rc;
    DWORD i;
    int bound = 0;
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&wh, host))) {
        mem_fill(&sq, 0, sizeof sq);
        sq.QueryDesc = HttpServiceConfigQueryExact;
        sni_key(&sq.KeyDesc, &sa, port, &wh);
        rc = HttpQueryServiceConfiguration(NULL, HttpServiceConfigSslSniCertInfo, &sq, sizeof sq, out, sizeof out,
                                           &got, NULL);
        /* a record too large for the buffer is a record all the same */
        if (rc == NO_ERROR || rc == ERROR_INSUFFICIENT_BUFFER) bound = 1;
    }
    str$free1_dx(&wh);
    /* The bindings by address cannot be asked for by port: they are read
     * one after the other until HTTP.sys has no more (any other answer
     * than a record ends the loop as well; the count only keeps a
     * misbehaving API from holding setup for ever). */
    for (i = 0; !bound && i < 4096; i++) {
        const HTTP_SERVICE_CONFIG_SSL_SET *set = (const HTTP_SERVICE_CONFIG_SSL_SET *) out;
        const SOCKADDR *a;
        mem_fill(&q, 0, sizeof q);
        q.QueryDesc = HttpServiceConfigQueryNext;
        q.dwToken = i;
        rc = HttpQueryServiceConfiguration(NULL, HttpServiceConfigSSLCertInfo, &q, sizeof q, out, sizeof out, &got,
                                           NULL);
        /* a record that cannot be read may be one for this port: nothing
         * is taken over on a guess */
        if (rc == ERROR_INSUFFICIENT_BUFFER) bound = 1;
        if (rc != NO_ERROR) break;
        a = set->KeyDesc.pIpPort;
        if (!a) continue;
        if (a->sa_family == AF_INET && net_port_get(&((const SOCKADDR_IN *) a)->sin_port) == port) bound = 1;
        else if (a->sa_family == AF_INET6 && net_port_get(&((const SOCKADDR_IN6 *) a)->sin6_port) == port)
            bound = 1;
    }
    return bound;
}

/*
* Function: selfsigned_trust
*
* Description: Puts a certificate of setup's making among this computer's
*              trusted roots (Local Computer \ Trusted Root Certification
*              Authorities). A self-signed certificate has no issuer that could
*              vouch for it: a program accepts it only where it has been told
*              to trust this very certificate, and without that every
*              connection to the server ends in a certificate error. Setup
*              tells the computer it runs on - browsers and programs here that
*              ask Windows -; the other computers have to be told by the
*              administrator.
*
*              Only the certificate goes there, from its encoding: not the link
*              to its key, which belongs to the copy in LocalMachine\My alone.
*              What keeps the entry harmless is what the certificate says about
*              itself (selfsigned_make): it is no certification authority and
*              identifies a server, nothing else - trusted here, its key
*              vouches for the names in it and for nothing more.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       cert       PCCERT_CONTEXT  -               IN
*
* Side effects: Changes certificate stores or keys
*               (CertAddEncodedCertificateToStore,
*               CertSetCertificateContextProperty).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int selfsigned_trust(PCCERT_CONTEXT cert)
{
    HCERTSTORE root = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE,
                                    W(&w_store_root));
    PCCERT_CONTEXT c = NULL;
    CRYPT_DATA_BLOB friendly;
    int ok = 0;
    if (root && CertAddEncodedCertificateToStore(root, X509_ASN_ENCODING, cert->pbCertEncoded, cert->cbCertEncoded,
                                                 CERT_STORE_ADD_REPLACE_EXISTING, &c)) {
        /* the name is how an administrator, and selfsigned_untrust, know
         * the entry again (with its NUL, as the property wants it) */
        friendly.cbData = w_tls_friendly.dsc$w_length;
        friendly.pbData = (BYTE *) w_tls_friendly.dsc$a_pointer;
        CertSetCertificateContextProperty(c, CERT_FRIENDLY_NAME_PROP_ID, 0, &friendly);
        CertFreeCertificateContext(c);
        ok = 1;
    }
    if (root) CertCloseStore(root, 0);
    return ok;
}

/*
* Function: selfsigned_untrust
*
* Description: Takes it out again. marked: only an entry that carries the
*              friendly name setup gives its certificates - for the case that
*              the certificate in LocalMachine\My is gone and can no longer say
*              whose it was.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       hash       unsigned char[20]  const           IN
*       marked     int                -               IN
*
* Side effects: Changes certificate stores or keys
*               (CertDeleteCertificateFromStore).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void selfsigned_untrust(const unsigned char hash[20], int marked)
{
    HCERTSTORE root = NULL;
    PCCERT_CONTEXT c = cert_find(&w_store_root, hash, 1, &root);
    if (c) {
        wchar_t name[64];
        DWORD sz = sizeof name;
        struct dsc$descriptor got;
        /* the property's bytes as a string, compared with the constant:
         * STR$COMPARE_EQL is "same length and same bytes" (sz is at most
         * sizeof name, so the view cannot fail) */
        if (!marked || (CertGetCertificateContextProperty(c, CERT_FRIENDLY_NAME_PROP_ID, name, &sz) &&
                        $VMS_STATUS_SUCCESS(dsc_view(&got, name, sz)) &&
                        str$compare_eql(&got, &w_tls_friendly) == 0))
            CertDeleteCertificateFromStore(c);   /* frees the context, too */
        else
            CertFreeCertificateContext(c);
    }
    if (root) CertCloseStore(root, 0);
}

/*
 * A certificate of the server's own making, for an installation that was
 * given none: so that an unattended installation ends with a server that
 * answers on https, instead of one that waits for somebody to bind a
 * certificate by hand.
 *
 *   key        RSA 4096, a machine key of the Microsoft Software Key
 *              Storage Provider, not exportable. Its access list is the
 *              one of the proof keys (key_grant_service): SYSTEM and
 *              Administrators everything, the service account may use it.
 *              HTTP.sys does the TLS handshake itself, as SYSTEM; the
 *              grant to the service account is there because the key of
 *              a service's certificate is expected to be usable by the
 *              account of that service, and administrators look for it.
 *   names      names[0] becomes the subject's CN; all of them are subject
 *              alternative names, which is where clients look. All are
 *              host names the URL parser accepted (name_usable, or the
 *              host of ExternalUrl/InternalUrl).
 *   use        server authentication only, and explicitly not a
 *              certification authority (basic constraints, key usage).
 *              Clients are told to trust this certificate by putting it
 *              among their trusted roots; a certificate trusted that way
 *              must not be able to sign others - all the less as the
 *              service account can use its key.
 *   validity   SELFSIGNED_DAYS, from an hour ago (clocks differ).
 *
 * The certificate is put into LocalMachine\My with the key attached, and
 * among the computer's trusted roots (selfsigned_trust; *trusted says
 * whether that worked - a certificate that is not trusted here is still
 * one, so it is no failure). hash receives its SHA-1 thumbprint, until its
 * last day. 1 on success. On failure the key is deleted again, err says
 * what failed, and hash is as it was: the caller's old certificate stays
 * the one in charge.
 */
/*
* Function: encode_ext
*
* Description: One extension of the certificate in its DER form, into memory of
*              the runtime (zalloc, zone 0; the caller zfree's *out): asked for
*              its length first, then written into a buffer of that length.
*
*              CryptEncodeObjectEx can also allocate the buffer itself
*              (CRYPT_ENCODE_ALLOC_FLAG), with LocalAlloc, to be given back
*              with LocalFree - which is how this was written first. Memory the
*              program keeps comes from vmsrt's zones (dsc.h, "Memory"), so an
*              encoding that the program holds on to until the certificate is
*              made is one of those buffers too: one allocator, one way to give
*              memory back, and the zone's own checks over it. Two calls
*              instead of one cost nothing here; the setup makes one
*              certificate. 1 on success; on failure GetLastError has the
*              reason, and *out is NULL.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       LPCSTR    -               IN
*       info       void *    const           IN
*       out        BYTE **   -               OUT
*       len        DWORD *   -               OUT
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
static int encode_ext(LPCSTR type, const void *info, BYTE **out, DWORD *len)
{
    *out = NULL;
    *len = 0;
    if (!CryptEncodeObjectEx(X509_ASN_ENCODING, type, info, 0, NULL, NULL, len) || *len == 0) return 0;
    *out = (BYTE *) zalloc(0, *len);
    if (!*out) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if (!CryptEncodeObjectEx(X509_ASN_ENCODING, type, info, 0, NULL, *out, len)) {
        DWORD e = GetLastError();
        zfree(0, *out);
        *out = NULL;
        SetLastError(e);
        return 0;
    }
    return 1;
}

/*
* Function: cert_ext
*
* Description: Extension i of a certificate's table ext (the system's form, for
*              CertCreateSelfSignCertificate): its object identifier, whether a
*              reader that does not know it must refuse the certificate
*              (critical), and its DER bytes (der). An i outside the table is a
*              program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       ext        dsc$descriptor_a *  const           IN
*       i          size_t              -               IN
*       oid        LPCSTR              -               IN
*       critical   BOOL                -               IN
*       der        dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if der is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cert_ext(const struct dsc$descriptor_a *ext, size_t i, LPCSTR oid, BOOL critical,
                     const struct dsc64$descriptor *der)
{
    DSC64_IN(der);
    ARR_IN(ext);
    DSC64_IN(der);
    CERT_EXTENSION *e = (CERT_EXTENSION *) arr_ref(ext, i, sizeof(CERT_EXTENSION));
    e->pszObjId = (LPSTR) oid;
    e->fCritical = critical;
    /* the system takes the bytes as their address and their number: both
     * the descriptor's (encode_ext's blocks are far below 4 GiB) */
    e->Value.cbData = (DWORD) der->dsc64$q_length;
    e->Value.pbData = (BYTE *) der->dsc64$pq_pointer;
}

/*
* Function: selfsigned_make
*
* Description: Makes a self-signed certificate for the names (an array
*              descriptor of descriptor addresses, at most MAXNAMES): a new
*              4096-bit RSA key of its own in the machine's key storage, not
*              exportable, readable by the service (service_sid); the
*              certificate with the names as subject and DNS names, for server
*              authentication, signed with that key and added to the computer's
*              store, and trusted where that can be done (*trusted). Its SHA-1
*              hash into hash, its expiry into until. 1, or 0 with the reason
*              in err - the key is deleted again then.
*
* Parameters:
*
*       Parameter    Datatype            const/volatile  Input/Output/Both
*       names        dsc$descriptor_a *  const           IN
*       service_sid  dsc$descriptor *    const           IN
*       hash         unsigned char[20]   -               OUT
*       trusted      int *               -               OUT
*       until        dsc$descriptor *    -               IN/OUT
*       err          dsc$descriptor *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if service_sid,
*               until or err are not a valid descriptor.
*               Changes certificate stores or keys
*               (CertAddCertificateContextToStore,
*               CertDeleteCertificateFromStore,
*               CertSetCertificateContextProperty, NCryptCreatePersistedKey,
*               NCryptDeleteKey, NCryptFinalizeKey, NCryptSetProperty).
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
static int selfsigned_make(const struct dsc$descriptor_a *names, const struct dsc$descriptor *service_sid,
                           unsigned char hash[20], int *trusted, struct dsc$descriptor *until,
                           struct dsc$descriptor *err)
{
    DSC_IN(service_sid);
    DSC_IN(until);
    DSC_IN(err);
    ARR_IN(names);
    DSC_IN(service_sid);
    DSC_IN(until);
    DSC_IN(err);
    static const $DESCRIPTOR(m_prov, "cannot open the key storage provider");
    static const $DESCRIPTOR(m_key, "cannot create the key of the certificate");
    static const $DESCRIPTOR(m_enc, "cannot encode the certificate");
    static const $DESCRIPTOR(m_cert, "cannot create the certificate");
    static const $DESCRIPTOR(m_store, "cannot put the certificate into LocalMachine\\My");
    static const $DESCRIPTOR(k_cn, "CN=\"");
    static const $DESCRIPTOR(k_quote, "\"");
    enum { MAXNAMES = 3, NEXT = 4 };
    NCRYPT_PROV_HANDLE prov = 0;
    NCRYPT_KEY_HANDLE key = 0;
    $DESCRIPTOR_D(keyname);
    $DESCRIPTOR_D(wkeyname);
    $DESCRIPTOR_D(subject);
    $DESCRIPTOR_D(wsubject);
    /* each name as UTF-16, and as the DNS name of the certificate: by
     * place, through wnames and alts */
    struct dsc$descriptor wname[MAXNAMES];
    CERT_ALT_NAME_ENTRY alt[MAXNAMES];
    struct dsc$descriptor_a wnames, alts, exta;
    struct dsc$descriptor *wn;
    CERT_ALT_NAME_ENTRY *an;
    size_t nnames = arr_count(names), j;
    CERT_ALT_NAME_INFO san;
    CERT_ENHKEY_USAGE eku;
    LPSTR eku_oid[1];
    CRYPT_BIT_BLOB ku;
    BYTE ku_bits = CERT_DIGITAL_SIGNATURE_KEY_USAGE | CERT_KEY_ENCIPHERMENT_KEY_USAGE;
    CERT_BASIC_CONSTRAINTS2_INFO bc;
    CERT_EXTENSION ext[NEXT];
    CERT_EXTENSIONS exts;
    /* the four extensions encoded (encode_ext): their bytes and lengths */
    BYTE *enc_san = NULL, *enc_eku = NULL, *enc_ku = NULL, *enc_bc = NULL;
    DWORD len_san = 0, len_eku = 0, len_ku = 0, len_bc = 0;
    struct dsc64$descriptor der;       /* one of them, as cert_ext takes it */
    BYTE subj[1024];
    DWORD subjlen = sizeof subj;
    CERT_NAME_BLOB subject_blob;
    CRYPT_KEY_PROV_INFO kpi;
    CRYPT_ALGORITHM_IDENTIFIER alg;
    CRYPT_DATA_BLOB friendly;
    SYSTEMTIME from, to;
    FILETIME ft;
    struct dsc$descriptor ft_bytes;   /* its eight bytes, for the key's name */
    ULARGE_INTEGER t;
    PCCERT_CONTEXT cert = NULL, stored = NULL;
    HCERTSTORE store = NULL;
    DWORD bits = 4096, policy = 0, usage = NCRYPT_ALLOW_SIGNING_FLAG | NCRYPT_ALLOW_DECRYPT_FLAG, hashlen = 20;
    unsigned char h[20];
    SECURITY_STATUS st;
    int ok = 0;

    *trusted = 0;
    ARR_OF(wnames, wname);
    ARR_OF(alts, alt);
    ARR_OF(exta, ext);
    for (j = 0; j < MAXNAMES; j++)
        dsc_init((struct dsc$descriptor *) arr_ref(&wnames, j, sizeof(struct dsc$descriptor)));
    if (nnames < 1 || nnames > MAXNAMES) { str$copy_dx(err, &m_enc); return 0; }

    /* 1. the key. Every certificate gets one of its own: the name carries
     * the time, so a new certificate never takes the key from under an
     * old one that is still bound. Creating 4096 bits takes a few
     * seconds. */
    GetSystemTimeAsFileTime(&ft);
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&keyname, &k_tls_keyname)) ||
        !$VMS_STATUS_SUCCESS(dsc_view(&ft_bytes, &ft, sizeof ft)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_hex(&keyname, &ft_bytes)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wkeyname, &keyname))) {
        str$copy_dx(err, &m_key);
        goto done;
    }
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
        prov = 0;
        str$copy_dx(err, &m_prov);
        goto done;
    }
    st = NCryptCreatePersistedKey(prov, &key, BCRYPT_RSA_ALGORITHM, W(&wkeyname), 0, NCRYPT_MACHINE_KEY_FLAG);
    if (st != ERROR_SUCCESS) {
        key = 0;
        win_error(err, &m_key, (DWORD) st);
        goto done;
    }
    /* Export policy 0: neither exportable nor archivable. Signing is what
     * the key exchanges of today ask of the key, decryption what RSA key
     * exchange does - for the clients that still use it. */
    if (NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (PBYTE) &bits, sizeof bits, 0) != ERROR_SUCCESS ||
        NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE) &policy, sizeof policy, 0) != ERROR_SUCCESS ||
        NCryptSetProperty(key, NCRYPT_KEY_USAGE_PROPERTY, (PBYTE) &usage, sizeof usage, 0) != ERROR_SUCCESS ||
        (st = NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG)) != ERROR_SUCCESS) {
        win_error(err, &m_key, (DWORD) st);
        goto done;
    }
    if (!key_grant_service(key, service_sid, err)) goto done;

    /* 2. what the certificate says. The names consist of letters, digits,
     * '-', '_' and dots (see above), so the quotes around the CN are all
     * the escaping the X.500 name needs, and the names fit the IA5 string
     * a DNS name is in a certificate. */
    if (!$VMS_STATUS_SUCCESS(str$concat(&subject, &k_cn, (const struct dsc$descriptor *) arr_ptr(names, 0), &k_quote,
                                        DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wsubject, &subject)) ||
        !CertStrToNameW(X509_ASN_ENCODING, W(&wsubject), CERT_X500_NAME_STR, NULL, subj, &subjlen, NULL)) {
        win_error(err, &m_enc, GetLastError());
        goto done;
    }
    subject_blob.cbData = subjlen;
    subject_blob.pbData = subj;
    for (j = 0; j < nnames; j++) {
        wn = (struct dsc$descriptor *) arr_ref(&wnames, j, sizeof(struct dsc$descriptor));
        an = (CERT_ALT_NAME_ENTRY *) arr_ref(&alts, j, sizeof(CERT_ALT_NAME_ENTRY));
        if (!$VMS_STATUS_SUCCESS(dsc_to_w(wn, (const struct dsc$descriptor *) arr_ptr(names, j)))) {
            str$copy_dx(err, &m_enc);
            goto done;
        }
        mem_fill(an, 0, sizeof *an);
        an->dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
        an->pwszDNSName = WBUF(wn);
    }
    san.cAltEntry = (DWORD) nnames;
    san.rgAltEntry = alt;
    eku_oid[0] = (LPSTR) szOID_PKIX_KP_SERVER_AUTH;
    eku.cUsageIdentifier = 1;
    eku.rgpszUsageIdentifier = eku_oid;
    /* digitalSignature and keyEncipherment are bits 0 and 2 of the first
     * byte; the five bits after them are not part of the value. DER wants
     * a list of named bits without trailing zero bits, and said here, the
     * encoding is that whether or not the encoder would see to it. */
    ku.cbData = 1;
    ku.pbData = &ku_bits;
    ku.cUnusedBits = 5;
    mem_fill(&bc, 0, sizeof bc);                 /* fCA FALSE: not an authority */
    if (!encode_ext(X509_ALTERNATE_NAME, &san, &enc_san, &len_san) ||
        !encode_ext(X509_ENHANCED_KEY_USAGE, &eku, &enc_eku, &len_eku) ||
        !encode_ext(X509_KEY_USAGE, &ku, &enc_ku, &len_ku) ||
        !encode_ext(X509_BASIC_CONSTRAINTS2, &bc, &enc_bc, &len_bc)) {
        win_error(err, &m_enc, GetLastError());
        goto done;
    }
    /* the extensions in a table of the system's form: the key usage and
     * the basic constraints critical, as RFC 5280 wants them */
    mem_fill(ext, 0, sizeof ext);
    dsc64_view(&der, enc_san, len_san);
    cert_ext(&exta, 0, szOID_SUBJECT_ALT_NAME2, FALSE, &der);
    dsc64_view(&der, enc_eku, len_eku);
    cert_ext(&exta, 1, szOID_ENHANCED_KEY_USAGE, FALSE, &der);
    dsc64_view(&der, enc_ku, len_ku);
    cert_ext(&exta, 2, szOID_KEY_USAGE, TRUE, &der);
    dsc64_view(&der, enc_bc, len_bc);
    cert_ext(&exta, 3, szOID_BASIC_CONSTRAINTS2, TRUE, &der);
    exts.cExtension = NEXT;
    exts.rgExtension = ext;

    /* Where Windows finds the key of this certificate: recorded with the
     * certificate, and what HTTP.sys follows when a client connects.
     * Provider type 0 says "a key storage provider"; the machine's key,
     * and never a question to anybody about it - there is nobody to
     * ask in a service. */
    mem_fill(&kpi, 0, sizeof kpi);
    kpi.pwszContainerName = WBUF(&wkeyname);
    kpi.pwszProvName = (LPWSTR) MS_KEY_STORAGE_PROVIDER;
    kpi.dwProvType = 0;
    kpi.dwFlags = CRYPT_MACHINE_KEYSET | CRYPT_SILENT;
    mem_fill(&alg, 0, sizeof alg);
    alg.pszObjId = (LPSTR) szOID_RSA_SHA256RSA;

    t.LowPart = ft.dwLowDateTime;
    t.HighPart = ft.dwHighDateTime;
    t.QuadPart -= 3600ull * 10000000ull;
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    FileTimeToSystemTime(&ft, &from);
    t.QuadPart += (ULONGLONG) SELFSIGNED_DAYS * 24u * 3600u * 10000000ull;
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    FileTimeToSystemTime(&ft, &to);

    /* 3. signed with its own key, and into the computer's store */
    cert = CertCreateSelfSignCertificate(key, &subject_blob, 0, &kpi, &alg, &from, &to, &exts);
    if (!cert) {
        win_error(err, &m_cert, GetLastError());
        goto done;
    }
    store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE, W(&w_store_my));
    if (!store || !CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_REPLACE_EXISTING, &stored)) {
        win_error(err, &m_store, GetLastError());
        goto done;
    }
    friendly.cbData = w_tls_friendly.dsc$w_length;         /* with its NUL, as the property wants it */
    friendly.pbData = (BYTE *) w_tls_friendly.dsc$a_pointer;
    CertSetCertificateContextProperty(stored, CERT_FRIENDLY_NAME_PROP_ID, 0, &friendly);
    if (!CertGetCertificateContextProperty(stored, CERT_SHA1_HASH_PROP_ID, h, &hashlen) || hashlen != 20) {
        win_error(err, &m_store, GetLastError());
        CertDeleteCertificateFromStore(stored);            /* frees the context, too */
        stored = NULL;
        goto done;
    }
    mem_move(hash, h, 20);
    *trusted = selfsigned_trust(stored);
    date_text(until, &to);
    ok = 1;
done:
    if (stored) CertFreeCertificateContext(stored);
    if (cert) CertFreeCertificateContext(cert);
    if (store) CertCloseStore(store, 0);
    /* encode_ext's blocks; NULL is nothing */
    zfree(0, enc_san);
    zfree(0, enc_eku);
    zfree(0, enc_ku);
    zfree(0, enc_bc);
    /* A key without its certificate is of no use to anybody. Deleting it
     * frees the handle; if it cannot be deleted - a key that was never
     * finalised is not in storage -, the handle is still to be freed. */
    if (key && !ok && NCryptDeleteKey(key, 0) == ERROR_SUCCESS) key = 0;
    if (key) NCryptFreeObject(key);
    if (prov) NCryptFreeObject(prov);
    for (j = 0; j < MAXNAMES; j++)
        str$free1_dx((struct dsc$descriptor *) arr_ref(&wnames, j, sizeof(struct dsc$descriptor)));
    str$free1_dx(&keyname); str$free1_dx(&wkeyname); str$free1_dx(&subject); str$free1_dx(&wsubject);
    return ok;
}

/*
* Function: selfsigned_own
*
* Description: What is the certificate with this thumbprint to setup: 1 one of
*              its own making, 0 somebody else's, -1 not there.
*
*              Its own are known by their key - a key of the key storage
*              provider whose name starts the way selfsigned_make names keys.
*              That is a property of the certificate itself: whatever the
*              registry says, and however it came to say it, a certificate of
*              the administrator is never taken for one of setup's.
*
*              With del, a certificate of setup's own is removed: from
*              LocalMachine\My with its key, and from the trusted roots. If it
*              is gone from LocalMachine\My already, an entry setup marked as
*              its own still leaves the trusted roots - nothing should be
*              trusted here for a server that no longer uses it.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       hash       unsigned char[20]  const           IN
*       del        int                -               IN
*
* Side effects: Changes certificate stores or keys
*               (CertDeleteCertificateFromStore, NCryptDeleteKey).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int selfsigned_own(const unsigned char hash[20], int del)
{
    HCERTSTORE store = NULL;
    PCCERT_CONTEXT c = cert_find(&w_store_my, hash, del, &store);
    ULONGLONG info[512];                         /* aligned for the structure in it */
    DWORD sz = sizeof info;
    int own = -1;
    if (c) {
        own = 0;
        if (CertGetCertificateContextProperty(c, CERT_KEY_PROV_INFO_PROP_ID, info, &sz)) {
            const CRYPT_KEY_PROV_INFO *kpi = (const CRYPT_KEY_PROV_INFO *) info;
            $DESCRIPTOR_D(name);
            struct dsc$descriptor head;
            if (kpi->dwProvType == 0 && kpi->pwszContainerName &&
                $VMS_STATUS_SUCCESS(dsc_from_w(&name, kpi->pwszContainerName, -1))) {
                dsc_part(&head, &name, 0, k_tls_keyname.dsc$w_length);
                if (head.dsc$w_length == k_tls_keyname.dsc$w_length && str$compare_eql(&head, &k_tls_keyname) == 0)
                    own = 1;
            }
            str$free1_dx(&name);
            if (own == 1 && del) {
                NCRYPT_PROV_HANDLE prov = 0;
                NCRYPT_KEY_HANDLE key = 0;
                if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) == ERROR_SUCCESS) {
                    if (NCryptOpenKey(prov, &key, kpi->pwszContainerName, 0,
                                      NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) == ERROR_SUCCESS &&
                        NCryptDeleteKey(key, NCRYPT_SILENT_FLAG) != ERROR_SUCCESS)
                        NCryptFreeObject(key);   /* deleting would have freed it */
                    NCryptFreeObject(prov);
                }
            }
        }
        if (own == 1 && del) CertDeleteCertificateFromStore(c);    /* frees the context, too */
        else CertFreeCertificateContext(c);
    }
    if (store) CertCloseStore(store, 0);
    if (del && own != 0) selfsigned_untrust(hash, own < 0);
    return own;
}

/*
* Function: selfsigned_retrust
*
* Description: A repair: the entry among the trusted roots for a certificate of
*              setup's own that is in use, should it have been removed.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       hash       unsigned char[20]  const           IN
*
* Side effects: Through selfsigned_own, selfsigned_trust: changes certificate
*               stores or keys.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void selfsigned_retrust(const unsigned char hash[20])
{
    HCERTSTORE store = NULL;
    PCCERT_CONTEXT c;
    if (selfsigned_own(hash, 0) != 1) return;
    c = cert_find(&w_store_my, hash, 0, &store);
    if (c) {
        selfsigned_trust(c);
        CertFreeCertificateContext(c);
    }
    if (store) CertCloseStore(store, 0);
}

/*
* Function: setup_install
*
* Description: "wopisvc install --key=value ...": stores the options in the
*              registry configuration, then installs the service, the data
*              directory (and log directory) with their permissions, the fonts
*              and font aliases, the Event Log source, the URL reservations,
*              the firewall rule, the certificate (the configured one, or a
*              self-signed one it makes) with its SNI bindings, the proof keys,
*              and the entropy daemon as a service of its own; each step is
*              written to the install log. 0 on success, else an exit code for
*              the installer.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       args       dsc$descriptor_a *  const           IN
*
* Side effects: Changes the registry (RegDeleteValueW).
*               Through bool_opt, dflt_dw, entropyd_install, eventlog_source,
*               exe_path, firewall and 27 more: changes buf and g_ilog; writes
*               files, pipes or devices; creates, moves or deletes files and
*               directories; opens or creates files; changes services or the
*               service status; changes the HTTP.sys configuration; changes
*               certificate stores or keys; changes security settings of
*               objects; changes the firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       WarmWorkers and WarmWorkersPercent written with their defaults
*   2026-12-12  Bruli       Claude       ClusterLockDir no longer written; a value an earlier version left is deleted
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       The data directory's folder made first; every refusal with its reason
*   2026-12-23  Bruli       Claude       OneNoteWebFonts written with its default
*   2026-12-23  Bruli       Claude       The entropy daemon: its options, and its service made last (entropyd_install)
*   2026-12-23  Bruli       Claude       The entropy daemon's options: checked here, written into its service's key
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_install(const struct dsc$descriptor_a *args)
{
    /* install.log names the build that did the work. During an upgrade the
     * MSI runs this program after copying the new files; if Windows
     * Installer could not replace the running program and left that to the
     * next restart, it is still the old build that speaks here. */
    static const $DESCRIPTOR(m_head, "== wopisvc install, " WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL);
    static const $DESCRIPTOR(m_key, "cannot create HKLM\\SOFTWARE\\Systime\\Open Office Online Server");
    static const $DESCRIPTOR(m_vhttp, "invalid --viewer-http (0 or 1): ");
    static const $DESCRIPTOR(m_port, "invalid port: ");
    static const $DESCRIPTOR(m_thumb, "invalid certificate thumbprint: ");
    static const $DESCRIPTOR(m_noext, "WARNING: ExternalUrl is missing or not an https URL - set it, then start the "
                                      "service");
    static const $DESCRIPTOR(m_nohosts, "WARNING: AllowedHosts is empty - no WOPI host can use this server yet");
    static const $DESCRIPTOR(m_service, "service OpenOfficeOnlineServer registered (NT SERVICE\\OpenOfficeOnlineServer)");
    static const $DESCRIPTOR(m_sid, "cannot resolve the service SID");
    static const $DESCRIPTOR(m_data, "data directory: ");
    static const $DESCRIPTOR(m_httpapi, "cannot initialise the HTTP API");
    static const $DESCRIPTOR(m_urlacl, "cannot reserve the server's addresses with HTTP.sys");
    static const $DESCRIPTOR(m_fw, "firewall: HTTPS inbound allowed, worker outbound blocked");
    static const $DESCRIPTOR(m_bound, "certificate bound for ");
    static const $DESCRIPTOR(m_other, "  (bind the certificate with netsh http add sslcert, or remove the other "
                                      "binding)");
    static const $DESCRIPTOR(m_nocert, "no certificate: clients cannot connect until one is bound (wopisvc install "
                                       "--cert=<thumbprint>)");
    static const $DESCRIPTOR(m_keys, "proof keys ready");
    static const $DESCRIPTOR(m_label, "WARNING: cannot set the integrity label of the log directory (the log "
                                      "stays protected by its access control list and the worker's restricted "
                                      "token)");
    static const $DESCRIPTOR(m_inturl, "invalid --internal-url (https://name[:port]): ");
    static const $DESCRIPTOR(m_logdir, "invalid --log-dir (a folder for the logs alone, below a drive or a share, "
                                       "e.g. D:\\Logs\\OOS - not the drive or the share itself, and written in "
                                       "full): ");
    static const $DESCRIPTOR(m_logdir_reg, "WARNING: LogDirectory is not a folder below a drive or a share, so "
                                           "setup changes nothing about it - not its access rights either. Set "
                                           "it to a folder for the logs alone (wopisvc install --log-dir=...): ");
    static const $DESCRIPTOR(w_data, "the data directory");
    static const $DESCRIPTOR(w_logs, "the log directory");
    static const $DESCRIPTOR(m_logacl, "  WARNING: the log directory keeps the access rights it has - the log "
                                       "names documents, hosts and addresses: give access to it to SYSTEM, "
                                       "Administrators and the service account only");
    static const $DESCRIPTOR(m_dflt_url, "ExternalUrl was not given: set to this computer's name, ");
    static const $DESCRIPTOR(m_dflt_hosts, "AllowedHosts was not given: set to ");
    static const $DESCRIPTOR(m_dflt_hosts2, " - WOPI hosts with that name or in that domain may use this server");
    static const $DESCRIPTOR(m_self, "no certificate was given: made a self-signed one (RSA 4096) for ");
    static const $DESCRIPTOR(m_self_renew, "the self-signed certificate is gone or about to end: made a new one (RSA "
                                           "4096) for ");
    static const $DESCRIPTOR(m_self_noname, "the server has no DNS name a certificate could be made for");
    static const $DESCRIPTOR(m_self_until, ", valid until ");
    static const $DESCRIPTOR(m_self_thumb, ", thumbprint ");
    static const $DESCRIPTOR(m_self_trusted, "  it is among this computer's trusted root certificates now. Every other "
                                             "computer that connects - WOPI hosts, browsers - has to be given it as "
                                             "well, or this server a certificate they trust already: wopisvc install "
                                             "--cert=<thumbprint>");
    static const $DESCRIPTOR(m_self_untrusted, "  WARNING: it could not be added to this computer's trusted root "
                                               "certificates - add it by hand, here and on every computer that "
                                               "connects");
    static const $DESCRIPTOR(m_self_failed, "WARNING: a self-signed certificate could not be made: ");
    static const $DESCRIPTOR(m_self_bound, "no certificate was given and none made: one is bound already (netsh http "
                                           "show sslcert) for the port, or for the name ");
    static const $DESCRIPTOR(m_self_gone, "the self-signed certificate of an earlier install is no longer in use: "
                                          "removed, with its key and its entry among the trusted roots");
    static const $DESCRIPTOR(k_comma, ", ");
    static const $DESCRIPTOR(m_failed, "install FAILED");
    static const $DESCRIPTOR(k_none, "none");
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(k_jobs, "\\jobs");
    static const $DESCRIPTOR(k_logs, "\\logs");
    /* the server's own service (install_service) */
    static const DESCRIPTOR_W(w_svc_display, L"Open Office Online Server");
    /* a REG_MULTI_SZ list: the literal's own NUL ends the list */
    static const DESCRIPTOR_W(w_svc_deps, L"HTTP\0");
    static const DESCRIPTOR_W(w_svc_desc, L"Views Office documents for SharePoint, Exchange and other WOPI hosts "
                                          L"(LibreOffice back end).");
    static const $DESCRIPTOR(k_noargs, "");
    static const $DESCRIPTOR(m_exe, "cannot determine the program path");
    /* the entropy daemon's options (entropyd_install) */
    static const $DESCRIPTOR(m_entd_credit, "invalid --entropyd-credit (the quarter bits of entropy credited to a "
                                            "jitter sample, 1 to 30): ");
    static const $DESCRIPTOR(m_entd_every, "invalid --entropyd-reseed-every (the requests between two reseeds, 1 to "
                                           "65536): ");
    static const $DESCRIPTOR(m_entd_ntp, "invalid --entropyd-ntp (one to four hosts' names or addresses, separated by "
                                         "semicolons - letters, digits, full stops, hyphens, colons - or none): ");
    static const $DESCRIPTOR(m_entd_pipe, "invalid --entropyd-pipe (the name of the daemon's pipe below \\\\.\\pipe\\ - "
                                          "letters, digits, full stops, hyphens, underscores): ");
    static const $DESCRIPTOR(m_entd_rdseed, "invalid --entropyd-rdseed (the processor's RDSEED mixed in: 0 or 1): ");
    static const $DESCRIPTOR(m_entd_logreq, "invalid --entropyd-log-requests (every request to the daemon logged: 0 or "
                                            "1): ");
    opts o;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(exe);
    $DESCRIPTOR_D(ext);
    $DESCRIPTOR_D(hosts);
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(sub);
    $DESCRIPTOR_D(why);
    $DESCRIPTOR_D(sid);
    $DESCRIPTOR_D(intl);
    $DESCRIPTOR_D(bound);
    $DESCRIPTOR_D(fqdn);
    $DESCRIPTOR_D(domain);
    url_t eu, iu;
    HKEY k = NULL;
    unsigned port;
    unsigned char hash[20], self[20];
    int rc = 1, have_cert = 0, have_self = 0, made = 0, explained = 0, bound_ext = 0, http_on = 0;

    ilog_open();
    say(&m_head);
    opts_init(&o);
    url_init(&eu);
    url_init(&iu);
    if (!parse_opts(args, &o)) goto done;
    /* The log directory is checked here, before anything is written: setup
     * is going to replace the access control list of that folder (step 3),
     * and a drive root or a relative path must not get that far - nor into
     * the registry, where the next installation would find it
     * (policy_log_dir says what is refused, and why). It is stored without
     * the separator at its end that a folder dialog leaves ("D:\Logs\"):
     * the service removes it when it reads the value (wincfg.c), and setup
     * reads the value back below. */
    if (o.log_dir.dsc$w_length) {
        if (!policy_log_dir(&o.log_dir)) { say2(&m_logdir, &o.log_dir); goto done; }
        strip_slash(&o.log_dir);
    }

    /* 1. configuration: given values win, otherwise what is there stays */
    k = open_cfg(1);
    if (!k) { say(&m_key); goto done; }
    if (o.external_url.dsc$w_length) set_str(k, &rv_external_url, &o.external_url);
    /* InternalUrl: the name hosts inside the network use, if it is another
     * one. "none" removes it again (then the external name serves both),
     * as for --viewer-hosts. */
    if (o.internal_url.dsc$w_length == k_none.dsc$w_length && str$case_blind_compare(&o.internal_url, &k_none) == 0) {
        str$free1_dx(&o.internal_url);
        set_str(k, &rv_internal_url, &o.internal_url);
    } else if (o.internal_url.dsc$w_length) {
        if (!url_parse(&iu, &o.internal_url, &why) || !iu.https) {
            say2(&m_inturl, &o.internal_url);
            goto done;
        }
        set_str(k, &rv_internal_url, &o.internal_url);
    }
    if (o.allowed_hosts.dsc$w_length) set_str(k, &rv_allowed_hosts, &o.allowed_hosts);
    /* "none" turns the Online Viewers off again: an empty value on the
     * command line means "keep what is there", as for every option. The
     * case-blind comparison is with an ASCII constant, after a length
     * check (see dsc.h). */
    if (o.viewer_hosts.dsc$w_length == k_none.dsc$w_length && str$case_blind_compare(&o.viewer_hosts, &k_none) == 0) {
        str$free1_dx(&o.viewer_hosts);
        set_str(k, &rv_viewer_hosts, &o.viewer_hosts);
    } else if (o.viewer_hosts.dsc$w_length) {
        set_str(k, &rv_viewer_hosts, &o.viewer_hosts);
    }
    if (o.viewer_http.dsc$w_length) {
        if (str$compare_eql(&o.viewer_http, &k_zero) != 0 && str$compare_eql(&o.viewer_http, &k_one) != 0) {
            say2(&m_vhttp, &o.viewer_http);
            goto done;
        }
        set_dw(k, &rv_viewer_http, str$compare_eql(&o.viewer_http, &k_one) == 0);
    }
    if (o.port.dsc$w_length) {
        uint64_t v;
        if (!dsc_to_u64(&o.port, &v) || v == 0 || v > 65535) { say2(&m_port, &o.port); goto done; }
        set_dw(k, &rv_port, (DWORD) v);
    }
    if (o.cert.dsc$w_length) {
        if (!thumbprint(&o.cert, &hash)) { say2(&m_thumb, &o.cert); goto done; }
        set_str(k, &rv_cert_thumbprint, &o.cert);
    }
    if (o.editing.dsc$w_length) set_dw(k, &rv_editing, str$compare_eql(&o.editing, &k_one) == 0);
    if (o.broadcast.dsc$w_length) set_dw(k, &rv_broadcast, str$compare_eql(&o.broadcast, &k_one) == 0);
    if (o.fonts.dsc$w_length) set_str(k, &rv_fonts_dir, &o.fonts);
    if (o.font_aliases.dsc$w_length) set_str(k, &rv_font_aliases, &o.font_aliases);
    /* the rest of the settings the installer can set (0.30.670): dirs and
     * lists as strings, counts and limits as numbers, sandbox switches as
     * 0/1 - each written only when given (num_opt/bool_opt), so a default
     * left in a dialog field does not overwrite what an upgrade found. A
     * bad number or flag stops the install with a named message rather
     * than writing a wrong value the service would then clamp silently. */
    if (o.lo_dir.dsc$w_length) set_str(k, &rv_lo_dir, &o.lo_dir);
    if (o.lo_book_dir.dsc$w_length) set_str(k, &rv_lo_book_dir, &o.lo_book_dir);
    if (o.start_urls.dsc$w_length) set_str(k, &rv_start_urls, &o.start_urls);
    if (o.cert_host.dsc$w_length) set_str(k, &rv_cert_host, &o.cert_host);
    if (o.log_dir.dsc$w_length) set_str(k, &rv_log_dir, &o.log_dir);
    {
        static const $DESCRIPTOR(l_reading, "reading-view-documents");
        static const $DESCRIPTOR(l_maxfile, "max-file-mb");
        static const $DESCRIPTOR(l_maxsess, "max-sessions");
        static const $DESCRIPTOR(l_editmem, "edit-worker-memory-mb");
        static const $DESCRIPTOR(l_edittmo, "edit-timeout-sec");
        static const $DESCRIPTOR(l_lowil, "sandbox-low-integrity");
        static const $DESCRIPTOR(l_mitig, "sandbox-mitigations");
        static const $DESCRIPTOR(l_sids, "sandbox-restricted-sids");
        static const $DESCRIPTOR(l_onenote, "onenote");
        static const $DESCRIPTOR(l_onenote_edit, "onenote-editing");
        static const $DESCRIPTOR(l_logkeep, "log-retention-days");
        if (!num_opt(k, &rv_reading, &o.reading, 256, &l_reading, &why) ||
            !num_opt(k, &rv_max_file_mb, &o.max_file_mb, 1000000, &l_maxfile, &why) ||
            !num_opt(k, &rv_max_sessions, &o.max_sessions, 1000000, &l_maxsess, &why) ||
            !num_opt(k, &rv_edit_mem, &o.edit_mem, 1000000, &l_editmem, &why) ||
            !num_opt(k, &rv_edit_timeout, &o.edit_timeout, 1000000, &l_edittmo, &why) ||
            !num_opt(k, &rv_log_keep_days, &o.log_keep, 3650, &l_logkeep, &why) ||
            !bool_opt(k, &rv_lowil, &o.lowil, &l_lowil, &why) ||
            !bool_opt(k, &rv_mitigations, &o.mitigations, &l_mitig, &why) ||
            !bool_opt(k, &rv_sids, &o.sids, &l_sids, &why) ||
            !bool_opt(k, &rv_onenote, &o.onenote, &l_onenote, &why) ||
            !bool_opt(k, &rv_onenote_edit, &o.onenote_edit, &l_onenote_edit, &why)) { say(&why); goto done; }
    }
    /* The entropy daemon's options (base/entropyd): checked here, before
     * anything is installed - a value the daemon would refuse stops the
     * installation with its name, instead of leaving a service that does
     * not start - and written at the end, into the key of the service
     * entropyd_install makes (entd_settings): each only when given, as
     * every setting. "none" takes the NTP server away again. */
    {
        uint64_t v;
        int none = o.entd_ntp.dsc$w_length == k_none.dsc$w_length && str$case_blind_compare(&o.entd_ntp, &k_none) == 0;
        if (o.entd_credit.dsc$w_length &&
            (!dsc_to_u64(&o.entd_credit, &v) || v < POLICY_ENTD_CREDIT_MIN || v > POLICY_ENTD_CREDIT_MAX)) {
            say2(&m_entd_credit, &o.entd_credit);
            goto done;
        }
        if (o.entd_every.dsc$w_length && (!dsc_to_u64(&o.entd_every, &v) || v < 1 || v > POLICY_ENTD_EVERY_MAX)) {
            say2(&m_entd_every, &o.entd_every);
            goto done;
        }
        if (o.entd_rdseed.dsc$w_length && (!dsc_to_u64(&o.entd_rdseed, &v) || v > 1)) {
            say2(&m_entd_rdseed, &o.entd_rdseed);
            goto done;
        }
        if (o.entd_logreq.dsc$w_length && (!dsc_to_u64(&o.entd_logreq, &v) || v > 1)) {
            say2(&m_entd_logreq, &o.entd_logreq);
            goto done;
        }
        if (o.entd_ntp.dsc$w_length && !none && !policy_entd_hosts(&o.entd_ntp)) {
            say2(&m_entd_ntp, &o.entd_ntp);
            goto done;
        }
        if (o.entd_pipe.dsc$w_length && !policy_entd_pipe(&o.entd_pipe)) {
            say2(&m_entd_pipe, &o.entd_pipe);
            goto done;
        }
    }
    dflt_dw(k, &rv_port, 443);
    dflt_dw(k, &rv_max_file_mb, 100);
    dflt_dw(k, &rv_conv_timeout, 120);
    dflt_dw(k, &rv_edit_timeout, 60);
    dflt_dw(k, &rv_threads, 16);
    dflt_dw(k, &rv_max_sessions, 500);
    dflt_dw(k, &rv_idle_min, 30);
    dflt_dw(k, &rv_worker_mem, 2048);
    dflt_dw(k, &rv_edit_mem, 2048);
    /* a month of rotated logs by default; 0 would mean keep forever */
    dflt_dw(k, &rv_log_keep_days, 30);
    /* written so that it can be found and changed: the reading view of
     * texts, 0 for the PDF view of earlier versions (README) */
    dflt_dw(k, &rv_reading, 16);
    /* the warm workers (app.c, README "Warm workers"): written with their
     * defaults for the same reason - the memory of the LibreOffices that
     * wait is the administrator's to give back, and he has to find where */
    dflt_dw(k, &rv_warm, 3);
    dflt_dw(k, &rv_warm_pct, 10);
    /* the fonts the pages of a OneNote view are given (app.c, "web fonts"):
     * written for the same reason - an administrator who does not want
     * the server to hand its fonts to browsers has to find where to say so */
    dflt_dw(k, &rv_one_webfonts, 1);
    /* ClusterLockDir, which a version before 0.53.0 may have written: the
     * edit lock of a farm on a shared folder. The farm shares nothing, and
     * no version reads the value any more; left behind, it would only
     * have an administrator look for a setting that does nothing. */
    RegDeleteValueW(k, W(&rv_cluster_dir));
    dflt_dw(k, &rv_lowil, 1);
    dflt_dw(k, &rv_mitigations, 1);
    dflt_dw(k, &rv_sids, 1);
    dflt_dw(k, &rv_viewer_http, 0);
    /* OneNote in discovery: off unless asked for (--onenote=1). The server
     * shows notebooks read-only only (app.c, the OneNote view), and a host
     * that reads OneNote in discovery sends its notebook links here from
     * then on - so it is a decision for the administrator, not a default
     * (discovery.c, onenote_app). Written with its default like the reading
     * view above, so that the switch can be found in the registry. */
    dflt_dw(k, &rv_onenote, 0);
    /* and its editing (app.c, h_onenote_save): a save changes the notebook,
     * so that too is the administrator's to decide (--onenote-editing=1) */
    dflt_dw(k, &rv_onenote_edit, 0);
    reg_get_str(k, &rv_external_url, &ext);
    reg_get_str(k, &rv_allowed_hosts, &hosts);
    port = get_dw(k, &rv_port, 443);
    if (!o.cert.dsc$w_length) {
        $DESCRIPTOR_D(t);
        if (reg_get_str(k, &rv_cert_thumbprint, &t) && t.dsc$w_length && thumbprint(&t, &hash)) have_cert = 1;
        str$free1_dx(&t);
    } else {
        have_cert = 1;
    }
    /* The certificate setup made itself at an earlier install, if it did:
     * CertSelfSigned holds its thumbprint for as long as it exists. The
     * value alone decides nothing - a certificate that is there and is
     * not of setup's making (selfsigned_own) stays the administrator's,
     * whatever names it. */
    {
        $DESCRIPTOR_D(t);
        if (reg_get_str(k, &rv_cert_self, &t) && t.dsc$w_length && thumbprint(&t, &self) &&
            selfsigned_own(self, 0) != 0)
            have_self = 1;
        str$free1_dx(&t);
    }
    /* 1b. What nobody gave and the registry does not hold gets a value
     * that works, so that an installation without any parameter ends with
     * a server that runs: the computer's full DNS name as the name of the
     * server, and its DNS domain as the hosts that may use it (the name
     * itself on a computer that belongs to no domain). An upgrade finds
     * both in the registry and changes nothing. */
    computer_name(ComputerNameDnsFullyQualified, &fqdn);
    if (!fqdn.dsc$w_length) computer_name(ComputerNameDnsHostname, &fqdn);
    computer_name(ComputerNameDnsDomain, &domain);
    /* (a computer whose name the server cannot work with has none here,
     * see computer_name: its settings are left for the administrator, as
     * they were before there were defaults) */
    if (!ext.dsc$w_length && fqdn.dsc$w_length) {
        if ($VMS_STATUS_SUCCESS(https_url(&ext, &fqdn, port))) {
            set_str(k, &rv_external_url, &ext);
            say2(&m_dflt_url, &ext);
        } else {
            str$free1_dx(&ext);
        }
    }
    if (!hosts.dsc$w_length) {
        const struct dsc$descriptor *own = domain.dsc$w_length ? &domain : &fqdn;
        if (own->dsc$w_length && $VMS_STATUS_SUCCESS(str$copy_dx(&hosts, own))) {
            $DESCRIPTOR_D(line);
            set_str(k, &rv_allowed_hosts, &hosts);
            str$concat(&line, &m_dflt_hosts, &hosts, &m_dflt_hosts2, DSC_END);
            say(&line);
            str$free1_dx(&line);
        }
    }
    if (!ext.dsc$w_length || !url_parse(&eu, &ext, &why) || !eu.https) {
        /* not fatal for the MSI: the service refuses to start and says
         * why; the administrator sets ExternalUrl and starts it */
        say(&m_noext);
    }
    if (!hosts.dsc$w_length) say(&m_nohosts);

    /* 2. service */
    if (!exe_path(&exe)) { say(&m_exe); goto done; }
    if (!install_service(&w_svc_name, &w_svc_display, &w_svc_desc, &exe, &k_noargs, &w_svc_deps, &w_svc_account, 1,
                         &err)) {
        say(&err);
        goto done;
    }
    say(&m_service);
    if (!service_sid(&sid)) { say(&m_sid); goto done; }

    /* 3. data directory: made with the vendor's folder it is in, if need be
     * (make_data_dir); each refusal with its reason */
    if (!make_data_dir(&dir, &err) || !protect_dir(&dir, &sid, &w_data, &err)) { say(&err); goto done; }
    if ($VMS_STATUS_SUCCESS(str$concat(&sub, &dir, &k_jobs, DSC_END))) plat_mkdir(&sub);
    /* logs: a configured LogDirectory (often off the system drive - C: is a
     * poor place for logs that grow a file a day) or <data>\logs. The folder
     * is made, compressed where the volume allows it (make_compressed_dir),
     * and labelled so that the low-integrity worker can neither read nor
     * write it (label_logs). A custom folder is not under the protected data
     * directory, so it is given the same restrictive DACL of its own - the
     * logs name documents, user hosts and addresses.
     *
     * The order matters: the folder is made FIRST. protect_dir and
     * label_logs set the security of a directory that exists; called before
     * it does, they fail, and a new custom folder would be left with what it
     * inherits from the drive (on a data drive that usually means: readable
     * by every user).
     *
     * The value is read back from the registry, so that an upgrade without
     * --log-dir treats the folder of the installation before it the same
     * way. That value may also have been written by hand, or by a build
     * that did not check it yet: it is checked again, and a path that is no
     * folder of its own is left entirely alone - replacing the access
     * control list of a drive root would lock everybody else out of the
     * drive. (The service goes on trying to write its log where the value
     * says; that much was the administrator's decision.) */
    {
        $DESCRIPTOR_D(logs);
        int custom = reg_get_str(k, &rv_log_dir, &logs) && logs.dsc$w_length;
        /* as the service reads it (wincfg.c): without a separator at the end */
        if (custom) strip_slash(&logs);
        if (!custom) { str$free1_dx(&logs); str$concat(&logs, &dir, &k_logs, DSC_END); }
        if (custom && !policy_log_dir(&logs)) {
            say2(&m_logdir_reg, &logs);
        } else if (logs.dsc$w_length) {
            make_compressed_dir(&logs);
            /* both reported, not fatal: the server runs, and install.log
             * says what is left to do by hand */
            if (custom && !protect_dir(&logs, &sid, &w_logs, &err)) { say(&err); say(&m_logacl); }
            str$free1_dx(&err);
            if (!label_logs(&logs)) say(&m_label);
        }
        str$free1_dx(&logs);
    }
    say2(&m_data, &dir);

    /* 3b. fonts: install admin-provided fonts and set GDI substitutes
     * (read back from the registry so a repair or upgrade reapplies them) */
    {
        $DESCRIPTOR_D(fdir);
        $DESCRIPTOR_D(faliases);
        reg_get_str(k, &rv_fonts_dir, &fdir);
        reg_get_str(k, &rv_font_aliases, &faliases);
        install_fonts(&fdir);
        install_font_aliases(&faliases, 1);
        str$free1_dx(&fdir);
        str$free1_dx(&faliases);
    }

    /* 4. Event Log, URL ACLs, firewall */
    eventlog_source(&w_svc_events, 1);
    if (!http_cfg_begin()) { say(&m_httpapi); goto done; }
    http_on = 1;
    /* the prefix scheme follows ExternalUrl (http only for tests) */
    if (!url_acl(port, eu.https || !ext.dsc$w_length, &sid, 1, &err)) {
        /* a refusal without a word from HTTP.sys (no memory for the
         * request) still says which step it was */
        if (!err.dsc$w_length) str$copy_dx(&err, &m_urlacl);
        say(&err);
        goto done;
    }
    /* not fatal: the start page is also at /op/generate.aspx */
    str$free1_dx(&err);
    root_acls(k, port, eu.https || !ext.dsc$w_length, &sid, &err);
    if (err.dsc$w_length) say(&err);
    if (!firewall(1, port, &err)) say(&err);              /* reported, not fatal */
    else say(&m_fw);

    /* 5. certificate binding: for the external name and, if the server
     * has another name inside the network (InternalUrl), for that one as
     * well - HTTP.sys picks the certificate by the name the client asks
     * for, and without a binding for it the TLS handshake of every host
     * in the internal zone fails. One certificate serves both: it has to
     * carry both names. */
    url_free(&iu);
    url_init(&iu);
    reg_get_str(k, &rv_internal_url, &intl);
    if (intl.dsc$w_length && (!url_parse(&iu, &intl, &why) || !iu.https ||
                              str$compare_eql(&iu.host, &eu.host) == 0)) {
        /* not usable, or the same name: nothing more to bind */
        url_free(&iu);
        url_init(&iu);
    }
    /* a binding made for an internal name that is no longer configured */
    if (reg_get_str(k, &rv_cert_host_int, &bound) && bound.dsc$w_length &&
        str$compare_eql(&bound, &iu.host) != 0) {
        sni_unbind(&bound, port);
        str$free1_dx(&bound);
        set_str(k, &rv_cert_host_int, &bound);
    }
    /* 5a. A certificate of setup's own making, where none was given: at
     * the first installation, and again when the one made then is gone or
     * about to end. A certificate the administrator named is his: setup
     * binds it and never replaces it. And where a certificate is bound
     * already without setup knowing of one - by hand, or by another
     * program on the port - that one stays (tls_bound). */
    if (!o.cert.dsc$w_length && eu.https) {
        int make = 0;
        if (have_cert && have_self && mem_eq(hash, self, 20)) {
            /* setup's own is in use */
            if (cert_ending(hash, SELFSIGNED_RENEW, NULL)) make = 1;
            else selfsigned_retrust(hash);
        } else if (!have_cert) {
            if (tls_bound(&eu.host, port)) {
                say2(&m_self_bound, &eu.host);
                explained = 1;
            } else {
                make = 1;
            }
        }
        if (make) {
            const struct dsc$descriptor *names_[3];
            struct dsc$descriptor_a names, given;      /* the names by place; those given */
            /* have_cert here: there was one of setup's before */
            const struct dsc$descriptor *head = have_cert ? &m_self_renew : &m_self;
            $DESCRIPTOR_D(until);
            $DESCRIPTOR_D(thumb);
            $DESCRIPTOR_D(line);
            int nn = 0, j, trusted = 0;
            /* The computer's own name first - it becomes the subject -,
             * then the names the server is asked for, where they differ.
             * Names only: a server that is addressed by number gets no
             * certificate here - the binding below is one by name, which
             * a client that connects to a number never asks for. */
            ARR_OF(names, names_);
            if (fqdn.dsc$w_length) arr_set_ptr(&names, (size_t) nn++, &fqdn);
            if (!eu.host_is_ip && str$compare_eql(&eu.host, &fqdn) != 0) arr_set_ptr(&names, (size_t) nn++, &eu.host);
            if (iu.host.dsc$w_length && !iu.host_is_ip && str$compare_eql(&iu.host, &fqdn) != 0)
                arr_set_ptr(&names, (size_t) nn++, &iu.host);
            arr_head(&given, &names, (size_t) nn);
            str$copy_dx(&err, &m_self_noname);
            if (nn && selfsigned_make(&given, &sid, hash, &trusted, &until, &err)) {
                have_cert = 1;
                made = 1;
                {
                    /* the certificate's hash as a string of its 20 bytes */
                    struct dsc$descriptor hash_d;
                    dsc_view(&hash_d, hash, sizeof hash);
                    dsc_append_hex(&thumb, &hash_d);
                }
                set_str(k, &rv_cert_thumbprint, &thumb);
                set_str(k, &rv_cert_self, &thumb);
                str$copy_dx(&line, head);
                for (j = 0; j < nn; j++) {
                    if (j) str$append(&line, &k_comma);
                    str$append(&line, (const struct dsc$descriptor *) arr_ptr(&given, (size_t) j));
                }
                str$append(&line, &m_self_until);
                str$append(&line, &until);
                str$append(&line, &m_self_thumb);
                str$append(&line, &thumb);
                say(&line);
                say(trusted ? &m_self_trusted : &m_self_untrusted);
            } else {
                /* Reported, not fatal: everything else is installed, and
                 * install can be run again when the cause is gone. A
                 * certificate of setup's that was there before stays the
                 * one that is bound. */
                say2(&m_self_failed, &err);
            }
            str$free1_dx(&until); str$free1_dx(&thumb); str$free1_dx(&line);
        }
    }
    if (have_cert && eu.https) {
        int bnd, n;
        if (!cert_present(hash, &err)) {
            say(&err);
        } else {
            for (n = 0; n < 2; n++) {
                const struct dsc$descriptor *h = n == 0 ? &eu.host : &iu.host;
                if (!h->dsc$w_length) continue;
                if ((bnd = sni_bind(h, port, hash, &err)) == 1) {
                    set_str(k, n == 0 ? &rv_cert_host : &rv_cert_host_int, h);
                    say2(&m_bound, h);
                    if (n == 0) bound_ext = 1;
                } else {
                    say(&err);
                    if (bnd < 0) say(&m_other);
                }
            }
        }
    } else if (!explained) {
        say(&m_nocert);
    }
    /* 5b. Setup's certificate of an earlier install, when another one has
     * taken its place - a new one of setup's, or the administrator's once
     * that is bound: removed, with its key and its entry among the
     * trusted roots. Clients may have been told to trust that
     * certificate; while its key exists, whoever can use the key can pass
     * for this server to them. */
    if (have_self && have_cert && !mem_eq(self, hash, 20) && (made || bound_ext)) {
        if (selfsigned_own(self, 1) == 1) say(&m_self_gone);
        if (!made) {
            /* nothing of setup's is left to look after */
            $DESCRIPTOR_D(none);
            set_str(k, &rv_cert_self, &none);
        }
    }

    /* 6. proof keys */
    if (!proofkeys_create(&sid, &err)) { say(&err); goto done; }
    say(&m_keys);

    /* 7. the random number service: the entropy daemon beside this
     * program, with the options of step 1. Last, and whatever comes of
     * it, the server is installed (entropyd_install says what did). */
    entropyd_install(k, &exe, &o);
    rc = 0;
done:
    if (rc) say(&m_failed);
    if (http_on) http_cfg_end();
    if (k) RegCloseKey(k);
    url_free(&eu);
    url_free(&iu);
    opts_free(&o);
    str$free1_dx(&err); str$free1_dx(&ext); str$free1_dx(&hosts); str$free1_dx(&dir);
    str$free1_dx(&sub); str$free1_dx(&why); str$free1_dx(&sid); str$free1_dx(&intl); str$free1_dx(&bound);
    str$free1_dx(&fqdn); str$free1_dx(&domain); str$free1_dx(&exe);
    ilog_close();
    return rc;
}

/*
* Function: setup_uninstall
*
* Description: "wopisvc uninstall [--purge]": stops the service and removes its
*              font aliases, URL reservations, SNI bindings, firewall rule,
*              Event Log source and the service itself, and the entropy
*              daemon's service where this installation made it. With purge
*              also the proof keys, its own self-signed certificate, the
*              registry configuration and the data directory; without, its
*              self-signed certificate is no longer trusted but kept. Always 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       purge      int       -               IN
*
* Side effects: Changes the registry (RegDeleteKeyExW).
*               Through delete_service, entd_keep, eventlog_source, farm_purge,
*               firewall, http_cfg_begin and 15 more: changes buf, g_ilog and
*               w_nul; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; changes
*               services or the service status; changes the HTTP.sys
*               configuration; changes certificate stores or keys; changes the
*               firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-23  Bruli       Claude       The entropy daemon's service removed where this installation made it
*   2026-12-23  Bruli       Claude       The entropy daemon's settings are kept with the configuration; its event source
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_uninstall(int purge)
{
    static const $DESCRIPTOR(m_head, "== wopisvc uninstall, " WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL);
    static const $DESCRIPTOR(m_kept, "configuration (HKLM\\SOFTWARE\\Systime\\Open Office Online Server) and proof keys kept for a later "
                                     "installation");
    static const $DESCRIPTOR(m_done, "uninstalled");
    static const $DESCRIPTOR(m_entd_gone, "random number service entropyd removed; its settings are kept with the "
                                          "configuration");
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(bh);
    $DESCRIPTOR_D(bhi);
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(roots);
    $DESCRIPTOR_D(thumb);
    HKEY k;
    unsigned port = 443;
    unsigned char hash[20];
    int own_cert = 0, entd = 0;
    ilog_open();
    say(&m_head);
    stop_service(&w_svc_name);
    k = open_cfg(0);
    if (k) {
        $DESCRIPTOR_D(faliases);
        port = get_dw(k, &rv_port, 443);
        /* the entropy daemon's service, if this installation made it */
        entd = get_dw(k, &rv_entd_service, 0) != 0;
        /* A certificate setup made itself goes with --purge, like the rest
         * of what only this installation has use for. Without --purge it
         * stays with the configuration that names it: the installation
         * that configuration is kept for goes on with the certificate
         * the other computers were told to trust. (Below.) */
        own_cert = reg_get_str(k, &rv_cert_self, &thumb) && thumb.dsc$w_length && thumbprint(&thumb, &hash);
        reg_get_str(k, &rv_cert_host, &bh);
        reg_get_str(k, &rv_cert_host_int, &bhi);
        reg_get_str(k, &rv_start_urls, &roots);
        /* remove the GDI font substitutes we set (the installed font files
         * are left in place: other software may now rely on them) */
        reg_get_str(k, &rv_font_aliases, &faliases);
        install_font_aliases(&faliases, 0);
        str$free1_dx(&faliases);
        RegCloseKey(k);
    }
    if (http_cfg_begin()) {
        url_acl(port, 1, NULL, 0, &err);
        url_acl(port, 0, NULL, 0, &err);
        release_roots(&roots);
        if (bh.dsc$w_length) sni_unbind(&bh, port);
        if (bhi.dsc$w_length) sni_unbind(&bhi, port);
        http_cfg_end();
    }
    firewall(0, port, &err);
    eventlog_source(&w_svc_events, 0);
    delete_service(&w_svc_name);
    /* The entropy daemon's service goes with the program it runs, which
     * the package removes - but only the one this installation made; a
     * service entropyd of somebody else's stays. Its settings are in the
     * service's key, which goes with the service: they are taken into
     * the configuration first (entd_keep), which may be kept (below) and
     * then holds them for the next installation - and no longer says that
     * there is a service of ours. */
    if (entd) {
        stop_service(&w_entd_name);
        k = open_cfg(1);
        if (k) {
            entd_keep(k);
            set_dw(k, &rv_entd_service, 0);
            RegCloseKey(k);
        }
        delete_service(&w_entd_name);
        eventlog_source(&w_entd_events, 0);
        say(&m_entd_gone);
    }
    /* The proof keys stay with the configuration, for the reason the
     * certificate does: the other side has been told about them. A host
     * reads the public key from discovery when it is connected and then
     * keeps it - SharePoint until Update-SPWOPIProofKey is run there, it
     * does not read again by itself when a signature stops verifying. An
     * installation that follows on this computer (an older version, a
     * deployment that removes before it installs) therefore has to sign
     * with the keys the hosts know, or every document fails with the
     * host's "Verifying signature failed" until somebody runs that cmdlet.
     * In the meantime the keys are what they were: not exportable, and
     * usable by SYSTEM, the administrators and the service's SID - which
     * belongs to no service until the next installation. --purge removes
     * them with the rest. */
    if (purge) {
        /* a server that is a node leaves its farm first, so that the
         * others do not keep counting its vote; then its farm key goes -
         * a key with a subkey cannot be deleted below */
        farm_purge();
        proofkeys_delete();
        if (own_cert) selfsigned_own(hash, 1);   /* looks itself whether it is setup's */
        RegDeleteKeyExW(HKEY_LOCAL_MACHINE, W(&w_reg_key), KEY_WOW64_64KEY, 0);
        if (data_dir(&dir)) {
            ilog_close();
            plat_remove_tree(&dir);
        }
    } else {
        /* The certificate stays, but nothing stays trusted on this
         * computer for a server that is not installed: its entry among
         * the trusted roots goes now, and install puts it back
         * (selfsigned_retrust). */
        if (own_cert) {
            int own = selfsigned_own(hash, 0);
            if (own != 0) selfsigned_untrust(hash, own < 0);
        }
        say(&m_kept);
    }
    say(&m_done);
    ilog_close();
    str$free1_dx(&err); str$free1_dx(&bh); str$free1_dx(&bhi); str$free1_dx(&dir); str$free1_dx(&roots);
    str$free1_dx(&thumb);
    return 0;
}

/*
* Function: setup_start
*
* Description: MSI commit action: (re)start the service, so that new binaries
*              and settings take effect. Never fails the installation - the
*              files are in place; if the service cannot start (e.g. no
*              ExternalUrl yet) the Event Log says why.
*
* Parameters:
*
*       None
*
* Side effects: Changes services or the service status (StartServiceW).
*               Through ilog_close, ilog_open, say, stop_service: changes
*               g_ilog; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-23  Bruli       Claude       The server's service by its name (stop_service)
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_start(void)
{
    static const $DESCRIPTOR(m_started, "service started");
    static const $DESCRIPTOR(m_not, "service not started - see the Application event log (source OpenOfficeOnlineServer)");
    SC_HANDLE scm, svc = NULL;
    ilog_open();
    stop_service(&w_svc_name);
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) svc = OpenServiceW(scm, W(&w_svc_name), SERVICE_START);
    if (svc && StartServiceW(svc, 0, NULL)) say(&m_started);
    else say(&m_not);
    if (svc) CloseServiceHandle(svc);
    if (scm) CloseServiceHandle(scm);
    ilog_close();
    return 0;
}

/*
* Function: setup_rotate
*
* Description: "wopisvc rotate-proof-keys": a new proof key replaces the old
*              one and becomes the current one (the former current one is the
*              old one now), and the running service is told to load the keys
*              again. 0 on success, else 1 with the reason on the console.
*
* Parameters:
*
*       None
*
* Side effects: Changes services or the service status (ControlService).
*               Through out_dsc, proofkeys_rotate: writes files, pipes or
*               devices; changes certificate stores or keys.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_rotate(void)
{
    static const $DESCRIPTOR(m_none, "service not installed\r\n");
    /* The text says what the administrator has to do, because nothing
     * else will: a host keeps the key it read when it was connected. The
     * rotation is built for that - the key that was current is published
     * as the old one and every request is also signed with it
     * (X-WOPI-ProofOld), so a host that has not read discovery since
     * still verifies. Only once: the next rotation replaces that key. */
    static const $DESCRIPTOR(m_done, "proof keys rotated; the service reloads them now.\r\n"
                                     "A host keeps the public key it read from discovery when it was connected. "
                                     "This server goes on signing with that key too, so the hosts keep working - "
                                     "until the next rotation.\r\nBefore that, have every host read discovery "
                                     "again: on a SharePoint server, Update-SPWOPIProofKey.\r\n");
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(sid);
    int rc = 1;
    if (!service_sid(&sid)) { out_dsc(&m_none); return 1; }
    if (proofkeys_rotate(&sid, &err)) {
        SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), svc = NULL;
        SERVICE_STATUS st;
        /* PARAMCHANGE needs SERVICE_PAUSE_CONTINUE access */
        if (scm) svc = OpenServiceW(scm, W(&w_svc_name), SERVICE_PAUSE_CONTINUE);
        if (svc) ControlService(svc, SERVICE_CONTROL_PARAMCHANGE, &st);
        if (svc) CloseServiceHandle(svc);
        if (scm) CloseServiceHandle(scm);
        out_dsc(&m_done);
        rc = 0;
    } else {
        out_dsc(&err);
        out_dsc(&k_crlf);
    }
    str$free1_dx(&sid);
    str$free1_dx(&err);
    return rc;
}

/*
* Function: file_written
*
* Description: the time a file was last written, 0 if it does not exist
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path_w     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path_w is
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
static uint64_t file_written(const struct dsc$descriptor *path_w)
{
    DSC_IN(path_w);
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(W(path_w), GetFileExInfoStandard, &a)) return 0;
    return ((uint64_t) a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

/*
* Function: setup_selftest
*
* Description: wopisvc selftest - asks the running service to test itself and
*              prints what it found (see service.c for why the service has to
*              do it).
*
*              The service writes the result to <data>\logs\selftest.txt; this
*              command notes when that file was last written, sends the control
*              code and waits until the file is newer. Exit code 0 only if the
*              result says "passed".
*
* Parameters:
*
*       None
*
* Side effects: Opens or creates files (CreateFileW).
*               Changes services or the service status (ControlService).
*               Through config_finish, fonts_user_note, out_dsc: changes
*               g_log_keep and g_log_level; writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_selftest(void)
{
    static const $DESCRIPTOR(m_config, "configuration not valid: ");
    static const $DESCRIPTOR(m_absent, "service not installed\r\n");
    static const $DESCRIPTOR(m_denied, "the service cannot be asked (run this from an elevated prompt)\r\n");
    static const $DESCRIPTOR(m_stopped, "The service is not running. The self-test is done by the service itself, "
                                        "under its account and inside its sandbox; it also runs at every start, "
                                        "with the result in the Application event log.\r\n");
    static const $DESCRIPTOR(m_wait, "self-test running in the service, this can take up to ");
    static const $DESCRIPTOR(m_wait_end, " seconds ...\r\n");
    static const $DESCRIPTOR(m_late, "no result in time. Look at the log: ");
    static const $DESCRIPTOR(m_read, "the result could not be read: ");
    static const $DESCRIPTOR(k_file, SELFTEST_FILE);
    static const $DESCRIPTOR(k_log, "\\logs\\wopiserver.log");
    static const $DESCRIPTOR(k_passed, SELFTEST_PASSED);
    config c;
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(wpath);
    $DESCRIPTOR_D(text);
    SC_HANDLE scm = NULL, svc = NULL;
    SERVICE_STATUS st;
    uint64_t before, limit_s, waited = 0;
    HANDLE f;
    char result[SELFTEST_LINES * (LOG_LINE_MAX + 3) + 256];    /* the cleaned report lines and the frame */
    DWORD got = 0;
    int rc = 1;
    config_init(&c);
    if (!win_load_config(&c, &err) || !config_finish(&c, &err)) {
        out_dsc(&m_config);
        out_dsc(&err);
        out_dsc(&k_crlf);
        goto done;
    }
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, &c.data_dir, &k_file, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wpath, &path)))
        goto done;
    before = file_written(&wpath);
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) svc = OpenServiceW(scm, W(&w_svc_name), SERVICE_USER_DEFINED_CONTROL);
    if (!svc) {
        out_dsc(GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? &m_absent : &m_denied);
        goto done;
    }
    if (!ControlService(svc, SELFTEST_CONTROL, &st)) {
        out_dsc(&m_stopped);
        goto done;
    }
    /* the test itself and, if it fails, its diagnosis (app.h), plus the
     * second look at the firewall half a minute later (selftest_once in
     * service.c) and as much again in reserve */
    limit_s = (uint64_t) APP_SELFTEST_MAX_S(c.conv_timeout_s) + 60u;
    str$copy_dx(&text, &m_wait);
    dsc_append_u64(&text, limit_s);
    str$append(&text, &m_wait_end);
    out_dsc(&text);
    while (file_written(&wpath) == before) {
        if (waited >= limit_s * 2u) {
            out_dsc(&m_late);
            out_dsc(&c.data_dir);
            out_dsc(&k_log);
            out_dsc(&k_crlf);
            goto done;
        }
        Sleep(500);
        waited++;
    }
    /* a few lines of text; the file was put in place by a rename, so it
     * is complete */
    f = CreateFileW(W(&wpath), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f != INVALID_HANDLE_VALUE && ReadFile(f, result, sizeof result, &got, NULL) && got) {
        struct dsc$descriptor v;
        dsc_view(&v, result, got);
        out_dsc(&v);
        rc = str$position(&v, &k_passed, NULL) ? 0 : 1;
        /* and what only this command can see: fonts that are there for
         * the user who runs it, and not for the service */
        fonts_user_note(&c);
    } else {
        out_dsc(&m_read);
        out_dsc(&path);
        out_dsc(&k_crlf);
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
done:
    if (svc) CloseServiceHandle(svc);
    if (scm) CloseServiceHandle(scm);
    config_free(&c);
    str$free1_dx(&err);
    str$free1_dx(&path);
    str$free1_dx(&wpath);
    str$free1_dx(&text);
    return rc;
}

/*
* Function: status_cert
*
* Description: status: the certificate install bound - which one, until when,
*              and whether it is one of setup's own making. That one is the
*              only part of this server that ends by itself, and its thumbprint
*              is what an administrator needs to hand it to the other
*              computers.
*
* Parameters:
*
*       None
*
* Side effects: Through open_cfg, out_dsc, selfsigned_own: writes files, pipes
*               or devices; changes the registry; changes certificate stores or
*               keys.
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
static void status_cert(void)
{
    static const $DESCRIPTOR(m_cert, "  certificate:   ");
    static const $DESCRIPTOR(m_none, "none configured (bound by hand, if at all: netsh http show sslcert)");
    static const $DESCRIPTOR(m_until, ", valid until ");
    static const $DESCRIPTOR(m_gone, " - NOT in LocalMachine\\My");
    static const $DESCRIPTOR(m_self, ", self-signed (made by install)");
    HKEY k = open_cfg(0);
    $DESCRIPTOR_D(t);
    $DESCRIPTOR_D(hex);
    $DESCRIPTOR_D(until);
    unsigned char hash[20];
    out_dsc(&m_cert);
    if (k && reg_get_str(k, &rv_cert_thumbprint, &t) && t.dsc$w_length && thumbprint(&t, &hash)) {
        {
            struct dsc$descriptor hash_d;
            dsc_view(&hash_d, hash, sizeof hash);
            dsc_append_hex(&hex, &hash_d);
        }
        out_dsc(&hex);
        cert_ending(hash, 0, &until);
        if (until.dsc$w_length) {
            out_dsc(&m_until);
            out_dsc(&until);
        } else {
            out_dsc(&m_gone);
        }
        if (selfsigned_own(hash, 0) == 1) out_dsc(&m_self);
    } else {
        out_dsc(&m_none);
    }
    out_dsc(&k_crlf);
    if (k) RegCloseKey(k);
    str$free1_dx(&t); str$free1_dx(&hex); str$free1_dx(&until);
}

/*
* Function: setup_status
*
* Description: "wopisvc status": writes to the console whether the service is
*              installed and running, the configuration (URLs, hosts, viewers,
*              LibreOffice, data directory) or why it is not valid, and the
*              certificate. Always 0.
*
* Parameters:
*
*       None
*
* Side effects: Through config_finish, out_dsc, status_cert: changes g_log_keep
*               and g_log_level; writes files, pipes or devices; changes the
*               registry; changes certificate stores or keys.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_status(void)
{
    static const $DESCRIPTOR(m_program, "program: " WOPI_PRODUCT_NAME " " WOPI_VERSION_FULL "\r\n");
    static const $DESCRIPTOR(m_absent, "service: not installed\r\n");
    static const $DESCRIPTOR(m_running, "service: running\r\n");
    static const $DESCRIPTOR(m_stopped, "service: stopped\r\n");
    static const $DESCRIPTOR(m_changing, "service: starting or stopping\r\n");
    static const $DESCRIPTOR(m_valid, "configuration: valid\r\n  start page:    ");
    static const $DESCRIPTOR(m_discovery, "/\r\n  discovery:     ");
    static const $DESCRIPTOR(m_hosts, "/hosting/discovery\r\n  allowed hosts: ");
    static const $DESCRIPTOR(m_viewers, "\r\n  Online Viewers: ");
    static const $DESCRIPTOR(m_http, " (http allowed)");
    static const $DESCRIPTOR(m_off, "off");
    static const $DESCRIPTOR(m_lo, "\r\n  LibreOffice:   ");
    static const $DESCRIPTOR(m_lo_book, "\r\n  for workbooks: ");
    static const $DESCRIPTOR(m_data, "\r\n  data:          ");
    static const $DESCRIPTOR(m_invalid, "configuration: NOT valid - ");
    config c;
    $DESCRIPTOR_D(err);
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), svc = NULL;
    SERVICE_STATUS st;
    config_init(&c);
    /* First, which build this is: the version of this program file. The
     * service runs that build if it was started after the file was put in
     * place (a program file is not exchanged while it runs: Windows
     * Installer leaves that to the next restart). What the service itself
     * says it is, is in its start message in the log. */
    out_dsc(&m_program);
    if (scm) svc = OpenServiceW(scm, W(&w_svc_name), SERVICE_QUERY_STATUS);
    if (!svc) out_dsc(&m_absent);
    else if (QueryServiceStatus(svc, &st))
        out_dsc(st.dwCurrentState == SERVICE_RUNNING ? &m_running :
                st.dwCurrentState == SERVICE_STOPPED ? &m_stopped : &m_changing);
    if (svc) CloseServiceHandle(svc);
    if (scm) CloseServiceHandle(scm);
    if (win_load_config(&c, &err) && config_finish(&c, &err)) {
        out_dsc(&m_valid);
        out_dsc(&c.ext.origin);
        out_dsc(&m_discovery);
        out_dsc(&c.ext.origin);
        out_dsc(&m_hosts);
        out_dsc(&c.allowed_hosts);
        out_dsc(&m_viewers);
        if (c.nviewer) {
            out_dsc(&c.viewer_hosts);
            if (c.viewer_http) out_dsc(&m_http);
        } else {
            out_dsc(&m_off);
        }
        out_dsc(&m_lo);
        out_dsc(&c.lo_program_dir);
        if (c.lo_book_dir.dsc$w_length) {
            /* WorkbookLibreOfficeProgramDir (README, "Workbooks on Windows") */
            out_dsc(&m_lo_book);
            out_dsc(&c.lo_book_dir);
        }
        out_dsc(&m_data);
        out_dsc(&c.data_dir);
        out_dsc(&k_crlf);
        status_cert();
    } else {
        out_dsc(&m_invalid);
        out_dsc(&err);
        out_dsc(&k_crlf);
    }
    config_free(&c);
    str$free1_dx(&err);
    return 0;
}

/* ---- the farm: wopisvc farm create | join | leave | show ----------------
 * The commands that make this server a node of a farm of WOPI servers, or
 * no longer one (winfarm.c has what a node keeps, base/vmsrt/src/vrt_farm.h
 * what the farm is). They are what the PowerShell module WopiFarm calls
 * (New-WopiFarm, Join-WopiFarm, Remove-WopiFarmMachine, Get-WopiFarm), as
 * Office Online Server's cmdlets call its farm:
 *
 *   farm create [--address=HOST] [--port=N]
 *       a new farm with this server as its only node; prints the cluster
 *       group number and the cluster password, which every server that
 *       joins needs
 *   farm join --machine=HOST[:PORT] --group=N [--password=P]
 *             [--address=HOST] [--port=N]
 *       adds this server to the farm of which the server at HOST - any of
 *       its nodes - is a node; without --password, the password is read
 *       from the standard input (so that it is not on a command line)
 *   farm leave [--machine=NAME] [--force]
 *       removes this server from its farm, or the server NAME (one that is
 *       gone for good) from this server's farm; --force: this server
 *       forgets the farm even if no member can be told
 *   farm show [--machine=NAME]
 *       the farm as this server's node (or NAME) sees it
 *
 * HOST:PORT is where the node listens for the others: by default this
 * server's DNS name and port 809 - the port of Office Online Server's farm,
 * which an administrator who replaces it has open between the servers
 * already. The firewall gets a rule for it ("... (farm)"); the circuits
 * are authenticated with the cluster password and encrypted.
 *
 * Nobody is asked for votes or a master: the farm gives the votes - an odd
 * number of voting nodes - and elects its coordinator itself. Exit codes:
 * 0 done, 1 not done (the reason printed), 2 this server is not in a farm
 * (leave, show).
 */
#define FARM_PORT 809

/*
* Function: farm_firewall
*
* Description: The firewall rule of the farm: removed, and with add made anew -
*              TCP in on port, for the circuits of the other nodes. 1, or 0
*              with the reason in err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       add        int               -               IN
*       port       unsigned          -               IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Through fw_add, fw_remove: changes the firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int farm_firewall(int add, unsigned port, struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const DESCRIPTOR_W(w_desc, L"The circuits of the Open Office Online Server farm (authenticated, "
                                      L"encrypted)");
    static const $DESCRIPTOR(m_fw, "Windows Firewall not available");
    static const $DESCRIPTOR(m_add, "cannot add the firewall rule of the farm");
    INetFwPolicy2 *pol = NULL;
    INetFwRules *rules = NULL;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int ok = 0;
    if (FAILED(CoCreateInstance(&clsid_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &iid_INetFwPolicy2, (void **) &pol)) ||
        FAILED(INetFwPolicy2_get_Rules(pol, &rules))) {
        str$copy_dx(err, &m_fw);
        goto done;
    }
    fw_remove(rules, &w_fw_farm);
    if (add && !fw_add(rules, &w_fw_farm, &w_desc, 1, port, NULL)) {
        str$copy_dx(err, &m_add);
        goto done;
    }
    ok = 1;
done:
    if (rules) INetFwRules_Release(rules);
    if (pol) INetFwPolicy2_Release(pol);
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

/*
* Function: farm_why
*
* Description: Prints what a farm routine's status st means for what was tried
*              (what): the reason in words, and the VMS status.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*       st         unsigned int      -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Through say: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void farm_why(const struct dsc$descriptor *what, unsigned int st)
{
    DSC_IN(what);
    static const $DESCRIPTOR(k_colon, ": ");
    static const $DESCRIPTOR(k_status, " (VMS status ");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(m_nopriv, "wrong cluster group number or cluster password");
    static const $DESCRIPTOR(m_nolistener, "no node of the farm answered - not reachable on its farm port, or not "
                                           "running");
    static const $DESCRIPTOR(m_nosuchnode, "the node that answered has no quorum, or the server named is not in "
                                           "the farm");
    static const $DESCRIPTOR(m_duplnam, "another server of the farm has this server's name, at another address");
    static const $DESCRIPTOR(m_timeout, "the farm did not make the change in time: its members must have quorum "
                                        "with it as well as without it");
    static const $DESCRIPTOR(m_badparam, "a name, an address or the password is not valid");
    static const $DESCRIPTOR(m_exenqlm, "the farm has 63 servers already");
    static const $DESCRIPTOR(m_other, "failed");
    const struct dsc$descriptor *why = st == SS$_NOPRIV ? &m_nopriv : st == SS$_NOLISTENER ? &m_nolistener :
                                       st == SS$_NOSUCHNODE ? &m_nosuchnode : st == SS$_DUPLNAM ? &m_duplnam :
                                       st == SS$_TIMEOUT ? &m_timeout : st == SS$_BADPARAM ? &m_badparam :
                                       st == SS$_EXENQLM ? &m_exenqlm : &m_other;
    $DESCRIPTOR_D(t);
    if ($VMS_STATUS_SUCCESS(str$concat(&t, what, &k_colon, why, &k_status, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_append_u64(&t, st)) && $VMS_STATUS_SUCCESS(str$append(&t, &k_close)))
        say(&t);
    str$free1_dx(&t);
}

/*
* Function: farm_opt
*
* Description: If the argument a (UTF-8) is the option key ("--machine=")
*              followed by a value: 1, and the value into val. A flag (a key
*              without "=") matches only itself.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       a          dsc$descriptor *  const           IN
*       key        dsc$descriptor *  const           IN
*       val        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a, key or
*               val are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int farm_opt(const struct dsc$descriptor *a, const struct dsc$descriptor *key, struct dsc$descriptor *val)
{
    DSC_IN(a);
    DSC_IN(key);
    DSC_IN(val);
    struct dsc$descriptor head, rest;
    if (a->dsc$w_length < key->dsc$w_length) return 0;
    dsc_part(&head, a, 0, key->dsc$w_length);
    if (str$compare_eql(&head, key) != 0) return 0;
    if (ch_at(key, (size_t) key->dsc$w_length - 1u) != '=') return a->dsc$w_length == key->dsc$w_length;
    dsc_part(&rest, a, key->dsc$w_length, (size_t) a->dsc$w_length - key->dsc$w_length);
    return $VMS_STATUS_SUCCESS(str$copy_dx(val, &rest)) && val->dsc$w_length > 0;
}

/*
* Function: farm_read_line
*
* Description: One line from the standard input into out, without its line end
*              - the cluster password, piped in so that it is not on a command
*              line where other users of the computer see it. The buffer it
*              passed through is wiped. 1 if a line was read.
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
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int farm_read_line(struct dsc$descriptor *out)
{
    DSC_IN(out);
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    char buf_[64];
    struct dsc$descriptor buf, at, line;   /* the room; the byte read next; what was read */
    unsigned short n = 0;
    DWORD got = 0;
    int more = 1, ok;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
    mem_fill(buf_, 0, sizeof buf_);
    dsc_view(&buf, buf_, sizeof buf_);
    /* a byte at a time, into place n: a carriage return is read over (the
     * next byte takes its place), a line feed ends the line, and so do a
     * failed read and a full buffer */
    while (more && n < buf.dsc$w_length) {
        dsc_part(&at, &buf, n, 1);
        more = ReadFile(h, at.dsc$a_pointer, 1, &got, NULL) && got == 1 && ch_at(&buf, n) != '\n';
        if (more && ch_at(&buf, n) != '\r') n++;
    }
    dsc_part(&line, &buf, 0, n);
    ok = n > 0 && $VMS_STATUS_SUCCESS(str$copy_dx(out, &line));
    mem_fill(buf_, 0, sizeof buf_);
    return ok;
}

/*
* Function: farm_here
*
* Description: This server's name in a farm - its NetBIOS computer name, upper
*              case as VMS's SCSNODE - into node, and its farm address into
*              addr: host (or this server's DNS name) and port. 1, or 0 if the
*              computer has no name usable for either.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       host       dsc$descriptor *  const           IN
*       port       unsigned          -               IN
*       node       dsc$descriptor *  -               IN/OUT
*       addr       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if host, node
*               or addr are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int farm_here(const struct dsc$descriptor *host, unsigned port, struct dsc$descriptor *node,
                     struct dsc$descriptor *addr)
{
    DSC_IN(host);
    DSC_IN(node);
    DSC_IN(addr);
    static const $DESCRIPTOR(k_colon, ":");
    $DESCRIPTOR_D(dns);
    int ok;
    computer_name(ComputerNameNetBIOS, node);
    if (!node->dsc$w_length || !$VMS_STATUS_SUCCESS(str$upcase(node, node))) return 0;
    if (host->dsc$w_length) str$copy_dx(&dns, host);
    else computer_name(ComputerNameDnsFullyQualified, &dns);
    ok = dns.dsc$w_length && $VMS_STATUS_SUCCESS(str$concat(addr, &dns, &k_colon, DSC_END)) &&
         $VMS_STATUS_SUCCESS(dsc_append_u64(addr, port));
    str$free1_dx(&dns);
    return ok;
}

/*
* Function: farm_restart
*
* Description: The service starts again, if it is installed - as a node of the
*              farm it was just added to, or as a server on its own after it
*              left (setup_start says which happened).
*
* Parameters:
*
*       None
*
* Side effects: Through setup_start: changes g_ilog; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; changes services or the service status.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void farm_restart(void)
{
    (void) setup_start();
}

/*
* Function: farm_purge
*
* Description: uninstall --purge on a server that is a node: it leaves its farm
*              - the others stop counting its vote - and forgets it: the farm's
*              registry key and firewall rule go. A farm that cannot be told
*              (no member answers) is forgotten all the same, as the purge
*              removes everything; the others then have to remove this server
*              themselves (wopisvc farm leave --machine=...).
*
* Parameters:
*
*       None
*
* Side effects: Through farm_firewall, farm_reg_clear, farm_why, say: writes
*               files, pipes or devices; changes the registry; changes the
*               firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void farm_purge(void)
{
    static const $DESCRIPTOR(m_left, "left the farm");
    static const $DESCRIPTOR(m_leave, "leaving the farm");
    $DESCRIPTOR_D(node);
    $DESCRIPTOR_D(cfg);
    $DESCRIPTOR_D(pwd);
    $DESCRIPTOR_D(err);
    if (farm_reg_load(&node, &cfg, &pwd)) {
        unsigned int st = vrt$farm_leave(&node, &cfg, &pwd);
        if ($VMS_STATUS_SUCCESS(st)) say(&m_left);
        else farm_why(&m_leave, st);
        dsc_wipe(&pwd);
    }
    farm_reg_clear();
    farm_firewall(0, FARM_PORT, &err);
    str$free1_dx(&node);
    str$free1_dx(&cfg);
    str$free1_dx(&pwd);
    str$free1_dx(&err);
}

/*
* Function: setup_farm
*
* Description: wopisvc farm create | join | leave | show (the comment above
*              says what each does). The exit code: 0 done, 1 not done - the
*              reason printed -, 2 this server is not in a farm.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       args       dsc$descriptor_a *  const           IN
*
* Side effects: Through farm_firewall, farm_reg_clear, farm_reg_store,
*               farm_restart, farm_why, out_dsc and 2 more: changes g_ilog;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; changes the registry;
*               changes services or the service status; changes the firewall.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-11  Bruli       Claude       Leave: another node removed, or this one - two branches, no jump between
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int setup_farm(const struct dsc$descriptor_a *args)
{
    static const $DESCRIPTOR(c_create, "create");
    static const $DESCRIPTOR(c_join, "join");
    static const $DESCRIPTOR(c_leave, "leave");
    static const $DESCRIPTOR(c_show, "show");
    static const $DESCRIPTOR(o_machine, "--machine=");
    static const $DESCRIPTOR(o_group, "--group=");
    static const $DESCRIPTOR(o_password, "--password=");
    static const $DESCRIPTOR(o_address, "--address=");
    static const $DESCRIPTOR(o_port, "--port=");
    static const $DESCRIPTOR(o_force, "--force");
    static const $DESCRIPTOR(k_colon, ":");
    static const $DESCRIPTOR(m_usage, "usage: wopisvc farm create [--address=HOST] [--port=N] |\r\n"
                                      "                   join --machine=HOST[:PORT] --group=N [--password=P] "
                                      "[--address=HOST] [--port=N] |\r\n"
                                      "                   leave [--machine=NAME] [--force] |\r\n"
                                      "                   show [--machine=NAME]");
    static const $DESCRIPTOR(m_in_farm, "this server is in a farm already (wopisvc farm show); it leaves it first "
                                        "(wopisvc farm leave)");
    static const $DESCRIPTOR(m_not_in, "this server is not in a farm");
    static const $DESCRIPTOR(m_no_service, "the service is not installed (wopisvc install)");
    static const $DESCRIPTOR(m_names, "this computer has no name usable in a farm (its NetBIOS name, its DNS name)");
    static const $DESCRIPTOR(m_create, "creating the farm");
    static const $DESCRIPTOR(m_join, "joining the farm");
    static const $DESCRIPTOR(m_leave, "leaving the farm");
    static const $DESCRIPTOR(m_remove, "removing the server from the farm");
    static const $DESCRIPTOR(m_show, "asking the farm");
    static const $DESCRIPTOR(m_no_pwd, "the cluster password: --password=, or one line on the standard input");
    static const $DESCRIPTOR(m_created, "a farm with this server as its only node");
    static const $DESCRIPTOR(m_group, "ClusterGroupNumber: ");
    static const $DESCRIPTOR(m_password, "ClusterPassword: ");
    static const $DESCRIPTOR(m_keep, "every server that joins the farm needs the cluster group number and the "
                                     "cluster password (Join-WopiFarm, wopisvc farm join)");
    static const $DESCRIPTOR(m_node, "Node: ");
    static const $DESCRIPTOR(m_address, "Address: ");
    static const $DESCRIPTOR(m_joined, "this server is a node of the farm now");
    static const $DESCRIPTOR(m_two, "the farm has an even number of servers: the newest has no vote until "
                                    "another joins - two servers are not a cluster, a third gives failover");
    static const $DESCRIPTOR(m_left, "this server left the farm; it serves on its own");
    static const $DESCRIPTOR(m_forgot, "the farm could not be told; this server forgot it all the same - a member "
                                       "removes it with: wopisvc farm leave --machine=");
    static const $DESCRIPTOR(m_removed, "removed from the farm: ");
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(machine);
    $DESCRIPTOR_D(group_t);
    $DESCRIPTOR_D(pwd);
    $DESCRIPTOR_D(host);
    $DESCRIPTOR_D(port_t);
    $DESCRIPTOR_D(node);
    $DESCRIPTOR_D(addr);
    $DESCRIPTOR_D(cfg);
    $DESCRIPTOR_D(text);
    $DESCRIPTOR_D(err);
    $DESCRIPTOR_D(sid_w);
    uint64_t group = 0, port = FARM_PORT;
    unsigned int st;
    int force = 0, rc = 1, in_farm;
    size_t i, argc = arr_count(args);
    if (argc < 1 || !$VMS_STATUS_SUCCESS(dsc_from_w(&cmd, (const wchar_t *) arr_ptr(args, 0), -1))) {
        say(&m_usage);
        return 1;
    }
    for (i = 1; i < argc; i++) {
        $DESCRIPTOR_D(a);
        int known = $VMS_STATUS_SUCCESS(dsc_from_w(&a, (const wchar_t *) arr_ptr(args, i), -1));
        if (known && farm_opt(&a, &o_force, &text)) force = 1;
        else known = known && (farm_opt(&a, &o_machine, &machine) || farm_opt(&a, &o_group, &group_t) ||
                               farm_opt(&a, &o_password, &pwd) || farm_opt(&a, &o_address, &host) ||
                               farm_opt(&a, &o_port, &port_t));
        dsc_wipe(&a);
        str$free1_dx(&a);
        if (!known) {
            say(&m_usage);
            goto done;
        }
    }
    if ((group_t.dsc$w_length && (!dsc_to_u64(&group_t, &group) || group == 0 || group > 4095)) ||
        (port_t.dsc$w_length && (!dsc_to_u64(&port_t, &port) || port == 0 || port > 65535))) {
        say(&m_usage);
        goto done;
    }
    in_farm = farm_reg_load(&node, &cfg, &text);
    if (in_farm) {
        /* the password of the farm this server is in: only leave and show
         * use it, and none is taken from the command line for them */
        dsc_wipe(&pwd);
        str$copy_dx(&pwd, &text);
        dsc_wipe(&text);
        str$free1_dx(&text);
    }

    if (str$compare_eql(&cmd, &c_create) == 0 || str$compare_eql(&cmd, &c_join) == 0) {
        int create = str$compare_eql(&cmd, &c_create) == 0;
        if (in_farm) {
            say(&m_in_farm);
            goto done;
        }
        if (!service_sid(&sid_w)) {
            say(&m_no_service);
            goto done;
        }
        str$free1_dx(&node);
        if (!farm_here(&host, (unsigned) port, &node, &addr)) {
            say(&m_names);
            goto done;
        }
        if (create) {
            st = vrt$farm_create(&node, &addr, &cfg, &pwd);
            if (!$VMS_STATUS_SUCCESS(st)) {
                farm_why(&m_create, st);
                goto done;
            }
        } else {
            if (!machine.dsc$w_length || !group) {
                say(&m_usage);
                goto done;
            }
            if (!pwd.dsc$w_length && !farm_read_line(&pwd)) {
                say(&m_no_pwd);
                goto done;
            }
            /* a member named without its port listens on the default one */
            if (!str$position(&machine, &k_colon, NULL) &&
                (!$VMS_STATUS_SUCCESS(str$append(&machine, &k_colon)) ||
                 !$VMS_STATUS_SUCCESS(dsc_append_u64(&machine, FARM_PORT))))
                goto done;
            st = vrt$farm_join(&node, &addr, &machine, (unsigned int) group, &pwd, &cfg);
            if (!$VMS_STATUS_SUCCESS(st)) {
                farm_why(&m_join, st);
                goto done;
            }
        }
        if (!farm_reg_store(&sid_w, &node, &cfg, &pwd, &err) || !farm_firewall(1, (unsigned) port, &err)) {
            say(&err);
            goto done;
        }
        if (create) {
            /* the group number from the configuration's first field:
             * "group=N;..." */
            static const $DESCRIPTOR(k_group, "group=");
            static const $DESCRIPTOR(k_semi, ";");
            int e = str$position(&cfg, &k_semi, NULL);
            struct dsc$descriptor g;
            say(&m_created);
            if (e > (int) k_group.dsc$w_length) {
                dsc_part(&g, &cfg, k_group.dsc$w_length, (size_t) e - 1 - k_group.dsc$w_length);
                say2(&m_group, &g);
            }
            say2(&m_password, &pwd);
            say(&m_keep);
        } else {
            static const $DESCRIPTOR(k_node, ";node=");
            int at = 1, nodes = 0;
            say(&m_joined);
            /* an even number of nodes: the farm gave one of them no vote */
            while ((at = str$position(&cfg, &k_node, &at)) > 0) {
                nodes++;
                at++;
            }
            if ((nodes & 1) == 0) say(&m_two);
        }
        say2(&m_node, &node);
        say2(&m_address, &addr);
        farm_restart();
        rc = 0;
    } else if (str$compare_eql(&cmd, &c_leave) == 0) {
        int self;
        if (!in_farm) {
            say(&m_not_in);
            rc = 2;
            goto done;
        }
        self = !machine.dsc$w_length;
        if (!self) {
            $DESCRIPTOR_D(up);
            str$upcase(&up, &machine);
            self = str$compare_eql(&up, &node) == 0;
            str$free1_dx(&up);
        }
        st = vrt$farm_leave(self ? &node : &machine, &cfg, &pwd);
        if (!self) {
            /* another node was taken out: this server stays what it is */
            if ($VMS_STATUS_SUCCESS(st)) {
                say2(&m_removed, &machine);
                rc = 0;
            } else {
                farm_why(&m_remove, st);
            }
        } else {
            if (!$VMS_STATUS_SUCCESS(st)) {
                farm_why(&m_leave, st);
                if (!force) goto done;
                say2(&m_forgot, &node);
            } else {
                say(&m_left);
            }
            farm_reg_clear();
            farm_firewall(0, FARM_PORT, &err);
            farm_restart();
            rc = 0;
        }
    } else if (str$compare_eql(&cmd, &c_show) == 0) {
        if (!in_farm) {
            say(&m_not_in);
            rc = 2;
            goto done;
        }
        /* this server's own node first; if its service does not answer, the
         * view of any node that does */
        st = vrt$farm_query(machine.dsc$w_length ? &machine : &node, &cfg, &pwd, &text);
        if (st == SS$_NOLISTENER && !machine.dsc$w_length) {
            struct dsc$descriptor none;
            dsc_part(&none, &node, 0, 0);
            st = vrt$farm_query(&none, &cfg, &pwd, &text);
        }
        if (!$VMS_STATUS_SUCCESS(st)) {
            farm_why(&m_show, st);
            goto done;
        }
        out_dsc(&text);
        rc = 0;
    } else {
        say(&m_usage);
    }
done:
    dsc_wipe(&pwd);
    str$free1_dx(&cmd);
    str$free1_dx(&machine);
    str$free1_dx(&group_t);
    str$free1_dx(&pwd);
    str$free1_dx(&host);
    str$free1_dx(&port_t);
    str$free1_dx(&node);
    str$free1_dx(&addr);
    str$free1_dx(&cfg);
    str$free1_dx(&text);
    str$free1_dx(&err);
    str$free1_dx(&sid_w);
    return rc;
}
