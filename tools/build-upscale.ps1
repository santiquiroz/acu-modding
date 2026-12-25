param([switch]$Deploy)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$buildTools = & "$PSScriptRoot\find-vs.ps1"
& "$buildTools\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

$testsOut = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Force -Path $testsOut | Out-Null
$probeExe = Join-Path $testsOut 'ProbeFormatTests.exe'
$probeObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $probeExe) $probeObj "$root\plugins\ACUUpscale\tests\ProbeFormatTests.cpp" "$root\plugins\ACUUpscale\src\ProbeFormat.cpp"
if ($LASTEXITCODE -ne 0) { throw "ProbeFormat tests: compilación falló ($LASTEXITCODE)" }
& $probeExe
if ($LASTEXITCODE -ne 0) { throw "ProbeFormat tests: fallaron ($LASTEXITCODE)" }

$jitterExe = Join-Path $testsOut 'UpscaleMathTests.exe'
$jitterObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $jitterExe) $jitterObj "$root\plugins\ACUUpscale\tests\UpscaleMathTests.cpp" "$root\plugins\ACUUpscale\src\UpscaleMath.cpp"
if ($LASTEXITCODE -ne 0) { throw "UpscaleMath tests: compilación falló ($LASTEXITCODE)" }
& $jitterExe
if ($LASTEXITCODE -ne 0) { throw "UpscaleMath tests: fallaron ($LASTEXITCODE)" }

$vtableExe = Join-Path $testsOut 'VtableIndicesTests.exe'
$vtableObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $vtableExe) $vtableObj "$root\plugins\ACUUpscale\tests\VtableIndicesTests.cpp" "$root\plugins\ACUUpscale\src\D3D11VtableIndices.cpp"
if ($LASTEXITCODE -ne 0) { throw "Vtable indices tests: compilación falló ($LASTEXITCODE)" }
& $vtableExe
if ($LASTEXITCODE -ne 0) { throw "Vtable indices tests: fallaron ($LASTEXITCODE)" }

$patternsExe = Join-Path $testsOut 'CameraPatternsTests.exe'
$patternsObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $patternsExe) $patternsObj "$root\plugins\ACUUpscale\tests\CameraPatternsTests.cpp" "$root\plugins\ACUUpscale\src\CameraPatterns.cpp" "$root\plugins\ACUUpscale\src\ProbeFormat.cpp"
if ($LASTEXITCODE -ne 0) { throw "CameraPatterns tests: compilación falló ($LASTEXITCODE)" }
& $patternsExe
if ($LASTEXITCODE -ne 0) { throw "CameraPatterns tests: fallaron ($LASTEXITCODE)" }

$innerExe = Join-Path $testsOut 'InnerPointerTests.exe'
$innerObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $innerExe) $innerObj "$root\plugins\ACUUpscale\tests\InnerPointerTests.cpp" "$root\plugins\ACUUpscale\src\InnerPointer.cpp"
if ($LASTEXITCODE -ne 0) { throw "InnerPointer tests: compilación falló ($LASTEXITCODE)" }
& $innerExe
if ($LASTEXITCODE -ne 0) { throw "InnerPointer tests: fallaron ($LASTEXITCODE)" }

$nrGpuExe = Join-Path $testsOut 'NrGpuTests.exe'
$nrGpuObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $nrGpuExe) $nrGpuObj "$root\plugins\ACUUpscale\tests\NrGpuTests.cpp" "$root\plugins\ACUUpscale\src\NrGpu.cpp"
if ($LASTEXITCODE -ne 0) { throw "NrGpu tests: compilación falló ($LASTEXITCODE)" }
& $nrGpuExe
if ($LASTEXITCODE -ne 0) { throw "NrGpu tests: fallaron ($LASTEXITCODE)" }

$controlExe = Join-Path $testsOut 'ControlLineTests.exe'
$controlObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $controlExe) $controlObj "$root\plugins\ACUUpscale\tests\ControlLineTests.cpp" "$root\plugins\ACUUpscale\src\ControlLine.cpp"
if ($LASTEXITCODE -ne 0) { throw "ControlLine tests: compilación falló ($LASTEXITCODE)" }
& $controlExe
if ($LASTEXITCODE -ne 0) { throw "ControlLine tests: fallaron ($LASTEXITCODE)" }

$fenceExe = Join-Path $testsOut 'FenceWaitTests.exe'
$fenceObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $fenceExe) $fenceObj "$root\plugins\ACUUpscale\tests\FenceWaitTests.cpp"
if ($LASTEXITCODE -ne 0) { throw "FenceWait tests: compilación falló ($LASTEXITCODE)" }
& $fenceExe
if ($LASTEXITCODE -ne 0) { throw "FenceWait tests: fallaron ($LASTEXITCODE)" }

$shadowExe = Join-Path $testsOut 'ShadowMapTests.exe'
$shadowObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $shadowExe) $shadowObj "$root\plugins\ACUUpscale\tests\ShadowMapTests.cpp"
if ($LASTEXITCODE -ne 0) { throw "ShadowMap tests: compilación falló ($LASTEXITCODE)" }
& $shadowExe
if ($LASTEXITCODE -ne 0) { throw "ShadowMap tests: fallaron ($LASTEXITCODE)" }

$nrWatchdogExe = Join-Path $testsOut 'NrWatchdogTests.exe'
$nrWatchdogObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $nrWatchdogExe) $nrWatchdogObj "$root\plugins\ACUUpscale\tests\NrWatchdogTests.cpp"
if ($LASTEXITCODE -ne 0) { throw "NrWatchdog tests: compilación falló ($LASTEXITCODE)" }
& $nrWatchdogExe
if ($LASTEXITCODE -ne 0) { throw "NrWatchdog tests: fallaron ($LASTEXITCODE)" }

$constantsExe = Join-Path $testsOut 'CameraConstantsTests.exe'
$constantsObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $constantsExe) $constantsObj "$root\plugins\ACUUpscale\tests\CameraConstantsTests.cpp" "$root\plugins\ACUUpscale\src\CameraConstants.cpp" "$root\plugins\ACUUpscale\src\UpscaleMath.cpp"
if ($LASTEXITCODE -ne 0) { throw "CameraConstants tests: compilación falló ($LASTEXITCODE)" }
& $constantsExe
if ($LASTEXITCODE -ne 0) { throw "CameraConstants tests: fallaron ($LASTEXITCODE)" }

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
    & "$root\tools\reshade-fg.ps1"
    # Signed DLLs from FidelityFX SDK v2.3.0 (Kits\FidelityFX\signedbin), see docs/compilar.md.
    $ffxDir = if ($env:ACU_FFX_DLL_DIR) { $env:ACU_FFX_DLL_DIR } else { Join-Path $root 'third_party\downloads\ffx-sdk\Kits\FidelityFX\signedbin' }
    # Subfolder: the ACUFixes loader lists every DLL in plugins\ as a loadable plugin.
    $ffxTarget = Join-Path $plugins 'ACUUpscale-fidelityfx'
    New-Item -ItemType Directory -Force $ffxTarget | Out-Null
    foreach ($name in 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll') {
        $source = Join-Path $ffxDir $name
        if (Test-Path $source) { Copy-Item $source $ffxTarget -Force; Write-Output "DEPLOYED $ffxTarget\$name" }
        else { Write-Warning "falta ${source}: FSR no va a cargar" }
        $stale = Join-Path $plugins $name
        if (Test-Path $stale) { Remove-Item $stale -Force; Write-Output "REMOVED $stale" }
    }
    $py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
    $nrTarget = Join-Path $plugins 'ACUUpscale-nr'
    New-Item -ItemType Directory -Force $nrTarget | Out-Null
    try {
        & $py -I "$root\tools\nr\build_nr_bridge.py"
        if ($LASTEXITCODE -ne 0) { throw "build_nr_bridge.py falló ($LASTEXITCODE)" }
        $nrDll = Join-Path $root 'build\x64\Release\acu_nr_bridge.dll'
        if (-not (Test-Path $nrDll)) { throw "falta $nrDll" }
        Copy-Item $nrDll $nrTarget -Force
        Write-Output "DEPLOYED $nrTarget\acu_nr_bridge.dll"
    } catch {
        Write-Warning "$($_): Neural Rendering no va a cargar"
    }
    $staleNr = Join-Path $plugins 'acu_nr_bridge.dll'
    if (Test-Path $staleNr) { Remove-Item $staleNr -Force; Write-Output "REMOVED $staleNr" }
    try {
        $nrData = & $py -I "$root\tools\nr\install_nr.py" 2>&1
        if ($LASTEXITCODE -ne 0) { throw "$nrData" }
        Write-Output ($nrData | Select-Object -Last 1)
    } catch {
        Write-Warning "$($_): Neural Rendering no va a cargar"
    }
}
