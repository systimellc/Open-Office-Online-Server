#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Installs the build prerequisites for the Open Office Online Server (WOPI
  server) pipeline (azure-pipelines.yml) on the build agent of an Azure
  DevOps Server (on-premises). Airgapped: installs only from locally staged
  media, never from the internet.

.DESCRIPTION
  The pipeline needs, on the agent:
    * Visual Studio 2022 or 2026 with the "Desktop development with C++"
      workload. Everything is built with MSBuild.
    * The optional component "C++ Clang tools for Windows" of that workload
      (clang-cl and its MSBuild toolset). The four C projects use the
      ClangCL platform toolset and a post-build step runs llvm-nm; without
      this component MSBuild stops with "The build tools for ClangCL cannot
      be found". It is NOT part of --includeRecommended, so it is added by
      name, here and in the layout command below.
    * The WiX Toolset v3.14 build tools (wix314.exe), which build the
      package (installer\wix\WopiServerSetupWix.wixproj). They put their
      MSBuild targets where every MSBuild finds them. (Up to 0.50 the package
      was a Visual Studio Installer project and needed the "Installer
      Projects" extension and devenv.com; that project has been retired.)
  LibreOffice is deliberately NOT installed here: it is a RUNTIME dependency of
  the server (loaded with LoadLibrary at run time), not a build-time one, so
  the build node does not need it.

  Because the node is airgapped, prepare the media on an internet-connected
  machine first and copy it over:

    1) Offline Visual Studio layout (run on a machine WITH internet):
         vs_enterprise.exe --layout C:\vslayout --lang en-US ^
           --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended ^
           --add Microsoft.VisualStudio.ComponentGroup.NativeDesktop.Llvm.Clang
       Copy C:\vslayout to the worker node and pass its bootstrapper
       (e.g. C:\vslayout\vs_enterprise.exe) as -VsBootstrapper.

    2) The WiX Toolset v3.14 installer, wix314.exe, from
       https://github.com/wixtoolset/wix3/releases on that same internet
       machine; copy it over and pass it as -WixInstaller.

  NOTE: the components the script --adds must exist in the offline layout, so
  create the layout with the SAME workload/flags shown above.

  The agent itself is not installed by this script. Afterwards:

    3) Register the agent, if the machine is not one yet. The agent package
       comes from the same internet machine (the "Download agent" button of
       the agent pool page in Azure DevOps Server names the file); unpack it
       to a short path such as C:\agent and run, as administrator:
         .\config.cmd --unattended --url https://<server>/<collection> ^
           --auth integrated --pool Default --agent %COMPUTERNAME% ^
           --work C:\agent\_work --runAsService ^
           --windowsLogonAccount <DOMAIN\build account> --windowsLogonPassword <password>
       Run the service under an ordinary user account kept for builds, not
       as Local System or Network Service: the code-signing certificate is
       looked for in the personal store of that account (step 4).

    4) For code signing (README, "Code signing"): import the code-signing
       certificate with its private key into the personal certificate store
       of the build account - or into that of the computer, and give the
       build account read access to the key - and let this machine reach a
       timestamp server over HTTP (base\tools\Sign-WopiFiles.ps1 names the ones
       it tries). That server is the one address a build needs. Without
       the certificate or without a timestamp a pipeline run fails: it
       publishes nothing unsigned.

    5) In Azure DevOps Server: Pipelines, New pipeline, Azure Repos Git, the
       repository, "Existing Azure Pipelines YAML file", /azure-pipelines.yml.
       The pool named in that file must be the one the agent is in.

.PARAMETER VsBootstrapper
  Path to the VS bootstrapper inside the copied offline layout
  (e.g. C:\vslayout\vs_enterprise.exe). Not needed with -SkipVisualStudio.

.PARAMETER WixInstaller
  Path to the staged WiX Toolset v3.14 installer (wix314.exe).

.PARAMETER SkipVisualStudio
  Visual Studio is already installed; only install the WiX Toolset and
  verify.
  If the verification then reports clang-cl as missing, add "C++ Clang tools
  for Windows" to that installation (Visual Studio Installer, Modify,
  Individual components) and run this script again.

.EXAMPLE
  .\Install-WopiBuildPrereqs.ps1 `
     -VsBootstrapper C:\stage\vslayout\vs_enterprise.exe `
     -WixInstaller C:\stage\wix314.exe
#>

[CmdletBinding()]
param(
    [string] $VsBootstrapper,
    [Parameter(Mandatory)] [string] $WixInstaller,
    [switch] $SkipVisualStudio
)

$ErrorActionPreference = 'Stop'

function Resolve-Staged([string] $path, [string] $name) {
    # Fail early with a clear message if a staged file is missing - on an
    # airgapped node the usual cause is that the media was not copied over.
    if (-not $path) { throw "$name path not given." }
    if (-not (Test-Path -LiteralPath $path)) { throw "$name not found: $path" }
    return (Resolve-Path -LiteralPath $path).Path
}

# --- 1. Visual Studio with the C++ workload, from the offline layout ----------
if (-not $SkipVisualStudio) {
    $bs = Resolve-Staged $VsBootstrapper 'VS bootstrapper'
    Write-Host "Installing Visual Studio (Desktop development with C++) from $bs ..."
    # --noWeb forces the installer to use only the local layout and never reach
    # the internet - the whole point on an airgapped node.
    $vsArgs = @(
        '--quiet', '--wait', '--norestart', '--noWeb',
        '--add', 'Microsoft.VisualStudio.Workload.NativeDesktop',
        '--includeRecommended',
        # clang-cl and the ClangCL MSBuild toolset: optional in the workload,
        # required by the projects (see the description above)
        '--add', 'Microsoft.VisualStudio.ComponentGroup.NativeDesktop.Llvm.Clang'
    )
    $p = Start-Process -FilePath $bs -ArgumentList $vsArgs -Wait -PassThru
    switch ($p.ExitCode) {
        0     { Write-Host 'Visual Studio installed.' }
        3010  { Write-Warning 'Visual Studio installed - a reboot is required (exit 3010).' }
        1641  { Write-Warning 'Visual Studio installed - a reboot was initiated (exit 1641).' }
        default { throw "Visual Studio install failed (exit $($p.ExitCode))." }
    }
}

# --- 2. Locate the installed VS instance via vswhere --------------------------
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found - is Visual Studio installed on this node?' }

$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $vsPath) { throw 'No Visual Studio instance with the C++ x64 toolset was found.' }
Write-Host "Using Visual Studio at: $vsPath"

# --- 3. The WiX Toolset build tools (needed to build the package) -----------
$wix = Resolve-Staged $WixInstaller 'WiX Toolset installer'
Write-Host "Installing the WiX Toolset: $wix ..."
# A Burn bundle: /install /quiet /norestart installs it for the machine, so
# it is there for whatever account the Azure DevOps agent runs as.
$p = Start-Process -FilePath $wix -ArgumentList @('/install', '/quiet', '/norestart') -Wait -PassThru
switch ($p.ExitCode) {
    0     { Write-Host 'WiX Toolset installed.' }
    3010  { Write-Warning 'WiX Toolset installed - a reboot is required (exit 3010).' }
    default { throw "WiX Toolset install failed (exit $($p.ExitCode))." }
}

# --- 4. Verify the toolchain the pipeline actually invokes --------------------
# where the WiX Toolset puts its MSBuild targets, the place the WiX project
# imports them from (WopiServerSetupWix.wixproj)
$wixTargets = Join-Path ${env:ProgramFiles(x86)} 'MSBuild\Microsoft\WiX\v3.x\Wix.targets'
$msbuild = & $vswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
               -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
$sdk = Test-Path 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Microsoft SDKs\Windows\v10.0'
# The Clang tools are checked by their files, not by component id: the files
# are what the build runs. Visual Studio puts the 64-bit tools under
# VC\Tools\Llvm\x64 and the 32-bit ones under VC\Tools\Llvm; either will do.
$llvm = @('VC\Tools\Llvm\x64\bin', 'VC\Tools\Llvm\bin') | ForEach-Object { Join-Path $vsPath $_ } |
            Where-Object { (Test-Path (Join-Path $_ 'clang-cl.exe')) -and (Test-Path (Join-Path $_ 'llvm-nm.exe')) } |
            Select-Object -First 1

$ok = $true
$checks = @(
    @{ Name = 'MSBuild.exe (builds the solution)';      Value = [bool]$msbuild }
    @{ Name = 'WiX Toolset v3 (builds the MSI)';        Value = (Test-Path $wixTargets) }
    @{ Name = 'clang-cl, llvm-nm (C++ Clang tools)';    Value = [bool]$llvm }
    @{ Name = 'Windows 10/11 SDK';                      Value = $sdk }
)
Write-Host ''
foreach ($c in $checks) {
    $mark = if ($c.Value) { 'OK     ' } else { 'MISSING' }
    Write-Host ("  [{0}] {1}" -f $mark, $c.Name)
    if (-not $c.Value) { $ok = $false }
}
if (-not $ok) { throw 'One or more prerequisites are missing - see the list above.' }

Write-Host ''
Write-Host 'All build prerequisites are present.' -ForegroundColor Green
Write-Host 'The agent can now build WopiServer.sln with MSBuild: the programs, WopiServerSetup.msi and the wizard.'
Write-Host 'Next: register the agent, install the signing certificate and create the pipeline - steps 3 to 5 in the'
Write-Host 'description of this script (Get-Help .\Install-WopiBuildPrereqs.ps1 -Full).'
