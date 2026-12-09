@echo off
rem Downloads the pinned MIT models into ..\..\models, verifying each against the SHA-256 that the
rem C++ ModelCatalog pins, so a truncated or swapped file is rejected before it reaches a test.
set "HERE=%~dp0"
"%HERE%vsdev.cmd" cmake -DGET_STEMMED_MODELS_DIR="%HERE%..\..\models" -P "%HERE%..\cmake\StemModels.cmake"
exit /b %errorlevel%
