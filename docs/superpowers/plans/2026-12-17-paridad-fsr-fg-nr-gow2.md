# Paridad FSR/framegen/NR con GOW2 — Plan de implementación

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Portar a `plugins/ACUUpscale` los arreglos 0099 (fences), 0090 (retiro de contextos), 0111 (vigilante NR), 0107 (VSync) y 0074 (auto-proveedor FG) para eliminar corrupción, ghosting y vibraciones con FSR + frame generation + NR.

**Architecture:** Lógica pura en headers testeables (`FenceWait.h`, `NrWatchdog.h`) consumidos por `FsrBridge.cpp` (FSR+NR), `FramePresenter.cpp` (presentador D3D12) y `FrameGeneration.cpp` (FG). Los tests host son ejecutables consola compilados por `tools/build-upscale.ps1`, sin frameworks.

**Tech Stack:** C++20, MSVC v145 x64, D3D11/D3D12, FidelityFX SDK 2.3.0, PowerShell.

**Spec:** `C:\personal\acu-modding\docs\superpowers\specs\2026-12-17-paridad-fsr-fg-nr-gow2-design.md`

## Global Constraints

- Repo: `C:\personal\acu-modding` (rama `master`). No tocar `C:\personal\gow2-recomp`.
- Responder y comentarios en español; sin comentarios de documentación, solo una línea cuando el porqué no sea obvio.
- Verificación única por tarea: `pwsh -File tools\build-upscale.ps1` (compila y corre todos los tests host con `/W4 /WX` y el plugin). Debe terminar con `OK ...\ACUUpscale.dll` y exit 0.
- Los tests host no usan frameworks: `main()` que imprime `FAIL <mensaje>` y devuelve 1, estilo `plugins/ACUUpscale/tests/NrGpuTests.cpp`.
- Implementación vía bipolar, una tarea a la vez (mismo worktree). Commits en español, imperativo, prefijo `ACUUpscale:` / `NR:`, sin `Co-Authored-By` ni marcas de IA.
- No cambiar los valores por defecto de `ACUUpscale-fsr.txt` del usuario.

## Review Focus

- **VRAM llena con NR**: trabajos NR de 2–8 s deben reconstruir la red tras 5 lecturas >250 ms y pausar 60 s si reincide dentro de 120 s (tests en Task 4).
- **Device removed o timeout de fence**: nunca reutilizar ni destruir recursos tras una espera fallida (test `FenceWait` en Task 1; integración en Task 2).
- **Cambio de tamaño/ventana o proveedor con cuadros en vuelo**: el contexto FFX viejo se retira y destruye solo cuando la GPU completó su fence; nunca antes (revisión de diff en Task 3).
- **VSync del juego activado**: `Present` debe usar intervalo 1 y sin `DXGI_PRESENT_RESTART`; con VSync apagado intervalo 0 (revisión de diff en Task 5).
- **Driver solo con FSR 3 o fallo del proveedor más alto**: elegir el mayor ofrecido y caer una vez a major 3 (revisión de diff en Task 5).
- **`acu_nr_status` sin "GPU N ms"** (construyendo/fallando): parseo devuelve `nullopt` y resetea la racha (test en Task 4).

---

### Task 1: `FenceWait.h` puro + tests host (0099)

**Files:**
- Create: `plugins/ACUUpscale/src/FenceWait.h`
- Create: `plugins/ACUUpscale/tests/FenceWaitTests.cpp`
- Modify: `tools/build-upscale.ps1` (bloque de tests, después de `NrGpuTests`)

**Interfaces:**
- Produces: namespace `FenceWait`: `enum class Status { kReady, kDeviceRemoved, kSignalFailed, kEventFailed, kWaitFailed, kIncomplete }`, `struct Result { Status status; uint64_t completed; uint32_t error; explicit operator bool() const; }`, `const char* StatusName(Status)`, `Await(target, read, arm, wait)`, `SignalAndAwait(target, signal, read, arm, wait)`.

- [ ] **Step 1: Write the failing test** — `plugins/ACUUpscale/tests/FenceWaitTests.cpp`

Casos (cada uno devuelve 1 e imprime `FAIL <caso>` si falla):
- `AwaitReadyWithoutWaiting`: `target=5`, `read` devuelve 5; `arm`/`wait` marcan llamado; `result == true`, `status == kReady`, `completed == 5`, arm y wait no llamados.
- `AwaitWaitsThenSucceeds`: `read` devuelve 3 y luego 5; `arm` recibe 5 y devuelve `S_OK`; `wait` devuelve `0`; `result == true`, `completed == 5`, `armTarget == 5`.
- `AwaitDeviceRemoved`: `read` devuelve `UINT64_MAX`; `!result`, `status == kDeviceRemoved`, `arm` no llamado.
- `AwaitEventFailed`: `read=1`, `arm` devuelve `E_FAIL`; `status == kEventFailed`, `error == uint32_t(E_FAIL)`, `wait` no llamado.
- `AwaitTimeout`: `read=1`, `arm=0`, `wait` devuelve `258`; `status == kWaitFailed`, `error == 258`, `completed == 1`.
- `AwaitIncomplete`: `read` siempre 1, `arm=0`, `wait=0`; `status == kIncomplete`, `completed == 1`.
- `AwaitDeviceRemovedAfterWait`: `read` devuelve 1 y luego `UINT64_MAX`; `status == kDeviceRemoved`.
- `SignalAndAwaitSignalFailure`: `signal` devuelve `E_FAIL`; `status == kSignalFailed`, `arm` no llamado.
- `SignalAndAwaitSuccess`: `signal` recibe 5 y devuelve `S_OK`, `read` devuelve 5; `status == kReady`.

- [ ] **Step 2: Register test in build and verify it fails**

En `tools/build-upscale.ps1`, después del bloque `NrGpuTests`:
```powershell
$fenceExe = Join-Path $testsOut 'FenceWaitTests.exe'
$fenceObj = '/Fo' + $testsOut + '\'
cl '/nologo' '/std:c++20' '/EHsc' '/W4' '/WX' ('/Fe' + $fenceExe) $fenceObj "$root\plugins\ACUUpscale\tests\FenceWaitTests.cpp"
if ($LASTEXITCODE -ne 0) { throw "FenceWait tests: build failed ($LASTEXITCODE)" }
& $fenceExe
if ($LASTEXITCODE -ne 0) { throw "FenceWait tests: failed ($LASTEXITCODE)" }
```
Run: `pwsh -File tools\build-upscale.ps1`
Expected: FAIL de compilación (`FenceWait.h` no existe).

- [ ] **Step 3: Implement `plugins/ACUUpscale/src/FenceWait.h`**

Header puro (solo `<cstdint>`). `StatusName`: `"ready"`, `"device removed"`, `"signal failed"`, `"event failed"`, `"wait failed"`, `"incomplete"`. Algoritmo exacto (port de `gow2_fence_wait.h`):
- `Await`: `completed = read()`; si `completed == UINT64_MAX` → `{kDeviceRemoved, completed, 0}`. Si `completed < target`: `hr = int32_t(arm(target))`; si `hr < 0` → `{kEventFailed, completed, uint32_t(hr)}`; `outcome = uint32_t(wait())`; si `outcome != 0` → `{kWaitFailed, completed, outcome}`; `completed = read()`; si `UINT64_MAX` → `{kDeviceRemoved, completed, 0}`. Si `completed < target` → `{kIncomplete, completed, 0}`; si no `{kReady, completed, 0}`.
- `SignalAndAwait`: `hr = int32_t(signal(target))`; si `hr < 0` → `{kSignalFailed, 0, uint32_t(hr)}`; si no `return Await(target, read, arm, wait)`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: `FenceWaitTests` sin `FAIL`, `OK ...\ACUUpscale.dll`, exit 0.

- [ ] **Step 5: Commit**

```powershell
git add plugins/ACUUpscale/src/FenceWait.h plugins/ACUUpscale/tests/FenceWaitTests.cpp tools/build-upscale.ps1
git commit -m "ACUUpscale: espera de fences con resultado (SDK 0099)"
```

---

### Task 2: Usar `FenceWait` en `FsrBridge.cpp` y `FramePresenter.cpp` (0099)

**Files:**
- Modify: `plugins/ACUUpscale/src/FsrBridge.cpp` (`WaitForGpu` ~253, `EnsureTextures` ~307, `EnsureContext` ~568, `RecordDispatch` ~648)
- Modify: `plugins/ACUUpscale/src/FramePresenter.cpp` (`WaitForGpu` ~236, `SyncSize` ~436, `ConsumeEvaluatedFrame` ~481, `BeginFrame` ~491, `TeardownSwapchain` ~613)

**Interfaces:**
- Consumes: `FenceWait::Await`, `FenceWait::Result`, `FenceWait::StatusName` (Task 1).
- Produces: `bool WaitForGpu(UINT64)` en ambos `.cpp` (antes `void`).

- [ ] **Step 1: `FsrBridge.cpp`**

Incluir `"FenceWait.h"`. `WaitForGpu` devuelve `bool`:
```cpp
bool WaitForGpu(UINT64 value)
{
    const FenceWait::Result result = FenceWait::Await(
        value,
        [&] { return g.fence12->GetCompletedValue(); },
        [&](uint64_t target) { return g.fence12->SetEventOnCompletion(target, g.fenceEvent); },
        [&] { return WaitForSingleObject(g.fenceEvent, 2000); });
    if (result)
    {
        return true;
    }
    return Fail(std::string("fence failure: ") + FenceWait::StatusName(result.status));
}
```
Callers:
- `EnsureTextures`: `if (!WaitForGpu(g.fenceValue)) { return false; }` antes de `DestroyNeural()`.
- `EnsureContext`: `if (g.context) { if (!WaitForGpu(g.fenceValue)) { return false; } g.fn.DestroyContext(&g.context, nullptr); g.context = nullptr; }`.
- `RecordDispatch`: `if (!WaitForGpu(g.allocatorFence[slot])) { return false; }` antes de `g.allocators[slot]->Reset()`.
- `RunOnGpu`: revisar HRESULT de `g.queue->Signal(g.fence12.Get(), ++g.fenceValue)`: si `FAILED(...)` → `return Fail("fence signal failure");`.

- [ ] **Step 2: `FramePresenter.cpp`**

Incluir `"FenceWait.h"`. `WaitForGpu` devuelve `bool`; en fallo llama `FailPresenter(std::string("fence failure: ") + FenceWait::StatusName(result.status))` y devuelve false (misma lambda `FenceWait::Await` con 2000 ms). Callers:
- `SyncSize`: `if (!WaitForGpu(g_fenceValue)) { return false; }`.
- `ConsumeEvaluatedFrame`: `if (!WaitForGpu(g_fenceValue)) { return false; }` antes de asignar `g_fgDepth/g_fgMotion/g_fgOutput`.
- `BeginFrame`: `if (!WaitForGpu(g_allocatorFence[slot])) { return nullptr; }`.
- `TeardownSwapchain`: `const bool drained = WaitForGpu(g_fenceValue);` y solo llamar `FrameGeneration::Destroy()` si `g_framegen.load() && drained`; el resto del teardown sigue igual.

- [ ] **Step 3: Verify**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: todos los tests host pasan, `OK ...\ACUUpscale.dll`, exit 0. Revisar diff: ninguna llamada a `WaitForGpu` ignora el retorno.

- [ ] **Step 4: Commit**

```powershell
git add plugins/ACUUpscale/src/FsrBridge.cpp plugins/ACUUpscale/src/FramePresenter.cpp
git commit -m "ACUUpscale: fallos de fence no reutilizan recursos (SDK 0099)"
```

---

### Task 3: Retiro de contextos FFX por submission (0090)

**Files:**
- Modify: `plugins/ACUUpscale/src/FsrBridge.cpp` (`Bridge` ~54, `EnsureContext` ~559, `EnsureTextures` ~300, `Evaluate` ~707)
- Modify: `plugins/ACUUpscale/src/FrameGeneration.h`
- Modify: `plugins/ACUUpscale/src/FrameGeneration.cpp` (`g_context`, `EnsureContext`, `Destroy`, `DestroyContexts`, `Prepare`)
- Modify: `plugins/ACUUpscale/src/FramePresenter.cpp` (`EnsureSwapchain` ~351, `OnPresent` ~602)

**Interfaces:**
- Consumes: `FsrBridge::Shared` (`fn`, `device`, `queue`), fence del presentador.
- Produces: `FrameGeneration::CreateSwapchain(const FsrBridge::Shared&, IDXGIFactory2*, HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12Fence* fence)`; `void FrameGeneration::Submitted(uint64_t fenceValue)`.

- [ ] **Step 1: `FsrBridge.cpp`**

Añadir a `Bridge`: `std::vector<std::pair<uint64_t, ffxContext>> retiredContexts;`.
Añadir helpers:
```cpp
void CollectRetiredContexts()
{
    if (!g.fence12 || g.retiredContexts.empty())
    {
        return;
    }
    const UINT64 completed = g.fence12->GetCompletedValue();
    if (completed == UINT64_MAX)
    {
        return;
    }
    for (auto it = g.retiredContexts.begin(); it != g.retiredContexts.end();)
    {
        if (it->first <= completed)
        {
            g.fn.DestroyContext(&it->second, nullptr);
            it = g.retiredContexts.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void RetireContext(ffxContext context)
{
    if (!context || !g.fence12 || g.fence12->GetCompletedValue() == UINT64_MAX)
    {
        return;
    }
    g.retiredContexts.emplace_back(g.fenceValue, context);
}
```
- `EnsureContext`: al entrar llamar `CollectRetiredContexts();`. Reemplazar el bloque que espera y destruye el contexto viejo por: `if (g.context) { RetireContext(g.context); g.context = nullptr; }` (ya no espera ni destruye en el acto; `EnsureContext` corre en cada `Evaluate`).
- `EnsureTextures`: mantener la espera chequeada de Task 2 antes de destruir la red y recrear texturas (no se retiran texturas: se reemplazan solo tras esperar a la GPU).

- [ ] **Step 2: `FrameGeneration.h/.cpp` y cableado en `FramePresenter.cpp`**

`FrameGeneration.h`: forward declare `struct ID3D12Fence;`, cambiar la firma de `CreateSwapchain` y añadir `void Submitted(uint64_t fenceValue);`.

`FrameGeneration.cpp`: incluir `<wrl/client.h>`, `using Microsoft::WRL::ComPtr;`. Estado nuevo:
```cpp
ComPtr<ID3D12Fence> g_fence;
uint64_t g_lastSubmitted = 0;
std::vector<std::pair<uint64_t, ffxContext>> g_retiredContexts;
```
Helpers:
- `void CollectRetired(bool force)`: si `g_fence && g_fence->GetCompletedValue() == UINT64_MAX` o falta `g_fn->DestroyContext`, retornar sin destruir. `completed = g_fence ? g_fence->GetCompletedValue() : UINT64_MAX`; para cada entrada con `force || tag <= completed`, `g_fn->DestroyContext(&ctx, nullptr)` y borrarla.
- `void RetireFgContext()`: si `!g_context` retornar; `DisableInSwapchain(0, g_displayWidth, g_displayHeight);`; si `!g_fence` o `GetCompletedValue() == UINT64_MAX`, solo `g_context = nullptr`; si no, `g_retiredContexts.emplace_back(g_lastSubmitted, g_context); g_context = nullptr;` y resetear `g_renderWidth/g_renderHeight/g_displayWidth/g_displayHeight/g_backBufferFormat`.
- Eliminar `DestroyFgContext()`; `DestroyContexts()` (usado en `CreateSwapchain` y `Destroy`) llama `CollectRetired(true)` y destruye el swapchain context/swapchain como hoy, sin tocar `g_context` (ese se retira antes en `Destroy`).
- `EnsureContext`: llamar `CollectRetired(false);` al entrar. En la rama que reemplaza contexto: `RetireFgContext()` en vez de `DisableInSwapchain` + `DestroyFgContext`. El contexto nuevo se crea de inmediato.
- `Prepare`: llamar `CollectRetired(false);` al entrar.
- `Destroy()`: `DisableInSwapchain(0, g_displayWidth, g_displayHeight);` → si `g_context` y `g_fence` y `g_fence->GetCompletedValue() != UINT64_MAX`: guardarlo en `g_retiredContexts` con `g_lastSubmitted` y `g_context = nullptr` (mismo `RetireFgContext`, sin doble disable); luego `CollectRetired(true); DestroyContexts(); g_provider.clear();` (el presentador ya esperó su fence antes de llamar `Destroy`, Task 2).
- `CreateSwapchain(..., ID3D12Fence* fence)`: guardar `g_fence = fence; g_lastSubmitted = 0;`.
- `Submitted(uint64_t fenceValue)`: `std::lock_guard lock(g_mutex); g_lastSubmitted = fenceValue;`.

`FramePresenter.cpp`:
- `FrameGeneration::CreateSwapchain(shared, factory.Get(), child, desc, g_fence12.Get())`.
- En `OnPresent`, justo después de `g_queue->Signal(g_fence12.Get(), ++g_fenceValue);`: `if (g_framegen.load()) { FrameGeneration::Submitted(g_fenceValue); }`.

- [ ] **Step 3: Verify**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: exit 0, `OK ...\ACUUpscale.dll`. Revisión de diff: ningún `DestroyContext` de FG/FSR con trabajo en vuelo; `CreateSwapchain` y `Submitted` cableados; no hay doble `DisableInSwapchain` en `Destroy`.

- [ ] **Step 4: Commit**

```powershell
git add plugins/ACUUpscale/src/FsrBridge.cpp plugins/ACUUpscale/src/FrameGeneration.h plugins/ACUUpscale/src/FrameGeneration.cpp plugins/ACUUpscale/src/FramePresenter.cpp
git commit -m "ACUUpscale: contextos FFX retirados por submission (SDK 0090)"
```

---

### Task 4: Vigilante del filtro neuronal (0111)

**Files:**
- Create: `plugins/ACUUpscale/src/NrWatchdog.h`
- Create: `plugins/ACUUpscale/tests/NrWatchdogTests.cpp`
- Modify: `tools/build-upscale.ps1` (bloque de tests, después de `FenceWaitTests`)
- Modify: `plugins/ACUUpscale/src/FsrBridge.cpp` (`Bridge`, `EnsureNeural`, `RunOnGpu`, `Status`)

**Interfaces:**
- Produces: namespace `NrWatchdog`: `std::optional<float> GpuMsFromStatus(std::string_view)`, `struct Watchdog { int slowChecks; double rebuiltAt; double pausedUntil; float lastSlowMs; }`, `enum class WatchAction { kNone, kRebuild, kPause }`, `struct WatchStep { Watchdog next; WatchAction action; }`, `kSlowJobMs=250.0f`, `kSlowChecks=5`, `kRebuildWindowSeconds=120.0`, `kPauseSeconds=60.0`, `kCreateGraceSeconds=30.0`, `bool IsPaused(const Watchdog&, double now)`, `WatchStep StepWatchdog(const Watchdog&, double now, std::optional<float> gpuMs)`.

- [ ] **Step 1: Write the failing test** — `plugins/ACUUpscale/tests/NrWatchdogTests.cpp`

Port de los casos de `tests/unit/graphics/nr_params_test.cpp` de GOW2 (patch 0111), adaptado a `NrWatchdog::` y `main()` estilo `NrGpuTests.cpp` (helper `Check(bool, const char*)` que suma fallos e imprime `FAIL ...`; `main` devuelve 1 si hubo fallos):
- `GpuMsFromStatus`: `"activa a 960x528 (asíncrona), GPU 34.5 ms, latencia 3.0 cuadros"` → 34.5; `"NR: activa a 960x528 (asíncrona), GPU 2725.9 ms, latencia 14.3 cuadros"` → 2725.9; `"GPU 12 ms"` → 12.0; `"lista (warm-up 1 s)"`, `"compilando la red (3 s)"`, `""`, `"GPU ms"`, `"GPU 3x ms"` → `nullopt`. Comparar floats con tolerancia `1e-4`.
- Sano: 10 pasos con 34.0f → `kNone`, `slowChecks == 0`.
- Cinco lentos: pasos t=1..4 con 300.0f → `kNone` y `slowChecks == 4`; t=5 → `kRebuild`, `next.slowChecks == 0`, `next.rebuiltAt == 5.0`.
- Borde: 5 pasos con `kSlowJobMs` exacto → `kNone`, `slowChecks == 0`.
- Reseteo: 4 lentos, luego sano → `slowChecks == 0`; repetir 4 lentos y luego `nullopt` → `slowChecks == 0`.
- Pausa tras rebuild: 5 lentos (rebuiltAt 5.0), t=6..9 lentos → `kNone`, t=10 lento → `kPause`, `pausedUntil == 70.0`, `IsPaused(69.9)` true, `IsPaused(70.0)` false; paso en t=30 estando pausado → `kNone` y campos `slowChecks/rebuiltAt/pausedUntil/lastSlowMs` sin cambios; paso en t=70 → `kRebuild`, `pausedUntil == 0.0`, `rebuiltAt == 70.0`.
- Rebuild tardío: `w.rebuiltAt = 5.0; w.slowChecks = 4;` paso en t=135 con 300.0f → `kRebuild`, `pausedUntil == 0.0`, `rebuiltAt == 135.0`.

Registrar en `tools/build-upscale.ps1` después de `FenceWaitTests` con el mismo patrón (`NrWatchdogTests.exe`, compila solo `tests\NrWatchdogTests.cpp`).

- [ ] **Step 2: Run test to verify it fails**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: falla compilación de `NrWatchdogTests.cpp` (`NrWatchdog.h` no existe).

- [ ] **Step 3: Implement `plugins/ACUUpscale/src/NrWatchdog.h`**

Port inline exacto de GOW2:
- `GpuMsFromStatus`: busca `rfind("GPU ")`; exige dígito tras `"GPU "`; parte entera y decimal opcional (si hay `.` exige dígito); exige sufijo `" ms"` en `i..i+3`; devuelve `float(whole + frac/div)`. Cualquier otra forma → `nullopt`.
- `StepWatchdog`: si `IsPaused(w, now)` → `{w, kNone}`. Si `w.pausedUntil > 0.0` → `next.pausedUntil = 0; next.slowChecks = 0; next.rebuiltAt = now; {next, kRebuild}`. Si `!gpu_ms || *gpu_ms <= kSlowJobMs` → `next.slowChecks = 0; {next, kNone}`. Si no: `slowChecks + 1`, `lastSlowMs = *gpu_ms`; si `< kSlowChecks` → `{next, kNone}`; al llegar a 5: `slowChecks = 0`; si `now - w.rebuiltAt < kRebuildWindowSeconds` → `pausedUntil = now + kPauseSeconds; {next, kPause}`; si no `rebuiltAt = now; {next, kRebuild}`.
- `IsPaused(w, now) = now < w.pausedUntil`.

- [ ] **Step 4: Integrar en `FsrBridge.cpp`**

- Incluir `"NrWatchdog.h"`, `<chrono>`, `<cmath>`.
- `Bridge` añade: `NrWatchdog::Watchdog nrWatchdog; double nrNextCheck = 0.0; std::string nrPauseNote;`.
- `double NowSeconds()` con `std::chrono::steady_clock`.
- `EnsureNeural`: en la rama `!frame.neural` resetear `g.nrWatchdog = {}; g.nrNextCheck = 0.0; g.nrPauseNote.clear();`. En la rama de cambio de clave (línea ~426): `if (g.nr) { g.nrWatchdog = {}; g.nrNextCheck = 0.0; g.nrPauseNote.clear(); } DestroyNeural();` — el `if (g.nr)` es obligatorio para que un rebuild del vigilante (que ya dejó `g.nr == nullptr`) conserve `rebuiltAt` y pueda pausar si reincide. Después de `g.nr = g.nrCreate(...)` fijar `g.nrNextCheck = NowSeconds() + NrWatchdog::kCreateGraceSeconds;`.
- Nueva función `bool NrWatchdogAllowsRun()`:
  - `now = NowSeconds()`; si `NrWatchdog::IsPaused(g.nrWatchdog, now)`: `g.nrPauseNote = "pausado por lentitud (" + std::to_string(int(std::lround(g.nrWatchdog.lastSlowMs))) + " ms por trabajo); reintento en " + std::to_string(int(std::ceil(g.nrWatchdog.pausedUntil - now))) + " s"`; return false. Si no, `g.nrPauseNote.clear()`.
  - Si `!g.nr || g.nrState(g.nr) != ACU_NR_READY || now < g.nrNextCheck` → return true.
  - `g.nrNextCheck = now + 1.0;` `step = NrWatchdog::StepWatchdog(g.nrWatchdog, now, NrWatchdog::GpuMsFromStatus(g.nrStatus(g.nr)))`; `g.nrWatchdog = step.next`.
  - `kNone` → true. `kRebuild` → `Log("FSR neural: red lenta (" + ... + " ms); se reconstruye"); DestroyNeural(); return false;`. `kPause` → `Log("FSR neural: sigue lenta tras reconstruir; pausa " + std::to_string(int(NrWatchdog::kPauseSeconds)) + " s"); return false;`.
- `RunOnGpu`: condición `if (g.nr && g.nrState(g.nr) == ACU_NR_READY && NrWatchdogAllowsRun() && g.nr)` (el segundo `g.nr` evita usar el puntero si el rebuild lo destruyó).
- `Status()`: texto NR = si `g.nr && NrWatchdog::IsPaused(g.nrWatchdog, NowSeconds())` → `g.nrPauseNote`; si no, como hoy (`g.nr ? g.nrStatus(g.nr) : g.nrProblem.empty() ? "apagado" : g.nrProblem`).

- [ ] **Step 5: Run tests to verify they pass**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: `NrWatchdogTests` sin `FAIL`, `OK ...\ACUUpscale.dll`, exit 0.

- [ ] **Step 6: Commit**

```powershell
git add plugins/ACUUpscale/src/NrWatchdog.h plugins/ACUUpscale/tests/NrWatchdogTests.cpp plugins/ACUUpscale/src/FsrBridge.cpp tools/build-upscale.ps1
git commit -m "ACUUpscale: vigilante del filtro neuronal (SDK 0111)"
```

---

### Task 5: VSync del presentador (0107) y auto-proveedor FG (0074)

**Files:**
- Modify: `plugins/ACUUpscale/src/FramePresenter.cpp` (`PresentAndMeasure` ~539, `OnPresent` ~572)
- Modify: `plugins/ACUUpscale/src/FrameGeneration.cpp` (`Provider` ~28, `QueryProviders` ~99, `FallbackProviderId` ~153, `EnsureContext` ~239)

**Interfaces:**
- Consumes: `g_providers` y `MajorVersion` existentes; `EnsureContext` de Task 3.
- Produces: sin API nueva pública.

- [ ] **Step 1: VSync (0107)**

En `FramePresenter.cpp`:
- `OnPresent(IDXGISwapChain* real, UINT sync, UINT /*flags*/)`.
- `bool PresentAndMeasure(time_point started, bool prepared, UINT sync)` con `g_swapchain12->Present(sync ? 1 : 0, 0)` (sin `DXGI_PRESENT_RESTART`).
- Llamada: `return PresentAndMeasure(started, prepared, sync);`.

- [ ] **Step 2: Auto-proveedor FG (0074)**

En `FrameGeneration.cpp`:
- `struct Provider { uint64_t id; std::string name; int major; };`; en `QueryProviders`: `const std::string providerName = names[i] ? names[i] : ""; g_providers.push_back({ids[i], providerName, MajorVersion(providerName)});`.
- `uint64_t ChooseProvider(std::string& name)`: recorrer `g_providers`, quedarse con el de `major` más alto (estrictamente mayor; empates conservan el primero; ignorar `major <= 0`); si existe setear `name` y devolver `id`; si no `0`.
- `uint64_t FallbackProviderId(std::string& name, uint64_t failedId)`: primer provider con `major == 3 && id != failedId`.
- `EnsureContext` (después del retiro de Task 3): reemplazar `if (!CreateFgContext(shared, desc, 0)) { ... }` por:
```cpp
std::string chosenName;
const uint64_t chosenId = ChooseProvider(chosenName);
if (chosenId == 0 || !CreateFgContext(shared, desc, chosenId))
{
    std::string fallbackName;
    const uint64_t fallbackId = FallbackProviderId(fallbackName, chosenId);
    if (fallbackId == 0 || !CreateFgContext(shared, desc, fallbackId))
    {
        return Fail("frame generation context creation");
    }
    Log("frame generation: provider '" + chosenName + "' failed, using '" + fallbackName + "'");
    g_provider = fallbackName;
}
else
{
    g_provider = chosenName;
}
```
`RefreshProviderName()` se mantiene después.

- [ ] **Step 3: Verify**

Run: `pwsh -File tools\build-upscale.ps1`
Expected: exit 0, `OK ...\ACUUpscale.dll`. Revisión de diff: `Present` usa `sync ? 1 : 0`, sin `DXGI_PRESENT_RESTART`; se elige el mayor `major` y solo se cae a major 3 si falla.

- [ ] **Step 4: Commit**

```powershell
git add plugins/ACUUpscale/src/FramePresenter.cpp plugins/ACUUpscale/src/FrameGeneration.cpp
git commit -m "ACUUpscale: VSync del juego y proveedor FG automático (SDK 0107, 0074)"
```

---

### Verificación final (manual, con el juego)

- `pwsh -File tools\build-upscale.ps1 -Deploy`
- Con `ACUUpscale-fsr.txt = on jitter framegen hudless nr nr_reuse=3`: entrar al juego, redimensionar la ventana, alternar frame generation en el menú, moverse y girar la cámara. Revisar `ACUUpscale.log` / log del plugin: sin `presenter failed`, `fence failure`, `FSR bridge failed` ni `device removed`; estado del filtro neuronal sin pausas por lentitud en uso normal.
