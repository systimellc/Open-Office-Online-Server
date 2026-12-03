# Copyright (C) Bruli, 2026
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# Set-BuildVersion.ps1 - gives a build its own version numbers
#
# Windows Installer decides by numbers, not by content, whether a package
# replaces what is installed (src\common\version.h says how). This script,
# run before anything is compiled - by the build pipeline, or by hand in a
# checkout - writes into the source tree:
#
#   src\common\version.h
#       WOPI_VERSION_STR  "<major>.<minor>.<Build>"
#       WOPI_VERSION_RC   <major>,<minor>,<Build>,0
#       WOPI_BUILD_COMMIT "<Commit>"
#   installer\WopiServerSetup.vdproj
#       ProductVersion    <major>.<minor>.<Build>
#       ProductCode       a new GUID
#       PackageCode       a new GUID
#
# <major>.<minor> are read from version.h: raising them there (and, for
# developer builds, in the setup project) is how a person changes the
# version. A new product version needs a new ProductCode - to Windows
# Installer it is a new product - and every package a PackageCode of its
# own. The UpgradeCode is not touched: it is what tells Windows Installer
# that the new product replaces the old one.
#
#   -Build   third version field, 1..65535, higher for every build (in
#            Azure Pipelines a counter() variable). Left out: one more
#            than the tree carries. That is the form for a tree that has
#            numbers already - a source archive, an earlier run of this
#            script - and is built again after a change: the build that
#            follows must not repeat the numbers of the one before it.
#   -Commit  what the build was made from; a 40-digit Git hash is shortened
#            to 12 digits. Left out: what the tree says it was made from,
#            marked as changed since ("4d2f387a91c0-local"); a checkout,
#            which says "dev", becomes "local".
#
# The result is for building, not for committing: the repository keeps the
# developer values (build number 0, "dev" and one product code), and
# test\check_stamp.py fails on a checkout that carries stamped ones. A
# source archive is the tree with numbers already in it
# (tools\mkarchive.py), so that building it needs no step of its own; and
# the setup project refuses to package a tree without
# (tools\Test-BuildStamp.ps1).
#
# With Visual Studio open, the setup project has been read already: Visual
# Studio notices that the file changed and asks whether to load it again.
# Answer yes - otherwise the package keeps the numbers it had.
#
# PowerShell is not available where the test suite runs. So that this
# script cannot stop working unnoticed, everything it changes is in the
# table $Edits, written as regular expressions that mean the same in .NET
# and in Python: test\check_stamp.py reads the table from this file,
# applies it to a copy of the two files and compiles the result. Keep the
# entries in the form File / Pattern / Template, in single quotes.
param([int]$Build = 0,
      [string]$Commit = '')

$ErrorActionPreference = 'Stop'

# ${1} and ${2} are the text before and after the value (.NET replacement
# syntax); {version}, {rc}, {commit}, {productcode} and {packagecode} are
# filled in below. The patterns do not use $ for the end of a line: with
# CRLF line endings .NET and Python disagree about where that is.
$Edits = @(
    @{
        File     = 'src\common\version.h'
        Pattern  = '(?m)^(#define[ \t]+WOPI_VERSION_STR[ \t]+")[^"\r\n]*(")'
        Template = '${1}{version}${2}'
    },
    @{
        File     = 'src\common\version.h'
        Pattern  = '(?m)^(#define[ \t]+WOPI_VERSION_RC[ \t]+)[0-9]+,[0-9]+,[0-9]+,[0-9]+'
        Template = '${1}{rc}'
    },
    @{
        File     = 'src\common\version.h'
        Pattern  = '(?m)^(#define[ \t]+WOPI_BUILD_COMMIT[ \t]+")[^"\r\n]*(")'
        Template = '${1}{commit}${2}'
    },
    @{
        File     = 'installer\WopiServerSetup.vdproj'
        Pattern  = '(?m)^([ \t]*"ProductVersion"[ \t]*=[ \t]*"8:)[^"\r\n]*(")'
        Template = '${1}{version}${2}'
    },
    @{
        File     = 'installer\WopiServerSetup.vdproj'
        Pattern  = '(?m)^([ \t]*"ProductCode"[ \t]*=[ \t]*"8:)\{[0-9A-Fa-f-]{36}\}(")'
        Template = '${1}{productcode}${2}'
    },
    @{
        File     = 'installer\WopiServerSetup.vdproj'
        Pattern  = '(?m)^([ \t]*"PackageCode"[ \t]*=[ \t]*"8:)\{[0-9A-Fa-f-]{36}\}(")'
        Template = '${1}{packagecode}${2}'
    }
)

$root = Split-Path -Parent $PSScriptRoot
$header = Join-Path $root 'src\common\version.h'
$current = [System.IO.File]::ReadAllText($header)
$found = [regex]::Match($current, '(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([0-9]+)\.([0-9]+)\.([0-9]+)"')
if (-not $found.Success) {
    throw ('Set-BuildVersion: no line #define WOPI_VERSION_STR "major.minor.build" in ' + $header)
}
$major = [int]$found.Groups[1].Value
$minor = [int]$found.Groups[2].Value
if ($major -gt 255 -or $minor -gt 255) {
    throw ('Set-BuildVersion: major and minor version must not exceed 255 (Windows Installer); ' +
           'version.h has ' + $major + '.' + $minor)
}
# no -Build: the next number after the one the tree carries (0 in a
# checkout, which makes the first stamp of a checkout build 1)
if ($Build -eq 0) { $Build = [int]$found.Groups[3].Value + 1 }
if ($Build -lt 1 -or $Build -gt 65535) {
    throw ('Set-BuildVersion: the build number must be 1..65535, the range of the third field of a ' +
           'Windows Installer product version; got ' + $Build + '. Beyond 65535, raise the minor ' +
           'version in src\common\version.h and in the setup project and start again at 1')
}

# no -Commit: where the tree came from, and that it is no longer that
if ($Commit -eq '') {
    $origin = [regex]::Match($current, '(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([0-9A-Za-z._-]+)"')
    $Commit = 'local'
    if ($origin.Success -and $origin.Groups[1].Value -ne 'dev') {
        $Commit = $origin.Groups[1].Value
        # 40 characters are the limit below; a name that long stays as it is
        if ($Commit.Length -le 34 -and -not $Commit.EndsWith('-local')) { $Commit = $Commit + '-local' }
    }
}
# a hash as Git prints it is longer than anyone reads in a log line
if ($Commit -match '\A[0-9a-fA-F]{40}\z') { $Commit = $Commit.Substring(0, 12).ToLowerInvariant() }
# The value ends up in a C string literal and in log lines: nothing is let
# through that could end the one or forge the other. \A and \z, not ^ and
# $: $ would also accept a line feed at the end of the value.
if ($Commit -notmatch '\A[0-9A-Za-z._-]{1,40}\z') {
    throw ('Set-BuildVersion: -Commit may consist of up to 40 letters, digits, ".", "_" and "-"; got "' +
           $Commit + '"')
}

$version = ('{0}.{1}.{2}' -f $major, $minor, $Build)
$values = @{
    '{version}'     = $version
    '{rc}'          = ('{0},{1},{2},0' -f $major, $minor, $Build)
    '{commit}'      = $Commit
    # format "B": with braces, as the setup project writes its GUIDs
    '{productcode}' = [guid]::NewGuid().ToString('B').ToUpperInvariant()
    '{packagecode}' = [guid]::NewGuid().ToString('B').ToUpperInvariant()
}

# All edits are made in memory first and written at the end, so that a
# pattern that does not fit leaves both files as they were.
$texts = @{}
foreach ($edit in $Edits) {
    $path = Join-Path $root $edit.File
    if (-not $texts.ContainsKey($path)) {
        # The file is written back the way it was read: the setup project
        # starts with a UTF-8 byte order mark (Visual Studio writes one),
        # the header has none. Line endings are part of the text and stay.
        $bytes = [System.IO.File]::ReadAllBytes($path)
        $bom = ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)
        $skip = 0
        if ($bom) { $skip = 3 }
        $encoding = New-Object System.Text.UTF8Encoding($bom)
        $texts[$path] = @{
            Text     = $encoding.GetString($bytes, $skip, $bytes.Length - $skip)
            Encoding = $encoding
        }
    }
    $entry = $texts[$path]
    # Exactly one place. None: the layout of the file has changed, and the
    # build would keep the developer numbers without anyone noticing.
    # Several: the pattern is too loose and would change something else.
    $count = [regex]::Matches($entry.Text, $edit.Pattern).Count
    if ($count -ne 1) {
        throw ('Set-BuildVersion: expected one match in ' + $path + ', found ' + $count + ', for ' + $edit.Pattern)
    }
    $replacement = $edit.Template
    foreach ($name in $values.Keys) { $replacement = $replacement.Replace($name, $values[$name]) }
    $entry.Text = [regex]::Replace($entry.Text, $edit.Pattern, $replacement)
}
foreach ($path in $texts.Keys) {
    [System.IO.File]::WriteAllText($path, $texts[$path].Text, $texts[$path].Encoding)
}

Write-Host ('Open Office Online Server ' + $version + ' (' + $Commit + ')')
Write-Host ('  ProductCode ' + $values['{productcode}'])
if ($env:TF_BUILD) {
    # Azure Pipelines: name the run after the version it built, and hand
    # version and ProductCode to the steps that follow as $(WopiVersion)
    # and $(WopiProductCode) - Test-SetupPackage.ps1 compares them with
    # what the finished package carries
    Write-Host ('##vso[build.updatebuildnumber]' + $version)
    Write-Host ('##vso[task.setvariable variable=WopiVersion]' + $version)
    Write-Host ('##vso[task.setvariable variable=WopiProductCode]' + $values['{productcode}'])
}
