# Builds everything and the installer:
#   build\gsr-win.exe (+ FFmpeg DLLs), widget\out\GsrWidget.msix,
#   build\tools\hotkey_owner, dist\GPU-Screen-Recorder-Setup-<version>.exe
# The version comes from src\version.h (change it there).
# Usage:  powershell -ExecutionPolicy Bypass -File build_all.ps1
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot

$m = Select-String -Path "$root\src\version.h" -Pattern '#define GSR_VERSION_STR "([0-9]+\.[0-9]+\.[0-9]+)"'
if (-not $m) { throw "GSR_VERSION_STR not found in src\version.h" }
$Version = $m.Matches[0].Groups[1].Value
Write-Host "Version $Version"

Write-Host "== App"
& "$root\build.ps1"

Write-Host "== Game Bar widget"
& "$root\widget\build_widget.ps1" -Version "$Version.0"

Write-Host "== Tools"
& "$root\tools\hotkey_owner\build.ps1"

Write-Host "== Installer"
$iscc = Join-Path $root "third_party\innosetup\ISCC.exe"
if (-not (Test-Path $iscc)) { throw "Inno Setup not found at $iscc" }
& $iscc /Q "/DAppVersion=$Version" "$root\installer\gsr-win.iss"
if ($LASTEXITCODE -ne 0) { throw "installer build failed" }
Write-Host "Built: $root\dist\GPU-Screen-Recorder-Setup-$Version.exe"
