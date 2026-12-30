# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only

# Sign-WopiFiles.ps1 - signs the programs and the setup package, with a
# timestamp, or checks that they are signed
#
# It lives in the base library (base\tools in the WOPI server's tree), so
# that Base.sln signs what it builds the same way WopiServer.sln does.
# Called by the build itself, so that nothing unsigned leaves it - paths
# from the root of the WOPI server's tree:
#
#   base\projects\common.props        target WopiSign: every program of
#                                     the base library (entropyd.exe),
#                                     when Base.sln builds it
#   installer\wix\WopiServerSetupWix.wixproj
#                                     target WopiSignPacked: everything
#                                     the package packs, in one call -
#                                     wopisvc.exe, lokworker.exe,
#                                     entropyd.exe, every language DLL
#                                     (lang\<tag>\wopiui.dll) and the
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
# That is three calls for a Release build of the server, and a call is
# one signtool process for all its files. The number matters where the
# key of the certificate is on a USB token: Windows keeps the PIN of such
# a key for the process that gave it and no longer, so every signtool
# process asks for it. Up to build 1.0.1940 every program was signed by
# its own project, in a call of its own - 49 calls, and 49 times the PIN.
# The three that are left cannot become fewer: the package holds the
# signed programs, and the wizard the signed package.
#
#   -Path           the files (.exe, .dll, .msi; .psm1, .psd1, .ps1 - signtool
#                   signs PowerShell files through the PowerShell SIP of
#                   Windows, Get-AuthenticodeSignature checks them as it
#                   checks programs)
#   -PathList       a text file that names more files, one path to a line
#                   (UTF-8): for a caller with more files than a command
#                   line should carry - the package's project has 47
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
#   the certificate   $DefaultCertificateHash below: the SHA-256 hash of
#                     the code-signing certificate - of its DER encoding, what
#                     a certificate viewer calls its SHA-256 fingerprint. Not
#                     the "Thumbprint" of the certificate dialog of Windows:
#                     that is its SHA-1 hash. A renewed certificate has a new
#                     hash - change it here. WOPI_SIGN_THUMBPRINT overrides
#                     it for one machine or one pipeline, with the SHA-256
#                     hash as well. The certificate is looked for, with its
#                     private key, in the personal store of the account that
#                     builds and then in that of the computer. To see the
#                     SHA-256 hashes of the certificates there:
#                       Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My |
#                         ForEach-Object { [BitConverter]::ToString(
#                           [Security.Cryptography.SHA256]::Create().ComputeHash($_.RawData)) -replace '-', '' }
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
#                               warn and go on if it is not - the warning
#                               lists the code-signing certificates that
#                               are there, with their SHA-256 hashes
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
# signtool, the certificate store and Get-AuthenticodeSignature are not
# where the test suite runs. What the script does with them is run there
# all the same, where PowerShell 7 is installed: test\sign_test.py of this
# tree puts a stand-in in the place of each - the files given to signtool
# and the number of its runs, the further runs, a key that cannot be used.
# The WOPI server's test\check_stamp.py reads the script as text, and
# checks that the projects and the pipeline call it, and how often.
param([string[]]$Path = @(),
      [string]$PathList = '',
      [string]$Configuration = 'Release',
      [string]$Package = '',
      [switch]$Verify)

$DefaultCertificateHash = '959FC2B0E627CE84011B30BBCC10C003781112BD16A3F312CA2FBC676FC3E26C'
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

# The SHA-256 hash of a certificate, as 64 hex digits in capitals: the hash
# of its DER encoding (RawData), the same bytes a certificate viewer hashes
# for its SHA-256 fingerprint. Computed here rather than asked of .NET
# (GetCertHashString with an algorithm): the .NET Framework under Windows
# PowerShell 5.1 has that only from version 4.8 on, and the hash of the
# bytes is the same everywhere.
function Get-CertificateHash($Certificate) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $digest = $sha.ComputeHash($Certificate.RawData)
    } finally {
        $sha.Dispose()
    }
    return ([System.BitConverter]::ToString($digest) -replace '-', '')
}

# The certificate with this SHA-256 hash: in the personal store of the
# account that builds, then in that of the computer; one that has its
# private key is preferred. $null, or the certificate, whether it has the
# key, and whether signtool has to be pointed at the computer's store (/sm).
function Find-Certificate([string]$Hash) {
    $withoutKey = $null
    foreach ($location in @('CurrentUser', 'LocalMachine')) {
        $all = @()
        try {
            $all = @(Get-ChildItem -LiteralPath ('Cert:\' + $location + '\My') -ErrorAction Stop |
                     Where-Object { (Get-CertificateHash $_) -eq $Hash })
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

# The code-signing certificates that could sign here - with the code
# signing usage and their private key, in either store - as a text for the
# message when the wanted one is not among them. A Release build without
# WOPI_SIGN only warns then, and the programs come out unsigned; the
# message has to say what to put right. The likely causes all show in this
# list: a hash copied from the wrong place (the SHA-1 thumbprint, the
# SHA-256 of a .cer file in Base64 rather than of the certificate's DER
# bytes, the hash of the certificate before a renewal) is the hash of a
# certificate listed here; a certificate on a token that is not plugged
# in, or in the store of another account, is not listed at all.
function Get-SigningCertificates {
    $found = @()
    foreach ($location in @('CurrentUser', 'LocalMachine')) {
        $all = @()
        try {
            $all = @(Get-ChildItem -Path ('Cert:\' + $location + '\My') -CodeSigningCert -ErrorAction Stop)
        } catch {
            $all = @()
        }
        foreach ($one in $all) {
            $found += ('"' + $one.Subject + '" in ' + $location + '\My, SHA-256 ' + (Get-CertificateHash $one) +
                       ', valid to ' + $one.NotAfter.ToString('yyyy-MM-dd'))
        }
    }
    if ($found.Count -eq 0) { return 'none' }
    return ($found -join '; ')
}

# What can be said of a file's signature. State is 'signed' only for a
# signature of the wanted certificate - its SHA-256 hash is $Hash - that
# covers the file as it is and carries a timestamp; otherwise it says what
# is wrong. Remark, with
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
    $signer = Get-CertificateHash $signature.SignerCertificate
    if ($signer -ne $Hash) {
        return @{ State = ('signed with another certificate (SHA-256 ' + $signer + ')'); Remark = '' }
    }
    if ($null -eq $signature.TimeStamperCertificate) {
        return @{ State = 'signed without a timestamp'; Remark = '' }
    }
    $remark = ''
    if ($status -ne 'Valid') { $remark = [string]$signature.StatusMessage }
    return @{ State = 'signed'; Remark = $remark }
}

# Signs the files of a call. Left: the files that do not carry the
# signature and its timestamp afterwards, each with what is wrong with it
# (File, State) - none, if all went well. Said: what signtool wrote in the
# last run that left one.
#
# One signtool process signs all the files. The reason is a key on a USB
# token or a smart card: Windows keeps the PIN of such a key for the
# process that gave it, and no longer - the PIN cache of the smart card
# provider, which a program has no say in. One process for each file asks
# for the PIN for each file. A key with the PIN policy "always" is asked
# for before every signature even so; that policy is the token's, set when
# the key was made.
#
# signtool's word is not taken for it, for no file: each is looked at after
# the run, and counts as signed only if it carries the signature of the
# certificate with the SHA-256 hash $Hash and a timestamp. What does not is
# given to the next run; a file that is signed is not signed a second time.
# A run is a new process: on a token each run asks for the PIN again.
#
# The timestamp servers are asked in turn, and each of them twice: they are
# public services and now and then one does not answer. In turn, not one
# server twice before the next: a run that fails because its server is down
# has cost a PIN and that server's timeout for every file, and the next run
# is better spent on another server.
#
# Key: the private key could not be used - it is on a USB token or a smart
# card, and the token is not plugged in, or the prompt for its PIN was
# cancelled or given a wrong PIN. signtool reports these as errors of the
# smart card subsystem (SCARD_E_..., SCARD_W_..., 0x8010xxxx), as a key
# container that is not there (NTE_BAD_KEYSET, 0x80090016: the token's
# key with the token pulled out) or as a cancelled operation (0x800704C7),
# by number in any language of Windows.
# Asking again cures none of them: every run would ask for the PIN once
# more, and wrong PINs lock a token. So there is no further run. Within
# its run signtool does go on to the next file after such an error, and
# a token may ask again for each one; who cancelled the prompt because
# nothing is to be signed cancels the build, and builds with WOPI_SIGN=off.
#
# signtool picks a certificate from a store by its SHA-1 hash only (/sha1);
# it has no option for the SHA-256 hash. $Thumbprint is therefore the SHA-1
# hash of the certificate Find-Certificate found by its SHA-256 hash $Hash
# - the certificate's own, read from it, not a second setting that could
# name another one. And it is not trusted further than that: the files are
# looked at after signing, and count as signed only if their signer has the
# SHA-256 hash $Hash. A certificate in the store that shared the SHA-1 hash
# with the one wanted - a SHA-1 collision someone would have had to make
# and put there - would be found out at that point, not used.
function Invoke-Signing([string]$Tool, [string[]]$Files, [string]$Thumbprint, [string]$Hash, [bool]$Machine,
                        [string[]]$Urls, [string]$Text) {
    $left = @()
    foreach ($file in $Files) { $left += @{ File = $file; State = 'not signed' } }
    $said = 'no timestamp server to ask'
    $key = $false
    $servers = @($Urls) + @($Urls)
    $run = 0
    while ($left.Count -gt 0 -and -not $key -and $run -lt $servers.Count) {
        if ($run -gt 0) { Start-Sleep -Seconds 3 }
        $url = $servers[$run]
        $run++
        $arguments = @('sign', '/sha1', $Thumbprint, '/s', 'My')
        if ($Machine) { $arguments += '/sm' }
        # /td after /tr: given the other way round, signtool asks the
        # server for a SHA-1 timestamp
        $arguments += @('/fd', 'SHA256', '/tr', $url, '/td', 'SHA256', '/d', $Text)
        # all the files that are left, in this one process
        foreach ($entry in $left) { $arguments += $entry.File }
        $raw = & $Tool @arguments 2>&1
        $code = $LASTEXITCODE
        $still = @()
        foreach ($entry in $left) {
            $after = Get-SignatureState $entry.File $Hash
            if ($after.State -ne 'signed') { $still += @{ File = $entry.File; State = $after.State } }
        }
        $left = $still
        if ($left.Count -gt 0) {
            # All of what signtool wrote goes into the build log; the
            # message gets its first lines - with 47 files the whole is
            # a page, most of it one line repeated for each file.
            $lines = @($raw | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ -ne '' })
            foreach ($line in $lines) { Write-Line ('signtool: ' + $line) }
            $first = @($lines | Select-Object -Unique | Select-Object -First 4)
            $said = ($first -join ' / ') + ' (signtool exit code ' + $code + ', run ' + $run + ' of at most ' +
                    $servers.Count + ', with the timestamp server ' + $url + '; all it wrote is in the build log)'
            $key = (($lines -join ' ') -match '0x8010[0-9A-Fa-f]{4}|0x80090016|0x800704[Cc]7')
        }
    }
    return @{ Left = $left; Said = $said; Key = $key }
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

$certHash = [string]$env:WOPI_SIGN_THUMBPRINT
if ($certHash.Trim() -eq '') { $certHash = $DefaultCertificateHash }
# Copied from a certificate viewer, a hash comes with blanks or colons and
# sometimes with an invisible character in front: only the hex digits
# count.
$certHash = ($certHash -replace '[^0-9A-Fa-f]', '').ToUpperInvariant()
if ($certHash.Length -ne 64) {
    # 40 digits is the "Thumbprint" of the certificate dialog of Windows -
    # the SHA-1 hash, which names the certificate no more here
    $hint = ''
    if ($certHash.Length -eq 40) { $hint = '; 40 hex digits is the SHA-1 thumbprint, which is no longer used' }
    Write-Problem 'error' ('the hash of the signing certificate must be its SHA-256 hash, 64 hex digits ' +
                           '(WOPI_SIGN_THUMBPRINT, or $DefaultCertificateHash in base\tools\Sign-WopiFiles.ps1)' + $hint)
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

# The files of a list count like those of -Path. A file named twice is
# one file: signtool would sign it twice.
$named = @($Path)
if ($PathList -ne '') {
    try {
        $listed = [System.IO.File]::ReadAllLines((Resolve-Path -LiteralPath $PathList -ErrorAction Stop).Path,
                                                 [System.Text.Encoding]::UTF8)
    } catch {
        Write-Problem 'error' ('could not read the list of files ' + $PathList + ' (-PathList): ' +
                               $_.Exception.Message)
        exit 1
    }
    foreach ($line in $listed) { $named += $line.Trim() }
}
$files = @()
foreach ($item in $named) {
    if ([string]$item -eq '') { continue }
    if (-not (Test-Path -LiteralPath $item -PathType Leaf)) {
        Write-Problem 'error' ('no such file: ' + $item)
        exit 1
    }
    $full = (Resolve-Path -LiteralPath $item).Path
    if ($files -notcontains $full) { $files += $full }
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
        $state = Get-SignatureState $file $certHash
        if ($state.State -eq 'signed') {
            Write-Line ($shown + ': signed with the certificate SHA-256 ' + $certHash + ', timestamped')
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
    Write-Problem 'error' 'no file to sign (-Path, -PathList)'
    exit 1
}

# what is signed already needs neither the certificate nor a server
$todo = @()
foreach ($file in $files) {
    $state = Get-SignatureState $file $certHash
    if ($state.State -eq 'signed') {
        Write-Line ((Get-ShownName $file) + ': already signed and timestamped')
    } else {
        $todo += $file
    }
}
if ($todo.Count -eq 0) { exit 0 }

$certificate = Find-Certificate $certHash
$missing = ''
if ($null -eq $certificate) {
    $missing = 'the code-signing certificate with the SHA-256 hash ' + $certHash + ' is neither in the personal ' +
               'certificate store of ' + [Environment]::UserDomainName + '\' + [Environment]::UserName +
               ' nor in that of this computer (one on a USB token is there once the token is plugged in and ' +
               'its software has put the certificate into the personal store)'
} elseif (-not $certificate.HasKey) {
    $missing = 'the code-signing certificate with the SHA-256 hash ' + $certHash + ' is on this machine without ' +
               'its private key'
}
if ($missing -ne '') {
    $missing += ('. Code-signing certificates with their private key on this machine: ' + (Get-SigningCertificates))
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
    Write-Problem 'error' ('cannot sign: the certificate with the SHA-256 hash ' + $certHash + ' is valid from ' +
                           $certificate.Certificate.NotBefore.ToString('yyyy-MM-dd') + ' to ' +
                           $certificate.Certificate.NotAfter.ToString('yyyy-MM-dd') +
                           '. The hash of its successor goes into base\tools\Sign-WopiFiles.ps1.')
    exit 1
}
$tool = Find-SignTool
if ($tool -eq '') {
    Write-Problem 'error' ('cannot sign: signtool.exe not found. It is part of the Windows SDK, which comes with the ' +
                           'C++ workload of Visual Studio; WOPI_SIGNTOOL can name it.')
    exit 1
}

# the SHA-1 hash signtool selects the certificate by: the found
# certificate's own (Invoke-Signing says why it is the SHA-1 hash)
$selector = [string]$certificate.Certificate.Thumbprint
$result = Invoke-Signing $tool $todo $selector $certHash $certificate.Machine $urls $Description
$unsigned = @($result.Left | ForEach-Object { $_.File })
foreach ($file in $todo) {
    if ($unsigned -notcontains $file) {
        Write-Line ((Get-ShownName $file) + ': signed with "' + $certificate.Certificate.Subject + '" (SHA-256 ' +
                    $certHash + '), timestamped')
    }
}
if ($unsigned.Count -eq 0) { exit 0 }

foreach ($entry in $result.Left) {
    Write-Line ((Get-ShownName $entry.File) + ': ' + $entry.State)
}
# the files in the message: by name if they are few, by number if they
# are many - the lines above name them either way
$which = ($unsigned -join ', ')
if ($unsigned.Count -gt 3) {
    $which = [string]$unsigned.Count + ' of the ' + [string]$todo.Count +
             ' files of this call (the lines above name them)'
}
if ($result.Key) {
    # the certificate is in the store, its key on a token that cannot
    # be used now: for "auto" that is a certificate that is not here
    $missing = 'the private key of the certificate with the SHA-256 hash ' + $certHash + ' could not be ' +
               'used - is the USB token plugged in, and was its PIN given? ' + $result.Said
    if ($mode -eq 'required') {
        Write-Problem 'error' ('cannot sign ' + $which + ': ' + $missing)
        exit 1
    }
    Write-Problem 'warning' ('not signed: ' + $which + '. ' + $missing)
    exit 0
}
Write-Problem 'error' ('could not sign ' + $which + ': ' + $result.Said)
exit 1
