param([string]$FreesdrRoot = 'G:\freesdr\freesdr-fw')

$ErrorActionPreference = 'Stop'
$openocd = 'G:\dowmload\openocd\bin\openocd.exe'
$config = Join-Path $FreesdrRoot 'board\hwtest\openocd\scan-chain.cfg'
$bridge = Join-Path $FreesdrRoot 'scripts\freesdr_d2xx_openocd.py'
$log = Join-Path $PSScriptRoot '..\build\jtag-scan.log'
New-Item -ItemType Directory -Force -Path (Split-Path $log) | Out-Null
& python -u $bridge --run --merge-output --timeout 45 --openocd $openocd -- `
    -s 'G:\dowmload\openocd\openocd\scripts' -f $config 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "JTAG scan failed. See $log" }
