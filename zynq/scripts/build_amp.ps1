param(
    [switch]$Clean,
    [ValidateRange(1, 16)][int]$ParallelJobs = 8,
    [string]$LvglSourceDir,
    [switch]$WarningsAsErrors
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$ampSource = Join-Path $root 'amp'
$buildRoot = Join-Path $root 'build\amp'
$generated = Join-Path $buildRoot 'arm\generated'
$hostBuild = Join-Path $buildRoot 'host-mingw'
$armBuild = Join-Path $buildRoot 'arm'
$manifestPath = Join-Path $buildRoot 'amp-build-manifest.json'
$toolchain = Join-Path $ampSource 'arm-toolchain.cmake'
$python = (Get-Command python -ErrorAction Stop).Source
$cmake = if (Test-Path 'C:\msys64\mingw64\bin\cmake.exe') { 'C:\msys64\mingw64\bin\cmake.exe' } else { (Get-Command cmake -ErrorAction Stop).Source }
$vitis = if ($env:XILINX_VITIS) { $env:XILINX_VITIS } else { 'G:/dowmload/Vivado20222/Vitis/2022.2' }

if ($Clean -and (Test-Path -LiteralPath $buildRoot)) {
    Remove-Item -LiteralPath $buildRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $buildRoot, $generated | Out-Null
& $python (Join-Path $ampSource 'web\build_amp_web_assets.py') $generated
if ($LASTEXITCODE -ne 0) { throw 'AMP web asset generation failed' }

& $cmake -S $ampSource -B $hostBuild -G Ninja -DAMP_BUILD_ARM=OFF -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_C_COMPILER=C:/msys64/mingw64/bin/gcc.exe -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe
if ($LASTEXITCODE -ne 0) { throw 'AMP host configure failed' }
& $cmake --build $hostBuild --target amp_ipc_tests deep_memory_tests --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw 'AMP host build failed' }
& (Join-Path $hostBuild 'amp_ipc_tests.exe')
if ($LASTEXITCODE -ne 0) { throw 'amp_ipc_tests failed' }
& (Join-Path $hostBuild 'deep_memory_tests.exe')
if ($LASTEXITCODE -ne 0) { throw 'deep_memory_tests failed' }

$armOptions = @("-DAMP_VITIS_ROOT=$vitis", "-DCMAKE_COMPILE_WARNING_AS_ERROR=$($WarningsAsErrors.IsPresent)",
    "-DFREESCOPE_LWIP_DIR=$vitis/data/embeddedsw/ThirdParty/sw_services/lwip211_v1_8/src/lwip-2.1.1",
    "-DFREERTOS_SOURCE_DIR=$vitis/data/embeddedsw/ThirdParty/bsp/freertos10_xilinx_v1_12/src/Source",
    "-DXILINX_STANDALONE_SOURCE_DIR=$vitis/data/embeddedsw/lib/bsp/standalone_v8_0/src")
if ($LvglSourceDir) { $armOptions += "-DFREESCOPE_LVGL_SOURCE_DIR=$LvglSourceDir" }
& $cmake -S $ampSource -B $armBuild -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    '-DCMAKE_MAKE_PROGRAM=C:/msys64/mingw64/bin/ninja.exe' -DAMP_BUILD_ARM=ON -DCMAKE_BUILD_TYPE=Release @armOptions
if ($LASTEXITCODE -ne 0) { throw 'AMP ARM configure failed' }
& $cmake --build $armBuild --target amp_cpu0_ui.elf amp_cpu1_net.elf ps_init.elf --parallel $ParallelJobs
if ($LASTEXITCODE -ne 0) { throw 'AMP ARM build failed' }

$compilerBin = Join-Path $vitis 'gnu/aarch32/nt/gcc-arm-none-eabi/bin'
$nm = Join-Path $compilerBin 'arm-none-eabi-nm.exe'
$size = Join-Path $compilerBin 'arm-none-eabi-size.exe'
$cpu0Park = (& $nm -n (Join-Path $armBuild 'amp_cpu0_ui.elf') | Select-String '^([0-9a-fA-F]+)\s+\w\s+amp_cpu0_teardown_park$').Matches.Groups[1].Value
$cpu1Park = (& $nm -n (Join-Path $armBuild 'amp_cpu1_net.elf') | Select-String '^([0-9a-fA-F]+)\s+\w\s+amp_cpu1_teardown_park$').Matches.Groups[1].Value
if (-not $cpu0Park -or -not $cpu1Park) { throw 'A teardown park symbol is missing' }
$asset = Get-Item (Join-Path $generated 'web_assets.c')
$manifest = [ordered]@{
    target = 'zynq-7020-dual-core-amp'
    cpu0 = [ordered]@{
        elf = 'amp_cpu0_ui.elf'
        bin = 'amp_cpu0_ui.bin'
        elf_sha256 = (Get-FileHash (Join-Path $armBuild 'amp_cpu0_ui.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
        bin_sha256 = (Get-FileHash (Join-Path $armBuild 'amp_cpu0_ui.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
        teardown_park = ('0x' + $cpu0Park)
    }
    cpu1 = [ordered]@{
        elf = 'amp_cpu1_net.elf'
        bin = 'amp_cpu1_net.bin'
        elf_sha256 = (Get-FileHash (Join-Path $armBuild 'amp_cpu1_net.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
        bin_sha256 = (Get-FileHash (Join-Path $armBuild 'amp_cpu1_net.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
        teardown_park = ('0x' + $cpu1Park)
    }
    ps_init_elf_sha256 = (Get-FileHash (Join-Path $armBuild 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    web_asset_gzip_bytes = [int](& $python -c "import gzip,pathlib; print(len(gzip.compress(pathlib.Path(r'$($ampSource)\web\index.html').read_bytes(),compresslevel=9,mtime=0)))")
    generated_web_assets_bytes = $asset.Length
    arm_image_sizes = (& $size (Join-Path $armBuild 'amp_cpu0_ui.elf')) + (& $size (Join-Path $armBuild 'amp_cpu1_net.elf'))
}
$manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
Write-Host "AMP build complete: $manifestPath"
