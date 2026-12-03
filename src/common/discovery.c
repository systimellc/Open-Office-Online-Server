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

/* writes: the action needs the host's lock and update operations */
static int action_x(buf *b, const struct dsc$descriptor *name, const struct dsc$descriptor *ext, int dflt,
                    const struct dsc$descriptor *base, const struct dsc$descriptor *endpoint, int embed, int writes)
{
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

static int action(buf *b, const struct dsc$descriptor *name, const struct dsc$descriptor *ext, int dflt,
                  const struct dsc$descriptor *base, const struct dsc$descriptor *endpoint, int embed)
{
    return action_x(b, name, ext, dflt, base, endpoint, embed, 0);
}

/* "edit" is listed only when editing is enabled and the format is one
 * editing is offered for (wf_editable: the same table the editor and the
 * worker go by); a listed action that fails would put a broken Edit
 * button into every library */
static int zone_block(buf *b, const struct dsc$descriptor *zname, const url_t *base, const config *c)
{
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
            if (policy_exts[i].app != app) continue;
            ok = action(b, &a_view, &policy_exts[i].ext, 1, &base->origin, &ep_view, 0) &&
                 action(b, &a_embedview, &policy_exts[i].ext, 0, &base->origin, &ep_view, 1) &&
                 action(b, &a_preview, &policy_exts[i].ext, 0, &base->origin, &ep_view, 1) &&
                 action(b, &a_mobile, &policy_exts[i].ext, 0, &base->origin, &ep_view, 0);
            if (ok && c->editing && wf_editable(&policy_exts[i].ext))
                ok = action_x(b, &a_edit, &policy_exts[i].ext, 0, &base->origin, &ep_edit, 0, 1);
            /* present/attend: PowerPoint shown in a Skype for Business meeting */
            if (ok && c->broadcast && app == APP_POWERPOINT)
                ok = action(b, &a_present, &policy_exts[i].ext, 0, &base->origin, &ep_present, 0) &&
                     action(b, &a_attend, &policy_exts[i].ext, 0, &base->origin, &ep_attend, 0);
        }
        ok = ok && buf_append(b, &x_app_close);
    }
    return ok && buf_append(b, &x_zone_close);
}

int discovery_build(buf *out, const config *c, unsigned int zone)
{
    $DESCRIPTOR_D(v);
    $DESCRIPTOR_D(m);
    $DESCRIPTOR_D(e);
    $DESCRIPTOR_D(ov);
    $DESCRIPTOR_D(om);
    $DESCRIPTOR_D(oe);
    int ok;
    ok = proof_key_attrs(0, zone, &v, &m, &e) && proof_key_attrs(1, zone, &ov, &om, &oe);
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
