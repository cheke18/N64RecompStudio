# Agent_Memory.md — N64RecompStudio (ports Android NDK: SM64, Mario Kart 64 y Star Fox 64)

## Reglas Estrictas de Operacion y Proteccion de SSD
1. **Proyectos y partidas (29-nov-2026, noche):** el usuario autoriza reexportar desde cero, sobrescribir y desinstalar cuando haga falta, y ya no pide conservar partidas guardadas ni APK viejos. No duplicar proyectos masivos sin necesidad.
2. **Edicion quirurgica:** Editar exclusivamente archivos fuente en `templates/android_ndk/app/src/main/cpp/` y copiar solo el archivo modificado a `build/Release/android_projects/NSME/app/src/main/cpp/` para compilaciones incrementales (~9s).
3. **Control de espacio en disco:** No crear copias de respaldo de carpetas completas, ni logs infinitos en disco, ni caches adicionales de Gradle/CMake.
4. **Modo Planificacion:** Ante cambios estructurales o de renderizado/audio, presentar primero un plan breve y esperar aprobacion antes de modificar codigo.

## Estado Actual del Proyecto (Verificado)
- **Boot & Hilos OS N64 (`main.cpp`):**
  - `BOOTPROC` (`0x80246DF8`) inicia hilos `1`, `0`, `3`, `4` (audio) y `5` (`thread5_game_loop` en `0x80248AF0`).
  - `n64_os_pi_start_dma` entrega confirmacion inmediata a `ioMesg->hdr.retQueue` (`+0x04`).
  - `n64_os_recv_mesg` espera en una variable de condicion: la despiertan `osSendMesg`, los eventos y el VBlank. Ya no hay direcciones de colas de SM64.
  - **Eventos libultra (28-nov-2026, genericos):** el exportador engancha `osSetEventMesg` y `osViSetEvent` (sin sustituirlas); el runtime envia VI cada VBlank y SP/DP/SI/PI al terminar cada operacion, asi que el planificador del juego lanza el mismo sus tareas graficas y de audio. `send_display_list` solo actua si no hay eventos. `pulseOsEventQueues` solo escribe en colas vacias con un hilo esperando y sin mensajes reales en 500 ms (temporizadores `osSetTimer`, gestores).
- **Carga del segmento main (28-nov-2026):** `loadRomFromAssets` debe copiar con `g_rdram[(off+i)^3u]` (antes `memcpy` crudo dejaba la `.data` con bytes invertidos: `gAudioHeapSize` leia `0x50110300` y `audio_init` borraba toda la RAM en carrera con el hilo 5). Con el fix: el juego llega a `dma=41` y emite su primer frame.
- **Falso NMI corregido (28-nov-2026):** nunca enviar `0x68` a `gIntrMesgQueue` (`0x8033AE08`): es `MESG_NMI_REQUEST` y dejaba `gResetTimer=1`. Solo `0x66` (vblank).
- **Arranque como el hardware:** IPL3 copia solo 1 MiB; se borra la BSS segun `entry.s` (`0x8033A580` + `0x2CEE0`). `ctx.f_odd` DEBE apuntar a `&ctx.f0.u32h` (antes un global de 4 bytes: corrupcion de memoria y constantes `double` rotas).
- **Deteccion generica de secciones (28-nov-2026):** `RomAnalyzer.cpp` ya no tiene limites de SM64. `detectSections` agrupa los `jr ra` de la ROM, elige la VRAM que hace coincidir mas destinos `jal` con prologos (>= 8 votos y el doble que la segunda) y toma los limites de las referencias de carga (comandos/tablas o pares `lui/addiu`). El principal se carga donde dice el CIC (ver abajo); con CIC desconocido se acepta la entrada de la cabecera o 1/2 MiB por debajo. Las secciones que comparten VRAM llevan sufijo `_cN` y `func_table.c` elige segun lo que haya en RDRAM; solo se descartan las que pisan el codigo principal. Las funciones del escaneo inicial que caen dentro de otra seccion (mismo codigo con direccion falsa) no se exportan. Segunda pasada generica: `jal` con retornos tempranos y funciones apuntadas. En una seccion superpuesta los prologos sin referencias solo cuentan si no parten ninguna funcion referenciada. MIO0/Yay0/Yaz0: ver "Codigo comprimido". Excluye funciones de hardware, salvo las del principal llamadas desde otra seccion. Probado: SM64 identico (4616 funciones); Star Fox 64 1653 funciones y 8 bloques MIO0 con codigo; 292 ROMs analizadas sin fallos.
- **Arranque por CIC (29-nov-2026):** `n64_boot.h` (compartido por runtime y `RomAnalyzer`) identifica el CIC por CRC32 del IPL3 (ROM `0x40`..`0xFFF`: 6101, 6102, 6103, 6105, 6106, 7102) y da la direccion de carga: cabecera menos `0x100000` (6103) o `0x200000` (6106). El runtime deja ademas `osTvType`, `osRomBase`, `osResetType` y `osMemSize` (8 MiB) en `0x80000300`. Los apanios propios de SM64 solo actuan con `NSM?`. Verificado en ejecucion: F-Zero X (6106) ejecuta bootproc en `0x80067060` y crea sus hilos; despues se detiene (falta `0x800C2B30` y su libultra mas nueva no casa con las firmas de PI ni de mando). 6103 solo comprobado en el analisis.
- **Segundo juego: Mario Kart 64 `NKTE` (29-nov-2026):** exportado sin parches a mano en `build/Release/android_projects/NKTE` (`com.n64recomp.nkte`, recompilacion en `recomp_out/NKTE`). Verificado en el emulador: titulo, seleccion de personaje y pista, carrera en Luigi Raceway con HUD y minimapa a ~30 FPS. PENDIENTE: los cuadros y rotulos de los menus salen en blanco o negro (probable causa: las subrutinas del descompresor TKMK00, ensamblador a mano `0x800402FC` y `0x80040A60`..`0x80040C94`, quedan como stubs). El sonido ya funciona (ver "Audio NEAD").
- **Reglas del exportador para otros juegos:** una funcion que N64Recomp no encuentra (`No function found for jal target`) hace descartar a quien la llama: asi se perdia el codigo de carga de texturas de MK64 (llamaba a `osInvalDCache` desde un overlay). Las cargas hacia `$zero` (`0 = MEM_W(...)`) se reescriben como `(void)`. Eliminadas las firmas de `osSpTaskLoad`/`osSpTaskStartGo` (enganchaban funciones del juego; las tareas llegan por MMIO) y endurecida la de `osRecvMesg` (en MK64 coincidia con 10 funciones del juego).
- **Exportacion reproducible (28-nov-2026, verificada en carpeta temporal):** recompilacion + exportacion generan las mismas 4616 funciones que NSME (0 cuerpos distintos) y los mismos 8 ganchos. Las > 400 instrucciones (38), que `third_party/N64Recomp/build/Release` descarta en silencio, las recupera `RecompilerEngine.cpp` (`funcs_large.c`) con `third_party/N64Recomp/build_dbg/Debug/N64Recomp.exe` (destinos JAL como `[patches] stubs`). DEPENDENCIA fuera de git: sin ese binario quedan sin recompilar (ADVERTENCIA en el log). En NSME las funciones del menu se anadieron a mano en `recomp/funcs_menu.c/.h`.
- **OJO:** `exportAndroidProject` y `recompileRom` BORRAN su carpeta de destino. Para probar, exportar a una carpeta temporal, nunca sobre NSME.
- **Ganchos del exportador (limpios):** `send_display_list` `0x80246C10` (`n64_on_send_display_list`), `osCreateThread` `0x803226B0`, `osRecvMesg` `0x80322800`, `osSendMesg` `0x80322C20`, `osPiStartDma` `0x80324460`, `osContInit` `0x80323CC0`, `osContStartReadData` `0x80323A60`, `osContGetReadData` `0x80323B24`. Eventos: `osSetEventMesg` `0x803225D0`, `osViSetEvent` `0x80322640`; `osAiSetFrequency` `0x80325970` (stub -> `n64_os_ai_set_frequency`).
- **Mando (main.cpp):** HLE de los tres `osCont*`; overlay N64 completo (stick +-80, A, B, Z, Start, L, R, 4 botones C y cruceta D-Pad de 8 direcciones) con un unico layout (`padLayout` + `dpadGeometry`) para dibujar y tocar, multitactil. Columna izquierda: L, cruceta, Z, stick; no tapa la imagen 4:3 en pantallas ~20:9 o mas anchas (margen 0.38 u). Los 14 controles (D-Pad, L, Z, R, C) verificados en el emulador por los bits que lee el juego. `func_80248824` es en realidad `init_controllers`.
- **Sprites del mando (28-nov-2026):** los controles se dibujan con `assets/controls_atlas.png` (en realidad un JPEG 864x1152 con extension .png; coordenadas en `kSprites`). Se carga por `AAssetManager` + JNI `BitmapFactory.decodeStream`; el fondo (conectado al borde, brillo < 56) se vuelve transparente con alfa segun el brillo (sin halo sobre la imagen). El atlas no trae icono de Start (capuchon tenido de rojo + triangulo) y trae el capuchon dibujado sobre la base: `buildAtlas` lo copia a un hueco libre y rellena la base. Pulsado = mas brillante. Copiar tambien `assets/` al sincronizar plantillas. Los 17 controles verificados por los bits que lee el juego (el log `PAD leido` se corta a las 60 entradas por proceso: reiniciar la app antes de probar).
- **ESTANDAR DE PLANTILLA: controles texturizados (28-nov-2026):** todo port Android que genere `N64RecompStudio.exe` incluye por defecto los botones con textura. `exportAndroidProject` copia la plantilla completa (`copyDirectoryRecursive`, solo omite `.gradle`/`build`/`.cxx`), asi que `assets/controls_atlas.png` llega a `app/src/main/assets/` sin codigo adicional (verificado con una exportacion en carpeta temporal). El exe usa `build/Release/templates/`, que `cmake --build build --config Release` actualiza desde `templates/` en cada ejecucion, aunque no vuelva a enlazar (comprobado). No quitar el atlas ni volver al dibujo geometrico.
- **Mando fisico (29-nov-2026):** `main.cpp` lee teclas y ejes de mandos Bluetooth/USB y los combina con el tactil (`readController`: OR de botones, gana el stick mas inclinado). A->A, B/X->B, Y->C arriba, stick derecho->C, L1->L, R1/R2->R, L2->Z, gatillos analogicos (LTRIGGER/BRAKE->Z, RTRIGGER/GAS->R), cruceta, Start. Select/Mode/Atras abren el menu, que se navega con cruceta/stick, A y B. El manifiesto incluye `keyboard|navigation` en `configChanges` para que conectar un mando no recree la actividad. Verificado con un gamepad virtual (`adb shell uinput`); sin probar con un mando real.
- **Menu lateral (29-nov-2026):** `menu_overlay.cpp` compone el panel con `assets/menu_atlas.jpg` y texto del sistema (Canvas por JNI) solo cuando cambia. Se abre con el tirador del borde izquierdo, deslizando desde el borde, con Atras (asi llega el gesto del sistema) o Select, y pausa la emulacion. Opacidad de los controles tactiles (0 = ocultos y sin responder), 4:3 / pantalla completa (estirada, no panoramica), volumen, reanudar y reiniciar (relanza el proceso). Ajustes en `menu.cfg`.
- **Pausa y estados (29-nov-2026):** en pausa el hilo de VBlank no entrega eventos y los hilos del juego quedan en `osRecvMesg`. `savestate.cpp` guarda RDRAM, registros de cada hilo, TLB, eventos, MMIO, DMEM, EEPROM y SRAM en `state_N.bin` (3 ranuras, ~8,1 MB). Solo carga si cada hilo espera en la misma cola y con la misma cadena de llamadas nativas (si no, avanza VBlanks y reintenta, hasta 180); por eso un estado solo vale para la misma compilacion de la app. Cargar tambien devuelve la partida (EEPROM/SRAM) al momento del estado. Verificado en SM64 (incluso tras reiniciar la app) y en MK64.
- **Partidas exclusivas por ROM (29-nov-2026, pedido por el usuario: nunca deben aparecer en otro juego):** guardados y estados van en `files/saves/<ID>-<huella de toda la ROM>/` (`romSaveDir` en `main.cpp`). Android separa por aplicacion, pero dos ROMs con el mismo ID (hack, traduccion, revision) comparten paquete. Los archivos antiguos sueltos en `files/` ya no se leen ni se migran; `menu.cfg` (ajustes) sigue en `files/`. Probado en el emulador con dos Dr. Mario que solo difieren en 1 byte. Las partidas de prueba del emulador se borraron.
- **Segundo plano (29-nov-2026):** con la app oculta o sin foco (`APP_CMD_PAUSE` / `LOST_FOCUS`) no hay VBlank, los hilos del juego duermen (en `osRecvMesg`, `pause_self` o `n64_trace_func`), el audio se pausa y el bucle de render se bloquea. Medido en SM64: 0 % de CPU; vuelve solo al regresar.
- **Codigo comprimido (29-nov-2026):** cada bloque MIO0/Yay0/Yaz0 con codigo y direccion deducida se descomprime al final de `recomp_rom.z64` (solo para recompilar; el APK lleva la ROM original) y es una seccion mas. Sus funciones se llaman `func_XXXXXXXX_cN`. Con bloques comprimidos el principal termina donde empiezan. Las llamadas a una direccion compartida las resuelve `func_table.c` en ejecucion comparando las instrucciones que hay en RDRAM (`n64_rdram_base`). Tambien RZIP y overlays reubicables (ver abajo).
- **RZIP de Rare (29-nov-2026):** marca `0x1172` + tamano + DEFLATE crudo (inflador propio en `RomAnalyzer.cpp`). El bloque de datos que sigue al de codigo se anade a la misma seccion (tablas de saltos y de punteros). Un bloque con pocos votos adopta la direccion que comparten otros dos. Generico para todos: funciones con `lui` antes del `addiu sp`, fin en `b` hacia atras, comienzo del bloque como funcion, punteros en los datos de otros bloques cargables a la vez, funciones de hardware llamadas desde otra seccion y bootproc por debajo de `0x80001000` (carga en `0x80000400`).
- **libultra comprimida (29-nov-2026):** el exportador aplica sus ganchos en el bloque `_cN` que lee el registro Status (Banjo-Kazooie la lleva ahi). Las reescrituras `MEM_*` separan los argumentos respetando parentesis.
- **Overlays reubicables de Zelda (29-nov-2026):** tabla de archivos (`dmadata`), tabla {vrom, vram} y pie de reubicacion de cada overlay; van al TOML como secciones con `relocs` (funciones `func_XXXXXXXX_rN`). `func_table.c` los reconoce en RDRAM por huellas que ignoran los campos reubicados y fija `section_addresses`. `RecompilerEngine::writeSubset` conserva todas las secciones y sus reubicaciones. Sin probar con Majora's Mask en ejecucion.
- **Runtime (29-nov-2026):** los hilos nacen con SR `0xFF01` (Banjo se congelaba si no veia IM4); con planificador, el VBlank va a la cola del gestor de video de libultra (evento 7) si la registro; las tareas de audio `n_audio` no pueden tratarse como ABI1 (corrompian la memoria). Con eventos de libultra registrados el planificador ya no inyecta mensajes falsos: durante el arranque hacian que Zelda leyera datos a medio cargar (se bloqueaba 1 de cada 4 veces). Los avisos SP/DP que no caben en la cola del juego se guardan y se entregan al haber hueco (Zelda se quedaba congelado al azar).
- **Recompilador sin ventanas (29-nov-2026):** la build de depuracion de N64Recomp (funciones grandes) abre `Debug Assertion Failed` cuando falla; `RecompilerEngine` la lanza en un escritorio oculto y cierra el proceso al aparecer el aviso (esa funcion queda sin recompilar).
- **Codigo paginado y mas compresiones (29-nov-2026):** GoldenEye no comprime su codigo: lo ejecuta en direcciones mapeadas por TLB. Si hay una seccion en `0x7F000000`, el arranque pasa a `0x70000000` y `get_function` redirige las direcciones KSEG0 bajas. Descompresores nuevos: gzip (Blast Corps), `0x1173` + 3 bytes con paginas de 4 KiB unidas (Perfect Dark) y RNC metodos 1 y 2 con comprobacion CRC (Turok; su arranque diminuto comparte direccion con el juego). Funciones: GoldenEye omitidas 1424 -> 154, Perfect Dark 72 -> 5235, Turok 9 -> 2354, Blast Corps 59 -> 1603. NINGUNO de los cuatro se ha ejecutado; GE y PD necesitarian paginacion por TLB en el runtime. Pendiente: tablas de saltos de GoldenEye en su segmento de datos comprimido (27 funciones) y Banjo-Tooie (2 bytes de tamano + DEFLATE, codigo principal cifrado).
- **Audio n_audio (29-nov-2026):** `audio_hle.cpp` lo decodifica (bufers fijos de 184 muestras, direcciones fisicas, mezclador lineal propio); el formato se consulto en `alist_naudio.c` / `alist.c` de mupen64plus-rsp-hle (GPLv2) y la implementacion es propia. Banjo-Kazooie: sin comandos desconocidos, sin saturacion ni cortes entre bloques en 73 s capturados, 4 min estable. El usuario lo escucho: claro y estable (29-nov-2026). MP3 (Perfect Dark, Conker...) no esta; DK64 sin probar.
- **Catalogo tras estos cambios (29-nov-2026):** 292/292 compilan y enlazan; 218 (75 %) con >= 1000 funciones (antes 212) y 23 con menos de 100 (antes 30); ninguna ROM pierde funciones. La zona paginada solo vale entre `0x7F000000` y `0x7F800000` y con >= 100 votos o un bloque de 256 KB: una deteccion debil movia a `0x70000000` juegos normales. Donkey Kong 64 pasa de 209 a 3361 funciones (232 omitidas, sin ejecutar).
- **Compatibilidad del catalogo (29-nov-2026, 292 ROMs):** analisis y generacion C 292/292; compilacion y enlace NDK 290/292 en la pasada completa y 292/292 tras corregir y repetir California Speed y Wipeout 64. Compilar NO es funcionar: 212 juegos (73 %) tienen >= 1000 funciones detectadas, 32 entre 500 y 999, 18 entre 100 y 499 y 30 (10 %) menos de 100 (su codigo esta en un formato no cubierto: Madden, NFL Quarterback Club, Banjo-Tooie, Blast Corps, Perfect Dark V1.1, Turok, Mario Tennis, Extreme-G...). Probados en el emulador: SM64, Mario Kart 64, Star Fox 64, Banjo-Kazooie (con sonido n_audio, faltan fondos; llega a la historia) y Zelda OoT 1.2 (con sonido, introduccion; 12-20 FPS). GoldenEye usa codigo mapeado por TLB y pierde 1424 de 2233 funciones. La auditoria usa una carpeta temporal (pico 325 MB en las 3 ROMs mayores).
- **Temporizadores y prioridad (29-nov-2026):** el exportador engancha `osSetTimer` (`n64_os_set_timer`, hilo propio, se detiene en pausa y se guarda en los estados). Sin planificador, al despertar en `osRecvMesg` un hilo espera hasta 4 ms a que los de mas prioridad vuelvan a esperar. `NSME` no se reexporto: no lleva el gancho de `osSetTimer` (`NKTE` ya lo tiene). La plantilla compila con `NDEBUG` (los `NAN_CHECK` abortaban).
- **Star Fox 64 `NFXE` (29-nov-2026):** `build/Release/android_projects/NFXE` (reexportado con los ganchos de hilos, 8 bloques MIO0 en `0x8017D390`). JUGABLE en el emulador: menus, mapa y Corneria, sesiones de 5 min sin cierres (la ultima, con el codigo final: media 28,7 FPS, minimo 24, 60 de 61 ventanas >= 25); menu, guardar/cargar ranura 2 y 6 idas a segundo plano correctos (0 % de CPU en segundo plano). Los bloqueos anteriores se debian a que los hilos corrian todos a la vez: el de audio enviaba tareas mientras el principal vaciaba su cola y una acababa en la cola grafica. Ver "Planificador por prioridad". Audio: ver "Huecos y picos de audio".
- **Planificador por prioridad (29-nov-2026):** `guest_sched.cpp` deja ejecutar solo al OSThread listo de mayor prioridad (`OSThread+4`); relevo en las colas, en `osYieldThread`, en los bucles ociosos (`pause_self`) y en `n64_trace_func` cuando despierta uno mas prioritario; un vigilante quita el turno a quien no lo entrega en 100 ms. Se activa SOLO si `func_table.c` define `n64_guest_scheduler`, que el exportador escribe al enganchar `osStartThread` (`n64_os_start_thread`; tambien `n64_os_set_thread_pri`, `n64_os_yield_thread` y `n64_os_get_count`, el registro Count que antes devolvia 0). Con el activo: envio y recepcion bloqueantes como en la consola (sin caducidad de 5 s ni mensajes inventados) y los hilos arrancan en `osStartThread`, no al crearse. Sin gancho para `osStopThread` / `osDestroyThread` (SF64 no los usa). El exportador engancha una funcion de cada tipo en SF64, MK64 y SM64 (probado en carpetas temporales). `NKTE` se actualizo con permiso (29-nov-2026): solo cambiaron `func_table.c`, `funcs_43.c`, `funcs_45.c` y `missing_stubs.c` respecto a la exportacion anterior, y se copiaron sin borrar la carpeta. MK64 con planificador, verificado en el emulador: titulo, menus, carrera, 5 min (media 28,6 FPS, minimo 25,7; falta el 1,6 % del audio), guardar y cargar ranura 1, 6 idas a segundo plano (0 % de CPU), sin cierres ni avisos del vigilante. `NSME` no se reexporto: SM64 con planificador esta SIN PROBAR (pedir permiso).
- **Picos de audio SF64 (29-nov-2026, medido):** 394 s de PCM (intro y partida): 0,01 % de muestras recortadas en 32767/-32768, racha maxima 0,8 ms, un solo segundo por encima del 1 % y sin discontinuidades: no hay saturacion sostenida (no se sabe si la consola recorta en las mismas crestas).
- **Huecos de audio (29-nov-2026, causa SIN identificar):** en el emulador x86_64 los hilos del juego se frenan ~0,3-0,6 s cada 10,0 s exactos y falta audio (SF64 final: 1,7 % en 5 min; SM64 y MK64, sin planificador, tambien lo sufren). Descartado midiendo: salida AAudio, dibujo RCP, depurador (APK no depurable), fallos de pagina y `mmap`, saltos del reloj de pared, parones de las vCPU o de otro hilo del mismo proceso, y procesos periodicos lanzados por adb; no hay ningun temporizador de 10 s en el runtime. Durante la pausa el candado de las colas esta mas disputado y cada relevo tarda 10-40 ms. En este emulador `clock_gettime` es una llamada al kernel lenta (el 59 % de las muestras de `simpleperf`) y la espera de 4 ms de los hilos gastaba medio nucleo: `waitSlice` espera ahora hasta 50 ms si alguien tiene el turno (CPU de SF64 114 % -> 69 %). Siguiente paso: repetir en un dispositivo arm64 real.
- **Audio (28-nov-2026):** `audio_hle.cpp` interpreta la ABI1 de libultra (SM64) y reproduce por AAudio con un anillo sin bloqueos. Los registros AI dan el PCM, la frecuencia y `AI_LEN` (el juego se ajusta al altavoz). Verificado en el emulador: 32 000 muestras/s sin silencios a 30 FPS. n_audio no esta soportado.
- **Audio NEAD (29-nov-2026):** `audio_hle.cpp` reconoce la familia de segunda generacion (cualquier opcode `0x10`..`0x1F` en la lista; MK64, SF64, Zelda) y la interpreta aparte (`runNeadCommand`). MK64: 0 comandos desconocidos y PCM de 60 s con forma de audio (correlacion ~0,97, sin saturacion ni saltos en los tramos medidos, un pico de 32767 en carrera). Nadie lo ha escuchado. Zelda sin probar.
- **Guardado (28-nov-2026):** la RAM del PIF ejecuta los comandos joybus (EEPROM y mandos), asi que las `osEeprom*` recompiladas funcionan sin ganchos; SRAM `0x08000000` por PI. Archivos `eeprom.bin` / `sram.bin` en `internalDataPath` (escritura atomica cada 0,5 s y al pausar). 16 Kbit solo para una lista corta de juegos. Verificado: SM64 copio un archivo de partida y sobrevivio al reinicio.
- **FlashRAM y Controller Pak (29-nov-2026, SIN PROBAR con un juego):** FlashRAM de 1 Mbit (`flash.bin`, ordenes en `0x08010000`, estado e identificador en `0x08000000`; se activa cuando el juego envia una orden, si no el acceso es SRAM) y Controller Pak de 32 KB en el mando 1 (`controller_pak.bin`, comandos joybus 2 y 3 con CRC, ya formateado). Ambos entran en los estados guardados; cargar un estado crea los dos archivos aunque el juego no los use. Escritos de memoria de la documentacion: comprobarlos con un juego que los use.
- **Rendimiento (28-nov-2026):** jardines del castillo de ~14 a 28-30 FPS (30 es el ritmo nativo de SM64), medido en el emulador x86_64. El cuello eran las esperas (VBlank atado al bucle de render, ~42 Hz, y un VBlank de mas por la cola de tarea terminada), no el dibujo (parser ~1.4 ms, GL ~1 ms). Regla generica: una cola cuyo ultimo mensaje fue un pulso periodico recibe en seguida el evento ocurrido mientras nadie esperaba (`QueueHistory`, ventana de 8 VBlanks). El render dibuja al llegar un cuadro nuevo (`rcp_hle_wait_frame`), al cambiar el mando o cada 50 ms. Logcat emite cada 5 s lineas `PERF` (FPS, tiempos por fase y esperas por hilo/cola).
- **Segmento `0x8016F000` completo (28-nov-2026):** `.menu` = `0x8016F000`..`0x801A7830` (ROM `0x21F4C0`): menu + goddard. Verificado: cabeza de Mario 3D en el titulo (30 FPS) -> Start -> selector de archivos -> intro -> jardines.
- **TLB emulada (generica):** `n64_mmio.h` traduce las direcciones < `0x80000000` que cubra una pagina mapeada (`g_n64TlbPages`). El exportador reconoce por sus instrucciones (`tlbwi`/`tlbp`) las funciones de libultra que N64Recomp no traduce y las conecta con `n64_os_map_tlb`, `n64_os_unmap_tlb`, `n64_os_unmap_tlb_all` y `n64_os_probe_tlb` (SM64: `0x803223E0`, `0x803224A0`, `0x8032AF70`). Goddard la necesita (`load_dynlist` mapea el segmento `0x04000000`). Limites: la macro `SD` de `recomp.h` no traduce; no hay excepciones de fallo de TLB. Ya no existen los atajos `load_mario_head` ni `n64_goddard_stub`. En NSME las funciones nuevas estan en `recomp/funcs_goddard.c/.h` (al anadir un `.c` a mano hay que hacer `touch` de su `CMakeLists.txt`).
- **Segmento `.engine` y `LevelCommandTable`:**
  - `func_80248824` (`load_engine_code_segment`) recompilado nativamente en `funcs_70.c`.
  - Tabla `.data` de `.engine` (`0x00108624`..`0x00108A08`, `0x3E4` bytes) restaurada en `0x8038B8A4` (corregido 28-nov-2026: antes `0x8038B800`, desplazada 0xA4). Verificado: `sStackTop` (`0x8038B8B0`) = `0x8038BDA0` y `LevelCommandTable[0]` (`0x8038B8B8`) = `0x8037E2C4` (load_and_execute); cmd 0x3C = `0x80380434`. Solo se restaura si `0x8038B8B8 != 0x8037E2C4`.
- **Pipeline Grafico OpenGL ES 3.0 (`rcp_hle.cpp` / `main.cpp`):**
  - Solo display lists reales (via `send_display_list`); eliminados los reenvios con direcciones fijas. Viewport **4:3**.
  - Paso 1 (MVP, profundidad, culling, luces) y Paso 2 (TMEM, `SETTIMG`/`SETTILE`/`LOADBLOCK`/`LOADTILE`/`LOADTLUT`, RGBA16/32, CI4/CI8, IA4/8/16, I4/8, cache, combinador RDP de 1 ciclo, blend y recorte alfa) VERIFICADOS en logo y pantalla de titulo. Solo RGBA16 e IA8 se han visto en pantalla; CI y el resto sin probar.
  - **Rectangulos 2D y estado RDP (28-nov-2026):** `G_TEXRECT`/`G_TEXRECTFLIP` (los parametros vienen en los dos comandos siguientes: `0xB3/0xB2` en el Fast3D de SM64, `0xE1/0xF1` en F3DEX2), `G_SETOTHERMODE_H` (ciclo 1/2/copia/relleno, filtro, tipo de TLUT IA16/RGBA16), combinador de 2 ciclos, `FILLRECT` con borde incluido en relleno, clamp con repeticion horneada en la textura, `G_TEXTURE_GEN` con `LOOKAT` y `G_MW_LIGHTCOL`. Rectangulos 1:1 sin filtrar y recortados en sus bordes. La cabeza oscura era la falta de `G_TEXTURE_GEN` (brillo de goddard). VERIFICADO: cabeza, selector con texto, dialogos, HUD y pausa a 30 FPS.
  - **Calcomanias (28-nov-2026):** `ZMODE_DEC` (otherModeL bits 10-11 = 3) se dibuja con `GL_POLYGON_OFFSET_FILL` (-2, -2); sin ello las sombras de SM64 salian cortadas o no salian. La mano de la cabeza de Mario no es un fallo: goddard la oculta hasta la primera pulsacion de A y la vuelve a ocultar 300 cuadros despues (`func_801a4d4c`).
  - **Microcodigos (29-nov-2026):** se identifica por el texto de `ucode_data` (sin "RSP Gfx ucode" = Fast3D; "fifo 2"/"xbus 2" = F3DEX2; resto = F3DEX 1.x). F3DEX 1.x: `G_VTX`, `G_TRI1/2`, `G_MODIFYVTX`, `G_BRANCH_Z`; F3DEX2: ademas `G_QUAD`. `G_SETSCISSOR` (SM64 muestra ahora sus bordes negros de 8 lineas, como la consola) y viewport de `G_MOVEMEM`. En 32 bits `LOADTILE` usa el doble de separacion por linea. Si el RCP dibuja, ya no se muestra el framebuffer de la CPU (contenia basura). F3DEX 1.x y CI verificados con MK64; F3DEX2 sin probar con un juego.
  - **Cache de texturas, niebla y combinador (29-nov-2026):** limite de 64 MB / 4096 entradas; al pasarlo se descartan las menos usadas entre cuadros (nunca las de los 2 ultimos) y tambien con `APP_CMD_LOW_MEMORY`. Niebla (`G_FOG`, `G_MW_FOG`, `G_SETFOGCOLOR`, se activa si el mezclador la usa), segunda textura `TEXEL1` (tile + 1) y `PRIM_LOD_FRAC`. `G_TRI2` de F3DEX 1.x ya existia. SM64 y MK64 se ven igual; no se ha comprobado una escena concreta que use niebla, TEXEL1 o PRIM_LOD.
  - `SP_DMA` (`0x04040000`..`0x04040010`) conectado a `rcp_hle_write_dmem` y `rcp_hle_submit_task`.

- **Ciclo de vida (29-nov-2026):** al ocultar la app solo se destruye la superficie EGL (el contexto, shaders y texturas se conservan: recrearlo perdia ~0,5 MB por vuelta); `APP_CMD_STOP` guarda y cierra AAudio (`audio_out_close`), que se reabre solo. Android puede crear una actividad antes de destruir la anterior (dos hilos `android_main`): `g_egl` es `thread_local`, solo manda la ultima (`g_uiOwner`), `singleTask`, y ROM, partidas e hilos del juego se crean una vez (`s_gameStarted`). Quien pierde el contexto llama a `rcp_hle_gl_lost` / `menu_gl_lost`. Reiniciar desde el menu relanza el proceso. Medido en SM64: 20 vueltas a segundo plano con heap nativo estable (~30,5 MB); 8 + 8 recreaciones con el mismo proceso, sin cierres y 29-30 hilos. Cada recreacion de actividad aun suma ~0,7 MB (rara; probable controlador). Giro en el emulador (sensor, `adb emu sensor set acceleration -9.81:0:0` y vuelta): SM64 con 22 giros mantuvo proceso e hilos (27), sin recrear la actividad ni reabrir audio ni GL, sin cierres y a ~30 FPS (heap nativo 25,5 -> 26,2 MB); MK64 con 10 giros, mismo proceso y sin cierres. Sin probar en un telefono real. El manifiesto NO lo copia la sincronizacion de plantillas: en NSME, NKTE y NFXE se edito a mano.

- **Logo e icono del estudio (29-nov-2026):** `assets/studio_logo.png` (logo completo, 1024x1024) y `src/app.ico` (solo el emblema, 16 a 256 px) van incrustados en `N64RecompStudio.exe` por `src/app.rc`; `StudioLogo.cpp` carga el logo con WIC para el encabezado y el panel de inicio (visible sin ROM cargada).
- **Icono por juego (29-nov-2026):** al exportar, `AndroidExporter::addGameIcon` busca `assets/game_logos/<GameID>.png` (o `game_logos/` junto a las plantillas o en una carpeta superior) y crea un icono adaptativo (margen 13 %, fondo `#2B2D31`); sin archivo queda el icono generico. La plantilla nunca copia una carpeta `game_logos` al APK. Hay 284 logos 1024x1024, uno por GameID del catalogo; no estan en Git. NSME, NKTE y NFXE ya llevan el suyo (anadido sin regenerar) y se vio en el emulador.

- **Tema N64 del escritorio (29-nov-2026):** `applyN64Theme` en `src/main.cpp` (fondo `#2B2D31`, paneles `#34373D`, bordes de 3 px sin redondeo, titulos amarillos). Botones con `pushN64Button`: azul elegir/exportar, verde analizar/recompilar, rojo compilar APK/EXE. No usar `SmallButton`: el borde tapa el texto.

- **GoldenEye `NGEE` (29-nov-2026):** JUGABLE en el emulador (intro 3D, menus, mision Dam, 25-58 FPS). Genericos: el analizador sigue el bootproc que programa la TLB, admite saltos de cola `lui r; jr r`, recompila el modulo de descompresion en `0x70200000` y copia el segmento de datos `0x1172` junto al codigo para sus tablas de saltos; `RecompilerEngine` presenta el codigo `0x70xxxxxx` en `0x80xxxxxx` para las funciones que solo asi alcanzan sus tablas; el runtime sigue el bootproc con TLB; `rcp_hle` dibuja el `G_TRI4` de Fast3D (`0xB1`). Pendiente: cielo negro y texturas de roca ruidosas (causa sin investigar), audio sin escuchar, 10 funciones de hardware sin traducir.
- **Donkey Kong 64 `NDOE` (29-nov-2026):** arranca y llega a la intro, la pantalla de titulo y las demos de DK TV. NO esta jugable ni probado en partida: el audio se corta a los pocos segundos y en varias escenas 3D solo se ve la franja superior (sin investigar). Genericos: marcas del IPL3 CIC 6105 (`0x802FE1C0 = 0xAD170014`; `0x800002E8 = 0xC86E2000`, sin ella su proteccion deja de liberar memoria), gancho de `osAiSetFrequency` con retorno temprano, funciones apuntadas que solo LEEN registros del RCP (su planificador), `osGetThreadPri/Id(NULL)` devolvian basura (`n64_on_os_get_thread`; los proyectos antiguos no llevan este gancho).
- **Audio de DK64, diagnostico:** su planificador rearma en cada retrazo un temporizador de ~6 ms para el hilo de audio; si ese hilo se retrasa mas de un cuadro, toma un aviso atrasado antes de que se despache su tarea y ambos esperan para siempre. Retrasos medidos: traduccion arm64->x86_64 del emulador y turnos retenidos > 100 ms (sin traduccion dura ~30 s en vez de ~10 s). Una entrega diferida de temporizadores no lo arreglo y se retiro. Probar en un dispositivo arm64 real antes de tocar el planificador.
- **Juegos con < 100 funciones (29-nov-2026):** NFL Quarterback Club 99 y 2000 pasan de 14 a 1059 y 1275 (codigo al final del cartucho, direccion solo multiplo de 4; sin ejecutar). Quedan 21: Acclaim lucha (RNC sin direccion deducida), EA (Madden, NHL, FIFA), Extreme-G (LZSS), Mario Tennis, Shadows of the Empire, Ken Griffey, etc. usan compresiones propias. Banjo-Tooie: cabecera `u16 tamano>>4` + DEFLATE y codigo principal cifrado; haria falta reproducir su rutina de descifrado (no implementado).

- **Auditoria y regresion de este bloque (29-nov-2026):** se repitieron las 66 ROMs cuyo recuento de funciones cambio: 66/66 compilan y enlazan. Catalogo: 292 ROMs, 221 con >= 1000 funciones y 21 con menos de 100 (las otras 226 no se volvieron a compilar). Solo Perfect Dark pierde una funcion (5235 -> 5234, sin investigar). NFL Quarterback Club 2001 sube de 598 a 2033; los tres QB dejan cientos de funciones sin traducir. Regresion en el emulador con el runtime nuevo: SM64, MK64 y SF64 (proyectos existentes sincronizados, sin regenerar) y Zelda y Banjo-Kazooie (exportados en carpeta temporal) arrancan, dibujan y suenan sin cierres durante 45 s cada uno.

- **Bucles de espera (29-nov-2026):** el planificador solo releva al entrar en una funcion; DK64 espera al retrazo girando dentro de una (`func_80600674_c1`) y retenia el turno hasta que actuaba el vigilante (100 ms, ~20 veces en 50 s). El exportador (`addSpinYields`) mete `n64_spin_yield()` en los saltos hacia atras que releen memoria sin escribirla ni llamar a nadie. DK64: avisos del vigilante 20 -> 0 y la seccion DK TV pasa de ~15 a ~90 tareas/s en el emulador sin traduccion. Los proyectos ya exportados no lo llevan. Tambien `__f_to_ll` (`n64_f_to_ll`): el recompilador no traduce `trunc.l.s`.
- **DK64 audio, segunda ronda:** sigue cortandose (10-30 s). Con el relevo arreglado quedan despertares de hilos de 8-18 ms en el emulador. Se probaron cuatro variantes de retener o descartar el temporizador de ritmo del planificador del juego: ninguna lo arreglo y se retiraron. Falta medirlo en un arm64 real.
- **DK64 escenas en negro (diagnostico):** no es geometria sin dibujar: los Kong se envian pero quedan bajo el suelo (borrando la profundidad despues del suelo se ven enteros). La proyeccion y el rango Z del viewport son los normales. `func_806195d0_c1` (parece la animacion de personajes, cientos de llamadas por segundo) queda sin recompilar porque el analizador la corta en `0x8061A8AC` y termina en `0x8061ACA0`; recompilada entera, los personajes dejan de verse del todo, asi que no se incluyo. Siguiente paso: comparar sus resultados con un emulador de referencia.

- **Pruebas en hardware arm64 real (29-nov-2026):** tablet Samsung SM-X520, Android 16, serial `<serie-tablet>` (usar siempre `adb -s`; el Quest 2 sigue conectado y no se toca). El audio de DK64 no se corta: los cortes eran del emulador. GoldenEye llega a la mision Dam a 53-60 fps con audio continuo.
- **Registros FPU impares (29-nov-2026):** con FR=0, N64Recomp usa la mitad alta del registro par en `lwc1/swc1/mtc1/mfc1` (`f_odd`) pero en la aritmetica `ctx->fN.fl` con N impar, otra casilla. `fixOddFloatRegisters` (AndroidExporter) lo reescribe a `f(N-1).fh / u32h` en el C copiado; no se toca third_party ni `recomp.h`. Arregla la animacion de personajes de DK64 (los Kong salian bajo el suelo).
- **Funciones grandes cortadas por `j` (29-nov-2026):** si la recompilacion falla con `Unhandled branch`, `extendToBranchTarget` (RecompilerEngine) alarga la funcion hasta el primer `jr ra` que deja dentro todos sus saltos y reintenta (leer la ROM en binario: `readFile` quita los CR). Recupera `func_806195d0_c1` (animacion de DK64): 189 de 189. Auditadas las 81 ROMs que tenian funciones grandes fallidas: 81/81 compilan y enlazan, ninguna pierde funciones y 32 recuperan 82 funciones.
- **Un framebuffer nuevo por retrazo (29-nov-2026):** el dibujo acaba al instante y DK64 lanzaba hasta 200 cuadros/s; con la animacion activa sus sonidos llenaban la cola de eventos (64), se perdia el evento periodico y el audio quedaba en bucle a los ~80 s (3 de 4 pasadas). `runRspTask` retiene el aviso DP hasta el siguiente VBlank cuando hay un segundo cambio de framebuffer en el mismo retrazo (varias tareas sobre el mismo no esperan). Despues: 3 de 3 pasadas de 130 s sin cortes, 60 fps. La consola va a ~30: queda por comprobar si algo se ve acelerado.
- **Paginas de 16 KB (29-nov-2026):** Android 16 avisaba en cada arranque. Plantilla: `-Wl,-z,max-page-size=16384` y `useLegacyPackaging true` (AGP 8.2.2 no alinea el zip). Los proyectos ya exportados no lo llevan (el manifiesto y gradle no se sincronizan solos). Pendiente en tablet: la barra de tareas de Samsung queda encima del juego (falta ocultarla).
- **Limitador de audio (29-nov-2026):** las voces entran en la mezcla al 80 % (`voiceSample`, ABI1/NEAD/n_audio) y la salida aplica ganancia 1,1 con rodilla suave tanh desde -2 dB (`softLimit`). La linea `PERF audio` cuenta las muestras que llegaban recortadas. DK64 en la tablet: 625 -> ~51-62 recortadas en 2 min y la salida ya no llega a fondo de escala. Star Fox 64 sin medir.
- **Ritmo por juego (29-nov-2026, medido en la tablet):** DK64 cuenta cuadros: a 60 fps iba al doble de velocidad (la escena 1940 llegaba a los 33 s en vez de 65 s) -> `g_frameRetraces = 2` para `NDO` (30 fps, 30 tareas de audio/s). GoldenEye se queda en 1: en Dam el giro de 1 s da la misma vista a 30 y a 60 fps (juego por tiempo; el avance acabo contra un muro, no comparable) pero un tramo de la presentacion cuenta cuadros y a 60 va al doble. Zelda 20 fps y SM64 30 fps (exportado en carpeta temporal) con 60 tareas de audio/s. El minimo de retrazos solo actua con planificador.
- **Ajuste de FPS (29-nov-2026, pedido por el usuario):** el menu tiene "Limite de FPS" (60/30). Por defecto el del juego (DK64 30, resto 60); solo se guarda si se aparta de el (5.o valor de `menu.cfg`, los de 4 valores se siguen leyendo). Sin planificador muestra "Segun el juego". Probado en la tablet con GoldenEye: 60 -> 30 -> 60 sin reiniciar y persiste tras reiniciar; DK64 abre en 30. Sin probar con mando. En DK64, elegir 60 lo acelera.
- **Arranque emulado (29-nov-2026):** `src/BootEmulator.cpp` (interprete MIPS III con TLB y E/S minima) ejecuta el arranque cuando se conocen < 96 KB de codigo; el juego descomprime o descifra solo y el analizador recoge de la RDRAM secciones `_cN`. Sin segmento deducido solo se usa si recupera al menos tantos `jr ra` como se ven en los primeros 4 MB (Battlezone, Paperboy y otros 13 quedan como antes). Los 21 juegos que tenian < 100 funciones compilan y enlazan; 19 pasan de 1000 (Extreme-G 588 y XG2 966 no), Banjo-Tooie 64 -> 4838. Otras 13 ROMs ganan funciones y tambien enlazan (p. ej. Resident Evil 2 223 -> 1572). NINGUNO ejecutado en un dispositivo; muchos dejan funciones sin traducir (Shadow Man 574, FIFA 99 346, Banjo-Tooie 329). El exportador separa las declaraciones `jr_addend_` que caian tras una etiqueta (WWF Attitude, ECW).
- **Proyectos existentes (29-nov-2026):** NSME, NKTE y NFXE tienen el runtime actual y el bloque `packaging` de 16 KB, y compilan (sin ejecutar; su `recomp/` es antiguo y no lleva los ganchos nuevos). NGEE en `android_projects` es una exportacion antigua que no se sincroniza y NDOE no tiene proyecto: los APK de la tablet se generaron en carpeta temporal.

- **libultra compilada con GCC (30-nov-2026, Resident Evil 2):** `libultraGccHook` (AndroidExporter) reconoce por los campos que tocan osCreateThread, osStartThread, osStopThread, osSetThreadPri, osRecvMesg, osSendMesg, osJamMesg, osSetEventMesg, osViSetEvent y osSetTimer (solo si la funcion copia `a0` con `addu`: con IDO no se aplica; comprobado en Zelda, SM64, MK64, SF64, DK64 y GE). Runtime nuevo: `osStopThread` y `osJamMesg`.
- **Interrupciones (30-nov-2026, generico):** `__osDisableInt` / `__osRestoreInt` se enganchan y, mientras estan desactivadas, el planificador no quita el turno (RE2 lanza la tarea grafica dentro y apunta despues quien la espera). Ademas: aviso `OS_EVENT_AI` al acabar cada bufer de audio, y el contador Count arranca con 0,6 s (sin eso RE2 buscaba el mando antes de que terminara osContInit y mostraba "No Controller").
- **S2DEX y G_LOAD_UCODE (30-nov-2026):** `rcp_hle` dibuja `G_BG_COPY` / `G_BG_1CYC` (por franjas de TMEM), cambia de microcodigo a mitad de lista y acepta anchos de imagen propios (400+). Los objetos 2D (`G_OBJ_*`) no estan.
- **Analizador (30-nov-2026):** las funciones con `Unhandled branch` se reintentan alargadas (antes solo las grandes); las llamadas `jal` / `j` a otra seccion sin funcion se resuelven en ejecucion (secciones `lookup_a/b` como stubs); un `j` desde otra seccion declara funcion; un prologo que contradice una referencia solo se descarta ese; funciones hoja en huecos tras un retorno.
- **Resident Evil 2 en la tablet (30-nov-2026, segunda ronda):** JUGABLE EN PARTE: logotipo y cine inicial, titulo, menus de nueva partida (dificultad, Leon / Claire), inventario y personajes 3D en escena, con musica y efectos (motor MusyX en el RSP emulado). Fondos negros y cortes de audio resueltos despues (ver "Audio y fondos"); sigue sin escucharse.

- **Banjo-Tooie en la tablet (30-nov-2026, segunda ronda):** dibuja en 3D y suena (n_audio) a 20-30 FPS: carga sus overlays por `syscall` y se ejecutan en el interprete. NO ES JUGABLE: se queda en el primer plano de la introduccion (rio y pared, sin personajes; la camara no avanza ni responde a A / B / Start). Descartado midiendo: fallo del interprete (prueba diferencial), codigo recompilado de core1 / core2 y de las secciones capturadas en el arranque (ejecutados interpretados, mismo resultado), reto del CIC y entrada. Causa sin identificar. Tercera ronda (30-nov, tablet): sigue igual; todos los hilos esperan en colas normales, corren dibujo y audio, el unico DMA es el audio en flujo, EEPROM correcta y sin errores del interprete; el despachador `syscall` funciona (siempre devuelve a 0x80081E74) y las 445 funciones "no recompiladas" de core2 son sus tablas de entradas, que ejecuta el interprete. Cuarta ronda (1-dic): `osViSetEvent` de Banjo-Tooie (`func_8002fd80_c1`, marco de pila 0x18) no se reconocia; ahora se engancha (`isViSetEvent`) y los eventos nativos se activan, pero la escena sigue parada: pista descartada. El repartidor `func_80195a90_c3` ya no sale vacio, pero eso no desbloquea la escena.
- **Proyectos reexportados (30-nov-2026):** NSME, NKTE, NFXE y NGEE se borraron y exportaron desde cero (SM64 con planificador por primera vez; ya no necesita `funcs_goddard`); sus APK estan en `build/Release/apk_out`. NERE, NPDE y NRSE (antiguos, no jugables) se borraron. DK64 y Zelda siguen sin proyecto (pruebas en carpeta temporal). Regresion en la tablet, 40 s cada uno: SM64 30 fps, MK64 30, SF64 30, GoldenEye 60, DK64 30, Zelda 20; audio continuo y sin errores.

- **Auditoria del catalogo (30-nov-2026):** 292/292 compilan y enlazan; ninguna ROM pierde funciones; con >= 1000: 240 -> 259; funciones sin traducir (stubs del exportador) 36955 -> 31344 respecto a las ultimas mediciones. Shadow Man 1074 funciones y 182 stubs. Banjo-Tooie declara 6723 pero sigue con ~486 stubs (entradas solapadas junto a su tabla de `syscall`). La auditoria completa tarda ~17 % mas por los reintentos.

- **Interprete de respaldo (30-nov-2026, `mips_interp.cpp`):** ejecuta el codigo cargado en ejecucion sin funcion recompilada (overlays, rutinas copiadas, hilos que empiezan ahi). `LOOKUP_FUNC` pasa por `n64_resolve_lookup`; `syscall` se emula ejecutando el vector de excepciones del juego hasta su `eret`. Desde el primer `syscall`, `n64_function_matches` (func_table.c) comprueba la RDRAM antes de usar una funcion recompilada. Las funciones sin traducir que no tocan COP0 y las entradas de tablas de overlays (`syscall` o `j` + `addi/xori $t0`) lo llaman. Verificado contra el C recompilado en 1596 funciones hoja de Banjo-Tooie: solo difiere por el propio entorno de la prueba en PC.
- **Exportador (30-nov-2026):** `or $aX, $ra` + `jr $aX` es un retorno (matematicas de Rare: seguirlo repetia el resto de quien llamaba y descuadraba la pila); ganchos IDO de `osStopThread` y `osDestroyThread` (`n64_os_destroy_thread`); crear un hilo sobre una estructura usada descarta el anterior.
- **RSP emulado (30-nov-2026, `rsp_lle.cpp`):** unidad escalar y vectorial completa, solo para tareas sin traduccion a alto nivel: graficos sin display list (video de Resident Evil 2), audio con lista menor de 64 bytes (MusyX) y tipos 3 a 7 (JPEG). No ejecuta ordenes RDP enviadas por el microcodigo. ~3-6 M instrucciones/s en RE2.
- **Graficos y VI (30-nov-2026):** el cuadro pintado por la CPU respeta ancho, ventana, escalas y 16 / 32 bits del VI (antes leia los bytes en mal orden y fijo a 320x240); S2DEX `G_OBJ_LOADTXTR` carga paletas y bloques; un `G_BG_COPY` de 16 bits hacia una imagen con otro ancho que la pantalla se copia en la RDRAM en vez de dibujarse.
- **CIC-6105 (30-nov-2026):** el PIF responde al reto (orden 0x02 en su ultimo byte), que Banjo-Tooie pide.
- **Controles tactiles (30-nov-2026, pedido por el usuario):** opacidad de fabrica 35 % y tamano 85 % (`kPadScale`, centros sin cambios). `menu.cfg` lleva la version de los controles (`kPadDefaults`): los ajustes guardados antes toman el 35 %; lo que el usuario cambie despues se conserva.
- **Regresion tras el interprete y el RSP (30-nov-2026, tablet, 40 s):** SM64, Mario Kart 64, Star Fox 64 y DK64 a 30 FPS, GoldenEye a 60, Zelda y Banjo-Tooie a 20, sin cierres. Las rutinas de cache sin traducir siguen vacias (no se interpretan). Zelda pierde audio desde ~30 s (silencio 15-30 % del tiempo) IGUAL con el runtime anterior (`edb43ad`): no lo causa esta ronda (resuelto despues, ver "Audio y fondos").
- **Mods en el Studio (30-nov-2026):** al cargar una ROM, `src/main.cpp` lista los parches de `mods/<GAMEID>/Traducciones` y `/Hacks` (linea `parches=` de cada `mod.txt`; `mods/` se busca junto al exe o en carpetas superiores). "Aplicar parches marcados" los aplica en orden a una copia en `build/Release/mod_rom/<ID>_mods.z64` y la analiza; la original no se toca y la copia usa las mismas carpetas de salida y el mismo paquete Android que el juego original. `src/RomPatcher.cpp`: IPS, BPS (comprueba CRC32) y xdelta / VCDIFF con la tabla por defecto y adler32; NO admite compresion secundaria (djw / fgk / lzma). Probado con los mods de GoldenEye: 11 de 12 aplican (el PAL se rechaza), BPS e IPS de la misma version dan archivos identicos, y la ROM traducida se analiza, recompila y exporta. La interfaz no se ha visto en pantalla.
- **Trucos GameShark (30-nov-2026):** el exportador copia `mods/<GAMEID>/Trucos/` a `assets/mods/` (subcarpetas aplanadas como `<carpeta>__<archivo>`). El APK lee .cht y .txt de `assets/mods/` y de `Android/data/<paquete>/files/mods/` (menos `mod.txt`); `gameshark.cpp` admite Project64, RetroArch, mupencheat y bloques de texto, filtra por CRC los archivos de varios juegos, y aplica 80 / 81 / D0 / D1 en cada retrazo; el resto de tipos sale como "No compatible". Los activos se recuerdan por nombre en `saves/<ID>-<huella>/cheats.cfg`. Verificado en la tablet con SM64: trucos del APK y externo, 100 vidas y 120 estrellas en partida, persisten tras reiniciar. D0 / D1 solo probados en PC.
- **Cada menu es el de su juego (30-nov-2026, pedido por el usuario):** "Limite de FPS" solo aparece en juegos que pueden ir a 60 sin acelerarse (GoldenEye por lista; los demas al presentar >= 50 cuadros distintos por segundo durante 10 s a su ritmo de fabrica, marca `saves/.../fps60`); sin la opcion se ignora el limite guardado. El boton "Mods / Trucos" solo aparece si el juego tiene algun truco.
- **Interfaz del Studio sin congelamientos (30-nov-2026):** analisis, re-escaneo, parches, exportar simbolos, recompilar, exportar Android y compilar el APK van en un hilo (`src/TaskRunner.h`, una tarea cada vez). El trabajo devuelve una continuacion que se ejecuta en el hilo de la interfaz (`g_task.poll()` antes de cada fotograma): `g_view` y las rutas solo se tocan ahi, y el analizador se sustituye entero (`std::shared_ptr`). No anadir trabajo pesado en el hilo de la interfaz.
  - **Avance y cancelar:** `src/TaskProgress.h` (parametro opcional, nullptr en los arneses) llega a `RomAnalyzer::setTask`, `runBootEmulation`, `exportToml`, `recompileRom` (cuenta los `funcs_N.c` y las funciones grandes i de N; al cancelar borra la salida), `exportAndroidProject` y `buildAndroidApk` (tareas de Gradle con `--console=plain` y `.o` nuevos de ninja; al cancelar `TerminateJobObject` detiene cmd, Java, ninja y clang). Cerrar la ventana con una tarea en marcha la cancela y cierra.
  - **Vista:** cinco etapas y barra bajo el titulo; panel izquierdo con los pasos, firma y avanzadas plegadas y herramientas; pestanas Resumen (aviso en lenguaje llano, logo de `assets/game_logos/<ID>.png`, Game ID, CIC, funciones detectadas y compiladas, columnas Traducciones / Hacks / Trucos), Funciones MIPS y Registro tecnico (ahi quedan los mensajes crudos). Codigo en `src/GameSummary.cpp`. La lista de trucos usa el mismo `gameshark.cpp` del runtime (compilado en `studio_core`). `studio_core` y el Studio compilan con `/utf-8`.
  - **Herramientas (`src/ToolchainCheck.cpp`):** al iniciar comprueba `sdk.dir` de `templates/android_ndk/local.properties` (plataforma de `compileSdk`, build-tools), NDK 25.1.8937393 (o `ndkVersion`), CMake 3.22.1, Gradle, JDK y N64Recomp; si falta algo avisa con como instalarlo.
  - **Verificado en pantalla con GoldenEye:** traduccion GE-ESP-NTSC aplicada, recompilacion (3834 de 3845), exportacion y APK completos; cancelar recompilacion y APK a media compilacion sin procesos colgados; aviso de SDK ausente. Las pruebas reexportaron `android_projects/NGEE`; `apk_out/NGEE.apk` es de la ROM original (no se instalo). Sin probar en pantalla: columna de Trucos con trucos (no hay ninguno en `mods/`), firma Release, cancelar analisis o parches (duran un par de segundos).
  - **Lista de parches limpia (30-nov-2026, pedido por el usuario):** `checkModPatches` (`RomPatcher.cpp`) prueba cada parche con la ROM original al analizarla: una sola casilla cuando dos archivos de un mod dan la misma ROM (antes .bps), los que no sirven quedan plegados con su motivo, y aviso en los .ips de otra region o revision (por el nombre, o porque su gemelo .bps / .xdelta se rechaza). Variantes con resultado distinto se listan todas (kakariko11 trae dos). `roms/007 - GoldenEye.v64` mide 16 MB y rechaza los .bps de Everything Unlocked; `GoldenEye 007 (U) [!].z64` los admite. Verificado en pantalla con GoldenEye .z64 y .v64 y con Doom 64: avisos, copias, apartados, aplicar un parche y volver a la original; la .v64 recompila igual (3834 de 3845), sin exportar ni compilar su APK.
  - Pruebas con computer use: si un clic no llega, comprobar que la ventana de Claude no tape el punto (el raton sigue marcando el boton).
- **Audio y fondos (30-nov-2026, verificado en la tablet SM-X520):**
  - **RSP en paralelo (`runRspTask`):** mientras dibuja o emula un microcodigo, el hilo del juego entrega el turno (`gsched::detach` / `attach`, estado `Wait::Host`); `g_rspMutex` da una tarea cada vez. Reteniendolo ~10 ms, el hilo de audio de Zelda OoT perdia retrazos desde ~30 s (hasta 42 de 60 tareas/s). No quitar. `rcp_hle_vi_origin` sale sin tomar el cerrojo del dibujo si no hay fondo pendiente. Zelda: 4 min a 60 tareas/s y 0 silencio.
  - **Interrupcion AI:** llega cuando un bufer empieza a sonar y un bufer entregado tarde no corre el calendario (se recupera; reinicio tras 100 ms). Resident Evil 2 entrega bufers de 192 muestras y perdia ~9 %: ~3 min de partida con 0 silencio.
  - **Fondos de Resident Evil 2 (`rcp_hle.cpp`):** el `G_BG_COPY` de 512 de ancho es una copia lineal en la RDRAM; hasta 3 framebuffers quedan pendientes (`g_memFrames`), las tareas siguientes se les suman (la imagen de color persiste entre tareas) y se presentan con el fondo debajo cuando el VI los muestra. En esos juegos una tarea que solo borra la pantalla tambien empieza un cuadro (sin fondo): la pantalla de estado (Start) son varias tareas y termina borrando un bufer oculto, y presentando cada una salia lisa. Vistos calle con zombis e inventario completo.
  - **Exportador:** `readSignatures` solo cuenta COP0 / `cache` alcanzables y bien formados (datos detras de una funcion la dejaban vacia).
  - `rsp_lle.cpp`, `mips_interp.cpp` y `audio_hle.cpp` se compilan con -O3.
  - **Regresion (40 s, APK exportados de nuevo):** SM64, Mario Kart 64, Star Fox 64 y DK64 a 30 FPS y GoldenEye a 60, audio continuo tras el arranque, sin cierres. El ultimo ajuste de la pantalla de estado vino despues de esa pasada; solo actua en juegos que copian fondos en memoria y se probo con Resident Evil 2. `build/Release/apk_out` no se actualizo. Sin probar: guardar y cargar estados con el RSP en paralelo.

- **Studio bilingue (1-dic-2026):** selector `Espanol` / `English` arriba a la derecha (`drawLanguageSelector`), guardado en `studio_config.ini` junto al exe (`idioma=es|en`). `src/Localization.{h,cpp}`: el texto original es el espanol y `T()` / `L()` lo traducen al dibujar, con un diccionario de frases exactas y plantillas con `{}` (las partes variables tambien se traducen), asi cambian al instante los avisos, pasos de las tareas y estados que ya estaban en pantalla. Los controles usan `L()` (`traduccion###original`) para que su estado no dependa del idioma. Para anadir un texto nuevo: escribirlo en espanol en el codigo y anadir su pareja en `kEnglish`; un texto sin pareja sale en espanol. El registro tecnico (mensajes del motor) no se traduce. Verificado en pantalla en las dos lenguas, con los mods de GoldenEye y una recompilacion y exportacion completas.
- **Cobertura y `osViSetEvent` (1-dic-2026):** `isViSetEvent` reconoce `osViSetEvent` de IDO con cualquier marco de pila (comprueba de donde sale cada valor guardado en 0x10, 0x14 y 0x2); en el catalogo 279 de 292 juegos lo tienen enganchado. Las funciones solo llamadas por `jal` (`static_N_XXXXXXXX`, sin entrada en el mapa de simbolos; third_party las deja sin recompilar) y las `func_` sin simbolo se clasifican por su codigo (`classifyStatic`): codigo corriente -> interprete; cache, COP0, registros de perifericos o `$k0/$k1` -> vacia. `exportAndroidProject` devuelve `ExportCoverage` (en C / runtime / interpretadas / hardware sin efecto / sin cubrir), la linea `Cobertura de funciones` del registro y la metrica del Resumen. GoldenEye: 3858 de 3860 (99,95 %; antes `static_2_7F0D382C`, una funcion del juego, quedaba vacia). Catalogo: 99,04 % global, 259 de 292 juegos >= 99,7 %. Los 11 "sin traducir" de GoldenEye son rutinas de cache o COP0 (nada que hacer en Android) o `trunc.l` (interprete).
- **Etiqueta del manifiesto (1-dic-2026):** el titulo de la cabecera se escapa (`&amp;`...) y se quitan bytes no ASCII y un `@`/`?` inicial; "Command&Conquer" rompia Gradle en 1 s.
- **Compilar y probar el catalogo (1-dic-2026):** `build/Release/N64RecompCli.exe` (`src/cli.cpp`) hace analisis, C y proyecto Android sin ventana. `scripts/compilar_catalogo.py` compila las 292 ROM de `roms/` con 3 carriles (Gradle `assembleDebug --offline --no-build-cache`), deja solo `build/Release/apk_out/<ID>.apk` (`<ID>_2.apk` si dos ROM comparten ID) y borra enseguida su proyecto; es reanudable (`lote_apk.jsonl`). Tardo ~2 h 45 min; apk_out 4,3 GB; el mayor proyecto intermedio 691 MB; la cache de Gradle no crecio. `scripts/probar_apks_tablet.py --serie <serie>` instala cada APK, lo abre 8 s, lee `logcat` y lo desinstala (solo ese dispositivo y `com.n64recomp.*`; nunca el visor), deja de nuevo los juegos que habia y escribe `compatibilidad_apk.md`. Clasifica la pantalla por pixeles porque el port pinta una pantalla de arranque (marron oscuro con una barra) cuando el juego no ha dibujado: no cuenta como imagen. Resultado: 0 cierres; 32 en 3D, 54 en 2D, 71 con ruido de memoria, 98 sin fotogramas, 37 en negro. Google Play Protect muestra un dialogo en la tablet tras muchas instalaciones y deja `adb install` esperando: es suyo, hay que responderlo en la tablet (el script se detiene tras dos esperas).

## Proximo Paso Pendiente (planificar antes de tocar)
1. Rendimiento: pendiente comprobar en dispositivo arm64 real. En el emulador x86_64 la libreria arm64 corre traducida (`libndk_translation`).
2. Probar FlashRAM y Controller Pak con un juego (F3DEX2 y NEAD ya funcionan con Zelda OoT); escuchar el audio y probar en un telefono real. Huecos de audio: medir en un dispositivo arm64 real. SM64 con planificador: reexportar (con permiso) y verificar. MK64: menus (TKMK00).
3. Sin comprobar: multitactil (varios dedos a la vez). B invade el borde derecho de la imagen y Start queda sobre ella.
4. Compatibilidad: ver `compatibilidad_apk.md` (de 292 APK, 32 dibujan en 3D a los 8 s; 71 muestran memoria sin inicializar y 98 no llegan a enviar graficos: es la lista de trabajo). Banjo-Tooie (introduccion detenida); cielo y texturas de GoldenEye, MP3 de `n_audio`, arrancar Perfect Dark / Turok / Blast Corps y los juegos recuperados con el arranque emulado, fondos de Banjo, Zelda hasta el juego libre.

## Entorno Activo y Flujo Rapido de Compilacion / Prueba
- **Emulador Android activo:** Hay un emulador Android conectado y listo via `E:\Programs\sdk\platform-tools\adb.exe` (IMPORTANTE: `adb` NO esta en el PATH global; invocar siempre `& "E:\Programs\sdk\platform-tools\adb.exe"` o anteponer `$env:PATH = "E:\Programs\sdk\platform-tools;" + $env:PATH`) (paquetes `com.n64recomp.nsme`, `com.n64recomp.nkte` y `com.n64recomp.nfxe`; AVD `Pixel_7-N64_tests`).
- **Compilacion rapida sin GUI (~9s):** Tras editar `templates/android_ndk/app/src/main/cpp/main.cpp` o `rcp_hle.cpp` y copiarlo a `build/Release/android_projects/NSME/app/src/main/cpp/`, compilar directamente por CLI sin regenerar ni limpiar nada:
  `cd E:\Programs\N64RecompStudio\build\Release\android_projects\NSME; & "%USERPROFILE%\.gradle\wrapper\dists\gradle-9.9.1-bin\dol8b552jwt4yhd7ihm3iahwb\gradle-9.9.1\bin\gradle.bat" assembleDebug --offline --build-cache --max-workers=4`
- **Instalacion y verificacion en emulador activo:**
  - APK generado: `build\Release\android_projects\NSME\app\build\outputs\apk\debug\app-debug.apk`
  - Instalar y leer log: `adb install -r <apk> && adb logcat -c && adb shell monkey -p com.n64recomp.nsme -c android.intent.category.LAUNCHER 1 && adb logcat -s N64RecompPort`

- **Mods / N64 Mod Finder (30-nov-2026):** carpeta base `mods/` con una subcarpeta por **Game ID** (`mods/NGEE/`, `mods/NSME/`...), igual que la referencia de N64RecompStudio. Herramienta aparte en `ModFinder/` (`ModFinder.cs`, `build.bat` con el `csc.exe` de .NET Framework 4, sin dependencias -> `N64ModFinder.exe`). romhacking.net bloquea clientes automatizados (Cloudflare) y su boton es `<a id="download" href="javascript:void(0)">`; un script de Tampermonkey + servidor local NO funciono y se quito (decision del usuario): el usuario busca y descarga en su navegador; doble clic en un juego abre la busqueda (`platform=N64&title=...`).
  - **Game ID (como el Studio):** `RomAnalyzer::normalize` pasa la ROM a big-endian segun la primera palabra (`80371240` .z64, `37804012` .v64 byte-swapped, `40123780` .n64 word-swapped); `readHeader` lee 4 bytes en `0x3B` y quita espacios/nulos finales (vacio -> `N64X`); `sanitizeId` (`src/main.cpp`) deja solo alfanumericos (vacio -> `N64PORT`) y da el nombre de las carpetas. Ojo: las regiones tienen ID distinto (NGEE / NGEP) y varias ROMs pueden compartir ID (comparten carpeta). Indice en cache `mods/rom_index.tsv` (ID + CRC32 de la ROM normalizada y del archivo); las 292 ROMs tardan ~18 s la primera vez.
  - **Deteccion del juego de un parche, por orden:** CRC32 de la ROM origen en `.bps`/`.ups` (12 ultimos bytes) -> `CRC32: XXXXXXXX` en el LEEME del zip -> nombre de la ROM origen en la cabecera de aplicacion VCDIFF de `.xdelta` (`destino//origen/`; la traduccion de GoldenEye trae `GoldenEye 007 (U) [!].z64`) -> nombre de archivo de la ROM citado en el LEEME -> palabras del titulo en el nombre del archivo -> ultimo juego buscado. Con el programa abierto, las descargas nuevas se instalan solas si las identifica el contenido, o por nombre/ultima busqueda en los 30 min tras buscar.
  - **Carpetas por tipo (30-nov-2026, pedido por el usuario para que el Studio los separe):** `mods/<GAMEID>/<Tipo>/<mod>/` con tipos fijos sin acentos `Traducciones, Hacks, Texturas, Partidas, Trucos, Utilidades, Documentos, Otros`, y en cada mod un `mod.txt` (UTF-8, clave=valor: `tipo, idioma, juego, gameid, crc32_rom, origen, instalado, parches` con rutas relativas separadas por `;`). `Classify`: con parche (.ips/.bps/.ups/.xdelta/.aps/.ppf) -> Traducciones si hay idioma en los nombres (palabras largas pegadas o abreviaturas sueltas: esp/spa, fr, ger, ita, por/pt...) o "translat/traduc" en nombres o LEEME, si no Hacks; sin parche -> Texturas (.htc/.hts, >= 20 imagenes o "texture/hires"), Partidas (.eep/.sra/.fla/.mpk/.srm), Trucos (.cht/gameshark), Utilidades (.exe/.dll/.jar/.bat), Documentos (solo texto/pdf), Otros. Idiomas sin acentos (Espanol, Ingles, Frances...). Si varias ROMs comparten Game ID, `mod.txt` lleva la ROM exacta sacada del parche. Lo que haya suelto en `mods/<GAMEID>/` se clasifica solo al abrir el programa (`OrganizeExisting`).
  - **Instalacion:** mueve a `mods/<GAMEID>/` sin sobrescribir; `.zip` se descomprime con System.IO.Compression (nombres sin marca UTF-8 en pagina 437; carpetas guardadas sin `/` final; bloquea rutas que salen de la carpeta) y `.7z`/`.rar` con `C:\Windows\System32\tar.exe` (libarchive); el comprimido solo se borra si la extraccion acaba bien. Las carpetas antiguas `mods/<titulo>/` se migran solas. Tras descomprimir se borran carpetas y archivos de otras plataformas (`PruneForeign`, por palabras sueltas: wii, wiiu, virtual console, vc, gamecube, dolphin, switch, nso, 3ds, ds, psp, vita, ps1-5, psx, playstation, xbox, dreamcast, saturn, snes, nes, gba, gbc, genesis, megadrive; pedido por el usuario el 30-nov-2026); se conservan Project64, Mupen64Plus, EverDrive. Ya se aplico al mod de GoldenEye (fuera "Wii Emulator Compatible Old Version"). Probado con la traduccion real de GoldenEye (detectada por el .xdelta, extraida en `mods/NGEE/`) y con un .7z de prueba. No toca el pipeline de recompilacion.

---
## Meta Quest 2 / 3 (OpenXR) - base nativa (1-dic-2026)

- **Diseno**: `templates/quest_openxr/` es un *overlay* sobre `templates/android_ndk` (mismo motor: rcp_hle, audio_hle, menu_overlay, savestate, parches, trucos). Aporta `AndroidManifest.xml` (categoria `com.oculus.intent.category.VR`, headtracking, manos opcional) y `quest.h`/`quest_main.cpp` (bucle OpenXR). El CMake del motor compila `quest_main.cpp` y define `N64_QUEST` solo si existe.
- **OpenXR**: `python scripts/preparar_openxr.py` descarga el AAR oficial de Khronos 1.1.65 (Maven Central, SHA-256 verificado) a `third_party/openxr/` (cabeceras + `libopenxr_loader.so` arm64). `third_party/` no se versiona.
- **Render**: escena N64 a FBO -> capa `XR_KHR_composition_layer_cylinder` (pantalla curva, distancia/tamano/curvatura en el menu "Pantalla VR"); rayo laser del mando derecho como capa de proyeccion; menu con boton Menu izquierdo.
- **Mandos**: Touch -> `osContGetReadData` (A/B/Y, gatillos=Z, grips=L/R, X=Start, stick izq=stick, stick der=C). Apuntado por orientacion con thumbrest/touch, mantener gatillo o desactivado (+ sensibilidad, por GameID).
- **Exportador/Studio**: `ExportTarget {Android, Quest}`; CLI `--destino quest`; selector en Studio (bilingue, guardado en `studio_config.ini` como `destino=`). Quest: carpeta `<ID>_Quest`, paquete `<id>.quest`, APK `apk_out/<ID>_Quest.apk`.
- **Estado**: SM64 Quest instalado en el Quest 2 (serial <serie-quest>) por adb: logcat (tag `N64RecompPort`, lineas "Quest:") muestra runtime Oculus 210.164.0, cadenas sRGB, sesion FOCUSED y mas de 600 cuadros entregados, sin errores GL. **Sin verificar a ojo**: color, orientacion, laser y apuntado (hace falta ponerse el visor).
- **Quest, ajustes tras la primera prueba (1-dic)**: la pantalla se ancla delante de la cabeza (`recenterScreen`: al enfocar, al recentrar con el boton Quest -> evento REFERENCE_SPACE_CHANGE_PENDING, y al abrir el menu si esta a >20 grados de la mirada); al volver del menu del sistema (VISIBLE -> FOCUSED) se abre el menu del juego con el rayo; `XR_EXT_performance_settings` pide CPU/GPU sostenido alto. APKs de prueba: `build/Release/apk_out/{NSME,CZLE,NGEE}_Quest.apk` (no versionados).

---
## Windows (.exe) - tercer destino (1-dic-2026)

- **Diseno**: el mismo motor (`rcp_hle`, `audio_hle`, `menu_overlay`, `savestate`, parches, trucos) compilado con MSVC; `templates/windows/` solo aporta la capa de plataforma:
  - `compat/` (cabeceras con los nombres de Android: `EGL/egl.h` sobre WGL -> OpenGL 3.3 nucleo, `GLES3/gl3.h` con cargador y traduccion `#version 300 es` -> `330 core`, `aaudio/AAudio.h` sobre WASAPI compartido con conversion de frecuencia, `android/log.h`, `android/asset_manager.h` = carpeta `assets/` junto al .exe, `win_compat.h` forzado con `/FI` solo en C++).
  - `win_platform.cpp` (implementa lo anterior), `win_main.inc` (WinMain: ventana Win32 redimensionable, `Alt+Enter`/F11 = pantalla completa, teclado, raton -> menu lateral, XInput cargado al vuelo), `CMakeLists.txt` (runtime estatico `/MT`, `/O2` motor, `/O1` C recompilado).
  - `main.cpp` incluye `win_main.inc` donde Android tiene `android_main`; los bloques de Android quedan bajo `#ifndef N64_WINDOWS` (SIGSEGV/sigsetjmp, JNI, entrada tactil, reinicio) y `savestate.cpp` usa `CaptureStackBackTrace` + PE en Windows. `menu_overlay.cpp` trae un `Painter` por CPU (WIC decodifica el atlas, GDI dibuja el texto) bajo `N64_WINDOWS`.
- **Controles**: flechas = stick, X = A, C = B, Z = Z, A/S = L/R, I J K L = C, T F G H = cruceta, Enter = Start, Esc = menu; XInput (A, X/B, Y, bumpers, gatillos = Z, stick derecho = C, Back = menu).
- **Exportador**: `ExportTarget::Windows` reutiliza `exportAndroidProject` (mismo codigo C, stubs y tabla de funciones) y `finalizeWindowsProject` lo reordena a `win_projects/<ID>/{src,assets,CMakeLists.txt,game.ico,game.rc}`; el icono sale de `assets/game_logos/<ID>.png` (WIC, ICO con PNG de 256/48/32/16). `buildWindowsExe` lanza `cmake` + MSVC Release con progreso real y cancelacion y deja `win_out/<ID>/<ID>.exe` + `assets/`. CLI: `--destino windows --exe <carpeta>`. Studio: selector de destino con tercera opcion (bilingue, `destino=windows`), pasos 4/5 cambian de nombre, comprobacion de herramientas = CMake + Visual Studio (vswhere).
- **Datos**: partidas, ajustes y estados en `data\` junto al .exe; trucos en `mods\` junto al .exe y en `assets\mods`; logs solo con la variable `N64_LOG` o un archivo `log.txt` junto al .exe (`n64port.log`); un fallo del codigo recompilado escribe `crash.txt`.
- **Pendiente / limites**: sin proteccion SIGSEGV (un acceso invalido cierra el proceso); la fila "Controles tactiles" del menu aparece aunque no haya pantalla tactil; estados guardados no probados a fondo en Windows.

---
## Instalacion directa por ADB desde el Studio (1-dic-2026)

- `findAdbExe` (platform-tools del `sdk.dir` de `templates/android_ndk/local.properties`, ANDROID_HOME o PATH), `listAdbDevices` (`adb devices -l`; modelo legible sin guiones bajos, estado `device` / `unauthorized` / `offline`), `adbInstallApk` (`-s <serial> install -r`, cancelable) y `adbLaunchApp` (`shell monkey -p <paquete> -c android.intent.category.LAUNCHER 1`) viven en `AndroidExporter.cpp`; el paquete es `androidPackageName` (`com.n64recomp.<id>` + `.quest`).
- UI (`main.cpp`, bajo el paso 5, solo destinos Android y Quest): desplegable de dispositivos con boton Refrescar (sondeo automatico cada 5 s con `g_adbTask`, sin bloquear), aviso en amarillo si el elegido esta `unauthorized`, botones Instalar APK / Instalar y Abrir (habilitados con APK del destino actual y dispositivo listo; progreso y resultado en el Resumen y el registro). Bilingue.
- Verificado a la vista: el desplegable detecta el Quest 2 (`<serie-quest>`) y los botones salen deshabilitados sin APK. La instalacion desde el boton no se ha ejecutado de punta a punta (las mismas ordenes `adb` si se usaron a mano muchas veces).

---
## Windows como entorno de pruebas: bloque A-B (1-dic-2026)

- **Herramientas**: `scripts/probar_windows.py --desde A --hasta B` (compila cada .exe con el CLI, lo ejecuta 22 s con `scripts/probar_exe.ps1`: capturas reducidas en `build/Release/lote_windows/`, Start/A, vivo o no, firma del atasco; resumen en `build/Release/lote_windows.jsonl`; borra proyecto y .exe tras cada juego, reanudable, `--ids` y `--solo`). `scripts/informe_windows.py` genera `compatibilidad_windows.md` (los veredictos se anotan a mano mirando las capturas: "hay contraste" no basta, el ruido y la barra de arranque tambien lo tienen).
- **Windows**: manejador vectorizado (`AddVectoredExceptionHandler` + `longjmp`) equivalente a SIGSEGV/siglongjmp: un acceso invalido termina el hilo del juego y el proceso sigue; la fila de controles tactiles se oculta del menu y se sustituye por la ayuda de teclado; el registro vuelca cada linea (`N64_LOG=1`), con lineas `STATUS` / `STATUS2` (ultima funcion, ultimos registros de hardware, colas con hilo bloqueado y eventos de libultra) y `ACCESO FUERA DE MEMORIA` (ultimas 8 funciones recompiladas) para depurar atascos.
- **Motor compartido**: `loadRomFromAssets` ya no toma como bootproc la primera llamada del arranque si es una funcion corta sin llamadas que acaba en `jr` (memset): Army Men Sarge's Heroes 2 pasa de la barra de arranque a su menu a 59 fps (ver `compatibilidad_windows.md`). El resto de las ROMs con varias llamadas en el arranque (sobre todo deportes de EA) no se comprobaron.
- **Resultado A-B (31 ROMs)**: todas compilan y arrancan sin cerrarse; 11 muestran el juego (4 en 3D, 7 en 2D / interfaz) y 2 dibujan a medias: **el 50 % no se alcanzo**. Quedan por causa: descompresores que leen ceros (la DMA de cartucho de la propia biblioteca del juego no deja los datos: Aidyn, A Bug's Life, Army Men Air Combat, Bust-A-Move 99), espera del SI (Army Men 1, Asteroids, Bassmasters, Battlezone, Blues Brothers, Body Harvest) y arranques sin hilos (Armorines, Bottom of the 9th).
- **Banjo**: Kazooie muestra el logotipo animado y la escena de la introduccion con audio n_audio estable pero cielo y fondos en negro (sin resolver); Tooie sigue en el primer plano de la introduccion igual que en Android (no es de la tarjeta grafica ni del audio).
- **Histograma de comandos graficos (Windows, 2-dic-2026)**: `rcp_hle.cpp` vuelca en el registro (`N64_LOG=1`) cada 400 tareas cuantas veces aparece cada codigo de la lista de visualizacion (`OPCODES (ucode ...)`). Banjo-Kazooie usa F3DEX con triangulos, 2 FILLRECT por tarea y `G_SETBLENDCOLOR` (0xF9, 6400 veces), que el HLE no trata; no usa TEXRECT. El cielo negro de su introduccion puede ser correcto o no: sin una captura de referencia no se pudo decidir. Aidyn Chronicles: la funcion del juego que lee del cartucho es asincrona y el descompresor arranca antes de la DMA (los mensajes falsos de `pulseOsEventQueues` adelantan la espera); retrasar 66 ms el primer mensaje falso no cambio nada y se descarto.

- **Ronda 2 del bloque A-B (2-dic-2026)**: `isCompactPiStartDma` (exportador) engancha `osPiStartDma` compilado con marco -0x18 (los argumentos 5..7 se leen de 0x28/0x2C/0x30($sp) tras el marco): Aidyn Chronicles deja de descomprimir ceros, abre el audio y lanza una tarea del RSP, pero un hilo salta a 0x03400008 (LOOKUP sin funcion). A Bug's Life, Army Men Air Combat y Bust-A-Move 99 son otra causa (bucles sobre punteros basura; Air Combat limpia un framebuffer de la tabla 0x800B7934). `G_SETBLENDCOLOR` solo lleva (0,0,0,0x80) en Banjo-Kazooie: no explica el cielo negro. Nuevas ayudas de depuracion de Windows en el registro: `MMIO CALIENTE` (ultimas 8 funciones cuando un hilo supera 30 M de accesos a hardware) y `ACCESO FUERA DE MEMORIA`. Cuidado al probar: la Lupa de Windows activa (por una tecla pulsada) amplia las capturas del script.

---

## Sesión de pruebas en Windows y ajustes locales (02–03 Dic 2026)
- **Textos 2D y subtítulos nítidos (
cp_hle.cpp):** Se añadió rastreo de rectángulos 2D (g_isRect) en G_TEXRECT / G_TEXRECTFLIP para forzar muestreo puntual (GL_NEAREST), dejando nítidos los diálogos de *Zelda: Ocarina of Time* (escena del Árbol Deku con Navi) y demás juegos F3DEX2.
- **Audio WASAPI en Windows (	emplates/windows/win_platform.cpp):** Búfer de evento ajustado a 350000 (35 ms) en IAudioClient::Initialize para estabilizar la entrega de muestras PCM a 32006 Hz sin cortes al pulsar Start.
- **Soporte nativo DualSense PS5 en Windows (	emplates/windows/win_entry.cpp):** Añadida lectura vía joyGetPosEx (winmm.dll) como respaldo automático cuando no hay mando XInput conectado, soportando DualSense por USB y Bluetooth (sticks, cruceta, botones principales y botón Create/PS para abrir el menú lateral).
- **Pendientes anotados para próximas sesiones:**
  1. Remapeo de controles configurable desde menu_overlay.cpp (guardado por GameID).
  2. Giroscopio del DualSense PS5 (HID USB  x01 / Bluetooth  x31) configurable en el menú lateral.
  3. Opciones de calidad gráfica en 
cp_hle.cpp / menu_overlay.cpp: resolución interna (1x, 2x, 3x, 4x), suavizado de bordes (MSAA 2x/4x) y caché/precarga de shaders (shaders_<GameID>.bin).
  4. Continuar barrido alfabético G–Z en Windows (.exe) cuando se renueve Claude el sábado al mediodía.
---

## Sesión de controles, gráficos HD y Mod&TextFinder (03–04 Dic 2026)
- **Submenú de Controles, Remapeo y Giroscopio DualSense (`menu_overlay.cpp`, `win_main.inc`):**
  - Añadido submenú *Controles y Mando* en el menú lateral con remapeo interactivo de botones guardado por `GameID` (`controls_<GameID>.cfg`).
  - Lectura directa HID del DualSense PS5 (USB reporte `0x01` y Bluetooth reporte `0x31`) con visor gráfico en vivo de sticks analógicos y giroscopio/acelerómetro dentro del menú, más apuntado por giroscopio configurable (`Off`, `Siempre`, `Al apuntar`).
- **Opciones gráficas avanzadas en Windows (`rcp_hle.cpp`, `win_platform.cpp`):**
  - Añadida resolución interna escalable (`1x Nativa`, `2x`, `3x`, `4x 4K`), suavizado de bordes (`MSAA Off / 2x / 4x`) y precarga/caché de programas GLSL por juego (`shaders_<GameID>.bin`).
- **Gestor de Texturas HD en el Studio y cargador WIC (`GameSummary.cpp`, `RomPatcher.cpp`, `AndroidExporter.cpp`, `rcp_hle.cpp`):**
  - Añadida 4.ª columna `TEXTURAS HD` en el Resumen de `N64RecompStudio` leyendo carpetas en `mods/<GAMEID>/Texturas/`, con casillas de selección (`Incluir en el port`) y copia de imágenes `.png/.bmp/.jpg` hacia `assets/hires_texture/` al exportar.
  - Implementado cargador WIC (`tryLoadHdTexture`) en `rcp_hle.cpp` con registro de diagnóstico en `hires_status.txt`.
- **N64 `Mod&TextFinder.exe` e integración en el Studio (`ModFinder/ModFinder.cs`, `ModFinder/build.bat`, `src/main.cpp`):**
  - Herramienta renombrada a `Mod&TextFinder.exe` y enlazada desde un botón directo **`Abrir Mod&TextFinder`** en el panel de pasos de `N64RecompStudio.exe`.
  - Añadido selector de fuentes de búsqueda (*romhacking.net*, *GBAtemp HD*, *Emulation Wiki Catálogo HD*, *EvilGames Reloaded*), tema **Modo Oscuro / Modo Día** (`DwmSetWindowAttribute` + encabezados personalizados) y traductor en vivo **Español / English**, guardados en `mods/modfinder.ini`.
- **Pendientes para la sesión del sábado (Claude):**
  1. Afinar la coincidencia de hashes CRC32 de Rice/GLideN64 en `rcp_hle.cpp` (`tryLoadHdTexture`, especialmente texturas paletizadas `_ciByRGBA.png` como en `GoldenEye_007_HD_Pack_1`) revisando `hires_status.txt`.
  2. Mantener marcadas las casillas de `TEXTURAS HD` tras compilar en `GameSummary` y añadir soporte opcional para archivos `.hts` comprimidos de GLideN64.
  3. Continuar el barrido alfabético G–Z de compatibilidad en Windows (`.exe`).

---

## Resumen de avances (sesion 2026-12-04: barrido A-Z, graficos y audio)

- **Barrido completo A-Z en Windows (`build/Release/lote_windows.jsonl` + `compatibilidad_windows.md`):**
  - Se ampliaron los timeouts de `scripts/probar_windows.py` a **360 s** para compilar titulos pesados (Star Fox 64, Mario Party 1/2/3, Mario Golf, Perfect Dark, Top Gear Rally 2, WWF No Mercy).
  - De las **291 ROMs** del catalogo, **284 compilan y arrancan en Windows (97.6 %)**; solo 7 superan 360 s en MSVC (*Ocarina of Time*, *Master Quest*, *Ken Griffey* x2, *Monster Truck Madness 64*, *NASCAR 99/2000*).
  - **78 juegos muestran imagen en pantalla** (`brillo >= 15`), incluyendo **Star Fox 64 (`NFXE`)** a 30.2 FPS con audio continuo, **Mario Party 1 y 3** a 30 FPS, **Rocket: Robot on Wheels**, **Rayman 2**, **Kirby 64**, **Diddy Kong Racing**, **Quake 64**, **Doom 64**, **Pilotwings 64**, **Star Wars: Shadows of the Empire**, etc.

- **Mejoras aplicadas en `templates/android_ndk/app/src/main/cpp/rcp_hle.cpp`:**
  - `0xBA` (`G_SETOTHERMODE_H` en Fast3D/F3DEX): soportado `len == 32` igual que en `0xB9` (evita ignorar resets completos de `OtherModeH`).
  - `texRect` (`0xE4`/`0xE5`): resuelto `st.tex1` (`TEXEL1`, `(tile + 1) & 7`) y coordenadas `u1, v1` cuando el combinador es de 2 ciclos (`st.cycle == 1`).
  - Fragment shader GLSL (`mulSrc`): a?adido `i == 13` (`LOD_FRAC`, antes solo cubria `14` `PRIM_LOD_FRAC`).
  - OpenGL Desktop (`#ifdef N64_WINDOWS`): activado `GL_DEPTH_CLAMP` (`0x864F`) cuando `!s.depthCmp` para evitar que OpenGL recorte geometria de fondo/cielo con `cz > cw`.
  - Verificado en **GoldenEye 007 (`NGEE`)**: rocas, suelo, musgo, armas (PP7) y fuentes en espa?ol se renderizan limpios y nitidos a 60 FPS (Nota: `loadBlock` debe mantenerse plano con `tmemCopy`, sin word-swap por `dxt`, porque GoldenEye carga fuentes 2D y fotos via `LOADBLOCK`).

- **Mejoras aplicadas en Audio / Hardware (`src/AndroidExporter.cpp`, `templates/android_ndk/app/src/main/cpp/main.cpp`, `recomp.h`):**
  - `AndroidExporter.cpp`: `hardwareHookFor` ahora inspecciona tambien funciones dentro de bloques comprimidos (`osBlocks`) y detecta `osAiSetNextBuffer` tanto con `sw ..., 0x04(reg)` como con `ori`/`addiu reg, 0x0004` + `sw ..., 0x00(reg)`, redirigiendo a `n64_os_ai_set_next_buffer`.
  - `main.cpp` + `recomp.h`: implementado `n64_os_ai_set_next_buffer`, soporte de traduccion directa KSEG0/KSEG1 (`0x80000000..0xBFFFFFFF`) en `n64_os_probe_tlb`, y estado hardware fiel en `AI_CONTROL` (`0x04500008`) / `AI_STATUS` (`0x0450000C`: bits `0x02000000` `DMA_ON`, `0x40000000` `DMA_BUSY`, `0x80000000` `FIFO_FULL`).

- **Proximos frentes abiertos para continuar:**
  - **Bio F.R.E.A.K.S. (`NBFE`)**: las fuentes 2D usan `G_TEXRECT` sobre un tile `IA4` con `line=32` (`256` bytes = `512` texeles/fila) pero `setTileSize` marca `lrs=2012` (`504` texeles), desalineando 8 px por fila; ajustar ancho de fila en `resolveTexture`/`texRect` cuando `stride` > `rowBytes` sin mascara.
  - **Audio en juegos con `AI` por polling/eventos (`Top Gear Overdrive`, `Rocket: Robot on Wheels`, `Duke Nukem 64`)**: `Top Gear Overdrive` hace polling continuo a `0x0450000C` (`AI_STATUS`) en `0x8004DCC0`; revisar que condicion adicional de `AI_STATUS` o `OS_EVENT_AI` inicial espera su hilo de audio.

---

## Sesion 2026-12-05: audio por AI_STATUS y IA4/CI4 (Fase 1)

- **Causa del "polling de AI_STATUS" (Top Gear Overdrive, Rocket: Robot on Wheels)**: `hardwareHookFor` (`AndroidExporter.cpp`) no reconocia `osAiSetNextBuffer` cuando la biblioteca usa `lui a1,0xA450; ori a1,a1,4` y despues `sw len,0(a1)`: el registro estaba tambien en `aiRegisters` y la rama de `aiLenRegisters` no se alcanzaba, asi que quedaba un stub vacio (nunca se escribia AI_LEN, el hilo de audio giraba leyendo `0x0450000C`: 18-30 M de accesos). Ahora `aiLenRegisters` tiene prioridad y un nuevo `lui` lo limpia. Top Gear (22 k muestras/s) y Rocket (22 k) ya abren el audio.
- **IA4/CI4 (`rcp_hle.cpp`, `resolveTexture`)**: con TLUT activa (`tlutType() >= 2`) un tile de 4/8 bits se trata como CI aunque el tile diga IA (letras de Bio F.R.E.A.K.S.).
- **Regresion** (probar_windows.py, `--ids`): SM64 29 fps, GoldenEye 59 fps, Star Fox 64 30 fps y Mario Kart 64 30 fps, todos con audio continuo.
- **Abiertos**: NBFE (Bio F.R.E.A.K.S.) ya no repite el audio de antes: se queda a 0 FPS tras cargar un overlay por PI DMA (`rom=0x945A8C -> 0x800906F0`), 3 tareas de audio y los hilos bloqueados en colas; es una carrera de hilos (alterna entre 30 fps y 0 fps entre ejecuciones). Duke Nukem 64: compila `osAiSetNextBuffer` en C pero nunca arranca su hilo de audio (sin evento AI ni tareas de audio).
- **Metodo de depuracion**: compilar un solo juego con el CLI en una carpeta temporal, ejecutar con `N64_LOG=1` y leer `n64port.log` (`STATUS`, `MMIO CALIENTE` da las ultimas funciones; buscar la funcion en `prj/src/recomp/funcs_*.c` y `missing_stubs.c` para ver si es un stub vacio).

### Fase 2 (2026-12-05/06): firmas de atasco y arranque

- **Herramientas**: `probar_windows.py` guarda ahora `alertas` (primera linea de `LOOKUP sin funcion`, `Interprete:`, `Planificador:`, `ACCESO FUERA`, `MMIO CALIENTE`) y `pi_dma` en cada fila, y acepta `--plantilla` (instantanea de `templates/android_ndk` + hermana `windows`, para editar mientras corre un barrido largo; el barrido de ~170 juegos tarda unas 3 h). El registro de Windows incluye ahora las ultimas funciones recompiladas en `LOOKUP sin funcion` y en `osRecvMesg BLOCKING` (que funcion llama a cada espera).
- **Agrupado de 44 juegos sin dibujos** (parcial): 20 quedan con todos los hilos bloqueados tras cargar por DMA, sin error (Army Men Sarge's, Cruis'n x3, Bomberman Hero, Donald Duck, Chameleon Twist, Tarzan, Dr. Mario 64...), 9 quietos sin DMA, 6 saltan a un puntero basura (`LOOKUP`: Bassmasters, Beetle, Aidyn...), 6 sin hilos (arranque), 3 con MMIO caliente (A Bug's Life, Bust-A-Move 99, ECW).
- **Arranque por TLB (Acclaim: Armorines, Turok 2/3, South Park; Rare: Conker)**: `loadRomFromAssets` detecta ahora la rutina de mapeo de TLB (mtc0 + `tlbwi`) en el JAL del arranque, ya no la toma por bootproc, y traduce el `jalr`/`jr` posterior con (mascara, direccion virtual, pagina par); el salto con TLB en linea (Conker, 0x10001050) se traduce con EntryHi / PageMask / EntryLo0. Conker pasa de "sin hilos" a ejecutar el juego (se queda en `osStartThread: hilo sin crear`: su osCreateThread no esta enganchado). **Armorines / Turok 2 / Turok 3 / South Park** siguen parados: su codigo esta enlazado en 0x00200000 + RAM (los `jal` apuntan 0x200000 por debajo de lo que cree el recompilador: la seccion tendria que ir en vram 0x00200400); tarea pendiente en `RecompilerEngine.cpp` (secciones con vram virtual) y en el mapa de funciones.
- **Bootproc sin funcion (1080 Snowboarding, KI Gold, nWo Revenge, Waialae, Racer...)**: la tabla devolvia la funcion vacia para 0x80000460 y el juego no ejecutaba nada. Ahora, si el bootproc es esa funcion vacia, lo ejecuta el interprete: 1080 llega a 776 DMA y 7.8 k accesos, y se queda en una `eret` de libultra sin enganchar (`interpretadas=805`: su libultra no se reconoce por firma, igual que en el resto de este grupo).
- **Pendiente prioritario**: (1) vram virtual para juegos Acclaim; (2) enganchar libultra interpretada (por firma sobre la ROM, no sobre el C generado); (3) el grupo "bloqueados tras DMA": averiguar que mensaje espera cada hilo con las nuevas lineas `osRecvMesg BLOCKING ... ultimas funciones`.
- **Grupo "bloqueados tras DMA" (el mayor, 20 de 44)**: Donald Duck (NDQE) cae en una aserciones propia del motor (`do_break 0x8008498C`, llamada desde 0x800025B8: comprobacion de rango de un puntero con la pagina de datos 0x80021FD8) tras crear hilos; `do_break` registra ahora tambien las ultimas funciones. Sarge's Heroes bloquea todos los hilos tras una DMA de 502 KB sin error. Falta aun un patron comun: cada juego espera un mensaje distinto; seguir con `osRecvMesg BLOCKING ... ultimas funciones` del hilo que se queda el ultimo.

---

## Sesion 2026-12-06: Frente 1 - libultra reconocida por firma sobre la RDRAM

- **Problema**: el exportador engancha libultra leyendo el *texto C generado*. Si la libultra la carga el juego en ejecucion (1080 Snowboarding: 805 de 1442 funciones interpretadas) o el recompilador no la traduce, corre en el interprete sin ganchos: el hilo no se crea (`osStartThread: hilo sin crear`), el mensaje no llega o se cae en un `eret` de libultra.
- **Solucion** (`templates/android_ndk/app/src/main/cpp/libultra_sig.h`, nuevo, solo cabecera): desensambla la funcion desde la RDRAM al entrar en ella el interprete, genera el mismo texto que N64Recomp (`// 0xDIR: mnemonico(12 col) operandos`) y aplica las mismas firmas que el exportador (osCreateThread, osStartThread, osSetThreadPri, osYield/Stop/DestroyThread, osRecvMesg, osSendMesg, osJamMesg, osPiStartDma (marco -0x28 y compacto), osSetEventMesg, osViSetEvent (cualquier marco), osSetTimer, __osDisableInt/RestoreInt, osCont*, send_display_list, y las variantes GCC).
  - `mips_interp.cpp`: `applyLibultraHook` se llama en `n64_interp_call`, en los `jal` a codigo no nativo y en los saltos de cola. Cache por hilo de 4096 entradas validada con un hash de las 12 primeras palabras (los overlays cambian el codigo). Los ganchos que sustituyen devuelven al llamador (`pc = ra`); los que observan (osCreateThread, osSetEventMesg, osViSetEvent, get_thread, disable/restore_int) dejan seguir la funcion. Log: `Libultra por firma: <gancho> en 0x... (sustituye|observa)`.
  - Las firmas no se duplican en el exportador: el C de funciones compiladas sigue pasando por `AndroidExporter.cpp`.
- **Arreglos descubiertos por el camino** (los tres afectaban a Conker y a cualquier juego con libultra de Rare/IDO moderna):
  1. `osCreateThread` con SR armado con `lui 0x400; ori 0xFF03` (no `ori $zero`): la firma ahora acepta cualquier registro base (exportador y runtime).
  2. `hardwareHookFor` tomaba `bzero`-like/bucles de TLB por `osUnmapTLBAll` si habia un bucle: Conker tiene un `osUnmapTLBRange(a0..a1)` (`bne $a1,$a0`) que borraba tambien la entrada 0 del arranque. Nuevo `n64_os_unmap_tlb_range`.
  3. Al saltarse la rutina de mapeo TLB del arranque la TLB quedaba vacia: `loadRomFromAssets` ahora deja la pagina (EntryHi/PageMask/EntryLo0-1) con `setTlbEntry` y `n64_on_os_create_thread` traduce entradas virtuales por la TLB (Conker: 0x100010F8 -> 0x800010F8).
  4. `0x80000310` (osCicId): el IPL3 lo deja con el CIC; Conker no arranca su hilo principal si no vale 6105. Se escribe el CIC (6101..6106).
- **Diagnostico nuevo**: `guest_sched.cpp` vuelca cada 4 s (8 veces) el estado de cada hilo (`HILOS #n: clave pri estado cola (ocupados x de y)`); `win_main.inc` acepta `N64_DUMP=dir[,dir]` y vuelca 96 palabras de RDRAM en el log (desensamblar con el `dis.py` de la sesion).
- **Resultados** (Windows, 25 s, `N64_LOG=1`):
  - **1080 Snowboarding (NTEA)**: reconoce createThread, startThread, setThreadPri, recv/send_mesg, osPiStartDma, set_event_mesg, vi_set_event, cont_get_read_data, disable/restore_int y yield; 7 hilos vivos, 1081 tareas de audio RSP, evento VI/SP registrado. Aun `draws=0`: hilo de juego bloqueado esperando la cola VI/SP (0x8022ABB8) mientras corre el hilo de prioridad 14; sin causa encontrada.
  - **Killer Instinct Gold (NFEE/KI)**: 7 hilos, 8 `osPiStartDma`, mando HLE, 1444 tareas de audio; `draws=0`.
  - **Conker (NFUE)**: de "hilo sin crear" a hilos 1/3/21/0, 3 `osPiStartDma`; se detiene en `jal 0x85007830` en 0x80001404: el juego **reubica sus propias instrucciones en RAM** (bucle xor `0x8039CCCA` + suma de `s0` en 0x800013BC) y el C estatico conserva el `jal` sin reubicar. Pendiente: aplicar esas relocaciones al recompilar o interpretar ese tramo.
- **Regresion** (`probar_windows.py --ids NSME,NGEE,NFXE,NKTE`): SM64 29,3 FPS, GoldenEye 59,0, Star Fox 64 30,0 y Mario Kart 64 29,5, los cuatro con imagen y audio continuo.

---

## Sesion 2026-12-06: Frente 2 - codigo Acclaim enlazado en 0x00200000 + RAM (parcial)

- **Problema**: Armorines, Turok 2/3 y South Park enlazan su codigo en la direccion virtual `0x00200000 + RAM` y lo traen con `osMapTLB`. El analizador lo veia en `0x80000000 + RAM`, los `jal` no coincidian con los prologos y la cobertura era baja (Armorines 1454/2220 funciones).
- **Analizador** (`src/RomAnalyzer.cpp`, `detectCodeSections`): bloque `tlbLinked` que desplaza la seccion de codigo a la VRAM enlazada (+0x200000). Armorines pasa a 4024/4030 funciones; Turok 2: 4731 funciones, `sin_cubrir=0`.
- **Exportador** (`src/AndroidExporter.cpp`): calcula `vramShift`, emite `const uint32_t n64_vram_shift` en `func_table.c`, lee la RAM fisica con el desplazamiento y `get_function` pliega las direcciones virtuales `[0x400,0x800000)` a `0x80xxxxxx`.
- **Runtime**: `main.cpp` suma el desplazamiento a bootproc y a la ruta de salto `cp0`, deja las entradas de hilo en virtual (`0x002xxxxx`, las resuelve la tabla o el interprete por la TLB) y `isCodeAddress` acepta `[0x450,0x800000)`. `mips_interp.cpp`: `looksLikeCode` y `n64_interp_call` / `n64_resolve_lookup` normalizan `0x802xxxxx -> 0x002xxxxx` (`virtualCode`) para leer el codigo por la TLB. Antes leia kseg0 (ceros) y ejecutaba basura (falsos `osAiSetFrequency`, saltos a `0x80400000`).
- **Resultado** (Windows, 25-50 s): Armorines y Turok 2 arrancan, mapean la TLB, crean 8 hilos, cargan el solapamiento `0x004xxxxx` por DMA, inicializan el RCP y registran eventos VI/SP. **Siguen con `draws=0`**: un hilo (pri 16) gira en `AI_STATUS` (`0x0450000C`) dentro de una seccion `osDisableInt/osRestoreInt` y el hilo de pri 254 no se ejecuta. Causa sin determinar; es el mismo punto en ambos juegos (motor Acclaim comun). Turok 3 y South Park no probados.
- **Regresion**: GoldenEye 58,8 FPS, Mario Kart 64 29,5, Star Fox 64 30,0, SM64 29,3, los cuatro con imagen y audio.
- **Correccion**: Killer Instinct Gold es NKIE (en el bloque del Frente 1 se citaba otro id).
- **Siguiente**: volcar el hilo pri 16 al girar en AI_STATUS (que bit espera) y por que el hilo 254 no recibe CPU.

---

## Sesion 2026-12-06: Frente 3 - barrido de los 132 juegos sin dibujo (CLI y plantillas congeladas, 22 s por juego)

Resultado: 130 compilan y abren ventana, 2 no compilan. Grupos (ids; algunos aparecen dos veces por ROMs duplicadas):
- **Juegan (fps>1, 5)**: NEPE Star Wars Racer 60,0 (draws 1120), NV8E Vigilante 8 60,0, NB9E NBA Jam 99 29,9, NFLE Madden NFL 2001 15,0. Antes sin dibujo.
- **Dibujan pero fps~0 (6)**: NHWE Hot Wheels, NKIE Killer Instinct Gold (1 draw), NRSE Rogue Squadron (40), NTPE Tetrisphere (714), NVGE Vigilante 8 2nd Offense, NWDE WinBack. Dibujan unos pocos cuadros y se paran.
- **Hilos creados, draws=0, con DMA (~75)**: el mayor grupo. Cargan por PI DMA, registran eventos y bloquean todos los hilos en `osRecvMesg`. Ultimo registro leido: 0x04400010 (VI_CURRENT, 20), 0x0430000C (MI_MASK, 18), 0x04800018 (SI_STATUS, 16), 0x04040010 (SP_STATUS, 12), 0x04500004/0C (AI, 17). Las cuatro esperas (VI, MI, SI, SP) son los puntos a investigar; el patron AI_STATUS es el de Armorines/Turok 2 (Frente 2).
- **Hilos creados, draws=0, sin DMA (~26)**: NGVE, NDWE, NKEE, CLBE, NMVE, NHME, NWKX, NNME, NSOE, NBIE, NHLE, NH9E, NOBE, NPDE, NPUE, NQ2E, NFQE, NSGE, NSLE, NSQE, NSCE, NTQE, N3TE, NWVE, NWFE: se quedan antes de pedir datos a la ROM.
- **Sin hilos (18)**: NIJE, N3HE, NCOE, N2ME, NM8E, NAIE, NTME, NTEA (1080), NSZE, NFBE, NQBE, NQCE, NQ9E, NPNE, NRVE, NSDE, NCYE, NNAE: el arranque no llega a `osCreateThread`.
- **No compilan (2)**: NDTE South Park (MSVC C2094: etiquetas `L_804001BC`/`L_804001D0` sin definir en `funcs_large.c`: saltos de codigo Acclaim desplazado a una funcion que no las contiene; posible fallo del Frente 2 al plegar 0x004xxxxx) y NYWE Harvest Moon 64 (CLI superó 360 s).
- **Sin avisos de eventos nativos**: 130/130 sin `eventos` -> no es un problema de enganche de `osSetEventMesg`.
- **Siguiente**: (1) South Park: etiquetas fuera de rango; (2) Harvest Moon: tiempo de recompilacion; (3) volcar los hilos del grupo "con DMA" y mirar que cola espera el pri mas alto; (4) los 18 sin hilos.

---

## Sesion 2026-12-06 (tarde): Frente 2-A resuelto - osAiSetFrequency sin gancho dejaba el audio de Acclaim en giro eterno

- **Causa raiz de Armorines / Turok 2 (`draws=0`, hilo pri 16 girando en `AI_STATUS`)**: el motor de audio de Acclaim hace `while (!(AI_STATUS & FIFO_FULL)) alAudioFrame + osAiSetNextBuffer`. El tamano del cuadro de audio sale de `osAiSetFrequency` (`static_0_8029DD00`, que usa coma flotante y escribe DACRATE con `lui r,0xA450; ori r,r,0x10; sw v,0(r)`). El exportador no la reconocia (solo detectaba `lui` + `sw 0x10(reg)`), la clasificaba como "hardware" y emitia un stub vacio (`v0=0`): muestras por cuadro = 0, `alAudioFrame` no genera comandos, el bucle nunca llena el FIFO y, al no ceder, los hilos de pri 10-13 (donde esta el juego) no corren jamas. El hilo 254 si recibia turno, pero no hace dibujo.
- **Arreglo** (`src/AndroidExporter.cpp`, `hardwareHookFor`): se sustituyen `aiRegisters/aiLenRegisters` por `aiOff[32]`, el desplazamiento sobre `0xA4500000` que lleva cada registro (`lui 0xA450` -> 0; `ori`/`addiu` lo propagan); en cada `sw` se calcula `aiOff[base] + imm16`: 0 = AI_DRAM, 4 = AI_LEN, 0x10 = DACRATE. Cubre cualquier combinacion lui/ori/addiu + desplazamiento. Es generico: sirve a cualquier juego cuya libultra construya la direccion AI en dos pasos.
- **Resultado** (Windows, 25-30 s): Armorines 25,8 FPS con audio continuo (antes `draws=0`); Turok 2 30 FPS con audio; Top Gear Overdrive 60 FPS con audio; Killer Instinct Gold ahora con audio (entrada 22048) pero aun fps~0.
- **Regresion**: GoldenEye 59,0 FPS, Mario Kart 64 30,0, Star Fox 64 30,0 y SM64 30,0 (una ejecucion de SM64 dio pantalla negra: es la carrera de arranque conocida, la repeticion fue limpia), los cuatro con audio.
- **Siguen igual**: Hot Wheels, Rogue Squadron, Vigilante 8 2nd Offense, WinBack y Tetrisphere (dibujan pocos cuadros, fps~0; Tetrisphere con 45 M muestras descartadas: el audio se produce mucho mas deprisa de lo que se consume, revisar su AI_STATUS/AI_LEN), South Park (no compila: etiquetas `L_804001BC`/`L_804001D0`) y Harvest Moon 64 (>360 s al recompilar).
- **Diagnostico util**: cuando un hilo gira en `AI_STATUS`, mirar si `static_0_*` de libultra (osAiSetFrequency) acabo como stub vacio (`missing_stubs.c`); `N64_DUMP=8009DD00` (direccion fisica = vram - 0x200000 en juegos Acclaim) muestra el codigo real.

---

## Sesion 2026-12-06 (noche): Frente 1 - diagnostico de los juegos que dibujan y caen a ~0 FPS (parcial, sin desbloqueos)

- **Cambio aplicado** (`AndroidExporter.cpp`, `addSpinYields`): un bucle de espera cuyo cuerpo solo contiene llamadas indirectas (`LOOKUP_FUNC(...)(rdram, ctx)`, p. ej. el reposo del hilo principal de Hot Wheels `L_800CD5A8`: `lw 0x801455B4; beq; jalr`) ahora tambien recibe `n64_spin_yield()`; antes se descartaba por tener "llamadas" aunque el `jalr` casi nunca se ejecute (puntero 0). Quita los avisos `Planificador: el hilo 0x1255A0 no entrega el turno`, pero **no cambia el FPS** de ningun juego del grupo.
- **Hot Wheels (NHWE) en detalle**: 10 hilos creados; el hilo principal (pri 0, `0x1255A0`) gira en reposo mientras los de pri 254/150/120/110/100 tienen mensaje pendiente y no corren; en otras ejecuciones corre el pri 120 (`func_800D5A5C`: reparte un evento enviando con `osSendMesg` NOBLOCK a una lista de colas) y el sistema se queda quieto: el hilo de pri 70 (`0x1279E0`) esta bloqueado en `osSendMesg` sobre la cola `0x8014D304` llena (8 de 8) y el de pri 115 (`0x12FE90`) en `0x143740`. Hay ademas **ejecuciones distintas** (carrera de hilos): a veces el principal gira con interrupciones apagadas (`t_interruptsOff` verdadero en el primer tramo del bucle), a veces con ellas encendidas pero sin que se levante `g_preempt` (`pollSignal` cada 2048 relevos no lo cambio). Sospecha abierta: el despachador de pri 120 reparte retrazos a colas de consumidores que ya no vacian (cola de 8 llena), es decir un **interbloqueo de colas** posterior a la primera carga por DMA; hay que ver quien debe vaciar `0x8014D304`.
- **KI Gold (NKIE)**: ahora con audio (22 k) pero `draws` bajos y 1,39 M de muestras descartadas; **Tetrisphere (NTPE)**: 39 M descartadas (el audio se produce sin freno: su `osAiSetNextBuffer`/AI_LEN no respeta la cola llena; revisar si devuelve -1 y el juego reintenta en bucle).
- **Regresion**: GoldenEye 59,2, Mario Kart 64 29,9, Star Fox 64 30,0, SM64 30,1, Armorines 22,6; todos con imagen y audio.
- **Siguiente**: (1) volcar en Hot Wheels quien consume `0x8014D304` y `0x143740` (direcciones de hilo/entry en `osCreateThread` del log); (2) Tetrisphere: limitar el audio producido (AI_LEN pendiente) ya que descarta 39 M; (3) mismo diagnostico de colas llenas en WinBack, Rogue Squadron y Vigilante 8 2nd.

---

## Sesion 2026-12-06 (noche): Frente 3 - grupo "bloqueados tras DMA" (diagnostico, sin desbloqueos)

- **Muestra**: EA (NBA Live 99/2000, NHL 99, WCW Mayhem, Mortal Kombat Trilogy, Monopoly) y Hot Wheels comparten firma: 1-5 cuadros, 7-11 hilos, hilos de pri 123/254 con la cola llena (8 de 8, 5 de 5) que no reciben turno, un hilo de baja pri "CORRIENDO" y avisos `Planificador: el hilo X no entrega el turno`. **No es un problema de eventos** (osSetEventMesg / osViSetEvent enganchados) sino de planificador: un hilo con el turno no llega a un punto de relevo.
- **Hallazgo 1 (corregido, `addSpinYields`)**: el reposo del hilo principal de EA es `L_954: j L_964; L_964: j L_954` (solo saltos, sin cargas): el bucle exigia al menos una carga y no recibia `n64_spin_yield()`. Ahora basta con que no haya almacenamientos ni llamadas directas (ya se admitian las indirectas). Quita el aviso del hilo `0x00F880`, pero NBA Live 99 sigue en 1 cuadro.
- **Hallazgo 2 (abierto)**: en NBA Live 99 el hilo `0x203D00` (entry `0x800FE74C`, pri 90, bucle `osRecvMesg` sobre `0x801CF6FC`) figura como "listo / CORRIENDO" con la cola vacia y la ultima funcion trazada es `__osDisableInt` (`0x80002690`): se queda con el turno aunque espera un mensaje. `gsched::detach` no cede si `t_interruptsOff` es verdadero; hay que comprobar si ese hilo llega al `osRecvMesg` con las interrupciones marcadas como apagadas (desequilibrio disable/restore tras `osSetIntMask` de `0x800E3B50`-like, o un `ret` de `__osRestoreInt` con a0 sin bit 0). Forzar `t_interruptsOff=false` siempre NO lo arregla en NBA Live 99 (probado en copia): hay otra espera que no libera el turno.
- **Regresion**: GoldenEye 59,2, Mario Kart 64 29,5, Star Fox 64 30,0, SM64 30,0, todos con audio.
- **Resultados del lote** (25 s): sin cambios; Worms y Courtside siguen en `imagen` con fps 0.
- **Siguiente**: instrumentar `n64_os_recv_mesg` (clave del hilo, `t_interruptsOff`, detach si/no) en NBA Live 99; si el hilo mantiene el turno al bloquearse, ceder el turno siempre que se bloquee en osRecvMesg (la consola real tambien cambia de hilo aunque las interrupciones esten apagadas).

---

## Sesion 2026-12-06 (noche): Frente 2-B - South Park compila y Harvest Moon 64 compila

- **South Park (NDTE)**: el fallo de MSVC `C2094 L_804001BC/L_804001D0` era un salto condicional (`beq`) cuyo destino cae mas alla del final deducido de `func_803ff810_c1` (size 0x950): N64Recomp lo emite como `goto` sin definir la etiqueta ni avisar. `RecompilerEngine.cpp`: nuevo `undefinedLabelTarget(body)`; si el cuerpo recuperado tiene `goto L_x` sin `L_x:` mas alla del final, se descarta y se alarga la funcion con `extendToBranchTarget` (log sintetico `Unhandled branch ... to 0x<destino>`) hasta el `jr ra` que lo cubre. Resultado: compila, 599 cuadros dibujados en 25 s, audio 22 kHz, **20 FPS con audio continuo** en el barrido.
- **Harvest Moon 64 (NYWE)**: la recompilacion tarda ~10 s; el cuello eran los 13 MB de `funcs_large.c` en un solo `cl.exe` con /O1 (>12 min, 784 s de CPU). `funcs_large.c` se escribe ahora en trozos de ~600 KB cortados entre funciones (`funcs_large.c`, `funcs_large_1..17.c`), y `templates/windows/CMakeLists.txt` compila `src/recomp/funcs_large*.c` con `/Od`. Con solo trocear pero /O1 la compilacion seguia en 1068 s; con `/Od` los 18 trozos compilan en ~2-5 s. (Posible coste de FPS en funciones enormes recuperadas; GoldenEye, que tambien las usa, sigue en 58,8 FPS.)
- **Harvest Moon 64 ejecuta pero no avanza**: `entry=0x80025C50`, `dma=0`, `mmio=55`, `draws=0`, AI a 2971 Hz: se detiene al principio (lastR SI_STATUS). Pendiente de diagnostico (probablemente rutina de arranque con CIC/PIF).
- **Regresion**: GoldenEye 58,8, Mario Kart 64 30,0, Star Fox 64 30,0, SM64 30,1, todos con audio.

---

## Sesion 2026-12-06 (madrugada): causa comun del grupo "dibuja poco y se para" - osSetEventMesg no reconocido (Harvest Moon, Hot Wheels)

- **Hallazgo** (Harvest Moon 64 NYWE: `draws=0`, `mmio=55`, `dma=0`; Hot Wheels NHWE: 5 cuadros): `libultraEventHook`/`hardwareHookFor` no reconocian la variante de `osSetEventMesg` con un caso especial para el evento 14 (tercera llamada tras un `bne $sN`, 41-44 lineas), asi que **no habia eventos nativos** (`Eventos libultra activos` ausente) y el runtime caia al modo antiguo, que inventa un mensaje vacio por retrazo para toda cola con un hilo esperando (`pulseOsEventQueues`). El hilo `rmon` de libultra (pri 149, cola del evento RDB 0x12) recibia esos mensajes falsos y giraba sin fin leyendo un puerto de depuracion (`func_80107F30` en bucle `while (n==0)`), con interrupciones apagadas a ratos y sin bloquearse: dejaba sin CPU a los hilos del juego (pri 10-120) con mensajes pendientes. Los hilos de pri 150/254 si corrian, de ahi que se pareciera a un fallo de preempcion.
- **Arreglo** (`AndroidExporter.cpp`, firma de osSetEventMesg para libultra GCC): se acepta `lines <= 50` y `calls == 3` si hay un `bne $sN, ..., L_` (variante con evento especial). Con eso se engancha, aparece `Eventos libultra activos: VI -> ..., SP -> ...` y el modo nativo sustituye al de pulsos.
- **Resultados** (Windows, 25 s): **Harvest Moon 64 90 FPS con audio** (antes `draws=0`; tambien compila en segundos desde el troceo `funcs_large*`), **Hot Wheels Turbo Racing 58,8 FPS con audio** (antes ~0); Armorines 25,8, South Park 20,0. WCW Mayhem ya no se cierra (sigue en pantalla negra).
- **Regresion**: GoldenEye 58,8, Mario Kart 64 30,1, Star Fox 64 30,0, SM64 30,1, todos con audio.
- **Cambios descartados**: `pollSignal` en el relevo de bucles y la peticion de relevo desde el vigilante (`guest_sched.cpp`) no resolvieron nada (los hilos de pri alta ya recibian turno); se dejo el vigilante con la peticion de relevo, inocua.
- **Leccion**: ante un grupo de juegos que se paran con hilos listos sin turno, mirar primero si salio la linea `Eventos libultra activos` en el log; si no, la firma de `osSetEventMesg`/`osViSetEvent` de ese juego no se reconocio (ver `libultraEventHook`).

## 2026-12-06 - Grupo EA (NBA Live 99): osDestroyThread de libultra-GCC y disable_int que devuelve el estado
- **Eventos nativos con VI por osSetEventMesg** (commit 26ab6d3): `updateNativeEventsLocked` acepta el evento VI de `g_osEvents[OS_EVENT_VI]` ademas de `g_viEvent`.
- **Causa de NBA Live 99 con draws=1**: el hilo pri 90 llamaba a `func_80001A20` (osDestroyThread GCC) sobre si mismo; esa variante no tenia gancho (solo existia la de IDO), el original llama al despachador `__osDispatchThread`, que aqui no vuelve, y el hilo se quedaba con el turno sin ejecutar nada mas. Los hilos de pri 123/254 con colas llenas no corrian nunca.
- **Arreglo**: firma GCC de `n64_os_destroy_thread` en `libultraGccHook` (lee `lhu 0x10` sin escribirlo, enlaza por 0xC, sin `slt` ni `break`, 3+ llamadas, `bne $sN`).
- **Extra inocuo**: `n64_on_os_disable_int` deja en v0 el estado previo de interrupciones (`gsched::interruptsEnabled()`).
- **Diagnostico util**: trazas por hilo con una funcion `dbgKey()` temporal solo en `win_projects/_dbg` (nunca en plantillas). Si un hilo "CORRIENDO" no genera llamadas trazadas, esta dentro de una funcion del SO sin gancho (destroy/dispatch).
- **Resultados 25 s**: NBA Live 99 56 FPS con audio; NBA Live 2000 13 FPS con audio; sin cambio (pantalla negra): NHL 99, WCW Mayhem, MKT, FIFA 98/99/64, Supercross 2000, War Gods (otra causa, por diagnosticar). Regresion: SM64 30, GoldenEye 59, Star Fox 30, Mario Kart 30, todos con audio.

## 2026-12-06 - osYieldThread de libultra-GCC (NHL 99, Supercross 2000)
- **Causa**: `osYieldThread` GCC (sin argumentos, `sh $a1, 0x10($v1)`) no tenia gancho; el original llama a `__osEnqueueAndYield`, que lee `__osRunningThread` (nulo aqui), el hilo moria por senal sin liberar el acceso al SI y el resto esperaba para siempre en `__osSiAccessQueue`. Sintoma: `osRecvMesg BLOCKING` en una cola de acceso con `lastFn` en funciones SI, y en el log "detenido por senal en lastFn=0x...(__osEnqueueAndYield)".
- **Arreglo**: firma GCC de `n64_os_yield_thread` en `libultraGccHook` (antes del filtro `addu $sN,$a0`). Nuevo log permanente `osSetEventMesg evento=N cola=...` (24 primeras).
- **Resultados 25 s**: NHL 99 64,8 FPS, Supercross 2000 60 FPS, NBA Live 99 55,6, con audio. Siguen negros: WCW Mayhem, MKT, FIFA 98/99/64, War Gods. Regresion: SM64 30, GoldenEye 59, Star Fox 30, Mario Kart 30.
- **Leccion**: si un juego GCC se para en un acceso/mutex de libultra, buscar en el log "detenido por senal" y mirar que funcion libultra (yield, destroy, stop, set pri) llama a `__osEnqueueAndYield` (0x...A4C4 tipicamente) sin gancho.

## 2026-12-06 - osDestroyThread IDO relajado (FIFA 98 y FIFA 64)
- **Causa**: la firma IDO de `n64_os_destroy_thread` exigia `addiu $at,$zero,-0x1`, ausente en la variante de EA (FIFA 98/64); sin gancho el hilo se destruia a si mismo y retenia el turno. Se cambio a: sin `sh 0x10`, con `addiu $at,$zero,0x1`, `lw 0xC` y `sw 0xC`.
- **Resultados 25 s**: FIFA 98 60 FPS, FIFA 64 30 FPS, NBA Live 99 55,8, NHL 99 64,8, NBA Live 2000 13, todos con audio. Regresion: SM64 30, GoldenEye 58,8, Star Fox 30, Mario Kart 30.
- **Siguen negros**: FIFA 99, MKT, War Gods, WCW Mayhem.
- **WCW Mayhem (diagnostico abierto)**: el hilo principal (pri 60) llama al "kill thread" del juego (0x80008644 -> osDestroyThread) y destruye 3 hilos propios, entre ellos el que incrementa el contador de ticks (0x80038AF8, hilo con entry 0x8001B580 que espera mensajes en 0x80047C80); despues el hilo principal queda en un retardo por contador (0x80008714) que ya nadie incrementa. Falta saber por que el juego decide destruirlos (camino de error/reinicio; 105 funciones sin cubrir y codigo interpretado en 0x80037840).

## 2026-12-06 - BSS sin borrar en el entry.s de EA (FIFA 99)
- **Causa**: el `entry.s` de EA (`lui sp; ori sp; lui t0; addiu t0; lui t1; addiu t1; addiu t0,4; sltu at,t0,t1; bne; sw zero,-4(t0)`) no cumplia el patron estandar de libultra; la BSS no se borraba y las tablas de callbacks de vblank (8 punteros recorridos con `jalr`) estaban llenas de basura (`LOOKUP sin funcion` con valores aleatorios).
- **Arreglo**: segunda deteccion en `loadRomFromAssets` (main.cpp): evalua `lui`/`addiu`/`ori` de las primeras 16 instrucciones hasta el `sltu` y borra [t0-4, t1). Log `BSS borrada como entry.s (EA)`.
- **Resultados 25 s**: FIFA 99 50 FPS (antes negro); FIFA 98 60, FIFA 64 30, NHL 99 60, NBA Live 99 55,6, NBA Live 2000 13, Supercross 2000 48. Regresion: SM64 30, GoldenEye 59, Star Fox 30, Mario Kart 30.
- **Siguen negros**: MKT, War Gods, WCW Mayhem.

## 2026-12-06 - Diagnostico abierto: MKT, War Gods, WCW Mayhem (pantalla negra)
- **MKT (NMKE)**: BSS correcta (entry estandar). Arranca hilos y eventos (VI/SP activos), pero el hilo principal pri 10 llega a `func_80001DF4` (motor de procesos de Midway): lee el indice del proceso actual (`lhu 0x41E` del puntero global 0x8014C31C) y, si es >= 0x5E, cae en `b self` (convertido a `pause_self`, duerme 16 ms para siempre). Antes ejecuta cientos de llamadas a `func_8005A380` (crear proceso). Hipotesis: el puntero del proceso actual o la lista libre quedan mal por algo de arranque (p. ej. `osGetCount`/tiempo, memoria sin inicializar distinta de la BSS) o por una funcion sin gancho. Con `Planificador: el hilo ... no entrega el turno` y mmio=234M lecturas (algun bucle lee VI_CURRENT sin llamadas).
- **War Gods**: mismo entry estandar y motor Midway; sin analizar (probablemente igual).
- **WCW Mayhem**: el hilo principal destruye 3 hilos propios (osDestroyThread desde 0x80008644 -> incluyendo el del contador de ticks 0x8001B580) y queda en un retardo por contador (0x80008714). Su entry.s llama a `jal 0x80000440` sin borrar BSS visible; comprobar que 0x80000440 la borra y que no hay basura en las tablas.
- **Herramientas**: trazas por hilo con `dbgKey()` solo en `_dbg`; ver las lecciones de las entradas anteriores.

## 2026-12-06 - Audio: __osAiDeviceBusy y longitudes negativas (Tetrisphere, Killer Instinct Gold)
- **Sintoma**: Tetrisphere descartaba ~45 M de muestras en 22 s y, con la maquina cargada (p. ej. al borrar el proyecto a la vez que arranca el .exe en el lote), se quedaba en la barra de carga (0 tareas de audio/s, draws=0). Sin carga no fallaba, asi que parecia aleatorio.
- **Causa**: (1) `__osAiDeviceBusy` (`lui t6,0xA450; lw a0,0xC(t6)`) se generaba como stub que devuelve 0, asi que `osAiSetNextBuffer` recompilado nunca veia el FIFO lleno. (2) El juego calcula `muestras = objetivo - cola`; si nuestra cola (AI_LEN = backlog total, no solo el DMA actual como en HW) supera el objetivo, sale negativo, se escribe `0xFFFFxxxx`, la mascara `0x3FFF8` lo convierte en ~255 KB de basura y la cola se llena mas: bucle sin salida.
- **Arreglo**: `hardwareHookFor` reconoce funciones cortas que leen AI_STATUS (+0x0C sobre 0xA4500000) sin escribir AI -> `n64_os_ai_device_busy` (devuelve 1 con >=16384 bytes pendientes). `n64_os_ai_set_next_buffer` y la escritura MMIO de AI_LEN ignoran longitudes con bits fuera de 0x3FFF8 (negativas).
- **Resultado**: Tetrisphere 60 FPS, 0 descartadas; 10 de 10 arranques con 12 procesos saturando la CPU (antes ~1 de cada 3 se colgaba). Killer Instinct Gold: descartadas 1,4 M -> 0. Regresion: SM64 30, GoldenEye 59, Star Fox 29,9, Mario Kart 30,1.
- **Leccion**: un `fps_juego 0.0` en el lote puede ser un cuelgue por carga y no un fallo del juego; para reproducirlo, lanzar el .exe con ~12 bucles de CPU en paralelo. Util: anillo de ultimas funciones por hilo (tl_threadId) y log de envios a la cola del hilo bloqueado, solo en `_dbg`.
- **Sin resolver tras el lote**: Gex 64 y Golden Nugget 64 pantalla negra (con audio), Rogue Squadron negra (casi todo silencio), Excitebike 64 sin audio ni FPS, Killer Instinct Gold imagen pero `fps_juego 0.0`.

## 2026-12-06 - Diagnosticos abiertos: Excitebike 64, Rogue Squadron, Gex 64 (un juego por motor)
- **Herramienta nueva**: `scripts/muestrear_hilos.py` suspende cada hilo del .exe, lee RIP y lo resuelve con el .map de MSVC (anadir `/MAP /DEBUG` al CMakeLists del proyecto _dbg). Dice en que `func_XXXXXXXX` gira un hilo sin tocar el codigo. Combinar con parches temporales en `prj/src/recomp/funcs_N.c` (contador + `fopen("loop.txt")`; cuidado: `\n` dentro de literales C con heredoc de Python rompe la linea, usar `%c` con 10 y buscar la funcion con `find` comprobando que no devuelve -1).
- **Rogue Squadron (NRSE)**: arranca todo (hilos, VI/SP/AI/SI activos, 31 DMA, 1 cuadro con draws=40) y el hilo principal (pri 10) gira para siempre en `func_80097518` (bucle externo L_80097574): recorre registros "siguiente = desplazamiento relativo" y el primer registro en 0x8017D910 es todo ceros (cabecera 0x20000/0xBA30 justo antes), asi que avanza 0 bytes. Los datos los deberia haber rellenado el hilo cargador `tid=2` (pri 32, entry 0x80004360), que hizo 5 DMA de 4096 B a 0x80760C40 (staging en RAM alta, usa 8 MB) y luego espera en 0x80154CF0. Falta saber si la descompresion escribio en otro sitio, si fallo o si el aviso de fin llega antes de tiempo. Las colas de espera no usan pulsos inventados (eventos nativos activos).
- **Gex 64 (NX2E)**: el hilo principal gira en `func_80027ba0` en `while (x >>= 1) ++n` sobre `lw 0xF8(s0)`; el objeto s0=0x8014E858 tiene en +0xF8 `0xFD500000` y en s1 `0xE6000000` (palabras de display list F3DEX, `sra` de un negativo nunca llega a 0). Es decir la lista de objetos apunta a memoria que contiene una DL. Solo hay 1 cuadro grafico (rects=516) y 681+ DMA de ~350-5000 B desde codigo de overlay interpretado (0x801DA894). No se ha encontrado quien escribe la DL ahi.
- **Excitebike 64 (NMXE)**: dma=0 en toda la ejecucion; el hilo principal es codigo interpretado (0x800010D0) y la funcion de juego `func_80001864` crea la cola 0x80017EA8, hace osContInit propio (2 DMA de SI correctas, eventos SI llegan) y luego espera mas mensajes en 0x80017EA8 sin que haya otro DMA de SI; el bloqueo (ra=0x800011A4) no esta resuelto. La frecuencia AI de 2971 Hz es solo el valor inicial de osInitialize (DACRATE=0x3FFF), no es un fallo. `BSS borrada como entry.s (EA)` aparece tambien aqui (0x80011630 + 0xA010): puede ser un falso positivo de mi deteccion, revisar.
- **Ojo**: los tres siguen igual que antes; este bloque solo anota donde mirar.

## 2026-12-07 — Rogue Squadron ya arranca: memcpy con `cache` quedaba vacia
- Causa del cuelgue en `func_80097518`: `func_80018ef4` es la memcpy del juego (`ld`/`sd` + `cache 0x0D`). N64Recomp no
  traduce `cache`, y el exportador la daba por rutina de hardware: stub vacio, zlib (`inflate_flush`) no entregaba nada.
- Arreglo (`AndroidExporter.cpp`, `readSignatures` y `classifyStatic`): `cache` con rt=13 (Create_Dirty_Exclusive_D, solo
  una pista de rendimiento) ya no marca la funcion como hardware; va al interprete, que ya ejecuta `ld`/`sd`/`cache`.
- Resultado NRSE: carga niveles/menu, audio 22 kHz, 60 fps. La imagen SIGUE mal (blanco y luego negro): microcodigo
  grafico propio de Factor 5, leido como Fast3D. Es un frente aparte y grande (afecta tambien a Battle for Naboo e
  Indiana Jones). La ROM no tiene cadena "RSP Gfx ucode".
- Regresion NSME / NGEE / NFXE / NKTE: mismos fps, audio y funciones interpretadas.
- Comparado con el exportador anterior en las mismas condiciones: Vigilante 8, World Driver, Magical Tetris y NBA
  Courtside 2 dan lo mismo antes y despues. Magical Tetris (60 fps) y NBA Courtside 2 (30 fps) ya funcionaban por
  arreglos previos: salen de la lista de pendientes. Vigilante 8 ya tiene audio completo, va a ~23 fps.
- Sin cambios: Excitebike 64, Gex 64, MKT, War Gods, WCW Mayhem, Golden Nugget, Rugrats in Paris, ISS 98, KI Gold,
  Top Gear Hyper-Bike (sin audio).
- Metodo util: las capturas del lote salieron atenuadas (~55 %) y sin recibir Start esa noche; para atribuir un cambio,
  comparar con una copia del CLI anterior (`--cli`), no con resultados guardados de otro dia.

## 2026-12-07 — Army Men: Air Combat y NBA In the Zone '99 recuperan el audio (limites de funcion)
- Causa: un `jal` en codigo muerto apuntaba al hueco de retardo de un `jr ra` (0x80014920). El detector creaba ahi una funcion y recortaba la anterior antes de su `addiu sp`: pila descuadrada 0x18, s0-s3 mal restaurados. En Army Men el puntero del framebuffer salia 0 y el borrado de pantalla pisaba `osTvType` (0x80000300), asi que se saltaba el arranque del audio. El borrado de BSS de EA (63c7de9) solo lo destapo: sin el, el puntero caia en basura inofensiva.
- Arreglo (`RomAnalyzer.cpp`): una direccion cuyo `word(a-4)` es `jr ra` no puede empezar una funcion (primer escaneo, `prologueFunctions` y `findMissingFunctions`).
- NBA In the Zone '99 (sin audio desde b6c1d52) tambien vuelve a 44 kHz con este arreglo.
- Tecnica util: registrar la PRIMERA llamada a cada funcion en `n64_trace_func` en dos versiones y comparar con `diff`; despues instrumentar `sp`/`s0`/`s1` en la copia `_dbg`.
- Regresion 25 s: SM64 29,9; GoldenEye 59/53; Star Fox 29,7; Mario Kart 30,1.
- `scripts/muestrear_hilos.py --pila` resuelve tambien las direcciones de retorno de la pila.

## 2026-12-07 — Hybrid Heaven: el audio ya no se para a los pocos segundos (preempcion en los avisos del RCP)
- Sintoma: 44 kHz unos segundos y despues 0 tareas de audio (intermitente: con registro detallado no pasaba).
- Causa: `postOsEvent` dejaba el mensaje en la cola pero no llamaba al planificador. El hilo grafico, que provoca el aviso SP, seguia corriendo y lo recogia con su propio `osRecvMesg` aunque el hilo de audio (mas prioritario) ya estuviera bloqueado en esa misma cola; este esperaba para siempre.
- Arreglo (`main.cpp`): tras entregar un evento, `gsched::signal()` + `checkpoint()` si quien llama es un hilo del juego, como hace la interrupcion en la consola.
- Resultado: 4 de 4 ejecuciones con 60 tareas/s; lote 44234 muestras/s sin descartadas (antes del arreglo de AI eran 45 M de muestras basura descartadas).
- Regresion 25 s: SM64 30; GoldenEye 59/52; Star Fox 29,8; Mario Kart 30,1.

## 2026-12-07 — Doom 64 (U) ya no se congela cuando la CPU va cargada
- Sintoma: 30 FPS y de repente 0 (intermitente; se reproduce con 12 procesos ocupando la CPU).
- Causa: Doom envia tareas de audio vacias (`data_size` 0) cuando va justo. `needsRspEmulation` las mandaba al emulador del RSP (condicion `size < 0x40`) y el microcodigo giraba sin fin.
- Arreglo (`main.cpp`): emular solo si `size != 0 && size < 0x40`; con 0, `audio_hle_run_task` vuelve enseguida.
- Resultado: Doom 64 (U) 30,1 y DOOM64.V64 30,0. Resident Evil 2 (audio emulado) sigue con imagen y 22 kHz.
- Regresion: SM64 30; GoldenEye 59/59; Star Fox 30; Mario Kart 29,5.

## 2026-12-07 — FIFA 99: causa del congelado a los 15 s (diagnosticado, sin arreglar; no es regresion)
- Sintoma: 45-50 FPS y luego 0; el hilo del gestor PI (pri 150) gira sobre su cola 0x8001B428 llena de basura.
- Causa de fondo: sus secciones `.ovl_*` salen de la instantanea del emulador de arranque (`addBootSnapshotSections`). Despues el juego carga OTRO modulo en 0x800E08A0 (misma cabecera `FIFA 99 USA`, otro codigo: coinciden 278 de 74616 palabras) y las llamadas directas de c1 (`jal` 0x800EB658) caen a mitad de funciones de la instantanea y pisan memoria.
- Arreglo pendiente: las llamadas entre secciones de la instantanea deben comprobar el codigo en RDRAM (`n64_function_matches`) y caer al interprete si no coincide, o capturar tambien el segundo modulo.

## 2026-12-07 — Banjo-Tooie vuelve a 20 FPS (firma demasiado floja de osSendMesg)
- Sintoma: pantalla de ruido y 0 FPS desde 14549e9 (biseccion con `version.sh`).
- Causa: la firma de `osSendMesg` (marco -0x38, guarda a0/a2, `break 7`) tambien la cumple una rutina de descifrado XOR en 0x803168C8; al sustituirla, el juego descomprimia basura sin fin.
- Arreglo (`libultra_sig.h` y `AndroidExporter.cpp`): ademas debe leer 0x8, 0xC, 0x10 y 0x14 de la cola (con base distinta de sp).
- En los proyectos ya generados: 5 `osSendMesg` legitimos siguen reconocidos; la unica excluida era un falso positivo (rutina grafica de Cruis'n USA, que sigue sin funcionar por otra causa).
- Regresion: Banjo-Tooie 19,9; SM64 30; GoldenEye 59/59; Star Fox 29,5; Mario Kart 30,1.

## 2026-12-07 — La preempcion de los avisos del RCP queda solo para quien espera en esa cola
- Regresion detectada con el lote de 61 ROMs que funcionaban: South Park 20 -> 17 FPS (y Hot Wheels bajo carga del lote) por la preempcion de 90df6d7, que relevaba en todos los avisos.
- Arreglo: `gsched::waiterAbove(cola)`; solo se releva si un hilo mas prioritario esta bloqueado recibiendo en la cola del evento (el caso de Hybrid Heaven).
- Resultado: South Park 20,0; Hybrid Heaven 60 FPS y 44 kHz (2 de 2); Hot Wheels 60 FPS en 6 de 6 ejecuciones aisladas; SM64 29,9; GoldenEye 59/56; Star Fox 29,9; Mario Kart 28,8.
- Medicion: `probar_windows.py` compila el juego siguiente mientras ejecuta el actual, asi que los FPS del lote oscilan; para confirmar una caida, ejecutar el .exe solo (`probar_exe.ps1`) y alternar versiones.
- Army Men, Buck Bumble y Diddy Kong Racing dan hoy los mismos FPS bajos con la version de ayer (e4acf05): no son regresion.

## 2026-12-07 — Mike Piazza's Strike Zone recupera el audio (AI_LEN acotado a un bufer)
- Sintoma: 0 audio desde 83f64d5 (antes sonaba descartando 29 M de muestras basura).
- Causa: el juego pide `cuadro - AI_LEN/4 + 96` muestras. En consola AI_LEN es lo que queda del bufer que suena; aqui era toda la cola, salia negativo (-256 bytes) y, como entonces no vuelve a leer AI_LEN, quedaba mudo para siempre.
- Arreglo (`main.cpp`): AI_LEN no supera el bufer mas grande que el juego haya entregado.
- Resultado: 22 kHz. Con audio y sin descartadas: GoldenEye, Army Men, Banjo-Kazooie, Diddy, Doom 64, Hot Wheels, Hybrid Heaven, ISS 2000, Mario Kart, NBA Live 2000, Pilotwings, Star Fox; SM64 10 de 10 a 30 FPS y 32 kHz.
- Pendiente (anterior a hoy): SM64 se queda en negro al arrancar en el lote aprox. 1 de cada 25 veces (sp=2, ultima funcion 0x80327EB0); 30 arranques seguidos con carga no lo reproducen.

## 2026-12-07 — Gex 64 funciona: faltaba borrar la BSS en la variante `addi` de entry.s (84 ROMs)
- Sintoma: Gex 64 en negro; la lista de texto dibujaba punteros nulos sin fin, la lista de dibujo se desbordaba y pisaba colas y objetos.
- Causa: su `entry.s` forma inicio y longitud de la BSS con `lui+addiu` y la borra con cuenta atras (`addi t1,t1,-8; bne t1,zero`). El runtime solo reconocia la variante `lui+ori` y la de EA (`sltu`): la BSS conservaba bytes de la ROM.
- Arreglo (`main.cpp`): se reconoce la cuenta atras y se borra la BSS. Afecta a 84 ROMs de la coleccion (Gex 3, Mario Party 1-3, Paper Mario, Mario Golf/Tennis, WWF...).
- Resultado: Gex 64 30 FPS, titulo con audio 22 kHz. Sin cambios a peor en los afectados que ya iban: Harvest Moon, Hot Wheels (60, sin silencios), ISS 2000, Monopoly, NBA Live 99/2000, NHL 99, Supercross, Superman, Top Gear Overdrive.
- Regresion: SM64 29,6; GoldenEye 59/56; Star Fox 29,8; Mario Kart 27,8.
- Truco para repetir el diagnostico: vigilar en `n64_trace_func` la palabra que aparece corrupta; el valor leido era una instruccion MIPS (memoria sin borrar).

## 2026-12-07 — Lote de las ROMs afectadas por la BSS `addi`: 17 juegos pasan de parados a moverse (capturas revisadas a ojo)
- Comparados con 94c7b26 (antes del arreglo) y repetidos con 98f54dc. Ninguno de los comparados empeora.
- Menus o intro correctos (8): Clay Fighter SC, Tarzan, Gex 3, Rampage 2, Top Gear Rally 2, Triple Play 2000, Space Invaders, Tom and Jerry.
- Arrancan con defectos graficos (6): CyberTiger (mitad inferior negra), Quake II, California Speed, Ridge Racer 64 (texto doblado y aviso de partida corrupta), V-Rally 99, Virtual Pool 64 (mesa negra).
- Todavia no sirven (3): Off Road Challenge y WrestleMania 2000 (negro con audio); Top Gear Hyper-Bike (se queda en el aviso de conectar el mando).
- Ya funcionaban antes del arreglo: Batman Beyond, Charlie Blast, Destruction Derby, Donald Duck, Earthworm Jim 3D, Elmo x2, Daikatana, Mario Golf, Penny Racers, Super Bowling, WinBack.
- Mario Party 1 y 3: los "30 FPS" antiguos eran con 0 primitivas, avanzando por los avisos inventados. Entre b6c1d52 y 26ab6d3 se reconocio su osSetEventMesg (eventos nativos) y ahora el hilo pri 100 espera para siempre en la cola 0x800D5F18. Pendiente (HuPrc).
- Monaco Grand Prix: congelacion intermitente (0 FPS, sp=453) en 4 pasadas; despues 14 de 14 correctas a 9,2 FPS con las mismas versiones. No es de ningun commit: una biseccion con una sola pasada por version engana.
- Aviso del lote: "imagen" salta tambien con pantalla negra (la primera captura recoge la ventana al abrirse); mirar las capturas, `fps_juego` y `draws`.

## 2026-12-07 — Motor AKI de lucha libre: WrestleMania 2000 y WCW-nWo Revenge llegan a sus menus (antes negro)
Tres huecos del renderizador (`rcp_hle.cpp`):
- G_MODIFYVTX solo atendia color y ST: faltaban XYSCREEN (0x18) y ZSCREEN (0x1C), con los que coloca los sprites sin matriz.
- G_FORCEMTX (G_MOVEMEM indice 0x0E de F3DEX2) se ignoraba: la matriz combinada llega entera.
- La tarea termina borrando el framebuffer SIGUIENTE con 60 franjas; con una sola superficie tapaba el cuadro. Se descarta ese borrado final solo si antes se dibujo algo que no sea un relleno liso en otra imagen (Rugrats borra la Z antes de declararla: con la primera regla quedaba en blanco).
- Regresion: SM64 30, GoldenEye 59, Star Fox 30, Mario Kart 30, con capturas correctas.
- WWF No Mercy sigue parado (0 FPS, pantalla de ruido), como antes.
- Truco: volcar la lista de un cuadro en la copia `_dbg` (RCP_LOGI en el bucle de ordenes) y resumir CIMG/FILL/TRI por tarea; `g_perfTasks` se reinicia cada 5 s.

## 2026-12-07 — Texturas pre-intercambiadas, pantallas 640x240 y diagnostico de Mega Man 64
- LoadBlock con dxt=0: las filas impares ya vienen con las mitades de 32 bits cambiadas. Se marca la TMEM (`g_tmemRaw`) y se deshace al decodificar. Logos de Ridge Racer 64 limpios y texto de Top Gear Hyper-Bike sin duplicar (este sigue parado en "Connect Controller": pendiente aparte).
- CyberTiger dibuja en 640x240 y se suponia 640x480 (media pantalla negra). Ahora la altura sale del VI (V_START, Y_SCALE y ancho 640).
- Regresion: SM64 30, GoldenEye 59, Star Fox 30, Mario Kart 30. Banjo-Kazooie, Paper Mario y Mario Kart salen iguales que con el renderizador anterior (comparado con `--plantilla`: la carpeta debe ser `X/android_ndk` con `X/windows` al lado).
- Mega Man 64 (sin arreglar): funciona por debajo, pero queda un rectangulo de fundido negro con alfa FF. Control en func_800276ec, estructura 0x802047F0 (+0xA0 destino, +0x9F actual, +0xA1 cuadros). El hilo 202 hace bien los dos logos; al empezar la intro (hilo 200, codigo de overlay interpretado hacia 0x802251xx) funde a negro y nadie vuelve a abrirlo.
- Siguen mal: California Speed (menu sin graficos), Virtual Pool (mesa negra), V-Rally 99 (texto roto), Perfect Dark (negro con una linea de ruido, 0 FPS; igual que antes).
- Ocarina of Time sale "no compila" en el lote solo por el limite de 360 s.
- `probar_exe.ps1` capturo dos veces ventanas del escritorio del usuario (SetForegroundWindow falla si esta usando el PC). Ahora no captura ni pulsa sin el foco; `sin_foco` en el resultado cuenta las omisiones.

## 2026-12-07 — Cuadros repartidos en varias tareas y texturas sin perspectiva
- Virtual Pool 64: marcador y mesa llegan en tareas distintas sobre la misma imagen, y a veces solo una. Si se repiten dos tareas seguidas en la misma imagen sin cambio del VI (`g_splitFrames`), se juntan hasta que el VI la muestra y la superficie conserva lo anterior. Tambien mejoran International Superstar Soccer 64 y Triple Play 2000.
- G_TP_NONE (sin correccion de perspectiva): las coordenadas de textura de los triangulos van a la mitad. Textos de V-Rally 99 y Hercules legibles. La perspectiva pasa a estar activa por defecto al empezar cada tarea.
- California Speed no tenia defecto: matriculas y rayas son todo lo que manda a dibujar (mi lectura anterior era erronea).
- Regresion en Windows con unos 40 juegos: mismos FPS y ningun retroceso; Shadows of the Empire sale negro igual con la version anterior. Sin probar en Android ni Quest.
- Pruebas: `probar_exe.ps1` captura con PrintWindow (solo la ventana del juego, sin foco; las capturas antiguas salian oscurecidas) y admite `-SinTeclas`. El lote anota `repartidos`.
- Visto de paso, sin tocar: en `rcp_hle_render_gl` el bloque que resuelve y copia el FBO a pantalla esta duplicado (trabajo doble de GPU por cuadro).

## 2026-12-07 — Perfect Dark arranca (ventana 0x70000000 en el interprete) y mas diagnostico de Mega Man 64
- Perfect Dark copia su descompresor a 0x70200000 (la ventana que fija por TLB sobre la RAM al arrancar, igual que GoldenEye) y el interprete rechazaba saltar ahi: pantalla negra y pilas basura. `mips_interp.cpp` admite ahora 0x70000000-0x707FFFFF aunque no haya entrada de TLB. Llega a "Choose Your Reality" y a escribir el nombre del agente.
- Perfect Dark queda practicamente sin sonido (usa un microcodigo de MP3 que no esta implementado) y no se ha comprobado si los triangulos grandes del fondo de los menus son correctos.
- Regresion en Windows: GoldenEye 59, SM64 30, Star Fox 30, Mario Kart 30, Perfect Dark 30, con capturas correctas. En Android solo se reviso la sintaxis (arm64).
- Mega Man 64 (sigue sin arreglar): el negro es el fundido global, func_800287cc(vista, cuadros, alfa) escribiendo 0x802047F0+0x9F. Lo lleva el hilo 202: funcion 0x80036F9C, estado en 0x801FF390 (+0x1 fase, +0xA sentido: 1 abre, +0xC paso o espera, +0xE alfa). Al empezar la intro pide un corte instantaneo a negro (3 cuadros y sale) y nadie pide despues la apertura (+0xA=1). Los limites de funcion estan bien y pulsar Start no lo saca. Siguiente paso: buscar quien deberia pedir la apertura (hilo 200).

## 2026-12-07 — Codigo cargado por el juego, aviso DP con retardo y relleno de 32 bits (Hyper-Bike, Quake II, Rugrats)
- Exportador: una llamada `static_0_` mas alla del 1 MiB que copia el arranque (o fuera de toda seccion) se clasificaba leyendo bytes equivocados de la ROM (la seccion 0 se declara de 0xFFF000) y quedaba como funcion vacia. Ahora va al interprete. Top Gear Hyper-Bike carga en 0x803F0000 la rutina que llama a osContInit: sin ella, "Connect Controller".
- main.cpp: el aviso DP llega unos 2-4 ms despues (`scheduleDpInterrupt`, por el hilo de temporizadores). Hyper-Bike pone su marca "dibujo en curso" despues de osSpTaskStartGo y quien recibe DP la borra: entregado al instante, se quedaba puesta para siempre. Llega a titulo y menus a 60.
- rcp_hle.cpp: con imagen de color de 32 bits, el color de G_FILLRECT en modo relleno es RGBA8888 (Quake II: fondo azul en lugar de negro).
- Regresion en Windows (24 juegos): sin retrocesos. Rugrats Scavenger Hunt pasa de negro a titulo; Turok 1 marca 30 FPS (antes 0 en su ultima medida). Rogue Squadron y Pokemon Stadium siguen en blanco, como antes. Sin probar en Android ni Quest (solo sintaxis arm64).
- Truco: si un juego se queda quieto con el interprete a >100 M instr/s, muestrear `pc` en el bucle de `mips_interp.cpp` de la copia `_dbg` y desensamblar: suele ser una espera activa de una variable que escribe otro hilo.

## 2026-12-07 — Colores primitivo y de entorno entre tareas (Quake II) y retardo DP solo en listas dibujadas
- rcp_hle.cpp reiniciaba PRIM y ENV a blanco en cada tarea. Son registros del RDP: ahora se conservan. Quake II pone ENV a negro una sola vez al arrancar y sus enemigos salian como siluetas blancas.
- El retardo del aviso DP atascaba a Resident Evil 2 tras su primera pantalla (5 de 6 veces): con microcodigo emulado el aviso vuelve a ir al momento (5 de 5 bien). Si un juego se atasca de forma intermitente, probar antes sin el retardo (`scheduleDpInterrupt`).
- Regresion en Windows con 42 juegos: sin retrocesos aparte del anterior, ya corregido. Sin probar en Android ni Quest.
- Pendientes vistos: Off Road Challenge, NBA Showtime y Rugrats in Paris corren a 60 pero solo mandan borrados negros (esperan algo en su logica, no es del dibujo); Top Gear Rally pinta su texto como barras amarillas (ya antes de hoy); Vigilante 8 tiene manchas en el menu; Mario Party 1-3, Gauntlet Legends, Rally Challenge 2000, WWF No Mercy, WCW Mayhem y Mortal Kombat Trilogy siguen sin avanzar.

## 2026-12-07 — Texeles intercambiados en el segundo ciclo del combinador (Top Gear Rally)
- En modo de dos ciclos el RDP cambia de sitio TEXEL0 y TEXEL1 en el segundo. El sombreador no lo hacia: las letras de Top Gear Rally (alfa = TEXEL1 del 2o ciclo = la tesela de las letras) salian como barras amarillas. `combinerUsesTexel1` cuenta tambien el TEXEL0 del segundo ciclo para cargar la segunda tesela.
- Regresion en Windows con 42 juegos: sin retrocesos. Sin probar en Android ni Quest (solo sintaxis arm64): el sombreador es el mismo codigo, pero conviene mirarlo en la tablet.
- Visto: Top Gear Rally dice "Controller Pak not found" aunque el puerto informa de que hay accesorio (sin mirar).

## 2026-12-08 — Arranque: pila de los hilos, datos del IPL3 6106, bloques de codigo en la misma direccion y tiempos del mando
- Objetivo del usuario: dejar todos los juegos funcionando en Windows antes de volver a Android. Aviso: las cifras "con imagen" de los lotes anteriores engañaban (ruido o negro contaba como imagen); muchos juegos nunca arrancaron.
- main.cpp: los hilos del juego empiezan con sp-16, como libultra. Sin el hueco, la funcion de entrada pisaba lo que hubiera tras la pila (Cruis'n World: el tipo de los avisos de su planificador).
- main.cpp: con CIC 6106 se deja en RDRAM 0..0x2BB la rutina que el IPL3 descifra ahi (semilla 0x85, multiplicador 0x260BCD5). Cruis'n World se borraba a si mismo sin ella. F-Zero X pasa de no arrancar a 60 FPS.
- main.cpp: la respuesta de osContStartReadData llega 2-4 ms despues (Cruis'n USA espera a ver la lectura "en curso") y una cuenta negativa de osSetTimer se dispara enseguida (tras un tiron, Cruis'n USA no volvia a leer el mando).
- AndroidExporter.cpp (`overlayGuards`): cada funcion de una seccion aparte comprueba al entrar que su codigo esta en memoria; si no, lo interpreta. Cruis'n USA cargaba otro bloque en 0x80025C80.
- AndroidExporter.cpp (`classifyStatic`): rutinas que solo tocan VI pero llaman a otras (__osViInit) y la lectura cruda del PI ya no quedan vacias (Wave Race 64 arranca, aun en negro).
- rcp_hle.cpp: microcodigo F3DBETA (Shadows of the Empire), segmento = bits 24-27 aun con el bit 31, y mezcla IN*0+MEM*1.
- probar_windows.py: `--limite` (1500 s) para compilar; los "no compila" eran tiempo agotado.
- Truco: si un juego borra su propia memoria o entra en un bucle absurdo, sospechar proteccion anticopia que mira datos que deja el arranque.
- Pendiente: logotipos mal dibujados en Cruis'n USA; Yoshi's Story, Cruis'n Exotica, Chameleon Twist, A Bug's Life, Bomberman 64, Mickey/NMKE siguen sin arrancar. Sin probar en Android ni Quest (solo sintaxis arm64).

## 2026-12-08 (2) — Yoshi's Story arranca: lo que deja el IPL3 del 6106
- Con CIC 6106 el IPL3 deja osCicId = 6104 (no 6106), DMEM relleno de 0xFFFFFFFF e IMEM[0] = 0x17D8. Yoshi's Story lo comprueba todo; con DMEM a cero no carga la descripcion de sus recursos y se queda en ruido.
- `rcp_hle_init` ya no borra DMEM (la carga de la ROM va antes). main.cpp guarda la primera palabra de IMEM.
- Como se encontro: pila del hilo con CaptureStackBackTrace + SymFromAddr en el proyecto de prueba (/Zi y /DEBUG en su CMakeLists), y luego los argumentos de cada funcion de la cadena.

## 2026-12-08 (3) — Beetle Adventure Racing arranca (60 FPS): DMA al PIF/RSP y modulos cargados encima de codigo recompilado
- AndroidExporter.cpp (`classifyStatic`): las rutinas sin nombre que solo tocan los registros de DMA del SI (0xA480) o del SP (0xA404) y llaman a otras ya no quedan vacias (__osSiRawStartDma, __osSpRawStartDma). Vacias, osContInit esperaba para siempre y las tareas graficas llegaban en blanco.
- mips_interp.cpp (`n64_resolve_lookup`): se comprueba siempre que el codigo de la funcion nativa sigue en memoria, no solo despues de ver codigo dinamico. Beetle carga modulos reubicables sobre la seccion principal sin dar otra senal (sintoma: "LOOKUP sin funcion: 0x00000000").
- Regresion en Windows (NSME 29.2, NGEE 59.2, NFXE 30.0, NKTE 29.9 FPS, capturas bien): igual que antes. Audio no verificado de oido. Android: solo sintaxis arm64.
- Brunswick Circuit Pro Bowling (NOWE) tambien avanza ya por sus logos hasta "Press Start".
- Siguen mal: Blast Corps (imagen del titulo y 0 FPS), Command & Conquer (espera activa en 0xA4600010), Chopper Attack y Bomberman 64 (LOOKUP 0), Chameleon Twist, Battlezone, A Bug's Life, Bomberman 64 The Second Attack, Bomberman Hero, Aidyn ("Manual Crash" del propio juego).

## 2026-12-08 (4) — Command & Conquer, Bomberman 64 / The Second Attack y Mario Party 1-2 arrancan
- main.cpp (FlashRAM): el estado que se lee en 0x08000000 es 0x08 tras un borrado y 0x04 tras una escritura (antes siempre 0x01 y libultra daba el borrado por fallido). Puede afectar al guardado de otros juegos con FlashRAM.
- AndroidExporter.cpp (`classifyStatic`): una rutina tambien acaba en un salto incondicional hacia atras (bcopy). Sin esto se leia la funcion siguiente y bcopy quedaba vacia: las tareas del RSP llegaban en blanco (tipo=0).
- mips_interp.cpp (`looksLikeCode`): las paginas que la TLB mapea abajo son codigo, incluida la direccion 0 (Bomberman 64 llama a sus modulos con `jr $zero`; sintoma previo "LOOKUP sin funcion: 0x00000000").
- setjmp/longjmp del juego (procesos de Hudson): guest_coro.cpp + n64_coro.h, fibras de Windows. El exportador reconoce las dos rutinas por su codigo (`findGuestSetjmp`), anade `N64_SETJMP_POINT` tras cada llamada a setjmp y `n64_longjmp` al entrar en longjmp. En Android quedan vacias (pendiente). Los estados guardados no cubren las fibras.
- Mario Party marca ~150 "fps de juego" porque envia 5 tareas graficas por cuadro; la imagen cambia cada 2 retrazos (30 FPS), no va acelerado.
- Regresion en Windows (NSME, NGEE, NFXE, NKTE) con audio: igual que antes. Android: solo sintaxis arm64.
- Pendientes: Mario Party 3 y Bomberman Hero (ruido, sin tareas), Chopper Attack (LOOKUP 0), Blast Corps, Chameleon Twist, Battlezone, A Bug's Life, Aidyn.

## 2026-12-08 (5) — Mario Party 3 arranca: osSetTimer de la libultra de GCC
- AndroidExporter.cpp (`libultraGccHook`): la rutina osSetTimer puede ocupar hasta 100 lineas (antes 60). La de Mario Party 3 (~73) no se enganchaba y su temporizador no saltaba nunca (ruido en pantalla, sin tareas).
- Verificado en Windows: Mario Party 3 recorre la intro hasta "Press Start". Regresion NSME 29.3, NGEE 58.8, NFXE 29.9, NKTE 30.1 FPS con capturas bien. Bomberman Hero, Chameleon Twist, Battlezone, Chopper Attack y Blast Corps siguen igual.

## 2026-12-08 (6) — Chopper Attack arranca (30 FPS): cambio de tarea propio y mensaje del evento SI
- Cambio de tarea del juego (guarda todos los registros, cambia $sp y salta con $t9): el exportador lo reconoce (`findStackSwitches`: `sw $sp` + `lw $sp` + `jr` a otro registro, y quien guarda y lo llama) y engancha `n64_switch_enter/save/load/leave` (guest_coro.cpp, una fibra por tarea identificada por su $sp). En Android queda sin soporte.
- main.cpp (`n64_os_cont_start_read_data`): el aviso de fin de lectura entrega el mensaje registrado con osSetEventMesg(SI) cuando la cola es la misma (antes 0). Chopper Attack comparte esa cola con los retrazos y distingue por el mensaje; con 0 nunca atendia el Controller Pak y se quedaba esperando. Sirve para cualquier juego que haga lo mismo.
- Regresion en Windows: NSME 30.1, NGEE 58.8, NFXE 30.0, NKTE 30.0 FPS, audio como siempre. Command & Conquer y Bomberman 64 bien. Android: solo sintaxis arm64.
- Nota: scripts/probar_windows.py con --ids necesita ademas `--desde A --hasta Z` (por defecto solo mira A-B).
- Cruis'n USA corre pero sigue con texturas rotas en los logotipos y trozos negros en la carretera.

## 2026-12-08 (7) — Flying Dragon, Kirby 64 y Ms. Pac-Man vuelven a compilar
- AndroidExporter.cpp: `n64_coro.h` se incluye en el primer include de cada .c. Los trozos funcs_large*.c solo incluyen recomp.h y con setjmp quedaban sin la macro (LNK2019 N64_SETJMP_POINT).
- Verificado en Windows: Flying Dragon (titulo), Kirby 64 (seleccion de partida, 30 FPS), Ms. Pac-Man (crea la nota de guardado, 60 FPS). Regresion NSME, NGEE, NFXE, NKTE igual.
- Pasada completa de 292 ROM (build/Release/lote_windows.jsonl): 268 con imagen, 20 en negro, 3 sin compilar, 1 se cierra; ~66 con imagen no pasan de 10 FPS de juego (muchos nunca envian tareas: sp=0).

## 2026-12-12 (8) — Mischief Makers y 1080 Snowboarding arrancan: osCreateThread de la libultra de depuracion
- AndroidExporter.cpp (`libultraGccHook`) y libultra_sig.h: nueva firma de osCreateThread para la libultra de depuracion (comprueba argumentos, arma el SR con `ori 0xFF01` y despues `| 2`, escribe 0x118/0x11C/0x128 y `sh 0x10`). Sin ella el juego no creaba hilos (`osStartThread: hilo sin crear`, sp=0 draws=0).
- Verificado en Windows: Mischief Makers 60 FPS (titulo "Press Start"), 1080 Snowboarding 60 FPS (menus). Regresion NSME 30.0, NGEE 58.8, NFXE 30.0, NKTE 30.0 con audio como siempre.
- Del grupo "sin hilos" siguen igual: NM8E, NIJE, N3HE, NCOE, NAIE, NQBE, NRVE, NSDE, NCYE, NPNE, NSZE, NFBE, NNAE, N2ME (otras causas; NIJE/NRVE/NSDE/NNAE interpretan codigo en 0x80000400, NSZE/NFBE en 0x8000A174, NCOE/NCYE en 0x80300000, N2ME LOOKUP 0x80000468).

## 2026-12-12 (9) — Acclaim con el codigo enlazado 1 MiB por encima (Re-Volt, Shadow Man): analizador y arranque (parcial)
- RomAnalyzer.cpp (`detectCodeSections`): ademas de +2 MiB (Armorines, Turok 2/3), la seccion principal puede ir +1 MiB sobre IPL3 (Re-Volt: ROM 0x1000 -> vaddr 0x00100400). Con ello Re-Volt pasa de 760 a ~2190 funciones en C. mips_interp.cpp (`virtualCode`) usa el desfase real en lugar de 0x80200000 fijo.
- RomAnalyzer.cpp (`findMissingFunctions`): en la seccion principal desplazada 1 MiB, las constantes `lui+addiu` bajas (0x00100FA0) cuentan como referencia (hilos que se crean con ellas), y un `j` / `b` hacia atras cuenta como final de la funcion anterior (cuerpos de hilo sin `jr ra`). Con 2 MiB se vieron funciones falsas, asi que no se aplica.
- main.cpp (BOOTPROC por TLB): la rutina de mapeo recibe la pagina impar en 16($sp); Re-Volt deja la par invalida (a3 = -1) y mapea solo la impar. Ahora se toma la impar real para la entrada y para setTlbEntry.
- Estado: Re-Volt arranca, crea 9 hilos y los bloquea en sus colas, pero solo hace 1 DMA y `draws=0` (siguen pendientes: que espera su hilo principal). Shadow Man (NSDE) y NQ Club 2000 (NQBE) siguen sin arrancar (interpretan 0x80003060 / 0x00100400).
- Armorines es no determinista: la misma compilacion da 30 FPS o 0 FPS (pantalla negra tras la primera) segun la ejecucion (dma 514 vs 474). Ya lo era (carrera de hilos).
- Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 29.9 con audio como siempre.

## 2026-12-12 (10) — Shadow Man: arranca con el codigo enlazado +1 MiB; rango del principal completo
- RomAnalyzer.cpp (`detectCodeSections`): umbral de votos para el enlace +1 MiB baja a 40 (Shadow Man reune 63; Re-Volt 294; sigue exigiendo direct == 0). Con +1 MiB el rango del principal se prolonga tras el ultimo grupo reconocido mientras haya un `jr ra` cada 4 KiB: las funciones hoja con retorno temprano (comparaciones de 64 bits en 0x8011E050) solo se hallan por `jal` y quedaban fuera del rango (LOOKUP sin funcion).
- Resultado NSDE: de 0 a 52 dibujos, 450 DMA; el hilo 2 queda girando en `func_80104758` (cargador de recursos): recorre la tabla de capitulos de la ROM (0xB0B9E5F4...0xB0BF861C) y el descriptor de una peticion trae base 0 (a0 = 0 -> lee ceros eternamente). Pendiente: de donde sale ese descriptor (peticion enviada por otro hilo con la cola/estructura aun sin rellenar?).
- Regresion NSME 29.9, NGEE 59.0, NFXE 30.0, NKTE 29.9; audio normal.

## 2026-12-13 (11) — Sondeo sin bloqueo cede el turno (Automobili Lamborghini, Nuclear Strike 64)
- main.cpp (`n64_os_recv_mesg`): un `osRecvMesg` NOBLOCK que no halla mensaje pasa por `gsched::checkpoint`. Lamborghini sondea en bucle en su hilo principal y solo perdia el turno con el vigilante (100 ms): 4 FPS y aviso "no entrega el turno". Ahora 39 FPS y corre la demo; Nuclear Strike 64 pasa de pantalla congelada a 60 FPS con menu.
- Mismo aviso y sin arreglar todavia: NBYE, NWIE, NHGE (4 FPS), NJFE, NMKE, NPXE, NRUE, NTHE, NWWE, NTIE (NCTE y NSKE ya no avisan pero siguen sin imagen util).
- Regresion NSME 29.9, NGEE 59.2, NFXE 30.0, NKTE 29.9; audio normal.

## 2026-12-13 (12) — Rumble Pak y Expansion Pak (casillas, activados por defecto) y __osMaxControllers
- `MenuSettings.rumblePak/expansionPak` (true); linea `pak R E` en menu.cfg. Casillas en General (menu Android y ImGui de Windows), se aplican al reiniciar. `menu_load_settings` se llama ANTES de `loadRomFromAssets` (menu_init llega tarde para osMemSize). 6105: osMemSize tambien en 0x3F0.
- Rumble: el mando 1 responde a la vez como Controller Pak (< 0x8000) y Rumble Pak (sonda 0x8000, motor 0xC000) → `n64_set_rumble`. Windows: XInput/DualSense en win_main.inc (win_entry.cpp es un resto que no se exporta). Android: vibrador por JNI + permiso VIBRATE. Quest: sin hapticos.
- AndroidExporter: al sustituir osContInit por el HLE se escribe `__osMaxControllers = 4` (patron `sb 4`); sin ello las consultas de accesorios salian vacias y Lamborghini decia "No Controller Pak". Star Fox 64 ya detecta el Rumble Pak (traza).
- menu.cfg: la linea gfx escribia 13 de 18 valores (se perdia la calibracion del giroscopio) y los ajustes `vr` nunca se leian (se buscaban antes que `gfx`).
- Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 29.9; audio normal; sintaxis arm64 OK. Vibracion fisica sin probar (no comprobable desde aqui).

## 2026-12-13 (13) — Logotipo de Nintendo de Mario Kart 64 (G_QUAD en F3DEX 0.95)
- El logo 3D salia a trozos: MK64 (F3DEX 0.95) dibuja casi todo con `G_QUAD` 0xB5 (indices x2 en w1) y rcp_hle.cpp solo lo atendia con `!ex` (601 caras ignoradas en un fotograma). Ahora vale tambien para F3DEX, salvo en L3DEX (ahi 0xB5 es una linea).
- Verificado: logo completo girando, titulo y demo. Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 29.9; audio normal; sintaxis arm64 OK.
- Visto y sin contrastar con consola: en el paso titulo -> demo (~20 s) hay un instante con la imagen reducida arriba a la izquierda sobre blanco.

## 2026-12-13 (14) — Codigo mapeado con TLB: libultra reconocida y firmas que no se pasan de la funcion
- Tanda de 82 fallidos tras (12)/(13): recuperados NFDE, NK4E, NP9E, NTME, NTEA (capturas verificadas); ninguno pierde.
- mips_interp.cpp: los ganchos de libultra por firma valen tambien en direcciones bajas que la TLB mapea sobre la RAM (Acclaim/Iguana corre en 0x00100400 -> RAM 0; antes chocaba con el `eret` de __osDispatchThread).
- main.cpp (osCreateThread): la entrada virtual solo se pasa a KSEG0 si coinciden los 28 bits bajos (si no, los `jal` caen 1 MiB arriba).
- libultra_sig.h: el analisis de una firma termina tambien en el salto hacia atras de un bucle (el gestor de dispositivos se leia junto a la funcion siguiente, pasaba por osJamMesg y su hilo terminaba).
- Pendiente NCOE/NCYE/NQ9E/NQBE/NQCE: paginacion bajo demanda (el hilo de OS_EVENT_FAULT carga la pagina y la mapea); NCOE ya llega a 181 cargas y muere en `jal 0x00227BC0`. Haria falta simular el fallo de TLB (BadVAddr/Cause en el OSThread, __osFaultedThread, mensaje y reanudacion).
- Pendiente NIJE/NNAE (Factor 5): el arranque mapea la RAM en 0x40000000 y salta alli (nada recompilado en esa zona).
- Regresion NSME 29.9, NGEE 59.2, NFXE 30.0, NKTE 30.1; audio normal; sintaxis arm64 OK.

## 2026-12-13 (15) — Llamadas a codigo que no esta en el cartucho ya no quedan vacias
- AndroidExporter (stubs de `static_0_X` / `func_X` sin firma): si en la ROM en linea no hay una rutina reconocible (classifyStatic = 0, codigo que el juego descomprime o carga despues) se llama al interprete; solo las de hardware (2) quedan vacias. Antes Rush 2 llamaba a 0x800B4EB0 desde su hilo principal, la funcion vacia volvia y el hilo terminaba.
- NR2E pasa de negro a 30 FPS (menus y 3D verificados). NKIE avanza (tareas graficas y audio) pero el framebuffer es ruido. NBDE y NTHE, sin cambio.
- NFQE (Razor Scooter) es inestable: 84 o 0 FPS con el mismo ejecutable.
- Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 30.1; audio normal.

## 2026-12-13 (16) — Pantallas de 480x360 recortadas (Knockout Kings 2000) y tanda tras (15)
- rcp_hle.cpp (G_SETSCISSOR): las resoluciones propias (>= 400, distintas de 320/640) se adoptan tambien si el recorte acaba en el ultimo pixel (ancho - 1). NKKE (480x360) salia ampliado; ahora completo.
- Tanda de 74 tras (15), capturas verificadas: NGAE, NHXE, NMRE, NWVE, NR2E y NKKE pasan a funcionar. NWME solo borra la pantalla (un rectangulo por fotograma): es logica del juego detenida, no dibujo.
- Regresion NSME 29.9, NGEE 59.0, NFXE 30.0, NKTE 29.9; audio normal; sintaxis arm64 OK.

## 2026-12-13 (17) — Toy Story 2 en negro: escrituras en el espacio del cartucho
- El juego pasa a libmus una direccion de la ROM (0xB07F9C80, tablas de ondas) como banco de efectos. libmus hace bank->count/flags sobre ella; en consola la escritura en el cartucho se queda en el PI y la lectura siguiente la devuelve, asi el bucle termina. Aqui se leia la ROM (count enorme) y el bucle recorria la memoria.
- main.cpp: g_cartLatch guarda la ultima palabra escrita en 0x10000000-0x1FBFFFFF; la devuelve la siguiente lectura de cartucho (una sola vez) y se olvida al leer PI_STATUS. NTHE pasa de negro a 30 FPS (textos legales y aviso de Controller Pak).
- Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 29.9; audio normal; sintaxis arm64 OK. Pulsar A en NTHE no se probo (ventana sin foco).

## 2026-12-13 (18) — Mario Tennis (NM8E) arranca: cuatro causas encadenadas
- recomp.h SD: escribia sin traducir la direccion; el arranque borra RAM con sd por 0xA0000000 y el acceso mataba el hilo. Ahora usa n64_mem_write32 (no es una macro MEM_*).
- AndroidExporter.cpp / libultra_sig.h: libultra de GCC con colas sin division (indice circular restando, sin `break 7`): osRecvMesg / osSendMesg no se enganchaban. El recompilador pega a osRecvMesg la cola de osRestoreInt (hasta ~103 instrucciones).
- main.cpp: osStartThread desde el contexto de arranque ya no vuelve (libultra despacha). El descompresor llamaba al juego con `j`, al volver repetia el arranque (183 veces). Se sale con longjmp (leaveBootContext) sin marcar fallo.
- Resultado: titulo y menu principal a 30 FPS. Pendiente: cuadros de texto salen como barras blancas.
- Regresion NSME 30.0, NGEE 59.2, NFXE 30.1, NKTE 30.1; audio normal; sintaxis arm64 OK (main.cpp, mips_interp.cpp).

## 2026-12-13 (19) — Modo de dibujo de 32 bits ignorado (textos en barras blancas)
- rcp_hle.cpp G_SETOTHERMODE_L/H (F3DEX2): un campo de 32 bits (E200001F) se descartaba por `len < 32`, el modo quedaba a 0 y sin transparencia. Ahora `len <= 32`. Mario Tennis: textos y menu completos. Afecta a cualquier F3DEX2 que fije el modo entero.
- Regresion NSME 30.1, NGEE 59.0, NFXE 30.0, NKTE 29.9, capturas revisadas; audio normal; sintaxis arm64 OK.

## 2026-12-13 (20) — Tanda de los 74 que fallaban tras (16)-(19)
- Solo A Bug's Life (NBYE) pasa a funcionar (50 FPS). Mario Tennis y Toy Story 2 se probaron aparte (ya funcionan).
- NPXE salio en negro en la tanda (3 dibujos) y al repetir da lo de siempre (180, detenido en el texto legal): variacion, no regresion.
- Pendiente: repasar los juegos que SI funcionaban con los cambios globales de hoy (arranque, modo de 32 bits, sd).

## 2026-12-13 (21) — Paper Mario (NMQE) completo: casos de `switch` despues del `jr ra` (GCC)
- RomAnalyzer.cpp sizeWithJumpTables: las funciones con tabla de saltos se alargan hasta cubrir sus destinos. N64Recomp truncaba la tabla en el primer destino fuera de la funcion (switch_error) y el motor de guiones evt recorria la memoria sin fin.
- n64_mmio.h: KSEG2 (>= 0xC0000000) tambien pasa por la TLB (Paper Mario mapea 0xE0200000); correccion aparte, no era la causa.
- NMQE: titulo y seleccion de partida a 60 FPS. Afecta a cualquier juego compilado con GCC: conviene repetir la tanda.
- Regresion NSME 29.9, NGEE 58.8, NFXE 30.0, NKTE 29.9; audio normal; sintaxis arm64 OK.

## 2026-12-13 (22) — Chameleon Twist (NCTE) y tanda de los que fallaban tras el arreglo de tablas de saltos
- Tanda de 64 IDs: destraba NCTE (con otro aviso, ver abajo), NFWE F-1 World GP, NEAE PGA European Tour, NSKE Snowboard Kids y NWLE Waialae. Capturas revisadas.
- NCTE no admite Controller Pak: al presentarlo junto al Rumble Pak se quedaba en "RUMBLE PAK IS MALFUNCTIONING". main.cpp g_noControllerPak (ID "NCT"): solo se presenta el Rumble Pak. Titulo y seleccion de color a 30 FPS.
- Regresion NSME 30.0, NGEE 59.0, NFXE 30.0, NKTE 30.1; audio normal; sintaxis arm64 OK.

## 2026-12-13 (23) — Zelda: zumbido al pulsar Start/A, Superman sin Controller Pak y compilacion que borraba partidas
- Zelda (CZLE): los sonidos de menu piden DUPLICATE como 0x09 (no solo 0x1A); estaba como "sin efecto" y el resto del bufer era basura. audio_hle.cpp runNeadCommand: 0x09 con w1 & 0xFFFF == 0x80 duplica el bloque. Comprobado grabando el PCM: antes ruido de banda ancha (17-25 saltos), despues notas limpias (0 saltos).
- Pendiente (sin confirmar que se oiga): A_FILTER NEAD (0x07) se salta la llamada con A_INIT y usa 7 coeficientes; mupen64plus usa 8.
- Superman (NSPE): con Rumble Pak no mira el Controller Pak y no guarda. main.cpp: en "NSP" la casilla Rumble Pak empieza desmarcada; lo guardado por el jugador manda.
- AndroidExporter.cpp buildWindowsExe: borraba toda la carpeta de salida (data/ con partidas y ajustes, y mods/). Ahora solo sustituye el .exe y assets/.
- Repaso de 229 juegos que funcionaban: tras repetir sospechosos, unico retroceso real Superman; los demas llegan a otras pantallas que antes (mismas capturas validas), de ahi sus FPS distintos.
- Regresion NSME 30.0, NGEE 59.2, NFXE 30.0, NKTE 29.9; sintaxis arm64 OK.

## 2026-12-13 (24) — libultra de depuracion de GCC (Puzzle League, ITF 2000, Midway Arcade Hits, NFL Blitz 2001 / SE)
- No optimizada (argumentos en la pila, releidos desde $fp): libultraGccHook la descartaba y no habia ganchos de colas ni eventos (dma=0). Ahora se admite con reglas propias para osSetEventMesg (sltiu 0x17), osViSetEvent (3-4 llamadas) y osSetTimer.
- NAIE y N3HE llegan a titulo / menu a 60 FPS. NPNE muestra el titulo y la pantalla siguiente sale a franjas (pendiente). NFBE y NSZE dibujan y se quedan en "EXPANSION PAK DETECTED": el bucle principal sigue pero no manda graficos (pendiente).
- NBA Live 99 (N9BE): su medida es inestable (30 / 56 / 0,2 FPS en repeticiones, tambien con la version anterior). Posible cuelgue intermitente sin investigar.
- Regresion NSME, NGEE, NFXE, NKTE y 8 juegos que usan $fp: sin cambios; audio normal.

## 2026-12-13 (25) — Pokemon Puzzle League a franjas; todo en E:
- NPNE pinta sus fondos con un tile de 1x1 y mascara 15 sin clamp: el tamano del tile no recorta nada. resolveTexture toma la extension de las coordenadas del rectangulo en ese caso. Llega al menu y responde.
- Regresion NSME, NGEE, NFXE, NKTE, NPNE: bien (NKTE dio 27,9 FPS una vez; repetido 30,1 y 29,3 sin huecos). arm64 de rcp_hle.cpp sin errores.
- El usuario pide instalar y guardar todo en E:. Temporales en build/tmp. Cache de Gradle en E:\Programs\gradle-home (GRADLE_USER_HOME de usuario); findCachedGradleBat lo respeta. APK de SM64 compilado sin conexion desde alli.
- Pendiente: borrar la cache vieja %USERPROFILE%\.gradle (habia un demonio de Gradle de otro proyecto abierto). NFBE/NSZE siguen en "EXPANSION PAK DETECTED".

## 2026-12-13 (26) — cache vieja de Gradle borrada
- %USERPROFILE%\.gradle eliminada (6,5 GB) con permiso del usuario; Gradle usa solo E:\Programs\gradle-home.

## 2026-12-13 (27) — NFL Blitz 2001 y Special Edition atascados en "EXPANSION PAK DETECTED"
- Sus "procesos" son hilos; el bucle principal solo da uno por terminado si OSThread.state (0x10) quedo en RUNNING (4), como al destruirse a si mismo en la consola. Se quedaba en RUNNABLE (2). Ahora runOsThreadEntry (al volver de la entrada) y n64_os_destroy_thread (sobre si mismo) escriben 4.
- Despues el proceso nuevo giraba sin fin en osDestroyThread: la de depuracion de GCC tiene 72 instrucciones y la regla admitia 70. Ahora 80 solo con $fp.
- NFBE y NSZE llegan al menu principal a 30 FPS. Avisan "NO VALID CONTROLLER PAKS" porque va puesto el Rumble Pak (como NBIE); desmarcandolo en el menu guardan en Controller Pak (sin probar).
- Regresion de 25 ROMs: sin retrocesos; arm64 de main.cpp sin errores. El grupo "no entrega el turno" (NJFE, NMKE, NPXE, NRUE, NTIE, NWIE, NWWE) sigue igual: otra causa.

## 2026-12-14 (28) — Packs segun cada juego (regla del usuario)
- Regla: marcar solo el pack que admite el juego; guardar la partida es la prioridad; Expansion Pak en todos los que lo admitan.
- pak_table.h (964 cartuchos, por CRC1) generada de mupen64plus.ini (descargado con permiso y borrado). Bits: Controller, Rumble, sin Expansion, solo guarda en Controller Pak.
- Solo guarda en Controller Pak: Rumble desmarcado. Solo Rumble: con el puesto no se presenta la memoria del Controller Pak. Sin lista (ROM modificada): como antes.
- Con los dos presentes, NFL Blitz prueba antes la vibracion (0x8000: FE y 80) y ya no mira el Controller Pak: no pueden convivir.
- menu.cfg pasa a "pak2" para que un "pak 1 1" guardado antes no tape los nuevos valores. Superman ya no necesita caso propio.
- Regresion de 15 ROMs sin retrocesos; menu verificado en NBIE (Rumble quitado) y CZLE (los dos); arm64 sin errores.

## 2026-12-14 (29) — Cola vuelta a crear con un hilo esperando (Fighter's Destiny 2)
- NFGE repite el arranque de mandos: vuelve a crear la cola del SI (0x800BA234) con su hilo de entrada esperando. Aqui ese hilo seguia en la cola, se llevaba el aviso y el principal no volvia (draws=0).
- Gancho nuevo n64_on_os_create_mesg_queue (exportador y libultra_sig) + gsched::orphan: quien esperaba queda fuera, como en la consola. NFGE: 0 -> logos, ~537 draws.
- Regresion sin cambios (el gancho no actua en los base). NFXE salio a 25 fps una vez por carga del PC; dos repeticiones 30.0 y sin silencios.
- El resto del grupo "0 draws" tiene otra causa: NMXE y NKJE parados en el logo N64 Sports; NHLE/NHL99/NRVE muestran ruido (Acclaim); NM8E dibuja pero mal (no por este cambio).

## 2026-12-14 (30) — tlbwi en el interprete (South Park: Chef's Luv Shack)
- Los juegos de Acclaim ejecutan casi todo en el interprete (codigo en 0x00100000 por TLB) y el interprete ignoraba tlbwi: su osMapTLB no hacia nada y saltaban a memoria sin mapear (0x003008A4).
- Ahora el interprete guarda Index/EntryLo/PageMask/Wired/EntryHi y ejecuta tlbwi, tlbwr y tlbp (n64_tlb_write / n64_tlb_probe en main.cpp).
- NCYE: 0 -> pantallas de arranque a ~45 fps. NQCE manda ~990 draws pero se ve negro (pendiente). NQBE y NQ9E siguen sin dibujar (NQBE: jalr con v0=0 en 0x0011B60C); NRVE igual.
- Regresion 24 ROMs sin retrocesos (Rush 2 y Shadowgate bajaron una pasada por carga del PC y al repetir volvieron). arm64 sin errores.

## 2026-12-14 (31) — Fallos de TLB para el paginador del juego (NFL Quarterback Club 2001) y espera del SI (Armorines)
- NQCE proyecta sus archivos RNC en 0x008xxxxx y los carga bajo demanda: su hilo paginador espera OS_EVENT_FAULT. Aqui las lecturas sin mapear daban 0 (pantalla negra). Ahora una carga sin mapear del interprete, en un juego que escribe la TLB desde el interprete, deja __osFaultedThread, causa y badvaddr, manda el evento 12 y detiene el hilo (n64_tlb_fault en main.cpp).
- Tras Start seguia negro: el hilo de audio (MP3 interpretado) no dejaba CPU por las busquedas lineales de TLB. Cache de pagina de codigo en mips_interp.cpp: de ~9 a 45-59 M instr/s. NQCE llega a la demo a 60 FPS (el cesped sale negro, pendiente).
- Al ir mas rapido, Armorines (NARE) se quedaba negro tras el texto legal: ~100 accesos al SI y al cartucho con el candado de mandos tomado acaban en 2 ms, sin que entre un retrazo en el que el hilo de mandos vuelva a leer; el principal hace osRecvMesg de la cola del SI sin lectura pendiente. Si un hilo que usa el SI por registros espera esa cola vacia 8 retrazos sin ningun acceso, se entrega el aviso (g_siDmaTick en main.cpp).
- Regresion de 19 ROMs sin retrocesos (NQ8E salio en otro menu a media transicion; al repetir, 30 FPS y bien). arm64 de main.cpp y mips_interp.cpp sin errores.

## 2026-12-14 (32) — Superficie opaca tratada como translucida (cesped de NFL Quarterback Club 2001)
- rdpState ponia mezcla con solo ver FORCE_BL. En G_RM_OPA_SURF (color de entrada en P y en M) el N64 saca ese color sea cual sea el alfa; el cesped va asi con alfa = PRIM_LOD_FRAC = 0 y desaparecia. Ahora ese modo es opaco, salvo con alfa de ruido (G_AC_DITHER), que sigue mezclando.
- Arregla tambien Paper Mario (NMQE): en el titulo solo se veia el telon.
- Regresion de 48 ROMs sin retrocesos (los cinco que salian distintos se repitieron: falta de foco o momento de las teclas; NMIE comprobado hasta elegir mision). arm64 de rcp_hle.cpp sin errores.

## 2026-12-14 (33) — Enlazador en ejecucion de Rare (Jet Force Gemini y Mickey's Speedway USA)
- Las llamadas a modulos sin cargar van a una funcion (0x80054530 en NJFE) que calcula `$ra - 8` para buscar en su tabla que modulo cargar. El codigo recompilado no rellena $ra: no encontraba nada, la llamada se perdia y el juego acababa girando en una animacion sin datos (punteros nulos).
- El exportador detecta esas funciones (findCallerReaders: `addiu $rt, $ra, -0x8`) y escribe ctx->r31 antes de cada llamada. Solo cambia el codigo de esos dos juegos.
- NJFE: 0 draws -> ~1000; NMLE: 0 -> ~1400. Los dos usan el microcodigo grafico propio de Rare (el de Diddy Kong Racing), que el dibujante lee como Fast3D: faltan las 3D (pendiente).
- El juego reescribe en RDRAM 56 `jal` hacia los modulos (los cubre la funcion anterior) y 4 `li` que solo guardan quien pide memoria.
- Regresion de los 4 base sin retrocesos.

## 2026-12-14 (34) — Diddy Kong Racing, Jet Force Gemini y Mickey's Speedway USA en 3D
- Microcodigo grafico de Rare (F3DDKR / F3DJFG) en rcp_hle.cpp. No trae nombre: se reconoce por la CRC32 de sus primeros 4 KB (0x6E6FC893 / 0x8D91244F = DKR, 0xBDE9D1FB = JFG y Mickey). Matrices por ranura (G_DMA_MTX), vertices de 10 bytes, triangulos de 16 bytes con sus propias coordenadas de textura, listas por longitud (G_DMA_DL) y carteles. Sin hacer: G_DMA_TEX_OFFSET (alguna textura animada puede quedar quieta).
- DKR no respondia al mando: osContGetReadData no se reconocia porque lee __osMaxControllers con desplazamiento negativo (`lbu $t7, -0x2CAF`) y la firma pedia `0x`. Con start_read_data sustituido y get_read_data no, no llegaba ningun boton.
- DKR no dibujaba los personajes (ni su pila de matrices tenia punteros): la funcion que la inicializa (0x800660E0, un static_) se sustituia por un cuerpo vacio. classifyStatic la daba por rutina de hardware porque lee PI_STATUS y el cartucho por 0xB0000000 (comprobacion antipiracy). Ahora esa lectura cuenta como emulada y va al interprete. Tambien: lwc1/swc1/ldc1/sdc1 con $f26/$f27 ya no cuentan como $k0/$k1. La regla vale para cualquier juego: puede arreglar otros.
- Herramienta: build/tmp/trabajo/fotos_pm.ps1 manda las teclas con PostMessage a la ventana del juego; funciona aunque el usuario tenga el foco en otra cosa.
- Regresion: 4 base + los 3 de Rare bien (NFXE 27,6 FPS con audio cortado solo mientras se recompilaba el estudio a la vez; a solas 30 FPS y 0 silencio). arm64 de rcp_hle.cpp sin errores.

## 2026-12-14 (35) — Alcance de la regla de static_ vaciados y repaso de los 44 sin arrancar
- Repaso de los 44 juegos que no arrancaban con el codigo de (34): ninguno mejora (NTIE y NWIE pasan de ruido a negro con 1-3 draws: ahora ejecutan 2 funciones mas; siguen atascados en el hilo que no entrega el turno). Siguen pendientes los mismos grupos: lucha libre de Acclaim/AKI, arranque en 0x80000400 (NIJE, NNAE), solo audio sin graficos, sp=0, pantalla negra con draws, NQ9E/NQBE y NXGE.
- La regla corregida de classifyStatic solo cambia el resultado donde el exportador dejaba una funcion vacia: de 207 juegos que funcionan, 14 la cambian de verdad (NDYE, NJFE, NBIE, NCCE, NCLE, NCWE, NFFE, NLRE, NMVE, NRSE, NRTE, NSUE, NV3E, NW8E). Los 12 distintos de Rare, probados: sin retrocesos (mismas pantallas y FPS; NMVE 591 -> 650 draws).
- Herramientas (en build/tmp/trabajo): afectados.py (que destinos de jal cambian de clase; la CIC 6103/6106 carga 1 o 2 MiB por debajo de la entrada de la cabecera) y stubs.py (exporta sin compilar, ~8 s por juego, y mira missing_stubs.c).
- Pendiente de limpieza por el usuario: build/Release/win_projects/_q6 y win_out/_q6 (una proteccion impidio borrarlas).

## 2026-12-14 (36) — pause_self no vuelve nunca (grupo lucha libre: NTIE, NWIE)
- Causa del "el hilo no entrega el turno" de NTIE/NWIE: pause_self (el `j self` del juego) volvia tras dormir 16 ms y el codigo caia en lo que sigue en memoria. En esos juegos lo que sigue al bucle ocioso (0x800FF038) es el cuerpo del hilo principal (0x800FF040): el hilo ocioso repetia el arranque del audio, alSynAddPlayer anadia el mismo cliente dos veces (node->next = head == node) y la lista de jugadores quedaba ciclica; el hilo de audio giraba para siempre. Diagnostico: escritura vigilada en la RDRAM de la copia _q8 + historial de funciones por hilo.
- Arreglo (main.cpp, generico): pause_self es ahora un bucle infinito de pausas, como en la consola. Nota: casi todos los juegos tienen pause_self (52 de los 55 primeros exportados), casi siempre en bucles ociosos.
- Anadido (sin efecto propio aqui): gancho n64_on_os_set_int_mask para osSetIntMask (exportador, libultra_sig.h, mips_interp.cpp, recomp.h): OS_IM_NONE desactiva la cesion de turno del hilo.
- Estado: NTIE y NWIE corren a 30 fps con ~1266 draws pero negros: cada cuadro es la misma lista (2 tris, 1 rect, zclr). Hilo del juego en bucle por cuadro con setjmp/longjmp interpretados (0x80120DB4/D20/DFC, codigo sin recompilar): hipotesis sin verificar = corrutinas con setjmp/longjmp, que no funcionan entre marcos recompilados. NWWE: 0 draws; su hilo de juego (pri 80, cola 0x80169818) espera un mensaje que nadie envia.
- Herramientas (build/tmp/trabajo): pausa.py (exporta sin compilar y cuenta pause_self), dis.py (desensamblador MIPS minimo; la RDRAM volcada es little-endian por palabra), dbglist.py. Pendiente de limpieza: win_projects/_q8, _q9 y win_out/_q8, _q9; el usuario borra _q6.

## 2026-12-15 (37) — Lucha libre de Acclaim: por que NTIE/NWIE siguen negros (sin arreglo todavia)
- WWF Attitude (NTIE), ECW Hardcore Revolution (NWIE) y WWF War Zone (NWWE) comparten motor. NTIE/NWIE: el hilo 1 hace su arranque (descomprime con el huffman de 0x80043xxx y precalcula senos) y luego va a ~33 llamadas por cuadro (0x800FF294 = funcion de cuadro, estado 2). La lista de dibujo de cada cuadro solo trae limpiar Z y color a negro (dl 0x1C3530 -> 0x1C3628 -> 0x1C3540 + 0x1C35C0): el juego no tiene escena porque sus procesos nunca se ejecutan.
- Causa probable: el juego usa procesos propios con setjmp/longjmp y cambio de pila, cargados con el resto del codigo en la seccion .ovl_2000000 y sin traducir (stubs static_1_80120D20 = guarda $sp en una variable, 80120D34 = lo carga, 80120D50 = cambio de proceso completo: guarda $ra/$sp en la estructura apuntada por un puntero global, llama a 80120DB4 (guarda $s0-$s7, $gp, $fp, $f20-$f30) y salta a 80120DFC (longjmp: carga todo y `jr ra`)). Solo se llega a interpretar 5 entradas (crear procesos) y nunca mas: no se vuelve a cambiar de proceso.
- Ya existe soporte para esto en el exportador para Hudson (findGuestSetjmp / n64_coro.h / guest_coro.cpp en Windows), pero solo mira las funciones recompiladas. Probado: leer de la ROM los destinos static_N_ y detectar longjmp funciona (static_1_80120DFC se reconoce, ra en 0x6C), pero el setjmp aqui es el envoltorio 80120D50 (que ademas hace el longjmp), no encaja con N64_SETJMP_POINT. Se descarto el intento (src/AndroidExporter.cpp revertido). Haria falta modelar 80120D50 como "guardar + cambiar de fibra" (parecido a n64_switch_*, pero la pila de cada proceso va en la estructura apuntada por el puntero global 0x8014xxxx-0x6FDC+... y el siguiente lo elige 0x8003C46C).
- NWWE es otro caso: no dibuja nada, su hilo de juego (pri 80, cola 0x80169818) espera un mensaje que nadie envia; sin diagnosticar.
- Herramientas: build/tmp/trabajo/disrom.py (desensambla de recomp_rom.z64 de una carpeta _q8; 0x2000000 + (vram - 0x8003c3d0) para esta ROM). Los volcados de RDRAM del runtime son little-endian por palabra.


### (38) 2026-12-15 - Lucha libre de Acclaim: cambio de proceso modelado con fibras (WWF Attitude y ECW Hardcore Revolution ya juegan)
- Resultado: NTIE (WWF Attitude) y NWIE (ECW Hardcore Revolution) pasan de pantalla negra a logos, menu y titulo (~30 fps, audio sin silencio). NWWE (WWF War Zone) sigue sin dibujar (draws=0, pantalla de ruido); se trata aparte.
- Causa: el motor de Acclaim cambia de proceso con tres rutinas propias (`static_1_80120D50` = guarda $ra/$sp en la estructura del proceso actual, llama a la que guarda $s0-$s7/$gp/$fp/$f20-$f30, elige el siguiente con 0x8003C46C y salta a `static_1_80120DFC` = longjmp). El recompilador no las traduce y el interprete las seguia dentro de la misma pila del host: los procesos nunca llegaban a ejecutarse.
- Modelo (generico, por forma del codigo, sin GameID): el exportador (`findStaticTaskSwitch`, src/AndroidExporter.cpp) lee de la ROM los destinos `static_N_XXXXXXXX` o `func_xxxxxxxx_cN` sin cuerpo y reconoce (a) un longjmp: hoja que carga $s0-$s7, $sp y $ra de la estructura de $a0 y acaba en `jr ra`, y (b) un cambio: guarda $ra y $sp en una estructura (`sw $ra`/`sw $sp`), y termina en `j longjmp` (tambien con `j` intermedios). El cambio se emite como `n64_task_switch(rdram, ctx, entrada, longjmp, fn, offsetRa)` y el longjmp como `n64_longjmp(...)` + `n64_longjmp_tail(...)` en missing_stubs.c (solo si hay pareja; si no, nada cambia).
- Runtime (guest_coro.cpp / mips_interp.cpp / n64_coro.h, solo Windows para las fibras; en Android los stubs son no-ops equivalentes al comportamiento anterior): `n64_task_switch` ejecuta la rutina en el interprete hasta justo antes del salto al longjmp (`n64_interp_run_to`, anota la base del `sw $ra`), marca la estructura como punto setjmp (token en el campo $ra, `setjmp` del host en esa fibra) y salta con `n64_longjmp`, que crea la fibra del proceso nuevo o reanuda la de uno ya parado. Al volver se deja $ra con la direccion real (un llamador interpretado sigue en $ra: sin eso el proceso moria al reanudarse). `n64_longjmp_tail`/`n64_interp_restore`: cuando el longjmp del juego esta sin traducir y se usa para restaurar registros, el interprete corre hasta su `jr ra` sin seguirlo (antes ejecutaba el proceso entero anidado dentro de la restauracion).
- `fiberMain`: si la funcion del proceso vuelve a la direccion de su propia entrada ($ra = entrada, como la deja el motor), se relanza en vez de aparcar la fibra.
- Nota: `func_80120d50_c1` era un stub vacio (devolvia 0) porque N64Recomp lo declara con nombre `_c1` pero sin cuerpo; por eso la deteccion tambien mira los `func_xxxxxxxx_cN` no definidos.
- Comprobado: NTIE/NWIE (capturas de logos, menu y titulo), regresion NSME 30.1 fps, NGEE 58.8, NFXE 30.0, NKTE 29.9, NBFE 30.0, NALE 59.8 con imagen correcta y audio igual que antes. arm64: guest_coro.cpp y mips_interp.cpp sin errores de sintaxis.
- Pendiente: NWWE (WWF War Zone). Herramientas de esta sesion en build/tmp/trabajo (no versionadas): disrom.py, verfn_q8.py, filas.py, qk.py, y muestrear_hilos.py con /MAP+/DEBUG en la copia _dbg (muestrear la pila del hilo que gira dio func_8003c46c_c1: el selector de tareas girando con todas bloqueadas).


### (39) 2026-12-15 - WWF War Zone (NWWE) arranca: longjmp del motor de Acclaim recompilado + cambio interpretado
- Resultado: NWWE pasa de ruido (draws=0, el hilo principal "finalizo") a logo, titulo, menu de modos y modo demo con luchadores en 3D (~30 fps, audio sin silencio). Con esto el grupo de lucha libre de Acclaim (NTIE, NWIE, NWWE) queda completo.
- Causa: mismo motor que (38) con otras direcciones. Aqui el longjmp (`func_8010989c_c1`) SI lo recompila N64Recomp, asi que volvia como una funcion normal y la rutina de arranque (`8003C4C0`: crea el primer proceso y salta a el con ese longjmp) devolvia el control al hilo principal, que terminaba. El cambio de proceso (`func_801097f0_c1`) es un stub interpretado.
- Arreglo (exportador, src/AndroidExporter.cpp): `findStaticTaskSwitch` ya no recibe la lista de funciones definidas; la saca de los propios `funcs_*.c` (`RECOMP_FUNC void nombre(`). Reconoce el longjmp tambien cuando esta recompilado (se guarda en `recompiled`) y el cambio solo entre las funciones sin cuerpo. Si hay un cambio, los longjmp recompilados reciben la entrada `if (n64_longjmp(...)) return;` por el mismo camino que ya usaban los de Hudson (mapa `longjmps`), y el cambio va por `n64_task_switch` en missing_stubs.c. El resultado se calcula una vez antes de adaptar el codigo y otra al generar los stubs (son funciones distintas). Sin cambios de runtime.
- Comprobado (probar_windows --rehacer, 12 juegos): NTIE, NWIE, NWWE con imagen y audio; NSME 30.0 fps, NGEE 58.8/59.0, NFXE 30.0, NKTE 30.0, mas DKR, FIFA 64, NFL Blitz, F-Zero X con imagen correcta y los mismos fps que antes.
- Siguiente grupo pendiente (lista de (38)): arranque en 0x80000400 sin recompilar (NIJE, NNAE, NEGE, N2ME), solo audio (NAYE, NKIE, NM4E, NNCE, NWQE, NP3E, NYPE, NZOE), sp=0 sin graficos (NBDE, NFUE, NKJE, NMXE, NNBE, NNME, NRVE, NH9E, NHLE, NSCE), negras o raras con draws (NLGE, NOFE, NRKE, NWME, NWPE, NCOE, NTHE, NFQE, NSDE, NKGE, NR6E, NGXE), NQ9E/NQBE, NXGE, NRUE, NMKE, NFHE, NWKX.


## (40) 15-dic-2026 - Juegos que arrancan fuera del codigo recompilado: Extreme-G y Madden 2002 ya juegan; Indiana Jones y Battle for Naboo avanzan pero no dibujan
- **Extreme-G (NEGE)**: el arranque copia el programa comprimido arriba, lo descomprime sobre `0x8004B8A0` y salta alli. El recompilador solo ve los bytes comprimidos de la ROM, clasifico esa direccion como "rutina de hardware" (datos que parecian COP0) y su stub `static_0_8004B8A0` salia vacio: el arranque volvia sin hacer nada. Ahora, si una estatica de la zona de arranque parece de hardware, el stub llama a `n64_interp_call_if_changed(rdram, ctx, vram, palabraDeLaROM)` (mips_interp.cpp): si lo que hay en memoria ya no es lo del cartucho (y no es 0), lo interpreta; si no, sigue siendo la rutina sin efecto. NEGE: menus, 30 FPS, audio.
- **Madden NFL 2002 (N2ME)**: la entrada descomprimida es `0x80000468` y esas dos palabras son `nop` (el codigo empieza en `0x80000470`): `looksLikeCode` rechazaba `insn == 0`. Ahora salta hasta 3 `nop` antes de decidir. N2ME: titulo y menu, pero solo ~15 FPS (casi todo el codigo del juego se interpreta; el audio queda corto: entrada 8389/s) -> pendiente optimizar.
- **Indiana Jones (NIJE) y Battle for Naboo (NNAE)** (motor de Factor 5): el arranque mapea con la TLB `0x40000000` -> RAM 0 (paginas de 4 MiB) y salta a `0x4000044C`; todo el juego corre en direcciones virtuales `0x4xxxxxxx` (solo se interpreta). Arreglado de forma generica lo que fallaba con esas direcciones: (1) rutina propia del juego que escribe una entrada de la TLB (mtc0 PageMask/EntryHi + tlbwi) -> `writesTlbEntry` en el exportador la interpreta (antes quedaba como stub vacio); (2) main.cpp: `tlbRam()` traduce a KSEG0 las colas (`osRecvMesg/osSendMesg/osJamMesg`, `osSetEventMesg`, `osViSetEvent`), la tabla de mensajes de cada cola, el puntero de salida de `osRecvMesg`, los argumentos de `osPiStartDma` y los hilos (`osStartThread/osSetThreadPri/osStopThread/osDestroyThread`); (3) `runOsThreadEntry`: la pila TLB (`0x400544E8`) ya no se sustituye por la pila de reserva `0x807EF000` (todos los hilos compartian pila y se pisaban). Resultado en NIJE: arrancan todos los hilos, el gestor de video y el audio (tareas RSP de audio, 22 kHz), 60 retrazos/s; **aun no dibuja** (sp solo audio, draws=0): el juego no pasa de su carga. Tambien en NNAE se ve el mismo atasco (el hilo de prioridad 32 reintenta enviar a una cola llena cada ~125 ms). La barra marron/verde que se ve es la pantalla de arranque del port, no del juego. **Pendiente**: averiguar que espera el cargador (hilos tid=1/2 en `0x80005140/0x80004388`, codigo no recompilado en la zona baja) y mapear a las funciones recompiladas el codigo `0x4xxxxxxx` (ahora todo interpretado).
- Quest 2 / GoldenEye (revision pedida por el usuario): `com.n64recomp.ngee.quest` instalado el 14-dic; al lanzarlo por adb (cabezal dormido) arranca el runtime, la sesion OpenXR llega a FOCUSED y el juego corre ~3 s, pero el log muestra `LOOKUP sin funcion: 0x70F0AE00 (tid=3)` justo tras leer la EEPROM y `THREAD 5 CHECK` queda en `draws=4` (en la tablet con el APK del 1-dic no aparece y GoldenEye avanza); con las gafas sin ponerse, el sistema lo pasa a segundo plano. Un dialogo Guardian de las gafas bloquea nuevos lanzamientos hasta que alguien lo cierre con ellas puestas.
- Pruebas: regresion en Windows NSME 29.9 FPS, NGEE 58.8/59.0, NFXE 30.0, NKTE 30.0, NTIE 29.9 y NEGE 30.0 (imagenes correctas); sintaxis arm64 de main.cpp y mips_interp.cpp sin errores.


## (41) 15-dic-2026 - GoldenEye en Meta Quest 2: el APK del 14-dic fallaba, el compilado con la plantilla actual funciona
- Estado encontrado: `com.n64recomp.ngee.quest` (compilado por el Studio el 14-dic a las 20:48, plantilla anterior a (38)-(40)): el runtime arranca y la sesion OpenXR llega a FOCUSED, pero el log tiene `LOOKUP sin funcion: 0x70F0AE00 (tid=3)` justo tras leer la EEPROM y `THREAD 5 CHECK` queda en `draws=4` sin avanzar. En la tablet, el APK de Android del 1-dic y el nuevo funcionan.
- Prueba: APK Android actual de GoldenEye (`compilar_catalogo.py --solo "GoldenEye 007 (U)" --rehacer`, 86 s) instalado en la tablet <serie-tablet>: 60 FPS estables, sin LOOKUP. APK Quest actual (CLI `--destino quest` + `gradle assembleDebug`, PowerShell: `cmd /c` no encuentra gradlew desde bash) instalado en el Quest <serie-quest>: 59.5-60.1 FPS de juego, 71.8 de pantalla, `draws` creciendo, sin LOOKUP. El Quest queda con la version nueva instalada.
- Como probar en el Quest sin llevarlo puesto: `adb -s <serie> shell am broadcast -a com.oculus.vrpowermanager.prox_close` + `input keyevent KEYCODE_WAKEUP` antes de `am start`; al terminar `am broadcast -a com.oculus.vrpowermanager.automation_disable` y `prox_open`. Si aparece un dialogo Guardian, bloquea los lanzamientos hasta que alguien con las gafas puestas lo cierre. Con el cabezal dormido la app pasa a segundo plano ("App en segundo plano") y la emulacion queda en pausa: es normal, no un fallo.
- Causa del fallo del 14-dic: no confirmada; la unica diferencia entre ambas compilaciones es la plantilla del runtime (los arreglos de colas/hilos/pilas por TLB, `osSetIntMask`, el cambio de proceso con fibras). Si el usuario lo vuelve a ver con el APK nuevo, mirar el log (`adb logcat --pid`, etiqueta `N64RecompPort`).


## (42) 15-dic-2026 - Grupo "solo audio" (NAYE, NKIE, NM4E, NNCE, NWQE, NP3E, NYPE, NZOE): diagnostico, sin arreglo todavia
- Los 8 arrancan, el audio suena (entrada 22-44 kHz, sin silencio) y no llega ninguna tarea grafica (fps_juego 0, draws 0-13). NO comparten causa; cada uno se atasca en un sitio distinto:
- **NP3E (Pokemon Stadium 2)**: dibuja el logo N64 (13 draws) y se para; todos los hilos esperan en `osRecvMesg` (HILOS: ninguno con mensajes salvo el del temporizador, pri 254, "CORRIENDO"), dma=93 fija, el muestreo de hilos solo ve esperas de Windows. Usa FlashRAM (detectado). Falta saber que mensaje espera el hilo principal (`func_80004BEC` = espera generica sobre `obj+4`, llamada desde `80001B20`).
- **NYPE (Paperboy)**: el hilo principal del juego (entry 0x8000FF88, interpretado) llama a un puntero NULL (`LOOKUP sin funcion: 0x00000000`, `func_80007D70` = destructor virtual con la tabla de metodos sin rellenar: `lw v0,0x14(v1); lw v0,0xC(v0); jalr v0`), hace `osStopThread` del hilo 2 (0x802615F8, que nadie reanuda: cola 16/16) y la entrada vuelve ("OSThread id=3 finalizo"). Solo 2 DMA (32 KiB cada una, ROM 0x1106A0 y 0x1EEF28 -> 0x801CFC90). El hilo inactivo (0x8000FF80) gira en el interprete a 45 M instr/s. Falta saber por que el juego decide desmontar (una comprobacion fallida antes de 0x80044804/0x80048D48, codigo cargado en ejecucion).
- **NAYE (Aidyn Chronicles)**: el propio juego pinta su pantalla de fallo ("CRASH - 02.02a-LOT-CHECK RELEASE / Manual Crash / Last gGlobals.text:") tras 6 DMA (la ultima de 10288 bytes en ROM 0x1FE7B80); es una parada voluntaria del juego (no hay `fault`). Las cadenas estan en ROM 0xCDB6B (vaddr 0x800CCF6B) y ninguna instruccion de la ROM las referencia (el codigo que las usa se carga en ejecucion).
- **NNCE (Nightmare Creatures)**: bucle caliente de controles: `func_8007F440` -> `80088370` (libultra PFS/SI: `__osSiRawStartDma`) a 37-75 M accesos a `0x04800004/0x04800018` por 2 min, 1 sola DMA; el hilo del juego nunca espera al retrazo, no se manda ninguna tarea grafica.
- **NZOE (Battlezone)** 1 draw, **NKIE** (ruido), **NM4E** y **NWQE** (negro/barra): leen `AI_LEN` y escriben `SP_STATUS` en bucle (hilo de audio); NZOE llega a interpretar 69 M instr/s al principio. Sin analizar mas.
- Herramientas: `scripts/muestrear_hilos.py` ya acepta la ruta del .exe (usa solo el nombre para `tasklist`) y decodifica la salida con `errors="replace"`. Metodo para saber quien llama a una funcion libultra: en la copia `_q8/prj/src/main.cpp` anadir un `LOGI` con `tl_recentFn` dentro de `n64_os_stop_thread/n64_os_start_thread/sendMesg` (nunca en las plantillas), recompilar con `cmake --build build --config Release` en `_q8/prj` y ejecutar con `fotos_pm.ps1`; `tl_recentFn` solo guarda funciones recompiladas, no las interpretadas.
- Recorrido Quest 2 durante este bloque: con el visor puesto, el log muestra `mando=0` (aim del mando derecho invalido) desde que el sistema cambia el perfil de interaccion; el menu del port esta abierto y pausa el juego (PERF juego=0.0) y el laser que ve el usuario es el del sistema. Pendiente: aceptar tambien el mando izquierdo / manos (XR_EXT_hand_interaction) para el puntero y comprobar que el boton de menu cierra el menu del port.


## (43) 15-dic-2026 - Quest 2: el puntero no funcionaba con el visor en modo manos (perfil ext/hand_interaction_ext sin enlazar)
- Sintoma del usuario con GoldenEye en el Quest 2: arranca pero "no se ve" y el laser sigue a la cabeza, no a los mandos. Log: tras `mandos: perfil de interaccion cambiado` el aim del mando derecho queda invalido (`mando=0`, origen 0,0,0) y el menu del port (que pausa el juego) se queda abierto sin poder clicar; el laser que se ve es el del sistema.
- Causa (confirmada con el APK nuevo): el visor entra en seguimiento de manos y su perfil es `/interaction_profiles/ext/hand_interaction_ext` en las dos manos; el port solo sugeria enlaces para `oculus/touch_controller`, asi que `aim/pose` no tenia fuente.
- Arreglo (templates/quest_openxr/app/src/main/cpp/quest_main.cpp): se habilitan `XR_EXT_hand_tracking` + `XR_EXT_hand_interaction` si el runtime las ofrece (`g_handInteraction`) y se sugiere ese perfil con `aim/pose` y `pinch_ext/value` (gatillo) y `grasp_ext/value` (agarre). El puntero elige mano: la derecha; la izquierda si la derecha no esta localizada o la izquierda aprieta y la derecha no (`s_pointerHand`); el clic del menu usa el gatillo de la mano que apunta. Nuevos registros: `puntero: mano X localizada/SIN localizar` (al cambiar) y el perfil de cada mano al cambiar de perfil.
- Comprobado en el Quest 2 (APK de GoldenEye compilado con `--destino quest`): `mano derecha localizada (derecha 1, izquierda 1)`, perfil ext/hand_interaction_ext en ambas manos, 59-60 FPS de juego. Falta que el usuario lo confirme con las gafas puestas.
- Limites conocidos: con las manos no hay boton de menu (el boton Menu es del mando izquierdo) ni A/B/stick: solo puntero y pellizco (Z). Para jugar hay que usar los mandos Touch.

## (44) 2026-12-15 — Quest: imagen negra y giroscopio de los mandos Touch
- **Imagen negra en el Quest (GoldenEye):** diagnosticada con una lectura de pixeles de `g_gameFbo` (`Quest: imagen del juego: brillo medio ...`, cada 360 cuadros, en `drawScreen` de `quest_main.cpp`): el FBO del juego estaba a 0 mientras el juego corria a 60 FPS. Causa: `rcp_hle_render_gl` volcaba el cuadro SIEMPRE al framebuffer 0 (ventana), no al enlazado por quien llama; en el visor la superficie es `g_gameFbo`. El bloque de volcado MSAA/escala estaba ademas duplicado. Arreglo generico: al entrar se lee `GL_FRAMEBUFFER_BINDING` (`targetFbo`, definido a mano 0x8CA6 si el GL de Windows no lo declara) y el volcado y el fallback sin FBO propio usan ese destino; en Windows/Android vale 0 como antes. Verificado en el Quest: brillo medio 4-125 (de 765) durante la intro; el usuario confirma "ya se ve". Regresion Windows OK: NSME 30, NGEE 58.8/59.0, NFXE 30, NKTE 29.9 con capturas limpias; sintaxis arm64 de rcp_hle.cpp y menu_overlay.cpp sin errores.
- **Giroscopio de los mandos Touch:** el menu mostraba "Giroscopio DualSense PS5" y no habia giroscopio en el visor (solo el apuntado por orientacion). Ahora `gyroUpdate` (quest_main.cpp) deriva la velocidad angular del mando derecho del cambio de orientacion entre cuadros y la pasa por el mismo reparto que el DualSense de Windows (modo, destino stick/botones C, eje Y invertido, zona muerta, estilo velocidad/puntero, modo horizontal). Activador: el de la pagina VR (sensor del pulgar / gatillo / desactivado), editable tambien desde la pestana Giroscopio, cuya cabecera dice "mandos Touch (mando derecho)" con `N64_QUEST`. Sensibilidad = ajuste del giroscopio x sensibilidad VR/50. La telemetria del menu (`menu_set_gyro_telemetry`) tambien se alimenta. `aimToStick` queda sin uso (`[[maybe_unused]]`). Compila y arranca en el Quest sin fallos; falta que el usuario ajuste la sensacion con los mandos puestos (escala 0,5 rad/s de partida, constantes en `gyroUpdate`).

## (45) 2026-12-15 — Quest: giroscopio mas sensible
- El usuario noto el giroscopio de los mandos Touch "muy lento o flojo": la escala rad/s -> unidades DualSense pasa de 0,5 a `kGyroScale = 1.5` (quest_main.cpp, ajustable aparte con la sensibilidad del menu) y se registra `giroscopio activo: giro X Y rad/s (mando ...)` cada ~144 cuadros mientras el giroscopio esta activo, para ajustar con datos. Compila y arranca en el Quest; pendiente la opinion del usuario.

## (46) 2026-12-15 — Menu: mapeo sin salidas accidentales (Windows, Android, Quest) y Quest sin laser
- **Causa de "al mapear B se sale del menu" (Windows, DualSense):** `g_dsPrevMenuMask` se ponia a 0 mientras el menu estaba abierto en modo captura; al terminar el mapeo con el circulo aun apretado, la siguiente lectura lo veia como pulsacion nueva y mandaba `Back` (cerraba el menu). Ahora se sigue la mascara actual durante la captura (`win_main.inc`). XInput y WinMM ya actualizaban su estado previo siempre.
- **Regla general (`menu_overlay.cpp`):** con una captura en curso (`g_captureSlot >= 0` o `g_captureGyroTrig`), `menu_key` no hace nada (B ya no cancela; se asigna) y `menu_toggle` tampoco abre/cierra. Android (`main.cpp`): con captura activa, `handleKey` asigna el boton pulsado (`padInputForKey` -> `menu_capture_pad`) y traga todo lo demas; `handleJoystick` no navega. Quest (`quest_main.cpp`): con captura activa, A/B/X/Y, gatillos, agarres, Menu y clics de stick se asignan como PAD_*; el menu no navega ni se cierra ni hace clic; puentes nuevos `n64_xr_menu_capturing/_capture_pad/_key` (`quest.h`, `main.cpp`), `n64_xr_menu_back` eliminado.
- **Quest, menu:** B ya no cierra el menu (solo el boton Menu); los sticks navegan (un paso por inclinacion, como Android) y el gatillo hace clic con el puntero. Laser desactivado (`kDrawLaser = false`; el cursor es el punto sobre la imagen). `gyroAimStyle` por defecto = 1 (puntero Wii) con `N64_QUEST`.
- Verificado: regresion Windows NSME 30, NGEE 58.8/59.0, NFXE 30, NKTE 30; sintaxis arm64 de main.cpp y menu_overlay.cpp sin errores; APK de Quest instalado y arrancando (FOCUSED). Pendiente que el usuario pruebe el mapeo en el visor/tablet.

## (47) 2026-12-15 — Paperboy (NYPE) arranca: llamadas directas a codigo que el juego cargo encima
- **Causa:** el juego carga por DMA (osPiStartDma #5: ROM 0x79AE0 -> 0x800B1700, 491 KB) un modulo de codigo sobre una zona donde la imagen del arranque (normalized.z64) tenia otro bloque de codigo. El analisis recompilo ese otro bloque; las llamadas indirectas (LOOKUP_FUNC) ya comprobaban la firma con `n64_function_matches`, pero las llamadas directas (`jal 0x800CE964`) caian en la funcion recompilada equivocada (empezaba a mitad de otra rutina: sin prologo, con epilogo que sacaba 24 bytes de pila) y desequilibraba la pila (+0x30): `800085B8` retornaba con `ra = kReturn`, el hilo principal terminaba ("OSThread id=3 finalizo"), se destruia un objeto sin inicializar (`LOOKUP sin funcion: 0x00000000` en `func_80007D70`) y el juego se quedaba solo con audio. Diagnostico con volcados en una copia `_q8` (trazado de 4096 funciones, sp tras cada llamada, objeto this/+0x48).
- **Arreglo generico:** `recomp.h` declara `n64_code_dirty[2048]` (una marca por pagina de 4 KB de RDRAM) y `N64_STALE(v)`; `main.cpp` marca las paginas de destino en las dos rutas de DMA de cartucho (`n64_os_pi_start_dma` y el DMA PI por MMIO, `markCodeDirty`); `mips_interp.cpp` aporta `n64_code_stale` (= `!n64_function_matches`); `AndroidExporter.cpp` antepone a cada `func_XXXXXXXX` `if (N64_STALE(0x..u)) { n64_interp_call(rdram, ctx, 0x..u); return; }`. Coste normal: una lectura de byte por llamada; solo si la pagina recibio un DMA se compara la firma.
- Verificado: Paperboy dibuja a 54-60 FPS (logotipo y menu "PRESS START"); regresion Windows NSME 30, NGEE 58.8/59.0, NFXE 30, NKTE 29.9, NEGE 30, N2ME 14.8, WWF Attitude 29.5, capturas limpias; sintaxis arm64 de main.cpp y mips_interp.cpp sin errores. Siguiente: ver si otros del grupo solo audio (NAYE, NKIE, NM4E, NNCE, NP3E, NWQE, NZOE) tambien eran modulos cargados encima.

## (48) 2026-12-15 — Nightmare Creatures (NNCE) arranca: el hilo de los mandos no soltaba el turno
- **Causa:** el juego tiene un hilo de mandos (prioridad 15) que en bucle hace osContStartReadData + osRecvMesg del SI + osContGetReadData sin esperar nunca a un retrazo. En la consola cada acceso al SI tarda (~0,3 ms) y en ese tiempo corren los hilos menos prioritarios; aqui el aviso del SI llega al instante, el hilo daba 5 M vueltas/s sin bloquearse y el hilo principal (prioridad 10, "listo" siempre) jamas corria: solo sonaba el audio, 0 dibujos, `dma=1`.
- **Arreglo generico (main.cpp, `n64_os_recv_mesg`):** un hilo que usa el SI y espera en la cola del evento SI cede el turno 1 ms (`gsched::sleep`) en cada espera a partir de la 24 dentro de un mismo retrazo. Los juegos normales (pocas lecturas por retrazo) no lo notan.
- Verificado: NNCE dibuja a 57 FPS (logotipo, intro "October 17, 1834", partida con Chelsea). Regresion Windows NSME 30, NGEE 59, NFXE 30, NKTE 30, Extreme-G 30, sin cambios; sintaxis arm64 de main.cpp sin errores. Aidyn, Killer Instinct Gold, Mortal Kombat 4 y Pokemon Stadium 2 siguen en 0 FPS (otra causa); Battlezone y Rally Challenge 2000 pantalla negra.

## (49) 2026-12-15 — Aidyn Chronicles (NAYE) arranca: interrupciones apagadas para siempre + avisos del SI por hilo
- **Causa 1 (la importante):** el juego (main, prioridad 1) crea y arranca su hilo del gestor de DMA (prioridad 9) y a continuacion pide por DMA la tabla de recursos. En la consola `osStartThread` cede el turno al hilo mas prioritario y este crea sus colas antes; aqui el hilo principal seguia, usaba una cola aun sin crear (msgCount 0), el DMA nunca se hacia y el contador de la tabla quedaba con basura (9) → recursos con ids fuera de tabla, `malloc` pedia 0x275A5140 bytes y el bucle de `func_80099b6c` giraba para siempre (3 dias de diagnostico siguiendo recursos; no era un fallo de recompilacion). El gancho `n64_on_os_restore_int` se aplicaba pero el `__osDisableInt` de este juego no estaba enganchado: el Status devuelto por el codigo recompilado (IE=0) llegaba como `a0=0` y `gsched::interrupts(false)` dejaba al hilo sin interrupciones de por vida; `gsched::checkpoint` no cedia el turno en `osStartThread`.
- **Arreglo generico (`main.cpp`):** `n64_on_os_restore_int` solo apaga las interrupciones si el apagado paso por `n64_on_os_disable_int` (`t_intDisabledByHook`); restaurar con IE=1 siempre las enciende. Ademas `pulseOsEventQueues` ya no inventa mensajes en colas sin crear (msgCount <= 0).
- **Causa 2 / arreglo (SI):** un trabajo del hilo 6 llama a `osSetEventMesg(SI, ...)` y deja de destino otra cola; el hilo de los mandos y el principal esperaban su aviso del SI para siempre. Ahora el evento SI se entrega a la cola que registro el hilo que accedio al SI (`t_siOwn`) y quien inicio un acceso al SI y espera en una cola que fue de SI (`g_siQueuesEver`, `t_siPending`) recibe su aviso aunque el evento vaya ahora a otra.
- Verificado: Aidyn dibuja a 59,8 FPS (logo N64, titulo, menu "New Game / Load Game / Options", pantalla "Enter Name"); regresion Windows NSME 29,9, NGEE 59, NFXE 30, NKTE 30, NNCE 57, Extreme-G 30, WWF Attitude 30; capturas limpias y audio sin caidas; sintaxis arm64 de main.cpp sin errores.

## (50) 2026-12-16 — Killer Instinct Gold (NKIE) arranca y se juega: listas del RDP enviadas por la CPU (osDpSetNextBuffer)
- **Causa:** el planificador de KI Gold antepone a cada tarea grafica una lista de comandos del RDP (borrado del framebuffer: SetCImg, SetScissor, SetOtherMode, SetFillColor, FillRect, FullSync, 0x38 bytes) enviada con `osDpSetNextBuffer` (`static_0_80003BB0`: escribe DPC_START/DPC_END) y espera el aviso de DP antes de lanzar la tarea de RSP. El exportador clasificaba esa rutina como "de hardware" (toca 0xA410) y la dejaba vacia (`n64_interp_call_if_changed` sin efecto): nunca llegaba el aviso, el estado del planificador del juego se quedaba en 5/1 y solo corrian las tareas de audio (draws=0, ruido). Hallado volcando la RDRAM en la copia `_q8` (`dump_ram.bin`, disassembler `build/tmp/trabajo/disd.py`), siguiendo los bytes de estado del planificador (0x8000D184..D188) y la cola de tareas (0x8000CF40).
- **Arreglo generico:** (1) `AndroidExporter.cpp::classifyStatic`: una rutina que solo toca los registros 0xA410 (DPC) y llama a otras ya no es "de hardware" (se interpreta); (2) `main.cpp::n64_mmio_write32`: DPC_START/DPC_END (0x04100000/04) ejecutan la lista con `rcp_hle_submit_rdp_list` y, si lleva Full Sync, lanzan el aviso de DP con retraso (`scheduleDpInterrupt`); (3) `rcp_hle.cpp::rcp_hle_submit_rdp_list`: reutiliza el interprete de tareas con la lista como display list (sin cabecera, longitud acotada por `limit`) y su contenido (el borrado) se antepone a la tarea grafica siguiente (`g_listVerts`), sin contar como tarea ni cuadro aparte.
- Verificado: KI Gold llega a logotipo, seleccion de luchador, pantalla VS y combate (Jago vs Sabrewulf/Orchid) a 46-60 FPS con audio sin silencio; regresion Windows NSME 30, NGEE 59, NFXE 30, NKTE 30, Extreme-G 30, WWF 29,5, Aidyn 60, NNCE 57, Perfect Dark 30, Banjo-Tooie 20, Zelda MQ 60, con capturas limpias; sintaxis arm64 de main.cpp y rcp_hle.cpp sin errores. Mortal Kombat 4 sigue en draws=0 (otro motivo: el hilo principal gira entre funciones tipo setjmp/longjmp en 0x80000544/0x80000570, ver siguiente bloque).

## (51) 2026-12-16 — Mortal Kombat 4 (NM4E) arranca y se juega: salida de proceso al estilo longjmp y G_CULL_BOTH
- **Causa 1 (sin graficos, draws=0):** el motor de Midway tiene una rutina "marca" (0x801D0B9C: guarda $ra/$fp/$sp en una estructura fija y llama al proceso con `jalr`) y una "salida" (0x801D0BDC, hoja: carga $sp/$fp/$ra de esa estructura y `jr $ra`) que devuelve el control a quien llamo a la marca abandonando las pilas del proceso. Recompilada, la salida volvia a su llamador (80132010, "dormir") con $sp/$ra del planificador y el proceso seguia ejecutando basura: el hilo del juego giraba (500 M llamadas en 12 s entre 80000544/80000570/80132010/8000D374/8000E1A0) sin enviar nunca una tarea grafica. Hallado con una copia `_q8` con el ultimo funcion llamada por hilo (anillo) + volcado de RDRAM + `disd.py`.
- **Arreglo generico:** `AndroidExporter.cpp::findStackEscapes` reconoce por su codigo la marca (guarda `$sp` y `$ra` con la misma base distinta de $sp y contiene `jalr`) y la salida (hoja con `lw $sp` y `lw $ra` con la misma base y `jr $ra`; solo se activa si hay las dos). Las llamadas directas a la marca se emiten como `N64_ESC_MARK(f)` (setjmp + anota $sp) y las de la salida como `N64_ESC_JUMP(f)` (si $sp cambio, `n64_esc_after` hace longjmp a la marca con ese $sp). Runtime en `n64_coro.h` / `guest_coro.cpp` (pila de marcas por hilo, fuera del `#ifdef N64_WINDOWS`, vale tambien en Android).
- **Causa 2 (solo texto, sin retratos ni fondos):** MK4 deja `G_CULL_BOTH` (0x3000) puesto al dibujar todo su 2D; `pushTri` descartaba esos triangulos. Ahora, con las dos caras marcadas, no se descarta nada (`rcp_hle.cpp`).
- Verificado: titulo, menu, seleccion de luchador, torre de seleccion, combate Liu Kang vs Kai y "ROUND 2", 58,8 FPS, audio 22 kHz sin silencio. Regresion Windows (NSME 30, NGEE 59, NFXE 30, NKTE 30, NKIE 59, Zelda MQ 60, Mario Party 3 60, Wave Race 20, Banjo-Tooie 20, NNCE 57,6, Aidyn 60, Extreme-G 30, WWF 29,6, Perfect Dark 30) con capturas correctas; sintaxis arm64 de guest_coro/main/rcp_hle sin errores.

## (52) 2026-12-16 — Pokemon Stadium 2 (NP3E): osSetTimer de libultra sin optimizar ya se engancha (avanza hasta cargar overlays; aun no es jugable)
- **Causa:** el exportador solo enganchaba `osSetTimer` con el marco de pila de IDO (-0x20, `sw $a2, 0x28($sp)`). Pokemon Stadium 2 lleva una libultra compilada sin optimizar (marco 0x38, argumentos en marco+0x10..+0x1C): su `osSetTimer` (0x80083230) iba por el codigo del juego, que arma el temporizador y espera la interrupcion de comparacion de la CPU, que no existe. El hilo del juego (id 6) esperaba para siempre un mensaje de timer (cola 0x800AA820) y solo salian 13 cuadros (logo de N64). Hallado con la copia `_q8` (`build/tmp/trabajo/dbg_ring.py`: anillo de ultimas funciones por hilo + volcado de RDRAM), `disd.py` y mirando el estado del planificador del juego (0x800CD020).
- **Arreglo generico:** `AndroidExporter.cpp`: la deteccion de `osSetTimer` acepta cualquier marco entre 0x20 y 0x60 calculando donde caen `$a2`/`$a3` (marco+8/+0xC) y la ultima carga de pila (marco+0x1C), ademas de los `sw $zero` en 0x0/0x4 del OSTimer y los `sw` a 0x18/0x1C.
- Efecto: NP3E pasa de 13 cuadros a ~500 (carga overlays en 0x806xxxxx / 0x80021xxx, que se interpretan, y dibuja texturas), pero despues el hilo de audio (pri 80) se bloquea en un `osSendMesg` a una cola sin crear (0x800F0A40, msgCount 0) enviado desde codigo interpretado, o el juego cae con una excepcion 0xC0000005 en una DLL (posible fallo del controlador al dibujar). Sigue pendiente (no jugable): ver si el interprete falla en ese overlay o si la cola la deberia haber creado otro hilo.
- Regresion Windows: NSME 30, NGEE 59, NFXE 30, NKTE 30, NKIE 59,6, NM4E 58, Zelda MQ 60, Banjo-Tooie 20, con capturas limpias.

## (53) 2026-12-21 — Diagnosticos pendientes (sin cambios de codigo): NWQE, NFUE (Conker), NZOE, NP3E
- **NZOE (Battlezone):** funciona. La intro es larga y casi negra (fundido de ~14 s); con ENTER llega al menu principal con imagen. No era un fallo.
- **NP3E (Pokemon Stadium 2):** tras el gancho de osSetTimer (52) carga overlays y dibuja, pero el hilo de audio (id 4) envia a una cola sin crear (0x800F0A40, msgCount 0, enviado desde codigo interpretado de overlay en 0x80021xxx) y se bloquea; luego excepcion 0xC0000005 en una DLL del driver grafico. Pendiente: ver si el overlay interpretado deja de crear la cola (osCreateMesgQueue) o si la memoria se pisa.
- **NWQE (Rally Challenge 2000):** 0 draws; el hilo del juego gira entre 0x80071820 y 0x8007187C: son un planificador de corrutinas propio. D=0x800717A0 guarda $s/$fp/$ra y $sp en un global (0x800719A0), toma la entrada T=tabla 0x80107360 + idx*32 (T[12]=sp guardado, T[0]=funcion o 0x80071934 = reanudar) y llama a T[0] con `jalr` tras cambiar $sp; Y=0x8007187C (ceder) guarda registros en la pila de la tarea, T[12]=$sp, T[0]=0x80071934 y salta a 0x80071820 (restaura el $sp global de D y vuelve a quien llamo a D); R=0x80071934 reanuda (carga registros desde T[12]). Ninguno de los detectores (setjmp/longjmp, StaticTaskSwitch, findStackSwitches) lo reconoce porque cambian $sp con `addu $sp,$v0,$zero`. Solucion pensada: una fibra por tarea (D la ejecuta/reanuda, Y vuelve a la fibra de D, R reanuda su fibra), igual que n64_switch_*.
- **NFUE (Conker's Bad Fur Day):** el hilo 3 muere en `jal 0x85007830` (0x80001404). El juego corre con TLB (arranque en 0x10001050 -> RAM 0x80001050); en la consola el PC es 0x10001404 y el `jal` va a 0x15007830, una region de codigo de ~2 MB (0x15000000..0x151FA130, tabla de 508 sumas de control descifrada en 0x80032B30) que se pagina bajo demanda desde la ROM por el manejador de fallos de TLB del juego. El puerto no emula excepciones de TLB. Hace falta emular el refill (o cargar esa region en una ventana propia y recompilarla). Pospuesto.

## (54) 2026-12-21 — Ken Griffey Jr.'s Slugfest (NKJE) arranca: temporizador en bloques comprimidos, DP solo con G_RDPFULLSYNC y bltzal/bgezal enlazan siempre
- **Entorno:** el usuario desinstalo Visual Studio (estaba en C:). Se instalaron las Build Tools 2022 (v17) solo en `E:\Programs\BuildTools` (instalador y cache en `E:\Programs\Installers\VSBuildTools`, script `instalar_en_E.cmd`; el SDK de Windows puede dejar algo en `C:\Program Files (x86)\Windows Kits`). El `build` del estudio se reconfiguro con `cmake -S . -B build -G "Visual Studio 17 2022" -A x64` (antes "Visual Studio 18 2026").
- **Sintoma NKJE:** 0 tareas RSP, hilos dormidos; despues de arreglar lo primero, el planificador moria con un `assert` y al final el audio ejecutaba basura.
- **1) osSetTimer en bloques comprimidos sin `mfc0 Status`** (AndroidExporter.cpp, bucle de ganchos): `isGameBlockFunction` saltaba toda la funcion `_cN` porque el bloque 1 no contiene `__osDisableInt`; ahora se aplica el gancho `n64_os_set_timer` con la firma estricta (marco 0x20, a2/a3 en 0x28/0x2C, ultimo argumento en 0x3C, campos 0x0/0x4/0x8/0xC/0x10/0x14/0x18/0x1C del OSTimer). Los temporizadores no disparaban y el hilo del juego esperaba para siempre.
- **2) Aviso DP solo si hay G_RDPFULLSYNC** (rcp_hle.cpp/.h, main.cpp): `rcp_hle_task_full_sync()` es verdadero si la lista tenia 0xE9 o no se pudo leer entera (fin limpio = ENDDL/RET sin pila). `runRspTask` ya no publica OS_EVENT_DP ni cuenta `g_dpPending` si la tarea HLE no termina con FULLSYNC (los microcodigos emulados siguen igual). En la consola una lista sin FULLSYNC no genera interrupcion DP; el planificador de NKJE (mensajes 0x29A VI, 0x29B SP, 0x29C DP, 0x29E timeout) se detenia con `assert(curRSPTask)` en 0x80075180 al llegar un DP de mas.
- **3) `bltzal`/`bgezal` (y las "likely") dejan $ra = PC+8 aunque no salten** (AndroidExporter.cpp, pasada por lineas de funcs_*.c): N64Recomp solo enlaza al llamar. NKJE usa subrutinas internas tipo RSP en CPU: `bltzal $zero, X` (nunca salta) y despues `addiu $t3,$ra,0x190` -> `jalr`. Sin el enlace el puntero era basura (0x800F7Axx, pila del hilo) y el hilo de audio por CPU (tid 6) se caia. Se inserta `ctx->r31 = (int32_t)0xPC+8;` tras el comentario de la instruccion (salvo que rs sea $ra). El interprete (mips_interp.cpp) ya lo hacia bien.
- **Resultado:** NKJE llega al menu principal ("Ken Griffey Jr.'s Slugfest", Exhibition/Season...) y a "Team Select" con audio (22 kHz -> 48 kHz) y 118 fps de tareas (2 tareas/cuadro). 
- **Regresion Windows:** NSME 30,1; NGEE 58,8; NFXE 29,9; NKTE 30,1; NKIE 59,2; NM4E 59 (una pasada marco "se cierra" y la repeticion salio bien: fue un tropiezo de foco); Banjo-Kazooie 20; Batman Beyond 60; Dark Rift 60; NKJE 118. Capturas limpias. arm64: `-fsyntax-only` de main.cpp y rcp_hle.cpp sin errores.
- **Nota:** `build/Release/win_out` esta vacia (no se borro nada fuera de `_lote`/`_q8`); las carpetas de `win_projects` siguen.
- **Pendiente:** NWQE (fibra por tarea), NFUE (TLB), NP3E (cola sin crear). Grupo sp=0 por triar: NMXE, NNBE, NNME, NRVE, NH9E, NHLE, NSCE, NBDE.

## (55) 2026-12-21 — Triaje del grupo sp=0 (sin cambios de codigo): NNME, NMXE, NNBE, NRVE
- **NNME (Namco Museum 64):** funciona. `sp=0` es normal: dibuja con listas RDP de la CPU. Menu con imagen y guardado de Controller Pak. No hace falta tocar nada.
- **NMXE (Excitebike 64):** muestra el logo "N Sports" y se queda; todo el codigo del juego (hilos en 0x80006xxx-0x8000Dxxx) corre en el interprete ("codigo sin recompilar") y el hilo 0 acaba con "instruccion no soportada en 0x80006CCC (0x00013EB9), salto desde 0x80006C88" (salto a datos). Pendiente de mirar el reparto de overlays/bloques comprimidos.
- **NNBE (Kobe Bryant's NBA Courtside):** pantalla de ruido (el VI muestra memoria sin dibujar), 0 tareas RSP. El analisis saca 239 secciones (bloque comprimido c1 = 0x80000400, c2 = 0x80048370 con solo 236 funciones, mas ~230 trampolines de 8 bytes en 0x8003F360..0x8006A060); libultra (0x800704E0, 0x8006E4xx...) no esta recompilado y corre en el interprete con firmas ("Libultra por firma"). El hilo 3 queda esperando en la cola del SI (0x800E5198, osSetEventMesg(5)) tras llamar a su osContInit interpretado (0x80069E90 -> 0x800711B0 osRecvMesg): el gancho de mando del exportador no lo reconoce (otro marco de pila). Pista: reconocer osContInit/osContStartReadData por firma de runtime (libultra_sig.h), como se hizo con osSetTimer.
- **NRVE (Re-Volt):** ruido; el codigo arranca en 0x80104CEC y varios hilos usan ids 97/98 (colas en 0x8007xxxx); "Interprete: salto fuera de la memoria en 0x00201300" y "direccion sin codigo en 0x00106064": parece cargar codigo/overlays a direcciones sin 0x80000000 (0x00201288, 0x00105478). Pendiente.
- Sin tocar: NH9E, NHLE, NSCE, NBDE (el hilo 0x04F9D8 espera en una cola falsa 0x5A4B8).

## (56) 21-dic-2026 — Funciones `_cN` sin simbolo ya no se vacian: NNBE pasa de la inicializacion
- **Causa raiz (NNBE, Kobe NBA Courtside):** el hilo 3 terminaba en `error(1)` (`func_80003d60_c1`: `break` + `j self`) porque la busqueda de "crowdsfx.all" (0x8007D5C4) encontraba la tabla de ficheros vacia. La tabla se construye en 0x8007D250 (carga de la tabla desde ROM 0xDF9C0 por PI DMA) y usa el `malloc` del juego `func_8007bfd8_c2`. Ese `malloc` estaba como stub vacio (`ctx->r2 = 0`) en `missing_stubs.c`: el nombre `func_XXXXXXXX_cN` (copia en bloque comprimido, 15-17 caracteres) no cumplia `fname.size() == 13` de la rama que manda al interprete las funciones sin entrada en `symbols.toml`.
- **Arreglo (`src/AndroidExporter.cpp`, `stubBody`):** si el nombre es `func_XXXXXXXX_cN` y no tiene firma en el mapa de simbolos, el stub llama a `n64_interp_call(rdram, ctx, 0xXXXXXXXX)` (el bloque ya esta descomprimido en RDRAM cuando se llama). Generico, sin GameID.
- **Resultado NNBE:** ahora hace 52 DMA (antes 1), inicializa libultra/hilos (scheduler estandar `osScMain` en 0x80071568, hilo de juego 3 en 0x80003F38, descompresor LZ en RAM 0x800DE914 con lector de bits 0x800DEA64), audio abierto, pero sigue **sin tareas graficas** (sp=0, draws=0, ruido en pantalla): el hilo 3 da una vuelta por cuadro (22k instrucciones, espera el mensaje de retrace en 0x8011DAD0) y recorre siempre 8007B3A8..8007A9EC -> 800DE5EC -> 800773C0 sin llegar a enviar nada al cmdQ del scheduler (0x8011D8C8). Pendiente: ver que estado espera ese bucle (0x800DE5EC es codigo cargado en RAM).
- **Regresion Windows (imagen y audio limpios):** NSME 29.9, NGEE 58.8, NFXE 30.0, NKTE 29.9, NKJE 60.2, NM4E 58.4. NMXE y NRVE siguen en ruido/0 fps (sin cambios).
- Trucos de diagnostico usados: en el proyecto temporal, `fprintf(stderr, "PIDMA ...")` en el manejador de PI_WR_LEN y trazas de `n64_trace_func` por hilo (`tl_threadId`) con puerta de tiempo; leer palabras de RDRAM como `*(uint32_t*)(g_rdram + (a & 0x7FFFFF))`.

## (57) 21-dic-2026 — NNBE (Kobe NBA Courtside): diagnostico tras el arreglo de (56)
- Estado: el juego ya carga ficheros (tabla de 22 ficheros .BIG/.GID en RAM 0x8015D610, 52 DMA) y el motor entra en su bucle por cuadro, pero sigue **sin dibujar** (sp=0, draws=0, ruido por memoria sin pintar).
- Estructura del bucle (hilo 3, entry 0x80003F38): `80030150` (actualizacion del cuadro: audio 80032220, 80030820, 8005A928 reproductor de video inactivo, 80076830, lista de objetos de 36 bytes en 0x800CA158) -> `8007B4E4` (mezclador de audio por CPU en codigo de RAM 0x800DE5EC..0x800DE7E8, usa ld/sd) -> `8007B8C0` osRecvMesg en la cola 0x8011DAD0 (mensaje de retrace del planificador `osScMain` 0x80071568, hilo 4). ~22k instrucciones por cuadro. El planificador hace `osRecvMesg(NOBLOCK)` en su cmdQ (0x8011D8C8) cada retrace y siempre vacia: nadie manda tareas graficas.
- Tabla de objetos 0x800CA158 (entradas de 36 bytes: [0]=puntero a indice de recurso, +16 resultado de `8007EB50(manager 0x8016DA30, indice)`, +20/+24 = puntero/estado activo): tras la inicializacion (0x8003005C) todas las entradas tienen +16 = 0 y +20 = 0 (inactivas), asi que la rutina por cuadro (0x80030208) no procesa ninguna. Los `fopen` por nombre (0x8007D654, comparador 0x800309CC) devuelven handles validos; los `8007EB50` posteriores (a0=0x80300000, a1=0x82/0x212/...) tambien abren bien. Falta averiguar quien debia poner +20 (activar pantalla inicial / logo) y por que no ocurre (probable espera de entrada, de un temporizador o de un mensaje de hilo no creado).
- Instrumentacion util (proyecto temporal): `fprintf(stderr,...)` en `n64_trace_func` filtrando `tl_threadId`, trazas de PCs concretos en el bucle del interprete (`mips_interp.cpp`, leyendo `r[]`) y volcados de palabras de RDRAM por rangos; todo se pierde al regenerar `_q8`.
- Temporales limpiados (`_q8`, disn2/disn3, ram.bin).

## (58) 21-dic-2026 — NNBE (Kobe NBA Courtside) arranca: huella de IPL3 del 6103 y gestor de video del juego
Dos causas encadenadas (las dos genericas, sin GameID):
1. **Huella del IPL3 (CIC 6103):** el juego suma tres pruebas de la maquina (`0x80028F90` ROM en 0xB0000574/578, `0x80039160` palabra 0 de IMEM == 0x17D7, `0x8005E420` palabra 0 de DMEM == 0xFFFFFFFF) y guarda `suma` en 0x8011D650; su reloj de juego avanza `suma/3` por retrazo (`0x8011D3F4`), asi que con suma 1 la pantalla de logos nunca se actualizaba (sp=0, draws=0, ruido). El puerto solo ponia DMEM=unos/IMEM=0x17D8 para el 6106. Ahora tambien para el 6103 (`main.cpp`, junto a las marcas del IPL3): DMEM a 0xFFFFFFFF y IMEM[0]=0x17D7.
2. **Cambio de framebuffer del gestor de video (`__osViSwapContext`):** con libultra reconocida por firma (interprete) y sin `n64_guest_scheduler`, el VBlank iba directo a la cola de `osViSetEvent` (la del planificador del juego) y el hilo gestor de video (`viMgrMain`, 0x800721F8) recibia mensajes vacios: nunca llamaba a `__osViSwapContext`, `__osViCurr` no cambiaba (buffer 0x80000000, estado 0x20 negro) y el planificador del juego (osScMain) no mandaba la 3a tarea grafica (contador de cuadros en vuelo 0x800B4240 = 2 sin mensajes de fin). Arreglo: nueva bandera `n64_libultra_by_sig` (mips_interp.cpp, se pone al reconocer cualquier funcion de libultra por firma) y en el bucle de VBlank (`main.cpp`) se avisa a la cola de `osSetEventMesg(OS_EVENT_VI)` cuando `gsched::active() || n64_libultra_by_sig`.
- **Resultado:** NNBE muestra Nintendo, Left Field Productions, aviso legal de la NBA, con audio; ~10 fps (casi todo corre en el interprete: 8-10 M instr/s) y 300 tareas graficas en 50 s. Falta ver el menu principal y rendimiento.
- **Regresion Windows (imagen/audio limpios):** NSME 30.0, NGEE 58.8/58.4, NFXE 30.0, NKTE 30.1, NKIE 59.0, NM4E 59.0, NKJE 60.2, Bug's Life 60.0, Banjo-Kazooie 19.9; NMXE y NRVE siguen sin imagen. arm64: sintaxis OK (main.cpp, mips_interp.cpp).
- Pistas de diagnostico: volcar `__osViCurr/__osViNext` (0x800CF970/74 en este juego) y mirar la palabra de estado (u16) y el buffer; `SEND`/`SPST` con fprintf en `sendMesg` y SP_STATUS para ver que tareas pasan por el planificador del juego.

## (59) 21-dic-2026 — NNBE: diagnostico tras la pantalla legal de la NBA (sin cambios de codigo)
- Tras (58) NNBE llega a la pantalla legal y se queda ahi (draws=301 fijos, el contador de juego 0x8011D3F4 se para en ~627). El hilo principal (tid 3, entry 0x80003F38) no se bloquea: gira en un bucle de un **overlay interpretado** (decodificador de bits en RAM 0x800DE5EC..0x800DECB4, `getbits` en 0x800DEA64) que llama sin parar a la bomba `0x80030820` (cola de peticiones E/S 0x8007E0B0, ocho ranuras de 76 bytes en 0x8013B9E0, todas en estado 0), `strcasecmp`, `fseek(0x8007D7B0)`/`fread(0x8007D804)` de un fichero en 0x8013B970 y `malloc(640)`/`free` (0x8007BFD8/0x8007EB50). Lee 4 bytes ("BM": cabecera de bitmap) y reintenta: mas de 1,3 millones de `fseek` en 45 s a offsets que cambian poco (p. ej. 1684270 -> 1686797). La cola de mensajes del hilo (0x8011DAD0) no se desborda: llega un VBlank (tipo 1) por retrazo.
- Hallazgo del analizador: con el arranque emulado (`addBootSnapshotSections`) el bloque c2 acaba en 0x80065730 aunque el codigo sigue hasta 0x800A5574: el resto (libultra y bibliotecas del juego, 0x80067F60..) coincide con la ROM (copia de IPL3) y no se ejecuto durante el arranque emulado, asi que queda como `unchanged`/descartado y se interpreta (151 stubs `n64_interp_call`, ~6 M instr/s). Un ensayo (aceptar los tramos adyacentes sin hueco al ultimo tramo `changed` y no clasificarlos como `fromRom`) fusiona c1+c2 en un solo bloque de 0xA5330 bytes y deja solo 19 funciones interpretadas, pero NNBE se queda igual en el mismo bucle; se descarto (sin regresion completa de los juegos con arranque emulado) y no esta en el commit.
- Pendiente: averiguar por que el overlay reintenta la misma lectura (¿fin de fichero? ¿instruccion mal interpretada en el decodificador?). Pistas: instrumentar `func_8007d804_c1`/`func_8007d7b0_c1` en el proyecto temporal e imprimir `MEM_W(a0,0)`; volcar RDRAM con `g_rdram[(a&0x7FFFFF)^3]` para desensamblar el overlay.

## (60) 21-dic-2026 — NMXE (Excitebike 64): diagnostico del salto a datos en 0x80006CCC (sin cambios de codigo)
- El juego se recoge del arranque emulado (`.text` = ROM entera sin codigo reconocible + bloque `.ovl_1000000` de 0x102E20 bytes en RDRAM 0x80000400). Pasa por varios modulos que se cargan sobre las mismas direcciones: el cargador de 0x802F0000 (interpretado) copia el modulo con `sw` (visto: 0x80006CCC = 0x3463FFFF a las pc 0x802F0024), el modulo crea sus hilos (id 1 entry 0x800004A8, id 3 0x800010D0, id 0 0x800090C0; despues otro id 0 entry 0x800063C0) y mas tarde un tercero (id 1 entry 0x80073440, id 3 entry 0x8000D240).
- Fallo: un hilo del modulo anterior (tid 0, entry 0x800063C0) sigue ejecutando su constructor de listas graficas (0x80006C70.., funciones 0x8000A600 / 0x8005A2C8 / 0x800C27D8, compiladas de la instantanea) con el puntero de lista en 0x80006000 (primer `sw` a +0x6000 capturado con proteccion de pagina + VEH en el proyecto temporal), o sea, escribe listas de comandos encima de su propio codigo: 0x80006CCC pasa a 0x00013EB9 y el interprete aborta con "instruccion no soportada en 0x80006CCC". No hay DMA nuevas (dma=0/1) durante todo el proceso.
- Lectura: el modulo posterior reutiliza 0x80006000 como bufer y los hilos del modulo viejo no estan muertos (en la consola el nuevo modulo reinicia libultra y esos hilos desaparecen; aqui siguen como hilos nativos y se despiertan, p. ej. por los avisos de `pulseOsEventQueues`). Ideas: al detectar `osCreateThread` con un id ya vivo y otra estructura OSThread (o `osInitialize`/`osCreateThread` desde codigo recien copiado por el cargador), destruir/parar los hilos anteriores (`gsched::destroy`) y no entregar avisos a sus colas.
- Tambien: `N64_STALE` solo compara 8 palabras de la funcion; un modulo posterior con el mismo prologo pasaria por codigo nativo viejo. Pendiente de probar la hipotesis de "hilos viejos vivos".

## (61) 21-dic-2026 — NHL Breakaway 98/99 (NHLE, NH9E): arrancan y suenan; borrado de BSS con `addu` en el entry
- Causa: el `entry.s` de estos juegos (EA) calcula el fin de la BSS con `addu $t1,$t0,$t1` (inicio + longitud) antes del bucle `sltu`/`sw zero`. El reconocimiento de main.cpp (variante EA) solo seguia `lui`/`addiu`/`ori`, asi que `t1` quedaba desconocido y no se borraba nada: la RDRAM conservaba la copia cruda de la ROM en la BSS, el anillo de liberaciones diferidas (0x80082F2C / 0x8008CCB8, indices distintos) liberaba punteros basura y el juego imprimia "MEM: freeMem Failed - Addr Not Allocated" y ejecutaba `break` en bucle (`do_break 0x8001C854`).
- Arreglo (template `main.cpp`, bloque de entry.s): el escaneo de las primeras 16 instrucciones tambien propaga `addu rd,rs,rt` con rs y rt conocidos. NH9E: "BSS borrada como entry.s (EA): 0x80062E40 + 0x76A00 bytes".
- Resultado: NH9E y NHLE salen del `break`, hacen DMA, corren las tareas de audio (sp>400, audio sin silencios largos) y leen el mando; **siguen sin imagen**: ninguna tarea grafica (draws=0, solo audio tipo 2) y la pantalla muestra ruido (framebuffer sin escribir). Hilo principal en bucle de `osRecvMesg` sin bloqueo (0x80024A60 sobre la cola 0x8008F648). Pendiente: por que no se lanza la primera tarea grafica (¿cola del planificador/VI 0x800644B0, evento 3 COUNTER y 7 VI en la misma cola?).
- Regresion Windows (imagen/audio limpios): NSME 30.1, NGEE 58.8/58.4, NFXE 30.0, NKTE 30.0, NKJE (Slugfest) menus visibles, NM4E 59.0. arm64: sintaxis de main.cpp OK.

## (62) 21-dic-2026 — NH9E: pistas para la falta de imagen tras (61) (sin cambios de codigo)
- Sin planificador por prioridad (`n64_guest_scheduler` ausente): hilos libres. Eventos: VI(7) y COUNTER(3) -> cola 0x800644B0 (nadie bloqueado en ella: el aviso de retrazo se acumula sin consumidor), SP(4)+DP(9) -> 0x800D11D8 (hilo tid 6 bloqueado), PI(8) -> 0x80065A70, PRENMI(14) -> 0x80069FC0, SI(5) -> 0x800D6240, AI(6) -> 0x80090128. Hilo principal (id 5, entry 0x80009A00) bloqueado en 0x800D11F0 (justo detras de la cola SP: otra OSMesgQueue de 24 bytes), tid 8 (entry 0x80027098) en 0x800D12A0.
- La maquina de estados 0x80059660 se queda en 0x10 (la rama 16 de 0x80026844 consulta 0x8003D980 sobre 0x800D3898); no llega ninguna tarea grafica (tipo 1), solo audio (tipo 2): sp crece, draws=0. Siguiente paso sugerido: averiguar quien envia a 0x800D11F0 / 0x800D12A0 (probablemente el aviso de retrazo reenviado por el hilo que debia consumir 0x800644B0) y comprobar con `N64_LOG=1` que `osViSetEvent`/`osSetEventMesg(VI)` llegan a quien espera.

## (63) 21-dic-2026 — NHL Breakaway 98 (NHLE) llega a menus: cambio de tarea del motor de EA, division por cero y planificador
- Causa 1 (corrutinas): el motor de EA cambia de tarea con una rutina propia (0x800551F0: guarda $ra/$sp en la estructura de la tarea, llama a otras y salta a su longjmp 0x800552AC, que carga s0-s7/sp/ra/a0-a3). El longjmp es una funcion normal recompilada y el cambio es un destino sin traducir (`static_0_800551F0`), asi que `findStaticTaskSwitch` no los emparejaba (solo miraba nombres sin cuerpo) y el hilo de arranque (tid 4) terminaba nada mas lanzar la primera tarea ("OSThread finalizo"): sin tareas de carga, solo audio. Arreglo (AndroidExporter.cpp): `findStaticTaskSwitch(..., includeDefined)` añade las funciones normales `func_XXXXXXXX` como candidatas a longjmp SOLO si el juego no tiene ningun longjmp sin traducir (asi WWF Attitude/ECW siguen igual) y si `findGuestSetjmp` no reconocio nada; los cambios hallados por esa via (`viaDefined`) tambien se registran en `func_table.c` para que un hilo interpretado que llama al cambio pase por `n64_task_switch` (si no, el intérprete ejecutaba el cambio suelto y reiniciaba la tarea).
- Causa 2: N64Recomp emite `div`/`divu` sin guardia y la comprobacion del divisor (`bne rt,zero; break 7`) va despues; un divisor 0 cerraba el hilo del juego por la excepcion del PC (VEH -> longjmp entre fibras = 0xC0000028, intermitente). El exportador reescribe esas lineas: divisor 0 -> LO = (n<0 ? 1 : -1), HI = n (como la CPU). Vale para todos los juegos.
- Causa 3: sin planificador por prioridad los hilos corrian libres y el resultado dependia de la carrera (a veces 0 draws, a veces imagen). `osStartThread` esta en codigo sin recompilar (la sustituye el runtime por firma), asi que el flag `n64_guest_scheduler` no se ponia. Ahora el exportador clasifica por firma (`libultra_sig.h`, incluido desde src/) los destinos interpretados y activa el planificador si reconoce osStartThread y osCreateThread esta enganchado en el codigo recompilado (`createThreadHooked`). `cli.cpp` muestra tambien las lineas "planificador" / "Cambio de proceso".
- Resultado: NHLE (NHL Breakaway 98, el ID NHLE es el 98; NH9E es el '99) llega a menu principal y seleccion de equipos a 30 fps con audio. NH9E (NHL Breakaway '99) corre (30 fps, ~600 tris y 760 texturas por cuadro, F3DEX) pero la pantalla sigue negra: pendiente (probable combinador/estado de render distinto del 98).
- Regresion Windows OK: NSME 29.9, NGEE 58.8, NFXE 30.0, NKTE 30.0, NTIE (WWF Attitude) 29.9, NWIE (ECW) 29.5, CLBE/NMWE (Mario Party 1/2) 60, N8IE/N9FE/N7IE (FIFA), N9ME/NMDE/NFLE (Madden 99/2000/2001), N9BE/NNLE (NBA Live 99/2000), N9HE (NHL 99). Una prueba intermedia rompio NTIE/NWIE (pantalla legal): era por aplicar includeDefined y las entradas de tabla a juegos que ya tenian longjmp sin traducir; corregido con la condicion de arriba.
- Aprendido: el VEH de fallos del hilo (main.cpp) hace longjmp al setjmp del hilo; dentro de una fibra provoca 0xC0000028. Cualquier fallo de acceso en codigo de tarea (fibra) cierra el proceso.

## (64) 21-dic-2026 — NHL Breakaway '99 (NH9E) sale de la pantalla negra: guLookAtF se tomaba por rutina de hardware
- Sintoma: NH9E corria (30 fps, ~600 triangulos y ~700 texturas por cuadro) pero la pantalla seguia negra. Las texturas (CI8 en tiras de 64x17) decodificaban bien y el viewport era correcto; los vertices salian con w negativo porque la proyeccion se multiplicaba por si misma.
- Traza: el juego carga en la lista grafica la proyeccion (guPerspective, 0x803FDB20) y despues `G_MTX PROJECTION|MUL` con la matriz de vista (guLookAt, 0x803FDB60). Esa segunda era una copia de la proyeccion: guLookAt llama a guLookAtF (0x80039E00) y esta no calculaba nada, de modo que guMtxF2L convertia el resto de matriz que habia en la pila (la de guPerspective).
- Causa: `classifyStatic` (AndroidExporter.cpp) trata `lui rt, 0xBFxx` como acceso a perifericos (PIF/cartucho). guLookAtF contiene `lui $at,0xBFF0; mtc1 $at,$f9` (mitad alta del double -1.0): se clasificaba como "rutina de hardware" y su stub `static_0_80039E00` era `n64_interp_call_if_changed` (no hace nada si el codigo no ha cambiado). Arreglo: un `lui` 0xBF00-0xBFFF seguido de `mtc1` del mismo registro es una constante de coma flotante y no cuenta como hardware; guLookAtF pasa al interprete.
- Resultado: NH9E llega a logos EA, menu principal y seleccion de equipos a 30 fps con audio. Regresion Windows OK (14 juegos): NSME 29.9, NGEE 58.8, NFXE 30.0, NKTE 29.9, NHLE 30.0, NH9E 29.9, N9HE 39.6, NTIE 29.7, NWIE 29.5, CLBE/NMWE 60, N8IE 60, NBCE (Blast Corps) 50.6, N9ME (Madden 99) 13.2 fps con silencio (igual que antes de este cambio; pendiente).
- Aprendido: con el planificador por prioridad cualquier retraso en el hilo del juego (por ejemplo un `fprintf` en la ruta de escritura de memoria) puede detener el arranque de NH9E: para ver quien escribe una direccion, mas fiable etiquetar con la ultima funcion entrada (`g_lastFuncCall`) que capturar pilas. `ctx->r31` no se actualiza en las llamadas recompiladas (`jal` no escribe $ra), asi que no sirve de dato de procedencia.

## (65) 21-dic-2026 — Madden 99/2000/2001 a 30 fps sin silencios: bucles de espera con escrituras ceden el turno
- Sintoma: Madden 99 (N9ME) 13 fps con casi todo el audio en silencio; Madden 2000/2001 igual (13-15 fps). El log mostraba "Planificador: el hilo 0x058558 no entrega el turno" una y otra vez: el hilo principal (pri 10) tenia el turno mientras el hilo de pri 254 tenia la cola llena (5 de 5) y esperaba.
- Causa: el limitador de cuadros del juego (func 0x800092C4, etiqueta 0x80009510) gira en un bucle corto que resta el contador de retrazos al anterior, lo guarda en un short (`sh`) y lo relee: espera a que otro hilo (el de retrazo) lo cambie. `addSpinYields` solo anadia el relevo a bucles SIN escrituras, asi que ese bucle nunca cedia el turno y el aviso de preferencia solo se resolvia a los 100 ms del vigilante: ~13 fps y el audio sin alimentar.
- Arreglo: `addSpinYields` (AndroidExporter.cpp) tambien trata los bucles cortos (<= 24 instrucciones, sin llamadas) con escrituras, con `n64_spin_yield_slow()` (main.cpp, declarada en recomp.h): cede solo una de cada 256 vueltas (contador thread_local) para no encarecer los bucles de copia. Sintaxis arm64 de main.cpp comprobada.
- Resultado (regresion Windows, 18 juegos): Madden 99/2000/2001 30 fps con audio completo (antes 13-15 y silencio); NHL 99 sube de 39.6 a 60 fps; NSME 29.9, NGEE 59.0, NFXE 30.0, NKTE 29.9, NHLE 30.0, NH9E 29.9, NTIE 30.0, NWIE 29.7, CLBE/NMWE 60, N8IE 59.8, NBCE 50, NBA Live 2000 33.3. NBA Live 99 (N9BE) sigue a 0.2 fps con imagen (pendiente).
- Aprendido: el cartel "no entrega el turno" del planificador senala un hilo con un bucle de espera que no cede; se localiza con `muestrear_hilos.py` + /MAP y poniendo `g_dbgLab = 0xADDR` en cada etiqueta de la funcion sospechosa del proyecto temporal.

## (66) 21-dic-2026 — NBA Live 99 (N9BE): los 0.2 fps del arnes no son un fallo
- El arnes (`probar_windows.py`) daba fps_juego 0.2 con imagen correcta. En una prueba aislada (qk con pulsaciones) el juego carga unos 8 s (17-25 fps mientras salen los logos), llega al titulo "PRESS START" y despues al menu "GAME SETUP" a 30 fps con audio sin silencios. En el titulo sin pulsar nada deja de enviar listas graficas (draws se queda en 210 mientras siguen las tareas de audio): es una pantalla fija, no un bloqueo. Sin cambios de codigo.
- Para medir el rendimiento de este juego hay que pasar del titulo (pulsar START), igual que ocurre en otros juegos con pantalla de titulo estatica.

## (67) 21-dic-2026 — Bomberman Hero (NBDE): BSS no borrada (cuenta atras antes de los sw)
- Sintoma: arranque sin imagen (draws 0, sp 0), todos los hilos esperando. El hilo principal bloqueaba en osRecvMesg sobre la cola del temporizador de la EEPROM (0x8005A4B8) y el volcado de memoria (N64_DUMP) mostraba CODIGO ahi: la cola era basura sin osCreateMesgQueue valido.
- Causa: el entry.s de Hudson es `lui t0; addiu t0; ori t1,$zero,len; [addi t1,t1,-8; sw zero,0(t0); sw zero,4(t0); bne t1,zero; addi t0,t0,8]` (la cuenta atras va ANTES de los `sw zero`, y la longitud con `ori rt,$zero`). La deteccion de main.cpp (que sustituye a entry.s, no ejecutado) esperaba la cuenta atras DESPUES de los `sw` y no conocia $zero, asi que la BSS (0x8004D3F0 + 0xE6E0) no se borraba y conservaba el codigo cargado por el arranque.
- Arreglo (main.cpp, aditivo): `known[0]=true`; al ver `addi rt,rt,-8` antes de cualquier `sw zero` se guarda la cuenta (`pendingCount`/`pendingReg`) y al llegar al `bne rt,zero` se borran esos bytes desde el destino del primer `sw zero`. Log: "BSS borrada como entry.s (cuenta atras previa)". Sintaxis arm64 comprobada.
- Resultado: NBDE a 60 fps: logo con el titulo y seleccion de partida (4 NOFILE). Sin regresion completa (pauta del usuario: regresion por bloques al final); la deteccion solo actua si el juego tiene ese patron (y ahora tambien reconoce `ori rt,$zero` en los demas, que antes no borraban la BSS).
- Aprendido: `N64_DUMP=<dir>` (STATUS cada 2 s, una vez) permite ver si una "cola" esta realmente inicializada; si hay codigo, la BSS no se borro.

## (68) 21-dic-2026 — Starshot (NSCE) EN CURSO (cambios sin commitear en main.cpp, recomp.h, AndroidExporter.cpp)
- Sintoma: draws 0, sp 0, dma 0. El hilo principal (entry 0x80024B80) se queda en un bucle de espera dentro del malloc interpretado (0x80091BB0: lb 1872($gp) = indicador de ocupado; espera mensajes en la cola 0x800E6B60 que un despachador de eventos reparte al llegar SP/VI).
- Hallado: (a) el entry.s tiene DOS bucles de borrado (BSS 0x800B9520.. y sbss 0x800B9310..0x800B9520); main.cpp solo borraba el primero -> ahora sigue el escaneo (hasta 40 instrucciones, sin pasar de un salto) y borra el segundo (log "BSS borrada como entry.s (EA)" dos veces). (b) Los hilos de libultra empiezan con gp=0 (runOsThreadEntry) pero este juego usa gp en todo el codigo: se anadio `n64_creator_gp` (el gancho de osCreateThread lo rellena con ctx->r28 del creador; OsThreadInfo.gp; el hilo nuevo lo hereda). Con ambos cambios NSCE SIGUE igual (draws 0): falta ver si el gp heredado llega bien (el creador es codigo interpretado: puede que ctx->r28 sea 0 alli; en el bootproc gp = 0x800B8500 por `lui gp,0x800c; addiu gp,gp,-31488` en 0x80000458) y quien deberia liberar el indicador/enviar el mensaje.
- Pista: en la traza del interprete (temporal) el primer 0x80091BB0 entra ya con indicador != 0 y gp=0 -> la lectura se hace con gp=0 (lee 0x750(0)=memoria baja), de ahi el indicador "ocupado". Arreglar gp del hilo es la via.

## (69) 21-dic-2026 — Starshot (NSCE) arranca: $gp de entry.s y segundo bucle de BSS (cierra el (68))
- Causa real: el puerto salta entry.s y entra directo en bootproc, asi que `lui gp,0x800c; addiu gp,gp,-31488` (0x80000458) no se ejecutaba y $gp valia 0 en TODOS los hilos. Starshot compila con $gp (malloc: lb 1872($gp)): leia memoria baja, veia "ocupado" y esperaba un mensaje para siempre.
- Arreglo (main.cpp, aditivo): loadRomFromAssets busca `lui gp` + `addiu/ori gp,gp` en las primeras 64 instrucciones de entry.s y guarda `g_entryGp` (log "gp de entry.s: 0x800B8500"); cpuThreadMain lo pone en ctx.r28. Ademas, de (68): se borra el segundo bucle de BSS (sbss) y los hilos nuevos heredan el $gp del creador (`n64_creator_gp`, rellenado por el gancho de osCreateThread en AndroidExporter.cpp; declarado en recomp.h). Sintaxis arm64 de main.cpp OK.
- Resultado: NSCE 60 fps, logo de Infogrames y menu de idioma. Sin regresion multi-juego (pauta del usuario); solo actua si entry.s fija $gp.

## (70) 21-dic-2026 — Re-Volt (NRVE): la pagina de TLB del arranque se guardaba siempre en el indice 0 (EN CURSO)
- Sintoma: hilos con codigo en 0x00106xxx (TLB 0x100000 -> RAM 0) fallaban con "direccion sin codigo en 0x00106064" y "salto fuera de la memoria en 0x00201300": el juego hace despues osMapTLB(indice 0, 0x200000 ...) y borraba la pagina del arranque, que el codigo del cargador habia puesto en el indice 0 (setTlbEntry(0,...)).
- Arreglo (main.cpp, loadRomFromAssets): el mapeo del arranque se guarda en el indice con el que lo llama el propio stub (`mapper.index = regs.at(4)`: Re-Volt usa 31, South Park tambien 31). Comprobado sin regresion: NDTE 20 fps, NARE 30, NT2E 29,9 (siguen mapeando bien su indice 0 despues).
- Estado NRVE: ya no hay fallos del interprete y el audio corre (60 tareas/s), pero sigue sin graficos (draws 0, ruido de framebuffer sin escribir): el hilo principal (pri 10) queda esperando; el SI se atiende (miles de DMA del PIF). Pendiente: ver que espera el hilo principal tras 0x80082740 (cola 0x8007D42C / 0x800826xx).
- NNME (Namco Museum 64): sin graficos (sp 0), el hilo principal gira en una espera por tiempo (0x80093B60: lee dos contadores 0x800A24A0/0x800A2470 hasta que coinciden; 80017B9C espera N retrazos enviando avisos). dma sube sin parar (sondeo del SI). No resuelto.

## (71) 21-dic-2026 — Revision rapida de 25 juegos pendientes (14 s y 30 s, sin cambios de codigo)
- **Funcionan (captura verificada)**: Mortal Kombat 4 (NM4E, menus y seleccion), Killer Instinct Gold (NKIE, demos; la BSS ahora se borra por la deteccion "cuenta atras previa"), Supercross 2000 (NCOE), Toy Story 2 (NTHE, aviso de pak), Aidyn Chronicles (NAYE), Nightmare Creatures (NNCE), Paperboy (NYPE, barra de carga), Battlezone (NZOE, fundido largo).
- **Con draws pero negro/blanco/ruido**: Wipeout 64 (NWPE, 146 fps), Razor Freestyle Scooter (NFQE, negro), Shadow Man (NSDE, 9 fps, 229 M lecturas de MMIO: espera de SP_STATUS), Ken Griffey Jr. (NKGE, blanco, 9662 DMA), Rush 2049? (NRUE, ruido a 30 fps), Xena? (NXGE, ruido).
- **Sin graficos (sp/draws 0)**: Rainbow Six (NR6E), Gauntlet Legends (NGXE), NQ9E/NQBE (lecturas de memoria descontroladas, 860-930 M), MK Mythologies (NMKE), NFHE, NWKX (negro con 208 draws), Pokemon Stadium 2 (NP3E), Conker (NFUE), Excitebike 64 (NMXE), Indiana Jones (NIJE), Battle for Naboo (NNAE), Kobe (NNBE, 239 draws negro).

## (72) 21-dic-2026 — Intento de emular el refill de TLB (Shadow Man NSDE, Re-Volt NRVE, Conker): revertido
- Hallazgo: Shadow Man (y Re-Volt, mismo motor Acclaim) usan el vector de refill de TLB en 0x80000000 (`lui k0,0x11; addiu k0,0x7730; jr k0` -> manejador virtual 0x00117730); sus accesos a KUSEG sin pagina (p. ej. 0x008B6000 + bytes, 0x00800004) devuelven hoy la direccion tal cual y caen en MMIO (229 M lecturas de 0x05C58710 en NSDE, 9 fps).
- Probado: n64_tlb_refill (mips_interp.cpp: ejecuta el vector con BadVAddr/Context/EntryHi en un contexto aparte hasta `eret`, y se llama desde n64_vaddr_to_paddr y fetch). El manejador llegaba a `eret` pero sin escribir en la TLB (ni tlbwi ni tlbwr) para 0x00800004 y 0x275A773C (esta ultima es la palabra de codigo del propio vector leida como puntero: algo lee 0x80000004 como puntero), y Re-Volt empeoro (12 M lecturas de MI_INTR). Revertido por completo (git checkout de n64_mmio.h y mips_interp.cpp): sin cambios en el codigo.
- Pista para retomarlo: antes de emular la excepcion, ver quien lee 0x80000004/0x00800004 (probablemente memoria no inicializada o el tamano de RAM) y por que la lista de la que sale el puntero acaba en 0x80000000; Conker usa otra cosa (PC virtual 0x10001404 y region 0x15000000, el puerto ejecuta como 0x80001404).

## (73) 21-dic-2026 — Mortal Kombat Trilogy (NMKE): cambio de proceso en una rutina (guarda en $a1, carga de $a0); CORRECCION de la revision (71)
- ATENCION, error de herramienta: `build/tmp/trabajo/filas.py` lee `build/Release/lote_windows/<ID>-a/b/c.jpg` (capturas VIEJAS de un lote anterior), NO las de `qk.py`. Las hojas de contacto del bloque (71) estaban mal (ruido en NBDE/NRUE/NXGE, etc.). Las capturas reales de `qk.py` estan en `build/tmp/trabajo/q/<ID>.jpg` (hoja 1280x240 con los tiempos escritos); `build/tmp/trabajo/hojas.py salida.jpg ID...` las apila. Estado real tras la revision de 25 juegos (capturas de 14/30 s): FUNCIONAN con menu o titulo: Razor Freestyle Scooter (NFQE), Ken Griffey Jr. (NKGE), Re-Volt NO (barra de carga parada), NRUE (menu azul), LEGO Racers (NLGE, juego en marcha), Namco Museum 64 (NNME, menu Pac-Man), Supercross 2000, Toy Story 2, Aidyn, Nightmare Creatures, MK4, KI Gold, Bomberman Hero (NBDE: logo + seleccion de partida). MAL: Shadow Man (NSDE: texturas basura, la TLB), Wipeout 64 (NWPE negro), NXGE (negro), NWKX (blanco), NOFE/NRKE/NWME (negro), Re-Volt (NRVE: carga parada), NR6E/NGXE/NQ9E/NQBE/NMXE/NFUE/NIJE/NNAE/NNBE/NP3E/NFHE sin imagen (por revisar con q/).
- Mortal Kombat Trilogy (NMKE, motor de Midway): el hilo principal se quedaba en un `b self` (func_80013eb8+0x18C: `beq zero,zero,self` tras `lw t9,0(t8)`) porque el registro $fp valia basura tras llamar a func_800809F8. Esa rutina es el cambio de proceso del motor: guarda $ra,$sp,$fp,$gp,$s0-$s7 en la estructura de $a1, llama a 0x80080AD0/AF8 (desactivar/restaurar interrupciones) y carga los mismos de $a0 (`jr $ra` con el $ra nuevo). Recompilada, cambiaba $sp pero devolvia al llamador. El juego SI tenia setjmp (func_80080964, sin jal: reconocido) pero su longjmp (func_8008099C) llama a esas dos rutinas (jal) y `findGuestSetjmp` descartaba toda funcion con jal, asi que `longjmps` quedaba vacio y se borraba tambien el setjmp (sin soporte de corrutinas).
- Arreglo: (1) `findGuestSetjmp` (AndroidExporter.cpp) acepta funciones con `jal` (hasta 4000 bytes y acabadas en `jr $ra`) que cargan $ra y $s0-$s7 por $a0 y $sp por otra base: sin guardados por $a1 = longjmp; con guardados por $a1 de $ra,$sp,$s0-$s7 (mismo desplazamiento de $ra) = `swaps`. (2) Nuevo `n64_swap_context(rdram, ctx, entry, longjmpFn, raOffset)` (guest_coro.cpp, n64_coro.h; en Android cae al interprete): marca el proceso actual como un setjmp en la estructura de $a1 (token en $ra, escribe $sp,$fp,$gp,$s0-$s7 como la rutina) y salta al longjmp de la de $a0 por las fibras que ya existen (n64_longjmp). El exportador la inserta al entrar en la rutina (`{ n64_swap_context(...); return; }`) y anade n64_coro.h. Log del exportador: "Cambio de proceso del juego (guarda en $a1, carga de $a0)".
- Resultado: NMKE 60 fps: pantalla "IMPORTANT ... press start", y con Start sale el menu "Mortal Kombat Trilogy" (MORTAL KOMBAT / 2 ON 2 / 3 ON 3 / 8 PLAYER). Sin regresion en NMWE (Mario Party 2), NBDE, NM4E (ni setjmp ni swaps nuevos).
- Aprendido: HILOS "Sleep" = el hilo esta en `pause_self` (`b self`): `build/tmp/trabajo/pausa.py ID segundos` instrumenta `pause_self` en el proyecto temporal y da funcion+desplazamiento (el codigo recompilado mostraba solo func_XXXX+off; si el `b self` es el unico en la funcion, mirar los registros con un fprintf en el .c temporal: `build/Release/win_projects/_q8/prj/src/recomp/funcs_N.c`). `build/tmp/trabajo/wrhook.py ID s dir1,dir2` muestra quien escribe en esas direcciones fisicas (tag = ultima funcion trazada).


## (74) 21-dic-2026 - Rugrats in Paris (NRKE): cambio de proceso del juego en una hoja (guarda en $a1, carga de $a0, sin llamadas)
- Sintoma: pantalla negra a 60 FPS con 2 rectangulos por cuadro, dma=0..3, y el log repetia `Corrutina: la funcion del proceso 0x80066E50 ha vuelto` con `$ra`=0 (el motor interpretaba la direccion 0).
- Causa: `func_80028600` es el `swapcontext` del juego en una sola hoja (guarda ra,sp,fp,gp,s0-s7 en `$a1` y carga los de `$a0`, sin `jal`). `findGuestSetjmp` solo reconocia ese cambio cuando tenia llamadas (caso de Mortal Kombat Trilogy, (73)); una hoja con 10 cargas via `$a0` caia en la rama de `longjmp`: el proceso que se iba nunca se guardaba en su estructura y, al volver a ella (el proceso principal), el `ra` guardado era 0.
- Arreglo (`src/AndroidExporter.cpp`, `findGuestSetjmp`, rama sin llamadas): si ademas de las 10 cargas via `$a0` tiene 10 guardados via `$a1` con el mismo desplazamiento de `ra`, se anota en `swaps` (usa `n64_swap_context` de (73)) en lugar de `longjmps`; si no, sigue siendo un `longjmp`.
- Resultado: NRKE muestra "Nickelodeon Movies" y la pantalla de titulo de Rugrats in Paris (Press Start), 60 FPS, 964 DMA. NMKE sigue en su menu a 60 FPS.
- Herramientas temporales (solo `build/tmp/trabajo`): `dbgfn.py ID segundos` (en el proyecto `_q8` instrumenta el planificador y vuelca por hilo la ultima funcion recompilada, quien esta ejecutando y mensajes a una cola).
- Puede ayudar a otros juegos negros con `Corrutina: la funcion del proceso ... ha vuelto` en el log: revisar NWPE, NXGE, NWKX, NOFE, NWME, NP3E, NFHE.


## (75) 21-dic-2026 - Off Road Challenge (NOFE): el cambio de proceso del motor Midway/THQ sin longjmp aparte
- Sintoma: pantalla negra a 60 FPS (listas de dibujo con solo un clear, dma=178 y sin mas cargas). El bucle principal corre (estado en `0x8012C350`, lista de procesos en `0x80100104`), pero los procesos del juego nunca avanzaban.
- Causa: `func_8004D4B8` es el `swapcontext` del juego (guarda ra,sp,fp,gp,s0-s7 y f20-f30 en `$a1`, llama a dos rutinas de interrupciones y carga de `$a0`) y no hay un `longjmp` separado en el juego. (1) `findGuestSetjmp` descartaba todo cuando no habia setjmp+longjmp, swaps incluidos; (2) su limite de tamaño (4000 caracteres de C generado) dejaba fuera esta rutina (4585).
- Arreglo: (a) `src/AndroidExporter.cpp`: los swaps sobreviven sin longjmp (se restaura ejecutando el cuerpo del propio swap) y el limite sube a 9000; la llamada se emite como `if (n64_swap_context(rdram, ctx, 0xDIR, <longjmp o la propia rutina>, ra, selfSwap)) return;`. (b) `guest_coro.cpp`/`n64_coro.h`: `n64_swap_context` ahora devuelve int (1 = cambio hecho; 0 = ejecutar el cuerpo, que es lo que pasa al restaurar con `t_restoring`); con `selfSwap` pasa `$a1 = 0x80000240` (zona libre de la RDRAM) para que el cuerpo del swap no pise la estructura del proceso que se va. En arm64 la funcion devuelve 0 (cuerpo normal, como antes de (73)).
- Resultado: NOFE muestra "OFF ROAD CHALLENGE" y los menus (One Player, Just Play, Start Circuit...), 30-60 FPS; revision rapida: NMKE sigue en su menu y NRKE llega al menu "New Game / Load Game / Options". Sintaxis arm64 de guest_coro.cpp sin errores.
- Pendiente de la lista de negras: NWPE, NXGE, NWKX (blanca), NWME, NP3E, NFHE (no tienen corrutinas; otras causas).


## (76) 21-dic-2026 - NBA Hangtime (NXGE): arranque de procesos en pila nueva (`$sp=$a0; jr $a1; $a0=$a2`)
- Sintoma: pantalla negra (3 tareas graficas y nada mas), dma=1573 y `crash.txt` con `Excepcion 0xC0000028` y ultima funcion `0x80068C8C` (el longjmp del juego). El hilo del juego (tid=3) moria y ya no aparecia en HILOS (`dead`), dejando al planificador del juego sin DL nueva (flag en `0x8009A330` que solo ponia ese hilo).
- Causa: el juego (Midway) usa setjmp/longjmp (reconocidos) pero lanza cada proceso nuevo con `func_80068D0C` (3 instrucciones: `or $sp,$a0,$zero; jr $a1; or $a0,$a2,$zero`). Recompilada, el proceso nuevo corria anidado en la pila de host del que lo lanza; al hacer longjmp a otro proceso cuyo marco de host ya se habia desenrollado, Windows lanzaba 0xC0000028 (marco/pila invalidos).
- Arreglo: `findStackSpawns` (AndroidExporter.cpp) reconoce esa hoja (solo si ya hay setjmp+longjmp del juego) y la sustituye por `{ n64_spawn_stack(rdram, ctx, <longjmp del juego>); return; }`. `guest_coro.cpp`: `n64_spawn_stack` pone `$sp=$a0`, `$a0=$a2`, crea una fibra (`taskMain`) que ejecuta `$a1` y cede el turno; quien lo lanza sigue cuando algun proceso hace longjmp a su estructura (se completa con `arrive`). Version no-Windows: ejecuta `$a1` como antes. Sintaxis arm64 de guest_coro.cpp sin errores.
- Resultado: NXGE muestra el aviso de copyright, el titulo "NBA Hang Time" y "START GAME / OPTIONS". NM4E (menu MK4) y NMKE (menu Trilogy) siguen bien.
- Herramientas temporales: `build/tmp/trabajo/dbgfn.py` ampliado (ENQ de colas, HIST de funciones de un hilo, WR8 = escrituras a una direccion con hilo/funcion, DESTROY de hilos del planificador). Consejo: ante pantalla negra revisar SIEMPRE `win_out/<ID>/crash.txt`.
- Pendiente de la lista de negras: NWPE (Wipeout 64), NWKX (blanca), NWME (WCW Mayhem), NP3E (Pokemon Stadium 2), NFHE (Bass Hunter): mirar tambien su crash.txt.


## (77) 21-dic-2026 - Fallo de TLB al saltar a codigo virtual sin pagina: refill + pager del propio juego (Indiana Jones NIJE avanza); hallazgos de NWME y de los demas negros
- Hallazgo (NIJE, Factor 5; NNAE usa el mismo motor): el juego enlaza codigo virtual en 0x41000000+ y lo pagina bajo demanda con su propio refill en 0x80000000 (`lui k0,0x8000; ori k0,0x9CC; jr k0`: lee Context, tabla de paginas en 0x80000464, escribe EntryLo0/1 con `tlbwr`; si la pagina no esta cargada la entrada queda invalida) y su manejador general en 0x80000180 (`__osException` propio: causa 2/3 -> 0x80000B60, que reserva marco, trae la pagina de la ROM con DMA directo del PI y la escribe con `tlbp`+`tlbwi`). Antes el interprete decia "salto fuera de la memoria en 0x40001000 (jal 0x410006B0)", el hilo 3 moria y la carga se quedaba en la barra (dma=1).
- Arreglo (mips_interp.cpp): `Cpu::tlbRefill(vaddr)`: si se salta a una direccion KUSEG sin pagina y el vector 0x80000000 empieza con `lui k0`, pone BadVAddr(8)/Context(4)/EntryHi(10) (t_cp0, ahora `isTlbRegister` incluye 4 y 8), Cause=TLBL y ejecuta el vector hasta `eret` (nuevo `inRefill` en `run`, que acepta `Flow::Eret`); si la pagina sigue sin mapear, ejecuta igual el vector general 0x80000180. `causeNow` sustituye a la constante `kCauseSyscall` en `mfc0 Cause`. Solo se llama donde antes habia un fallo duro (jal/jr a pagina sin mapear): ningun juego que funcionaba cambia de camino.
- Arreglo (main.cpp): `g_tlbShadow[64]` anota las entradas escritas con tlbwi/tlbwr (tambien las invalidas) y `n64_tlb_probe` las busca primero. Sin ello el `tlbp` del pager no encontraba la entrada invalida del refill, `Index` valia 0 y el `tlbwi` pisaba la entrada 0 (el mapa de identidad 0x40000000 -> RAM), con lo que todo el juego se quedaba sin memoria. Las osUnmapTLB* tambien limpian el anotado.
- Resultado: NIJE pasa de barra de carga parada (35 %) a ejecutar el pager (5 fallos atendidos, 5 DMA, aparecen tareas graficas Fast3D) y se queda en pantalla BLANCA sin nuevas tareas graficas (sp con audio solo; todos los hilos esperan mensajes; el hilo principal pri 10 espera el aviso del SI que SI llega). Sin regresion visible: GoldenEye (logo), Perfect Dark (menu), Bomberman Hero (seleccion de partida). Sintaxis arm64 de mips_interp.cpp y main.cpp sin errores. NNAE (mismo motor) sigue igual: dos hilos (pri 32 y pri 10) dentro de `func_8000664C` (`osSendMesg` propio del juego, ejecutado como codigo del juego sin gancho por firma: solo se reconocieron create_thread/disable_int/restore_int/start_thread) mientras el hilo del VI (pri 254) tiene 3 avisos pendientes sin correr: pendiente de estudiar (el libultra del juego no se reconoce entero; `Planificador: el hilo ... no entrega el turno` x20).
- NWME (WCW Mayhem, EA): NO resuelto. El hilo principal (pri 60, key 0x41B00; main = trampolin 0x80037840 -> 0x800004E0, codigo descomprimido en RAM e interpretado) hace su bucle de cuadro a 55 fps (espera 18 ms con osGetCount: bucle en 0x80059820..) pero el juego nunca sale de su estado inicial (ninguna llamada nueva tras el primer cuadro; DL de 184 bytes = solo clear; dma=26 y ninguna carga de logos). No es el planificador ni el contador de tiempo. Pendiente: averiguar que estado espera el juego (posible dependencia: audio / carga de recursos / mando).
- Otros negros revisados con `crash.txt` (ninguno tiene crash): NWPE, NWKX, NP3E, NFHE, NGXE, NR6E, NQ9E, NQBE, NFUE, NSDE, NRVE sin cambios. NGXE (Gauntlet Legends): hilo con entry 0xE0002900 (TLB), mismo tipo de paginacion que NIJE pero con refill de Acclaim; NQBE/NQ9E: libultra del juego no reconocido (solo hilos/colas), tareas RSP tipo 0, "ACCESO FUERA DE MEMORIA" y AI a 48 MHz: memoria corrupta.
- Herramientas temporales nuevas en `build/tmp/trabajo/`: `addpch.py` (histograma de PC del interprete por hilo, impreso como PCH cada 3 M instrucciones), `disr.py` (desensamblador sobre `ram.bin`, volcado de la RAM que hace el parche DBGMEM de guest_sched.cpp en el 2.o HILOS). `dbgfn.py` imprime tambien POSTEV (avisos por evento), SENDFULL, NEWCALL, CALLS, TLBDUMP, HM. Recordatorio: `qk.py` vuelve a crear `_q8` y borra toda la instrumentacion del proyecto temporal.

## (78) 22-dic-2026 - Factor 5 completo en Windows: Battle for Naboo (NNAE), Indiana Jones (NIJE) y Rogue Squadron (NRSE)

- **Graficos por RSP emulado (LLE)** para microcodigos propios: `rsp_lle_run_task(..., rdp)` recoge las ordenes DPC (RDRAM o XBUS) y `rcp_hle_submit_rdp_stream` las dibuja (triangulos RDP 0x08-0x0F en `rdpTriangle`). Se activa por suma del microcodigo en `rcp_hle_needs_rsp` (`kOwn`: 23FEF05F, 6859BF8E, DA51CCDB). `N64_LLE=1` fuerza todo por LLE (depuracion).
- **Unidad vectorial del RSP** mas rapida (bucle por orden con plantilla, cargas/guardados con memcpy): Indiana Jones pasa de 24 a 30 fps.
- **Causa del mundo 3D ausente:** el exportador dejaba vacia (stub "de hardware") una rutina que solo toca el bit FR de Status y la cache (inversa de la matriz de camara). Ahora una funcion con 4 o mas operaciones de coma flotante no cuenta como hardware (`src/AndroidExporter.cpp`, `readSignatures`). El bit FR no necesita tratamiento: el codigo recompilado ya da hueco propio a los registros impares.
- **Paginacion TLB:** refill repetido sobre un par ya presente va al vector general (evita entradas duplicadas y pila desbocada); `g_rspBusy` (SP_STATUS no dice "parado" con una tarea en curso); `osCreateThread` acepta entradas paginadas.
- Comprobado: NNAE (menus 60 fps, mision 30 fps), NIJE y NRSE (menus y primer nivel), audio sin silencios; base NSME/NGEE/NFXE/NKTE con imagen y audio correctos; sintaxis arm64 correcta.
- **Pendiente:** World Driver Championship (NWOE): su microcodigo (suma 553538CC) procesa la lista por trozos y espera que la CPU le de SIG0 por SP_STATUS mientras corre; el RSP debe poder ejecutarse a la vez que la CPU.

## (79) 22-dic-2026 - World Driver Championship (NWOE) jugable en Windows: menus y carrera a 30 fps estables, audio sin silencios

- **RSP a la vez que la CPU (tarea grafica reanudable):** el microcodigo de Boss (suma 553538CC) procesa la lista por trozos y espera SIG0 de la CPU. `rsp_lle.cpp` tiene un estado propio para la tarea grafica (`rsp_lle_run_graphics`/`signal`/`waiting`), que se suelta tras 256 lecturas ociosas de SP_STATUS; `main.cpp` la reanuda cuando el juego escribe SP_STATUS. Si el microcodigo pide interrupcion a mitad de tarea se dibuja el trozo; con SIG3 el aviso es `OS_EVENT_SP_BREAK` (11), se baja la senal y la tarea sigue. El mismo microcodigo genera el audio (ADPCM).
- **Codigo que el juego reescribe en memoria:** al arrancar convierte unos `xori` de la ROM en ordenes CACHE (0x80026740, 0x800272D8, 0x800273DC, 0x8002763C). La version recompilada de la ROM corrompia el puntero del reservador de vertices y el RSP se perdia en la lista. Arreglo generico: `findCachePatches` (main.cpp) compara el 1 MiB de arranque con la ROM y, donde aparece una orden CACHE nueva, la funcion pasa al interprete (`n64_patched_code`, consultado por `n64_function_matches`, que genera `AndroidExporter.cpp`).
- **Rotulos y menus como ruido:** el tile declara 609x49 texeles con mascara de 64 filas en espejo; `resolveTexture` recortaba el alto a 26 filas. Ahora con mascara y sin clamp manda la mascara, y la clave de la cache cubre todo lo que se decodifica.
- Comprobado solo NWOE (sintaxis arm64 de main.cpp, rsp_lle.cpp y rcp_hle.cpp correcta). El barrido completo queda para el final.
- Metodo util: comparar RDRAM con la ROM en la zona de codigo delata codigo que se modifica solo; en las pruebas, la cruceta abajo es la tecla `g` (las flechas no llegan con PostMessage).

## (80) 22-dic-2026 - Re-Volt (NRVE), Gauntlet Legends (NGXE) y Shadow Man (NSDE) jugables en Windows a 60 fps, audio sin silencios

- **Fallos de TLB en lecturas de datos:** Re-Volt lee sus archivos mapeados en 0x00800000+ y sin excepcion fallaba su malloc (ruido y solo audio). Con osMapTLB y el evento 12 (OS_EVENT_FAULT) registrado, `n64_data_faults` entrega el fallo al pager del juego (`n64_tlb_data_fault` en main.cpp, `n64_mmio.h`).
- **Codigo en KSEG2:** Gauntlet enlaza el juego en 0xE0000000 -> RAM 0: hilos, interprete y ganchos aceptan >=0xC0000000; `windowAlias` cubre las capas de 0xE0800000 llamadas por 0x80800000; `n64_tlb_lookup` mira primero la ultima pagina acertada (64 ranuras era lento).
- **LoadTile mayor que la TMEM:** el rotulo de Shadow Man (160x58 RGBA32, 37 KB en un rectangulo) salia en mosaico; la carga grande se guarda entera (`g_tmem` 64 KB, `g_tmemBigAt`).
- **FPU con FR=1:** Shadow Man usa 32 registros independientes; el recompilado los emparejaba y el factor 4 del recorte del menu llegaba como 1 (menu negro con un recuadro 80x60). El exportador detecta `sdc1 $f<impar>, ...($sp)` (8 o mas), no aplica `fixOddFloatRegisters` y marca `n64_fpu_fr1` en func_table.c; main.cpp y savestate.cpp apuntan `f_odd` a f1. Los juegos FR=0 no cambian. Candidatos a volver a probar: otros de Acclaim.
- Comprobado: NRVE (carrera), NGXE (partida), NSDE (titulo, menu, partida, pausa) y NNAE (sigue bien). Sintaxis arm64 de main, mips_interp, rcp_hle y savestate correcta.

## (81) 22-dic-2026 - NFL Quarterback Club 99 (NQ9E) y 2000 (NQBE) jugables en Windows: menus, partido y pausa, audio sin silencios

- **Causa:** cargan el juego desde 0x80300000 en 0x00100000 (TLB) y todo corre en el interprete; como el exportador no engancha osStartThread, no habia planificador y los hilos corrian en paralelo: la memoria se corrompia (fallo distinto en cada arranque).
- **Arreglo:** al reconocer por firma el primer osCreateThread, `mips_interp.cpp` busca osStartThread en la RDRAM y llama a `n64_enable_guest_scheduler` (main.cpp) antes de que exista ningun hilo.
- **Afecta a todo juego con libultra reconocida por firma** (si fallara alguno de los que ya iban, mirar aqui en el barrido).

## (82) 22-dic-2026 - Excitebike 64 (NMXE) jugable en Windows: menus y carrera a 30 fps, audio sin silencios

- **Carga un segundo programa encima del primero** (copia en 0x802F0000 y `jr` a 0x80000400): los hilos viejos seguian corriendo sobre el nuevo. `mips_interp.cpp` lo detecta (`jr` no retorno a 0x80000400) y `n64_program_restart` (main.cpp) retira los hilos (`gsched::retireAll`), borra temporizadores y eventos y arranca el programa nuevo. El recompilado nativo sigue activo (sus comprobaciones de bytes bastan); descartarlo dejaba el juego parado.
- **Caida tras Start = comprobacion anticopia:** lee 0x80000284, que en la consola es una instruccion de la ultima rutina del IPL3 (CIC 6103: ROM 0x4C0..0x768 copiada a la RAM 0). Sin ella activaba un modo que usa 0x80010000 como bufer y pisaba su propio codigo. Ahora se copia esa rutina (desde 0x200, sin tocar los vectores) en los CIC 6102 y 6103.
- **Afecta a todos los juegos 6102/6103** (mirar aqui si en el barrido alguno cambia al arrancar).
- Metodo util: cuando algo pisa codigo, proteger la pagina de la RDRAM con `VirtualProtect` + manejador de excepciones y resolver la pila con el `.map` (solo en el proyecto `_q8`).

## (83) 22-dic-2026 - Pokemon Stadium 2 (NP3E) jugable en Windows: menus a 30 fps, audio sin silencios

- **Causa:** el exportador buscaba las firmas de libultra en todo el cuerpo de la funcion; una rutina de mezcla de sonido de miles de instrucciones (0x800215B4) contenia todos los textos de `osSendMesg`, se sustituia y el hilo de audio quedaba bloqueado en una cola sin crear (negro y mudo a los 15 s).
- **Arreglo:** en `AndroidExporter.cpp` los ganchos de mando, osCreateThread, osPiStartDma, osRecvMesg y osSendMesg solo se aplican a funciones de 400 instrucciones o menos.
- **Afecta a cualquier juego que se exporte de nuevo** (solo quita ganchos puestos en funciones enormes).

## (84) 22-dic-2026 - Wipeout 64 (NWPE) jugable en Windows: menus y carrera a 30 fps, audio sin silencios

- **Negro:** dibuja sus pantallas y menus con `G_SPRITE2D_BASE` (0x09) + SCALEFLIP (0xBE) + DRAW (0xBD) de F3DEX 1, que no estaban; ahora `drawSprite2D` (rcp_hle.cpp).
- **Sin mando:** la funcion empieza 3 instrucciones antes del prologo (`lui; lbu; lui; addiu sp`); el analizador cortaba en el prologo, la entrada real quedaba interpretada y leia el PIF vacio. `dropLatePrologues` (RomAnalyzer.cpp) no parte ahi. Ademas la firma de osContGetReadData ya no exige `lbu $t7`.
- **21 fps en vez de 30:** reparte cada cuadro en unas 7 tareas graficas y cada aviso DP tardaba 4 ms. Las siguientes del mismo retrazo avisan a los 0,5 ms (main.cpp `scheduleDpInterrupt`).
- **A vigilar en el barrido:** `dropLatePrologues` cambia el reparto de funciones al reexportar, y el aviso DP afecta a todo juego con varias listas por retrazo.

## (85) 22-dic-2026 - Michael Owen's WLS 2000 (NWKX) jugable en Windows: menus completos y partido a 30 fps

- **Blanco:** microcodigo ZSortp (suma `FD73A805`), no se interpretaba; va al RSP emulado (`kOwn` en rcp_hle.cpp).
- **Menus casi negros** (solo el elemento que se movia): dibuja cada pantalla entera una vez y despues solo lo que cambia. Con ese microcodigo la superficie se conserva (`g_keepSurface` activa `g_splitFrames`) y una entrega aun sin pintar se suma a la siguiente en vez de sustituirla.
- Mando: la cruceta izquierda/derecha elige equipo en el menu previo; sin eso no hay nada marcado (no es un fallo).
- **A vigilar en el barrido:** solo afecta a `FD73A805`; la suma de entregas pendientes afecta tambien a los juegos con cuadros repartidos.

## (86) 22-dic-2026 — Bass Hunter 64 (NFHE) y Bomberman 64 (NBME) jugables

- NFHE en negro: `switch_error func_8004ae34` — tabla de saltos de 18 entradas cortada a 2 porque la funcion quedaba truncada. `sizeWithJumpTables` no seguia `lui v0; addiu s7,v0,lo` (la mitad alta queda en otro registro). Añadido en RomAnalyzer.cpp. Verificado: demo, menus y eleccion de personaje, sin huecos de audio.
- NBME (regresion desde 7bd9d53, 15-dic): el juego mapea la TLB en la direccion 0 y `tlbRam` traducia tambien NULL, que en osSetThreadPri/osStopThread/osDestroyThread es "este hilo" (tocaban un hilo basura y el juego moria a los 5 DMA). Ahora `tlbRam` deja NULL como esta. Verificado: titulo, menu y eleccion de partida, sin huecos.
- Como se localizo: compilar el estudio de commits antiguos (`git archive` en build/tmp/oldstudio; `build/tmp/trabajo/bisect.sh <commit>`, borrando su carpeta build en cada paso porque las fechas de git engañan a MSBuild).
- Pasada de 24 juegos dudosos: la mayoria bien. Pendientes de esa tanda: audio en NDKE/NPDE/NRRE/NHGE, NRRE a 4 fps, NWAE en negro, NPXE parado en el aviso legal y NMKE a 0 fps en el menu.

## (87) 22-dic-2026 — Perfect Dark (NPDE) con sonido y graficos correctos

- Sin sonido a los pocos segundos: su hilo de audio (pri 20) lanza tareas al RSP el mismo, y mientras se dibujaba la tarea grafica del planificador del juego (pri 30) con el turno suelto, veia el RSP libre y anotaba la suya antes; los avisos SP llegaban cruzados. `runRspTask` ya no suelta el turno si un hilo MENOS prioritario tambien lanza tareas (`lowerThreadLaunchesRsp`). En los juegos con un solo lanzador (Zelda) no cambia nada.
- Triangulos gigantes: su microcodigo (suma 1C4F7869) usa vertices de 12 bytes (x,y,z, indice de color, s,t) y la orden 0x07 fija la tabla de colores/normales. Añadido en rcp_hle.cpp (`g_pdVtx`, `g_pdColorBase`).
- Verificado: logotipo, introduccion 3D, menu de nombre de agente; audio 30 tareas/s sin huecos; 30/60 fps. arm64 sintaxis 0 errores.

## (88) 22-dic-2026 — War Gods (NWAE) jugable: cambio de proceso en una rutina con `jr $ra`

- En negro con 3 cuadros: `func_803094d0` guarda ra/sp/s0-s7 en $a0, carga $a0 de una global y restaura de ahi. `findGuestSetjmp` la tomaba por setjmp (10 `sw`) y el proceso nunca arrancaba; el juego caia en su comprobacion de pila y quedaba en `b .`.
- Ahora un setjmp no puede cargar `$sp`, y `findStackSwitches` reconoce `raSwaps` (guarda y carga $sp y $ra, sin `jal`, `jr $ra`): usan los ganchos `n64_switch_*` y el retorno pasa por `n64_switch_leave`.
- Verificado: seleccion, VS y combate a 60 fps con audio.

## (89) 22-dic-2026 — Roadsters (NRRE) a 60 fps: bucle principal sin ningun punto de relevo

- Iba a 4 fps y el audio se ahogaba (8 tareas/s): el hilo principal (pri 107) sondea colas en `b L_80000CAC`; en el estado 2 no llama a nadie y solo lo desalojaba el vigilante a los 100 ms.
- `addSpinYields`: todo `b`/`j` incondicional que vuelve atras dentro de la misma funcion lleva `n64_spin_yield()`, haya llamadas o no. Ojo: el comentario justo antes del `goto` es el de la ranura de retardo; el salto es el anterior.
- Verificado: 60 fps, sin silencios, demo y menu con imagen correcta.

## (90) 22-dic-2026 — Dark Rift (NDKE): audio completo y 60 fps (la espera de cuadro solo para imagenes visibles)

- Faltaba audio (entrada 8133 de 11023): cada cuadro son 3 listas graficas y, al cambiar de imagen de destino (incluidas las de fuera de pantalla y la nula), `completeRspTask` retenia el aviso DP un retrazo entero por lista: el bucle del juego paraba 66 ms cada 3 vueltas.
- Ahora solo cuenta una imagen no nula junto (±16 KB) a uno de los 4 ultimos origenes del VI. Verificado: 60 bloques de audio/s sin huecos, titulo y menu de torneo.
- "PERF juego" cuenta listas graficas, no cuadros (Dark Rift marca 180 con 60 cuadros reales).
- A vigilar en el barrido: juegos cuya cadencia dependia de esta espera (Donkey Kong 64 a 30 fps).

## (91) 22-dic-2026 — WCW Mayhem (NWME) jugable: los sustitutos al interprete ya no van a la tabla de funciones

- En negro con la pantalla "Please Wait" eterna. El codigo del juego (desde 0x80037840, comprimido) se interpreta, y `missing_stubs.c` + `func_table.c` hacian que `nativeAt` tomara esos sustitutos por codigo recompilado: cada llamada anidaba otra ejecucion con `ra` centinela. El cambio de tarea de EA (`80098B70` guarda sp/ra y carga los de otra) volvia a quien lo pedia y la tarea principal no se reanudaba.
- Ahora los sustitutos cuyo cuerpo es solo `n64_interp_call` se quedan fuera de `func_table.c`.
- Verificado: titulo, menus y combate completo con audio sin huecos.
- Tambien verificado hoy sin cambios propios: Polaris SnoCross (NPXE) llega a carrera con cronometro a tiempo real y sin silencios.

## (92) 22-dic-2026 — Rainbow Six (NR6E) jugable: gancho de osSetEventMesg equivocado y tareas en dos rutinas

- Sin graficos (audio en silencio). Dos causas:
  1. `n64_on_os_set_event_mesg` (ruta GCC) tambien se ponia en una funcion que programa temporizadores (indexa de 8 en 8, dos llamadas): su "evento 4" pisaba la cola del aviso SP y el hilo grafico esperaba para siempre. Ahora la ruta GCC exige ademas que conserve el tercer argumento (`addu $sN, $a2, $zero`).
  2. La biblioteca de tareas del juego guarda el contexto en una rutina (8001D850) y lo restaura en otra (8001D904, `lw $sp` + `jr $ra`): se emparejan por los desplazamientos de `$sp`/`$ra` y se tratan como `raSwaps` (ya no cuentan como "salida de proceso").
- Verificado: menu, campaña nueva, carga y mision en 3D a 60 listas/s, audio sin huecos.
- A vigilar en el barrido: juegos con libultra de GCC (que sigan teniendo `osSetEventMesg`; si alguno queda en negro, mirar esto primero).
- Pruebas: las flechas del teclado usan `GetKeyState` y no responden a `PostMessage`; para menus usar I/K (botones C) o T/G/F/H (cruceta).

## (93) 22-dic-2026 — Rally Challenge 2000 (NWQE) jugable: tareas cooperativas propias y `cfc1` sin el bit de comparacion

- En negro: su planificador llama a cada tarea con `jalr` (800717A0), la tarea cede saltando al epilogo (80071820) y otra rutina la reanuda (80071934). `findGreenTasks` (exportador) reconoce las tres y `n64_green_run` / `n64_green_leave` (guest_coro.cpp) dan una fibra a cada tarea (solo Windows; en Android se queda como estaba).
- En carrera solo se veia el cielo (ni pista ni coche): la prueba de visibilidad combina comparaciones leyendo el registro de control de la FPU (`cfc1`), y el codigo recompilado no ponia el bit 23 (condicion). Ahora `get_cop1_cs() | (c1cs << 23)`. Es generico: otros juegos con `cfc1` pudieron tener objetos invisibles; vigilar en el barrido.
- Guarda solo en Controller Pak: `pak_table.h` 0x73A88E3D pasa de 3 a 11 (Controller Pak puesto, Rumble quitado).
- Verificado: menus, seleccion de coche y circuito, carrera a 30 sin cortes de audio.
- Metodo util: compilar `N64_STALE` para que un rango de direcciones vaya al interprete y biseccionar (variables de entorno), en la copia de pruebas.

## (94) 23-dic-2026 — Mortal Kombat Trilogy (NMKE) jugable: rutina de reinicio de proceso sin reconocer

- Sintoma: menu de modos, y al salir de el (por tiempo, 16 s) pantalla negra a 60 fps con audio. Con Start si se entra (A no selecciona).
- Causa: el juego reinicia un proceso con `80080A84` (carga solo `$gp/$fp/$sp/$ra` de la estructura y `jr $ra`). No encajaba como longjmp (no carga `$s0-$s7`) y volvia a su llamador: la escena nunca cambiaba y el menu seguia con sus objetos ya borrados.
- Arreglo (exportador, `findGuestSetjmp`): mapa aparte `restarts` (no se mezcla con `longjmps`, que se usa para emparejar los cambios de proceso por el desplazamiento de `$ra`); esa rutina lleva la entrada `n64_longjmp`, que al ver una direccion en `ra` crea una fibra nueva. Solo se aplica si el juego ya usa corrutinas.
- Verificado: menu, seleccion de personaje, torre, combate, pausa y demostracion; 60 listas/s sin cortes de audio.

## (95) 23-dic-2026 — Conker's Bad Fur Day (NFUE): ya dibuja (menu de partidas en el bar); audio pendiente

Cuatro cosas, todas genericas salvo el microcodigo:
- **Direccion virtual:** enlazado en `0x10000000` (TLB sobre la RAM) y con codigo paginado en `0x15000000`. Traducido a KSEG0, sus `jal` al codigo paginado iban a `0x85......`. Ahora un arranque TLB en `0x1xxxxxxx` se queda en virtual (BOOTPROC y entradas de hilos). Su refill lo atiende el juego con la emulacion que ya habia.
- **Rutina que prepara la cache de paginas** (`80005B04`, escribe `Context`/`Wired` y llama a `malloc`): el exportador la dejaba como funcion vacia; `writesTlbEntry` la interpreta ahora.
- **Microcodigo grafico propio** (`F3DEXBG` y, a mitad de lista, `F3DEX.NoN` con el mismo formato): ordenes `0x10-0x1F` = 4 triangulos (indices de 5 bits: `w0>>23`, `w0>>18`, `((w0>>15)&7)<<2|w1>>30`, `w0>>10`, `w0>>5`, `w0`, y seis de `w1`), normales X,Y en una tabla aparte (`G_MOVEMEM` 14) y Z en el `flag` del vertice; el color del vertice sigue siendo color.
- Pendiente: sus luces puntuales no se calculan (color del vertice tal cual) y el audio no produce tareas.

## (96) 23-dic-2026 — Conker (NFUE): audio y congelacion resueltos; jugable a 30 fps

- **Sin audio:** la rutina que arma cada cuadro de sonido (`800095A0`) lee `AI_LEN` (`0xA450`) y `classifyStatic` la tomaba por rutina de hardware: quedaba vacia. Los registros AI estan emulados: si solo toca esos y llama a otras, se interpreta (mismo criterio que VI/PI/SI/DP).
- **Congelacion al empezar partida:** proteccion anticopia del juego. Suma su codigo paginado (`151DDC20-151DE7D4`, espera `BFC924E3`) y si no cuadra borra la primera instruccion de `10003330`. La suma daba 0 porque las lecturas de datos sin pagina no iban a su paginador: pone **el mismo salto en los dos vectores** y `detectTlbDemand` lo tomaba por libultra. Ahora basta con que ejecute `tlbwr` (libultra solo usa `tlbwi`).
- Probado 180 s con partida nueva: 30 fps, 30 tareas de audio/s. Pendiente menor: sus luces puntuales no se calculan.

## (97) 23-dic-2026 — Voces MP3: se emula el microcodigo de audio; Conker suena sus voces

- `audio_hle_needs_rsp`: si una lista n_audio trae la orden MP3 (`0x07` con indice en `w0` y direccion de RAM en `w1`; el MIXER de DK64 usa dos desplazamientos < `0x1000`), desde ahi el juego va con `rsp_lle` (unos 20-40 ms de CPU por segundo). Conker pasa de casi mudo (pico < 700) a ~15000.
- Ojo: emularlo SIN soltar el turno dejaba a Conker sin audio a los ~25 s; se suelta como en cualquier tarea emulada.
- **Pendiente en Conker:** musica y efectos muestreados no arrancan: el juego no emite ni una orden ADPCM (`0x01`) en ninguna escena (tambien con el HLE de antes). No es la partida (igual con EEPROM a `FF` o a `00`). Buscar en el lado de la CPU (secuenciador / banco de sonido).
- Comprobado con voces MP3 (70 s): Perfect Dark, Banjo-Tooie y Jet Force Gemini siguen con su sonido (no llegaron a emitir MP3 en ese tramo). Donkey Kong 64 no activa el camino nuevo; en 1 de 7 pasadas (con el PC cargado) se quedo en negro a los ~15 s leyendo `MI_INTR_MASK` en bucle (`8000BC30` / `8073B26C`), no reproducido despues: intermitente a vigilar.

## 2026-12-23 - (98) Barrido completo: cinco regresiones de arranque corregidas
El barrido de las 292 ROM mostro juegos que antes funcionaban. Metodo que sirvio: `build/tmp/trabajo/bis.sh <rev> <ID>` (exporta con `src` y plantillas de una revision y deja el codigo como estaba) y biseccion.
- **Mario Party 1/2/3 y Bomberman 64 se cerraban** (`0xC0000028`): la deteccion de cambio de tarea en rutinas separadas (986e998, Rainbow Six) tambien cumplia el `setjmp`/`longjmp` de libultra. `AndroidExporter` los excluye de `stack.raSwaps`/`savers`.
- **Cruis'n World en negro:** desde 42ea3be `pause_self` no vuelve. El juego hace cinco pruebas antipirateria y, si fallan, se queda en `b self`; dos leen DMEM/IMEM (`0xA4000000`, `0xA4001000`) y el exportador las sustituia por "devuelve 0" (hardware). `classifyStatic`: una rutina que solo toca la memoria del RSP se interpreta (`beyondSpMem`).
- **F-Zero X en negro:** buscaba el lector 64DD y la lectura de `0x05000508` devolvia 0 ("hay lector"), arrancaba el controlador y esperaba al disco. `0x05000000..0x05FFFFFF` devuelve el bus abierto (mitad baja de la direccion repetida).
- **Dual Heroes sin pasar del arranque:** desde 3816f4c los avisos del SI iban a la cola que registro el hilo (`t_siOwn`), no a la ultima registrada como en la consola. Quitado; Aidyn Chronicles sigue funcionando (lo cubre la entrega en `osRecvMesg`).

## 2026-12-23 - (99) Yoshi's Story y Mortal Kombat 4 vuelven a arrancar
- **Yoshi's Story en negro:** tiene EEPROM de 16 Kbit y se declaraba de 4; desde que `pause_self` no vuelve, el fallo de la comprobacion lo deja parado. `NYS` en la lista de 16 Kbit (main.cpp).
- **Mortal Kombat 4 (barra verde, `Corrutina: no hay tarea`):** su salida de proceso guarda `$sp/$ra` y llama con `jalr`; la regla de tareas en rutinas separadas (Rainbow Six) la emparejaba y borraba la salida. La rutina que guarda no puede llevar `jalr`. Rainbow Six (NR6E) sigue bien.

## 2026-12-23 - (100) Top Gear Hyper-Bike se paraba a los 15 s
Su comprobacion (`func_80010d58` = bucle fatal) exige que `AI_STATUS` no marque la cola llena despues de recibir el aviso de audio. `FIFO_FULL` se calculaba solo por bytes pendientes; ahora, con avisos registrados, se libera al entregarlos (`g_aiSlot`).

## 2026-12-23 — (101) Shadows of the Empire: pantalla negra intermitente

- **Sintoma:** mismo exe, unas veces salia la intro y otras todo negro, dibujando exactamente lo mismo.
- **Causa:** el juego borra la pantalla en una tarea grafica y dibuja en otra. La deteccion de "cuadros repartidos" (`rcp_hle.cpp`) ignoraba las tareas de 6 vertices, asi que cada tarea se publicaba como un cuadro; segun la fase, solo se presentaba el borrado.
- **Arreglo:** el borrado de pantalla entera cuenta como la primera de las dos tareas (`wholeClear`). Verificado: intro completa, portada y menus; NSME, NGEE, NFXE, NKTE, NZLE y NWPE bien.
- **Barrido 3 (292 juegos):** muchas marcas de FPS/silencio eran carga del PC; aislados, NKTE/NZLE/NMGE/NM4E vuelven a su valor. NFFE no tenia fallo (arranca el audio al llegar al menu).
- **Pendiente:** imagenes como ruido en el menu "Please Select" de Pokemon Stadium (NPOE); NREE negro en las tomas b/c del lote.

## 2026-12-23 — (102) Resident Evil 2: el video de intro salia en negro

- **Causa:** el video lo pinta la CPU en la RDRAM (32 bits). El camino de imagen de la CPU si se activaba, pero despues `rcp_hle_render_gl` repintaba encima el ultimo cuadro del RCP (un negro de fundido).
- **Arreglo (`main.cpp`, renderFrame):** si el juego deja de enviar cuadros del RCP y cambia la imagen de un mismo framebuffer, manda la CPU (`s_cpuOwns`) y no se repinta el RCP. Una pantalla fija del RCP no cambia la RDRAM y sigue igual.
- Verificado: Angel Studios, Umbrella y la intro completa; NSME, NGEE, NFXE, NKTE, NSWE, NZLE bien.

## 2026-12-23 — (103) Pokemon Stadium: las imagenes de los menus salian como ruido

- **Causa:** el juego compone esas imagenes con rectangulos (IA8 y RGBA16) en framebuffers fuera de pantalla (anchos 128, 172 y 538) y luego las usa como textura. El motor solo dibujaba en la ventana, asi que la textura leia restos.
- **Arreglo (`rcp_hle.cpp`, `offscreenTexRect`):** en imagenes de 16 bits que no son de pantalla, los rectangulos con textura (y el relleno que los precede) se escriben tambien en la RDRAM, con su combinador y mezcla por alfa. El dibujo en GL no cambia. Marca en el registro: "RCP: imagen compuesta fuera de pantalla"; `probar_windows.py` la anota como `fuera_pantalla`.
- Verificado: "Game Pak Check" y "Please Select" completos; NSME, NGEE, NFXE, NKTE, NZLE y NREE bien.

## 2026-12-23 — (104) Vigilante 8 (los dos): fondos de los menus como ruido; barrido final

- **Causa:** el motor no decodificaba texturas YUV (formato 1); salian como si fueran RGBA16.
- **Arreglo (`rcp_hle.cpp`):** `decodeTexel` convierte U Y0 V Y1 a RGB y las filas se miden como en 32 bits (`line` cuenta una mitad), tanto al cargar (`loadTile`) como al leer.
- Verificado: arte de menus y logo visibles en NVGE; NV8E llega al juego; NSME, NGEE, NFXE y NKTE bien.
- **Pendiente (cosmetico):** rectangulos negros sobre parte del menu en NVGE y bloque de ruido tras "PRESS START" en NV8E.
- **Barrido de comprobacion (tras (103)):** los 292 ROM compilan, arrancan y dan imagen. Las variaciones de fps repetidas a solas (NG5E, N9BE, NB4E, N8ME, NFDE) son de escena; NG5E igual con la version anterior.
- Sigue pendiente: musica/efectos por muestras de Conker; DK64 en negro una vez (no repetido); silencios cortos al arrancar (NWAE unos 5 s, NTME, NBUE, NHGE, NFWE, NF2P).

## 2026-12-24 — (105) Conker: la musica y los efectos ya suenan; aclaracion sobre los silencios

- **Causa:** `n64_os_pi_start_dma` copiaba los datos y avisaba, pero no rellenaba el `OSIoMesg` (`retQueue`, `dramAddr`, `devAddr`, `size`). La cache de instrumentos de Conker (`80009CBC` / `8000A03C`) busca por `dramAddr` que carga termino: ninguna coincidia, los instrumentos quedaban pendientes y el secuenciador (`func_8001415c`) aplazaba las notas para siempre.
- **Arreglo (generico):** se anotan esos cuatro campos como hace libultra. Conker llega a 27 voces, 30 fps, silencio 0.
- Verificado: NFUE, NSME, NGEE, NFXE, NKTE, NDOE, NPDE, NBKE.
- **Metodo que sirvio:** volcar `n_syn` en `func_80019498` (cabeza de reproductores y voces) y contar los pc ejecutados del secuenciador en el interprete.
- **Silencios de NHGE/NFWE/NF2P/NBUE: no son un retroceso.** El 2-dic esos juegos no tenian ningun audio (NHGE, NFWE y NF2P ni arrancaban): "silencio 0" alli no media nada. Comprobar siempre `entrada`/`salida` antes de dar por bueno un silencio 0.
- El recuadro blanco arriba a la izquierda en Conker ya salia con `97e9559`.

## 2026-12-24 — (106) Vigilante 8 (NV8E/NVGE): la pantalla de titulo ya se ve y "PRESS START" sale limpio

- **Causa:** el juego, con pantalla de 640, compone "PRESS START" en un bufer aparte de 320 (`0x332880`) y luego lo copia a franjas. `offscreenImage()` excluia todo bufer de 320, asi que se trataba como pantalla: la copia leia basura de la RDRAM (franja de ruido) y, como la ultima primitiva de la tarea caia en ese bufer, `g_drawImage` apuntaba a el y el titulo YUV dibujado en la misma tarea (1200 rectangulos, una sola vez) no se presentaba nunca.
- **Arreglo:** `sideBuffer()` en `rcp_hle.cpp` = 16 bits, ancho 320, VI de 640 y el VI nunca lo ha mostrado (`g_shownOrigins`). Se compone solo en la RDRAM (sin dibujarlo en la pantalla).
- Verificado (imagen): NSME, NGEE, NFXE, NKTE, NBOE, NDTE, NG5E, NGBE, NM8E, NP3E, NPOE, NQ8E, NV8E, NVGE, NWKX, NDOE, NFUE, NIJE, NAIE. Sintaxis arm64 correcta.
- **Metodo que sirvio:** volcar la imagen YUV de origen y reconstruirla por macrobloques (estaba perfecta en memoria: el fallo era de presentacion), y anotar por tarea `g_drawImage`/`g_colorImg` junto con los cambios del VI.
- Los triangulos azules y el recuadro gris arriba a la izquierda de NM8E son su transicion de entrada (`sideBuffer` no se activa alli).

## 2026-12-24 — (107) Conker: quitado el recuadro blanco de la esquina; Donkey Kong 64 vigilado

- **Causa:** Conker prepara texturas en una imagen de 64 de ancho (`0x0DE080`); sus primitivas se pintaban tambien en la unica superficie, como un recuadro en la esquina.
- **Arreglo:** `scratchImage()` en `rcp_hle.cpp` (ancho <= 128, menor que la pantalla y nunca mostrada por el VI): `appendVerts` no la pinta.
- Verificado: NFUE sin recuadro; NSME, NGEE, NFXE, NKTE correctos.
- Donkey Kong 64: 5 arranques seguidos con imagen; el negro a los 12 s es una transicion de la intro.

## 2026-12-24 — (108) Barrido completo en Windows (292 ROM): resumen de fallos

- **Resultado:** 292/292 compilan, arrancan y dan "imagen"; 0 cierres, 0 `ACCESO FUERA`, 0 `LOOKUP`, 0 `glError`. La metrica "imagen" no ve rotulos en blanco ni menus rotos. Datos: `build/Release/lote_windows.jsonl` desde la linea 1292; comparar con `build/tmp/trabajo/analiza.py`.
- **Ojo, fiabilidad:** 25 ROM tienen `sin_foco` > 0 (el equipo estaba en uso: Start / A no llegaron y no pasaron de la primera pantalla). El barrido ademas compila la siguiente ROM mientras prueba la actual: fps y silencios hay que repetirlos a solas.

Grupos por firma (pendientes):
1. **Rotulos como cajas blancas:** NWRE (visto en capturas), NDNE (~17 fps), NQKE.
2. **NXOE (Cruis'n Exotica):** pantalla en blanco con texturas descolocadas.
3. **Cuelgue:** NDOE (logo de Rare y negro, fps 0, `MMIO CALIENTE 0x0430000C` en 8000BC30 / 8073B26C); intermitente, con el PC cargado.
4. **Silencio alto (sin escuchar):** NDOE 425k, NWAE 252k, NZLE 81k (ademas 17,7 fps frente a 60), NWVE 69k, NVLE 53k, NTME 34k, NW2E 30k, NBUE 28k, NFWE 24k, NRIE 23k, NHGE 20k, NF2P, NVGE, NWME, NL2E (tambien `MMIO CALIENTE`), NGVE, NBQE, NV8E, NTPE. Los de NHGE / NFWE / NF2P / NBUE ya se anotaron como silencio de arranque, no retroceso (105).
5. **Sin audio abierto:** NFFE (comprobar en el menu).
6. **fps bajos a confirmar a solas:** NNME, NREE, NVGE 0 (posible pantalla fija o video), N9BE 0,2, N9CE 11, NV8E 11,6 (antes 60, menos `draws`: mirar primero), NWLE 14,8, NTKE, NT2E, NJOE, NF2P, NNBE, NDNE (15-17), NZLE, NQBE y NRCE (~40 frente a 60), NWVE y NW2E.
7. **Otros:** N8WE avisa "No Controller Pak Found" (revisar `pak_table.h`); NBME y NW8E con capturas en negro (puede ser transicion); NKTE, fotograma encogido en el paso titulo -> demo.

## 2026-12-24 — (109) Objetivo (aclarado por el usuario)

- El programa **compila las ROM a ports nativos** para Windows, Quest y Android; no es un emulador. Cada juego debe poder jugarse como en la consola original.
- Al elegir arreglos: primero la recompilacion nativa y el runtime; no tapar fallos mandando mas codigo al interprete salvo que no haya otra opcion (y entonces anotarlo como pendiente).
- Criterio de "bueno": llega a la partida con imagen, sonido y velocidad correctos. Orden: los mas vendidos y despues todo el catalogo.

## 2026-12-24 — (110) "No Controller Pak" en World Cup 98 (N8WE) resuelto

- **Causa:** libultra deja en la PIF RAM la ultima peticion; con el mando en HLE (`osContInit` / `osContStartReadData`) nadie la escribia, y un `osContStartQuery` posterior (con `__osContLastCmd` a 0 no la reescribe) leia la PIF vacia: ningun puerto tenia Pak.
- **Arreglo (`main.cpp`):** `pifStatusRequest()` deja la peticion de estado de los 4 puertos. No pisa la PIF si el juego ha escrito ordenes y aun no las ha leido (`g_pifUnread`): en la consola lo impide el cerrojo del SI.
- Verificado: N8WE llega al partido; NSME 30, NGEE 60, NFXE 30, NKTE 30 fps sin silencios; sintaxis arm64 de `main.cpp` sin errores. N9BE ya no se "congela": era el titulo fijo y mudo, que solo avanza con Start.
- Pendiente: el camino `libultra_sig` / interprete no pone `__osMaxControllers = 4`; medir N8WE a solas (con carga bajaba a 19 fps en el partido).
- Con el PC cargado salen avisos `Planificador: el hilo X no entrega el turno` (8 en NGEE) que no se repiten a solas.

## 2026-12-24 — (111) Mario Kart 64: fotograma encogido entre el titulo y la demostracion

- **Causa:** la ventana grafica que crece es un efecto del juego, pero debe salir centrada: no se recortaban los triangulos al viewport, y pintaban fuera de el sobre el blanco.
- **Arreglo (`rcp_hle.cpp`, `clipToViewport`):** recorte al viewport ensanchado por la razon de recorte (`G_MW_CLIP`; 2 en F3DEX2, 1 en los demas). Los rectangulos no se recortan.
- Verificado: la ventana crece desde el centro; NSME 30, NGEE 60, NFXE 30, NKTE 30 y Kirby 64 (F3DEX2) 30 fps con imagen correcta; sintaxis arm64 de `rcp_hle.cpp` sin errores.

## 2026-12-24 — (112) Cajas blancas (Wave Race 64, Duke Nukem 64, Quake 64) y Cruis'n Exotica

- **NWRE, NDNE:** los rectangulos del RDP se dibujaban con SHADE = 1; en consola es 0. Un relleno translucido con G_CC_SHADE (invisible en consola) tapaba los rotulos.
- **NQKE:** escribe el texto en una tarea que no pone combinador ni othermode, y el motor los reiniciaba en cada tarea. Ahora se conservan (registros del RDP). La copia de othermode del RSP si empieza de cero en cada tarea (`rspL` / `rspH`): `G_SETOTHERMODE_L/H` cambia un campo de ella, como en la consola.
- **NXOE:** su F3DEX2 2.08 retocado (suma C6121CAA) usa `0xD5` = ejecutar N ordenes (`w0`) desde `w1` (fisica) y volver; ahi van las cargas de textura.
- Verificado: NWRE, NDNE, NQKE y NXOE (carrera) correctos; NSME, NGEE, NFXE, NKTE, NQ8E, NREE, NSWE y NZLE sin cambios; sintaxis arm64 sin errores.
- Visto igual antes y despues (pendiente): texto de la intro de Zelda emborronado en las capturas reducidas; Quake 64 en partida llena la pantalla con una pared (puede ser el autoplay pegado).

## 2026-12-24 — (113) Cierre intermitente por memoria corrupta (c0000374): NO resuelto, parche preventivo

- Volcados de NM4E, NWQE y NKTE (a los 22-25 s de proceso). No se reprodujo con cada `new` en paginas protegidas y HeapValidate cada 20 ms (NKTE, NM4E, NWQE).
- Parche preventivo (dos fallos hallados leyendo el codigo, ninguno demostrado como causa): `guest_coro.cpp` dejaba entradas `$sp` viejas en `g_tasks` (posible doble `DeleteFiber`, `forgetTask`); `dualsense_hid.cpp` podia salir con una escritura OVERLAPPED pendiente sobre su pila (`finishWrite`). DualSense sin probar con mando.
- Verificado: NSME 30, NGEE 60, NFXE 30, NKTE 30, NR6E 58 fps sin silencios.
- Para cazarlo: `build/tmp/trabajo/ag_heap/dbg/guard_new.cpp` + `mkguard.sh` (instrumentacion reutilizable).

## 2026-12-24 — (114) Bomberman 64 (NBME): pantalla negra tras el texto legal

- **Causa:** sus fundidos mezclan `entrada x alfa de niebla + memoria x (1 - eso)` (`IN*A_FOG + MEM*1MA`); el motor usaba el alfa del combinador y un rectangulo opaco tapaba titulo, demo y escenas en negro, blanco o azul.
- **Arreglo (`rcp_hle.cpp`, `fog == 3`):** en esa mezcla manda el alfa del color de niebla.
- Verificado: NBME intro, titulo, escenarios, mision y mapa a 60 fps; NSME 30, NGEE 60, NFXE 30, NKTE 30 sin silencios; arm64 sin errores.
- Sin comprobar: en el titulo de NBME el audio queda casi mudo unos 40 s (pico 10); no se sabe si la consola hace igual.

## 2026-12-24 — (115) Wayne Gretzky's 3D Hockey (NW8E): la rutina 3D no se ejecutaba

- **Causa 1 (`RomAnalyzer.cpp`):** datos de la ROM con forma de `jal` partian la funcion `800AEEA8`; cortada, no llegaba a su retorno y no se recompilaba. `joinSplitFunctions` une los trozos si un salto cruza el corte y el conjunto es una funcion completa.
- **Causa 2 (`AndroidExporter.cpp`, `classifyStatic`):** `lui 0xBF00` (orden G_TRI1) se tomaba por acceso a hardware y la funcion quedaba vacia. En `0xBF..` solo cuenta el PIF (`0xBFC0`).
- Verificado: titulo, demo, menus y partida en 3D a 60 fps; interpretadas 91 -> 45; NSME, NGEE, NFXE, NKTE y NZLE bien.
- **El cambio 1 altera la lista de funciones de 277 de 292 ROM:** pendiente el barrido completo de compilacion y arranque. Hubo 1 cierre 0xC0000005 en partida de NW8E (DLL del sistema) no repetido en 5 intentos.
- Visto en NZLE (ya antes): franja de ruido bajo el texto de la intro hacia los 30 s.

## 2026-12-24 — (116) Donkey Kong 64: cuelgue tras el logo y audio que enmudece

- **Cuelgue (`MMIO CALIENTE 0x0430000C`):** un framebuffer recien estrenado aun no habia llegado al VI, asi que no habia freno; 6-23 cuadros en ~17 ms relanzaban la musica, se llenaba la cola de 64 eventos del secuenciador y se perdia `AL_SEQP_API_EVT`.
- **Silencio:** el reloj de `osSetTimer` iba atrasado (el primer temporizador nacia vencido) y los retrazos se adelantaban al aviso del temporizador; un segundo mensaje 5 dejaba el hilo de audio esperando una tarea no lanzada.
- **Arreglo (`main.cpp`):** los framebuffers nuevos cuentan para el freno durante 30 retrazos; `advanceGameTimeLocked` antes de armar un temporizador; el retrazo espera (max. 100 ms) a los temporizadores vencidos; no se apilan retrazos sin recoger.
- Verificado: NDOE 34/34 pasadas; NSME, NGEE, NFXE, NKTE, NFUE, NZLE, N9BE, NLGE sin cambios; arm64 sin errores.
- **Aparte, ya antes del arreglo:** Dark Rift (NDKE) se para al cargar el primer combate (`lastFn=0x80040C40`, esperando al VI). Conker: el fondo del menu de pausa sale como ruido. NDOE tuvo un cierre 0xC0000005 sin el parche (no investigado).

## 2026-12-24 — (117) Resident Evil 2, Goemon's Great Adventure y Track & Field 2000: codigo en zlib sin recompilar

- **Causa:** su programa y sus modulos van en zlib sin contenedor, que `RomAnalyzer` no reconocia; corrian en el interprete (RE2 ~52 M instrucciones/s).
- **Arreglo (`RomAnalyzer.cpp`):** formato `ZLIB` (cabecera valida y Adler-32 al final). Si el bloque lleva delante el microcodigo del RSP, la seccion empieza en el primer codigo de la CPU.
- Solo 4 de 291 ROM tienen codigo en zlib (la cuarta, Castlevania LoD, genera los mismos simbolos). NREE 2261 -> 3894 funciones y 0,1 M/s; NGME ~2 M/s; N3HE ~0,3 M/s.
- Verificado: NREE, NGME, N3HE, NGEE y NSME con imagen y sonido. NGME tiene silencios cortos (pendiente de medir a solas).

## 2026-12-24 — (118) Dark Rift: se paraba al cargar el primer combate

- **Causa:** el microcodigo grafico propio de Kronos (suma `2BDCFC8A`, sin nombre) se leia como Fast3D; una tarea acababa sin `G_RDPFULLSYNC`, no llegaba el aviso DP y el juego quedaba bloqueado.
- **Arreglo (`rcp_hle.cpp`):** la suma entra en `kOwn` de `rcp_hle_needs_rsp` (RSP emulado, como Factor 5). Identifica el microcodigo, no el juego.
- Verificado: NDKE combate a 60 fps; NSME, NGEE, NFXE, NKTE igual; arm64 sin errores.
- Pendiente: traducir ese microcodigo (~300 ms de CPU por segundo en combate); franja de basura abajo en un escenario.

## 2026-12-24 — (119) Pruebas automaticas: War Gods y WCW Backstage no se colgaban

- El autoplay (`templates/windows/win_main.inc`) ponia la partida en pausa con Start: imagen quieta y sin sonido. Ademas dejaba el stick inclinado y algunos menus de pausa esperan el mando en reposo.
- Ahora suelta el stick 6 s despues de cada Start, y `N64_AUTOPLAY=<segundos>` deja de pulsar Start desde ese segundo (`=1` como antes).
- `win_main.inc` mezcla finales CRLF y LF: `git apply` lo reescribe entero; editarlo conservando cada linea.

## 2026-12-24 — (120) Fighting Force 64: el juego entero corria en el interprete

- **Causa:** su codigo empieza 87 KB dentro del MiB que copia IPL3 y no se detectaba la seccion principal (~33 M instrucciones/s interpretadas).
- **Arreglo (`RomAnalyzer.cpp`):** con CIC conocido basta un grupo de ese MiB que vote con claridad la direccion de IPL3. En los bloques RNC ya no se exige la suma de los datos comprimidos (la de lo descomprimido basta).
- Cambian su lista de funciones 9 juegos (NB3E, NCCE, NFFE, NFQE, NQ8E, NQ9E, NQBE, NSUE, NW8E). NFFE queda en 0 M/s y llega a la partida; NQ9E, NSUE, NB3E y NW8E tambien.
- **Pendiente:** NFL QB Club 2000 y 99 siguen en el interprete (programa RNC enlazado en 0x00100000 + RAM). El parche `nqbe_pendiente.diff` del agente rompia NCYE y NQ9E. World Cup 98 interpreta ~4 M/s (modulo en RAM distinto del capturado).

## 2026-12-24 — (121) WCW Backstage Assault y WCW Mayhem: codigo RefPack y cambio de tarea de EA

- **Causa:** el programa y los overlays van en RefPack de EA (no se reconocia; ~133 M/s interpretadas en NWVE). Al recompilarlos, el cambio de tarea del motor se trataba como funcion normal y su `longjmp` volvia al llamador (NWME en negro).
- **Arreglo:** `RomAnalyzer` descomprime RefPack; `AndroidExporter` sustituye tambien el cambio de tarea con cuerpo por `n64_task_switch`; `guest_coro.cpp` (rama no Windows) lo interpreta para no llamarse a si mismo.
- Verificado: NWME 54 fps y NWVE 60 en combate; NGEE, NSME, NBME, CFZE, CLBE, N8IE, N7IE, N9HE, NSXE llegan a la partida. arm64 solo sintaxis.
- NBA Live 2000 (NNLE) queda en negro tras la intro, igual que antes.

## 2026-12-24 — (122) F-Zero X: coches como siluetas del color de la niebla

- **Causa:** el microcodigo de los vehiculos (`F3DFLX.Rej`, solo en F-Zero X) usa `G_TEXTURE_GEN` para dar el alfa del vertice desde una tabla de 256 bytes cargada con `G_DMA_IO`; el motor dejaba alfa 255 y la mezcla con la niebla los pintaba enteros.
- **Arreglo (`rcp_hle.cpp`):** `flxDma` / `flxVertexAlpha`, activo solo con ese microcodigo. No era una regresion del dia.
- Verificado: CFZE con color y textura; NSME, NGEE, NFXE, NKTE y NTUE normales en capturas; arm64 sintaxis.

## 2026-12-24 — (123) Battlezone: se colgaba en PRESS START o en un menu

- **Causa:** el juego pone `SR_FR` solo en su hilo principal y el runtime lo ponia en todos; en el hilo de audio `_getRate` de libultra entraba en un bucle sin fin.
- **Arreglo:** `n64_fpu_fr1 = 2` cuando el exportador detecta `__osSetSR(__osGetSR() | SR_FR)`; cada hilo lleva su FR (`cop0_status_write` en `main.cpp`, usado tambien por `mips_interp.cpp`).
- Verificado: NZOE en partida a 60 fps; NSME, NGEE, NFXE, NKTE y Shadow Man igual; arm64 sintaxis. No era una regresion del dia.

## 2026-12-25 — (124) Glover: cuelgue intermitente al cargar o en el nombre

- **Causa:** si el hilo grafico se retrasaba (PC ocupado) el planificador del juego le repetia el aviso de cuadro nuevo en cada retrazo; luego enviaba mas tareas de las que caben y quedaba en interbloqueo (colas de tareas y de respuestas llenas).
- **Arreglo (`main.cpp`):** un hilo cuyo ultimo mensaje es el retrazo no repite un aviso aun sin recoger en una cola que tambien recibe envios bloqueantes. No era una regresion del dia.
- Verificado: con paradas forzadas de 700 ms aguanta y llega a la partida; NSME, NGEE, NFXE, NKTE y NDOE igual; arm64 sintaxis.

## 2026-12-25 — (125) Mario Tennis: cuelgue al elegir jugador, pantalla negra y partido sin jugadores

- **Cuelgue (`rcp_hle.cpp`):** los rectangulos de textura sobre imagenes fuera de pantalla ignoraban el recorte y escribian una linea de mas en la RDRAM, que borraba la cabecera del bloque siguiente del monticulo.
- **Pantalla negra (`AndroidExporter.cpp`, `RecompilerEngine.cpp`):** una rutina corta acabada en `j` se leia junto con la siguiente y `cosf` quedaba sustituida por `osMapTLB`; ahora un `j` de cola cierra la funcion.
- **Sin jugadores ni red (`AndroidExporter.cpp`):** la comprobacion de entrada de los overlays miraba 8 palabras y aceptaba otra variante del modulo; ahora mira todas las muestras (hasta 64) y el codigo distinto va al interprete.
- Verificado: partido de NM8E jugable y visible; NSME, NGEE, NFXE, NKTE bien; arm64 sintaxis.
- Pendiente en NM8E: tramos a 6-11 fps con cortes de audio (el muestreo apunta a `riceCrc32Raw`) y destellos junto a jugadores y pelota.

## 2026-12-25 — (126) NBA Live 2000: negro tras la intro

- **Causa:** un `ddiv` con divisor 0 cerraba el hilo principal del juego en el PC (C0000094); en la consola la CPU sigue. Los `div` de 32 bits ya estaban protegidos, los de 64 no.
- **Arreglo (`recomp.h`, `DDIV` / `DDIVU`):** con divisor 0 dan lo mismo que la consola (LO = -1 o 1, HI = dividendo).
- Verificado: NNLE llega a la partida con audio a 60 fps; N9BE, NSME, NGEE, NFXE, NKTE normales; arm64 sintaxis. No era una regresion del dia.

## 2026-12-25 — (127) Namco Museum 64: el barrido lo daba como "nunca dibuja"

- **Causa:** pinta con la CPU (cero tareas graficas) y `PERF juego` solo contaba tareas del RCP. El juego estaba bien: llega a una partida de Pac-Man con sonido.
- **Arreglo (`main.cpp`):** sin tareas graficas, `juego` cuenta los cambios de framebuffer visible; NNME marca 50-60 fps.
- Verificado: NSME, NGEE, NFXE, NKTE en partida; arm64 sintaxis. Los silencios de audio de esa prueba fueron con el barrido en paralelo.
- Pendiente en NNME: paradas sueltas de 50-460 ms ("no entrega el turno") y rutinas de dibujo con `cache` en el interprete.

## 2026-12-25 — (128) Rutinas con `cache` 0x0D en el interprete

- **Causa:** N64Recomp no admite `cache`; las copias y el dibujo por CPU que usan `Create_Dirty_Exclusive` caian enteros al interprete.
- **Arreglo (`RecompilerEngine.cpp`, `createDirtyPatches`):** esa instruccion va como `[[patches.instruction]]` a `nop` (es solo una pista de cache). Los demas `cache` siguen como hardware.
- Verificado: NNME recompila sus rutinas de dibujo (interprete 0.00 M/s, antes hasta ~4) y llega a la partida; NGEE y NSME igual.

## 2026-12-25 — (129) Vigilante 8 2nd Offense: rectangulos negros en los menus

- **Causa:** los menus guardan trozos de pantalla en la RDRAM para reponerlos o tenirlos; la GPU no deja nada alli (salia negro) y esas copias ademas se pintaban en pantalla.
- **Arreglo (`rcp_hle.cpp`):** las copias de un framebuffer visible a una imagen que nunca se muestra no se pintan; desde la primera, los rectangulos de las pantallas sin triangulos se escriben tambien en la RDRAM (`g_mirrorScreen`).
- Verificado: menus y transiciones de NVGE; NSME, NGEE, NFXE, NKTE y CZLE igual; arm64 sintaxis. Falta ver las pausas que copian la pantalla (Zelda) en las partidas.
- Pendiente en NVGE: cuadros negros en algunos efectos de la partida y los iconos 3D del menu.

## 2026-12-25 — (130) Worms Armageddon: se cerraba hacia el minuto y medio

- **Causa:** la IA es una corrutina que corre en la misma pila del juego que quien la reanuda; al ceder, el `longjmp` deshacia la pila del PC y al reanudar saltaba a un marco muerto (`0xC0000028`).
- **Arreglo (`AndroidExporter.cpp` `findCoroStarts`, `guest_coro.cpp` `n64_coro_branch`, `N64_SETJMP_CORO`):** la rutina de arranque (`setjmp`, `bne v0,zero`, `jalr`) se ejecuta en una fibra propia.
- Verificado: NADE 300 s a 60 fps; NSME, NGEE, NFXE, NKTE, NBME bien; arm64 sintaxis.

## 2026-12-25 — (131) Triple Play 2000: el estadio salia como rayas de basura

- **Causa:** el juego dibuja el decorado una vez en una imagen que el VI nunca muestra y lo copia 1:1 bajo cada cuadro; la GPU no lo deja en la RDRAM y salian datos viejos.
- **Arreglo (`rcp_hle.cpp`, `keepRenderedImage` / `restoreRenderedImage`):** se guardan sus triangulos y se repiten en lugar de la copia mientras la RDRAM de la imagen no cambie.
- Verificado: gradas y marcador visibles; NSME, NGEE, NFXE, NKTE y NVGE normales con los cambios de (129) juntos; arm64 sintaxis.
- Pendiente: N3PE se congela al pulsar "Next" en Single Game (ya pasaba antes); va a 20 fps (parece el ritmo del juego).

## 2026-12-25 — (132) Triple Play 2000: se congelaba al pulsar "Next"

- **Causa:** el menu solo redibuja al leer botones; el hilo de vibracion atiende pedidos continuos y caia en el freno "tras 24 esperas del SI por retrazo, ceder 1 ms", con el candado del SI tomado en cada retrazo: el juego no volvia a leer el mando.
- **Arreglo (`main.cpp`):** la cuenta del freno vuelve a cero cuando el hilo se bloquea de verdad (cola vacia).
- Verificado: N3PE llega a la partida (20 fps); NSME, NGEE, NFXE, NKTE, NNCE, NARE, NAYE bien; arm64 sintaxis. No era una regresion del dia.

## 2026-12-25 — (133) Barrido de las 292 ROM y juegos lentos medidos a solas

- Las 292 compilan. Fallos del barrido resueltos en (125)-(132); Battle for Naboo "pantalla lisa" era un fundido.
- A solas, bien y a su ritmo: California Speed 30, A Bug's Life 60, Cruis'n Exotica 30, World Cup 98 60, Ocarina of Time 20, Sim City 2000 15, Duke Nukem 64 14.4 (estable y sin cortes; falta confirmar el ritmo de consola).
- Mal: Mace 3 fps, Knife Edge 4 fps (75 M/s de interprete), NBA Courtside acaba en 0 fps.
- Interprete leve a velocidad completa: World Cup 98 ~4.5 M/s, California Speed ~3.5 M/s.

## 2026-12-25 — (134) Mace - The Dark Age: 3 fps y sin sonido

- **Causa:** su temporizador periodico de 1 ms siempre estaba vencido y la espera de (116, DK64) retenia cada retrazo los 100 ms del tope.
- **Arreglo (`main.cpp`, `fastPeriodic`):** los periodicos de menos de 16 ms no retienen el retrazo.
- Verificado: NMEE 30 fps con audio; NSME, NGEE, NFXE, NKTE y NDOE bien; arm64 sintaxis. Era una regresion de (116).

## 2026-12-25 — (135) NBA Courtside: muy lento y luego 0 fps

- **Causa 1 (`RomAnalyzer.cpp`):** el arranque emulado descartaba el codigo fijo que IPL3 deja en RAM lejos del arranque (libultra, motor y tablas de saltos); 96 rutinas iban al interprete.
- **Causa 2 (`main.cpp`, tabla `k16k`):** su EEPROM es de 16 Kbit; declarada de 4 Kbit se colgaba en "Initializing Controller Pak". Ajuste de hardware por cartucho (`NNB`).
- Verificado: NNBE llega a la partida a 30 fps con audio (interprete ~27 -> ~2 M/s); en las 292 ROM solo cambian sus simbolos; NSME, NGEE, NFXE, NKTE bien; arm64 sintaxis.
- Queda una ventana de unos 5 s casi sin imagen ni audio en el primer arranque.

## 2026-12-25 — (136) Knife Edge: 4 fps en la partida

- **Causa:** el bucle de fase esperaba una variable por una rama sin llamadas y no cedia el turno; ademas sus overlays (tablas RAM/ROM sin comprimir) iban al interprete.
- **Arreglo:** `AndroidExporter.cpp` (`idlePollPath` + `n64_spin_yield`) y `RomAnalyzer.cpp` (`findTableSegments`).
- Verificado: NKEE 60 fps sin cortes, interprete ~72 -> 0.3 M/s; NSME, NGEE, NFXE, NKTE y NNBE bien. Las secciones cambian en 10 de 292 ROM (solo se anaden).
- Ojo: la cesion de turno nueva no se ha barrido en todo el catalogo.

## 2026-12-25 - (137) Ocarina of Time: la narracion del principio salia ilegible y la casa de Link en negro
- **Causa:** el S2DEX2 de Zelda se anuncia como "RSP Gfx[Safe] S2DEX" y `detectUcode` solo aceptaba "RSP Gfx ucode ". Tras `G_LOAD_UCODE` el resto de la lista se leia como Fast3D (sin `G_DL` ni vuelta a F3DZEX2).
- **Arreglo (`rcp_hle.cpp`):** la marca es "RSP Gfx"; un microcodigo sin identificar cargado a mitad de lista se trata como F3DEX2.
- Verificado: CZLE narracion legible, casa de Link visible en intro y partida (20 fps), pausa bien; NSME 30, NGEE 60, NFXE 30, NKTE 30; sintaxis arm64. Sin probar otras salas prerenderizadas (tiendas, Mercado).

## 2026-12-25 - (138) Yoshi's Story: la partida salia en negro salvo los sprites
- **Causa (`rcp_hle.cpp`):** se ignoraban `G_LOAD_UCODE` desde F3DEX 1.x y las ordenes de S2DEX 1.x (fondos, sprites, matrices, texturas); el juego compone cada capa en una imagen CI8 de 336x256 que no se escribia en la RDRAM; `G_BG_1CYC` no repetia la imagen al llegar al borde.
- **Arreglo:** objetos 2D de S2DEX 1.x y 2.x, `indexedTexRect` / `indexedFill` para imagenes de 8 bits y fondo repetido en los dos ejes.
- Verificado: NYSE con fondo y decorado a 60 fps, silencio 0 a solas; CZLE, NSME, NGEE, NFXE, NKTE, NREE y NK4E normales; sintaxis arm64.

## 2026-12-25 - (139) Guion de botones para probar partidas en menus (solo Windows, pruebas)
- `N64_AUTOPLAY=1 N64_GUION=<ruta ABSOLUTA>`: lineas `segundo duracion botones [x y]` (A B Z S L R CU CD CL CR DU DD DL DR, `+` para juntar, `-` ninguno). Manda sobre la pulsacion automatica (`win_main.inc`).
- Smash (NALE): `9 S`, `11/13/15 A`, `22 0.45 - 0 80`, `27 A`, `30 S` llega al combate; combate y fase de dianas bien, 60 fps, silencio 0.

## 2026-12-25 - (140) Pokemon Stadium y Stadium 2: ruido y lineas blancas en el marcador del combate
- **Causa 1:** la cabeza 3D del Pokemon se dibuja una sola vez en una imagen de 32x32 que el VI no muestra; `scratchImage()` descartaba los triangulos y la textura se leia de RDRAM sin escribir.
- **Causa 2:** `G_FILLRECT` en 1 ciclo con un combinador que lee textura salia blanco.
- **Arreglo (`rcp_hle.cpp`):** `rasterScratch` dibuja esos triangulos por software en la RDRAM; el relleno toma el texel (0,0) de la tesela 0 (lectura del hardware, sin comparar con consola).
- Verificado: cabezas visibles en NP3E y NPOE, sin lineas; NSME 30, NGEE 60, NFXE 30, NKTE 30, CZLE 20; sintaxis arm64.

## 2026-12-25 - (141) Pilotwings 64: un bloque negro en el suelo (sombra por volumen)
- **Causa:** el juego dibuja el volumen de sombra con la imagen Z como destino; `rcp_hle` lo pintaba en pantalla.
- **Arreglo (`rcp_hle.cpp`, `windows/compat/GLES3/gl3.h`):** esos triangulos mezclados con prueba de profundidad solo marcan la plantilla (stencil); ahi las siguientes pruebas fallan. La superficie pasa a `GL_DEPTH24_STENCIL8`.
- Verificado: NPWE sin bloque negro en ala delta y girocoptero; NSME, NGEE, NFXE, NKTE bien; sintaxis arm64. Sin ver la sombra en vuelo alto ni probar Android/Quest.

## 2026-12-26 - (142) Mario Golf: campo y cielo en negro al preparar el golpe y en la pausa
- **Causa:** el juego pinta el campo una vez, lo copia con el RDP desde un framebuffer a otra imagen y lo repone como fondo; la GPU no escribe en la RDRAM y la copia salia negra.
- **Arreglo (`rcp_hle.cpp`):** la reposicion de triangulos de (131, Triple Play) vale tambien para copias de pantalla entera desde un framebuffer y copias de copias; las copias a la imagen Z ya no se pintan.
- Verificado: NMFE con campo en golpe y pausa, 30 fps; NSME, NGEE, NFXE, NKTE, N3PE, NVGE bien; sintaxis arm64. Sin cubrir: una transicion que lee la copia como imagen de 304 de ancho; sin probar en tablet ni Quest.

## 2026-12-26 - (143) Hot Wheels Turbo Racing: coches transparentes y sin pista
- **Causa:** con `ALPHA_CVG_SEL` y sin `CVG_X_ALPHA` el alfa que se compara es la cobertura; `rcp_hle` recortaba con el del combinador, que ahi es la niebla (0), y solo quedaba la capa translucida.
- **Arreglo (`rcp_hle.cpp`, `rdpState`):** en ese modo no se recorta.
- Verificado: NHWE opaco y con pista; NSME, NGEE, NFXE, NKTE bien (con las plantillas previas a 142); sintaxis arm64. Es un cambio general: vigilar recortes en el resto del catalogo.

## 2026-12-26 - (144) Banjo-Tooie solo mostraba ruido (regresion de 125)
- **Causa (`ecd387e`):** la comprobacion completa de overlays ocupa ~4 KB de texto por funcion y pasaba los limites de tamano con los que se reconoce libultra; `__osDisableInt`, `osPiStartDma` y `osSetEventMesg` de Tooie quedaban sin gancho.
- **Arreglo (`AndroidExporter.cpp` `signatureText`, `RecompilerEngine.cpp` `isOverlayThunkEntry`):** las firmas se buscan sin esa comprobacion y las entradas de overlay llamadas por excepcion no se traducen (exe de 13,6 a 7,8 MB).
- Verificado: NB7E vuelve a 20 fps; NSME y NGEE generan codigo identico; NM8E recupera un gancho. **Sigue sin ser jugable:** parado en el primer plano de la intro (pendiente desde noviembre).

## 2026-12-26 - (145) Hey You, Pikachu!: bosque a franjas y tapado de blanco
- **Causa:** microcodigo propio F3DAM: escala de textura s1.15 y escala T aparte en `G_MOVEWORD(G_MW_FOG, 0x10)`, que se leia como niebla.
- **Arreglo (`rcp_hle.cpp`, `g_fam`):** por microcodigo; la niebla solo se acepta con desplazamiento 0.
- Verificado: coincide con la referencia LLE; regresion conjunta con 142-144 (NSME, NGEE, NFXE, NKTE, NPGE) bien en imagen; sintaxis arm64. FPS de NFXE (una ventana a 6,7) medido con otra tanda corriendo: repetir a solas.

## 2026-12-26 - (146) Banjo-Tooie parado en el primer plano de la introduccion (pendiente desde noviembre)
- **Causa:** el IPL3 del CIC-6105 deja en la RDRAM 0x2FB1F4 = 0xAD090010 ademas de 0x2FE1C0; el juego compara ambas y, si falta una, no coloca personajes ni camara.
- **Arreglo (`main.cpp`, `BootEmulator.cpp`):** se escribe tambien esa palabra para los 6105.
- Verificado: NB7E con cinematicas y juego hasta 180 s, 30 fps; NSME, NGEE, NFXE, NKTE, DK64, Conker y Zelda bien; sintaxis arm64. Aparte (ya pasaba antes): la pausa de Conker sale con fondo de ruido.

## 2026-12-26 - (147) Donald Duck Goin Quackers: sin personajes ni muebles (poligonos lisos)
- **Causa:** el juego entrega matrices ya combinadas (`gSPForceMatrix`, `G_MV_MATRIX_1..4`) y en F3DEX 1.x / Fast3D se ignoraban.
- **Arreglo (`rcp_hle.cpp`):** al llegar el cuarto trozo (0x9C) se carga la matriz entera.
- Verificado: intro, menus y sala principal como con el microcodigo original; NSME, NGEE, NFXE, NKTE bien; sintaxis arm64. Los silencios de la tanda coincidian con compilaciones en el PC. Sin probar dentro de un nivel ni en Android/Quest.

## 2026-12-27 - (148) Conker: la pausa salia con fondo de ruido
- **Causa:** al pausar guarda la pantalla en la memoria del Z y la redibuja; la GPU no deja pixeles en la RDRAM y la copia traia basura.
- **Arreglo (`rcp_hle.cpp`):** se guardan los triangulos de cada pantalla y se repiten al copiarla, tambien por baldosas (amplia 142).
- Verificado: NFUE con la escena congelada en la pausa, NMFE igual de bien; NSME, NGEE, NFXE, NKTE, N3PE, NVGE y sintaxis arm64. Aparte (ya pasaba): Vigilante 8 2nd Offense saca cuadros negros en explosiones; Conker tiene una mancha negra sobre el hocico en los primeros planos.

## 2026-12-27 - (149) Conker: mancha negra donde va el hocico
- **Causa:** las partes sin textura se colorean con K5 de `G_SETCONVERT`, que se ignoraba (valia 0).
- **Arreglo (`rcp_hle.cpp`):** se leen K4/K5 y entran en el combinador (GPU y software).
- Verificado: hocico claro en NFUE; NSME, NGEE, NFXE, NKTE bien; sintaxis arm64. Pendiente: las luces propias de Conker no se calculan (se ve mas plano) y con `N64_LLE=1` la pantalla queda negra desde ~50 s.

## 2026-12-27 - (150) Gauntlet Legends: sin paredes ni marcador
- **Causa:** (1) las paredes se multiplican por la escala de la clave de croma (`G_SETKEYR/GB`), que se ignoraba; (2) el marcador se compone en una tira de 416x50 que se trataba como pantalla y al copiarla se leian ceros.
- **Arreglo (`rcp_hle.cpp`):** se leen centro y escala de clave; `sideBuffer` admite tiras del ancho de la pantalla (alto <= ancho/4, sin triangulos) que el VI no ha mostrado.
- Verificado: NGXE con paredes y marcador; NSME, NGEE, NFXE, NKTE bien; sintaxis arm64. Ambos cambios son generales: vigilar el resto del catalogo. Una vez salio un recuadro negro sobre la barra del marcador (no se repitio).

## 2026-12-27 - Sonido repetido a solas
- NEGE, NFXE, NMVE, NTQE: silencio 0; NCUE 2998; NCTE 6776 (pequeno, se repite a solas; salida 47600/s). Los cortes grandes de las tandas eran carga del PC.

## 2026-12-27 - (151) Extreme-G XG2: sin pista ni moto en carrera
- **Causa:** borra la Z con un rectangulo de dos triangulos usando `G_ZS_PRIM`; se usaba la Z de sus vertices y quedaba a media distancia, tapando la pista.
- **Arreglo (`rcp_hle.cpp`):** con `G_ZS_PRIM` la profundidad es la de `G_SETPRIMDEPTH`.
- Verificado: NG2E en carrera a 30 fps; NEGE bien (el sol queda detras de las rocas); NSME, NGEE, NFXE, NKTE; sintaxis arm64. Cambio general: vigilar el resto del catalogo.

## 2026-12-27 - (152) A Bug's Life: solo una franja de terreno (el nivel se reiniciaba cada 0,8 s)
- **Causa:** el descompresor RNC de texturas empieza con un `nop` de alineacion; sin simbolo quedaba como rutina vacia.
- **Arreglo (`RomAnalyzer.cpp`):** `nop` + prologo se admite como funcion si la llaman ahi mismo.
- Verificado: NBYE con nivel y texturas; NSME, NGEE y 15 juegos alcanzados por la regla se ven bien. Pendiente: bajones puntuales a 10 fps con cortes de audio y unas laminas finas flotando. El exportador aun puede dejar vacia sin avisar una rutina con k0/k1 sin simbolo.

## 2026-12-27 - (153) Chopper Attack: sin escenario (terreno negro)
- **Causa:** el terreno conserva solo TEXEL1; con LOD y sin niveles de mipmap ni detalle el RDP usa la misma tesela que TEXEL0, y se tomaba la siguiente (sin configurar).
- **Arreglo (`rcp_hle.cpp`, `singleTile`):** en ese modo TEXEL1 = TEXEL0.
- Verificado: NCHE con escenario hasta 240 s (tambien con `N64_LLE=1`); NSME, NGEE, NFXE, NKTE; sintaxis arm64. Cambio general: vigilar otros juegos con LOD.

## 2026-12-27 - (154) Chameleon Twist 2: pantalla negra
- **Causa:** borra el framebuffer del cuadro siguiente en una lista aparte; publicada, tapaba con negro el cuadro recien dibujado.
- **Arreglo (`rcp_hle.cpp`):** un borrado (casi) entero de una imagen ya mostrada pero que el VI no lee ahora se retiene hasta que se muestre o se dibuje encima.
- Verificado: N2VE con menu y partida 240 s; NSME, NGEE, NFXE, NKTE, NCTE, NSWE, NW2E, NVRE, NREE; sintaxis arm64. Pendiente (ya pasaba): N2VE con tramos a ~20 fps y cortes de audio.

## 2026-12-27 - (155) International Superstar Soccer 64: cajas blancas en la alineacion
- **Causa:** la cache de texturas llena descartaba texturas aun sin pintar (el cuadro se reparte en muchas tareas) y cada casilla de 16x16 decodificaba 1 MB (mascara 512).
- **Arreglo (`rcp_hle.cpp`):** `queuedTextures` protege lo pendiente; un rectangulo decodifica solo su ventana.
- Verificado: NSME, NGEE, NFXE, NKTE, NWSE, NISE; sintaxis arm64. Sin repetir la pantalla exacta que fallaba. Pendiente: sombras de los jugadores como cuadrados oscuros en NJPE.
- Medidas a solas: N9FE, N7IE y NF9E sin silencios (lo de la tanda era carga del PC).

## 2026-12-27 - (156) Mischief Makers: no era un fallo
- El texto solo pasa con L o R (`pulsado & (L|R)`). La pulsacion de prueba (`win_main.inc`, `N64_AUTOPLAY`) toca ahora tambien R. El juego del usuario no cambia.
- Verificado: NTME llega al mapa de niveles; SM64 normal. Bajones vistos en GoldenEye y NTME con muchas pruebas abiertas: medir a solas.

## 2026-12-27 - (157) Lode Runner 3-D: imagen en la mitad izquierda
- **Causa:** lineas de 640 en memoria de las que el VI solo saca 320 (escala horizontal 0x200); se tomaba 640 como pantalla.
- **Arreglo (`rcp_hle.cpp/.h`, `main.cpp`):** con el 60 % de la linea o menos a la vista, ese trozo es la pantalla (`visibleColumns`).
- Verificado: NLRE menu y seleccion a todo el ancho (sin jugar un nivel); NSME, NGEE, NFXE, NKTE; sintaxis arm64.

## 2026-12-27 - (158) Knockout Kings 2000: negro tras elegir boxeadores
- **Causa:** el retrato se dibuja en un bufer de 73x66 en RDRAM; sin el recorte del volumen de vision, el torso pisaba el monticulo del juego. Regresion de e349fe7 (cabezas de Pokemon Stadium).
- **Arreglo (`rcp_hle.cpp`, `rasterScratch`):** recortar al volumen de vision ensanchado, como la consola.
- Verificado: NKKE pelea 240 s a 60 fps; NSME, NGEE, NFXE, NKTE, Pokemon Stadium, Conker; sintaxis arm64. Sin probar "Create File". Pendiente: ruido de un instante en algunas cargas.

## 2026-12-27 - (159) ISS 64: sombras como cuadrados oscuros
- **Causa:** la silueta solo escribe Z y encima va un cuadrado translucido en modo calcomania, que en la consola solo pasa donde hay Z escrita.
- **Arreglo (`rcp_hle.cpp`):** bit 1 de la plantilla marca donde se ha escrito Z; la calcomania translucida sin escritura exige esa marca (no con `g_keepSurface`).
- Verificado: sombras con forma de jugador y alineacion sin cajas blancas; NSME, NGEE, NFXE, NKTE, Zelda, Mario Golf; sintaxis arm64. Cambio general: vigilar sombras en otros juegos.

## 2026-12-27 - (160) Indy Racing 2000: negro 1 de cada 10 arranques, y modulos en el interprete
- **Causa del cuelgue:** el juego libera la memoria de su audio con una tarea pendiente; la reverberacion la pisaba y la siguiente carga se quedaba sin memoria.
- **Arreglo (`audio_hle.cpp`, `loadBlock/saveBlock`):** no escribir la linea de retardo si el juego ya ha cambiado esa memoria. Riesgo a vigilar: juegos que modifiquen por CPU un bufer que el audio lee y escribe.
- **Modulos (`RomAnalyzer.cpp`, `findModuleOverlays`; `AndroidExporter.cpp` base a 8 bytes):** los `FORM....MODU` de Paradigm se recompilan (NNSE aun interpreta 718 funciones; NF2P sin probar).
- Verificado: NICE carrera 240 s y 28 arranques; NSME, NGEE, NFXE, NKTE; NNSE, NDUE, NFWE con imagen. Pendiente: medir a solas NDUE y NFWE (cortes en la ultima ventana con el PC cargado).

## 2026-12-27 - (161) Mario Tennis: bloques azules (y tramos lentos)
- **Causa:** los brillos mezclan la propia pantalla (cargada en TMEM) con un lienzo en la imagen Z; se leia basura de la RDRAM.
- **Arreglo (`rcp_hle.cpp`):** `ScreenLoad` toma esas texturas de una copia de la superficie; los rectangulos pequenos en la imagen Z se escriben en RDRAM; las sumas HD solo si hay paquete (ventana tambien con recorte >= 1024).
- Verificado: NM8E sin bloques, 30 fps sin cortes; NSME, NGEE, NFXE, NKTE; sintaxis arm64. Pendiente: imagen fantasma en los cambios de plano de la repeticion.

## 2026-12-27 - Majora's Mask (NZSE, USA), primera prueba
- 720 s a solas: titulo, archivo, introduccion y primer bosque; 20 fps, silencio 0, sin avisos; 17138 de 17156 funciones compiladas. La pulsacion automatica no sale del bosque: seguir con guiones.

## 2026-12-27 - (162) Multi Racing Championship: la carrera encogida en una esquina
- **Causa:** en carrera el VI amplia 271x201 de la imagen de 320x240 a toda la pantalla (X_SCALE 0x1B3, Y_SCALE 0x366) y se mostraba la imagen entera, con franjas negras desiguales.
- **Arreglo (`main.cpp`, `rcp_hle.cpp/.h`):** si el VI amplia mas de un 5 %, se muestran solo esas columnas y lineas (`visibleColumns`/`visibleRows`); el caso de Lode Runner sigue igual.
- Verificado: NMRE a pantalla completa, 30 fps sin cortes; NSME, NGEE, NFXE, NKTE, NLRE, NKKE; NREE solo menus; sintaxis arm64. Cambio general sin barrer en todo el catalogo.

## 2026-12-27 - (163) Nagano Olympic Hockey '98: letras cortadas por abajo y cifras sin el trazo de arriba
- **Causa:** (1) en modo borde de textura sin suavizado (CVG_X_ALPHA + FORCE_BL, G_RM_TEX_EDGE) la consola pinta desde alfa 1/8 y se descartaba todo bajo 1/2; (2) los rectangulos con paso negativo (imagenes del reves) se muestreaban un texel antes.
- **Arreglo (`rcp_hle.cpp`, rectangulos con textura):** `alphaTest = 2` (corte en 1/8) en ese modo; `s0`/`t0` corregidos en un paso cuando el paso es negativo y no hay filtrado.
- Verificado: NHNE "ICING", "PAUSE" y reloj enteros; NSME, NGEE, NFXE, NKTE; sintaxis arm64. GoldenEye bajo a 30-50 fps en dos pasadas con el PC cargado y 60 al repetir.

## 2026-12-28 - (164) Majora's Mask: el menu de pausa salia con el fondo negro
- **Causa:** guarda la pantalla con fondos S2DEX en la imagen Z y le aplica el filtro de cobertura (PreRender); la GPU no deja pixeles ni cobertura en la RDRAM, y las franjas de reposicion usaban la direccion de la ultima carga.
- **Arreglo (`rcp_hle.cpp`):** origen de carga por palabra de TMEM (`TmemSource`), reposicion de fondos S2DEX (`restoreBackgroundImage`), `coverageFetch`/`fillFullCoverage` y copia de cobertura IA16.
- Verificado: pausa de Majora con la escena (4 paginas); pausa de Ocarina of Time (CZLE) bien; NSME, NGEE, NFXE, NKTE; sintaxis arm64. La pausa de Conker no se pudo abrir con guion (por codigo la copia simple no cambia).
- Partida: llega a la charla con Skull Kid; textos, fundidos, mapa, guardado y audio bien a 20 fps. Pendiente: ~10 s en negro durante la caida (mascaras; el combinador da 0, tambien con N64_LLE=1); Deku, reloj y ciudad sin probar.
- Ojo: NZLE es Master Quest (en su casa no se ve a Link en la vista cenital a los 260 s; sin mirar). El Ocarina normal es CZLE.

## 2026-12-28 - (165) Rugrats Scavenger Hunt: menus y logotipos cortados por la derecha
- **Causa:** imagen de 512x240 y un solo `G_SETSCISSOR`, anterior al primer `G_SETCIMG`; la resolucion propia solo se miraba al llegar el recorte, y se quedaba en 320x240.
- **Arreglo (`rcp_hle.cpp`):** se recuerda el ultimo recorte desde (0,0) y `customScreen` se aplica tambien en `G_SETCIMG`.
- Verificado: NRGE menus y escenas 3D enteros, 20 fps; NSME, NGEE, NFXE, NKTE, NMRE, NLRE, NKKE, NREE (solo menus); sintaxis arm64. La rayita verde de arriba esta en la ROM (la tapaba el overscan). Star Fox se cerro una vez a los 30 s sin error y no se repitio.

## 2026-12-28 - Tandas 11 y 12 y mediciones a solas
- Jugados 240 s: NMGE..NBZE, NSZE..NPUE, NPXE..NSCE. Arreglados de ahi: NMRE (162), NHNE (163), NRGE (165). El titulo al reves de Nuclear Strike era (163).
- A solas, sin silencios y a su velocidad: NM6E 30, NDUE 60, NFWE 30, N9ME 44, NKGE 60, NM8E 30, NB2E 20, NRPE 60, N22E 30 (los silencios anteriores eran carga del PC).
- En estudio: NRTE (imagen quieta y tercio inferior negro) y NS6E (huecos de audio constantes, ~1 %).

## 2026-12-28 - (166) Rat Attack: la partida se quedaba quieta y el tercio de abajo salia negro
- **Causa 1:** `classifyStatic` tomaba cualquier `lui` en 0xA3..0xA8 por acceso a un periferico. `lui 0xA7A3` era la constante de 60 s en ciclos, y la rutina que dibuja el aviso y lee la A (0x80055024) salia vacia: el juego quedaba en pausa esperando.
- **Causa 2:** imagen de 640x320 que el VI reduce a toda la pantalla (Y_SCALE 0x555); se suponia 640x480.
- **Arreglo:** `AndroidExporter.cpp` (`devicePage`: solo las paginas con registros o memoria) y `rcp_hle.cpp` (`wideHeight`: el alto del recorte cuando coincide con las lineas que saca el VI).
- Verificado: NRTE 240 s a pantalla completa, los avisos se cierran; NSME 30, NGEE 60, NFXE 30, NKTE igual; N3PE, NLRE, NRSE bien; sintaxis arm64.
- El exportador cambia otros 23 juegos que tenian rutinas vacias por el mismo error (lista en `build/tmp/trabajo/ag_rat/afectados.json`); falta jugar 20.

## 2026-12-29 - (167) Top Gear Hyper-Bike: la carrera salia en un cuarto de la pantalla
- **Causa:** menus de 576x416 y carrera de 288x208; `customScreen` descartaba anchos menores de 400, asi que la carrera se seguia midiendo como los menus. No era reciente.
- **Arreglo (`rcp_hle.cpp`):** un ancho estrecho se acepta si es el del VI y el alto del recorte coincide (+-8) con sus lineas; el recorte se rehace al cambiar de resolucion en `G_SETCIMG`.
- Verificado: NGBE carrera a pantalla completa a 30 fps y menus bien; NSME, NGEE, NFXE, NKTE, NMRE, NRGE, NRTE, NLRE; sintaxis arm64. Sin probar la vuelta de la carrera a los menus.

## 2026-12-29 - (168) Waialae Country Club: franja de ruido y campo negro al golpear
- **Causa:** repone el campo guardado en una imagen fuera de pantalla con una copia translucida de alfa fijo 255; `blendsWithMemory()` la tomaba por mezcla y se leia la RDRAM sin dibujar.
- **Arreglo (`rcp_hle.cpp`):** en un ciclo, la mezcla translucida estandar con alfa constante 1 cuenta como copia y se repone.
- Verificado: NWLE sale limpio a 120-180 s (la base mostraba la franja); NSME, NGEE, NFXE, NKTE, NMFE; sintaxis arm64. Sin probar mas de un hoyo. NSME tuvo cortes de audio al arrancar con el PC cargado: medir a solas.

## 2026-12-29 - (169) Top Gear Rally: cielo invisible y media pantalla vacia contra un muro
- **Causa:** (1) el cielo va con alfa 0 y comparacion por umbral con alfa de mezcla 0, que en la consola deja pasar todo y aqui se cortaba en 0,5; (2) con microcodigo `.NoN` el RSP no recorta contra el plano cercano.
- **Arreglo (`rcp_hle.cpp`):** con umbral 0 no hay recorte por alfa; en `.NoN` se activa `GL_DEPTH_CLAMP` (solo Windows; tambien quita el recorte lejano en esos triangulos).
- Verificado: NGRE igual que con N64_LLE=1; NSME, NGEE, NFXE, NKTE, CZLE; sintaxis arm64. Cambio general sin barrer en el catalogo.
- Visto de paso: el cielo de la presa de GoldenEye sale negro (ya antes de este cambio).

## 2026-12-29 - (170) Star Soldier: audio con huecos constantes (~1 %)
- **Causa:** `AI_LEN` sumaba el bufer recien entregado; la consola solo cuenta el que suena. El juego (pide mas solo si quedan menos de 272 muestras, y entrega antes de preguntar) se creia servido y fabricaba siempre su minimo: 1056 de 1067.
- **Arreglo:** `main.cpp` (`aiRemaining` descuenta el ultimo entregado) y `audio_hle.cpp` (tras un corte arranca con el colchon y un bufer mas, o a los 100 ms; sin esto se quedaba atascado otra vez).
- Verificado: NS6E a 30 fps, silencio 2445 -> 0 por tramo y se recupera tras vaciar el audio a proposito; 10 juegos mas sin silencios a plena velocidad (incluidos Mike Piazza, RE2 y Zelda); sintaxis arm64. El sonido llega ~33 ms mas tarde, como en consola. Cambio general: falta medir a solas y el barrido.

## 2026-12-29 - WCW vs. nWo (NWNE) y guiones de mando
- NWNE no tiene fallo: el aviso del Controller Pak se mueve con la cruceta (no con el stick), la nota de 3 paginas se crea en `controller_pak.bin` y se llega al combate.
- **Ojo al probar:** `N64_GUION` necesita ruta absoluta (`cygpath -wa`). Con ruta relativa el exe (corre en `out/`) no abre el guion y cae sin avisar en la autopulsacion, que no usa la cruceta. La prueba de la pausa de Conker (164) se hizo asi y no vale: repetir.
- Conker, pausa repetida con el guion bien cargado (ruta absoluta): se abre a los 443 y 523 s con la escena de fondo. Queda cerrado lo pendiente de (164).

## 2026-12-29 - (171) GoldenEye: el cielo de la presa salia negro
- **Causa:** el juego monta en la CPU los triangulos del cielo (0xC8-0xCF) y los manda troceados en `G_RDPHALF_1` + `G_RDPHALF_CONT/2`; en Fast3D se ignoraban. Pendiente desde el 29-nov.
- **Arreglo (`rcp_hle.cpp`, solo Fast3D):** se juntan los trozos y se dibujan con `rdpTriangle`, sin cambiar la tesela de G_TEXTURE.
- Verificado: Dam igual que con N64_LLE=1; NSME, NGEE, NFXE, NKTE; sintaxis arm64. Perfect Dark no usa esas ordenes en lo visto. Sin probar otras misiones ni el agua.

## 2026-12-29 - Juegos que cambian con el exportador (166)
- Jugados 240 s: NRCE (ya no se cierra), NB4E, NXOE, NT4E, NTAE, NHGE, NYWE, NCKE, NSOE, NPXE, NWQE, NFQE, NRKE bien a la vista. NHWE se queda en el aviso del Controller Pak (la autopulsacion no usa la cruceta).
- NHTE salio en negro una vez tras el titulo y luego aguanto 240 s bien: vigilar. NIJE se atasco en la cinematica del primer nivel en 2 de 3 pasadas; el C generado es identico con los dos exportadores, asi que no es de (166): en estudio.

## 2026-12-29 - Fin de la tanda e Indiana Jones (NIJE) sin arreglo
- NCSE, NRUE, NNAE y NO7E llegan a la partida y se ven bien.
- NIJE se atasca si A llega unos 0,3 s despues de aparecer el nivel, antes de que la cinematica quite el mando: Indy actua y la cinematica no termina. Sin pulsar ahi acaba bien. Se toma por logica del juego (inferencia: no probado en consola ni emulador); sin cambios. Guion que lo provoca: `build/tmp/trabajo/ag_nij/g84.txt` (no siempre: ventana de pocos fotogramas).
- Con esto todo el catalogo se ha jugado al menos una vez.

## 2026-12-29 - Audio medido a solas tras (170)
- 240 s cada uno, un solo juego abierto: NXFE 30,1 fps, NTAE 30,1, NS6E 30, NSME 30; silencio 0 y descartadas 0 en los cuatro. Los cortes vistos en lotes (Xena, Tarzan, arranque de NSME) eran del PC cargado.

## 2026-12-29 - (172) Fuera del repositorio los datos del juego y los personales
- `main.cpp` llevaba 996 bytes de la `.data` del motor de Super Mario 64; ahora `restoreSm64EngineData` los lee de la ROM del usuario (0x108624). Verificado: identicos byte a byte; NSME, NGEE, NFXE, NKTE a su velocidad y sin silencios; sintaxis arm64.
- Quitados de `CLAUDE.md`, esta memoria y `scripts/probar_apks_tablet.py` los numeros de serie (se ven con `adb devices`) y las rutas con el nombre de usuario. Lo pidio el usuario; es la unica excepcion a no tocar entradas antiguas.
- El historial de git sigue teniendo todo eso: no se reescribe sin su permiso.

## 2026-12-29 - (173) World Driver Championship: manchas en el coche, velocimetro, rendijas y cerco
- **Manchas:** el juego suma el reflejo del cielo al 24 % (G_RM_ADD) y se mezclaba por el alfa de la textura, que tapaba el coche. `rcp_hle.cpp`: blend 3 (suma) con factor del combinador, de la niebla o del vertice.
- **Velocimetro absurdo y coche atascado:** "retorno fingido" en ensamblador a mano (longitud y normalizado de vectores); al recompilar se perdia el `sqrt.s`. `RecompilerEngine.cpp` (`fakeReturnPatches`/`extendFakeReturns`). Hay que reexportar.
- **Rendijas** en cielo y terreno: cada borde de `rdpTriangle` sigue sus propios coeficientes. **Cerco de 1 px:** mezcla con los colores cambiados de sitio (memoria x alfa de niebla).
- Verificado: pasada final de 10 min con carrera, 29,9 FPS de media, sin silencios; NSME, NGEE, NFXE, NKTE (un juego cada vez) y Rogue Squadron; sintaxis arm64.
- **Pendiente:** en 1 de 11 pasadas se cerro a los ~300 s (0xC0000374, memoria dinamica corrupta); no se repitio en las 4 completas siguientes, ni bajo depurador; el volcado solo muestra donde se detecta. Sin probar en Android/Quest, Indiana Jones, Naboo ni Dark Rift.
- Visto de paso, sin tocar: GoldenEye tiene algun tramo suelto con ~60 ms sin audio (ya estaba antes de este cambio).

## 2026-12-29 - (174) Majora's Mask: sonido de "alarma", bloques blancos y caida en negro
- **Alarma:** ordenes NEAD de `audio_hle.cpp` distintas del microcodigo original (`A_FILTER` con la ganancia doblada dentro del bucle de reverberacion, `DMEMMOVE`, `MIXER`, envmixer, ganancia 0x0E). OoT usa las mismas y saturaba desde el minuto 3. La version del microcodigo se reconoce por la palabra +0x10 de sus datos, no por GameID.
- **Bloques blancos al encoger la pantalla:** esos pixeles solo estan en la GPU; `rcp_hle.cpp` guarda la superficie y pinta esa copia (`ScreenCopy`). **Caida de la introduccion en negro:** la entrada NOISE del combinador daba 0.
- Comparado orden por orden con el microcodigo original en Mario Kart 64, Star Fox 64, OoT, F-Zero X, Yoshi, 1080 y Majora; sintaxis arm64. No escuchado. Sin regresion de 4 juegos (orden del usuario).
- **Pendiente:** filtro de 1080 (27 de 624 ordenes aun difieren); cortes al crear partida (guardado en el hilo del retrazo; en `ag_mm10/fix_5archivos.diff` hay un hilo aparte que no lo quito); un cuelgue en el driver AMD y un cierre 0xC0000374, una vez cada uno.

## 2026-12-29 - Forma de trabajo: sin regresiones por ahora (usuario)
- Primero reparar todos los juegos, de uno en uno; las pruebas de cada uno se hacen despues. No correr la regresion de 4 juegos tras cada arreglo. No borrar ni deshacer las soluciones ya hechas para otros juegos.

## 2026-12-29 - (175) Mario Tennis: imagen fantasma, brillos, franja negra y partidas que no se guardaban
- **Fantasma, cartel REPLAY y barridos:** el juego relee copias de su pantalla y el cuadro anterior; esos pixeles solo estan en la GPU y salia memoria vieja. `rcp_hle.cpp` (`GpuImage`, `gpuImageLoad`, `noteScreenCopy`) los lee de superficies guardadas.
- **Recuadros azules/blancos en los brillos:** el borrado del lienzo auxiliar no se escribia en RDRAM y el limite de lienzo era 128 (llegan a 176x147); rectangulos solapados no releian la pantalla (`cutScreenRun`). **Franja negra en menus:** ancho segun lo que amplia el VI (`customScreen`).
- **No guardaba:** EEPROM de 16 Kbit declarada como 4 Kbit (sin ninguna lectura ni escritura). `main.cpp`: `NM8` en la lista. Comprobado: escribe `eeprom.bin` y lo carga en el segundo arranque.
- Codigo compartido tocado: copia de pantalla (Majora), ancho en juegos con resolucion propia, rellenos sobre la imagen Z. Revisar esos al llegar a su grupo. Sin regresion de 4 juegos (orden del usuario).
- **Pendiente:** un cierre 0xC0000374 a los 88 s (tambien visto en World Driver y Majora, causa sin saber); un cuadro con restos de estadio sobre REPLAY en la pista de Bowser, sin reproducir tras el cambio. En el paso 2, buscar otros juegos de 16 Kbit: sintoma "EEPROM estado: 4 Kbit" sin lecturas ni escrituras.

## 2026-12-29 - (176) Conker: luces propias, logotipos encogidos y hierba a rayas
- **Luces:** no se calculaban las de los dos microcodigos de Rare (`cbfdLight` en `rcp_hle.cpp`: ambiente, puntuales con atenuacion, direccional y normales). Colores de vertice a 0-3 niveles del microcodigo original en RSP emulado.
- **Logotipos y menu a 290x215:** el recorte empieza en la columna 2 y no se reconocia la pantalla de 292 de ancho (generico, `G_SETSCISSOR`).
- **Hierba y repollos a rayas:** un LoadBlock con color y mascara de lineas de distinto ancho; el cambio de palabras va ahora palabra a palabra cuando el dxt no cuadra con la linea del tile (`relined`, generico).
- 4 pasadas de 2 min, la ultima sin fallos: 27,7 fps minimo, 29,9 medio, sin silencios ni cierres; guarda (EEPROM 16 Kbit). Sintaxis arm64. Sin regresion (orden del usuario).
- **Sin verificar:** mas alla de la primera zona; los dos cambios genericos en otros juegos; Android/Quest. `N64_LLE=1` se queda parado al entrar a jugar.

## 2026-12-30 - (177) A Bug's Life: laminas flotando, personajes sin torso y submenus en negro
- **Borrado de la Z a mitad de cuadro ignorado:** el fondo lejano tapaba el escenario y los personajes. `rcp_hle.cpp` (`pushDepthClear`).
- **Load/Save, Challenge y Options en negro:** en capas planas opacas a la misma Z gana lo dibujado primero (`zStrict`), como en el RDP.
- Pasadas de 2 min limpias: 60 fps en partida, sin silencios; guarda en Controller Pak. Sintaxis arm64. Sin regresion (orden del usuario).
- Codigo compartido: cualquier juego que borre la Z a mitad de cuadro o apile capas planas opacas a la misma Z; revisar en su grupo.
- **Pendiente:** las caidas a 10 fps vistas antes no se reprodujeron; un cierre 0xC0000374 a los 23 s detectado en la lectura del mando (`joyGetPosEx`); hay volcados del mismo tipo de Mario Tennis, World Driver y Majora. Investigar aparte.

## 2026-12-30 - (178) Chameleon Twist 2: sin fallos en 4 pasadas de 2 min (sin cambios de codigo)
- 30 fps estables (minimo 29), sin huecos de audio en partida ni cierres en unas 30 ejecuciones; imagen igual que con `N64_LLE=1` en 12 momentos. Los 20 fps y cortes antiguos no se reprodujeron (probablemente el PC cargado; no demostrado).
- **Pendiente de fidelidad (codigo compartido):** el remuestreo de `audio_hle.cpp` usa interpolacion cubica en vez de la tabla de 4 puntos del microcodigo (difiere hasta ~3100 de 32767; con la tabla, 4 o menos). Verlo en el paso de audio (GoldenEye y 1080).
- Sin verificar: mas alla de la primera zona, recuperar progreso del Controller Pak, Android/Quest.

## 2026-12-30 - (179) Cierre 0xC0000374: investigado, causa sin demostrar
- Volcados de A Bug s Life y Majora detectan dentro de la lista de dispositivos de dinput (`joyGetPosEx`); Mario Tennis en `trimTextureCache` y World Driver en el thread pool. Los volcados de Windows no guardan la memoria dinamica. NFXE es otro fallo (0xC0000005).
- El sondeo de mandos queda descartado (miles de reconstrucciones forzadas sin corrupcion). No se reprodujo en 16 pasadas (cdb, paginas guarda y normal) en Mario Tennis y A Bug s Life.
- Nuevo `scripts/capturar_monton.ps1`: ejecuta un port bajo cdb y, si se rompe, guarda volcado completo (no subir: lleva memoria del juego). Usarlo en las pruebas hasta cazarlo.

## 2026-12-30 - (180) Vigilante 8 2nd Offense: cuadros negros, personaje a rayas, menus vacios y carga cortada
- **Explosiones negras:** mezcla "memoria x alfa + entrada" dibujada como transparencia normal (`memoryFirstBlend`, blend 4/5).
- **Rayas en Select Player:** la mascara de alfa pisaba la textura YUV en TMEM; el YUV se guarda aparte (`g_yuv`).
- **Coches vacios y carga cortada:** `VI_WIDTH` 1280 (entrelazado) sin atender (`main.cpp`), recorte no rehecho al cambiar de resolucion y lienzos de menos de media pantalla dibujados ahora en RDRAM (`scratchImage`).
- Pasada final de 2 min: 60 fps, sin silencios ni cierres; el Controller Pak se escribe y se carga. Sintaxis arm64. Sin regresion (orden del usuario).
- Codigo compartido: esa mezcla, texturas YUV, imagenes fuera de pantalla pequenas, VI de 641 a 1280. Revisar en su grupo.
- **Sin verificar:** guardar desde el menu; en explosiones pegadas a la camara quedan bordes rectos tenues (no comparado con consola).

## 2026-12-30 - (181) Hydro Thunder: arboles y carteles con el rectangulo entero
- Mezcla con `CVG_X_ALPHA` y escritura de Z: los texeles transparentes escribian Z y se veia el cielo a traves de montanas. `rcp_hle.cpp` (`rdpState`, alphaTest 2).
- 3 pasadas de 2 min con el arreglo: ~29,8 fps de media, sin cierres; Controller Pak se escribe y carga. Sintaxis arm64. Sin regresion (orden del usuario).
- Codigo compartido: cualquier juego con mezcla + CVG_X_ALPHA + Z_UPD.
- **Sin verificar:** la pantalla en negro vista antes no se reprodujo; un bajon a 26,8 fps con 44 ms sin audio en una pasada; paredes casi negras en tuneles (igual con N64_LLE=1, que no sirve de referencia de dibujo).

## 2026-12-30 - (182) Knockout Kings 2000: ruido en cargas, barra verde, retratos y ritmo
- **Ruido y barra verde en cargas:** con `osViBlack` (H_START vacio) se mostraba la RDRAM reutilizada; ahora negro (`main.cpp`, `renderFrame`). La barra de arranque solo antes de la primera imagen o si falla.
- **Linea bajo los retratos:** triangulos 2D 1:1 ampliados leian una fila de mas (`rcp_hle.cpp`, `flatReach`).
- **Doble velocidad:** logica por cuadro; `NKK` a 2 retrazos (30 fps) como `NDO`. **Suposicion:** no confirmado que la consola vaya a 30.
- Pasada final limpia: 30 fps en combate, sin silencios ni cierres; guarda en Controller Pak. Sintaxis arm64. Sin regresion (orden del usuario).
- Codigo compartido: `renderFrame` (todos los juegos) y recorte en triangulos 2D 1:1. Revisar en paso 2.

## 2026-12-30 - (183) MARCADOS PARA EL PASO 2 (lo no resuelto) y limite de intentos
- Regla del usuario: por juego, hasta 20 arranques y arreglo, y otros 20 (40 en total); sin solucion, siguiente juego y marcar aqui.
- **Todos / varios:** cierre 0xC0000374 sin causa (usar `scripts/capturar_monton.ps1`); remuestreo de audio cubico en vez de la tabla del microcodigo.
- **Majora:** cortes al crear partida; filtro de 1080 aun distinto; un cuelgue en el driver AMD.
- **Mario Tennis:** restos de estadio sobre REPLAY en la pista de Bowser (sin confirmar tras el arreglo).
- **A Bug s Life:** caidas a 10 fps vistas antes, no reproducidas.
- **Vigilante 8 2nd:** bordes rectos tenues en explosiones cercanas.
- **Hydro Thunder:** pantalla en negro no reproducida; un bajon a 26,8 fps con 44 ms sin audio; paredes casi negras en tuneles.

## 2026-12-30 - (184) Indiana Jones (NIJE): sin arreglo, marcado para el paso 2 (mas de 40 arranques)
- **Fondo de la pausa en basura o negro (causa demostrada, nuestra):** el juego lee en la RDRAM la pantalla congelada para hacer la foto sepia y solo dibujamos en la GPU. Arreglo generico propuesto: devolver el cuadro de la GPU a la RDRAM (no hay ningun glReadPixels; analisis y dibujo en hilos distintos).
- **Montanas (visto por el usuario):** rendijas del color del cielo entre poligonos de pared y huecos rectangulares; la distorsion no se confirmo. Sospecha sin probar: `rdpTriangle` o recorte del RSP.
- **Cuelgue al pulsar A recien aparecido el nivel:** con A a ~0,35 s, 4 de 6; tambien interpretado (2 de 6); a 20 fps 0 de 12. Carrera del juego o de nuestra temporizacion, sin demostrar.
- Ademas: linea de 1-2 px con restos abajo. Si se nota acelerado, falta decidir `NIJE` a 30 fps.

## 2026-12-30 - (185) Plan del usuario para cerrar Windows
- Primero los 8 pendientes del paso 1 (2 min, 20+20 arranques). Despues paso 2: pasadas de 4-5 min; al tocar el motor comun, comprobar antes del commit SM64, Mario Kart 64, Conker y Resident Evil 2.
- Paso 2: cierre 0xC0000374 con Page Heap/verificador, remuestreo de audio como en consola (1080, Majora), Indiana Jones, detalles de Mario Tennis, Vigilante 8, Hydro Thunder y A Bug s Life; 4x + MSAA 2x de fabrica solo en Windows (1x/2x sin MSAA en Android y Quest).
- Principio: recompilar a C primero; interprete y RSP emulado solo para codigo que no existe en la ROM al exportar. Android y Quest, despues de cerrar Windows.

## 2026-12-30 - (186) NFL Quarterback Club 99 y 2000: programa RNC 0x81 recompilado a C, sombras negras, negro tras Save/Load y 30 fps en el 99
- El programa del cartucho esta en RNC metodo 0x81 (trozos de 4 KiB) y se ejecuta en direcciones virtuales bajas (0x00100000): RomAnalyzer lo descomprime, baja las secciones y recoloca tablas de saltos; func_table y n64_function_matches admiten codigo bajo (TLB).
- osDestroyThread compilado con GCC no se reconocia: pantalla negra y sin sonido al empezar partido tras Save/Load (libultra_sig.h).
- Sombras de jugadores en negro macizo: mezcla color de niebla x alfa + memoria x (1-alfa) sin el color del combinador (rcp_hle, fog 5/6).
- QB 99 corre el doble a 60: NQ9 en la lista de 30 fps. QB 2000 se queda a 60 (hangtime y reloj van a tiempo real).
- Probado (31 arranques entre los dos): 99 a 30 fps (min 29.4); 2000 a 59.8 de media (min 55.6); sin silencios salvo el arranque. Audio no escuchado; sin regresion; Android/Quest solo sintaxis.
- PARA EL PASO 2: un cierre 0xC0000374 en cada juego (no se repitio con capturar_monton); QB 2000: parte del modulo de menus con saltos desfasados 0x10000 (no ejecutada), intro a 40 fps, y el dialogo de guardar se cierra con una sola A sobre Continue.

## 2026-12-30 - (187) World Cup 98: el programa del partido se recompila a C (compresion LZ de Electronic Arts)
- Motor y programas (menus, partido y un tercero) comprimidos con un LZ de EA con tabla en ROM 0x16940; el analizador no lo conocia y solo pillaba los menus en la captura del arranque: el partido iba por el interprete (1.8 M instr/s).
- RomAnalyzer: descompresor EA, deteccion generica de la tabla, datos del motor delante de cada modulo (tablas de saltos) y funciones solo apuntadas. 4010 -> 5343 funciones, 8 interpretadas, 0 sin cubrir.
- Probado (17 arranques): 60 fps en partido (bajada a 15 al empezar la repeticion del gol, la pide el juego con func_80099654(15)), sin silencios salvo el arranque, guarda en Controller Pak. No se probo cargar la partida.
- FIFA 99 y Knockout Kings 2000 comparten compresion: compilan (0 sin cubrir), arrancan con imagen y sin silencios; igual FIFA RTWC 98. Comprobarlos jugando en el paso 2 (grupo EA). Android/Quest no probados.

## 2026-12-31 - (188) Audio: cortes y chasquidos de GoldenEye, reverberacion de 1080 y remuestreo con la tabla del juego
- GoldenEye: su ABI1 usa rampas de volumen lineales (se le pregunta a su propio microcodigo sobre una copia de la memoria); AI_LEN contaba el bufer recien entregado como sonando (cola casi vacia, cortes de 60 ms). Comparado con el microcodigo: diferencia maxima 4/32767.
- 1080: el filtro usa solo la tabla nueva (Majora promedia con la anterior); tambien se pregunta al microcodigo. Las ordenes de audio salen identicas.
- Remuestreo: tabla de 4 puntos leida de los datos de cada microcodigo (antes cubica, hasta 3100/32767 de diferencia).
- Probado: 10 arranques entre los dos, sin cortes ni silencios. Por tocar el motor comun, SM64, MK64, Conker y RE2 tres minutos cada uno: 30/30/30 fps (RE2 120 en menus, igual que antes), sin silencios ni cierres; RE2 no paso del menu de partidas. Audio no escuchado; Android/Quest solo sintaxis.
- PENDIENTE: 1080 con 808 de 1431 funciones interpretadas (40 M instr/s), pasar a C. GoldenEye: columna azul de 3 px a la izquierda en algun fotograma (sin comparar).

## 2026-12-31 - (189) 1080 Snowboarding: los modulos USO se recompilan a C
- Solo el arranque es codigo fijo; el juego va en modulos reubicables USO de Nintendo (algunos en Yay0). Antes 808 de 1431 funciones interpretadas (49 M instr/s).
- El analizador los descomprime y enlaza; el C lee de memoria los campos que el juego reubica; ganchos de libultra por firma tambien en modulos (osYieldThread: 1 de cada 64 llamadas pasa por el planificador). Ahora 10 de 3591 interpretadas (cop0/cache), 0 sin cubrir.
- Probado: 2 min de carrera, unos 60 fps, sin silencios ni cierres (13 arranques con los de audio). Solo 1080 tiene la firma USO en las 293 ROM. Solo primera pista; guardado, Android y Quest sin probar. osJamMesg sigue sin gancho.

## 2026-12-31 - (190) Dark Rift: el suelo cerca de la camara no se pintaba
- Fast3D con niebla en un solo ciclo (G_RM_FOG_SHADE_A, othermode_L 0xCB024000): no lee memoria, es opaco; se mezclaba con el alfa de sombreado (0 cerca) y quedaban restos de cuadros anteriores (rcp_hle rdpState).
- Probado (19 arranques): combate a 60 fps (120 listas/s, reloj a tiempo real), sin silencios en combate ni cierres; no parece guardar. Sin prueba de 4 juegos (se hara junta al cerrar el paso 1).
- PARA EL PASO 2: microcodigo grafico Kronos (CRC 2BDCFC8A) va en el RSP emulado (10-20 M instr/s) aunque esta en la ROM; audio con una ventana que difiere del microcodigo (pico 789) sin aclarar; huecos en cargas y menus.

## 2026-12-31 - (191) Beetle Adventure Racing y Namco Museum 64; fin del paso 1
- LoadBlock redondea a 8 bytes (muescas en la carga de Beetle). VI que saca mas puntos que el ancho en memoria: lo que sobra en negro (Namco salia estirado). Galaga roto: los bucles de espera que escriben no cedian el turno (addSpinYields, n64_spin_yield_slow 1 de 256).
- Probado: Beetle 60 fps (12 arranques), Namco 60 fps (27). Con todos los cambios, SM64, MK64, Conker y RE2 tres minutos: 30/30/30/120 fps, sin silencios ni cierres, capturas iguales.
- Namco Pole Position: TIME y LAP avanzan 1.5 s por segundo real, parece el propio arcade (sin comprobar contra consola).
- PASO 1 terminado: 18 revisados; sin resolver Indiana Jones.

## 2026-12-31 - (192) Perfil grafico de fabrica por plataforma
- Windows: 4x + MSAA 2x. Android y Quest: 2x sin MSAA (menu_overlay.h, N64_WINDOWS). Los ajustes ya guardados en un equipo se respetan. Android/Quest solo sintaxis.

## 2026-12-31 - (193) Cierre 0xC0000374: winmm solo con un mando HID que no sea XInput; guarda en loadVertices
- Los volcados apuntan a dinput.dll (DIHid_CheckHidList escribe 104 bytes fuera de su lista), que winmm (joyGetPosEx) hace rehacer cada 20 s. NO reproducido: la rutina se ejecuta, pero hoy su lista esta vacia (ver_dinput.ps1 en build/tmp/trabajo/ag_heap). Corrige lo dicho en (179) sobre los mandos.
- win_main.inc: pollWinMM solo si Raw Input ve un joystick/gamepad que no sea XInput. Con un mando DirectInput generico seguiria expuesto (leerlo por HID y quitar winmm).
- rcp_hle loadVertices: v0 > 64 (con una lista mala daba la vuelta y escribia fuera).
- SM64, MK64, Conker y RE2 tres minutos: 30/30/30/120 fps, sin silencios ni cierres.

## 2026-12-31 - (194) Paso 2, tanda 1 (10 mas vendidos, 270 s por juego)
- NSME, NKTE, NGEE (2 ROM), CZLE, NALE, NPOE, NDOE, NDYE, NFXE, NBKE: sin cierres ni silencios, fps normales.
- A revisar contra referencia: Pokemon Stadium (fondo negro en la confirmacion de equipo), Diddy Kong Racing (triangulo negro a la derecha al entrar en zona), Banjo-Kazooie (suelo liso en la intro).

## 2026-12-31 - (195) Banjo-Kazooie (escena cortada por su proteccion) y Pokemon Stadium (fondo negro)
- Banjo lee la rutina del IPL3 en 0x800001D0/1D8: se copia entera (salvo los huecos de vectores); sin ella fijaba la camara en 750..1250 y faltaban personajes, casa y paisaje. Afecta a todos los CIC 6102/6103. Queda una segunda penalizacion (0x8038ABC0) sin investigar.
- Pokemon Stadium pinta el fondo 8 cuadros y despues solo 2D: si la tarea solo anade 2D a una imagen ya cubierta y la CPU no la toco, se conserva (rcp_hle addsToCoveredImage). Afecta a menus/pausas/fundidos 2D de cualquier juego.
- Diddy Kong Racing: el triangulo negro lo dibuja el propio juego (26-34 triangulos opacos negros al rozar una pared). Sin cambios.
- SM64, MK64, Conker, RE2: 30/30/30/120 fps, sin silencios ni cierres, capturas iguales. Repasar en el paso 2 juegos 6102 dados por raros pero buenos.

## 2026-12-31 - (196) Paso 2, tanda 2 (NPFE, NZSE, NEPE, NWRE, NYSE, CLBE, NSWE, NP3E, NPDE, NMWE; 270 s)
- Sin cierres ni silencios, sin fallos de imagen claros en capturas. NP3E se queda en "Registered Pokemon" (vacio, sin datos de Game Boy): sin probar combate. NPDE y NEPE con autoplay chocan contra paredes: poco revisados.

## 2026-12-31 - (197) Paso 2, letras A y B (30 juegos, 270 s)
- Los 30 compilan, arrancan y juegan sin cierres; capturas sin fallos claros. NB3E (Bust-A-Move 99): 2149 muestras de silencio (~45 ms) una vez. Autoplay se queda en menus en NJQE, NZOE y NOWE (sin partida probada).

## 2026-12-31 - (198) Paso 2, letras C a F (46 juegos, 270 s)
- Todos compilan y juegan sin cierres ni silencios. NCTE: 1 funcion sin cubrir. NDNE (Duke 64) 13 fps de media por las pantallas de texto.
- A reparar: Cruis n USA (pausa con fondo negro y linea de ruido), Command & Conquer (rectangulo negro en el video del informe). Autoplay se queda en menus en NDME (Doom 64) y NCUE: partida poco probada.

## 2026-12-31 - (199) Cruis n USA (pausa en negro) y Command & Conquer (hueco en el video)
- Cruis n USA guarda la carrera en la memoria del Z con G_LOADBLOCK (imagen de 1 texel de ancho) y la repone en la pausa: el ancho de linea sale ahora de la tesela (rcp_hle lineWidth, screenReadback, restoreRenderedImage). Afecta a cualquier juego que copie franjas de pantalla asi.
- Command & Conquer dibuja un cuadro negro mas alla del plano lejano (z/w 1,21) que el RSP descarta: pushTri descarta el triangulo con comparacion de Z y los tres vertices con z > 1,001 w. Si desaparece un cielo o fondo en otro juego, mirar aqui primero.
- Familias (180 s): SM64, MK64, Conker 30 fps, RE2 (menu) 120, Pokemon Stadium 30; sin silencios ni cierres; sintaxis arm64.
- Pendiente: Pokemon Stadium, en All ready el fondo y el panel rival desaparecen hacia los 100 s (igual con la plantilla anterior: el arreglo (195) era parcial).
