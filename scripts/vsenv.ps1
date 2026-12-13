# Dot-sourced by build.ps1: imports the MSVC x64 developer environment
# (Visual Studio 2022 / Build Tools, "Desktop development with C++") into this session.
# Pinned toolchain: VS 2022 (17.x) and Windows SDK 10.0.22621.0, even when newer ones are installed side by side.
# Without them the newest install / SDK found is used, with a warning.
$vsRange = "[17.0,18.0)"
$sdkPin = "10.0.22621.0"
$vs = $null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    # A stderr line from vswhere must not abort a caller that runs with $ErrorActionPreference = "Stop" and redirected output.
    $saved = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $req = @("-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath")
        $vs = & $vswhere -version $vsRange -latest @req | Select-Object -First 1
        if (-not $vs) {
            $vs = & $vswhere -latest @req | Select-Object -First 1
            if ($vs) { Write-Warning "No Visual Studio $vsRange with the MSVC x64 toolset; falling back to the newest one." }
        }
    }
    finally { $ErrorActionPreference = $saved }
}
# Unregistered installs (no vswhere entry): $env:CUBAYS_VS (legacy alias $env:CUCU_VS) or common roots.
if (-not $vs) {
    foreach ($c in @($env:CUBAYS_VS, $env:CUCU_VS,
                     "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools",
                     "$env:ProgramFiles\Microsoft Visual Studio\2022\BuildTools",
                     "$env:ProgramFiles\Microsoft Visual Studio\2022\Community",
                     "$env:ProgramFiles\Microsoft Visual Studio\2022\Professional",
                     "$env:ProgramFiles\Microsoft Visual Studio\2022\Enterprise")) {
        if ($c -and (Test-Path (Join-Path $c "Common7\Tools\VsDevCmd.bat"))) { $vs = $c; break }
    }
}
if (-not $vs) { throw "No Visual Studio with the MSVC x64 toolset found. Install the C++ workload or set CUBAYS_VS (or CUCU_VS)." }
Write-Host "Using Visual Studio at $vs"

# Import the x64 developer environment into this PowerShell session.
$devcmd = Join-Path $vs "Common7\Tools\VsDevCmd.bat"
# VsDevCmd calls vswhere.exe through PATH; its "not recognized" stderr line would
# abort the calling script ($ErrorActionPreference = Stop).
$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
if (Test-Path $installer) { $env:PATH = "$installer;$env:PATH" }
# The pinned SDK when its headers are there (VsDevCmd fails on a missing -winsdk); otherwise VsDevCmd's newest.
$kits = (Get-ItemProperty "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots" -ErrorAction SilentlyContinue).KitsRoot10
if (-not $kits) { $kits = "${env:ProgramFiles(x86)}\Windows Kits\10\" }
$winsdk = ""
if (Test-Path (Join-Path $kits "Include\$sdkPin\um\winsdkver.h")) { $winsdk = "-winsdk=$sdkPin" }
else { Write-Warning "Windows SDK $sdkPin not found; using the newest installed SDK." }
cmd /c "`"$devcmd`" -arch=x64 -host_arch=x64 $winsdk >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
}
if (-not $env:VCToolsVersion) { throw "VsDevCmd at $devcmd did not set up the MSVC x64 environment." }
Write-Host "Using MSVC $env:VCToolsVersion, Windows SDK $("$env:WindowsSDKVersion".TrimEnd('\'))"
# English compiler messages: CMake's NMake dependency scan matches the /showIncludes prefix, which a localized cl
# (e.g. Chinese under codepage 936) prints translated, so header changes would not rebuild. Without the English
# language pack cl falls back to its installed language.
$env:VSLANG = "1033"
