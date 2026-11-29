# FSR 4.1 + frame generation + NR antes de escalar en AC Unity

Objetivo: que Unity (DX11, sin escalador propio) entregue a OptiScaler lo que pide un
escalador temporal. Con eso OptiScaler (fork OpenNR-OptiScaler, GPL-3.0) pone FSR 4.1
(INT8 en la RX 7800 XT), frame generation y el filtro neural antes de escalar
(`[DlssNr] RunBeforeSR=true`). No se reimplementa ni FSR ni la red.

Medido el 2026-11-29 con OpenNR (ruta ReShade) a 2560x1440: sin filtro ~43 fps; con
filtro 7 fps (Scale 1) y 13 fps (Scale 0.5). Ajuste de dos puntos: ~36 ms fijos +
~21 ms por megapíxel. El filtro antes de escalar solo abarata la parte por píxel.

## Lo que pide un escalador temporal

| Entrada | Estado (sonda, 2026-11-29) |
|---|---|
| Color de la escena antes de la UI | id 5 (RGBA8) tras la pasada 165, ya con tonemap; o 1004 (RGBA16F) antes del tonemap |
| Profundidad | 291 (D32S8, MSAA 4x) y 724 (R32F lineal, 1x). 291 se borra a 0 aunque la matriz es de Z estándar: confirmar el sentido leyendo el buffer |
| Vectores de movimiento | no hay con MSAA. Los R16G16F (985/986) que vio OpenNR son el desenfoque del AO. Hay que generarlos (cámara: profundidad + VP actual y anterior) o ver si otro modo de AA los crea |
| Desplazamiento de cámara subpíxel | no hay (proyección con m20 = m21 = 0). La VP viaja transpuesta en un constant buffer de 272 bytes, offset 16, uno por contexto diferido: se puede desplazar en `Unmap`. La proyección sola no aparece en ningún buffer |
| Escena a menor resolución, UI a resolución nativa | todo se dibuja a 2560x1440. La UI va en su propia capa (1045), así que se puede separar |

### Cuadro capturado (AA=3, `docs/captures/ACUUpscale-capture-20261129-164017.*`)

25 contextos (24 diferidos), 187 pasadas, 1286 subidas de constant buffers. Ids de recurso de la captura:

1. G-buffer MSAA 4x en los contextos diferidos 4, 5 y 8: 290 (RGBA8 sRGB), 360 (RGBA8), 361 (sRGB),
   362 (RGBA8), 363 (R11G11B10F), profundidad 291. Dibuja con `Draw*Indirect`, que la sonda no
   engancha: esas pasadas salen con 0 draws.
2. Sombras en un atlas de 8192² (473), contextos 11, 13, 14 y 15.
3. Profundidad lineal: 944/386 (R32F 4x) → 724 y 981 (R32F 1x).
4. AO: 982 (640x360) → 984 (R8) → 985/986 (R16G16F, desenfoque con profundidad) → 987 (R8 nativo).
5. Luz diferida en 367 (RGBA16F 4x) + 988; exposición 993 → 994 (1x1); niebla y transparentes otra vez en 367.
6. Resolve del MSAA: 367 → 998 (R11G11B10F) y 997 → 1004 (RGBA16F 1x).
7. Bloom de 1280x720 a 320x180, combinado en 1004.
8. Tonemap → 5 (pasada 163); 164 → 1021; 165 vuelve a 5 con la profundidad 724.
9. 1024-1026 (640x360) desenfocados desde 5; un render aparte de 256x256 (1027).
10. UI: capa 1045 (RGBA8 MSAA 2x, borrada a transparente) con profundidad 1046, pasadas 178-184,
    compuesta sobre 5 en la 185.
11. 5 → back buffer (186). Después ReShade y el texto de ACUFixes en `Present`.

AA del juego: 0-4 (`GFXSettings.ACU.xml`, `ACU.ini AntiAliasingMode`); 3 = MSAA 4x (todo el G-buffer
con 4 muestras). En un motor diferido el MSAA 4x se lleva buena parte del cuadro: FSR 4 en modo AA
nativo puede reemplazarlo aunque no se baje la resolución.

El ACU.exe en disco está cifrado por el DRM (no hay cadenas): todo el análisis es en
tiempo de ejecución, desde un plugin de ACUFixes.

## Fases

1. **Sonda de cuadro** (`plugins/ACUUpscale`, contrato en `docs/contract-upscale-probe.md`):
   registra un cuadro completo de llamadas D3D11 (pasadas, render targets, copias,
   subidas de constant buffers) y busca las matrices de cámara dentro de los constant
   buffers. Responde: dónde termina la escena, dónde empieza la UI, si la proyección
   viaja en un constant buffer que se pueda alterar.
2. **Modos de AA**: medir fps y capturar con AA 0, 1 y 4 (juego cerrado para editar). Saber si
   el cuadro pasa a 1 muestra y si algún modo crea vectores de movimiento.
3. **Prueba de desplazamiento**: mover la VP del constant buffer de 272 bytes varios píxeles en
   `Unmap` y ver si la imagen se mueve. *Resultado*: no se mueve (esa VP no es la que usa el
   G-buffer; buscarla en todos los CB bajó de 63 a 17 fps). Lo que sí funciona es correr el
   origen del viewport en las pasadas de escena: no depende de cómo empaqueta las matrices y
   cubre los `Draw*Indirect`. Solo en contextos diferidos (G-buffer, ctx17): todas las pasadas
   del contexto inmediato con el depth de escena son composiciones a pantalla completa y, si se
   corren, la imagen se desplaza el doble. La capa de UI tiene su propio depth 2x MSAA y no se
   toca. Medido con `tools/img-shift.py --bands` (ancho de la franja que deja el corrimiento).
4. **Prueba de resolución interna**: escena a menor tamaño con la UI nativa (ruta
   "stretching" del motor, o redirigir la capa 1045 a un target nativo en D3D11).
5. **Decisión**: si 1-4 salen, se conecta a OptiScaler (el plugin le entrega las entradas
   como si el juego usara un escalador) y se mide FSR 4.1, frame generation y NR antes
   de escalar. Si alguna falla sin alternativa, se para y se documenta.

## Restricciones

- No convive con DXVK (el escalador necesita D3D11 nativo con puente a D3D12).
- OptiScaler y ReShade quieren ser `dxgi.dll`: OptiScaler carga ReShade como `ReShade64.dll`.
- No romper ACUHardcore ni el bloqueo de DxDiag (`version.dll` = cargador de ACUFixes).
- Los pesos de DLSS-NR-on-AMD vienen de DLLs filtradas de NVIDIA y su licencia es
  NOASSERTION: solo uso personal, no se redistribuyen.
- Verificación siempre en el juego real; los cambios de ACU.ini y GFXSettings.ACU.xml solo con el juego cerrado.
