param(
    [string]$Version = 'playtest'
)

$ErrorActionPreference = 'Stop'
$root    = Split-Path -Parent $PSScriptRoot
$pkgDir  = Join-Path $root 'packaging'
$dllPath = Join-Path $root 'src\d3d9.dll'
$iniPath = Join-Path $root 'mevr.ini.example'
$relDir  = Join-Path $root 'release'
$stage   = Join-Path $relDir "stage-$Version"
$zipPath = Join-Path $relDir "MirrorsEdgeVR-$Version.zip"

if (-not (Test-Path $dllPath)) { throw "Built DLL not found at $dllPath - run src\build.ps1 first." }
if (-not (Test-Path $iniPath)) { throw "mevr.ini.example not found at $iniPath" }

# d3d9.dll imports openxr_loader.dll, so the zip must carry it. Same source build.ps1 links
# against: $env:MEVR_OPENXR_SDK, else $OpenXrSdk from src\paths.local.ps1.
$OpenXrSdk = $env:MEVR_OPENXR_SDK
$localPaths = Join-Path $root 'src\paths.local.ps1'
if (-not $OpenXrSdk -and (Test-Path $localPaths)) { . $localPaths }
if (-not $OpenXrSdk) { throw "OpenXR SDK path not set: set MEVR_OPENXR_SDK or `$OpenXrSdk in src\paths.local.ps1." }
$xrPath = Join-Path $OpenXrSdk 'native\Win32\release\bin\openxr_loader.dll'
if (-not (Test-Path $xrPath)) { throw "openxr_loader.dll not found at $xrPath" }

if (Test-Path $stage)   { Remove-Item -Recurse -Force $stage }
if (Test-Path $zipPath) { Remove-Item -Force $zipPath }

$filesStage = Join-Path $stage 'files'
New-Item -ItemType Directory -Force -Path $filesStage | Out-Null

# Binaries only (never include .pdb or source code)
Copy-Item -Force $dllPath (Join-Path $filesStage 'd3d9.dll')
Copy-Item -Force $xrPath  (Join-Path $filesStage 'openxr_loader.dll')
Copy-Item -Force $iniPath (Join-Path $filesStage 'mevr.ini.example')

# One-click launcher (with GitHub auto-updater), installer, uninstaller, docs & third-party notices
foreach ($f in @(
    'Mirrors Edge VR Launcher.bat',
    'launcher.ps1',
    'Install Mirrors Edge VR.bat',
    'Uninstall Mirrors Edge VR.bat',
    'install.ps1',
    'README.txt',
    'THIRD_PARTY_NOTICES.txt'
)) {
    $src = Join-Path $pkgDir $f
    if (-not (Test-Path $src)) { throw "Missing packaging file: $src" }
    Copy-Item -Force $src (Join-Path $stage $f)
}

# Project licence and NOTICE travel with every binary: Apache-2.0 4(a)/4(d), and NOTICE
# also carries the MIT notice for the letsgosportsteam code this builds on.
Copy-Item -Force (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
Copy-Item -Force (Join-Path $root 'NOTICE')  (Join-Path $stage 'NOTICE.txt')

Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal
Remove-Item -Recurse -Force $stage

$dllHash = (Get-FileHash -Algorithm SHA256 $dllPath).Hash
$zipHash = (Get-FileHash -Algorithm SHA256 $zipPath).Hash
$zipSize = [math]::Round((Get-Item $zipPath).Length / 1KB, 1)

Write-Host ""
Write-Host "Packaged: $zipPath ($zipSize KB)"
Write-Host "d3d9.dll SHA-256: $dllHash"
Write-Host "openxr_loader.dll SHA-256: $((Get-FileHash -Algorithm SHA256 $xrPath).Hash)"
Write-Host "ZIP      SHA-256: $zipHash"
