param(
    [ValidateRange(2, 2)][int]$Repeats = 2,
    [ValidateRange(1, 16)][int]$ParallelJobs = 8
)

$ErrorActionPreference = 'Stop'
$buildScript = Join-Path $PSScriptRoot 'build_c3.ps1'
$experiments = @(
    @{ Name = 'c3_1a_bm_lvgl_xrgb8888'; Model = 'BareMetal'; Pixel = 'XRGB8888' },
    @{ Name = 'c3_1b_bm_lvgl_rgb565'; Model = 'BareMetal'; Pixel = 'RGB565' },
    @{ Name = 'c3_2a_rtos_single_xrgb8888'; Model = 'FreeRTOSSingle'; Pixel = 'XRGB8888' },
    @{ Name = 'c3_2b_rtos_single_rgb565'; Model = 'FreeRTOSSingle'; Pixel = 'RGB565' },
    @{ Name = 'c3_3a_rtos_acq_xrgb8888'; Model = 'FreeRTOSAcq'; Pixel = 'XRGB8888' },
    @{ Name = 'c3_3b_rtos_acq_rgb565'; Model = 'FreeRTOSAcq'; Pixel = 'RGB565' }
)

foreach ($experiment in $experiments) {
    Write-Host "Building and running $($experiment.Name) with $Repeats consecutive volatile repeats"
    & $buildScript -ExperimentName $experiment.Name -Model $experiment.Model `
        -PixelFormat $experiment.Pixel -RunHardware -Repeats $Repeats -ParallelJobs $ParallelJobs
    if ($LASTEXITCODE -ne 0) { throw "C3 experiment failed: $($experiment.Name)" }
}

Write-Host 'All six C3 archives are complete under build/c3.'
