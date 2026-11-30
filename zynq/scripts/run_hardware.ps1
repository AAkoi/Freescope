param(
    [string]$ArmBuild = (Join-Path $PSScriptRoot '..\build\arm'),
    [string]$Output = (Join-Path $PSScriptRoot '..\build\hardware-current'),
    [int]$Repeats = 2,
    [int]$TimeoutSeconds = 180
)
$ErrorActionPreference = 'Stop'
& python -B (Join-Path $PSScriptRoot 'run_hardware.py') --arm-build $ArmBuild --output $Output --repeats $Repeats --timeout-seconds $TimeoutSeconds
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
