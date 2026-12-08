@echo off
rem Downloads and unpacks the pinned stems.cpp runtime (core + Vulkan) into ..\..\tools\stems-runtime.
rem Both archives are checked against their published SHA-256. Configure does this automatically. This
rem script is for a fresh workspace before the first build.
set "HERE=%~dp0"
set "TOOLS=%HERE%..\..\tools"
set "PATH=%TOOLS%\cmake\bin;%PATH%"
"%TOOLS%\cmake\bin\cmake.exe" -P "%HERE%..\cmake\StemsRuntime.cmake"
exit /b %errorlevel%
