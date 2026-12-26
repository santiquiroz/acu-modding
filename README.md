# acu-modding

Mods e investigación para Assassin's Creed Unity en PC: escalado temporal FSR 4.1, frame generation, un filtro neural en AMD y un plugin de dificultad.

![Tejado de Notre-Dame con FSR 4.1, frame generation y filtro neural](docs/images/hero-tejado-notre-dame.jpg)

*English: Assassin's Creed Unity (DX11) mods and research. ACUUpscale, an ACUFixes plugin, adds FSR 4.1 temporal upscaling with camera jitter injected through the camera constant buffers, FidelityFX frame generation, and a DLSS-NR neural filter that runs on AMD RDNA3 through Vulkan before the upscale. ACUHardcore adds difficulty tweaks and fixes the AMD start-up crash and borderless window. This README is in Spanish; `docs/` holds the plans, implementation contracts and measurements. Source only: build instructions below; no binaries and no network weights are distributed (see Licencias).*

## Qué incluye

- [ACUUpscale](plugins/ACUUpscale) (plugin de ACUFixes): FSR 4.1 como AA nativo y como escalador desde resolución interna (1760x990 a 2560x1440); jitter subpíxel inyectado en los constant buffers de la cámara; frame generation de FidelityFX (`framegen hudless`); filtro neural DLSS-NR antes de FSR, corriendo en AMD RDNA3 por Vulkan en una cola de cómputo asíncrona, con red destilada opcional (`nr_small`), rechazo de historial (`nr_rej`) y estabilidad temporal (`nr_tmp`); reinicio del historial en cortes de cámara; menú, pantallas de carga y videos Bink a pantalla completa en el modo sin bordes (`StripViewport`).
- [ACUHardcore](plugins/ACUHardcore) (plugin de ACUFixes): ajustes de dificultad (equipo, vida, percepción), arreglo del crash de `amdxc64.dll` al arrancar (consulta DxDiag) y ventana sin bordes.
- Preset de ReShade `ACU-Fotorrealista` (TurboGI, MXAO, SOLARIS, Clarity, Sharpen) en [`reshade-presets/`](reshade-presets/).
- Herramientas de prueba: arnés que lanza el juego solo con la PC inactiva, escenas por archivo de control (posición, hora, clima), capturas WGC y medición de fps ([`tools/`](tools/)).

## Capturas

Juego a 1760x990 escalado a 2560x1440 con FSR 4.1, frame generation y filtro neural, RX 7800 XT. El nombre del jugador está pixelado.

| | |
|---|---|
| ![Nave de Notre-Dame, de día](docs/images/nave-notre-dame-dia.jpg)<br>Nave de Notre-Dame, de día | ![Tejados de noche con lluvia](docs/images/tejado-noche-lluvia.jpg)<br>Tejados de noche con lluvia |
| ![La Bastilla de noche](docs/images/bastilla-noche.jpg)<br>La Bastilla de noche | ![La Bastilla de día](docs/images/bastilla-dia.jpg)<br>La Bastilla de día |

![Antes y después de StripViewport en videos y menús](docs/images/videos-antes-despues.jpg)
Antes, el modo sin bordes con tres monitores dibuja el menú y los videos en una franja central (bug 48:9 del juego); después, StripViewport los lleva a pantalla completa.

![ReShade apagado contra el preset ACU-Fotorrealista](docs/images/reshade-apagado-vs-preset.jpg)
ReShade apagado contra el preset ACU-Fotorrealista.

![Filtro neural con la red original contra la red destilada](docs/images/nr-original-vs-destilada.jpg)
Filtro neural con la red original contra la red destilada (`nr_small`).

![Filtro neural caminando entre la multitud, sin rechazo de historial contra con rechazo](docs/images/nr-fantasma-rechazo.jpg)
Caminando entre la multitud con `nr_int=2` (la edición llega más vieja y el efecto se nota más): sin rechazo de historial quedan copias semitransparentes de Arno y de la gente; con `nr_rej=1` desaparecen.

## Cómo funciona

```mermaid
flowchart LR
    A["Escena del juego a resolución interna (jitter por constant buffer)"] --> B["Color, profundidad y vectores de cámara (compute desde la profundidad)"]
    B --> C["Filtro neural DLSS-NR (Vulkan, cola asíncrona, 960x540, edición reproyectada y rechazo de historial)"]
    C --> D["FSR 4.1 (D3D12, texturas compartidas con D3D11)"]
    D --> E["Composición de la UI del juego (máscara)"]
    E --> F["Frame generation FidelityFX"]
    F --> G["Swapchain 2560x1440"]
```

Documentación de detalle:
- [docs/upscale-plan.md](docs/upscale-plan.md): plan y hallazgos de ACUUpscale.
- [docs/nr-distill-plan.md](docs/nr-distill-plan.md): destilación de la red pequeña (`nr_small`).
- [docs/RE-MAP-hardcore.md](docs/RE-MAP-hardcore.md): ingeniería inversa para ACUHardcore y detalles de compilación de CommonLibACU.
- [`docs/contract-*.md`](docs/): contratos de cada cambio, escritos antes de implementarlo.
- [docs/notas-tecnicas.md](docs/notas-tecnicas.md): bitácora y detalle operativo.

## Rendimiento

RX 7800 XT, salida 2560x1440, fps de juego (con frame generation se presenta el doble). A resolución nativa, FSR como antialiasing:

| Mismo tejado, 1440p | FPS del juego | Presentados |
|---|---|---|
| FSR off | ~69 | ~69 |
| FSR on | ~51-53 | igual |
| FSR on + `present12` | ~47 | igual |
| FSR on + `framegen hudless` | ~40 | ~80 |

Con resolución interna escalada a 2560x1440 (medido 2026-11-30):

| Resolución interna | FSR + framegen | + NR cada 2 | + NR cada 3 |
|---|---|---|---|
| 1280x720 | 52-54 | 43-45 | 45 |
| 1760x990 | 48 | 39 | 42.5 |

El rechazo de historial no cuesta fps: a 1760x990, en el mismo punto y alternando cuatro rondas, la mediana fue 42.2 con `nr_rej=1` y 41.8 con `nr_rej=0` (47.4 sin NR, 69.7 sin FSR; 2026-12-02). La red destilada (`nr_small`) da 44.6 fps contra 42.1 con la original: 13.0 contra unos 21 ms de GPU por job (2026-12-03).

Cargas (2026-12-03): Continuar lee 1.74 GB en ~7 s, con un hilo de CPU al 100 % y el disco muy por debajo de su techo, y pasan otros ~10 s sin lecturas hasta tener el control. Un teleport por París trae 160-650 MB, el 90 % en 6-8 s, sin cortar el juego. Detalle en [Cargas y streaming](docs/notas-tecnicas.md#cargas-y-streaming-2026-12-03).

El resto de las mediciones (AA nativo contra MSAA 4x, ReShade por escena y DXVK) está en [docs/notas-tecnicas.md](docs/notas-tecnicas.md).

## Requisitos y compilación

- Juego: Assassin's Creed Unity 1.5.0 (Ubisoft Connect, DX11), con Anti-Aliasing desactivado (`AntiAliasingMode=0`) para ACUUpscale.
- Windows con PowerShell 7 (`pwsh`) y ACUFixes 0.9.3 como cargador de plugins.
- GPU usada: AMD Radeon RX 7800 XT (el filtro neural requiere Vulkan en RDNA3).
- Herramientas: Git, PowerShell 7, Visual Studio BuildTools 2026 (toolset `v145`), WinLibs MinGW (UCRT) y Python 3.12. Dependencias externas que no vienen en el repo: ACUFixes (HEAD y el tag `v0.9.3`), DLSSNR-RDNA3, Vulkan-Headers, glslang y las DLL firmadas de FidelityFX SDK v2.3.0.
- Guía completa desde un Windows nuevo, con versiones y comandos: [docs/compilar.md](docs/compilar.md). Desde un clon limpio, todo compila en unos 2.5 minutos.

Comandos de compilación desde la raíz del repo:

```powershell
pwsh -File tools\build-acufixes-libs.ps1
pwsh -File tools\build-hardcore.ps1 [-Deploy]
pwsh -File tools\build-upscale.ps1 [-Deploy]
%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe -I tools\nr\build_nr_bridge.py [--test]
%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe -I tools\nr\install_nr.py --weights <archivo>
```

No se publican binarios compilados ni se incluyen los pesos de la red neural (`install_nr.py --weights <archivo>` instala la red en `%LOCALAPPDATA%\acu-modding\nr\inst`). Para los detalles de instalación local y los pasos para desinstalar, ver [docs/notas-tecnicas.md](docs/notas-tecnicas.md).

## Opciones de ACUUpscale

El menú de ACUFixes (`Insert` → `ACUUpscale.dll`) escribe `ACUFixes\plugins\ACUUpscale-fsr.txt` (sin archivo, queda apagado). La configuración que se usa hoy es `on jitter` con resolución interna 1760x990, `WindowMode=1` y `Stretching=1`: sin fotogramas generados ni filtro neural, 72 fps reales en una calle con multitud ([mediciones](docs/notas-tecnicas.md#parones-sin-frame-generation-2026-12-25)). Sin resolución interna el filtro neural se apaga solo; con 1760x990 y `Stretching=1` funciona, pero el menú de pausa llegó a caer a 5-8 fps.

| Opción | Qué hace | Por defecto |
|---|---|---|
| `on` | Activa FSR 4.1 | Activo en la config instalada (apagado si falta el archivo) |
| `sharp=<x>` | Nitidez de FSR 4.1 | `0.5` |
| `jitter` | Desplazamiento subpíxel Halton en los constant buffers de cámara (slots 2 y 4) | Activo en la config instalada |
| `present12` | Presenta desde un swapchain D3D12 propio en una ventana hija | Apagado (implícito con `framegen`) |
| `framegen` | Frame generation de FidelityFX desde el swapchain D3D12 (requiere FSR activo) | Apagado |
| `hudless` | Alimenta frame generation con la escena sin UI, profundidad y vectores de FSR | Apagado |
| `nowarmup` | Apaga el precalentamiento: sin frame generation, el plugin la activa unos 120 cuadros al arrancar y la quita, porque sin eso el juego da parones de ~130 ms | Ausente (precalentamiento activo) |
| `nofgmotion` | Apaga la estimación del movimiento de los personajes para frame generation (sin ella salen dobles) | Ausente (estimación activa) |
| `nr` | Filtro neural DLSS-NR asíncrono en Vulkan (960x540) antes de FSR y frame generation | Apagado |
| `nr_reuse=<N>` | Lanza como mucho un job neural cada N cuadros (`0`/`1` lanza apenas termina el anterior) | `0` |
| `nr_int=<0..2>` | Escala la fuerza del delta del filtro neural | `1` |
| `nr_jit=<x>` | Compensa el jitter al reutilizar el resultado neural (`0` apagado, `-1` invertido) | `1` |
| `nr_rej=<0..4>` | Rechazo de historial por vecindad 3x3 para evitar fantasmas (`0` apagado); también en el menú como "Rechazo de fantasmas NR" | `1` |
| `nr_tmp=<0..0.9>` | Estabilidad temporal: mezcla cada edición neural con la anterior reproyectada, contra la vibración y el fantasma en movimiento (`0` apagado); también en el menú como "Estabilidad temporal NR" | `0.67` |
| `nr_prio=<high\|medium\|low\|realtime\|default>` | Prioridad de las colas Vulkan de la red. `default` (la del driver) da ~5 fps más con la GPU saturada, pero con los fps topados (cinemáticas a 30, vsync) la red se arrastra y deja fantasma | `high` |
| `nr_gpu=<game\|other\|texto>` | GPU que corre la red (`other`: la AMD que no es la del juego con más memoria; `texto`: la primera AMD cuyo nombre la contenga, `_` vale por espacio). Sin coincidencia, la del juego; `other` salta las integradas (hace falta una discreta RDNA 3/4) y el puente rechaza una integrada con error | La del juego |
| `nr_small` | Usa la red destilada pequeña (`%LOCALAPPDATA%\acu-modding\nr\inst\dlssnr-amd\dlssnr-small.bin`) | Apagado (usa la red original) |
| `ui_gain=<x>` | Ganancia de la máscara de UI (`0` aplica FSR a toda la imagen, UI incluida) | `64` |
| `uimask` | Muestra la máscara de UI en gris en vez de la imagen | Apagado |
| `noreverse`, `nomotion`, `srgbflag`, `evalcamera`, `noapply` | Opciones de diagnóstico de FSR | Apagadas |

## Roadmap

Hecho:
- [x] FSR 4.1 como AA nativo.
- [x] Resolución interna con FSR 4.1 y composición de la UI.
- [x] Jitter por constant buffer.
- [x] Frame generation FidelityFX.
- [x] Filtro neural DLSS-NR asíncrono en RDNA3.
- [x] Red destilada `nr_small`.
- [x] Reinicio en cortes de cámara.
- [x] Menú y videos a pantalla completa en modo sin bordes.
- [x] Rechazo de historial del filtro neural, validado en partida caminando y girando la cámara entre la multitud.
- [x] `nr_rej` en el menú (Insert).
- [x] Estabilidad temporal del filtro neural (`nr_tmp`): sobre una secuencia real con la cámara en movimiento, la vibración que agrega el filtro baja 77 % y el fantasma 32 %; validado en el juego (85 % y 30 % sobre una secuencia nueva) a un costo de ~0.3 ms por cuadro ([detalle](docs/notas-tecnicas.md#plugin-acuupscale-fsr-41)).
- [x] Prioridad alta en las colas de la red: con los fps topados, a la prioridad del driver la red iba 40-50 veces más lenta (hallado al portar el filtro a Gears of War 2; `nr_prio`, [detalle](docs/notas-tecnicas.md#plugin-acuupscale-fsr-41)).
- [x] Frame generation sin estela ni personajes dobles: escena sin interfaz con ReShade incluido y movimiento de personajes estimado de la imagen ([detalle](docs/notas-tecnicas.md#estela-detrás-de-arno-y-la-gente-con-frame-generation-2026-12-25)).
- [x] ACUHardcore (dificultad, crash de arranque en AMD, ventana sin bordes).
- [x] Preset ACU-Fotorrealista probado de día, de noche, con lluvia y en interiores.

Próximo:
- [ ] Encontrar la causa de los parones sin frame generation (hoy se evitan con el precalentamiento) y del congelamiento visto una vez durante la carga ([detalle](docs/notas-tecnicas.md#parones-sin-frame-generation-2026-12-25)).
- [ ] Capturar el cuadro siguiente a un corte de cinemática: en la prueba del 2026-12-03 los 5 cortes reales se detectaron y reiniciaron el historial, pero no hubo captura justo después.
- [ ] Publicar binarios: con permiso del autor de ACUFixes o reescribiendo los headers de CommonLibACU que usan los plugins.
- [ ] Guía de compilación probada en una máquina limpia y script de instalación de un paso.
- [ ] Bajar el costo del filtro neural (hoy ~1.4 ms por cuadro más ~4.8 ms de GPU por job) siguiendo la destilación.
- [ ] Probar en RDNA4 (Radeon AI PRO R9700) con la ruta FP8 del port original.
- [ ] DXVK junto con ACUUpscale (hoy no conviven).
- [ ] ACUHardcore: probar en partida el efecto en combate y sigilo.

En pausa:
- [ ] Vectores de movimiento exactos por objeto (personajes, multitudes, ropa); frame generation ya usa una estimación. ACU solo da movimiento de cámara. Medido el 2026-12-02 con Arno caminando y la cámara girando: FSR 4, con y sin frame generation, no deja estelas ni bordes dobles, y los fantasmas del filtro neural los quita `nr_rej`. Reconstruir los vectores por objeto exige seguir las matrices de huesos de cada personaje cuadro a cuadro; se retoma solo si aparece un artefacto concreto.

## Licencias

- Código propio (plugins, puente NR, herramientas, documentación e investigación): MIT, ver [LICENSE](LICENSE).
- `third_party/fidelityfx-sdk-2.3.0`: AMD FidelityFX SDK, MIT (su `LICENSE.txt` va al lado).
- DLSSNR-RDNA3 (mochizuki0323) y dlssnr-pytorch (Mauri de Souza Meneguzzo): MIT. No van en el repo: `tools/nr` los clona y les aplica `tools/nr/*.patch`.
- ACUFixes (NameTaken3125) no publica licencia. No va en el repo (`src/ACUFixes/` se clona aparte); el código de acá solo incluye sus headers. Los plugins compilados enlazan su CommonLibACU, por eso no se publican binarios hasta tener permiso del autor.
- Pesos de la red neural: ni en el repo ni distribuidos; cada quien usa su propio archivo (`tools/nr/install_nr.py --weights`). Lo mismo los pesos destilados de `nr_small`, que salen de esa red.
- Shaders de ReShade: solo van los presets; cada shader con su licencia (NiceGuy CC0, iMMERSE y ZenteonFX según sus repos; `Clarity.fx` de BlueSkyDefender/AstrayFX no publica licencia).

Proyecto independiente, sin relación con Ubisoft, NVIDIA ni AMD. Assassin's Creed es marca de Ubisoft; DLSS, de NVIDIA; FidelityFX y FSR, de AMD.
