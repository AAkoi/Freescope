param(
    [switch]$Run
)

$ErrorActionPreference = "Stop"

$preferredCmake = "C:\msys64\mingw64\bin\cmake.exe"
$preferredNinja = "C:\msys64\mingw64\bin\ninja.exe"
$preferredC = "C:\msys64\mingw64\bin\gcc.exe"
$preferredCxx = "C:\msys64\mingw64\bin\g++.exe"
if (Test-Path -LiteralPath $preferredCmake) {
    $cmakePath = $preferredCmake
}
else {
    $cmake = Get-Command cmake.exe -ErrorAction SilentlyContinue
    $cmakePath = if ($cmake) { $cmake.Source } else { $null }
}
if (-not $cmakePath) {
    throw "CMake 3.20 or newer is required."
}
if (-not (Test-Path -LiteralPath $preferredNinja) -or
    -not (Test-Path -LiteralPath $preferredC) -or
    -not (Test-Path -LiteralPath $preferredCxx)) {
    throw "The MSYS2 MinGW Ninja and C/C++ toolchain is required for this build script."
}

$buildDirectory = Join-Path $PSScriptRoot "build-pc2"
$cmakeArguments = @(
    "-S", $PSScriptRoot,
    "-B", $buildDirectory,
    "-G", "Ninja",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_MAKE_PROGRAM=$preferredNinja",
    "-DCMAKE_C_COMPILER=$preferredC",
    "-DCMAKE_CXX_COMPILER=$preferredCxx",
    "-DCONFIG_LV_BUILD_DEMOS=OFF",
    "-DCONFIG_LV_BUILD_EXAMPLES=OFF"
)
& $cmakePath @cmakeArguments
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

& $cmakePath --build $buildDirectory --config Release
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

if ($Run) {
    & (Join-Path $buildDirectory "freescope_simulator.exe")
    exit $LASTEXITCODE
}
