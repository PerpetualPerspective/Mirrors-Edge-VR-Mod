# Mirror's Edge VR - Launcher & GitHub Auto-Updater
# Repository: https://github.com/PerpetualPerspective/Mirrors-Edge-VR-Mod
# Zero external dependencies: uses stock Windows PowerShell 5.1 + WinForms + .NET.

param(
    [switch]$CheckOnly
)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.Windows.Forms.Application]::EnableVisualStyles()

$script:RepoOwner   = 'PerpetualPerspective'
$script:RepoName    = 'Mirrors-Edge-VR-Mod'
$script:RepoUrl     = "https://github.com/$script:RepoOwner/$script:RepoName"
$script:ReleasesApi = "https://api.github.com/repos/$script:RepoOwner/$script:RepoName/releases?per_page=10"
$script:ReleasesUrl = "$script:RepoUrl/releases"
$script:UserAgent   = 'MirrorsEdgeVR-Launcher/1.0'

$script:ScriptDir   = Split-Path -Parent $MyInvocation.MyCommand.Path
$script:LocalFiles  = Join-Path $script:ScriptDir 'files'
$script:AppDataDir  = Join-Path $env:LOCALAPPDATA 'MirrorsEdgeVR'
$script:ConfigPath  = Join-Path $script:AppDataDir 'launcher.json'

$script:State = [ordered]@{
    gameBinDir       = ''
    installedVersion = ''
    installedDllHash = ''
    installedAt      = ''
}

$script:LatestRelease   = $null   # @{ tag; name; published; body; zipName; zipUrl; zipSize; htmlUrl }
$script:DownloadRelease = $null
$script:DownloadZipPath = ''
$script:Busy            = $false
$script:ActiveClient    = $null

# ---- Persistence ----

function Load-LauncherState {
    if (-not (Test-Path -LiteralPath $script:ConfigPath)) { return }
    try {
        $raw = Get-Content -LiteralPath $script:ConfigPath -Raw -ErrorAction Stop
        $obj = $raw | ConvertFrom-Json -ErrorAction Stop
        if ($obj.gameBinDir)       { $script:State.gameBinDir       = [string]$obj.gameBinDir }
        if ($obj.installedVersion) { $script:State.installedVersion = [string]$obj.installedVersion }
        if ($obj.installedDllHash) { $script:State.installedDllHash = [string]$obj.installedDllHash }
        if ($obj.installedAt)      { $script:State.installedAt      = [string]$obj.installedAt }
    } catch {}
}

function Save-LauncherState {
    try {
        if (-not (Test-Path -LiteralPath $script:AppDataDir)) {
            New-Item -ItemType Directory -Force -Path $script:AppDataDir | Out-Null
        }
        $json = $script:State | ConvertTo-Json -Depth 4
        [System.IO.File]::WriteAllText($script:ConfigPath, $json, (New-Object System.Text.UTF8Encoding($false)))
    } catch {}
}

# ---- Game Discovery ----

function Resolve-BinariesDir([string]$candidate) {
    if (-not $candidate) { return $null }
    $c = $candidate.Trim().Trim('"')
    if (Test-Path -LiteralPath (Join-Path $c 'MirrorsEdge.exe')) { return $c }
    $bin = Join-Path $c 'Binaries'
    if (Test-Path -LiteralPath (Join-Path $bin 'MirrorsEdge.exe')) { return $bin }
    return $null
}

function Find-MirrorsEdgeBinaries {
    $candidates = New-Object System.Collections.Generic.List[string]

    # 1. Saved path first
    if ($script:State.gameBinDir) { $candidates.Add($script:State.gameBinDir) }

    # 2. Steam registry + libraryfolders.vdf
    $steamPaths = @()
    foreach ($regPath in @(
        'HKCU:\Software\Valve\Steam',
        'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam',
        'HKLM:\SOFTWARE\Valve\Steam'
    )) {
        try {
            $props = Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue
            $p = if ($props.SteamPath) { $props.SteamPath } else { $props.InstallPath }
            if ($p -and (Test-Path -LiteralPath $p)) { $steamPaths += $p }
        } catch {}
    }

    foreach ($sp in ($steamPaths | Select-Object -Unique)) {
        $candidates.Add((Join-Path $sp 'steamapps\common\Mirrors Edge'))
        $vdf = Join-Path $sp 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            $text = Get-Content -LiteralPath $vdf -Raw -ErrorAction SilentlyContinue
            foreach ($m in [regex]::Matches($text, '"path"\s*"([^"]+)"')) {
                $lib = $m.Groups[1].Value -replace '\\\\', '\'
                $candidates.Add((Join-Path $lib 'steamapps\common\Mirrors Edge'))
            }
        }
    }

    # 3. EA / Origin / GOG registry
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

    # 4. Standard folders on available local drives
    $drives = Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue |
              Where-Object { $_.Name -match '^[A-Z]$' } |
              ForEach-Object { "$($_.Name):" }
    foreach ($d in $drives) {
        $candidates.Add("$d\Program Files (x86)\Steam\steamapps\common\Mirrors Edge")
        $candidates.Add("$d\SteamLibrary\steamapps\common\Mirrors Edge")
        $candidates.Add("$d\Program Files (x86)\Origin Games\Mirrors Edge")
        $candidates.Add("$d\Program Files\EA Games\Mirrors Edge")
        $candidates.Add("$d\GOG Games\Mirrors Edge")
    }

    foreach ($c in ($candidates | Select-Object -Unique)) {
        $resolved = Resolve-BinariesDir $c
        if ($resolved) { return $resolved }
    }
    return $null
}

function Get-InstalledStatus([string]$binDir) {
    $res = [ordered]@{
        installed = $false
        dllExists = $false
        xrExists  = $false
        dllHash   = ''
        version   = 'Not installed'
    }
    if (-not $binDir -or -not (Test-Path -LiteralPath $binDir)) { return $res }
    $dll = Join-Path $binDir 'd3d9.dll'
    $xr  = Join-Path $binDir 'openxr_loader.dll'
    $res.dllExists = Test-Path -LiteralPath $dll
    $res.xrExists  = Test-Path -LiteralPath $xr
    $res.installed = $res.dllExists -and $res.xrExists
    if ($res.dllExists) {
        try { $res.dllHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $dll).Hash } catch {}
    }
    if ($res.installed) {
        if ($script:State.installedVersion -and $script:State.installedDllHash -and
            $script:State.installedDllHash -eq $res.dllHash) {
            $res.version = $script:State.installedVersion
        } elseif ($script:State.installedVersion -and -not $script:State.installedDllHash) {
            $res.version = $script:State.installedVersion
        } else {
            $res.version = 'Installed (local / manual build)'
        }
    } elseif ($res.dllExists -and -not $res.xrExists) {
        $res.version = 'Incomplete (missing openxr_loader.dll)'
    }
    return $res
}

function Parse-GitHubReleasesJson([string]$jsonText) {
    if (-not $jsonText) { return $null }
    $items = $jsonText | ConvertFrom-Json
    if ($null -eq $items) { return $null }
    if ($items -isnot [System.Array]) { $items = @($items) }

    # Pick the newest non-draft release that carries a ZIP asset (supports alpha pre-releases).
    foreach ($rel in $items) {
        if ($rel.draft) { continue }
        $zip = $null
        if ($rel.assets) {
            $zip = $rel.assets | Where-Object { $_.name -match '^MirrorsEdgeVR.*\.zip$' } | Select-Object -First 1
            if (-not $zip) {
                $zip = $rel.assets | Where-Object { $_.name -match '\.zip$' } | Select-Object -First 1
            }
        }
        $pub = ''
        if ($rel.published_at) {
            try { $pub = ([DateTime]::Parse($rel.published_at)).ToLocalTime().ToString('yyyy-MM-dd') } catch { $pub = [string]$rel.published_at }
        }
        return [ordered]@{
            tag        = [string]$rel.tag_name
            name       = if ($rel.name) { [string]$rel.name } else { [string]$rel.tag_name }
            published  = $pub
            prerelease = [bool]$rel.prerelease
            body       = if ($rel.body) { [string]$rel.body } else { 'No release notes provided.' }
            zipName    = if ($zip) { [string]$zip.name } else { '' }
            zipUrl     = if ($zip) { [string]$zip.browser_download_url } else { '' }
            zipSize    = if ($zip) { [int64]$zip.size } else { 0 }
            htmlUrl    = if ($rel.html_url) { [string]$rel.html_url } else { $script:ReleasesUrl }
        }
    }
    return $null
}

function Find-TdEngineIni {
    $tail = "EA Games\Mirror's Edge\TdGame\Config\TdEngine.ini"
    $docsList = New-Object System.Collections.Generic.List[string]
    try {
        $shellDocs = [Environment]::GetFolderPath('MyDocuments')
        if ($shellDocs) { $docsList.Add($shellDocs) }
    } catch {}
    try {
        $regVal = (Get-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders' -Name 'Personal' -ErrorAction SilentlyContinue).Personal
        if ($regVal) { $docsList.Add([Environment]::ExpandEnvironmentVariables($regVal)) }
    } catch {}
    if ($env:USERPROFILE) { $docsList.Add((Join-Path $env:USERPROFILE 'Documents')) }

    foreach ($d in ($docsList | Select-Object -Unique)) {
        if (-not $d) { continue }
        $candidate = Join-Path $d $tail
        if (Test-Path -LiteralPath $candidate) { return $candidate }
    }
    return $null
}

function Test-GameRunning {
    return [bool](Get-Process -Name 'MirrorsEdge' -ErrorAction SilentlyContinue)
}

function Install-FromExtractedDir([string]$extractRoot, [string]$binDir, [string]$versionLabel) {
    if (Test-GameRunning) {
        throw "Mirror's Edge is currently running. Please close the game before installing or updating."
    }
    $dll = Get-ChildItem -LiteralPath $extractRoot -Recurse -Filter 'd3d9.dll' -File | Select-Object -First 1
    $xr  = Get-ChildItem -LiteralPath $extractRoot -Recurse -Filter 'openxr_loader.dll' -File | Select-Object -First 1
    $ini = Get-ChildItem -LiteralPath $extractRoot -Recurse -Filter 'mevr.ini.example' -File | Select-Object -First 1
    if (-not $dll -or -not $xr) {
        throw "The release archive is missing d3d9.dll or openxr_loader.dll."
    }

    Copy-Item -Force -LiteralPath $xr.FullName  -Destination (Join-Path $binDir 'openxr_loader.dll')
    Copy-Item -Force -LiteralPath $dll.FullName -Destination (Join-Path $binDir 'd3d9.dll')
    if ($ini) {
        Copy-Item -Force -LiteralPath $ini.FullName -Destination (Join-Path $binDir 'mevr.ini.example')
    }

    # Self-update launcher script if the downloaded package ships a newer one alongside us.
    $newLauncher = Get-ChildItem -LiteralPath $extractRoot -Recurse -Filter 'launcher.ps1' -File | Select-Object -First 1
    if ($newLauncher -and $script:ScriptDir -and (Test-Path -LiteralPath (Join-Path $script:ScriptDir 'launcher.ps1'))) {
        try {
            $curHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $script:ScriptDir 'launcher.ps1')).Hash
            $newHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $newLauncher.FullName).Hash
            if ($curHash -ne $newHash) {
                Copy-Item -Force -LiteralPath $newLauncher.FullName -Destination (Join-Path $script:ScriptDir 'launcher.ps1')
            }
        } catch {}
    }

    $script:State.gameBinDir       = $binDir
    $script:State.installedVersion = $versionLabel
    $script:State.installedDllHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $binDir 'd3d9.dll')).Hash
    $script:State.installedAt      = (Get-Date).ToString('yyyy-MM-dd HH:mm')
    Save-LauncherState
}

function Install-FromZip([string]$zipPath, [string]$binDir, [string]$versionLabel) {
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("mevr-update-" + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    try {
        [System.IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $tmp)
        Install-FromExtractedDir -extractRoot $tmp -binDir $binDir -versionLabel $versionLabel
    } finally {
        if (Test-Path -LiteralPath $tmp) {
            Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
        }
    }
}

# ---- CLI check mode (for automated testing) ----

if ($CheckOnly) {
    Load-LauncherState
    $bin = Find-MirrorsEdgeBinaries
    $st  = Get-InstalledStatus $bin
    Write-Host "Repo:      $script:RepoUrl"
    Write-Host "GameDir:   $(if ($bin) { $bin } else { '<not found>' })"
    Write-Host "Installed: $($st.version)"
    exit 0
}

# ---- Runner-Vision WinForms UI ----

Load-LauncherState
$detected = Find-MirrorsEdgeBinaries
if ($detected) {
    $script:State.gameBinDir = $detected
    Save-LauncherState
}

$colBg      = [System.Drawing.Color]::FromArgb(244, 246, 248)
$colPanel   = [System.Drawing.Color]::FromArgb(255, 255, 255)
$colBorder  = [System.Drawing.Color]::FromArgb(212, 218, 224)
$colRed     = [System.Drawing.Color]::FromArgb(230, 36, 36)
$colRedDark = [System.Drawing.Color]::FromArgb(196, 26, 26)
$colInk     = [System.Drawing.Color]::FromArgb(24, 28, 34)
$colMuted   = [System.Drawing.Color]::FromArgb(100, 110, 122)
$colGreen   = [System.Drawing.Color]::FromArgb(26, 138, 72)

$fontTitle  = New-Object System.Drawing.Font('Segoe UI', 16, [System.Drawing.FontStyle]::Bold)
$fontSub    = New-Object System.Drawing.Font('Segoe UI', 9)
$fontBold   = New-Object System.Drawing.Font('Segoe UI', 9.5, [System.Drawing.FontStyle]::Bold)
$fontBtnBig = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$fontBtn    = New-Object System.Drawing.Font('Segoe UI', 9, [System.Drawing.FontStyle]::Bold)
$fontMono   = New-Object System.Drawing.Font('Consolas', 8.5)

$form = New-Object System.Windows.Forms.Form
$form.Text = "Mirror's Edge VR - Launcher"
$form.Size = New-Object System.Drawing.Size(640, 622)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedSingle'
$form.MaximizeBox = $false
$form.BackColor = $colBg
$form.ForeColor = $colInk

# Top Runner-Vision red bar
$topBar = New-Object System.Windows.Forms.Panel
$topBar.BackColor = $colRed
$topBar.Location = New-Object System.Drawing.Point(0, 0)
$topBar.Size = New-Object System.Drawing.Size(640, 6)
$form.Controls.Add($topBar)

# Header
$lblTitle = New-Object System.Windows.Forms.Label
$lblTitle.Text = "MIRROR'S EDGE VR"
$lblTitle.Font = $fontTitle
$lblTitle.ForeColor = $colInk
$lblTitle.Location = New-Object System.Drawing.Point(22, 18)
$lblTitle.AutoSize = $true
$form.Controls.Add($lblTitle)

$lblSub = New-Object System.Windows.Forms.Label
$lblSub.UseMnemonic = $false
$lblSub.Text = "Launcher & GitHub Auto-Updater  |  $script:RepoOwner/$script:RepoName"
$lblSub.Font = $fontSub
$lblSub.ForeColor = $colMuted
$lblSub.Location = New-Object System.Drawing.Point(24, 48)
$lblSub.AutoSize = $true
$form.Controls.Add($lblSub)

# Status Card
$card = New-Object System.Windows.Forms.Panel
$card.BackColor = $colPanel
$card.BorderStyle = 'FixedSingle'
$card.Location = New-Object System.Drawing.Point(22, 76)
$card.Size = New-Object System.Drawing.Size(580, 128)
$form.Controls.Add($card)

$lblGameKey = New-Object System.Windows.Forms.Label
$lblGameKey.Text = 'Game Binaries:'
$lblGameKey.Font = $fontBold
$lblGameKey.Location = New-Object System.Drawing.Point(14, 14)
$lblGameKey.Size = New-Object System.Drawing.Size(115, 22)
$card.Controls.Add($lblGameKey)

$lblGameVal = New-Object System.Windows.Forms.Label
$lblGameVal.Font = $fontSub
$lblGameVal.ForeColor = $colMuted
$lblGameVal.Location = New-Object System.Drawing.Point(130, 15)
$lblGameVal.Size = New-Object System.Drawing.Size(350, 22)
$lblGameVal.AutoEllipsis = $true
$card.Controls.Add($lblGameVal)

$btnBrowse = New-Object System.Windows.Forms.Button
$btnBrowse.Text = 'Change...'
$btnBrowse.Font = $fontSub
$btnBrowse.FlatStyle = 'Flat'
$btnBrowse.FlatAppearance.BorderColor = $colBorder
$btnBrowse.BackColor = $colBg
$btnBrowse.Location = New-Object System.Drawing.Point(486, 10)
$btnBrowse.Size = New-Object System.Drawing.Size(80, 26)
$card.Controls.Add($btnBrowse)

$lblInstKey = New-Object System.Windows.Forms.Label
$lblInstKey.Text = 'Installed Mod:'
$lblInstKey.Font = $fontBold
$lblInstKey.Location = New-Object System.Drawing.Point(14, 46)
$lblInstKey.Size = New-Object System.Drawing.Size(115, 22)
$card.Controls.Add($lblInstKey)

$lblInstVal = New-Object System.Windows.Forms.Label
$lblInstVal.Font = $fontBold
$lblInstVal.Location = New-Object System.Drawing.Point(130, 46)
$lblInstVal.Size = New-Object System.Drawing.Size(436, 22)
$card.Controls.Add($lblInstVal)

$lblLatKey = New-Object System.Windows.Forms.Label
$lblLatKey.Text = 'Latest on GitHub:'
$lblLatKey.Font = $fontBold
$lblLatKey.Location = New-Object System.Drawing.Point(14, 74)
$lblLatKey.Size = New-Object System.Drawing.Size(115, 22)
$card.Controls.Add($lblLatKey)

$lblLatVal = New-Object System.Windows.Forms.Label
$lblLatVal.Text = 'Checking GitHub...'
$lblLatVal.Font = $fontSub
$lblLatVal.ForeColor = $colMuted
$lblLatVal.Location = New-Object System.Drawing.Point(130, 75)
$lblLatVal.Size = New-Object System.Drawing.Size(436, 22)
$card.Controls.Add($lblLatVal)

$lblTip = New-Object System.Windows.Forms.Label
$lblTip.Text = 'Updates preserve your existing mevr.ini settings automatically.'
$lblTip.Font = $fontSub
$lblTip.ForeColor = $colMuted
$lblTip.Location = New-Object System.Drawing.Point(14, 101)
$lblTip.Size = New-Object System.Drawing.Size(552, 20)
$card.Controls.Add($lblTip)

# Primary Action Buttons
$btnPlay = New-Object System.Windows.Forms.Button
$btnPlay.Text = 'PLAY IN VR'
$btnPlay.Font = $fontBtnBig
$btnPlay.FlatStyle = 'Flat'
$btnPlay.FlatAppearance.BorderSize = 0
$btnPlay.BackColor = $colRed
$btnPlay.ForeColor = [System.Drawing.Color]::White
$btnPlay.Location = New-Object System.Drawing.Point(22, 218)
$btnPlay.Size = New-Object System.Drawing.Size(282, 46)
$form.Controls.Add($btnPlay)

$btnUpdate = New-Object System.Windows.Forms.Button
$btnUpdate.Text = 'CHECK FOR UPDATES'
$btnUpdate.Font = $fontBtnBig
$btnUpdate.FlatStyle = 'Flat'
$btnUpdate.FlatAppearance.BorderColor = $colRed
$btnUpdate.FlatAppearance.BorderSize = 2
$btnUpdate.BackColor = $colPanel
$btnUpdate.ForeColor = $colRed
$btnUpdate.Location = New-Object System.Drawing.Point(320, 218)
$btnUpdate.Size = New-Object System.Drawing.Size(282, 46)
$form.Controls.Add($btnUpdate)

# Secondary Utility Row
$btnLocalZip = New-Object System.Windows.Forms.Button
$btnLocalZip.Text = 'Install Local ZIP...'
$btnLocalZip.Font = $fontBtn
$btnLocalZip.FlatStyle = 'Flat'
$btnLocalZip.FlatAppearance.BorderColor = $colBorder
$btnLocalZip.BackColor = $colPanel
$btnLocalZip.Location = New-Object System.Drawing.Point(22, 276)
$btnLocalZip.Size = New-Object System.Drawing.Size(138, 32)
$form.Controls.Add($btnLocalZip)

$btnSettings = New-Object System.Windows.Forms.Button
$btnSettings.Text = 'Open mevr.ini'
$btnSettings.Font = $fontBtn
$btnSettings.FlatStyle = 'Flat'
$btnSettings.FlatAppearance.BorderColor = $colBorder
$btnSettings.BackColor = $colPanel
$btnSettings.Location = New-Object System.Drawing.Point(169, 276)
$btnSettings.Size = New-Object System.Drawing.Size(138, 32)
$form.Controls.Add($btnSettings)

$btnLogs = New-Object System.Windows.Forms.Button
$btnLogs.Text = 'Open Logs'
$btnLogs.Font = $fontBtn
$btnLogs.FlatStyle = 'Flat'
$btnLogs.FlatAppearance.BorderColor = $colBorder
$btnLogs.BackColor = $colPanel
$btnLogs.Location = New-Object System.Drawing.Point(316, 276)
$btnLogs.Size = New-Object System.Drawing.Size(138, 32)
$form.Controls.Add($btnLogs)

$btnUninstall = New-Object System.Windows.Forms.Button
$btnUninstall.Text = 'Uninstall Mod'
$btnUninstall.Font = $fontBtn
$btnUninstall.FlatStyle = 'Flat'
$btnUninstall.FlatAppearance.BorderColor = $colBorder
$btnUninstall.BackColor = $colPanel
$btnUninstall.Location = New-Object System.Drawing.Point(464, 276)
$btnUninstall.Size = New-Object System.Drawing.Size(138, 32)
$form.Controls.Add($btnUninstall)

# Recommended TdEngine.ini Reset Bar
$tdBar = New-Object System.Windows.Forms.Panel
$tdBar.BackColor = $colPanel
$tdBar.BorderStyle = 'FixedSingle'
$tdBar.Location = New-Object System.Drawing.Point(22, 318)
$tdBar.Size = New-Object System.Drawing.Size(580, 48)
$form.Controls.Add($tdBar)

$lblTdHint = New-Object System.Windows.Forms.Label
$lblTdHint.Text = "Recommended before first VR play (or if graphics/startup break): reset TdEngine.ini in`nDocuments so stale resolution/PhysX tweaks don't interfere (saves are untouched)."
$lblTdHint.Font = New-Object System.Drawing.Font('Segoe UI', 8.25)
$lblTdHint.ForeColor = $colMuted
$lblTdHint.Location = New-Object System.Drawing.Point(10, 7)
$lblTdHint.Size = New-Object System.Drawing.Size(412, 34)
$tdBar.Controls.Add($lblTdHint)

$btnResetTd = New-Object System.Windows.Forms.Button
$btnResetTd.Text = 'Reset TdEngine.ini'
$btnResetTd.Font = $fontBtn
$btnResetTd.FlatStyle = 'Flat'
$btnResetTd.FlatAppearance.BorderColor = $colRed
$btnResetTd.BackColor = $colBg
$btnResetTd.ForeColor = $colRed
$btnResetTd.Location = New-Object System.Drawing.Point(430, 9)
$btnResetTd.Size = New-Object System.Drawing.Size(138, 30)
$tdBar.Controls.Add($btnResetTd)

# Release Notes Box
$lblNotes = New-Object System.Windows.Forms.Label
$lblNotes.Text = 'Release Notes'
$lblNotes.Font = $fontBold
$lblNotes.Location = New-Object System.Drawing.Point(22, 376)
$lblNotes.AutoSize = $true
$form.Controls.Add($lblNotes)

$lnkGitHub = New-Object System.Windows.Forms.LinkLabel
$lnkGitHub.Text = 'Open GitHub Releases'
$lnkGitHub.Font = $fontSub
$lnkGitHub.LinkColor = $colRed
$lnkGitHub.Location = New-Object System.Drawing.Point(474, 376)
$lnkGitHub.Size = New-Object System.Drawing.Size(130, 20)
$lnkGitHub.TextAlign = 'TopRight'
$form.Controls.Add($lnkGitHub)

$txtNotes = New-Object System.Windows.Forms.TextBox
$txtNotes.Multiline = $true
$txtNotes.ReadOnly = $true
$txtNotes.ScrollBars = 'Vertical'
$txtNotes.BackColor = $colPanel
$txtNotes.BorderStyle = 'FixedSingle'
$txtNotes.Font = $fontMono
$txtNotes.Location = New-Object System.Drawing.Point(22, 400)
$txtNotes.Size = New-Object System.Drawing.Size(580, 128)
$txtNotes.Text = "Checking $script:RepoUrl for the latest release..."
$form.Controls.Add($txtNotes)

# Progress & Status Footer
$progress = New-Object System.Windows.Forms.ProgressBar
$progress.Location = New-Object System.Drawing.Point(22, 538)
$progress.Size = New-Object System.Drawing.Size(580, 16)
$progress.Minimum = 0
$progress.Maximum = 100
$progress.Value = 0
$form.Controls.Add($progress)

$lblStatus = New-Object System.Windows.Forms.Label
$lblStatus.Text = 'Ready.'
$lblStatus.Font = $fontSub
$lblStatus.ForeColor = $colMuted
$lblStatus.Location = New-Object System.Drawing.Point(22, 558)
$lblStatus.Size = New-Object System.Drawing.Size(580, 20)
$form.Controls.Add($lblStatus)

# ---- UI Refresh & Helpers ----

function Set-Busy([bool]$isBusy, [string]$statusText = '') {
    $script:Busy = $isBusy
    $btnPlay.Enabled      = -not $isBusy
    $btnUpdate.Enabled    = -not $isBusy
    $btnBrowse.Enabled    = -not $isBusy
    $btnLocalZip.Enabled  = -not $isBusy
    $btnSettings.Enabled  = -not $isBusy
    $btnLogs.Enabled      = -not $isBusy
    $btnUninstall.Enabled = -not $isBusy
    $btnResetTd.Enabled   = -not $isBusy
    if ($statusText) { $lblStatus.Text = $statusText }
}

function Refresh-Status {
    $bin = $script:State.gameBinDir
    if ($bin -and (Test-Path -LiteralPath (Join-Path $bin 'MirrorsEdge.exe'))) {
        $lblGameVal.Text = $bin
        $lblGameVal.ForeColor = $colInk
    } else {
        $lblGameVal.Text = 'Not found - click Change... to select Mirror''s Edge folder'
        $lblGameVal.ForeColor = $colRed
    }

    $st = Get-InstalledStatus $bin
    $lblInstVal.Text = $st.version
    $lblInstVal.ForeColor = if ($st.installed) { $colGreen } else { $colRed }

    if ($script:LatestRelease) {
        $rel = $script:LatestRelease
        $suffix = if ($rel.published) { " ($($rel.published))" } else { '' }
        $lblLatVal.Text = "$($rel.tag)$suffix"
        $hasUpdate = (-not $st.installed) -or ($st.version -ne $rel.tag)
        if ($rel.zipUrl) {
            if ($hasUpdate) {
                $lblLatVal.ForeColor = $colRed
                $btnUpdate.Text = if ($st.installed) { "UPDATE TO $($rel.tag)" } else { "INSTALL $($rel.tag)" }
            } else {
                $lblLatVal.ForeColor = $colGreen
                $btnUpdate.Text = "REINSTALL $($rel.tag)"
            }
        } else {
            $lblLatVal.ForeColor = $colMuted
            $btnUpdate.Text = 'OPEN RELEASES'
        }
    } else {
        $btnUpdate.Text = 'CHECK FOR UPDATES'
    }
}

function Pick-GameFolder {
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = "Select your Mirror's Edge install folder (or its Binaries folder containing MirrorsEdge.exe):"
    $dlg.ShowNewFolderButton = $false
    if ($script:State.gameBinDir -and (Test-Path -LiteralPath $script:State.gameBinDir)) {
        $dlg.SelectedPath = $script:State.gameBinDir
    }
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return $false }
    $resolved = Resolve-BinariesDir $dlg.SelectedPath
    if (-not $resolved) {
        [System.Windows.Forms.MessageBox]::Show(
            "Could not find MirrorsEdge.exe in that folder.`nPlease pick your Mirror's Edge folder or its Binaries folder.",
            "Mirror's Edge VR", 'OK', 'Error'
        ) | Out-Null
        return $false
    }
    $script:State.gameBinDir = $resolved
    Save-LauncherState
    Refresh-Status
    return $true
}

function Start-UpdateCheck {
    if ($script:Busy) { return }
    $lblLatVal.Text = 'Checking GitHub...'
    $lblLatVal.ForeColor = $colMuted
    $lblStatus.Text = "Contacting GitHub ($script:RepoOwner/$script:RepoName)..."
    $progress.Style = 'Marquee'

    $wc = New-Object System.Net.WebClient
    $wc.Headers.Add('User-Agent', $script:UserAgent)
    $wc.Headers.Add('Accept', 'application/vnd.github+json')
    $script:ActiveClient = $wc

    $wc.add_DownloadStringCompleted({
        param($sender, $e)
        $progress.Style = 'Blocks'
        $progress.Value = 0
        if ($e.Error) {
            $lblLatVal.Text = 'Could not reach GitHub (offline or rate-limited)'
            $lblLatVal.ForeColor = $colMuted
            $lblStatus.Text = "Update check failed: $($e.Error.Message)"
            if (Test-Path -LiteralPath (Join-Path $script:LocalFiles 'd3d9.dll')) {
                $txtNotes.Text = "Offline mode. Local bundled mod files were found in:`r`n$script:LocalFiles`r`n`r`nClick 'Install Local ZIP...' or run 'Install Mirrors Edge VR.bat' to install offline."
            } else {
                $txtNotes.Text = "Unable to check GitHub releases right now.`r`nYou can still launch the game or install a local release ZIP."
            }
            Refresh-Status
            return
        }
        try {
            $rel = Parse-GitHubReleasesJson $e.Result
            $script:LatestRelease = $rel
            if ($rel) {
                $sizeTxt = if ($rel.zipSize -gt 0) { "  ($([math]::Round($rel.zipSize / 1MB, 2)) MB)" } else { '' }
                $txtNotes.Text = "$($rel.name) [$($rel.tag)]$sizeTxt`r`n" +
                                 "------------------------------------------------------------`r`n" +
                                 ($rel.body -replace "`r?`n", "`r`n")
                $lblStatus.Text = if ($rel.zipUrl) { "Latest release found: $($rel.tag)." } else { "Release $($rel.tag) has no ZIP asset attached yet." }
            } else {
                $lblLatVal.Text = 'No published releases found yet'
                $lblLatVal.ForeColor = $colMuted
                $txtNotes.Text = "No releases are published on $script:RepoUrl yet."
                $lblStatus.Text = 'No GitHub releases found.'
            }
        } catch {
            $lblLatVal.Text = 'Failed to parse GitHub response'
            $lblStatus.Text = $_.Exception.Message
        }
        Refresh-Status
    })

    try {
        $wc.DownloadStringAsync([Uri]$script:ReleasesApi)
    } catch {
        $progress.Style = 'Blocks'
        $lblStatus.Text = $_.Exception.Message
    }
}

function Start-DownloadAndInstall {
    if ($script:Busy) { return }
    if (-not $script:State.gameBinDir -or -not (Test-Path -LiteralPath (Join-Path $script:State.gameBinDir 'MirrorsEdge.exe'))) {
        if (-not (Pick-GameFolder)) { return }
    }
    if (-not $script:LatestRelease) {
        Start-UpdateCheck
        return
    }
    $rel = $script:LatestRelease
    if (-not $rel.zipUrl) {
        Start-Process $rel.htmlUrl
        return
    }
    if (Test-GameRunning) {
        [System.Windows.Forms.MessageBox]::Show(
            "Mirror's Edge is currently running.`nPlease close the game before updating.",
            "Mirror's Edge VR", 'OK', 'Warning'
        ) | Out-Null
        return
    }

    $dlPath = Join-Path ([System.IO.Path]::GetTempPath()) ("MirrorsEdgeVR-" + ($rel.tag -replace '[^A-Za-z0-9._-]', '_') + '.zip')
    if (Test-Path -LiteralPath $dlPath) { Remove-Item -Force -LiteralPath $dlPath -ErrorAction SilentlyContinue }

    # Store in $script: scope so PowerShell 5.1 WinForms/WebClient async event handlers see them.
    $script:DownloadRelease = $rel
    $script:DownloadZipPath = $dlPath

    Set-Busy $true "Downloading $($rel.zipName)..."
    $progress.Style = 'Blocks'
    $progress.Value = 0

    $wc = New-Object System.Net.WebClient
    $wc.Headers.Add('User-Agent', $script:UserAgent)
    $script:ActiveClient = $wc

    $wc.add_DownloadProgressChanged({
        param($sender, $e)
        $pct = [Math]::Max(0, [Math]::Min(100, $e.ProgressPercentage))
        $progress.Value = $pct
        $gotMb = [math]::Round($e.BytesReceived / 1MB, 2)
        $totMb = if ($e.TotalBytesToReceive -gt 0) { [math]::Round($e.TotalBytesToReceive / 1MB, 2) } else { 0 }
        $zName = if ($script:DownloadRelease) { $script:DownloadRelease.zipName } else { 'update' }
        $lblStatus.Text = if ($totMb -gt 0) { "Downloading $zName... $gotMb / $totMb MB ($pct%)" } else { "Downloading $zName... $gotMb MB" }
    })

    $wc.add_DownloadFileCompleted({
        param($sender, $e)
        $zipFile = $script:DownloadZipPath
        $dlRel   = $script:DownloadRelease
        $tag     = if ($dlRel) { $dlRel.tag } else { 'latest' }
        try {
            if ($e.Cancelled) {
                Set-Busy $false 'Download cancelled.'
                return
            }
            if ($e.Error) {
                throw $e.Error
            }
            if (-not $zipFile -or -not (Test-Path -LiteralPath $zipFile)) {
                throw "Downloaded archive not found."
            }
            $lblStatus.Text = "Installing $tag into $($script:State.gameBinDir)..."
            $progress.Style = 'Marquee'
            [System.Windows.Forms.Application]::DoEvents()

            Install-FromZip -zipPath $zipFile -binDir $script:State.gameBinDir -versionLabel $tag
            $progress.Style = 'Blocks'
            $progress.Value = 100
            Set-Busy $false "Installed $tag successfully (mevr.ini preserved)."
            Refresh-Status
            [System.Windows.Forms.MessageBox]::Show(
                "Mirror's Edge VR $tag has been installed!`n`nFolder: $($script:State.gameBinDir)`nYour existing mevr.ini settings were preserved.",
                "Update Complete", 'OK', 'Information'
            ) | Out-Null
        } catch {
            $progress.Style = 'Blocks'
            $progress.Value = 0
            Set-Busy $false "Update failed: $($_.Exception.Message)"
            [System.Windows.Forms.MessageBox]::Show(
                "Update failed:`n$($_.Exception.Message)",
                "Mirror's Edge VR", 'OK', 'Error'
            ) | Out-Null
        } finally {
            if ($zipFile -and (Test-Path -LiteralPath $zipFile)) {
                Remove-Item -Force -LiteralPath $zipFile -ErrorAction SilentlyContinue
            }
        }
    })

    try {
        $wc.DownloadFileAsync([Uri]$rel.zipUrl, $dlPath)
    } catch {
        Set-Busy $false "Download failed: $($_.Exception.Message)"
    }
}

# ---- Button Events ----

$btnBrowse.Add_Click({ Pick-GameFolder | Out-Null })

$btnUpdate.Add_Click({ Start-DownloadAndInstall })

$btnPlay.Add_Click({
    if ($script:Busy) { return }
    $bin = $script:State.gameBinDir
    if (-not $bin -or -not (Test-Path -LiteralPath (Join-Path $bin 'MirrorsEdge.exe'))) {
        if (-not (Pick-GameFolder)) { return }
        $bin = $script:State.gameBinDir
    }
    $st = Get-InstalledStatus $bin
    if (-not $st.installed) {
        # Offer local bundled install if files\d3d9.dll sits beside the launcher, else GitHub update.
        if (Test-Path -LiteralPath (Join-Path $script:LocalFiles 'd3d9.dll')) {
            $ans = [System.Windows.Forms.MessageBox]::Show(
                "Mirror's Edge VR is not installed in:`n$bin`n`nInstall the bundled mod files now before launching?",
                "Mirror's Edge VR", 'YesNoCancel', 'Question'
            )
            if ($ans -eq 'Cancel') { return }
            if ($ans -eq 'Yes') {
                try {
                    Install-FromExtractedDir -extractRoot $script:ScriptDir -binDir $bin -versionLabel 'Bundled local build'
                    Refresh-Status
                } catch {
                    [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, "Mirror's Edge VR", 'OK', 'Error') | Out-Null
                    return
                }
            }
        } else {
            $ans = [System.Windows.Forms.MessageBox]::Show(
                "Mirror's Edge VR is not installed yet.`n`nDownload and install the latest release from GitHub now?",
                "Mirror's Edge VR", 'YesNo', 'Question'
            )
            if ($ans -eq 'Yes') { Start-DownloadAndInstall }
            return
        }
    }

    # Warn if SteamVR isn't running, without blocking Virtual Desktop / other runtimes.
    $vrRunning = [bool](Get-Process -Name 'vrmonitor','vrserver','VirtualDesktop.Streamer' -ErrorAction SilentlyContinue)
    if (-not $vrRunning) {
        $vrAns = [System.Windows.Forms.MessageBox]::Show(
            "SteamVR does not appear to be running yet.`n`nClick Yes to start SteamVR and launch Mirror's Edge, No to launch Mirror's Edge anyway, or Cancel.",
            "Mirror's Edge VR", 'YesNoCancel', 'Question'
        )
        if ($vrAns -eq 'Cancel') { return }
        if ($vrAns -eq 'Yes') {
            try { Start-Process 'steam://rungameid/250820' } catch {}
            Start-Sleep -Seconds 2
        }
    }

    try {
        $lblStatus.Text = "Launching Mirror's Edge..."
        if ($bin -match '(?i)steamapps') {
            Start-Process 'steam://rungameid/17410'
        } else {
            Start-Process -FilePath (Join-Path $bin 'MirrorsEdge.exe') -WorkingDirectory $bin
        }
    } catch {
        [System.Windows.Forms.MessageBox]::Show(
            "Could not launch Mirror's Edge:`n$($_.Exception.Message)",
            "Mirror's Edge VR", 'OK', 'Error'
        ) | Out-Null
    }
})

$btnLocalZip.Add_Click({
    if ($script:Busy) { return }
    if (-not $script:State.gameBinDir -or -not (Test-Path -LiteralPath (Join-Path $script:State.gameBinDir 'MirrorsEdge.exe'))) {
        if (-not (Pick-GameFolder)) { return }
    }
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Title = "Select a Mirror's Edge VR release ZIP"
    $dlg.Filter = 'ZIP Archives (*.zip)|*.zip|All files (*.*)|*.*'
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return }
    try {
        Set-Busy $true "Installing from $(Split-Path -Leaf $dlg.FileName)..."
        $label = [System.IO.Path]::GetFileNameWithoutExtension($dlg.FileName)
        Install-FromZip -zipPath $dlg.FileName -binDir $script:State.gameBinDir -versionLabel $label
        Set-Busy $false "Installed from local ZIP ($label)."
        Refresh-Status
        [System.Windows.Forms.MessageBox]::Show(
            "Installed from:`n$($dlg.FileName)`n`nYour existing mevr.ini settings were preserved.",
            "Install Complete", 'OK', 'Information'
        ) | Out-Null
    } catch {
        Set-Busy $false "Install failed: $($_.Exception.Message)"
        [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, "Mirror's Edge VR", 'OK', 'Error') | Out-Null
    }
})

$btnSettings.Add_Click({
    $bin = $script:State.gameBinDir
    if (-not $bin -or -not (Test-Path -LiteralPath $bin)) {
        if (-not (Pick-GameFolder)) { return }
        $bin = $script:State.gameBinDir
    }
    $ini = Join-Path $bin 'mevr.ini'
    $ex  = Join-Path $bin 'mevr.ini.example'
    if (-not (Test-Path -LiteralPath $ini)) {
        if (Test-Path -LiteralPath $ex) {
            Copy-Item -LiteralPath $ex -Destination $ini
        } else {
            [System.Windows.Forms.MessageBox]::Show(
                "No mevr.ini found yet. Install the mod or launch the game once to create it.",
                "Mirror's Edge VR", 'OK', 'Information'
            ) | Out-Null
            return
        }
    }
    Start-Process 'notepad.exe' -ArgumentList "`"$ini`""
})

$btnLogs.Add_Click({
    if (-not (Test-Path -LiteralPath $script:AppDataDir)) {
        New-Item -ItemType Directory -Force -Path $script:AppDataDir | Out-Null
    }
    Start-Process 'explorer.exe' -ArgumentList "`"$script:AppDataDir`""
})

$btnUninstall.Add_Click({
    if ($script:Busy) { return }
    $bin = $script:State.gameBinDir
    if (-not $bin -or -not (Test-Path -LiteralPath $bin)) {
        if (-not (Pick-GameFolder)) { return }
        $bin = $script:State.gameBinDir
    }
    if (Test-GameRunning) {
        [System.Windows.Forms.MessageBox]::Show(
            "Mirror's Edge is running. Close the game before uninstalling.",
            "Mirror's Edge VR", 'OK', 'Warning'
        ) | Out-Null
        return
    }
    $confirm = [System.Windows.Forms.MessageBox]::Show(
        "Remove Mirror's Edge VR from:`n`n$bin`n`nYour vanilla game files will not be touched.",
        "Confirm Uninstall", 'YesNo', 'Question'
    )
    if ($confirm -ne 'Yes') { return }
    try {
        foreach ($f in @('d3d9.dll', 'openxr_loader.dll', 'mevr.ini.example')) {
            $p = Join-Path $bin $f
            if (Test-Path -LiteralPath $p) { Remove-Item -Force -LiteralPath $p }
        }
        $ini = Join-Path $bin 'mevr.ini'
        if (Test-Path -LiteralPath $ini) {
            $delIni = [System.Windows.Forms.MessageBox]::Show(
                "Also delete your saved VR settings (mevr.ini)?`n`nClick No to keep them for future updates.",
                "Uninstall", 'YesNo', 'Question'
            )
            if ($delIni -eq 'Yes') { Remove-Item -Force -LiteralPath $ini }
        }
        $script:State.installedVersion = ''
        $script:State.installedDllHash = ''
        Save-LauncherState
        Refresh-Status
        $lblStatus.Text = "Uninstalled from $bin."
        [System.Windows.Forms.MessageBox]::Show("Mirror's Edge VR has been uninstalled.", "Uninstall Complete", 'OK', 'Information') | Out-Null
    } catch {
        [System.Windows.Forms.MessageBox]::Show("Uninstall failed:`n$($_.Exception.Message)", "Mirror's Edge VR", 'OK', 'Error') | Out-Null
    }
})

$btnResetTd.Add_Click({
    if ($script:Busy) { return }
    if (Test-GameRunning) {
        [System.Windows.Forms.MessageBox]::Show(
            "Mirror's Edge is running. Close the game before resetting TdEngine.ini.",
            "Mirror's Edge VR", 'OK', 'Warning'
        ) | Out-Null
        return
    }
    $tdPath = Find-TdEngineIni
    if (-not $tdPath) {
        [System.Windows.Forms.MessageBox]::Show(
            "No TdEngine.ini was found in your Documents\EA Games\Mirror's Edge\TdGame\Config folder.`n`nIt is either already reset or Mirror's Edge hasn't been launched yet (the game creates a fresh one automatically on launch).",
            "Reset TdEngine.ini", 'OK', 'Information'
        ) | Out-Null
        return
    }
    $ans = [System.Windows.Forms.MessageBox]::Show(
        "Reset Mirror's Edge's user graphics config (TdEngine.ini)?`n`n" +
        "File: $tdPath`n`n" +
        "Why this is recommended:`n" +
        "Old resolution, FOV, framerate, or PhysX tweaks in TdEngine.ini can cause black screens, stretched views, or startup/chapter freezes in VR.`n`n" +
        "Your current file will be backed up beside it (.bak) and Mirror's Edge will generate a clean default on next launch. Your save games and mevr.ini are NOT touched.",
        "Reset TdEngine.ini (Recommended)", 'YesNo', 'Question'
    )
    if ($ans -ne 'Yes') { return }
    try {
        $stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
        $bak = "$tdPath.bak-$stamp"
        Copy-Item -Force -LiteralPath $tdPath -Destination $bak
        Remove-Item -Force -LiteralPath $tdPath
        $lblStatus.Text = "Reset TdEngine.ini (backup saved as $(Split-Path -Leaf $bak))."
        [System.Windows.Forms.MessageBox]::Show(
            "TdEngine.ini has been reset!`n`nBackup saved to:`n$bak`n`nMirror's Edge will create a clean TdEngine.ini the next time you launch it.",
            "TdEngine.ini Reset Complete", 'OK', 'Information'
        ) | Out-Null
    } catch {
        [System.Windows.Forms.MessageBox]::Show(
            "Could not reset TdEngine.ini:`n$($_.Exception.Message)",
            "Mirror's Edge VR", 'OK', 'Error'
        ) | Out-Null
    }
})

$lnkGitHub.Add_LinkClicked({ Start-Process $script:ReleasesUrl })

$form.Add_Shown({
    Refresh-Status
    Start-UpdateCheck
})

[void]$form.ShowDialog()
