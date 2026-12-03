# Contrato: acumulador temporal de la edición NR (`nr_tmp`)

## Por qué

Con `nr_reuse=3` el puente aplica la edición de un trabajo de red (`netOut − netIn`) durante varios cuadros y luego la
reemplaza de golpe por la del trabajo siguiente. Ese salto es la vibración que ve el usuario (métrica `added` de
`tools/nr/nr_seq_metrics.py`: 1.73 en el cuadro del cambio frente a ~0.14 en los demás). Además los vectores de
movimiento del juego son solo de cámara: sobre Arno, que se mueve con la cámara, la edición queda en el lugar
equivocado (fantasma).

Arreglo, validado offline sobre la secuencia real `nr-seq/20261203-111650` (34 cuadros): mezclar cada edición nueva
con la anterior reproyectada, con pesos que caen donde la entrada misma no reproyecta. Resultado de la emulación
(`ema33s`): added 0.673 → 0.167, fase del cambio 1.732 → 0.261, ghost 0.69 → 0.49.

## Fórmula (por píxel, a resolución de render W×H)

- `c` = color pre-NR del cuadro actual (lo que hoy lee `apply_delta.comp` con `imageLoad(colour, p)`).
- `f` = edición fresca de hoy: `pc.strength * w * edit` como la calcula hoy `apply_delta.comp`; **0** si `luv` cae
  fuera de [0,1].
- `keep` = perilla `temporal` (peso del historial), 0..0.9.
- Si no hay historial válido: `E = (1 − keep) * f` (la edición entra gradual tras un corte o al arrancar; agregado
  por el orquestador tras medir un salto de 7.67 en el primer cuadro con edición).
- Si hay historial:
  - `q = uv + texture(motion, uv).rg * motionScale + histJitterDelta`, con
    `histJitterDelta = (prevJitter − frameJitter) / (W, H)` (mismo signo que el `jitterDelta` actual del apply).
  - Si `q` cae fuera de [0,1]: `E = f`.
  - Si no: `cp = texture(prevColour, q).rgb`, `Ep = texture(editPrev, q).rgb` (bilineal, el `linearSampler`),
    `d = (|c.r−cp.r| + |c.g−cp.g| + |c.b−cp.b|) / 3 * 255`,
    `h = 1 − smoothstep(8, 24, d)`, `k = 1 − smoothstep(24, 64, d)`,
    `E = h * (keep * Ep + (1 − keep) * f) + (1 − h) * k * f`.
- Escribe `editNext[p] = E`, `prevColourNext[p] = c` (el color **pre-NR**) y `colour[p] = clamp(c + E, 0, 1)`.

Con `keep == 0` el shader sigue el camino de hoy **exacto**: sale sin escribir si `luv` está fuera, y si no
`colour = clamp(c + f, 0, 1)`. Nada de historial.

## Archivos y cambios

### `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h`
- Agregar al **final** de `AcuNrFrame`: `float temporal; /* edit accumulator history weight: 0 off (previous behaviour), up to 0.9 */`.

### `plugins/ACUUpscale/nr_bridge/apply_delta.comp` (un solo shader, sin pase nuevo)
- Bindings nuevos en **set 1**: 0 `sampler2D editPrev`, 1 `rgba16f image2D editNext`, 2 `sampler2D prevColour`,
  3 `rgba8 image2D prevColourNext`, 4 `sampler2D motion`.
- Push constants: agregar al final de `Push` `vec2 motionScale; vec2 histJitterDelta; float keep; uint hasHistory;`
  (cuidar alineación std430 de push constants: vec2 en múltiplos de 8).
- Lógica según la fórmula. Mantener `historyWeight` como está.

### `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp`
- `ApplyPush` agrega `float motionScaleX, motionScaleY, histJitterU, histJitterV, keep; uint32_t hasHistory;` en el
  mismo orden y alineación que el shader.
- `float frame_temporal(const AcuNrFrame*)`: lee `temporal` solo si `frame->size >= offsetof(AcuNrFrame, temporal) + sizeof(float)`;
  si no, 0. Limita a [0, 0.9].
- `AcuNr` agrega: `nrvk::Context::Image editHist[2]` (RGBA16F, W×H), `prevColour[2]` (RGBA8 UNORM, W×H),
  `VkDescriptorSetLayout histSetLayout`, `VkDescriptorSet histSet[2]`, `int histIdx = 0`, `bool histValid = false`,
  `float prevJitterX = 0, prevJitterY = 0`.
- Imágenes: crearlas en `build_async` junto a las demás con `nr->ctx.image(nr->width, nr->height, fmt, true, false, true)`
  + `ctx.transition(img, VK_IMAGE_LAYOUT_GENERAL)` (mismo patrón que las de red). Verificar el formato RGBA16F con
  `check_net_format` o equivalente (sampled + storage + filtro lineal).
- `build_apply_pipeline`: layout de pipeline con **2** set layouts (set 0 el actual, set 1 `histSetLayout` con los 5
  bindings de arriba).
- `histSet[i]` lee el índice `i` y escribe el `1 − i`: editPrev = `editHist[i]`, editNext = `editHist[1−i]`,
  prevColour = `prevColour[i]`, prevColourNext = `prevColour[1−i]`, motion = `motionView`. Se escriben una vez en
  `build_desc_sets`.
- `build_desc_sets`: subir el pool (hoy maxSets 16, 32 storage, 48 sampler; quedan 13 sets usados) a lo que haga
  falta con margen, p. ej. maxSets 24, storage 48, sampler 64.
- `record_apply`: liga set 0 como hoy y set 1 = `histSet[histIdx]`; push con `motionScale` del frame,
  `histJitter = (prevJitter − frame->jitter) / (W, H)`, `keep = frame_temporal(frame)`,
  `hasHistory = histValid ? 1 : 0`.
- Contabilidad en `acu_nr_run`:
  - Si se graba el apply y `keep > 0`: después de grabarlo `histIdx = 1 − histIdx`, `histValid = true`,
    `prevJitter = frame->jitter`.
  - Si no se graba el apply (`applied == −1`, incluye `reset`) o `keep == 0`: `histValid = false`.
- `release_gpu`: destruir `histSetLayout` y las 4 imágenes nuevas (seguir el patrón de las demás).

### `tools/nr/build_nr_bridge.py`
- Sin cambios de shader nuevo (el apply sigue en `apply_delta.comp`). Solo si hace falta algo para set 1.

### Plugin `plugins/ACUUpscale/src/` (espejo exacto de `neuralReject` / `nr_rej=`)
- `FsrBridge.h`: `float neuralTemporal = 0.67f;` junto a `neuralReject`.
- `FsrBridge.cpp`: `nrFrame.temporal = frame.neuralTemporal;`.
- `UpscalePass.cpp`: campo `neuralTemporal` en Options (default 0.67), `frame.neuralTemporal = options.neuralTemporal`,
  `FloatOption(words, "nr_tmp=", 0.0f, 0.9f, 0.67f)`, en `Describe` (" nr-temporal X" cuando `neural`), en la
  detección de cambios, en `IsMenuWord` (`nr_tmp=`), en `MenuChoice`, en `WriteControlFile` (" nr_tmp=") y un
  `DrawHeldSlider("Estabilidad temporal NR", temporal, options.neuralTemporal, 0.0f, 0.9f)` debajo del de rechazo,
  sumado a la condición que llama a `WriteControlFile`.

### Arnés `tools/nr/nr_bridge_test.cpp`
- `RunFrame` recibe `float temporal` y lo pone en `f.temporal`.
- Modo estático: pasa 0 (comportamiento de hoy).
- Modo `--seq`: clave nueva `temporal=` (float 0..0.9, una sola vez, como `reject=`), default 0.

## Criterios de aceptación

1. `py tools/nr/build_nr_bridge.py --test` compila el puente (exports intactos) y el arnés.
2. `pwsh -NoProfile -File tools/build-upscale.ps1` compila el plugin y pasan sus pruebas.
3. (Lo corre el orquestador) La secuencia `20261203-111650` con `temporal=0` reproduce la corrida de hoy y con
   `temporal=0.67` da added ≈ 0.17 y fase del cambio ≈ 0.26 (`nr_seq_metrics.py --count 34`).

## Prohibido

- No cambiar el comportamiento con `temporal = 0` ni el orden de campos existentes de `AcuNrFrame`.
- No commitear, no tocar pesos de red ni archivos fuera de los listados.
- Sin comentarios de documentación; solo una línea cuando el porqué no sea obvio.
