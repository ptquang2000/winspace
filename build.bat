@echo off
rem build.bat [arm64|x64]   needs cl: run it anywhere, it finds the Visual Studio tools itself.
setlocal
cd /d "%~dp0"
set ARCH=%1
if "%ARCH%"=="" if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set ARCH=arm64
if "%ARCH%"=="" set ARCH=x64
set HOST=x64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set HOST=arm64
set VCARCH=%HOST%_%ARCH%
if "%HOST%"=="%ARCH%" set VCARCH=%ARCH%
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VS=%%i
if "%VS%"=="" echo Visual Studio Build Tools not found & exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" %VCARCH% >nul || exit /b 1

set OUT=build\%ARCH%
if not exist %OUT% mkdir %OUT%
set CFLAGS=/nologo /std:c17 /W4 /WX /O2 /Zi /MT /DUNICODE /D_UNICODE /Fo%OUT%\ /Fd%OUT%\
set LIBS=user32.lib dbghelp.lib urlmon.lib dwmapi.lib
cl %CFLAGS% src\shell.c src\detour.c /LD /Fe%OUT%\winspace_shell.dll /link /incremental:no user32.lib || exit /b 1
cl %CFLAGS% src\winspace.c src\platform.c /Fe%OUT%\winspace.exe /link /incremental:no %LIBS% || exit /b 1
cl %CFLAGS% test\shell_test.c src\platform.c /Fe%OUT%\shell_test.exe /link /incremental:no %LIBS% || exit /b 1
cl %CFLAGS% test\detour_test.c src\detour.c /Fe%OUT%\detour_test.exe /link /incremental:no user32.lib || exit /b 1
echo built %OUT%
