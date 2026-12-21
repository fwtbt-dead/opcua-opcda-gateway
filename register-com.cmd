@echo off
setlocal
set "EXE=%~dp0LocalDaServer.exe"
if not exist "%EXE%" set "EXE=%~dp0build\LocalDaServer.exe"
if not exist "%EXE%" (
    echo ERROR: LocalDaServer.exe not found next to this script or in build\.
    exit /b 1
)
"%EXE%" /regserver
if errorlevel 1 (
    echo ERROR: COM registration failed.
    exit /b 1
)
echo COM registration completed.
exit /b 0
