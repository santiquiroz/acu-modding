# Notas técnicas

Detalle operativo y bitácora del proyecto; el resumen está en el [README](../README.md).

Mods para Assassin's Creed Unity (Ubisoft Connect, 1.5.0) en este PC: más realismo, más dificultad y gráficos que funcionan en cualquier GPU.

*English: Assassin's Creed Unity (DX11) mods and research. ACUUpscale, an ACUFixes plugin, adds FSR 4.1 temporal upscaling with camera jitter injected through the camera constant buffers, FidelityFX frame generation, and a DLSS-NR neural filter that runs on AMD RDNA3 through Vulkan before the upscale. ACUHardcore adds difficulty tweaks and fixes the AMD start-up crash and borderless window. This README is in Spanish; `docs/` holds the plans, implementation contracts and measurements. Source only: build instructions below; no binaries and no network weights are distributed (see Licencias).*

## Qué hay instalado en la carpeta del juego

`C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\`. Todo son archivos añadidos; no se reemplazó ningún original.

| Archivo | Qué es |
|---|---|
| `version.dll`, `ACUFixes\` | ACUFixes 0.9.3 (cargador de plugins, menú Insert, arreglos de parkour y combate) |
| `ACUFixes\plugins\ACUHardcore.dll`, `ACUHardcore-config.json` | Plugin propio de dificultad (ver abajo y `plugins/ACUHardcore`) |
| `dxgi.dll`, `ReShade.ini`, `reshade-shaders\`, `reshade-presets\` | ReShade 6.8.0 con GI en espacio de pantalla (TurboGI o NGLighting), MXAO, SOLARIS, SMAA, Clarity y nitidez |
| `ACUFixes\plugins\ACUUpscale.dll`, `ACUUpscale-fidelityfx\` | Plugin propio: FSR 4.1 como antialiasing nativo (ver abajo y `plugins/ACUUpscale`) |
| `ACUFixes\plugins\ACUUpscale-nr\acu_nr_bridge.dll` | Puente del filtro neural DLSS-NR (Vulkan, MinGW). Datos y pesos en `%LOCALAPPDATA%\acu-modding\nr\inst`, nunca en el repo |
| `amd-nr.addon64`, `amd-nr.ini`, `dlssnr_*` | Addon OpenNR de ReShade (filtro neural). Apagado al arrancar (`StartOn=0`), Ctrl+Fin lo prende; a 1440p baja a 7-13 fps |
| DXVK (`d3d11.dll`, `dxgi_dxvk.dll`, `dxvk.conf`) | **Apagado** desde 2026-11-29: ACUUpscale necesita D3D11 nativo. Se vuelve a prender con `tools/dxvk-toggle.ps1 -Mode On` (ver DXVK) |
| `ACUFixes\plugins\AssetOverrides.dll`, `AssetOverrides\`, `AssetOverrides-config.json` | Asset Overrides 0.1.1 (Nexus 366) con sombras y física de Nexus, ver Mods de Nexus |
| `DataPC_SharedGroup_00/01/02.forge` | **Reemplazados** por 4k Improved Story Characters (Nexus 108). Originales en `backups\forge-originals\` |

Teclas: Insert = menú de ACUFixes y plugins, Inicio = overlay de ReShade, Bloq Despl = efectos sí/no, F13 (124) = captura de ReShade (guarda Before/After en `screenshots\`).

Presets de ReShade (copia en `reshade-presets/`): el activo es `ACU-Fotorrealista.ini` (TurboGI + MXAO + SOLARIS + Clarity 0.25 + nitidez). Alternativas: `ACU-Realista-TurboGI.ini` (sin Clarity ni grano) y `ACU-Realista-NGLighting.ini`. Se cambian en el overlay (Inicio) o con `PresetPath` en `ReShade.ini`.

## Pruebas gráficas (2026-11-28)

Raytracing por hardware no es posible: ACU es DX11 sin DXR y RTX Remix solo engancha DX8/9. Se probaron efectos de espacio de pantalla con `tools/acu-ab.ps1` en el tejado de Notre Dame donde carga la partida (mediodía, piedra seca). Los FPS son de WGC: solo sirven para comparar entre sí.

| Variante | FPS WGC | Resultado |
|---|---|---|
| Base (TurboGI + MXAO + SOLARIS) | 45.2 | Referencia |
| + Clarity 0.25 + grano 0.12 | 42.7 | Más relieve en piedra y fachadas. **Elegida**, pero el grano se quitó el 2026-11-29 (ver abajo) |
| + qUINT SSR (reflejos) | 43.3 | Sin cambio visible en piedra seca; probar con lluvia |
| NGLighting en vez de TurboGI | 43.4 | Casi igual |
| YASSGI en vez de TurboGI | 43.1 | Aclara sombras y aplana el contraste |
| RadiantGI (AstrayFX) | 42.8 | No lee la profundidad invertida de ACU (vista de depuración plana); descartado |
| ZenRCAO en vez de MXAO | 42.8 | Casi igual |
| Niebla volumétrica + Scatter (NiceGuy) | 41.6 | Con valores por defecto, imagen marrón borrosa; descartado |
| Tonemap fílmico prod80 + grano por defecto | 43.2 | Negros aplastados y grano exagerado |
| `Tessellation=1` en `ACU.ini` | 45.7 | Sin cambio visible en esta escena ni costo; queda activa |

En esta escena las diferencias de GI son sutiles; se notarían más en interiores y de noche.

Grano quitado (2026-11-29): Crystallis (`Zenteon_FilmGrain.fx`) simula granos de plata, y en píxeles casi negros cada grano sale como un punto brillante aislado (hasta 112/255 en una pantalla de carga) que la curva gamma realza y Sharpen convierte en cruz. Se veían como puntos quemados en pantallas y escenas oscuras. Si se quiere grano, que sea uno de ruido gaussiano y puesto después de Sharpen.

Videos de inicio: los 32 `.bk2` de logos y avisos (`UbisoftLogo`, `pc_TWIMTBP`, `2secACUlogo`, `AbstergoLogo`, y `warning_disclaimer` / `pc_WarningSaving` de cada idioma) están movidos a `backups\videos-intro\` con su ruta relativa. El menú aparece a los ~18 s. Para restaurarlos, devolverlos a `videos\` del juego.

## Pruebas de noche, lluvia e interior (2026-12-02)

Con la configuración del usuario: 1760x990 → 2560x1440, `ACUUpscale-fsr.txt` = `on jitter framegen hudless nr nr_reuse=3`, preset `ACU-Fotorrealista`. `tools/acu-graphics-scenes.ps1` (con `tools/acu-idle-run.ps1`, que espera a que la PC esté inactiva) mueve al jugador, la hora y el clima con `ACUUpscale-scene.txt` y saca capturas con y sin efectos (Bloq Despl) en el tejado de inicio y en la galería alta de la nave de Notre-Dame, frente al rosetón (`601.65 -33.33 19.37`). Salida en `%LOCALAPPDATA%\acu-modding\graphics-scenes\<fecha>\`.

| Escena | FPS (`ACUUpscale-fps.txt`, efectos sí) | Resultado |
|---|---|---|
| Tejado, día despejado | 47.7 | GI más cálido y más contraste; sin halos alrededor del personaje |
| Tejado, noche despejada | 47.5 | Las zonas que iluminan los faroles quedan algo más cálidas, sin brillo de más |
| Tejado, noche con lluvia fuerte | 46.5 | Gotas sin fantasmas de FSR, frame generation ni NR |
| Nave, noche con lluvia / despejada | 45.9 / 45.3 | MXAO oscurece rincones y molduras, sin halos; luz de luna y vitrales iguales |
| Nave, día | 47.7 | Igual que de noche; los vitrales brillan un poco más con efectos |

Conclusión: el preset queda como está. ReShade cuesta 7-8 fps en el contador del juego (nave de noche 46 con efectos y 53 sin). Lo único raro que se ve es el tramado en tablero que usa el juego para desvanecer lo que queda pegado a la cámara (capucha, baranda): sale igual con y sin efectos y el escalado lo agranda.

Trampas de la prueba:
- `tod` lo ignora el juego mientras la misión activa (Sivert, en Notre-Dame) fija la hora o justo después de cargar. La herramienta primero lleva al jugador a la Bastilla y repite `tod` hasta que el handle de la estación cambia (1 o 2 intentos). Una desincronización devuelve la hora de la misión.
- Teletransportarse dentro de un edificio que no tiene interior o caer al Sena desincroniza al jugador. Bajar en vertical desde el tejado no lleva a ningún interior.
- En la galería de la nave hay un objeto de misión ("Idcirco problemata"): el primer teleport lo recogió.

## Cargas y streaming (2026-12-03)

Dos corridas con `tools/acu-load-sampler.ps1` (cada 250 ms) y la configuración del usuario (FSR + frame generation + NR). Juego en un arreglo RAID de SSD de AMD. Resumen por fase con `tools/acu-load-report.py`; los datos quedan en `%LOCALAPPDATA%\acu-modding\load-measure\<fecha>\`. En la primera corrida el juego seguía en el menú durante los teleports, así que los teleports salen solo de la segunda.

| Tramo | Corrida 1 | Corrida 2 |
|---|---|---|
| Lanzar (`uplay://`) → proceso | 4.3 s | 2.9 s |
| Proceso → ventana | 15.7 s | 9.5 s |
| Ventana → plugin de ACUFixes cargado | 16.1 s, 944 MB leídos | 13.2 s, 944 MB leídos |
| Plugin → primera respuesta del plugin en el menú | 5.8 s | 7.2 s |

Carga de la partida (Continuar → jugador en el mundo, corrida 2):
- Lee 1.74 GB en ~7 s, desde el primer byte hasta el 99 %: unos 250 MB/s de media y 354 MB/s de pico, con 4 a 5.5 núcleos ocupados.
- Después pasan ~10 s sin lecturas, con CPU y GPU ocupadas, hasta que aparece el jugador (la marca tiene ±2 s de error porque se consulta cada 2 s).
- La memoria de trabajo pasa de 1.95 GB en el menú a 3.8 GB en partida.

Teleports en partida con `ACUUpscale-scene.txt` (`pos`), corrida 2:

| Salto | Leído | 50 % / 90 % de los bytes | Ritmo |
|---|---|---|---|
| Tejado de inicio → Bastilla | 548 MB | 4.7 s / 6.5 s | 110-140 MB/s |
| Bastilla → nave de Notre-Dame | 649 MB | 4.0 s / 8.2 s | 15-100 MB/s |
| Nave → tejado de inicio | 163 MB | 2.1 s / 5.8 s | hasta 95 MB/s |

Qué dicen los números:
- El disco no es el límite. El pico es de 354 MB/s; un SSD da varias veces eso. Lo que manda es la CPU: mientras lee, hay un hilo al 100 % y 4-5 núcleos ocupados. En partida el streaming va a 15-140 MB/s y el juego sigue jugable: lo frena la CPU o el propio motor, no el disco.
- El hilo más ocupado está al ~100 % siempre: en el menú, en la carga y en partida. ACU queda limitado por un hilo de CPU, incluso en el menú (58 fps).
- DirectStorage no sirve acá. El motor tendría que llamarlo y los paquetes tendrían que estar recomprimidos en GDeflate o Zstd. Aun así, solo acortaría los ~7 s de lectura, no los ~10 s que vienen después sin lecturas.
- Idea sin probar: durante la carga la GPU sigue al 80-90 %, o sea que el juego sigue dibujando a todo ritmo. Si ese hilo es el que satura, limitar los fps en la pantalla de carga liberaría CPU para cargar.

## Mods de Nexus (2026-11-28)

Descargados con la sesión del usuario a `downloads\nexus\<id>-<nombre>\` (fuera de git). Asset Overrides carga mods de AnvilToolkit (`.data`) en tiempo de ejecución, sin reempaquetar los `.forge`: cada mod va en `ACUFixes\plugins\AssetOverrides\<Mod>\Datapacks\`, y el orden está en `AssetOverrides\load_order.json` (`[{"Name": "<carpeta>", "Enable": true}]`, formato leído del código en NameTaken3125/AssetOverrides-ACUnity). `AssetOverrides-config.json` con `enableOnStartup: true`. También se ve y cambia en Insert → AssetOverrides.dll.

| Mod (Nexus) | Cómo quedó |
|---|---|
| 366 Asset Overrides 0.1.1 | `AssetOverrides.dll` en `ACUFixes\plugins\` |
| 240 HardShadow Repair 5.0 | Variante UHD (París, Versalles, Belle Époque) en `AssetOverrides\HardShadow-UHD`. Pide sombras en Alto, no Suave: `ShadowQuality=1` en `ACU.ini` y `SHADOWS` = 1 en `GFXSettings.ACU.xml` (UTF-16 sin BOM), con el juego cerrado: si solo se cambia el ini, al salir vuelve a 2. Respaldos `backups\ACU.ini.pre-hardshadow` y `GFXSettings.ACU.xml.pre-hardshadow` |
| 125 Physics Patch 0.0.2 (archivo principal) | Una carpeta por `.forge` de origen (`Physics-Paris`, `-ParisAssets`, `-Versailles`, `-VersaillesAssets`, `-DLC10`, `-SaintDenis`): 88 de los 90 nombres repetidos son idénticos. Faltan los opcionales de Belle Époque/WW2 y Medieval/Prólogo |
| 108 4k Improved Story Characters | Reemplaza 3 `.forge` enteros (no es un mod de `.data`) |

No instalados: la tabla de Cheat Engine de NPCs (240) y Toggle HUD (3DMigoto choca con DXVK).

Desinstalar: borrar `AssetOverrides.dll`, `AssetOverrides\` y `AssetOverrides-config.json` de `ACUFixes\plugins\`; devolver los `.forge` de `backups\forge-originals\` y `ShadowQuality=2`. "Verificar archivos" en Ubisoft Connect también restaura los `.forge`.

## Plugin ACUHardcore

Se abre con Insert → "Toggle menu" junto a `ACUHardcore.dll`. Presets Vanilla, Realista y Hardcore; cada valor tiene slider.

- Equipo (`AvatarGearModifierStats`): los campos son bonos del equipo, casi todos 0 con equipo inicial, así que el plugin aplica `base * mult + add`. Realista: armadura -0.25, curación -0.30, ruido +0.25 (correr 0.05 → 0.325), daño por caída +0.25, alcance de Vista de Águila -0.05. Hardcore duplica esos valores y baja el daño propio (-0.15).
- Salud: vida máxima ×0.75 (Realista) o ×0.5 (Hardcore, sin regeneración lenta).
- Percepción de la IA: radios de testigo, reacción y atracción ×1.3 (Realista) o ×1.6 (Hardcore).

Verificado en partida (Realista): los 16 campos del equipo cambian al valor esperado y la vida queda en 38/38 (50 × 0.75). Falta probar en juego el efecto en combate y sigilo.

## Plugin ACUUpscale (FSR 4.1)

Insert → `ACUUpscale.dll`: casilla "FSR 4 (AA nativo)" y slider "Nitidez" (0.5 por defecto). Pide **Anti-Aliasing apagado** en las opciones gráficas (`AntiAliasingMode=0`); con MSAA el plugin avisa y no evalúa.

Qué hace: copia el color de la escena antes de la UI, el depth y unos vectores de movimiento de cámara (calculados por compute desde el depth y la VP actual y anterior) a texturas compartidas con un dispositivo D3D12, corre FSR 4.1.2 del cargador de FidelityFX a 2560x1440 → 2560x1440 y devuelve solo el RGB al juego. A resolución nativa no escala: reemplaza al MSAA. Con la opción `jitter`, el desplazamiento subpíxel de FSR (Halton) se aplica a la proyección de la cámara en los constant buffers que leen los shaders (608 bytes en el slot 2 y 208 en el slot 4), así la escena se mueve y la UI y la luz no (ver `docs/upscale-plan.md`).

| AA=0, tejado, 1440p | FPS (`ACUUpscale-fps.txt`) |
|---|---|
| Sin FSR (sin antialiasing) | ~69 |
| FSR 4.1 AA nativo | ~55 |
| MSAA 4x del juego (AA=3) | ~43 |

El menú escribe `ACUFixes\plugins\ACUUpscale-fsr.txt` (`on sharp=0.5`; sin archivo = apagado). Más opciones en el mismo archivo: `jitter` (Halton por constant buffer), `present12`, `framegen`, `hudless`, y de diagnóstico `noreverse`, `nomotion`, `srgbflag`, `evalcamera`, `noapply`, `ui_gain=<x>` (ganancia de la máscara de UI, 64 por defecto; 0 = FSR en todas partes, UI incluida) y `uimask` (muestra la máscara en gris en vez de la imagen). Las DLL de FidelityFX van en `plugins\ACUUpscale-fidelityfx\` porque el cargador de ACUFixes ofrece como plugin toda DLL de `plugins\`.

Frame generation (`framegen`, mejor con `hudless`): el plugin presenta cada cuadro desde un swapchain D3D12 propio en una ventana hija del juego (`present12`) y ese swapchain es el de frame generation de FidelityFX, alimentado con el depth, los vectores y la escena sin UI de FSR. Medido a 1440p: el juego baja de ~47 a ~40 fps y se presentan ~80 por segundo (el monitor del juego va a 75 Hz). Requiere FSR activo. Alternativa sin el plugin: AFMF 2 del driver (Adrenalin → Juegos → ACU).

Cortes de cámara: si la cámara avanza más de 1.5 m o gira más de 25° de un cuadro al siguiente (cortes de cinemática, teleports, reapariciones), el plugin reinicia el historial de FSR, del filtro neural y del frame generation en ese mismo cuadro y lo anota en el log (`upscale: camera cut <m> m, <grados> deg`). Sin eso quedaba fantasma del plano anterior y un cuadro interpolado que mezclaba los dos.

| Mismo tejado, 1440p | FPS del juego | Presentados |
|---|---|---|
| FSR off | ~69 | ~69 |
| FSR on | ~51-53 | igual |
| FSR on + `present12` | ~47 | igual |
| FSR on + `framegen hudless` | ~40 | ~80 |

Resolución interna (escalado real): en `GFXSettings.ACU.xml` poner `<RESOLUTION Width="1760" Height="990"` (un modo de la lista) y en `ACU.ini` `DisplayWidth=1760`, `DisplayHeight=990`, `WindowMode=1`, `Stretching=1`, con el juego cerrado (`tools/acu-upscale-test.ps1 -Resolution 1760x990 -WindowMode 1 -Stretching 1` lo hace). Con FSR activo el plugin escala 1760x990 → 2560x1440 y compone la UI del juego encima. Medido: FSR on ~61 fps; con `framegen hudless` ~47 de juego y ~94 presentados. El motor estira su cuadro a una franja central del back buffer (bug 48:9 del modo sin bordes con tres monitores, viewport `853,0 853x1440`); `src/StripViewport.cpp` cambia ese viewport por el back buffer entero, así el menú, las pantallas de carga, los videos Bink de las cinemáticas y el modo sin FSR llenan la pantalla (log: `strip viewport: widened`). El mouse en los menús del juego queda corrido; teclado y mando sirven.

**Filtro neural (`nr`)**: la red DLSS-NR (modelo 310.8, port RDNA3 de mauri870/DLSSNR-RDNA3 sobre Vulkan) corre dentro de ACUUpscale ANTES de FSR y del frame generation, sobre la escena a resolución interna. Uso personal: los pesos no se redistribuyen.

La red corre siempre a 960x540 (en este driver el runtime da basura a 1280x720 y otros tamaños; 960x540 es determinista). El plugin suma el delta (salida − entrada) reescalado a la resolución interna, con fuerza 0.49 + 0.52 × 960 / ancho.

Asíncrona: la red corre como job en una cola de cómputo aparte; cada cuadro solo acumula movimiento, toma una foto cuando lanza un job y aplica el último resultado listo reproyectado. El resultado tiene ~2 cuadros de latencia. `nr_reuse=N` (N ≥ 2) lanza como mucho un job cada N cuadros; 0/1 lanza apenas termina el anterior (en la práctica cada 2). `nr_int=<0..2>` escala la fuerza (1 por defecto). `nr_jit=<x>` compensa el jitter al reutilizar el editado de la red (1 por defecto; 0 apagado, -1 invertido; knob de medición).

Rechazo de historial (`nr_rej=<0..4>`, 1 por defecto, 0 apagado): el editado llega 2-4 cuadros tarde y se mueve solo con el movimiento de la cámara (ACU no da vectores por objeto), así que en lo que se mueve solo (Arno, multitudes, ropa) caía donde estaba antes y dejaba fantasma. Ahora cada píxel aplica el editado solo si el color del que salió todavía está en la vecindad 3x3 del cuadro actual (prueba tipo TAA, `apply_delta.comp`); valores más altos toleran más diferencia. En una imagen quieta no cambia nada (arnés: misma salida dentro del ruido).

Estabilidad temporal (`nr_tmp=<0..0.9>`, 0.67 por defecto, 0 apagado; 2026-12-03). Queja: el filtro seguía vibrando y dejando fantasma en movimiento. Causa, medida sobre una secuencia real de 60 cuadros (Arno corriendo y la cámara girando, volcada del juego y reproducida en el arnés): con `nr_reuse=3` cada job de red reemplaza de golpe la edición del anterior, y ese salto es la vibración. La métrica `added` (lo que el filtro agrega a la variación entre cuadros, reproyectando con movimiento y jitter) daba 1.73 en el cuadro del cambio y ~0.14 en los demás. Ninguna perilla existente lo arreglaba (`nr_reuse=0`, `nr_rej`, `nr_jit`: 0.6-0.8 de media). Arreglo en `apply_delta.comp`: la edición aplicada es un promedio exponencial de las ediciones reproyectadas (peso del historial = `nr_tmp`). Donde la entrada misma no reproyecta (lo que se mueve solo, como Arno, o lo que aparece), el historial pierde peso: `h = 1 − smoothstep(8, 24, d)` con `d` la diferencia media RGB en 0..255 entre el color actual y el anterior reproyectado, y la edición nueva sola se apaga con `k = 1 − smoothstep(24, 64, d)`. Sin historial (arranque o corte de cámara) la edición entra gradual. Historial en dos texturas a resolución interna (RGBA16F la edición, RGBA8 el color) en ping-pong.

| Secuencia real, 34 cuadros (`nr_seq_metrics --count 34`) | `added` medio | cuadro del cambio de job | `ghost` |
|---|---|---|---|
| Antes (`nr_reuse=3`, `nr_rej=1`) | 0.673 | 1.732 | 0.69 |
| `nr_tmp=0` (camino de antes) | 0.677 | 1.661 | 0.69 |
| `nr_tmp=0.67` | 0.157 | 0.236 | 0.47 |

Cuadro por cuadro, los cambios de job bajan de 1.0-1.7 a 0.05-0.18, y la primera edición tras un corte pasa de 7.67 de golpe a un pico de 1.80 repartido en ~5 cuadros. En la emulación offline que eligió estos pesos, la edición media aplicada quedó ~13 % más baja que sin acumulador.

Validado en el juego con el build desplegado (2026-12-03, misma escena): una secuencia nueva de 60 cuadros volcada con `nr_tmp=0.67` y reproducida por el puente da `added` 0.664 → 0.101 (cuadro del cambio de job 1.665 → 0.079) y `ghost` 0.66 → 0.46 frente a `nr_tmp=0`. Costo, mediana de 9 ventanas de 2 s por variante alternando quieto en el mismo punto: `nr_tmp=0.67` 52.7 fps, `nr_tmp=0` 53.5, NR apagado 62.5. El acumulador cuesta ~0.3 ms por cuadro; el NR entero, ~3 ms.

Prioridad de la cola de la red (`nr_prio=high|medium|low|realtime|default`, 2026-12-03). Hallado al portar el filtro a Gears of War 2: con los fps topados (tope del juego, vsync o las cinemáticas de ACU a 30) las colas Vulkan del puente a la prioridad por defecto del driver corrían 40-50 veces más lento (job de 13-19 ms a ~900 ms, latencia de 2 a 25+ cuadros: el editado que se aplica es de hace casi un segundo, fantasma). No es memoria (10.2 de 16 GB, sin desalojo) ni la resolución: en Gears, misma escena, solo cambia el tope. Arreglo en `tools/nr/nrvk-host.patch`: el dispositivo del puente pide `VK_KHR_global_priority` (alta por defecto; si el driver la niega, se crea sin ella) y el log del puente dice `cola high` o `cola default`. El host la elige con el campo `queuePriority` de `AcuNrConfig` (el puente sigue aceptando el struct anterior sin el campo) y la variable de entorno `NRVK_QUEUE_PRIORITY` pisa todo.

| Prioridad | Gears 2560x1408 FSR 4, topado a 60 | ACU 1760x990 sin tope, quieto (misma sesión) |
|---|---|---|
| `high` (por defecto) | 60 fps, job 12.4 ms, latencia 1.7 | 46.0 fps, job 12.7 ms, latencia 1.9 |
| `default` (la del driver) | 60 fps, job 920 ms, latencia 25.6 y subiendo | 50.9 fps, job 18.6 ms, latencia 2.0 |
| NR apagado | 60 fps | 59.5 fps |

Con la GPU saturada y sin tope, `high` le quita al juego más que `default` (en Gears sin tope 98 → 84 fps), porque la red ya no espera huecos. Queda `high` por defecto porque `default` rompe las cinemáticas y cualquier tope; quien juegue sin tope puede poner `nr_prio=default` (~5 fps más en ACU).

Opciones en `ACUUpscale-fsr.txt`: `nr`, `nr_reuse=N`, `nr_int=X`, `nr_jit=X`, `nr_rej=X`, `nr_tmp=X`, `nr_prio=X` (prioridad de la cola, sin casilla en el menú), `nr_gpu=X` (`game`, `other` o texto del nombre de la GPU que corre la red; sin coincidencia, la del juego; `other` salta las integradas —hace falta una discreta RDNA 3/4— y el puente rechaza una integrada con error), `nr_small` (la red pequeña con nuestros pesos destilados en `%LOCALAPPDATA%\acu-modding\nr\inst\dlssnr-amd\dlssnr-small.bin`; sin el archivo el runtime usa la red original y lo dice en el log); el menú (Insert) tiene la casilla y los sliders. Lo instalado desde el 2026-12-25: 1760x990 con `Stretching=1`, `WindowMode=1` y `on jitter`, sin frame generation ni filtro (ver «Parones sin frame generation»). Antes: 2560x1440 sin resolución interna y `on jitter framegen hudless nr nr_small nr_reuse=6`. La resolución interna de 1760x990 se quitó el 2026-12-18 porque dejaba el menú de pausa a 5-8 fps (ver «Tres fallos visuales»); con ella el filtro neuronal corría a 6.8 ms y daba 58/117 fps, sin ella el gate lo apaga y quedan 51-53/103-106.

Medido 2026-11-30 (RX 7800 XT, salida 2560x1440, fps de juego; con frame generation se presenta el doble):

| Resolución interna | FSR + framegen | + NR cada 2 | + NR cada 3 |
|---|---|---|---|
| 1280x720 | 52-54 | 43-45 | 45 |
| 1760x990 | 48 | 39 | 42.5 |

Antes (red síncrona, el cuadro esperaba a la red) NR cada 2 daba 37 a 1280x720.

Costo: ~1.4 ms fijos por cuadro + ~4.8 ms de GPU por job repartidos entre los cuadros que lo reusan; la red sola tarda ~15 ms a 960x540 y casi no baja al achicarla (640x360 = 13.8 ms).

Probado y descartado: red a 640x360-896x504 (inestable o sin ahorro), int4 (7-8 % más rápido, no compensa), y trabajo por cuadro en la cola gráfica (Windows expone un solo motor de cómputo para la 7800 XT; no cambió los fps).

Build/instalación: `tools/nr/build_nr_bridge.py [--test]` (aplica `tools/nr/nrvk-host.patch` al clon, compila los shaders con glslang y la DLL con g++ de WinLibs; `--test` compila el arnés `nr_bridge_test.exe`). `tools/build-upscale.ps1 -Deploy` copia el puente e instala los datos con `tools/nr/install_nr.py`.

## Configuración fuera de la carpeta del juego

- `Documents\Assassin's Creed Unity\ACU.ini`: resolución interna 1760x990 con `WindowMode=1` y `Stretching=1` (ACUUpscale saca 2560x1440; ver Plugin ACUUpscale), `MonitorDesc=\\.\DISPLAY2` (el Sceptre; Windows renumeró los monitores y `DISPLAY1` pasó a ser el 4K de abajo). Originales en `backups\ACU.ini.*`.
  - `WindowMode`: 0 = ventana, 1 = sin bordes, 2 = pantalla completa. Con 1 y tres monitores el juego dibuja todo como si la pantalla fuera de 48:9 (tercio central aplastado) aunque el swapchain sea 2560x1440; ACUUpscale lo corrige (`StripViewport`), y es el modo que necesita la resolución interna. Sin ACUUpscale usar 0 (ventana: ACUHardcore le quita el borde y la ajusta al monitor, `src/BorderlessWindow.cpp`) o 2. El menú del juego guarda el modo en ambos archivos al salir.
  - `MonitorDesc` decide de qué monitor salen las resoluciones del menú (con `DISPLAY1` ofrecía 3840x2160 a 23 Hz), pero el juego siempre abre en el monitor principal. Al salir reescribe `RefreshRate=60`.
  - En ventana siguen dibujando Wallpaper Engine y DesktopMate (en pantalla completa se pausan) y Ollama compite por la GPU: con todo eso abierto el menú daba 7-11 fps; sin Ollama, 45.
  - VSync en ventana con el Sceptre a 75 Hz deja el juego en ~34-38 fps (FIFO: cuadro que no llega a 13.3 ms espera al siguiente refresco). Con `VSync=0` en `ACU.ini` y `VSYNC` false en `GFXSettings.ACU.xml`: 44 fps en el tejado (GPU de ACU al 69 %, el resto lo limita la CPU). `dxgi.tearFree = True` en `dxvk.conf` pide modo mailbox, pero el driver de AMD solo da `IMMEDIATE`: puede haber cortes de imagen (tearing). Respaldos `backups\*.pre-vsync`.
- Overlay de Ubisoft Connect: `%LOCALAPPDATA%\Ubisoft Game Launcher\settings.yaml` → `overlay: enabled: false` y `forceunhookgame: true` (originales en `backups\ubisoft-settings.yaml.orig` y `.pre-unhook`). UC solo relee el archivo al reiniciarse, lo reactiva al actualizarse y aun apagado sigue inyectando `overlay64.dll`: apagarlo también desde su interfaz (Configuración → General). No matar `upc.exe` a la fuerza: invalida la sesión y pide la contraseña.
- `HKCU\Software\Microsoft\DirectX\UserGpuPreferences`: ACU.exe fijado a la RX 7800 XT.

## Crash al arrancar (resuelto por ACUHardcore)

Síntoma: `ACU.exe` se cerraba con `0xc0000409` en `amdxc64.dll` en los primeros ~30-60 s, en 2 a 5 de cada 6 arranques. Ya en partida no fallaba.

Causa (minidumps de `%LOCALAPPDATA%\CrashDumps`): el juego pide información de hardware a DxDiag. `dxdiagn!GetExtraDisplayInfo` crea dispositivos D3D10/11/12 en cada GPU, y el driver D3D12 de AMD revienta en `amdxc64!OpenAdapter12` → `GetSettingsBlobsAll`, tanto en la 7800 XT como en la iGPU. De ahí venían los ~144 `D3D12CreateDevice` y ~80 `D3D11CreateDevice` de `ReShade.log`. No lo causan ReShade, ACUFixes, el overlay de Ubisoft, AFMF ni DXVK (descartados uno a uno).

Arreglo: al cargar, ACUHardcore parchea `dxdiagn!DllGetClassObject` para que el proveedor de DxDiag no se pueda crear (`src/DxDiagBlock.cpp`). Siempre activo, aunque el plugin esté en Vanilla. Escribe `ACUHardcore-dxdiag.log` junto al DLL (`DxDiag block: installed`). Con el bloqueo, `ReShade.log` muestra 0 `D3D12CreateDevice`.

`tools/acu-launch.ps1 [-MaxTries 5]` relanza el juego si se cierra en el primer minuto, por si acaso.

Depurar con cdb en vivo no sirve: el DRM corta la sesión con una excepción de paso único y deja a UC colgado.

## Cuelgue de GPU con el filtro neuronal (2026-12-17)

Síntoma: a los pocos minutos la imagen se congela y el juego deja de responder. En `Application` del visor de eventos quedan `LiveKernelEvent` con `LKD_0x141_Tdr:6_IMAGE_amdkmdag.sys-HWS:1` (reset del driver por timeout del motor) y `LKD_0xA1000001_amdfendr`; `acu_nr_bridge.log` cierra con `error: vkQueueSubmit failed` (device lost). La pila del hilo principal queda en `CDXGISwapChain::ResizeWindow` → `NtUserSetWindowPos`, que es consecuencia del reset y no la causa.

Causa: `acu_nr_run` sincroniza cruzado D3D12↔Vulkan (`queue->Signal(fence, ready)` → `vkQueueSubmit` esperando ese fence importado → `queue->Wait(fence, done)`), así que la cola gráfica del juego espera al trabajo de la red. Con ~12 ms por trabajo no se nota; cuando el trabajo pasa de ~100 ms el motor supera el timeout del driver y Windows resetea la GPU. No lo introdujo la paridad con GOW2: el mismo TDR salió con el build anterior (16:22) y hay 45 `LiveKernelEvent` del 2026-12-15.

Medido en la RX 7800 XT con `on jitter framegen hudless` y el juego quieto en el menú (las vistas del menú cambian solas, así que los fps entre pruebas no son comparables; el TDR sí):

| filtro neuronal | escena | coste por trabajo | resultado |
| --- | --- | --- | --- |
| `nr nr_reuse=3` | 2560x1440 (sin resolución interna) | 107-173 ms | TDR |
| `nr nr_reuse=3` | 1760x990 | 1557 ms al atascarse | TDR a los 58 s |
| `nr nr_reuse=6` | 1760x990 | 1425 ms al atascarse | TDR a los 56 s |
| `nr nr_reuse=3` con el vigilante nuevo | 1760x990 | 24.7 ms y sube a 441 ms | 12 min sin TDR de motor; el filtro se pausa y el puente muere |
| `nr nr_small nr_reuse=6` | 1760x990 | 6.8-50 ms según la vista | 8 y 12 min sin incidentes |
| sin `nr` | 1760x990 | — | 10 min sin incidentes |

Los 1425-1557 ms que mide el vigilante son ya el atasco, no su origen: para cuando reacciona, la cola lleva rato bloqueada. Con el filtro muerto y FSR + frame generation vivos el juego da 67 fps y 135 mostrados, así que el TDR no deja la GPU dañada.

Dos cosas lo disparan:

- **Resolución interna apagada.** Con `ACU.ini` `WindowMode` 0 o 2 el motor ignora la resolución de `GFXSettings.ACU.xml` y dibuja la escena a 2560x1440: FSR queda 1:1 y el filtro pasa a costar 107-173 ms. Desde 2026-12-17 ACUUpscale apaga el filtro cuando la escena mide lo mismo que el swapchain y lo escribe en el log (`internal resolution is off`). Para recuperarla: `WindowMode=1`, `Stretching=1` y 1760x990 en `ACU.ini` y en `GFXSettings.ACU.xml`, con el juego cerrado.
- **Coste por trabajo alto.** La red original acaba atascando la cola en todos los arranques probados, con `nr_reuse` 3 o 6. La red pequeña (`nr_small`) con `nr_reuse=6` se queda en 6.8-50 ms y aguanta.

El vigilante (`NrWatchdog.h`) mide cada segundo el coste por trabajo que publica el puente. Hasta 2026-12-17 avisaba a los 250 ms y reconstruía tras cinco lecturas seguidas, un umbral heredado de GOW2 que nunca llegaba a tiempo: el TDR salió con 107 ms de media. Ahora cuenta desde 60 ms (cinco veces un trabajo sano, por debajo de lo que colgó la GPU) y, a partir de 150 ms, pausa en la primera lectura en vez de reconstruir, porque con ese coste la reconstrucción llega tarde. Con la red original el vigilante pausa (`red lenta (441 ms); pausa 60 s`) y el puente acaba muriendo igual con `vkQueueSubmit failed`, pero el juego sigue vivo y jugable: pasa de colgar el sistema a apagar el filtro. Si aparecen reconstrucciones seguidas con la red pequeña, el umbral de 60 ms es lo primero que hay que subir.

Config estable con filtro: `on jitter framegen hudless nr nr_small nr_reuse=6` con la resolución interna puesta. Doce minutos seguidos: filtro activo todo el rato a 6.8 ms por trabajo, 58 fps de juego y 117 mostrados, sin un solo `LiveKernelEvent`.

Un detalle de las medidas: después de un TDR la GPU se queda lenta (el mismo filtro pasa de 6.8 a 37-50 ms) hasta el siguiente reset del driver, así que conviene comparar solo pruebas arrancadas en limpio.

Otro: Ollama falsea los fps. Corral descarga el modelo al ver `ACU.exe` (`reason: ACU.exe usa la GPU del modelo`, queda en su `journal.jsonl`), pero claude-mem lo vuelve a cargar a los pocos minutos y el runner `llama-server` regresa a la VRAM. Con el runner dentro, la misma configuración estable baja de 58 a 43 fps de juego aunque el filtro siga a 6.6 ms. `tools/acu-soak.ps1` cuenta los runners en cada muestra y marca la corrida como contaminada; para una medida de fps que valga, hay que pausar Ollama desde Corral y dejar quieto a claude-mem.

Segunda corrida de doce minutos de la configuración estable, ya con el corte nuevo: sin `LiveKernelEvent`, filtro a 6.6 ms y una sola reconstrucción (`red lenta (68 ms); se reconstruye`) justo después de una carga de zona, con Ollama compitiendo. El umbral de 60 ms roza ahí: cuesta un par de segundos de filtro apagado y se ve en el log, que es mucho menos malo que el cuelgue que evita; si molesta, es preferible ignorar los picos que siguen a un corte de cámara antes que subir el umbral hacia los 107 ms que colgaron la GPU.

`pwsh -File tools\acu-soak.ps1 -Config '<config>' -Label <nombre> -Minutes <n>` hace la prueba entera: deja la config en `ACUUpscale-fsr.txt`, aparta los logs anteriores en `%TEMP%\acu-runs`, lanza el juego, lo vigila (proceso vivo, ventana que responde, log que crece), lo cierra y resume el desenlace con los `LiveKernelEvent` posteriores al arranque.

## Tres fallos visuales: de dónde sale cada uno (2026-12-18)

Reportados como fallos de FSR: imagen granulada, tirones y errores de imagen al abrir el menú de pausa, y texturas que se rompen en vista de águila. Medidos con `tools/acu-visual-check.ps1` (captura cada escenario con cada configuración) y `tools/acu-ab-framegen.ps1` (alterna una sola opción con la cámara quieta, que es la única forma de comparar grano: el teletransporte fija la posición pero no la orientación, y con encuadres distintos el grano no es comparable). `tools/nr/visual_metrics.py` mide **grano** (energía de alta frecuencia, `|imagen − mediana 3x3|`) y **temblor** (diferencia entre dos capturas seguidas de una escena quieta).

**Resuelto (2026-12-24): el granulado era ReShade aplicado dos veces.** La generación de fotogramas crea su propia ventana y ReShade engancha ahí una segunda instancia, con configuración aparte (`ReShade2.ini`) y el mismo preset: Clarity y nitidez pasaban dos veces. Con esa segunda instancia sin efectos (`tools/reshade-fg.ps1`, que también corre en `build-upscale.ps1 -Deploy`), medido con `acu-visual-check.ps1` y Ollama en pausa:

| Escena de juego | Grano sin FG | Grano con FG | Fps juego / mostrados con FG |
|---|---|---|---|
| 2560x1440, ReShade doble | 5.91 | 14.35 | 51 / 103 |
| 2560x1440, ReShade único | 6.10 | 6.19 | 63 / 126 |
| 1760x990 interna, ReShade único | 4.46 | 4.50 | 75 / 149 |
| 1760x990 interna + `nr nr_small nr_reuse=6` | n/d | 4.59 | 67 / 134 |

El menú de pausa con resolución interna marca 98 fps sin FG y 68 con FG y filtro neuronal en las capturas de esa tanda: los 5-8 fps de más abajo no se reprodujeron, sin que se haya aislado la causa. Los tres párrafos siguientes (granulado, descartes y pausa) quedan como historial; sus conclusiones sobre el compuesto, el presentador y la resolución interna están superadas.

**El granulado sale de juntar la resolución interna con el camino de presentación D3D12; ninguna de las dos sola lo produce.** Con resolución interna y la misma cámara, grano 7.9 con `framegen` y 2.2 sin él, y la amplitud del ruido pasa de 1.4 a 5.6 niveles con la misma estructura (autocorrelación idéntica: es el mismo ruido amplificado, no un patrón nuevo). `present12` **sin** generación de cuadros granula igual (7.5), así que no lo causa interpolar sino presentar por la ventana hija con swapchain propio. Pero a 2560x1440, sin resolución interna, el mismo A/B da **2.93 con `framegen` y 2.88 sin él**: la diferencia desaparece. La condición que falta es el compuesto: con resolución interna `NeedsComposite` es cierto y la imagen final la arma `UpscaleComposite` (escena escalada más la UI por máscara de diferencia con ganancia 64) en vez de `DispatchMerge`, y es ese compuesto el que el presentador acaba granulando.

Descartados midiendo, todos con resolución interna puesta: `hudless` (7.97 vs 7.99), `jitter` (7.96 vs 7.92), ReShade (7.8 con el preset apagado), el formato sRGB (el back buffer del juego ya es `R8G8B8A8_UNORM`, 28, así que `RemoveSrgb` no cambia nada), el Auto HDR de Windows para `ACU.exe` (14.6 con y sin él), la nitidez (14.6 a 12.5 quitándola entera) y la composición de la ventana hija (en pantalla completa el grano es idéntico). Comparar grano **entre configuraciones distintas no vale**: el teletransporte fija la posición pero no la orientación, y con encuadres distintos el número cambia más que el efecto que se busca; solo sirve alternar una opción con la cámara quieta.

**El menú de pausa no es culpa de FSR: lo rompe la resolución interna.** Con 1760x990 + `Stretching=1`, el menú cae a **5-8 fps** (120-212 ms por cuadro) y la imagen da tirones; con FSR apagado del todo pasa exactamente igual, así que no lo causa el plugin. A 2560x1440 el mismo menú va a **50-84 fps** y se ve correcto. El coste de renunciar a la resolución interna es pequeño: 51-53 fps de juego y 103-106 mostrados, frente a 58 y 117. Sin resolución interna el gate apaga el filtro neuronal (`render 2560x1440 equals the swapchain`), lo que de paso quita el riesgo de TDR.

**Resuelto (2026-12-24): la franja central era `StripViewport` sin cargar.** El 2026-12-18 se movieron `version.dll`, `dxgi.dll` y `dlssnr_amd_pass1.dll` a `_mods_off` (modo vanilla). Sin `version.dll` no carga ACUFixes ni, por tanto, el arreglo del viewport; al devolverla el log dice `strip viewport: widened 853,0 853x1440 to 2560x1440` y la imagen llena la pantalla. ACUUpscale necesita además el `dxgi.dll` de ReShade: sin él FSR no llega a evaluar y el jitter rompía la iluminación. Ahora el jitter se apaga solo si FSR lleva 30 cuadros sin evaluar.

**Ojo con las medidas anteriores a esa fecha hechas con la palabra `off`:** la DLL la ignoraba y dejaba FSR encendido sin jitter; solo borrar el archivo lo apagaba. Las conclusiones «con FSR apagado» que dependan de ella hay que repetirlas.

**Diagnóstico original de la franja (superado por lo anterior).** Al final de esa sesión el juego empezó a dibujar toda la imagen **encogida en una franja de 853x1440 con bandas negras a los lados**, bien proporcionada pero ocupando un tercio del ancho (`docs/img-resolucion-interna-franja.png`). 853x1440 es el viewport de la pasada 186 que ya describe `contract-internal-resolution.md`. **No lo causa el plugin**: persiste con `ACUUpscale-fsr.txt` en `off`, con la DLL del plugin apartada del todo, con la ventana en primer plano, a 1760x990 y a 2560x1440, con `Stretching` a 0 y a 1, y con la configuración original restaurada desde el respaldo. En ese momento el escritorio tenía tres pantallas, una de ellas **vertical de 1080x2560**, y `ACU.ini` apuntaba a `MonitorDesc=\\.\DISPLAY2`, que para entonces era una pantalla de 1536x864 y no aquella en la que corría el juego; ponerlo en `DISPLAY1` tampoco lo arregló. Queda como estado del juego a recuperar desde su propio menú de opciones gráficas, no desde los archivos.

**La vista de águila es el mismo granulado, más visible.** El tinte monocromo azul aplana el color y el ruido resalta: con resolución interna, grano 15.4 con `framegen` contra 5.6 sin él, la mayor diferencia de los tres escenarios. Se va con la misma cura que los otros dos. La parte del reporte sobre ver objetos a través de paredes queda sin comprobar.

La vista se activa con `V` (lo dice el propio HUD del juego) y es un **toggle**, que es justo lo que arruinó las primeras medidas: cuando una pulsación se pierde, el estado queda invertido el resto de la tanda y las capturas salen etiquetadas al revés — hubo una corrida donde las capturas de «juego» tenían la vista puesta (B−R +99) y las de «águila» no (+1.9). `tools/acu-eagle-toggle.ps1 -Estado on|off` lo deja en el estado pedido comprobándolo por el tinte azul (`B−R`, ~0 apagada contra ~+100 puesta) y reintentando, en vez de fiarse de la tecla; `acu-visual-check.ps1` ya lo usa.

Tres trampas de medición que costaron corridas enteras, por si reaparecen: el juego **recrea su ventana** al entrar en partida, así que un `MainWindowHandle` guardado al principio captura imágenes vacías (hay que resolverlo en cada captura); `scene: pos` contesta **0 0 0** en el menú principal y durante la carga, que no es estar en partida; y las capturas de ReShade (F13) no van junto al ejecutable sino a donde diga `SavePath` de `ReShade.ini` (`C:\personal\acu-modding\screenshots`).

## Estela detrás de Arno y la gente con frame generation (2026-12-25)

Síntoma: halo de puntos en el lado que los personajes dejan atrás. Solo aparece con `framegen`; ni FSR solo ni FSR con el filtro neural lo muestran, y en la secuencia grabada la red y `nr_reuse` no cambian la métrica `ghost` (0.38-0.39).

Eran dos problemas, uno tapando al otro:

1. FidelityFX compara el cuadro presentado con `HUDLessColor` para separar la interfaz. El presentado llevaba ReShade y el otro no, así que el grano y la nitidez contaban como interfaz y no se interpolaban. `HudlessScene.cpp` arma la escena sin interfaz a partir del cuadro con ReShade (log: `hudless scene: with ReShade`). Quitar `hudless` también borra el halo, pero duplica textos e iconos.
2. Con eso corregido la interpolación ya mueve la escena, y Arno salía doble y translúcido: los vectores del juego son solo de cámara. `ObjectMotion.cpp` estima el movimiento propio comparando cada cuadro con el anterior (búsqueda a 1/8, refinado a 1/4) y solo sustituye el vector de cámara donde encaja claramente mejor. Lo usa solo frame generation; FSR y el filtro neural siguen con los de cámara. Se apaga con `nofgmotion`.

También se rellenan la posición y los ejes de cámara que pide `ffxDispatchDescFrameGenerationPrepareV2` (iban a cero; `fgnocam` lo apaga). No se midió mejora por eso.

Comprobado con ráfagas de 24 cuadros caminando por la calle a 1760x990 y 2560x1440: personajes sólidos, sin halo, sin `LiveKernelEvent`. Límite conocido: bordes rotos un instante en movimientos muy rápidos o personajes muy cercanos (la mano al trepar, la ropa). El coste en fps no está aislado: las escenas no eran idénticas.

Menos trabajo por cuadro (misma fecha): los constant buffers que el juego mapea con `WRITE_DISCARD` se escriben en memoria normal (`ShadowMap.h`) y se copian enteros en `Unmap`, en vez de leer memoria write-combined; se quitan las consultas de render target y viewport que solo servían de diagnóstico; y la búsqueda de `ObjectMotion` descarta antes los candidatos que ya no pueden ganar. Medido a 2560x1440 en orden vieja-nueva-nueva-vieja, fps de juego: con `on jitter framegen hudless nr nr_small nr_reuse=6`, calle 50.0 a 50.4 y Bastilla 61.7 a 62.5; con `on jitter`, sin cambio apreciable (63.8 a 64.0 y 84.7 a 84.8).
## Parones sin frame generation (2026-12-25)

Síntoma: si ACU arranca sin `framegen`, hay cuadros de 120-140 ms en casi cada ventana de 2 s. Con `framegen` activo no aparecen, y si se activa y se quita en marcha tampoco vuelven en esa sesión.

Medido en la misma calle con multitud, de día, RX 7800 XT, salida 2560x1440 (mediana de fps reales y mediana del peor cuadro de cada ventana de 2 s):

| Arranque | FPS | Peor cuadro |
|---|---|---|
| 1760x990, `on jitter` | 64-66 | 128-133 ms |
| 2560x1440, `on jitter` | 60-62 | 122-126 ms |
| 1760x990, `on jitter present12` | 61-62 | 60-72 ms |
| 1760x990, `framegen` y luego quitado | 73 | 17-18 ms |
| 1760x990, plugin con precalentamiento (8 arranques) | 72-73 | 17-18 ms |
| Mismo plugin con `nowarmup` | 72 | 125-131 ms |

- No todos los arranques salen igual de mal: uno sin precalentar dio 71.6 fps y 27 ms de peor cuadro.
- Con FSR apagado también salen parones (30-140 ms), así que no los pone FSR.
- Basta un segundo de frame generation. El plugin lo hace solo (`frame generation warm-up done` en el log) y `nowarmup` lo apaga.
- Causa sin encontrar. Descartado el temporizador de Windows: la DLL de frame generation usa `timeBeginPeriod` y `ACU.exe` no, pero pedir 1 ms desde el plugin no cambió nada (tres rondas alternadas).
- Con frame generation activo, la misma escena da 58-59 fps reales a 1760x990 y 50 a 2560x1440.

Pendientes conocidos:

- Una vez, con `nowarmup`, el juego se quedó congelado durante la carga: `FSR bridge failed: fence failure: wait failed` en el log, sin reinicio del driver en el visor de eventos. No se repitió en los seis arranques siguientes con el precalentamiento; la causa no se conoce.
- Dos cierres con error en `amdxc64.dll` (`0xc0000409`) al salir del juego, las dos veces por la hora en una sesión con `present12` sin `framegen`.
- No lanzar `ACU.exe` dos veces seguidas: Ubisoft Connect se cierra y puede volver a pedir la contraseña.

## DXVK (opcional)

`pwsh -File tools\dxvk-toggle.ps1 -Mode On|Off|Status` con el juego cerrado. `On` copia DXVK desde `staging\dxvk`, encadena ReShade → DXVK (`[PROXY]` en `ReShade.ini`) y aplica las claves de LOD del mod 285 de Nexus en `ACU.ini` (respaldo en `backups\ACU.ini.pre-dxvk`). `Off` deshace todo. Se niega a tocar archivos que no coincidan con `staging`.

Resultado: funciona con ReShade encima (imagen correcta en capturas F13, más de 7 min en partida sin fallos) y mejora el LOD lejano, a cambio de ~10 % de FPS (~55 contra ~60 en DX11). Estuvo activo desde 2026-11-28 (menos pop-in de edificios y gente a distancia); **apagado** desde 2026-11-29 porque ACUUpscale necesita D3D11 nativo. No conviven.

`dxvk.conf` (vive en `staging\dxvk\`, fuera de git; `dxvk-toggle` lo copia): `dxgi.maxDeviceMemory = 8192`, `dxgi.maxSharedMemory = 16384`, `dxgi.tearFree = True`.

## Desinstalar

1. `pwsh -File tools\dxvk-toggle.ps1 -Mode Off` si DXVK está activo.
2. Borrar de la carpeta del juego: `version.dll`, `dxgi.dll`, `ReShade.ini`, `ReShade.log`, `ReShadePreset.ini`, `ACUFixes\`, `reshade-shaders\`, `reshade-presets\`.
3. Devolver los videos de `backups\videos-intro\`, los `.forge` de `backups\forge-originals\` y, si se quiere, los demás archivos de `backups\`.

## Herramientas

Todo con `pwsh` (PowerShell 7). Las capturas usan Windows.Graphics.Capture (venv en `%LOCALAPPDATA%\acu-modding\venv`, paquete `windows-capture`); PrintWindow da negro con el juego.

- `tools/acu-run.ps1 -OutDir <dir> [-SpamKey ENTER] [-SpamSeconds 45]`: lanza el juego, pulsa una tecla cada pocos segundos, captura cada 6 s, arma `sheet.png` y avisa si el juego se cierra. Con ENTER y los videos quitados se está en partida a los ~70 s.
- `tools/acu-keys.ps1 -Keys "ENTER,WAIT2500,F13" [-Snap <png>]`: teclas con scancode real (DirectInput ignora el scancode 0). En los menús confirma ENTER, no Espacio. `PAN900*3000` mueve el mouse 900 px en 3 s (paneo de cámara). Se corta si el juego deja de tener el foco: nunca manda teclas a otra ventana.
- `tools/acu-click.ps1 -X -Y [-Wheel n] [-Snap <png>]`: clic o rueda en coordenadas de una captura de 1280 px de ancho.
- `tools/acu-visual-check.ps1 -Configs "<cfg>;<cfg>" [-Spot "x y z"]`: entra en partida, fija escena (teletransporte, día, despejado) y captura juego, menú de pausa y vista de águila con cada configuración. Pausa Ollama solo.
- `tools/acu-ab-framegen.ps1 -ConfigA <a> -ConfigB <b> -NameA <n> -NameB <n>`: alterna **una** opción con la cámara quieta, varios ciclos. Es la única comparación de grano que vale: entre configuraciones distintas la cámara acaba mirando a otro lado y el grano deja de ser comparable.
- `tools/acu-pause-check.ps1`: el menú de pausa por configuración, comprobando antes con `pos` que se está en partida y no en un menú que quedó abierto.
- `tools/acu-ab-eagle.ps1`, `tools/acu-state-probe.ps1`, `tools/acu-visual-reshade.ps1`: vista de águila en interior, lectura del log por estado (juego / pausa / águila) y separación de lo que pone ReShade de lo que pone FSR.
- `tools/nr/visual_metrics.py <carpeta>`: grano y temblor de las capturas, y avisa de capturas negras (una tanda entera salió negra por medir sin estar en partida).
- `tools/acu-ab.ps1 [-Steps "nombre:F14,nombre:F15"] [-SettleSeconds 35] [-OutCsv <csv>]`: con el juego en partida, cambia de preset por tecla (`PresetShortcutKeys`/`PresetShortcutPaths` en `ReShade.ini`), mide % de GPU y FPS WGC y saca captura F13 de cada variante.
- `tools/acu-test.ps1`: arnés con espera de inactividad y aborto si vuelve el usuario; `-NoUserGuard` solo si el usuario pide probar estando presente.
- `tools/wgc-snap.py <hwnd> <png>`: captura una ventana. Con DXVK la captura WGC sale lavada; para ver la imagen real usar F13 de ReShade.
- `tools/wgc-fps.py <hwnd> <segundos>`: cuenta cuadros WGC. Sirve para comparar, no como valor absoluto: lee ~0.63 de lo que muestra ReShade.
- `tools/build-hardcore.ps1 [-Deploy]`: pruebas de lógica + build del plugin con BuildTools 2026 (v145). Necesita las libs de CommonLibACU en `src/ACUFixes` (HEAD) y `Common_PluginSide` en `src/ACUFixes-v0.9.3` (ver `docs/RE-MAP-hardcore.md`, sección Build).
- `tools/build-upscale.ps1 [-Deploy]`: pruebas de lógica + build de ACUUpscale. `-Deploy` copia el plugin y las DLL de FidelityFX (de `ACU_FFX_DLL_DIR` o un build local del SDK) a `plugins\ACUUpscale-fidelityfx\`.
- `tools/acu-upscale-test.ps1 [-Deploy] [-Fsr "on;off"] [-AaMode n] [-Jitter "x y"] [-DumpFrame] [-Hunt] [-Resolution WxH] [-Stretching n] [-WindowMode n] [-FinalFsr "<opciones>"]`: arnés de ACUUpscale. Reinicia el juego si hace falta, entra en partida, prueba cada variante con capturas y FPS. `-DumpFrame` pide un volcado de entrada/salida de FSR durante un paneo y lo analiza. Pausa Ollama durante la corrida (lo reanuda si estaba corriendo). `-FinalFsr` deja escrito ese archivo de control al terminar, así el juego queda configurado.
- `tools/acu-fsr-jitter-check.ps1 [-Modes "<fsr>|<jitter>", ...]`: con el juego abierto, compara modos de FSR (fps, nitidez y estabilidad entre capturas).
- `tools/fsr-frame-dump.py <dir> <ancho> <alto> [--png]`: lee el volcado (`ACUUpscale-dumpframe.txt` lo dispara): diferencia entrada/salida, energía de bordes, alfa, error de reproyección con y sin vectores, y corrimiento medido por correlación de fase contra el vector medio. `--selftest` prueba el analizador.
- Secuencias del filtro neural: un número N (1-240) dentro de `ACUUpscale-dumpframe.txt` vuelca N cuadros seguidos (color de entrada `in`, movimiento, profundidad y `out`, la escena después del pase; el jitter de cada cuadro queda en el log). El NR corre dentro del puente sobre la copia que recibe FSR, así que no aparece en el volcado: con `hudless` `out` es igual a `in` porque el compuesto se dibuja después. Para ver el NR, reproducir la secuencia en el arnés. `tools/nr/nr_bridge_test.exe --seq <acu_nr_bridge.dll> <raíz nr> <carpeta> <ancho> <alto> <N> <salida> [reuse= reject= temporal= jit= intensity= net= network= frame_ms=]` reproduce esa secuencia por el puente y escribe `out<i>.raw`. `tools/nr/nr_seq_metrics.py <carpeta> <ancho> <alto> <png> nombre=<corrida> ... [--first N] [--count N] [--reuse nombre=N]` mide `added` (vibración que agrega el filtro), `edit_change`, `ghost` y el desglose por fase de `nr_reuse`, y guarda tiras de imágenes.
- `tools/img-shift.py <a.png> <b.png> x y ancho alto`: corrimiento entre dos capturas por correlación de fase en ese recuadro. `--bands <png>`: ancho de la franja negra de cada borde.
- `tools/acu-load-sampler.ps1 -OutCsv <csv> [-StopFile <f>] [-IntervalMs 250] [-ProcessName ACU]`: cada 250 ms anota lectura lógica del proceso (`GetProcessIoCounters`), lectura física del disco (toda la máquina), CPU por hilo, memoria y % de GPU 3D/cómputo. Sirve para otro juego con `-ProcessName`.
- `tools/acu-load-report.py phases <dir>` / `series <dir> <desde> <hasta>`: resume `samples.csv` contra las marcas de `events.csv` (una línea `unix_ms,nombre` por fase): por fase, o segundo a segundo con el momento en que se leyó el 50/90/99 % de los bytes. `--selftest` prueba el cálculo.
- `tools/acu-input-guard.ps1 -FlagFile <f> [-CloseAcu]`: hooks de teclado y mouse de bajo nivel; ignora el input sintético (bandera "injected") y, ante input real, escribe la bandera y cierra solo ACU. Probado en campo el 2026-12-03: un movimiento de mouse del usuario cerró el juego en medio de una corrida.
- `tools/test-load-tools.ps1`: prueba del muestreador y del guardián.
- `tools/tests/`: `parse-check.ps1` (sintaxis de todos los scripts) e `ini-file-check.ps1`.
- `docs/RE-MAP-hardcore.md`: direcciones y estructuras usadas por el plugin.

## Rendimiento medido (1440p, calidad máxima, RX 7800 XT)

| Modo | FPS (overlay de ReShade) |
|---|---|
| DX11 + ReShade con TurboGI | ~60 (GPU al 90 %) |
| DX11 sin efectos | ~69 |
| DXVK + LOD + ReShade | ~55 (90 % de DX11 según WGC) |

## Licencias

- Código propio (plugins, puente NR, herramientas, documentación e investigación): MIT, ver [LICENSE](../LICENSE).
- `third_party/fidelityfx-sdk-2.3.0`: AMD FidelityFX SDK, MIT (su `LICENSE.txt` va al lado).
- DLSSNR-RDNA3 (mochizuki0323) y dlssnr-pytorch (Mauri de Souza Meneguzzo): MIT. No van en el repo: `tools/nr` los clona y les aplica `tools/nr/*.patch`.
- ACUFixes (NameTaken3125) no publica licencia. No va en el repo (`src/ACUFixes/` se clona aparte); el código de acá solo incluye sus headers. Los plugins compilados enlazan su CommonLibACU, por eso no se publican binarios hasta tener permiso del autor.
- Pesos de la red neural: ni en el repo ni distribuidos; cada quien usa su propio archivo (`tools/nr/install_nr.py --weights`). Lo mismo los pesos destilados de `nr_small`, que salen de esa red.
- Shaders de ReShade: solo van los presets; cada shader con su licencia (NiceGuy CC0, iMMERSE y ZenteonFX según sus repos; `Clarity.fx` de BlueSkyDefender/AstrayFX no publica licencia).

Proyecto independiente, sin relación con Ubisoft, NVIDIA ni AMD. Assassin's Creed es marca de Ubisoft; DLSS, de NVIDIA; FidelityFX y FSR, de AMD.
