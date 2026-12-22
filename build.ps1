# build.ps1 - build LocalDaServer.exe and UaGateway.exe (MinGW-w64 i686 posix-dwarf, Windows XP compatible flags)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

$mingw = 'C:\tools\mingw32\bin'
if (!(Test-Path (Join-Path $mingw 'g++.exe'))) {
    throw "MinGW-w64 i686 posix not found at $mingw (expected g++.exe)"
}
$env:PATH = "$mingw;$env:PATH"

if (!(Test-Path 'build')) { New-Item -ItemType Directory -Path 'build' | Out-Null }
if (!(Test-Path 'logs'))  { New-Item -ItemType Directory -Path 'logs'  | Out-Null }

$xp = @('-D_WIN32_WINNT=0x0501', '-DWINVER=0x0501', '-D_WIN32_IE=0x0600')
$cxx = @('-std=c++11', '-O1', '-Wall') + $xp
$cc  = @('-std=c99', '-O1') + $xp

function Run($exe, $argsArr) {
    Write-Host "> $exe $($argsArr -join ' ')"
    & $exe @argsArr
    if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
}

$needOpen62541 = $true
if (Test-Path 'build\open62541.o') {
    $srcT = (Get-Item 'third_party\open62541\open62541.c').LastWriteTimeUtc
    $objT = (Get-Item 'build\open62541.o').LastWriteTimeUtc
    if ($objT -ge $srcT) { $needOpen62541 = $false }
}
if ($needOpen62541) {
    Run 'gcc' ($cc + @('-Ithird_party\open62541', '-c', 'third_party\open62541\open62541.c', '-o', 'build\open62541.o'))
}

Run 'g++' ($cxx + @('-Isrc', '-Ithird_party', '-c', 'src\common.cpp', '-o', 'build\common.o'))
Run 'g++' ($cxx + @('-Isrc', '-Ithird_party', '-c', 'src\localda.cpp', '-o', 'build\localda.o'))
Run 'g++' ($cxx + @('-Isrc', '-Ithird_party', '-Ithird_party\open62541', '-c', 'src\uagateway.cpp', '-o', 'build\uagateway.o'))

Run 'g++' @('-static', '-O1', 'build\localda.o', 'build\common.o', '-o', 'build\LocalDaServer.exe',
    '-lole32', '-loleaut32', '-ladvapi32', '-luser32', '-lws2_32', '-luuid')
Run 'g++' @('-static', '-O1', 'build\uagateway.o', 'build\open62541.o', 'build\common.o', '-o', 'build\UaGateway.exe',
    '-lws2_32', '-liphlpapi', '-lole32', '-ladvapi32', '-luuid')

# Copy web UI next to exe and example config
if (!(Test-Path 'build\web')) { New-Item -ItemType Directory -Path 'build\web' | Out-Null }
Copy-Item 'web\*' 'build\web\' -Force
Copy-Item 'config.example.json' 'build\config.example.json' -Force

Write-Host ''
Write-Host 'Build OK:'
Get-Item 'build\LocalDaServer.exe', 'build\UaGateway.exe' | ForEach-Object {
    Write-Host ("  {0}  ({1:N0} bytes)" -f $_.FullName, $_.Length)
}
