@echo off
setlocal
set "EXE=%~dp0LocalDaServer.exe"
if not exist "%EXE%" set "EXE=%~dp0build\LocalDaServer.exe"
if not exist "%EXE%" (
    echo ERROR: LocalDaServer.exe not found next to this script or in build\.
    pause
    exit /b 1
)
echo Removing COM registration from HKLM and HKCU.
"%EXE%" /unregserver
if errorlevel 1 (
    echo ERROR: COM unregistration failed. Run this script as Administrator.
    pause
    exit /b 1
)
echo COM unregistration completed.
exit /b 0
