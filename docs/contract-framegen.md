# Contrato: frame generation de FidelityFX en ACU (D3D11) — etapas S1 y S2

Objetivo final: presentar cada cuadro de ACU desde un swapchain D3D12 de FidelityFX frame generation
(`FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12`), con los cuadros intermedios
generados a partir del depth y los vectores de movimiento que ya calcula `UpscalePass`.
Referencia de uso de la API (D3D12 nativo, mismo SDK 2.3.0): `C:\personal\gow2-sdk-wt\src\graphics\d3d12\gow2_framegen.cpp`.
Headers en `third_party/fidelityfx-sdk-2.3.0/framegeneration/include` (ya copiados).

Arquitectura (decidida):
- El juego sigue dibujando en su swapchain D3D11. ACUFixes llama al `Present` del proxy de ReShade, que dibuja
  efectos y overlay y llama al `Present` del swapchain real (`C:\Windows\System32\dxgi.dll`). Enganchamos ESE
  `Present` real: ahí el back buffer ya tiene escena + UI + ReShade + overlay de ACUFixes.
- Una ventana hija de la ventana del juego, del tamaño de su área cliente, transparente a los clics, recibe un
  swapchain D3D12 propio. En `Present` real se copia el back buffer a una textura compartida D3D11 → D3D12, se
  copia al back buffer D3D12 y se presenta ahí. El swapchain del juego deja de presentar mientras esto está activo.
- S3/S4 (contrato aparte, después de probar S1-S2 en el juego): reemplazar el swapchain D3D12 por el de
  frame generation y activar la generación.

Estilo: igual que el resto de `plugins/ACUUpscale/src` (funciones cortas con nombre claro, sin anidamiento
profundo, `ComPtr`, sin comentarios de documentación; una línea solo si el porqué no es obvio). Log con `Log()`.
`/W4 /WX`.

## S1. Swapchain real y su Present (`src/RealSwapchain.h/.cpp`)

API:
```cpp
namespace RealSwapchain {
IDXGISwapChain* Find(IDXGISwapChain* outer);       // outer = GameSwapchain(); devuelve el swapchain de System32\dxgi.dll o nullptr
bool InstallPresentHook(IDXGISwapChain* real);     // engancha el slot 8 (Present) de su vtable, una vez
using PresentHandler = bool (*)(IDXGISwapChain* real, UINT sync, UINT flags);  // true = ya presentado, no llamar al original
void SetPresentHandler(PresentHandler handler);
}
```
- Rango de la DLL real: `GetSystemDirectoryW` + `\dxgi.dll`, `GetModuleHandleW` con esa ruta completa,
  `GetModuleInformation` (psapi) para base y tamaño.
- `Find`: si la vtable de `outer` (primer puntero del objeto) cae en ese rango, devuelve `outer`. Si no (es el
  proxy de ReShade), recorre los primeros 32 punteros del objeto `outer`; para cada candidato no nulo y alineado
  a 8, comprobar con `VirtualQuery` que su memoria y la de su vtable están comprometidas y son legibles, y que la
  vtable cae en el rango. Confirmar con `GetDesc` del candidato: mismo `OutputWindow`, `Width` y `Height` que
  `outer->GetDesc`. Primer candidato que pase = real.
- Lógica pura y probada aparte (`src/InnerPointer.h/.cpp` + `tests/InnerPointerTests.cpp`, agregada a
  `build-upscale.ps1` como las otras):
  `std::optional<size_t> FindInnerPointer(std::span<const uintptr_t> fields, const std::function<bool(uintptr_t)>& isReal);`
  devuelve el índice del primer campo no nulo, alineado a 8 y con `isReal(campo) == true`. Casos: primer campo
  real; real en el índice 5 con basura y nulos antes; desalineado ignorado; ninguno → `nullopt`.
- Hook: `WriteVtableSlot` (de `PluginRuntime.h`) sobre la vtable real, slot 8. La vtable es compartida por todos
  los swapchains reales del proceso (también el D3D12 propio de S2): el hook solo actúa si `self` es el real del
  juego; para cualquier otro llama al original sin más.
- Log (una vez al encontrarlo): `real swapchain 0x.. (outer 0x.., proxied yes|no) WxH format F effect E buffers B flags X windowed W hwnd 0x..`
  (de `GetDesc`). Cada 600 presents del juego: `real present: N calls, sync S, flags F` (último valor visto).
- Si `Find` falla: loguear una vez `real swapchain not found (outer vtable 0x.. in module <nombre>)` con el
  nombre del módulo de la vtable de `outer` (`GetModuleHandleExW` con `FROM_ADDRESS` + `GetModuleFileNameW`).

## S2. Presentador D3D12 en ventana hija (`src/FramePresenter.h/.cpp`)

API:
```cpp
namespace FramePresenter {
void Tick();          // desde main.cpp, cada cuadro
std::string Status(); // para el menú
}
```
- Activación: token `present12` en `ACUUpscale-fsr.txt` (mismo archivo y misma lectura que `UpscalePass`;
  exponer desde `UpscalePass` un `bool Present12Requested()` o leer el token en `FramePresenter` con la misma
  función de lectura, sin duplicar el parseo). Al activarse por primera vez: `RealSwapchain::Find(GameSwapchain())`,
  `InstallPresentHook`, `SetPresentHandler(&OnPresent)`.
- Ventana hija (hilo propio con bucle `GetMessage`, la ventana se crea en ese hilo): clase `ACUUpscalePresenter`,
  `WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS`, `WS_EX_NOPARENTNOTIFY`, padre = `OutputWindow` del swapchain real,
  tamaño = `GetClientRect` del padre. WndProc: `WM_NCHITTEST` → `HTTRANSPARENT`, `WM_ERASEBKGND` → 1,
  `WM_APP` = mostrar/ocultar (wParam 1/0), resto `DefWindowProcW`. El HWND se publica con un atómico y un evento.
  Al desactivar el token: ocultarla (`PostMessage WM_APP 0`) y volver al Present normal.
- D3D12 propio (no tocar `FsrBridge`): `D3D12CreateDevice` en el adaptador del device D3D11 del juego (igual que
  `FsrBridge::CreateD3D12`), cola directa, 3 allocators y una lista, fence compartido D3D11↔D3D12 (copiar el
  patrón de `CreateSharedFence` de `FsrBridge.cpp`).
- Fábrica DXGI: `CreateDXGIFactory2` tomado con `GetProcAddress` del `dxgi.dll` de System32 (NO el import normal:
  el `dxgi.dll` de la carpeta del juego es ReShade y envolvería nuestro swapchain). Swapchain:
  `CreateSwapChainForHwnd` sobre la ventana hija, `FLIP_DISCARD`, 3 buffers, tamaño del back buffer del juego,
  formato = el del back buffer del juego sin `_SRGB` (flip model no acepta SRGB). Después de crearlo, loguear si su
  vtable cae en System32\dxgi.dll: `presenter swapchain real|wrapped`.
- `OnPresent(real, sync, flags)` (hilo de render del juego):
  1. Back buffer del juego: `real->GetBuffer(0, ID3D11Texture2D)`. Textura compartida D3D11 (NT handle, mismo
     tamaño, formato sin `_SRGB`), abierta en D3D12 (`OpenSharedHandle`). Recrear si cambia el tamaño, y entonces
     también `ResizeBuffers` del swapchain D3D12 (esperando la GPU y soltando referencias a sus buffers) y
     `SetWindowPos` de la ventana hija (`SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER`).
  2. Contexto inmediato del device del juego: `CopyResource(compartida, backBuffer)`, `Signal` del fence D3D11,
     `Flush`.
  3. Cola D3D12: `Wait` del fence; lista: barrera back buffer D3D12 `PRESENT → COPY_DEST`, `CopyResource` desde la
     compartida (estado `COMMON`), barrera `COPY_DEST → PRESENT`; ejecutar; `Signal`; esperar el allocator de esa
     ranura antes de reusarlo (3 en vuelo).
  4. `swapchain12->Present(0, 0)` y devolver `true` (el original del juego no se llama).
  Cualquier fallo: loguear una vez con el motivo, desactivar el presentador (ocultar la ventana) y devolver `false`
  para que el juego presente normal.
- Log: `presenter on WxH format F` al activarse, `presenter off (<motivo>)`; cada 600 cuadros
  `presenter: N frames, avg copy+present ms X`.
- `Status()`: `presenter off` / `presenter on WxH` / `presenter failed: <motivo>`.

## Integración

- `main.cpp`: `FramePresenter::Tick()` después de `UpscalePass::Tick()`.
- `ACUUpscale.vcxproj`: los archivos nuevos; enlazar `psapi.lib` si hace falta (o `#pragma comment`).
- `tools/acu-upscale-test.ps1`: el modo `-Fsr` ya acepta variantes con tokens (`-Fsr "on present12"`); no hace falta
  más.

## Aceptación

- `pwsh -NoProfile -File tools\build-upscale.ps1` termina con `OK ...ACUUpscale.dll`, todas las pruebas OK.
- Sin `git add`/`commit`/`checkout`. No tocar la carpeta del juego ni lanzarlo; la prueba en el juego la corre el
  orquestador.
- Al terminar, una línea `STATUS: DONE|DONE_WITH_CONCERNS|BLOCKED` con lo que no se pudo hacer.

---

# Etapas S3 y S4: swapchain de frame generation y generación de cuadros

Estado de S1-S2 (commit 23cc1c3, probado en el juego): el Present real se encuentra dentro del proxy de ReShade,
el presentador muestra escena + UI + overlay desde su swapchain D3D12 (`presenter swapchain real`). FSR on 51 fps,
FSR on + present12 43 fps.

## Decisión: un solo device D3D12

El presentador deja de crear su device. Usa el device y la cola de `FsrBridge`, donde ya viven el depth, los
vectores de movimiento y la salida de FSR (escena sin UI) como recursos D3D12. FG necesita esos recursos en el
mismo device que su swapchain. Consecuencia: el presentador solo arma cuando FsrBridge está inicializado (FSR on).

## S3. Acceso al estado de FsrBridge (`FsrBridge.h/.cpp`)

```cpp
struct Shared
{
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    const ffxFunctions* fn = nullptr;   // funciones del loader ya cargado
    ID3D12Resource* depth = nullptr;    // render size, R32_FLOAT, estado COMMON entre cuadros
    ID3D12Resource* motion = nullptr;   // render size, R16G16_FLOAT, COMMON
    ID3D12Resource* output = nullptr;   // output size, RGBA8, escena escalada sin UI, COMMON
    Frame lastFrame;                    // parámetros del último Evaluate correcto
    uint64_t evaluatedFrames = 0;       // sube 1 por cada Evaluate correcto
};
std::optional<Shared> SharedState();    // nullopt si no está inicializado o falló
```
- `ffxFunctions` necesita `ffx_api_loader.h` en el header; si eso choca con otros includes, declarar la struct
  adelantada y exponer un `const ffxFunctions*` igual.
- `PreloadProviderDlls`: agregar `amd_fidelityfx_framegeneration_dx12.dll` a la lista.
- `tools/build-upscale.ps1` (deploy): copiar también `amd_fidelityfx_framegeneration_dx12.dll` a
  `plugins\ACUUpscale-fidelityfx` (mismo origen que las otras 3; existe en
  `C:\personal\gow2-recomp\out\build\release`). Tocar solo esa lista; hay otro trabajo agregando un bloque de
  pruebas en el mismo script.

## S3. Presentador sobre el device de FsrBridge (`FramePresenter.cpp`)

- `EnsureD3D12`: en vez de `D3D12CreateDevice`/`CreateCommandQueue`, tomar `device` y `queue` de
  `FsrBridge::SharedState()` (si no hay, no armar todavía: volver sin fallar y reintentar en el próximo `Tick`).
  Los allocators, la lista, el fence compartido D3D11↔D3D12 y su evento siguen siendo propios, creados en ese device.
- Después de ejecutar la lista de cada cuadro y de su `Signal`, `g_context11->Wait(g_fence11, valor)`: el D3D11
  del cuadro siguiente no debe sobrescribir depth/motion/output antes de que la cola D3D12 los lea (mismo patrón que
  `FsrBridge::RunOnGpu`).
- Ventana hija: agregar `WS_DISABLED` al estilo. `HTTRANSPARENT` solo funciona entre ventanas del mismo hilo y la
  hija vive en otro; una hija deshabilitada deja pasar el mouse al padre.
- `OnPresent` tiene ~90 líneas: partirlo en funciones cortas con nombre (tamaños/recreación, copia D3D11 a la
  compartida, grabar la lista, presentar y medir).

## S4. Frame generation (`src/FrameGeneration.h/.cpp`, nuevo)

```cpp
namespace FrameGeneration
{
IDXGISwapChain4* CreateSwapchain(const FsrBridge::Shared& shared, IDXGIFactory2* factory, HWND hwnd,
    const DXGI_SWAP_CHAIN_DESC1& desc);                     // nullptr si falla (loguea el motivo)
bool Prepare(ID3D12GraphicsCommandList* list, const FsrBridge::Shared& shared, uint64_t frameId);
void Configure(uint64_t frameId, bool prepared, bool hudless);
void Destroy();                                             // FG context y swapchain context, en ese orden
std::string Status();
}
```
Copiar el ciclo de `C:\personal\gow2-sdk-wt\src\graphics\d3d12\gow2_framegen.cpp` (`Create`, `CreateContext`,
`EnsureContext`, `Prepare`, `ConfigureFrame`, `Dispatch`, `Released`), sin los CVAR de rex.
- `CreateSwapchain`: `ffxCreateContextDescFrameGenerationSwapChainForHwndDX12` con backend DX12 (`shared.device`),
  `gameQueue = shared.queue`, la fábrica de System32 que ya usa el presentador, y la misma `DXGI_SWAP_CHAIN_DESC1`
  del presentador (FLIP_DISCARD, 3 buffers, formato sin `_SRGB`). Loguear `frame generation swapchain on WxH`.
- Contexto FG (perezoso en `Prepare`, recrear si cambia render size o display size): `ffxCreateContextDescFrameGeneration`
  con `FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED` si `lastFrame.depthInverted`, `displaySize` = back buffer,
  `maxRenderSize` = render size de `lastFrame`, `backBufferFormat = ffxApiGetSurfaceFormatDX12(formato)`. Antes,
  consultar y loguear una vez los providers de `FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION` (como
  `LoadProviders` de FsrBridge); sin override de versión; si falla, loguear y probar el de mayor 3 (como
  `FallBackToFsr3`).
- `Prepare`: barreras `COMMON → PIXEL_SHADER_RESOURCE | NON_PIXEL_SHADER_RESOURCE` para depth y motion,
  `ffxDispatchDescFrameGenerationPrepareV2` (frameID, lista, `renderSize`, `jitterOffset` = jitter de `lastFrame`,
  `motionVectorScale {1, 1}` igual que FsrBridge, `frameTimeDelta`, `reset`, near/far/fov de `lastFrame`,
  `viewSpaceToMetersFactor` 1.0, depth y motion con `FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ`), barreras de vuelta.
- `Configure`: `ffxConfigureDescFrameGeneration` con `swapChain`, `frameGenerationCallback` = función que llama a
  `fn->Dispatch` del contexto FG bajo un mutex PROPIO (no el general: el Present de FFX sostiene su lock y llama al
  callback; ver el comentario de `Dispatch` en gow2), `frameGenerationEnabled = prepared`, `allowAsyncWorkloads =
  false`, `generationRect` completo, `frameID`; con `hudless`, `HUDLessColor = ffxApiGetResourceDX12(shared.output,
  FFX_API_RESOURCE_STATE_COMMON)` (la salida de FSR es la escena escalada sin UI, mismo tamaño que el back buffer);
  sin `hudless`, recurso vacío.
- `Destroy`: deshabilitar en el swapchain (configure con `frameGenerationEnabled = false`), destruir el contexto FG
  y después el del swapchain (que libera el swapchain).

Integración en `FramePresenter`:
- Tokens (en `UpscalePass`, mismo parseo que `present12`, sin duplicar): `framegen` (implica `present12`) y
  `hudless`. Exponer `bool FrameGenerationRequested()` y `bool HudlessRequested()`.
- Al armar con `framegen`: el swapchain sale de `FrameGeneration::CreateSwapchain` en vez de
  `CreateSwapChainForHwnd`. Si cambia `framegen` mientras está armado: desarmar (esperar la GPU, `Destroy` o soltar
  el swapchain) y volver a armar en el próximo `Tick`.
- Por cuadro con `framegen`: en la misma lista, después de la copia al back buffer, `Prepare` solo si
  `shared.evaluatedFrames` subió desde el cuadro anterior (FSR corrió este cuadro); luego `Configure(frameId,
  prepared, hudless)`; luego `Present(0, 0)`. `frameId` = contador propio que sube 1 por cuadro presentado.
- Log cada 600 cuadros: lo de hoy + `fg prepared N/600`. `Status()`: `presenter on WxH (frame generation, provider X)`.

## Aceptación S3-S4

- `pwsh -NoProfile -File tools\build-upscale.ps1` termina con `OK ...ACUUpscale.dll`, todas las pruebas OK. FG es
  integración D3D12/FFX sin lógica pura que valga una prueba honesta: no inventar pruebas vacías.
- No tocar `CameraJitter.*`, `CameraConstants.*`, `CameraBufferJitter.*` ni `MatrixHunt.*` (otro trabajo en curso).
- Sin `git add`/`commit`/`checkout`; no tocar la carpeta del juego ni lanzarlo. La prueba en el juego la corre el
  orquestador con `-Fsr "on present12;on framegen;on framegen hudless"`.
- Al terminar, una línea `STATUS: DONE|DONE_WITH_CONCERNS|BLOCKED` con lo que no se pudo hacer.
