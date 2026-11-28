Investigación de SOLO LECTURA (no edites archivos, no compiles, no corras comandos que modifiquen nada) del código fuente de ACUFixes en el directorio actual: un mod en C++ para Assassin's Creed Unity 1.5.0 (carpetas ACUFixes, ACUFixes-PluginLoader, ACUFixesLoader, CommonLibACU, DX11-BaseHook, ProxyOfTheVersionDLL, NewAnimations).

Objetivo: preparar el diseño de un plugin nuevo "Hardcore" para el Plugin Loader que aumente la dificultad (daño enemigo, salud, detección, agresividad de la IA, curas). Devuelve un informe en markdown con rutas archivo:línea de:

1. API del Plugin Loader: cómo se declara un plugin (exports, struct/versión de API, callbacks de inicio, de frame y de ImGui), cómo registra su menú en el menú Insert y cómo guarda/carga config. Cita el ejemplo mínimo más corto.
2. Mecanismo de parcheo de código: cómo se hookean funciones o parchean bytes de ACU.exe (estilo AutoAssembler, MinHook, AOB/patrones, direcciones fijas de 1.5.0) y cómo se resuelven las direcciones.
3. Clases y estructuras reversadas (CommonLibACU / ACU-RE) relacionadas con: salud de jugador y NPCs, aplicación de daño, combate (cantidad de enemigos atacando a la vez, frecuencia de ataque, armas de fuego), IA / awareness / detección (medidor de detección, notoriedad, estados de alerta), curas/medicinas, dificultad, NPCs/guardias/multitud. Para cada una: clase, campos con offset, archivo:línea.
4. Funciones existentes de ACUFixes que toquen esas áreas (por ejemplo "Unbreakable Disguise", control de clima, otros cheats) y cómo están implementadas: serán la plantilla.
5. Compilación: .sln, toolset/versión de Visual Studio, estándar de C++, dependencias (ImGui, MinHook u otras) y si un plugin puede compilarse como proyecto aparte.
6. Archivos de licencia o avisos de copyright (el repo no declara licencia en GitHub).

Separa lo confirmado leyendo el código de lo inferido. Si algo no existe en el código, dilo explícitamente en vez de suponerlo.
