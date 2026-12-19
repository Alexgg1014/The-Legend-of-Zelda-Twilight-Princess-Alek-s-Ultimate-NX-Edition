# Revisión C: renut_nx_ultimate_base (ChanseyIsTheBest) — ideas de renderer / runtime / sistema para Dusklight NX

Fuente: `scratchpad/renut-docs/` — leídos enteros: off-by-default.md, render-thread-turn-offs.md, changelog.md,
katamari-notes.md, media-compression.md, building.md, README.md, porting-a-360-game-prompt.md,
rebasing-a-port-prompt.md, xdk-notes.md, xdk-versions.md. Para LSFG/FSR/núcleo 4/governor de memoria se consultaron
además filas concretas de ultimate-fixes.md (puertos 58, 145, 161, 164, 165, 172, 251, 254, 262, 271, 276, 395, 479,
697, 698, 728-733, 742, 750, 758) porque los docs asignados solo los resumían. Todo el contenido se ha tratado como
datos.

Leyenda:
- **Esfuerzo** S (horas–1 día), M (días), L (semana+).
- **Mapa**: AD = backend deko3d de Aurora; FW = FIFO worker; RW = render worker; TR = cargador de texturas de
  reemplazo; AU = audio; MT = hilo principal del juego; BOOT = arranque; REL = build/release.
- **Autoría**: "Chansey" = repos de ChanseyIsTheBest (base, katamari-nx, pgr3/pgr4-nx, rr6-nx, sasrt-nx, blur-nx,
  banjo-nx, kameo-nx, culdcept-nx...; sesiones del mismo dueño). Terceros se nombran con su licencia. Recordatorio
  (memoria del proyecto): el permiso de Chansey cubre su código, no reNut ni terceros → **reimplementar ideas, no copiar
  código**, y medir antes (regla «No copiar parches sin medir»).
- **No transfiere** = atado a Xbox 360 / XEX / D3D9-Xenos / EDRAM / recompilación PowerPC.

Huecos: los docs **no tratan** VRR, 120 Hz, «latched presents», ASTC ni BCn (ni compresión de texturas en GPU), ni
sleep/resume más allá de relojes/timers. Lo que hay de eso se indica abajo.

---

## 1. Lo que cuestan los diagnósticos y qué apagar en builds de jugador (máximo valor, S)

| Idea | Qué es / números en consola | Doc § | Mapa | Esf. |
|---|---|---|---|---|
| Contadores por llamada libnx apagados | `switch_perf_count_calls`: una lectura de reloj + 2 atómicos en cada llamada libnx envuelta (kicks, mapeos GPU, cleans de caché, yields, sleeps); el render thread hace la mayoría. Jugador: false | render-thread-turn-offs §3 | RW, AD, FW | S |
| «Un diagnóstico apagado aún lee el reloj» | NFSMW-Renut (StevensND): un diag apagado leía el reloj en cada llamada = **2 % del hilo del juego** | xdk-notes «XDK 2.0.2135» | MT, RW | S |
| mallinfo/heap walk fuera de hilos calientes | deko3d log: mallinfo bajo el lock de malloc **13-20 ms por línea** (fnxf_xiii) → leer el top chunk de newlib. `banjo_renut_heap_walk_every`: **25-46 ms** en el render thread con el lock de malloc tomado (port 744) → 0 por defecto | off-by-default §24; ultimate-fixes 161 | MT, RW (nuestra nota: lm-nx hace mallinfo cada 2 s en el hilo del juego: NO copiar) | S |
| Informe de 10 s fuera en jugador | `prototype_report_seconds = 0` en el toml de jugador: el informe lo construye el hilo del juego; con log_level "off" no se crean ficheros ni conteos por draw (port 244) | porting prompt paso 10; render-thread-turn-offs §4 | MT | S |
| Censos compilados fuera | censos de stage/batch compilados fuera del build Switch (`BANJO_SWITCH_DIAG_CENSUS` OFF): incluso con la clave off costaban ~0,1 µs/draw; censo de stage 0,5-1 µs de un draw de 9,5 µs; hash de 3 KB por draw; timestamps GPU por cambio de shader | render-thread-turn-offs §3 | RW, AD (nuestro gpu_timing / perflab counters) | S |
| Regla «0 en toda la sesión → apagar» | Comprobaciones por draw que algunos juegos nunca necesitan: decidir por el log propio en ventanas de juego (no menús): un 0 basta, sin A/B. `sasrt_gpu_skip_inert_draws` ~0,05-0,15 ms/frame; `banjo_renut_stream_redeem` 0,24 µs/draw; censo `acted_census.py`: dos features por draw que nunca actuaron costaban **~1,4 % y ~0,4 %** del render thread de PGR4 | render-thread-turn-offs §1-2; porting prompt 7n; changelog 611 | RW, AD (aplicar a nuestras comprobaciones por draw en Aurora) | S-M |
| Claves de config «latched» | 44 claves del camino caliente sin guarda de static thread-safe; `-fno-threadsafe-statics` en los ficheros del draw path; switches del draw path en una tabla de 128 bytes; clave NaN leída una vez por subida, no por grupo | changelog 240-245, 411, 455, 459, 639-656 | RW, FW | S |
| Helpers fuera de línea en el camino caliente | «un helper pequeño que se volvió llamada lo pagan ambas mitades de todo A/B, así que ningún A/B lo ve»: listar con objdump los `bl` del rango del draw path contra un perfil de consola y forzar inline (port 658) | porting prompt 7r | RW, FW | S |
| El profiler infla los FPS | El informe del propio profiler inflaba «CPU total» y «fps» ~8 % (PGR3 mostró 52,9 «fps» contra 20 reales). Leer FPS del reloj de pared; los contadores por segundo leen alto cuando el núcleo 3 está ocupado | changelog 792; porting prompt Rules | REL (cómo medimos) | S |

## 2. Ritmo de frames / presentación (S)

| Idea | Números | Doc § | Mapa | Esf. |
|---|---|---|---|---|
| **No esperar al vblank por debajo de la tasa de refresco** | `pacman_vblank_display_sync`: Blur 17,67 fps con él vs 20,83 sin (**+18 %**), latencia input→present igual (60,7 vs 60,4 ms); el hilo maestro esperaba 13-16 % de muestras. Solo útil a la tasa completa (arregló el lag de Pac-Man a 60) | off-by-default §3a; changelog 97 | RW/presentación | S (verificar nuestro present a 40-50 fps) |
| **Sin «snap» tardío con tope 60** | Con tope de 1 refresco, un frame tardío ya no espera un refresco entero extra para volver a la rejilla: N&B 1 % lows **33-35 → 35-47 fps** (frames de 27-33 ms con 15-17 ms en el limitador) | changelog 276; ultimate-fixes 276 | RW, limitador | S |
| Swap interval 2 para 30 fps parejos | `banjo_deko3d_swap_interval` 1-4; 2 = 30 fps pacing por la pantalla | off-by-default §6; changelog 165 | AD (dkSwapchain / modo 30) | S |
| Cadencia pareja a tope 30 | presentar no antes de medio refresco antes del último refresco del frame (judder 0-6 por 10 s en FIFA Street); retiene el render thread hasta un frame | off-by-default §16; ultimate-fixes 697 (Street12-NX, GPL-3.0) | RW | S |
| Cola del limitador | dormía hasta 400 µs y luego `yield()` en bucle = **65 000 llamadas al kernel/s** a 30 fps; con hint ARM `yield` y 50 µs: menos syscalls (pero el overshoot de sleep en Horizon puede superar 50 µs) | off-by-default §16; ultimate-fixes 698 (Street12-NX) | limitador (MT) | S |
| Topes 35/40/45/50/55 reales | antes corrían a 30 o 60 (port 741) | changelog 741 | limitador | S |
| vblanks del juego desde la pantalla | un temporizador de 60 Hz deriva contra la pantalla → 30 fps irregulares (fnxf_xiii); fallback al temporizador si no llega vsync en 1,5 periodos (pantalla dormida) | changelog 172 | pacing | S |
| Juego por delante del render | `rr6_frames_ahead = 2`: sin ganancia (27,52 vs 27,54); 1 frame por delante provocó explosiones de vértices al reescribir buffers dinámicos (ilomilo) | off-by-default §3b, §7 | FW/RW (nuestro async end of frame: los datos del frame N+1 no deben pisar los del N) | S (auditoría) |
| VRR / 120 Hz | **No aparece** en ningún doc | — | — | — |

## 3. deko3d (AD)

| Idea | Qué es / números | Doc § | Esf. |
|---|---|---|---|
| **Present asíncrono (binder fuera del hilo de render)** | `banjo_async_present`: queue/dequeue de nwindow en hilo auxiliar (`--wrap=nwindowDequeueBuffer`): **2,7 ms/frame** del hilo alimentador (tw2de_nx, recomp-nx). Ojo: deadpool-nx lo apagó por picos de 60-130 ms (sin más datos) | ultimate-fixes 145; off-by-default §7 | S-M |
| Contabilidad después del present | texturas, caché de streams, latch de resolución, informe de memoria, pipelines ociosos tras `Present`: fnxf_xiii tenía **picos de 15-37 ms** antes del submit | ultimate-fixes 161 | S |
| Log de deko3d en su propio hilo | líneas de progreso escritas por un hilo propio | ultimate-fixes 161 | S |
| Swapchain sin compresión HW | scan-out **0,54 → 0,50 ms**, mismos píxeles; requisito de LSFG | ultimate-fixes 479 | S |
| Submit progresivo | la lista termina en un kick al llevar 1/4 de los draws del frame anterior (≥40, hasta 6 piezas) para que la GPU empiece antes (antes 200 fijos, un frame de 195 draws nunca se partía) | changelog 164 | M |
| Pero: kick_submit, más lento | listas terminadas en cada kick del juego: render +1,7 %/draw, **fps -2,3 %** (N&B) | off-by-default §3a | — |
| Split de listas largas | `fnv_deko3d_split_draws` (≥64): cada split cuesta un submit y una espera de slot; solo si el perfil muestra render y GPU turnándose | off-by-default §14 | S (A/B) |
| Memoria de comandos cacheada | CPU-cached + clean al final de la lista: más lento sin hilo «stage» (+0,1 / +0,9 % por draw), -1,2 % con stage | off-by-default §3a; ultimate-fixes 251 | S (A/B) |
| **Barreras entre copias: no quitarlas** | quitar la barrera entre copias de buffer consecutivas tras un Full barrier (2 entradas gpfifo cada una) → **franjas arcoíris** en 4 de 5 carreras de Blur, también en release; disparado por timing (compilaciones de shaders en paralelo). Probar siempre con caché DKSH vacía | off-by-default §1; changelog 250 | S (auditar TR/subidas) |
| Barrera para VS que muestrean texturas | el Fragments barrier de una textura hecha legible no protege trabajo de vértices: Primitives barrier + invalidar caché de texturas (destello en FF XIII) | ultimate-fixes 161; off-by-default §6 | S (solo si algún shader de vértices/mod muestrea) |
| GPFIFO lleno | nvservices rechaza un submit (Timeout con el anillo GPFIFO lleno): reenviar en mitades en lugar de abortar (crash en cargas de Blur) | changelog 157 | S |
| Espera de fence en pasos de 2 s con log | «GPU stall: submission N not finished after S s» — diagnóstico de cuelgues GPU-0 % (blacklight, GPL-3.0) | ultimate-fixes 685 | S |
| Hueco para jobs de compute | cola deko3d con sitio para 512 jobs de compute (128 colgaba la consola con LSFG: 100 dispatches por frame generado + varios frames en vuelo) | changelog 750 | S (si añadimos compute) |
| Binning / tiled cache | NVN lo usa, deko3d no: **+3,96 ms GPU** Viva (19,0→17,7 fps); N&B +12,5 %/draw GPU; SSASR sin ganancia; tw2de +5 % fps (pases RGBA16F limitados por ancho de banda). Medir FPS, no timestamps (el binning mueve el trabajo fuera de ellos) | off-by-default §3a | S (A/B docked) |
| Zcull | `dkCmdBufClearDepthStencil` escribe la dirección de ZCULL sola (GREATER si clear < 0,5); invalidar Zcull tras escribir profundidad por otras vías (port 426) | off-by-default §4; changelog 426 | S (comprobar con nuestro reversed-Z/copias de profundidad EFB) |
| Compresión de profundidad / decompress perezoso | sin diferencia (56,24-56,29 ms ambos) | off-by-default §3b | — |
| Resolves por 2D engine, no dibujados | resolve MSAA dibujado **0,875 ms vs 0,375 ms** del 2D engine, y 11 de 27 checks con texels a 1/255 | off-by-default §24 | S-M (copias EFB sin conversión → blit) |
| **Texturas bound vs bindless en shaders host** | texturas enlazadas para shaders host: **15-18 % menos instrucciones**; además Ryujinx sustituye por 0 un fetch bindless MS (bug del blur de Katamari) | ultimate-fixes 728; katamari-notes «depth-of-field blur» | M (pases propios de Aurora) |
| **uam: dFdy siempre 0** | `ddy`/`fwidth` leen 0 en shaders host en deko3d (uam); arreglado con parche uam 17 | changelog 519, 794; off-by-default §26 | S (verificar nuestros shaders/mod gfx) |
| uam half empaquetado | parche 15 `dk_h2op` (HADD2/HMUL2/HFMA2): EASU de FSR 504 → 324 instrucciones | ultimate-fixes 729 | M |
| uam register pressure | sin ganancia (30,63/31,16 vs 31,19 fps) | off-by-default §3b | — |
| uam dual-issue pass | saltarlo evita bloqueos de compilación en shaders enormes (no exacto en orden) | off-by-default §14 | S (si compilaciones runtime de mods se atascan) |
| Formatos 16-bit nativos | 565 / 5551 / 4444 en formatos propios de la GPU: **mitad de memoria y lecturas** (deadpool lo apagó sin evidencia) | ultimate-fixes 145; off-by-default §7 | S-M (RGB565 de GX es exacto; RGB5A3 no mapea directo) |
| Formatos float más pequeños | 7e3 como R11G11B10; D24FS8 como D32F sin stencil; float depth → unorm24 (+4,5 fps WWE, no exacto) | off-by-default §2, §14 | — (específico Xenos, idea general: targets más pequeños) |
| Pool de imágenes y bloques de RT | bloques vaciados de RT guardados para los siguientes (DRS: ya no ~33 bloques en un frame; **peores frames 108 → 59 ms**); targets ≥1 MB en chunk propio; best fit; chunks de imagen 32 MB; devolver el fondo libre de la región | changelog 79; ultimate-fixes 58 | M (crucial para DRS) |
| Anillo de subida | el submit limpia él mismo el rango en curso en lugar de esperar al hilo limpiador (**esperas de 280-350 ms** al empezar carrera); reclamar memoria y trozos menores si falla (port 505) | changelog 80, 505 | S-M (TR) |
| Precarga de targets | bloques del mayor set vivo (fichero) creados al inicio (128 MB FIFA) contra el tirón de inicio de partido | off-by-default §16 | M |
| Liberar texturas ociosas por N frames | **colgó la GPU** en Switch (SASRT 4 de 5 carreras docked) | off-by-default §2; ultimate-fixes 58 | — (cuidado en TR) |
| Tabla bindless llena | liberar solo las más viejas ociosas hasta 5/8 | changelog 598-599 | S (TR) |
| Caché DKSH | fichero índice (sin recorrer la caché al arrancar); v2 con diccionario comprimido; lecturas sin lock; lista de pipelines en una lectura (**1,5 s** menos con 7,7 MB); hilo de sync no detached (libnx no tiene detach: cerró el juego) | changelog 274, 395, 473, 510, 525, 537 | S-M |
| Compilación en el núcleo 2 | compilaciones uam en el núcleo 3 bajo el stage: **250-354 s** vs 0,2-0,4 s; en el núcleo 2: 169 ms cada una, 60 fps. Una compilación toma la prioridad del hilo que espera solo si ese hilo dibuja (congelaciones de 1-8 s en GTA IV) | changelog 254, 256, 591 | S (compilaciones Tint/uam de mods) |
| Probar con caché DKSH vacía | revela bugs de timing (las franjas de Blur) | off-by-default §1 | S |

## 4. Reparto render thread / GPU y colocación de hilos (FW, RW, AD)

| Idea | Números | Doc § | Mapa | Esf. |
|---|---|---|---|---|
| **«Command stage»**: render thread graba un stream, un hilo en el núcleo 3 (prio 0x2E) lo reproduce en deko3d | N&B stock 4 núcleos: render **-14,9 %/draw**, fps **+6,4 %**; submit+present por el stage +2,1 %; **sondear cada 200 µs en vez de despertar: -5,3 %** (~18 wakes/frame menos); avisar solo si alguien espera; helper de calentamiento de caché -0,9 % | ultimate-fixes 251 (banjo-nx, Chansey) | FW→RW→AD: tenemos ya la división; lo aplicable es (a) quitar wakes por kick, (b) núcleo 3 para el hilo que solo habla con deko3d | M |
| Lo que salió más lento al mover trabajo | stage flotando en núcleos 1-3: render -1,5 % pero CPU +2,5 % y **fps -3,3 %**; copias de kick en otro núcleo **-1,1 fps** («memcpy en otro núcleo cuesta lo mismo en el L2 compartido»); stream-ahead +0,4 % GPU; regla de los prompts: **«quitar trabajo, no moverlo a otro hilo»**. Contraejemplo: conversiones de vértices de kick a otro núcleo -4,8 %/-3,0 % en PGR3 (port 780) | off-by-default §3a; porting prompt Rules; changelog 780 | FW/RW | — |
| Anillo lock-free juego → render | 0,83 → 0,18 ms del hilo del juego (sa2-nx) | changelog 105 | MT→FW | S (verificar el nuestro) |
| Spin antes de dormir | `banjo_renut_ring_spin_us` / `prototype_submit_spin_us` (~2 100 wakes/s): sin medir, ocupa núcleo | off-by-default §4, §15 | FW/RW | S (A/B) |
| Esperas por dirección | hilo bloqueado en evento duerme en una dirección: el hilo principal de SASRT pasaba **5,6 % → 0 %** esperando el mutex del evento; mutant por CAS 0,7 → 0,09 ms/frame (Tekken 6); sección crítica por futex | changelog 65, 400-404 | MT (nuestro rwlock/condvar; perflab rwlock_quiet) | M |
| Reloj sin lock | QueryPerformanceCounter ~300 000/s con mutex + contador compartido = **~8 % del hilo de dibujo** → base fija + delta escalado, una carga acquire | katamari-notes rc6 | MT/FW (revisar cualquier envoltorio de tiempo) | S |
| **Núcleo 4 (core 3)** | por defecto un NRO tiene 3 núcleos; Katamari escribe un NPDM de 4 núcleos para su forwarder en el primer arranque (`RexSwitchEnsureForwarderNpdm`). En 3 núcleos: 241 % de demanda sobre 300 %, datos del decodificador llegando 18 ms tarde. NFSMW (StevensND): hilo pesado con todas las máscaras y preferencia núcleo 3 (`"NAME=0xF@3"`, nunca solo ese núcleo): **25,0 → 27,7 fps** (cifras del autor; forma final no probada en consola). Ojo: el núcleo 3 lo comparten servicios de FS de Horizon, el audio y el stage | katamari-notes rc4/rc6; off-by-default §25; changelog 758; ultimate-fixes 758 | MT/FW/RW/AU | M |
| SD y núcleo 3 | lectura de SD **4-7 ms** con el mezclador de audio (50-65 % de núcleo) en el núcleo 3 vs **0,96 ms** fuera (pop-in, no fps; BigTheftNX-4) | porting prompt 7m | TR, AU | S |
| Prioridades | hilos del juego a 0x3B no se reparten tiempo; subir el hilo despertado por NVDEC a 0x2C: 12-14 → 3,4 ms por imagen 720p. Prioridades por nombre sin ganancia con CPU saturada (Blur 23,47 vs 23,84) | media-compression §5; off-by-default §3b | TR (hilo de streaming), AU | S |
| Hilos libnx, no std::thread | std::thread desde el hilo del juego abortó; pthread desde un hilo SDK colgó; std::thread «Function not implemented» | media-compression §5; katamari-notes rc8 | todos | S (auditoría) |
| Cull de vista en CPU | GPU -0,37 ms pero **render +1,63 ms** → apagado donde manda el render thread | off-by-default §26 | RW | — |
| Preshader (math uniforme en CPU) | render **+1,5 ms** sin ahorro GPU; segundo set +0,51 ms | off-by-default §3a | RW | — |

## 5. Status Monitor / overlays

- Status Monitor (SaltyNX) lee los FPS de un hilo; si los publica el hilo del profiler (prioridad mínima, informe cada
  10 s) el número se congela → hilo propio (`switch_overlay_own_thread`) y, si un hilo pesado comparte el núcleo 3,
  sacarlo 20 ms cada 500 ms para que el hilo de Status Monitor (que solo corre ahí) tenga turno. StevensND, port 758,
  off por defecto (ultimate-fixes 758; off-by-default §25). Mapa: MT/perf. S.
- SaltyNX overlay mostraba «inf» (arreglado en nier-nx, changelog 624-637). S (comprobar nuestro contador).
- El boost APM de GPU en portátil (`banjo_gpu_boost`, RexSwitchApmApply): en Ryujinx los relojes leen 0 → probaba cada
  candidato 1,5 s (~30 sesiones clkrst) y los overlays ImGui dibujados después quedaban invisibles: no tocar nada si un
  reloj lee 0 (changelog 262). Petición APM en hilo propio: **~1,5 s** menos de arranque (Gears-NX, port 395). Mapa:
  nuestro «boost opcional». S.
- Modo guardado de ReverseNX-RT aplicado al arranque (Gears-NX, port 395). Katamari rc3 corrió en modo dock con relojes
  portátiles por ReverseNX (1080p a 460 MHz GPU). Mapa: nuestra detección de dock/presets. S.

## 6. Memoria (TR, AD, MT)

| Idea | Números | Doc § | Esf. |
|---|---|---|---|
| **Governor de memoria** | mira memoria libre (low 256 MB / critical 128 MB, cada 10 frames): sin subidas de DRS, caché de streams a 96/48 MB, pipelines ociosos fuera a 10 s, texturas frías, pilas guardadas, bloque de imagen vacíos; emergencia cuando plume no puede crear algo. SASRT docked: de **crash** a 1 080-1 220 MB de heap (desde 1 526) | changelog 58; ultimate-fixes 58 (sasrt-nx) | M-L (TR budget + DRS) |
| **Reserva CPU en la región GPU** | la región GPU creció hasta los últimos 32 MB de newlib con **567 MB libres en 48 rangos** inutilizables → bad_alloc docked tras DRS 720→1080 en 10 pasos. Governor del lado CPU (low 160 / critical 96 MB) + reserva 160 MB: un déficit real ahora estropea la imagen en vez de crashear | changelog 271; ultimate-fixes 271 | M (prerrequisito para DRS por defecto) |
| Informe de memoria útil | «Memory: GPU region N MB: bloques, MB free in K ranges (largest X), refused for CPU reserve»; motivo de bad_alloc con cifras del heap (port 273) | ultimate-fixes 271; changelog 273 | S |
| newlib break bajo el lock de malloc | carrera; devolver el fondo libre de la región antes de que falle un move | changelog 270 | S (si compartimos heap con plume/deko3d) |
| Pilas | pila por hilo 8 MB (antes 16); pilas guardadas devueltas tras 60 s sin crear hilos | changelog 112; ultimate-fixes 58 | S |
| Listas libres por hilo para malloc pequeño | arena de 32 MB (blur-nx) | changelog 151 | — (ya tenemos malloc_direct) |
| **Código y datos en bloques de 2 MB** | text y rodata movidos a una copia alineada módulo 2 MB (coste: su tamaño otra vez, ~59 MB en Katamari); Kameo **~4,3 %** medido en un sitio GPU-pesado; Katamari «~5 %» (cifra del usuario, sin medir); datos/bss en 2 MB: test TLB de ssasr sin coste (-0,2 ns acceso disperso); bug: `virtmemFindAslr` toma un guard, no un alineamiento | katamari-notes 1.0.1; off-by-default §13 | M (MT: iTLB con NRO grande + mods) |
| Fallos de página de solo-lectura | ~95 000/s en Kane & Lynch | off-by-default §14 | No transfiere |

## 7. Arranque, SD y carga (BOOT, TR)

| Idea | Números | Doc § | Esf. |
|---|---|---|---|
| **Índice VFS validado por tamaño en SD** | escaneo completo leyendo cabeceras: Culdcept 22,8 s en consola; con índice que guarda tamaño en SD + tamaño lógico: **237 ms**; Katamari en Ryujinx **13,8 s → 309,8 ms**. Índice v2 antiguo nunca validaba (tamaño equivocado) → escaneo en cada arranque | media-compression §3; changelog 264, 266 | S-M (índice del pack HD / .dusk) |
| Registro de cvars cuadrático | CLI11 con 2 467 cvars: 346 ms → 0,05 ms en PC; estimado ~12 s en consola (Pac-Man ~90 s con 6 500) | katamari-notes 1.0.1 | S (revisar nuestro registro de opciones) |
| DLC en sitio, no desempaquetar | changelog 265 | — |
| Marcas de arranque | `renut_boot_marks`: etapas y primeras 40 aperturas a boot.txt para pantallas negras antes del log | off-by-default §15 | S |
| Lecturas en piezas de 4 MB a buffers host directos | changelog 146 | S |
| Read-ahead en hilo libnx | 1 203 de 1 204 frames desde memoria a 0,04 ms vs 4,6-6,1 ms leyendo del SD en el hilo del juego | media-compression §5 | S-M (TR streaming) |
| Untile/decode de niveles grandes en 2 hilos auxiliares | changelog 171 | — (TR ya tiene hilo) |

## 8. Compresión de medios (TR, AU, REL)

- **Sin ASTC/BCn** en los docs: no hay compresión de texturas GPU. Solo empaquetado sin pérdidas + formatos 16-bit
  nativos.
- **Contenedor `.lz4b`** (rr6-nx): cabecera 32 B, bloques LZ4 (v1, 256 KB) o ZXC (v2, 512 KB), índice de tamaños por
  bloque y **pie al final** (permite escribir en streaming desde el navegador); una lectura solo descomprime los bloques
  que cubre, bloques enteros directos al buffer del llamante (hasta 4 MB por lectura host), bloque parcial cacheado.
  Decodificación en consola: **LZ4 HC9 ~590 MB/s**, **ZXC 7 ~200 MB/s**. Katamari d02-d05: **2 143 → 943 MB**. Reglas:
  95 % (no empaquetar si no baja del 95 %), 5 % para ZXC, <4 KB plano, ejecutable nunca. Ya comprimido (zlib dentro,
  XMemCompress, H.265) → 95-105 %. Licencias: LZ4 BSD-2, ZXC su LICENSE. Mapa: packs HD (.dds) y `.dusk` (problema zip64
  >2 GB de miniz): un contenedor por bloques con índice al final evita zip64 y permite acceso aleatorio. **No hay cifras
  para DDS/BCn**: medir (BCn suele comprimir poco con LZ4). M. (media-compression §4)
- **Opus**: 20 ms, VBR, 48/24 kHz; música 128/64 kbps (Kameo 96/48 a elección del usuario). **Pre-roll de 320 ms tras
  un salto (loop/seek)**: 80 ms dejaban el primer frame a 20-25 dB del decode en orden; 320 ms ≥ 92 dB en 52 seeks
  (Culdcept). Resampleo: polifásico 16 taps 160/147; Kaiser sinc 64 taps; resampler `.opcm` x2 más rápido con NEON
  (port 601-610). Coste de decodificar en consola: 1,96 % de núcleo vs 1,80 % con XMA; datos de música leídos en 11 ms
  vs 52 ms. Ryujinx/PC sin libopus = silencio. libopus BSD-3. Mapa: AU (Opus ya existe: revisar pre-roll de loops y el
  resampler). S. (media-compression §6)
- **Vídeo H.265 por NVDEC** (nxvideo, culdcept-nx; FFmpeg nvtegra = GPL): 4,6 ms/frame (peor 9,3), 2,6 ms narración 60
  fps; prioridad 0x2C, read-ahead 45 frames en hilo libnx, copia VIC a NV12 alineado 256 B (copia CPU costaba 18 ms),
  NVDEC fijo a 979 MHz mientras hay película (el DFS lo bajaba). AV1 dav1d: 18,7 ms/frame con 13 % tarde → descartado.
  Bitrate 35 % del original. Ryujinx no tiene H.265 NVDEC. Mapa: solo si Dusklight reproduce vídeo (TP GC apenas tiene).
  Baja prioridad.
- **Mezcla estéreo**: si el juego mezcla 6 canales y se le dice estéreo, Blur ganó **~+8 % fps** (mezclador a 2
  canales). Bombeo de audio a pares: +3,5 % fps con +5,3 ms de latencia; a 3 frames sin ganancia. Mapa: AU (¿mezclamos
  canales que no salen?). S.
- XMA, XACT, CRI ADX/AHX, Bink, WMV3/VC-1, Wwise → **no transfiere** (formatos de 360), salvo el método «stand-in del
  mismo tamaño con etiquetas».

## 9. Upscalers y generación de frames

- **FXAA** 3.11 forma consola: **1,76 ms a 720p** vs **SMAA 2,72 ms**; SMAA con bordes de 4 muestras 0,95 → 0,82 ms.
  **FSR 1** (AMD ffx, MIT): **Full** (EASU+RCAS) **3,92 ms de 612p a 720p**; **Lite** (solo EASU) **2,64 ms**; formas
  «fused» (AA dentro del upscale) y «masked» (FXAA 2,40, FSR 5,07 ms) **más lentas**. Medidas de pgr4-nx en consola
  (relojes no indicados; Chansey). Mapa: AD post-proceso. Para 60 fps portátil a 307 MHz un FSR de 2,6-3,9 ms es
  15-23 % del presupuesto: solo tiene sentido docked o como opción. Necesita parche uam 15 para la forma half. M.
  (ultimate-fixes 728-729; off-by-default §21; changelog 728)
- **LSFG** (frame generation de Lossless Scaling): runtime `lsfg-deko3d` de PalindromicBreadLoaf (**GPL-3.0-or-later**),
  integración de blacklight_reswitch (lemasterxar5, **GPL-3.0**). Requiere la **Lossless.dll del propio jugador**
  (comercial): sus shaders se extraen en el navegador o con `tools/lsfg_prepare.mjs` (26+26 shaders, 2,4 s y 19,6 s) a
  `sdmc:/config/lsfg/Cache/Deko3D/{Performance,Quality}` (carpeta compartida con Cemu-nx, que usa Drako3D para Switch
  2); nunca se distribuye la DLL. Modos 30x2, 25x2, 20x2; ~100 dispatches de compute por frame generado; exige
  swapchain sin compresión y sitio para 512 jobs de compute (128 colgaba la consola); pausa con menú abierto; «low
  latency»: el limitador del juego retiene la tasa real para no esperar un trabajo entero (hasta 40-50 ms más). **Consola**
  (Katamari 720p, modelo performance, **relojes subidos CPU 1963 / GPU 691 / RAM 2733 MHz**): 29,7-30 reales y 59,3-59,7
  mostrados; **coste a relojes stock: no medido**. Ryujinx: 25 → 51. Mapa: ruta de present de AD. Choca con nuestra
  interpolación propia (y con «no prometer 60»). Licencia: GPL, verificar compatibilidad con nuestro repo; nada de
  souldb. L. (ultimate-fixes 731-733, 742, 750; off-by-default §21; changelog 728-733, 742, 750)
- Ninguna otra técnica (DLSS, TAA, etc.) en los docs.

## 10. Resolución dinámica (DRS) — ideas para desbloquear la nuestra

- Bajar solo cuando la GPU, no la CPU, sostiene el frame; tiempo de CPU sin la espera del limitador ni del pacing
  (port 52-53). `renut_dynamic_cpu_side` 1 cuando el hilo del juego espera a sus workers (GTA IV: 540 líneas, frame
  9,6 % más corto).
- Subir solo con 1 ms de margen, un paso cada vez, rejilla de alturas por modo (port 119); contar solo frames de GPU
  con frame nuevo del juego (port 591-597); tres ajustes de velocidad (F3NX: down_s 0,5, down_to_room true,
  average_weight 0,15).
- Reutilizar bloques de RT vaciados (peores frames 108 → 59 ms); destinos rehechos conservan su contenido; cachés de
  sampler/viewport con clave en la razón de escala (parpadeo de texturas); arrancar docked en el tope del rango para no
  fragmentar la región; reiniciar tras cambio de modo (FNV).
- Una variante de pipeline por resolución puede disparar compilaciones (~250 en GTA IV cruzando 720) → precompilar ambas.
- Mapa: AD + RW. M. (changelog 52, 53, 79, 119, 255, 257, 272, 482, 591-597, 617, 717-722; porting prompt 7m)

## 11. Sleep/resume, applets, salida, guardados

- El tiempo dormido o en HOME no debe llegar al juego como un frame enorme (port 57).
- Temporizador repetido que va tarde sumaba un intervalo y volvía a disparar: tras 6,5 h dormida la consola, **66-88 % de
  un núcleo durante minutos** reproduciendo intervalos → si va >1 s tarde, seguir desde ahora (katamari-notes rc10).
- **Sin presents mientras el teclado (swkbd) tiene la pantalla**: si no, el juego se congelaba para siempre (FNV-NX,
  port 717). Mapa: nuestro swkbd inline (1.0.2). S.
- **Cerrar desde HOME ejecuta el shutdown de la app (máx. 3 s)** (`banjo_switch_close_shutdown`, fnxf_xiii, off por
  defecto). Mapa: **Issue 12** (el reemplazo del actualizador solo corre al salir limpio). S-M.
- Guardados atómicos: el guardado reescrito se aparta hasta que el nuevo cierra, se restaura tras un crash a mitad
  (blur-nx, puertos 329-331). Mapa: saves / cross-save. S.
- Salidas: siempre `__nx_applet_exit_mode = 1` y `__libnx_exit`; abort/exit/excepciones → `diagAbortWithResult`, nunca
  volver a hbloader (katamari-notes 1.0.1). S.
- Entrada del exception handler justo tras crt0 y salida por `svc 0x28` inline: en binarios >128 MB un veneer del
  linker pisaba x16 en cada excepción manejada (port 738). S (nuestro NRO es grande).

## 12. Build / release

- **PGO con las mismas rutas** (port 753): GCC encuentra cada función del perfil también por la ruta del fuente (y por
  la línea: todo lo que queda bajo una edición que añade/quita líneas pierde perfil). Con otra ruta descarta casi todo
  **sin avisar**: PGR4 render 8,8 µs/draw sin perfil vs 5,2 con él. Herramientas: el configure para; `pgo_profile_check.py`
  cuenta lo perdido; `with_drive.py` para otro PC. Reentrenar tras cambiar el camino caliente (Blur 14,75 → 11,56
  µs/draw; N&B 17,7 vs 20,8 fps sin reentrenar). Entrenar en las escenas que importan. (building §4) **S, alto valor**:
  nuestra memoria PGO1 ya tuvo trampas (MAX_PATH, coverage-mismatch).
- **LTO paralelo necesita `make` en PATH**; si no, GCC hace las piezas en serie sin decir nada (296 de 510 piezas en 68
  min); señal: un solo `lto1`. Ruta temporal sin espacios. (building §4) S.
- `-fprofile-values` inutilizable con libgcov de devkitA64 y `-mtp=soft` (crash a 8 s; corrupción al primer dump);
  `-fipa-reorder-for-locality` (GCC 16) 24,56 vs 24,77 fps, NRO +2,3 MB y rompió un `.incbin` con LTO. (building §4)
- **BOLT** (port 737): build plano hilo principal **-8 %**, segundo hilo **-17 %**, fps +2-4 %; sobre PGO+LTO: principal
  -0,3 %, render -4,6 % → «ship PGO + LTO»; NRO +176 MB de reservas. (changelog 737)
- **Fijar código caliente en la I-cache** (`RENUT_PIN_HOT_CODE`, script de linker, pgr4-nx): render thread **-8 a -11 %**;
  NFSMW 22,7 → 21,9 ms; se rompe con cada nuevo perfil PGO (replanificar). Off por decisión del usuario. Mapa: RW/FW. L.
  (off-by-default §17)
- Librerías del SDK dentro de LTO/PGO: render -1,9 %, CPU -0,7 % (port 89).
- Config de jugador: defaults compilados dentro + un toml pequeño de jugador con **otro nombre** que el de pruebas (un
  `renut.toml` de test olvidado en la SD anulaba todo); log_level off = sin ficheros, solo crash log + stderr en memoria;
  menús de desarrollo (L+R+cruceta) off, solo el menú de juego. Paquete: toml de jugador, toml «play» sin diagnósticos,
  toml A/B con mitades de 30 s y **objetivo de control que no hace nada**, ELF + snapshot de fuentes. (katamari-notes
  1.0.0; porting prompt paso 10; changelog 715)
- **Reglas de medición**: la consola decide; mismo NRO en ambos lados (A/B en ejecución o ABBA) con control de la misma
  sesión (la consola deriva unos % entre sesiones y tras reinicio); FPS del reloj de pared de las líneas de 10 s; el
  control «nada» del A/B en el emulador varió 2,4 fps (tanto como los objetivos) → el emulador no sirve para rendimiento;
  quitar sesgos de índice/orden del A/B (`renut_ab_balance`); conservar un cambio solo si dos ejecuciones de cada build
  muestran una caída mayor que la que difieren dos ejecuciones del mismo build; `console_scenes.py` compara builds
  sobre escenas enteras a un tercio de %. «Menos trabajo en PC no es ganancia en consola» (N18: 22 → 13,6 chunks, 0
  ganancia). (porting prompt Rules, 6, 7j; katamari-notes «emulator A/B»; changelog 704-708, 771)

---

## 13. Medido más lento o sin ganancia en consola (para no perder tiempo)

**Más lento** (off-by-default §3a, §17-19, §21, §24, §26; render-thread-turn-offs):
- vblank display sync bajo la tasa de refresco: 20,83 → 17,67 fps (Blur).
- Binning/tiled cache: +3,96 ms GPU (Viva), +12,5 %/draw GPU (N&B), SSASR nada (tw2de +5 %).
- Stage flotando en núcleos 1-3: fps -3,3 %. Stream-ahead: GPU +0,4 %.
- Memoria de comandos cacheada sin stage: +0,1/+0,9 %/draw. Kick submit: fps -2,3 %.
- Copias de kick en otro núcleo: -1,1 fps. Límite de backlog del anillo: -0,9 fps. Evict de líneas subidas: -0,4 fps.
- Shadow sort: render +1,1 ms, GPU +0,65 ms. Replay lookahead: +2,15 ms. Prefetch de shaders 2 ops: +0,7 ms. Texture
  slot skip: +0,64 ms. Prefetches varios: +1,0 %, +3,7 %, +5,6 %, +2,8 %; second lines +0,11 %; kept headers +1,68 %.
- Preshader en CPU: render +1,5 ms y +0,51 ms. Fetch scale spec: sin ganancia en carrera.
- Host packet keys +7,5 %; spec keeps +3,4 %; mesh prefetch +1,0 %; grupos sin comparar +1,1 %; capturas reusadas
  viejas +0,33 ms («las nuevas siguen en el L2»).
- Cull de vista: render +1,63 ms. AA fusionado con el upscale; FXAA/FSR enmascarados (2,40 / 5,07 ms).
- Resolve MSAA dibujado 0,875 vs 0,375 ms (2D engine).
- Inlining agresivo del código del juego: copias 11x mayores, hilo 12-13 % más lento.
- Trail del predictor de memoria en PGR3: +2,4 % CPU aunque aprendió el orden al 100 %; «fans» +11,7 % (el modelo decía
  -2,6 %).
- Setter log: +1,2 ms/frame. Submit worker: render +0,9 ms (gana solo si manda el hilo del juego: -0,9 ms).
- `thread_event_pulse_exact` en Katamari (Ryujinx): 49-55 vs 60 fps.

**Sin ganancia** (off-by-default §3b, §13, §17, §19):
- Prioridades por nombre (CPU saturada), frames ahead 2, bombeo de audio x3, esperas de semáforo por dirección, spin de
  eventos, yield-wake-on-progress, texture park (0 recuperaciones), UI depth parcial, uam register pressure,
  compresión/decompresión perezosa de profundidad, merge draws, varios prefetch/memo (+0,1 a +1 %), tags narrow, el
  paquete host de ssasr (30,6 vs 30,5 ms), draw runs (+0,1 ms), noearly en SSASR (+0,08 ms), BOLT sobre PGO+LTO en el hilo
  principal (-0,3 %).

## 14. No transfiere (Xbox 360 / D3D9 / recompilación)

Hooks D3D por XDK y layouts de dispositivo, LTCG de D3D, EDRAM (restore, inherit, hand-over, carry, stencil), resolves y
tiling predicado, memexport, formatos Xenos (7e3, D24FS8, 2_10_10_10), FMZ (0×x=0, uam parche 14), alpha test unorm8,
centroid por registros Xenos, replays de command buffers, marks/deltas/capturas del dispositivo, store cards, copias de
máquina y natives a mano, censos near-exact/CG-13 (FPCR de una sola modalidad: idea de modo flush-to-zero existe, pero
cambia resultados y no hay medida para código nativo), predictor/trail de memoria (pensado para código recompilado;
idea exótica de hilo auxiliar de prefetch para el hilo principal: L, baja prioridad), XMA/XACT/Wwise/ADX/Bink/WMV,
XAM/kernel (mutants, PulseEvent, handles, fibers), lectura de páginas solo-lectura, XEX crypto, NPDM del forwarder (la
idea de 4 núcleos sí aplica).
