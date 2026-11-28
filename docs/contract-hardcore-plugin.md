# Contrato: plugin ACUHardcore (ACUFixes Plugin Loader)

Plugin C++ (DLL x64) para Assassin's Creed Unity 1.5.0 que sube la dificultad cambiando datos en memoria cada frame, con menú ImGui (tecla Insert del loader de ACUFixes). Sin parches de código del juego. Contexto RE: `docs/RE-MAP-hardcore.md` (léelo primero).

## Reglas

- No modificar nada bajo `src/ACUFixes/` (código de terceros, solo lectura). No correr `git add`, `git commit`, `git push`, `git reset`, `git checkout`, ni borrar archivos ajenos a la tarea.
- Estilo: funciones cortas que hacen una sola cosa, nombres claros, sin comentarios de documentación (solo una línea cuando el porqué no es obvio), sin anidamiento profundo.
- Lógica pura (sin Windows, sin headers del juego) en headers propios para poder probarla con `cl` solo.
- Verificación: `pwsh -NoProfile -File tools/build-hardcore.ps1` debe terminar con `OK ...ACUHardcore.dll` (compila y corre las pruebas, luego compila la DLL).

## Archivos a crear (todo bajo `plugins/ACUHardcore/`)

### `ACUHardcore.vcxproj`
- DynamicLibrary, x64, configuraciones Release y Debug, `PlatformToolset` v145, `LanguageStandard` stdcpp20, `CharacterSet` MultiByte, PCH `pch.h` (Use; `pch.cpp` Create).
- Propiedad `AcuSrc` = `$(MSBuildThisFileDirectory)..\..\src\ACUFixes\`.
- Include dirs (copiar el patrón de `src/ACUFixes/ACUFixes/ACUFixes.vcxproj`, Release|x64, cambiando `$(SolutionDir)` por `$(AcuSrc)`): `$(ProjectDir)src`, `$(AcuSrc)CommonLibACU\ACU-RE\vmath`, `$(AcuSrc)CommonLibACU\ACU-RE\inc`, `$(AcuSrc)CommonLibACU\DearImGui\inc`, `$(AcuSrc)CommonLibACU\Serialization\include`, `$(AcuSrc)CommonLibACU\AutoAssemblerKinda\include`, `$(AcuSrc)CommonLibACU\Common_PluginSide\public_headers`.
- Defines: `THIS_DLL_PROJECT_TARGET_FILE_NAME="$(TargetFileName)"`, `THIS_DLL_PROJECT_NAME="$(ProjectName)"` más los que tenga ACUFixes.vcxproj en Release|x64.
- Enlazar las libs ya compiladas (sin ProjectReference): `ACU-RE.lib; AutoAssemblerKinda.lib; Common_PluginSide.lib; DearImGui.lib; Serialization.lib` desde `$(AcuSrc)build\x64\Release`, más las libs de sistema que use ACUFixes.vcxproj (d3d11 etc.).
- `OutDir` = `$(MSBuildThisFileDirectory)..\..\build\x64\$(Configuration)\`, `IntDir` = `$(MSBuildThisFileDirectory)..\..\build\obj\$(Configuration)\`.
- Los tests NO forman parte del vcxproj.

### `src/pch.h`, `src/pch.cpp`
Copiar `src/ACUFixes/ACUFixes/src/pch.h` (quitar includes que no compilen); `pch.cpp` solo incluye `pch.h`.

### `src/HardcoreLogic.h` (puro, header-only, solo `<cstdint>`, `<cmath>`, `<algorithm>`)

```cpp
struct Tweak { float mult = 1.0f; float add = 0.0f; };
bool IsIdentity(const Tweak& t);                 // mult==1 && add==0
float ApplyTweak(float base, const Tweak& t);    // base*mult + add

template<typename T>
struct TrackedValue { bool hasBase = false; T base{}; T written{}; };

// Si el juego sobrescribió nuestro valor (current != written) o es la primera vez, current pasa a ser la base.
template<typename T> T ObserveBase(TrackedValue<T>& s, T current);
template<typename T> void RememberWritten(TrackedValue<T>& s, T value);
// Devuelve base si current sigue siendo lo que escribimos, si no current; deja s en estado vacío.
template<typename T> T RestoreValue(TrackedValue<T>& s, T current);

uint32_t ScaledMaxHealth(uint32_t baseMax, float fraction); // max(1, lround(baseMax*fraction))
uint32_t ClampHealth(uint32_t health, uint32_t maxHealth);  // min
// Bloquea subidas pequeñas (regeneración lenta); deja pasar saltos >= minJumpFraction*maxHealth (medicina).
uint32_t FilterSlowRegen(uint32_t previous, uint32_t current, uint32_t maxHealth, float minJumpFraction);
```

### `src/HardcoreSettings.h` (puro) y `src/HardcoreSettingsJson.cpp`

```cpp
struct GearTweaks {
    Tweak eagleVisionDuration, meleeArmor, rangedArmor, restrictedAreaDetectionTime,
          disguiseRadius, disguiseAddDuration, highProfileNoise, lowProfileNoise, takedownNoise,
          additionalDamageMelee, additionalDamageRanged, healing, fallingDamage, fallingNoise,
          runningNoise, eagleVisionRange;
};
struct HealthTweaks { float maxHealthFraction = 1.0f; bool blockSlowRegen = false; float regenMinJumpFraction = 0.10f; };
struct PerceptionTweaks { float witnessRadiusMult = 1.0f; float reactionZoneMult = 1.0f; float attractionZoneMult = 1.0f; };
struct HardcoreSettings { bool enabled = false; GearTweaks gear; HealthTweaks health; PerceptionTweaks perception; };

HardcoreSettings PresetVanilla();   // todo identidad, enabled = true
HardcoreSettings PresetRealista();
HardcoreSettings PresetHardcore();
```

Valores de los presets (solo `mult`, `add` = 0, campos no listados = identidad):

| Campo | Realista | Hardcore |
|---|---|---|
| restrictedAreaDetectionTime | 0.6 | 0.4 |
| highProfileNoise, lowProfileNoise, takedownNoise, runningNoise, fallingNoise | 1.5 | 2.0 |
| healing | 0.5 | 0.25 |
| eagleVisionRange, eagleVisionDuration | 0.6 | 0.4 |
| fallingDamage | 1.5 | 2.0 |
| meleeArmor, rangedArmor | 0.5 | 0.0 |
| additionalDamageMelee, additionalDamageRanged | 1.0 | 0.75 |
| disguiseRadius, disguiseAddDuration | 0.75 | 0.5 |
| health.maxHealthFraction | 0.75 | 0.5 |
| health.blockSlowRegen | false | true |
| perception witness / reaction / attraction | 1.3 | 1.6 |

`HardcoreSettingsJson.cpp`: `std::optional<HardcoreSettings> LoadSettings(const std::filesystem::path&)` y `bool SaveSettings(const std::filesystem::path&, const HardcoreSettings&)` con `SimpleJSON/json.hpp` (ya está en Serialization/include; ver cómo lo usa ACUFixes con grep). Claves = nombres de los campos; claves que falten = valor por defecto.

### `src/GearStatsTweaks.h/.cpp`
- `void ApplyGearTweaks(AvatarGearModifierStats& stats, const GearTweaks& tweaks)`: tabla `{ "nombre", float AvatarGearModifierStats::*field, Tweak GearTweaks::*tweak }` con los 16 campos. Por cada fila: `base = ObserveBase(state, stats.*field)`; `value = ApplyTweak(base, tweaks.*tweak)`; escribir solo si cambió; `RememberWritten`.
- `void RestoreGearStats(AvatarGearModifierStats& stats)`: `RestoreValue` por fila.
- `void ForgetGearState()`: vacía los estados (cuando cambia el puntero de `AvatarGearManager`).
- Exponer la tabla (nombre, base observada, valor actual) para el menú de valores en vivo.

### `src/HealthTweaks.h/.cpp`
- `void ApplyHealthTweaks(CSrvPlayerHealth& h, const HealthTweaks& t)`: `maxHealth` con `TrackedValue<uint32_t>` + `ScaledMaxHealth`; luego `health = ClampHealth(health, maxHealth)`; si `blockSlowRegen`, `health = FilterSlowRegen(prev, health, maxHealth, t.regenMinJumpFraction)` y guardar `prev`.
- `void RestoreHealth(CSrvPlayerHealth& h)`, `void ForgetHealthState()` (cuando cambia el puntero de `ACU::GetPlayerHealth()`).

### `src/PerceptionTweaks.h/.cpp`
- Arreglo `constexpr` con TODOS los `DangerEvent::SubType_*` de `src/ACUFixes/CommonLibACU/ACU-RE/inc/ACU/DangerEvent.h` (generarlo con un script o regex, no a mano).
- `void ApplyPerceptionTweaks(ReactionManager& rm, const PerceptionTweaks& t)`: por cada subtipo, `rm.hashmapReactionRadiusData.Get(subtype)`; si el puntero y `*ptr` no son nulos, deduplicar por puntero; por cada `ReactionRadiusData` aplicar `TrackedValue<float>` + multiplicador a `flts.WitnessRadius`, `flts.ReactionZoneRadius`, `flts.AttractionZoneRadius`. Estado en `std::unordered_map<ReactionRadiusData*, ...>`. Solo tocar punteros obtenidos en esta misma pasada (nunca desreferenciar punteros guardados de pasadas anteriores).
- `void RestorePerception(ReactionManager& rm)`: misma recorrida, `RestoreValue`, y vaciar el mapa.

### `src/HardcoreMenu.h/.cpp`
`bool DrawHardcoreMenu(HardcoreSettings& s)` (devuelve true si algo cambió): checkbox "Activar Hardcore"; botones "Vanilla", "Realista", "Hardcore" (aplican el preset); `SliderFloat` por cada `mult` (0..3) y para meleeArmor/rangedArmor también `add` (-1..1); sección salud (fracción 0.1..1, checkbox regeneración, salto mínimo 0.01..0.5); sección percepción (0.5..3); botón "Guardar"; sección plegable "Valores en vivo" con tabla nombre/base/actual de los stats de equipo y `health/maxHealth`, más `flt_14` y `flt_20` solo lectura.

### `src/main.cpp`
Clase derivada de `ACUPluginInterfaceVirtuals` (copiar la forma de `src/ACUFixes/ACUFixes/src/main.cpp`), objeto global, versión `MAKE_VERSION_NUMBER_UINT64(0, 1, 0, 0)`.
- `InitStage_WhenPluginAPIDeemedCompatible`: cargar `AbsolutePathInThisDLLDirectory("ACUHardcore-config.json")`; si no existe, guardar `HardcoreSettings{}` por defecto.
- `InitStage_WhenCodePatchesAreSafeToApply`: `return true;`
- `EveryFrameEvenWhenMenuIsClosed`: si `enabled`, aplicar (salud, equipo cada frame; percepción cada 30 frames) cuando los singletons no sean nulos, olvidando estado si cambió el puntero; si se acaba de desactivar, restaurar una vez.
- `EveryFrameWhenMenuIsOpen`: `DrawHardcoreMenu`; si cambió, guardar config.
- Sin restaurar en el destructor (al cerrar el juego los objetos ya no existen).

### `tests/HardcoreLogicTests.cpp`
`main()` con `assert`/chequeos propios que devuelva 1 si algo falla (no depender de `NDEBUG`). Incluye solo `../src/HardcoreLogic.h` y `../src/HardcoreSettings.h`. Casos mínimos:
1. `ApplyTweak(2, {1.5, 0.5}) == 3.5`; `IsIdentity({})`.
2. `ObserveBase`: primera vez toma current; si current == written mantiene la base; si el juego cambia el valor (current != written), rebasea.
3. `RestoreValue` devuelve la base si current == written y current si el juego lo cambió; deja el estado vacío.
4. `ScaledMaxHealth(400, 0.5) == 200`; `ScaledMaxHealth(1, 0.1) == 1`.
5. `FilterSlowRegen(100, 105, 400, 0.10) == 100`; `FilterSlowRegen(100, 160, 400, 0.10) == 160`; bajadas pasan (`(100, 80, ...) == 80`).
6. `PresetVanilla()` tiene todos los tweaks identidad; `PresetHardcore().health.blockSlowRegen == true`.

## Entrega
Los archivos en el árbol de trabajo, sin commit. Última línea de tu respuesta: `STATUS: DONE`, `DONE_WITH_CONCERNS` (con las dudas), `NEEDS_CONTEXT` o `BLOCKED`.
