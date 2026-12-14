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

# Always operate on the firmware project this script lives in, no matter the current directory
Set-Location -LiteralPath $PSScriptRoot

$idfRoot = $env:IDF_ROOT
if (-not $idfRoot) { $idfRoot = 'D:\Espressif' }

function Test-IdfDir {
    param([string]$Path)
    if (-not $Path) { return $false }
    return (Test-Path -LiteralPath (Join-Path $Path 'tools\idf.py'))
}

# Pick the python env that matches a git-checked-out IDF (e.g. idf6.1_py3.11_env)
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

# 1) explicit parameter
if ($IdfPath -and (Test-IdfDir $IdfPath)) {
    $idfPath = $IdfPath
}
# 2) environment variable
if (-not $idfPath -and (Test-IdfDir $env:IDF_PATH)) {
    $idfPath = $env:IDF_PATH
}
# 3) newest esp-idf-v* under frameworks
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
# 4) whatever the Espressif installer registered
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

# ESP-IDF's own export.bat picks the python env from PATH; it must see this IDF's python first,
# otherwise it looks for a <major>.<minor> env that does not exist. Run everything through one
# cmd session so the exported PATH/IDF_PATH stay together.
$pythonDir = Split-Path $pythonExe -Parent
$gitDir = Get-ChildItem (Join-Path $idfRoot 'tools\idf-git') -Directory -ErrorAction SilentlyContinue |
          Sort-Object Name -Descending | Select-Object -First 1
$gitCmdDir = if ($gitDir) { Join-Path $gitDir.FullName 'cmd' } else { '' }

function Invoke-IdfPy {
    param([string[]]$IdfArgs)
    $bat = Join-Path $env:TEMP 'idf_build_ps1.bat'
    $lines = @(
        '@echo off',
        ('set "IDF_PATH=' + $idfPath + '"'),
        ('set "IDF_TOOLS_PATH=' + $idfRoot + '"'),
        ('set "PATH=' + $pythonDir + ';' + $gitCmdDir + ';%PATH%"'),
        ('call "' + $idfPath + '\export.bat" >nul 2>&1'),
        ('cd /d "' + $PSScriptRoot + '"'),
        ('idf.py ' + ($IdfArgs -join ' '))
    )
    [IO.File]::WriteAllLines($bat, $lines, [Text.Encoding]::ASCII)
    & cmd /c "`"$bat`""
    return $LASTEXITCODE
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