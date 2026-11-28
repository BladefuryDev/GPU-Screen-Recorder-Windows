# Builds hotkey_owner (64-bit and 32-bit) into build\tools\hotkey_owner\{x64,x86}.
$ErrorActionPreference = "Stop"
# vcvars looks for vswhere on PATH
$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;" + $env:PATH
$here = $PSScriptRoot
$out = Join-Path $here "..\..\build\tools\hotkey_owner"
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath

foreach ($arch in @("x64", "x86")) {
    $dir = Join-Path $out $arch
    New-Item -ItemType Directory -Force $dir | Out-Null
    $vcvars = Join-Path $vs ("VC\Auxiliary\Build\vcvars" + $(if ($arch -eq "x64") { "64" } else { "32" }) + ".bat")
    # 32-bit __stdcall exports are decorated (_GetMsgProc@12); export the plain name too.
    $export = if ($arch -eq "x86") { "/EXPORT:GetMsgProc=_GetMsgProc@12" } else { "" }
    $cmd = "`"$vcvars`" >nul && cd /d `"$dir`" && " +
           "cl /nologo /O2 /MT /LD `"$here\hook.cpp`" /Fe:hotkey_owner_hook.dll /link user32.lib $export && " +
           "cl /nologo /O2 /MT /DUNICODE /D_UNICODE `"$here\main.cpp`" /Fe:hotkey_owner.exe /link user32.lib && " +
           "del /q *.obj *.exp *.lib"
    cmd /c $cmd | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "hotkey_owner ($arch) failed" }
}
Write-Host "Built: $out"
