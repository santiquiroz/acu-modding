# Contract: mouse probe (ACUUpscale)

## Why

In internal-resolution mode (`ACU.ini` `WindowMode=1` + `Stretching=1`, scene 1760x990, swapchain 2560x1440) the engine
believes the image sits in a central strip (the 48:9 bug of borderless mode), while `UpscaleComposite` shows it full
screen. Mouse clicks in the game menus land offset. Before writing the fix we must measure where the engine keeps the
cursor, in which units, and the strip rectangle. This probe only logs; it changes nothing in the game.

## Known facts

- ACUFixes (`src/ACUFixes/ACUFixes-PluginLoader/src/PluginLoader_VariousHooks/Input/InputHook.cpp`): the game function
  at `0x14273B3F0` (`GetCursorPos_P`, `void __fastcall (InputContainerBig*)`) reads the cursor. It is called from the
  5-byte call at `0x14273BDF0`, which ACUFixes already replaces with `PresetScript_CCodeInTheMiddle`.
- The game image base is fixed at `0x140000000` (ACUFixes uses absolute addresses).
- `InputContainerBig` layout (`src/ACUFixes/CommonLibACU/ACU-RE/inc/ACU/InputContainer.h`): `mouseState` at `0x22098`,
  `displayWithoutLetterBoxWidth/Height` (uint32) at `0x222D0/0x222D4`, unknown 8 bytes at `0x222D8`, size `0x222E0`.
  Plugins get the pointer with `ACU::Input::Get_InputContainerBig()` (`Common_Plugins/ACU_InputUtils.h` in
  `src/ACUFixes-v0.9.3/CommonLibACU/Common_PluginSide/public_headers`).
- Plugin helpers in `plugins/ACUUpscale/src/PluginRuntime.h`: `Log(const std::string&)`, `GameSwapchain()`,
  `GetImmediateContext()`. `AbsolutePathInThisDLLDirectory(...)` is how `MatrixHunt.cpp` finds its trigger file.
- `EveryFrameEvenWhenMenuIsClosed` (`main.cpp`) runs once per frame at Present, after the engine's last pass (186,
  the strip blit to the back buffer) and before ImGui. So the immediate context's current viewport at that moment is
  the strip viewport.

## Pieces

### 1. Pure helper (in `UpscaleMath.h/.cpp`, tested in `tests/UpscaleMathTests.cpp`)

```cpp
struct WordChange
{
    size_t offset;   // byte offset of the 4-byte word inside the compared block
    int32_t asInt;   // new value read as int32
    float asFloat;   // new value read as float
};

// Compares two blocks as consecutive 4-byte words (bytes / 4 words, trailing bytes ignored) and returns the words
// whose bytes differ, in ascending offset, at most maxCount entries.
std::vector<WordChange> ChangedWords(const uint8_t* previous, const uint8_t* current, size_t bytes, size_t maxCount);
```

Tests (write them first and see them fail):
- identical blocks → empty;
- one word changed at byte offset 8 to int 1234 → one entry {8, 1234, float bits of 1234};
- three changed words with maxCount 2 → the first two by offset;
- bytes = 10 with a change only in the trailing 2 bytes → empty.

### 2. `src/MouseProbe.h/.cpp`

```cpp
namespace MouseProbe
{
void Tick();
}
```

Called from `main.cpp` `EveryFrameEvenWhenMenuIsClosed` after `MatrixHunt::Tick()`. Add both files to
`ACUUpscale.vcxproj` (ClCompile / ClInclude, like `MatrixHunt`).

Enabled only when `ACUUpscale-mouseprobe.txt` exists in the DLL directory; check it once on the first `Tick` and cache
the answer (do not delete the file). When disabled, `Tick` returns at once.

When enabled:
1. First enabled `Tick`: log the code bytes of `[0x14273B3F0, 0x14273B3F0 + 0x200)` and `[0x14273BDB0, 0x14273BDB0 +
   0x90)`, 32 bytes per line: `mouseprobe code 0x<address> <64 lowercase hex chars>`. Check each range with
   `VirtualQuery` (committed, readable: not `PAGE_NOACCESS`/`PAGE_GUARD`) before reading; if not readable log
   `mouseprobe code 0x<address> unreadable` and skip that range.
2. Game window: the swapchain's `OutputWindow` (`GameSwapchain()->GetDesc`), resolved once.
3. Every `Tick`, with a line budget of 600 lines in total:
   - `GetCursorPos` → screen point; `ScreenToClient(window)` → client point; `GetClientRect(window)` → width, height.
   - `RSGetViewports` on `GetImmediateContext()` (first viewport, or none).
   - `InputContainerBig* c = ACU::Input::Get_InputContainerBig()`; if null, skip the frame. Copy the block
     `[0x21FF0, 0x222E0)` of `c`; compare with the previous frame's copy using `ChangedWords(..., 16)` (offsets
     logged as absolute offsets inside `InputContainerBig`, i.e. `0x21FF0 + offset`).
   - Log a line when the screen point moved since the last frame, or a mouse button state changed
     (`c->mouseState.mouseButtonStates`), or this is the first frame:
     `mouseprobe f=<frame> os=<x>,<y> client=<x>,<y> rect=<w>x<h> vp=<x>,<y>,<w>,<h> lb=<w>x<h> d8=<i32>,<i32>
     btn=<5 hex bytes> ch=[0x<off>:<int>/<float> ...]`, floats with `%.3f`. `lb` = `displayWithoutLetterBox*`, `d8` =
     the two int32 at `0x222D8`.
   - When the budget runs out log `mouseprobe budget spent` once.

No hooks, no writes to game memory.

## Done when

- `tools/build-upscale.ps1` builds with `/W4 /WX` and every test suite passes (including the new `ChangedWords` tests).
- With the trigger file absent the plugin behaves exactly as before.
