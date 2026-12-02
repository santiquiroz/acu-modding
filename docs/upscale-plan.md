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
   *Pero rompe la iluminación* (2026-11-29, `tools/acu-upscale-test.ps1 -Jitter`): un jitter fijo de
   0.4/0.3 px, sin FSR, ya quema la imagen y deja manchas negras en superficies al sol (parece acné de
   sombra: la luz diferida reconstruye la posición desde el depth como si no hubiera jitter). Pasa igual
   si solo se corre la pasada del G-buffer (5 targets: 29 28 29 28 26). Para que sirva, el jitter tiene
   que ir en la proyección que usan los shaders, y esa matriz no apareció. **FSR corre sin jitter**:
   antialiasa con los vectores de movimiento, sin información subpíxel extra. El jitter queda como
   opción experimental (`jitter` en `ACUUpscale-fsr.txt`).
4. **Prueba de resolución interna**: escena a menor tamaño con la UI nativa (ruta
   "stretching" del motor, o redirigir la capa 1045 a un target nativo en D3D11).
5. **Decisión**: si 1-4 salen, se conecta a OptiScaler (el plugin le entrega las entradas
   como si el juego usara un escalador) y se mide FSR 4.1, frame generation y NR antes
   de escalar. Si alguna falla sin alternativa, se para y se documenta.

## Resultado: FSR 4.1 como AA nativo (2026-11-29)

`plugins/ACUUpscale` lo hace sin OptiScaler: puente D3D11 → D3D12 con texturas compartidas y el proveedor
FSR 4.1.2 del cargador de FidelityFX. Entradas: color 5 antes de la UI (al borrar la capa de UI 1045),
depth de escena (invertido, cleared a 0), vectores de movimiento de cámara calculados por compute
(VP actual → anterior, column-major) y jitter 0. Se activa con Insert → ACUUpscale o con
`ACUUpscale-fsr.txt`. Pide `AntiAliasingMode=0` (con MSAA el depth tiene 4 muestras y el plugin avisa).

Medido con el volcado de cuadro (`ACUUpscale-dumpframe.txt` → `tools/fsr-frame-dump.py`, entrada y
salida del mismo cuadro más un paneo de cámara con el mouse):

| Qué | Resultado |
|---|---|
| Vectores de movimiento | paneo real 9 px, vector medio 8.6-9.1 px; error de reproyección 17.4 → 5.7 (sin → con vectores) |
| Color | salida contra entrada 4 de 255 de diferencia media, sin sesgo. El flag `FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB` la sube a 15 y oscurece: apagado (`srgbflag` lo prende) |
| Alfa | FSR escribe en el alfa algo parecido a la luma; el juego deja 0. Se devuelve solo el RGB de FSR con el alfa original (compute de mezcla) |
| Nitidez | sin afilado la imagen queda blanda en movimiento; `sharp=0.5` (por defecto) recupera el detalle |
| FPS (AA=0, tejado) | ~55 con FSR contra ~69 sin FSR (~3.7 ms); MSAA 4x del juego (AA=3) da ~43 |
| Cámara | la VP leída al grabar la escena y al evaluar coinciden en 600 de 600 cuadros; jitter ejecutado sin retraso |

Trampas encontradas: una ventana sin bordes más grande que la resolución del juego (2576x1479 con
escena a 2560x1440) hacía que nada coincidiera con el swapchain; el tamaño de escena sale ahora del
target HDR que se dibuja con depth (`SceneSize`).

Jitter real, frame generation y resolución interna (fase 4): ver abajo.

## Jitter real: dónde leen la cámara los shaders (fase 3)

El jitter por viewport mueve también pasadas que no son de la cámara y rompe la luz diferida. `MatrixHunt`
(`ACUUpscale-hunt.txt`, `acu-upscale-test.ps1 -Hunt`) fotografía los constant buffers del VS del G-buffer y
del PS de la luz. Resultado (matrices guardadas por filas, `clip = M · v`):

| CB | Slot | Contenido |
|---|---|---|
| 608 bytes | 2 (VS y PS) | cámara del cuadro: P con Z invertido en el float 40, VP en 56, VP relativa a la cámara en 72, invP en 92, invVP en 108; además posición, view, invView y tamaño de pantalla |
| 208 bytes | 4 (VS y PS) | VP en el float 0, world (identidad) en 16 |
| 128 bytes | 12 (PS de la luz) | mundo → píxel (1280·VP + desplazamiento) |

Las filas 0, 1 y 3 de esa VP son las de la VP del motor (`RenderValuesHolder`); la fila 2 es
`ε·fila3 + (0, 0, 0, near)`: Z invertido con near 0.1, mientras el motor guarda P estándar. Por eso la sonda
de cuadro no encontraba la VP de render. El jitter va en esas matrices (`docs/contract-cb-jitter.md`):
`fila0 += jx·fila3`, `fila1 += jy·fila3` en P y en las VP, y la corrección inversa en invP e invVP, para que la
reconstrucción de posición de la luz quede alineada con el G-buffer.

## Frame generation

FSR frame generation (FidelityFX) es solo D3D12/Vulkan y trabaja reemplazando el swapchain. En ACU se hace
sin interceptar la creación del swapchain del juego (`docs/contract-framegen.md`):
- S1 (`RealSwapchain`): el `Present` que llama ACUFixes es el del proxy de ReShade; el swapchain real de
  `System32\dxgi.dll` está dentro del proxy (2560x1440, formato 28, efecto DISCARD, 1 buffer, ventana). Se
  engancha su `Present`: ahí el back buffer ya tiene escena, UI, efectos de ReShade y overlay de ACUFixes.
- S2 (`FramePresenter`, token `present12`): una ventana hija del juego, deshabilitada para que el mouse pase al
  padre, recibe un swapchain D3D12 de la fábrica de System32 (ReShade no lo envuelve). Cada Present copia el back
  buffer a una textura compartida y lo presenta ahí; el juego no presenta. Medido: FSR on 51 fps, FSR on +
  present12 43 fps.
- S3-S4 (tokens `framegen`, `hudless`): el swapchain pasa a ser el de frame generation de FidelityFX sobre el
  device D3D12 de `FsrBridge`, donde ya están depth, vectores y la escena escalada sin UI. En cada Present,
  si FSR evaluó un cuadro nuevo, `Prepare` (V2) va en la misma lista que la copia al back buffer y después
  `Configure` habilita la generación de ese cuadro (con `HUDLessColor` = salida de FSR si se pidió `hudless`).
  Medido (2560x1440 nativo, proveedor FG 3.1.6, Prepare en 600 de 600 cuadros): el juego baja de 47 a 40 fps
  y el swapchain presenta 80 por segundo (`PresentCount` de DXGI, 2,0x). El monitor del juego va a 75 Hz,
  así que lo visible topa en 75. Imagen y UI correctas, sin basura en los bordes de la UI con `hudless`.

Costo por etapa en la misma escena: FSR off 69 fps, FSR on 51-53, + presentador 47, + frame generation 40
(80 presentados). El presentador cuesta la copia y el Present extra en el hilo del juego (~8 ms de copy+present,
~12 con frame generation).

Alternativa sin código: AFMF 2 del driver de AMD (Adrenalin → Juegos → ACU → AMD Fluid Motion Frames);
necesita ~60 fps de base.

## Resolución interna (fase 4)

La resolución la manda `<RESOLUTION Width= Height=>` de `GFXSettings.ACU.xml` (tiene que ser un modo de su
lista, p. ej. 1760x990) y solo se respeta con `ACU.ini` `WindowMode=1`; con `Stretching=1` el motor dibuja la
escena y la UI a esa resolución y el swapchain sigue en 2560x1440. El motor lo presenta mal (franja central
aplastada, resto negro): es el bug conocido del modo sin bordes con 3 monitores, que dibuja como 48:9 en el tercio
central. `docs/contract-internal-resolution.md`:
- FSR escala de la escena (R) al swapchain (D) cuando R < D (`UpscaleMath::NeedsComposite`); la fase Halton
  usa `JitterPhaseCount(R, D)`.
- `UpscaleComposite`: al bindear el back buffer (pasada 186) copia la textura 5, que ya tiene la UI. En el `Tick`
  del plugin, que ACUFixes corre antes de dibujar ImGui, un compute a D escribe la salida de FSR donde 5 no cambió
  y la UI escalada donde la pasada 185 la cambió (máscara por diferencia contra la copia previa a la UI, ganancia
  64), y lo copia al back buffer. ImGui, ReShade, el presentador y frame generation trabajan encima.

Medido a 1760x990 → 2560x1440 (mismo tejado): FSR on 61 fps (51-53 a nativa); FSR + frame generation hudless
47 fps de juego y 91-94 presentados (40 → 80 a nativa). Escena casi igual a FSR nativo y texto de UI limpio.
Sin FSR, en ese modo se ve la franja del motor: hay que volver a `WindowMode=0` y 2560x1440.

Mouse en menús: funciona. El motor dibuja la franja (viewport de la pasada 186 = 853,0,853x1440), pero ubica el
cursor con `displayWithoutLetterBox` = 2560x1440, así que su cursor y sus clics coinciden con la imagen a pantalla
completa que escribe `UpscaleComposite`. Medido el 2026-12-02 con `MouseProbe` (`ACUUpscale-mouseprobe.txt`): el
cursor del juego se dibuja donde está el de Windows en (256,720) y (2304,720), y un clic en "Play Together", fuera de
la franja, lo selecciona. En este menú el hover no resalta; el clic sí.

## Restricciones

- No convive con DXVK (el escalador necesita D3D11 nativo con puente a D3D12).
- OptiScaler y ReShade quieren ser `dxgi.dll`: OptiScaler carga ReShade como `ReShade64.dll`.
- No romper ACUHardcore ni el bloqueo de DxDiag (`version.dll` = cargador de ACUFixes).
- Los pesos de DLSS-NR-on-AMD vienen de DLLs filtradas de NVIDIA y su licencia es
  NOASSERTION: solo uso personal, no se redistribuyen.
- Verificación siempre en el juego real; los cambios de ACU.ini y GFXSettings.ACU.xml solo con el juego cerrado.
