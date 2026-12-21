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
 * discovery.c - the WOPI discovery document
 *
 * Shape and names follow Office Online Server, because hosts look for
 * them: SharePoint binds every <app>/<action>/ext it finds
 * (New-SPWOPIBinding), Exchange looks for the "view" action of an
 * extension (Set-OrganizationConfig -WacDiscoveryEndpoint).
 *
 * Only actions the server implements are listed; a listed "edit" that
 * fails would put a broken Edit button into every SharePoint library.
 * Every file type has
 *   view                the document in the frame of the host's page
 *   embedview           the same without the title bar, for embedding
 *   interactivepreview  what SharePoint shows in the preview of a search
 *                       result and in the details pane of a library - the
 *                       embedded view, as with Office Online Server
 *   mobileView          what a host opens on a phone; the view page adapts
 *                       to the width, so it is the same address. Without
 *                       this action a host has nothing to show there and
 *                       offers the file as a download.
 * and, where enabled, edit (with requires="locks,update": the operations
 * of the host the editor depends on - Lock, RefreshLock, Unlock and
 * PutFile - so that a host without them does not offer it) and, for
 * presentations, present and attend.
 *
 * urlsrc carries the placeholders <ui=UI_LLCC&> and <rs=DC_LLCC&>; the
 * host replaces them (or drops them) and appends WOPISrc itself, as with
 * OOS. The URLs come from the configuration only.
 */
#include "discovery.h"
#include "dscacc.h"   /* every element of a table through its descriptor (rule 21) */
#include "proof.h"
#include "wframe.h"
#include "version.h"

/* the XML of the document, piece by piece */
static const $DESCRIPTOR(x_head, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<wopi-discovery>\n");
static const $DESCRIPTOR(x_zone, "  <net-zone name=\"");
static const $DESCRIPTOR(x_zone_end, "\">\n");
static const $DESCRIPTOR(x_zone_close, "  </net-zone>\n");
static const $DESCRIPTOR(x_app, "    <app name=\"");
/* the icon a host shows for a document opened here (the browser tab of
 * SharePoint's frame page): the product icon, under an address that is
 * always this server's - "/favicon.ico" may belong to IIS */
static const $DESCRIPTOR(x_app_icon, "\" favIconUrl=\"");
static const $DESCRIPTOR(k_icon_path, "/oo/static/" WOPI_VERSION_STR "/favicon.ico");
static const $DESCRIPTOR(x_app_end, "\" checkLicense=\"false\">\n");
static const $DESCRIPTOR(x_app_close, "    </app>\n");
static const $DESCRIPTOR(x_action, "      <action name=\"");
static const $DESCRIPTOR(x_ext, "\" ext=\"");
static const $DESCRIPTOR(x_quote, "\"");
static const $DESCRIPTOR(x_default, " default=\"true\"");
static const $DESCRIPTOR(x_requires, " requires=\"locks,update\"");
static const $DESCRIPTOR(x_urlsrc, " urlsrc=\"");
static const $DESCRIPTOR(x_action_end, "\"/>\n");
static const $DESCRIPTOR(x_oldvalue, "  <proof-key oldvalue=\"");
static const $DESCRIPTOR(x_oldmodulus, "\" oldmodulus=\"");
static const $DESCRIPTOR(x_oldexponent, "\" oldexponent=\"");
static const $DESCRIPTOR(x_value, "\" value=\"");
static const $DESCRIPTOR(x_modulus, "\" modulus=\"");
static const $DESCRIPTOR(x_exponent, "\" exponent=\"");
static const $DESCRIPTOR(x_tail, "\"/>\n</wopi-discovery>\n");

/* names as Office Online Server uses them */
static const $DESCRIPTOR(a_view, "view");
static const $DESCRIPTOR(a_embedview, "embedview");
static const $DESCRIPTOR(a_preview, "interactivepreview");
static const $DESCRIPTOR(a_mobile, "mobileView");
static const $DESCRIPTOR(z_internal_https, "internal-https");
static const $DESCRIPTOR(z_internal_http, "internal-http");
static const $DESCRIPTOR(z_external_https, "external-https");
static const $DESCRIPTOR(z_external_http, "external-http");

/*
* Function: app_name
*
* Description: The application names as discovery carries them - a host looks
*              for these spellings. "WordPdf" is the name Office Online Server
*              announces PDF viewing under. NULL for an application this server
*              does not have.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       app        int       -               IN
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
static const struct dsc$descriptor *app_name(int app)
{
    static const $DESCRIPTOR(word, "Word");
    static const $DESCRIPTOR(excel, "Excel");
    static const $DESCRIPTOR(powerpoint, "PowerPoint");
    static const $DESCRIPTOR(wordpdf, "WordPdf");
    switch (app) {
    case APP_WORD:       return &word;
    case APP_EXCEL:      return &excel;
    case APP_POWERPOINT: return &powerpoint;
    case APP_PDF:        return &wordpdf;
    default:             return NULL;
    }
}

/*
* Function: action_x
*
* Description: Appends one <action> element to the discovery document b: name,
*              ext, default if dflt, requires="locks,update" if writes, and the
*              urlsrc built from base and endpoint (with embed=1 if embed) and
*              the placeholders. 1, or 0 if b failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       ext        dsc$descriptor *  const           IN
*       dflt       int               -               IN
*       base       dsc$descriptor *  const           IN
*       endpoint   dsc$descriptor *  const           IN
*       embed      int               -               IN
*       writes     int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, ext,
*               base or endpoint are not a valid descriptor.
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
static int action_x(buf *b, const struct dsc$descriptor *name, const struct dsc$descriptor *ext, int dflt,
                    const struct dsc$descriptor *base, const struct dsc$descriptor *endpoint, int embed, int writes)
{
    BLK_IN(b, buf);
    DSC_IN(name);
    DSC_IN(ext);
    DSC_IN(base);
    DSC_IN(endpoint);
    static const $DESCRIPTOR(embed1, "embed=1&");
    static const $DESCRIPTOR(placeholders, "<ui=UI_LLCC&><rs=DC_LLCC&>");
    $DESCRIPTOR_D(src);
    int ok;
    ok = $VMS_STATUS_SUCCESS(embed ? str$concat(&src, base, endpoint, &embed1, &placeholders, DSC_END)
                                   : str$concat(&src, base, endpoint, &placeholders, DSC_END));
    ok = ok && buf_append(b, &x_action) && buf_append(b, name) &&
         buf_append(b, &x_ext) && buf_append(b, ext) && buf_append(b, &x_quote) &&
         (!dflt || buf_append(b, &x_default)) && (!writes || buf_append(b, &x_requires)) &&
         buf_append(b, &x_urlsrc) && buf_append_esc(b, &src) && buf_append(b, &x_action_end);
    str$free1_dx(&src);
    return ok;
}

/*
* Function: action
*
* Description: One <action> of the discovery document without a progid
*              (action_x with none): name, extension, default flag, and the
*              urlsrc made from base and endpoint; embed says whether the
*              action is an embedded one.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       name       dsc$descriptor *  const           IN
*       ext        dsc$descriptor *  const           IN
*       dflt       int               -               IN
*       base       dsc$descriptor *  const           IN
*       endpoint   dsc$descriptor *  const           IN
*       embed      int               -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name, ext,
*               base or endpoint are not a valid descriptor.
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
static int action(buf *b, const struct dsc$descriptor *name, const struct dsc$descriptor *ext, int dflt,
                  const struct dsc$descriptor *base, const struct dsc$descriptor *endpoint, int embed)
{
    BLK_IN(b, buf);
    DSC_IN(name);
    DSC_IN(ext);
    DSC_IN(base);
    DSC_IN(endpoint);
    return action_x(b, name, ext, dflt, base, endpoint, embed, 0);
}

/*
* Function: one_action
*
* Description: A OneNote action. OneNote is bound to the notebook, which
*              SharePoint treats as a folder, so these actions differ from the
*              file apps above in three ways the host keys on (reproduced from
*              Office Online Server's own discovery):
*                - the target is either the notebook container, written progid=
*                  "OneNote.Notebook" with no ext (target == NULL), or an extension; the
*                  index carries useParent="true" so that a click on the .onetoc2 opens the
*                  PARENT notebook, not the file. Without useParent the host has no app for
*                  the .onetoc2 as a file and just downloads it - the behaviour seen before
*                  this app existed.
*                - requires="cobalt,containers" (and ",update" when the action writes): the
*                  FSSHTTP (cobalt) and container surface a notebook needs; a host will not
*                  route a notebook to a server that does not advertise them.
*                - the urlsrc carries its own query (edit=0& for a read, embed=1& ... for an
*                  embed) before the <ui=.><rs=.> placeholders, as the file actions do.
*              q is that leading query (may be empty).
*
* Parameters:
*
*       Parameter   Datatype          const/volatile  Input/Output/Both
*       b           buf *             -               IN/OUT
*       name        dsc$descriptor *  const           IN
*       target      dsc$descriptor *  const           IN
*       use_parent  int               -               IN
*       dflt        int               -               IN
*       writes      int               -               IN
*       base        dsc$descriptor *  const           IN
*       q           dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if name,
*               target, base or q are not a valid descriptor.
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
static int one_action(buf *b, const struct dsc$descriptor *name, const struct dsc$descriptor *target,
                      int use_parent, int dflt, int writes, const struct dsc$descriptor *base,
                      const struct dsc$descriptor *q)
{
    BLK_IN(b, buf);
    DSC_IN(name);
    DSC_IN_OPT(target);
    DSC_IN(base);
    DSC_IN(q);
    /* note: k_progid also closes the name's opening quote, exactly as x_ext
     * does for the file actions, so the two forms share the rest of the line */
    static const $DESCRIPTOR(k_progid, "\" progid=\"OneNote.Notebook");
    static const $DESCRIPTOR(x_useparent, " useParent=\"true\"");
    static const $DESCRIPTOR(x_req_cobalt, " requires=\"cobalt,containers\"");
    static const $DESCRIPTOR(x_req_cobalt_upd, " requires=\"cobalt,containers,update\"");
    static const $DESCRIPTOR(ep_onenote, "/oo/onenote?");
    static const $DESCRIPTOR(placeholders, "<ui=UI_LLCC&><rs=DC_LLCC&>");
    $DESCRIPTOR_D(src);
    int ok = $VMS_STATUS_SUCCESS(str$concat(&src, base, &ep_onenote, q, &placeholders, DSC_END));
    ok = ok && buf_append(b, &x_action) && buf_append(b, name);
    if (target)
        ok = ok && buf_append(b, &x_ext) && buf_append(b, target) && buf_append(b, &x_quote) &&
             (!use_parent || buf_append(b, &x_useparent));
    else
        ok = ok && buf_append(b, &k_progid) && buf_append(b, &x_quote);
    ok = ok && (!dflt || buf_append(b, &x_default)) &&
         buf_append(b, writes ? &x_req_cobalt_upd : &x_req_cobalt) &&
         buf_append(b, &x_urlsrc) && buf_append_esc(b, &src) && buf_append(b, &x_action_end);
    str$free1_dx(&src);
    return ok;
}

/*
* Function: onenote_app
*
* Description: The OneNote app, advertised only when EnableOneNote is set
*              (config.onenote). It is separate from the file apps because a
*              notebook is a container, not a file: SharePoint builds the
*              WopiFrame link with IsFolder=1 from the progid/ useParent
*              actions here. The urlsrc endpoint is /oo/onenote (the notebook
*              frame); the FSSHTTP/cobalt and folder WOPI surface it then calls
*              back on is the server's to implement - until it does, this is
*              off, so no broken OneNote button is published. Each target (the
*              notebook via progid, a section .one, the index .onetoc2 via its
*              parent) gets view, edit (the default for a notebook), open and
*              embedview, matching Office Online Server; the notebook also
*              editnew, the action SharePoint opens a notebook it has just made
*              with (WopiFrame.aspx?...&action=editnew) - without it, it opened
*              the new notebook with view, read-only, which has no way to add
*              the first section.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       b          buf *     -               IN/OUT
*       base       url_t *   const           IN
*       c          config *  const           IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf, base is not a valid url_t or c is not a valid
*               config.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-21  Bruli       Claude       editnew for the notebook: a new one opens in the editing view
*
* Copyright: (C) Bruli, 2026
*
*/
static int onenote_app(buf *b, const url_t *base, const config *c)
{
    BLK_IN(b, buf);
    BLK_IN(base, url_t);
    BLK_IN(c, config);
    static const $DESCRIPTOR(onenote, "OneNote");
    static const $DESCRIPTOR(a_edit, "edit");
    static const $DESCRIPTOR(a_editnew, "editnew");
    static const $DESCRIPTOR(a_open, "open");
    static const $DESCRIPTOR(e_one, "one");
    static const $DESCRIPTOR(e_onetoc2, "onetoc2");
    static const $DESCRIPTOR(q_view, "edit=0&");
    static const $DESCRIPTOR(q_edit, "");
    static const $DESCRIPTOR(q_embed, "embed=1&edit=0&");
    int ok;
    if (!c->onenote) return 1;
    ok = buf_append(b, &x_app) && buf_append(b, &onenote) && buf_append(b, &x_app_icon) &&
         buf_append_esc(b, &base->origin) && buf_append(b, &k_icon_path) && buf_append(b, &x_app_end);
    /* view (read): notebook, a section, the index-via-parent */
    ok = ok && one_action(b, &a_view, NULL, 0, 0, 0, &base->origin, &q_view) &&
         one_action(b, &a_view, &e_one, 0, 0, 0, &base->origin, &q_view) &&
         one_action(b, &a_view, &e_onetoc2, 1, 0, 0, &base->origin, &q_view);
    /* edit: the default action for a notebook (writes: cobalt,containers,update) */
    ok = ok && one_action(b, &a_edit, NULL, 0, 1, 1, &base->origin, &q_edit) &&
         one_action(b, &a_edit, &e_one, 0, 1, 1, &base->origin, &q_edit) &&
         one_action(b, &a_edit, &e_onetoc2, 1, 1, 1, &base->origin, &q_edit);
    /* editnew: a notebook the document library has just made ("New",
     * "OneNote notebook"), an empty folder, which SharePoint opens with this
     * action. The editing view, as edit: its page adds the first section
     * (app.c, h_onenote_new). Not listed, the host fell back to view - the
     * read-only view, which can only say that the notebook has no sections
     * - until the notebook was opened again with edit. Only the notebook:
     * a section or an index is never new to the host by itself. */
    ok = ok && one_action(b, &a_editnew, NULL, 0, 0, 1, &base->origin, &q_edit);
    /* open: the host's generic "open" resolves here too */
    ok = ok && one_action(b, &a_open, NULL, 0, 0, 1, &base->origin, &q_edit) &&
         one_action(b, &a_open, &e_one, 0, 0, 1, &base->origin, &q_edit) &&
         one_action(b, &a_open, &e_onetoc2, 1, 0, 1, &base->origin, &q_edit);
    /* embedview: the notebook without the host's title bar */
    ok = ok && one_action(b, &a_embedview, NULL, 0, 0, 1, &base->origin, &q_embed) &&
         one_action(b, &a_embedview, &e_one, 0, 0, 1, &base->origin, &q_embed) &&
         one_action(b, &a_embedview, &e_onetoc2, 1, 0, 1, &base->origin, &q_embed);
    return ok && buf_append(b, &x_app_close);
}

/*
* Function: zone_block
*
* Description: "edit" is listed only when editing is enabled and the format is
*              one editing is offered for (wf_editable: the same table the
*              editor and the worker go by); a listed action that fails would
*              put a broken Edit button into every library
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       zname      dsc$descriptor *  const           IN
*       base       url_t *           const           IN
*       c          config *          const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if zname is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf, base is not a valid url_t or c is not a valid
*               config.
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
static int zone_block(buf *b, const struct dsc$descriptor *zname, const url_t *base, const config *c)
{
    BLK_IN(b, buf);
    DSC_IN(zname);
    BLK_IN(base, url_t);
    BLK_IN(c, config);
    static const $DESCRIPTOR(a_edit, "edit");
    static const $DESCRIPTOR(a_present, "present");
    static const $DESCRIPTOR(a_attend, "attend");
    static const $DESCRIPTOR(ep_view, "/oo/view?");
    static const $DESCRIPTOR(ep_edit, "/oo/edit?");
    static const $DESCRIPTOR(ep_present, "/oo/present?");
    static const $DESCRIPTOR(ep_attend, "/oo/attend?");
    int app;
    unsigned i;
    int ok = buf_append(b, &x_zone) && buf_append(b, zname) && buf_append(b, &x_zone_end);
    for (app = APP_WORD; ok && app <= APP_PDF; app++) {
        ok = buf_append(b, &x_app) && buf_append(b, app_name(app)) && buf_append(b, &x_app_icon) &&
             buf_append_esc(b, &base->origin) && buf_append(b, &k_icon_path) && buf_append(b, &x_app_end);
        for (i = 0; ok && i < policy_nexts; i++) {
            if (policy_ext(i)->app != app) continue;
            ok = action(b, &a_view, &policy_ext(i)->ext, 1, &base->origin, &ep_view, 0) &&
                 action(b, &a_embedview, &policy_ext(i)->ext, 0, &base->origin, &ep_view, 1) &&
                 action(b, &a_preview, &policy_ext(i)->ext, 0, &base->origin, &ep_view, 1) &&
                 action(b, &a_mobile, &policy_ext(i)->ext, 0, &base->origin, &ep_view, 0);
            if (ok && c->editing && wf_editable(&policy_ext(i)->ext))
                ok = action_x(b, &a_edit, &policy_ext(i)->ext, 0, &base->origin, &ep_edit, 0, 1);
            /* present/attend: PowerPoint shown in a Skype for Business meeting */
            if (ok && c->broadcast && app == APP_POWERPOINT)
                ok = action(b, &a_present, &policy_ext(i)->ext, 0, &base->origin, &ep_present, 0) &&
                     action(b, &a_attend, &policy_ext(i)->ext, 0, &base->origin, &ep_attend, 0);
        }
        ok = ok && buf_append(b, &x_app_close);
    }
    /* OneNote is a container app, not one of the per-extension file apps, so it
     * is emitted on its own (and only when enabled) after them */
    ok = ok && onenote_app(b, base, c);
    return ok && buf_append(b, &x_zone_close);
}

/*
* Function: discovery_build
*
* Description: The discovery XML: both net zones, each with the scheme its URL
*              has, and the proof keys - the current and the old one, because a
*              host that read discovery before a key rotation still verifies
*              with the previous key. The key values are base64 and would need
*              no escaping; they are escaped all the same, so that what stands
*              between two quotation marks never depends on what a value
*              happens to contain.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       out        buf *         -               IN/OUT
*       c          config *      const           IN
*       zone       unsigned int  -               IN
*
* Side effects: Stops the process with a stack dump (blk_fatal) if out is not a
*               valid buf or c is not a valid config.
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
int discovery_build(buf *out, const config *c, unsigned int zone)
{
    BLK_IN(out, buf);
    BLK_IN(c, config);
    $DESCRIPTOR_D(v);
    $DESCRIPTOR_D(m);
    $DESCRIPTOR_D(e);
    $DESCRIPTOR_D(ov);
    $DESCRIPTOR_D(om);
    $DESCRIPTOR_D(oe);
    int ok;
    ok = proof_key_attrs(0, &v, &m, &e) && proof_key_attrs(1, &ov, &om, &oe);
    ok = ok && buf_append(out, &x_head) &&
         zone_block(out, c->intl.https ? &z_internal_https : &z_internal_http, &c->intl, c) &&
         zone_block(out, c->ext.https ? &z_external_https : &z_external_http, &c->ext, c) &&
         buf_append(out, &x_oldvalue) && buf_append_esc(out, &ov) &&
         buf_append(out, &x_oldmodulus) && buf_append_esc(out, &om) &&
         buf_append(out, &x_oldexponent) && buf_append_esc(out, &oe) &&
         buf_append(out, &x_value) && buf_append_esc(out, &v) &&
         buf_append(out, &x_modulus) && buf_append_esc(out, &m) &&
         buf_append(out, &x_exponent) && buf_append_esc(out, &e) &&
         buf_append(out, &x_tail);
    str$free1_dx(&v); str$free1_dx(&m); str$free1_dx(&e);
    str$free1_dx(&ov); str$free1_dx(&om); str$free1_dx(&oe);
    return ok && !out->failed;
}
