# Builds the Cubays core (stub, core, settings UI) with MSVC x64.
# Output: dist\SharedComponents\Cubays.dll, dist\runtime\CubaysCore.dll, dist\runtime\ui\ui.dll
# The installer (installer\build-installer.ps1) packs that folder.
param([string]$Config = "RelWithDebInfo", [switch]$Clean)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent

. (Join-Path $PSScriptRoot "vsenv.ps1")

$build = Join-Path $root "build"
cmake -S $root -B $build -G "NMake Makefiles" "-DCMAKE_BUILD_TYPE=$Config"
if ($LASTEXITCODE) { throw "configure failed" }
if ($Clean) {
    cmake --build $build --clean-first
} else {
    cmake --build $build
}
if ($LASTEXITCODE) { throw "build failed" }
Write-Host "Built. Staged files are in $root\dist"
