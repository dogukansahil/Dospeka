@echo off
rem Dospeka build script for Windows (MSVC).
rem Usage: build.bat [release ^| debug ^| test ^| cover ^| clean]
rem Requires Visual Studio 2019+ or the free "Build Tools for Visual Studio"
rem with the "Desktop development with C++" workload. No other dependencies.

setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

set "MODE=%~1"
if "%MODE%"=="" set "MODE=release"

if /i "%MODE%"=="clean" (
    if exist build\windows rmdir /s /q build\windows
    echo Cleaned.
    exit /b 0
)

rem --- Locate the compiler -------------------------------------------------
where cl >nul 2>nul
if not errorlevel 1 goto have_cl

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vs
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto no_vs
call "%VSDIR%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul
if errorlevel 1 goto no_vs
where cl >nul 2>nul
if errorlevel 1 goto no_vs

:have_cl
if not exist build\windows\obj mkdir build\windows\obj
if not exist build\windows\gen mkdir build\windows\gen

set "CORE=src\core\dsbuf.c src\core\sha1.c src\core\http.c src\core\ws.c src\core\pcm.c src\core\png.c src\core\qr.c src\core\icon.c"
set "ENGINE=src\engine\os.c src\engine\netif.c src\engine\server.c build\windows\gen\client_page.c"
set "NETLIBS=ws2_32.lib iphlpapi.lib"
set "WARN=/W4 /wd4100 /wd4996"
set "COMMON=/nologo /std:c11 /utf-8 %WARN% /Isrc /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN"

if /i "%MODE%"=="cover" (
    rem Draws docs\images\cover.png, the README banner and social preview.
    cl /nologo /O2 /W4 /utf-8 /Isrc /DUNICODE /D_UNICODE tools\mkcover.c src\core\icon.c src\core\qr.c /Fo:build\windows\obj\ /Fe:build\windows\mkcover.exe gdi32.lib gdiplus.lib >build\windows\mkcover_build.log
    if errorlevel 1 ( type build\windows\mkcover_build.log & echo Cover tool build failed. & exit /b 1 )
    build\windows\mkcover.exe docs\images\cover.png
    if errorlevel 1 exit /b 1
    echo Done: docs\images\cover.png
    exit /b 0
)

if /i "%MODE%"=="debug" (
    set "OPT=/Od /Zi /MTd /D_DEBUG"
    set "LOPT=/DEBUG"
) else (
    set "OPT=/O2 /MT /GS /guard:cf /DNDEBUG"
    set "LOPT=/OPT:REF /OPT:ICF /GUARD:CF"
)

rem --- The web page, built into the program -------------------------------
echo [1/5] Embedding the web page...
cl /nologo /O2 /W4 tools\embed.c /Fo:build\windows\obj\ /Fe:build\windows\embed.exe >build\windows\embed_build.log
if errorlevel 1 ( type build\windows\embed_build.log & echo Embed tool build failed. & exit /b 1 )
build\windows\embed.exe web\client.html ds_client_page build\windows\gen\client_page.c
if errorlevel 1 ( echo Embedding failed. & exit /b 1 )

rem --- Tests (core, and the engine over a loopback socket) -----------------
echo [2/5] Building and running tests...
cl %COMMON% %OPT% tests\test_main.c tests\test_core.c tests\test_qr.c tests\test_engine.c %CORE% %ENGINE% /Fo:build\windows\obj\ /Fe:build\windows\test_dospeka.exe /link %LOPT% %NETLIBS% >build\windows\test_build.log
if errorlevel 1 ( type build\windows\test_build.log & echo Test build failed. & exit /b 1 )
build\windows\test_dospeka.exe
if errorlevel 1 ( echo Tests failed. & exit /b 1 )
if /i "%MODE%"=="test" exit /b 0

rem --- Icon -----------------------------------------------------------------
echo [3/5] Drawing the icon...
cl /nologo /O2 /W4 /Isrc tools\mkicon.c src\core\icon.c src\core\png.c src\core\dsbuf.c /Fo:build\windows\obj\ /Fe:build\windows\mkicon.exe >build\windows\mkicon_build.log
if errorlevel 1 ( type build\windows\mkicon_build.log & echo Icon tool build failed. & exit /b 1 )
build\windows\mkicon.exe build\windows\Dospeka.ico
if errorlevel 1 ( echo Icon generation failed. & exit /b 1 )

rem --- Resources ------------------------------------------------------------
echo [4/5] Compiling resources...
rc /nologo /i build\windows /i src /fo build\windows\Dospeka.res src\platform\win32\Dospeka.rc
if errorlevel 1 ( echo Resource compilation failed. & exit /b 1 )

rem --- Application ----------------------------------------------------------
echo [5/5] Building Dospeka.exe...
set "APP=src\platform\win32\main.c src\platform\win32\capture_wasapi.c src\platform\win32\install.c src\platform\win32\settings.c src\platform\win32\util.c"
set "LIBS=user32.lib gdi32.lib comctl32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib dwmapi.lib uxtheme.lib uuid.lib msimg32.lib avrt.lib %NETLIBS%"
cl %COMMON% %OPT% %APP% %CORE% %ENGINE% build\windows\Dospeka.res /Fo:build\windows\obj\ /Fe:build\windows\Dospeka.exe /link %LOPT% /SUBSYSTEM:WINDOWS /MANIFEST:NO %LIBS%
if errorlevel 1 ( echo Build failed. & exit /b 1 )

echo.
echo Done: build\windows\Dospeka.exe
exit /b 0

:no_vs
echo error: MSVC was not found.
echo Install "Build Tools for Visual Studio" with the C++ workload, or run this
echo script from a "x64 Native Tools Command Prompt for VS".
exit /b 1
