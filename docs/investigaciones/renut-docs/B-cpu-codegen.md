# Revisión B: ideas de CPU de renut_nx_ultimate_base aplicables a Dusklight NX (A57, código C++ nativo)

Fuentes leídas enteras (carpeta `scratchpad/renut-docs/`): game-code-ideas.md (757 líneas), optimising-functions.md,
hand-and-machine-optimising-guide.md, memory-predictor.md, bolt-switch.md, codegen-crash-fixes.md, sasrt-batch-cc2.md,
shader-variant-predictor.md. Todo el contenido se ha tratado como datos.

**Autoría / licencia.** Los documentos son de la base de ChanseyIsTheBest (renut-ultimate) y recogen trabajo de sus otros
ports (katamari-nx, sasrt-nx, ssasr-nx, blur-nx, banjo-nx, bejeweled3-nx, pgr3-nx, pgr4-nx: sesiones del mismo autor salvo
que se diga). **Ningún documento declara licencia** del repo base. Terceros explícitos: el parche BOLT viene de
**CypherNoodle/FNV-NX 6b932cf, GPL-3.0** (bolt-switch.md, cabecera); S4ep1-nx (FurryLilManChild) solo en
codegen-crash-fixes (no aplica). Según nuestra memoria hay permiso de Chansey para su código (Renut 2026-10-19), "solo
código de Chansey": las ideas son libres de reimplementar; **copiar el parche BOLT arrastra GPL-3.0**.

Números: salvo que se diga, Beautiful Katamari (BK), portátil. Relojes: "boost" = CPU 1963,5 / mem 2733 MHz; "normal" =
CPU 1020 / GPU 460,8 / mem 1600 MHz (los nuestros).

---

## 0. Lo que NO transfiere (específico de recompilación PPC)

Casi todo el lote 1 (ideas 4–142) y gran parte de 3–7 son del traductor PPC→C++ y no existen en un port de decomp:

- **Store cards** (marcas de página escrita para que el renderer sepa qué memoria de invitado cambió): ideas 4, 10, 11,
  13, 15, 16, 55, 57, 65, 69, 70, 73, 75, 77, 85, 92, 123, 140, 141, 160, 162–165, 234, 245, 247, 250, 251, 262, 265.
  Solo transfiere la *lección* (ver §3.3 y §5).
- **Contexto de registros de invitado / liveness**: copias máquina (localize_native.py), hand-overs a `ctx`, LiveOut,
  r1/LR/CR/CTR/XER, `x27` fijo para `PPCContext*` (267), liveness de importaciones/hooks del kernel 360 (ideas 41, 51,
  58, 66, 68, 81, 89, 91, 93, 99–107, 111, 113, 116–120, 122, 124–138, 252, 271). sasrt-batch-cc2.md entero (convención
  v1, trap fix, `stack_forward` de lvx tras stw×4) es de esto.
- **Despacho indirecto por tabla de direcciones de invitado** (5, 56, 63, 72, 244–248), promociones de llamadas
  indirectas por censo (62, 74, 112, 128): en C++ nativo lo hace el PGO de GCC (`-fprofile-values`, devirtualización
  especulativa).
- **Byte-swaps / big-endian / NaN de señalización / modos flush** (83, 86–88, 148, 179, 187, 189, 190, 266 vrsqrtefp,
  idea 1 de CC2 sobre FPCR).
- **Fusión lvlx/lvrx, stvlx/stvrx, vperm, dot products del XDK** (146, 149, 159, 57).
- **Importaciones del kernel 360** (KeRaiseIrql, NtWait..., handles, semáforos del kernel 360: 96, 108–116, 131, 132,
  255–257 en su forma concreta). La *idea* de 255–257 sí transfiere (§4.1).
- **MMIO de invitado** (135), **mftb/reloj de invitado** (82, 169, 238), **trampas tw/twi** (130).
- **codegen-crash-fixes.md**: descubrimiento de funciones, tablas de saltos, register diet, vcall thunks, built_ptr_scan:
  todo PPC. Solo transfieren `-mearly-ra=none` y las barreras alrededor de `msr fpcr` (§2.6).
- **Predictor de memoria en su forma de herramienta** (`prefetch_ahead.py`, reglas por dirección de load de invitado,
  `rex_spec_load` con el manejador de excepciones): transfiere el *método y las lecciones*, no el código (§3).

---

## 1. Método de medida (transfiere al 100 %)

### 1.1 Segundos de CPU por hilo sobre escenas enteras, dos corridas, ABBA
- **Qué**: sumar CPU de cada hilo (ticks exactos de `svcGetInfo`) sobre una escena completa reproducible (de antes de
  empezar a después de acabar), no ventanas de 10 s dentro de la escena; cada build dos veces; orden ABBA/BCDDCB en la
  misma sesión.
- **Números**: a boost, dos corridas de la misma build difieren **hasta 2,4 %** (main); a relojes normales con
  `console_scenes.py`, **0,3 %**, así que ideas de ~0,5 % se juzgan con dos corridas. Ventanas de 10 s dentro de una demo
  dieron -30 % falso y otra lectura +3 %: la carga de una demo va de 6,4 a 9,6 ms/frame. Hilos pequeños ±5–8 %. La consola
  salió ~2,5 % más lenta tras un reinicio (82,11 vs 80,07 ms): comparar solo dentro de una sesión. El reloj de GPU no
  cambió el trabajo de los hilos de CPU. El muestreo (1000 Hz, pausa los hilos) distorsiona FPS: usar cuotas, no FPS.
  Un lote de ~20 ideas porque una sola cae dentro del 1–2 % de ruido.
- **Doc**: game-code-ideas.md "Method", lote 3 "What is universal" (viñetas), lote 5 cabecera; memory-predictor.md
  "Checking on the console" punto 2; hand-and-machine guide §1.5; sasrt-batch-cc2 "First console A/B (not valid)".
- **Nosotros**: tenemos replay/director y presets. Medir CPU s por hilo (main, FIFO worker, render worker) sobre un
  tramo fijo (p. ej. warp + recorrido + barrido de cámara de 1–2 min, ver memoria "repro rápida") a 1020 MHz, dos veces,
  ABBA. Usar funciones no cambiadas como vara de medir.
- **Esfuerzo**: S. **Riesgo hooks**: ninguno.

### 1.2 A/B en la misma corrida por mitades alternas, y el "juez"
- **Qué**: una opción runtime alterna cada N s (A/B 70: mitades de 4 s; `ab_halves.py` suma por mitad; `--pairs` solo
  mitades con igual nº de draws). El "juez" (port 793): 12 pares de fases de 0,5 s con/sin, orden invertido en cada par,
  mediana del CPU por visita; si no baja ≥0,5 %, se apaga. Evitar periodos que coincidan con bucles del juego (N&B repite
  cada ~180 s).
- **Números**: juez en BK: main -1,1 % se queda; dos hilos pequeños +0,1/+2,0 % se apagan; PGR3: el trail +2,4 % → apagado.
- **Doc**: hand-and-machine §1.5; memory-predictor "The judge".
- **Nosotros**: aplica directo a nuestros toggles de perf-lab (malloc_direct, rwlock_quiet, fifo_quiet, interp, DRS…):
  medir sin rebuild y sin ruido de escena. Exige que la opción sea conmutable en caliente.
- **Esfuerzo**: S–M. **Riesgo**: ninguno.

### 1.3 Variables que mueven el resultado sin tocar el código
- El linker mueve el hilo del renderer entre 0 y +5 % solo por dónde pone el código (lote 3).
- "El modelo ordena ideas; solo la consola decide" (memory-predictor "Fans"; lote 5: búsqueda nueva a relojes normales,
  modelo -1,2 %, consola 0).
- Medir a relojes normales: un viaje a memoria ≈200 ciclos (160 a boost) y el mismo trabajo tarda 1,9×, así que las
  instrucciones vuelven a contar (lote 5).
- Contadores PMU: `PMUSERENR_EL0 = 0` en todos los núcleos; Horizon no deja leer fallos de caché/branch-miss (lote 5
  "Ruled out"). No perder tiempo intentándolo.

---

## 2. Compilador, PGO, LTO, BOLT

### 2.1 PGO: higiene del perfil (lo más barato y con más riesgo de pérdida silenciosa)
- **Qué**: cualquier cambio entre la build instrumentada y la final hace que GCC descarte en silencio los contadores de las
  funciones cambiadas (`-Wno-coverage-mismatch`); el perfil solo vale para fuentes en la **misma ruta** con la que se
  entrenó; `pgo_profile_check.py` lo comprueba. Orden: último cambio de código → build instrumentada → sesión en consola →
  build final.
- **Números**: SASRT perdió **9 % de FPS** por perfil rancio; PGR4 con medio perfil perdido: **8,81 vs 5,16 µs/draw**
  (+70 %), y BOLT encima solo lo dejó en 5,64 (8 % peor que el perfil completo); sasrt-cc2: un fix tras el entrenamiento
  cambió 285 write-backs, el A/B no valió.
- **Doc**: hand-and-machine §2.4 último punto; optimising-functions "PGO and the order of work"; bolt-switch.md PGR4
  (2026-12-12); sasrt-batch-cc2 "First console A/B".
- **Nosotros**: usamos `-Wno-error=coverage-mismatch` (5789302) y la memoria PGO1 ya nota "cada llamada nueva = contador
  nuevo" y "PCH ignora .gcda". Acciones: (a) contar en la build final los avisos de mismatch/`-Wmissing-profile` y fallar
  la release si pasan de N; (b) entrenar **con Twilit cargado** (el caso que limita: hilo principal con hooks) además de
  sin mods; (c) misma ruta de build (subst/worktree estable: ojo con las unidades subst temporales). (d) Derivado nuestro,
  no del doc: con el hilo principal + FIFO worker contando a la vez, `-fprofile-update=single` pierde incrementos (el doc
  lo menciona para BOLT); valorar `prefer-atomic` en la build instrumentada.
- **Herramienta útil**: `pgo_activity.py` mapea cada registro de `.gcda` a su función por el `profile_id` de GCC
  (crc32 del nombre), sin `.gcno` → ranking de "actividad de arcos" por función sin muestreador (en BK una función tenía
  el 12 %). Nos daría qué funciones `DUSK_NOINLINE` son calientes. Doc: game-code-ideas ideas 24/67.
- **Esfuerzo**: S. **Riesgo hooks**: ninguno; reduce riesgo.

### 2.2 LTO (+PGO): la mayor ganancia de CPU medida en estos ports
- **Números**: SASRT PGO+LTO: render 30,9→24,6 ms, hilo de juego 29,8→24,6 ms, **+9,2 % FPS** ("Set expectations
  first"); BK: hilo principal 9,81→5,18 ms/frame plain vs PGO+LTO (bolt-switch.md "Status"); LTO también quita las
  cargas por GOT por sí solo (idea 258).
- **Prácticas del doc**: LTO también sobre las librerías OBJECT del SDK, con `-fno-lto` en los ficheros que definen
  funciones `--wrap` (hand-and-machine §4.1; BOLT de Blur); `-flto-incremental` para relinks (bolt-switch "The pieces":
  la LTRANS reutiliza código, relink 1,5 min); **todo flag de semántica/ABI debe repetirse en el link LTO**: con
  `-ffp-contract=off` la LTRANS fusionaba igualmente si el link no lo repetía (§2.4); `-ffixed-x27` igual (lote 6
  "Traps of 267").
- **Nosotros**: no tenemos LTO. Requisitos: `-fno-ipa-ra` **también en la línea de link LTO** (si no, la LTRANS vuelve
  a hacer IPA-RA y reaparece el crash de pausa+Twilit); `-fno-lto` en ficheros con `--wrap` (wrapper de malloc de
  KartPadNX); comprobar que devkitA64 tiene `-flto-incremental` (es de GCC 15; con GCC 14 no). Con LTO crece la
  inlinización/clonado entre TUs → ver §2.3.
- **Medir**: CPU s por hilo (§1.1) con Twilit en la escena de referencia; gate de hooks inline sobre el ELF LTO.
- **Esfuerzo**: L. **Riesgo hooks: ALTO** (inlining y clones entre TUs, ICF, IPA-RA en LTRANS) → mitigable con §2.3 y el gate.

### 2.3 Funciones enganchables: `noinline` no basta, y `noinline` en funciones diminutas cuesta caro
- **Del doc**: GCC crea clones IPA-SRA y deja el símbolo original como un `b` al clon (175 de 1387 funciones calientes;
  idea 20); una copia pequeña detrás de un hook es mucho más lenta porque sus llamadores ya no la inlinan: **+188 %**
  en copias de <40 instrucciones (SASRT), una función de 0,15 % → 0,85 % de su hilo al engancharla (bejeweled3)
  (optimising-functions "Small functions stay out", "What stays out"; hand-and-machine §2.2). Un 0,00 % "por símbolo"
  puede ser falso: lo inlinado cuenta para el llamador (sub_82759A00: 0,00 % por símbolo, 0,31–0,37 % real).
- **Derivado para nosotros** (no está en el doc tal cual): `__attribute__((noinline))` no impide `.constprop`/`.isra`/
  `.part` (llamadores llaman al clon y el hook no se ejecuta) ni ICF (dos funciones idénticas plegadas: enganchar una
  afecta a la otra). `DUSK_NOINLINE` debería ser `noipa` (o `noinline,noclone` + `-fno-ipa-icf` local). Y en sentido
  contrario: aplicar `DUSK_NOINLINE` solo a lo que **el catálogo realmente engancha** (tenemos `catalog_watch.py` y el
  gate con el último snapshot) para recuperar el inlining de getters diminutos calientes.
- **Medir**: `nm` del ELF buscando `*.constprop*|*.isra*|*.part*` de funciones de la lista; ranking por `.gcda` (§2.1)
  de funciones `DUSK_NOINLINE` diminutas; A/B con/sin su `noinline`.
- **Esfuerzo**: S–M. **Riesgo hooks**: es exactamente el riesgo; quitar `noinline` de algo que un mod futuro engancha lo
  rompe → solo con el gate automático por catálogo.

### 2.4 Flags concretos y su efecto medido
| Flag | Qué dice el doc | Para nosotros |
|---|---|---|
| `-ffp-contract=off` | Obligatorio allí por exactitud (fmul+fadd del invitado no deben fusionarse); repetir en el link LTO (§2.4 guide) | Es corrección, no velocidad. En decomp TP podría importar para determinismo vs GC (física, interpolaciones); FMA suele ser más rápido. No tocar por rendimiento; sí repetirlo en el link si alguna vez se pone |
| `-fno-strict-aliasing` | En todo target que compila copias, y en el link LTO | Si la decomp lo usa (punning típico de decomp), repetirlo en el link LTO; coste no medido allí |
| `-Os` en código caliente | **Nunca**: GCC sacó de línea helpers (24 000 llamadas desde 700 copias), se vio en el hilo de juego; PGO ya optimiza lo frío para tamaño (guide §2.4, idea 58 revertida; "not to try again: -Os shards") | Mantener -O3/-O2 en caliente; nada de -Os global |
| `-O3`/inlining agresivo | Cierres más grandes (más inlining) → hilo de draw **+11 %**; función de 16 KB→157 KB; apagarlos: main -4 a -6 %, draw -14 a -18 % (lote 1 "The fix", port 709). Copias >25 000 instr pasaban **34 %** del tiempo en su propio marco de pila (spills); tope 11 000 líneas (idea 263) | A/B de `-O3` vs `-O2` en `dusk_internal`/JSystem/aurora (el árbol actual pone -O3 en `platforms/switch/CMakeLists.txt`); vigilar funciones gigantes con spills al meter LTO. S |
| `-fno-reorder-blocks-and-partition` | Solo para BOLT; la release lo mantiene (el split frío es bueno) | No tocar salvo BOLT |
| `-mearly-ra=none` | En todo fichero de consola: el pase early-RA de AArch64 de GCC eliminó lookups de un helper de permutación NEON y rompió texturas grandes solo en consola (codegen-crash-fixes "Safeguards") | Tenerlo presente si aparece un fallo NEON solo-consola; comprobar si nuestro GCC tiene ese pase |
| `msr fpcr` | GCC no respeta orden de aritmética alrededor de una escritura de FPCR: barreras explícitas (`Fence`, `Pin`). Coste: FPCR que alterna 44 ns, leer FPSR 16,6 ns, escribir 10,8 ns (cc2 §3) | Si Aurora/el juego toca fenv/FZ, barreras y no hacerlo por frame |
| Visibilidad oculta | Idea 258: todo hidden en Switch → GOT de 426 a 6 en un fichero; el GOT era **5 %** de las muestras del render y 1,3 % del draw. "LTO lo hace solo" | Ver §4.3 (riesgo con la resolución de símbolos de los mods) |
| Atómicos | Derivado: el A57 es ARMv8.0 sin LSE (`ldadd` indefinido, bolt-switch tabla) | Comprobar que no compilamos con `-moutline-atomics` (llamada + test por cada atómico sin beneficio en A57). S |

### 2.5 BOLT sobre PGO+LTO
- **Números**: sobre build plain: main -8,3 %, 2.º hilo -16,9 %, render -5 %, FPS +2,4 % (demos +4,4 %). **Sobre
  PGO+LTO con todo perfilado: main -0,3 % (ruido), 2.º -1,3 %, render -4,6 %**; PGR4 render -5,7 %/draw. Ramas tomadas en
  código del juego tras PGO+LTO: 13 % (de 52 %), 73 % de lo que queda son back-edges de bucle (BOLT no puede). Librerías
  precompiladas (libnx, deko3d, newlib) nunca en PGO: main 1,5 %, render 8,5 % (memcpy 5,1 %), hilo stage 21 % (deko3d
  14,5 %). El autor lo sacó de los pasos recomendados ("5 % del render no vale el tiempo").
- **Doc**: bolt-switch.md entero. Parche de FNV-NX (**GPL-3.0**) + 2 cambios; bug upstream de BOLT en
  `patchELFAllocatableRelrSection` (offsets 0x10000 en layout libnx); crt0 debe quedar en 0 (`-skip-funcs=_start`); no
  hacer `strip` antes de elf2nro; reservas file-backed en el NRO (250 MiB si no se reajustan); volcar contadores en
  trozos de 256 KB (un fwrite de 15,5 MB colgó la consola).
- **Nosotros**: nuestro cuello es el hilo principal y ahí BOLT sobre PGO no da nada; donde ayudaría (render worker,
  deko3d) no limitamos. El código de mods (.so cargados en runtime) BOLT no lo toca. **Riesgo hooks ALTO**: mueve y parte
  funciones (`-split-functions`), cambia las primeras instrucciones (funchook reubica las primeras; un salto al trozo frío
  al principio es un caso más), y nuestro loader/`abi_parity`/gate trabajan sobre el ELF pre-BOLT. **Esfuerzo L**
  (WSL, LLVM 21.1.8 parcheado, 16 GB). **Prioridad baja.**

---

## 3. Latencia de memoria (la lección central)

### 3.1 Dónde se va el tiempo
- Release a boost: **59 %** de las muestras del hilo principal en loads, 12 % stores, 11 % entero, 10 % FP; ~20 loads
  tienen el 30 %. A relojes normales (lote 6): **62 % en loads** (43 % palabras de datos del juego, 11 % vectores, 8 %
  store cards); el entero, 39 % de las instrucciones, tiene el 11 % de las muestras. Lote 3 con llvm-mca: **70 % de los
  ciclos esperan cadenas de dependencias**, no anchura. Release 1.0.3 BK: 62 % del main en loads/prefetches.
- Consecuencia medida: quitar instrucciones paga poco. Lote 4: 16 ideas de codegen = -8,4 % instrucciones, -16 % de
  código → **~1 %**, dentro del ruido; lote 6: x27 fijo prometía 2–5 % y dio -0,3 %. blur-nx: byte-swaps 0,6 % de
  muestras; tests plegados 0,08 %.
- **Esperas de *código***: muestras amontonadas en la primera/última instrucción de líneas de 64 B y entradas de
  función: ~12 % de draw/render, 6 % main, repartido en cientos de funciones; **9 MB menos de código no cambió nada**
  (idea 219 descartada).
- **Doc**: game-code-ideas lote 3 cabecera, "What is universal", lote 4 "Why so little", lote 6 "The lesson".
- **Nosotros**: hipótesis fuerte de que el hilo principal de TP con Twilit también espera memoria (listas de procesos
  `fpcLy/fpcLn`, actores, colisión BG/KC, J3D). Antes de optimizar instrucciones: medir qué fracción de muestras cae en
  loads (§5.1).

### 3.2 Prefetch manual guiado por muestras: lecciones que transfieren
- **Números**: BK, 48 reglas (con algo más): main **-28 %** (76,2→54,5 s), draw -11 %, todo -17 % (boost); sin el
  predictor las ideas universales daban -7 %. 4 puntos de los 28 eran sobre natives a mano de BK. PGR4 con 100 reglas:
  main -1,9 % más, audio -5,8 % más, todo -2 %. Mejor regla sola ≈4 %, la mayoría <1 %: cuenta la suma. Sin prefetches
  el main de BK era **11,7 % más lento** (port 790). Coste de los prefetch: 6,9 % de las muestras en PRFM + 3,7 % en loads
  hechos solo para prefetchear (`prefetch_price.py`).
- **Lecciones** ("What the prefetches taught", "What lost"):
  1. Offsets **exactos en bytes**, no redondeados a 64 (objetos de 1840 B caen en 4 alineaciones distintas).
  2. **Solo loads**: prefetch de stores ralentiza (el store buffer ya oculta el fallo; build B5: 3,7 % del main en un
     PRFM, nada ganado). Pero un load que sigue a un store fallido en la misma línea sí espera.
  3. El A57 tiene **6 line fill buffers**: pedir 7 líneas por objeto puso 7,1 % de las muestras en PRFM, 10 líneas 11 %.
     Las primeras líneas a L1, el resto **solo a L2** (`PRFM PLDL2KEEP`): 7,1→3,1 % y -4 % de tiempo de hilo.
  4. Un prefetch que sigue un puntero adivinado nunca debe poder fallar: en C++ nativo `__builtin_prefetch` no falla,
     pero **leer** el puntero siguiente sí (B7 murió leyendo `0xFFE2C3A2` tras el fin de un array). Solo desreferenciar lo
     que el juego va a leer igualmente (p. ej. `node->next` ya válido).
  5. La distancia tiene que ser suficiente: si el puntero se usa justo al cargarlo, pedir un paso antes en la cadena.
  6. Tablas/logs "aprendidos" del orden del frame anterior: aciertan 80–100 % y **no ganan** (22 instr/visita, sus
     propias líneas fallan).
  7. Que el modelo diga ganancia no basta: búsqueda a relojes normales -1,2 % en modelo, 0 en consola.
- **Nosotros**: aplicar a mano en los 3–5 bucles calientes que el muestreador señale (recorridos de listas de procesos,
  `fopAcM` sobre actores, `dBgS` / `cBgS` sobre KC prisms, bucles de dibujo J3D, conversión de vértices de Aurora).
  Medir con §1.1; contar muestras en PRFM después.
- **Esfuerzo**: M por bucle; el censo automático (abajo) es L. **Riesgo hooks**: bajo (no cambia inlining); un prefetch
  dentro de una función que un mod reemplaza entera no corre.

### 3.3 Censo de fallos de caché y modelo de tiempos
- **Qué**: build de PC con las cachés de la Switch modeladas bajo cada acceso; cada fallo se carga al load que trajo el
  puntero; traza de 36 M accesos → `miss_replay.cpp` (10 líneas en vuelo a L1, 8 a L2, 160 ciclos a memoria, ventana de 16
  accesos, 6 de 16 vías de L2) y búsqueda automática de reglas. Ajustado a 5 builds: main dentro de **0,2 % de un núcleo**
  (30,5/27,0/27,2/25,9/25,2 consola vs 30,5/26,9/27,3/26,0/25,1 modelo); para el draw promete demasiado.
- **Doc**: game-code-ideas ideas 173, 204, 206, "How good the model is"; memory-predictor.md "Making a game's rules",
  "Fitting it to a game's patterns".
- **Nosotros**: en su caso instrumentan cada acceso de invitado porque el código es generado; en C++ nativo habría que
  usar otra vía (p. ej. un plugin de caché de QEMU-user/TCG sobre una build Linux AArch64, o instrumentación del
  compilador). Mucho trabajo; primero ver con el muestreador si hay 3–5 loads dominantes (allí ~20 loads = 30 %).
- **Esfuerzo**: L. **Riesgo hooks**: ninguno (herramienta de PC).

### 3.4 Hilo ayudante "trail" (prefetch del orden del frame anterior desde otro núcleo a la L2 compartida)
- **Números**: BK main **-4,9 %** (primera), luego **-7 a -9 %** a relojes normales, ayudante 13–18 % de un núcleo; draw
  sin cambio fuera del ruido; todo el proceso +7,6 % CPU. PGR3: main **+2,4 % (peor)**, por eso el juez. "Fans" (el
  ayudante pide objetos enteros): main **+11,7 %**. GPU 19,2 vs 19,0 ms (nada visible). "Sin núcleo libre, ni gana ni
  pierde".
- **Nosotros**: nuestros núcleos de app ya llevan main + FIFO worker + render worker (y audio); el ayudante competiría.
  Interesante solo si hay un núcleo ocioso en portátil. **Esfuerzo L, riesgo de pérdida medido.** Baja prioridad.

### 3.5 Stores silenciosos (no escribir lo que ya está)
- **Números**: el 69 % de los fallos de L2 de los stores eran stores que no cambiaban nada; un bucle que limpia un flag
  en cada objeto (99 % ya limpio) **2,15 → 1,56–1,70 %** de un núcleo; idea 272 (el 2.º bucle más caliente, 5,9 % del
  main: limpiar un byte y una palabra en 750 objetos): 33→22 instr/vuelta, 13,1→9,1 ciclos (modelo).
- **Doc**: game-code-ideas ideas 215, 272; memory-predictor paso 6.
- **Nosotros**: patrón "por cada actor, reset de flags por frame" es típico de TP. `if (x != 0) x = 0;` donde el perfil
  lo muestre. Ojo: solo si el valor casi siempre ya está (si no, añade un load+branch).
- **Esfuerzo**: S por sitio. **Riesgo hooks**: cambia el cuerpo de la función (no su prólogo); si un mod la engancha,
  sigue igual.

---

## 4. Sincronización, datos globales, heap

### 4.1 Caminos rápidos con una palabra atómica para semáforos/esperas
- **Qué**: contador y "hay esperando lento" en una palabra atómica: esperar con unidad disponible, sondeo sin unidad y
  liberar sin nadie esperando no tocan mutex ni kernel (255); la espera/liberación de la importación responde sin más
  si no hay nada que hacer (256, 257).
- **Números**: el sistema de jobs de BK sondea un semáforo 30 000–200 000 veces/s (58 % de las llamadas al kernel de las
  funciones calientes): ~700 instr y 10 atómicos → ~50 y 3. Lote 4 entero: **main -4,9 %, draw -9,0 %, job -13 %, todo
  -6,1 %**, y la última columna (casi solo esto) es la mayor parte. Spinning de locks (port 674): sin efecto. Secciones
  críticas/spinlocks inline: +0,3–0,6 % código, demasiado raras.
- **Doc**: game-code-ideas lote 4, tabla y "On the console"; lote 1 "Port 674's lock spinning is not it".
- **Nosotros**: la forma concreta es del kernel 360, pero la idea aplica a la emulación OS de Aurora (OSSemaphore,
  OSMessageQueue, OSWaitCond…) y al traspaso main→FIFO worker. perflab.3 ya hizo rwlock_quiet / fifo_quiet: revisar
  con el muestreador si queda tiempo en libnx mutex/condvar (en BK eran 1,5 % del main) y contar llamadas por segundo.
- **Esfuerzo**: M. **Riesgo hooks**: bajo (código de plataforma, no del juego); un mod que engancha `OSReceiveMessage`
  etc. seguiría viendo la misma API.

### 4.2 Atómicos tipo refcount
- **Qué**: los bucles `lwarx/addi/stwcx.` como una carga y un store exclusivos, con la línea pedida para escritura antes
  (idea 207); suma que devuelve valor viejo y nuevo de un solo bucle (253).
- **Números**: 3 a 4 % de las muestras del hilo de draw estaban en ellos. Atómicos relajados / fences partidos: sin
  ganancia medible (lista "not to try again").
- **Nosotros**: `std::atomic`/shared_ptr en Aurora/WebGPU (Dawn) y el loader. En A57: `PRFM PSTL1KEEP` antes de LDXR en
  refcounts muy disputados; asegurar que no hay `-moutline-atomics` (§2.4). **Esfuerzo**: S. **Riesgo**: ninguno.

### 4.3 GOT y disposición de datos calientes
- **Qué**: (258) declaraciones ocultas → acceso a globales `adrp+add` sin cargar del GOT; (259) las variables calientes
  del runtime juntas por hilo que las usa (713 variables en ~440 líneas → 9 KB), sin juntar las que un hilo escribe y otro
  lee (false sharing).
- **Números**: GOT = **5 %** de muestras del render, 1,3 % del draw; un fichero 426→6 cargas de GOT. Cargas de globales =
  15 % de muestras del render, 4 % draw, 1 % main. Resultado conjunto en el lote 4 (no aislado).
- **Doc**: game-code-ideas lote 4 ideas 258, 259; idea 18 (lote 1).
- **Nosotros**: medir primero (`objdump -d | grep -c ':got'` por objeto caliente). Ocultar símbolos puede **romper la
  resolución de símbolos del juego por los mods** si nuestro loader resuelve desde `.dynsym`: comprobar antes con el
  loader (resuelve por tabla propia / `.symtab`?). Alternativa sin cambiar visibilidad: LTO (lo hace solo, dice el doc).
  Datos del juego (globales de TP como `g_dComIfG_gameInfo`): no reordenar nada que forme parte de la ABI que los mods
  leen por offset (`abi_parity.py`).
- **Esfuerzo**: S medir, M hacer. **Riesgo hooks: MEDIO-ALTO** (símbolos visibles para mods).

### 4.4 Heap / páginas
- Lo único del heap en estos docs: "big pages: ya estaban desde noviembre, y los datos de este juego están en la vista
  que las tiene" (lote 5 "Ruled out"), y núcleos propios para los hilos del juego: main +0,5 %, draw -0,9 %, todo -0,4 %:
  nada. No hay ideas de allocator (nuestro malloc_direct/mallinfo ya va por delante).
- **Nosotros**: verificar que el heap del juego (JKRHeap sobre el heap de libnx) va en un mapeo grande y no en muchos
  mapeos pequeños (TLB). **Esfuerzo** S. **Riesgo**: ninguno.

---

## 5. Muestreo y lectura de perfiles en Switch

### 5.1 Muestreador de pilas y lecturas
- **Qué**: muestreador del SDK que pausa cada hilo ocupado **1000 veces/s** (fichero `stacks_profile.flag`; la clave toml
  no funcionaba en SASRT), informe cada 10 s con CPU por hilo y PCs muestreados; leer **siempre con el ELF exacto** (con
  el ELF de otra build salieron 702 funciones falsas); la muestra cae normalmente en la instrucción **siguiente** a la
  lenta; `switch_hot_pcs.py` (ventanas con desensamblado), `switch_hot_lines.py`, `--group` (juego / renderer / libc…),
  `--inclusive` (pilas); `--from-report N` para saltar la carga; no hacer capturas durante una medida (pixelPeek para el
  juego ~250 ms). Lote 6: "muestras tomadas donde está la instrucción no terminada más antigua" y censo por clase de
  instrucción (loads/stores/entero/FP). El mecanismo exacto de pausa no se describe.
- **Análisis que encontró ganancias**: (a) cuota de muestras en la **primera instrucción de un bloque al que solo se
  entra por salto lejano** = código casi siempre ejecutado puesto fuera de línea → `__builtin_expect` (ideas 262, 265:
  **main -5,6 %, draw -6,0 %, todo -3,1 %** en build plain a relojes normales; en la release PGO+LTO esperar la mitad:
  1,8 % de sus muestras detrás de saltos lejanos frente a 8,0 % en plain). (b) Muestras por bucle de máquina en vez de por
  función: 88 % en bucles, los 10 más calientes un tercio (lote 7).
- **Tabla "qué muestran las muestras" → veredicto** (optimising-functions "Reading the samples"; guide §3.1): load justo
  tras store de los mismos datos (fallo de store forwarding) → quitable; ida y vuelta por la pila → quitable; cambios de
  modo flush → quitable si se demuestra; mismo input releído → quitable; tráfico sin trabajo → quitable; loads de campos
  repartidos en un dispatcher = fallos de caché → **no se arregla reescribiendo a mano**; atómicos → no; tiempo en
  llamados → los candidatos son los llamados; perfil plano → dejarlo.
- **Rankings no se trasladan** PC/Ryujinx/consola (sub_82759C98: consola 105, PC 1; sub_827E6F50: consola 361, Ryujinx
  2); 11 de 21 natives a mano elegidos con PC/Ryujinx no pasaban el filtro. Umbral para escribir a mano: ≥2 % del hilo que
  limita, en escena por debajo del objetivo, y que las muestras muestren un coste quitable.
- **Nosotros**: si no tenemos muestreador en consola, es la pieza que más multiplica (sin él, todo lo demás es a ciegas).
  Debe atribuir PCs dentro de `.so` de mods (direcciones del loader) además del NRO. El análisis de "bloque entrado por
  salto lejano" importa sobre todo en código **que PGO no cubre**: los `.so` de mods (compilados por terceros), partes de
  Aurora/JSystem no ejercitadas en el entrenamiento, libs precompiladas.
- **Esfuerzo**: M (muestreador) + S (scripts). **Riesgo hooks**: ninguno; `__builtin_expect` dentro de funciones
  enganchadas cambia el layout del cuerpo, no el inlining (bajo).

### 5.2 llvm-mca con el modelo A57
- **Qué**: los bloques calientes (pesados por cuentas exactas) por `llvm-mca` (Cortex-A57): 70 % de ciclos en cadenas de
  dependencias; un quinto en dot products y shuffles. Producto de matrices sin transponer ni sumas por pares: tres
  productos encadenados **308 → 107 ciclos modelados**; cadena de transformadas 4359→2961 instrucciones, -14 %; test de caja
  -30 % instrucciones; "una carga de 16 B de dos stores de 8 B espera en el A57". Lote 3 ideas 147, 188.
- **Nosotros**: aurora_mtx (PSMTXConcat, MTXMultVec…) y la conversión de vértices/índices de Aurora son candidatos
  naturales: comprobar que usan NEON por filas (fmul/fmla de lanes enteras) y no transponen. `objdump` del ELF de GCC →
  `llvm-mca -mcpu=cortex-a57`. Ojo: los natives de BK eran de BK y se reconocen como no universales.
- **Esfuerzo**: S (análisis), M (reescritura). **Riesgo hooks**: si algún mod engancha funciones MTX, mantener símbolo y
  firma; bajo.

### 5.3 Store-to-load forwarding en el A57
- **Números**: un load de 4 B de un vector recién guardado esperaba al store: **3/4 del tiempo de un bucle** (idea 273);
  el A57 no reenvía cuatro stores estrechos a una carga ancha (cc2 §2: en SASRT, junto con la liveness, **-2,5 % CPU del
  proceso**, main -3,3 %); 2043 accesos arreglados (268); "loads de pila que esperan dos stores más pequeños: 0,4 %"
  (lote 5 "Ruled out": a veces no compensa).
- **Nosotros**: patrones C++ típicos: escribir `Vec`/`Mtx` campo a campo y leerlo como `float32x4_t` (o `memcpy` de 12/16
  B), uniones float/int, structs devueltos por la pila. Buscar con el muestreador "load justo tras store".
- **Esfuerzo**: S–M por sitio. **Riesgo**: bajo.

### 5.4 Cosas medidas lentas o ruido en consola (no repetir)
| Probado | Resultado | Doc |
|---|---|---|
| Cierres de inlining más grandes | draw +11 %, código 157 KB vs 16 KB | lote 1 "Batch 1 on the console", port 709 |
| Marca fuera de línea "fría" que no era rara | 1,2 puntos del main | lote 1 |
| `-Os` en código caliente | más lento en hilo de juego | guide §2.4 |
| `preserve_none` en todas las funciones de invitado | +0,5 a +1,4 % | lote 6 "Tried and dropped" |
| Más registros fijos (base, r1) | +0,6 / -0,3 % | lote 6 |
| Quitar todas las barreras de bucle | suma 0 (unos -19 %, otros +21 %: sin registros) | lote 6 |
| Pasar r1, r3–r7 en registros entre copias | +0,3 a +0,8 % | lote 4 |
| Devolver ctx y base desde el llamado | +2,8 % | lote 4 |
| Menos cambios de modo flush (idea 1 CC2) | muestras 2,18→1,77 % pero un bucle más lento (spills) | sasrt-batch-cc2 §3 |
| Núcleos propios para hilos del juego | +0,5 / -0,9 / -0,4 %: nada | lote 5 |
| Ramas mal predichas | 5 % como máximo, cola larga | lote 6 |
| 9 MB menos de código | nada | lote 3 |
| Spinning de locks (port 674) | nada | lote 1 |
| Atómicos relajados, fences partidos | sin ganancia medible | "What the other ports found" |
| Pares de loads/stores adyacentes a mano | GCC ya los empareja | ídem, idea 53 |
| Prefetch de stores | más lento | memory-predictor "What lost" |
| Prefetch de muchas líneas a L1 | 7–11 % de muestras en PRFM | ídem |
| Logs/tablas aprendidas, fans | 0 / +11,7 % | ídem |
| Bucles de texto (strcmp/strlen) inline en 779 sitios | costaban registros; mejor una función compartida (81 % de comparaciones terminan en ≤3 bytes) | idea 222, 233 |
| memcpy/memset constantes inline hasta 256 B | en lote, sin número aislado | idea 64 |
| `fabsf` por memoria como FABS (473 sitios) | sin cambio | lote 4 |
| Cards más baratas (161, 165) | test límite: quitar todas = 2–3 % del main aunque eran el 11 % de las instrucciones | lote 3 |

---

## 6. Optimización a mano de bucles calientes: lecciones no-PPC
- **El límite primero** (lote 3, build N): quitar *por completo* un coste antes de optimizarlo. Las cards eran 11 % de las
  instrucciones y valían 2–3 % del main: el procesador las hace mientras espera memoria. → Para nosotros: antes de
  optimizar, p. ej., el coste de los trampolines de hooks de Twilit o de la interpolación, medir el build sin ese coste.
- **Puerta de 5 condiciones** para escribir a mano (optimising-functions "The gate"): perfil de consola, hilo que limita,
  ≥2 %, ya en su mejor forma automática, y coste quitable visible en las muestras; si no se puede escribir la línea de
  evidencia, no se escribe. Tras escribirlo: si el siguiente perfil de consola no lo apoya, se quita.
- **Verificación diferencial** (guard): ejecutar original y versión optimizada con las mismas entradas en PC/emulador,
  comparar registros y bytes escritos; comprobar que se alcanzó ("un check que no corrió no prueba nada"); repetir hasta 3
  pasadas para descartar otros hilos (§2.5 guide). Para nosotros: reemplazos de MTX/vértices comparados contra la versión
  C en PC.
- **Ganancia esperable**: un buen native a mano quita 7–26 % *de su propia función*, raramente medible en el frame
  (guide "Set expectations").
- **Orden que pagó** (guide §4): PGO+LTO primero, pases generales segundo, copias tercero, natives a mano al final; PGO
  nuevo tras cada cambio.
- **Ramas**: el compilador puso el camino habitual lejos (GCC tomó "por debajo de cero" como improbable; 2,4 % del main
  en la primera instrucción de allí; incluso la release entrenada tenía 51 657 de 73 410 comprobaciones fuera de línea)
  → `__builtin_expect` donde el muestreo lo marque (idea 262).

---

## 7. Predictor de variantes de shader y caché DKSH comprimida

- **Qué**: (1) de una lista corta de pipelines grabada, predecir los pipelines del resto del juego por similitud de
  shaders (Jaccard de registros de constantes float, igualdad/solape de fetch masks, 10 vecinos, puntuación por votos) y
  compilarlos offline; copias por resolución (720/1080/alturas impares) y dock/undock; versiones "genéricas" mientras se
  compila la propia. (2) **Caché DKSH v2**: cada variante un frame zstd contra un diccionario de 128 KB entrenado en DKSH;
  el NRO descomprime al construir el pipeline; los registros que compila la consola se escriben sin comprimir.
- **Números** (ssasr-nx): ~92 % de las variantes nuevas por circuito eran shaders de píxel no vistos; una carrera + predictor
  → 90 % del juego conocido con 33 904 variantes, 99 % con 72 246; compresión 1015→162 MB (**6,2×**, 3,6× sin diccionario);
  en consola ~**0,1 ms por registro** (3075 en 247 ms). BK: 1135 variantes 6,58→0,95 MB (6,9×), 145 registros en 12 ms en
  Ryujinx. Primer arranque con caché nueva indexa 78 015 registros en 3,4 s. Trampas: la caché va ligada al paquete GLSL
  exacto (claves = FNV del texto: con el GLSL nativo 451 variantes recompiladas en menús); un NRO viejo trunca una caché v2
  (lee "BDKC" y el tag, no la versión); el diccionario necesita ≥6000 variantes para medir bien su ratio.
- **Doc**: shader-variant-predictor.md entero. Autor: sesión de ssasr-nx (Chansey), merges en la base ports 509/510.
  Depende de zstd (BSD) y Python 3.14 `compression.zstd`.
- **Nosotros**: nuestros pipelines salen de configuraciones GX/TEV (no de un conjunto finito de shaders del juego), y ya
  tenemos la lista portable de 877 recetas (39,8 KB), Shader Tour y caché por zona. El **predictor por similitud** encaja
  poco: el universo de configuraciones GX de TP es cerrado y lo cubrimos grabando (Tour). Lo que sí encaja: (a) la
  **compresión con diccionario** si distribuimos DKSH precompilados (deko3d) en vez de compilarlos en consola, o para
  acelerar la lectura de la caché de SD; (b) la regla "versión en la cabecera que el lector viejo rechace" (su bug de
  truncado); (c) las copias por resolución solo si alguna constante de nuestros pipelines depende de la resolución
  (no parece). No afecta al FPS estable del hilo principal, sí a tirones/arranque.
- **Esfuerzo**: M (compresión), L (predictor). **Riesgo hooks**: ninguno.

---

## 8. Ideas extra derivadas para nuestro caso (no están tal cual en los docs)

- **Modo "veneno" para registros caller-saved en los trampolines de hooks**: análogo de `banjo_hot_poison_dead`
  (cc2 §1: el guard es ciego a lo que ambas formas comparten; el veneno lo saca a la luz como crash/NaN). Una build de
  depuración que, al volver de cada hook de mod, rellene x9–x17 y v16–v31 (y los demás caller-saved) con basura detectaría
  cualquier código compilado con suposiciones IPA-RA (p. ej. una lib o un TU LTO sin `-fno-ipa-ra`) antes de que llegue a
  jugadores. **Esfuerzo** S–M. **Riesgo**: solo build de diagnóstico.
- **Clones/ICF de funciones enganchables**: ver §2.3 (comprobación con `nm` en cada release, encaja en `abi_parity.py`
  o en el gate).

---

## 9. Ranking por valor esperado para Dusklight (hilo principal, Twilit, 1020 MHz)

1. Método de medida §1.1/§1.2 (S, habilita todo, riesgo 0).
2. Higiene PGO §2.1 + entrenar con Twilit (S; pérdidas silenciosas medidas de 9 % FPS y +70 %/draw).
3. `noipa`/`noclone` en enganchables y `noinline` solo donde el catálogo engancha §2.3 (S–M; seguridad + inlining
   recuperado: hooked pequeños +188 %).
4. LTO bien hecho §2.2 (L; la mayor ganancia medida: SASRT +9,2 % FPS, BK main 9,81→5,18 ms con PGO; riesgo alto
   mitigado por 3, flags repetidos en el link y el gate).
5. Muestreador en consola + "bloque entrado por salto lejano" + censo por clase §5.1 (M; -5,6 % main en plain).
6. Prefetch manual en recorridos de listas con las reglas de §3.2 (M; BK -21 % main por reglas, PGR4 -2 %).
7. Caminos rápidos atómicos en semáforos/colas de la emulación OS y traspaso FIFO §4.1 (M; BK todo -6,1 %, draw -9 %).
8. `__builtin_expect` en código fuera de la cobertura PGO §5.1/§6 (S).
9. GOT / datos calientes §4.3 (S medir; 5 % del render en GOT allí; riesgo con símbolos de mods).
10. Store forwarding + llvm-mca en MTX/vértices §5.2/§5.3 (M; 308→107 ciclos modelados; -2,5 % CPU en SASRT con otros).
11. Stores silenciosos en resets por frame §3.5 (S por sitio; 2,15→1,6 % de núcleo en un bucle).
12. Modo veneno caller-saved en trampolines §8 (S–M; corrección, imprescindible antes de LTO).

Fuera del top: A/B `-O3`/`-O2` y tope de funciones gigantes (S), `-moutline-atomics` (S), BOLT (L, ~0 en hilo de juego
sobre PGO, GPL-3.0, riesgo alto), trail helper (L, PGR3 +2,4 %), censo de fallos de caché (L), caché DKSH comprimida (M,
solo carga/tirones), predictor de variantes (L, encaja poco).
