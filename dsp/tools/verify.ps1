param([ValidateSet('All', 'Host', 'Arm', 'Objects', 'Bench')][string]$Target = 'All')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$onWindows = $env:OS -eq 'Windows_NT'
$exeSuffix = if ($onWindows) { '.exe' } else { '' }
$mingw = 'C:\msys64\mingw64\bin'
if ($onWindows -and (Test-Path -LiteralPath (Join-Path $mingw 'g++.exe'))) {
    $env:Path = "$mingw;$env:Path"
}
$hostCompiler = if ($env:CXX) { $env:CXX } else { 'g++' }
$flags = @('-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic', '-Wconversion',
           '-Wdouble-promotion', '-Wshadow', '-fno-exceptions', '-fno-rtti', '-Werror')
$armFlags = @('-mcpu=cortex-a9', '-mfpu=neon', '-mfloat-abi=hard', '-ffreestanding')
$sources = @(Get-ChildItem (Join-Path $root 'src') -Filter '*.cpp' | Sort-Object Name)

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with status $LASTEXITCODE" }
}

New-Item -ItemType Directory -Force -Path $build | Out-Null
Push-Location $build
try {
    if ($Target -in @('All', 'Host', 'Bench')) {
        $programs = if ($Target -eq 'Host') { @('test_dsp', 'test_protocol') } elseif ($Target -eq 'Bench') {
            @('bench_dsp')
        } else { @('test_dsp', 'test_protocol', 'bench_dsp') }
        foreach ($program in $programs) {
            $output = Join-Path $build "$program$exeSuffix"
            $argsForCompiler = $flags + @('-I', (Join-Path $root 'src')) + $sources.FullName +
                @((Join-Path $root "tests/$program.cpp"), '-o', $output)
            Invoke-Checked $hostCompiler $argsForCompiler
            Invoke-Checked $output @()
        }
    }
    if ($Target -in @('All', 'Arm', 'Objects')) {
        $vitis = if ($env:XILINX_VITIS) { $env:XILINX_VITIS } else { 'G:/dowmload/Vivado20222/Vitis/2022.2' }
        $armBin = Join-Path $vitis 'gnu/aarch32/nt/gcc-arm-none-eabi/bin'
        $armCompiler = Join-Path $armBin 'arm-none-eabi-g++.exe'
        $arm = Join-Path $build 'arm'
        New-Item -ItemType Directory -Force -Path $arm | Out-Null
        $objects = foreach ($source in $sources) {
            $object = Join-Path $arm "$($source.BaseName).o"
            Invoke-Checked $armCompiler ($flags + $armFlags + @('-c', $source.FullName, '-o', $object))
            $object
        }
        Invoke-Checked (Join-Path $armBin 'arm-none-eabi-size.exe') (@('-t') + $objects)
    }
    if ($Target -eq 'All') {
        Invoke-Checked 'python' @('-I', (Join-Path $PSScriptRoot 'check_dsp_purity.py'), '--strict')
        Invoke-Checked 'python' @('-I', (Join-Path $root 'tests/golden/verify_protocol_golden.py'))
    }
} finally {
    Pop-Location
}
