# Paridad FSR/framegen/NR con GOW2 en ACUUpscale

Fecha: 2026-12-17. Repo: `C:\personal\acu-modding`. Referencia: `C:\personal\gow2-recomp`
(parches SDK `0074`, `0090`, `0099`, `0106`, `0107`, `0108`, `0111`).

## Objetivo

Portar a `plugins/ACUUpscale` los arreglos de robustez y paridad de GOW2 que faltan, para
eliminar corrupción, ghosting y vibraciones con FSR + frame generation + filtro neuronal:

1. `0099` — esperas de fence con resultado (timeout, HRESULT, device removed).
2. `0090` — retiro de contextos FFX por submission (no destruir con trabajo en vuelo).
3. `0111` — vigilante del filtro neuronal (jobs NR lentos con VRAM llena).
4. `0107` — VSync del juego respetado por el swapchain D3D12 del presentador.
5. `0074` — proveedor de frame generation automático (FSR 4 si el driver lo ofrece, fallback FSR 3).

## Estado actual (ya presente en ACU, no se re-porta)

- NR antes de FSR/FG con el contrato de `acu_nr_bridge` (Signal/Wait en la cola D3D12),
  `nr_prio`, `nr_reuse`, `nr_tmp`, `nr_rej`, `nr_gpu`, `g_dispatchMutex` (parte 1-2 de 0090).
- Orden NR→FSR equivalente a `0108`; `0106` (repintado ImGui extra) no aplica en ACU.

## No objetivos

- No rediseñar colas/presentación estilo `SplitCommandListForQueueWork`.
- No tocar GOW2 ni sus cambios sin commitear.
- No cambiar los valores por defecto del usuario en `ACUUpscale-fsr.txt`.

## Cambios

### 1. Espera de fence con resultado (0099)

- Nuevo header puro `plugins/ACUUpscale/src/FenceWait.h` con la lógica de GOW2
  (`gow2_fence_wait.h`): `Await` / `SignalAndAwait` que detectan device removed
  (`GetCompletedValue() == UINT64_MAX`), HRESULT de `SetEventOnCompletion` y timeout/fallo de
  `WaitForSingleObject` (2000 ms), devolviendo estado.
- `FsrBridge.cpp` y `FramePresenter.cpp`: `WaitForGpu` pasa a devolver bool/estado. Al fallar:
  `Fail(...)` / `FailPresenter(...)` y no se reutilizan recursos muertos.
- Test host `tests/FenceWaitTests.cpp` (mismo estilo que `NrGpuTests.cpp`, sin frameworks).

### 2. Retiro de contextos FFX por submission (0090)

- `FsrBridge.cpp`: los `ffxContext` reemplazados (cambio de tamaño, proveedor, debug, depth)
  se retiran junto al `fenceValue` de la última submission y se destruyen cuando
  `GetCompletedValue() >= fence`. Las texturas compartidas y la red NR se reemplazan solo
  tras una espera de fence chequeada (0099).
- `FrameGeneration.cpp`: antes de reemplazar/crear contextos (cambio de render/display/formato,
  `Destroy`, `CreateSwapchain`) se apaga el FG en el swapchain y el contexto viejo se retira
  por fence del presentador (`shared.queue`); se drena en `Prepare`/`Destroy` cuando la GPU
  terminó. El contexto nuevo se crea de inmediato.

### 3. Vigilante del filtro neuronal (0111)

- Nuevo header puro `plugins/ACUUpscale/src/NrWatchdog.h` con `GpuMsFromStatus`,
  `Watchdog`, `StepWatchdog` y constantes de GOW2 (`kSlowJobMs=250`, `kSlowChecks=5`,
  `kRebuildWindowSeconds=120`, `kPauseSeconds=60`, `kCreateGraceSeconds=30`).
  El texto de `acu_nr_status` en ACU es compatible (`"GPU %.1f ms, latencia %s cuadros"`).
- `FsrBridge.cpp`: chequeo 1 vez por segundo en estado `ACU_NR_READY` tras la gracia.
  `kRebuild` → destruir la red (se recrea en el siguiente `EnsureNeural`) y saltear NR ese
  cuadro; `kPause` → no correr NR hasta vencer la pausa y reportarlo en `Status()`.
- Test host `tests/NrWatchdogTests.cpp` con los casos del test de GOW2 (parseo, 5 lentos,
  borde `==kSlowJobMs`, reseteo por sano/ausente, pausa tras rebuild, rebuild tras ventana).

### 4. VSync del presentador (0107)

- `FramePresenter.cpp` `OnPresent(real, sync, flags)`: pasar el intervalo real al swapchain
  (`g_swapchain12->Present(sync ? 1 : 0, 0)`) en vez de `Present(0, 0)`. No se pasa
  `DXGI_PRESENT_RESTART`.

### 5. Auto-proveedor de frame generation (0074)

- `FrameGeneration.cpp`: elegir el proveedor de versión mayor más alta ofrecido por el driver
  (`g_providers` ya listado), crear con `ffxOverrideVersion`, y si falla reintentar una vez
  con el de major 3 (`FallbackProviderId`). Log y estado ya muestran el proveedor.

## Verificación

- `pwsh -File tools\build-upscale.ps1` (compila y corre los tests host, incluidos los nuevos,
  y el plugin).
- `pwsh -File tools\build-upscale.ps1 -Deploy` cuando corresponda deployar.
- `%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe -I tools\nr\build_nr_bridge.py --test`
  si el puente se toca (no es el plan).
- En juego con `ACUUpscale-fsr.txt = on jitter framegen hudless nr nr_reuse=3`:
  redimensionar ventana, alternar frame generation, moverse, y revisar el log sin
  `presenter failed`, `fence failure` ni `device removed`.

## Riesgos

- El retiro por fence toca el presentador: si una espera falla se desarma el presentador y
  se vuelve al Present original (sin imagen rota permanente).
- El vigilante puede pausar NR 60 s con VRAM llena; queda dicho en el estado.
