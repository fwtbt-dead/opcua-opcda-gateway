@echo off
rem Remove the Windows service for one bundle.
rem Usage: uninstall-service.cmd [bundle-id | path\to\bundle.json]
rem Administrator rights are required. Stop the service first if it is running.
setlocal
set "ARG=%~1"
if "%ARG%"=="" set "ARG=default"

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
    pause
    exit /b 1
)

echo Removing Windows service for bundle config:
echo   %CFG%
"%EXE%" --uninstall-service --config "%CFG%"
if errorlevel 1 (
    echo ERROR: service removal failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo Service removed.
exit /b 0
