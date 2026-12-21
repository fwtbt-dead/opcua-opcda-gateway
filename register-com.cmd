@echo off
setlocal
set "EXE=%~dp0LocalDaServer.exe"
if not exist "%EXE%" set "EXE=%~dp0build\LocalDaServer.exe"
if not exist "%EXE%" (
    echo ERROR: LocalDaServer.exe not found next to this script or in build\.
    pause
    exit /b 1
)
echo Registering COM server machine-wide ^(HKLM^).
echo Administrator rights are required. If registration fails, run this file as Administrator.
"%EXE%" /regserver
if errorlevel 1 (
    echo.
    echo ERROR: COM registration failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo COM registration completed.
exit /b 0
