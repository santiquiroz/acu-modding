# Contrato: jitter real en la proyección de los constant buffers de cámara (ACUUpscale)

Por qué: el jitter por viewport mueve también pasadas que no son de la cámara y rompe la luz diferida. La caza
de matrices (`MatrixHunt`) encontró dónde leen la cámara los shaders del G-buffer y de la luz. Con eso se puede
meter el jitter en la proyección, igual que haría el motor con TAA, de forma consistente en todas las matrices.

Hallazgos (floats en orden de memoria; las matrices están guardadas **por filas**: `clip = M · v`, fila `r` =
`data[o + 4r .. o + 4r + 3]`):

- **CB de 608 bytes** (152 floats; slot 2 del VS del G-buffer y del PS de la luz), cámara del cuadro:
  - `o = 40`: P con Z invertido. Filas `(1.357995 0 0 0) (0 2.414214 0 0) (0 0 2.229214e-05 0.1000022) (0 0 -1 0)`.
  - `o = 56`: VP (la misma del CB de 208).
  - `o = 72`: VP relativa a la cámara (las 3 primeras filas con w = 0; la fila 2 con w = 0.1000022).
  - `o = 92`: invP. Filas `(0.7363797 0 0 0) (0 0.4142135 0 0) (0 0 0 -0.9999999) (0 0 9.999776 0.0002229164)`.
  - `o = 108`: invVP (fila 3 = la de invP).
  - Los demás floats (posición, view, invView, tamaño de pantalla...) no se tocan.
- **CB de 208 bytes** (52 floats; slot 4 del VS y del PS): `o = 0` VP (o WVP), floats 16-31 = world (identidad
  en lo visto).
- Firma de esta proyección: fila 2 = `ε·fila3 + (0, 0, 0, near)` con `|ε| ≈ 2.2e-5` y near ≈ 0.1. Las sombras
  ortográficas tienen fila 3 = `(0, 0, 0, 1)`; otras perspectivas tienen otra relación fila0/fila3.

Matemática del jitter (offset en NDC `jx, jy`):
- Matriz directa (P, VP, VP relativa): `fila0 += jx·fila3`, `fila1 += jy·fila3` (las 4 componentes).
- Inversa (invP, invVP): para cada fila i, `fila_i.w -= jx·fila_i.x + jy·fila_i.y`. Con eso
  `inv' · (M' · v) = v` (es `inv · J⁻¹`).
- Píxeles → NDC, con la misma semántica que el jitter por viewport (TopLeft += píxeles): `jx = 2·px / ancho`,
  `jy = -2·py / alto`.

Estilo: igual que el resto de `plugins/ACUUpscale/src` (funciones cortas con nombre claro, sin anidamiento
profundo, `ComPtr`, sin comentarios de documentación; una línea solo si el porqué no es obvio). `/W4 /WX`. Log con
`Log()`. Primero la prueba.

## 1. Lógica pura (`src/CameraConstants.h/.cpp` + `tests/CameraConstantsTests.cpp`)

```cpp
enum class CameraBufferKind { None, Camera608, ViewProjection208 };
struct ClipOffset { float x; float y; };

CameraBufferKind ClassifyCameraBuffer(std::span<const float> data, float p00, float p11);
void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset);
ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height);
```

- `IsCameraProjection(data, o, p00, p11)` (interna): con `r0..r3` las filas en `o`:
  `|r3.xyz| > 1e-3`; `|r2.xyz| <= 1e-3·|r3.xyz|`; `0 < r2.w < 10`; `|r0.xyz|/|r3.xyz|` a ±1 % de `p00` y
  `|r1.xyz|/|r3.xyz|` a ±1 % de `p11`.
- `Camera608`: `data.size() == 152`, `IsCameraProjection` en 40 y en 56, y la fila 3 de `o = 40` es `(0, 0, -1, 0)`.
- `ViewProjection208`: `data.size() == 52` e `IsCameraProjection` en 0.
- `ApplyClipJitter`: `Camera608` → directa en 40, 56 y 72; inversa en 92 y 108. `ViewProjection208` → directa en 0.
  `None` → no toca nada.
- Pruebas (estilo `UpscaleMathTests.cpp`: `main`, `Fail`, imprime `OK CameraConstantsTests`). Construir P (la de
  arriba), una vista con rotación y traslación (por ejemplo la de la caza: filas
  `(-0.9658853 0.2589712 0.0002183245 512.0109) (-0.06182037 -0.2313899 0.970895 16.94646)
  (0.2514844 0.9377597 0.2395058 -174.7544) (0 0 0 1)`), VP = P·V, invP, invVP (calcularlas en la prueba) y los
  layouts de 608 y 208 con ellas en sus offsets:
  1. Clasifica 608 → `Camera608` y 208 → `ViewProjection208`.
  2. 208 con fila 3 `(0, 0, 0, 1)` → `None`; 208 con otro p00 (1.0) → `None`; ceros → `None`; tamaño 51 o 153 → `None`.
  3. Tras `ApplyClipJitter` en 208 con `{0.01, -0.02}`: para un punto de mundo delante de la cámara,
     `x/w` sube 0.01, `y/w` baja 0.02 y `z/w` no cambia (tolerancia 1e-5 relativa).
  4. Tras `ApplyClipJitter` en 608: la VP en 56 corre igual que en 3; `invVP' · (VP' · v)` (con división por w)
     devuelve `v` a 1e-3; `invP' · (P' · v_vista)` devuelve `v_vista`; los floats fuera de las 5 matrices no cambian.
  5. `PixelToClipOffset({0.5, 0.25}, 2560, 1440)` → `{0.000390625, -0.000347222}`.
- Agregar la prueba a `tools/build-upscale.ps1` como las otras (compila `CameraConstants.cpp` y lo que necesite de
  `UpscaleMath.cpp`), y los archivos nuevos a `ACUUpscale.vcxproj`.

## 2. Hooks de subida (`src/CameraBufferJitter.h/.cpp`)

```cpp
namespace CameraBufferJitter
{
using OffsetForUpload = std::optional<ClipOffset> (*)(ID3D11DeviceContext* context);  // nullopt = no tocar
bool Install(OffsetForUpload offsetForUpload);  // una vez; Map, Unmap y UpdateSubresource
void SetProjectionScale(float p00, float p11);
std::string TakeStats();  // contadores desde la llamada anterior, y los pone en 0
}
```

- Hooks en la vtable del contexto inmediato (`GetImmediateContext()`; la misma clase sirve para los diferidos), con
  `WriteVtableSlot` y los índices de `D3D11VtableIndices` (`Map`, `Unmap`, `UpdateSubresource`). No instalar si
  `FrameProbe::IsCapturing()`.
- `Map`: llamar al original; si salió bien, el recurso es un buffer (`GetType`), `BindFlags` tiene
  `D3D11_BIND_CONSTANT_BUFFER`, `ByteWidth` es 208 o 608 y el tipo es `WRITE_DISCARD`, `WRITE_NO_OVERWRITE` o
  `WRITE`: guardar `{context, resource, pData, bytes}` en un `thread_local` (un contexto diferido lo usa un solo
  hilo a la vez).
- `Unmap` (subrecurso 0): si hay registro para `{self, resource}`, sacarlo; pedir `offsetForUpload(self)`; si hay
  offset, `ClassifyCameraBuffer` sobre `pData` y, si no es `None`, `ApplyClipJitter` en el sitio. Luego el original.
- `UpdateSubresource`: si el destino es un constant buffer de 208 o 608 bytes, `box == nullptr` y hay datos: copiar
  a un arreglo local de 152 floats, clasificar y parchear igual, y llamar al original con la copia. Si no, el
  original sin más.
- `p00`/`p11` en dos `std::atomic<float>`; mientras valgan 0, no parchear.
- Contadores atómicos: `camera608`, `vp208` (parcheados), `map`, `update` (por qué camino), `unmatched608`,
  `unmatched208` (tamaño coincidía y la clasificación dio `None`). `TakeStats()` →
  `camera608 N vp208 M via map A update B unmatched 608/208 X/Y`.

## 3. Integración en `CameraJitter.cpp`

- Método nuevo, apagado por defecto: `std::atomic<bool> g_constantBuffer`. Se enciende con el token `cb` en
  `ACUUpscale-jitter.txt` (leerlo y quitarlo del texto igual que `mrt`, antes de `ParseJitterSpec`) o con
  `void CameraJitter::SetConstantBufferMethod(bool enabled)` (nueva, en `CameraJitter.h`; loguea al cambiar, como
  `SetHaltonMode`).
- Con el método encendido, `ReconcileViewport` nunca corre el viewport (`wanted = {}` aunque la pasada sea de
  escena): el jitter va solo por los CB.
- `EnsureHooks` también instala `CameraBufferJitter::Install(&OffsetForCameraUpload)` (una vez).
- `OffsetForCameraUpload(context)` (bajo `g_shared.mutex`): si no está activo o el método está apagado → `nullopt`.
  Si no, el jitter publicado en píxeles → `PixelToClipOffset` con `renderWidth/renderHeight`. Etiquetar qué jitter
  llevó ese cuadro, como hace hoy `RecordScenePass`: en un contexto diferido `RecordScenePass(context, jitter)`; en
  el inmediato `NoteExecuted(SceneTag{jitter, ReadCameraViewProjection()})`. Así `FrameOffset()` le sigue dando a
  FSR el jitter con el que se dibujó.
- En `Tick`: `CameraBufferJitter::SetProjectionScale(p.m[0], p.m[5])` con `ReadCameraProjection()` (el motor
  guarda P column-major; P00 y P11 están en `m[0]` y `m[5]`).
- En `LogJitteredPasses` (cada 30 cuadros), si el método está encendido, agregar `"; cb jitter: " +
  CameraBufferJitter::TakeStats()`.

## Aceptación

- `pwsh -NoProfile -File tools\build-upscale.ps1` termina con `OK ...ACUUpscale.dll` y todas las pruebas en OK.
- No tocar `UpscalePass.*`, `FramePresenter.*`, `RealSwapchain.*`, `MatrixHunt.*` ni `FsrBridge.*` (hay otro
  trabajo en curso sobre ellos).
- Sin `git add`/`commit`/`checkout`. No tocar la carpeta del juego ni lanzarlo; la prueba en el juego la corre el
  orquestador (`tools\acu-upscale-test.ps1 -Jitter "cb 32 0"` debe correr la escena 32 px y no la UI).
- Al terminar, una línea `STATUS: DONE|DONE_WITH_CONCERNS|BLOCKED` con lo que no se pudo hacer.
