param([switch]$Deploy)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$buildTools = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools'
& "$buildTools\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

$testsOut = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Force -Path $testsOut | Out-Null
$probeExe = Join-Path $testsOut 'ProbeFormatTests.exe'
$probeObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $probeExe) $probeObj "$root\plugins\ACUUpscale\tests\ProbeFormatTests.cpp" "$root\plugins\ACUUpscale\src\ProbeFormat.cpp"
if ($LASTEXITCODE -ne 0) { throw "ProbeFormat tests: compilación falló ($LASTEXITCODE)" }
& $probeExe
if ($LASTEXITCODE -ne 0) { throw "ProbeFormat tests: fallaron ($LASTEXITCODE)" }

$vtableExe = Join-Path $testsOut 'VtableIndicesTests.exe'
$vtableObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $vtableExe) $vtableObj "$root\plugins\ACUUpscale\tests\VtableIndicesTests.cpp" "$root\plugins\ACUUpscale\src\D3D11VtableIndices.cpp"
if ($LASTEXITCODE -ne 0) { throw "Vtable indices tests: compilación falló ($LASTEXITCODE)" }
& $vtableExe
if ($LASTEXITCODE -ne 0) { throw "Vtable indices tests: fallaron ($LASTEXITCODE)" }

msbuild "$root\plugins\ACUUpscale\ACUUpscale.vcxproj" '-nologo' '-v:minimal' '-m' `
    '-p:Configuration=Release' '-p:Platform=x64' '-p:PlatformToolset=v145'
if ($LASTEXITCODE -ne 0) { throw "plugin: build falló ($LASTEXITCODE)" }

$dll = Join-Path $root 'build\x64\Release\ACUUpscale.dll'
if (-not (Test-Path $dll)) { throw "plugin: falta $dll" }
Write-Output "OK $dll"

if ($Deploy) {
    $plugins = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin''s Creed Unity\ACUFixes\plugins'
    Copy-Item $dll $plugins -Force
    Write-Output "DEPLOYED $plugins\ACUUpscale.dll"
}