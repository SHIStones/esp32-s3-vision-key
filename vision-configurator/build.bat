@echo off
rem VisionConfigurator local build: load VS2019 env, qmake, nmake release.
setlocal
call "F:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
cd /d "%~dp0"
"C:\Qt\5.15.2\msvc2019_64\bin\qmake.exe" VisionConfigurator.pro || exit /b 1
nmake release || exit /b 1
endlocal
