# Installs (or updates) the Game Bar widget from widget\out\GsrWidget.msix.
# Unsigned package (Windows 11 feature): needs one administrator prompt, no
# Developer Mode and no certificate. Uninstall:  .\install_widget.ps1 -Remove
param([switch]$Remove, [switch]$Elevated)
$ErrorActionPreference = "Stop"
$msix = Join-Path $PSScriptRoot "out\GsrWidget.msix"
$log = Join-Path $PSScriptRoot "out\install.log"

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    $argList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"", "-Elevated")
    if ($Remove) { $argList += "-Remove" }
    $p = Start-Process powershell -Verb RunAs -ArgumentList $argList -Wait -PassThru
    if (Test-Path $log) { Get-Content $log }
    exit $p.ExitCode
}

try {
    Get-AppxPackage -AllUsers GSR.GameBarWidget | ForEach-Object { Remove-AppxPackage -Package $_.PackageFullName -AllUsers }
    if (-not $Remove) {
        Add-AppxPackage -Path $msix -AllowUnsigned
        "Installed: " + ((Get-AppxPackage -AllUsers GSR.GameBarWidget).PackageFullName) | Tee-Object $log
    } else {
        "Removed." | Tee-Object $log
    }
} catch {
    "FAILED: $($_.Exception.Message)" | Tee-Object $log
    exit 1
}
