# Builds the FFmpeg that gsr-win uses into third_party\ffmpeg (called by setup.ps1).
#
#   powershell -ExecutionPolicy Bypass -File ffmpeg\build_ffmpeg.ps1 [-Keep] [-Msys <dir>]
#
# Why build it: prebuilt FFmpeg packages use NVIDIA's newest encoder headers,
# so their NVENC needs the newest driver (610+ in late 2026), which only RTX 20 /
# GTX 16 and newer cards get. Built against older headers, the same encoders
# run on far older cards:
#   main build   - headers n12.0 (driver 522.25+): GTX 750 / 900 / 10 / 16, every
#                  RTX, with AV1 on RTX 40 and newer.
#   legacy build - headers n11.1 (driver 471.41+): adds the GTX 600 / 700
#                  (Kepler) cards, whose last driver is 474. Only its avcodec DLL
#                  is kept, as bin\legacy\avcodec-63.dll; gsr-win loads it when
#                  the driver is too old for the main one (src\ffmpeg_loader.cpp).
# Both include AMD's AMF encoders (Radeon RX 400 and newer, Ryzen APUs).
#
# Needs Visual Studio 2022 (Build Tools) with the C++ workload, and MSYS2 for
# FFmpeg's configure script: -Msys, $env:MSYS2_ROOT or C:\msys64 when present
# (GitHub's Windows runners have it), otherwise a pinned MSYS2 is downloaded
# into the work folder. Everything downloaded is checked against a pinned
# SHA-256. The work folder (third_party\ffmpeg-build: MSYS2, sources, build
# trees) is deleted afterwards unless -Keep is given.
param([switch]$Keep, [string]$Msys)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$root = Split-Path $PSScriptRoot -Parent
$tp = Join-Path $root "third_party"
$realWork = Join-Path $tp "ffmpeg-build"
$out = Join-Path $tp "ffmpeg"
New-Item -ItemType Directory -Force "$realWork\downloads" | Out-Null
# FFmpeg's configure and make can't cope with spaces in paths, so the work folder
# is reached through a junction in %TEMP% (a path without spaces).
$work = Join-Path $env:TEMP "gsr-ffmpeg-build"
if (Test-Path $work) { cmd /c rmdir "$work" | Out-Null }  # rmdir removes the junction, not its target
New-Item -ItemType Junction -Path $work -Target $realWork | Out-Null
if ($work -match " ") { throw "The temp folder path has spaces ($work); set TEMP to a folder without spaces." }
$dl = Join-Path $work "downloads"

$FFmpegVersion = "9.1"
$Downloads = @(
    @{ File = "ffmpeg-$FFmpegVersion.tar.xz"; Url = "https://ffmpeg.org/releases/ffmpeg-$FFmpegVersion.tar.xz"
       Sha = "1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433" },
    @{ File = "nv-codec-headers-n12.0.16.2.tar.gz"; Url = "https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/n12.0.16.2.tar.gz"
       Sha = "13b4d5d1f8781980629518977f15546c007d7331727b0c62e6be3b77f0e92297" },
    @{ File = "nv-codec-headers-n11.1.5.4.tar.gz"; Url = "https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/n11.1.5.4.tar.gz"
       Sha = "cbad7c68365ae50b03fe4cfbea05975c94406bdcc0a995bd094a3ea355656ffb" },
    @{ File = "AMF-headers-v1.5.3.tar.gz"; Url = "https://github.com/GPUOpen-LibrariesAndSDKs/AMF/releases/download/v1.5.3/AMF-headers-v1.5.3.tar.gz"
       Sha = "0f521ad98041f8001147cded4a660127f18b1c27a801a5cd691bda1fa48381be" }
)
$MsysDownload = @{ File = "msys2-base-x86_64-20261120.sfx.exe"; Url = "https://github.com/msys2/msys2-installer/releases/download/2026-11-20/msys2-base-x86_64-20261120.sfx.exe"
                   Sha = "4f6dadfdb2c9be5fc1938e30b635cb72bb4344c35e8b6fd225bc3250fcab5897" }

function Get-Pinned($d) {
    $path = Join-Path $dl $d.File
    if (-not (Test-Path $path)) {
        Write-Host "  downloading $($d.Url)"
        Invoke-WebRequest -Uri $d.Url -OutFile $path -UseBasicParsing -UserAgent "gsr-win-build"
    }
    $hash = (Get-FileHash $path -Algorithm SHA256).Hash
    if ($hash -ne $d.Sha.ToUpper()) {
        Remove-Item $path
        throw "Checksum mismatch for $($d.File) (got $hash). The download was removed; try again."
    }
    return $path
}

function Expand-Tar([string]$archive, [string]$dest) {
    New-Item -ItemType Directory -Force $dest | Out-Null
    & tar.exe -xf $archive -C $dest
    if ($LASTEXITCODE -ne 0) { throw "couldn't unpack $archive" }
    return (Get-ChildItem $dest -Directory | Select-Object -First 1).FullName
}

# ---- MSYS2 (bash, make, pkg-config for FFmpeg's configure) ---------------------
if (-not $Msys) { $Msys = $env:MSYS2_ROOT }
if (-not $Msys -and (Test-Path "C:\msys64\usr\bin\bash.exe")) { $Msys = "C:\msys64" }
if (-not $Msys) {
    $Msys = Join-Path $work "msys64"
    if (-not (Test-Path "$Msys\usr\bin\bash.exe")) {
        Write-Host "MSYS2 (portable, in the work folder)"
        $sfx = Get-Pinned $MsysDownload
        & $sfx -y "-o$work" | Out-Null
        if (-not (Test-Path "$Msys\usr\bin\bash.exe")) { throw "MSYS2 didn't unpack into $Msys" }
        # First start sets up the keyring and home folder.
        & "$Msys\usr\bin\bash.exe" -lc "true" | Out-Null
    }
}
$bash = "$Msys\usr\bin\bash.exe"
Write-Host "MSYS2: $Msys"
& $bash -lc "pacman -S --noconfirm --needed make pkgconf diffutils > /dev/null 2>&1"
if ($LASTEXITCODE -ne 0) { throw "pacman couldn't install make / pkgconf / diffutils" }

# ---- Visual C++ environment (cl, link, lib), inherited by MSYS2 -----------------
$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;" + $env:PATH  # vcvars looks for vswhere on PATH
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio 2022 with the C++ tools wasn't found." }
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match "^([^=]+)=(.*)$") { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
}
$env:MSYS2_PATH_TYPE = "inherit"
$env:CHERE_INVOKING = "1"
$env:MSYSTEM = "MSYS"

# ---- Sources ---------------------------------------------------------------------
Write-Host "FFmpeg $FFmpegVersion sources"
$src = Join-Path $work "src"
if (Test-Path $src) { Remove-Item -Recurse -Force $src }
$ffmpegSrc = Expand-Tar (Get-Pinned $Downloads[0]) "$src\ffmpeg"
$nv12 = Expand-Tar (Get-Pinned $Downloads[1]) "$src\nv12"
$nv11 = Expand-Tar (Get-Pinned $Downloads[2]) "$src\nv11"
$amf = Expand-Tar (Get-Pinned $Downloads[3]) "$src\amf"

function To-Msys([string]$p) { return (& $bash -lc "cygpath -u '$($p -replace "'", "'\''")'").Trim() }
$script = To-Msys (Join-Path $PSScriptRoot "build.sh")

function Build-Variant([string]$name, [string]$nvSrc) {
    Write-Host "Building FFmpeg ($name)..."
    $bld = Join-Path $work "build-$name"
    $prefix = Join-Path $work "out-$name"
    foreach ($d in $bld, $prefix) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
    $bashArgs = @($script, (To-Msys $ffmpegSrc), (To-Msys $nvSrc), (To-Msys $amf), (To-Msys $bld), (To-Msys $prefix)) | ForEach-Object { "'$_'" }
    & $bash -lc ("bash " + ($bashArgs -join " ")) | ForEach-Object { Write-Host "    $_" }  # printed, not returned
    if ($LASTEXITCODE -ne 0) { throw "FFmpeg ($name) failed to build; see $bld\ffmpeg\*.log" }
    return $prefix
}
$main = Build-Variant "main" $nv12
$legacy = Build-Variant "legacy" $nv11

# ---- Result: third_party\ffmpeg (include, lib, bin, bin\legacy) -------------------
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force "$out\bin\legacy", "$out\lib" | Out-Null
Copy-Item -Recurse "$main\include" "$out\include"
Copy-Item "$main\bin\*.dll" "$out\bin"
# The MSVC toolchain puts the import libraries in bin\ (as name.lib).
Get-ChildItem "$main\bin\*.lib", "$main\lib\*.lib" -ErrorAction SilentlyContinue | Copy-Item -Destination "$out\lib"
Copy-Item "$legacy\bin\avcodec-*.dll" "$out\bin\legacy"
Copy-Item "$ffmpegSrc\COPYING.LGPLv2.1", "$ffmpegSrc\LICENSE.md" "$out" -ErrorAction SilentlyContinue
@"
FFmpeg $FFmpegVersion built by ffmpeg\build_ffmpeg.ps1 (LGPL-2.1+, no GPL or nonfree parts).
bin\           main build, NVIDIA headers n12.0.16.2 (driver 522.25+), AMF headers v1.5.3
bin\legacy\    avcodec only, NVIDIA headers n11.1.5.4 (driver 471.41+), same AMF headers
Built $(Get-Date -Format "yyyy-MM-dd HH:mm") with $(Split-Path $vs -Leaf).
"@ | Set-Content "$out\BUILD.txt" -Encoding utf8
Get-ChildItem "$out\bin", "$out\bin\legacy", "$out\lib" -File | ForEach-Object { "  {0,-30} {1,8:N1} MB" -f $_.Name, ($_.Length / 1MB) }

cmd /c rmdir "$work" | Out-Null  # the junction only
if (-not $Keep) {
    Write-Host "Removing the work folder $realWork"
    Remove-Item -Recurse -Force $realWork
}
Write-Host "FFmpeg ready in $out"
