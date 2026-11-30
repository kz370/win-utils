<# :
@echo off
setlocal
title Cargo Cleaner
set "SELF=%~f0"
set "START=%~1"
powershell -NoProfile -ExecutionPolicy Bypass -Command "iex ([IO.File]::ReadAllText($env:SELF))"
echo.
pause
exit /b
#>

$SkipAnywhere = 'node_modules', '.git', '.cargo', '.rustup', 'AppData', '$Recycle.Bin', 'System Volume Information'
$SkipAtDriveRoot = 'Windows', 'Program Files', 'Program Files (x86)', 'ProgramData'
$TauriConfigs = 'tauri.conf.json', 'tauri.conf.json5', 'Tauri.toml'

function Test-Excluded([string]$path) {
    foreach ($e in $Exclude) {
        if ($e -match '[\\:]') {
            if ($path -like $e -or $path -like "$e\*") { return $true }
        }
        elseif ([IO.Path]::GetFileName($path) -like $e) { return $true }
    }
    return $false
}

# True only for folders that are really Cargo output (so Maven etc. "target" folders are left alone)
function Test-CargoTarget([string]$dir) {
    if ([IO.File]::Exists("$dir\Cargo.toml")) { return $false }
    if ([IO.File]::Exists("$dir\.rustc_info.json")) { return $true }
    $tag = "$dir\CACHEDIR.TAG"
    if ([IO.File]::Exists($tag) -and (Select-String -LiteralPath $tag -Pattern 'cargo' -Quiet)) { return $true }
    if ([IO.Path]::GetFileName($dir) -ne 'target') { return $false }
    $parent = [IO.Path]::GetDirectoryName($dir)
    return [IO.File]::Exists("$parent\Cargo.toml") -or
           [IO.Directory]::Exists("$dir\debug\.fingerprint") -or
           [IO.Directory]::Exists("$dir\release\.fingerprint")
}

function Find-CargoTargets([string]$start) {
    $stack = [System.Collections.Generic.Stack[string]]::new()
    $stack.Push($start)
    while ($stack.Count -gt 0) {
        $dir = $stack.Pop()
        if (Test-Excluded $dir) { continue }
        if (Test-CargoTarget $dir) { $dir; continue }

        try { $subs = @([IO.Directory]::EnumerateDirectories($dir)) } catch { continue }
        $atDriveRoot = $dir -match '^[A-Za-z]:\\?$'
        foreach ($s in $subs) {
            $name = [IO.Path]::GetFileName($s)
            if ($SkipAnywhere -contains $name) { continue }
            if ($atDriveRoot -and $SkipAtDriveRoot -contains $name) { continue }
            try { $attr = [IO.File]::GetAttributes($s) } catch { continue }
            if ($attr -band [IO.FileAttributes]::ReparsePoint) { continue }
            $stack.Push($s)
        }
    }
}

function Get-Kind([string]$target) {
    $parent = [IO.Path]::GetDirectoryName($target)
    foreach ($c in $TauriConfigs) { if ([IO.File]::Exists("$parent\$c")) { return 'Tauri' } }
    if ([IO.File]::Exists("$parent\Cargo.toml")) { return 'Rust' }
    return 'Orphan'
}

function Get-DirSize([string]$path) {
    $sum = 0L
    try {
        foreach ($f in ([IO.DirectoryInfo]$path).EnumerateFiles('*', [IO.SearchOption]::AllDirectories)) { $sum += $f.Length }
    } catch { }
    return $sum
}

function Format-Size([long]$b) {
    if ($b -ge 1GB) { return '{0:N2} GB' -f ($b / 1GB) }
    if ($b -ge 1MB) { return '{0:N1} MB' -f ($b / 1MB) }
    return '{0:N0} KB' -f ($b / 1KB)
}

# ---------------- ask ----------------
$Root = $env:START
while ($true) {
    if (-not $Root) { $Root = Read-Host 'Enter a folder or drive (e.g. D or D:\Projects)' }
    $Root = "$Root".Trim().Trim('"')
    if ($Root -match '^[A-Za-z]:?$') { $Root = $Root.Substring(0,1) + ':\' }
    if ($Root -and (Test-Path -LiteralPath $Root -PathType Container)) { break }
    Write-Host "Not found: $Root" -ForegroundColor Red
    $Root = $null
}
$Root = (Resolve-Path -LiteralPath $Root).ProviderPath

$answer = Read-Host 'Folders to skip, comma separated (Enter for none)'
$Exclude = @($answer -split ',' | ForEach-Object { $_.Trim().Trim('"').Replace('/', '\').TrimEnd('\') } | Where-Object { $_ })

# ---------------- scan ----------------
Write-Host "`nScanning $Root ..." -ForegroundColor Cyan
$list = @(Find-CargoTargets $Root | ForEach-Object {
    $item = [pscustomobject]@{ Path = $_; Kind = (Get-Kind $_); Size = (Get-DirSize $_) }
    Write-Host ('{0,12}  {1,-6}  {2}' -f (Format-Size $item.Size), $item.Kind, $item.Path)
    $item
})

if ($list.Count -eq 0) { Write-Host 'No Cargo build folders found.' -ForegroundColor Green; return }

$total = ($list | Measure-Object Size -Sum).Sum
Write-Host ('-' * 60)
Write-Host ('{0} folder(s), {1} reclaimable' -f $list.Count, (Format-Size $total)) -ForegroundColor Green

if ((Read-Host "`nDelete all of the above? (y/N)") -notmatch '^(y|yes)$') {
    Write-Host 'Aborted. Nothing was deleted.' -ForegroundColor Yellow
    return
}

# ---------------- clean ----------------
foreach ($it in $list) {
    Write-Host "Deleting $($it.Path) ..." -NoNewline
    $long = if ($it.Path -match '^[A-Za-z]:') { '\\?\' + $it.Path } else { $it.Path }
    cmd /c "rd /s /q `"$long`"" 2>&1 | Out-Null
    if (Test-Path -LiteralPath $it.Path) { Write-Host ' failed (in use?)' -ForegroundColor Red }
    else { Write-Host ' done' -ForegroundColor Green }
}

# ---------------- verify ----------------
Write-Host "`nRe-scanning for remains..." -ForegroundColor Cyan
$left = @(Find-CargoTargets $Root)
$leftSize = 0L
foreach ($p in $left) {
    $s = Get-DirSize $p
    $leftSize += $s
    Write-Host ('{0,12}  {1}' -f (Format-Size $s), $p) -ForegroundColor Yellow
}
if ($left.Count -eq 0) { Write-Host 'Clean: no Cargo remains left.' -ForegroundColor Green }
else { Write-Host 'Close your IDE, "tauri dev" and any running build, then run this again.' -ForegroundColor Yellow }
Write-Host ('Freed about {0}' -f (Format-Size ([Math]::Max(0L, $total - $leftSize))))