# Revisión A: `ultimate-fixes.md` (ChanseyIsTheBest/renut_nx_ultimate_base) aplicado a Alek's Ultimate NX Edition

Fuente: `renut-docs/ultimate-fixes.md` (1.051 líneas, ~1 MB), leída entera. Es la tabla de "ports" 01-795 de la base (más
"Test runs", "The audit's fixes", "Needs the game's own function address", "Reported by sasrt-nx...", "Left out, and why",
"Not yet"). Cada fila = un cambio traído de un port de 360 (o propio de la base), con su evidencia.

Cómo leer las referencias: **"port N"** = fila N de la tabla "The fixes" (o "The audit's fixes" para 38-49). Las cifras
son las del documento, en consola salvo que se diga. Ojo: varias medidas de LSFG/caps son a **clocks subidos** del dueño
(CPU 1963,5 / GPU 691,2 / mem 2733 MHz), no stock; lo marco.

**Autoría / licencia (importante para nosotros):**
- *Propio de Chansey*: filas "this base / renut-ultimate" y sus sesiones de port (rr6-nx, sasrt-nx, banjo-nx, blur-nx,
  vivapinata-nx, kameo-nx, halo3-nx, pgr3-nx, pgr4-nx, pokersmash-nx y ssasr-nx en github.com/ChanseyIsTheBest). El doc no
  da licencia explícita de la base salvo `sdk/` = BSD-3-Clause (ReXGlue upstream).
- *El renderizador "Renut" (`app/src/renut_engine/gpu`, plume)* es la capa que en tu memoria es "reNut" (no de Chansey): el
  doc no nombra a masterspike52. Nuestro permiso es "solo código de Chansey, no reNut" -> de lo que vive en
  `renut_engine/gpu` o plume, tomar la **idea** y reescribir, no copiar.
- *Terceros con nombre* (casi todos GPL-3.0): dishonored-nx (cznn999), S4ep1/S4ep2 (FurryLilManChild), asura/deadpool/
  dmc_devil/mw3/sleeping-dogs (BanhMi93P), Gears-NX y NFSMW-Renut/nfsmw-nx (StevensND), Fable 2 NX (Ad0ky), tekken6-nx
  (xsaja), Theft4-NX/BigTheftNX-4 (TheGabr0-AI), itc-nx (EN07Z), watchdogs-nx (itsv1eds), me2a-nx/Street12-NX
  (JohnJames29), FNV-NX (CypherNoodle), f3-nx (YottaImoto), nier-nx (LoLrD), wwe2k14-nx (FOTLabs), lp3-nx (ramonDias07),
  kanelynch-nx (iqbalriz), blacklight_reswitch (lemasterxar5), lsfg-deko3d (PalindromicBreadLoaf, GPL-3.0-or-later),
  Project G.E.C.K. (robzilla10001, AGPL en sus ficheros propios), N_PLUS-NX (JediSolar1), edge_of_time_nx
  (boraeskicioglu, GPL-3.0-or-later), ds2-nx (liartes), fnxf_xiii (recomp-nx), rehatched-nx (slicey64), sims3-nx (Zumoly),
  Budokai3-nx (ramonDias07), FSR 1 (AMD ffx, MIT). Upstream ReXGlue = BSD-3. "naga" aparece solo en la carpeta LSFG.
- Regla práctica: copiar solo de Chansey; del resto, reimplementar la idea (o pedir permiso como con Kawaii).

---

## 1. Hilos, núcleos y planificación en Horizon

**1.1 Eventos sobre `svcWaitForAddress` en vez de condvar** — En Horizon, despertar por condvar le entrega el mutex al hilo
despertado antes de que tenga núcleo, así el siguiente `Set` se bloquea detrás. Los bloqueados duermen en una palabra de 32
bits (wait-if-equal) y solo toman el mutex al correr; `Set` cambia la palabra y hace signal tras soltar el mutex.
Medido: hilo principal de SASRT 5,6 % -> 0,0 % en `pthread_mutex_lock` (consola); test de estrés 14,9 M Sets sin wakeup
perdido. Port 65 (sasrt-nx, Chansey). Más tarde: "strict grants" para no robar despertares (404) y `thread_semaphore_address_wait`
en Tekken 6: espera de Release del main 23 % -> 2 % (398). Mapeo: handoffs FIFO worker <-> render worker, nuestra emulación
de `OSMessageQueue`/`OSThread` si usa std::condition_variable, hilo de audio. **M**.

**1.2 Unlock con waiter = llamada al kernel; spin antes del lock del kernel** — Desbloquear un mutex de Horizon con
alguien esperando es un syscall; un lock mantenido durante un decode entero obliga a eso cada vez. Soluciones: quitar el
lock del camino caliente (XMA kick sin lock: +5,9 % fps Blur, mutexUnlock 0,6 ms/frame, port 120), spin 64 veces con hint
`yield` antes del lock del kernel (5,6 % del main de Blacklight estaba en `pthread_mutex_lock` dentro de un Release, port
674), "record_spin" spin->yield->nap porque el mutex de Horizon entrega el lock a un waiter que puede no estar corriendo
(port 148). Mapeo: cualquier mutex del FIFO/render worker y del malloc wrapper. **S-M**.

**1.3 Semáforo: despertar uno por cuenta / contador en una palabra atómica** — `notify_all` en cada Release: TFU tenía 11 %
del main en `NtReleaseSemaphore` (port 192, TFU-nx vía S4ep1-nx GPL). Contador en una palabra atómica + espera respondida
sin capas: ~700 -> ~50 instrucciones (port 765, Chansey). Mapeo: emulación de semáforos/colas OS de Dolphin en Dusklight. **S**.

**1.4 Mutex rápido por CAS** — Dueño + nº de waiters en una palabra; adquirir libre = un CAS. lock+release 42,7 -> 11,5 ns;
Tekken 6 consola 0,7 -> 0,09 ms/frame (port 403, tekken6-nx GPL-3.0). Mapeo: mutex del juego (OSMutex) y de Aurora. **S**.

**1.5 Cola de render lock-free y "runs" por slot** — Cola acotada de Vyukov, 16.384 slots, prefetch del slot +8; locks
0,83 -> 0,18 ms y la cola+vector eran 1,4 % del hilo de juego (sa2-nx 2P; 32.768 slots sin prefetch fue más lento)
(port 105, vía dishonored-nx GPL; origen sa2-nx de Chansey). Luego "draw runs": hasta 12 draws por slot (un claim y un
publish por run): -4,3 % y -0,8 % por draw (PGR4, port 650) + corrección de una carrera (782). Slots de una línea de caché
(377). Mapeo: cola FIFO worker -> render worker de Aurora (y la cola del juego al FIFO). **M**.

**1.6 Prioridades y núcleo 3: trampas** — (a) Un hilo de compilación que hereda prioridad de un waiter no dibujante
(prebuild) en el núcleo 3 dejó sin CPU a un hilo 0x3B con una sección crítica: 16 congelaciones de 1-7,9 s; "Horizon no
reparte tiempo entre prioridades iguales" (port 591, Theft4 GPL). (b) uam en el núcleo 3 bajo hilos 0x2E/0x2F: una
compilación 250-354 s en carrera; en núcleo 2: 169 ms (253/254/256). (c) Prioridad 0x3A para hilos del juego: sin ganancia
con 4 núcleos llenos (109). (d) `svcSetThreadCoreMask` sobre un hilo corriendo en otro núcleo espera a que lo deje: 4/10
arranques congelados -> aplicar el layout en la siguiente espera del propio hilo (103); y la máscara sola no lo mueve:
fijarlo primero (758). Mapeo: hilo de compilación de shaders (runtime/mods), hilos de Aurora, mod loader. **S**.

**1.7 Cuarto núcleo** — Forwarder con `main.npdm` escrito por el NRO en `sdmc:/atmosphere/contents/<id>/exefs/` -> 2º
arranque con CPU 0-3 (252); NPDM que acepta el id del "Install Forwarder" de Sphaira (152). Con el 4º núcleo: "command
stage" en núcleo 3 = render -14,9 %/draw, fps +6,4 % (N&B, 251), y en RR6 -10,9 % (252). Hilo de juego pesado anclado al
núcleo 3 esperaba detrás del sistema (núcleo 3 libre 0,5 %): permitir 0-3 con preferencia 3 = 25,0 -> 27,7 fps (NFSMW,
StevensND, port 758; off por defecto; requiere que el overlay de Status Monitor tenga turno). Núcleo 3 en 4-core: ~93 %
ocupado (Horizon 42 %, audio 27 %, stage 21 %). Mapeo: nuestro hilo de audio / FIFO worker / compilación al núcleo 3 para
liberar el del main; además enlaza con tu pendiente "la app no sale en Sphira". **M**.

**1.8 Command stage (grabar en un hilo, reproducir deko3d en otro)** — El render thread graba un stream; un hilo en núcleo 3
(0x2E) lo reproduce en deko3d: -14,9 %/draw, GPU -1 %, fps +6,4 %; polling cada 200 µs en vez de despertar -5,3 % (~18
wakes/frame); memoria de comandos CPU-cached -1,2 % (GPU -1,4 %); "kick submits" ON costaba fps -2,3 %; stage flotante en
1-3 fps -3,3 % (port 251, banjo-nx). Trampas: una cola deko3d es de un solo hilo a la vez (fallo de GPU y una vez
nvservices caído, 573); una llamada plume directa sobre el proxy del stage = crash (638); destruir un framebuffer drenaba el
stage (574/784: 232 esperas/10 s -> 12). Mapeo: nuestro render worker -> deko3d ya está separado; el stage es un tercer
corte posible si el render worker es el cuello en docked. **L**.

**1.9 Backoff de sondeo** — Hilo que hace >16 yields de <20 µs duerme 100 µs (port 56, ds3-nx); el tail del limitador
hacía 65.000 `yield()` (syscall) por segundo a 30 fps (698). XMA sin despertar al worker: 65.000 cambios de contexto/10 s
menos (294). Mapeo: cualquier spin del FIFO worker / limitador. **S**.

**1.10 `std::thread` en libnx: varias trampas** — `detach()` lanza (no hay `pthread_detach`) -> `std::terminate` en el
primer store de compilación (PGR3, 537); `std::thread` creado desde un hilo del juego lanzó al hacer detach (72); fallback
de `pthread_create` (ENOMEM con pilas de 64 KB) a `std::thread` lanza -> reintentos y `threadCreate` (680); hilo de volcado
PGO como `std::thread` colgó la consola entera (701); rumble con `std::thread` no implementado (148). Mapeo: auditar
nuestros `std::thread`/`detach` (mod loader, cross-save, updater, instalador HD). **S**.

**1.11 Liberar objetos fuera del lock global** — Destructor con escritura a SD dentro de la región crítica global la tenía
30 ms (589). Regla general: nada de I/O bajo locks globales. **S**.

## 2. Memoria y heap

**2.1 `_sbrk_r` de newlib sin lock** — Hilos que leen `sbrk(0)` (stats de memoria) compiten con malloc: "foreign sbrk" ->
`bad_alloc` con el heap libre (fin de carrera de Blur). Arreglo: `_sbrk_r` fuerte bajo el lock recursivo de malloc
(port 270, blur-nx/sasrt-nx). Mapeo: nuestro malloc wrapper / informe de memoria. **S**.

**2.2 `mallinfo` y paseos del heap son caros** — Línea de log con `mallinfo`: 13-20 ms bajo el lock de malloc (161, fnxf_xiii;
usar el top chunk de newlib); "heap walk" 25-46 ms en el render thread cada 5 min (744). Tu memoria menciona "mallinfo cada
2 s en el hilo del juego" (referencias). Mapeo: cualquier stat periódico en el hilo de juego o FIFO. **S**.

**2.3 Small-block allocator** — `operator new/delete` <=512 B en 10 clases, listas libres por hilo (lote 32, luego 128),
arena de 32 MB: Blur 29,88 -> 30,56 fps (port 151, 383). Mapeo: comparar con el malloc wrapper de Kawaii; con mods el main
asigna mucho (tu análisis Twilit 3 marcó malloc). **M**.

**2.4 Fragmentación GPU vs newlib** — La región GPU creció dentro de los últimos 32 MB de newlib con 567 MB libres en 48
trozos inútiles para newlib -> `bad_alloc` docked tras subir DRS 720->1080; reserva CPU de 160 MB y fallo "suave" de bloques
GPU (port 271); gobernador de memoria con marcas low/critical (58); evicción LRU hasta 5/8 en vez de soltar ~5.000
texturas de golpe (hitches, 599); cachés que ceden memoria bajo presión (329); reintento con trozos menores al fallar un
chunk de upload (506). Mapeo: caché de texturas de Aurora + pack HD de Storm (3,3 GB). **M**.

**2.5 Pilas = heap** — 8 MB por hilo invitado (16 eran ~500 MB con 31 hilos, 112). Mapeo: pilas de nuestros hilos libnx
(tu nota: `thread_local` del juego encoge pilas). **S**.

**2.6 Código y datos del NRO en bloques de 2 MB (TLB)** — La base ya pasa código+rodata a bloques de 2 MB
(`switch_code_blocks.cpp`); añadir .data/.bss: -0,35 ms/frame (ssasr), coste = tamaño de datos otra vez en heap (34 MB en
Katamari); test de TLB: sin coste (373, 387). Mapeo: NRO grande de Dusklight + main thread CPU-bound. **M**.

**2.7 Visibilidad oculta y datos calientes juntos** — Símbolos ocultos en Switch (sin cargas por GOT en build sin LTO) +
713 variables calientes empaquetadas en 9 KB por linker script desde el perfil de consola: main -4,9 %, draw -9,0 %, todo
-6,1 % (junto con 764; port 765, Chansey). Mapeo: build de Dusklight (no LTO): `-fvisibility=hidden` es casi gratis. **S-M**.

**2.8 Asignaciones grandes que lanzan** — Buffer de 4 MB con `make_unique` en el hilo de guardado sin 4 MB contiguos ->
juego cerrado (Blur issue #9): `nothrow` reduciendo a 64 KB + reserva estática de 256 KB (331). Diagnóstico de
`bad_alloc` con cifras del heap (273). **S**.

## 3. E/S de ficheros y SD

**3.1 Coste fijo por petición al FS** — ~2,3 ms por petición de servicio; trozos de 1 MB = 1/7 de la velocidad -> 4 MB;
leer directo al buffer destino (146, tw2de_nx). Mapeo: lectura de ISO/RVZ, `.dusk`, pack HD, instalador. **S**.

**3.2 Abrir cuesta 4-5 ms** — Mantener abiertos los ficheros de solo lectura (hasta 32; cerrar todos y reintentar si falla
un open): Culdcept 18 % de frames lentos del main en el FS (218). **S**.

**3.3 Listar directorios** — `fsDirRead` (nombre, tipo y tamaño de una vez) en vez de `stat` por entrada: ~185 ms por
carpeta de 129 ficheros (548, fnxf_xiii-2); índice del escaneo VFS: arranque 22,8 s -> 237 ms (Culdcept) y Ryujinx 13,8 s
-> 310 ms (264); índice precalculado por el instalador (266). Mapeo: arranque de 14 s reescribiendo mods y escaneo de mods
del loader. **S-M**.

**3.4 Lecturas asíncronas** — `NtReadFile` solapado >=64 KB en un worker: PGR3 26,5-29,5 -> 28,7-30 fps; la caché de rangos
de 512 MB sola 20,9-22,4 -> 26,4-28,1 (500). Mapeo: comprobar que el hilo DVD de TP no bloquea el main. **S** (verificar).

**3.5 Leer de una vez / trabajo de arranque fuera del hilo principal** — Lista de pipelines de 7,7 MB en una lectura (-1,5 s)
y petición APM en hilo propio (-1,5 s) (395, Gears-NX de StevensND). **S**.

**3.6 Compresión en bloques independientes** — LZ4 en bloques de 256 KB, decodificación directa al buffer (hasta 4 MB por
lectura): 2.143 -> 943 MB (61); v2 con ZXC (259); DKSH con zstd+diccionario 6,2x (510). Mapeo: `.dusk` y el límite zip64
de 2 GB de miniz (tu memoria). **M**.

**3.7 Guardados en Horizon** — Horizon rechaza abrir para escritura mientras haya otro open (descriptor compartido, 203);
guardado atómico: renombrar a un lado en vez de borrar al recrear, restaurar si quedó a medias, no copiar un backup de 0 B
encima del bueno (330-333, Blur issue #9 "save corrupted"). Mapeo: memcard emulada y Cloud Save. **S**.

**3.8 Release sin escribir logs** — stderr a un dispositivo en memoria (8 KB) cuando el log está off; nada en `logs/` (183,
230). Mapeo: release. **S**.

## 4. Suspensión, HOME, applets, relanzar

**4.1 Cerrar desde HOME** — `banjo_switch_close_shutdown`: con `appletLockExit`, cerrar desde HOME ejecuta el shutdown de la
app (<=3 s: GPU terminada, cachés guardadas) (159). Mapeo directo a tu Issue 12 (el reemplazo del updater solo corre al salir
limpio). **S**.

**4.2 Teclado del sistema congela** — El renderer seguía presentando mientras swkbd tenía la pantalla -> congelación dura;
pausar la presentación entre `swkbdShow` y `swkbdClose` (terminar el último present, devolver el buffer dequeued, enviar
trabajo sin swapchain) (717, FNV-NX GPL). Mapeo: nuestro swkbd (1.0.2 lo movió a un hilo). **S**.

**4.3 Tiempo tras dormir** — Hueco >250 ms sin leer el reloj (suspensión/HOME) se recorta del tiempo del juego (57; un hilo
"keeper" propio rompió Ryujinx). Mapeo: delta-time de TP al volver del sleep. **S**.

**4.4 Relanzarse** — `envSetNextLoad` y pausar los demás hilos antes de salir (uno corriendo crasheó al desmapear el NRO)
(205, sims3-nx GPL). Mapeo: updater. **S**.

**4.5 Dock/undock** — No reconstruir el swapchain por un aviso de resize con tamaño igual (718); reiniciar las medias de DRS
al cambiar de modo (719); predecir variantes de shader para dock/undock (480). **S**.

**4.6 Mandos** — Gracia de 1.000 ms ante desconexión BT (52); números de jugador de la Switch (handheld y No1 = P1, 290);
plan de emparejado por modo y applet automático (694, off); combos que disparan al soltar (206); combo de menú una vez entre
mandos (182); menús de desarrollo off por defecto (715); zona muerta radial reescalada (195). **S**.

## 5. Audio

**5.1 audout rechaza buffers** — Tres `append` rechazados (0x1099) seguidos = silencio para el resto de la sesión; guardarlos
y re-encolar cada 5 ms (283). Además cada consulta a audout es IPC: preguntar cada 16º buffer (153). Mapeo: backend de audio
del port. **S**.

**5.2 Prioridad y despertar del mezclador** — Crackle de FMOD en DS2: mezclador a 0x2D (los hilos 0x3B se reparten tiempo),
posición de reproducción un bloque tarde y despertar al final de cada pasada en vez de sondear cada 1 ms (734). Mapeo:
nuestro hilo de audio y `audio_play_wait` (ya tocado en 1.2.0-beta). **S**.

**5.3 Bombeo por pares** — Dos frames seguidos cada 10,7 ms: +3,5 % fps pero +5,3 ms latencia (135, off); 3 frames: sin
ganancia (152). **S** (experimento).

**5.4 Robustez** — Canal NaN/inf anulado antes del fold estéreo (una voz mala silenciaba ambos altavoces, 399; NEON
bit-exacto 457); evento manual-reset con retorno temprano sin lock perdía un Set -> corte de audio (483). **S**.

## 6. Presentación, vsync y ritmo de frames

**6.1 Limitador**: un cap de 60 nunca retiene un frame tardío una refresco extra para volver a la rejilla: 1 % lows 33-35 ->
35-47 fps (N&B, 276). Caps que no dividen el refresco (35/40/45/50/55) iban a 30/60; temporizador propio 1/cap (741). Tail
de `yield()` -> hint de CPU (698, off por overshoot de Horizon). Cadencia par a 30 fps (697, off) o swap interval 2 (165).
Las esperas del limitador no cuentan como CPU (53). Mapeo: limitador de Dusklight/Aurora, modo 30/40. **S**.

**6.2 Present asíncrono / adquisición en CPU** — Llamadas binder `nwindowQueue/Dequeue` en un hilo auxiliar: 2,7 ms/frame
(tw2de), neutro en Blur (145); `dkSwapchainAcquireImage` en CPU para no esperar al stage: +1,25 fps (643); swapchain sin
compresión HW: scan-out 0,54 -> 0,50 ms (479). Mapeo: present de Aurora deko3d. **S-M**.

**6.3 Contadores de FPS honestos** — Lows 1 %/0,1 % y percentiles (177); contar imágenes mostradas, no presents (196); overlay
de SaltyNX que mostraba "inf" por entradas vacías (633); publicar el FPS desde un hilo propio (758). **S**.

## 7. Backend deko3d (Aurora)

**7.1 Desbordes y abortos de deko3d** — (a) `dkCmdBufBindVtxBuffers` (deko3d 0.5.0) reserva 5 palabras por stream y escribe
6: un bind al final de un bloque de 1 MB escribe hasta 60 B fuera -> fallo GPU raro o heap corrupto; decir a deko3d 256 B
menos (774, edge_of_time_nx vía nfsmw-nx). (b) Ring GPFIFO de 2.048: un kick de ~5.000 entradas en una carga -> Timeout de
nvservices -> `DkResult_Fail` -> abort 2359-0001; envolver `nvioctlChannel_KickoffPb` y reenviar por mitades (157). (c)
`nvMapCreate`/MapBufferEx rechazados -> abort; reintentos 1..250 ms hasta 10 s y log (282). (d) Bloque nulo para imagen de
swapchain -> saltar el present (516). (e) Espera de fence en pasos de 2 s con línea "GPU stall" (685). **S** cada una.

**7.2 Barreras** — Un shader de vértices que muestrea texturas necesita barrera de Primitives, no solo Fragments (161); igual
al escribir profundidad tras leerla (sombras con filas borradas, +0,07 ms, 587); la barrera "GRAPHICS" tras una copia del copy
engine no espera al copy engine (Ryujinx serializa motores; solo la consola lo muestra; sección "Reported by sasrt-nx");
quitar barreras entre copias seguidas dio franjas arcoíris (250, off). Ganancias: rondas de barreras de sasrt 68,4 -> 47,1 ms
GPU (49); resolve a cara de cubo por draw en vez de copy engine (3 waits completos cada uno): 20 -> 2 waits/frame (503); una
barrera antes de copiar mips (720). Mapeo: copias EFB, subidas de texturas. **M**.

**7.3 Crear bloques de memoria es caro** — Bloque dedicado = nvmap + 4 mapeos ~2,5 ms; un paso de DRS hacía ~33 -> frames de
80-130 ms; caché de bloques: peor frame 108 -> 59 ms, 26,79 -> 27,45 fps (79); chunk de imagen nuevo 20-38 ms con el lock
(177: dejar uno libre listo); pool de imágenes (dkImageInitialize ~10 % del render thread de Fable 2, 397/451); conservar los
sets de RT por escala (5-10 ms, una vez 242 ms, 593). Mapeo: Aurora con DRS y copias EFB. **M**.

**7.4 Formato de profundidad** — Dibujar profundidad float como D24_UNORM_S8 (4 B/muestra, no 8): WWE GPU 22,1 -> 19,6-20,6 ms,
43 -> 47,5 fps en escena limitada por fill; no exacto (543, wwe2k14-nx GPL, off). El EFB de GC es 24 bits: comprobar qué usa
Aurora. Info: los clears de profundidad en deko3d van a ancho de banda completo, sin "fast clear" (0,22 ms un D24S8 1024²). **S**.

**7.5 `invariant gl_Position`** — Mismo cálculo de posición en distintos VS -> mismo depth: sasrt ~3 ms de GPU por frame,
porque sin él el pre-pass y el pase de color no coinciden y el early-Z deja de rechazar (port 100, idea de dishonored-nx;
medida en "Reported by sasrt-nx"). Mapeo: generador de shaders de Aurora si TP dibuja la misma geometría con varios VS. **S**.

**7.6 Lecciones del compilador de shaders (uam/Maxwell)** — Arrays locales indexados en tiempo de ejecución van a memoria
local: skinning 8,44 -> 0,48 ms (50); 31 PS con 8 KB/warp, garaje 0,4 -> 29-30 fps (498); 52 KB de scratch y 255 registros en
un GS (164). Ramas de "uber-bloque" en cada fetch: 3,8x instrucciones, 32 -> 60 GPR, 3,16 ms (44); especialización por
constantes: -3,30 ms (51), -8,13 ms GPU en Viva (94). Mover aritmética tras el `discard` del alpha test: -0,33 ms (99); test
temprano opcional -1,66 ms (95). Literales que DXC hace double -> fp64 (lento en Maxwell, 416). `switch` -> cadena de if
(Mesa conserva el bucle del switch): VS -19..-36 % (538). Mapeo: TEV/alpha-compare de GX en Aurora. **M**.

**7.7 Bugs de uam (correctitud)** — Fold de MUL encadenados pierde una potencia de 2 (rgb x4) (521, lp3-nx); fold de
SET_AND/OR invierte mal (texto como bloques blancos) (535, wwe2k14); use-after-free en el register allocator (495, pgr3);
**`dFdy` siempre 0 en deko3d** (lee gl_BaseVertex como signo de origen) (519) arreglado por el parche 17 (794); 16 -> 32
entradas de vértice (551). Cada uno cambia el tag de la caché DKSH. Mapeo: el uam que compila nuestras dksh. **S**.

**7.8 Velocidad del GPU vía uam** — Parche 18 (scheduling post-RA por lo que se espera): 27,56 -> 26,34 ms; parche 16 (fetch
folds): 28,15 -> 27,56; vértices empaquetados en formatos host más pequeños (mismos valores): 28,57 -> 28,15; total PGR3 29,77
-> ~25,6 ms (-14 %, píxel-idéntico); en Katamari sin cambio (<0,5 %) (794). FP16 empaquetado (HADD2/HFMA2): EASU 504 -> 324
instrucciones (729). Mapeo: dips de GPU en docked. **M**.

**7.9 Compilación en runtime** — Pase dual-issue: 85 % del tiempo de compilar un PS; fugas de ~47 KB por compilación (162);
saltar PostRADualIssue (567, off); deduplicar compilaciones concurrentes del mismo miss (564); compilación que pide un draw va
delante de la cola de fondo (229/241); un pipeline genérico "provisional" recordado 250 ms (5.000 lookups/10 s, render 40-80
ms/frame mientras llegaban ~180 variantes, 743); objetos de shader con todo el GLSL en memoria = 161 MB -> OOM (228). Mapeo:
compilación de Twilit/mods y misses. **S**.

**7.10 Caché DKSH** — Fichero índice: arranque N&B 101-105 s -> 0,4 s (274); lecturas sin el lock (handle propio por hilo):
Dishonored esperaba 5 s de cada 10 (473); escrituras sin el lock del índice y fsync <=1/s: stalls de 4-6 s en LP3 (525);
compresión zstd+diccionario 1.015 -> 162 MB, 3.075 registros en 247 ms (510; ¡un NRO viejo trunca la v2!); predictor de
variantes 90/95/99 % de cobertura con una carrera (509); trampa: cambiar el traductor/compilador re-keyea todo y la 1ª ejecución
compila mientras dibuja (sección "Test runs"). Mapeo: nuestras dksh precargadas y lista de 877 recetas. **S-M**.

**7.11 Otros** — Caché de descriptores por vista y contadores relaxed (59); 4.096 samplers en deko3d (310); scratch por warp
128 KB (un VS de 96 KB no cargaba; Watch Dogs necesitó ~151 KB) (397, 558); invalidar Zcull tras escribir depth por shader
(426); skip de draws con cull de ambas caras (82); subir mips en un paso con untile+byteswap NEON (530) y untile en 2 hilos
auxiliares (cargas 124-311 ms/frame, 171). **S**.

## 8. Escalado, AA y generación de frames

**8.1 FSR 1 + FXAA** — FXAA 3.11 de consola: 1,76 ms a 720p vs SMAA 2,72; FSR Full (EASU+RCAS) 3,92 ms de 612p a 720p, FSR
Lite (solo EASU) 2,64 ms; texturas ligadas (no bindless) en shaders host: 15-18 % menos instrucciones; AA "fusionado" con el
escalado: más lento (728, pgr4-nx; FSR = AMD ffx MIT). Mapeo: con DRS/900p docked. **M**.

**8.2 LSFG** — Frame gen de Lossless Scaling sobre deko3d (lsfg-deko3d de PalindromicBreadLoaf, GPL-3.0-or-later, vía
blacklight_reswitch): el jugador aporta su `Lossless.dll` y el instalador web genera la caché en
`sdmc:/config/lsfg/Cache/Deko3D/{Performance,Quality}` (compartida con Cemu-nx); modos 30/25/20 x2; solo con cap >=40 u off;
pausa con el menú; necesita 512 compute jobs (128 colgó la consola) y swapchain sin compresión; baja latencia = limitar en el
juego, no en el present (731-733, 742, 750). Consola Katamari 30x2: 29,7-30 reales / 59,3-59,7 mostrados **a clocks subidos**
(coste a stock sin medir). Mapeo: alternativa a nuestra interpolación. **L** (y la DLL es propietaria: la aporta el usuario).

**8.3 DRS: lista de endurecimiento** — Presupuesto consciente de la CPU (si la CPU fija el frame, bajar píxeles no ayuda, 52)
y CPU sin esperas del limitador (53: con eso bajó 720 -> 477 líneas, GPU 8,5 ms); regla de subida del 85 % demasiado
pesimista, subir de uno en uno (119); por modo: handheld off, docked 972-1080 (255); promediar solo frames de GPU con frame de
juego nuevo (593); reiniciar medias al volver/cambiar modo (719); perillas de bajada (617); arrastrar el contenido viejo al
rehacer un destino (sombras planas, 257); textura de tamaño viejo -> copia fuera de la imagen -> **cuelgue de consola** (64);
cachés por ratio (maxLOD viejo = parpadeo, 482); fragmentación 720->1080 (271). Mapeo: tu DRS (off hasta estrés de memoria y
transiciones). **M**.

## 9. Build y toolchain

**9.1 LTO (la prueba más fuerte)** — En Katamari, PGO+LTO por sí solo bajó el main de 9,81 a 5,18 ms/frame; BOLT encima apenas
añade (-0,3 % main, -4,6 % render); BOLT sobre build plano: main -8,3 %, fps +2,4 % (737). Trampas de LTO: funciones `__wrap_`
de `--wrap` y ficheros con asm de nivel superior que nombra símbolos C deben ser `-fno-lto` (LTO los tira; 89 y 766:
`undefined reference to rex_quiet_base`); función y variable con el mismo nombre rechazadas por lto1; avisos -Wodr; enlace de
18 min (89); "enlazar una vez la forma release tras cualquier cambio de asm" (766). Mapeo: Dusklight (sin LTO); recordar que
nuestros hooks dependen de no inlinear (-fno-ipa-ra, DUSK_NOINLINE). **M-L**.

**9.2 Higiene de PGO** — El perfil depende de la **ruta**: GCC busca por nombre+línea+ruta del fuente; compilar en otra carpeta
u otro PC lo descarta sin avisar (`-Wno-missing-profile`): 73 y 138 funciones perdidas; PGR4 8,81 vs 5,2 µs/draw (753). Mezclar
un stream viejo: 383 funciones saltadas por checksum, 1,4 % más lento (122). Perfil viejo tras cambiar código: 13 % más lento
(238). Ninja no sigue los .gcda: limpiar antes del `use` (70); perfil por cada forma del build (81); `-fprofile-values` no
usable con libgcov de devkitA64 (111). Mapeo: nuestros worktrees + PGO. **S**.

**9.3 Inlining y clones** — Una función caliente pasó el presupuesto de inlining de GCC y helpers `inline` se volvieron llamadas
uno a uno (ambas mitades del A/B lo pagaban): always_inline + relleno frío fuera de línea: 32,13 -> 28,05 ms/frame (658). LTO+PGO
clonó funciones calientes x2-3: 22 -> 42 KB frente a 48 KB de I-cache -> `[[gnu::noclone]]` (238). Una marca "fría" fuera de
línea que corría en casi cada flush costó 1,2 % (709). **S-M**.

**9.4 Estáticos locales y flags en el camino caliente** — `static const` local = load-acquire+rama por llamada: 1,7 % del render
thread con la función apagada (233); 44 claves pasadas a atómicos relaxed (455/459); tabla de 128 B en vez de un estático por
línea (perdidos del L1 2-way del A57 entre draws): 6,1 % de muestras, -3,97 %/-5,2 % (654); `-fno-threadsafe-statics`: neutro
(242); diagnósticos compilados fuera en Switch: 9,22 -> 7,29 µs/draw (236/237). Mapeo: Aurora y game loop. **S**.

**9.5 Colocación del código (I-cache)** — El camino por draw ~190 KB vs L1I 48 KB 3-way: el mismo renderer 26,5 vs 29,4 ms por
colocación; linker script con funciones a ALIGN(16 KB)+fase: -8,2 % (+3,1 % más con layout 12) (704, off). Lección de medición:
el main se mueve >1 ms entre builds por colocación -> juzgar cambios del main solo con A/B dentro de la misma ejecución (714). **L**.

**9.6 Menores** — Función de registro gigante a -O0: build 1.171 -> 37 s (158); timestamp por configure que re-enlaza (683);
validar los toml en configure (un duplicado tiró 219 ajustes 3 días, 394); float con `fmaf` en vez de `double(fma)` (CPU 190 ->
184 ms, 96) -> auditar promociones a double en el código decompilado (`-Wdouble-promotion`); entrada de excepciones cerca de
crt0 en NROs grandes (veneer que pisa x16, 738). **S**.

## 10. Medición y depuración

- Perfil GPU por pase y contadores `DkCounter_FragmentShaderInvocations` / Zcull (114); etiquetas finas porque un A/B en carrera
  tiene ~2 ms de ruido de GPU (131). **S**
- A/B dentro de la ejecución: mitades de 4 s no resuelven 1-3 ms -> 30 s (54); sesgos de orden ±0,6 % -> mitades equilibradas
  (705); pares con control nulo (un A/B rotativo sin control acreditó 3 ms fantasma, 537); dos ejecuciones del mismo build 0,3 %
  aparte con escenas completas (771); con draws distintos entre ejecuciones comparar µs/draw, no fps ("Not yet"). **S**
- El informe periódico cuesta: 80-130 ms en consola con log info (1 ms en Ryujinx, 744); en el hilo del juego 3 ms medio/15 ms
  peor (681); ejecutarlo a prioridad mínima en el núcleo de sistema quitó ~100 ms de stall cada 10 s (71); sys-botbase
  `pixelPeek` congela ~250 ms (71); bug del intervalo del perfilador: "52,9 fps" con 20 reales (792). **S**
- Perfil por hilo contra el link map (83), "wait census" desde pilas (154), mezcla de instrucciones y cadenas de loads (795;
  main de Katamari: 57 % loads, 8,5 % prefetch), `-g` sin cambiar código (239), watchdog de stalls que nombra al dueño de la
  sección crítica (153/592/678), migas en TLS para los crash reports de Atmosphère (cuidado: slot 0 de libnx en 0x180, 153),
  fichero `boot.txt` para pantallas negras antes del log (682), sello de build en logs y "CONFIG NOT LOADED" (193; enlaza con tu
  UNKNOWN-VERSION), censo "actuó desde el arranque" para quitar coste por draw de lo que nunca actúa (611), equivalencia de
  shaders ejecutando el IR final (537), inyección de fallos (282/283/506), `switch_remote.py` con sys-botbase/sys-ftpd-light (126). **S**
- Predictor de memoria / "trail" (756/779/790/793): el main de Katamari espera a memoria el 43 % (PGR4 26 %); hilo auxiliar que
  repite el orden del frame anterior y precarga al L2 compartido: main -4,9..-9 %; pero "fans" +11,7 % peor en consola (el
  modelo decía -4 %) y en PGR3 +2,4 % peor -> se autojuzga con A/B cada 5 min. El A57 tiene 5-6 buffers de línea: 6,9 % del main
  parado en instrucciones prefetch (786). Las reglas son por dirección del juego (PPC), la idea es portable. **L**

---

## 11. Medido MÁS LENTO o sin ganancia en consola (no repetir sin medir)

- vblank display sync (el refresco marca el ritmo): arregla latencia a fps completos pero bajo el refresco cuesta 15-18 % fps
  (17,67 vs 20,83) sin ganar latencia (97).
- Preshader en CPU: render +1,5 ms sin ahorro de GPU (532); especialización de escala/texel step: peor en render **y** GPU (545).
- Copias sin barrera: franjas arcoíris (250). `texture_long_idle`: cuelgues de GPU en docked (58).
- Resolve MSAA por draw: 0,875 vs 0,375 ms, sin ganancia (752). Restaurar stencil: 12,8 ms por restauración (442).
- Prefetch extra: "pierden en este camino" (708): spec keeps +3,4 % (+5 % por puntero), epoch prefetch +3,7 %, immediate packet
  keys +7,5 %, fast state por material +16,7 %, fetch cache solo pequeños +5,6 %, mesh next prefetch +1 %, chain resume +0,84 %.
- Ring backlog cap: render -3,2 % pero -0,9 fps; kick copies fuera de hilo -1,1 fps; submit worker en núcleo 3: más lento (714).
- Test OOB de triángulos: 3,3 % del render thread sin cortar nada (600). Dedupe de estado de vértices: más lento (308).
- Tiled cache: +5 % en un juego, -1,3 fps en otro (145). Present asíncrono: neutro en Blur (145). Present por compute: +0,045 ms (479).
- Prioridad 0x3A: nada (109); audio_pump_frames 3: nada (152); semáforo por dirección/event spin: nada en Blur (sí en Tekken).
- `-fipa-reorder-for-locality`: 24,56 vs 24,77 fps y +2,3 MB (111); `-fprofile-values`: corrompe memoria (111);
  `-fno-threadsafe-statics`: neutro (242).
- "Fans" del predictor: +11,7 % main (787); reglas aprendidas: 80-100 % acierto, 0 ganancia; trail en PGR3 +2,4 % main.
- Lote 1 de codegen (~140 ideas): neto ~0, un hilo +12 % por inlining desbocado (663); censo de "swap sinking" 0,2 % -> no se hizo (470).
- Pases de presión de uam: sin fps (163); DRS empezando arriba en docked: sin beneficio (272); AA/FSR fusionados o enmascarados: más lentos.
- Barreras de clear rápido en deko3d: no hay "fast clear".

## 12. Categorías omitidas (no aplican a un decomp nativo)

- Recompilación PPC: copias máquina, liveness de registros, store cards, idiomas VMX/NEON, modos FPSCR/flush, dcbz, setjmp, jump
  tables, tail calls, registro fijo x27, biblioteca de natives, reglas del predictor por dirección invitada.
- Memoria invitada: BaseHeap, heap físico, bitmaps de páginas, páginas de solo lectura del invitado, pilas invitadas.
- Carga XEX: parches, cripto, módulos/DLLs, title updates, paquetes STFS/DLC, índice VFS de DLC.
- Emulación de kernel/XAM: handles, mutants, secciones críticas, APCs, XNotify, sign-in, sesiones, XNet/System Link, logros, perfiles.
- D3D9/Xenos: EDRAM, resolves/hand-overs, tiling predicado, memexport, fetch constants, rampas de gamma, formatos 7e3/fixed16,
  XenosRecomp, layouts de dispositivo por XDK, replays de command buffers, occlusion queries.
- Decodificación XMA/WMA y específicos de XAudio (salvo las ideas generales de audout y prioridades).
- Bugs de un juego concreto (pantalla de colección de Katamari, luminancia de FF XIII-2, GTA IV, etc.).
- Backends de PC (D3D12/Vulkan) y crashes de ImGui en PC.
- Instalador web y PortZone (salvo como idea), y relojes/boost (regla del dueño de la base y nuestra).

---

## 13. Top 15 por valor esperado para nosotros (main thread CPU-bound con mods, dips de GPU en docked)

1. **Higiene de PGO** (9.2): perfil ligado a la ruta (worktrees = perfil perdido en silencio), streams viejos, re-entrenar tras cambios. S.
2. **LTO sobre PGO** (9.1, 9.3): main de Katamari 9,81 -> 5,18 ms; con sus trampas (`--wrap`, asm, noclone, presupuesto de inlining) y nuestras restricciones de hooks. M-L.
3. **Crashes de deko3d/nvservices** (7.1): bind de vértices 5/6 palabras, GPFIFO >2.048, nvMap rechazado, cola de un solo hilo. S.
4. **Bugs de uam** (7.7): MUL encadenado, SET_AND, UAF del RA, `dFdy` = 0; bump del tag DKSH. S.
5. **Caché DKSH sin stalls** (7.10, 7.9): índice, lecturas/escrituras sin lock (4-6 s), dedupe y prioridad de compilación, compilación fuera del núcleo 3. S-M.
6. **Primitivas de sincronización Horizon** (1.1-1.5): eventos por dirección, wake-one, spin antes del kernel, mutex CAS, cola lock-free con runs. M.
7. **Visibilidad oculta + datos calientes + estáticos locales** (2.7, 9.4): -5 % main / -5 % render en sus ports. S-M.
8. **Cuarto núcleo y prioridades** (1.6-1.8): forwarder/NPDM (Sphaira), audio/FIFO al núcleo 3, evitar el préstamo de prioridad. M.
9. **Coste de las estadísticas periódicas** (2.1, 2.2, sección 10): mallinfo/heap walk 13-46 ms bajo lock, informe 80-130 ms, carrera de `_sbrk_r`. S.
10. **GPU en docked** (7.4-7.6, 7.8): D24 en vez de float (+10 % fill-bound), `invariant` (~3 ms en sasrt), arrays locales, parches uam 16/18, formatos de vértice empaquetados. M.
11. **DRS seguro + FSR 1/FXAA** (8.3, 8.1): la lista de fallos de DRS (incluido un cuelgue de consola) y un escalador barato. M.
12. **Limitador y ritmo** (6.1): no-late-snap (1 % lows 33-35 -> 35-47), caps no divisores, tail con 65.000 syscalls/s, esperas fuera de la CPU medida; evitar vblank sync. S.
13. **HOME/applets** (4.1-4.5): shutdown al cerrar desde HOME (Issue 12), congelación con swkbd, delta tras sleep, relanzar el updater. S.
14. **E/S y arranque** (3.1-3.3): trozos de 4 MB (2,3 ms por petición), ficheros abiertos (4-5 ms/open), `fsDirRead` e índice de escaneo (22,8 s -> 237 ms). S-M.
15. **Audio robusto** (5.1-5.2): re-encolar buffers rechazados por audout, IPC cada 16º, prioridad/despertar del mezclador. S.

Fuera del top pero a mirar: LSFG (8.2, L, DLL del usuario), código/datos en bloques de 2 MB (2.6), colocación en I-cache (9.5),
command stage (1.8), trail/predictor de memoria (sección 10, resultados mixtos).
