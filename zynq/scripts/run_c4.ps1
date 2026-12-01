param(
    [ValidateRange(2, 2)][int]$Repeats = 2,
    [ValidateRange(1, 16)][int]$ParallelJobs = 8,
    [switch]$DumpC4_2Framebuffer,
    [switch]$PsInitialized
)
$ErrorActionPreference = 'Stop'
$buildScript = Join-Path $PSScriptRoot 'build_c4.ps1'
$experiments = @(
    'c4_2_scope_fastpath_quad_1gsps',
    'c4_0_scope_partial_quad',
    'c4_1_scope_direct_quad',
    'c4_3_scope_fastpath_single_1gsps',
    'c4_4_scope_fastpath_live_adc_quad'
)
foreach ($experiment in $experiments) {
    Write-Host "Building and running $experiment with $Repeats volatile repeats"
    $parameters = @{ExperimentName = $experiment; RunHardware = $true; Repeats = $Repeats
        ParallelJobs = $ParallelJobs; PsInitialized = [bool]$PsInitialized}
    if ($DumpC4_2Framebuffer -and $experiment -eq 'c4_2_scope_fastpath_quad_1gsps') {
        $dump = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\c4\c4_2_hw_framebuffer.bin'
        $parameters.DumpFramebuffer = $dump
    }
    & $buildScript @parameters
    if ($LASTEXITCODE -ne 0) { throw "C4 experiment failed: $experiment" }
    $PsInitialized = $true
}
Write-Host 'All five C4 archives are complete under build/c4.'
