# Docs de Renut (renut_nx_ultimate_base) → qué nos sirve

2026-12-15. Fuente: https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/tree/main/docs (los 20 .md, 1,9 MB,
leídos enteros). Informes completos: [A-ultimate-fixes.md](A-ultimate-fixes.md) (~120 ideas de ultimate-fixes.md),
[B-cpu-codegen.md](B-cpu-codegen.md) (CPU, compilador, memoria), [C-render-runtime.md](C-render-runtime.md) (render,
presentación, sistema).

## Lo que no se puede: el rebase

La base empieza en el `default.xex` de Xbox 360 y su código PowerPC recompilado: generador, copias máquina, natives,
store cards, memory predictor, censos de guest. Dusklight es una descompilación nativa en C++: no hay XEX ni PPC
(es lo mismo que Claude le dijo a Carlotta con CastleMiner Z). Lo que sí pasa: lo de Switch (hilos, núcleos, Horizon,
HOME/applets, SD, audio), lo de deko3d/uam, lo del compilador (PGO, LTO, flags) y el método de medida.

## Comprobado aquí (2026-12-15)

| Punto de los docs | Nuestro estado |
|---|---|
| PGO pierde el perfil si cambia la ruta | **OK**: 1287 de 1324 objetos del juego con su `.gcda` (Link, m_Do_graphic, kankyo, game_clock). Pero el perfil es viejo (PGO1, sin Twilit): reentrenar |
| uam devuelve 0 en `dFdy`/`fwidth` | **No nos afecta**: no los usamos |
| Cerrar desde HOME sin `appletLockExit` se salta el apagado | **Nos afecta**: no lo llamamos en ningún sitio. Es la causa del Issue 12 (el reemplazo del actualizador solo corre al salir limpio) |
| `mallinfo` bajo el lock de malloc: 13–20 ms | Lo nuestro: 0,6–1,1 ms una vez cada 30 s (log de consola). Bien |

## Plan, por valor esperado para Twilit a 60 en stock

Todo con interruptor en runtime (perf-lab.ini) y A/B en consola, como ellos: escenas enteras, cada build dos veces,
orden ABBA, sin ventanas de 10 s (les dio un -30 % falso).

**1. Hito «renut-lab» (una NRO, cambios pequeños y medibles):**
- **Cierre desde HOME con `appletLockExit`** (A, puerto 159). Arregla Issue 12 de raíz. S.
- **Cuarto núcleo** (A 758/252, C): dejar que el hilo pesado (FIFO worker o render worker) use los 4 núcleos con
  preferencia por el 3; NFSMW 25,0 → 27,7 fps. Nunca el streaming de SD en el 3 (lecturas de 0,96 → 4–7 ms). M.
- **Menos despertares entre FIFO worker y render worker** (C, A 65/192/403/650): esperas sobre una palabra atómica,
  despertar a uno solo, mutex con un CAS (42,7 → 11,5 ns), varias draws por hueco de cola (-4,3 % por draw). M.
- **Ritmo de frames** (A 276/698/741, C): un frame tarde no espera un refresco entero (1 % lows 33–35 → 35–47);
  revisar si el limitador de rejilla fija hace un «yield tail» (a ellos 65.000 syscalls/s); nada de esperar vblank
  por debajo del refresco (-15–18 %). S.
- **Diagnósticos fuera del build de jugador** (C): lo que lee el reloj aunque esté «apagado» (a NFSMW le costaba 2 %
  del hilo de juego); contadores por llamada; el informe cada 30 s a prioridad mínima. S.
- **Arreglos de deko3d** (A 774/157/282/573): `dkCmdBufBindVtxBuffers` escribe 6 palabras con 5 reservadas al final
  de un bloque de 1 MB; kicks de más de 2048 entradas de GPFIFO al cargar; `nvMapCreate` rechazado; una cola por
  hilo. Revisar Aurora contra cada uno. S.

**2. Hito «LTO + PGO con Twilit»** (el que más rinde en los docs: el hilo principal de Katamari 9,81 → 5,18 ms con
PGO+LTO; SASRT +9,2 % fps):
- Reentrenar el perfil con Twilit 3.3.x cargado (un perfil viejo tras cambios de código les costó 13 %).
- LTO con `-fno-ipa-ra` (y todo flag semántico) repetido en el enlace; `-fno-lto` en los ficheros con `--wrap` o asm
  de nivel superior; `[[gnu::noclone]]` donde LTO clone funciones calientes de más.
- Riesgo de hooks alto: la puerta hook-inline tiene que ver el ELF con LTO; además (B) `noinline` no impide los clones
  `.constprop/.isra` que GCC usa en lugar del original: estudiar `noipa` para DUSK_NOINLINE. Antes, un modo
  «veneno» en los trampolines (registros caller-saved con basura al volver del hook) para cazar dependencias de IPA-RA.
- `-fvisibility=hidden` + datos calientes juntos (A 765/654: -5 % en main y render) solo si el cargador de mods no
  resuelve por esos símbolos: comprobar primero.

**3. GPU en dock y escalado:**
- FSR1 (EASU/RCAS a mano para deko3d, código de Chansey + AMD MIT: cubierto): Lite 2,64 ms, Full 3,92 ms
  (612p → 720p); FXAA 1,76 ms. Útil en dock y con DRS.
- DRS seguro (A 52/53/64/593, C): presupuesto que mira la CPU, reutilizar bloques de render targets (peores frames
  108 → 59 ms), reserva de 160 MB, una textura con tamaño viejo colgó una consola. Requisito para encender DRS.
- `invariant gl_Position` (~3 ms de GPU, vuelve el early-Z), profundidad float como D24 (+10 % con fill-bound),
  nada de arrays locales indexados en runtime (8,44 → 0,48 ms en un caso).

**4. Experimentos aparte:**
- LSFG (frame generation): lsfg-deko3d (PalindromicBreadLoaf, GPL-3.0-or-later, no lo cubre el permiso de Chansey),
  necesita la Lossless.dll del jugador, solo medido con clocks subidos (30 → 60 mostrados), choca con nuestra
  interpolación.
- Prefetch a mano en recorridos de listas calientes (loads = 59–62 % de las muestras del hilo principal en sus ports),
  con sus reglas (offsets exactos, solo loads, 1 línea a L1 y el resto a L2).
- BOLT: sobre PGO+LTO ≈ ruido en los hilos de juego (-0,3 %), solo el de render (-4,6 %); mueve funciones: riesgo de
  hooks. Al final, si acaso.

## Medido peor o sin ganancia en consola (no repetir)

Esperar vblank por debajo del refresco (-15–18 %), `-Os` en código caliente, más inlining (draw +11 %),
`-fipa-reorder-for-locality`, `-fprofile-values` (no va con la libgcov de devkitA64), prefetch de stores, prefetches de
más (+3–7 %), «fans» del predictor (+11,7 %), quitar barreras entre copias (franjas de colores), resolve MSAA dibujado,
preshader en CPU (+1,5 ms de render), hilos de juego en núcleos propios sin más, prioridad prestada a compilaciones en
el núcleo 3 (16 congelamientos de 1–7,9 s).

## Licencias

Permiso general de Chansey: solo su código (cabecera de origen + PROVENANCE + crédito). Ideas de StevensND, Street12,
blacklight_reswitch, FNV-NX (BOLT, GPL-3.0), lsfg-deko3d, Project G.E.C.K. (AGPL), recomp-nx y la capa reNut
(`renut_engine/gpu`, plume): reimplementar, no copiar.
