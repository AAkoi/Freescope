param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[a-z0-9_]+$')][string]$ExperimentName,
    [Parameter(Mandatory = $true)][ValidateSet('BareMetal', 'FreeRTOSSingle', 'FreeRTOSAcq')][string]$Model,
    [Parameter(Mandatory = $true)][ValidateSet('XRGB8888', 'RGB565')][string]$PixelFormat,
    [switch]$RunHardware,
    [ValidateRange(2, 2)][int]$Repeats = 2,
    [ValidateRange(1, 16)][int]$ParallelJobs = 8
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cmakeSource = Join-Path $root 'c3'
$c3BuildRoot = Join-Path $root 'build\c3'
$archive = Join-Path $c3BuildRoot $ExperimentName
$generated = Join-Path $c3BuildRoot "_generated\$PixelFormat"
$hostBuild = Join-Path $c3BuildRoot '_host'
$armBuild = Join-Path $c3BuildRoot '_arm'
$expectedHeader = Join-Path $generated 'expected_crc_c3.h'
$hostReferencePath = Join-Path $archive 'host-reference.txt'
$hostExe = Join-Path $hostBuild 'host_lvgl_ref.exe'
$cmake = 'cmake'

New-Item -ItemType Directory -Force -Path $archive, $generated | Out-Null

$hostConfigure = @(
    '-S', $cmakeSource,
    '-B', $hostBuild,
    '-G', 'Ninja',
    '-DC3_BUILD_ARM=OFF',
    "-DC3_PIXEL_FORMAT=$PixelFormat",
    "-DC3_GENERATED_DIR=$generated",
    '-DCMAKE_BUILD_TYPE=Release'
)
& $cmake @hostConfigure
if ($LASTEXITCODE -ne 0) { throw 'C3 host CMake configure failed' }
& $cmake --build $hostBuild --target host_lvgl_ref --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw 'C3 host LVGL reference build failed' }

$hostOutput = & $hostExe --emit-header $expectedHeader
if ($LASTEXITCODE -ne 0) { throw 'host_lvgl_ref failed to generate expected phase CRCs' }
$hostOutput | Set-Content -Path $hostReferencePath -Encoding UTF8
$phaseNames = @('live_waveform', 'menu_interact', 'idle_clock')
$expectedActiveFrames = @(12, 12, 1)
$expectedZeroFlushFrames = @(0, 0, 11)
$phaseCrcs = @()
$samplePixel = $null
$sampleX = $null
$sampleY = $null
foreach ($phaseName in $phaseNames) {
    $row = $hostOutput | Where-Object { $_ -match "^C3_REF format=$PixelFormat phase=$phaseName " } | Select-Object -First 1
    if (-not $row -or $row -notmatch 'crc32=(0x[0-9a-fA-F]{8}).*active_frames=(\d+) zero_flush_frames=(\d+)') {
        throw "host_lvgl_ref did not emit complete CRC and dirty-frame metrics for $phaseName"
    }
    $phaseCrcs += $Matches[1].ToLowerInvariant()
    if ([int]$Matches[2] -ne $expectedActiveFrames[$phaseCrcs.Count - 1] -or
        [int]$Matches[3] -ne $expectedZeroFlushFrames[$phaseCrcs.Count - 1]) {
        throw "host_lvgl_ref dirty-frame behavior did not match the C3 workload in $phaseName"
    }
    if ($null -eq $samplePixel) {
        if ($row -notmatch 'sample_x=(\d+) sample_y=(\d+) sample=(0x[0-9a-fA-F]{8})') {
            throw 'host_lvgl_ref did not emit the physical DDR sample pixel'
        }
        $sampleX = [int]$Matches[1]
        $sampleY = [int]$Matches[2]
        $samplePixel = $Matches[3].ToLowerInvariant()
        if ($samplePixel -eq '0x00000000') { throw 'host reference physical sample is black' }
    }
}

$targetName = switch ($Model) {
    'BareMetal' { 'c3_baremetal.elf' }
    'FreeRTOSSingle' { 'c3_rtos_single.elf' }
    'FreeRTOSAcq' { 'c3_rtos_acq.elf' }
}
$executionModel = if ($Model -eq 'BareMetal') { 'BareMetal' } else { 'FreeRTOS' }
$acquisitionLoad = if ($Model -eq 'FreeRTOSAcq') { 1 } else { 0 }

$armConfigure = @(
    '-S', $cmakeSource,
    '-B', $armBuild,
    '-G', 'Ninja',
    "-DCMAKE_TOOLCHAIN_FILE=$(Join-Path $PSScriptRoot 'arm-none-eabi-toolchain.cmake')",
    '-DC3_BUILD_ARM=ON',
    "-DC3_PIXEL_FORMAT=$PixelFormat",
    "-DC3_GENERATED_DIR=$generated",
    '-DCMAKE_BUILD_TYPE=Release'
)
& $cmake @armConfigure
if ($LASTEXITCODE -ne 0) { throw 'C3 ARM CMake configure failed' }
& $cmake --build $armBuild --target $targetName ps_init.elf --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw "C3 ARM build failed for $Model $PixelFormat" }

$sourceElf = Join-Path $armBuild $targetName
$sourceBin = Join-Path $armBuild "$targetName.bin"
$sourceMap = Join-Path $armBuild "$targetName.map"
$compilerBin = 'G:\dowmload\Vivado20222\Vitis\2022.2\gnu\aarch32\nt\gcc-arm-none-eabi\bin'
$sizeTool = Join-Path $compilerBin 'arm-none-eabi-size.exe'
$nmTool = Join-Path $compilerBin 'arm-none-eabi-nm.exe'
$sizeRows = & $sizeTool -A $sourceElf
if ($LASTEXITCODE -ne 0) { throw 'arm-none-eabi-size failed for the C3 ELF' }
$textMatch = $sizeRows | Select-String '^\.text\s+(\d+)'
$bssMatch = $sizeRows | Select-String '^\.bss\s+(\d+)'
if (-not $textMatch -or -not $bssMatch) { throw 'C3 .text or .bss size was not reported' }
$nmRows = & $nmTool -n $sourceElf
if ($LASTEXITCODE -ne 0) { throw 'arm-none-eabi-nm failed for the C3 ELF' }
$mainMatch = $nmRows | Select-String '^([0-9a-fA-F]+)\s+\w\s+main$'
if (-not $mainMatch) { throw 'C3 main entry was not reported in the ELF symbol table' }
$mainAddress = ('0x' + $mainMatch.Matches[0].Groups[1].Value.ToLowerInvariant())

Copy-Item $sourceElf (Join-Path $archive 'benchmark.elf') -Force
Copy-Item $sourceBin (Join-Path $archive 'benchmark.bin') -Force
Copy-Item $sourceMap (Join-Path $archive 'benchmark.map') -Force
Copy-Item (Join-Path $armBuild 'ps_init.elf') (Join-Path $archive 'ps_init.elf') -Force
Copy-Item (Join-Path $armBuild 'ps_init.bin') (Join-Path $archive 'ps_init.bin') -Force
Copy-Item $hostExe (Join-Path $archive 'host_lvgl_ref.exe') -Force
Copy-Item $expectedHeader (Join-Path $archive 'expected_crc_c3.h') -Force

$compiler = & (Join-Path $compilerBin 'arm-none-eabi-gcc.exe') --version | Select-Object -First 1
$manifest = [ordered]@{
    experiment_name = $ExperimentName
    requested_model = $Model
    execution_model = $executionModel
    acquisition_load = $acquisitionLoad
    pixel_format = $PixelFormat
    width = 2160
    height = 1080
    total_frames = 36
    phases = $phaseNames
    expected_phase_crc32 = $phaseCrcs
    sample_x = $sampleX
    sample_y = $sampleY
    sample_pixel = $samplePixel
    draw_buffer_lines = 64
    draw_buffer_pixels_per_buffer = 2160 * 64
    draw_buffer_bytes_per_buffer = 2160 * 64 * $(if ($PixelFormat -eq 'RGB565') { 2 } else { 4 })
    text_bytes = [int64]$textMatch.Matches[0].Groups[1].Value
    bss_bytes = [int64]$bssMatch.Matches[0].Groups[1].Value
    main_address = $mainAddress
    benchmark_elf_sha256 = (Get-FileHash (Join-Path $archive 'benchmark.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    benchmark_bin_sha256 = (Get-FileHash (Join-Path $archive 'benchmark.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
    ps_init_elf_sha256 = (Get-FileHash (Join-Path $archive 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    host_lvgl_ref_sha256 = (Get-FileHash (Join-Path $archive 'host_lvgl_ref.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    lvgl_version = '9.3'
    freertos_version = if ($executionModel -eq 'FreeRTOS') { '10.x Xilinx Cortex-A9 port' } else { $null }
    optimization = 'O3'
    fpu = 'NEON hard-float'
    cache_mode = 'MMU-L1-L2'
    compiler = $compiler
}
$manifestPath = Join-Path $archive 'build-manifest.json'
$manifest | ConvertTo-Json -Depth 5 | Set-Content -Path $manifestPath -Encoding UTF8

if ($RunHardware) {
    & python -B (Join-Path $PSScriptRoot 'run_c3.py') --archive $archive --output $archive --repeats $Repeats
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "Built $ExperimentName in $archive"
