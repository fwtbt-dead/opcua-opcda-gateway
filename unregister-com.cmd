@echo off
rem Remove the OPC DA COM registration for one bundle (HKLM and HKCU).
rem Usage: unregister-com.cmd [bundle-id | path\to\bundle.json]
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
        echo WARNING: conf\default\bundle.json not found, removing the legacy default identity.
        "%EXE%" /unregserver
        if errorlevel 1 (
            echo ERROR: COM unregistration failed. Run this script as Administrator.
            pause
            exit /b 1
        )
        echo COM unregistration completed.
        exit /b 0
    )
    echo ERROR: bundle not found: %ARG%
    echo Usage: unregister-com.cmd [bundle-id ^| path\to\bundle.json]
    pause
    exit /b 1
)

echo Removing COM registration for bundle config:
echo   %CFG%
"%EXE%" /unregserver --config "%CFG%"
if errorlevel 1 (
    echo ERROR: COM unregistration failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo COM unregistration completed.
exit /b 0
