# Instalador del pack HD de Storm (Dusklight HD) dentro del port

Rama `hd-pack-lab`, 2026-12-14. Laboratorio: no publicado.

## Qué hay publicado (medido el 2026-12-14)

GameBanana mod 722358 «Dusklight HD (Twilight princess Remade by hand)», 0.9.3. Los ficheros «manual install»
son zips de ~300 bytes con un único acceso directo `.url` a transfer.it:

| Fichero GameBanana | transfer.it | Contenido real |
|---|---|---|
| `dusklight_hd_20_pc.zip` «MANUAL INSTALL PC 2.0» (id 1919574) | `eaIw3e5VlDZC` | `Dusklight HD 2.0 PC.zip`, 3 242 107 313 B |
| `dusklight_hd_android-mobile_20.zip` (id 1919564) | `u2GbCDhh0JBL` | `Dusklight HD Mobile Android 2.0.7z`, 4,99 GB |
| `dusklight_hd_20_pbr.zip` (id 1919685) | `uaLVDahFSDgS` | `Dusklight HD 2.0 PBR.zip`, 8,3 GB |

transfer.it es MEGA por debajo: `POST https://bt7.api.mega.co.nz/cs?id=1&x=<handle>` con
`[{"a":"f","c":1,"r":1}]` lista los nodos (clave `k` en claro: 32 bytes, clave AES = mitad1 XOR mitad2,
nonce CTR = bytes 16..23); `[{"a":"g","n":"<nodo>","g":1,"ssl":1}]` da la URL de descarga, que admite
rangos con el sufijo `/<inicio>-<fin>`. El fichero viene cifrado con AES-128-CTR (contador = nonce ‖ índice
de bloque de 16 B en big endian), así que cualquier rango alineado a 16 B se descifra por separado.

El zip de PC, leído solo por su final (4 MB por rango): zip normal (sin zip64), 5511 entradas, 4993 DDS en
deflate con data descriptor, 518 carpetas; 4,77 GB descomprimido, la entrada mayor 48 MB.

| Carpeta | Descomprimido |
|---|---|
| 2 - Environments & Objects | 3508 MB |
| 1 - Characters & Enemies | 739 MB |
| 6 - Inactive Alt Textures | 392 MB (536 DDS; 478 no tienen otra copia y se activarían) |
| 4 - UI & HUD | 87 MB |
| 3 - Cutscenes & Missions | 42 MB |

El cargador de Aurora (`load_replacement_directory`) registra todo `.dds/.png` de forma recursiva, así que la
carpeta «Inactive» copiada tal cual cambiaría texturas. El instalador la salta por defecto.

## Por qué no es el Mod Store de Storm

Su mod descomprime con programas externos (tar/unzip/7z/python), cosa imposible en Switch, y su código no tiene
licencia. Este instalador es código propio del port: de su fuente solo se tomaron hechos (id 722358, que los
manuales son `.url` a transfer.it, la convención «Hotfix <versión> WINDOWS <n>»). No se copia código suyo, así
que no depende de su permiso; el pack sigue siendo suyo y se baja de sus enlaces oficiales.

## Diseño

Núcleo portable `src/dusk/hd_pack/hd_pack_core.{hpp,cpp}` (sin Switch; probado en host), integración
`src/dusk/hd_pack/hd_pack.cpp` (hilo de trabajo, borealis::http, AES de libnx, recarga de texturas).

1. **Versión**: API de GameBanana → el «manual install PC» de versión más alta (descripción o nombre), más sus
   hotfixes «Hotfix <misma versión> WINDOWS <n>» en orden.
2. **Fuente**: zip pequeño → `.url` → transfer.it → nodo MEGA → URL. Si el fichero de GameBanana ya es el
   archivo (hotfix pequeño, ≤ 256 MB) se baja entero a memoria.
3. **Índice sin bajar el pack**: final del zip por rango (EOCD + directorio central, ~1 MB).
4. **Plan**: entradas `.dds/.png` con ruta segura (sin `..`, sin absolutas), sin la carpeta Inactive; un hotfix
   pisa la misma ruta del base. Se compara con el manifiesto (`hd_pack/manifest.json`: ruta → CRC-32 y tamaño):
   solo se baja lo que falta o cambió; lo que ya no está en el pack se borra (solo ficheros que instaló él).
5. **Descarga en streaming**: las entradas a bajar se agrupan en tramos contiguos (huecos < 1 MB se leen igual),
   se piden en trozos de 8 MB alineados a 16 B, se descifran y se descomprimen al vuelo (tinfl, ventana de 32 KB)
   a `<destino>.part`, se comprueba CRC y tamaño y se renombra. No hace falta espacio para el zip: solo para lo
   descomprimido (4,4 GB sin Inactive) + margen.
6. **Reanudar**: el manifiesto se guarda cada 64 ficheros; si se corta (red, HOME, batería) la siguiente pasada
   solo baja lo que falta.
7. **Destino**: `texture_replacements/Dusklight HD/` (subárbol propio: quitar el pack = borrar esa carpeta; no
   toca otras texturas del jugador). Al acabar, `texture_replacements::reload()`.

Memoria en Switch: un trozo de 8 MB + el estado de tinfl (~11 KB) + 32 KB de ventana. Nada del pack en RAM.

## Lo que queda abierto

- Si el jugador ya copió el pack a mano en la raíz de `texture_replacements`, habría dos copias (gana la de
  menor orden; ocupa el doble). Avisar y ofrecer borrar la manual.
- PBR (8,3 GB, trae un `.dusk`) y el pack Android (7z) no entran: el `.7z` necesitaría el LZMA SDK.
- Interfaz: en el lab se lanza desde el menú de mods/ajustes; falta la pantalla definitiva con progreso.
- Aviso de Storm: es su pack; pedirle el visto bueno antes de anunciarlo (no hace falta licencia de código).
