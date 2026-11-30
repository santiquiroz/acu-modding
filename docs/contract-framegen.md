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
