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
 * sandbox.c - plat_run_worker(): LibreOffice in a sandboxed process
 *
 * Layers, from the outside in:
 *   1. Job object: exactly one process (no children), memory and CPU-time
 *      limits, no access to the clipboard, desktop settings, global atoms
 *      or other processes' windows, and everything is killed when the
 *      job handle is closed - also if the service itself dies.
 *   2. Token: a restricted copy of the service token with all privileges
 *      removed (DISABLE_MAX_PRIVILEGE) and, by default,
 *      - restricting SIDs: Windows then grants the worker an access only
 *        if the object allows it to the service account AND to one of
 *        the SIDs listed in the token - a SID made for this one worker,
 *        the SID of the workers' window station and desktop, Everyone,
 *        BUILTIN\Users, RESTRICTED and the logon session. Only the
 *        worker's own job directory, process and token grant the first,
 *        only the window station and desktop the second; the data
 *        directory, the log, the proof keys, other job directories and
 *        other workers grant none of them. What every user of the machine
 *        may read (Windows, LibreOffice, fonts) stays readable. See
 *        sandbox_open().
 *      - low integrity: of what it can reach, the worker can write only
 *        below its job directory, which alone carries the low label -
 *        and to the desktop it runs on (sandbox_prepare_desktop).
 *      It runs as NT SERVICE\OpenOfficeOnlineServer; on the network a
 *      virtual account authenticates as the computer account, one more
 *      reason for layer 4.
 *   3. Mitigations: no extension points (AppInit DLLs, hooks), no DLLs
 *      from network shares, forced ASLR, terminate on heap corruption,
 *      and no child processes even if the job limit were lifted.
 *   4. Network: setup adds a Windows Firewall rule that blocks all
 *      outbound traffic of lokworker.exe (src/win/setup.c), so that a
 *      document cannot make LibreOffice fetch anything - as long as the
 *      firewall is on and the rule counts, which the service checks at
 *      every start (setup_fw_check). The rule covers the connections the
 *      worker makes itself, not what Windows does on its behalf: opening
 *      a file share, looking up a name (docs/SECURITY.md).
 *   5. Minimal environment and no inherited handles.
 *
 * Two things a program gets from Windows although it shows nothing, and
 * what the sandbox makes of them. (On the first server this ran on, the
 * worker ended with exit code 0xC0000142 while Windows was still starting
 * it whenever two of the three restrictions below were on; these two are
 * the reasons that were found for it.)
 *   - A console: the worker gets none. A console is a second process
 *     (conhost.exe), started for the worker and under its token - see
 *     plat_run_worker.
 *   - A window station and a desktop: the worker needs them, because
 *     LibreOffice creates windows, hidden ones, even when it only
 *     converts. Those of the service's logon session let in the service
 *     account and nobody else, which is one check too few for a token
 *     with restricting SIDs - see sandbox_prepare_desktop.
 *
 * For troubleshooting, SandboxRestrictedSids=0 drops the restricting SIDs
 * and SandboxLowIntegrity=0 the low integrity level of layer 2, and
 * SandboxMitigations=0 drops layer 3; the job object, the privilege-free
 * token and the firewall rule always apply. The self-test at service start
 * (app_selftest) says which of the three LibreOffice does not run under,
 * and for each of those why.
 */
#include "winutil.h"
#include "rnd.h"
#include "wframe.h"
#include <sddl.h>
#include <aclapi.h>

#ifndef PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY
#define PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY 0x0002000E
#endif
#ifndef PROCESS_CREATION_CHILD_PROCESS_RESTRICTED
#define PROCESS_CREATION_CHILD_PROCESS_RESTRICTED 0x01
#endif

/*
* Function: add_arg
*
* Description: appends "arg" in quotes; our paths contain no quotes
*              (config_finish) and do not end in a backslash (wincfg
*              strip_slash, job paths) - a trailing backslash would escape the
*              closing quote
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
* Function: env_add
*
* Description: environment block: NAME=value\0 ... \0 - built in UTF-8,
*              converted as a whole (the conversion keeps the embedded NULs: it
*              is given the length)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       env        dsc$descriptor *  -               IN/OUT
*       name_eq    dsc$descriptor *  const           IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if env, name_eq
*               or value are not a valid descriptor.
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
static int env_add(struct dsc$descriptor *env, const struct dsc$descriptor *name_eq,
                   const struct dsc$descriptor *value)
{
    DSC_IN(env);
    DSC_IN(name_eq);
    DSC_IN(value);
    return $VMS_STATUS_SUCCESS(str$concat(env, env, name_eq, value, &dsc_nul, DSC_END));
}

/*
* Function: make_job
*
* Description: shared with editworker.c so the edit worker runs in the
*              identical sandbox (one source of truth for the job object and
*              the token)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*       for_edit   int       -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Starts, ends or controls processes and jobs (CreateJobObjectW,
*               SetInformationJobObject).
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
HANDLE make_job(const config *c, int for_edit)
{
    BLK_IN(c, config);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui;
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (!job) return NULL;
    mem_fill(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                          JOB_OBJECT_LIMIT_PROCESS_MEMORY |
                                          JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    li.BasicLimitInformation.ActiveProcessLimit = 1;
    /* A conversion has done its work within ConversionTimeoutSec or is
     * given up, so its job also limits the processor time to that (in
     * 100 ns units; the wall-clock limit is the wait in plat_run_worker).
     * An edit worker is meant to live for hours and to use as much
     * processor time as its users' typing costs: with the same limit
     * Windows ended it after ConversionTimeoutSec of user-mode time,
     * which a real document reaches within the first hour of editing,
     * and everybody's unsaved changes went with it. What keeps a hung
     * edit worker in check is the deadline of every single request
     * (plat_edit_recv). */
    if (!for_edit) {
        li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_TIME;
        li.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = (LONGLONG) c->conv_timeout_s * 10000000LL;
    }
    /* memory: each kind of worker has its own limit. A conversion's need
     * follows from the document; an edit worker's grows for as long as
     * its users type (undo history, caches), and its limit decides how
     * long a session can get. */
    li.ProcessMemoryLimit = (SIZE_T) (for_edit ? c->edit_mem_mb : c->worker_mem_mb) * 1024u * 1024u;
    mem_fill(&ui, 0, sizeof ui);
    ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                             JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                             JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_WRITECLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) ||
        !SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof ui)) {
        CloseHandle(job);
        return NULL;
    }
    return job;
}

/* ======================================================================== */
/* the worker's token                                                       */

/* SIDs and ACLs are built in arrays of DWORD: Windows wants both aligned
 * to four bytes, which an array of bytes does not promise */

/*
* Function: known_sid
*
* Description: The well-known SID type, written into sid (SANDBOX_SID_WORDS
*              words). 1, or 0 if Windows refuses.
*
* Parameters:
*
*       Parameter  Datatype             const/volatile  Input/Output/Both
*       type       WELL_KNOWN_SID_TYPE  -               IN
*       sid        DWORD *              -               IN/OUT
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
static int known_sid(WELL_KNOWN_SID_TYPE type, DWORD *sid)
{
    DWORD sz = SANDBOX_SID_WORDS * sizeof(DWORD);
    return CreateWellKnownSid(type, NULL, (PSID) sid, &sz) != 0;
}

/*
* Function: new_job_sid
*
* Description: S-1-0-a-b-c-d with 128 random bits: a SID no account, group or
*              other worker has. The null authority has one defined SID,
*              S-1-0-0 (nobody); nothing else of it means anything to Windows,
*              so such a SID matches an ACE only where this code put one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sid        DWORD *   -               IN/OUT
*
* Side effects: Through rnd_bytes: changes g_evsrc, g_logdate, g_logfile,
*               g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in and
*               g_rnd_wait; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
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
static int new_job_sid(DWORD *sid)
{
    SID_IDENTIFIER_AUTHORITY auth;
    unsigned char r[16];
    struct dsc$descriptor r_d;      /* the sixteen bytes, as the block to fill */
    struct dsc64$descriptor r64;    /* ... and as four numbers, read through it */
    DWORD i;
    mem_fill(&auth, 0, sizeof auth);               /* SECURITY_NULL_SID_AUTHORITY */
    mem_fill(r, 0, sizeof r);
    dsc_view(&r_d, r, sizeof r);
    dsc64_view(&r64, r, sizeof r);
    if (!rnd_bytes(&r_d) || !InitializeSid((PSID) sid, &auth, 4)) return 0;
    /* the four sub-authorities: random numbers, each put together from its
     * bytes; the system hands out the place of each (GetSidSubAuthority) */
    for (i = 0; i < 4; i++) *GetSidSubAuthority((PSID) sid, i) = rd_le32(&r64, 4u * i);
    return 1;
}

/*
* Function: desk_sid
*
* Description: S-1-0-2718281828-3141592653: "may use the window station and
*              desktop the workers run on". It is one of every worker's
*              restricting SIDs, and the service grants it a few rights on
*              those two objects at start (sandbox_prepare_desktop) - nothing
*              else on the machine names it.
*
*              A constant, not random like the job SID, and the same for all
*              workers:
*                - The entry has to be in the two DACLs before the first worker starts
*                  and for as long as workers run. A SID per worker would mean
*                  rewriting the DACL of a shared object at every start and end of a
*                  worker, from several threads at once.
*                - Granting a fixed SID twice changes nothing, so a service that is
*                  started again on the same window station (in a console, by hand)
*                  does not make its DACL grow.
*                - Knowing the SID gains nobody anything. Nobody is a member of it;
*                  anyone can put it into the restricting list of a token of their
*                  own, but a restricting SID only takes away: the account behind that
*                  token must pass the DACL as well, and the window station and
*                  desktop of this service let in no other account.
*              Two sub-authorities, where a job SID has four: the two cannot
*              meet.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       sid        DWORD *   -               IN/OUT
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
static int desk_sid(DWORD *sid)
{
    SID_IDENTIFIER_AUTHORITY auth;
    mem_fill(&auth, 0, sizeof auth);               /* SECURITY_NULL_SID_AUTHORITY */
    if (!InitializeSid((PSID) sid, &auth, 2)) return 0;
    *GetSidSubAuthority((PSID) sid, 0) = 2718281828ul;
    *GetSidSubAuthority((PSID) sid, 1) = 3141592653ul;
    return 1;
}

/*
* Function: logon_sid
*
* Description: the logon session SID of a token (the group marked
*              SE_GROUP_LOGON_ID), copied to sid; 0 if the token has none
*              (LocalSystem)
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tok        HANDLE    -               IN
*       sid        DWORD *   -               IN/OUT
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
static int logon_sid(HANDLE tok, DWORD *sid)
{
    TOKEN_GROUPS *g;
    struct dsc$descriptor_a groups;    /* the groups the system wrote, by place */
    const SID_AND_ATTRIBUTES *one;
    DWORD need = 0, i, n;
    int found = 0;
    if (GetTokenInformation(tok, TokenGroups, NULL, 0, &need) || GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return 0;
    g = (TOKEN_GROUPS *) zalloc(0, need);
    if (!g) return 0;
    if (GetTokenInformation(tok, TokenGroups, g, need, &need)) {
        /* The count is the system's word, and the system is not trusted
         * (README, rule 18): the groups it names must lie inside the block
         * it filled - the count in front, the groups behind it - or none is
         * read. */
        n = g->GroupCount;
        if (need < offsetof(TOKEN_GROUPS, Groups) ||
            n > (need - offsetof(TOKEN_GROUPS, Groups)) / sizeof(SID_AND_ATTRIBUTES))
            n = 0;
        arr_view(&groups, g->Groups, sizeof(SID_AND_ATTRIBUTES), n);
        for (i = 0; i < n && !found; i++) {
            one = (const SID_AND_ATTRIBUTES *) arr_ref(&groups, i, sizeof(SID_AND_ATTRIBUTES));
            if ((one->Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID)
                found = CopySid(SANDBOX_SID_WORDS * sizeof(DWORD), (PSID) sid, one->Sid) != 0;
        }
    }
    zfree(0, g);
    return found;
}

/*
* Function: user_sid
*
* Description: the account a token belongs to, copied to sid
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tok        HANDLE    -               IN
*       sid        DWORD *   -               IN/OUT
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
static int user_sid(HANDLE tok, DWORD *sid)
{
    /* TOKEN_USER holds a pointer: a buffer aligned for one */
    DWORD64 buf[(sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE + 7) / 8];
    DWORD need = 0;
    return GetTokenInformation(tok, TokenUser, buf, sizeof buf, &need) &&
           CopySid(SANDBOX_SID_WORDS * sizeof(DWORD), (PSID) sid, ((TOKEN_USER *) buf)->User.Sid);
}

/*
* Function: ace
*
* Description: Adds an access-allowed entry for sid with the access mask mask
*              and the inheritance flags flags to the ACL acl. 1, or 0 if it
*              does not fit.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       acl        DWORD *   -               IN/OUT
*       flags      DWORD     -               IN
*       mask       DWORD     -               IN
*       sid        DWORD *   const           IN
*
* Side effects: Changes security settings of objects (AddAccessAllowedAceEx).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int ace(DWORD *acl, DWORD flags, DWORD mask, const DWORD *sid)
{
    return AddAccessAllowedAceEx((PACL) acl, ACL_REVISION, flags, mask, (PSID) sid) != 0;
}

/*
* Function: build_acl
*
* Description: acl = SYSTEM, Administrators and the service account with
*              mask_all, plus - if given - one more SID with mask_one
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       acl        DWORD *   -               IN/OUT
*       bytes      DWORD     -               IN
*       account    DWORD *   const           IN
*       mask_all   DWORD     -               IN
*       one        DWORD *   const           IN
*       mask_one   DWORD     -               IN
*
* Side effects: Through ace: changes security settings of objects.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static int build_acl(DWORD *acl, DWORD bytes, const DWORD *account, DWORD mask_all, const DWORD *one,
                     DWORD mask_one)
{
    DWORD sys[SANDBOX_SID_WORDS], adm[SANDBOX_SID_WORDS];
    return known_sid(WinLocalSystemSid, sys) && known_sid(WinBuiltinAdministratorsSid, adm) &&
           InitializeAcl((PACL) acl, bytes, ACL_REVISION) && ace(acl, 0, mask_all, sys) &&
           ace(acl, 0, mask_all, adm) && ace(acl, 0, mask_all, account) && (!one || ace(acl, 0, mask_one, one));
}

/*
* Function: grant_jobdir
*
* Description: The job directory lets the worker's own SID in.
*
*              The directory inherits "SYSTEM, Administrators, the service:
*              full" from the data directory; that satisfies the first of the
*              two checks a restricted token goes through (the account), not
*              the second (one of the restricting SIDs). One explicit ACE for
*              the job SID does, inherited by all that is and will be inside
*              (SetNamedSecurityInfo hands it down to what the service has
*              already put there: the document, the profile).
*
*              "Modify", not full control: without WRITE_DAC and WRITE_OWNER
*              the worker cannot open its directory to anybody else. Replacing
*              the explicit ACEs also takes away the ACE of an earlier worker
*              on this directory (an edit worker started again after a crash
*              gets a new SID).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       jobdir_w   dsc$descriptor *  const           IN
*       job_sid    DWORD *           const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if jobdir_w is
*               not a valid descriptor.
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
static DWORD grant_jobdir(const struct dsc$descriptor *jobdir_w, const DWORD *job_sid)
{
    DSC_IN(jobdir_w);
    DWORD acl[SANDBOX_ACL_WORDS];
    if (!InitializeAcl((PACL) acl, sizeof acl, ACL_REVISION) ||
        !ace(acl, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
             FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE, job_sid))
        return GetLastError();
    return SetNamedSecurityInfoW(WBUF(jobdir_w), SE_FILE_OBJECT,
                                 DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL,
                                 (PACL) acl, NULL);
}

/*
* Function: rs_add
*
* Description: Puts sid at place *n of the restricting SIDs rs and counts it.
*              More SIDs than rs has places is a program error.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       rs         dsc$descriptor_a *  const           IN
*       n          DWORD *             -               IN/OUT
*       sid        PSID                -               IN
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
static void rs_add(const struct dsc$descriptor_a *rs, DWORD *n, PSID sid)
{
    ARR_IN(rs);
    SID_AND_ATTRIBUTES *one = (SID_AND_ATTRIBUTES *) arr_ref(rs, *n, sizeof(SID_AND_ATTRIBUTES));
    one->Sid = sid;
    (*n)++;
}

/*
* Function: sandbox_open
*
* Description: sandbox_open() - the token a worker runs under, and what goes
*              with it
*
*              jobdir_w: the worker's job directory (UTF-16). On success sb
*              holds the token and is passed to sandbox_attrs(),
*              sandbox_started() and sandbox_close(); on failure nothing is
*              left open and err says why.
*
*              Always: a restricted version of the service's own token without
*              privileges (CreateProcessAsUser accepts a restricted version of
*              the caller's token without SeAssignPrimaryTokenPrivilege).
*
*              With SandboxRestrictedSids (the default) the token also carries
*              restricting SIDs. Every access check then runs twice - once with
*              the account and its groups, as always, and once with the
*              restricting SIDs alone - and both must grant the access. The
*              list:
*
*                job SID         made here, for this worker only. Granted on the job
*                                directory (grant_jobdir), on the worker's process and
*                                first thread (sandbox_attrs), on what the worker
*                                creates (the token's default DACL) and on its token
*                                (sandbox_started) - a process that cannot open itself
*                                or read its own token does not get far.
*                desk SID        the same for all workers (desk_sid). Granted on the
*                                window station and desktop the workers run on, and
*                                nowhere else: without it user32 does not initialise
*                                in the worker, and LibreOffice loads user32.
*                Everyone,       what every user of the machine may read: the Windows
*                BUILTIN\Users   and LibreOffice program files, fonts, HKLM.
*                RESTRICTED      Windows grants it read access where restricted code
*                                is expected: the account's registry hive, the
*                                directory of named kernel objects.
*                logon session   what a restricted process needs to create named kernel
*                                objects; Chromium's sandbox has it in this set for
*                                that. (The window station and desktop of a signed-on
*                                user grant it access as well. Those of a service do
*                                not: Windows creates them for the service account
*                                alone - hence the desk SID.)
*
*              This is the set Chromium's sandbox calls USER_LIMITED, plus the
*              job SID (its "unique restricted SID") and the desk SID. None of
*              these SIDs is granted anything on the data directory, the log,
*              the proof keys or another job directory (all: SYSTEM,
*              Administrators, the service account
*              - setup.c), so the worker reaches none of them although it runs as the
*              service account.
*
*              The logon session SID is shared by the service and all workers.
*              That is why the default DACL of the worker's token is replaced:
*              the one a token normally starts with also grants the logon
*              session read and execute access to every process, thread and
*              kernel object created under it - with it, workers could read
*              each other's memory. The replacement names SYSTEM,
*              Administrators, the service account and the job SID. The
*              service's own process gets the same treatment once, at start
*              (sandbox_protect_self).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       jobdir_w   dsc$descriptor *  const           IN
*       sb         sandbox *         -               OUT
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if jobdir_w or
*               err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes security settings of objects (SetTokenInformation).
*               Through build_acl, grant_jobdir, new_job_sid: changes g_evsrc,
*               g_logdate, g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx,
*               g_rnd_stood_in and g_rnd_wait; writes files, pipes or devices;
*               creates, moves or deletes files and directories; opens or
*               creates files; writes the Event Log.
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
int sandbox_open(const config *c, const struct dsc$descriptor *jobdir_w, sandbox *sb,
                 struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(jobdir_w);
    DSC_IN(err);
    static const $DESCRIPTOR(m_open, "OpenProcessToken");
    static const $DESCRIPTOR(m_restrict, "CreateRestrictedToken");
    static const $DESCRIPTOR(m_sids, "cannot build the worker's restricting SIDs");
    static const $DESCRIPTOR(m_dacl, "cannot set the default DACL of the worker's token");
    static const $DESCRIPTOR(m_grant, "cannot grant the worker its job directory");
    static const $DESCRIPTOR(m_low, "cannot lower the worker's integrity level");
    HANDLE self = NULL;
    DWORD world[SANDBOX_SID_WORDS], users[SANDBOX_SID_WORDS], restricted[SANDBOX_SID_WORDS];
    DWORD logon[SANDBOX_SID_WORDS], desk[SANDBOX_SID_WORDS];
    SID_AND_ATTRIBUTES rs_[6];
    struct dsc$descriptor_a rs;        /* the restricting SIDs, by place */
    DWORD nrs = 0, rc;

    mem_fill(sb, 0, sizeof *sb);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY |
                                               TOKEN_ADJUST_DEFAULT, &self)) {
        win_error(err, &m_open, GetLastError());
        return 0;
    }
    if (c->sandbox_sids) {
        /* Attributes must be 0 for restricting SIDs: the mem_fill */
        mem_fill(rs_, 0, sizeof rs_);
        ARR_OF(rs, rs_);
        if (!new_job_sid(sb->job_sid) || !desk_sid(desk) || !user_sid(self, sb->account) ||
            !known_sid(WinWorldSid, world) || !known_sid(WinBuiltinUsersSid, users) ||
            !known_sid(WinRestrictedCodeSid, restricted)) {
            win_error(err, &m_sids, GetLastError());
            goto fail;
        }
        rs_add(&rs, &nrs, (PSID) sb->job_sid);
        rs_add(&rs, &nrs, (PSID) desk);
        rs_add(&rs, &nrs, (PSID) world);
        rs_add(&rs, &nrs, (PSID) users);
        rs_add(&rs, &nrs, (PSID) restricted);
        if (logon_sid(self, logon)) rs_add(&rs, &nrs, (PSID) logon);
        sb->own_sid = 1;
    }
    /* the new handle has the access rights of the one it was made from */
    if (!CreateRestrictedToken(self, DISABLE_MAX_PRIVILEGE, 0, NULL, 0, NULL, nrs, nrs ? rs_ : NULL, &sb->tok)) {
        win_error(err, &m_restrict, GetLastError());
        sb->tok = NULL;
        goto fail;
    }
    if (sb->own_sid) {
        TOKEN_DEFAULT_DACL dd;
        /* one ACL, generic rights: the default DACL of the token, and the
         * DACL of the worker's process and first thread (sandbox_attrs).
         * Windows maps GENERIC_ALL to the rights of each kind of object. */
        if (!build_acl(sb->acl, sizeof sb->acl, sb->account, GENERIC_ALL, sb->job_sid, GENERIC_ALL) ||
            !InitializeSecurityDescriptor(&sb->sd, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&sb->sd, TRUE, (PACL) sb->acl, FALSE)) {
            win_error(err, &m_dacl, GetLastError());
            goto fail;
        }
        dd.DefaultDacl = (PACL) sb->acl;
        if (!SetTokenInformation(sb->tok, TokenDefaultDacl, &dd, sizeof dd)) {
            win_error(err, &m_dacl, GetLastError());
            goto fail;
        }
        sb->sa.nLength = sizeof sb->sa;
        sb->sa.lpSecurityDescriptor = &sb->sd;
        sb->sa.bInheritHandle = FALSE;
        rc = grant_jobdir(jobdir_w, sb->job_sid);
        if (rc != ERROR_SUCCESS) {
            win_error(err, &m_grant, rc);
            goto fail;
        }
    }
    if (c->sandbox_lowil) {
        DWORD low[SANDBOX_SID_WORDS];
        TOKEN_MANDATORY_LABEL tml;
        if (!known_sid(WinLowLabelSid, low)) {
            win_error(err, &m_low, GetLastError());
            goto fail;
        }
        tml.Label.Sid = (PSID) low;
        tml.Label.Attributes = SE_GROUP_INTEGRITY;
        if (!SetTokenInformation(sb->tok, TokenIntegrityLevel, &tml, sizeof tml + GetLengthSid((PSID) low))) {
            win_error(err, &m_low, GetLastError());
            goto fail;
        }
    }
    CloseHandle(self);
    return 1;
fail:
    CloseHandle(self);
    sandbox_close(sb);
    return 0;
}

/*
* Function: sandbox_attrs
*
* Description: The security attributes of the worker's process and of its first
*              thread for CreateProcessAsUser: with a job SID, the DACL that
*              names it (see sandbox_open) - given explicitly, so it does not
*              depend on which token's default Windows would take. Without:
*              NULL, the defaults, as before.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       sb         sandbox *  -               IN/OUT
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
LPSECURITY_ATTRIBUTES sandbox_attrs(sandbox *sb)
{
    return sb->own_sid ? &sb->sa : NULL;
}

/*
* Function: sandbox_started
*
* Description: Sets the DACL of the started worker's token, between
*              CreateProcessAsUser with CREATE_SUSPENDED and ResumeThread: full
*              access for the service account, only query, duplicate and
*              impersonate for the worker's own SID. Only with
*              SandboxRestrictedSids; a failure is logged once as a warning.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       sb         sandbox *  -               IN/OUT
*       process    HANDLE     -               IN
*
* Side effects: Changes security settings of objects (SetKernelObjectSecurity).
*               Through build_acl, plat_log: changes g_evsrc, g_logdate and
*               g_logfile; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; writes
*               the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void sandbox_started(sandbox *sb, HANDLE process)
{
    static const $DESCRIPTOR(m_token, "cannot set the DACL of a worker's token; if LibreOffice now fails to "
                                      "start, the self-test names SandboxRestrictedSids");
    static volatile LONG logged;
    DWORD acl[SANDBOX_ACL_WORDS];
    SECURITY_DESCRIPTOR sd;
    HANDLE pt = NULL;
    if (!sb->own_sid) return;
    if (!OpenProcessToken(process, WRITE_DAC, &pt) ||
        !build_acl(acl, sizeof acl, sb->account, TOKEN_ALL_ACCESS, sb->job_sid,
                   TOKEN_QUERY | TOKEN_QUERY_SOURCE | TOKEN_DUPLICATE | TOKEN_IMPERSONATE | READ_CONTROL) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, (PACL) acl, FALSE) ||
        !SetKernelObjectSecurity(pt, DACL_SECURITY_INFORMATION, &sd)) {
        if (InterlockedExchange(&logged, 1) == 0) {
            $DESCRIPTOR_D(m);
            win_error(&m, &m_token, GetLastError());
            plat_log(LOG_WARN, &m);
            str$free1_dx(&m);
        }
    }
    if (pt) CloseHandle(pt);
}

/*
* Function: sandbox_close
*
* Description: Closes the worker's primary token once the worker is started or
*              could not be.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       sb         sandbox *  -               IN/OUT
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
void sandbox_close(sandbox *sb)
{
    if (sb->tok) CloseHandle(sb->tok);
    sb->tok = NULL;
}

/*
* Function: sandbox_protect_self
*
* Description: The service process itself, once at start: its process object
*              grants access to SYSTEM, Administrators and the account it runs
*              as, and no longer to the logon session.
*
*              A worker runs as the same account in the same logon session.
*              With restricting SIDs it passes the account check on the service
*              process and
*              - through the logon session SID, which the DACL a process normally gets
*              grants read and execute - the second check too. Low integrity
*              then removes reading and writing, but leaves what Windows counts
*              as "execute" on a process, and that includes terminating it: a
*              hostile document could stop the service. Without the logon
*              session in the DACL the second check fails and the worker gets
*              nothing. (Without restricting SIDs there is one check, which the
*              account passes: this changes nothing then, and does no harm.)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if err is not a
*               valid descriptor.
*               Changes security settings of objects (SetKernelObjectSecurity).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int sandbox_protect_self(struct dsc$descriptor *err)
{
    DSC_IN(err);
    static const $DESCRIPTOR(m_self, "cannot restrict access to the service process");
    DWORD account[SANDBOX_SID_WORDS], acl[SANDBOX_ACL_WORDS];
    SECURITY_DESCRIPTOR sd;
    HANDLE tok = NULL;
    int ok;
    /* specific rights: SetKernelObjectSecurity stores the mask as given */
    ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) && user_sid(tok, account) &&
         build_acl(acl, sizeof acl, account, PROCESS_ALL_ACCESS, NULL, 0) &&
         InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) &&
         SetSecurityDescriptorDacl(&sd, TRUE, (PACL) acl, FALSE) &&
         SetKernelObjectSecurity(GetCurrentProcess(), DACL_SECURITY_INFORMATION, &sd);
    if (!ok) win_error(err, &m_self, GetLastError());
    if (tok) CloseHandle(tok);
    return ok;
}

/* ======================================================================== */
/* the window station and desktop the workers run on                        */

/*
 * What the desk SID is granted there.
 *
 * Windows creates the window station and desktop of a service's logon
 * session for the service account. On the window station: the clipboard,
 * global atoms, creating desktops, ending the session, reading
 * attributes. On the desktop: creating windows and menus, enumerating,
 * hooks, reading and writing objects. And the right to change both
 * objects. Of that a worker gets what a program needs in order to have
 * windows of its own, and may read the security descriptor:
 *   - not DESKTOP_HOOKCONTROL: a hook runs code of whoever sets it in
 *     other processes on the desktop, and the workers share the desktop;
 *   - not the clipboard, not WINSTA_CREATEDESKTOP, not WINSTA_EXITWINDOWS
 *     (the job object forbids those as well, see make_job);
 *   - no right to change the two objects (WRITE_DAC, WRITE_OWNER, DELETE).
 * These masks are what the second of the two access checks lets through.
 * Without restricting SIDs there is one check, and the worker has the
 * service account's rights there, as it always had.
 */
#define WORKER_WINSTA  (WINSTA_READATTRIBUTES | WINSTA_ACCESSGLOBALATOMS | READ_CONTROL)
#define WORKER_DESKTOP (DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_CREATEWINDOW | \
                        DESKTOP_CREATEMENU | DESKTOP_ENUMERATE | READ_CONTROL)

/*
* Function: ui_name
*
* Description: the name of a window station or desktop: UTF-16, in a class D
*              string
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       obj        HANDLE            -               IN
*       name       dsc$descriptor *  -               IN/OUT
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
static int ui_name(HANDLE obj, struct dsc$descriptor *name)
{
    DSC_IN(name);
    DWORD need = 0;
    return obj && $VMS_STATUS_SUCCESS(dsc_get_w(name, 256)) &&
           GetUserObjectInformationW(obj, UOI_NAME, WBUF(name), (DWORD) name->dsc$w_length, &need);
}

/*
* Function: ui_grant
*
* Description: One more entry in the DACL of a window station or desktop: "sid:
*              mask". obj: a handle with READ_CONTROL and WRITE_DAC. Returns a
*              Windows error code, ERROR_SUCCESS also when there was nothing to
*              do.
*
*              The DACL is read, copied entry by entry with the new one at the
*              end, and written back - with GetUserObjectSecurity and
*              SetUserObjectSecurity, which hand the descriptor to the object
*              as it is (this is how Microsoft's sample "Starting an
*              Interactive Client Process" adds a logon session to a window
*              station). SetSecurityInfo would do more than asked: it works out
*              inherited entries anew, and for these objects there is nothing
*              to inherit from.
*
*              Two cases leave the DACL alone:
*                - the SID has these rights already (the service was started before on
*                  this window station - by hand, in a console);
*                - the object has no DACL at all, which means access for everybody.
*                  A DACL with one entry in its place would lock everybody else out,
*                  the service itself included.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       obj        HANDLE    -               IN
*       sid        DWORD *   const           IN
*       mask       DWORD     -               IN
*
* Side effects: Changes security settings of objects (AddAccessAllowedAceEx).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       The two cases that leave the DACL alone are branches, not jumps to the end
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD ui_grant(HANDLE obj, const DWORD *sid, DWORD mask)
{
    SECURITY_INFORMATION what = DACL_SECURITY_INFORMATION;
    SECURITY_DESCRIPTOR nsd;
    ACL_SIZE_INFORMATION info;
    PSECURITY_DESCRIPTOR sd = NULL;
    PACL old = NULL, acl = NULL;
    BOOL present = FALSE, dflt = FALSE;
    DWORD have = 1024, need = 0, size, i, rc = ERROR_SUCCESS;
    void *a = NULL;
    int tries, granted = 0;

    /* a descriptor with a handful of entries fits the first buffer; if
     * not, the function says how much it needs, and is asked once more */
    for (tries = 0; ; tries++) {
        sd = (PSECURITY_DESCRIPTOR) zalloc(0, have);
        if (!sd) return ERROR_NOT_ENOUGH_MEMORY;
        if (GetUserObjectSecurity(obj, &what, sd, have, &need)) break;
        rc = GetLastError();
        zfree(0, sd);
        sd = NULL;
        if (rc != ERROR_INSUFFICIENT_BUFFER || tries || need <= have) return rc ? rc : ERROR_INVALID_DATA;
        have = need;
        rc = ERROR_SUCCESS;
    }
    if (!GetSecurityDescriptorDacl(sd, &present, &old, &dflt)) {
        rc = GetLastError();
        goto done;
    }
    /* no DACL: the object is open to everybody, and stays so (the two
     * cases that leave it alone are in the header) */
    if (present && old) {
        mem_fill(&info, 0, sizeof info);
        if (!GetAclInformation(old, &info, sizeof info, AclSizeInformation)) {
            rc = GetLastError();
            goto done;
        }
        for (i = 0; i < info.AceCount && !granted; i++) {
            ACCESS_ALLOWED_ACE *e;
            if (!GetAce(old, i, &a)) {
                rc = GetLastError();
                goto done;
            }
            /* only this kind of entry has its SID where SidStart says, and
             * one that is merely handed down to new desktops grants nothing
             * on the object itself */
            e = (ACCESS_ALLOWED_ACE *) a;
            granted = e->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && !(e->Header.AceFlags & INHERIT_ONLY_ACE) &&
                      EqualSid((PSID) &e->SidStart, (PSID) sid) && (e->Mask & mask) == mask;
        }
        if (!granted) {
            /* the entries there are, and one more: header, mask, SID (the
             * structure's last member is the first four bytes of the SID).
             * All of it multiples of four, as Windows wants an ACL's size
             * to be. */
            size = info.AclBytesInUse + (DWORD) (sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
                   GetLengthSid((PSID) sid);
            size = (size + 3u) & ~3u;
            if (size > 0xFFFFu) {                  /* an ACL's size is 16 bits */
                rc = ERROR_INSUFFICIENT_BUFFER;
                goto done;
            }
            acl = (PACL) zalloc(0, size);
            if (!acl) {
                rc = ERROR_NOT_ENOUGH_MEMORY;
                goto done;
            }
            /* the revision of the original: a copied entry may be of a kind
             * that a lower revision does not know */
            if (!InitializeAcl(acl, size, old->AclRevision)) {
                rc = GetLastError();
                goto done;
            }
            for (i = 0; i < info.AceCount; i++) {
                if (!GetAce(old, i, &a) ||
                    !AddAce(acl, old->AclRevision, MAXDWORD, a, ((ACE_HEADER *) a)->AceSize)) {
                    rc = GetLastError();
                    goto done;
                }
            }
            /* flags 0: for this object, not handed down to desktops created
             * on the window station later. At the end: order matters between
             * entries that deny and entries that allow, and this one allows
             * a SID that no entry denies. */
            if (!AddAccessAllowedAceEx(acl, old->AclRevision, 0, mask, (PSID) sid) ||
                !InitializeSecurityDescriptor(&nsd, SECURITY_DESCRIPTOR_REVISION) ||
                !SetSecurityDescriptorDacl(&nsd, TRUE, acl, FALSE) || !SetUserObjectSecurity(obj, &what, &nsd))
                rc = GetLastError();
        }
    }
done:
    if (acl) zfree(0, acl);
    if (sd) zfree(0, sd);
    return rc;
}

/*
* Function: ui_label_low
*
* Description: the integrity label "low" on a window station or desktop: who
*              passes its DACL may then write to it from a process at low
*              integrity. obj: a handle with WRITE_OWNER (it is the owner's
*              right to set the label).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       obj        HANDLE    -               IN
*
* Side effects: Changes security settings of objects (SetSecurityInfo).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static DWORD ui_label_low(HANDLE obj)
{
    static const DESCRIPTOR_W(sddl, L"S:(ML;;NW;;;LW)");
    PSECURITY_DESCRIPTOR sd = NULL;     /* Windows' memory: LocalFree at the end, whatever
                                           happened (dsc.h, "Memory") */
    PACL sacl = NULL;
    BOOL present = FALSE, dflt = FALSE;
    DWORD rc;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&sddl), SDDL_REVISION_1, &sd, NULL) ||
        !GetSecurityDescriptorSacl(sd, &present, &sacl, &dflt)) {
        rc = GetLastError();
    } else if (!present || !sacl) {
        rc = ERROR_INVALID_DATA;                   /* cannot be: the text above has a label */
    } else {
        /* the label only: neither owner nor DACL is touched */
        rc = SetSecurityInfo(obj, SE_WINDOW_OBJECT, LABEL_SECURITY_INFORMATION, NULL, NULL, NULL, sacl);
    }
    if (sd) LocalFree(sd);
    return rc;
}

/*
* Function: ui_warn
*
* Description: A warning in the log: what, and the text of the Windows error
*              rc.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       dsc$descriptor *  const           IN
*       rc         DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if what is not
*               a valid descriptor.
*               Through plat_log: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static void ui_warn(const struct dsc$descriptor *what, DWORD rc)
{
    DSC_IN(what);
    $DESCRIPTOR_D(m);
    win_error(&m, what, rc);
    plat_log(LOG_WARN, &m);
    str$free1_dx(&m);
}

/*
* Function: sandbox_prepare_desktop
*
* Description: sandbox_prepare_desktop() - the workers can use the window
*              station and desktop they are started on
*
*              A worker is given no window station or desktop of its own:
*              Windows connects it to those of its logon session, which is the
*              service's. It does so when user32 initialises in the worker, by
*              opening both objects with the worker's token - and LibreOffice
*              loads user32 and creates windows there, hidden ones for its
*              message loop, even when it only converts. Two of the token's
*              restrictions are in the way of that unless the objects are
*              prepared for them; once, at service start, before the first
*              worker:
*
*              Restricting SIDs (c->sandbox_sids). Windows creates the window
*              station and desktop of a service's logon session with a DACL for
*              the service account (documented under "Window Station and
*              Desktop Creation"). A token with restricting SIDs needs every
*              access granted twice, to the account and to one of its
*              restricting SIDs, and that DACL names none of the worker's - not
*              the logon session either, which is what the window station of a
*              signed-on user grants. user32 then does not initialise:
*              LibreOffice cannot be loaded, and a program that needs user32
*              from its first instruction ends with exit code 0xC0000142. So
*              both DACLs get one more entry: the desk SID, with WORKER_WINSTA
*              and WORKER_DESKTOP.
*
*              Low integrity (c->sandbox_lowil). Creating a window is a write
*              access to the desktop, and a process may not write to an object
*              labelled above its own level. A desktop without a label counts
*              as medium, so a worker at low integrity could look at it and not
*              use it. The desktop therefore gets the label "low". (Chromium's
*              sandbox lowers the label of the desktop it starts its processes
*              on for the same reason; the interactive desktop of a signed-on
*              user carries the low label from the start.) The window station
*              keeps its level: all that WORKER_WINSTA holds counts as reading
*              or executing, which the level does not limit.
*
*              Neither opens the two objects to anybody else. The label leaves
*              the DACL in charge, and the DACL's new entry is worth something
*              only in a token whose account passes the DACL as well
*              (desk_sid). What a worker may do to the windows of other
*              processes on the desktop is limited by the job's UI restrictions
*              (make_job) and by what the desk SID is not given.
*
*              A step that fails is logged as a warning and is not the end: the
*              self-test shows whether LibreOffice starts, and under which
*              restrictions. When all went well, one line in the log names the
*              two objects - the question after a failed self-test is whether
*              this ran.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Changes the console, the desktop or windows (CloseDesktop).
*               Through plat_log, ui_grant, ui_label_low, ui_warn: changes
*               g_evsrc, g_logdate and g_logfile; writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files; changes security settings of objects; writes
*               the Event Log.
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
void sandbox_prepare_desktop(const config *c)
{
    BLK_IN(c, config);
    static const $DESCRIPTOR(m_station, "cannot let the workers use the service's window station; with "
                                        "SandboxRestrictedSids LibreOffice will not start");
    static const $DESCRIPTOR(m_desktop, "cannot let the workers use the service's desktop; with "
                                        "SandboxRestrictedSids LibreOffice will not start");
    static const $DESCRIPTOR(m_label, "cannot give the service's desktop the low integrity label; with "
                                      "SandboxLowIntegrity LibreOffice may fail to start");
    static const $DESCRIPTOR(m_ready, "the workers' window station and desktop are prepared: ");
    static const $DESCRIPTOR(k_backslash, "\\");
    $DESCRIPTOR_D(ws_name);
    $DESCRIPTOR_D(dk_name);
    DWORD sid[SANDBOX_SID_WORDS];
    HWINSTA ws;
    HDESK dk;
    DWORD rc;
    int named, failed = 0;

    /* The first call into user32 connects the process to the window
     * station and desktop of its logon session, creating them if this is
     * the first process there. Both are then opened again by their names:
     * a handle for each step, with the rights that step needs. Without
     * the names there is nothing to open - each step reports that. */
    named = ui_name((HANDLE) GetProcessWindowStation(), &ws_name) &&
            ui_name((HANDLE) GetThreadDesktop(GetCurrentThreadId()), &dk_name);
    rc = named ? ERROR_SUCCESS : GetLastError();
    if (!named && rc == ERROR_SUCCESS) rc = ERROR_INVALID_HANDLE;

    if (c->sandbox_sids) {
        /* base: what stands in the way of both steps alike (no names, no
         * SID). Each step starts from it and reports its own outcome, so
         * the log names the object that could not be prepared - and with a
         * shared cause, both. */
        DWORD base = rc, r;
        if (base == ERROR_SUCCESS && !desk_sid(sid)) base = ERROR_INVALID_SID;
        r = base;
        if (r == ERROR_SUCCESS) {
            ws = OpenWindowStationW(W(&ws_name), FALSE, READ_CONTROL | WRITE_DAC);
            r = ws ? ui_grant((HANDLE) ws, sid, WORKER_WINSTA) : GetLastError();
            if (ws) CloseWindowStation(ws);
        }
        if (r != ERROR_SUCCESS) {
            ui_warn(&m_station, r);
            failed = 1;
        }
        r = base;
        if (r == ERROR_SUCCESS) {
            dk = OpenDesktopW(W(&dk_name), 0, FALSE, READ_CONTROL | WRITE_DAC);
            r = dk ? ui_grant((HANDLE) dk, sid, WORKER_DESKTOP) : GetLastError();
            if (dk) CloseDesktop(dk);
        }
        if (r != ERROR_SUCCESS) {
            ui_warn(&m_desktop, r);
            failed = 1;
        }
    }
    if (c->sandbox_lowil) {
        DWORD r = rc;
        if (r == ERROR_SUCCESS) {
            /* WRITE_OWNER is the right that setting a mandatory label
             * needs; the DACL is not touched here, so no WRITE_DAC */
            dk = OpenDesktopW(W(&dk_name), 0, FALSE, READ_CONTROL | WRITE_OWNER);
            r = dk ? ui_label_low((HANDLE) dk) : GetLastError();
            if (dk) CloseDesktop(dk);
        }
        if (r != ERROR_SUCCESS) {
            ui_warn(&m_label, r);
            failed = 1;
        }
    }
    if (!failed) {
        $DESCRIPTOR_D(a);
        $DESCRIPTOR_D(b);
        $DESCRIPTOR_D(m);
        if ($VMS_STATUS_SUCCESS(dsc_from_wd(&a, &ws_name, -1)) &&
            $VMS_STATUS_SUCCESS(dsc_from_wd(&b, &dk_name, -1)) &&
            $VMS_STATUS_SUCCESS(str$concat(&m, &m_ready, &a, &k_backslash, &b, DSC_END)))
            plat_log(LOG_INFO, &m);
        str$free1_dx(&a);
        str$free1_dx(&b);
        str$free1_dx(&m);
    }
    str$free1_dx(&ws_name);
    str$free1_dx(&dk_name);
}

/*
* Function: plat_run_worker
*
* Description: converts in -> out (PDF) in a sandboxed process; profile is the
*              LibreOffice user profile directory prepared for this job
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       profile    dsc$descriptor *  const           IN
*       in         dsc$descriptor *  const           IN
*       out        dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile, in,
*               out or err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Ends the process.
*               Starts, ends or controls processes and jobs
*               (AssignProcessToJobObject, CreateProcessAsUserW, ResumeThread,
*               TerminateJobObject, TerminateProcess).
*               Through env_add, make_job, plat_mkdir, sandbox_open,
*               sandbox_started: changes dsc_nul, g_evsrc, g_logdate,
*               g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx, g_rnd_stood_in
*               and 1 more; writes files, pipes or devices; creates, moves or
*               deletes files and directories; opens or creates files; changes
*               security settings of objects; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-20  Bruli       Claude       The self-test's try of dynamic code prohibited, strict handle checks
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_run_worker(const config *c, const struct dsc$descriptor *profile, const struct dsc$descriptor *in,
                    const struct dsc$descriptor *out, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(profile);
    DSC_IN(in);
    DSC_IN(out);
    DSC_IN(err);
    static const $DESCRIPTOR(m_profile, "bad profile path");
    static const $DESCRIPTOR(m_tmp, "cannot create the worker's temp directory");
    static const $DESCRIPTOR(m_args, "worker arguments not representable");
    static const $DESCRIPTOR(m_job, "cannot create the job object");
    static const $DESCRIPTOR(m_start, "cannot start the worker");
    static const $DESCRIPTOR(m_assign, "cannot put the worker into its job");
    static const $DESCRIPTOR(m_timeout, "timeout");
    static const $DESCRIPTOR(m_stopping, "the service is stopping");
    static const $DESCRIPTOR(k_tmp, "\\tmp");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_system32, "\\System32");
    static const $DESCRIPTOR(e_path, "PATH=");
    static const $DESCRIPTOR(e_drive, "SystemDrive=");
    static const $DESCRIPTOR(e_root, "SystemRoot=");
    static const $DESCRIPTOR(e_temp, "TEMP=");
    static const $DESCRIPTOR(e_tmp, "TMP=");
    $DESCRIPTOR_D(cmd);
    $DESCRIPTOR_D(env);
    $DESCRIPTOR_D(jobdir);
    $DESCRIPTOR_D(tmp);
    $DESCRIPTOR_D(sysroot);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(wcmd);
    $DESCRIPTOR_D(wexe);
    $DESCRIPTOR_D(wenv);
    $DESCRIPTOR_D(wdir);
    struct dsc$descriptor sub;
    HANDLE job = NULL;
    sandbox sb;
    PROCESS_INFORMATION pi;
    STARTUPINFOEXW si;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    SIZE_T asz = 0;
    DWORD64 mitigation;
    DWORD child = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED, code = 1, w;
    int rc = CONV_NOSTART, nattr = c->sandbox_mitigations ? 2 : 0, cut;

    mem_fill(&pi, 0, sizeof pi);
    mem_fill(&sb, 0, sizeof sb);
    /* job directory = parent of the profile directory: up to the last
     * backslash, at 1-based position cut (so cut - 1 bytes) */
    cut = dsc_rposition(profile, '\\');
    if (cut <= 1) { str$copy_dx(err, &m_profile); goto done; }
    dsc_part(&sub, profile, 0, (size_t) (cut - 1));
    if (!$VMS_STATUS_SUCCESS(str$copy_dx(&jobdir, &sub)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&tmp, &jobdir, &k_tmp, DSC_END)) || !plat_mkdir(&tmp)) {
        str$copy_dx(err, &m_tmp);
        goto done;
    }

    if (!add_arg(&cmd, &c->worker_path) || !add_arg(&cmd, &c->lo_program_dir) || !add_arg(&cmd, profile) ||
        !add_arg(&cmd, in) || !add_arg(&cmd, out)) {
        str$copy_dx(err, &m_args);
        goto done;
    }
    {
        /* the Windows directory, read into a class D buffer */
        $DESCRIPTOR_D(sr);
        UINT n = 0;
        if ($VMS_STATUS_SUCCESS(dsc_get_w(&sr, MAX_PATH + 1))) n = GetSystemWindowsDirectoryW(WBUF(&sr), WCHARS(&sr));
        if (n == 0 || n >= WCHARS(&sr) || !$VMS_STATUS_SUCCESS(dsc_from_wd(&sysroot, &sr, (int) n))) {
            str$free1_dx(&sr);
            goto done;
        }
        str$free1_dx(&sr);
    }
    /* only what LibreOffice needs: temp files go to the job directory, the
     * program directory is on the PATH for its own helper DLLs */
    if (!$VMS_STATUS_SUCCESS(str$concat(&path, &c->lo_program_dir, &k_semi, &sysroot, &k_system32, DSC_END)))
        goto done;
    {
        struct dsc$descriptor drive;
        dsc_part(&drive, &sysroot, 0, 2);
        if (!env_add(&env, &e_path, &path) || !env_add(&env, &e_drive, &drive) ||
            !env_add(&env, &e_root, &sysroot) || !env_add(&env, &e_temp, &tmp) ||
            !env_add(&env, &e_tmp, &tmp) || !$VMS_STATUS_SUCCESS(str$append(&env, &dsc_nul)))
            goto done;
    }
    /* the command line is a class D string of our own: CreateProcess may
     * write to it */
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wcmd, &cmd)) || !$VMS_STATUS_SUCCESS(dsc_to_w(&wexe, &c->worker_path)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wenv, &env)) || !$VMS_STATUS_SUCCESS(dsc_to_w(&wdir, &jobdir)))
        goto done;

    job = make_job(c, 0);
    if (!job) { win_error(err, &m_job, GetLastError()); goto done; }
    if (!sandbox_open(c, &wdir, &sb, err)) goto done;

    mem_fill(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    if (nattr) {
        InitializeProcThreadAttributeList(NULL, (DWORD) nattr, 0, &asz);
        attrs = (LPPROC_THREAD_ATTRIBUTE_LIST) zalloc(0, asz);
        if (!attrs || !InitializeProcThreadAttributeList(attrs, (DWORD) nattr, 0, &asz)) goto done;
        mitigation = PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                     PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON;
        /* The self-test's try of the two policies not yet in use
         * (config.h, sandbox_trial): no memory made executable at run time
         * - a JIT, code written and then run - and an invalid handle ends
         * the process instead of returning an error an exploit could use
         * to probe. Whether LibreOffice converts under them has not been
         * seen on Windows; the self-test says it at every start, and they
         * stay out of every other conversion until it has. */
        if (c->sandbox_trial)
            mitigation |= PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
                          PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON;
        if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigation,
                                       sizeof mitigation, NULL, NULL) ||
            !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &child,
                                       sizeof child, NULL, NULL))
            goto done;
        si.lpAttributeList = attrs;
    }

    /*
     * CREATE_SUSPENDED: until it is in the job, no instruction runs.
     *
     * DETACHED_PROCESS: the worker gets no console. It is a console
     * program, and for one of those Windows provides a console before the
     * program's first instruction: the caller's, or with CREATE_NO_WINDOW
     * (which this call used to pass) a new one without a window. A
     * service has none to pass on, and a new one is a second process,
     * conhost.exe, started as a child of the worker and under the
     * worker's token. The sandbox is made to prevent just that - the
     * mitigations allow the worker no child process, and with restricting
     * SIDs conhost.exe has no more access to the window station than the
     * worker has. Seen on Windows Server 2025: with any two of the three
     * Sandbox... restrictions on, the worker ended in the start-up code
     * of Windows with exit code 0xC0000142, before main() and before it
     * could write a word about it; with none it ran.
     *
     * The worker needs no console. It reports through <profile>.err and
     * its exit code, and LibreOffice does not miss one: its own program,
     * soffice.bin, is started without.
     */
    if (!CreateProcessAsUserW(sb.tok, W(&wexe), WBUF(&wcmd), sandbox_attrs(&sb), sandbox_attrs(&sb), FALSE,
                              CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS |
                              (nattr ? EXTENDED_STARTUPINFO_PRESENT : 0),
                              WBUF(&wenv), W(&wdir), &si.StartupInfo, &pi)) {
        win_error(err, &m_start, GetLastError());
        goto done;
    }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        win_error(err, &m_assign, GetLastError());
        TerminateProcess(pi.hProcess, 1);
        goto done;
    }
    sandbox_started(&sb, pi.hProcess);
    ResumeThread(pi.hThread);
    {
        /* the worker ends, the time is up, or the service stops - then the
         * conversion is given up at once: nobody is left to show it to,
         * and the request thread is needed back (httpsys_stop) */
        HANDLE hs_[2];
        struct dsc$descriptor_a hs;    /* what is waited for, by place */
        DWORD nh = 1;
        ARR_OF(hs, hs_);
        arr_set_ptr(&hs, 0, pi.hProcess);
        if (win_stop_event()) arr_set_ptr(&hs, nh++, win_stop_event());
        w = WaitForMultipleObjects(nh, hs_, FALSE, c->conv_timeout_s * 1000u);
    }
    if (w == WAIT_OBJECT_0 + 1) {
        TerminateJobObject(job, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        rc = CONV_FAILED;
        str$copy_dx(err, &m_stopping);
        goto done;
    }
    if (w != WAIT_OBJECT_0) {
        TerminateJobObject(job, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        rc = CONV_TIMEOUT;
        str$copy_dx(err, &m_timeout);
        goto done;
    }
    if (!GetExitCodeProcess(pi.hProcess, &code)) code = 1;
    if (code == 0) {
        rc = CONV_OK;
    } else {
        /* the number and what it usually means (wframe.h) */
        rc = CONV_FAILED;
        wx_text(err, code, 0);
    }
done:
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);             /* KILL_ON_JOB_CLOSE: nothing survives */
    sandbox_close(&sb);
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
        zfree(0, attrs);
    }
    str$free1_dx(&wcmd); str$free1_dx(&wexe); str$free1_dx(&wenv); str$free1_dx(&wdir);
    str$free1_dx(&cmd); str$free1_dx(&env); str$free1_dx(&jobdir); str$free1_dx(&tmp);
    str$free1_dx(&sysroot); str$free1_dx(&path);
    return rc;
}
