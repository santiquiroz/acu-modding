# Contract: scene control for graphics tests (ACUUpscale)

## Why

The graphics preset (ReShade TurboGI + MXAO + SOLARIS + Clarity + Sharpen, HardShadow, FSR 4.1 + frame generation +
NR) was only checked in daylight. We need screenshots at night, in rain and indoors without anyone playing. The test
harness can only send keys and files, so the plugin reads commands from a file and changes the time of day, the
weather and the player position. Test tooling only: nothing runs unless the command file exists.

## Known facts (from ACUFixes sources under `src/ACUFixes`, which this plugin already compiles against)

- `ACUFixes/src/VariousPatches/Cheat_WeatherControls.cpp`:
  - time of day: `DEFINE_GAME_FUNCTION(TimeOfDayManager__SetCurrentSeason_mb, 0x141E2F660, void, __fastcall,
    (TimeOfDayManager* a1, unsigned int seasonID))` called with `TimeOfDayManager::GetSingleton()` and `SeasonID`
    (`CommonLibACU/ACU-RE/inc/ACU/Season.h`: Paris_Morning 4, Paris_Daytime 5, Paris_Evening 6, Paris_Night 7; also
    valid in Versailles). `TimeOfDayManager::shared_currentSeason->handle` is the current season handle.
  - weather: `DEFINE_GAME_FUNCTION(ActionWeatherWindSelection__SetWeather_mb, 0x141EC10E0, void, __fastcall,
    (ActionWeatherWindSelection* a1, char a2))` called with a filled `Fake_ActionWeatherWindSelection` (0x90 bytes).
    Presets `Weather_Clear`, `Weather_ModeratelyCloudy`, `Weather_RainSmugglersParadise` (light rain),
    `Weather_RainBellecFight` (heavy rain) and `LetTheWeatherGo` (uses `WeatherControls::GetSingleton()`).
- `ACUFixes/src/ParkourDebugging/ParkourDebuggingPatch.cpp`: teleport = `ACU::GetPlayer()->GetPosition() = pos;` then
  `Human__Dispatch_HSTE_ResetBehavior(Human::GetForPlayer())` with
  `DEFINE_GAME_FUNCTION(Human__Dispatch_HSTE_ResetBehavior, 0x14131A530, char, __fastcall, (Human* a1))`.
- The macro lives in `CommonLibACU/ACU-RE/inc/ACU_DefineNativeFunction.h`; `ACU::GetPlayer()` in
  `ACU/ACUGetSingletons.h`; `Human::GetForPlayer()` in `ACU/Human.h` (implemented in ACU-RE.lib, already linked).
- The plugin's `EveryFrameEvenWhenMenuIsClosed` runs inside Present, the same place ACUFixes' ImGui buttons call these
  functions, so calling them from `Tick` is as safe as clicking those buttons.
- `PluginRuntime.h`: `Log(const std::string&)`; `AbsolutePathInThisDLLDirectory(...)` as used in `MatrixHunt.cpp`.

## Pieces

### 1. Pure parser (in `UpscaleMath.h/.cpp`, tests in `tests/UpscaleMathTests.cpp`; write the tests first)

```cpp
enum class SceneVerb { Pos, TimeOfDay, Weather, Teleport, Move };

struct SceneCommand
{
    SceneVerb verb;
    unsigned seasonId = 0;        // TimeOfDay: 4 morning, 5 day, 6 evening, 7 night
    std::string weather;          // Weather: "clear", "cloudy", "lightrain", "heavyrain" or "free"
    std::array<float, 3> xyz{};   // Teleport: absolute position; Move: offset added to the current position
};

// One command per line, words separated by spaces, case-insensitive verbs and names:
//   pos | tod morning|day|evening|night | weather clear|cloudy|lightrain|heavyrain|free
//   | teleport <x> <y> <z> | move <dx> <dy> <dz>
// Empty lines and lines starting with '#' are skipped. Returns nullopt for anything else.
std::optional<SceneCommand> ParseSceneCommand(std::string_view line);
```

Tests: `"pos"`; `"tod night"` → 7; `"TOD Day"` → 5; `"weather heavyrain"`; `"weather snow"` → nullopt;
`"teleport 1.5 -2 30"` → {1.5, -2, 30}; `"move 0 0 -12.5"`; `"teleport 1 2"` → nullopt; `"tod"` → nullopt;
`"# note"` and `""` → nullopt.

### 2. `src/SceneControl.h/.cpp`

```cpp
namespace SceneControl
{
void Tick();
}
```

Called from `main.cpp` `EveryFrameEvenWhenMenuIsClosed` after `MouseProbe::Tick()`; files added to
`ACUUpscale.vcxproj` next to `MouseProbe`.

Each `Tick`, at most once every 30 frames: if `ACUUpscale-scene.txt` exists in the DLL directory, read all its lines,
delete the file, then run each line in order:
- unparsable line → log `scene: bad command '<line>'`;
- `pos` → log `scene: pos <x> <y> <z> season 0x<handle>` (`%.2f`; handle from `TimeOfDayManager`, `none` if null);
- `tod` → `SetCurrentSeason`, log `scene: tod <id> season 0x<old> -> 0x<new>` (read the handle again right after the
  call; the change may be applied later, the log just reports what it sees);
- `weather` → the matching preset copied from `Cheat_WeatherControls.cpp` (same field values, `free` =
  `LetTheWeatherGo`), log `scene: weather <name>`;
- `teleport` / `move` → write the player position (move adds the offset), reset the behavior as ACUFixes does, log
  `scene: teleport <x> <y> <z> (from <x> <y> <z>)`;
- any call that needs a missing singleton (no player, no `TimeOfDayManager`) logs `scene: <verb> skipped: <what> null`.

Small single-purpose functions, one per verb. No other behavior change.

## Done when

- `tools/build-upscale.ps1` builds with `/W4 /WX` and every suite passes, including the new parser tests.
- Without `ACUUpscale-scene.txt` the plugin behaves exactly as before.
