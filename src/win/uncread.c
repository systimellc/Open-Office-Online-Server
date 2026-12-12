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
 * uncread.c - plat_unc_read(): Online Viewer documents on file shares
 *
 * The service reads \\server\share\... itself, as NT SERVICE\OpenOfficeOnlineServer.
 * On the network a virtual account acts as the computer account
 * (DOMAIN\HOST$), so a share must grant that account read access - and
 * only shares this server should read need to. In a workgroup no other
 * server knows the computer account: reading shares needs a domain.
 *
 * The SMB client logs on to the named server with the machine's
 * credentials on its own, which is what makes UNC paths from users
 * dangerous (a hostile server can relay that logon). The defences:
 *   - the server name is in OnlineViewerHosts (checked by the caller,
 *     viewer_check), with the strict syntax of unc_check (no WebDAV
 *     "@SSL" forms, no device paths);
 *   - it resolves only to allowed addresses (win_resolve_ok, as for HTTP:
 *     no loopback, no link-local). The SMB client resolves again; this
 *     check is a second line behind the host list, not a guarantee;
 *   - the path is opened as \\?\UNC\server\share\..., without Win32
 *     normalisation, so the name opened is the name checked;
 *   - only a plain file is read: a directory, a symbolic link or another
 *     reparse point is refused, never followed.
 */
#include "winutil.h"

/* bytes per ReadFile, and the size of the copy buffer */
#define CHUNK 65536

/*
* Function: open_error
*
* Description: The fetch result for a Windows error of opening a file on a
*              share: FETCH_NOTFOUND for a missing file, path, server or share,
*              FETCH_DENIED for access denied or an unknown computer account,
*              FETCH_FAILED otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       e          DWORD     -               IN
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
static int open_error(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_BAD_NETPATH:          /* server unknown or unreachable */
    case ERROR_BAD_NET_NAME:         /* no such share                 */
        return FETCH_NOTFOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_LOGON_FAILURE:        /* the computer account is unknown there */
        return FETCH_DENIED;
    default:
        return FETCH_FAILED;
    }
}

/*
* Function: plat_unc_read
*
* Description: Copies \\server\share\...\file (already checked by unc_check()
*              and against OnlineViewerHosts) to dst, at most max bytes. Only a
*              plain file is read - no directory, no reparse point. FETCH_*;
*              err gets a detail for the log.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          config *          const           IN
*       unc        dsc$descriptor *  const           IN
*       max        uint64_t          -               IN
*       dst        dsc$descriptor *  const           IN
*       err        dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if unc, dst or
*               err are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if c is not a
*               valid config.
*               Writes files, pipes or devices (WriteFile).
*               Opens or creates files (CreateFileW).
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
int plat_unc_read(const config *c, const struct dsc$descriptor *unc, uint64_t max,
                  const struct dsc$descriptor *dst, struct dsc$descriptor *err)
{
    BLK_IN(c, config);
    DSC_IN(unc);
    DSC_IN(dst);
    DSC_IN(err);
    static const $DESCRIPTOR(m_unc, "not a UNC path");
    static const $DESCRIPTOR(m_open, "cannot open the file on the share");
    static const $DESCRIPTOR(m_plain, "not a plain file");
    static const $DESCRIPTOR(m_size, "cannot read the file size");
    static const $DESCRIPTOR(m_large, "file larger than MaxFileSizeMB");
    static const $DESCRIPTOR(m_create, "cannot create the job file");
    static const $DESCRIPTOR(m_read, "reading the file on the share failed");
    static const $DESCRIPTOR(m_grew, "file grew beyond MaxFileSizeMB while it was read");
    static const $DESCRIPTOR(m_write, "writing the job file failed");
    static const $DESCRIPTOR(k_bs, "\\");
    static const $DESCRIPTOR(k_long, "\\\\?\\UNC\\");
    struct dsc$descriptor server, rest;
    $DESCRIPTOR_D(path);
    $DESCRIPTOR_D(wsrv);
    $DESCRIPTOR_D(wpath);
    $DESCRIPTOR_D(wdst);
    HANDLE in = INVALID_HANDLE_VALUE, out = INVALID_HANDLE_VALUE;
    FILE_ATTRIBUTE_TAG_INFO tag;
    LARGE_INTEGER size;
    unsigned char *chunk = NULL;
    uint64_t total = 0;
    int e, three = 3, rc = FETCH_FAILED;

    /* the server: from position 3 (after "\\") to the next backslash at
     * 1-based position e, i.e. 0-based offset 2, e - 3 bytes */
    e = str$position(unc, &k_bs, &three);
    if (unc->dsc$w_length < 3 || e == 0) {
        str$copy_dx(err, &m_unc);
        return FETCH_FAILED;
    }
    dsc_part(&server, unc, 2, (size_t) (e - 3));
    dsc_part(&rest, unc, 2, DSC_MAX);
    if (!$VMS_STATUS_SUCCESS(dsc_to_w(&wsrv, &server)) || !win_resolve_ok(c, &wsrv, err)) goto done;

    if (!$VMS_STATUS_SUCCESS(str$concat(&path, &k_long, &rest, DSC_END)) ||
        !$VMS_STATUS_SUCCESS(dsc_to_w(&wpath, &path)))
        goto done;
    /* FILE_SHARE_WRITE: a document someone has open in Word (which opens
     * it for writing) can still be viewed; FILE_FLAG_OPEN_REPARSE_POINT:
     * a link is opened as the link and refused below */
    in = CreateFileW(W(&wpath), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (in == INVALID_HANDLE_VALUE) {
        DWORD le = GetLastError();
        win_error(err, &m_open, le);
        rc = open_error(le);
        goto done;
    }
    if (GetFileType(in) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(in, FileAttributeTagInfo, &tag, sizeof tag) ||
        (tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        str$copy_dx(err, &m_plain);
        goto done;
    }
    if (!GetFileSizeEx(in, &size) || size.QuadPart < 0) {
        win_error(err, &m_size, GetLastError());
        goto done;
    }
    if ((uint64_t) size.QuadPart > max) {
        str$copy_dx(err, &m_large);
        rc = FETCH_TOOBIG;
        goto done;
    }

    /* CREATE_NEW: never write through a file someone placed there */
    if ($VMS_STATUS_SUCCESS(dsc_to_w(&wdst, dst)))
        out = CreateFileW(W(&wdst), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) {
        win_error(err, &m_create, GetLastError());
        goto done;
    }
    chunk = (unsigned char *) zalloc(0, CHUNK);
    if (!chunk) goto done;
    for (;;) {
        DWORD got = 0, w = 0;
        if (!ReadFile(in, chunk, CHUNK, &got, NULL)) {
            win_error(err, &m_read, GetLastError());
            goto done;
        }
        if (got == 0) break;
        total += got;
        /* the size can change while the file is read: the bytes count,
         * not what GetFileSizeEx said before */
        if (total > max) {
            str$copy_dx(err, &m_grew);
            rc = FETCH_TOOBIG;
            goto done;
        }
        if (!WriteFile(out, chunk, got, &w, NULL) || w != got) {
            win_error(err, &m_write, GetLastError());
            goto done;
        }
    }
    rc = FETCH_OK;
done:
    if (chunk) zfree(0, chunk);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    str$free1_dx(&wsrv);
    str$free1_dx(&wpath);
    str$free1_dx(&wdst);
    str$free1_dx(&path);
    return rc;
}
