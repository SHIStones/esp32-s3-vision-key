# Build helper: locates a local ESP-IDF installation, activates it and runs idf.py.
# Usage:  .\build.ps1 build      |  .\build.ps1 flash -Port COM74  |  .\build.ps1 monitor
#
# IDF selection order:
#   1. $env:IDF_PATH (if it contains tools\idf.py)
#   2. newest  <IDF_ROOT>\frameworks\esp-idf-v*   (git checkout, e.g. v6.1)
#   3. the installation registered in <IDF_ROOT>\esp_idf.json (idfSelectedId)
param(
    [Parameter(Position = 0)]
    [ValidateSet('build', 'flash', 'monitor', 'flash-monitor', 'clean', 'fullclean', 'menuconfig', 'set-target', 'size', 'reconfigure')]
    [string]$Action = 'build',

    [string]$Port = '',
    [string]$ExtraArgs = '',

    [string]$IdfPath = ''
)

$ErrorActionPreference = 'Stop'

$idfRoot = $env:IDF_ROOT
if (-not $idfRoot) { $idfRoot = 'D:\Espressif' }

function Test-IdfDir {
    param([string]$Path)
    if (-not $Path) { return $false }
    return (Test-Path -LiteralPath (Join-Path $Path 'tools\idf.py'))
}

# 为 git 检出的 IDF 找对应的 python 环境（idf6.1_py3.11_env 之类）
function Find-PythonFor {
    param([string]$IdfDir, [string]$Root)
    $ver = (Split-Path $IdfDir -Leaf) -replace '^esp-idf-v?', ''
    $parts = $ver.Split('.')
    $short = if ($parts.Count -ge 2) { "$($parts[0]).$($parts[1])" } else { $ver }
    $envRoot = Join-Path $Root 'python_env'
    if (Test-Path $envRoot) {
        $hit = Get-ChildItem $envRoot -Directory -Filter "idf$($short)_py*_env" |
            Where-Object { Test-Path (Join-Path $_.FullName 'Scripts\python.exe') } |
            Select-Object -First 1
        if ($hit) { return (Join-Path $hit.FullName 'Scripts\python.exe') }
    }
    return $null
}

# 1) 显式指定
if ($IdfPath -and (Test-IdfDir $IdfPath)) {
    $idfPath = $IdfPath
}
# 2) 环境变量
if (-not $idfPath -and (Test-IdfDir $env:IDF_PATH)) {
    $idfPath = $env:IDF_PATH
}
# 3) frameworks 下版本号最大的那个
if (-not $idfPath) {
    $fw = Join-Path $idfRoot 'frameworks'
    if (Test-Path $fw) {
        $cand = Get-ChildItem $fw -Directory -Filter 'esp-idf-v*' |
            Where-Object { Test-IdfDir $_.FullName } |
            Sort-Object { try { [version](($_.Name -replace '^esp-idf-v', '')) } catch { [version]'0.0' } } -Descending |
            Select-Object -First 1
        if ($cand) { $idfPath = $cand.FullName }
    }
}
# 4) 安装器登记的那套
if (-not $idfPath) {
    $jsonPath = Join-Path $idfRoot 'esp_idf.json'
    if (-not (Test-Path -LiteralPath $jsonPath)) { throw "ESP-IDF not found. Set IDF_ROOT or IDF_PATH (checked $idfRoot)." }
    $cfg = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
    $selected = $cfg.idfSelectedId
    $idfPath = $cfg.idfInstalled.$selected.path -replace '/', '\'
    if (-not (Test-IdfDir $idfPath)) { throw "Registered ESP-IDF is invalid: $idfPath" }
}

$pythonExe = Find-PythonFor -IdfDir $idfPath -Root $idfRoot
if (-not $pythonExe) {
    $jsonPath = Join-Path $idfRoot 'esp_idf.json'
    if (Test-Path -LiteralPath $jsonPath) {
        $cfg = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
        $pythonExe = $cfg.idfInstalled.$($cfg.idfSelectedId).python -replace '/', '\'
    }
}
if (-not $pythonExe -or -not (Test-Path -LiteralPath $pythonExe)) {
    throw "Python env for ESP-IDF not found under $idfRoot\python_env. Run install.bat in $idfPath first."
}

$env:IDF_PATH = $idfPath
$env:IDF_TOOLS_PATH = $idfRoot
$env:IDF_PYTHON_ENV_PATH = Split-Path (Split-Path $pythonExe -Parent) -Parent

Write-Host "[INFO] ESP-IDF : $idfPath"
Write-Host "[INFO] Python  : $pythonExe"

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