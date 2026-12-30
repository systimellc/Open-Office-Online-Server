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

# sign_stubs.ps1 - what tools\Sign-WopiFiles.ps1 asks of Windows, answered
# for sign_test.py
#
# sign_test.py has the script read this file after its own functions, so
# that the five below replace the script's of the same name (the last is
# PowerShell's own):
#
#   Find-Certificate          the certificate store: a certificate that is
#                             valid today, with its key - or none, if the
#                             test says so (SIGN_TEST_NOCERT)
#   Get-SigningCertificates   the list for the message when it is not there
#   Find-SignTool             the stand-in, sign_tool.py (SIGN_TEST_TOOL)
#   Get-SignatureState        a file is signed if <file>.sig is there:
#                             sign_tool.py writes it
#   Start-Sleep               the wait between two runs of signtool: none

function Find-Certificate([string]$Hash) {
    if ($env:SIGN_TEST_NOCERT -eq '1') { return $null }
    $certificate = [pscustomobject]@{ Thumbprint = '7A6751A35E044819379FA065546B357A30056CD5'; Subject = 'CN=Test';
                                      NotBefore = (Get-Date).AddDays(-1); NotAfter = (Get-Date).AddDays(1) }
    return @{ Certificate = $certificate; HasKey = $true; Machine = $false }
}

function Get-SigningCertificates {
    return 'none'
}

function Find-SignTool {
    return [string]$env:SIGN_TEST_TOOL
}

function Get-SignatureState([string]$File, [string]$Hash) {
    if (Test-Path -LiteralPath ($File + '.sig') -PathType Leaf) { return @{ State = 'signed'; Remark = '' } }
    return @{ State = 'not signed'; Remark = '' }
}

function Start-Sleep {
}
