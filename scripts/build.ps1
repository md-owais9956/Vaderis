# Configure, build and test Vaderis on Windows.
# Requires CMake and either Visual Studio 2019+ (MSVC) or a MinGW-w64 GCC >= 9 on PATH.
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1            # build
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Test      # build + all tests
param([switch]$Test, [string]$Config = "Release")
$ErrorActionPreference = "Continue"
Set-Location (Join-Path $PSScriptRoot "..")

if (Get-Command ninja -ErrorAction SilentlyContinue) {
    cmake -S . -B build -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
} else {
    cmake -S . -B build
}
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build build --config $Config --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Test) {
    ctest --test-dir build -C $Config --output-on-failure
    exit $LASTEXITCODE
}
