@echo off
rem Install the Windows service for one bundle.
rem Usage: install-service.cmd [bundle-id | path\to\bundle.json] [auto|demand]
rem Administrator rights are required.
setlocal
set "ARG=%~1"
if "%ARG%"=="" set "ARG=default"
set "START=%~2"
if "%START%"=="" set "START=auto"

set "EXE=%~dp0UaGateway.exe"
if not exist "%EXE%" set "EXE=%~dp0build\UaGateway.exe"
if not exist "%EXE%" (
    echo ERROR: UaGateway.exe not found next to this script or in build\.
    pause
    exit /b 1
)

set "CFG="
if exist "%ARG%" set "CFG=%~f1"
if not defined CFG if exist "%~dp0conf\%ARG%\bundle.json" set "CFG=%~dp0conf\%ARG%\bundle.json"
if not defined CFG (
    echo ERROR: bundle not found: %ARG%
    echo Start UaGateway.exe once so the manager creates conf\default\bundle.json,
    echo or pass an existing bundle id / path.
    pause
    exit /b 1
)

echo Installing Windows service for bundle config:
echo   %CFG%
echo Startup type: %START%
"%EXE%" --install-service --config "%CFG%" --startup %START%
if errorlevel 1 (
    echo ERROR: service installation failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo Service installed.
exit /b 0
