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

# Test-BuildStamp.ps1 - keeps the setup project from packaging a tree
# without version numbers of its own
#
# Run by the setup project before it builds (its PreBuildEvent).
#
# A checkout carries the developer values: version <major>.<minor>.0,
# commit "dev", and one ProductCode for all of them. A package built from
# such a tree is, to Windows Installer, the package that every other
# developer build was: it is not installed over an installed one (error
# 1638, or nothing at all when the PackageCode is the same too), a
# deployment tool that detects the product by its ProductCode reports it as
# installed without running it, and a program file of the same version is
# never replaced. The package looks fine and the server keeps running the
# old programs. That happened: a server ran a build of the day before, with
# a fault that had been repaired since, while every later package was
# reported as installed.
#
# So the package is only built from a tree that has been given numbers:
#   - a source archive has them (tools\mkarchive.py),
#   - the build pipeline gives them (tools\Set-BuildVersion.ps1 -Build ...),
#   - in a checkout, or after changing a tree that was built before:
#         powershell -NoProfile -ExecutionPolicy Bypass -File tools\Set-BuildVersion.ps1
#
# Three outcomes:
#   stamped     build number above 0, and the setup project names the same
#               version as version.h: the package is built (exit code 0)
#   developer   build number 0: an error, unless the environment variable
#               WOPI_DEV_PACKAGE is 1 - for a package that is only ever
#               installed where nothing is installed
#   mismatch    version.h and the setup project name different versions (one
#               of them was edited by hand, or stamped without the other):
#               an error, because the programs and the package would not
#               carry the same number
#
# What this cannot see: Visual Studio builds the package from the setup
# project it has loaded. If Set-BuildVersion.ps1 ran while the solution was
# open and Visual Studio was told not to load the changed project again,
# the package gets the old numbers although this check reads the new ones
# from the file. tools\Test-SetupPackage.ps1 shows what a built package
# carries.
#
# The check itself must not be what keeps a package from being built: if
# it cannot read the files, it says so and lets the build go on.
#
# Like the other scripts here it cannot be run by the test suite;
# test\check_stamp.py applies its three patterns to the two files with
# Python's regular expressions (they are written to mean the same there)
# and checks that the setup project calls it.

$ErrorActionPreference = 'Stop'

$state = ''
$version = ''
$packaged = ''
$commit = ''
try {
    $root = Split-Path -Parent $PSScriptRoot
    $header = [System.IO.File]::ReadAllText((Join-Path $root 'src\common\version.h'))
    $project = [System.IO.File]::ReadAllText((Join-Path $root 'installer\WopiServerSetup.vdproj'))
    $foundVersion = [regex]::Match($header, '(?m)^#define[ \t]+WOPI_VERSION_STR[ \t]+"([0-9]+\.[0-9]+\.([0-9]+))"')
    $foundCommit = [regex]::Match($header, '(?m)^#define[ \t]+WOPI_BUILD_COMMIT[ \t]+"([^"\r\n]*)"')
    $foundPackaged = [regex]::Match($project, '(?m)^[ \t]*"ProductVersion"[ \t]*=[ \t]*"8:([^"\r\n]*)"')
    if (-not ($foundVersion.Success -and $foundCommit.Success -and $foundPackaged.Success)) {
        throw 'the version lines of src\common\version.h or of the setup project were not found'
    }
    $version = $foundVersion.Groups[1].Value
    $commit = $foundCommit.Groups[1].Value
    $packaged = $foundPackaged.Groups[1].Value
    if ($packaged -ne $version) {
        $state = 'mismatch'
    } elseif ([int]$foundVersion.Groups[2].Value -eq 0) {
        $state = 'developer'
    } else {
        $state = 'stamped'
    }
} catch {
    Write-Host ('Test-BuildStamp: warning: the version numbers could not be checked (' + $_.Exception.Message +
                '); the package is built without the check')
    exit 0
}

if ($state -eq 'stamped') {
    Write-Host ('Test-BuildStamp: packaging Open Office Online Server ' + $version + ' (' + $commit + ')')
    exit 0
}

if ($state -eq 'mismatch') {
    Write-Host ('Test-BuildStamp: error: the programs are version ' + $version + ' (src\common\version.h), the ' +
                'setup project says ' + $packaged + '.')
    Write-Host '  A package must carry the version of the programs in it. Give both the same numbers:'
    Write-Host '      powershell -NoProfile -ExecutionPolicy Bypass -File tools\Set-BuildVersion.ps1'
    Write-Host '  and, when Visual Studio asks whether to load the changed setup project again, answer yes.'
    exit 1
}

if ($env:WOPI_DEV_PACKAGE -eq '1') {
    Write-Host ('Test-BuildStamp: warning: packaging the developer version ' + $version + ' (' + $commit +
                ') because WOPI_DEV_PACKAGE is 1. This package cannot replace an installed version.')
    exit 0
}

Write-Host ('Test-BuildStamp: error: this source tree carries the developer version ' + $version + ' (' +
            $commit + '): it has no version numbers of its own.')
Write-Host '  A package built from it has the version and the ProductCode of every other developer build.'
Write-Host '  Windows Installer and software distribution tools take it for the package that is already'
Write-Host '  installed: nothing is replaced, and the server keeps running the old programs.'
Write-Host '  Give the tree its numbers first:'
Write-Host '      powershell -NoProfile -ExecutionPolicy Bypass -File tools\Set-BuildVersion.ps1'
Write-Host '  When Visual Studio asks whether to load the changed setup project again, answer yes; then build.'
Write-Host '  (A package for a machine on which nothing is installed can be built all the same: set the'
Write-Host '  environment variable WOPI_DEV_PACKAGE to 1 before Visual Studio is started.)'
exit 1
