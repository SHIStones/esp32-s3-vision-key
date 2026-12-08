@echo off
rem VisionConfigurator local build: auto-detect Visual Studio + Qt 5.15.2, then qmake + nmake (release).
rem Optional overrides:
rem   set QTDIR=C:\Qt\5.15.2\msvc2019_64     (Qt kit that provides bin\qmake.exe)
setlocal

if "%QTDIR%"=="" set "QTDIR=C:\Qt\5.15.2\msvc2019_64"
if not exist "%QTDIR%\bin\qmake.exe" (
  echo [ERROR] qmake.exe not found in "%QTDIR%\bin".
  echo         Install Qt 5.15.2 MSVC2019 64-bit, or set QTDIR to an existing kit.
  exit /b 1
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [ERROR] vswhere.exe not found. Install Visual Studio 2019/2022 with "Desktop development with C++".
  exit /b 1
)

set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo [ERROR] No MSVC x64 toolchain found. Check your Visual Studio installation.
  exit /b 1
)
if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" (
  echo [ERROR] vcvars64.bat missing under "%VSPATH%".
  exit /b 1
)

echo [INFO] MSVC: %VSPATH%
echo [INFO] Qt  : %QTDIR%
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [ERROR] failed to initialize MSVC environment.
  exit /b 1
)

cd /d "%~dp0"
"%QTDIR%\bin\qmake.exe" VisionConfigurator.pro -spec win32-msvc CONFIG+=release
if errorlevel 1 (
  echo [ERROR] qmake failed.
  exit /b 1
)
nmake /NOLOGO
if errorlevel 1 (
  echo [ERROR] nmake failed.
  exit /b 1
)
echo BUILD_OK
endlocal