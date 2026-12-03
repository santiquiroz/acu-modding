# Contrato: `nr_rej` en el menú Insert

## Por qué

El rechazo de historial del filtro neural (`nr_rej=<0..4>`, 1 por defecto) solo se puede
cambiar editando `ACUUpscale-fsr.txt`. El menú (Insert) ya tiene nitidez, NR, red pequeña,
"Red cada N cuadros" e intensidad; falta el rechazo. Además los tres sliders float repiten
el mismo patrón (valor estático que no se pisa mientras se arrastra y escritura al soltar).

## Qué cambia (solo plugins/ACUUpscale/src/UpscalePass.cpp)

1. Helper nuevo en el namespace anónimo, antes de `DrawMenu`:

   ```cpp
   struct HeldSlider
   {
       float value;
       bool dragging = false;
   };

   // Returns true when the user releases the slider after changing it.
   bool DrawHeldSlider(const char* label, HeldSlider& slider, float current, float min, float max)
   ```

   - Si `!slider.dragging`: `slider.value = current`.
   - `ImGui::SliderFloat(label, &slider.value, min, max, "%.2f");`
   - `slider.dragging = ImGui::IsItemActive();`
   - devuelve `ImGui::IsItemDeactivatedAfterEdit()`.

2. `DrawMenu` usa el helper para "Nitidez" (0..1), "Intensidad NR" (0..2) y el nuevo
   "Rechazo de fantasmas NR" (0..4), cada uno con su `static HeldSlider` inicializado con
   su valor por defecto (`kDefaultSharpness`, `1.0f`, `1.0f`). Las variables que hoy
   guardan el resultado (`sharpReleased`, `intensityReleased`) quedan como
   `DrawHeldSlider(...) && enabled` (el slider se dibuja siempre; con `enabled &&`
   primero el cortocircuito lo ocultaría con FSR apagado); el nuevo:
   `const bool rejectReleased = DrawHeldSlider("Rechazo de fantasmas NR", reject,
   options.neuralReject, 0.0f, 4.0f) && enabled;`.
   El slider de rechazo va justo debajo de "Intensidad NR". El comentario actual sobre
   que el archivo solo se reescribe al soltar se mueve al helper (una línea).
   El slider int "Red cada N cuadros" queda igual.

3. `MenuChoice`: campo nuevo `float neuralReject;` al final. La llamada a
   `WriteControlFile` pasa `reject.value` y la condición que la dispara incluye
   `rejectReleased`.

4. `WriteControlFile`: después de ` nr_int=<valor>` escribe ` nr_rej=<valor>`
   (`choice.neuralReject`).

5. `IsMenuWord`: también `word.rfind("nr_rej=", 0) == 0`, así el menú reemplaza el valor
   viejo en vez de duplicarlo.

## Restricciones

- No tocar otros archivos ni el parseo de opciones (`nr_rej=` ya se lee con
  `FloatOption(words, "nr_rej=", 0.0f, 4.0f, 1.0f)` en `Options.neuralReject`).
- Sin comentarios de documentación salvo el de una línea del helper.
- No compilar ni correr git add/commit/push/checkout/reset/stash.

## Verificación (orquestador)

- `tools/build-upscale.ps1` compila y los tests pasan.
- En partida: el menú Insert muestra "Rechazo de fantasmas NR" bajo "Intensidad NR" con
  el valor de `ACUUpscale-fsr.txt`.
