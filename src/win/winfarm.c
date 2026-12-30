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
 * winfarm.c - this server as a node of a farm of WOPI servers
 *
 * The farm is vmsrt's (base/vmsrt/src/vrt_farm.h): an OpenVMS Cluster of
 * servers that share nothing, with the OpenVMS distributed lock manager on
 * it. No node is its master: the farm elects the coordinator of each state
 * transition, spreads the lock directory over its members, moves every
 * resource to the node that uses it, and gives the votes itself so that
 * the number of voting nodes is odd. A server joins through any member and
 * leaves through any member (wopisvc farm, setup.c; the PowerShell module
 * WopiFarm).
 *
 * What makes this server a node is kept in one registry key of its own:
 *
 *   HKLM\SOFTWARE\Systime\Open Office Online Server\Farm
 *     Node            REG_SZ      the server's name in the farm - its
 *                                 computer name when it was added
 *     Configuration   REG_SZ      the farm's configuration (VRT$FARM_START):
 *                                 its nodes with their addresses and votes,
 *                                 the cluster group number, the times. The
 *                                 service keeps it current: every node has
 *                                 all of it, so it finds the others after a
 *                                 restart and any node can take a join.
 *     Password        REG_BINARY  the cluster password, sealed with DPAPI
 *                                 for this computer
 *
 * The key's access list (made by setup.c, farm_reg_store): SYSTEM and the
 * Administrators full control, the service's own account (NT SERVICE\
 * OpenOfficeOnlineServer) reading and setting values - it keeps the
 * configuration current - and nobody else: the sealed password opens on
 * this computer for any account that can read it, so it is the access
 * list that keeps it to those three. As on VMS, the password is kept
 * apart from the configuration (CLUSTER_AUTHORIZE.DAT).
 *
 * The service's part (service.c, run_server): farm_service_start before
 * the listener starts - a server that is a node serves only as one -, and
 * farm_service_stop after it has stopped. Every console message of the
 * farm's connection manager goes into the log file as it is, "%CNXMAN, ..."
 * (the farm's own wording, VMS's): the loss of quorum as a warning, CLUEXIT
 * as an error, the rest as information.
 *
 * And the health address's part (app.c, /hosting/heartbeats.ashx):
 * plat_quorum_lost says whether the node is without quorum at this
 * moment, so that the server answers "false" for as long and its load
 * balancer sends the users to the servers that still form the farm.
 */
#include "winutil.h"
#include <wincrypt.h>
#include <sddl.h>
#include "vrt$routines.h"

/* w_reg_key (winplat.c) and \Farm */
static const DESCRIPTOR_W(w_farm_key, L"SOFTWARE\\Systime\\Open Office Online Server\\Farm");
static const DESCRIPTOR_W(rv_node, L"Node");
static const DESCRIPTOR_W(rv_config, L"Configuration");
static const DESCRIPTOR_W(rv_password, L"Password");
/* DPAPI's optional entropy: a sealed password is opened only by code that
 * names this purpose, not by any program of the computer that calls
 * CryptUnprotectData on a blob it found */
static const $DESCRIPTOR(k_entropy, "Open Office Online Server cluster password");

static int g_started;                   /* farm_service_start started it */

/*
* Function: farm_key_open
*
* Description: The registry key of the farm (HKLM\...\Farm), for reading, or
*              for reading and setting values (write) - which the service's
*              account may on that key and on no other. NULL if it cannot be
*              opened: this server is not in a farm, or the caller may not.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       write      int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static HKEY farm_key_open(int write)
{
    HKEY k = NULL;
    REGSAM sam = KEY_READ | KEY_WOW64_64KEY | (write ? KEY_SET_VALUE : 0);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(&w_farm_key), 0, sam, &k) != ERROR_SUCCESS) return NULL;
    return k;
}

/*
* Function: set_text
*
* Description: The text v (UTF-8) as the REG_SZ value name of key k. 1 if it
*              was written.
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
*               Changes the registry (RegSetValueExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int set_text(HKEY k, const struct dsc$descriptor *name, const struct dsc$descriptor *v)
{
    DSC_IN(name);
    DSC_IN(v);
    $DESCRIPTOR_D(w);
    int ok = $VMS_STATUS_SUCCESS(dsc_to_w(&w, v)) &&
             RegSetValueExW(k, W(name), 0, REG_SZ, (const BYTE *) w.dsc$a_pointer, w.dsc$w_length) == ERROR_SUCCESS;
    str$free1_dx(&w);
    return ok;
}

/*
* Function: entropy_blob
*
* Description: DPAPI's entropy for the cluster password (k_entropy) as the
*              structure DPAPI takes.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       e          DATA_BLOB *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void entropy_blob(DATA_BLOB *e)
{
    e->cbData = k_entropy.dsc$w_length;
    e->pbData = (BYTE *) k_entropy.dsc$a_pointer;
}

/*
* Function: password_seal
*
* Description: The cluster password pwd, sealed with DPAPI for this computer
*              (CRYPTPROTECT_LOCAL_MACHINE: the service's account opens it as
*              well as the administrator who wrote it), as the REG_BINARY value
*              Password of key k. 1 if it was written.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       pwd        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pwd is not a
*               valid descriptor.
*               Changes the registry (RegSetValueExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int password_seal(HKEY k, const struct dsc$descriptor *pwd)
{
    DSC_IN(pwd);
    DATA_BLOB in, ent, out;
    int ok;
    in.cbData = pwd->dsc$w_length;
    in.pbData = (BYTE *) pwd->dsc$a_pointer;
    entropy_blob(&ent);
    out.cbData = 0;
    out.pbData = NULL;
    if (!CryptProtectData(&in, NULL, &ent, NULL, NULL, CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &out))
        return 0;
    /* out is Windows' memory (LocalAlloc): written, then given back */
    ok = RegSetValueExW(k, W(&rv_password), 0, REG_BINARY, out.pbData, out.cbData) == ERROR_SUCCESS;
    LocalFree(out.pbData);
    return ok;
}

/*
* Function: password_open
*
* Description: The cluster password from the sealed value Password of key k
*              into pwd. 1, or 0 if there is none or it does not open (sealed
*              on another computer). The plain text Windows hands back is wiped
*              before it is given back.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       k          HKEY              -               IN
*       pwd        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if pwd is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int password_open(HKEY k, struct dsc$descriptor *pwd)
{
    DSC_IN(pwd);
    $DESCRIPTOR_D(blob);
    DATA_BLOB in, ent, out;
    DWORD sz = 0;
    unsigned short n;
    int ok = 0;
    if (RegGetValueW(k, NULL, W(&rv_password), RRF_RT_REG_BINARY, NULL, NULL, &sz) != ERROR_SUCCESS || sz == 0 ||
        sz > DSC_MAX)
        return 0;
    n = (unsigned short) sz;
    if (!$VMS_STATUS_SUCCESS(str$get1_dx(&n, &blob))) return 0;
    sz = blob.dsc$w_length;
    if (RegGetValueW(k, NULL, W(&rv_password), RRF_RT_REG_BINARY, NULL, blob.dsc$a_pointer, &sz) == ERROR_SUCCESS) {
        in.cbData = sz;
        in.pbData = (BYTE *) blob.dsc$a_pointer;
        entropy_blob(&ent);
        out.cbData = 0;
        out.pbData = NULL;
        if (CryptUnprotectData(&in, NULL, &ent, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            if (out.cbData > 0 && out.cbData <= DSC_MAX) {
                n = (unsigned short) out.cbData;
                ok = $VMS_STATUS_SUCCESS(str$copy_r(pwd, &n, out.pbData));
            }
            /* mem_fill: a call the compiler cannot drop, as it might
             * drop stores into memory that is freed right after */
            mem_fill(out.pbData, 0, out.cbData);
            LocalFree(out.pbData);
        }
    }
    str$free1_dx(&blob);
    return ok;
}

/*
* Function: farm_reg_load
*
* Description: What makes this server a node of a farm, from the registry: its
*              name in the farm, the farm's configuration and the cluster
*              password. 1 if this server is in a farm - all three there, the
*              password opened -, else 0 (the strings are then empty). The
*              caller wipes the password when it is done (dsc_wipe).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       node       dsc$descriptor *  -               IN/OUT
*       cfg        dsc$descriptor *  -               IN/OUT
*       pwd        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if node, cfg or
*               pwd are not a valid descriptor.
*               Can give the memory of cfg, node and pwd back (they are empty
*               then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
int farm_reg_load(struct dsc$descriptor *node, struct dsc$descriptor *cfg, struct dsc$descriptor *pwd)
{
    DSC_IN(node);
    DSC_IN(cfg);
    DSC_IN(pwd);
    HKEY k = farm_key_open(0);
    int ok;
    if (!k) return 0;
    ok = reg_get_str(k, &rv_node, node) && node->dsc$w_length && reg_get_str(k, &rv_config, cfg) &&
         cfg->dsc$w_length && password_open(k, pwd);
    RegCloseKey(k);
    if (!ok) {
        dsc_wipe(pwd);
        str$free1_dx(node);
        str$free1_dx(cfg);
        str$free1_dx(pwd);
    }
    return ok;
}

/*
* Function: farm_reg_store
*
* Description: Makes this server a node in the registry (create, join): the key
*              of the farm with its access list - SYSTEM and the Administrators
*              full control, the service's account (sid_w, its SID as UTF-16
*              text) reading and setting values -, then the node's name, the
*              configuration and the sealed password. A key that is there
*              already gets the access list anew. 1, or 0 with the reason in
*              err.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       sid_w      dsc$descriptor *  const           IN
*       node       dsc$descriptor *  const           IN
*       cfg        dsc$descriptor *  const           IN
*       pwd        dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if sid_w, node,
*               cfg, pwd or err are not a valid descriptor.
*               Changes the registry (RegCreateKeyExW, RegSetKeySecurity).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
int farm_reg_store(const struct dsc$descriptor *sid_w, const struct dsc$descriptor *node,
                   const struct dsc$descriptor *cfg, const struct dsc$descriptor *pwd, struct dsc$descriptor *err)
{
    DSC_IN(sid_w);
    DSC_IN(node);
    DSC_IN(cfg);
    DSC_IN(pwd);
    DSC_IN(err);
    /* 0x2001b: KEY_READ | KEY_SET_VALUE - the service keeps the
     * configuration current, and may do nothing else to the key */
    static const $DESCRIPTOR(k_head, "D:P(A;;KA;;;SY)(A;;KA;;;BA)(A;;0x2001b;;;");
    static const $DESCRIPTOR(k_close, ")");
    static const $DESCRIPTOR(m_acl, "cannot make the access list of the farm's registry key");
    static const $DESCRIPTOR(m_key, "cannot create the farm's registry key");
    static const $DESCRIPTOR(m_values, "cannot write the farm's registry values");
    $DESCRIPTOR_D(sid);
    $DESCRIPTOR_D(sddl);
    $DESCRIPTOR_D(sddl_w);
    PSECURITY_DESCRIPTOR sd = NULL;
    SECURITY_ATTRIBUTES sa;
    HKEY k = NULL;
    DWORD disp = 0;
    int ok = 0;
    if (!$VMS_STATUS_SUCCESS(dsc_from_wd(&sid, sid_w, -1)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&sddl, &k_head, &sid, &k_close, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&sddl_w, &sddl)) ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&sddl_w), SDDL_REVISION_1, &sd, NULL)) {
        str$copy_dx(err, &m_acl);
        goto done;
    }
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, W(&w_farm_key), 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, &sa, &k,
                        &disp) != ERROR_SUCCESS) {
        str$copy_dx(err, &m_key);
        goto done;
    }
    /* a key left from before keeps the list it had: set it anew */
    if (disp == REG_OPENED_EXISTING_KEY && RegSetKeySecurity(k, DACL_SECURITY_INFORMATION, sd) != ERROR_SUCCESS) {
        str$copy_dx(err, &m_acl);
        goto done;
    }
    if (!set_text(k, &rv_node, node) || !set_text(k, &rv_config, cfg) || !password_seal(k, pwd)) {
        str$copy_dx(err, &m_values);
        goto done;
    }
    ok = 1;
done:
    if (k) RegCloseKey(k);
    /* sd is Windows' memory (LocalAlloc), given back where it was made */
    if (sd) LocalFree(sd);
    str$free1_dx(&sid);
    str$free1_dx(&sddl);
    str$free1_dx(&sddl_w);
    return ok;
}

/*
* Function: farm_reg_clear
*
* Description: This server is no longer a node: the farm's registry key goes,
*              with the sealed password (leave, uninstall --purge).
*
* Parameters:
*
*       None
*
* Side effects: Changes the registry (RegDeleteKeyExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void farm_reg_clear(void)
{
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, W(&w_farm_key), KEY_WOW64_64KEY, 0);
}

/*
* Function: farm_save
*
* Description: The farm's save routine (VRT$FARM_START), on the farm's own
*              thread: its configuration changed - a node joined or left - and
*              is kept, so that the service finds the farm as it is after a
*              restart. An empty text: this server was removed from the farm;
*              the configuration goes (the key with the password is the
*              administrator's to remove: wopisvc farm leave does), and the
*              server serves on its own from its next start.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*       prm        vms_arg_t         -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*               Changes the registry (RegDeleteValueW).
*               Through plat_log, set_text: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void farm_save(const struct dsc$descriptor *text, vms_arg_t prm)
{
    DSC_IN(text);
    static const $DESCRIPTOR(m_save, "farm: the new configuration of the farm could not be kept in the registry; "
                                     "after a restart this server will not know the latest nodes");
    static const $DESCRIPTOR(m_removed, "farm: this server was removed from the farm; it serves on its own from "
                                        "its next start");
    HKEY k = farm_key_open(1);
    (void) prm;
    if (!k) {
        plat_log(LOG_ERROR, &m_save);
        return;
    }
    if (text->dsc$w_length == 0) {
        RegDeleteValueW(k, W(&rv_config));
        plat_log(LOG_WARN, &m_removed);
    } else if (!set_text(k, &rv_config, text)) {
        plat_log(LOG_ERROR, &m_save);
    }
    RegCloseKey(k);
}

/*
* Function: farm_message
*
* Description: The farm's console (VRT$FARM_START's message routine), on the
*              farm's own thread: a message of the connection manager goes into
*              the log as it is - "%CNXMAN, Quorum lost, blocking activity" -,
*              the loss of quorum as a warning (the Event Log too), a CLUEXIT
*              as an error, everything else as information.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*       prm        vms_arg_t         -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void farm_message(const struct dsc$descriptor *text, vms_arg_t prm)
{
    DSC_IN(text);
    static const $DESCRIPTOR(k_quorum, "Quorum lost");
    static const $DESCRIPTOR(k_cluexit, "CLUEXIT");
    int level = LOG_INFO;
    (void) prm;
    if (str$position(text, &k_quorum, NULL) > 0) level = LOG_WARN;
    else if (str$position(text, &k_cluexit, NULL) > 0) level = LOG_ERROR;
    plat_log(level, text);
}

/*
* Function: plat_quorum_lost
*
* Description: 1 while this server's node of the farm is without quorum - the
*              state the connection manager enters with "%CNXMAN, Quorum lost,
*              blocking activity" -, 0 in every other state and for a server
*              that is not in a farm (plat.h). The node's state as VMSRT has it
*              at this moment (VRT$FARM_STATE), a number: not the messages
*              farm_message sees, because a node also leaves that state by a
*              state transition, when the farm forms anew around it, and no
*              message says then that quorum is back.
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
*   2026-12-30  Bruli       Claude       New: /hosting/heartbeats.ashx answers false without quorum
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_quorum_lost(void)
{
    return vrt$farm_state() == VRT$K_FARM_QUORUM_LOST;
}

/*
* Function: farm_service_start
*
* Description: The service starts (service.c): a server that is a node of a
*              farm starts its node - from then on the farm's connection
*              manager forms or joins the farm by itself, and its messages are
*              in the log. A server that is not in a farm serves on its own; 1
*              then too. 0 with the reason in err if the node cannot start (its
*              address is taken, or not this server's): a node serves only as
*              one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Changes g_started.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
int farm_service_start(struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const $DESCRIPTOR(m_node, "farm: this server is node ");
    static const $DESCRIPTOR(m_of, " of a farm");
    static const $DESCRIPTOR(m_fail, "the farm: this server's node could not start (VMS status ");
    static const $DESCRIPTOR(m_hint, ") - its farm address is taken or not this server's (wopisvc farm show)");
    $DESCRIPTOR_D(node);
    $DESCRIPTOR_D(cfg);
    $DESCRIPTOR_D(pwd);
    $DESCRIPTOR_D(line);
    unsigned int st;
    if (!farm_reg_load(&node, &cfg, &pwd)) return 1;
    st = vrt$farm_start(&node, &cfg, &pwd, farm_save, farm_message, 0);
    dsc_wipe(&pwd);
    str$free1_dx(&pwd);
    if (!$VMS_STATUS_SUCCESS(st)) {
        if ($VMS_STATUS_SUCCESS(str$copy_dx(err, &m_fail))) {
            dsc_append_u64(err, st);
            str$append(err, &m_hint);
        }
        str$free1_dx(&node);
        str$free1_dx(&cfg);
        return 0;
    }
    g_started = 1;
    if ($VMS_STATUS_SUCCESS(str$concat(&line, &m_node, &node, &m_of, DSC_END))) plat_log(LOG_INFO, &line);
    str$free1_dx(&line);
    str$free1_dx(&node);
    str$free1_dx(&cfg);
    return 1;
}

/*
* Function: farm_service_stop
*
* Description: The service stops (service.c): its node leaves the farm's
*              circuits; the others remove it after RECNXINTERVAL, as a VMS
*              node that shuts down. It stays in the farm's configuration - a
*              restart rejoins (leaving the farm is wopisvc farm leave).
*
* Parameters:
*
*       None
*
* Side effects: Changes g_started.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void farm_service_stop(void)
{
    if (!g_started) return;
    (void) vrt$farm_stop();
    g_started = 0;
}
