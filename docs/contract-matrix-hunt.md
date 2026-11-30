# Contrato: cazador de la matriz de cámara del G-buffer (ACUUpscale)

Objetivo: saber dónde lee la matriz de cámara el vertex shader del G-buffer y dónde lee la inversa el pixel
shader de la luz diferida, para poder meter el jitter en la proyección (fase 3 de `docs/upscale-plan.md`).
La sonda de cuadro solo buscó la VP, P e invP completas en subidas de constant buffers y solo la encontró en
un CB de 272 bytes que el G-buffer no usa. Hipótesis a probar: VP relativa a la cámara (sin traslación),
parámetros de proyección sueltos (P00, P11...) o matriz en un buffer SRV.

Convención: `Matrix16` guarda column-major de vmath, elemento (fila, columna) = `m[columna * 4 + fila]`.
Las matrices del motor se leen de `RenderValuesHolder` (`matViewProjection`, `matProjection`,
`matInvProjection`), igual que `PluginRuntime.cpp`.

## 1. Búsqueda pura (`src/CameraPatterns.h/.cpp`), primero la prueba

```cpp
struct CameraSet { Matrix16 viewProjection, projection, invProjection, invViewProjection; };
struct PatternHit { std::string pattern; size_t floatOffset; bool transposed; };
std::vector<PatternHit> FindCameraPatterns(std::span<const float> data, const CameraSet& camera, float tolerance);
```

Patrones (nombre exacto en `pattern`), buscados en cada offset de float:

| pattern | qué coincide |
|---|---|
| `viewProjection`, `projection`, `invProjection`, `invViewProjection` | las 16 componentes (reusar `FindMatrix` de `ProbeFormat.h`; `transposed` según el match) |
| `viewProjectionLinear` | las 12 componentes de la parte lineal de la VP (columnas 0-2) y NO la matriz completa: en column-major son `m[0..11]` seguidas; transpuesta son las 16 posiciones salvo la 4.ª de cada fila (3, 7, 11, 15) |
| `projectionScale` | dos floats seguidos iguales a P(0,0) y P(1,1) |
| `inverseProjectionScale` | dos floats seguidos iguales a 1/P(0,0) y 1/P(1,1) |

Comparación por elemento: `|a - b| <= tolerance * max(1, |b|)`. Una coincidencia completa no se reporta otra
vez como `viewProjectionLinear` en el mismo offset. Devuelve todos los hits, ordenados por offset.

`tests/CameraPatternsTests.cpp` (mismo estilo que `UpscaleMathTests.cpp`: `main`, `Fail`, imprime
`OK CameraPatternsTests`). Usar una P real de ACU (P00 1.357995, P11 2.414214, P22 -1.000022, P32 -0.1000022,
P23 -1) y una vista con rotación y traslación grandes (traslación -363, 212, 465). Casos:
1. La VP completa en column-major a offset 5 de un buffer de 64 floats con basura → `viewProjection` en 5, no transpuesta.
2. La misma transpuesta → `transposed=true`.
3. La VP con la columna de traslación cambiada (relativa a la cámara) → solo `viewProjectionLinear`, en ambas disposiciones.
4. `{x, P00, P11, y}` → `projectionScale` en 1. `{1/P00, 1/P11}` → `inverseProjectionScale` en 0.
5. Buffer de ceros → sin hits. Buffer más corto que 16 floats con P00, P11 → solo `projectionScale`.

Agregar la prueba a `tools/build-upscale.ps1` igual que las otras tres (compila `CameraPatterns.cpp` +
`ProbeFormat.cpp`). Agregar `CameraPatterns.cpp/.h` y `MatrixHunt.cpp/.h` a `ACUUpscale.vcxproj`.

## 2. Módulo en el juego (`src/MatrixHunt.h/.cpp`)

API: `namespace MatrixHunt { void Tick(); }`, llamado en `main.cpp` después de `CameraJitter::Tick()`.

- Disparo: cada 30 cuadros mira si existe `ACUUpscale-hunt.txt` junto a la DLL
  (`AbsolutePathInThisDLLDirectory`). Si existe y no está cazando: lo borra, lee la cámara del motor
  (VP, P, invP; invVP con `Invert` de `UpscaleMath.h`), arma la caza y loguea `hunt: armed`.
- Hooks (una sola vez, perezosos al primer disparo, como `EnsureHooks` de `CameraJitter.cpp`; no instalar si
  `FrameProbe::IsCapturing()`): en la vtable del contexto inmediato (`GetImmediateContext()`, la misma clase
  sirve para los diferidos) enganchar `Draw`, `DrawIndexed`, `DrawInstanced`, `DrawIndexedInstanced`,
  `DrawIndexedInstancedIndirect` y `DrawInstancedIndirect`. Agregar los dos `*Indirect` a
  `D3D11VtableIndices` y comprobar sus índices en `VtableIndicesTests.cpp` (39 y 40). Cada hook llama al
  original siempre; si no está armado, lo único extra es leer un `std::atomic<bool>`.
- Armado, en cada draw (cualquier hilo, proteger el estado con un mutex):
  - G-buffer = 4 o más render targets enlazados (`OMGetRenderTargets`) y depth enlazado: si el VS actual
    (`VSGetShader`) no se fotografió y van menos de 8 VS, fotografiar los buffers del VS.
  - Luz = 1 render target `DXGI_FORMAT_R16G16B16A16_FLOAT` del tamaño de `SceneSize::Current()`: si el PS
    actual no se fotografió y van menos de 8 PS, fotografiar los buffers del PS.
  - Fotografía de una etapa: slots 0-13 de constant buffers con `VSGetConstantBuffers1`/`PSGetConstantBuffers1`
    (`QueryInterface` a `ID3D11DeviceContext1`; si falla, `*GetConstantBuffers` con offset 0 y el buffer
    entero) y slots 0-15 de SRV que sean buffers (`D3D11_SRV_DIMENSION_BUFFER`/`BUFFEREX`). Por cada uno:
    rango en bytes (CB: `first*16 .. (first+num)*16`; SRV: desde 0), tope 65536 bytes; buffer staging
    `D3D11_USAGE_STAGING` + `CPU_ACCESS_READ` de ese tamaño creado con el device del contexto;
    `CopySubresourceRegion` con `D3D11_BOX` en bytes, grabado en el MISMO contexto del draw (puede ser diferido).
    Guardar etapa, tipo (`cb`/`srv`), slot, offset, bytes, puntero del shader y el staging.
- Cierre: el armado dura 1 cuadro (de un `Tick` al siguiente). 3 cuadros después, en `Tick` (hilo del
  contexto inmediato): `Map(D3D11_MAP_READ)` de cada staging en el contexto inmediato, `FindCameraPatterns` con
  tolerancia 1e-3, una línea de log por buffer con hits:
  `hunt: vs cb slot 2 offset 4096 bytes 512 shader 0x...: viewProjectionLinear@16(T) projectionScale@40`
  y al final `hunt: done, N buffers from X VS and Y PS, M with camera patterns`. Liberar todo, desarmar.
  Si un `Map` falla, loguearlo y seguir.

## 3. Arnés

`tools/acu-upscale-test.ps1 -Hunt`: con el juego en partida (respetar `-NoRestart` como los otros modos), crear
`ACUUpscale-hunt.txt` en la carpeta de plugins, esperar hasta 30 s la línea `hunt: done` en `ACUUpscale.log` e
imprimir las líneas `hunt:` nuevas.

## Aceptación

- `pwsh -File tools\build-upscale.ps1` termina con `OK ...ACUUpscale.dll` y todas las pruebas en OK
  (`/W4 /WX`, sin warnings).
- Nada de `git add`/`commit`. Sin comentarios de documentación; solo una línea cuando el porqué no es obvio.
  Funciones cortas, nombre que dice lo que hacen, sin anidamiento profundo (ver `CameraJitter.cpp`).
- La prueba en el juego la corre el orquestador.
