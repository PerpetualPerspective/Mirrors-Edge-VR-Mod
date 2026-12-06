param(
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$filesDir  = Join-Path $scriptDir 'files'
$dllSrc    = Join-Path $filesDir 'd3d9.dll'
$iniSrc    = Join-Path $filesDir 'mevr.ini.example'
$xrSrc     = Join-Path $filesDir 'openxr_loader.dll'   # d3d9.dll imports it: no loader, no mod

function Show-Info([string]$msg, [string]$title = "Mirror's Edge VR") {
    [System.Windows.Forms.MessageBox]::Show($msg, $title, [System.Windows.Forms.MessageBoxButtons]::OK, [System.Windows.Forms.MessageBoxIcon]::Information) | Out-Null
}

function Show-Err([string]$msg, [string]$title = "Mirror's Edge VR") {
    [System.Windows.Forms.MessageBox]::Show($msg, $title, [System.Windows.Forms.MessageBoxButtons]::OK, [System.Windows.Forms.MessageBoxIcon]::Error) | Out-Null
}

function Resolve-BinariesDir([string]$candidate) {
    if (-not $candidate) { return $null }
    $c = $candidate.Trim().Trim('"')
    if (Test-Path (Join-Path $c 'MirrorsEdge.exe')) { return $c }
    $bin = Join-Path $c 'Binaries'
    if (Test-Path (Join-Path $bin 'MirrorsEdge.exe')) { return $bin }
    return $null
}

function Find-MirrorsEdgeBinaries {
    $candidates = New-Object System.Collections.Generic.List[string]

    # 1. Steam registry + libraryfolders.vdf (finds Mirror's Edge on any drive)
    $steamPaths = @()
    foreach ($regPath in @(
        'HKCU:\Software\Valve\Steam',
        'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam',
        'HKLM:\SOFTWARE\Valve\Steam'
    )) {
        try {
            $p = (Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue).SteamPath
            if (-not $p) { $p = (Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue).InstallPath }
            if ($p -and (Test-Path $p)) { $steamPaths += $p }
        } catch {}
    }

    foreach ($sp in ($steamPaths | Select-Object -Unique)) {
        $candidates.Add((Join-Path $sp 'steamapps\common\Mirrors Edge'))
        $vdf = Join-Path $sp 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            $text = Get-Content -Raw $vdf -ErrorAction SilentlyContinue
            foreach ($m in [regex]::Matches($text, '"path"\s*"([^"]+)"')) {
                $lib = $m.Groups[1].Value -replace '\\\\', '\'
                $candidates.Add((Join-Path $lib 'steamapps\common\Mirrors Edge'))
            }
        }
    }

    # 2. EA / Origin / GOG / common install locations across drives
    foreach ($regPath in @(
        'HKLM:\SOFTWARE\WOW6432Node\EA Games\Mirrors Edge',
        'HKLM:\SOFTWARE\EA Games\Mirrors Edge',
        'HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games\1801418160'
    )) {
        try {
            $props = Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue
            foreach ($propName in @('Install Dir', 'InstallDir', 'path')) {
                $v = $props.$propName
                if ($v) { $candidates.Add($v) }
            }
        } catch {}
    }

    foreach ($drive in @('C:', 'D:', 'E:', 'F:', 'G:')) {
        $candidates.Add("$drive\Program Files (x86)\Steam\steamapps\common\Mirrors Edge")
        $candidates.Add("$drive\SteamLibrary\steamapps\common\Mirrors Edge")
        $candidates.Add("$drive\Program Files (x86)\Origin Games\Mirrors Edge")
        $candidates.Add("$drive\Program Files\EA Games\Mirrors Edge")
        $candidates.Add("$drive\GOG Games\Mirrors Edge")
    }

    foreach ($c in ($candidates | Select-Object -Unique)) {
        $resolved = Resolve-BinariesDir $c
        if ($resolved) { return $resolved }
    }
    return $null
}

function Pick-BinariesFolder([string]$initial) {
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = "Select your Mirror's Edge install folder (or its Binaries folder containing MirrorsEdge.exe):"
    $dlg.ShowNewFolderButton = $false
    if ($initial -and (Test-Path $initial)) { $dlg.SelectedPath = $initial }
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return $null }
    return (Resolve-BinariesDir $dlg.SelectedPath)
}

$binDir = Find-MirrorsEdgeBinaries
if ($binDir) {
    $actionWord = if ($Uninstall) { 'uninstall Mirror''s Edge VR from' } else { 'install Mirror''s Edge VR into' }
    $res = [System.Windows.Forms.MessageBox]::Show(
        "Found Mirror's Edge at:`n`n$binDir`n`nClick Yes to $actionWord this folder, No to choose another folder, or Cancel to exit.",
        "Mirror's Edge VR",
        [System.Windows.Forms.MessageBoxButtons]::YesNoCancel,
        [System.Windows.Forms.MessageBoxIcon]::Question
    )
    if ($res -eq [System.Windows.Forms.DialogResult]::Cancel) { exit 0 }
    if ($res -eq [System.Windows.Forms.DialogResult]::No) {
        $binDir = Pick-BinariesFolder (Split-Path -Parent $binDir)
    }
} else {
    $binDir = Pick-BinariesFolder ''
}

if (-not $binDir) {
    Show-Err "Could not find MirrorsEdge.exe in the selected folder.`n`nPlease select your Mirror's Edge folder (or its Binaries folder) and try again."
    exit 1
}

$dstDll = Join-Path $binDir 'd3d9.dll'
$dstEx  = Join-Path $binDir 'mevr.ini.example'
$dstIni = Join-Path $binDir 'mevr.ini'
$dstXr  = Join-Path $binDir 'openxr_loader.dll'

if ($Uninstall) {
    try {
        if (Test-Path $dstDll) { Remove-Item -Force $dstDll }
        if (Test-Path $dstEx)  { Remove-Item -Force $dstEx }
        if (Test-Path $dstXr)  { Remove-Item -Force $dstXr }
        if (Test-Path $dstIni) {
            $delIni = [System.Windows.Forms.MessageBox]::Show(
                "Also remove your saved VR settings (mevr.ini)?`n`nClick No to keep your settings for future updates.",
                "Mirror's Edge VR - Uninstall",
                [System.Windows.Forms.MessageBoxButtons]::YesNo,
                [System.Windows.Forms.MessageBoxIcon]::Question
            )
            if ($delIni -eq [System.Windows.Forms.DialogResult]::Yes) {
                Remove-Item -Force $dstIni
            }
        }
        Show-Info "Mirror's Edge VR has been uninstalled from:`n`n$binDir`n`nYour game is back to vanilla." "Uninstall Complete"
        exit 0
    } catch {
        Show-Err "Uninstall failed:`n$($_.Exception.Message)`n`nMake sure Mirror's Edge is closed and try again."
        exit 1
    }
}

# Install
if (-not (Test-Path $dllSrc) -or -not (Test-Path $xrSrc)) {
    Show-Err "Installer files are missing (`files\d3d9.dll` or `files\openxr_loader.dll` not found). Make sure you extracted the entire ZIP before running the installer."
    exit 1
}

try {
    Copy-Item -Force $xrSrc $dstXr
    Copy-Item -Force $dllSrc $dstDll
    if (Test-Path $iniSrc) {
        Copy-Item -Force $iniSrc $dstEx
    }
    $keptNote = if (Test-Path $dstIni) { "`nYour existing mevr.ini settings were preserved." } else { "" }
    Show-Info ("Mirror's Edge VR installed successfully!`n`nInstalled to:`n$binDir$keptNote`n`n" +
               "How to play:`n" +
               "1. Connect your headset (Virtual Desktop, Steam Link, or Link/AirLink) and start SteamVR / OpenXR.`n" +
               "2. Launch Mirror's Edge normally from Steam / EA / GOG.`n" +
               "3. Hold Y (1 second) anytime in-headset to open the VR Settings menu.") "Install Complete"
    exit 0
} catch {
    Show-Err "Install failed:`n$($_.Exception.Message)`n`nMake sure Mirror's Edge is closed and you have permission to write to:`n$binDir"
    exit 1
}
