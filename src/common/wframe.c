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
 * wframe.c - the editing RPC payload codec (see wframe.h)
 *
 * Integers are big-endian so a dump reads left to right and the format
 * does not depend on the machine. The writer appends into a buf (which is
 * sticky: once one append fails they all do, so only the final buf->failed
 * need be checked). The reader never trusts a length: wf_get_bytes and
 * wf_get_str check the remaining count and set bad on a short read, after
 * which every further read returns zero - a corrupt frame yields an empty
 * result, not an out-of-range access.
 */
#include "wframe.h"
#include "dscacc.h"   /* every byte through its descriptor (README, coding standard 21) */
#include "text.h"

/* a worker's exit code and what it usually means (wx_text) */
typedef struct exit_text {
    unsigned long code;
    const struct dsc$descriptor *text;
} exit_text;

/*
* Function: wx_text
*
* Description: "worker exit code <n>: <what that means>" for the log. A bare
*              number sends an administrator to the source code; most of these
*              have one usual cause that can be named. sig: on the test
*              platform, the signal that ended the worker (0: it exited with
*              code). Unknown codes come out as the number alone - large ones
*              in hexadecimal, the form in which Windows documents its status
*              codes.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       code       unsigned long     -               IN
*       sig        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-06  Bruli       Claude       OneNote reader's own codes (17, 18)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void wx_text(struct dsc$descriptor *out, unsigned long code, int sig)
{
    DSC_IN(out);
    static const $DESCRIPTOR(k_head, "worker exit code ");
    static const $DESCRIPTOR(k_sig, "worker ended by signal ");
    static const $DESCRIPTOR(k_hex, "0x");
    static const $DESCRIPTOR(k_sep, ": ");
    static const $DESCRIPTOR(m_args, "it could not use its arguments");
    static const $DESCRIPTOR(m_load, "LibreOffice could not be loaded from LibreOfficeProgramDir");
    static const $DESCRIPTOR(m_hook, "the library found there has no LibreOfficeKit entry point "
                                     "(libreofficekit_hook_2)");
    static const $DESCRIPTOR(m_init, "LibreOffice did not start (LibreOfficeKit initialisation failed)");
    static const $DESCRIPTOR(m_doc, "LibreOffice could not load the document");
    static const $DESCRIPTOR(m_export, "LibreOffice could not write the result");
    static const $DESCRIPTOR(m_old, "this LibreOffice is too old - LibreOfficeKit lacks a function the worker uses");
    static const $DESCRIPTOR(m_one_read, "the OneNote section could not be read (by the server's own reader, "
                                         "not LibreOffice)");
    static const $DESCRIPTOR(m_one_write, "the pages of the OneNote section could not be written");
    static const $DESCRIPTOR(m_exec, "the worker program could not be started");
    static const $DESCRIPTOR(m_one, "ended without a reason of its own (stopped by the service, or by "
                                    "LibreOffice calling exit)");
    static const $DESCRIPTOR(m_abort, "LibreOffice gave up (abort), often for lack of memory");
    static const $DESCRIPTOR(m_quota, "a limit of its job object was reached, usually CPU time "
                                      "(ConversionTimeoutSec)");
    static const $DESCRIPTOR(m_av, "it crashed (access violation)");
    static const $DESCRIPTOR(m_stack, "it crashed (stack overflow)");
    static const $DESCRIPTOR(m_heap, "it crashed (heap corruption detected)");
    static const $DESCRIPTOR(m_failfast, "it crashed (stack buffer overrun or fail-fast)");
    static const $DESCRIPTOR(m_cxx, "LibreOffice ended with an unhandled C++ exception");
    static const $DESCRIPTOR(m_dll, "a DLL it needs was not found");
    static const $DESCRIPTOR(m_entry, "a DLL lacks a function it needs (versions that do not belong together?)");
    static const $DESCRIPTOR(m_dllinit, "a DLL failed to initialise - often the process may not use the "
                                        "window station or desktop");
    static const $DESCRIPTOR(m_image, "a DLL or the program is not a 64-bit image");
    static const $DESCRIPTOR(m_denied, "access was denied while it started");
    static const $DESCRIPTOR(m_nomem, "out of memory (WorkerMemoryMB?)");
    static const exit_text known_[] = {
        { WX_ARGS, &m_args }, { WX_LOAD_LO, &m_load }, { WX_NO_HOOK, &m_hook }, { WX_INIT, &m_init },
        { WX_LOAD_DOC, &m_doc }, { WX_EXPORT, &m_export }, { WX_OLD_LO, &m_old },
        { WX_ONE_READ, &m_one_read }, { WX_ONE_WRITE, &m_one_write },
        { 127, &m_exec },               /* test platform: exec failed      */
        { 1, &m_one }, { 3, &m_abort },
        { 1816, &m_quota },             /* ERROR_NOT_ENOUGH_QUOTA          */
        { 0xC0000005ul, &m_av }, { 0xC00000FDul, &m_stack }, { 0xC0000374ul, &m_heap },
        { 0xC0000409ul, &m_failfast }, { 0xE06D7363ul, &m_cxx },
        { 0xC0000135ul, &m_dll }, { 0xC0000139ul, &m_entry }, { 0xC0000142ul, &m_dllinit },
        { 0xC000007Bul, &m_image }, { 0xC0000022ul, &m_denied },
        { 0xC0000017ul, &m_nomem }, { 0xC000012Dul, &m_nomem }
    };
    static const $ARRAY(known, known_);
    const exit_text *e;
    size_t i;
    int found = 0;
    /* text for a log line: STR$ statuses are not checked (see dsc.h) */
    if (sig) {
        str$copy_dx(out, &k_sig);
        dsc_append_u64(out, (uint64_t) sig);
        return;
    }
    str$copy_dx(out, &k_head);
    if (code >= 0x80000000ul) {
        /* an NTSTATUS in hex as Windows writes it: its four bytes from the
         * highest on, written through b and read as a string */
        unsigned char b_[4];
        struct dsc64$descriptor b;
        struct dsc$descriptor four;
        dsc64_view(&b, b_, sizeof b_);
        wr_be32(&b, 0, (uint32_t) code);
        str$append(out, &k_hex);
        dsc_view(&four, b_, sizeof b_);
        dsc_append_hex(out, &four);
    } else {
        dsc_append_u64(out, code);
    }
    for (i = 0; !found && i < arr_count(&known); i++) {
        e = (const exit_text *) arr_ref(&known, i, sizeof(exit_text));
        found = e->code == code;
        if (found) str$concat(out, out, &k_sep, e->text, DSC_END);
    }
}

/*
* Function: wf_u8
*
* Description: Appends the byte v to the frame b. 1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          unsigned  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int wf_u8(buf *b, unsigned v)
{
    BLK_IN(b, buf);
    unsigned char t = (unsigned char) v;
    struct dsc$descriptor one;
    dsc_view(&one, &t, 1);
    return buf_append(b, &one);
}

/*
* Function: wf_u32
*
* Description: big-endian and byte by byte, like every number of a frame: the
*              layout is the same whatever machine either side runs on, and no
*              buffer is written through a pointer to a number
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          uint32_t  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_u32(buf *b, uint32_t v)
{
    BLK_IN(b, buf);
    unsigned char t_[4];
    struct dsc64$descriptor four;      /* the four bytes, written through it */
    dsc64_view(&four, t_, sizeof t_);
    wr_be32(&four, 0, v);
    return buf_append64(b, &four);
}

/*
* Function: wf_i32
*
* Description: Appends the signed number v to the frame b as four bytes,
*              big-endian, in two's complement. 1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       v          int32_t   -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int wf_i32(buf *b, int32_t v)
{
    BLK_IN(b, buf);
    /* two's complement on the wire, read back by the reader the same way */
    return wf_u32(b, (uint32_t) v);
}

/*
* Function: wf_bytes
*
* Description: bytes without a length in front: pixels, a selection's text. A
*              64-bit descriptor, because either can be longer than a string
*              (dsc.h)
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          buf *               -               IN/OUT
*       data       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int wf_bytes(buf *b, const struct dsc64$descriptor *data)
{
    BLK_IN(b, buf);
    DSC64_IN(data);
    return buf_append64(b, data);
}

/*
* Function: wf_str
*
* Description: Appends the string s to the frame b as a 32-bit little-endian
*              length followed by its bytes. 1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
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
int wf_str(buf *b, const struct dsc$descriptor *s)
{
    BLK_IN(b, buf);
    DSC_IN(s);
    return wf_u32(b, (uint32_t) s->dsc$w_length) && buf_append(b, s);
}

/*
* Function: wf_read_init
*
* Description: The cursor keeps a view of the payload - the payload's
*              descriptor, not an address with a length beside it - so every
*              read below is checked against the one length the payload arrived
*              with.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          wfrd *              -               OUT
*       payload    dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if payload is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-12  Bruli       Claude       Control blocks (dsc.h): the head made with the block
*
* Copyright: (C) Bruli, 2026
*
*/
void wf_read_init(wfrd *r, const struct dsc64$descriptor *payload)
{
    DSC64_IN(payload);
    blk_init(&r->blk, wfrd_BID, sizeof *r);
    dsc64_part(&r->src, payload, 0, payload->dsc64$q_length);
    r->pos = 0;
    r->bad = 0;
}

/*
* Function: take
*
* Description: Every getter funnels through this range check, so bad is set
*              once and stays set, and a spent cursor keeps returning zero.
*              What it hands out is a view of the next len bytes - a part of
*              the payload's descriptor - and a flag, not an address: a read of
*              no bytes from an empty payload succeeds and has no address at
*              all, and an address would have to be told apart from "failed" by
*              being null.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          wfrd *              -               IN/OUT
*       len        size_t              -               IN
*       piece      dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
static int take(wfrd *r, size_t len, struct dsc64$descriptor *piece)
{
    BLK_IN(r, wfrd);
    if (r->bad || len > r->src.dsc64$q_length - r->pos) {
        r->bad = 1;
        dsc64_init(piece);
        return 0;
    }
    dsc64_part(piece, &r->src, r->pos, len);
    r->pos += len;
    return 1;
}

/*
* Function: wf_get_u8
*
* Description: The next byte of the frame r; 0, and r failed, if there is none.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          wfrd *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
unsigned wf_get_u8(wfrd *r)
{
    BLK_IN(r, wfrd);
    struct dsc64$descriptor v;
    unsigned char b[1];
    /* dsc64_get copies the byte out of the view, with its own check */
    if (!take(r, 1, &v) || !dsc64_get(b, 1, &v, 0)) return 0;
    return b[0];
}

/*
* Function: wf_get_u32
*
* Description: The next four bytes of the frame r as a big-endian number; 0,
*              and r failed, if there are fewer.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          wfrd *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t wf_get_u32(wfrd *r)
{
    BLK_IN(r, wfrd);
    struct dsc64$descriptor v;
    /* take gives the four bytes as a part of the frame, or reports that
     * fewer are left (and the frame bad) */
    if (!take(r, 4, &v)) return 0;
    return rd_be32(&v, 0);
}

/*
* Function: wf_get_i32
*
* Description: The next four bytes of the frame r as a signed big-endian number
*              (two's complement); 0, and r failed, if there are fewer.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          wfrd *    -               IN/OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
int32_t wf_get_i32(wfrd *r)
{
    BLK_IN(r, wfrd);
    return (int32_t) wf_get_u32(r);
}

/*
* Function: wf_get_bytes
*
* Description: a view of the next len bytes (not copied) into out; 0, an empty
*              view and a failed read if the payload is shorter
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       r          wfrd *              -               IN/OUT
*       len        size_t              -               IN
*       out        dsc64$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
int wf_get_bytes(wfrd *r, size_t len, struct dsc64$descriptor *out)
{
    BLK_IN(r, wfrd);
    return take(r, len, out);
}

/*
* Function: wf_get_str
*
* Description: a view of a u32-prefixed string into d (class S view over the
*              cursor); 0 and a failed read if it runs past the end or is
*              longer than a descriptor can hold
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       r          wfrd *            -               IN/OUT
*       d          dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
int wf_get_str(wfrd *r, struct dsc$descriptor *d)
{
    BLK_IN(r, wfrd);
    uint32_t len = wf_get_u32(r);
    struct dsc64$descriptor v;
    /* A string that is all there, but longer than a descriptor can say
     * (65,535 bytes), is a failed read like one that runs past the end:
     * dsc64_text() refuses it and leaves d empty, and returning 1 with
     * an empty string where the frame held a long one is the kind of
     * answer a caller believes. */
    if (!take(r, len, &v) || !$VMS_STATUS_SUCCESS(dsc64_text(d, &v, 0, len))) {
        r->bad = 1;
        dsc_view(d, NULL, 0);
        return 0;
    }
    return 1;
}

/*
* Function: wf_ok
*
* Description: true only if every read so far stayed in range and the cursor is
*              spent
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          wfrd *    const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
int wf_ok(const wfrd *r)
{
    BLK_IN(r, wfrd);
    return !r->bad;
}

/*
* Function: wf_done
*
* Description: 1 if every read of r so far stayed inside the payload and all of
*              it has been read; else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       r          wfrd *    const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if r is not a
*               valid wfrd.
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
int wf_done(const wfrd *r)
{
    BLK_IN(r, wfrd);
    return !r->bad && r->pos == r->src.dsc64$q_length;
}

/* the formats of editing (wframe.h); filter names as LibreOffice's filter
 * configuration has them - .uno:SaveAs takes the name, not the extension.
 * kind: what LibreOffice has to find in a file of the format for it to be
 * edited (WF_KIND_*) */
#define FMT(ext, filter, kind, offered) \
    { &(const struct dsc$descriptor){ sizeof(ext) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (ext) }, \
      &(const struct dsc$descriptor){ sizeof(filter) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (filter) }, \
      (kind), (offered) }
/* the descriptors themselves are constants of their own (the compound
 * literals of FMT, static at file scope); the table holds their addresses */
typedef struct edit_fmt {
    const struct dsc$descriptor *ext, *filter;
    int kind, offered;
} edit_fmt;
static const edit_fmt edit_formats_[] = {
    FMT("docx", "MS Word 2007 XML", WF_KIND_TEXT, 1),
    FMT("docm", "MS Word 2007 XML VBA", WF_KIND_TEXT, 1),       /* the macros kept, unsigned (wframe.h) */
    FMT("odt", "writer8", WF_KIND_TEXT, 1),
    /* one sheet only (wframe.h, WF_LOADED); saved by the filters the
     * round trip of e2e.py goes through with LibreOffice 24.2 */
    FMT("xlsx", "Calc MS Excel 2007 XML", WF_KIND_SHEET, 1),
    FMT("ods", "calc8", WF_KIND_SHEET, 1),
    /* presentations, from 0.53.0: a slide at a time, the slides beside it
     * (wframe.h); saved by the filters the round trip of e2e.py goes
     * through with LibreOffice 24.2 */
    FMT("pptx", "Impress MS PowerPoint 2007 XML", WF_KIND_SLIDES, 1),
    FMT("odp", "impress8", WF_KIND_SLIDES, 1),
};
static const $ARRAY(edit_formats, edit_formats_);

/*
* Function: fmt_at
*
* Description: Format i of the formats of editing - an index edit_format gave,
*              tested against the table by arr_ref.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       i          int       -               IN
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
static const edit_fmt *fmt_at(int i)
{
    PROGRAM_ERROR_IF(i < 0, "no format of editing");
    return (const edit_fmt *) arr_ref(&edit_formats, (size_t) i, sizeof(edit_fmt));
}

/*
* Function: edit_format
*
* Description: The index of ext (a file extension without the dot) in the table
*              of formats that are edited, compared without regard to case; -1
*              if it is not there.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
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
static int edit_format(const struct dsc$descriptor *ext)
{
    DSC_IN(ext);
    size_t i;
    int found = -1;
    for (i = 0; found < 0 && i < arr_count(&edit_formats); i++) {
        const struct dsc$descriptor *k = fmt_at((int) i)->ext;
        /* ASCII constants: the case-blind comparison is exact once the
         * lengths match (it would pad a shorter string) */
        if (ext->dsc$w_length == k->dsc$w_length && str$case_blind_compare(ext, k) == 0) found = (int) i;
    }
    return found;
}

/*
* Function: wf_save_filter
*
* Description: The formats of editing, in one table for the three places that
*              have to agree: discovery (which extensions get the "edit"
*              action), the service (for which documents the editor opens) and
*              the worker (how a document is saved). They once disagreed -
*              discovery and the service offered editing for 23 extensions, the
*              worker could save six: an .rtf opened in the editor, took the
*              user's changes, and every save failed.
*
*              wf_save_filter: the name of LibreOffice's export filter for an
*              extension (lower case, without the dot), or NULL if documents of
*              that format are not saved - the format a document was opened in
*              is the format it is saved in, so there is no filter for a format
*              LibreOffice only reads, and none yet for those whose round trip
*              nobody has tested (the binary formats, RTF) or that carry what a
*              save might lose (the template types).
*
*              The macro-enabled Word format (.docm) is saved with
*              LibreOffice's "MS Word 2007 XML VBA" filter. LibreOffice keeps
*              the document's macro project as it found it and writes it back -
*              every stream of it, seen with 24.2 (e2e.py, the real worker) -
*              and runs none of it: a document is loaded without macro
*              execution. What it does not keep is a signature on the macros
*              (word/vbaProjectSignature.bin): a document edited here has
*              unsigned macros, as one edited anywhere does whose editor cannot
*              sign them. That is the expected outcome (the owner's decision
*              for 0.30); the README says so.
*
*              wf_editable: is editing offered for the extension? Not for
*              everything the worker can save: offered are the text formats,
*              from 0.30.580 the workbooks (.xlsx and .ods) with their sheets,
*              and from 0.53.0 the presentations (.pptx and .odp) with their
*              slides - a slide at a time, the slides beside it. Not the
*              macro-enabled workbook (.xlsm) and presentation (.pptm) yet:
*              what LibreOffice keeps of their macros has not been checked as
*              it was for .docm; nor the binary .ppt, whose round trip nobody
*              has tested.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Presentations offered for editing
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor *wf_save_filter(const struct dsc$descriptor *ext)
{
    DSC_IN(ext);
    int i = edit_format(ext);
    return i < 0 ? NULL : fmt_at(i)->filter;
}

/*
* Function: wf_editable
*
* Description: 1 if editing is offered for files with the extension ext (the
*              table of formats; wframe.h says which and why), else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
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
int wf_editable(const struct dsc$descriptor *ext)
{
    DSC_IN(ext);
    int i = edit_format(ext);
    return i >= 0 && fmt_at(i)->offered;
}

/*
* Function: wf_ext_kind
*
* Description: The kind of document (WF_KIND_*) of the extension ext if editing
*              is offered for it, else -1.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ext        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ext is not a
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
int wf_ext_kind(const struct dsc$descriptor *ext)
{
    DSC_IN(ext);
    int i = edit_format(ext);
    return i >= 0 && fmt_at(i)->offered ? fmt_at(i)->kind : -1;
}

/*
* Function: wf_tile_ok
*
* Description: A tile: 1..WF_TILE_MAX_PX pixels a side, at a position up to
*              WF_COORD_MAX, showing its area at a zoom of 1 % to 800 % (15
*              twips are one pixel at 100 %) in each direction - the page
*              rounds the two sides of an edge tile separately, so they need
*              not agree. 1 if within.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint64_t  -               IN
*       y          uint64_t  -               IN
*       tw         uint64_t  -               IN
*       th         uint64_t  -               IN
*       cw         uint64_t  -               IN
*       ch         uint64_t  -               IN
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
int wf_tile_ok(uint64_t x, uint64_t y, uint64_t tw, uint64_t th, uint64_t cw, uint64_t ch)
{
    if (cw == 0 || ch == 0 || cw > WF_TILE_MAX_PX || ch > WF_TILE_MAX_PX) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX) return 0;
    /* Twips per pixel between 15/8 (800 %) and 1500 (1 %). The upper
     * bound comes first: the pixel sizes are at most 1024, so past it the
     * twips are below two million, no product leaves 32 bits, and the
     * area is small against WF_COORD_MAX. */
    if (tw > cw * 1500u || th > ch * 1500u) return 0;
    if (tw * 8u < cw * 15u || th * 8u < ch * 15u) return 0;
    return 1;
}

/*
* Function: wf_key_ok
*
* Description: 1 if a key event of type with the character ch and the key code
*              code may go to LibreOffice in a document of kind (wframe.h:
*              which keys, and why the function keys but F2 in a spreadsheet
*              are refused); else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       unsigned  -               IN
*       type       uint64_t  -               IN
*       ch         uint64_t  -               IN
*       code       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: F2
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu;
    if (type > 1) return 0;
    if (ch > 0x10FFFFu || (ch >= 0xD800u && ch <= 0xDFFFu)) return 0;
    /* the function keys, F1 (768) to F26 (793): F2 in a spreadsheet - it
     * edits the cell - and in a presentation - it edits the text of the
     * selected shape - and no other */
    if (key >= 768u && key <= 793u && !((kind == WF_KIND_SHEET || kind == WF_KIND_SLIDES) && code == WF_KEY_F2))
        return 0;
    if (code <= 0x0FFFu) return 1;
    /* with a modifier: the eight keys that move the cursor
     * (com.sun.star.awt.Key: DOWN 1024, UP, LEFT, RIGHT, HOME, END,
     * PAGEUP, PAGEDOWN 1031), with Shift and Ctrl and no other; Return
     * (1280) and Tab (1282) with Shift alone */
    if (code & ~(uint64_t) (0x0FFFu | WF_KEY_SHIFT | WF_KEY_CTRL)) return 0;
    if (ch != 0) return 0;
    if (key == 1280u || key == 1282u) return code == (key | WF_KEY_SHIFT);
    return key >= 1024u && key <= 1031u;
}

/*
* Function: wf_client_ok
*
* Description: 1 if the zoom (tpx pixels per ttw twips) is one a tile of that
*              size would be painted at and the area x, y, w, h is not empty
*              and lies within WF_COORD_MAX; else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       tpx        uint64_t  -               IN
*       ttw        uint64_t  -               IN
*       x          uint64_t  -               IN
*       y          uint64_t  -               IN
*       w          uint64_t  -               IN
*       h          uint64_t  -               IN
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
int wf_client_ok(uint64_t tpx, uint64_t ttw, uint64_t x, uint64_t y, uint64_t w, uint64_t h)
{
    /* the zoom of a tile of tpx pixels a side (wf_tile_ok), and an area
     * that begins and ends within the coordinates a document can have -
     * x + w is computed after both are known to be below 2^30 */
    if (!wf_tile_ok(0, 0, ttw, ttw, tpx, tpx)) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX || w > WF_COORD_MAX || h > WF_COORD_MAX) return 0;
    /* a window of no width has no columns, and Page Down would not move */
    if (w == 0 || h == 0) return 0;
    return x + w <= WF_COORD_MAX && y + h <= WF_COORD_MAX;
}

/*
* Function: wf_mouse_ok
*
* Description: A mouse event: button down (0), up (1) or a move (2), at a
*              position up to WF_COORD_MAX, a single, double or triple click,
*              with the left button - or, for a move, none - and without
*              modifiers other than Shift, which extends the selection to where
*              the click is (Ctrl+click opens links and macros attached to
*              objects). 1 if within.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       type       uint64_t  -               IN
*       x          uint64_t  -               IN
*       y          uint64_t  -               IN
*       count      uint64_t  -               IN
*       buttons    uint64_t  -               IN
*       mod        uint64_t  -               IN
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
int wf_mouse_ok(uint64_t type, uint64_t x, uint64_t y, uint64_t count, uint64_t buttons, uint64_t mod)
{
    if (type > 2 || (mod != 0 && mod != WF_KEY_SHIFT)) return 0;
    if (x > WF_COORD_MAX || y > WF_COORD_MAX) return 0;
    if (count < 1 || count > 3) return 0;
    /* 1 is the left button (com.sun.star.awt.MouseButton) */
    return buttons == 1 || (type == 2 && buttons == 0);
}

/*
* Function: cmd_in
*
* Description: Whether cmd is one of the commands of list, an array descriptor
*              of descriptor addresses. Compared exactly (str$compare_eql):
*              case-sensitive, as dispatch URLs are.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       cmd        dsc$descriptor *    const           IN
*       list       dsc$descriptor_a *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd is not a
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
static int cmd_in(const struct dsc$descriptor *cmd, const struct dsc$descriptor_a *list)
{
    DSC_IN(cmd);
    ARR_IN(list);
    size_t i;
    int hit = 0;
    for (i = 0; !hit && i < arr_count(list); i++)
        hit = str$compare_eql(cmd, (const struct dsc$descriptor *) arr_ptr(list, i)) == 0;
    return hit;
}

/*
* Function: wf_uno_allowed
*
* Description: The UNO commands an editor may send (WF_UNO). An exact-match
*              allowlist, checked by the service before forwarding and again by
*              the worker before dispatching: postUnoCommand dispatches any URL
*              it is given, not only argument-free ".uno:" commands - "macro:"
*              and "vnd.sun.star.script:" URLs run Basic or script code, and a
*              command URL can carry arguments
*              (".uno:InsertGraphic?FileName:string=..."), which would let an
*              editing user pull files the worker can read into the document
*              and save them to the host. Only argument-free formatting and
*              editing commands are listed; add a command here when the editor
*              gains a button for it. The list is one per kind of document
*              (WF_KIND_*): a text has its paragraphs, a spreadsheet its cells,
*              rows and number formats, and some commands are both's. 1 if
*              allowed in a document of that kind.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       kind       unsigned          -               IN
*       cmd        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Presentations: their own list of commands
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*   2026-12-19  Bruli       Claude       Presentations: the slide hidden in the slide show and shown again
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd)
{
    DSC_IN(cmd);
    /* both kinds' */
    static const $DESCRIPTOR(u_bold, ".uno:Bold");
    static const $DESCRIPTOR(u_italic, ".uno:Italic");
    static const $DESCRIPTOR(u_underline, ".uno:Underline");
    static const $DESCRIPTOR(u_undo, ".uno:Undo");
    static const $DESCRIPTOR(u_redo, ".uno:Redo");
    static const $DESCRIPTOR(u_strike, ".uno:Strikeout");
    static const $DESCRIPTOR(u_reset, ".uno:ResetAttributes");
    static const $DESCRIPTOR(u_all, ".uno:SelectAll");
    static const struct dsc$descriptor *const both_[] = { &u_bold, &u_italic, &u_underline, &u_undo, &u_redo,
        &u_strike, &u_reset, &u_all };
    /* a text's - the ribbon of 0.30: each was sent to LibreOffice 24.2 by
     * hand and watched - it changes the text or the selection and opens
     * no dialog, which nobody could answer in a worker */
    static const $DESCRIPTOR(u_super, ".uno:SuperScript");
    static const $DESCRIPTOR(u_sub, ".uno:SubScript");
    static const $DESCRIPTOR(u_left, ".uno:LeftPara");
    static const $DESCRIPTOR(u_center, ".uno:CenterPara");
    static const $DESCRIPTOR(u_right, ".uno:RightPara");
    static const $DESCRIPTOR(u_justify, ".uno:JustifyPara");
    static const $DESCRIPTOR(u_bullet, ".uno:DefaultBullet");
    static const $DESCRIPTOR(u_number, ".uno:DefaultNumbering");
    static const $DESCRIPTOR(u_indent, ".uno:IncrementIndent");
    static const $DESCRIPTOR(u_outdent, ".uno:DecrementIndent");
    static const $DESCRIPTOR(u_break, ".uno:InsertPagebreak");
    /* the two of the reading view that select (wf_read_uno_allowed): a
     * reading view's document is a text, and the worker checks its
     * commands against the text's list */
    static const $DESCRIPTOR(u_word, ".uno:SelectWord");
    static const $DESCRIPTOR(u_sentence, ".uno:SelectSentence");
    static const struct dsc$descriptor *const text_[] = { &u_super, &u_sub, &u_left, &u_center, &u_right,
        &u_justify, &u_bullet, &u_number, &u_indent, &u_outdent, &u_break, &u_word, &u_sentence };
    /* A spreadsheet's, for the ribbon of 0.30.580 - each sent to
     * LibreOffice 24.2 by hand and watched as those above. Left out after
     * that: inserting and deleting cells (".uno:InsertCell",
     * ".uno:DeleteCell") and Backspace's "delete contents" (".uno:Delete")
     * open a dialog that asks what to do; ".uno:NumberFormatThousands"
     * did nothing. ".uno:ToggleMergeCells" opens one when a cell but the
     * first has content - LibreOffice closes it unanswered, and the
     * cells are not merged (the page says so). The others change the
     * cells, or what is selected, and ask nothing; a sort takes the
     * block of data around the cursor, as Excel does, with its first row
     * as headers where it looks like one. */
    static const $DESCRIPTOR(s_left, ".uno:AlignLeft");
    static const $DESCRIPTOR(s_center, ".uno:AlignHorizontalCenter");
    static const $DESCRIPTOR(s_right, ".uno:AlignRight");
    static const $DESCRIPTOR(s_top, ".uno:AlignTop");
    static const $DESCRIPTOR(s_middle, ".uno:AlignVCenter");
    static const $DESCRIPTOR(s_bottom, ".uno:AlignBottom");
    static const $DESCRIPTOR(s_wrap, ".uno:WrapText");
    static const $DESCRIPTOR(s_merge, ".uno:ToggleMergeCells");
    static const $DESCRIPTOR(s_general, ".uno:NumberFormatStandard");
    static const $DESCRIPTOR(s_currency, ".uno:NumberFormatCurrency");
    static const $DESCRIPTOR(s_percent, ".uno:NumberFormatPercent");
    static const $DESCRIPTOR(s_date, ".uno:NumberFormatDate");
    static const $DESCRIPTOR(s_more, ".uno:NumberFormatIncDecimals");
    static const $DESCRIPTOR(s_less, ".uno:NumberFormatDecDecimals");
    static const $DESCRIPTOR(s_rowsup, ".uno:InsertRowsBefore");
    static const $DESCRIPTOR(s_colsleft, ".uno:InsertColumnsBefore");
    static const $DESCRIPTOR(s_rowsdel, ".uno:DeleteRows");
    static const $DESCRIPTOR(s_colsdel, ".uno:DeleteColumns");
    static const $DESCRIPTOR(s_sum, ".uno:AutoSum");
    static const $DESCRIPTOR(s_asc, ".uno:SortAscending");
    static const $DESCRIPTOR(s_desc, ".uno:SortDescending");
    static const $DESCRIPTOR(s_col, ".uno:SelectColumn");
    static const $DESCRIPTOR(s_row, ".uno:SelectRow");
    static const struct dsc$descriptor *const sheet_[] = { &s_left, &s_center, &s_right, &s_top, &s_middle,
        &s_bottom, &s_wrap, &s_merge, &s_general, &s_currency, &s_percent, &s_date, &s_more, &s_less, &s_rowsup,
        &s_colsleft, &s_rowsdel, &s_colsdel, &s_sum, &s_asc, &s_desc, &s_col, &s_row };
    /* A presentation's, for the ribbon of 0.53.0 - each sent to LibreOffice
     * 24.2 as those above, in a text box and on a selected shape. The
     * text's formatting where Impress has the same command (bold and the
     * others of "both" but .uno:ResetAttributes, the paragraph's
     * alignment, bullets, numbering, sub- and superscript); Impress clears
     * formatting with .uno:SetDefault, and makes the letters larger and
     * smaller by a step with .uno:Grow and .uno:Shrink. The slides: a new
     * one after the view's (.uno:InsertPage, in the layout of the view's),
     * a copy of it after it, and its deletion - which the worker does not
     * pass on for a presentation's last slide (lokworker.c). None of them
     * asks anything. */
    static const $DESCRIPTOR(p_default, ".uno:SetDefault");
    static const $DESCRIPTOR(p_grow, ".uno:Grow");
    static const $DESCRIPTOR(p_shrink, ".uno:Shrink");
    static const $DESCRIPTOR(p_new, ".uno:InsertPage");
    static const $DESCRIPTOR(p_dup, ".uno:DuplicatePage");
    static const $DESCRIPTOR(p_del, ".uno:DeletePage");
    /* from 0.54.0: the view's slide hidden in the slide show and shown
     * again (LibreOffice 24.2 sets and clears show="0" of the slide) */
    static const $DESCRIPTOR(p_hide, ".uno:HideSlide");
    static const $DESCRIPTOR(p_show, ".uno:ShowSlide");
    static const struct dsc$descriptor *const slides_[] = { &u_bold, &u_italic, &u_underline, &u_undo, &u_redo,
        &u_strike, &u_all, &u_super, &u_sub, &u_left, &u_center, &u_right, &u_justify, &u_bullet, &u_number,
        &p_default, &p_grow, &p_shrink, &p_new, &p_dup, &p_del, &p_hide, &p_show };
    static const $ARRAY(both, both_);
    static const $ARRAY(text, text_);
    static const $ARRAY(sheet, sheet_);
    static const $ARRAY(slides, slides_);
    int allowed = 0;
    /* case-sensitive on purpose (cmd_in): dispatch URLs are, and an exact
     * match leaves no room for a "?arguments" suffix or another scheme */
    if (kind == WF_KIND_SLIDES) allowed = cmd_in(cmd, &slides);
    else if (cmd_in(cmd, &both)) allowed = kind == WF_KIND_TEXT || kind == WF_KIND_SHEET;
    else if (kind == WF_KIND_TEXT) allowed = cmd_in(cmd, &text);
    else if (kind == WF_KIND_SHEET) allowed = cmd_in(cmd, &sheet);
    return allowed;
}

/*
* Function: wf_textsel_ok
*
* Description: The reading view (from 0.30.620): text is selected and copied,
*              and nothing else reaches LibreOffice. Not by the mouse: a press
*              on a word that is selected and a move drag it elsewhere, a click
*              ticks a check box of a form, a press on a picture and a move
*              shift it - and readers of one version share one document (app.c,
*              doc_key): what one of them did, the others would see. So the
*              selection is set where it is wanted by LibreOfficeKit's
*              setTextSelection, which moves the cursor or one end of the
*              selection to a point and does nothing else (WF_TEXTSEL): what 0
*              the selection begins there, 1 it ends there, 2 the cursor goes
*              there and nothing is selected (LOK_SETTEXTSELECTION_START, _END,
*              _RESET); wf_textsel_ok: within those and WF_COORD_MAX.
*
*              Besides: the keys that move the cursor with Shift, which select
*              (wf_read_key_ok - not without it: the cursor of a reading view
*              is not shown, and the keys scroll the window), and three
*              commands that select
*              - all of the text, the word at the cursor, the sentence
*              (wf_read_uno_allowed; LibreOffice 24.2 tried with each, the
*              document unmodified after).
*
*              A workbook's reading view (from 0.30.650) has no
*              setTextSelection - a spreadsheet selects cells, not text - and
*              no mouse either: a selection dragged with it is moved, the
*              corner of the cell cursor fills, a double click edits the cell,
*              a click opens the list of an AutoFilter. The page finds the cell
*              at a point by the grid's headers and goes there by name
*              (WF_ARG_GOTO: ".uno:GoToCell", "B7" or "A1:C4"), to a sheet by
*              its tab (WF_ARG_SHEET) - wf_read_arg_ok; the keys move the cell
*              cursor, with and without Shift and Ctrl, and Return and Tab move
*              it on (wf_read_key_ok with the kind); the commands that select
*              are all, the column and the row of the cursor
*              (wf_read_uno_allowed).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       what       uint64_t  -               IN
*       x          uint64_t  -               IN
*       y          uint64_t  -               IN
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
int wf_textsel_ok(uint64_t what, uint64_t x, uint64_t y)
{
    return what <= 2 && x <= WF_COORD_MAX && y <= WF_COORD_MAX;
}

/*
* Function: wf_read_key_ok
*
* Description: 1 if a key event may go to LibreOffice in a reading view of a
*              document of kind: the keys that move the cursor with Shift in a
*              text, the keys that move the cell cursor in a workbook
*              (wframe.h); else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       unsigned  -               IN
*       type       uint64_t  -               IN
*       ch         uint64_t  -               IN
*       code       uint64_t  -               IN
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
int wf_read_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu, mods = code & ~(uint64_t) 0x0FFFu;
    /* pressed or released, and no character */
    if (type > 1 || ch != 0) return 0;
    if (kind == WF_KIND_SHEET) {
        /* A workbook's (0.30.650): the cell cursor goes where the keys of
         * the cursor take it - alone, with Shift (selecting), with Ctrl
         * (to the end of the data; Ctrl+Page Up and Down: the sheet before
         * and after), with both - and Return and Tab move it on, alone or
         * with Shift, as they do where no cell is edited. None of them
         * begins the editing of a cell: F2, a character, Backspace and
         * Delete are not among them, and no click reaches LibreOffice. */
        if (key >= 1024u && key <= 1031u)
            return mods == 0 || mods == WF_KEY_SHIFT || mods == WF_KEY_CTRL || mods == (WF_KEY_SHIFT | WF_KEY_CTRL);
        return (key == 1280u || key == 1282u) && (mods == 0 || mods == WF_KEY_SHIFT);
    }
    /* a text's: one of DOWN 1024 .. PAGEDOWN 1031, and Shift - with or
     * without Ctrl, by words and to the ends */
    return key >= 1024u && key <= 1031u && (mods == WF_KEY_SHIFT || mods == (WF_KEY_SHIFT | WF_KEY_CTRL));
}

/*
* Function: selects
*
* Description: the commands that select and do nothing else: all, the word or
*              the sentence at the cursor (a text), the column or the row of
*              the cell cursor (a spreadsheet)
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       cmd        dsc$descriptor *  const           IN
*       kind       unsigned          -               IN
*       any        int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd is not a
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
static int selects(const struct dsc$descriptor *cmd, unsigned kind, int any)
{
    DSC_IN(cmd);
    static const $DESCRIPTOR(u_all, ".uno:SelectAll");
    static const $DESCRIPTOR(u_word, ".uno:SelectWord");
    static const $DESCRIPTOR(u_sentence, ".uno:SelectSentence");
    static const $DESCRIPTOR(u_col, ".uno:SelectColumn");
    static const $DESCRIPTOR(u_row, ".uno:SelectRow");
    if (str$compare_eql(cmd, &u_all) == 0) return 1;
    if ((any || kind == WF_KIND_SHEET) && (str$compare_eql(cmd, &u_col) == 0 || str$compare_eql(cmd, &u_row) == 0))
        return 1;
    return (any || kind != WF_KIND_SHEET) &&
           (str$compare_eql(cmd, &u_word) == 0 || str$compare_eql(cmd, &u_sentence) == 0);
}

/*
* Function: wf_read_uno_allowed
*
* Description: 1 if the command cmd may go to LibreOffice in a reading view of
*              a document of kind - only the commands that select (wframe.h);
*              else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       kind       unsigned          -               IN
*       cmd        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd is not a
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
int wf_read_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd)
{
    DSC_IN(cmd);
    return selects(cmd, kind, 0);
}

/*
* Function: wf_read_arg_ok
*
* Description: 1 if the argument what (WF_ARG_*) may be sent in a reading view
*              of a document of kind: going to a cell or to a sheet of a
*              workbook; else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       unsigned  -               IN
*       what       uint64_t  -               IN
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
int wf_read_arg_ok(unsigned kind, uint64_t what)
{
    /* a workbook's reader goes to a cell or a range (the name box, a
     * click: .uno:GoToCell) and to a sheet (its tab: .uno:JumpToTable);
     * every other value changes the document */
    return kind == WF_KIND_SHEET && (what == WF_ARG_GOTO || what == WF_ARG_SHEET);
}

/*
* Function: wf_key_edits
*
* Description: Can this input change the document? The service asks, for every
*              event it passes on, to know whether the document has something
*              to save. It used to take every area LibreOffice reported as
*              changed for a change of the document - and LibreOffice reports
*              areas when it has laid out a page or underlined a word it cannot
*              spell: a document that was only opened was "unsaved" and was
*              written back to its library. Keys that move the cursor or
*              select, Escape, the mouse (LibreOffice moves no text by dragging
*              it when it is driven this way - tried with 24.2) and "select
*              all" change nothing; everything else may.
*
*              A spreadsheet adds keys that change nothing by themselves: F2
*              starts the editing of a cell, Return and Tab move the cell
*              cursor - or end the editing of a cell, whose typing has been
*              counted already. Taken for changes, every walk through a sheet
*              with Return would have had it saved back to its library, a new
*              version each time. Selecting a column or a row is what "select
*              all" is. In a spreadsheet the mouse can change something after
*              all: a selection dragged with it is moved, and so is what the
*              corner of the cell cursor is dragged over (filled). The page
*              does not send those drags (editor.js); a page that did would
*              have the change shown and saved with the next one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       unsigned  -               IN
*       ch         uint64_t  -               IN
*       code       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: the arrows move a shape, the slides' keys do not count
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_key_edits(unsigned kind, uint64_t ch, uint64_t code)
{
    uint64_t key = code & 0x0FFFu;
    if (ch) return 1;                          /* a character is typed */
    /* DOWN .. PAGEDOWN move the cursor, with Shift they select; 1281 is
     * Escape. Every other key without a character - Return, Backspace,
     * Delete, Tab - changes the text; in a spreadsheet F2 and, with or
     * without Shift, Return and Tab only move or start and end the
     * editing of a cell (wframe.h). */
    if (kind == WF_KIND_SLIDES) {
        /* A presentation's: an arrow moves a selected shape - a change -
         * as well as the cursor of a text box, which the service cannot
         * tell apart: it counts as one (the document may then be saved
         * once more than it had to be). Page Up and Down go to the slide
         * before and after, Home and End to the first and the last, Tab
         * selects the next shape, F2 edits its text, Escape leaves it:
         * none of them changes anything. */
        if (key >= 1024u && key <= 1027u) return 1;
        return !((key >= 1028u && key <= 1031u) || key == 1281u || key == 1282u || code == WF_KEY_F2);
    }
    if ((key >= 1024u && key <= 1031u) || key == 1281u) return 0;
    if (kind == WF_KIND_SHEET && (code == WF_KEY_F2 || key == 1280u || key == 1282u)) return 0;
    return 1;
}

/*
* Function: wf_uno_edits
*
* Description: 1 if the command cmd can change the document (anything that does
*              not only select), else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       cmd        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if cmd is not a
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
int wf_uno_edits(const struct dsc$descriptor *cmd)
{
    DSC_IN(cmd);
    /* what selects - all, a word, a sentence, a column, a row - changes
     * nothing; every other command does */
    return !selects(cmd, 0, 1);
}


/* ---- the command states that travel to the page (wframe.h) -------------- */
static const $DESCRIPTOR(st_bold, "Bold");
static const $DESCRIPTOR(st_italic, "Italic");
static const $DESCRIPTOR(st_underline, "Underline");
static const $DESCRIPTOR(st_strike, "Strikeout");
static const $DESCRIPTOR(st_super, "SuperScript");
static const $DESCRIPTOR(st_sub, "SubScript");
static const $DESCRIPTOR(st_font, "CharFontName");
static const $DESCRIPTOR(st_size, "FontHeight");
static const $DESCRIPTOR(st_color, "Color");
static const $DESCRIPTOR(st_back, "CharBackColor");
static const $DESCRIPTOR(st_left, "LeftPara");
static const $DESCRIPTOR(st_center, "CenterPara");
static const $DESCRIPTOR(st_right, "RightPara");
static const $DESCRIPTOR(st_justify, "JustifyPara");
static const $DESCRIPTOR(st_bullet, "DefaultBullet");
static const $DESCRIPTOR(st_number, "DefaultNumbering");
static const $DESCRIPTOR(st_style, "StyleApply");
static const $DESCRIPTOR(st_undo, "Undo");
static const $DESCRIPTOR(st_redo, "Redo");
static const $DESCRIPTOR(st_cut, "Cut");
static const $DESCRIPTOR(st_copy, "Copy");
static const $DESCRIPTOR(st_page, "StatePageNumber");
static const $DESCRIPTOR(st_words, "StateWordCount");
static const $DESCRIPTOR(st_modified, "ModifiedStatus");
/* a spreadsheet's (LibreOffice 24.2): where the cells' content stands,
 * whether it wraps, whether they are merged ("disabled" for one cell),
 * their number format, their background, and the status bar's
 * "Average: 21; Sum: 42" and "Selected: 4 rows, 2 columns". The vertical
 * alignment is set by .uno:AlignTop and its two siblings and reported by
 * none of them - its buttons show no state. */
static const $DESCRIPTOR(st_aleft, "AlignLeft");
static const $DESCRIPTOR(st_acenter, "AlignHorizontalCenter");
static const $DESCRIPTOR(st_aright, "AlignRight");
static const $DESCRIPTOR(st_wrap, "WrapText");
static const $DESCRIPTOR(st_merge, "ToggleMergeCells");
static const $DESCRIPTOR(st_currency, "NumberFormatCurrency");
static const $DESCRIPTOR(st_percent, "NumberFormatPercent");
static const $DESCRIPTOR(st_date, "NumberFormatDate");
static const $DESCRIPTOR(st_fill, "BackgroundColor");
static const $DESCRIPTOR(st_sum, "StateTableCell");
static const $DESCRIPTOR(st_count, "RowColSelCount");
static const struct dsc$descriptor *const wf_states_[WF_STATES] = {
    &st_bold, &st_italic, &st_underline, &st_strike, &st_super, &st_sub, &st_font, &st_size, &st_color, &st_back,
    &st_left, &st_center, &st_right, &st_justify, &st_bullet, &st_number, &st_style, &st_undo, &st_redo, &st_cut,
    &st_copy, &st_page, &st_words, &st_modified,
    &st_aleft, &st_acenter, &st_aright, &st_wrap, &st_merge, &st_currency, &st_percent, &st_date, &st_fill, &st_sum,
    &st_count
};
static const $ARRAY(wf_states, wf_states_);

/*
* Function: wf_state_index
*
* Description: The index of the command name (without ".uno:") in the table of
*              the states that travel to the page, or -1 if it is not there.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_state_index(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    size_t i;
    int found = -1;
    for (i = 0; found < 0 && i < arr_count(&wf_states); i++)
        if (str$compare_eql(name, (const struct dsc$descriptor *) arr_ptr(&wf_states, i)) == 0) found = (int) i;
    return found;
}

/*
* Function: wf_state_name
*
* Description: The name of state i of the table (without ".uno:"), or NULL for
*              an index of WF_STATES or more.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       i          unsigned  -               IN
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
const struct dsc$descriptor *wf_state_name(unsigned i)
{
    return i < WF_STATES ? (const struct dsc$descriptor *) arr_ptr(&wf_states, i) : NULL;
}

/* ---- commands with a value (wframe.h) ------------------------------------ */

/*
* Function: name_ok
*
* Description: text that can be a name: well-formed UTF-8 without a control
*              character, 1 to max bytes
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*       max        size_t            -               IN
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
static int name_ok(const struct dsc$descriptor *v, size_t max)
{
    DSC_IN(v);
    size_t n = v->dsc$w_length, i;
    if (n == 0 || n > max || !utf8_valid_dx(v)) return 0;
    for (i = 0; i < n; i++)
        if (ch_at(v, i) < 0x20 || ch_at(v, i) == 0x7F) return 0;
    return 1;
}

/*
* Function: wf_paste_ok
*
* Description: What may be pasted: well-formed UTF-8 of a bounded length, with
*              tab and line feed as the only control characters. The text is
*              handed to LibreOffice as it is, so everything it need not see is
*              refused here.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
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
int wf_paste_ok(const struct dsc$descriptor *text)
{
    DSC_IN(text);
    size_t n = text->dsc$w_length, i;
    if (n == 0 || n > WF_PASTE_MAX || !utf8_valid_dx(text)) return 0;
    for (i = 0; i < n; i++)
        if ((ch_at(text, i) < 0x20 && ch_at(text, i) != '\t' && ch_at(text, i) != '\n') || ch_at(text, i) == 0x7F) return 0;
    return 1;
}

/*
* Function: wf_paste_is_table
*
* Description: Text pasted into a spreadsheet whose cell is not being edited,
*              and that has more than one cell's worth in it - a tab or a line
*              feed, as text copied from Excel or from this editor has (cells
*              separated by tabs, rows by line feeds): LibreOffice opens its
*              "Text Import" dialog for such text (24.2), which nobody can
*              answer in a worker and which it closes unanswered - nothing was
*              pasted. Given an HTML table instead, it takes the rows and cells
*              as they are and recognises numbers in them.
*
*              wf_paste_is_table: does the text have a tab or a line feed?
*              wf_paste_table: the text as that table, appended to out - a row
*              for each line (an empty last line, as a copied range ends with,
*              is none), a cell for each piece between two tabs, and every
*              character that HTML gives a meaning to written as an entity. The
*              markup is this function's own and nothing of it comes from the
*              page: a table of the page's would be a way to have LibreOffice
*              load what an <img> or a <link> names. 0 if out could not take
*              it.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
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
int wf_paste_is_table(const struct dsc$descriptor *text)
{
    DSC_IN(text);
    size_t i;
    for (i = 0; i < text->dsc$w_length; i++)
        if (ch_at(text, i) == '\t' || ch_at(text, i) == '\n') return 1;
    return 0;
}

/*
* Function: wf_paste_table
*
* Description: Appends text to out as an HTML table: a row for each line (an
*              empty last line is none), a cell for each piece between two
*              tabs, and & < > " written as entities. The markup is this
*              function's own (wframe.h says why). 1, or 0 if out has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        buf *             -               IN/OUT
*       text       dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if text is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf.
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
int wf_paste_table(buf *out, const struct dsc$descriptor *text)
{
    BLK_IN(out, buf);
    DSC_IN(text);
    /* the character set in the document itself: LibreOffice's import of
     * HTML takes the bytes as Latin-1 otherwise */
    static const $DESCRIPTOR(h_head, "<html><head><meta http-equiv=\"content-type\" content=\"text/html; charset=utf-8\">"
                                     "</head><body><table><tr><td>");
    static const $DESCRIPTOR(h_cell, "</td><td>");
    static const $DESCRIPTOR(h_row, "</td></tr><tr><td>");
    static const $DESCRIPTOR(h_end, "</td></tr></table></body></html>");
    static const $DESCRIPTOR(e_amp, "&amp;");
    static const $DESCRIPTOR(e_lt, "&lt;");
    static const $DESCRIPTOR(e_gt, "&gt;");
    static const $DESCRIPTOR(e_quot, "&quot;");
    size_t n = text->dsc$w_length, i, from = 0;
    struct dsc$descriptor plain;
    /* the line feed that ends the last line begins no row */
    if (n && ch_at(text, n - 1) == '\n') n--;
    buf_append(out, &h_head);
    for (i = 0; i <= n; i++) {
        const struct dsc$descriptor *put = NULL;
        if (i < n) {
            switch (ch_at(text, i)) {
            case '\t': put = &h_cell; break;
            case '\n': put = &h_row; break;
            case '&':  put = &e_amp; break;
            case '<':  put = &e_lt; break;
            case '>':  put = &e_gt; break;
            case '"':  put = &e_quot; break;
            default:   continue;
            }
        }
        /* what came before as it is, then the markup or the entity */
        if (i > from) {
            dsc_part(&plain, text, from, i - from);
            buf_append(out, &plain);
        }
        if (put) buf_append(out, put);
        from = i + 1;
    }
    buf_append(out, &h_end);
    return !out->failed;
}

/*
* Function: wf_page_next
*
* Description: The next rectangle with an area from LibreOffice's list of page
*              rectangles ("x, y, w, h; ..."), read from offset *at on, into r;
*              each number is clamped to 0..WF_COORD_MAX and *at is moved past
*              the rectangle. 1 if there was one; 0 at the end of the list or
*              at text that is not a rectangle (*at is then at the end).
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       list       dsc64$descriptor *  const           IN
*       at         size_t *            -               IN/OUT
*       r          wf_rect *           -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if list is not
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
int wf_page_next(const struct dsc64$descriptor *list, size_t *at, wf_rect *r)
{
    DSC64_IN(list);
    /* one string, read a character at a time through its descriptor, every
     * index tested against its length; the four numbers of a rectangle in
     * a table of four, set by index through its descriptor */
    size_t n = list->dsc64$pq_pointer ? (size_t) list->dsc64$q_length : 0;
    size_t i = *at;
    uint32_t num_[4];
    struct dsc$descriptor_a num;
    uint64_t v;
    unsigned k, digits;
    int neg, more, found = 0, ended = 0;
    ARR_OF(num, num_);
    while (!found && !ended) {
        /* four numbers, between which there may be blanks and commas; a
         * semicolon ends a rectangle */
        k = 0;
        more = 1;
        while (more && k < 4u) {
            v = 0;
            digits = 0;
            neg = 0;
            while (i < n && (rd_u8(list, i) == ' ' || rd_u8(list, i) == ',')) i++;
            if (i < n && rd_u8(list, i) == '-') {
                neg = 1;
                i++;
            }
            while (i < n && rd_u8(list, i) >= '0' && rd_u8(list, i) <= '9') {
                /* ten digits are below 2^34: no overflow, and more than
                 * WF_COORD_MAX already */
                if (digits < 10) v = v * 10u + (uint64_t) (rd_u8(list, i) - '0');
                digits++;
                i++;
            }
            more = digits != 0;
            if (more) arr_set_u32(&num, k++, neg ? 0u : v > WF_COORD_MAX || digits > 10 ? WF_COORD_MAX : (uint32_t) v);
        }
        while (i < n && rd_u8(list, i) == ' ') i++;
        if (k < 4u || (i < n && rd_u8(list, i) != ';')) {
            /* not four numbers, or something after them that is no
             * semicolon: the list ends here - also for the next call */
            i = n;
            ended = 1;
        } else {
            if (i < n) i++;                /* the semicolon */
            r->x = arr_u32(&num, 0);
            r->y = arr_u32(&num, 1);
            r->w = arr_u32(&num, 2);
            r->h = arr_u32(&num, 3);
            /* an empty rectangle is none; the next one is looked at */
            found = r->w && r->h;
        }
    }
    *at = i;
    return found;
}

/*
* Function: size_ok
*
* Description: a font size: one to three digits, and at most one more behind a
*              point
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
static int size_ok(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    size_t n = v->dsc$w_length, i = 0;
    while (i < n && ch_at(v, i) >= '0' && ch_at(v, i) <= '9') i++;
    if (i == 0 || i > 3 || ch_at(v, 0) == '0') return 0;
    if (i == n) return 1;
    return ch_at(v, i) == '.' && i + 2 == n && ch_at(v, i + 1) >= '0' && ch_at(v, i + 1) <= '9';
}

/*
* Function: color_ok
*
* Description: a colour: 0 to 16777215 without leading zeros, or -1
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
*
* Copyright: (C) Bruli, 2026
*
*/
static int color_ok(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    static const $DESCRIPTOR(k_auto, "-1");
    uint64_t c = 0;
    if (str$compare_eql(v, &k_auto) == 0) return 1;
    if (v->dsc$w_length == 0 || v->dsc$w_length > 8) return 0;
    if (v->dsc$w_length > 1 && v->dsc$a_pointer[0] == '0') return 0;
    return dsc_to_u64(v, &c) && c <= 0xFFFFFFu;
}

/*
* Function: cell_ref
*
* Description: A cell or a range to go to, as the name box takes it: one to
*              three letters, a row number of one to seven digits that does not
*              begin with 0, and optionally a colon and a second such. Nothing
*              else - a sheet's name, a named range, "$" - so that what reaches
*              .uno:GoToCell is an address and nothing LibreOffice would look
*              up elsewhere.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       ref        dsc$descriptor *  const           IN
*       used       size_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if ref is not a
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
static int cell_ref(const struct dsc$descriptor *ref, size_t *used)
{
    DSC_IN(ref);
    size_t n = ref->dsc$w_length, i = 0, d;
    while (i < n && i < 3 && ((ch_at(ref, i) >= 'A' && ch_at(ref, i) <= 'Z') || (ch_at(ref, i) >= 'a' && ch_at(ref, i) <= 'z'))) i++;
    if (i == 0 || i >= n || ch_at(ref, i) < '1' || ch_at(ref, i) > '9') return 0;
    for (d = i; d < n && d - i < 7 && ch_at(ref, d) >= '0' && ch_at(ref, d) <= '9'; d++) {}
    *used = d;
    return 1;
}

/*
* Function: goto_ok
*
* Description: 1 if v is what the Go To box may send: a cell address, or two of
*              them joined by ':' (a range), and nothing else. Else 0.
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
static int goto_ok(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    size_t n = v->dsc$w_length, a, b;
    struct dsc$descriptor second;
    if (!cell_ref(v, &a)) return 0;
    if (a == n) return 1;
    if (ch_at(v, a) != ':') return 0;
    /* what follows the colon, as a string of its own, must be a second
     * address and nothing more */
    dsc_part(&second, v, a + 1, n - a - 1);
    return cell_ref(&second, &b) && a + 1 + b == n;
}

/*
* Function: wf_sheet_ref
*
* Description: "<place>:<name>" - the place a number from 0 below WF_PARTS_MAX
*              without leading zeros, the name 1 to WF_SHEET_NAME_MAX bytes of
*              text without control characters - into its place and a view of
*              its name. 1 if it is one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       value      dsc$descriptor *  const           IN
*       place      unsigned *        -               OUT
*       name       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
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
int wf_sheet_ref(const struct dsc$descriptor *value, unsigned *place, struct dsc$descriptor *name)
{
    DSC_IN(value);
    size_t n = value->dsc$w_length, i = 0;
    unsigned v = 0;
    while (i < n && i < 4 && ch_at(value, i) >= '0' && ch_at(value, i) <= '9') v = v * 10u + (unsigned) (ch_at(value, i++) - '0');
    if (i == 0 || i >= n || ch_at(value, i) != ':' || (i > 1 && ch_at(value, 0) == '0') || v >= WF_PARTS_MAX) return 0;
    dsc_part(name, value, i + 1, n - i - 1);
    if (!name_ok(name, WF_SHEET_NAME_MAX)) return 0;
    *place = v;
    return 1;
}

/*
* Function: wf_sheet_name_ok
*
* Description: A sheet's new name, as Excel allows one: 1 to 31 characters of
*              text, none of [ ] : * ? / \, and no apostrophe at its beginning
*              or its end - a name LibreOffice would refuse, or that Excel
*              would not open, is not passed on. 1 if it is one.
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
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_sheet_name_ok(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    size_t n = name->dsc$w_length, i, chars = 0;
    if (!name_ok(name, 31u * 4u) || ch_at(name, 0) == '\'' || ch_at(name, n - 1) == '\'') return 0;
    for (i = 0; i < n; i++) {
        if (ch_at(name, i) == '[' || ch_at(name, i) == ']' || ch_at(name, i) == ':' || ch_at(name, i) == '*' || ch_at(name, i) == '?' || ch_at(name, i) == '/' || ch_at(name, i) == '\\')
            return 0;
        /* a character is a byte that does not continue one (10xxxxxx) */
        chars += (ch_at(name, i) & 0xC0) != 0x80;
    }
    return chars <= 31;
}

/* ---- a presentation's ribbon (wframe.h, from 0.54.0) --------------------- */

/* What WF_ARG_INSERT puts on the slide, by the page's name, and the command
 * that does it. Each was sent to LibreOffice 24.2 through LibreOfficeKit
 * and made its object in the middle of the view's slide at once, with no
 * dialog and no drag of the mouse - LibreOfficeKit's way for a shape. A
 * text box is the exception: .uno:Text without arguments waits for a drag,
 * and with the key modifier LibreOffice's own pages send (8192, KEY_MOD1)
 * it makes the box and puts the cursor into it; an empty one goes again
 * when it is left. Two lists of the same length - names and commands -
 * because a table of pairs would be a struct of descriptors (README,
 * coding standard 6). */
static const $DESCRIPTOR(ins_textbox, "textbox");
static const $DESCRIPTOR(ins_rect, "rectangle");
static const $DESCRIPTOR(ins_rrect, "round-rectangle");
static const $DESCRIPTOR(ins_ellipse, "ellipse");
static const $DESCRIPTOR(ins_triangle, "isosceles-triangle");
static const $DESCRIPTOR(ins_diamond, "diamond");
static const $DESCRIPTOR(ins_pentagon, "pentagon");
static const $DESCRIPTOR(ins_hexagon, "hexagon");
static const $DESCRIPTOR(ins_pie, "circle-pie");
static const $DESCRIPTOR(ins_rarrow, "right-arrow");
static const $DESCRIPTOR(ins_lrarrow, "left-right-arrow");
static const $DESCRIPTOR(ins_star, "star5");
static const $DESCRIPTOR(ins_smiley, "smiley");
static const $DESCRIPTOR(ins_callout, "round-rectangular-callout");
static const $DESCRIPTOR(ins_line, "line");
static const $DESCRIPTOR(ins_arrow, "arrow");
static const struct dsc$descriptor *const ins_name_[] = { &ins_textbox, &ins_rect, &ins_rrect, &ins_ellipse,
    &ins_triangle, &ins_diamond, &ins_pentagon, &ins_hexagon, &ins_pie, &ins_rarrow, &ins_lrarrow, &ins_star,
    &ins_smiley, &ins_callout, &ins_line, &ins_arrow };
static const $ARRAY(ins_name, ins_name_);
static const $DESCRIPTOR(insc_textbox, ".uno:Text");
static const $DESCRIPTOR(insc_rect, ".uno:BasicShapes.rectangle");
static const $DESCRIPTOR(insc_rrect, ".uno:BasicShapes.round-rectangle");
static const $DESCRIPTOR(insc_ellipse, ".uno:BasicShapes.ellipse");
static const $DESCRIPTOR(insc_triangle, ".uno:BasicShapes.isosceles-triangle");
static const $DESCRIPTOR(insc_diamond, ".uno:BasicShapes.diamond");
static const $DESCRIPTOR(insc_pentagon, ".uno:BasicShapes.pentagon");
static const $DESCRIPTOR(insc_hexagon, ".uno:BasicShapes.hexagon");
static const $DESCRIPTOR(insc_pie, ".uno:BasicShapes.circle-pie");
static const $DESCRIPTOR(insc_rarrow, ".uno:ArrowShapes.right-arrow");
static const $DESCRIPTOR(insc_lrarrow, ".uno:ArrowShapes.left-right-arrow");
static const $DESCRIPTOR(insc_star, ".uno:StarShapes.star5");
static const $DESCRIPTOR(insc_smiley, ".uno:SymbolShapes.smiley");
static const $DESCRIPTOR(insc_callout, ".uno:CalloutShapes.round-rectangular-callout");
static const $DESCRIPTOR(insc_line, ".uno:Line");
static const $DESCRIPTOR(insc_arrow, ".uno:LineArrowEnd");
static const struct dsc$descriptor *const ins_cmd_[] = { &insc_textbox, &insc_rect, &insc_rrect, &insc_ellipse,
    &insc_triangle, &insc_diamond, &insc_pentagon, &insc_hexagon, &insc_pie, &insc_rarrow, &insc_lrarrow, &insc_star,
    &insc_smiley, &insc_callout, &insc_line, &insc_arrow };
static const $ARRAY(ins_cmd, ins_cmd_);

/* LibreOffice's numbers of the layouts its menu "Layout" offers (24.2,
 * officecfg's registry: AutoLayout), in the order of that menu: Blank,
 * Title Slide, Title and Content, Title and 2 Content, Title Only,
 * Centered Text, Title and 2 Content and Content, Title and 2 Content over
 * Content, Title and Content and 2 Content, Title and 2 Content over
 * Content, Title and Content over Content, Title and 4 Content, Title and
 * 6 Content, Vertical Title and Text, Vertical Title, Text and Chart,
 * Title and Vertical Text, Title and 2 Vertical Text and Clipart. The page
 * names them (lang, ed.layout_*). */
static const uint16_t layouts_[] = { 20, 0, 1, 3, 19, 32, 12, 14, 15, 16, 18, 34, 27, 28, 29, 30 };
static const $ARRAY(layouts, layouts_);

/* The transition gallery's variants, effect by effect (wframe.h,
 * WF_TRANSITIONS): None; Wipe; Wheel; Uncover; Bars; Checkers; Shape;
 * Box; Wedge; Fade; Cut; Cover; Dissolve; Push; Split; Diagonal - as the
 * panel of LibreOffice 24.2 lists them, counted from its list beside the
 * gallery. */
static const uint8_t trans_variants_[WF_TRANSITIONS] = { 0, 4, 5, 4, 2, 2, 5, 2, 0, 3, 1, 4, 0, 4, 4, 4 };
static const $ARRAY(trans_variants, trans_variants_);

/* LibreOffice's lists of effects (24.2): so many rows a category, its
 * headings ("Basic", "Special", ...) among them. And the rows the page
 * offers - the effects PowerPoint's gallery shows first, where LibreOffice
 * has them: Appear, Fly In, Fade In, Wipe, Split, Wheel, Random Bars,
 * Zoom, Swivel, Bounce, Float; Spin, Grow and Shrink, Transparency,
 * Teeter, Bold Flash, Flicker, Wave; Disappear, Fly Out, Fade Out, Wipe,
 * Split, Wheel, Zoom, Swivel, Bounce. A heading is no effect: a row the
 * list does not offer is refused before it reaches LibreOffice. */
static const uint16_t effect_rows_[WF_ANIM_CATEGORIES] = { 57, 37, 56 };
static const $ARRAY(effect_rows, effect_rows_);
static const uint8_t anim_in_[] = { 1, 2, 22, 19, 15, 18, 14, 46, 28, 30, 32 };
static const uint8_t anim_em_[] = { 8, 6, 9, 35, 11, 33, 27 };
static const uint8_t anim_out_[] = { 1, 2, 21, 18, 15, 17, 45, 26, 28 };
static const $ARRAY(anim_in, anim_in_);
static const $ARRAY(anim_em, anim_em_);
static const $ARRAY(anim_out, anim_out_);

/*
* Function: dec_at
*
* Description: A decimal number at offset at of v: at least one and at most
*              max_digits digits, no leading zero but for 0 itself, into *n;
*              *used: how many characters it took. 1 if there is one, else 0.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       v           dsc$descriptor *  const           IN
*       at          size_t            -               IN
*       max_digits  size_t            -               IN
*       n           unsigned *        -               OUT
*       used        size_t *          -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int dec_at(const struct dsc$descriptor *v, size_t at, size_t max_digits, unsigned *n, size_t *used)
{
    DSC_IN(v);
    size_t len = v->dsc$w_length, i = at;
    unsigned x = 0;
    while (i < len && i - at < max_digits && ch_at(v, i) >= '0' && ch_at(v, i) <= '9')
        x = x * 10u + (unsigned) (ch_at(v, i++) - '0');
    if (i == at || (i - at > 1 && ch_at(v, at) == '0')) return 0;
    *n = x;
    *used = i - at;
    return 1;
}

/*
* Function: dec_value
*
* Description: v is a decimal number and nothing else (dec_at, at most
*              max_digits digits) not above max: 1 and the number in *n, else
*              0.
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       v           dsc$descriptor *  const           IN
*       max_digits  size_t            -               IN
*       max         unsigned          -               IN
*       n           unsigned *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int dec_value(const struct dsc$descriptor *v, size_t max_digits, unsigned max, unsigned *n)
{
    DSC_IN(v);
    size_t used = 0;
    unsigned x = 0;
    if (!dec_at(v, 0, max_digits, &x, &used) || used != v->dsc$w_length || x > max) return 0;
    *n = x;
    return 1;
}

/*
* Function: pair_value
*
* Description: "<a><sep><b>" - two decimal numbers (dec_at, at most four digits
*              each) around the character sep, and nothing more - into *a and
*              *b. 1 if v is one, else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*       sep        unsigned int      -               IN
*       a          unsigned *        -               OUT
*       b          unsigned *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int pair_value(const struct dsc$descriptor *v, unsigned int sep, unsigned *a, unsigned *b)
{
    DSC_IN(v);
    size_t n = v->dsc$w_length, ua = 0, ub = 0;
    if (!dec_at(v, 0, 4, a, &ua) || ua >= n || ch_at(v, ua) != sep) return 0;
    return dec_at(v, ua + 1, 4, b, &ub) && ua + 1 + ub == n;
}

/*
* Function: wf_insert_name
*
* Description: The i-th name WF_ARG_INSERT takes, in the order of the page's
*              gallery (wframe.h); NULL past the last.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       i          unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor *wf_insert_name(unsigned i)
{
    return i < arr_count(&ins_name) ? (const struct dsc$descriptor *) arr_ptr(&ins_name, i) : NULL;
}

/*
* Function: wf_picture_name_ok
*
* Description: "pic", 1 to 9 digits without a leading zero, a point and png,
*              jpg, gif or bmp: a picture's name as the service makes it in the
*              edit session's folder (WF_ARG_PICTURE). 1 if name is one, else
*              0.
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
*   2026-12-19  Bruli       Claude       New (a presentation's pictures)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_picture_name_ok(const struct dsc$descriptor *name)
{
    DSC_IN(name);
    static const $DESCRIPTOR(k_pic, "pic");
    static const $DESCRIPTOR(k_png, ".png");
    static const $DESCRIPTOR(k_jpg, ".jpg");
    static const $DESCRIPTOR(k_gif, ".gif");
    static const $DESCRIPTOR(k_bmp, ".bmp");
    struct dsc$descriptor head, ext;
    size_t n = name->dsc$w_length, used = 0;
    unsigned num = 0;
    if (n < 8) return 0;
    dsc_part(&head, name, 0, 3);
    if (str$compare_eql(&head, &k_pic) != 0 || !dec_at(name, 3, 9, &num, &used) || 3 + used + 4 != n) return 0;
    dsc_part(&ext, name, n - 4, 4);
    return str$compare_eql(&ext, &k_png) == 0 || str$compare_eql(&ext, &k_jpg) == 0 ||
           str$compare_eql(&ext, &k_gif) == 0 || str$compare_eql(&ext, &k_bmp) == 0;
}

/*
* Function: wf_transition_variants
*
* Description: How many variants the transition effect at place effect of
*              LibreOffice's gallery has (wframe.h, WF_TRANSITIONS); 0 for none
*              and for a place past the gallery.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       effect     unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's transitions)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned wf_transition_variants(unsigned effect)
{
    return effect < WF_TRANSITIONS ? arr_u8(&trans_variants, effect) : 0u;
}

/*
* Function: wf_transition_ref
*
* Description: "<effect>:<variant>" (WF_ARG_TRANSITION): an effect of the
*              gallery, and a variant it has - 0 where it has none, so that
*              every value names one choice. 1 and both numbers, else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       value      dsc$descriptor *  const           IN
*       effect     unsigned *        -               OUT
*       variant    unsigned *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's transitions)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_transition_ref(const struct dsc$descriptor *value, unsigned *effect, unsigned *variant)
{
    DSC_IN(value);
    unsigned a = 0, b = 0;
    int ok = pair_value(value, ':', &a, &b) && a < WF_TRANSITIONS &&
             (b < wf_transition_variants(a) || (b == 0 && wf_transition_variants(a) == 0));
    if (ok) {
        *effect = a;
        *variant = b;
    }
    return ok;
}

/*
* Function: wf_effect_rows
*
* Description: The rows of LibreOffice's list of effects of the category (0
*              entrance, 1 emphasis, 2 exit), headings among them; 0 for
*              another category.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       category   unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's animations)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned wf_effect_rows(unsigned category)
{
    return category < WF_ANIM_CATEGORIES ? arr_u16(&effect_rows, category) : 0u;
}

/*
* Function: wf_animation_ok
*
* Description: "<category>:<row>": a category of effects and a row of its list
*              that the page offers (the lists above). 1 and both numbers, else
*              0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       value      dsc$descriptor *  const           IN
*       category   unsigned *        -               OUT
*       row        unsigned *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's animations)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_animation_ok(const struct dsc$descriptor *value, unsigned *category, unsigned *row)
{
    DSC_IN(value);
    const struct dsc$descriptor_a *list;
    unsigned c = 0, r = 0;
    size_t i;
    int found = 0;
    if (!pair_value(value, ':', &c, &r) || c >= WF_ANIM_CATEGORIES) return 0;
    list = c == 0 ? &anim_in : c == 1 ? &anim_em : &anim_out;
    for (i = 0; !found && i < arr_count(list); i++) found = arr_u8(list, i) == r;
    if (found) {
        *category = c;
        *row = r;
    }
    return found;
}

/*
* Function: wf_arg_worker
*
* Description: 1 if the worker acts on the argument what itself, with no
*              command wf_arg_command could make: a slide gone to or moved, the
*              notes page, a picture of the session's folder, the sidebar's
*              transitions and animations. Else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       what       unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_arg_worker(unsigned what)
{
    return what == WF_ARG_SLIDE || what == WF_ARG_PICTURE || (what >= WF_ARG_SLIDE_MOVE && what <= WF_ARG_ANIM_PANE);
}

/*
* Function: wf_slide_move_ref
*
* Description: "<to>:<place>:<name>" (WF_ARG_SLIDE_MOVE): the place to move to,
*              below WF_PARTS_MAX, and the slide as wf_sheet_ref reads
*              "<place>:<name>". 1 if value is one, else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       value      dsc$descriptor *  const           IN
*       to         unsigned *        -               OUT
*       place      unsigned *        -               OUT
*       name       dsc$descriptor *  -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (moving slides)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_slide_move_ref(const struct dsc$descriptor *value, unsigned *to, unsigned *place, struct dsc$descriptor *name)
{
    DSC_IN(value);
    struct dsc$descriptor rest;
    size_t n = value->dsc$w_length, used = 0;
    unsigned t = 0;
    if (!dec_at(value, 0, 3, &t, &used) || t >= WF_PARTS_MAX || used >= n || ch_at(value, used) != ':') return 0;
    dsc_part(&rest, value, used + 1, n - used - 1);
    if (!wf_sheet_ref(&rest, place, name)) return 0;
    *to = t;
    return 1;
}

/*
* Function: wf_hundredths
*
* Description: A time in hundredths of a second: 0 to WF_SECONDS_MAX * 100
*              without leading zeros. 1 and the number in *n, else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       value      dsc$descriptor *  const           IN
*       n          unsigned *        -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (transitions and animations)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_hundredths(const struct dsc$descriptor *value, unsigned *n)
{
    DSC_IN(value);
    return dec_value(value, 4, WF_SECONDS_MAX * 100u, n);
}

/*
* Function: arg_kind_ok
*
* Description: which values a document of a kind takes: a text its paragraph
*              styles and the colour behind its letters, a spreadsheet the
*              colour of its cells, the content of one, where to go and its
*              sheets, a presentation the colour behind its letters and the
*              slide to go to
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kind       unsigned  -               IN
*       what       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-10  Bruli       Claude       Presentations: font, size, colours, the slide to go to
*   2026-12-19  Bruli       Claude       A presentation's ribbon: insert, design, transitions, animations
*
* Copyright: (C) Bruli, 2026
*
*/
static int arg_kind_ok(unsigned kind, uint64_t what)
{
    switch (what) {
    case WF_ARG_FONT: case WF_ARG_SIZE: case WF_ARG_COLOR:
        return kind == WF_KIND_TEXT || kind == WF_KIND_SHEET || kind == WF_KIND_SLIDES;
    case WF_ARG_HIGHLIGHT:
        return kind == WF_KIND_TEXT || kind == WF_KIND_SLIDES;
    case WF_ARG_STYLE:
        return kind == WF_KIND_TEXT;
    case WF_ARG_SLIDE: case WF_ARG_INSERT: case WF_ARG_TABLE: case WF_ARG_LAYOUT: case WF_ARG_SLIDE_SIZE:
    case WF_ARG_BACKGROUND: case WF_ARG_PICTURE: case WF_ARG_SLIDE_MOVE: case WF_ARG_NOTES: case WF_ARG_TRANSITION:
    case WF_ARG_TRANSITION_TIME: case WF_ARG_ADVANCE: case WF_ARG_TRANSITION_ALL: case WF_ARG_ANIMATION:
    case WF_ARG_ANIM_START: case WF_ARG_ANIM_TIME: case WF_ARG_ANIM_DELAY: case WF_ARG_ANIM_PICK: case WF_ARG_ANIM_DO:
    case WF_ARG_ANIM_PANE:
        return kind == WF_KIND_SLIDES;
    case WF_ARG_FILL: case WF_ARG_CELL: case WF_ARG_GOTO:
    case WF_ARG_SHEET: case WF_ARG_SHEET_NEW: case WF_ARG_SHEET_NAME: case WF_ARG_SHEET_DEL:
        return kind == WF_KIND_SHEET;
    default:
        return 0;
    }
}

/*
* Function: slides_arg_ok
*
* Description: The values of a presentation's ribbon (wframe.h, from
*              WF_ARG_INSERT on): 1 if value is one for what, else 0 - and 0
*              for any other what.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       uint64_t          -               IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int slides_arg_ok(uint64_t what, const struct dsc$descriptor *value)
{
    DSC_IN(value);
    static const $DESCRIPTOR(k_wide, "wide");
    static const $DESCRIPTOR(k_standard, "standard");
    static const $DESCRIPTOR(k_click, "click");
    static const $DESCRIPTOR(k_one, "1");
    static const $DESCRIPTOR(k_zero, "0");
    static const $DESCRIPTOR(k_remove, "remove");
    static const $DESCRIPTOR(k_up, "up");
    static const $DESCRIPTOR(k_down, "down");
    struct dsc$descriptor name;
    unsigned a = 0, b = 0, c = 0;
    size_t i;
    int ok = 0;
    switch (what) {
    case WF_ARG_INSERT:
        ok = cmd_in(value, &ins_name);
        break;
    case WF_ARG_TABLE:
        ok = pair_value(value, 'x', &a, &b) && a >= 1 && a <= WF_TABLE_COLS_MAX && b >= 1 && b <= WF_TABLE_ROWS_MAX;
        break;
    case WF_ARG_LAYOUT:
        if (dec_value(value, 2, 99, &a))
            for (i = 0; !ok && i < arr_count(&layouts); i++) ok = arr_u16(&layouts, i) == a;
        break;
    case WF_ARG_SLIDE_SIZE:
        ok = str$compare_eql(value, &k_wide) == 0 || str$compare_eql(value, &k_standard) == 0;
        break;
    case WF_ARG_BACKGROUND:
        /* a colour, and not "automatic": a slide's background is always one */
        ok = color_ok(value) && ch_at(value, 0) != '-';
        break;
    case WF_ARG_PICTURE:
        ok = wf_picture_name_ok(value);
        break;
    case WF_ARG_SLIDE_MOVE:
        ok = wf_slide_move_ref(value, &a, &b, &name);
        break;
    case WF_ARG_NOTES:
        ok = str$compare_eql(value, &k_one) == 0 || str$compare_eql(value, &k_zero) == 0;
        break;
    case WF_ARG_TRANSITION:
        ok = wf_transition_ref(value, &a, &b);
        break;
    case WF_ARG_TRANSITION_TIME:
    case WF_ARG_ANIM_TIME:
        ok = wf_hundredths(value, &a) && a >= 1;
        break;
    case WF_ARG_ADVANCE:
        ok = str$compare_eql(value, &k_click) == 0 || wf_hundredths(value, &a);
        break;
    case WF_ARG_ANIM_DELAY:
        ok = wf_hundredths(value, &a);
        break;
    case WF_ARG_TRANSITION_ALL:
    case WF_ARG_ANIM_PANE:
        ok = str$compare_eql(value, &k_one) == 0;
        break;
    case WF_ARG_ANIMATION:
        ok = wf_animation_ok(value, &a, &b);
        break;
    case WF_ARG_ANIM_START:
        ok = dec_value(value, 1, 2, &c);
        break;
    case WF_ARG_ANIM_PICK:
        ok = dec_value(value, 2, WF_ANIMS_MAX - 1u, &c);
        break;
    case WF_ARG_ANIM_DO:
        ok = str$compare_eql(value, &k_remove) == 0 || str$compare_eql(value, &k_up) == 0 ||
             str$compare_eql(value, &k_down) == 0;
        break;
    default:
        ok = 0;
        break;
    }
    return ok;
}

/*
* Function: wf_arg_ok
*
* Description: 1 if value is a value the page may send for the argument what
*              (WF_ARG_*) in a document of kind, else 0.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       kind       unsigned          -               IN
*       what       uint64_t          -               IN
*       value      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Presentations: the slide to go to, checked as a sheet
*   2026-12-19  Bruli       Claude       A presentation's ribbon (slides_arg_ok)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_arg_ok(unsigned kind, uint64_t what, const struct dsc$descriptor *value)
{
    DSC_IN(value);
    if (!arg_kind_ok(kind, what)) return 0;
    switch (what) {
    case WF_ARG_FONT:      return name_ok(value, 100);
    case WF_ARG_SIZE:      return size_ok(value);
    case WF_ARG_COLOR:
    case WF_ARG_HIGHLIGHT:
    case WF_ARG_FILL:      return color_ok(value);
    case WF_ARG_STYLE:     return name_ok(value, 100);
    /* the content of a cell is text as a name is - no line breaks: the
     * formula bar of the page has one line - only longer */
    case WF_ARG_CELL:      return name_ok(value, WF_CELL_MAX);
    case WF_ARG_GOTO:      return goto_ok(value);
    case WF_ARG_SHEET:
    case WF_ARG_SHEET_NEW:
    case WF_ARG_SHEET_DEL:
    case WF_ARG_SLIDE: {
        unsigned place;
        struct dsc$descriptor name;
        return wf_sheet_ref(value, &place, &name);
    }
    case WF_ARG_SHEET_NAME: return wf_sheet_name_ok(value);
    default:               return slides_arg_ok(what, value);
    }
}

/*
* Function: slides_command
*
* Description: The command and its JSON arguments for a value of a
*              presentation's ribbon that wf_arg_ok has taken (WF_ARG_INSERT to
*              WF_ARG_BACKGROUND), into cmd and args, both ending in a NUL. 1,
*              or 0 with both empty when there is no memory or what has no
*              command.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       what       unsigned          -               IN
*       value      dsc$descriptor *  const           IN
*       cmd        dsc$descriptor *  -               IN/OUT
*       args       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value, cmd
*               or args are not a valid descriptor.
*               Changes dsc_nul.
*               Can give the memory of args and cmd back (they are empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-19  Bruli       Claude       New (a presentation's ribbon)
*
* Copyright: (C) Bruli, 2026
*
*/
static int slides_command(unsigned what, const struct dsc$descriptor *value, struct dsc$descriptor *cmd,
                          struct dsc$descriptor *args)
{
    DSC_IN(value);
    DSC_IN(cmd);
    DSC_IN(args);
    /* Each sent to LibreOffice 24.2 through LibreOfficeKit and seen to do
     * what it says, with these arguments and no others, and without a
     * dialog: a table of so many columns and rows (with other names of the
     * arguments LibreOffice asks for them); the layout of the view's slide
     * by its number; the size of every slide in 1/100 mm - its objects
     * scaled with it - PowerPoint's 13.333 by 7.5 inches for 16:9 and 10
     * by 7.5 for 4:3; the view's slide's background (FillPageColor with
     * the colour as "FillColor": with "Color" or as a "FillPageColor"
     * item nothing changed). */
    static const $DESCRIPTOR(c_table, ".uno:InsertTable");
    static const $DESCRIPTOR(a_table, "{\"Columns\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(a_rows, "},\"Rows\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_layout, ".uno:AssignLayout");
    static const $DESCRIPTOR(a_layout, "{\"WhatLayout\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_size, ".uno:AttributePageSize");
    static const $DESCRIPTOR(a_wide, "{\"AttributePageSize.Width\":{\"type\":\"long\",\"value\":33867},"
                                     "\"AttributePageSize.Height\":{\"type\":\"long\",\"value\":19050}}");
    static const $DESCRIPTOR(a_standard, "{\"AttributePageSize.Width\":{\"type\":\"long\",\"value\":25400},"
                                         "\"AttributePageSize.Height\":{\"type\":\"long\",\"value\":19050}}");
    static const $DESCRIPTOR(k_wide, "wide");
    static const $DESCRIPTOR(c_back, ".uno:FillPageColor");
    static const $DESCRIPTOR(a_back, "{\"FillColor\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(a_textbox, "{\"KeyModifier\":{\"type\":\"unsigned short\",\"value\":8192}}");
    static const $DESCRIPTOR(a_num_end, "}}");
    unsigned a = 0, b = 0;
    size_t i;
    unsigned int st = SS$_NORMAL;
    switch (what) {
    case WF_ARG_INSERT:
        /* the command at the name's place in the list beside the names; a
         * shape takes no argument, a text box the key modifier */
        for (i = 0; i < arr_count(&ins_name); i++) {
            if (str$compare_eql(value, (const struct dsc$descriptor *) arr_ptr(&ins_name, i)) == 0) {
                st = str$concat(cmd, (const struct dsc$descriptor *) arr_ptr(&ins_cmd, i), &dsc_nul, DSC_END);
                if ($VMS_STATUS_SUCCESS(st)) st = i == 0 ? str$concat(args, &a_textbox, &dsc_nul, DSC_END)
                                                         : str$copy_dx(args, &dsc_nul);
            }
        }
        break;
    case WF_ARG_TABLE:
        (void) pair_value(value, 'x', &a, &b);
        st = str$concat(cmd, &c_table, &dsc_nul, DSC_END);
        if ($VMS_STATUS_SUCCESS(st)) st = str$copy_dx(args, &a_table);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(args, a);
        if ($VMS_STATUS_SUCCESS(st)) st = str$append(args, &a_rows);
        if ($VMS_STATUS_SUCCESS(st)) st = dsc_append_u64(args, b);
        if ($VMS_STATUS_SUCCESS(st)) st = str$concat(args, args, &a_num_end, &dsc_nul, DSC_END);
        break;
    case WF_ARG_LAYOUT:
    case WF_ARG_BACKGROUND:
        /* digits wf_arg_ok has checked go in as they are */
        st = str$concat(cmd, what == WF_ARG_LAYOUT ? &c_layout : &c_back, &dsc_nul, DSC_END);
        if ($VMS_STATUS_SUCCESS(st))
            st = str$concat(args, what == WF_ARG_LAYOUT ? &a_layout : &a_back, value, &a_num_end, &dsc_nul, DSC_END);
        break;
    case WF_ARG_SLIDE_SIZE:
        st = str$concat(cmd, &c_size, &dsc_nul, DSC_END);
        if ($VMS_STATUS_SUCCESS(st))
            st = str$concat(args, str$compare_eql(value, &k_wide) == 0 ? &a_wide : &a_standard, &dsc_nul, DSC_END);
        break;
    default:
        st = SS$_BADPARAM;
        break;
    }
    if (!$VMS_STATUS_SUCCESS(st) || cmd->dsc$w_length == 0) {
        str$free1_dx(cmd);
        str$free1_dx(args);
        return 0;
    }
    return 1;
}

/*
* Function: wf_arg_command
*
* Description: The .uno: command (NUL-terminated) and its JSON arguments for
*              the argument what with value, into cmd and args. 1, or 0 with
*              both empty when wf_arg_ok refuses the value or there is no
*              memory.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       kind       unsigned          -               IN
*       what       unsigned          -               IN
*       value      dsc$descriptor *  const           IN
*       cmd        dsc$descriptor *  -               IN/OUT
*       args       dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if value, cmd
*               or args are not a valid descriptor.
*               Changes dsc_nul.
*               Can give the memory of args and cmd back (they are empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*   2026-12-10  Bruli       Claude       Presentations: no command for the slide to go to
*   2026-12-19  Bruli       Claude       A presentation's ribbon (slides_command)
*
* Copyright: (C) Bruli, 2026
*
*/
int wf_arg_command(unsigned kind, unsigned what, const struct dsc$descriptor *value, struct dsc$descriptor *cmd,
                   struct dsc$descriptor *args)
{
    DSC_IN(value);
    DSC_IN(cmd);
    DSC_IN(args);
    /* The arguments as LibreOffice's dispatcher takes them from
     * LibreOfficeKit: {"<name>": {"type": "<type>", "value": <value>}}.
     * Each of these was sent to LibreOffice 24.2 and answered with the
     * state it sets - .uno:Color with an argument of another name opened
     * the colour picker instead, a window in a process that has nobody
     * to close it. */
    static const $DESCRIPTOR(c_font, ".uno:CharFontName");
    static const $DESCRIPTOR(a_font, "{\"CharFontName.FamilyName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(c_size, ".uno:FontHeight");
    static const $DESCRIPTOR(a_size, "{\"FontHeight.Height\":{\"type\":\"float\",\"value\":\"");
    static const $DESCRIPTOR(c_color, ".uno:Color");
    static const $DESCRIPTOR(a_color, "{\"Color.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_back, ".uno:CharBackColor");
    static const $DESCRIPTOR(a_back, "{\"CharBackColor.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_style, ".uno:StyleApply");
    static const $DESCRIPTOR(a_style, "{\"Style\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a_style_end, "\"},\"FamilyName\":{\"type\":\"string\",\"value\":\"ParagraphStyles\"}}");
    /* a spreadsheet's (LibreOffice 24.2, watched as the others): the
     * cells' background; what the cell at the cursor holds, set as if it
     * had been typed into it and confirmed (the cursor stays); the cell or
     * the range that becomes the selection */
    static const $DESCRIPTOR(c_fill, ".uno:BackgroundColor");
    static const $DESCRIPTOR(a_fill, "{\"BackgroundColor.Color\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_cell, ".uno:EnterString");
    static const $DESCRIPTOR(a_cell, "{\"StringName\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(c_goto, ".uno:GoToCell");
    static const $DESCRIPTOR(a_goto, "{\"ToPoint\":{\"type\":\"string\",\"value\":\"");
    /* a workbook's sheets (LibreOffice 24.2): to a sheet by its number,
     * which counts from 1; a new one at a number, with the name
     * LibreOffice gives a new sheet ("Sheet4") where the name is empty; a
     * sheet deleted by its number - without the number LibreOffice asks
     * "are you sure?"; the view's sheet renamed. None asks anything with
     * its argument. The place in the value counts from 0. */
    static const $DESCRIPTOR(c_sheet, ".uno:JumpToTable");
    static const $DESCRIPTOR(a_sheet, "{\"Nr\":{\"type\":\"unsigned short\",\"value\":");
    static const $DESCRIPTOR(c_new, ".uno:Insert");
    static const $DESCRIPTOR(a_new, "{\"Name\":{\"type\":\"string\",\"value\":\"\"},\"Index\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_del, ".uno:Remove");
    static const $DESCRIPTOR(a_del, "{\"Index\":{\"type\":\"long\",\"value\":");
    static const $DESCRIPTOR(c_name, ".uno:RenameTable");
    static const $DESCRIPTOR(a_name, "{\"Name\":{\"type\":\"string\",\"value\":\"");
    static const $DESCRIPTOR(a_str_end, "\"}}");
    static const $DESCRIPTOR(a_num_end, "}}");
    const struct dsc$descriptor *c, *head, *tail;
    int text;
    str$free1_dx(cmd);
    str$free1_dx(args);
    /* a slide is gone to by LibreOfficeKit's setPart, not by a command
     * (lokworker.c, WF_ARG), and the other arguments the worker acts on
     * itself have none either (wf_arg_worker) */
    if (wf_arg_worker(what) || !wf_arg_ok(kind, what, value)) return 0;
    if (what >= WF_ARG_INSERT) return slides_command(what, value, cmd, args);
    if (what == WF_ARG_SHEET || what == WF_ARG_SHEET_NEW || what == WF_ARG_SHEET_DEL) {
        /* a number of LibreOffice's: the place from 1, and a new sheet
         * after the one named, at the place after it */
        unsigned place = 0;
        struct dsc$descriptor name;
        (void) wf_sheet_ref(value, &place, &name);
        c = what == WF_ARG_SHEET ? &c_sheet : what == WF_ARG_SHEET_NEW ? &c_new : &c_del;
        head = what == WF_ARG_SHEET ? &a_sheet : what == WF_ARG_SHEET_NEW ? &a_new : &a_del;
        if (!$VMS_STATUS_SUCCESS(str$concat(cmd, c, &dsc_nul, DSC_END)) || !$VMS_STATUS_SUCCESS(str$copy_dx(args, head)) ||
            !$VMS_STATUS_SUCCESS(dsc_append_u64(args, (uint64_t) place + (what == WF_ARG_SHEET_NEW ? 2u : 1u))) ||
            !$VMS_STATUS_SUCCESS(str$concat(args, args, &a_num_end, &dsc_nul, DSC_END))) {
            str$free1_dx(cmd);
            str$free1_dx(args);
            return 0;
        }
        return 1;
    }
    switch (what) {
    case WF_ARG_FONT:      c = &c_font;  head = &a_font;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_SIZE:      c = &c_size;  head = &a_size;  tail = &a_str_end;   text = 0; break;
    case WF_ARG_COLOR:     c = &c_color; head = &a_color; tail = &a_num_end;   text = 0; break;
    case WF_ARG_HIGHLIGHT: c = &c_back;  head = &a_back;  tail = &a_num_end;   text = 0; break;
    case WF_ARG_FILL:      c = &c_fill;  head = &a_fill;  tail = &a_num_end;   text = 0; break;
    case WF_ARG_CELL:      c = &c_cell;  head = &a_cell;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_GOTO:      c = &c_goto;  head = &a_goto;  tail = &a_str_end;   text = 1; break;
    case WF_ARG_SHEET_NAME: c = &c_name; head = &a_name;  tail = &a_str_end;   text = 1; break;
    default:               c = &c_style; head = &a_style; tail = &a_style_end; text = 1; break;
    }
    /* a name goes in as the inside of a JSON string; a number that has
     * passed wf_arg_ok is digits, a point or "-1". The bound given to
     * json_text_append is the longest a value can be: it has been
     * checked, and nothing of it is cut. */
    if (!$VMS_STATUS_SUCCESS(str$concat(cmd, c, &dsc_nul, DSC_END)) || !$VMS_STATUS_SUCCESS(str$copy_dx(args, head)) ||
        !$VMS_STATUS_SUCCESS(text ? json_text_append(args, value, WF_CELL_MAX) : str$append(args, value)) ||
        !$VMS_STATUS_SUCCESS(str$concat(args, args, tail, &dsc_nul, DSC_END))) {
        str$free1_dx(cmd);
        str$free1_dx(args);
        return 0;
    }
    return 1;
}
