#requires -Version 5.1
[CmdletBinding()]
param([switch]$WithArm)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build-verify'
$onWindows = $env:OS -eq 'Windows_NT'
$exeSuffix = if ($onWindows) { '.exe' } else { '' }
$python = (Get-Command python -CommandType Application | Select-Object -First 1 -ExpandProperty Source)
$mingw = 'C:\msys64\mingw64\bin'
if ($onWindows -and (Test-Path -LiteralPath (Join-Path $mingw 'g++.exe'))) {
    $env:PATH = "$mingw;$env:PATH"
    if (-not $env:CC) { $env:CC = Join-Path $mingw 'gcc.exe' }
    if (-not $env:CXX) { $env:CXX = Join-Path $mingw 'g++.exe' }
}
$cxx = if ($env:CXX) { $env:CXX } else { 'g++' }

if ($onWindows -and -not $env:XILINX_VITIS) {
    $env:XILINX_VITIS = 'G:/dowmload/Vivado20222/Vitis/2022.2'
}
$armAvailable = $onWindows -and (Test-Path -LiteralPath (
    Join-Path $env:XILINX_VITIS 'gnu/aarch32/nt/gcc-arm-none-eabi/bin/arm-none-eabi-g++.exe'))
$runArm = if ($PSBoundParameters.ContainsKey('WithArm')) { $WithArm.IsPresent } else { $armAvailable }

$results = [System.Collections.Generic.List[object]]::new()
$total = [System.Diagnostics.Stopwatch]::StartNew()

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with status $LASTEXITCODE" }
}

function Invoke-Step([string]$Name, [scriptblock]$Action, [string]$SkipReason) {
    Write-Host "`n--- $Name ---"
    $timer = [System.Diagnostics.Stopwatch]::StartNew()
    $status = 'PASS'
    try {
        if ($SkipReason) {
            $status = 'SKIP'
            Write-Host $SkipReason
        } else {
            & $Action
        }
    } catch {
        $status = 'FAIL'
        Write-Host $_.Exception.Message
    } finally {
        $timer.Stop()
        $results.Add([PSCustomObject]@{ Step = $Name; Status = $status; Seconds = $timer.Elapsed.TotalSeconds })
    }
}

function Invoke-CMakeTests([string]$Source, [string]$BuildDir, [string[]]$Targets, [string[]]$Options) {
    Invoke-Checked cmake (@('-S', $Source, '-B', $BuildDir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release') + $Options)
    Invoke-Checked cmake (@('--build', $BuildDir, '--target') + $Targets + @('--parallel', '4'))
    foreach ($target in $Targets) {
        Invoke-Checked (Join-Path $BuildDir "$target$exeSuffix") @()
    }
}

New-Item -ItemType Directory -Path $build -Force | Out-Null
Push-Location $build
try {
    Invoke-Step 'Core purity' {
        Invoke-Checked $python @('-I', (Join-Path $root 'simulator/tools/check_core_purity.py'), '--strict')
    }
    Invoke-Step 'DSP purity' {
        Invoke-Checked $python @('-I', (Join-Path $root 'dsp/tools/check_dsp_purity.py'), '--strict')
    }
    Invoke-Step 'Storage purity' {
        Invoke-Checked $python @('-I', (Join-Path $root 'storage/tools/check_storage_purity.py'), '--strict')
    }
    Invoke-Step 'storage_phase4_tests' {
        Invoke-CMakeTests (Join-Path $root 'storage') (Join-Path $build 'storage') @('storage_phase4_tests') @()
    }
    $dspTarget = if ($runArm -and $armAvailable) { 'All' } else { 'Host' }
    Invoke-Step "DSP verify ($dspTarget)" {
        & (Join-Path $root 'dsp/tools/verify.ps1') $dspTarget
    }
    Invoke-Step 'IEEE 181 and spectrum golden checks' {
        Invoke-Checked $python @((Join-Path $root 'dsp/tests/golden/generate_golden.py'))
        Invoke-Checked $python @((Join-Path $root 'dsp/tests/golden/verify_golden.py'))
    }

    $simulator = Join-Path $root 'simulator'
    $simSrc = Join-Path $simulator 'src'
    $raster = Join-Path $simSrc 'waveform_raster.cpp'
    $coreFlags = @('-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
        '-fno-exceptions', '-fno-rtti', '-UNDEBUG', '-I', $simSrc,
        '-I', (Join-Path $root 'dsp/src'))
    Invoke-Step 'model_tests' {
        $sources = @(Get-ChildItem -LiteralPath $simSrc -Filter 'scope_model*.cpp' -File | Sort-Object Name |
            ForEach-Object FullName)
        $sources += @('scope_dialog.cpp', 'scope_format.cpp' | ForEach-Object { Join-Path $simSrc $_ })
        $sources += @(Get-ChildItem -LiteralPath $simSrc -Filter 'core_*.cpp' -File | Sort-Object Name |
            ForEach-Object FullName)
        $sources += @(Get-ChildItem -LiteralPath (Join-Path $root 'dsp/src') -Filter 'protocol_*.cpp' -File |
            Sort-Object Name | ForEach-Object FullName)
        $output = Join-Path $build "model_tests$exeSuffix"
        Invoke-Checked $cxx ($coreFlags + $sources + @($raster,
            (Join-Path $simulator 'tests/model_tests.cpp'), '-o', $output))
        Invoke-Checked $output @()
    }
    $simBuild = Join-Path $build 'simulator'
    $lvglSource = Join-Path $simBuild '_deps/lvgl-src'
    Invoke-Step 'pc_host_tests' {
        $options = @()
        foreach ($dep in @('SDL2', 'LVGL')) {
            $source = Join-Path $simBuild "_deps/$($dep.ToLowerInvariant())-src"
            if ($env:GITHUB_ACTIONS -eq 'true' -and
                (Test-Path -LiteralPath (Join-Path $source 'CMakeLists.txt') -PathType Leaf)) {
                $options += "-DFETCHCONTENT_SOURCE_DIR_$dep=$source"
            }
        }
        Invoke-CMakeTests $simulator $simBuild @('pc_host_tests') $options
    }

    Invoke-Step 'render_tests' {
        Invoke-Checked cmake @('--build', $simBuild, '--target', 'render_tests', '--parallel', '8')
        Invoke-Checked (Join-Path $simBuild "render_tests$exeSuffix") @()
    }

    $zynq = Join-Path $root 'zynq'
    $netSkip = if (-not (Test-Path -LiteralPath (Join-Path $zynq 'net/tests/net_proto_tests.c'))) {
        'No Zynq network protocol tests in this checkout.'
    }
    Invoke-Step 'net_proto_tests' {
        Invoke-CMakeTests $zynq (Join-Path $build 'net') @('net_proto_tests') `
            @('-DBUILD_ARM=OFF', "-DFREESCOPE_LVGL_SOURCE_DIR=$lvglSource")
    } $netSkip
    Invoke-Step 'amp_ipc_tests and deep_memory_tests' {
        Invoke-CMakeTests (Join-Path $zynq 'amp') (Join-Path $build 'amp') `
            @('amp_ipc_tests', 'deep_memory_tests') @('-DAMP_BUILD_ARM=OFF')
    }

    $armSkip = if (-not $runArm) {
        if ($PSBoundParameters.ContainsKey('WithArm')) { 'ARM build disabled by -WithArm:$false.' }
        else { 'Vitis ARM toolchain was not found. Set XILINX_VITIS to the Vitis installation directory.' }
    }
    Invoke-Step 'AMP ARM build (-Werror)' {
        if (-not $armAvailable) { throw 'Vitis ARM toolchain was not found at XILINX_VITIS.' }
        & (Join-Path $zynq 'scripts/build_amp.ps1') -LvglSourceDir $lvglSource -WarningsAsErrors
    } $armSkip
} finally {
    Pop-Location
}

$total.Stop()
Write-Host "`nRegression summary"
Write-Host ('{0,-38} {1,-6} {2,10}' -f 'Step', 'Status', 'Elapsed')
foreach ($result in $results) {
    Write-Host ('{0,-38} {1,-6} {2,8:F2} s' -f $result.Step, $result.Status, $result.Seconds)
}
$passed = @($results | Where-Object Status -eq 'PASS').Count
$failed = @($results | Where-Object Status -eq 'FAIL').Count
$skipped = @($results | Where-Object Status -eq 'SKIP').Count
Write-Host ('{0} passed, {1} failed, {2} skipped in {3:F2} s' -f $passed, $failed, $skipped, $total.Elapsed.TotalSeconds)
if ($failed) { exit 1 }
exit 0
