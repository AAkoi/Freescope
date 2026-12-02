param([string]$VivadoBin = 'G:\dowmload\Vivado20222\Vivado\2022.2\bin')
$ErrorActionPreference = 'Stop'
$plRoot = Split-Path -Parent $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $plRoot '..\..')).Path
$build = Join-Path $plRoot 'build\sim'
New-Item -ItemType Directory -Force -Path $build | Out-Null
$cppBuild = Join-Path $plRoot 'build'
$gpp = 'C:\msys64\mingw64\bin\g++.exe'
# Compile the renderer's LUT method and palette without the display runtime.
$renderer = Get-Content -Raw (Join-Path $repoRoot 'zynq\c4\rgb565_waveform.cpp')
$theme = Get-Content -Raw (Join-Path $repoRoot 'simulator\src\ui_theme.hpp')
$lutParts = @(
    @{ Source = $theme; Signature = 'inline unsigned channelColorValue' }
    @{ Source = $renderer; Signature = 'inline std::uint16_t packRgb565' }
    @{ Source = $renderer; Signature = 'void Rgb565WaveformRenderer::rebuildPhosphorLut' }
)
$extracted = foreach ($part in $lutParts) {
    $match = [regex]::Match($part.Source, [regex]::Escape($part.Signature) + '[^\r\n]+\r?\n\{[\s\S]*?\r?\n\}')
    if (!$match.Success) { throw "Renderer LUT extraction failed for $($part.Signature)" }
    $match.Value
}
@('namespace ui {', $extracted[0], '}', $extracted[1], $extracted[2]) |
    Set-Content -Encoding ascii (Join-Path $build 'renderer_lut.inc')
& $gpp -std=c++17 -O2 -Wall -Wextra -Werror "-I$repoRoot/dsp/src" "-I$build" (Join-Path $plRoot 'sim\gen_pl_vectors.cpp') `
    (Join-Path $repoRoot 'dsp\src\hmcad1511.cpp') (Join-Path $repoRoot 'dsp\src\trigger_engine.cpp') `
    -o (Join-Path $cppBuild 'gen_pl_vectors.exe')
if ($LASTEXITCODE -ne 0) { throw "vector generator link failed with $LASTEXITCODE" }
& (Join-Path $cppBuild 'gen_pl_vectors.exe') (Join-Path $build 'pl_vectors.txt')
if ($LASTEXITCODE -ne 0) { throw "vector generator failed with $LASTEXITCODE" }
$sources = @(
    (Join-Path $plRoot 'rtl\hmcad1511_rx.v'),
    (Join-Path $plRoot 'rtl\pl_trigger_core.v'),
    (Join-Path $plRoot 'rtl\pl_deep_dma.v'),
    (Join-Path $plRoot 'rtl\pl_phosphor_hist.v'),
    (Join-Path $plRoot 'rtl\pl_heat_lut.v'),
    (Join-Path $plRoot 'rtl\pl_span_raster.v'),
    (Join-Path $plRoot 'rtl\freescope_pl_top.v'),
    (Join-Path $plRoot 'sim\tb_pl_baseline.v')
)
Push-Location $build
try {
    & (Join-Path $VivadoBin 'xvlog.bat') @sources
    if ($LASTEXITCODE -ne 0) { throw "xvlog failed with $LASTEXITCODE" }
    & (Join-Path $VivadoBin 'xelab.bat') tb_pl_baseline -s tb_pl_baseline_sim
    if ($LASTEXITCODE -ne 0) { throw "xelab failed with $LASTEXITCODE" }
    & (Join-Path $VivadoBin 'xsim.bat') tb_pl_baseline_sim -runall -log xsim.log
    if ($LASTEXITCODE -ne 0) { throw "xsim failed with $LASTEXITCODE" }
    if ((Select-String -Path 'xsim.log' -Pattern 'Fatal:|Error:' -Quiet) -or
        !(Select-String -Path 'xsim.log' -SimpleMatch 'PASS tb_pl_baseline' -Quiet)) { throw 'xsim did not pass the testbench' }
} finally { Pop-Location }
