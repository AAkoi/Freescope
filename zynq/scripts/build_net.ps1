param(
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cmake = if (Test-Path 'C:\msys64\mingw64\bin\cmake.exe') { 'C:\msys64\mingw64\bin\cmake.exe' } elseif (Test-Path 'C:\Program Files\CMake\bin\cmake.exe') { 'C:\Program Files\CMake\bin\cmake.exe' } else { 'cmake' }
$hostBuild = Join-Path $root 'build\host'
$armBuild = Join-Path $root 'build\arm-net'
$toolchain = Join-Path $PSScriptRoot 'arm-net-toolchain.cmake'
$compilerPath = 'G:\dowmload\Vivado20222\Vitis\2022.2\gnu\aarch32\nt\gcc-arm-none-eabi\x86_64-oesdk-mingw32\usr\bin\arm-xilinx-eabi'
$armBinCmake = $compilerPath -replace '\\', '/'
$python = (Get-Command python -ErrorAction Stop).Source

& $python (Join-Path $root 'net\web\build_web_assets.py')
if ($LASTEXITCODE -ne 0) { throw 'Embedded web asset generation failed' }

if ($Clean) {
    if (Test-Path $armBuild) { Remove-Item -Recurse -Force $armBuild }
}

& $cmake -S $root -B $hostBuild -G Ninja -DBUILD_ARM=OFF
if ($LASTEXITCODE -ne 0) { throw 'Host CMake configure failed' }
& $cmake --build $hostBuild --target net_proto_tests host_ref
if ($LASTEXITCODE -ne 0) { throw 'Host targets build failed' }

& (Join-Path $hostBuild 'net_proto_tests.exe')
if ($LASTEXITCODE -ne 0) { throw 'net_proto_tests failed' }

& $cmake -S $root -B $armBuild -G Ninja -DBUILD_ARM=ON "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    -DFREESCOPE_OPTIMIZATION=O3 -DFREESCOPE_CACHE_MODE=MMU-L1-L2 -DFREESCOPE_DIRTY_FLUSH=ON `
    -DFREESCOPE_USE_NEON=ON -DFREESCOPE_VERIFY_DDR=ON
if ($LASTEXITCODE -ne 0) { throw 'ARM net CMake configure failed' }
& $cmake --build $armBuild --target net_server.elf ps_init.elf
if ($LASTEXITCODE -ne 0) { throw 'ARM build failed' }

$sizeOutput = & (Join-Path $compilerPath 'arm-xilinx-eabi-size.exe') -A (Join-Path $armBuild 'net_server.elf')
$textRow = $sizeOutput | Select-String '^\.text\s+(\d+)'
$textBytes = if ($textRow) { [int64]$textRow.Matches[0].Groups[1].Value } else { 0 }

$nmOutput = & (Join-Path $compilerPath 'arm-xilinx-eabi-nm.exe') -n (Join-Path $armBuild 'net_server.elf')
if ($LASTEXITCODE -ne 0) { throw 'arm-xilinx-eabi-nm failed' }
$dataAbort = ($nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_data_abort_handler$').Matches[0].Groups[1].Value
$prefetchAbort = ($nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_prefetch_abort_handler$').Matches[0].Groups[1].Value
$undefAbort = ($nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_undefined_handler$').Matches[0].Groups[1].Value
$teardownPark = ($nmOutput | Select-String '^([0-9a-fA-F]+)\s+\w\s+freescope_net_teardown_park$').Matches[0].Groups[1].Value

$manifest = [ordered]@{
    target = 'net_server'
    mode = 'baremetal-lwip211-raw'
    optimization = 'O3'
    cache_mode = 'MMU-L1-L2'
    dma_nc_section = '0x08000000..0x080FFFFF'
    ip = '192.168.2.1/24'
    mac = '02:46:53:43:50:01'
    text_bytes = $textBytes
    abort_handlers = [ordered]@{
        data = ('0x' + $dataAbort)
        prefetch = ('0x' + $prefetchAbort)
        undef = ('0x' + $undefAbort)
    }
    teardown_park_addr = ('0x' + $teardownPark)
    net_server_elf = (Get-FileHash (Join-Path $armBuild 'net_server.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    net_server_bin = (Get-FileHash (Join-Path $armBuild 'net_server.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
    ps_init_elf = (Get-FileHash (Join-Path $armBuild 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    compiler = (& (Join-Path $compilerPath 'arm-xilinx-eabi-gcc.exe') --version | Select-Object -First 1)
}
$manifestPath = Join-Path $armBuild 'net-build-manifest.json'
$manifest | ConvertTo-Json | Set-Content $manifestPath -Encoding UTF8

Write-Host "Built net_proto_tests, net_server.elf (.text=$textBytes B), and ps_init.elf in $armBuild"
