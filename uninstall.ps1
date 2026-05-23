#Requires -RunAsAdministrator
# SPDX-License-Identifier: CC-BY-NC-4.0
# Copyright (c) 2026 wentbackward
#
# uninstall.ps1 - unregister and remove the "Audio Wentbackward" DirectShow filter.
#
# Removes the registered filter and deletes installed files from
# C:\Program Files\audio_wentbackward\.
#
# Safe to run from the install directory created by install.ps1.
#
# Requires an elevated PowerShell session.
# Does not attempt to re-launch itself; run from an Administrator session before executing.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File uninstall.ps1 [-Dll <path-to-audio_wentbackward.dll>]
[CmdletBinding()]
param(
    [string]$Dll = (Join-Path $env:ProgramFiles 'audio_wentbackward\audio_wentbackward.dll')
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path $Dll)) {
    Write-Warning "Not found: $Dll"
    Write-Host "If you registered the DLL from a different path, run:  regsvr32 /u `"<path-to-dll>`""
    return
}
$Dll = (Resolve-Path $Dll).Path
$dir = Split-Path -Parent $Dll

# regsvr32 /u LoadLibrary's the DLL to call DllUnregisterServer, so do this BEFORE deleting.
Write-Host "Unregistering $Dll ..."
$rc = Start-Process regsvr32 -ArgumentList '/s', '/u', "`"$Dll`"" -Wait -PassThru
if ($rc.ExitCode -ne 0) { Write-Warning "regsvr32 /u returned $($rc.ExitCode)" }

# Step out of the install dir (a running .ps1 isn't locked, but it can't be the CWD).
Set-Location $env:TEMP
if (((Split-Path -Leaf $dir) -ieq 'audio_wentbackward') -and (Test-Path $dir)) {
    Remove-Item -LiteralPath $dir -Recurse -Force
    Write-Host "Removed $dir"
}
else {
    Write-Host "Unregistered. Left $Dll in place (it's not inside an 'audio_wentbackward' folder) - delete it manually if you want."
}
Write-Host "Done."
