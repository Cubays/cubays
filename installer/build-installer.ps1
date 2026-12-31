# Builds the Cubays setup (installer\out\Cubays-Setup-<version>.exe) from dist\ (run scripts\build.ps1 first).
#   build-installer.ps1 [-Iscc <path to ISCC.exe>] [-TestBuild] [-DistDir <folder>]
# Needs Inno Setup 6 (https://jrsoftware.org/isinfo.php; `winget install JRSoftware.InnoSetup`). The compiler is found in
# -Iscc, $env:ISCC, PATH or the usual install folders; it is not part of this repository.
# -TestBuild lets setup run without administrator rights (/CURRENTUSER) for tests in scratch folders; never ship that one.
param([string]$Iscc = "", [switch]$TestBuild, [string]$DistDir = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$dist = if ($DistDir) { $DistDir } else { Join-Path $root "dist" }
foreach ($f in "SharedComponents\Cubays.dll", "runtime\CubaysCore.dll", "runtime\ui\ui.dll", "runtime\licenses\LICENSE") {
    if (-not (Test-Path -LiteralPath (Join-Path $dist $f))) { throw "dist\$f is missing: run scripts\build.ps1 first." }
}
$cmake = Join-Path $root "CMakeLists.txt"
$numbers = (Select-String -Path $cmake -Pattern 'project\(Cubays\s+VERSION\s+([0-9.]+)').Matches[0].Groups[1].Value
$version = $numbers + (Select-String -Path $cmake -Pattern '^set\(CU_VERSION_SUFFIX "([^"]*)"\)').Matches[0].Groups[1].Value
if (-not $Iscc) { $Iscc = $env:ISCC }
if (-not $Iscc) { $c = Get-Command ISCC.exe -ErrorAction SilentlyContinue; if ($c) { $Iscc = $c.Source } }
if (-not $Iscc) {
    foreach ($p in "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe", "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") {
        if (Test-Path -LiteralPath $p) { $Iscc = $p; break }
    }
}
if (-not $Iscc -or -not (Test-Path -LiteralPath $Iscc)) { throw "ISCC.exe (Inno Setup 6) not found: install it or pass -Iscc." }
$out = Join-Path $PSScriptRoot "out"
$isArgs = @("/DAppVersion=$version", "/DAppNumbers=$numbers","/DDistDir=$dist", "/DOutDir=$out")
if ($TestBuild) { $isArgs += "/DTestBuild"; }
& $Iscc @isArgs (Join-Path $PSScriptRoot "cubays.iss")
if ($LASTEXITCODE) { throw "ISCC failed ($LASTEXITCODE)" }
Write-Host "Built $out\Cubays-Setup-$version$(if ($TestBuild) { '-test' }).exe"
