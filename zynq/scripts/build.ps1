param(
    [ValidateSet('O2', 'O3', 'Os')][string]$Optimization = 'O3',
    [ValidateSet('XRGB8888', 'RGB565')][string]$PixelFormat = 'XRGB8888',
    [ValidateSet('Legacy', 'MMU-L1', 'MMU-L1-L2')][string]$CacheMode = 'MMU-L1-L2',
    [switch]$DirtyFlush = $true,
    [switch]$UseNeon = $true,
    [switch]$VerifyDdr = $true,
    [ValidatePattern('^[a-z0-9_]+$')][string]$ExperimentName,
    [switch]$RunHardware,
    [ValidateRange(1, 64)][int]$Frames = 12
)

$ErrorActionPreference = 'Stop'
if ($RunHardware -and -not $ExperimentName) { throw '-RunHardware requires -ExperimentName so every run is archived' }
$root = Split-Path -Parent $PSScriptRoot
$python = 'C:\Program Files\Python311\python.exe'
$cmake = 'cmake'
$fontSource = Join-Path $root '..\simulator\assets\fonts\BarlowSemiCondensed-Medium.ttf'
$fontHeader = Join-Path $root 'app\barlow_font_generated.h'

& $python (Join-Path $PSScriptRoot 'generate_font.py') $fontSource $fontHeader
if ($LASTEXITCODE -ne 0) { throw 'Font generation failed' }

$hostBuild = Join-Path $root 'build\host'
& $cmake -S $root -B $hostBuild -G Ninja -DBUILD_ARM=OFF
if ($LASTEXITCODE -ne 0) { throw 'host_ref CMake configure failed' }
& $cmake --build $hostBuild --target host_ref
if ($LASTEXITCODE -ne 0) { throw 'host_ref build failed' }
$hostOutput = & (Join-Path $hostBuild 'host_ref.exe') --frames $Frames --emit-header (Join-Path $root 'app\expected_crc.h')
if ($LASTEXITCODE -ne 0) { throw 'host_ref execution failed' }
$hostCrcRows = @($hostOutput | Where-Object {
    $_ -match '^format=(XRGB8888|RGB565) scene=[a-z_]+ frames=\d+ crc32=0x[0-9a-f]{8}$'
})
if ($hostCrcRows.Count -ne 20) { throw "host_ref emitted $($hostCrcRows.Count) of 20 expected CRC rows" }
$hostOutput | ForEach-Object { Write-Output $_ }

$armBuild = Join-Path $root 'build\arm'
$formatDefine = if ($PixelFormat -eq 'RGB565') { '1' } else { '0' }
$cFlags = "-DFREESCOPE_DEFAULT_RGB565=$formatDefine -DFREESCOPE_BENCHMARK_FRAMES=$Frames"
$toolchain = Join-Path $PSScriptRoot 'arm-none-eabi-toolchain.cmake'
$dirtyFlushValue = if ($DirtyFlush) { 'ON' } else { 'OFF' }
$useNeonValue = if ($UseNeon) { 'ON' } else { 'OFF' }
$verifyDdrValue = if ($VerifyDdr) { 'ON' } else { 'OFF' }
& $cmake -S $root -B $armBuild -G Ninja -DBUILD_ARM=ON "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DFREESCOPE_OPTIMIZATION=$Optimization" "-DFREESCOPE_CACHE_MODE=$CacheMode" `
    "-DFREESCOPE_DIRTY_FLUSH=$dirtyFlushValue" "-DFREESCOPE_USE_NEON=$useNeonValue" `
    "-DFREESCOPE_VERIFY_DDR=$verifyDdrValue" "-DCMAKE_C_FLAGS=$cFlags"
if ($LASTEXITCODE -ne 0) { throw 'ARM CMake configure failed' }
& $cmake --build $armBuild --target benchmark.elf ps_init.elf
if ($LASTEXITCODE -ne 0) { throw 'ARM build failed' }

$compilerPath = 'G:\dowmload\Vivado20222\Vitis\2022.2\gnu\aarch32\nt\gcc-arm-none-eabi\bin'
$sizeOutput = & (Join-Path $compilerPath 'arm-none-eabi-size.exe') -A (Join-Path $armBuild 'benchmark.elf')
$textRow = $sizeOutput | Select-String '^\.text\s+(\d+)'
if (-not $textRow) { throw 'arm-none-eabi-size did not report the .text section size' }
$textBytes = [int64]$textRow.Matches[0].Groups[1].Value
$nmOutput = & (Join-Path $compilerPath 'arm-none-eabi-nm.exe') -n (Join-Path $armBuild 'benchmark.elf')
if ($LASTEXITCODE -ne 0) { throw 'arm-none-eabi-nm failed' }
$dataAbortSymbol = $nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_data_abort_handler$'
$prefetchAbortSymbol = $nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_prefetch_abort_handler$'
if (-not $dataAbortSymbol -or -not $prefetchAbortSymbol) { throw 'Abort handler symbols were not found in benchmark.elf' }
$manifest = [ordered]@{
    optimization = $Optimization
    pixel_format = $PixelFormat
    cache_mode = $CacheMode
    dirty_flush = [bool]$DirtyFlush
    neon = [bool]$UseNeon
    verify_ddr = [bool]$VerifyDdr
    frames = $Frames
    text_bytes = $textBytes
    abort_handlers = [ordered]@{
        data = ('0x' + $dataAbortSymbol.Matches[0].Groups[1].Value)
        prefetch = ('0x' + $prefetchAbortSymbol.Matches[0].Groups[1].Value)
    }
    host_ref = (Get-FileHash (Join-Path $hostBuild 'host_ref.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    benchmark_elf = (Get-FileHash (Join-Path $armBuild 'benchmark.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    benchmark_bin = (Get-FileHash (Join-Path $armBuild 'benchmark.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
    ps_init_elf = (Get-FileHash (Join-Path $armBuild 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    compiler = (& (Join-Path $compilerPath 'arm-none-eabi-gcc.exe') --version | Select-Object -First 1)
}
$manifestPath = Join-Path $armBuild 'build-manifest.json'
$manifest | ConvertTo-Json | Set-Content $manifestPath -Encoding UTF8

if ($ExperimentName) {
    $archive = Join-Path $root "build\c2\$ExperimentName"
    New-Item -ItemType Directory -Force -Path $archive | Out-Null
    Copy-Item $manifestPath (Join-Path $archive 'build-manifest.json') -Force
    foreach ($artifact in @('benchmark.elf', 'benchmark.bin', 'benchmark.map', 'ps_init.elf', 'ps_init.bin')) {
        Copy-Item (Join-Path $armBuild $artifact) (Join-Path $archive $artifact) -Force
    }
    if ($RunHardware) {
        & $python -B (Join-Path $PSScriptRoot 'run_hardware.py') --arm-build $archive --output $archive --repeats 2
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $python -B (Join-Path $PSScriptRoot 'parse_results.py') `
            (Join-Path $archive 'run-1\results.bin') (Join-Path $archive 'hardware-results.md') `
            --repeat (Join-Path $archive 'run-2\results.bin')
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}

Write-Host "Built host_ref and ARM images in $armBuild"
