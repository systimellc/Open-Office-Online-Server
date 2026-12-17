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
 * lo_profile.c - the LibreOffice user profile of a conversion job
 *
 * Every job gets a fresh profile (<job>/profile/user/...), so no state -
 * recent documents, caches, a setting changed by a crafted document -
 * carries over from one user's document to the next. The profile is
 * seeded with registrymodifications.xcu; LibreOffice reads it at start-up
 * and creates the rest of the profile around it.
 *
 * Each setting closes a way for a document to act instead of being
 * displayed. Paths and values were checked against the LibreOffice 24.2
 * configuration schema (officecfg). The one part of the file that is not
 * such a setting comes last and is the administrator's: FontAliases, as
 * LibreOffice's font replacement table (below).
 *
 * Not here, because it is not a configuration setting: Java. Whether
 * LibreOffice starts a Java VM is decided by a file of its own
 * (javasettings_<os>_<cpu>.xml) and, before that, by whether the machine
 * has a Java runtime at all. Conversions need none - do not install one on
 * the server (README).
 */
#include "lo_profile.h"
#include "font.h"
#include "plat.h"
#include "text.h"

static const $DESCRIPTOR(xcu,
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<oor:items xmlns:oor=\"http://openoffice.org/2001/registry\""
    " xmlns:xs=\"http://www.w3.org/2001/XMLSchema\""
    " xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">\n"
    /* macros: security level "very high" (3) and execution disabled
     * outright - level 3 alone would still run macros from trusted
     * locations */
    "<item oor:path=\"/org.openoffice.Office.Common/Security/Scripting\">"
    "<prop oor:name=\"MacroSecurityLevel\" oor:op=\"fuse\"><value>3</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Common/Security/Scripting\">"
    "<prop oor:name=\"DisableMacrosExecution\" oor:op=\"fuse\"><value>true</value></prop></item>\n"
    /* no OLE/active content, no links that pass the document's URL on */
    "<item oor:path=\"/org.openoffice.Office.Common/Security/Scripting\">"
    "<prop oor:name=\"DisableActiveContent\" oor:op=\"fuse\"><value>true</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Common/Security/Scripting\">"
    "<prop oor:name=\"BlockUntrustedRefererLinks\" oor:op=\"fuse\"><value>true</value></prop></item>\n"
    /* links to other files and URLs are never updated: a document could
     * otherwise make the server fetch internal URLs (SSRF) or read local
     * files into the rendered result. Writer: 2 = never, Calc: 1 = never
     * (the two schemas number the choices differently) */
    "<item oor:path=\"/org.openoffice.Office.Writer/Content/Update\">"
    "<prop oor:name=\"Link\" oor:op=\"fuse\"><value>2</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Calc/Content/Update\">"
    "<prop oor:name=\"Link\" oor:op=\"fuse\"><value>1</value></prop></item>\n"
    /* show the values the file stores; recalculating on load would run
     * functions like WEBSERVICE() or INDIRECT() on behalf of the document */
    "<item oor:path=\"/org.openoffice.Office.Calc/Formula/Load\">"
    "<prop oor:name=\"OOXMLRecalcMode\" oor:op=\"fuse\"><value>1</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Calc/Formula/Load\">"
    "<prop oor:name=\"ODFRecalcMode\" oor:op=\"fuse\"><value>1</value></prop></item>\n"
    /* Formulas typed into a workbook in the editor are read - and shown in
     * its formula bar - as Excel writes them: "Budget!B2", not Calc's
     * "Budget.B2" (1 = Excel A1). The editor is the one of Office on the
     * web, and its users type what Excel takes. A file keeps its formulas
     * in its own syntax whatever this says; a conversion is not affected. */
    "<item oor:path=\"/org.openoffice.Office.Calc/Formula/Syntax\">"
    "<prop oor:name=\"Grammar\" oor:op=\"fuse\"><value>1</value></prop></item>\n"
    /* no lock files next to the input: the job directory is private */
    "<item oor:path=\"/org.openoffice.Office.Common/Misc\">"
    "<prop oor:name=\"UseLocking\" oor:op=\"fuse\"><value>false</value></prop></item>\n"
    /* no network access of its own: the update check of the LibreOffice
     * builds that have one (a build without it - a Linux distribution's,
     * for instance - has no such job and drops the line when it reads it) */
    "<item oor:path=\"/org.openoffice.Office.Jobs/Jobs/org.openoffice.Office.Jobs:Job['UpdateCheck']/Arguments\">"
    "<prop oor:name=\"AutoCheckEnabled\" oor:op=\"fuse\"><value>false</value></prop></item>\n"
    /* The printer a document was last printed on is not looked for: the
     * document names it, and "loading printer settings" means asking the
     * spooler for a printer of that name - a network name, if the document
     * says so. The page layout does not depend on it. */
    "<item oor:path=\"/org.openoffice.Office.Common/Save/Document\">"
    "<prop oor:name=\"LoadPrinter\" oor:op=\"fuse\"><value>false</value></prop></item>\n"
    /* Rendering stays in this process: no OpenCL for Calc (off by default;
     * pinned, so that no build or extension turns it on), and where Skia
     * draws - LibreOffice for Windows - it draws in memory, not through
     * the graphics driver. A driver is code of a third party that reads
     * what the document makes LibreOffice draw, and a service session has
     * no display to gain speed for. */
    "<item oor:path=\"/org.openoffice.Office.Common/Misc\">"
    "<prop oor:name=\"UseOpenCL\" oor:op=\"fuse\"><value>false</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Common/VCL\">"
    "<prop oor:name=\"ForceSkiaRaster\" oor:op=\"fuse\"><value>true</value></prop></item>\n"
    /* No copies for crash recovery: the worker of a conversion lives for
     * one document, an edit worker saves to the host; a recovery copy would
     * only be one more file with a user's content in the profile. */
    "<item oor:path=\"/org.openoffice.Office.Recovery/AutoSave\">"
    "<prop oor:name=\"Enabled\" oor:op=\"fuse\"><value>false</value></prop></item>\n"
    "<item oor:path=\"/org.openoffice.Office.Recovery/RecoveryInfo\">"
    "<prop oor:name=\"Enabled\" oor:op=\"fuse\"><value>false</value></prop></item>\n");

static const $DESCRIPTOR(xcu_end, "</oor:items>\n");

/*
 * FontAliases, as LibreOffice's font replacement table
 *
 * A document names a font, and the server has that typeface under
 * another name - a company's fonts in the cut of another foundry, a
 * conversion that was given a name of its own - or is to draw it with a
 * font it does have. Nothing in the font files says which font stands
 * for which, so an administrator does: "Helvetica=Arial; ...". For
 * LibreOffice that is the
 * table of Tools > Options > Fonts, which it reads from its profile:
 * Replacement switched on, and one FontPairs node per pair.
 *
 * "Always", because LibreOffice 24.2 does not look at the other kind:
 * a pair that is to apply "if the font is not there" is never applied
 * when it loads a document through LibreOfficeKit (tried: the text came
 * out in the default font). So a pair replaces the font it names
 * whether or not there is one of that name - a font the document
 * embeds included. LibreOffice compares both names as it compares all
 * font names, without regard to case, blanks and hyphens, and applies a
 * pair once: "A=B; B=C" draws A with B.
 *
 * The names are an administrator's and go into an XML file whose other
 * lines switch macros off. One that broke the file would take those
 * lines with it - LibreOffice drops a profile it cannot read and starts
 * with its defaults. Hence font_pair_next() (font.h): only what is text,
 * and that escaped for XML; and if the table cannot be built or made to
 * fit, the profile is written without it.
 */
/*
* Function: alias_items
*
* Description: the lines of the table in out (class D), empty if there is none;
*              0 if it could not be built
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       aliases    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out or
*               aliases are not a valid descriptor.
*               Can give the memory of out back (it is empty then).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
static int alias_items(struct dsc$descriptor *out, const struct dsc$descriptor *aliases)
{
    DSC_IN(out);
    DSC_IN(aliases);
    static const $DESCRIPTOR(x_on, "<item oor:path=\"/org.openoffice.Office.Common/Font/Substitution\">"
                                   "<prop oor:name=\"Replacement\" oor:op=\"fuse\"><value>true</value></prop></item>\n");
    static const $DESCRIPTOR(x_node, "<item oor:path=\"/org.openoffice.Office.Common/Font/Substitution/FontPairs\">"
                                     "<node oor:name=\"_");
    static const $DESCRIPTOR(x_from, "\" oor:op=\"replace\"><prop oor:name=\"ReplaceFont\" oor:op=\"fuse\"><value>");
    static const $DESCRIPTOR(x_to, "</value></prop><prop oor:name=\"SubstituteFont\" oor:op=\"fuse\"><value>");
    static const $DESCRIPTOR(x_end, "</value></prop><prop oor:name=\"Always\" oor:op=\"fuse\"><value>true</value></prop>"
                                    "<prop oor:name=\"OnScreenOnly\" oor:op=\"fuse\"><value>false</value></prop>"
                                    "</node></item>\n");
    struct dsc$descriptor from, to;
    unsigned n = 0;
    int pos = 0, ok = 1;
    str$free1_dx(out);
    while (ok && font_pair_next(aliases, &pos, &n, &from, &to)) {
        /* n counts this pair already: the nodes are _0, _1, ... */
        if (n == 1) ok = $VMS_STATUS_SUCCESS(str$copy_dx(out, &x_on));
        ok = ok && $VMS_STATUS_SUCCESS(str$append(out, &x_node)) && $VMS_STATUS_SUCCESS(dsc_append_u64(out, n - 1)) &&
             $VMS_STATUS_SUCCESS(str$append(out, &x_from)) &&
             $VMS_STATUS_SUCCESS(xml_esc_append(out, &from)) && $VMS_STATUS_SUCCESS(str$append(out, &x_to)) &&
             $VMS_STATUS_SUCCESS(xml_esc_append(out, &to)) && $VMS_STATUS_SUCCESS(str$append(out, &x_end));
    }
    if (!ok) str$free1_dx(out);
    return ok;
}

/*
* Function: lo_profile_write
*
* Description: creates <profile>/user/registrymodifications.xcu with the
*              hardened settings; profile is created if needed. aliases: the
*              text of FontAliases ("From=To; From2=To2", may be empty) - its
*              pairs, as font_pair_next() gives them (font.h), become
*              LibreOffice's font replacement table (lo_profile.c says how).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       profile    dsc$descriptor *  const           IN
*       aliases    dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if profile or
*               aliases are not a valid descriptor.
*               Through plat_mkdir, plat_write_text: writes files, pipes or
*               devices; creates, moves or deletes files and directories; opens
*               or creates files.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added; descriptor parameters checked
*
* Copyright: (C) Bruli, 2026
*
*/
int lo_profile_write(const struct dsc$descriptor *profile, const struct dsc$descriptor *aliases)
{
    DSC_IN(profile);
    DSC_IN(aliases);
    static const $DESCRIPTOR(k_sep, PLAT_SEP);
    static const $DESCRIPTOR(k_user, "user");
    static const $DESCRIPTOR(k_xcu, "registrymodifications.xcu");
    $DESCRIPTOR_D(p);
    $DESCRIPTOR_D(table);
    $DESCRIPTOR_D(text);
    int ok;
    /* the settings, the table if there is one and it fits with them into
     * one string, the end */
    if (!aliases->dsc$w_length || !alias_items(&table, aliases) ||
        (size_t) xcu.dsc$w_length + table.dsc$w_length + xcu_end.dsc$w_length > DSC_MAX)
        str$free1_dx(&table);
    /* <profile>, <profile>/user, <profile>/user/registrymodifications.xcu */
    ok = $VMS_STATUS_SUCCESS(str$concat(&text, &xcu, &table, &xcu_end, DSC_END)) &&
         $VMS_STATUS_SUCCESS(str$copy_dx(&p, profile)) && plat_mkdir(&p) &&
         $VMS_STATUS_SUCCESS(str$concat(&p, &p, &k_sep, &k_user, DSC_END)) && plat_mkdir(&p) &&
         $VMS_STATUS_SUCCESS(str$concat(&p, &p, &k_sep, &k_xcu, DSC_END)) &&
         plat_write_text(&p, &text);
    str$free1_dx(&p);
    str$free1_dx(&table);
    str$free1_dx(&text);
    return ok;
}
