# Build helper: locates the local ESP-IDF installation, activates it and runs idf.py.
# Usage:  .\build.ps1 build      |  .\build.ps1 flash -Port COM3  |  .\build.ps1 monitor
param(
    [Parameter(Position = 0)]
    [ValidateSet('build', 'flash', 'monitor', 'flash-monitor', 'clean', 'fullclean', 'menuconfig', 'set-target', 'size', 'reconfigure')]
    [string]$Action = 'build',

    [string]$Port = '',
    [string]$ExtraArgs = ''
)

$ErrorActionPreference = 'Stop'

$idfRoot = $env:IDF_ROOT
if (-not $idfRoot) { $idfRoot = 'D:\Espressif' }

$jsonPath = Join-Path $idfRoot 'esp_idf.json'
if (-not (Test-Path -LiteralPath $jsonPath)) { throw "ESP-IDF config not found: $jsonPath" }

$cfg = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
$selected = $cfg.idfSelectedId
$idfPath = $cfg.idfInstalled.$selected.path -replace '/', '\'
$pythonExe = $cfg.idfInstalled.$selected.python -replace '/', '\'
$venvPath = Split-Path (Split-Path $pythonExe -Parent) -Parent

$env:IDF_PATH = $idfPath
$env:IDF_TOOLS_PATH = $idfRoot
$env:IDF_PYTHON_ENV_PATH = $venvPath

$activatePy = Join-Path $idfPath 'tools\activate.py'
$exportPs1 = & $pythonExe $activatePy --export | Select-Object -Last 1
if (-not (Test-Path -LiteralPath $exportPs1)) { throw "Failed to activate ESP-IDF environment ($exportPs1)" }
. $exportPs1

$idfPy = Join-Path $idfPath 'tools\idf.py'

function Invoke-IdfPy {
    param([string[]]$IdfArgs)
    & $pythonExe $idfPy @IdfArgs
}

switch ($Action) {
    'set-target'     { Invoke-IdfPy @('set-target', 'esp32s3') }
    'clean'          { Invoke-IdfPy @('clean') }
    'fullclean'      { Invoke-IdfPy @('fullclean') }
    'menuconfig'     { Invoke-IdfPy @('menuconfig') }
    'flash'          { if ($Port) { Invoke-IdfPy @('-p', $Port, 'flash') } else { Invoke-IdfPy @('flash') } }
    'monitor'        { if ($Port) { Invoke-IdfPy @('-p', $Port, 'monitor') } else { Invoke-IdfPy @('monitor') } }
    'flash-monitor'  { if ($Port) { Invoke-IdfPy @('-p', $Port, 'flash', 'monitor') } else { Invoke-IdfPy @('flash', 'monitor') } }
    'size'           { Invoke-IdfPy @('size') }
    'reconfigure'    { Invoke-IdfPy @('reconfigure') }
    default {
        $a = @('build')
        if ($ExtraArgs) { $a += $ExtraArgs.Split(' ') }
        Invoke-IdfPy $a
    }
}
exit $LASTEXITCODE