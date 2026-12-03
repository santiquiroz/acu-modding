# Mapa RE para el plugin Hardcore (ACU 1.5.0, ACUFixes 0.9.3)

Fuente: `src/ACUFixes` (commit e20228a, API de plugins `0.9.3.1`). Todas las direcciones son absolutas (sin ASLR en ACU.exe 1.5.0).

## Accesos

| Dato | Cómo llegar | Header |
|---|---|---|
| Salud del jugador | `ACU::GetPlayerHealth()` → `CSrvPlayerHealth*` (null fuera de partida) | `ACU/ACUGetSingletons.h`, `ACU/CSrvPlayerHealth.h` |
| `health` / `maxHealth` | `uint32` en `+0x224` / `+0x228` | idem |
| Godmode | `uint8 bGodmode` `+0xEE` | idem |
| Stats de equipo | `AvatarGearManager::GetSingleton()->gearModifierStats` (`+0x3D0`), vía `GamePlaySettings` `[0x1451B4C58]` | `ACU/AvatarGearManager.h`, `ACU/AvatarGearModifierStats.h` |
| Percepción NPC | `ReactionManager::GetSingleton()` = `[0x1451B5220]` → `hashmapReactionRadiusData.Get(DangerEvent::SubType)` → `ReactionRadiusData**` | `ACU/ReactionManager.h`, `ACU/ReactionRadiusData.h`, `ACU/DangerEvent.h` |
| Radio por defecto | `ReactionManager::defaultReactionRadius` `+0x15C` | idem |
| Consumibles | `AvatarConsumablesManager::GetSingleton()` (sin contador de medicinas mapeado) | `ACU/AvatarConsumablesManager.h` |

`ACUHashmap` no se puede iterar: se recorre la lista de `DangerEvent::SubType_*` (235 valores en `DangerEvent.h`) y se piden uno a uno. Varios subtipos pueden apuntar al mismo `ReactionRadiusData`: deduplicar por puntero.

## Campos de `AvatarGearModifierStats` (todos `float` salvo indicación)

| Offset | Campo | Efecto Hardcore probable |
|---|---|---|
| 0x10 | eagleVisionDuration | ↓ |
| 0x24 / 0x28 | meleeArmor / rangedArmor | ↓ (semántica sin confirmar: ¿fracción de reducción?) |
| 0x34 | restrictedAreaDetectionTime | ↓ = te detectan antes |
| 0x38 / 0x3C | disguiseRadius / disguiseAddDuration | ↓ |
| 0x40 / 0x44 / 0x48 | high/low profile noise, takedownNoise | ↑ |
| 0x4C / 0x50 | additionalDamageMelee / Ranged (daño del jugador) | ↓ = enemigos aguantan más |
| 0x60 | healing | ↓ |
| 0x64 / 0x68 / 0x6C | fallingDamage, fallingNoise, runningNoise | ↑ |
| 0x80 | additionalMedicine (`uint32`) | sin tocar en v1 |
| 0xA8 | eagleVisionRange | ↓ |
| 0x14 / 0x20 | flt_14 / flt_20 (desconocidos) | solo mostrar |

El juego recalcula estos stats al cambiar de equipo: no basta con escribir una vez. Ver "valor rebasado" en el contrato.

## Patrones del código de ACUFixes que sirven de plantilla

- Plugin mínimo: `ACUFixes/src/main.cpp` (clase derivada de `ACUPluginInterfaceVirtuals`, objeto global).
- Lectura/escritura de salud con ImGui: `ACUFixes/src/VariousPatches/Cheat_Health.cpp`.
- Cambiar `ReactionRadiusData` y restaurar al desactivar: `ACUFixes/src/VariousPatches/Hack_MoreResponsiveBombQuickDrop.cpp` (`AutoRestoredValue_tmplt`, `FixReactionRadiusDatas`).

## Build

- Toolset del repo: v142 (VS 2019, no instalado). Con BuildTools 2026 (`v145`) compilan ACU-RE, AutoAssemblerKinda, Common_PluginSide, DearImGui y Serialization. ACUFixes.dll en sí falla (`enum_reflection` en `ImGuiConfigUtils.h`, búsqueda en dos fases más estricta); no hace falta para nuestro plugin.
- Comando: `MSBuild.exe <proj> -p:Configuration=Release -p:Platform=x64 -p:PlatformToolset=v145 -p:SolutionDir=C:\personal\acu-modding\src\ACUFixes\`
- MSBuild: `C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\MSBuild\Current\Bin\amd64\MSBuild.exe`
- Script: `tools\build-acufixes-libs.ps1` compila las cinco librerías (cuatro de HEAD y `Common_PluginSide` del worktree v0.9.3).
- Salida de libs: `src\ACUFixes\build\x64\Release\*.lib`.
- Versión de API: el loader instalado es 0.9.3 (API `0.9.3.0`) y rechaza plugins con una API mayor (`ACUPluginStart() returned false` en `ACUFixes-log.log`). HEAD declara `0.9.3.1`. Por eso `Common_PluginSide` (cabeceras `public_headers` y `.lib`) sale de un worktree en el tag v0.9.3 (`src\ACUFixes-v0.9.3`, commit 08f84c3) y el resto de CommonLibACU sigue en HEAD (v0.9.3 no trae `ACU/DangerEvent.h`). Entre ambos commits, del lado del plugin solo cambió esa constante.
- Recrear el worktree: `git -C src\ACUFixes worktree add ..\ACUFixes-v0.9.3 v0.9.3` y compilar `Common_PluginSide` ahí con el mismo comando de MSBuild (`SolutionDir` apuntando al worktree).

## Licencia

ACUFixes no publica licencia. Enlazar CommonLibACU sirve para uso personal; para publicar el plugin hay que pedir permiso al autor (NameTaken3125) o reescribir los headers usados.
