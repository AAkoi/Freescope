param(
    [ValidateSet('O2', 'O3', 'Os')][string]$Optimization = 'O2',
    [ValidateSet('XRGB8888', 'RGB565')][string]$PixelFormat = 'XRGB8888',
    [int]$Frames = 12
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$python = 'C:\Program Files\Python311\python.exe'
$cmake = 'cmake'
$ninja = 'ninja'
$fontSource = Join-Path $root '..\simulator\assets\fonts\BarlowSemiCondensed-Medium.ttf'
$fontHeader = Join-Path $root 'app\barlow_font_generated.h'

& $python (Join-Path $PSScriptRoot 'generate_font.py') $fontSource $fontHeader

$hostBuild = Join-Path $root 'build\host'
& $cmake -S $root -B $hostBuild -G Ninja -DBUILD_ARM=OFF
& $cmake --build $hostBuild --target host_ref
& (Join-Path $hostBuild 'host_ref.exe') --frames $Frames --emit-header (Join-Path $root 'app\expected_crc.h')

$armBuild = Join-Path $root 'build\arm'
$formatDefine = if ($PixelFormat -eq 'RGB565') { '1' } else { '0' }
$cFlags = "-DFREESCOPE_DEFAULT_RGB565=$formatDefine -DFREESCOPE_BENCHMARK_FRAMES=$Frames"
$toolchain = Join-Path $PSScriptRoot 'arm-none-eabi-toolchain.cmake'
& $cmake -S $root -B $armBuild -G Ninja -DBUILD_ARM=ON "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DFREESCOPE_OPTIMIZATION=$Optimization" "-DCMAKE_C_FLAGS=$cFlags"
& $cmake --build $armBuild --target benchmark.elf ps_init.elf

$manifest = [ordered]@{
    optimization = $Optimization
    pixel_format = $PixelFormat
    frames = $Frames
    host_ref = (Get-FileHash (Join-Path $hostBuild 'host_ref.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    benchmark_elf = (Get-FileHash (Join-Path $armBuild 'benchmark.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    benchmark_bin = (Get-FileHash (Join-Path $armBuild 'benchmark.bin') -Algorithm SHA256).Hash.ToLowerInvariant()
    ps_init_elf = (Get-FileHash (Join-Path $armBuild 'ps_init.elf') -Algorithm SHA256).Hash.ToLowerInvariant()
    compiler = (& 'G:\dowmload\Vivado20222\Vitis\2022.2\gnu\aarch32\nt\gcc-arm-none-eabi\bin\arm-none-eabi-gcc.exe' --version | Select-Object -First 1)
}
$manifest | ConvertTo-Json | Set-Content (Join-Path $armBuild 'build-manifest.json') -Encoding UTF8
Write-Host "Built host_ref and ARM images in $armBuild"
