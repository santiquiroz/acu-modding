# Compilar desde cero

Pasos para compilar ACUHardcore, ACUUpscale y el puente neural (`acu_nr_bridge.dll`) en un Windows nuevo.

Estado de la verificación (2026-12-03): los pasos 2 a 4 se corrieron desde un clon limpio del estado commiteado, en una carpeta nueva fuera del repo, con `tools\build-acufixes-libs.ps1`, `tools\build-hardcore.ps1`, `tools\build-upscale.ps1` y `tools\nr\build_nr_bridge.py --test`: todo compiló y pasó sus pruebas en unos 2.5 minutos (Ryzen 9 7900X3D). El paso 1 (instalar las herramientas) todavía no se probó en un Windows vacío: falta repetirlo en Windows Sandbox.

## 1. Herramientas

Desde una terminal (winget viene con Windows 11):

```powershell
winget install --id Git.Git
winget install --id Microsoft.PowerShell
winget install --id Microsoft.VisualStudio.BuildTools --override "--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
winget install --id BrechtSanders.WinLibs.POSIX.UCRT
winget install --id Python.Python.3.12
```

- Visual Studio BuildTools 2026 (versión 18, toolset `v145`). Los scripts lo encuentran con `vswhere` (`tools\find-vs.ps1`). Si está en otro lado, se puede definir `ACU_VS_DIR` con la carpeta de instalación.
- WinLibs aporta `g++`, `gendef`, `dlltool` y `objdump`, y deben quedar en el `PATH` (abrir una terminal nueva después de instalar).
- Python: los scripts de compilación e instalación usan solo la biblioteca estándar. `build-upscale.ps1 -Deploy` usa el venv `%LOCALAPPDATA%\acu-modding\venv`:

```powershell
py -3.12 -m venv "$env:LOCALAPPDATA\acu-modding\venv"
```

## 2. Código y dependencias

Desde la carpeta donde va el repo, en `pwsh`:

```powershell
git clone https://github.com/santiquiroz/acu-modding
cd acu-modding
git clone https://github.com/NameTaken3125/ACUFixes src\ACUFixes
git -C src\ACUFixes worktree add ..\ACUFixes-v0.9.3 v0.9.3
git clone -b rdna3 https://github.com/mauri870/DLSSNR-RDNA3 third_party\DLSSNR-RDNA3
git -C third_party\DLSSNR-RDNA3 checkout a2b4ede
git clone -b v1.4.369 --depth 1 https://github.com/KhronosGroup/Vulkan-Headers third_party\Vulkan-Headers
```

- ACUFixes: las librerías de CommonLibACU salen de HEAD (probado en `e20228a`) y `Common_PluginSide` sale del tag `v0.9.3` (`08f84c3`): el cargador instalado (0.9.3) rechaza plugins compilados contra la API de HEAD (`0.9.3.1`).
- DLSSNR-RDNA3: rama `rdna3`, commit `a2b4ede`. `build_nr_bridge.py` le aplica `tools\nr\nrvk-host.patch`.

Herramientas del puente neural, dentro de `third_party\DLSSNR-RDNA3\toolchain` (la carpeta está en el `.gitignore` de ese repo):

1. glslang 16.5.0: bajar `glslang-16.5.0-windows-x86_64-release.zip` de https://github.com/KhronosGroup/glslang/releases/tag/16.5.0 y descomprimirlo en `toolchain\glslang` (tiene que quedar `toolchain\glslang\bin\glslang.exe`).
2. Librería de importación de Vulkan para MinGW, generada desde el `vulkan-1.dll` que instala el driver:

```powershell
New-Item -ItemType Directory -Force third_party\DLSSNR-RDNA3\toolchain\mingw-lib | Out-Null
Push-Location third_party\DLSSNR-RDNA3\toolchain\mingw-lib
gendef "$env:SystemRoot\System32\vulkan-1.dll"
dlltool -d vulkan-1.def -l libvulkan.a
Pop-Location
```

DLL firmadas de FidelityFX SDK v2.3.0 (solo hacen falta para `-Deploy`):

```powershell
git clone --depth 1 --branch v2.3.0 --filter=blob:none --sparse https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK third_party\downloads\ffx-sdk
git -C third_party\downloads\ffx-sdk sparse-checkout set Kits/FidelityFX/signedbin
```

`build-upscale.ps1 -Deploy` copia `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` y `amd_fidelityfx_framegeneration_dx12.dll` desde `third_party\downloads\ffx-sdk\Kits\FidelityFX\signedbin` (o desde `ACU_FFX_DLL_DIR` si está definida). Son las mismas que usa el plugin instalado: sus hashes coinciden con los del tag v2.3.0. `amd_fidelityfx_dx12.dll` no viene en ese SDK y es opcional: si falta, el aviso de `-Deploy` se puede ignorar.

## 3. Compilar

```powershell
pwsh -File tools\build-acufixes-libs.ps1
pwsh -File tools\build-hardcore.ps1
pwsh -File tools\build-upscale.ps1
& "$env:LOCALAPPDATA\acu-modding\venv\Scripts\python.exe" -I tools\nr\build_nr_bridge.py --test
```

Las salidas quedan en `build\x64\Release\`: `ACUHardcore.dll`, `ACUUpscale.dll`, `acu_nr_bridge.dll` y `nr_bridge_test.exe`. Cada script corre antes sus pruebas unitarias y se detiene si alguna falla.

## 4. Instalar en el juego

Con el juego cerrado y ACUFixes 0.9.3 instalado como cargador:

```powershell
pwsh -File tools\build-hardcore.ps1 -Deploy
pwsh -File tools\build-upscale.ps1 -Deploy
```

La red neural no viene en el repo (sus pesos no se pueden redistribuir). Quien tenga un archivo de pesos propio lo instala con `tools\nr\install_nr.py --weights <archivo>`, que lo deja en `%LOCALAPPDATA%\acu-modding\nr\inst`. Sin red, ACUUpscale funciona igual con FSR 4.1 y la generación de cuadros: la opción `nr` no hace nada y el estado del menú muestra el motivo (`NR: no se pudo crear la red neuronal`).
