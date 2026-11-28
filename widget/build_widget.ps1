# Builds the Game Bar widget package: widget\out\GsrWidget.msix (unsigned).
# Needs Visual Studio 2022 Build Tools (C++) and the Windows 10/11 SDK; no UWP workload.
# Install (Windows 11, one administrator prompt):  .\install_widget.ps1
param([string]$Version = "0.1.0.0")
$ErrorActionPreference = "Stop"
# vcvars looks for vswhere on PATH
$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;" + $env:PATH
$here = $PSScriptRoot
$sdkDir = Join-Path $here "..\third_party\xboxgamebar"
$pkg = Join-Path $sdkDir "pkg"
$gen = Join-Path $sdkDir "gen"
$out = Join-Path $here "out"
$layout = Join-Path $out "layout"

# Windows SDK tools (newest installed version).
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$sdkVer = (Get-ChildItem $kits -Directory | Where-Object { $_.Name -match '^10\.' } | Sort-Object Name -Descending | Select-Object -First 1).Name
$sdkBin = Join-Path $kits "$sdkVer\x64"

# C++/WinRT headers for Windows + the Game Bar SDK (once).
if (-not (Test-Path "$gen\winrt\Microsoft.Gaming.XboxGameBar.h")) {
    & "$sdkBin\cppwinrt.exe" -in sdk -in "$pkg\lib\uap10.0\Microsoft.Gaming.XboxGameBar.winmd" -ref "$pkg\private\Microsoft.Gaming.XboxGameBar.Private.winmd" -out $gen
    if ($LASTEXITCODE -ne 0) { throw "cppwinrt failed" }
}
# Headers for the SDK's private interfaces: only read for their interface ids.
$genPrivate = Join-Path $sdkDir "gen_private"
if (-not (Test-Path "$genPrivate\winrt")) {
    & "$sdkBin\cppwinrt.exe" -in "$pkg\private\Microsoft.Gaming.XboxGameBar.Private.winmd" -ref sdk -ref "$pkg\lib\uap10.0\Microsoft.Gaming.XboxGameBar.winmd" -out $genPrivate
    if ($LASTEXITCODE -ne 0) { throw "cppwinrt (private) failed" }
}

if (-not (Test-Path "$here\Assets\Square44x44Logo.png")) { python -I "$here\make_assets.py" $here }

Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $layout | Out-Null

# Compile + link as an AppContainer (UWP) exe.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$cl = "cl /nologo /utf-8 /std:c++20 /EHsc /permissive- /bigobj /O2 /MT /W3 /DUNICODE /D_UNICODE /DNOMINMAX /I`"$gen`" `"$here\main.cpp`" /Fo`"$out\\`" /Fe`"$layout\GsrWidget.exe`" /link /APPCONTAINER /SUBSYSTEM:WINDOWS WindowsApp.lib"
cmd /c "`"$vcvars`" >nul && $cl"
if ($LASTEXITCODE -ne 0) { throw "compile failed" }

# Layout: exe, SDK runtime, icons.
Copy-Item "$pkg\runtimes\win10-x64\native\Microsoft.Gaming.XboxGameBar.dll" $layout
Copy-Item "$pkg\lib\uap10.0\Microsoft.Gaming.XboxGameBar.winmd" $layout
# Metadata for Game Bar's private interfaces; Windows reads it to marshal calls to Game Bar.
Copy-Item "$pkg\private\Microsoft.Gaming.XboxGameBar.Private.winmd" $layout
Copy-Item "$pkg\runtimes\win10-x64\native\Microsoft.Gaming.XboxGameBar.pri" $layout
Copy-Item -Recurse "$here\Assets" "$layout\Assets"
Copy-Item -Recurse "$here\GameBar" "$layout\GameBar"

# Manifest: template + SDK class registrations + the SDK's proxy-stub block.
$classes = (Get-Content "$here\sdk_classes.txt" | Where-Object { $_ } | ForEach-Object { "        <ActivatableClass ActivatableClassId=`"$_`" ThreadingModel=`"both`" />" }) -join "`r`n"
python -I "$here\make_proxystub.py" "$pkg\readme.txt" $genPrivate "$out\proxystub.xml"
if ($LASTEXITCODE -ne 0) { throw "make_proxystub failed" }
$proxy = Get-Content "$out\proxystub.xml" -Raw
$manifest = (Get-Content "$here\AppxManifest.template.xml" -Raw).Replace('@SDK_CLASSES@', $classes).Replace('@SDK_PROXYSTUB@', $proxy).Replace('@VERSION@', $Version)
Set-Content -Path "$layout\AppxManifest.xml" -Value $manifest -Encoding UTF8

# resources.pri (indexes the icons).
&"$sdkBin\makepri.exe" createconfig /cf "$out\priconfig.xml" /dq en-US /o | Out-Null
& "$sdkBin\makepri.exe" new /pr $layout /cf "$out\priconfig.xml" /mn "$layout\AppxManifest.xml" /of "$layout\resources.pri" /o | Out-Null
if ($LASTEXITCODE -ne 0) { throw "makepri failed" }

& "$sdkBin\makeappx.exe" pack /d $layout /p "$out\GsrWidget.msix" /o | Out-Null
if ($LASTEXITCODE -ne 0) { throw "makeappx failed" }
Write-Host "Built: $out\GsrWidget.msix"
