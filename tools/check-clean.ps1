# Scans all tracked and non-ignored files in this repository for machine-local paths,
# personal info, private repo references, or unignored build binaries.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$patterns = @(
    @{ Name = 'Windows user profile path'; Rx = '(?i)[A-Z]:\\Users\\[A-Za-z0-9._-]+' }
    @{ Name = 'absolute Windows path';     Rx = '(?i)(?<![A-Za-z0-9])[A-Z]:\\[A-Za-z0-9._-]+\\' }
    @{ Name = 'UNIX home path';            Rx = '(?i)/(home|Users)/[a-z0-9._-]+/' }
    @{ Name = 'email address';             Rx = '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}' }
    @{ Name = 'GitHub URL';                Rx = '(?i)github\.com[/:][A-Za-z0-9-]+' }
    @{ Name = 'private dev reference';     Rx = '(?i)(Mirrors-Edge-VR-Mod-Dev|cleanroom|fear-vr-addendum)' }
    @{ Name = 'cloud sync folder';         Rx = '(?i)(OneDrive|Dropbox|iCloud Drive|Google Drive)' }
)

$allow = @(
    @{ Rx = '(?i)github\.com/(EliotVU|yole|softsoundd|TsudaKageyu|KhronosGroup|letsgosportsteam|PerpetualPerspective|repos)'; Why = 'public/third-party/this repo URL or GitHub API' }
    @{ Rx = '(?i)^X:\\path\\'; Why = 'placeholder in paths.local.ps1.example' }
    @{ Rx = '(?i)nvidia\.com'; Why = 'vendor URL' }
)

$files = git -C $root ls-files --cached --others --exclude-standard
if (-not $files) { throw 'no files to check - is this a git repository?' }

$findings = @()
foreach ($rel in $files) {
    $full = Join-Path $root $rel
    if (-not (Test-Path -LiteralPath $full)) { continue }
    if ($rel -match '(?i)tools/check-clean\.ps1$') { continue }
    if ($rel -match '(?i)\.(dll|exe|obj|lib|exp|pdb|ilk|png|jpg|ico|zip)$') {
        $findings += [pscustomobject]@{ File = $rel; Line = 0; Kind = 'UNIGNORED BINARY'; Match = $rel }
        continue
    }
    $text = Get-Content -LiteralPath $full -Raw -ErrorAction SilentlyContinue
    if (-not $text) { continue }
    foreach ($p in $patterns) {
        foreach ($m in [regex]::Matches($text, $p.Rx)) {
            if ($p.Name -eq 'cloud sync folder' -and $m.Value -eq 'OneDrive' -and $rel -in @('src/build.ps1','src/d3d9.cpp')) { continue }
            $ok = $false
            foreach ($a in $allow) { if ($m.Value -match $a.Rx) { $ok = $true; break } }
            if (-not $ok) {
                $line = ($text.Substring(0, $m.Index) -split "`n").Count
                $findings += [pscustomobject]@{ File = $rel; Line = $line; Kind = $p.Name; Match = $m.Value }
            }
        }
    }
}

if ($findings) {
    Write-Host ''
    Write-Host 'PERSONAL / PRIVATE / BINARY FINDINGS - do not push:' -ForegroundColor Red
    $findings | Sort-Object File, Line | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
    exit 1
}

Write-Host "clean - $($files.Count) non-ignored files scanned, nothing personal or private found." -ForegroundColor Green
