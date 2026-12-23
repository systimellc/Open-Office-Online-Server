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
 * winplat.c - plat.h on Windows: locks, time, randomness, logging, files,
 * and the UTF-16 descriptors of winutil.h
 */
#include "winutil.h"
#include "rnd.h"
#include "text.h"
#include "font.h"
#include <bcrypt.h>
#include <aclapi.h>
#include <sddl.h>

const DESCRIPTOR_W(w_svc_name, L"OpenOfficeOnlineServer");
const DESCRIPTOR_W(w_svc_account, L"NT SERVICE\\OpenOfficeOnlineServer");
const DESCRIPTOR_W(w_reg_key, L"SOFTWARE\\Systime\\Open Office Online Server");
const DESCRIPTOR_W(w_nul, L"");

/* ======================================================================== */
/* UTF-16 descriptors                                                       */

/*
* Function: dsc_get_w
*
* Description: a class D buffer of n wide characters, all 0, for API output;
*              the API is given WCHARS(&buf) as its size, so it cannot write
*              past the end
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  -               IN/OUT
*       n          size_t            -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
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
unsigned int dsc_get_w(struct dsc$descriptor *w, size_t n)
{
    DSC_IN(w);
    unsigned short bytes;
    unsigned int st;
    if (n == 0 || n > DSC_MAX / sizeof(wchar_t)) return STR$_STRTOOLON;
    bytes = (unsigned short) (n * sizeof(wchar_t));
    /* STR$GET1_DX fills with blanks; an API buffer starts as all NULs */
    st = str$get1_dx(&bytes, w);
    if ($VMS_STATUS_SUCCESS(st)) mem_fill(w->dsc$a_pointer, 0, bytes);
    return st;
}

/*
* Function: dsc_to_w
*
* Description: UTF-8 -> NUL-terminated UTF-16 in a class D string. Invalid
*              UTF-8 is refused (SS$_BADPARAM) instead of becoming U+FFFD, so
*              no two different byte strings name the same file. STR$ status
*              otherwise.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       w          dsc$descriptor *  -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w or s are
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       Own conversion (text.c); MultiByteToWideChar is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_to_w(struct dsc$descriptor *w, const struct dsc$descriptor *s)
{
    DSC_IN(w);
    DSC_IN(s);
    /* The program's own conversion (text.c, "UTF-8 <-> UTF-16"), not
     * MultiByteToWideChar: every path and every name that goes to Windows
     * passes here, much of it text from the network, and turning it into
     * UTF-16 needs no call into the system. Strict, as that call was with
     * MB_ERR_INVALID_CHARS: invalid UTF-8 fails instead of becoming U+FFFD,
     * so no two different byte strings name the same file. */
    return utf8_to_utf16_dx(w, s);
}

/*
* Function: dsc_from_w
*
* Description: UTF-16 (len characters; -1: up to the NUL) -> UTF-8 class D
*              string
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       w          wchar_t *         const           IN
*       len        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       Own conversion (text.c); WideCharToMultiByte is not called any more
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_from_w(struct dsc$descriptor *out, const wchar_t *w, int len)
{
    DSC_IN(out);
    struct dsc64$descriptor units;
    unsigned int st;
    if (len < 0) len = (int) wz_len(w, WZ_MAX);
    if (len == 0) return str$free1_dx(out);
    /* The program's own conversion (text.c, "UTF-8 <-> UTF-16"), not
     * WideCharToMultiByte: what Windows hands over is taken as bytes and
     * checked while it is converted - a surrogate without its other half is
     * refused (SS$_BADPARAM), as it was with WC_ERR_INVALID_CHARS. */
    st = dsc64_view(&units, w, (size_t) len * sizeof(wchar_t));
    if (!$VMS_STATUS_SUCCESS(st)) return st;
    return utf16_to_utf8_dx(out, &units, 0);
}

/*
* Function: dsc_from_wd
*
* Description: The same from a wide DESCRIPTOR - a buffer an API filled, or a
*              wide string of ours: nchars characters of it, or with -1 up to
*              its first NUL. Either way never more than the descriptor holds,
*              which is the point of passing the descriptor instead of W(&d)
*              and a count: the bound is the string's own and cannot be
*              mistyped at the call. dsc_from_w stays for text that is not ours
*              to describe - a string Windows allocated or keeps in a structure
*              of its own (argv, WIN32_FIND_DATAW.cFileName, a string SID) -
*              which Windows terminates.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       w          dsc$descriptor *  const           IN
*       nchars     int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or w are
*               not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       Its check of w strict: NULL passed it, and no caller hands it one
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int dsc_from_wd(struct dsc$descriptor *out, const struct dsc$descriptor *w, int nchars)
{
    DSC_IN(out);
    DSC_IN(w);
    const wchar_t *p = WBUF(w);
    size_t have = WCHARS(w), n;
    if (nchars < 0) {
        /* up to the first NUL, but never past the descriptor's end */
        for (n = 0; n < have && w_at(w, n); n++) { }
    } else {
        n = (size_t) nchars < have ? (size_t) nchars : have;
    }
    if (n == 0 || !p) return str$free1_dx(out);
    return dsc_from_w(out, p, (int) n);
}

/*
* Function: w_text
*
* Description: class S view of the text of a wide descriptor, without the NUL
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  -               OUT
*       w          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if w is not a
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
void w_text(struct dsc$descriptor *v, const struct dsc$descriptor *w)
{
    DSC_IN(w);
    size_t n = w->dsc$w_length;
    dsc_part(v, w, 0, n >= sizeof(wchar_t) ? n - sizeof(wchar_t) : 0);
}

/*
* Function: win_error
*
* Description: out = what + " (Windows error <err>)", the error number in
*              decimal.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       what       dsc$descriptor *  const           IN
*       err        DWORD             -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or what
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
void win_error(struct dsc$descriptor *out, const struct dsc$descriptor *what, DWORD err)
{
    DSC_IN(out);
    DSC_IN(what);
    static const $DESCRIPTOR(k_open, " (Windows error ");
    static const $DESCRIPTOR(k_close, ")");
    /* for the log: statuses not checked (see dsc.h) */
    str$concat(out, what, &k_open, DSC_END);
    dsc_append_u64(out, err);
    str$append(out, &k_close);
}

/* ======================================================================== */
/* synchronisation, time, randomness                                        */

/*
* Function: plat_mutex_init
*
* Description: Makes m an unlocked mutex (an SRW lock).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          plat_mutex *  -               IN/OUT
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
void plat_mutex_init(plat_mutex *m) { InitializeSRWLock(m); }
/*
* Function: plat_mutex_free
*
* Description: Nothing to do: an SRW lock holds no resource of the system.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          plat_mutex *  -               IN/OUT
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
void plat_mutex_free(plat_mutex *m) { (void) m; }   /* SRW locks need no cleanup */
/*
* Function: plat_lock
*
* Description: Locks the mutex m (exclusive SRW lock), waiting until it is
*              free.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          plat_mutex *  -               IN/OUT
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
void plat_lock(plat_mutex *m) { AcquireSRWLockExclusive(m); }
/*
* Function: plat_unlock
*
* Description: Unlocks the mutex m.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       m          plat_mutex *  -               IN/OUT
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
void plat_unlock(plat_mutex *m) { ReleaseSRWLockExclusive(m); }

/*
* Function: filetime_now
*
* Description: The system time as a FILETIME number: 100 ns units since
*              1601-01-01 UTC.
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
static uint64_t filetime_now(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return ((uint64_t) ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

/*
* Function: plat_now_ms
*
* Description: The system time in milliseconds since 1970-01-01 UTC.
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
uint64_t plat_now_ms(void)
{
    /* 11644473600 s between 1601 and 1970 */
    return (filetime_now() - 116444736000000000ULL) / 10000u;
}

/*
* Function: plat_ticks
*
* Description: The current time in .NET ticks (100 ns since 0001-01-01, UTC),
*              the unit of X-WOPI-TimeStamp.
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
uint64_t plat_ticks(void)
{
    /* .NET ticks count from 0001-01-01; 1601 is 504911232000000000 later */
    return filetime_now() + 504911232000000000ULL;
}

/*
* Function: plat_mono_ms
*
* Description: Milliseconds on a clock that only runs forward at the pace of
*              time and is never set: for everything that is a duration - reply
*              deadlines of the worker, idle time of a session, the interval
*              between lock refreshes, how long something took. The two clocks
*              above are the system time, which is set: by time
*              synchronisation, and by hours or days at once when a virtual
*              machine resumes or a checkpoint is restored. Measured on it,
*              every pending worker call would time out at that moment (and an
*              edit session ends when its worker does not answer), or - after a
*              step back - no time-out would fire for as long as the step was.
*              The system time stays in use where a point in time is exchanged
*              with the host: X-WOPI-TimeStamp and access_token_ttl. The zero
*              point is arbitrary (system start); only differences mean
*              anything.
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
uint64_t plat_mono_ms(void)
{
    /* milliseconds since the system started; not affected by setting the
     * clock. Its resolution is that of the timer interrupt (10-16 ms),
     * which is fine for deadlines of seconds and for timings in a log. */
    return GetTickCount64();
}

/*
* Function: plat_random
*
* Description: The system's generator fills the block the descriptor covers:
*              its address with its own length (a word: no count can be too
*              large for the ULONG). A descriptor without memory is refused
*              rather than passed on. Called by rnd_bytes (rnd.c), which asks
*              the entropy daemon first: Windows' generator stands in for it.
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
*   2026-12-23  Bruli       Claude       The server's code asks rnd_bytes: the entropy daemon first, this behind it
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_random(struct dsc$descriptor *out)
{
    DSC_IN(out);
    if (!out->dsc$a_pointer || !out->dsc$w_length) return 0;
    return BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR) out->dsc$a_pointer, (ULONG) out->dsc$w_length,
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

/*
* Function: plat_hmac_sha256
*
* Description: HMAC-SHA-256 (RFC 2104) of data under key: 32 bytes into out. 0
*              if the system's cryptography refuses - callers then do without
*              what they wanted the value for. Used to give a document's host
*              lock an id that only this server can compute (app.c, lock_id).
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       key        dsc$descriptor *   const           IN
*       data       dsc$descriptor *   const           IN
*       out        unsigned char[32]  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key or data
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
int plat_hmac_sha256(const struct dsc$descriptor *key, const struct dsc$descriptor *data, unsigned char out[32])
{
    DSC_IN(key);
    DSC_IN(data);
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    int ok;
    /* The provider is opened for each call: this runs once for every
     * document that is opened for editing, not for every request. With
     * the HMAC flag the "hash" takes a key and is the HMAC; CNG allocates
     * the hash object itself (NULL, 0). */
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
        return 0;
    /* key and data go to CNG as address and length - each pair the two
     * halves of one descriptor */
    ok = BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, NULL, 0, (PUCHAR) key->dsc$a_pointer, (ULONG) key->dsc$w_length, 0)) &&
         BCRYPT_SUCCESS(BCryptHashData(h, (PUCHAR) data->dsc$a_pointer, (ULONG) data->dsc$w_length, 0)) &&
         BCRYPT_SUCCESS(BCryptFinishHash(h, out, 32, 0));
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* ======================================================================== */
/* logging                                                                  */

static SRWLOCK g_logmtx = SRWLOCK_INIT;
static HANDLE  g_logfile = INVALID_HANDLE_VALUE;
/* UTF-16 path of the live log; UTF-8 path of its directory, to build the dated
 * name a daily rotation renames it to (class D) */
static struct dsc$descriptor g_logpath, g_logdir;
static HANDLE  g_evsrc;
static int     g_log_level = 3;   /* LoggingLevel 1..5; 3 (INFO) until configured */
static int     g_logdate;         /* local YYYYMMDD the live log belongs to       */
static int     g_log_keep = 30;   /* LogRetentionDays; 0 = keep forever           */

/*
* Function: plat_log_set_level
*
* Description: Set the active LoggingLevel (1..5): plat_log writes a line only
*              if its level is enabled at this setting. config_finish calls it
*              once the configuration is read; until then the default (3, INFO)
*              applies.
*
* Parameters:
*
*       Parameter      Datatype  const/volatile  Input/Output/Both
*       logging_level  int       -               IN
*
* Side effects: Changes g_log_level.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_log_set_level(int logging_level)
{
    if (logging_level >= 1 && logging_level <= 5) g_log_level = logging_level;
}

/*
* Function: plat_log_set_keep_days
*
* Description: Set how many days of rotated log files are kept (0 = keep
*              forever). On Windows this arms the daily cleanup that deletes
*              older dated archives; the Linux test build logs to stderr and
*              keeps no files, so it is a no-op there. config_finish calls it
*              once the configuration is read.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       days       int       -               IN
*
* Side effects: Changes g_log_keep.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_log_set_keep_days(int days)
{
    if (days >= 0) g_log_keep = days;
}

/*
* Function: log_time_of
*
* Description: The fields of the SYSTEMTIME s as a log_time (text.h) into t:
*              the stamp is checked and written in src/common/text.c, which
*              knows no Windows type. The day of the week and the milliseconds
*              are not part of a stamp.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       t          log_time *    -               OUT
*       s          SYSTEMTIME *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New (log stamps in local time)
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_time_of(log_time *t, const SYSTEMTIME *s)
{
    t->year = s->wYear;
    t->month = s->wMonth;
    t->day = s->wDay;
    t->hour = s->wHour;
    t->minute = s->wMinute;
    t->second = s->wSecond;
}

/*
* Function: log_now
*
* Description: The time now, from ONE reading of the clock: the UTC time into
*              *utc, and into *local the local time of that same instant by the
*              time zone's rules for it (summer time included). Two readings -
*              GetLocalTime beside GetSystemTime - could fall on either side of
*              the change to or from summer time, and a line would carry an
*              hour that does not go with its offset. The conversion's output
*              is cleared first: when it fails it says nothing about it, and
*              nothing unset is read. What the system answers is checked, not
*              trusted (log_offset, text.c): 1 if *local is the local time of
*              *utc - a valid time of the same second, no further from UTC than
*              the widest time zone - else 0, and *local is not to be used.
*              Everything the log does by the local day - the stamp, the day a
*              line is filed under, the age of an archive - takes it from here.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       utc        log_time *  -               OUT
*       local      log_time *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: one checked reading of the clock for all the log does by the local day
*
* Copyright: (C) Bruli, 2026
*
*/
static int log_now(log_time *utc, log_time *local)
{
    SYSTEMTIME st, sl;
    int converted, minutes;
    mem_fill(&sl, 0, sizeof sl);
    GetSystemTime(&st);
    converted = SystemTimeToTzSpecificLocalTime(NULL, &st, &sl) != 0;
    log_time_of(utc, &st);
    log_time_of(local, &sl);
    return log_offset(converted ? local : (const log_time *) 0, utc, &minutes);
}

/*
* Function: log_ymd
*
* Description: The date of t as the number YYYYMMDD: the day a log file belongs
*              to (g_logdate), whose digits are its archive's name
*              (rotate_daily_locked).
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          log_time *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: a date as the number a log file is named by
*
* Copyright: (C) Bruli, 2026
*
*/
static int log_ymd(const log_time *t)
{
    return (int) (t->year * 10000u + t->month * 100u + t->day);
}


static void log_put(int level, const struct dsc$descriptor *raw, int event, int try_lock);

/*
* Function: fatal_to_log
*
* Description: The report of an invalid descriptor (dsc.h, dsc_fatal): every
*              line into the log file, the first also into the Event Log - one
*              event per fault, not one per frame of the stack. The log's lock
*              is only tried: the fault may have been found by this thread
*              while it writes the log, and an SRW lock taken twice by one
*              thread never comes back.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       line       dsc$descriptor *  const           IN
*
* Side effects: Through log_put: changes g_evsrc, g_logdate and g_logfile;
*               writes files, pipes or devices; creates, moves or deletes files
*               and directories; opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
static void fatal_to_log(const struct dsc$descriptor *line)
{
    static int lines;
    log_put(LOG_ERROR, line, lines++ == 0, 1);
}

/*
* Function: win_log_open
*
* Description: the live log wopiserver.log, in log_dir if set else
*              <data_dir>\logs; set once the configuration is known. It rotates
*              daily to a dated archive.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       data_dir   dsc$descriptor *  const           IN
*       log_dir    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data_dir or
*               log_dir are not a valid descriptor.
*               Changes g_logdate, g_logdir, g_logfile and g_logpath.
*               Opens or creates files (CreateFileW).
*               Through dsc_set_fatal_output, plat_mkdir: changes g_fatal_out;
*               creates, moves or deletes files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-13  Bruli       Claude       The log's day from the checked local time (log_now), or not known
*
* Copyright: (C) Bruli, 2026
*
*/
void win_log_open(const struct dsc$descriptor *data_dir, const struct dsc$descriptor *log_dir)
{
    DSC_IN(data_dir);
    DSC_IN_OPT(log_dir);
    static const $DESCRIPTOR(k_logs, "\\logs");
    static const $DESCRIPTOR(k_file, "\\wopiserver.log");
    $DESCRIPTOR_D(p);
    log_time ut, lt;
    unsigned int st;
    dsc_init(&g_logpath);
    dsc_init(&g_logdir);
    /* keep the logs directory (UTF-8): a daily rotation builds the dated
     * archive name <logdir>\YYYYMMDD-wopiserver.log from it, and the cleanup
     * enumerates it. A configured LogDirectory wins (a site keeps logs off the
     * system drive); otherwise the logs live under the data directory. */
    if (log_dir && log_dir->dsc$w_length) st = str$copy_dx(&g_logdir, log_dir);
    else st = str$concat(&g_logdir, data_dir, &k_logs, DSC_END);
    if (!$VMS_STATUS_SUCCESS(st)) return;
    plat_mkdir(&g_logdir);   /* the installer already made it (compressed where
                              * the volume allows); this also covers a path set
                              * by hand after install */
    if ($VMS_STATUS_SUCCESS(str$concat(&p, &g_logdir, &k_file, DSC_END))) dsc_to_w(&g_logpath, &p);
    str$free1_dx(&p);
    if (!g_logpath.dsc$w_length) return;
    g_logfile = CreateFileW(W(&g_logpath), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    /* the day the live log belongs to - or 0, not known: the system gave no
     * sane local time (log_now). The first line that has one sets it then
     * (log_put); until it does, the log is not rotated. */
    g_logdate = log_now(&ut, &lt) ? log_ymd(&lt) : 0;
    /* from now on a fault report goes where the administrator looks */
    dsc_set_fatal_output(fatal_to_log);
}

/*
* Function: win_log_close
*
* Description: Closes the live log file, under the log's lock.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_logfile.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026
*
*/
void win_log_close(void)
{
    AcquireSRWLockExclusive(&g_logmtx);
    if (g_logfile != INVALID_HANDLE_VALUE) CloseHandle(g_logfile);
    g_logfile = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&g_logmtx);
}

/*
* Function: win_event
*
* Description: Writes msg to the Windows Event Log as an information, warning
*              or error event (level), under the service's event source; other
*              levels are ignored.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       msg        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if msg is not a
*               valid descriptor.
*               Changes g_evsrc.
*               Writes the Event Log (RegisterEventSourceW, ReportEventW).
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
void win_event(int level, const struct dsc$descriptor *msg)
{
    DSC_IN(msg);
    /* message ids 1/2/3 carry the text "%1" (wopimsg.mc), so Event
     * Viewer shows our message as it is */
    static const WORD type_[] = { EVENTLOG_INFORMATION_TYPE, EVENTLOG_WARNING_TYPE, EVENTLOG_ERROR_TYPE };
    static const $ARRAY(type, type_);   /* by level: INFO, WARN, ERROR */
    $DESCRIPTOR_D(w);
    LPCWSTR s;                         /* the one string of the event */
    /* only INFO/WARN/ERROR have an Event Log type; DEBUG/TRACE are the
     * developer file-only levels and never reach the Event Log */
    if (level < 0 || level > LOG_ERROR) return;
    if (!g_evsrc) g_evsrc = RegisterEventSourceW(NULL, W(&w_svc_name));
    if (!g_evsrc) return;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, msg))) return;
    s = W(&w);
    ReportEventW(g_evsrc, (WORD) arr_u16(&type, (size_t) level), 0, (DWORD) (level + 1), NULL, 1, 0, &s, NULL);
    str$free1_dx(&w);
}

/*
* Function: archive_day
*
* Description: 1 and, in *day, the number of the day (log_day) the file fd is
*              the archive of, if its name begins as an archive's does: the
*              eight digits of a date that exists, and a '-'
*              (YYYYMMDD-wopiserver.log, rotate_daily_locked). The name is
*              Windows' answer: it is read no further than those nine places of
*              the field it stands in, and the first that is no digit - the
*              name's own end included - ends the reading. A name whose digits
*              are no date is not one of this program's archives, and is not
*              touched for its age.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       fd         WIN32_FIND_DATAW *  const           IN
*       day        long *              -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-13  Bruli       Claude       New: the day an archive is of, by its name; a name that is no date is none
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int archive_day(const WIN32_FIND_DATAW *fd, long *day)
{
    log_time t;
    struct dsc$descriptor name;        /* the name's field, read unit by unit */
    unsigned c, v = 0, i;
    int ok = 1;
    *day = 0;
    dsc_view(&name, fd->cFileName, sizeof fd->cFileName);
    /* the eight digits as the one number YYYYMMDD */
    for (i = 0; ok && i < 8u; i++) {
        c = w_at(&name, i);
        ok = c >= L'0' && c <= L'9';
        if (ok) v = v * 10u + (c - L'0');
    }
    ok = ok && w_at(&name, 8) == L'-';
    if (ok) {
        t.year = v / 10000u;
        t.month = v / 100u % 100u;
        t.day = v % 100u;
        t.hour = 0;
        t.minute = 0;
        t.second = 0;
        ok = log_day(&t, day);
    }
    return ok;
}

/*
* Function: win_log_cleanup
*
* Description: Delete rotated logs older than the retention window. A rotated
*              log is named <logdir>\YYYYMMDD-wopiserver.log; the live
*              wopiserver.log has no date prefix and so is never matched.
*              g_log_keep is the number of days kept (0 = keep forever, nothing
*              deleted). An archive goes when the days between its date and
*              today are more than that: today is the local day of one checked
*              reading of the clock (log_now), each archive's day is the date
*              its name begins with (archive_day), and the days between the two
*              are counted by the program itself (log_day) - calendar-correct
*              across month and year ends, and no call into the system. Where
*              today is not known, nothing is deleted. The enumeration mirrors
*              plat_fonts_copy: each UTF-16 file name becomes a UTF-8
*              descriptor (dsc_from_w), the delete path is built with STR$,
*              then converted back for DeleteFileW. No lock is taken: these are
*              closed archive files, not the open handle.
*
* Parameters:
*
*       None
*
* Side effects: Creates, moves or deletes files and directories (DeleteFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-13  Bruli       Claude       Today from the checked local time; ages counted here, no FILETIME calls
*
* Copyright: (C) Bruli, 2026
*
*/
void win_log_cleanup(void)
{
    static const $DESCRIPTOR(k_glob, "\\*-wopiserver.log");
    static const $DESCRIPTOR(k_bs, "\\");
    $DESCRIPTOR_D(pat);
    $DESCRIPTOR_D(wpat);
    WIN32_FIND_DATAW fd;
    HANDLE f = INVALID_HANDLE_VALUE;
    log_time ut, lt;
    long today = 0, then = 0;
    int more;
    /* Nothing is looked for where no log is kept for a number of days
     * (retention off, no log directory), and where today is not known: the
     * system gave no sane local time (log_now), and a day that is not known
     * ages no file. */
    if (g_log_keep != 0 && g_logdir.dsc$w_length && log_now(&ut, &lt) && log_day(&lt, &today) &&
        $VMS_STATUS_SUCCESS(str$concat(&pat, &g_logdir, &k_glob, DSC_END)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wpat, &pat)))
        f = FindFirstFileExW(W(&wpat), FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    str$free1_dx(&pat);
    str$free1_dx(&wpat);
    more = f != INVALID_HANDLE_VALUE;
    while (more) {
        $DESCRIPTOR_D(name);
        $DESCRIPTOR_D(path);
        $DESCRIPTOR_D(wpath);
        /* The glob also matches e.g. "x-wopiserver.log": only a name that
         * begins as an archive's (archive_day) is one, and it goes when its
         * day lies further back than the days kept - the days between two
         * dates, counted by the program (log_day). */
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && archive_day(&fd, &then) &&
            today - then > (long) g_log_keep && $VMS_STATUS_SUCCESS(dsc_from_w(&name, fd.cFileName, -1)) &&
            $VMS_STATUS_SUCCESS(str$concat(&path, &g_logdir, &k_bs, &name, DSC_END)) &&
            $VMS_STATUS_SUCCESS(dsc_to_w(&wpath, &path)))
            DeleteFileW(W(&wpath));
        str$free1_dx(&name);
        str$free1_dx(&path);
        str$free1_dx(&wpath);
        more = FindNextFileW(f, &fd) != 0;
    }
    if (f != INVALID_HANDLE_VALUE) FindClose(f);
}

/*
* Function: rotate_daily_locked
*
* Description: Rename the live log to <logdir>\YYYYMMDD-wopiserver.log and open
*              a fresh one. Called with g_logmtx held when the local day has
*              changed, so each day's lines end in a file named for that day.
*              The dated name is built with STR$ and the date digit by digit
*              (no formatting library), as the line timestamp is; the date is
*              the day being closed (g_logdate), not the new one.
*
*              No worker races this rename. The sandboxed workers never hold
*              the log: only the service calls win_log_open, the worker std
*              handles are a pipe and NUL (sandbox.c, editworker.c) and never
*              this file, the logs directory carries a medium-integrity NW/NR
*              label (setup.c label_logs) the low-integrity worker cannot
*              write, and the handle is opened FILE_SHARE_READ so no second
*              writer can open it at all. Every write to the live handle is
*              this process's plat_log under g_logmtx, and this
*              close/rename/reopen runs inside plat_log holding that same lock
*              - so a write and a rotation can never overlap. Do not add a
*              direct writer to the log, or hand the handle to a worker,
*              without revisiting this.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       today      int       -               IN
*
* Side effects: Changes g_logdate and g_logfile.
*               Creates, moves or deletes files and directories (MoveFileExW).
*               Opens or creates files (CreateFileW).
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
static void rotate_daily_locked(int today)
{
    static const $DESCRIPTOR(k_sep, "\\");
    static const $DESCRIPTOR(k_suffix, "-wopiserver.log");
    char ymd[8];
    struct dsc$descriptor dstamp;      /* the eight digits, written through it */
    $DESCRIPTOR_D(name);      /* UTF-8 <logdir>\YYYYMMDD-wopiserver.log */
    $DESCRIPTOR_D(dated_w);   /* its UTF-16 form for MoveFileExW         */
    int y = g_logdate / 10000, m = g_logdate / 100 % 100, d = g_logdate % 100;
    dsc_view(&dstamp, ymd, sizeof ymd);
    ch_put(&dstamp, 0, (unsigned) ('0' + y / 1000 % 10));
    ch_put(&dstamp, 1, (unsigned) ('0' + y / 100 % 10));
    ch_put(&dstamp, 2, (unsigned) ('0' + y / 10 % 10));
    ch_put(&dstamp, 3, (unsigned) ('0' + y % 10));
    ch_put(&dstamp, 4, (unsigned) ('0' + m / 10));
    ch_put(&dstamp, 5, (unsigned) ('0' + m % 10));
    ch_put(&dstamp, 6, (unsigned) ('0' + d / 10));
    ch_put(&dstamp, 7, (unsigned) ('0' + d % 10));
    if (g_logdir.dsc$w_length &&
        $VMS_STATUS_SUCCESS(str$concat(&name, &g_logdir, &k_sep, &dstamp, &k_suffix, DSC_END)) &&
        $VMS_STATUS_SUCCESS(dsc_to_w(&dated_w, &name))) {
        CloseHandle(g_logfile);
        g_logfile = INVALID_HANDLE_VALUE;
        /* if a file of that day already exists (a restart on the same day), it
         * is replaced; the service appends within one day, rotates across days */
        MoveFileExW(W(&g_logpath), W(&dated_w), MOVEFILE_REPLACE_EXISTING);
        g_logfile = CreateFileW(W(&g_logpath), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    }
    g_logdate = today;
    str$free1_dx(&name);
    str$free1_dx(&dated_w);
    /* a new day: prune archives that have aged out of the retention window.
     * Safe to call here with g_logmtx held - it touches only the dated
     * archive files, never the live handle. */
    win_log_cleanup();
}

/*
* Function: plat_log
*
* Description: INFO goes to the log file only (one line per request would flood
*              the Event Log); warnings and errors go to both. DEBUG/TRACE are
*              the developer levels and go to the file only. Each line is
*              filtered by LoggingLevel and written as one line whatever it
*              contains (log_clean, text.h).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       raw        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if raw is not a
*               valid descriptor.
*               Through log_put: changes g_evsrc, g_logdate and g_logfile;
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
void plat_log(int level, const struct dsc$descriptor *raw)
{
    DSC_IN(raw);
    log_put(level, raw, 1, 0);
}

/*
* Function: log_put
*
* Description: plat_log, and the fault report: event says whether a warning or
*              an error also goes to the Event Log, try_lock whether the log's
*              lock is only tried (a line that finds it taken is not written to
*              the file)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       level      int               -               IN
*       raw        dsc$descriptor *  const           IN
*       event      int               -               IN
*       try_lock   int               -               IN
*
* Side effects: Changes g_logdate.
*               Writes files, pipes or devices (WriteFile).
*               Through rotate_daily_locked, win_event: changes g_evsrc and
*               g_logfile; creates, moves or deletes files and directories;
*               opens or creates files; writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-13  Bruli       Claude       Stamp in local time with its offset, from one clock reading; rotated on its day
*   2026-12-13  Bruli       Claude       The clock read by log_now; a day not known at the open set by the first line
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static void log_put(int level, const struct dsc$descriptor *raw, int event, int try_lock)
{
    static const $DESCRIPTOR(lv_info, " INFO  ");
    static const $DESCRIPTOR(lv_warn, " WARN  ");
    static const $DESCRIPTOR(lv_error, " ERROR ");
    static const $DESCRIPTOR(lv_debug, " DEBUG ");
    static const $DESCRIPTOR(lv_trace, " TRACE ");
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const struct dsc$descriptor *const lv_[] = { &lv_info, &lv_warn, &lv_error, &lv_debug, &lv_trace };
    static const $ARRAY(lv, lv_);
    /* lowest LoggingLevel at which each level is written, indexed by the enum
     * value (INFO=0..TRACE=4): ERROR from 1, WARN from 2, INFO from 3, DEBUG
     * from 4, TRACE from 5 - so raising LoggingLevel only ever adds lines */
    static const int need_[] = { 3, 2, 1, 4, 5 };
    static const $ARRAY(need, need_);
    static const $DESCRIPTOR(m_lost, "(a log message was lost: out of memory)");
    log_time ut, lt;
    int local_ok;
    $DESCRIPTOR_D(stamp);
    $DESCRIPTOR_D(line);
    $DESCRIPTOR_D(clean);
    const struct dsc$descriptor *msg = &clean;
    DWORD w;
    if (level < 0 || level > 4 || arr_int(&need, (size_t) level) > g_log_level) return;   /* filtered out */
    /* never the text as it came: if it cannot be cleaned, a constant says
     * that something is missing */
    if (!$VMS_STATUS_SUCCESS(log_clean(&clean, raw, LOG_LINE_MAX))) msg = &m_lost;
    /* The stamp is the local time, with its offset from UTC, where the
     * system gives a sane one (log_now: one reading of the clock, checked);
     * else the UTC time with its 'Z', and the log is not rotated on that
     * line. */
    local_ok = log_now(&ut, &lt);
    /* a log line: the statuses of the stamp and the line not checked (see dsc.h) */
    log_stamp(&stamp, local_ok ? &lt : (const log_time *) 0, &ut);
    str$concat(&line, &stamp, (const struct dsc$descriptor *) arr_ptr(&lv, (size_t) level), msg, &k_crlf, DSC_END);
    if (try_lock ? TryAcquireSRWLockExclusive(&g_logmtx) : (AcquireSRWLockExclusive(&g_logmtx), TRUE)) {
        if (g_logfile != INVALID_HANDLE_VALUE) {
            /* rotate on a day change so each day lands in its own dated file.
             * The day is the local date of the line's own stamp, so a line
             * stamped after midnight is the first line of the new file;
             * g_logdate==0 means the day was not known when the log was
             * opened, and the first line that has one sets it. Not while a
             * fault is reported: the rotation is work that may fail. Not on
             * a line without a sane local time either: its day is not known,
             * and the next line that has one rotates. */
            if (!try_lock && local_ok) {
                int today = log_ymd(&lt);
                if (!g_logdate) g_logdate = today;   /* not known when the log was opened */
                else if (today != g_logdate) rotate_daily_locked(today);
            }
            if (g_logfile != INVALID_HANDLE_VALUE)
                WriteFile(g_logfile, line.dsc$a_pointer, (DWORD) line.dsc$w_length, &w, NULL);
        }
        ReleaseSRWLockExclusive(&g_logmtx);
    }
    str$free1_dx(&line);
    str$free1_dx(&stamp);
    /* only real problems reach the Event Log; INFO would flood it and
     * DEBUG/TRACE are file-only developer levels */
    if (event && (level == LOG_WARN || level == LOG_ERROR)) win_event(level, msg);
    str$free1_dx(&clean);
}

/* ======================================================================== */
/* files                                                                    */

/*
* Function: plat_mkdir
*
* Description: Creates the directory path (UTF-8). 1 if it was created or
*              already exists, else 0.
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
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_mkdir(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    $DESCRIPTOR_D(w);
    int ok;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) return 0;
    ok = CreateDirectoryW(W(&w), NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    str$free1_dx(&w);
    return ok;
}

/*
* Function: plat_mkdir_closed
*
* Description: plat_mkdir_closed() - plat.h. The directory is made with its
*              access control list, in one call, so that it is at no moment
*              open to anybody else:
*
*                  D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;OW)
*
*              P: protected - nothing is inherited from the directory above,
*              whatever that one lets in. SY, BA: SYSTEM and the
*              Administrators. OW: the owner, which is the account that makes
*              the directory - the service's own. OICI: the same for every file
*              and directory made inside. Nobody else is named, so nobody else
*              gets in; a worker, which runs as the service's account under
*              restricting SIDs, is not let in by any of the three either (the
*              second of its two access checks finds none of its SIDs). Made by
*              this call or not at all: CreateDirectoryW fails where the name
*              is taken, and that is the answer 0.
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
*   2026-12-23  Bruli       Claude       New (the directory of the web fonts' copies)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_mkdir_closed(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    static const DESCRIPTOR_W(sddl, L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;OW)");
    $DESCRIPTOR_D(w);
    PSECURITY_DESCRIPTOR sd = NULL;     /* Windows' memory: LocalFree below, whatever
                                           happened (dsc.h, "Memory") */
    SECURITY_ATTRIBUTES sa;
    int ok = 0;
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, path)) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&sddl), SDDL_REVISION_1, &sd, NULL)) {
        sa.nLength = (DWORD) sizeof sa;
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        ok = CreateDirectoryW(W(&w), &sa) != 0;
    }
    if (sd) LocalFree(sd);
    str$free1_dx(&w);
    return ok;
}

/*
* Function: label_low
*
* Description: the mandatory label "low": the low-integrity worker may write
*              below it. Inherited by everything created inside (OI, CI). NW:
*              no write up.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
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
static int label_low(const struct dsc$descriptor *dir)
{
    DSC_IN(dir);
    static const DESCRIPTOR_W(sddl, L"S:(ML;OICI;NW;;;LW)");
    PSECURITY_DESCRIPTOR sd = NULL;     /* Windows' memory: LocalFree on every path below
                                           (dsc.h, "Memory") */
    PACL sacl = NULL;
    BOOL present = FALSE, dflt = FALSE;
    DWORD rc;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(W(&sddl), SDDL_REVISION_1, &sd, NULL))
        return 0;
    if (!GetSecurityDescriptorSacl(sd, &present, &sacl, &dflt) || !present) {
        LocalFree(sd);
        return 0;
    }
    rc = SetNamedSecurityInfoW(WBUF(dir), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION, NULL, NULL, NULL, sacl);
    LocalFree(sd);
    return rc == ERROR_SUCCESS;
}

/*
* Function: plat_mkdir_job
*
* Description: A new directory with a random name under <data_dir>/jobs; path
*              (class D) receives it. The service, SYSTEM and administrators
*              have it through the data directory; it is where a sandboxed
*              worker may write. Which worker: on Windows the one that is
*              started on it - the platform grants the directory to that
*              worker's own SID when it starts it (sandbox.c) - or, with
*              SandboxRestrictedSids off, every worker.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       path       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Creates, moves or deletes files and directories
*               (CreateDirectoryW).
*               Through label_low, plat_mkdir, rnd_bytes: changes g_evsrc,
*               g_logdate, g_logfile, g_rnd_ask_at, g_rnd_from, g_rnd_mtx,
*               g_rnd_stood_in and g_rnd_wait; writes files, pipes or devices;
*               opens or creates files; changes security settings of objects;
*               writes the Event Log.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_mkdir_job(const config *c, struct dsc$descriptor *path)
{
    BLK_IN(c, config);
    DSC_IN(path);
    static const $DESCRIPTOR(k_jobs, "\\jobs");
    static const $DESCRIPTOR(k_bs, "\\");
    unsigned char r[12];
    struct dsc$descriptor r_d;      /* the block above: filled, then written as hex */
    $DESCRIPTOR_D(jobs);
    $DESCRIPTOR_D(w);
    int ok = 0;
    mem_fill(r, 0, sizeof r);
    dsc_view(&r_d, r, sizeof r);
    if (!rnd_bytes(&r_d)) return 0;
    /* the job directory inherits the protected DACL of <data>\jobs (set by
     * setup: SYSTEM, Administrators, the service SID) */
    if (!$VMS_STATUS_SUCCESS(str$concat(&jobs, &c->data_dir, &k_jobs, DSC_END)) || !plat_mkdir(&jobs)) goto done;
    if (!$VMS_STATUS_SUCCESS(str$concat(path, &jobs, &k_bs, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_hex(path, &r_d)))
        goto done;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, path)) || !CreateDirectoryW(W(&w), NULL)) goto done;
    ok = !c->sandbox_lowil || label_low(&w);
done:
    str$free1_dx(&w);
    str$free1_dx(&jobs);
    return ok;
}

/*
* Function: plat_write_file
*
* Description: A new file with data as its whole content; never writes into a
*              file that exists. data is a 64-bit descriptor: a file can be
*              longer than a string.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       path       dsc$descriptor *    const           IN
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or data
*               are not a valid descriptor.
*               Writes files, pipes or devices (WriteFile).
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
int plat_write_file(const struct dsc$descriptor *path, const struct dsc64$descriptor *data)
{
    DSC_IN(path);
    DSC64_IN(data);
    $DESCRIPTOR_D(w);
    HANDLE h;
    DWORD done = 0;
    uint64_t n = data->dsc64$pq_pointer ? data->dsc64$q_length : 0;
    int ok;
    /* WriteFile's count is a DWORD: more than that is refused, not cut */
    if (n > 0xFFFFFFFFu || !$VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) {
        str$free1_dx(&w);
        return 0;
    }
    /* CREATE_NEW: never write through a file someone placed there */
    h = CreateFileW(W(&w), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    /* the address with its own length (an empty file is written as none) */
    ok = !n || (WriteFile(h, data->dsc64$pq_pointer, (DWORD) n, &done, NULL) && done == n);
    CloseHandle(h);
    return ok;
}

/*
* Function: open_for_read
*
* Description: Opens a file for reading only if it is a file and not a way to
*              another: no reparse point (symbolic link, junction), no
*              directory - and, with one_name, no second hard link.
*              INVALID_HANDLE_VALUE otherwise.
*
*              one_name is the rule for a file the sandboxed worker wrote
*              (open_plain_file): a second name could be the name of a file the
*              worker may not read itself. It is not the rule for a font file
*              the system lists (plat_read_font): the files Windows comes with
*              have two names, one of them in its component store.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       one_name   int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Opens or creates files (CreateFileW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-23  Bruli       Claude       The opening of open_plain_file, with the second name as the caller's choice
*
* Copyright: (C) Bruli, 2026
*
*/
static HANDLE open_for_read(const struct dsc$descriptor *path, int one_name)
{
    DSC_IN(path);
    $DESCRIPTOR_D(w);
    HANDLE h;
    BY_HANDLE_FILE_INFORMATION fi;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) {
        str$free1_dx(&w);
        return INVALID_HANDLE_VALUE;
    }
    /* FILE_FLAG_OPEN_REPARSE_POINT: a link is opened as the link itself,
     * never followed; the attribute check then rejects it */
    h = CreateFileW(W(&w), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return h;
    if (!GetFileInformationByHandle(h, &fi) || (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (one_name && fi.nNumberOfLinks != 1)) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

/*
* Function: open_plain_file
*
* Description: opens a file for reading only if it is a plain file: no reparse
*              point (symbolic link, junction) and no second hard link. Files
*              the sandboxed worker wrote are opened this way, so it cannot
*              point the service at a file it may not read itself.
*              INVALID_HANDLE_VALUE otherwise.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Through open_for_read: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-23  Bruli       Claude       Its opening is open_for_read
*
* Copyright: (C) Bruli, 2026
*
*/
HANDLE open_plain_file(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    return open_for_read(path, 1);
}

/*
* Function: plat_file_size
*
* Description: The size of the plain file path in bytes, or -1 if it cannot be
*              opened.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Through open_plain_file: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int64_t plat_file_size(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    HANDLE h = open_plain_file(path);
    LARGE_INTEGER sz;
    int64_t r = -1;
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (GetFileSizeEx(h, &sz)) r = sz.QuadPart;
    CloseHandle(h);
    return r;
}

/*
* Function: plat_read_head
*
* Description: the first n bytes of a file, all of them or failure: the callers
*              compare them with a file type's signature, and a shorter file
*              has none
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       head       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path or head
*               are not a valid descriptor.
*               Through open_plain_file: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_read_head(const struct dsc$descriptor *path, struct dsc$descriptor *head)
{
    DSC_IN(path);
    DSC_IN(head);
    HANDLE h = open_plain_file(path);
    DWORD got = 0;
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    /* read into the block the descriptor covers: its address, its length */
    ok = head->dsc$a_pointer && head->dsc$w_length &&
         ReadFile(h, head->dsc$a_pointer, (DWORD) head->dsc$w_length, &got, NULL) && got == head->dsc$w_length;
    CloseHandle(h);
    return ok;
}

/*
* Function: remove_w
*
* Description: Deletes a file or a directory tree. A reparse point (junction,
*              symbolic link, mount point) is removed as an entry and never
*              entered: the worker can create junctions in its job directory,
*              and following one would delete whatever it points to with the
*              service's rights.
*
*              The recursion works on the UTF-16 names Windows returns, not on
*              UTF-8: NTFS allows names that are not valid UTF-16 (unpaired
*              surrogates), which have no UTF-8 form - converted, they could
*              not be deleted. Child paths are joined with STR$CONCAT from byte
*              views of the pieces (the parent without its NUL, "\", the name)
*              and w_nul.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       p          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if p is not a
*               valid descriptor.
*               Changes w_nul.
*               Creates, moves or deletes files and directories (DeleteFileW,
*               RemoveDirectoryW, SetFileAttributesW).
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
static void remove_w(const struct dsc$descriptor *p)
{
    DSC_IN(p);
    static const DESCRIPTOR_W(w_star, L"\\*");
    static const DESCRIPTOR_W(w_bs, L"\\");
    DWORD a = GetFileAttributesW(W(p));
    WIN32_FIND_DATAW fd;
    HANDLE f;
    struct dsc$descriptor text, sep;
    $DESCRIPTOR_D(pat);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(W(p), a & ~(DWORD) FILE_ATTRIBUTE_READONLY);
        DeleteFileW(W(p));
        return;
    }
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        RemoveDirectoryW(W(p));           /* the junction, not its target */
        return;
    }
    w_text(&text, p);
    w_text(&sep, &w_bs);
    if (!$VMS_STATUS_SUCCESS(str$concat(&pat, &text, &w_star, DSC_END))) return;
    f = FindFirstFileExW(W(&pat), FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    str$free1_dx(&pat);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            size_t k = wz_len(fd.cFileName, sizeof fd.cFileName / sizeof(wchar_t));
            struct dsc$descriptor name;    /* the name, without its NUL */
            $DESCRIPTOR_D(child);
            dsc_view(&name, fd.cFileName, k * sizeof(wchar_t));
            if ((k == 1 && w_at(&name, 0) == L'.') || (k == 2 && w_at(&name, 0) == L'.' && w_at(&name, 1) == L'.'))
                continue;
            if ($VMS_STATUS_SUCCESS(str$concat(&child, &text, &sep, &name, &w_nul, DSC_END))) remove_w(&child);
            str$free1_dx(&child);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(W(p));
}

/*
* Function: read_whole
*
* Description: Reads the open file h to its end into into, a piece at a time,
*              and closes it: 1, or 0 if a piece could not be read, the file is
*              longer than max - it is refused rather than cut: the caller
*              would otherwise serve a page that ends in the middle - or into
*              did not take it.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       h          HANDLE    -               IN
*       into       buf *     -               IN/OUT
*       max        uint64_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if into is not
*               a valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-23  Bruli       Claude       The loop of plat_read_file, for plat_read_font as well
*
* Copyright: (C) Bruli, 2026
*
*/
static int read_whole(HANDLE h, buf *into, uint64_t max)
{
    BLK_IN(into, buf);
    unsigned char part[8192];
    struct dsc64$descriptor v;
    uint64_t got = 0;
    int ok = 1;
    for (;;) {
        DWORD k = 0;
        if (!ReadFile(h, part, (DWORD) sizeof part, &k, NULL)) { ok = 0; break; }
        if (k == 0) break;
        if (k > max - got) { ok = 0; break; }
        got += k;
        if (!$VMS_STATUS_SUCCESS(dsc64_view(&v, part, k)) || !buf_append64(into, &v)) { ok = 0; break; }
    }
    CloseHandle(h);
    return ok && !into->failed;
}

/*
* Function: plat_read_file
*
* Description: Reads the plain file path into into, a piece at a time (plat.h).
*              The file is opened as plat_file_size opens one (open_plain_file:
*              no link, no directory, one name), and a file longer than max is
*              refused rather than cut (read_whole).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       into       buf *             -               IN/OUT
*       max        uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if into is not
*               a valid buf.
*               Through open_plain_file: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New (the OneNote view)
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-23  Bruli       Claude       Its loop is read_whole
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_read_file(const struct dsc$descriptor *path, buf *into, uint64_t max)
{
    DSC_IN(path);
    BLK_IN(into, buf);
    HANDLE h = open_plain_file(path);
    return h != INVALID_HANDLE_VALUE && read_whole(h, into, max);
}

/*
* Function: plat_read_font
*
* Description: plat_read_font() - plat.h: plat_read_file for a font file the
*              system or an administrator names. No link is followed and no
*              directory read, but the file may have a second name: the fonts
*              Windows comes with lie in its Fonts directory and in its
*              component store, one file under two names, and open_plain_file
*              would refuse every one of them.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*       into       buf *             -               IN/OUT
*       max        uint64_t          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if into is not
*               a valid buf.
*               Through open_for_read: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_read_font(const struct dsc$descriptor *path, buf *into, uint64_t max)
{
    DSC_IN(path);
    BLK_IN(into, buf);
    HANDLE h = open_for_read(path, 0);
    return h != INVALID_HANDLE_VALUE && read_whole(h, into, max);
}

/*
* Function: plat_ui_load
*
* Description: The texts of the language tag (de-DE), from its language DLL
*              (lang\<tag>\wopiui.dll next to the program): strings 0 to count
*              - 1 of its string table, appended to into as records of uitext.c
*              - a 16-bit number, a 16-bit length (little-endian) and the UTF-8
*              bytes. The DLL is read as data; nothing of it runs. 1, or 0 if
*              there is no such DLL or it cannot be read (the language is then
*              not offered).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       tag        dsc$descriptor *  const           IN
*       count      unsigned int      -               IN
*       into       buf *             -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tag is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if into is not
*               a valid buf.
*               Loads libraries into the process (LoadLibraryExW).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_ui_load(const struct dsc$descriptor *tag, unsigned int count, buf *into)
{
    DSC_IN(tag);
    BLK_IN(into, buf);
    static const $DESCRIPTOR(k_lang, "lang\\");
    static const $DESCRIPTOR(k_dll, "\\wopiui.dll");
    $DESCRIPTOR_D(w);
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(text);
    HMODULE h = NULL;
    DWORD n = 0;
    unsigned int id;
    int ok = 0;
    /* the folder of the program: the languages are installed below it.
     * 32767 characters is the longest path Windows has; a result that
     * fills the buffer was cut off. */
    if ($VMS_STATUS_SUCCESS(dsc_get_w(&w, 32767))) n = GetModuleFileNameW(NULL, WBUF(&w), WCHARS(&w));
    if (n == 0 || n >= WCHARS(&w)) goto done;
    while (n > 0 && w_at(&w, n - 1) != L'\\') n--;
    if (!$VMS_STATUS_SUCCESS(dsc_from_wd(&dir, &w, (int) n)) ||
        !$VMS_STATUS_SUCCESS(str$concat(&path, &dir, &k_lang, tag, &k_dll, DSC_END)))
        goto done;
    str$free1_dx(&w);
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, &path))) goto done;
    /* As data, never as code: the file is mapped for its resources, its
     * entry point does not run and nothing it imports is loaded
     * (LOAD_LIBRARY_AS_IMAGE_RESOURCE); nobody may write to it while it is
     * mapped (LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE). A language DLL has no
     * code, and one that had would not run here either. */
    h = LoadLibraryExW((LPCWSTR) dsc_z16(&w), NULL, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!h) goto done;
    for (id = 0; id < count && id <= 0xffffu; id++) {
        const wchar_t *p = NULL;
        unsigned char head[4];
        struct dsc64$descriptor v;     /* the record's head, written through it */
        /* with a size of 0, LoadStringW gives the address of the string
         * in the mapped module and its length - no copy, no limit of a
         * buffer of ours; the string has no NUL there, its length is all
         * there is */
        int len = LoadStringW(h, id, (LPWSTR) (void *) &p, 0);
        if (len <= 0 || !p) continue;
        str$free1_dx(&text);
        if (!$VMS_STATUS_SUCCESS(dsc_from_w(&text, p, len))) continue;
        /* the record: number and length, each two bytes, little-endian */
        if (!$VMS_STATUS_SUCCESS(dsc64_view(&v, head, sizeof head))) goto done;
        wr_le16(&v, 0, id);
        wr_le16(&v, 2, text.dsc$w_length);
        if (!buf_append64(into, &v) ||
            !buf_append(into, &text))
            goto done;
    }
    ok = !into->failed;
done:
    if (h) FreeLibrary(h);
    str$free1_dx(&w);
    str$free1_dx(&dir);
    str$free1_dx(&path);
    str$free1_dx(&text);
    return ok;
}

/*
* Function: plat_remove_tree
*
* Description: Removes the file or directory path with everything in it. A
*              junction or link is removed itself, never followed; read-only
*              files are made writable first. Nothing happens if path does not
*              exist.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       path       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if path is not
*               a valid descriptor.
*               Through remove_w: changes w_nul; creates, moves or deletes
*               files and directories.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
void plat_remove_tree(const struct dsc$descriptor *path)
{
    DSC_IN(path);
    $DESCRIPTOR_D(w);
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) remove_w(&w);
    str$free1_dx(&w);
}

/*
* Function: fonts_walk
*
* Description: The font files of the directory from, for plat_fonts_copy and
*              plat_fonts_list: every plain file in it that begins like a font
*              file is counted in found - until max_files files or max_bytes
*              bytes are reached - and, with paths, its full path appended to
*              paths with a line feed after it; without paths and with to,
*              copied into the directory to. 0 if the directory cannot be read
*              at all.
*
*              The directory is an administrator's (the data directory, or
*              FontsDir), the files in it are fonts of the server's choosing,
*              and the copies go into the job directory of one worker, where
*              they get the access rights everything in that directory has:
*              CopyFile gives a new file the rights its directory hands down,
*              not the ones of its source. A file is taken only if it is a
*              plain one (plat_read_head opens no link and nothing with a
*              second name) and begins like a font. A name Windows allows and
*              UTF-8 cannot express is passed over: nobody named a font file
*              so.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       from       dsc$descriptor *  const           IN
*       to         dsc$descriptor *  const           IN
*       paths      buf *             -               IN/OUT
*       max_files  unsigned          -               IN
*       max_bytes  uint64_t          -               IN
*       found      fonts_found *     -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if from or to
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if paths is not
*               a valid buf.
*               Creates, moves or deletes files and directories (CopyFileW).
*               Through plat_read_head: opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The cases of an entry are branches; no jumps to the end of the loop
*   2026-12-23  Bruli       Claude       The walk of plat_fonts_copy, which can list the files as well (web fonts)
*
* Copyright: (C) Bruli, 2026
*
*/
static int fonts_walk(const struct dsc$descriptor *from, const struct dsc$descriptor *to, buf *paths,
                      unsigned max_files, uint64_t max_bytes, fonts_found *found)
{
    DSC_IN(from);
    DSC_IN_OPT(to);
    BLK_IN_OPT(paths, buf);
    static const $DESCRIPTOR(k_all, "\\*");
    static const $DESCRIPTOR(k_bs, "\\");
    static const $DESCRIPTOR(k_nl, "\n");
    $DESCRIPTOR_D(pat);
    $DESCRIPTOR_D(wpat);
    WIN32_FIND_DATAW fd;
    HANDLE f = INVALID_HANDLE_VALUE;
    mem_fill(found, 0, sizeof *found);
    if ($VMS_STATUS_SUCCESS(str$concat(&pat, from, &k_all, DSC_END)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wpat, &pat)))
        f = FindFirstFileExW(W(&wpat), FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    str$free1_dx(&pat);
    str$free1_dx(&wpat);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        $DESCRIPTOR_D(name);
        $DESCRIPTOR_D(src);
        $DESCRIPTOR_D(dst);
        $DESCRIPTOR_D(wsrc);
        $DESCRIPTOR_D(wdst);
        unsigned char head[16];
        struct dsc$descriptor head_d;   /* the block the file's first bytes go into */
        uint64_t size = ((uint64_t) fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        int ok = 0;
        /* a folder is not looked into; an entry whose name cannot be had is
         * passed over */
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            $VMS_STATUS_SUCCESS(dsc_from_w(&name, fd.cFileName, -1))) {
            /* A link, a file this account may not read - a font file that
             * was moved here from a user's profile has kept the rights it
             * had there - or one that is no font by its first bytes: not
             * taken, and counted if its name says "font", so that the log
             * can say why a font that was put here is not there. */
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                !$VMS_STATUS_SUCCESS(str$concat(&src, from, &k_bs, &name, DSC_END)) ||
                !$VMS_STATUS_SUCCESS(dsc_view(&head_d, head, sizeof head)) ||
                !plat_read_head(&src, &head_d) || font_sfnt_kind(&head_d) == FONT_NONE) {
                found->refused += font_file_name(&name) ? 1u : 0u;
            } else if (found->files >= max_files || size > max_bytes - found->bytes) {
                found->more = 1;
            } else {
                if (paths) ok = buf_append(paths, &src) && buf_append(paths, &k_nl);
                else
                    ok = !to || ($VMS_STATUS_SUCCESS(str$concat(&dst, to, &k_bs, &name, DSC_END)) &&
                                 $VMS_STATUS_SUCCESS(dsc_to_w(&wsrc, &src)) &&
                                 $VMS_STATUS_SUCCESS(dsc_to_w(&wdst, &dst)) && CopyFileW(W(&wsrc), W(&wdst), TRUE));
                if (ok) {
                    found->files++;
                    found->bytes += size;
                }
            }
        }
        str$free1_dx(&name);
        str$free1_dx(&src);
        str$free1_dx(&dst);
        str$free1_dx(&wsrc);
        str$free1_dx(&wdst);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return 1;
}

/*
* Function: plat_fonts_copy
*
* Description: plat_fonts_copy() - plat.h; the walk is fonts_walk.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       from       dsc$descriptor *  const           IN
*       to         dsc$descriptor *  const           IN
*       max_files  unsigned          -               IN
*       max_bytes  uint64_t          -               IN
*       found      fonts_found *     -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if from or to
*               are not a valid descriptor.
*               Through fonts_walk: creates, moves or deletes files and
*               directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-11  Bruli       Claude       The cases of an entry are branches; no jumps to the end of the loop
*   2026-12-23  Bruli       Claude       Its walk is fonts_walk, shared with plat_fonts_list
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_fonts_copy(const struct dsc$descriptor *from, const struct dsc$descriptor *to, unsigned max_files,
                    uint64_t max_bytes, fonts_found *found)
{
    DSC_IN(from);
    DSC_IN_OPT(to);
    return fonts_walk(from, to, NULL, max_files, max_bytes, found);
}

/*
* Function: plat_fonts_list
*
* Description: plat_fonts_list() - plat.h: the walk of plat_fonts_copy
*              (fonts_walk), which appends each file's path instead of copying
*              the file. A font file of any size is listed; the reader of each
*              has its own limit.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       dir        dsc$descriptor *  const           IN
*       paths      buf *             -               IN/OUT
*       max_files  unsigned          -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if dir is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if paths is not
*               a valid buf.
*               Through fonts_walk: creates, moves or deletes files and
*               directories; opens or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-23  Bruli       Claude       New (web fonts for the OneNote page)
*
* Copyright: (C) Bruli, 2026
*
*/
int plat_fonts_list(const struct dsc$descriptor *dir, buf *paths, unsigned max_files)
{
    DSC_IN(dir);
    BLK_IN(paths, buf);
    fonts_found found;
    return fonts_walk(dir, NULL, paths, max_files, UINT64_MAX, &found) && !paths->failed;
}

/* ======================================================================== */
/* console output                                                           */

/*
* Function: out_dsc
*
* Description: Writes the UTF-8 string s to the standard output: as UTF-16 to a
*              console, as it is to a file or pipe.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Writes files, pipes or devices (WriteConsoleW, WriteFile).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
void out_dsc(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return;
    /* a console wants UTF-16; a redirected handle gets the UTF-8 bytes */
    if (GetFileType(h) == FILE_TYPE_CHAR) {
        $DESCRIPTOR_D(wide);
        if ($VMS_STATUS_SUCCESS(dsc_to_w(&wide, s))) WriteConsoleW(h, W(&wide), WCHARS(&wide) - 1, &w, NULL);
        str$free1_dx(&wide);
    } else {
        WriteFile(h, s->dsc$a_pointer, (DWORD) s->dsc$w_length, &w, NULL);
    }
}

