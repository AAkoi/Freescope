param(
    [string]$ArmBuild = (Join-Path $PSScriptRoot '..\build\arm'),
    [int]$Repeats = 2,
    [int]$TimeoutSeconds = 600
)
$ErrorActionPreference = 'Stop'
& python (Join-Path $PSScriptRoot 'run_hardware.py') --arm-build $ArmBuild --output (Join-Path $PSScriptRoot '..\build\hardware-run') --repeats $Repeats --timeout-seconds $TimeoutSeconds
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
