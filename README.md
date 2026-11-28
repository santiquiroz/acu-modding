# acu-modding

Mods para Assassin's Creed Unity (Ubisoft Connect, 1.5.0) en este PC: más realismo, más dificultad y gráficos que funcionan en cualquier GPU.

## Qué hay instalado en la carpeta del juego

`C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\`. Todo son archivos añadidos; no se reemplazó ningún original.

| Archivo | Qué es |
|---|---|
| `version.dll`, `ACUFixes\` | ACUFixes 0.9.3 (cargador de plugins, menú Insert, arreglos de parkour y combate) |
| `ACUFixes\plugins\ACUHardcore.dll` | Plugin propio de dificultad (ver `plugins/ACUHardcore`) |
| `dxgi.dll`, `ReShade.ini`, `reshade-shaders\`, `reshade-presets\` | ReShade 6.8.0 con GI en espacio de pantalla (TurboGI o NGLighting), MXAO, SOLARIS, SMAA y nitidez |

Teclas: Insert = menú de ACUFixes y plugins, Inicio = overlay de ReShade, Bloq Despl = efectos sí/no, F13 (124) = captura de ReShade.

Presets de ReShade: cambiar `PresetPath` en `ReShade.ini` entre `ACU-Realista-TurboGI.ini` y `ACU-Realista-NGLighting.ini`.

## Configuración fuera de la carpeta del juego

- `Documents\Assassin's Creed Unity\ACU.ini`: 2560x1440, `WindowMode=1`. Original en `backups\ACU.ini.firstlaunch`.
- Overlay de Ubisoft Connect apagado (`%LOCALAPPDATA%\Ubisoft Game Launcher\settings.yaml`, original en `backups\ubisoft-settings.yaml.orig`): su sondeo D3D10/11/12 coincidía con un crash en `amdxc64.dll`.
- `HKCU\Software\Microsoft\DirectX\UserGpuPreferences`: ACU.exe fijado a la RX 7800 XT.

## Desinstalar

Borrar de la carpeta del juego: `version.dll`, `dxgi.dll`, `ReShade.ini`, `ReShade.log`, `ReShadePreset.ini`, `ACUFixes\`, `reshade-shaders\`, `reshade-presets\`. Restaurar los dos archivos de `backups\` si se quiere volver al estado anterior.

## Herramientas

- `tools/acu-test.ps1` (correr con `pwsh`): lanza el juego, captura la ventana, envía teclas, se aborta si vuelve el usuario y guarda logs en `screenshots/run-*`.
- `tools/wgc-snap.py <hwnd> <png>`: captura una sola ventana con Windows.Graphics.Capture (venv en `%LOCALAPPDATA%\acu-modding\venv`, paquete `windows-capture`). PrintWindow da negro con el juego; el arnés lo usa solo de respaldo.
- `tools/build-hardcore.ps1 [-Deploy]`: pruebas de lógica + build del plugin con BuildTools 2026 (v145). Necesita las libs de CommonLibACU en `src/ACUFixes` (HEAD) y `Common_PluginSide` en `src/ACUFixes-v0.9.3` (ver `docs/RE-MAP-hardcore.md`, sección Build).
- `docs/RE-MAP-hardcore.md`: direcciones y estructuras usadas por el plugin.

## Licencias

ACUFixes no publica licencia: el plugin enlaza su CommonLibACU y es solo para uso personal hasta tener permiso del autor. Shaders: cada repo con su licencia (NiceGuy CC0, iMMERSE y ZenteonFX según sus repos).
