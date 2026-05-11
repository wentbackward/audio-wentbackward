# SPDX-License-Identifier: CC-BY-NC-4.0
# Copyright (c) 2026 wentbackward
#
# install.ps1 - install + register the "Audio Wentbackward" DirectShow capture filter.
#
# Works two ways:
#   * from a release zip: just put this next to audio_wentbackward.dll and run it
#     (no Visual Studio / CMake needed), or
#   * from the source tree: run it after `cmake --build build --config Release`.
#
# It copies the DLL (and uninstall.ps1) into C:\Program Files\audio_wentbackward\
# and runs regsvr32 on that copy, so the registration survives rebuilds / moves.
# Re-launches itself elevated if you didn't start it as Administrator.
#
#   powershell -ExecutionPolicy Bypass -File install.ps1 [-Dll <path>] [-Dest <dir>]
[CmdletBinding()]
param(
    [string]$Dll,
    [string]$Dest = (Join-Path $env:ProgramFiles 'audio_wentbackward')
)
$ErrorActionPreference = 'Stop'

# --- elevate if needed -----------------------------------------------------
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltinRole]::Administrator)) {
    Write-Host "Needs Administrator - re-launching with an elevation prompt..."
    $a = @('-NoExit','-NoProfile','-ExecutionPolicy','Bypass','-File',"`"$PSCommandPath`"",'-Dest',"`"$Dest`"")
    if ($Dll) { $a += @('-Dll',"`"$Dll`"") }
    try { Start-Process powershell -Verb RunAs -ArgumentList $a }
    catch { Write-Warning "Elevation was declined. Re-run this from an elevated PowerShell prompt." }
    return
}

# --- find the DLL ----------------------------------------------------------
$here = Split-Path -Parent $PSCommandPath
if (-not $Dll) {
    $Dll = @(
        (Join-Path $here 'audio_wentbackward.dll'),
        (Join-Path $here 'build\Release\audio_wentbackward.dll'),
        (Join-Path $here 'Release\audio_wentbackward.dll'),
        (Join-Path $here 'x64\Release\audio_wentbackward.dll')
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $Dll -or -not (Test-Path $Dll)) {
    throw "Could not find audio_wentbackward.dll near this script. Pass it explicitly:  -Dll <path>"
}
$Dll = (Resolve-Path $Dll).Path

# --- copy into a stable location ------------------------------------------
New-Item -ItemType Directory -Force -Path $Dest | Out-Null
$target = Join-Path $Dest 'audio_wentbackward.dll'
$dstResolved = if (Test-Path -LiteralPath $target) { (Resolve-Path -LiteralPath $target).Path } else { $target }
if ($Dll -ne $dstResolved) { Copy-Item -LiteralPath $Dll -Destination $target -Force }
else { Write-Host "DLL is already at the install location; (re)registering it." }
$uninst = Join-Path $here 'uninstall.ps1'
if ((Test-Path $uninst) -and ((Resolve-Path $uninst).Path -ne (Join-Path $Dest 'uninstall.ps1'))) {
    Copy-Item -LiteralPath $uninst -Destination (Join-Path $Dest 'uninstall.ps1') -Force
}

# --- register -------------------------------------------------------------
$rc = Start-Process regsvr32 -ArgumentList '/s', "`"$target`"" -Wait -PassThru
if ($rc.ExitCode -ne 0) { throw "regsvr32 failed (exit code $($rc.ExitCode)). The DLL is at $target but is not registered." }

Write-Host ""
Write-Host "Installed:   $target"
Write-Host "Registered:  DirectShow audio device `"Audio Wentbackward`""
Write-Host ""
Write-Host "Check it:    ffmpeg -hide_banner -f dshow -list_devices true -i dummy"
Write-Host "Use it:      ffmpeg -f dshow -i audio=`"Audio Wentbackward`" -c:a aac out.m4a"
Write-Host "Uninstall:   powershell -ExecutionPolicy Bypass -File `"$(Join-Path $Dest 'uninstall.ps1')`""
