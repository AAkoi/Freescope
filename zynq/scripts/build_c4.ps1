param(
    [Parameter(Mandatory = $true)][ValidateSet('c4_0_scope_partial_quad','c4_1_scope_direct_quad','c4_2_scope_fastpath_quad_1gsps','c4_3_scope_fastpath_single_1gsps','c4_4_scope_fastpath_live_adc_quad')][string]$ExperimentName,
    [switch]$RunHardware,
    [switch]$PsInitialized,
    [ValidateRange(2, 2)][int]$Repeats = 2,
    [ValidateRange(1, 16)][int]$ParallelJobs = 8,
    [string]$DumpFramebuffer
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cmakeSource = Join-Path $root 'c4'
$buildRoot = Join-Path $root 'build\c4'
$archive = Join-Path $buildRoot $ExperimentName
$generated = Join-Path $buildRoot '_generated'
$hostBuild = Join-Path $buildRoot '_host'
$armBuild = Join-Path $buildRoot '_arm'
$expectedHeader = Join-Path $generated 'expected_crc_c4.h'
$hostExe = Join-Path $hostBuild 'host_c4_ref.exe'
$hostReference = Join-Path $archive 'host-reference.bin'

New-Item -ItemType Directory -Force -Path $archive, $generated | Out-Null
$hostConfigure = @('-S', $cmakeSource, '-B', $hostBuild, '-G', 'Ninja',
    '-DC4_BUILD_ARM=OFF', "-DC4_EXPERIMENT=$ExperimentName",
    "-DC4_GENERATED_DIR=$generated", '-DCMAKE_BUILD_TYPE=Release')
& cmake @hostConfigure
if ($LASTEXITCODE -ne 0) { throw 'C4 host CMake configure failed' }
& cmake --build $hostBuild --target host_c4_ref --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw 'C4 host reference build failed' }
$hostOutput = & $hostExe --emit-header $expectedHeader --framebuffer $hostReference
if ($LASTEXITCODE -ne 0) { throw 'C4 host reference did not finish cleanly' }
Copy-Item $hostReference (Join-Path $archive 'host_framebuffer.bin') -Force
$hostOutput | Set-Content -Path (Join-Path $archive 'host-reference.txt') -Encoding UTF8
$phaseNames = @('live_waveform', 'menu_interact', 'idle_clock')
$phaseCrcs = @()
foreach ($phaseName in $phaseNames) {
    $row = $hostOutput | Where-Object { $_ -match "^C4_REF experiment=" -and $_ -match "phase=$phaseName " } | Select-Object -First 1
    if (-not $row -or $row -notmatch 'crc32=(0x[0-9a-fA-F]{8})') { throw "Missing C4 host CRC for $phaseName" }
    $phaseCrcs += $Matches[1].ToLowerInvariant()
}
$sampleRow = $hostOutput | Where-Object { $_ -match '^C4_SAMPLE ' } | Select-Object -First 1
if (-not $sampleRow -or $sampleRow -notmatch 'x=(\d+) y=(\d+) rgb565=(0x[0-9a-fA-F]{4})') {
    throw 'C4 host did not emit a non-black framebuffer sample'
}
$sampleX = [int]$Matches[1]
$sampleY = [int]$Matches[2]
$samplePixel = $Matches[3].ToLowerInvariant()
Copy-Item $expectedHeader (Join-Path $archive 'expected_crc_c4.h') -Force

$armConfigure = @('-S', $cmakeSource, '-B', $armBuild, '-G', 'Ninja',
    "-DCMAKE_TOOLCHAIN_FILE=$(Join-Path $PSScriptRoot '..\c4\arm-toolchain.cmake')",
    '-DC4_BUILD_ARM=ON', "-DC4_EXPERIMENT=$ExperimentName",
    "-DC4_GENERATED_DIR=$generated", '-DCMAKE_BUILD_TYPE=Release')
& cmake @armConfigure
if ($LASTEXITCODE -ne 0) { throw 'C4 ARM CMake configure failed' }
& cmake --build $armBuild --target c4_firmware.elf ps_init.elf --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw "C4 ARM build failed for $ExperimentName" }

$compilerBin = 'G:\dowmload\Vivado20222\Vitis\2022.2\gnu\aarch32\nt\gcc-arm-none-eabi\bin'
$sizeTool = Join-Path $compilerBin 'arm-none-eabi-size.exe'
$nmTool = Join-Path $compilerBin 'arm-none-eabi-nm.exe'
$sourceElf = Join-Path $armBuild 'c4_firmware.elf'
$sourceBin = Join-Path $armBuild 'c4_firmware.bin'
$sourceMap = Join-Path $armBuild 'c4_firmware.map'
$sizeRows = & $sizeTool -A $sourceElf
if ($LASTEXITCODE -ne 0) { throw 'arm-none-eabi-size failed for C4' }
$textMatch = $sizeRows | Select-String '^\.text\s+(\d+)'
$bssMatch = $sizeRows | Select-String '^\.bss\s+(\d+)'
if (-not $textMatch -or -not $bssMatch) { throw 'C4 ELF .text or .bss size is missing' }
$nmRows = & $nmTool -n $sourceElf
if ($LASTEXITCODE -ne 0) { throw 'arm-none-eabi-nm failed for C4' }
$mainMatch = $nmRows | Select-String '^([0-9a-fA-F]+)\s+\w\s+main$'
if (-not $mainMatch) { throw 'C4 main entry is missing from the ELF' }
$mainAddress = '0x' + $mainMatch.Matches[0].Groups[1].Value.ToLowerInvariant()
Copy-Item $sourceElf (Join-Path $archive 'c4_firmware.elf') -Force
Copy-Item $sourceBin (Join-Path $archive 'c4_firmware.bin') -Force
Copy-Item $sourceMap (Join-Path $archive 'c4_firmware.map') -Force
Copy-Item (Join-Path $armBuild 'ps_init.elf') (Join-Path $archive 'ps_init.elf') -Force
Copy-Item (Join-Path $armBuild 'ps_init.bin') (Join-Path $archive 'ps_init.bin') -Force
$compiler = & (Join-Path $compilerBin 'arm-none-eabi-gcc.exe') --version | Select-Object -First 1
$manifest = [ordered]@{
    experiment_name = $ExperimentName
    experiment_id = [int]([regex]::Match($ExperimentName, '^c4_(\d)').Groups[1].Value)
    expected_phase_crc32 = $phaseCrcs
    phases = $phaseNames
    sample_x = $sampleX
    sample_y = $sampleY
    sample_pixel = $samplePixel
    width = 2160
    height = 1080
    framebuffer_address = '0x10000000'
    framebuffer_bytes = 4665600
    text_bytes = [int64]$textMatch.Matches[0].Groups[1].Value
    bss_bytes = [int64]$bssMatch.Matches[0].Groups[1].Value
    main_address = $mainAddress
    firmware_elf_sha256 = (Get-FileHash (Join-Path $archive 'c4_firmware.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    firmware_bin_sha256 = (Get-FileHash (Join-Path $archive 'c4_firmware.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
    ps_init_elf_sha256 = (Get-FileHash (Join-Path $archive 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    host_reference_sha256 = (Get-FileHash $hostReference -Algorithm SHA256).Hash.ToLowerInvariant()
    compiler = $compiler
    optimization = 'O3'
    framebuffer_fps_kind = 'headless DDR framebuffer'
}
$manifest | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $archive 'build-manifest.json') -Encoding UTF8
if ($RunHardware) {
    $runnerArgs = @('-B', (Join-Path $PSScriptRoot 'run_c4.py'), '--archive', $archive,
        '--output', (Join-Path $archive 'verified'), '--repeats', "$Repeats")
    if ($DumpFramebuffer) { $runnerArgs += @('--dump-framebuffer', $DumpFramebuffer, '--native-dump') }
    if ($PsInitialized) { $runnerArgs += '--ps-initialized' }
    & python @runnerArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
Write-Host "Built $ExperimentName in $archive"
