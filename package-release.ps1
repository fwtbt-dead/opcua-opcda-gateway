<#
.SYNOPSIS
    Сборка готового дистрибутива Opc DA Gateway (Windows x86) в dist\.

.DESCRIPTION
    Копирует собранные build\UaGateway.exe и build\LocalDaServer.exe, веб-интерфейс,
    пример конфигурации, README и .cmd-хелперы в dist\OpcDaGateway-<версия>-win32\
    и упаковывает папку целиком в dist\OpcDaGateway-<версия>-win32.zip.

    OPC Core Components Redistributable (x86) в архив НЕ включаются — он должен быть
    установлен в системе отдельно (см. README.md, раздел «Требования»).

.PARAMETER Version
    Версия дистрибутива. По умолчанию читается из файла VERSION.

.PARAMETER SkipBuild
    Не запускать build.ps1, использовать уже готовые build\UaGateway.exe и
    build\LocalDaServer.exe.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\package-release.ps1

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\package-release.ps1 -SkipBuild
#>
[CmdletBinding()]
param(
    [string]$Version = '',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $Root

if (-not $Version) {
    $VersionFile = Join-Path $Root 'VERSION'
    if (Test-Path -LiteralPath $VersionFile) {
        $Version = (Get-Content -LiteralPath $VersionFile -Raw).Trim()
    }
    if (-not $Version) { $Version = '0.0.0' }
}

if (-not $SkipBuild) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root 'build.ps1')
    if ($LASTEXITCODE -ne 0) { throw "build.ps1 завершился с кодом $LASTEXITCODE" }
}

$buildDir = Join-Path $Root 'build'
foreach ($f in @('UaGateway.exe', 'LocalDaServer.exe')) {
    if (-not (Test-Path -LiteralPath (Join-Path $buildDir $f))) {
        throw "Не найден build\$f — сначала выполните build.ps1 (или не указывайте -SkipBuild)"
    }
}

$name = "OpcDaGateway-$Version-win32"
$distRoot = Join-Path $Root 'dist'
$stage = Join-Path $distRoot $name
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Path (Join-Path $stage 'web') -Force | Out-Null

Copy-Item -LiteralPath (Join-Path $buildDir 'UaGateway.exe') -Destination $stage
Copy-Item -LiteralPath (Join-Path $buildDir 'LocalDaServer.exe') -Destination $stage
Copy-Item -Path (Join-Path $Root 'web\*') -Destination (Join-Path $stage 'web') -Recurse -Force
Copy-Item -LiteralPath (Join-Path $Root 'config.example.json') -Destination $stage
Copy-Item -LiteralPath (Join-Path $Root 'README.md') -Destination $stage
Copy-Item -LiteralPath (Join-Path $Root 'VERSION') -Destination $stage
foreach ($helper in @(
        'register-com.cmd',
        'unregister-com.cmd',
        'start-gateway.cmd',
        'install-service.cmd',
        'uninstall-service.cmd',
        'start-service.cmd',
        'stop-service.cmd')) {
    Copy-Item -LiteralPath (Join-Path $Root $helper) -Destination $stage
}

$zip = Join-Path $distRoot "$name.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal

$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ''
Write-Host 'Дистрибутив собран:' -ForegroundColor Green
Write-Host "  Папка:  $stage"
Write-Host "  Архив:  $zip"
Write-Host "  SHA256: $hash"
Write-Host '  OPC Core Components в архив не включены (устанавливаются отдельно).'
exit 0
