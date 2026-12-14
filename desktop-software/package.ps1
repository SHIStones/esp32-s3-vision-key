#Requires -Version 5.1
# 打包上位机绿色免安装包（Windows x64，解压即跑，无需安装 Qt / VC++ Redist）。
# 用法：在 desktop-software 目录下执行
#   powershell -ExecutionPolicy Bypass -File package.ps1
# 产物：dist\VisionHookTool\（自包含目录）与 dist\VisionHookTool-<ver>-win-x64.zip
#       两个产物都留在 desktop-software\dist\ 里，与固件产物分开
$ErrorActionPreference = 'Stop'

$projDir  = $PSScriptRoot
$qtBin    = if ($env:QTDIR) { Join-Path $env:QTDIR 'bin' } else { 'C:\Qt\5.15.2\msvc2019_64\bin' }
$ver      = (Select-String -LiteralPath (Join-Path $projDir 'VisionHookTool.pro') -Pattern '(?m)^\s*VERSION\s*=\s*([0-9][0-9.]*)').Matches[0].Groups[1].Value
if (-not $ver) { throw 'VisionHookTool.pro 里没找到 VERSION' }
$distRoot = Join-Path $projDir 'dist'
$stage    = Join-Path $distRoot 'VisionHookTool'
$zip      = Join-Path $distRoot "VisionHookTool-$ver-win-x64.zip"

# 1. 编译 release（内部加载 VS2019 环境、qmake、nmake）
& cmd /c (Join-Path $projDir 'build.bat')
if ($LASTEXITCODE -ne 0) { throw 'build.bat 编译失败' }

# 2. windeployqt 收集 Qt 运行时与插件
$exe = Join-Path $projDir 'build\bin\VisionHookTool.exe'
& (Join-Path $qtBin 'windeployqt.exe') --release --no-translations --no-system-d3d-compiler --no-opengl-sw $exe
if ($LASTEXITCODE -ne 0) { throw 'windeployqt 部署失败' }
# windeployqt 从 VS 的 Redist 目录里会顺手把 vc_redist.x64.exe（25 MB 安装器）也拷进来，
# 我们只需要 CRT 的 DLL，安装器对绿色包没用，删掉。
Get-ChildItem (Join-Path $projDir 'build\bin') -Filter 'vc_redist*.exe' -Recurse -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue

# 3. 清空并重建 staging 目录
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item (Join-Path $projDir 'build\bin\*') $stage -Recurse -Force
Get-ChildItem $stage -Filter 'vc_redist*.exe' -Recurse -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue

# 4. 补 VC++ 可合并运行库（mergeable CRT，目标机无需另装 VC Redist）
#    自动按 vswhere 找当前安装的 VS（2019 / 2022 均可），再挑 x64 的 MSVC CRT 子目录。
$vsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vsWhere)) { $vsWhere = "$env:ProgramFiles\Microsoft Visual Studio\Installer\vswhere.exe" }
if (-not (Test-Path $vsWhere)) { throw '未找到 vswhere.exe，请安装带 C++ 工作负载的 Visual Studio' }
$vsPath = (& $vsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
if (-not $vsPath) { throw '未找到 MSVC x64 工具链' }
$crtRoot = Join-Path $vsPath 'VC\Redist\MSVC'
if (-not (Test-Path $crtRoot)) { throw "未找到 VC 运行库目录: $crtRoot" }
$crtDir = (Get-ChildItem $crtRoot -Recurse -Directory -Filter 'Microsoft.VC14*.CRT' |
    Where-Object { $_.FullName -match '\\x64\\' -and $_.FullName -notmatch 'onecore' } |
    Sort-Object FullName -Descending |
    Select-Object -First 1).FullName
if (-not $crtDir) { throw "未找到 VS x64 CRT 目录: $crtRoot" }
$crtDlls = @(
    'msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','msvcp140_atomic_wait.dll',
    'msvcp140_codecvt_ids.dll','vcruntime140.dll','vcruntime140_1.dll','concrt140.dll'
)
foreach ($d in $crtDlls) {
    $src = Join-Path $crtDir $d
    if (Test-Path $src) { Copy-Item $src $stage -Force } else { Write-Warning "缺少 CRT: $d" }
}

# 5. 包内使用说明
$readme = @"
VisionHookTool $ver  —  ESP32-S3 视觉触发配置工具（Windows x64 绿色版）

【运行要求】Windows 10 / 11 64 位，无需安装 Qt 或 VC++ 运行库。
【启动】双击 VisionHookTool.exe。
【连接】设备通过 USB 串行/JTAG 接上电脑后，在左侧选择板子的串口号（如 COM3 / COM74，115200 8N1），点连接。
【说明】
- 本目录已内置 Qt5 运行时与 VC++ 运行库，可整体拷贝到其它电脑直接运行；请勿删除 platforms / styles / imageformats / iconengines 子目录。
- 程序会在本机注册表 HKCU 下记住上次选择的串口号与波特率，不写入其它系统目录。
"@
Set-Content -Encoding UTF8 (Join-Path $stage '使用说明.txt') $readme

# 6. 压缩为 zip 绿色包
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip -Force

Write-Host "绿色目录: $stage"
Write-Host "绿色压缩包: $zip"
