# Contrato: plugin ACUUpscale, fase 1 (sonda de cuadro D3D11)

Contexto: `docs/upscale-plan.md`. Repo `C:\personal\acu-modding`. Copiar la estructura de
`plugins/ACUHardcore` (mismo vcxproj, mismas rutas de include y librerías, mismo
`Common_PluginSide`, toolset v145, C++20, `/MT`). No tocar ACUHardcore.

## Archivos

- `plugins/ACUUpscale/ACUUpscale.vcxproj`: copia de `ACUHardcore.vcxproj` con
  ProjectGuid nuevo, RootNamespace/TargetName `ACUUpscale` y las fuentes de abajo. La DLL
  queda en `build\x64\Release\ACUUpscale.dll`.
- `plugins/ACUUpscale/src/pch.h`, `pch.cpp`: copia de los de ACUHardcore.
- `plugins/ACUUpscale/src/main.cpp`: clase de plugin como la de ACUHardcore.
  `InitStage_WhenCodePatchesAreSafeToApply` devuelve `true` y no parchea nada.
  `EveryFrameEvenWhenMenuIsClosed` llama a `FrameProbe::Tick()`. Versión 0.1.0.0.
- `plugins/ACUUpscale/src/ProbeFormat.h/.cpp`: lógica pura, sin D3D11 ni Windows.
- `plugins/ACUUpscale/src/D3D11VtableIndices.h/.cpp`: índices de la vtable. El .cpp hace
  `#define CINTERFACE` antes de `#include <d3d11.h>` y calcula cada índice como
  `offsetof(ID3D11DeviceContextVtbl, X) / sizeof(void*)`. Sin pch (`NotUsing`).
- `plugins/ACUUpscale/src/FrameProbe.h/.cpp`: enganche D3D11 y captura.
- `plugins/ACUUpscale/tests/ProbeFormatTests.cpp` y `tests/VtableIndicesTests.cpp`:
  ejecutables de prueba al estilo de `plugins/ACUHardcore/tests` (main, `FAIL ...` y
  return 1, `OK ...` y return 0).
- `tools/build-upscale.ps1`: igual que `tools/build-hardcore.ps1`. Compila y corre las
  dos pruebas con `cl /std:c++20 /EHsc /W4 /WX` y luego hace msbuild del proyecto.
  `-Deploy` copia la DLL a `...\Assassin's Creed Unity\ACUFixes\plugins`.

## ProbeFormat (puro, probado primero)

```cpp
struct Matrix16 { float m[16]; };
struct MatrixMatch { size_t floatOffset; bool transposed; };
std::optional<MatrixMatch> FindMatrix(std::span<const float> data, const Matrix16& target, float tolerance);

struct TextureInfo { uint32_t width, height, format, samples, mips, bindFlags; };
struct Viewport { float x, y, width, height; };
struct PassKey { std::array<int, 8> rtIds; int dsvId; Viewport viewport; uintptr_t contextId; };
bool SamePass(const PassKey& a, const PassKey& b);

struct PassRecord { int index; PassKey key; int draws; int dispatches; std::vector<int> psSrvIdsAtFirstDraw; int psShaderId; };
std::string FormatPassRow(const PassRecord& pass, const std::map<int, TextureInfo>& resources);
```

- `FindMatrix`: busca los 16 floats contiguos en `data`, en cualquier offset, tal cual o
  transpuestos. Cada float coincide si `|a-b| <= tolerance * max(1, |b|)`. Devuelve el
  primer offset (en floats). Con `data` más corto que 16 devuelve vacío.
- `SamePass`: mismos `rtIds`, `dsvId`, `contextId` y viewport idéntico.
- `FormatPassRow`: una línea CSV `index,contextId,rts,dsv,viewport,draws,dispatches,psShader,psSrvs`,
  donde cada id de recurso se escribe `id:WxH:fmt` y los ids -1 se omiten.

Pruebas mínimas: matriz encontrada en offset 0 y en offset 37; transpuesta marcada;
fuera de tolerancia no se encuentra; buffer corto; `SamePass` distingue viewport y
contexto; `FormatPassRow` con un RT, sin DSV, produce la línea exacta esperada.
`VtableIndicesTests`: DrawIndexed=12, Draw=13, Map=14, Unmap=15, OMSetRenderTargets=33,
Dispatch=41, RSSetViewports=44, ClearRenderTargetView=50, ExecuteCommandList=58.

## FrameProbe (comportamiento)

1. **Disparo**: en cada `Tick()`, si existe `ACUUpscale-capture.trigger` junto a la DLL
   (`AbsolutePathInThisDLLDirectory`), se borra y se arma una captura. Sin teclas.
2. **Armado**: `HasSwapchain::GetSingleton()->toSwapchain->swapchain` (comprobar nulo en
   cada paso) → `GetDevice(__uuidof(ID3D11Device))` → `GetImmediateContext`. Leer
   `RenderValuesHolder::GetSingleton()` y copiar `matProjection`, `matViewProjection` y
   `matInvProjection`. Parchear con `VirtualProtect` las entradas de la vtable del
   contexto inmediato (todas las instancias de esa clase la comparten, también los
   contextos diferidos). Guardar los originales.
3. **Ventana de captura**: desde el `Tick()` que arma hasta el siguiente `Tick()`
   (exactamente un cuadro). En ese segundo `Tick()` se restauran las entradas originales y
   después se escriben los archivos. La vtable nunca queda parcheada más de un cuadro, y
   también se restaura en `DLL_PROCESS_DETACH`.
4. **Métodos enganchados**: VSSetConstantBuffers, PSSetShaderResources, PSSetShader,
   DrawIndexed, Draw, Map, Unmap, PSSetConstantBuffers, DrawIndexedInstanced,
   DrawInstanced, OMSetRenderTargets, OMSetRenderTargetsAndUnorderedAccessViews,
   Dispatch, RSSetViewports, CopySubresourceRegion, CopyResource, UpdateSubresource,
   ClearRenderTargetView, ClearDepthStencilView, ResolveSubresource, ExecuteCommandList,
   CSSetShaderResources, CSSetUnorderedAccessViews, FinishCommandList. Cada gancho anota y
   llama al original con los mismos argumentos. Las anotaciones van bajo un `std::mutex`
   (hay contextos diferidos en otros hilos).
5. **Estado por contexto**: RTVs y DSV actuales, viewport 0, PS SRV 0-7, PS shader.
   Cada recurso recibe un id entero estable (mapa `ID3D11Resource*` → id) con su
   `TextureInfo` (para buffers: width = ByteWidth, height = 0, format = 0). De las vistas
   se saca el recurso con `GetResource` y se libera.
6. **Pasadas**: los draws y dispatches consecutivos con la misma `PassKey` se suman en un
   `PassRecord`. Copias, resolves, clears, `ExecuteCommandList` y `FinishCommandList` van
   como filas propias en el mismo orden (`kind,details`).
7. **Constant buffers**: en `Map` sobre un buffer con `D3D11_BIND_CONSTANT_BUFFER` se
   guarda el puntero y el tamaño; en `Unmap` se pasa ese bloque a `FindMatrix` contra las
   tres matrices (tolerancia 1e-3). Igual con `UpdateSubresource` sobre constant buffers
   (`pSrcData`). Cada coincidencia es una fila `cbmatch,bufferId,size,floatOffset,matrix,transposed`.
8. **Salida** (junto a la DLL): `ACUUpscale-capture-<AAAAMMDD-HHMMSS>.csv` con todas las
   filas en orden, y `.txt` con la tabla de recursos (id, WxH, formato, samples, bind
   flags), las tres matrices y el conteo de pasadas por tamaño de render target.
9. **Fallas**: cualquier puntero nulo o `VirtualProtect` fallido se escribe en
   `ACUUpscale.log` y la captura se cancela sin parchear nada. Nunca lanzar excepciones
   hacia el juego.

## Criterios de aceptación

- `pwsh -File tools/build-upscale.ps1` termina con `OK ...ACUUpscale.dll` y las dos pruebas en verde.
- Sin advertencias (`/W4 /WX` en las pruebas).
- No se modifica nada fuera de `plugins/ACUUpscale`, `tools/build-upscale.ps1` y este contrato.
- No correr git add/commit ni copiar nada a la carpeta del juego: eso lo hace el orquestador.
