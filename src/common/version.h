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
 * version.h - product name and version
 *
 * The four lines below are what a checkout carries: the developer values.
 * Everything that is built to be installed gets numbers of its own in
 * their place - <major>.<minor>.<build number>, the commit it was made
 * from and a new product code, which the package (installer/wix) is built
 * with:
 *   - a source archive has them already (tools/mkarchive.py: ten times the
 *     number of commits, below 20000),
 *   - the build pipeline writes them (tools/Set-BuildVersion.ps1, a
 *     counter that starts at 20000),
 *   - by hand, in a checkout or after changing a tree that was built
 *     before: the same script without arguments (one more than the tree
 *     has).
 * The package is not built from a tree with the developer values
 * (tools/Test-BuildStamp.ps1, run by installer/wix/WopiServerSetupWix.wixproj).
 *
 * Why every build needs numbers of its own: Windows Installer decides by
 * numbers, not by content, whether a package replaces what is installed.
 *   - A rebuilt package that still has the product code of the installed
 *     product is refused with error 1638 (another version of this product
 *     is already installed), and a deployment tool that detects the
 *     product by its code does not even run it.
 *   - A file with a version resource (wopisvc.exe, lokworker.exe) is only
 *     overwritten by a file with a higher version.
 * Builds that all called themselves 0.2.0 therefore left the first one
 * installed, whatever had changed in the code. That is not a theory: a
 * server went on running the build of the day before, with a fault that
 * had been repaired in the meantime, while the package of every later
 * build was reported as installed. The numbers of the program that runs
 * are in the footer of the start page, in the output of "wopisvc status",
 * in the start message of the service, and - if it ever ends that way - in
 * the entry Windows writes for a program that crashed.
 *
 * Rules the numbers follow:
 *   - Windows Installer compares the first three fields of a product
 *     version only, so the build counter is the third field and the fourth
 *     stays 0. Field limits: major and minor 255, build 65535.
 *   - Every build has a higher version than all builds before it. A package
 *     with a lower version than the installed one is refused as outdated;
 *     one with the same version is not treated as an upgrade either.
 *   - Product and files carry the same number and are stamped together: a
 *     product version that rises while a file version does not is an
 *     upgrade that leaves the old file in place.
 *   - WOPI_VERSION_STR and WOPI_VERSION_RC say the same thing twice (the
 *     resource compiler wants numbers for FILEVERSION and a string for the
 *     "FileVersion" value, and cannot be relied on to turn the one into
 *     the other). The unit test compares them.
 *
 * WOPI_PRODUCT_CODE is the ProductCode of the package: to Windows Installer
 * every version is a product of its own, so every build has a new one. It
 * is the code a deployment tool detects the installed build by. Upper-case
 * hexadecimal in braces, as tools/Set-BuildVersion.ps1 writes it.
 *
 * To change major or minor, edit the two version lines here. The script
 * finds the four lines by their names: keep each a single
 * "#define NAME value" line.
 *
 * WOPI_VERSION_LABEL is not a number, and no script writes it. It names
 * the release the builds belong to - "-rc1" a first release candidate,
 * "-rc2" a second, the empty string the release itself - and is set here,
 * by hand, when a release is named. Wherever a person reads the version,
 * number and label stand together (WOPI_VERSION_SHOWN, below: a candidate
 * shows "1.0.1880-rc1", the release "1.0.1900"), so that nobody takes a
 * candidate for the release. Whatever is compared stays the number alone:
 *   - the versions of the package and of the files. Windows Installer
 *     replaces a candidate by the release because the release has the
 *     higher number, never because of a name it cannot read;
 *   - the address of the pages' files, and what the server calls itself
 *     towards a host (X-WOPI-ClientVersion, the User-Agent), which a
 *     host's log identifies the build by;
 *   - the "FileVersion" and "ProductVersion" strings of the resource
 *     scripts. They would have to be put together from two strings by the
 *     resource compiler, which the test suite cannot run.
 * A label is a hyphen and then lower-case letters, digits and dots: it is
 * written into pages as it stands, and those characters mean nothing to
 * HTML (the unit test holds it to that).
 */
#ifndef WOPI_VERSION_H
#define WOPI_VERSION_H

#define WOPI_VERSION_STR  "1.0.1941"
#define WOPI_VERSION_RC   1,0,1941,0
#define WOPI_BUILD_COMMIT "50d002c37b29-local"
#define WOPI_PRODUCT_CODE "{B48F719C-ADE1-4E3D-A827-4FF1FE348E65}"

/* the release these builds belong to: release 1, the release itself - no
 * label (its candidate had "-rc1") */
#define WOPI_VERSION_LABEL ""

/* the name users see: start page, embed code - and now also the service
 * (OpenOfficeOnlineServer), the registry key
 * (HKLM\SOFTWARE\Systime\Open Office Online Server) and the MSI product. */
#define WOPI_PRODUCT_NAME "Open Office Online Server"

/* The rest is C: the resource scripts include this file too, and the
 * resource compiler, which defines RC_INVOKED, needs none of it. (This
 * file has no apostrophe and no quotation mark left open at the end of a
 * line, also not in comments: the resource compiler cannot be run by the
 * test suite, so nothing here relies on how it reads such text.) */
#ifndef RC_INVOKED

/* "1.0.1900", or "1.0.1880-rc1" for a candidate: the version as a person is
 * shown it, the number and the label of the release. Pages that anyone can
 * open show this much - the footer of the start page, the File tab of the
 * editor: enough to tell which build answers and whether it is a candidate,
 * without pointing a stranger at the exact source revision. */
#define WOPI_VERSION_SHOWN WOPI_VERSION_STR WOPI_VERSION_LABEL

/* "1.0.1900 (0123456789ab)": that and the commit, for the places an
 * administrator reads - the start message of the service, "wopisvc
 * status", install.log. */
#define WOPI_VERSION_FULL WOPI_VERSION_SHOWN " (" WOPI_BUILD_COMMIT ")"

/* What the WOPI client calls itself towards the hosts (WinHTTP wants a wide
 * string). Built from WOPI_VERSION_STR, so that the log of a host names the
 * build that sent a request; it used to be a third copy of the number. The
 * number alone, without the release's label: see WOPI_VERSION_LABEL.
 * Two macros because an argument next to ## is not expanded: WOPI_WIDE
 * expands WOPI_VERSION_STR to its literal, WOPI_WIDE2 then puts the L in
 * front of it. */
#define WOPI_WIDE2(s)     L##s
#define WOPI_WIDE(s)      WOPI_WIDE2(s)
#define WOPI_USER_AGENT   L"OpenOfficeOnlineServer/" WOPI_WIDE(WOPI_VERSION_STR)

#endif /* !RC_INVOKED */

#endif
