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

# Test-SetupPackage.ps1 - shows what a built setup package installs and what
# it will do on an upgrade, and checks it against what the build meant to
# produce
#
# Run by the build pipeline after the package (installer\wix) has been built:
#
#   -Path               the .msi
#   -ExpectVersion      the version Set-BuildVersion.ps1 stamped
#   -ExpectProductCode  the ProductCode it generated
#
# Whether a package replaces an installed version is decided by a few values
# inside it (src\common\version.h). Two of them come from the stamping step
# and are compared here; the others are written by the WiX toolset from
# MajorUpgrade (installer\wix\Product.wxs) and are printed so that they can
# be read in the build log instead of with Orca:
#
#   - the Upgrade table: which installed versions the package looks for.
#     A lower limit there leaves the versions below it installed beside the
#     new one (Visual Studio 2005 wrote 1.0.0 there for its setup
#     projects). This product is at 0.x, so the limit is checked.
#   - the position of RemoveExistingProducts. WiX puts it after
#     InstallValidate: the old version is removed before the new files are
#     installed - its uninstall action skipped (README, "Upgrading"). That
#     order is also what lets a package of this project replace one of the
#     retired Visual Studio setup project, whose components have other
#     codes for the same files: removed after the new files were in place,
#     the old components would take those files with them.
#
# The files of the package are listed too, and each must be one of the four
# this product consists of, or one of its language DLLs (wopiui.dll, once
# for each language of projects\languages.props). A setup tool that adds what it finds the
# programs to depend on once put DLLs of Windows into the package, taken
# from the build machine (bcrypt, ncrypt, crypt32, winhttp, httpapi):
# installed next to the programs they are found before Windows' own, and no
# update of Windows ever reaches them. Product.wxs names its files one by
# one, test\check_projects.py checks it - and this is the look at what the
# package actually contains.
#
# A package that does not carry the expected version or ProductCode, or that
# installs a file which is not the product's, ends the script with an
# error: installing it would not be what the build meant to produce.
# Everything else is reported as a warning.
#
# The package is read through the Windows Installer automation interface
# (COM object WindowsInstaller.Installer). Like Set-BuildVersion.ps1 this
# script cannot be run by the test suite; unlike that one, nothing depends
# on it - if it fails, the package is what it would have been without it.
param([Parameter(Mandatory = $true)][string]$Path,
      [string]$ExpectVersion = '',
      [string]$ExpectProductCode = '')

$ErrorActionPreference = 'Stop'

# The automation objects are late-bound COM objects: their members are
# reached by name through IDispatch.
function Invoke-Member($Target, [string]$Name, [string]$Kind, $Arguments) {
    return $Target.GetType().InvokeMember($Name, $Kind, $null, $Target, $Arguments)
}

# All rows of a query, each an array of $Columns strings. Record.StringData
# also returns numbers as text, and an empty string for an empty field.
function Get-Rows($Database, [string]$Sql, [int]$Columns) {
    $rows = @()
    $view = Invoke-Member $Database 'OpenView' 'InvokeMethod' @($Sql)
    [void](Invoke-Member $view 'Execute' 'InvokeMethod' $null)
    while ($true) {
        $record = Invoke-Member $view 'Fetch' 'InvokeMethod' $null
        if ($null -eq $record) { break }
        $row = @()
        for ($i = 1; $i -le $Columns; $i++) {
            $row += [string](Invoke-Member $record 'StringData' 'GetProperty' @($i))
        }
        # the comma keeps the row one element; += alone would append its fields
        $rows += ,$row
    }
    [void](Invoke-Member $view 'Close' 'InvokeMethod' $null)
    # the comma again: without it PowerShell hands back the single row of a
    # one-row result instead of a list of rows
    return ,$rows
}

function Write-Problem([string]$Text) {
    Write-Warning $Text
    # Azure Pipelines: also list it in the summary of the run
    if ($env:TF_BUILD) { Write-Host ('##vso[task.logissue type=warning]' + $Text) }
}

if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
    throw ('Test-SetupPackage: no such file: ' + $Path)
}
# the automation interface resolves a relative path against the directory
# of the process, which is not necessarily the one PowerShell is in
$full = (Resolve-Path -LiteralPath $Path).Path

$properties = @{}
$upgrade = @()
$sequence = @{}
$files = @()
$read = $false
$installer = $null
$database = $null
try {
    $installer = New-Object -ComObject WindowsInstaller.Installer
    # 0: read only
    $database = Invoke-Member $installer 'OpenDatabase' 'InvokeMethod' @($full, 0)
    foreach ($row in (Get-Rows $database 'SELECT `Property`, `Value` FROM `Property`' 2)) {
        $properties[$row[0]] = $row[1]
    }
    $upgrade = Get-Rows $database ('SELECT `UpgradeCode`, `VersionMin`, `VersionMax`, `Attributes`, ' +
                                   '`ActionProperty` FROM `Upgrade`') 5
    foreach ($row in (Get-Rows $database 'SELECT `Action`, `Sequence` FROM `InstallExecuteSequence`' 2)) {
        $sequence[$row[0]] = $row[1]
    }
    $files = Get-Rows $database 'SELECT `FileName`, `Version`, `FileSize` FROM `File`' 3
    $read = $true
} catch {
    Write-Problem ('Test-SetupPackage: cannot read ' + $full + ': ' + $_.Exception.Message)
} finally {
    # an open database keeps the file in use for the steps that follow
    if ($null -ne $database) { [void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($database) }
    if ($null -ne $installer) { [void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($installer) }
    [System.GC]::Collect()
}
if (-not $read) { exit 0 }

$version = [string]$properties['ProductVersion']
$code = [string]$properties['ProductCode']
Write-Host ('Package ' + $full)
Write-Host ('  ProductName     ' + $properties['ProductName'])
Write-Host ('  ProductVersion  ' + $version)
Write-Host ('  ProductCode     ' + $code)
Write-Host ('  UpgradeCode     ' + $properties['UpgradeCode'])
Write-Host '  Upgrade table (UpgradeCode, VersionMin, VersionMax, Attributes, ActionProperty):'
foreach ($row in $upgrade) {
    Write-Host ('    ' + $row[0] + '  min "' + $row[1] + '"  max "' + $row[2] + '"  ' + $row[3] + '  ' + $row[4])
}
Write-Host ('  Sequence: InstallExecute ' + $sequence['InstallExecute'] + ', RemoveExistingProducts ' +
            $sequence['RemoveExistingProducts'] + ', InstallFinalize ' + $sequence['InstallFinalize'])

# The files, and those among them that are not this product. Its files are
# the three programs - the service, the worker and the entropy daemon -,
# the icon, the two licences and the PowerShell module of the farm
# (installer\wix\Product.wxs, the components of MainFeature; the module was
# missing from this list from the build that added it until 1.0.1800, and
# this script would have called it foreign), and a language DLL for each language that
# has a catalog: lang\<tag>\wopiui.dll, texts without code (Languages.wxs).
# How many languages there are is in projects\languages.props, which
# tools\mk_lang.py writes; the File table holds names without folders, so
# the DLLs are counted, not told apart.
$own = @('wopisvc.exe', 'lokworker.exe', 'entropyd.exe', 'systime.ico', 'COPYING.LESSER.txt',
         'COPYING.entropyd.txt', 'WopiFarm.psm1', 'WopiFarm.psd1')
$languageProps = Join-Path $PSScriptRoot '..\projects\languages.props'
$languages = 0
if (Test-Path -LiteralPath $languageProps) {
    $languages = @(([xml](Get-Content -LiteralPath $languageProps -Raw)).Project.ItemGroup.WopiLanguage).Count
} else {
    Write-Problem ('Test-SetupPackage: ' + $languageProps + ' is missing: the language DLLs are not counted')
}
$dlls = 0
$foreign = @()
Write-Host '  Files (name, version, bytes):'
foreach ($row in $files) {
    # the File table has "short name|long name" where the two differ; the
    # long one is the name the file is installed under
    $name = $row[0]
    $bar = $name.IndexOf('|')
    if ($bar -ge 0) { $name = $name.Substring($bar + 1) }
    Write-Host ('    ' + $name + '  ' + $row[1] + '  ' + $row[2])
    # -notcontains compares without regard to case, as Windows does with names
    if ($name -eq 'wopiui.dll') { $dlls++ }
    elseif ($own -notcontains $name) { $foreign += $name }
}

# --- what the package must carry
if ($ExpectVersion -ne '' -and $version -ne $ExpectVersion) {
    throw ('Test-SetupPackage: the package has ProductVersion "' + $version + '", the build stamped "' +
           $ExpectVersion + '"')
}
if ($ExpectProductCode -ne '' -and $code -ne $ExpectProductCode) {
    throw ('Test-SetupPackage: the package has ProductCode ' + $code + ', the build stamped ' + $ExpectProductCode)
}
if ($foreign.Count -gt 0) {
    throw ('Test-SetupPackage: the package installs files that are not part of this product: ' +
           ($foreign -join ', ') + '. installer\wix\Product.wxs names the files of the package; DLLs of ' +
           'Windows are not among them')
}
if ($dlls -ne $languages) {
    throw ('Test-SetupPackage: the package has ' + $dlls + ' language DLLs, projects\languages.props names ' +
           $languages + ' languages')
}
if ($files.Count -ne $own.Count + $languages) {
    Write-Problem ('Test-SetupPackage: the package has ' + $files.Count + ' files, the product has ' +
                   ($own.Count + $languages))
}

# --- what the WiX toolset wrote
# The value 2 in Attributes (msidbUpgradeAttributesOnlyDetect): the row only
# reports a product - that is the "a newer version is installed" row. A row
# without it names the versions this package removes.
$removes = 0
foreach ($row in $upgrade) {
    if ((([int]($row[3])) -band 2) -ne 0) { continue }
    $removes++
    # An empty lower limit, or one of zeros, means every lower version.
    if ($row[1] -ne '' -and $row[1] -notmatch '\A0+(\.0+)*\z') {
        Write-Problem ('Test-SetupPackage: installed versions below ' + $row[1] + ' are not replaced by this package ' +
                       '(VersionMin of the Upgrade table); it installs beside them')
    }
}
if ($removes -eq 0) {
    Write-Problem 'Test-SetupPackage: no row of the Upgrade table removes an installed version - this package does not upgrade'
}
if (-not $sequence.ContainsKey('RemoveExistingProducts')) {
    Write-Problem 'Test-SetupPackage: the package has no RemoveExistingProducts action - an installed version stays'
}
Write-Host 'Test-SetupPackage: done'
exit 0
