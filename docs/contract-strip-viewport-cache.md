# Contrato: StripViewport sin llamadas a DXGI en cada bind

## Por qué

`HookOMSetRenderTargets` (plugins/ACUUpscale/src/StripViewport.cpp) corre en cada
`OMSetRenderTargets` del contexto inmediato, cientos de veces por cuadro. Hoy, en cada
llamada, `BackBufferSize` hace `IDXGISwapChain::GetBuffer` (pasa por DXGI, toma su lock y
hace QueryInterface), `GetResource`, `As<ID3D11Texture2D>` (otro QueryInterface) y
`GetDesc`. Con FSR apagado la corrida run3 dio 64 fps donde antes daba ~69; la sospecha es
este costo por llamada.

## Qué cambia (solo plugins/ACUUpscale/src/StripViewport.cpp)

1. Estado nuevo en el namespace anónimo:
   - `ID3D11Resource* g_backBufferResource = nullptr;` puntero crudo, SIN referencia
     retenida (ResizeBuffers exige que nadie tenga referencias a los buffers).
   - `unsigned g_backBufferWidth = 0; unsigned g_backBufferHeight = 0;`
2. Función nueva `void RefreshBackBuffer()`:
   - Pide `swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), ...)` a `GameSwapchain()` en
     un `ComPtr<ID3D11Texture2D>`; si falla o no hay swapchain, deja
     `g_backBufferResource = nullptr` y sale.
   - Lee `GetDesc` y guarda ancho y alto.
   - Obtiene la interfaz `ID3D11Resource` del mismo objeto con `As(&resource)` en un
     `ComPtr<ID3D11Resource>` y guarda `resource.Get()` en `g_backBufferResource`. Los
     ComPtr sueltan sus referencias al salir de la función; solo queda el puntero crudo.
3. `StripViewport::Tick()` corre una vez por cuadro. Reestructurar así:
   - Si no está instalado y no se intentó (`!g_installed && !g_installLogged`) y
     `!FrameProbe::IsCapturing()`: hacer lo mismo que hoy (contexto, `InstallHooks`, log).
   - Después, si `g_installed`: `RefreshBackBuffer()`.
4. Reemplazar `BackBuffer()` y `BackBufferSize(...)` por
   `bool IsBackBuffer(ID3D11RenderTargetView* view)`:
   - `false` si `!view` o `!g_backBufferResource`.
   - `ComPtr<ID3D11Resource> bound; view->GetResource(&bound);`
   - devuelve `bound.Get() == g_backBufferResource`.
   - Sin GetBuffer, sin As/QueryInterface, sin GetDesc.
5. En `HookOMSetRenderTargets`: donde hoy llama a `BackBufferSize`, usar
   `IsBackBuffer(views[0])`; si es true, `g_backBuffer = true`,
   `g_targetWidth = g_backBufferWidth`, `g_targetHeight = g_backBufferHeight`. El resto del
   hook (RSGetViewports, WidenedViewport, RSSetViewports) queda igual.
6. Medición de una sola vez (para verificar en partida):
   - En `HookOMSetRenderTargets`, solo para el contexto inmediato y mientras
     `!g_costLogged`: tomar `std::chrono::steady_clock::now()` al entrar (después de llamar
     al original, es decir, medir solo el trabajo propio del hook) y al salir por cualquier
     camino, y sumar la duración en `double g_hookMicros` y `++g_hookCalls`.
   - En `Tick()`, cuando `g_installed`: `++g_framesMeasured`; al llegar a 600 cuadros y si
     `!g_costLogged`, loguear una línea con `Log(...)`:
     `strip viewport: <binds> binds/frame, <us> us/frame in the hook` con
     `binds = g_hookCalls / 600.0` y `us = g_hookMicros / 600.0`, y poner
     `g_costLogged = true` (deja de medir).
   - Para medir todos los caminos de salida sin duplicar código: extraer el cuerpo actual
     posterior a la llamada al original en una función `void AfterSetRenderTargets(...)` y
     que el hook haga: original; si inmediato: medir alrededor de
     `AfterSetRenderTargets(self, count, views)`.

## Restricciones

- No tocar otros archivos. No cambiar `HookRSSetViewports`, `InstallHooks`,
  `WidenedViewport`, `LogWidenedOnce` ni `CallRSSetViewports`.
- Sin comentarios de documentación; un comentario de una línea solo donde el porqué no sea
  obvio (el puntero crudo sin referencia por ResizeBuffers).
- Funciones cortas, sin anidamiento profundo. Incluir `<chrono>`.
- No correr compilación ni git commit/push/checkout/reset; dejar el archivo en el árbol.

## Verificación (la hace el orquestador)

- `tools/build-upscale.ps1` compila sin errores ni warnings nuevos; los tests de
  `plugins/ACUUpscale/tests` siguen pasando.
- En partida: sigue apareciendo `strip viewport: widened 853,0 853x1440 to 2560x1440` y el
  menú sale a pantalla completa; aparece la línea `binds/frame ... us/frame`; fps con FSR
  apagado en el mismo punto no peor que antes.
