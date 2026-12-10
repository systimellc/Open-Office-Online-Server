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

# Sign-WopiFiles.ps1 - signs the programs and the setup package, with a
# timestamp, or checks that they are signed
#
# Called by the build itself, so that nothing unsigned leaves it:
#
#   projects\common.props             target WopiSign: wopisvc.exe,
#                                     lokworker.exe and every language DLL
#                                     (lang\<tag>\wopiui.dll), each when
#                                     its project has been built
#   installer\wix\WopiServerSetupWix.wixproj
#                                     target WopiPowerShellModule: the
#                                     PowerShell module of the farm
#                                     (WopiFarm.psm1, WopiFarm.psd1), the
#                                     copies the package packs;
#                                     target CopyMsiToWrapper: the package -
#                                     which by then contains the signed
#                                     programs and module - before the
#                                     wizard embeds it
#   installer\wrapper\wopisetup.vcxproj
#                                     target WopiSign: the wizard
#   azure-pipelines.yml               -Verify on what a run publishes, and
#                                     on the programs inside the package
#
#   -Path           the files (.exe, .dll, .msi; .psm1, .psd1, .ps1 - signtool
#                   signs PowerShell files through the PowerShell SIP of
#                   Windows, Get-AuthenticodeSignature checks them as it
#                   checks programs)
#   -Configuration  the configuration being built; decides whether to sign
#                   when WOPI_SIGN says nothing
#   -Verify         do not sign: check
#   -Package        with -Verify: a setup package to unpack, so that the
#                   programs and the PowerShell module inside it are checked
#                   as well
#
# What is signed with, and what can be set from outside. The settings are
# environment variables because those reach the C projects, the WiX
# project and the pipeline alike.
#
#   the certificate   $DefaultThumbprint below: the SHA-1 hash (thumbprint)
#                     of the code-signing certificate. A renewed certificate
#                     has a new hash - change it here. WOPI_SIGN_THUMBPRINT
#                     overrides it for one machine or one pipeline.
#                     The certificate is looked for, with its private key,
#                     in the personal store of the account that builds and
#                     then in that of the computer.
#   the timestamp     $DefaultTimestampUrls below: RFC 3161 servers, tried
#                     in turn. WOPI_SIGN_TIMESTAMP overrides them (several
#                     separated by ';'). Every signature gets a timestamp:
#                     without one it stops counting on the day the
#                     certificate expires, with one it stays valid for what
#                     was signed before that day. There is no switch for
#                     signing without - a build that reaches no timestamp
#                     server fails. The machine that builds therefore needs
#                     HTTP access to one of the servers, and signtool asks
#                     them directly: it does not use the proxy set for the
#                     user (the machine's WinHTTP proxy is what is reported
#                     to work, "netsh winhttp set proxy").
#   WOPI_SIGN         required  sign; the build fails if that is not possible
#                     auto      sign if the certificate is on this machine;
#                               warn and go on if it is not
#                     off       do not sign
#                     Without it: auto for a Release build, off for any
#                     other. The pipeline sets "required".
#   WOPI_SIGNTOOL     signtool.exe, if it is not found by itself (the PATH,
#                     then the newest installed Windows SDK)
#
# SHA-256 for the digest of the file and for the timestamp. A file that
# already carries a timestamped signature of this certificate is left
# alone, so the step costs a moment when a project is built again without
# changes, and a signed file is never signed a second time.
#
# Like the other scripts here this one cannot be run where the test suite
# runs. test\check_stamp.py reads it as text, and checks that the projects
# and the pipeline call it.
param([string[]]$Path = @(),
      [string]$Configuration = 'Release',
      [string]$Package = '',
      [switch]$Verify)

$DefaultThumbprint = 'A790CA740DE82C5289C677CCB2040489CCBD63CB'
$DefaultTimestampUrls = @('http://timestamp.digicert.com', 'http://timestamp.sectigo.com')
# shown by Windows as the name of the program when the package asks for
# elevation; without it the prompt shows the name of a temporary file
$Description = 'Open Office Online Server'

# Not 'Stop': Windows PowerShell 5.1 turns every stderr line of a native
# program into an error record, and with 'Stop' the first line signtool
# writes there would end the script without an explanation. Failures are
# detected explicitly below.
$ErrorActionPreference = 'Continue'

function Write-Line([string]$Text) {
    Write-Host ('Sign-WopiFiles: ' + $Text)
}

# The name of a file in the report: its own name, and for a language DLL
# its folder too - the 42 of them are all wopiui.dll, the folder (de-DE,
# fr-FR, ...) is what tells them apart (lang\<tag>\wopiui.dll).
function Get-ShownName([string]$File) {
    $leaf = Split-Path -Leaf $File
    if ($leaf -eq 'wopiui.dll') {
        return ('lang\' + (Split-Path -Leaf (Split-Path -Parent $File)) + '\' + $leaf)
    }
    return $leaf
}

# $Kind is 'error' or 'warning'. The first line has MSBuild's canonical
# form, so Visual Studio lists it under Errors or Warnings instead of
# showing only "exited with code 1"; the second puts it into the summary of
# a pipeline run.
function Write-Problem([string]$Kind, [string]$Text) {
    Write-Host ('Sign-WopiFiles : ' + $Kind + ' WOPISIGN: ' + $Text)
    if ($env:TF_BUILD) { Write-Host ('##vso[task.logissue type=' + $Kind + ']Sign-WopiFiles: ' + $Text) }
}

# signtool.exe, or '' if there is none. A C project is built with the
# Windows SDK on the PATH; the WiX project and the pipeline's own steps run
# without it - hence the search.
function Find-SignTool {
    $given = [string]$env:WOPI_SIGNTOOL
    if ($given -ne '') {
        if (Test-Path -LiteralPath $given -PathType Leaf) { return $given }
        return ''
    }
    $onPath = @(Get-Command -Name 'signtool.exe' -CommandType Application -ErrorAction SilentlyContinue)
    if ($onPath.Count -gt 0) { return [string]$onPath[0].Path }
    $roots = @()
    foreach ($key in @('HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots',
                       'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots')) {
        $kits = Get-ItemProperty -LiteralPath $key -Name 'KitsRoot10' -ErrorAction SilentlyContinue
        if ($null -ne $kits -and [string]$kits.KitsRoot10 -ne '') { $roots += [string]$kits.KitsRoot10 }
    }
    foreach ($programs in @([string]${env:ProgramFiles(x86)}, [string]$env:ProgramFiles)) {
        if ($programs -ne '') { $roots += (Join-Path $programs 'Windows Kits\10') }
    }
    foreach ($root in $roots) {
        $bin = Join-Path $root 'bin'
        if (-not (Test-Path -LiteralPath $bin -PathType Container)) { continue }
        # bin\<SDK version>\x64, the newest SDK first; then bin\x64, where
        # the first Windows 10 SDKs put their tools
        $folders = @(Get-ChildItem -LiteralPath $bin -Directory -ErrorAction SilentlyContinue |
                     Where-Object { $_.Name -match '\A[0-9]+(\.[0-9]+){1,3}\z' } |
                     Sort-Object -Property @{ Expression = { [version]$_.Name } } -Descending |
                     ForEach-Object { $_.FullName })
        $folders += $bin
        foreach ($folder in $folders) {
            foreach ($arch in @('x64', 'x86')) {
                $candidate = Join-Path $folder ($arch + '\signtool.exe')
                if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
            }
        }
    }
    return ''
}

# The certificate with this hash: in the personal store of the account that
# builds, then in that of the computer; one that has its private key is
# preferred. $null, or the certificate, whether it has the key, and whether
# signtool has to be pointed at the computer's store (/sm).
function Find-Certificate([string]$Hash) {
    $withoutKey = $null
    foreach ($location in @('CurrentUser', 'LocalMachine')) {
        $all = @()
        try {
            $all = @(Get-ChildItem -LiteralPath ('Cert:\' + $location + '\My') -ErrorAction Stop |
                     Where-Object { [string]$_.Thumbprint -eq $Hash })
        } catch {
            $all = @()
        }
        foreach ($one in $all) {
            $entry = @{ Certificate = $one; HasKey = [bool]$one.HasPrivateKey; Machine = ($location -eq 'LocalMachine') }
            if ($entry.HasKey) { return $entry }
            if ($null -eq $withoutKey) { $withoutKey = $entry }
        }
    }
    return $withoutKey
}

# What can be said of a file's signature. State is 'signed' only for a
# signature of the wanted certificate that covers the file as it is and
# carries a timestamp; otherwise it says what is wrong. Remark, with
# 'signed': why this computer does not call the signature valid, if it does
# not - usually a root certificate it lacks, which says nothing against the
# signature.
function Get-SignatureState([string]$File, [string]$Hash) {
    $signature = $null
    try {
        $signature = Get-AuthenticodeSignature -LiteralPath $File -ErrorAction Stop
    } catch {
        return @{ State = ('not examined: ' + $_.Exception.Message); Remark = '' }
    }
    if ($null -eq $signature -or $null -eq $signature.SignerCertificate) {
        return @{ State = 'not signed'; Remark = '' }
    }
    $status = [string]$signature.Status
    if ($status -eq 'HashMismatch') {
        return @{ State = 'changed after it was signed'; Remark = '' }
    }
    if ([string]$signature.SignerCertificate.Thumbprint -ne $Hash) {
        return @{ State = ('signed with another certificate (' + $signature.SignerCertificate.Thumbprint + ')'); Remark = '' }
    }
    if ($null -eq $signature.TimeStamperCertificate) {
        return @{ State = 'signed without a timestamp'; Remark = '' }
    }
    $remark = ''
    if ($status -ne 'Valid') { $remark = [string]$signature.StatusMessage }
    return @{ State = 'signed'; Remark = $remark }
}

# Signs one file. '' if it then carries the signature and the timestamp,
# otherwise what went wrong. Each timestamp server is tried twice: they are
# public services and now and then one does not answer.
function Invoke-Signing([string]$Tool, [string]$File, [string]$Hash, [bool]$Machine, [string[]]$Urls, [string]$Text) {
    $said = 'no timestamp server to ask'
    foreach ($url in $Urls) {
        foreach ($attempt in @(1, 2)) {
            $arguments = @('sign', '/sha1', $Hash, '/s', 'My')
            if ($Machine) { $arguments += '/sm' }
            # /td after /tr: given the other way round, signtool asks the
            # server for a SHA-1 timestamp
            $arguments += @('/fd', 'SHA256', '/tr', $url, '/td', 'SHA256', '/d', $Text, $File)
            $raw = & $Tool @arguments 2>&1
            $code = $LASTEXITCODE
            if ($code -eq 0) {
                # signtool's word is not taken for it: the file is looked at
                $after = Get-SignatureState $File $Hash
                if ($after.State -eq 'signed') { return '' }
                $said = 'signtool reported success, but the file is ' + $after.State
            } else {
                $lines = @($raw | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ -ne '' })
                $said = ($lines -join ' / ') + ' (signtool exit code ' + $code + ', attempt ' + $attempt +
                        ' with the timestamp server ' + $url + ')'
            }
            Start-Sleep -Seconds 3
        }
    }
    return $said
}

# The files of a setup package, written into a new directory by an
# administrative installation - Windows Installer unpacks the package and
# installs nothing. The directory, or '' if that did not work.
function Expand-Package([string]$Msi) {
    $target = Join-Path ([System.IO.Path]::GetTempPath()) ('wopi-sign-' + [guid]::NewGuid().ToString('N'))
    $arguments = '/a "' + $Msi + '" /qn TARGETDIR="' + $target + '"'
    $process = $null
    try {
        $process = Start-Process -FilePath 'msiexec.exe' -ArgumentList $arguments -Wait -PassThru -ErrorAction Stop
    } catch {
        $process = $null
    }
    if ($null -eq $process -or $process.ExitCode -ne 0) {
        if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction SilentlyContinue }
        return ''
    }
    return $target
}

# ---- settings -------------------------------------------------------------
$mode = ([string]$env:WOPI_SIGN).Trim().ToLowerInvariant()
$why = 'WOPI_SIGN is off'
if ($mode -eq '') {
    if ($Configuration -eq 'Release') {
        $mode = 'auto'
    } else {
        $mode = 'off'
        $why = 'a ' + $Configuration + ' build; WOPI_SIGN=required signs it as well'
    }
}
if (@('required', 'auto', 'off') -notcontains $mode) {
    Write-Problem 'error' ('WOPI_SIGN is "' + $env:WOPI_SIGN + '"; it must be required, auto or off')
    exit 1
}
if ($mode -eq 'off') {
    Write-Line ('nothing signed or checked (' + $why + ')')
    exit 0
}
$severity = 'warning'
if ($mode -eq 'required') { $severity = 'error' }

$thumbprint = [string]$env:WOPI_SIGN_THUMBPRINT
if ($thumbprint.Trim() -eq '') { $thumbprint = $DefaultThumbprint }
# Copied from the certificate dialog of Windows, a hash comes with blanks
# and sometimes with an invisible character in front: only the hex digits
# count.
$thumbprint = ($thumbprint -replace '[^0-9A-Fa-f]', '').ToUpperInvariant()
if ($thumbprint.Length -ne 40) {
    Write-Problem 'error' 'the hash of the signing certificate must be 40 hex digits (WOPI_SIGN_THUMBPRINT, or $DefaultThumbprint in tools\Sign-WopiFiles.ps1)'
    exit 1
}

$urls = @(([string]$env:WOPI_SIGN_TIMESTAMP) -split '[;,\s]+' | Where-Object { $_ -ne '' })
if ($urls.Count -eq 0) { $urls = $DefaultTimestampUrls }
foreach ($url in $urls) {
    if ($url -notmatch '\Ahttps?://') {
        Write-Problem 'error' ('"' + $url + '" is not the address of a timestamp server (WOPI_SIGN_TIMESTAMP)')
        exit 1
    }
}

$files = @()
foreach ($item in $Path) {
    if ([string]$item -eq '') { continue }
    if (-not (Test-Path -LiteralPath $item -PathType Leaf)) {
        Write-Problem 'error' ('no such file: ' + $item)
        exit 1
    }
    $files += (Resolve-Path -LiteralPath $item).Path
}

# ---- checking -------------------------------------------------------------
if ($Verify) {
    $unpacked = ''
    if ($Package -ne '') {
        if (-not (Test-Path -LiteralPath $Package -PathType Leaf)) {
            Write-Problem 'error' ('no such file: ' + $Package)
            exit 1
        }
        $unpacked = Expand-Package ((Resolve-Path -LiteralPath $Package).Path)
        if ($unpacked -eq '') {
            # not a finding about the signatures: say so and go on
            Write-Problem 'warning' ('could not unpack ' + $Package + ' to look at the programs inside it (msiexec /a)')
        } else {
            # the programs, the language DLLs and the PowerShell module: a
            # module that is not signed does not load where the execution
            # policy is AllSigned
            $inside = @(Get-ChildItem -LiteralPath $unpacked -Recurse -File |
                        Where-Object { @('.exe', '.dll', '.psm1', '.psd1', '.ps1') -contains $_.Extension.ToLowerInvariant() } |
                        ForEach-Object { $_.FullName })
            if ($inside.Count -eq 0) {
                Write-Problem 'warning' ('found no program inside ' + $Package)
            }
            $files += $inside
        }
    }
    $bad = 0
    foreach ($file in $files) {
        $shown = $file
        if ($unpacked -ne '' -and $file.StartsWith($unpacked)) {
            # the folder below the package's root too: the language DLLs
            # all have one name, their folder says which language it is
            $shown = 'inside the package: ' + $file.Substring($unpacked.Length).TrimStart('\')
        }
        $state = Get-SignatureState $file $thumbprint
        if ($state.State -eq 'signed') {
            Write-Line ($shown + ': signed with ' + $thumbprint + ', timestamped')
            if ($state.Remark -ne '') {
                Write-Line ('  (this computer does not call the signature valid: ' + $state.Remark + ')')
            }
        } else {
            $bad++
            Write-Problem $severity ($shown + ' is ' + $state.State)
        }
    }
    if ($unpacked -ne '') { Remove-Item -LiteralPath $unpacked -Recurse -Force -ErrorAction SilentlyContinue }
    if ($files.Count -eq 0) { Write-Problem $severity 'nothing to check' }
    if (($bad -gt 0 -or $files.Count -eq 0) -and $mode -eq 'required') { exit 1 }
    exit 0
}

# ---- signing --------------------------------------------------------------
if ($files.Count -eq 0) {
    Write-Problem 'error' 'no file to sign (-Path)'
    exit 1
}

# what is signed already needs neither the certificate nor a server
$todo = @()
foreach ($file in $files) {
    $state = Get-SignatureState $file $thumbprint
    if ($state.State -eq 'signed') {
        Write-Line ((Get-ShownName $file) + ': already signed and timestamped')
    } else {
        $todo += $file
    }
}
if ($todo.Count -eq 0) { exit 0 }

$certificate = Find-Certificate $thumbprint
$missing = ''
if ($null -eq $certificate) {
    $missing = 'the code-signing certificate ' + $thumbprint + ' is neither in the personal certificate store of ' +
               [Environment]::UserDomainName + '\' + [Environment]::UserName + ' nor in that of this computer'
} elseif (-not $certificate.HasKey) {
    $missing = 'the code-signing certificate ' + $thumbprint + ' is on this machine without its private key'
}
if ($missing -ne '') {
    if ($mode -eq 'required') {
        Write-Problem 'error' ('cannot sign: ' + $missing)
        exit 1
    }
    Write-Problem 'warning' ('not signed: ' + $missing + '. Set WOPI_SIGN=off to build without signing and without ' +
                             'this warning, WOPI_SIGN=required to make it an error.')
    exit 0
}
# The certificate is here: from now on everything that keeps the files from
# being signed is an error, in either mode.
$now = Get-Date
if ($certificate.Certificate.NotAfter -lt $now -or $certificate.Certificate.NotBefore -gt $now) {
    Write-Problem 'error' ('cannot sign: the certificate ' + $thumbprint + ' is valid from ' +
                           $certificate.Certificate.NotBefore.ToString('yyyy-MM-dd') + ' to ' +
                           $certificate.Certificate.NotAfter.ToString('yyyy-MM-dd') +
                           '. The hash of its successor goes into tools\Sign-WopiFiles.ps1.')
    exit 1
}
$tool = Find-SignTool
if ($tool -eq '') {
    Write-Problem 'error' ('cannot sign: signtool.exe not found. It is part of the Windows SDK, which comes with the ' +
                           'C++ workload of Visual Studio; WOPI_SIGNTOOL can name it.')
    exit 1
}

$failed = 0
foreach ($file in $todo) {
    $said = Invoke-Signing $tool $file $thumbprint $certificate.Machine $urls $Description
    if ($said -eq '') {
        Write-Line ((Get-ShownName $file) + ': signed with "' + $certificate.Certificate.Subject + '" (' + $thumbprint +
                    '), timestamped')
    } else {
        $failed++
        Write-Problem 'error' ('could not sign ' + $file + ': ' + $said)
    }
}
if ($failed -gt 0) { exit 1 }
exit 0
