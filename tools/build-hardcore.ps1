param([switch]$Deploy)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$buildTools = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools'
& "$buildTools\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

$testsOut = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Force -Path $testsOut | Out-Null
cl /nologo /std:c++20 /EHsc /W4 /WX "/Fe$testsOut\HardcoreLogicTests.exe" "/Fo$testsOut\\" "$root\plugins\ACUHardcore\tests\HardcoreLogicTests.cpp"
if ($LASTEXITCODE -ne 0) { throw "tests: compilación falló ($LASTEXITCODE)" }
& "$testsOut\HardcoreLogicTests.exe"
if ($LASTEXITCODE -ne 0) { throw "tests: fallaron ($LASTEXITCODE)" }

cl /nologo /std:c++20 /EHsc /W4 /WX "/Fe$testsOut\DxDiagBlockTests.exe" "/Fo$testsOut\\" "$root\plugins\ACUHardcore\tests\DxDiagBlockTests.cpp" "$root\plugins\ACUHardcore\src\DxDiagBlock.cpp" ole32.lib
if ($LASTEXITCODE -ne 0) { throw "dxdiag tests: compilación falló ($LASTEXITCODE)" }
& "$testsOut\DxDiagBlockTests.exe"
if ($LASTEXITCODE -ne 0) { throw "dxdiag tests: fallaron ($LASTEXITCODE)" }

cl /nologo /std:c++20 /EHsc /W4 /WX "/Fe$testsOut\BorderlessWindowTests.exe" "/Fo$testsOut\\" "$root\plugins\ACUHardcore\tests\BorderlessWindowTests.cpp" "$root\plugins\ACUHardcore\src\BorderlessWindow.cpp" user32.lib
if ($LASTEXITCODE -ne 0) { throw "borderless tests: compilación falló ($LASTEXITCODE)" }
& "$testsOut\BorderlessWindowTests.exe"
if ($LASTEXITCODE -ne 0) { throw "borderless tests: fallaron ($LASTEXITCODE)" }

msbuild "$root\plugins\ACUHardcore\ACUHardcore.vcxproj" -nologo -v:minimal -m `
    -p:Configuration=Release -p:Platform=x64 -p:PlatformToolset=v145
if ($LASTEXITCODE -ne 0) { throw "plugin: build falló ($LASTEXITCODE)" }

$dll = Join-Path $root 'build\x64\Release\ACUHardcore.dll'
if (-not (Test-Path $dll)) { throw "plugin: falta $dll" }
Write-Output "OK $dll"

if ($Deploy) {
    $plugins = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin''s Creed Unity\ACUFixes\plugins'
    Copy-Item $dll $plugins -Force
    Write-Output "DEPLOYED $plugins\ACUHardcore.dll"
}
