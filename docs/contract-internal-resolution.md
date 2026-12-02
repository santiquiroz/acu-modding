# Contrato: resolución interna real (fase 4)

## Hechos medidos (2026-11-29)

- `ACU.ini` `WindowMode=1` + `Stretching=1` + resolución baja en `GFXSettings.ACU.xml` (`<RESOLUTION Width= Height=>`,
  tiene que ser un modo de la lista, p. ej. 1760x990) y en `ACU.ini` (`DisplayWidth/DisplayHeight`): el motor
  dibuja la escena a 1760x990 (log `scene size 1760x990 (swapchain 2560x1440)`) y el swapchain sigue en 2560x1440.
  Con `WindowMode` 0 o 2 la resolución se ignora.
- El motor presenta mal ese modo: la escena con la UI se estira a una franja central con aspecto equivocado y el
  resto del back buffer queda negro. El texto ImGui de ACUFixes sale nítido a 2560x1440 encima.
- Orden del cuadro: tonemap → textura 5 (tamaño de escena) → FSR (UpscalePass, al borrar la capa de UI 1045) →
  UI compuesta sobre 5 (pasada 185) → 5 estirada al back buffer (pasada 186) → `Present` de ACUFixes: los
  plugins corren `EveryFrameEvenWhenMenuIsClosed` (nuestro `Tick`) y DESPUÉS ImGui se dibuja en el back buffer
  (`DX11-BaseHook/src/hooks/Present.cpp`) → ReShade → Present real.
- FsrBridge ya acepta render ≠ salida (`Frame::renderWidth/outputWidth`); `UpscaleMath::JitterPhaseCount` ya existe.
- Sin FSR el juego da ~69 fps a 2560x1440 y a 1760x990 (límite de CPU); FSR a 1760x990 57 fps, a nativa 51.

## Objetivo

Con escena (R) más chica que el swapchain (D), FSR escala R → D y el plugin escribe la imagen final a D en el back
buffer durante `Tick`, antes de ImGui: escena = salida de FSR; UI = la UI que el juego compuso a R, escalada.
Con R == D todo sigue como hoy (FSR como AA, escritura de vuelta en 5).

## Piezas

### 1. `UpscaleMath` (puro, con tests en `tests/UpscaleMathTests.cpp`)

```cpp
bool NeedsComposite(unsigned renderWidth, unsigned renderHeight, unsigned displayWidth, unsigned displayHeight);
```
Verdadero si R ≤ D en ambos ejes, ambos no nulos, y R ≠ D. Casos: (1760,990,2560,1440) → true;
(2560,1440,2560,1440) → false; (0,0,2560,1440) → false; (2560,1440,1760,990) → false; (2560,990,2560,1440) → true.

### 2. `CameraJitter`

La secuencia Halton para FSR usa `JitterPhaseCount(render.width, display.width)` en lugar de las 8 fases fijas.
Render = `SceneSize::Current()`; display = tamaño del swapchain (si `SceneSize` no lo expone, agregar
`std::optional<Size> SceneSize::Swapchain()` con el valor que ya usa `MatchesSwapchain`).

### 3. `UpscaleComposite` (nuevo, `src/UpscaleComposite.h/.cpp`; UpscalePass.cpp ya pasa de 850 líneas)

```cpp
namespace UpscaleComposite
{
// After a good FSR evaluation with NeedsComposite: remembers the textures for this frame.
void Arm(ID3D11Texture2D* upscaled, ID3D11Texture2D* preUi, ID3D11Texture2D* sceneColor);
// From UpscalePass's OMSetRenderTargets hook on the immediate context. When armed and views[0] is the
// swapchain back buffer (resource pointer equal to GameSwapchain()->GetBuffer(0)), copies sceneColor
// (now scene + UI at render size) into its own render-size texture, once per frame.
void OnRenderTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* views);
// From UpscalePass::Tick: if the UI copy was taken this frame, writes the composite into the back buffer.
// Always disarms. Never touches the back buffer when anything is missing.
void Compose(ID3D11DeviceContext* context);
void Reset();          // frees textures (FSR turned off or sizes changed)
std::string Status();  // "off", "composing RxR -> DxD", or the last failure
}
```

Compute shader (cs_5_0, compilado con `D3DCompile` como `kMergeShader`), un hilo por píxel de D:
- t0 = salida de FSR (D), t1 = copia con UI (R), t2 = escena sin UI (`inputCopy`, R); s0 = lineal, clamp;
  b0 = `{float2 invDisplay; float maskGain; float pad;}`; u0 = textura compuesta (D, RGBA8_UNORM).
- `uv = (pixel + 0.5) * invDisplay`; `post = t1.SampleLevel(s0, uv, 0)`; `pre = t2.SampleLevel(s0, uv, 0)`;
  `mask = saturate(max3(abs(post.rgb - pre.rgb)) * maskGain)` con `maskGain = 64` (4/255 de diferencia = UI llena);
  `out = lerp(t0.Load(pixel), post, mask)`, alfa 1.
- Donde no hay UI la pasada 185 deja 5 igual, así que `mask = 0` y sale la salida de FSR exacta.
- Después: `CopyResource(backBuffer, composite)`. Back buffer = formato 28 (R8G8B8A8_UNORM); si el formato o el
  tamaño no coinciden, no componer y dejar el motivo en `Status()` (log una vez).
- Guardar y restaurar el estado de compute (shader, SRV 0-2, UAV 0, CB 0, sampler 0), como `SaveComputeState`.

### 4. `UpscalePass`

- `EnsureResources` recibe render y display: depth, motion, merged, inputCopy a R; `upscaled` a D cuando
  `NeedsComposite`, si no a R. Cambio de cualquiera de los dos tamaños → recrear y `reset = true`.
- `BuildFrame`: `outputWidth/Height` = D cuando `NeedsComposite`.
- `Evaluate`: con `NeedsComposite` no llama `DispatchMerge` (5 es de tamaño R); llama
  `UpscaleComposite::Arm(upscaled, inputCopy, sceneColor)`. Sin `NeedsComposite`, lo de hoy.
- `HookOMSetRenderTargets`: además de lo actual, `UpscaleComposite::OnRenderTargets(self, count, views)` cuando
  `self` es el contexto inmediato y FSR está activo.
- `Tick`: `UpscaleComposite::Compose(immediate)`; al apagar FSR, `UpscaleComposite::Reset()`.
- Log una vez por cambio: `upscale: render RxR -> display DxD (composite)`.
- El menú (`DrawMenu`) muestra `UpscaleComposite::Status()`.

### 5. Sin cambios

FramePresenter y FrameGeneration copian el back buffer, que ya trae la imagen compuesta + ImGui: frame
generation sigue igual (HUDLess = salida de FSR a D; render y display del contexto FG salen del último Frame).

### 6. Fuera de alcance (anotar como limitación)

El cursor en los menús del juego: medido después (2026-12-02, `docs/contract-mouse-probe.md`) no hace falta
arreglo. El motor ubica el cursor con `displayWithoutLetterBox` (2560x1440), no con la franja, y los clics caen
donde se ven con la composición a pantalla completa.

## Reglas

- Funciones atómicas, sin comentarios de documentación (solo el porqué cuando no es obvio), sin anidamiento
  profundo. Archivos < 800 líneas.
- No compilar ni correr git (el orquestador compila con `tools/build-upscale.ps1` y commitea). Agregar los
  archivos nuevos a `ACUUpscale.vcxproj` (ClCompile/ClInclude) y los tests nuevos a `UpscaleMathTests.cpp`.

## Verificación (orquestador)

1. `pwsh -NoProfile -File tools/build-upscale.ps1`: suites en verde (UpscaleMathTests con `NeedsComposite`).
2. Nativa (regresión): `acu-upscale-test.ps1 -Deploy -Resolution 2560x1440 -Stretching 0 -WindowMode 0 -Fsr "on"`:
   fps e imagen como antes, `Status()` = off.
3. Interna: `acu-upscale-test.ps1 -Resolution 1760x990 -Stretching 1 -WindowMode 1 -Fsr "on;on framegen hudless"`:
   log `FSR 4.1.2 * 1760x990 -> 2560x1440` y `upscale: render 1760x990 -> display 2560x1440 (composite)`;
   captura a pantalla completa sin franja ni barras negras, UI en su lugar, texto ImGui nítido; fps.
4. Restaurar `ACU.ini` y `GFXSettings.ACU.xml` a 2560x1440 / `WindowMode=0` / `Stretching=0` al terminar.
