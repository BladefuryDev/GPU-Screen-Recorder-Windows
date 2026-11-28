# Downloads the third-party pieces the build needs into third_party\ (they are
# not kept in git: too large for GitHub, and the Microsoft SDKs are fetched from
# NuGet rather than re-hosted). Run once after cloning, then build_all.ps1.
#
#   powershell -ExecutionPolicy Bypass -File setup.ps1 [-Force]
#
# Every download is checked against a pinned SHA-256. FFmpeg is built from source
# by ffmpeg\build_ffmpeg.ps1 (needs MSYS2: found or fetched, then removed again).
param([switch]$Force)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue" # Invoke-WebRequest is very slow with the progress bar
$root = $PSScriptRoot
$tp = Join-Path $root "third_party"
$dl = Join-Path $tp "_downloads"
New-Item -ItemType Directory -Force $tp, $dl | Out-Null

function Get-File([string]$url, [string]$file, [string]$sha256) {
    $path = Join-Path $dl $file
    if (-not (Test-Path $path)) {
        Write-Host "  downloading $url"
        Invoke-WebRequest -Uri $url -OutFile $path -UseBasicParsing
    }
    $hash = (Get-FileHash $path -Algorithm SHA256).Hash
    if ($sha256 -and $hash -ne $sha256.ToUpper()) {
        Remove-Item $path
        throw "Checksum mismatch for $file (got $hash). The download was removed; try again."
    }
    return $path
}

function Expand-Into([string]$zip, [string]$dest) {
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    $tmp = "$dest._tmp"
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    Expand-Archive -Path $zip -DestinationPath $tmp
    return $tmp
}

# ---- FFmpeg 9.1, built here (NVENC for older drivers + AMD AMF) ----------------
# See ffmpeg\build_ffmpeg.ps1 for why it's built rather than downloaded.
$ffmpeg = Join-Path $tp "ffmpeg"
if ($Force -or -not (Test-Path "$ffmpeg\bin\legacy\avcodec-63.dll")) {
    Write-Host "FFmpeg 9.1 (building, a few minutes)"
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root "ffmpeg\build_ffmpeg.ps1")
    if ($LASTEXITCODE -ne 0) { throw "FFmpeg build failed" }
}

# ---- Microsoft WebView2 SDK (settings window) ----------------------------------
$wv = Join-Path $tp "webview2"
if ($Force -or -not (Test-Path "$wv\pkg\build\native\include\WebView2.h")) {
    Write-Host "WebView2 SDK 1.0.4370.26"
    $pkg = Get-File "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4370.26/microsoft.web.webview2.1.0.4370.26.nupkg" `
                    "microsoft.web.webview2.1.0.4370.26.zip" "1c0dacac84b70109b3fd42f90c53a0ba942abc3a87590d7a4e0ccd86e4a06cf4"
    $tmp = Expand-Into $pkg "$wv\pkg"
    New-Item -ItemType Directory -Force $wv | Out-Null
    Move-Item $tmp "$wv\pkg"
}

# ---- Microsoft Xbox Game Bar SDK (widget) --------------------------------------
$xgb = Join-Path $tp "xboxgamebar"
if ($Force -or -not (Test-Path "$xgb\pkg\lib\uap10.0\Microsoft.Gaming.XboxGameBar.winmd")) {
    Write-Host "Xbox Game Bar SDK 7.3.2607010"
    $pkg = Get-File "https://www.nuget.org/api/v2/package/Microsoft.Gaming.XboxGameBar/7.3.2607010" `
                    "microsoft.gaming.xboxgamebar.7.3.2607010.zip" "20230e0a1544ebb391764e13cdbaa1eda86239968444b599fcc9fa1e3d748ff1"
    $tmp = Expand-Into $pkg "$xgb\pkg"
    New-Item -ItemType Directory -Force $xgb | Out-Null
    Move-Item $tmp "$xgb\pkg"
    # Generated headers belong to the old SDK copy; the widget build regenerates them.
    Remove-Item -Recurse -Force "$xgb\gen", "$xgb\gen_private" -ErrorAction SilentlyContinue
}

# ---- Inno Setup 6.7.3, portable (installer) ------------------------------------
$inno = Join-Path $tp "innosetup"
if ($Force -or -not (Test-Path "$inno\ISCC.exe")) {
    Write-Host "Inno Setup 6.7.3 (portable)"
    $exe = Get-File "https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe" `
                    "innosetup-6.7.3.exe" "9c73c3bae7ed48d44112a0f48e66742c00090bdb5bef71d9d3c056c66e97b732"
    $p = Start-Process $exe -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER', '/PORTABLE=1', "/DIR=`"$inno`"", '/NOICONS') -Wait -PassThru
    if ($p.ExitCode -ne 0 -or -not (Test-Path "$inno\ISCC.exe")) { throw "Inno Setup install failed ($($p.ExitCode))" }
}

Write-Host "third_party is ready. Next: powershell -ExecutionPolicy Bypass -File build_all.ps1"
