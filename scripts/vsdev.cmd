@echo off
rem Runs a command inside the MSVC x64 developer environment, with the portable tools from
rem ..\..\tools (CMake, Ninja, pluginval) prepended to PATH. Hermes / a plain shell is not a
rem Developer PowerShell, so cl.exe, rc.exe and the ASan runtime DLL would otherwise be missing.
rem
rem Usage:  scripts\vsdev.cmd cmake --preset win-asan
setlocal

set "TOOLS=%~dp0..\..\tools"
set "PATH=%TOOLS%\cmake\bin;%TOOLS%\ninja;%TOOLS%\pluginval;%PATH%"

rem The presets point TEMP/TMP at ..\..\temp\tmp. cl.exe cannot create its intermediate files when
rem that directory is missing. So make sure the workspace folders exist before every build.
for %%d in ("%~dp0..\..\temp\tmp" "%~dp0..\..\temp\StemEditor" "%~dp0..\..\models" "%~dp0..\..\vst3_staging" "%~dp0..\..\cmake_cache") do (
    if not exist "%%~d" mkdir "%%~d" >nul 2>&1
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vsdev: vswhere.exe not found; is Visual Studio installed?
    exit /b 1
)

set "VSPATH="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
    echo vsdev: no Visual Studio installation with the C++ x64 toolset was found.
    exit /b 1
)

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo vsdev: vcvars64.bat failed.
    exit /b 1
)

%*
exit /b %errorlevel%
