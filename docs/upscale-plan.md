# FSR 4.1 + frame generation + NR antes de escalar en AC Unity

Objetivo: que Unity (DX11, sin escalador propio) entregue a OptiScaler lo que pide un
escalador temporal. Con eso OptiScaler (fork OpenNR-OptiScaler, GPL-3.0) pone FSR 4.1
(INT8 en la RX 7800 XT), frame generation y el filtro neural antes de escalar
(`[DlssNr] RunBeforeSR=true`). No se reimplementa ni FSR ni la red.

Medido el 2026-11-29 con OpenNR (ruta ReShade) a 2560x1440: sin filtro ~43 fps; con
filtro 7 fps (Scale 1) y 13 fps (Scale 0.5). Ajuste de dos puntos: ~36 ms fijos +
~21 ms por megapíxel. El filtro antes de escalar solo abarata la parte por píxel.

## Lo que pide un escalador temporal

| Entrada | Estado |
|---|---|
| Color de la escena antes de la UI | sin localizar |
| Profundidad | existe: 2560x1440, formato 19 (D32S8), visto por OpenNR |
| Vectores de movimiento | existe un buffer 2560x1440 formato 34 (R16G16_FLOAT); falta saber si incluye la cámara |
| Desplazamiento de cámara subpíxel | sin localizar; pista: `RenderValuesHolder::matProjection` (0x14521AAA8 + 0x320) y el TXAA del motor |
| Escena a menor resolución, UI a resolución nativa | sin localizar; pista: `viewportSizeBeforeStretching` (el motor de consola escalaba de 900p) |

El ACU.exe en disco está cifrado por el DRM (no hay cadenas): todo el análisis es en
tiempo de ejecución, desde un plugin de ACUFixes.

## Fases

1. **Sonda de cuadro** (`plugins/ACUUpscale`, contrato en `docs/contract-upscale-probe.md`):
   registra un cuadro completo de llamadas D3D11 (pasadas, render targets, copias,
   subidas de constant buffers) y busca las matrices de cámara dentro de los constant
   buffers. Responde: dónde termina la escena, dónde empieza la UI, si la proyección
   viaja en un constant buffer que se pueda alterar.
2. **Prueba de desplazamiento**: mover la proyección varios píxeles y ver si la imagen se
   mueve (en el constant buffer o en el motor).
3. **Prueba de resolución interna**: escena a menor tamaño con la UI nativa (ruta
   "stretching" del motor, o redirigir la UI a un target nativo en D3D11).
4. **Decisión**: si 1-3 salen, se conecta a OptiScaler (el plugin le entrega las entradas
   como si el juego usara un escalador) y se mide FSR 4.1, frame generation y NR antes
   de escalar. Si alguna falla sin alternativa, se para y se documenta.

## Restricciones

- No convive con DXVK (el escalador necesita D3D11 nativo con puente a D3D12).
- OptiScaler y ReShade quieren ser `dxgi.dll`: OptiScaler carga ReShade como `ReShade64.dll`.
- No romper ACUHardcore ni el bloqueo de DxDiag (`version.dll` = cargador de ACUFixes).
- Los pesos de DLSS-NR-on-AMD vienen de DLLs filtradas de NVIDIA y su licencia es
  NOASSERTION: solo uso personal, no se redistribuyen.
- Verificación siempre en el juego real; los cambios de ACU.ini y GFXSettings.ACU.xml solo con el juego cerrado.
