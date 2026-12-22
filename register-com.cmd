@echo off
rem Register the OPC DA COM server for one bundle (HKLM, machine-wide).
rem Usage: register-com.cmd [bundle-id | path\to\bundle.json]
rem Default bundle id is "default" (conf\default\bundle.json).
setlocal
set "ARG=%~1"
if "%ARG%"=="" set "ARG=default"
set "CFG="
if exist "%ARG%" set "CFG=%~f1"
if not defined CFG if exist "%~dp0conf\%ARG%\bundle.json" set "CFG=%~dp0conf\%ARG%\bundle.json"

set "EXE=%~dp0LocalDaServer.exe"
if not exist "%EXE%" set "EXE=%~dp0build\LocalDaServer.exe"
if not exist "%EXE%" (
    echo ERROR: LocalDaServer.exe not found next to this script or in build\.
    pause
    exit /b 1
)

if not defined CFG (
    if /i "%ARG%"=="default" (
        echo WARNING: conf\default\bundle.json not found.
        echo Start UaGateway.exe once to create the default bundle, then run this script again.
        echo Registering the legacy default identity without a bundle config for now.
        "%EXE%" /regserver
        if errorlevel 1 (
            echo.
            echo ERROR: COM registration failed. Run this script as Administrator.
            pause
            exit /b 1
        )
        echo COM registration completed ^(legacy default identity^).
        exit /b 0
    )
    echo ERROR: bundle not found: %ARG%
    echo Usage: register-com.cmd [bundle-id ^| path\to\bundle.json]
    pause
    exit /b 1
)

echo Registering COM server machine-wide ^(HKLM^) for bundle config:
echo   %CFG%
echo Administrator rights are required. If registration fails, run this file as Administrator.
"%EXE%" /regserver --config "%CFG%"
if errorlevel 1 (
    echo.
    echo ERROR: COM registration failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo COM registration completed.
exit /b 0
