@echo off
setlocal
set "EXE=%~dp0UaGateway.exe"
if not exist "%EXE%" set "EXE=%~dp0build\UaGateway.exe"
if not exist "%EXE%" (
    echo ERROR: UaGateway.exe not found next to this script or in build\.
    exit /b 1
)
start "" "%EXE%"
exit /b 0
