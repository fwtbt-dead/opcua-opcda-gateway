@echo off
rem Start the bundle manager (default) or one bundle in console mode.
rem Usage: start-gateway.cmd [bundle-id | path\to\bundle.json]
rem Without arguments the manager web UI is started (http://127.0.0.1:8081/).
setlocal
set "EXE=%~dp0UaGateway.exe"
if not exist "%EXE%" set "EXE=%~dp0build\UaGateway.exe"
if not exist "%EXE%" (
    echo ERROR: UaGateway.exe not found next to this script or in build\.
    pause
    exit /b 1
)

set "ARG=%~1"
if "%ARG%"=="" (
    echo Starting OPC DA Gateway manager...
    start "" "%EXE%"
    exit /b 0
)

set "CFG="
if exist "%ARG%" set "CFG=%~f1"
if not defined CFG if exist "%~dp0conf\%ARG%\bundle.json" set "CFG=%~dp0conf\%ARG%\bundle.json"
if not defined CFG (
    echo ERROR: bundle not found: %ARG%
    echo Usage: start-gateway.cmd [bundle-id ^| path\to\bundle.json]
    pause
    exit /b 1
)
echo Starting bundle with config:
echo   %CFG%
start "" "%EXE%" --config "%CFG%"
exit /b 0
