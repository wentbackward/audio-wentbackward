# SPDX-License-Identifier: CC-BY-NC-4.0
# Copyright (c) 2026 wentbackward
#
# bootstrap.ps1 - fetch the DirectShow base classes (strmbase) source.
#
# Microsoft removed the prebuilt strmbase.lib/streams.h from the Windows SDK
# years ago; the canonical source now lives in the "Windows classic samples"
# repo. This sparse-clones just that one folder into third_party/baseclasses.
#
# Run once:  powershell -ExecutionPolicy Bypass -File bootstrap.ps1
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $root 'third_party\baseclasses'

if (Test-Path (Join-Path $dest 'streams.h')) {
    Write-Host "Base classes already present at $dest - nothing to do."
    return
}

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    throw "git is required (or manually copy the DirectShow baseclasses folder to $dest)."
}

$repo   = 'https://github.com/microsoft/Windows-classic-samples.git'
$subdir = 'Samples/Win7Samples/multimedia/directshow/baseclasses'
$tmp    = Join-Path $env:TEMP ("dshow-base-" + [guid]::NewGuid().ToString('N'))

Write-Host "Cloning $subdir from $repo ..."
git clone --no-checkout --depth 1 --filter=blob:none $repo $tmp | Out-Null
Push-Location $tmp
try {
    git sparse-checkout init --cone | Out-Null
    git sparse-checkout set $subdir | Out-Null
    git checkout | Out-Null
}
finally { Pop-Location }

$src = Join-Path $tmp ($subdir -replace '/', '\')
if (-not (Test-Path (Join-Path $src 'streams.h'))) {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    throw "Sparse checkout did not produce $src - the repo layout may have changed."
}

New-Item -ItemType Directory -Force -Path $dest | Out-Null
Copy-Item -Path (Join-Path $src '*') -Destination $dest -Recurse -Force
Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue

Write-Host "DirectShow base classes installed to $dest"
