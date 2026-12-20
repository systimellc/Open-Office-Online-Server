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

# Test-SelfSignedRoot.ps1 - does Windows refuse a certificate that the key
# of setup's own certificate has signed?
#
# An installation that was given no certificate makes one for itself and
# puts it among the computer's trusted roots (src\win\setup.c; README, "The
# self-signed certificate"). What bounds that entry is the certificate
# itself: basic constraints say it is no authority, its key usage has no
# certificate signing, and its only extended usage is server
# authentication. So its key vouches for the names in it and for nothing
# else - also in the hands of a compromised service, which may use the key.
# OpenSSL 3 refuses a certificate signed with it; whether Windows' chain
# building does the same (CERT_TRUST_INVALID_BASIC_CONSTRAINTS, or
# CERT_TRUST_IS_NOT_VALID_FOR_USAGE) had not been tried (security review of
# 2026-12-20, finding 4). This script tries it on the server:
#
#   1. finds setup's certificate: in LocalMachine\My, issued by itself,
#      also in LocalMachine\Root, with a key whose name begins
#      "Open Office Online Server TLS " - the newest, or the one -Thumbprint
#      names;
#   2. checks that Windows trusts it for itself (otherwise the test below
#      says nothing);
#   3. signs a certificate for another name (leaf.invalid, one day, server
#      authentication) with its key, into CurrentUser\My;
#   4. builds that certificate's chain for server authentication, without
#      revocation checks, and reports what Windows says;
#   5. deletes the test certificate and its key again, whatever happened.
#
# Run it as an administrator (the key's access list lets in SYSTEM,
# Administrators and the service, see docs\SECURITY.md, "The service"):
#
#   powershell -ExecutionPolicy Bypass -File tools\Test-SelfSignedRoot.ps1
#   powershell -ExecutionPolicy Bypass -File tools\Test-SelfSignedRoot.ps1 -Thumbprint <hex>
#
# Exit code: 0 Windows refused the test certificate because the issuer is
# no authority or may not sign certificates - as intended; 1 Windows
# trusted it - the key could vouch for any name on this server (report
# this); 2 no certificate of setup's was found, or Windows does not trust
# it; 3 inconclusive: the test certificate could not be made, or was
# refused for another reason (the output says which). Nothing is changed
# on the server: the only certificate it makes is deleted before it ends.

param([string]$Thumbprint)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$KeyPrefix = 'Open Office Online Server TLS '
$ServerAuth = '1.3.6.1.5.5.7.3.1'

# the name of a certificate's CNG key, or '' (no key, not CNG, no access)
function Get-KeyName([System.Security.Cryptography.X509Certificates.X509Certificate2]$Cert) {
    try {
        $k = [System.Security.Cryptography.X509Certificates.RSACertificateExtensions]::GetRSAPrivateKey($Cert)
        if ($k -is [System.Security.Cryptography.RSACng]) { return $k.Key.KeyName }
    } catch { }
    return ''
}

# a chain for server authentication, without revocation checks: whether it
# was built, and the reasons Windows gives
function Test-Chain([System.Security.Cryptography.X509Certificates.X509Certificate2]$Cert) {
    $chain = New-Object System.Security.Cryptography.X509Certificates.X509Chain
    $chain.ChainPolicy.RevocationMode = [System.Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
    [void]$chain.ChainPolicy.ApplicationPolicy.Add((New-Object System.Security.Cryptography.Oid $ServerAuth))
    $built = $chain.Build($Cert)
    $why = @($chain.ChainStatus | ForEach-Object { $_.Status.ToString() })
    $chain.Reset()
    return @{ Built = $built; Status = $why }
}

# 1. setup's certificate
if ($Thumbprint) {
    $own = Get-Item -LiteralPath ('Cert:\LocalMachine\My\' + $Thumbprint) -ErrorAction SilentlyContinue
} else {
    $own = Get-ChildItem -LiteralPath 'Cert:\LocalMachine\My' |
        Where-Object { $_.Subject -eq $_.Issuer -and $_.HasPrivateKey -and
                       (Test-Path -LiteralPath ('Cert:\LocalMachine\Root\' + $_.Thumbprint)) -and
                       (Get-KeyName $_).StartsWith($KeyPrefix) } |
        Sort-Object NotBefore -Descending | Select-Object -First 1
}
if (-not $own) {
    Write-Host "No certificate of setup's found: none in LocalMachine\My that is issued by itself, is in"
    Write-Host "LocalMachine\Root as well, and has a key named '$KeyPrefix...'. Was the server given a"
    Write-Host 'certificate of its own? Then there is nothing to test.'
    exit 2
}
Write-Host ('Setup''s certificate: ' + $own.Subject + ', thumbprint ' + $own.Thumbprint + ', key ' + (Get-KeyName $own))

# 2. trusted for itself
$self = Test-Chain $own
if (-not $self.Built) {
    Write-Host ('Windows does not trust it for its own names (' + ($self.Status -join ', ') + '): the test says nothing.')
    exit 2
}
Write-Host 'Windows trusts it for its own names.'

# 3. a certificate for another name, signed with its key
$leaf = $null
$code = 3
try {
    $leaf = New-SelfSignedCertificate -Subject 'CN=leaf.invalid' -DnsName 'leaf.invalid' -Signer $own `
        -CertStoreLocation 'Cert:\CurrentUser\My' -KeyAlgorithm RSA -KeyLength 2048 `
        -NotAfter (Get-Date).AddDays(1) -TextExtension @('2.5.29.37={text}' + $ServerAuth)
} catch {
    Write-Host ('INCONCLUSIVE: no test certificate could be signed with its key: ' + $_.Exception.Message)
    exit 3
}
try {
    # 4. what Windows says
    $r = Test-Chain $leaf
    $reasons = $r.Status -join ', '
    if ($r.Built) {
        Write-Host 'FAIL: Windows trusts a certificate for leaf.invalid signed with the key of setup''s certificate.'
        Write-Host 'Whoever can use that key could make certificates this server trusts for any name.'
        $code = 1
    } elseif ($reasons -match 'InvalidBasicConstraints|NotValidForUsage') {
        Write-Host ('PASS: Windows refuses a certificate signed with its key (' + $reasons + ').')
        $code = 0
    } else {
        Write-Host ('INCONCLUSIVE: Windows refuses the test certificate, but for another reason (' + $reasons + ').')
        $code = 3
    }
} finally {
    # 5. the test certificate and its key go again
    Remove-Item -LiteralPath ('Cert:\CurrentUser\My\' + $leaf.Thumbprint) -DeleteKey -ErrorAction SilentlyContinue
}
exit $code
