# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WopiFarm.psd1 - the manifest of the module WopiFarm (WopiFarm.psm1 says
# what it does). ModuleVersion follows the product's version; the package
# installs both files, signed, into
# %ProgramFiles%\WindowsPowerShell\Modules\WopiFarm, where Windows
# PowerShell 5.1 finds a module by its name.
@{
    RootModule           = 'WopiFarm.psm1'
    ModuleVersion        = '0.53.0'
    GUID                 = '6f0b7c52-9a3e-4d1c-b8e2-4f6a1d2c9e37'
    Author               = 'Bruli'
    CompanyName          = 'Systime GmbH'
    Copyright            = '(C) Bruli, 2026. LGPL-2.1-or-later'
    Description          = 'The farm of Open Office Online Servers: create, join, leave, show.'
    PowerShellVersion    = '5.1'
    CompatiblePSEditions = @('Desktop')
    FunctionsToExport    = @('New-WopiFarm', 'Join-WopiFarm', 'Remove-WopiFarmMachine', 'Get-WopiFarm')
    CmdletsToExport      = @()
    VariablesToExport    = @()
    AliasesToExport      = @()
}
