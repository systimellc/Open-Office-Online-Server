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

# WopiFarm.psm1 - the farm of Open Office Online Servers, from PowerShell
#
# Office Online Server has New-OfficeWebAppsFarm, New-OfficeWebAppsMachine
# and Remove-OfficeWebAppsMachine; this module has the same for a farm of
# Open Office Online Servers:
#
#   New-WopiFarm            a new farm, with this server as its only node
#   Join-WopiFarm           this server joins the farm of another server -
#                           any of its nodes: a farm has no master
#   Remove-WopiFarmMachine  this server leaves its farm, or a server that is
#                           gone for good is removed from it
#   Get-WopiFarm            the farm as a node sees it
#
# What a farm is (README, "The farm"): an OpenVMS Cluster of servers that
# share nothing, with the OpenVMS distributed lock manager on it. Nobody
# chooses votes or a master: the farm gives one vote to every server but
# one when their number is even - the number of voting servers is always
# odd - and the node with the lowest id among those that reach each other
# coordinates each state transition. Two servers are not a cluster: the
# second has no vote, and the farm stops when the first does. Three give
# failover.
#
# The cmdlets call the service's program, wopisvc.exe, as the service
# itself was installed (its path from the service's registry entry), with
# "farm create | join | leave | show"; the program does the work and says
# what happened. The cluster password never goes on a command line: it is
# given to the program on its standard input.
#
# Windows PowerShell 5.1. Run as administrator: the farm's registry key,
# which holds the sealed cluster password, is readable by the
# administrators, SYSTEM and the service only.
#
# The package installs this module signed (base\tools\Sign-WopiFiles.ps1, the
# certificate of the programs), so that it loads where the execution
# policy is AllSigned.

Set-StrictMode -Version 2.0

$script:ServiceName = 'OpenOfficeOnlineServer'

# wopisvc.exe as the service runs it: ImagePath of the service's registry
# entry, which may be quoted and may carry arguments.
function Get-WopiServiceProgram {
    $key = 'HKLM:\SYSTEM\CurrentControlSet\Services\' + $script:ServiceName
    $image = $null
    try {
        $image = [string](Get-ItemProperty -LiteralPath $key -Name ImagePath -ErrorAction Stop).ImagePath
    } catch {
        $image = $null
    }
    if (-not $image) {
        throw ('Open Office Online Server is not installed on this computer (no service ' + $script:ServiceName + ').')
    }
    $image = [Environment]::ExpandEnvironmentVariables($image.Trim())
    if ($image.StartsWith('"')) {
        $end = $image.IndexOf('"', 1)
        if ($end -gt 1) { $image = $image.Substring(1, $end - 1) }
    } else {
        $at = $image.ToLowerInvariant().IndexOf('.exe')
        if ($at -gt 0) { $image = $image.Substring(0, $at + 4) }
    }
    if (-not (Test-Path -LiteralPath $image -PathType Leaf)) {
        throw ('The program of the service is not where the service says it is: ' + $image)
    }
    return $image
}

function Assert-Administrator {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    if (-not $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'The farm cmdlets need an elevated PowerShell (Run as administrator).'
    }
}

# Runs "wopisvc.exe farm ..." and returns its exit code and its lines. The
# secret, if any, goes to the program's standard input and is cleared from
# memory as far as .NET allows.
function Invoke-WopiFarmCommand([string[]]$Arguments, [System.Security.SecureString]$Secret) {
    $exe = Get-WopiServiceProgram
    $plain = $null
    $bstr = [IntPtr]::Zero
    try {
        if ($null -ne $Secret) {
            $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($Secret)
            $plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr)
            $lines = @($plain | & $exe farm @Arguments 2>&1 | ForEach-Object { [string]$_ })
        } else {
            $lines = @(& $exe farm @Arguments 2>&1 | ForEach-Object { [string]$_ })
        }
        $code = $LASTEXITCODE
    } finally {
        if ($bstr -ne [IntPtr]::Zero) { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr) }
        $plain = $null
    }
    return @{ Code = $code; Lines = $lines }
}

# The value of a line "Key: value" in what the program said, or $null.
function Get-WopiFarmField([string[]]$Lines, [string]$Key) {
    foreach ($line in $Lines) {
        if ($line.StartsWith($Key + ': ')) { return $line.Substring($Key.Length + 2) }
    }
    return $null
}

# The lines of the program's answer that say why it failed, as one text.
function Get-WopiFarmReason([string[]]$Lines) {
    $text = ($Lines | Where-Object { $_ -ne '' }) -join ' '
    if (-not $text) { $text = 'no reason given' }
    return $text
}

<#
.SYNOPSIS
Creates a farm of Open Office Online Servers with this server as its only
node.

.DESCRIPTION
Makes this server the first node of a new farm and restarts its service as
a node. The farm gets a random cluster group number and a random cluster
password of 31 characters; every server that joins needs both
(Join-WopiFarm). The password is returned as a SecureString - kept, it can
be handed to Join-WopiFarm on the other servers as it is.

The farm's circuits listen on this server's DNS name, port 809 (the port of
Office Online Server's farm), unless -Address and -Port say otherwise; the
Windows Firewall gets a rule for the port. Votes and the coordinator are
the farm's own business: nothing to choose.

.PARAMETER Address
The name or address under which the other servers reach this one. Default:
this server's DNS name.

.PARAMETER Port
The farm's TCP port on this server. Default: 809.

.EXAMPLE
$farm = New-WopiFarm
$farm.ClusterGroupNumber
[Net.NetworkCredential]::new('', $farm.ClusterPassword).Password

.LINK
Join-WopiFarm
Remove-WopiFarmMachine
Get-WopiFarm
#>
function New-WopiFarm {
    [CmdletBinding(SupportsShouldProcess = $true)]
    param([string]$Address = '',
          [ValidateRange(1, 65535)][int]$Port = 809)
    Assert-Administrator
    if (-not $PSCmdlet.ShouldProcess($env:COMPUTERNAME, 'Create a farm of Open Office Online Servers')) { return }
    $arguments = @('create')
    if ($Address) { $arguments += ('--address=' + $Address) }
    $arguments += ('--port=' + $Port)
    $r = Invoke-WopiFarmCommand $arguments $null
    if ($r.Code -ne 0) { throw ('New-WopiFarm: ' + (Get-WopiFarmReason $r.Lines)) }
    $password = New-Object System.Security.SecureString
    foreach ($c in ([string](Get-WopiFarmField $r.Lines 'ClusterPassword')).ToCharArray()) { $password.AppendChar($c) }
    $password.MakeReadOnly()
    $result = [pscustomobject]@{
        Node               = Get-WopiFarmField $r.Lines 'Node'
        Address            = Get-WopiFarmField $r.Lines 'Address'
        ClusterGroupNumber = [int](Get-WopiFarmField $r.Lines 'ClusterGroupNumber')
        ClusterPassword    = $password
    }
    $r = $null
    Write-Verbose ('Farm created: node ' + $result.Node + ' at ' + $result.Address + ', cluster group number ' +
                   $result.ClusterGroupNumber)
    return $result
}

<#
.SYNOPSIS
Adds this server to a farm of Open Office Online Servers.

.DESCRIPTION
Asks the server MachineToJoin - any node of the farm, there is no master -
to add this server to its farm, and restarts this server's service as a
node of it. The farm gives the votes anew: with an even number of servers
the newest has none until another joins. The members must have quorum with
the new server as well as without it, or the join fails (and nothing
changes).

.PARAMETER MachineToJoin
A node of the farm: its name or address, with ":port" if its farm port is
not 809.

.PARAMETER ClusterGroupNumber
The farm's cluster group number (New-WopiFarm).

.PARAMETER ClusterPassword
The farm's cluster password (New-WopiFarm). Given to the program on its
standard input, never on a command line.

.PARAMETER Address
The name or address under which the other servers reach this one. Default:
this server's DNS name.

.PARAMETER Port
The farm's TCP port on this server. Default: 809.

.EXAMPLE
Join-WopiFarm -MachineToJoin oos1.example.com -ClusterGroupNumber 1234 -ClusterPassword (Read-Host -AsSecureString)

.LINK
New-WopiFarm
Remove-WopiFarmMachine
Get-WopiFarm
#>
function Join-WopiFarm {
    [CmdletBinding(SupportsShouldProcess = $true)]
    param([Parameter(Mandatory = $true)][string]$MachineToJoin,
          [Parameter(Mandatory = $true)][ValidateRange(1, 4095)][int]$ClusterGroupNumber,
          [Parameter(Mandatory = $true)][System.Security.SecureString]$ClusterPassword,
          [string]$Address = '',
          [ValidateRange(1, 65535)][int]$Port = 809)
    Assert-Administrator
    if (-not $PSCmdlet.ShouldProcess($env:COMPUTERNAME, ('Join the farm of ' + $MachineToJoin))) { return }
    $arguments = @('join', ('--machine=' + $MachineToJoin), ('--group=' + $ClusterGroupNumber))
    if ($Address) { $arguments += ('--address=' + $Address) }
    $arguments += ('--port=' + $Port)
    $r = Invoke-WopiFarmCommand $arguments $ClusterPassword
    if ($r.Code -ne 0) { throw ('Join-WopiFarm: ' + (Get-WopiFarmReason $r.Lines)) }
    foreach ($line in $r.Lines) {
        if ($line.StartsWith('the farm has an even number')) { Write-Warning $line }
    }
    return Get-WopiFarm
}

<#
.SYNOPSIS
Removes a server from its farm of Open Office Online Servers.

.DESCRIPTION
Without -MachineName: this server leaves its farm - the others stop counting
its vote and give the votes anew - and its service restarts as a server on
its own. With -MachineName: that server, one that is gone for good, is
removed from the farm of this server; a server that still runs stops being
a node.

The members must have quorum without the server as well as with it. In a
farm of two the server with the vote cannot be removed while it is down
(two servers are not a cluster); -Force then makes this server forget the
farm all the same.

.PARAMETER MachineName
The server to remove (its name in the farm, Get-WopiFarm). Default: this
server.

.PARAMETER Force
This server forgets its farm even if no member can be told.

.EXAMPLE
Remove-WopiFarmMachine

.EXAMPLE
Remove-WopiFarmMachine -MachineName OOS3

.LINK
New-WopiFarm
Join-WopiFarm
Get-WopiFarm
#>
function Remove-WopiFarmMachine {
    [CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
    param([string]$MachineName = '',
          [switch]$Force)
    Assert-Administrator
    $who = $MachineName
    if (-not $who) { $who = $env:COMPUTERNAME }
    if (-not $PSCmdlet.ShouldProcess($who, 'Remove from the farm of Open Office Online Servers')) { return }
    $arguments = @('leave')
    if ($MachineName) { $arguments += ('--machine=' + $MachineName) }
    if ($Force) { $arguments += '--force' }
    $r = Invoke-WopiFarmCommand $arguments $null
    if ($r.Code -eq 2) { throw 'Remove-WopiFarmMachine: this server is not in a farm.' }
    if ($r.Code -ne 0) { throw ('Remove-WopiFarmMachine: ' + (Get-WopiFarmReason $r.Lines)) }
    foreach ($line in $r.Lines) {
        if ($line.StartsWith('the farm could not be told')) { Write-Warning $line }
        else { Write-Verbose $line }
    }
}

<#
.SYNOPSIS
Shows the farm of Open Office Online Servers as a node sees it.

.DESCRIPTION
Asks this server's node - or the node MachineName, or, if this server's
service does not answer, any node of its farm - how it sees the farm: its
state (MEMBER, QUORUM LOST, ...), the transition, the cluster group number,
EXPECTED_VOTES, QUORUM and the votes present, and each server of the farm
with its address, its vote, whether it is a member and whether the node
asked has a circuit to it. A node answers whatever its state; the view of a
node without quorum is the one an administrator needs most. $null if this
server is not in a farm.

.PARAMETER MachineName
The node to ask (its name in the farm). Default: this server.

.EXAMPLE
Get-WopiFarm | Select-Object -ExpandProperty Machines | Format-Table

.LINK
New-WopiFarm
Join-WopiFarm
Remove-WopiFarmMachine
#>
function Get-WopiFarm {
    [CmdletBinding()]
    param([string]$MachineName = '')
    Assert-Administrator
    $arguments = @('show')
    if ($MachineName) { $arguments += ('--machine=' + $MachineName) }
    $r = Invoke-WopiFarmCommand $arguments $null
    if ($r.Code -eq 2) { return $null }
    if ($r.Code -ne 0) { throw ('Get-WopiFarm: ' + (Get-WopiFarmReason $r.Lines)) }
    $farm = $null
    $machines = @()
    foreach ($line in $r.Lines) {
        $m = [regex]::Match($line, '^Farm: node (\S+), (.+), transition (\d+), group (\d+), EXPECTED_VOTES (\d+), ' +
                                   'QUORUM (\d+), votes (\d+)$')
        if ($m.Success) {
            $farm = [pscustomobject]@{
                SeenBy             = $m.Groups[1].Value
                State              = $m.Groups[2].Value
                Transition         = [long]$m.Groups[3].Value
                ClusterGroupNumber = [int]$m.Groups[4].Value
                ExpectedVotes      = [int]$m.Groups[5].Value
                Quorum             = [int]$m.Groups[6].Value
                Votes              = [int]$m.Groups[7].Value
                Machines           = $null
            }
            continue
        }
        $m = [regex]::Match($line, '^\s+(\d+) (\S+)\s+(\S+)\s+votes (\d) (MEMBER|-)\s+(.+)$')
        if ($m.Success) {
            $machines += [pscustomobject]@{
                Id      = [int]$m.Groups[1].Value
                Name    = $m.Groups[2].Value
                Address = $m.Groups[3].Value
                Votes   = [int]$m.Groups[4].Value
                Member  = ($m.Groups[5].Value -eq 'MEMBER')
                Circuit = $m.Groups[6].Value.Trim()
            }
        }
    }
    if ($null -eq $farm) { throw ('Get-WopiFarm: an answer that is not a view of the farm: ' + ($r.Lines -join ' ')) }
    $farm.Machines = $machines
    return $farm
}

Export-ModuleMember -Function New-WopiFarm, Join-WopiFarm, Remove-WopiFarmMachine, Get-WopiFarm
