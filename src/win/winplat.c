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
#include "cluster.h"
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

size_t w_len(const wchar_t *w)
{
    size_t n = 0;
    while (w[n]) n++;
    return n;
}

unsigned int dsc_get_w(struct dsc$descriptor *w, size_t n)
{
    unsigned short bytes;
    unsigned int st;
    if (n == 0 || n > DSC_MAX / sizeof(wchar_t)) return STR$_STRTOOLON;
    bytes = (unsigned short) (n * sizeof(wchar_t));
    /* STR$GET1_DX fills with blanks; an API buffer starts as all NULs */
    st = str$get1_dx(&bytes, w);
    if ($VMS_STATUS_SUCCESS(st)) mem_fill(w->dsc$a_pointer, 0, bytes);
    return st;
}

unsigned int dsc_to_w(struct dsc$descriptor *w, const struct dsc$descriptor *s)
{
    int n = 0;
    unsigned int st;
    if (s->dsc$w_length) {
        /* MB_ERR_INVALID_CHARS: invalid UTF-8 fails instead of becoming
         * U+FFFD, so no two different byte strings name the same file */
        n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s->dsc$a_pointer, (int) s->dsc$w_length, NULL, 0);
        if (n <= 0) return SS$_BADPARAM;
    }
    /* n characters and the NUL, written into the STR$ allocation */
    st = dsc_get_w(w, (size_t) n + 1);
    if (!$VMS_STATUS_SUCCESS(st)) return st;
    if (n && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s->dsc$a_pointer, (int) s->dsc$w_length, WBUF(w),
                                 n) != n)
        return SS$_BADPARAM;
    return SS$_NORMAL;
}

unsigned int dsc_from_w(struct dsc$descriptor *out, const wchar_t *w, int len)
{
    $DESCRIPTOR_D(t);
    int n;
    unsigned short bytes;
    unsigned int st;
    if (len < 0) len = (int) w_len(w);
    if (len == 0) return str$free1_dx(out);
    n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, len, NULL, 0, NULL, NULL);
    if (n <= 0) return SS$_BADPARAM;
    if ((unsigned) n > DSC_MAX) return STR$_STRTOOLON;
    /* converted straight into a class D string of the exact length */
    bytes = (unsigned short) n;
    st = str$get1_dx(&bytes, &t);
    if (!$VMS_STATUS_SUCCESS(st)) return st;
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, len, t.dsc$a_pointer, n, NULL, NULL);
    st = str$copy_dx(out, &t);
    str$free1_dx(&t);
    return st;
}

void w_text(struct dsc$descriptor *v, const struct dsc$descriptor *w)
{
    size_t n = w->dsc$w_length;
    dsc_part(v, w, 0, n >= sizeof(wchar_t) ? n - sizeof(wchar_t) : 0);
}

void win_error(struct dsc$descriptor *out, const struct dsc$descriptor *what, DWORD err)
{
    static const $DESCRIPTOR(k_open, " (Windows error ");
    static const $DESCRIPTOR(k_close, ")");
    /* for the log: statuses not checked (see dsc.h) */
    str$concat(out, what, &k_open, DSC_END);
    dsc_append_u64(out, err);
    str$append(out, &k_close);
}

/* ======================================================================== */
/* synchronisation, time, randomness                                        */

void plat_mutex_init(plat_mutex *m) { InitializeSRWLock(m); }
void plat_mutex_free(plat_mutex *m) { (void) m; }   /* SRW locks need no cleanup */
void plat_lock(plat_mutex *m) { AcquireSRWLockExclusive(m); }
void plat_unlock(plat_mutex *m) { ReleaseSRWLockExclusive(m); }

/* FILETIME: 100 ns since 1601-01-01 UTC */
static uint64_t filetime_now(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return ((uint64_t) ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

uint64_t plat_now_ms(void)
{
    /* 11644473600 s between 1601 and 1970 */
    return (filetime_now() - 116444736000000000ULL) / 10000u;
}

uint64_t plat_ticks(void)
{
    /* .NET ticks count from 0001-01-01; 1601 is 504911232000000000 later */
    return filetime_now() + 504911232000000000ULL;
}

uint64_t plat_mono_ms(void)
{
    /* milliseconds since the system started; not affected by setting the
     * clock. Its resolution is that of the timer interrupt (10-16 ms),
     * which is fine for deadlines of seconds and for timings in a log. */
    return GetTickCount64();
}

int plat_random(void *p, size_t n)
{
    if (n > 0xFFFFFFFFu) return 0;
    return BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR) p, (ULONG) n, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

int plat_hmac_sha256(const void *key, size_t klen, const void *data, size_t n, unsigned char out[32])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    int ok;
    if (klen > 0xFFFFFFFFu || n > 0xFFFFFFFFu) return 0;
    /* The provider is opened for each call: this runs once for every
     * document that is opened for editing, not for every request. With
     * the HMAC flag the "hash" takes a key and is the HMAC; CNG allocates
     * the hash object itself (NULL, 0). */
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
        return 0;
    ok = BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, NULL, 0, (PUCHAR) key, (ULONG) klen, 0)) &&
         BCRYPT_SUCCESS(BCryptHashData(h, (PUCHAR) data, (ULONG) n, 0)) &&
         BCRYPT_SUCCESS(BCryptFinishHash(h, out, 32, 0));
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* ======================================================================== */
/* logging                                                                  */

static SRWLOCK g_logmtx = SRWLOCK_INIT;
static HANDLE  g_logfile = INVALID_HANDLE_VALUE;
/* UTF-16 paths of the log and of its previous generation (class D) */
static struct dsc$descriptor g_logpath, g_logold;
static HANDLE  g_evsrc;

#define LOG_MAX ((LONGLONG) 10 * 1024 * 1024)

void win_log_open(const struct dsc$descriptor *data_dir)
{
    static const $DESCRIPTOR(k_logs, "\\logs");
    static const $DESCRIPTOR(k_file, "\\wopiserver.log");
    static const $DESCRIPTOR(k_old, "\\wopiserver.log.1");
    $DESCRIPTOR_D(dir);
    $DESCRIPTOR_D(p);
    dsc_init(&g_logpath);
    dsc_init(&g_logold);
    if (!$VMS_STATUS_SUCCESS(str$concat(&dir, data_dir, &k_logs, DSC_END))) return;
    plat_mkdir(&dir);
    if ($VMS_STATUS_SUCCESS(str$concat(&p, &dir, &k_file, DSC_END))) dsc_to_w(&g_logpath, &p);
    if ($VMS_STATUS_SUCCESS(str$concat(&p, &dir, &k_old, DSC_END))) dsc_to_w(&g_logold, &p);
    str$free1_dx(&dir);
    str$free1_dx(&p);
    if (!g_logpath.dsc$w_length) return;
    g_logfile = CreateFileW(W(&g_logpath), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
}

void win_log_close(void)
{
    AcquireSRWLockExclusive(&g_logmtx);
    if (g_logfile != INVALID_HANDLE_VALUE) CloseHandle(g_logfile);
    g_logfile = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&g_logmtx);
}

void win_event(int level, const struct dsc$descriptor *msg)
{
    /* message ids 1/2/3 carry the text "%1" (wopimsg.mc), so Event
     * Viewer shows our message as it is */
    static const WORD type[] = { EVENTLOG_INFORMATION_TYPE, EVENTLOG_WARNING_TYPE, EVENTLOG_ERROR_TYPE };
    $DESCRIPTOR_D(w);
    LPCWSTR s[1];
    if (!g_evsrc) g_evsrc = RegisterEventSourceW(NULL, W(&w_svc_name));
    if (!g_evsrc) return;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, msg))) return;
    s[0] = W(&w);
    ReportEventW(g_evsrc, type[level], 0, (DWORD) (level + 1), NULL, 1, 0, s, NULL);
    str$free1_dx(&w);
}

/* INFO goes to the log file only (one line per request would flood the
 * Event Log); warnings and errors go to both. The message is written as
 * one line whatever it contains (log_clean, text.h). */
void plat_log(int level, const struct dsc$descriptor *raw)
{
    static const $DESCRIPTOR(lv_info, " INFO  ");
    static const $DESCRIPTOR(lv_warn, " WARN  ");
    static const $DESCRIPTOR(lv_error, " ERROR ");
    static const $DESCRIPTOR(k_crlf, "\r\n");
    static const struct dsc$descriptor *const lv[] = { &lv_info, &lv_warn, &lv_error };
    static const $DESCRIPTOR(m_lost, "(a log message was lost: out of memory)");
    SYSTEMTIME t;
    char ts[20];
    struct dsc$descriptor stamp;
    $DESCRIPTOR_D(line);
    $DESCRIPTOR_D(clean);
    const struct dsc$descriptor *msg = &clean;
    DWORD w;
    /* never the text as it came: if it cannot be cleaned, a constant says
     * that something is missing */
    if (!$VMS_STATUS_SUCCESS(log_clean(&clean, raw, LOG_LINE_MAX))) msg = &m_lost;
    GetSystemTime(&t);
    /* "YYYY-MM-DDTHH:MM:SSZ", digit by digit (no formatting library) */
    ts[0] = (char) ('0' + t.wYear / 1000 % 10);
    ts[1] = (char) ('0' + t.wYear / 100 % 10);
    ts[2] = (char) ('0' + t.wYear / 10 % 10);
    ts[3] = (char) ('0' + t.wYear % 10);
    ts[4] = '-';
    ts[5] = (char) ('0' + t.wMonth / 10);
    ts[6] = (char) ('0' + t.wMonth % 10);
    ts[7] = '-';
    ts[8] = (char) ('0' + t.wDay / 10);
    ts[9] = (char) ('0' + t.wDay % 10);
    ts[10] = 'T';
    ts[11] = (char) ('0' + t.wHour / 10);
    ts[12] = (char) ('0' + t.wHour % 10);
    ts[13] = ':';
    ts[14] = (char) ('0' + t.wMinute / 10);
    ts[15] = (char) ('0' + t.wMinute % 10);
    ts[16] = ':';
    ts[17] = (char) ('0' + t.wSecond / 10);
    ts[18] = (char) ('0' + t.wSecond % 10);
    ts[19] = 'Z';
    dsc_view(&stamp, ts, sizeof ts);
    /* a log line: status not checked (see dsc.h) */
    str$concat(&line, &stamp, lv[level], msg, &k_crlf, DSC_END);
    AcquireSRWLockExclusive(&g_logmtx);
    if (g_logfile != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz;
        if (GetFileSizeEx(g_logfile, &sz) && sz.QuadPart > LOG_MAX && g_logold.dsc$w_length) {
            /* one generation is kept: wopiserver.log.1 */
            CloseHandle(g_logfile);
            MoveFileExW(W(&g_logpath), W(&g_logold), MOVEFILE_REPLACE_EXISTING);
            g_logfile = CreateFileW(W(&g_logpath), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
        }
        if (g_logfile != INVALID_HANDLE_VALUE)
            WriteFile(g_logfile, line.dsc$a_pointer, (DWORD) line.dsc$w_length, &w, NULL);
    }
    ReleaseSRWLockExclusive(&g_logmtx);
    str$free1_dx(&line);
    if (level != LOG_INFO) win_event(level, msg);
    str$free1_dx(&clean);
}

/* ======================================================================== */
/* files                                                                    */

int plat_mkdir(const struct dsc$descriptor *path)
{
    $DESCRIPTOR_D(w);
    int ok;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) return 0;
    ok = CreateDirectoryW(W(&w), NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    str$free1_dx(&w);
    return ok;
}

/* the mandatory label "low": the low-integrity worker may write below it.
 * Inherited by everything created inside (OI, CI). NW: no write up. */
static int label_low(const struct dsc$descriptor *dir)
{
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

int plat_mkdir_job(const config *c, struct dsc$descriptor *path)
{
    static const $DESCRIPTOR(k_jobs, "\\jobs");
    static const $DESCRIPTOR(k_bs, "\\");
    unsigned char r[12];
    $DESCRIPTOR_D(jobs);
    $DESCRIPTOR_D(w);
    int ok = 0;
    if (!plat_random(r, sizeof r)) return 0;
    /* the job directory inherits the protected DACL of <data>\jobs (set by
     * setup: SYSTEM, Administrators, the service SID) */
    if (!$VMS_STATUS_SUCCESS(str$concat(&jobs, &c->data_dir, &k_jobs, DSC_END)) || !plat_mkdir(&jobs)) goto done;
    if (!$VMS_STATUS_SUCCESS(str$concat(path, &jobs, &k_bs, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_append_hex(path, r, sizeof r)))
        goto done;
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&w, path)) || !CreateDirectoryW(W(&w), NULL)) goto done;
    ok = !c->sandbox_lowil || label_low(&w);
done:
    str$free1_dx(&w);
    str$free1_dx(&jobs);
    return ok;
}

int plat_write_file(const struct dsc$descriptor *path, const void *p, size_t n)
{
    $DESCRIPTOR_D(w);
    HANDLE h;
    DWORD done = 0;
    int ok;
    if (n > 0xFFFFFFFFu || !$VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) {
        str$free1_dx(&w);
        return 0;
    }
    /* CREATE_NEW: never write through a file someone placed there */
    h = CreateFileW(W(&w), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    str$free1_dx(&w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, p, (DWORD) n, &done, NULL) && done == n;
    CloseHandle(h);
    return ok;
}

HANDLE open_plain_file(const struct dsc$descriptor *path)
{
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
        (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fi.nNumberOfLinks != 1) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

int64_t plat_file_size(const struct dsc$descriptor *path)
{
    HANDLE h = open_plain_file(path);
    LARGE_INTEGER sz;
    int64_t r = -1;
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (GetFileSizeEx(h, &sz)) r = sz.QuadPart;
    CloseHandle(h);
    return r;
}

int plat_read_head(const struct dsc$descriptor *path, unsigned char *p, size_t n)
{
    HANDLE h = open_plain_file(path);
    DWORD got = 0;
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = ReadFile(h, p, (DWORD) n, &got, NULL) && got == n;
    CloseHandle(h);
    return ok;
}

/*
 * Deletes a file or a directory tree. A reparse point (junction, symbolic
 * link, mount point) is removed as an entry and never entered: the
 * worker can create junctions in its job directory, and following one
 * would delete whatever it points to with the service's rights.
 *
 * The recursion works on the UTF-16 names Windows returns, not on UTF-8:
 * NTFS allows names that are not valid UTF-16 (unpaired surrogates),
 * which have no UTF-8 form - converted, they could not be deleted. Child
 * paths are joined with STR$CONCAT from byte views of the pieces (the
 * parent without its NUL, "\", the name) and w_nul.
 */
static void remove_w(const struct dsc$descriptor *p)
{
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
            size_t k = w_len(fd.cFileName);
            struct dsc$descriptor name;
            $DESCRIPTOR_D(child);
            if ((k == 1 && fd.cFileName[0] == L'.') || (k == 2 && fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.'))
                continue;
            dsc_view(&name, fd.cFileName, k * sizeof(wchar_t));
            if ($VMS_STATUS_SUCCESS(str$concat(&child, &text, &sep, &name, &w_nul, DSC_END))) remove_w(&child);
            str$free1_dx(&child);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(W(p));
}

void plat_remove_tree(const struct dsc$descriptor *path)
{
    $DESCRIPTOR_D(w);
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&w, path))) remove_w(&w);
    str$free1_dx(&w);
}

/*
 * plat_fonts_copy() - plat.h.
 *
 * The directory is an administrator's (the data directory, or FontsDir),
 * the files in it are fonts of the server's choosing, and the copies go
 * into the job directory of one worker, where they get the access rights
 * everything in that directory has: CopyFile gives a new file the rights
 * its directory hands down, not the ones of its source. A file is taken
 * only if it is a plain one (plat_read_head opens no link and nothing
 * with a second name) and begins like a font. A name Windows allows and
 * UTF-8 cannot express is passed over: nobody named a font file so.
 */
int plat_fonts_copy(const struct dsc$descriptor *from, const struct dsc$descriptor *to, unsigned max_files,
                    uint64_t max_bytes, fonts_found *found)
{
    static const $DESCRIPTOR(k_all, "\\*");
    static const $DESCRIPTOR(k_bs, "\\");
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
        uint64_t size = ((uint64_t) fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        int ok = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!$VMS_STATUS_SUCCESS(dsc_from_w(&name, fd.cFileName, -1))) goto next;
        /* A link, a file this account may not read - a font file that was
         * moved here from a user's profile has kept the rights it had
         * there - or one that is no font by its first bytes: not taken,
         * and counted if its name says "font", so that the log can say
         * why a font that was put here is not there. */
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !$VMS_STATUS_SUCCESS(str$concat(&src, from, &k_bs, &name, DSC_END)) ||
            !plat_read_head(&src, head, sizeof head) || font_sfnt_kind(head, sizeof head) == FONT_NONE) {
            found->refused += font_file_name(&name) ? 1u : 0u;
            goto next;
        }
        if (found->files >= max_files || size > max_bytes - found->bytes) {
            found->more = 1;
            goto next;
        }
        ok = !to || ($VMS_STATUS_SUCCESS(str$concat(&dst, to, &k_bs, &name, DSC_END)) &&
                     $VMS_STATUS_SUCCESS(dsc_to_w(&wsrc, &src)) && $VMS_STATUS_SUCCESS(dsc_to_w(&wdst, &dst)) &&
                     CopyFileW(W(&wsrc), W(&wdst), TRUE));
        if (ok) {
            found->files++;
            found->bytes += size;
        }
    next:
        str$free1_dx(&name);
        str$free1_dx(&src);
        str$free1_dx(&dst);
        str$free1_dx(&wsrc);
        str$free1_dx(&wdst);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return 1;
}

/* ======================================================================== */
/* console output                                                           */

void out_dsc(const struct dsc$descriptor *s)
{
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

/* ---- cluster edit lock: an exclusive lock on a shared file ------------ *
 * The file lives on shared storage (a Cluster Shared Volume or an SMB
 * share named by ClusterLockDir) so every server in the farm contends for
 * the same byte range. LOCKFILE_FAIL_IMMEDIATELY makes a held lock an
 * instant refusal rather than a wait. A Failover Cluster or $ENQ backend
 * could replace this behind the same two calls (plat.h).                   */
struct clock_hold { HANDLE h; };   /* INVALID_HANDLE_VALUE: single-node sentinel */

clock_hold *plat_clock_acquire(const config *c, const struct dsc$descriptor *name, struct dsc$descriptor *err)
{
    static const $DESCRIPTOR(m_open, "cannot open the cluster lock file");
    static const $DESCRIPTOR(m_held, "the document is being edited on another server");
    clock_hold *w = (clock_hold *) zalloc(0, sizeof *w);
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(wpath);
    OVERLAPPED ov;
    if (!w) return NULL;
    w->h = INVALID_HANDLE_VALUE;
    if (!cluster_lock_path(c, name, &path)) return w;         /* single node: granted */
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wpath, &path))) { str$copy_dx(err, &m_open); goto fail; }
    w->h = CreateFileW(W(&wpath), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (w->h == INVALID_HANDLE_VALUE) { win_error(err, &m_open, GetLastError()); goto fail; }
    mem_fill(&ov, 0, sizeof ov);
    if (!LockFileEx(w->h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
        str$copy_dx(err, &m_held);
        CloseHandle(w->h);
        goto fail;
    }
    str$free1_dx(&path);
    str$free1_dx(&wpath);
    return w;
fail:
    str$free1_dx(&path);
    str$free1_dx(&wpath);
    zfree(0, w);
    return NULL;
}

void plat_clock_release(clock_hold *w)
{
    if (!w) return;
    if (w->h != INVALID_HANDLE_VALUE) {
        OVERLAPPED ov;
        mem_fill(&ov, 0, sizeof ov);
        UnlockFileEx(w->h, 0, 1, 0, &ov);
        CloseHandle(w->h);
    }
    zfree(0, w);
}
