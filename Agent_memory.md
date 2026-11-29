# Agent_Memory.md — N64RecompStudio (SM64 Android NDK Port)

## Reglas Estrictas de Operacion y Proteccion de SSD
1. **Prohibido regenerar o duplicar proyectos masivos sin permiso:** Nunca ejecutar `Recompilar ROM` ni `Exportar Proyecto Android NDK` si `build/Release/android_projects/NSME` ya existe, salvo peticion explicita.
2. **Edicion quirurgica:** Editar exclusivamente archivos fuente en `templates/android_ndk/app/src/main/cpp/` y copiar solo el archivo modificado a `build/Release/android_projects/NSME/app/src/main/cpp/` para compilaciones incrementales (~9s).
3. **Control de espacio en disco:** No crear copias de respaldo de carpetas completas, ni logs infinitos en disco, ni caches adicionales de Gradle/CMake.
4. **Modo Planificacion:** Ante cambios estructurales o de renderizado/audio, presentar primero un plan breve y esperar aprobacion antes de modificar codigo.

## Estado Actual del Proyecto (Verificado)
- **Boot & Hilos OS N64 (`main.cpp`):**
  - `BOOTPROC` (`0x80246DF8`) inicia hilos `1`, `0`, `3`, `4` (audio) y `5` (`thread5_game_loop` en `0x80248AF0`).
  - `n64_os_pi_start_dma` entrega confirmacion inmediata a `ioMesg->hdr.retQueue` (`+0x04`).
  - `n64_os_recv_mesg` desbloquea colas criticas a 60 Hz (`spins == 16`): `0x8033B010` (`gSPTaskDoneQueue` -> `2u`), `0x8033B028` (`gGfxVblankQueue` -> `1u`), `0x8033AE08` (`gIntrMesgQueue` -> solo `0x66`) y `0x8033B140` (`0`).
  - `pulseOsEventQueues` solo escribe en colas con un hilo esperando AHORA (hay colas en la pila; escribir en las antiguas corrompia las display lists).
- **Carga del segmento main (28-nov-2026):** `loadRomFromAssets` debe copiar con `g_rdram[(off+i)^3u]` (antes `memcpy` crudo dejaba la `.data` con bytes invertidos: `gAudioHeapSize` leia `0x50110300` y `audio_init` borraba toda la RAM en carrera con el hilo 5). Con el fix: el juego llega a `dma=41` y emite su primer frame.
- **Falso NMI corregido (28-nov-2026):** nunca enviar `0x68` a `gIntrMesgQueue` (`0x8033AE08`): es `MESG_NMI_REQUEST` y dejaba `gResetTimer=1`. Solo `0x66` (vblank).
- **Arranque como el hardware:** IPL3 copia solo 1 MiB; se borra la BSS segun `entry.s` (`0x8033A580` + `0x2CEE0`). `ctx.f_odd` DEBE apuntar a `&ctx.f0.u32h` (antes un global de 4 bytes: corrupcion de memoria y constantes `double` rotas).
- **Funciones recuperadas (28-nov-2026):** `RomAnalyzer.cpp` tiene segunda pasada (SM64 US): destinos `jal` con retornos tempranos, funciones apuntadas por tablas, split falso en `.engine` y seccion `.intro_geo` (`0x8016F000`, ROM `0x21F4C0`). Excluye funciones de hardware.
- **Exportacion reproducible (28-nov-2026, verificada en carpeta temporal):** recompilacion + exportacion generan las mismas 4111 funciones que NSME (0 cuerpos distintos) y los mismos 8 ganchos. Las > 400 instrucciones (25), que `third_party/N64Recomp/build/Release` descarta en silencio, las recupera `RecompilerEngine.cpp` (`funcs_large.c`) con `third_party/N64Recomp/build_dbg/Debug/N64Recomp.exe` (destinos JAL como `[patches] stubs`). DEPENDENCIA fuera de git: sin ese binario quedan sin recompilar (ADVERTENCIA en el log). En NSME las funciones del menu se anadieron a mano en `recomp/funcs_menu.c/.h`.
- **OJO:** `exportAndroidProject` y `recompileRom` BORRAN su carpeta de destino. Para probar, exportar a una carpeta temporal, nunca sobre NSME.
- **Ganchos del exportador (limpios):** `send_display_list` `0x80246C10`, `osCreateThread` `0x803226B0`, `osRecvMesg` `0x80322800`, `osSendMesg` `0x80322C20`, `osPiStartDma` `0x80324460`, `osContInit` `0x80323CC0`, `osContStartReadData` `0x80323A60`, `osContGetReadData` `0x80323B24`.
- **Mando (main.cpp):** HLE de los tres `osCont*`; overlay N64 completo (stick +-80, A, B, Z, Start, L, R, 4 botones C y cruceta D-Pad de 8 direcciones) con un unico layout (`padLayout` + `dpadGeometry`) para dibujar y tocar, multitactil. Columna izquierda: L, cruceta, Z, stick; no tapa la imagen 4:3 en pantallas ~20:9 o mas anchas (margen 0.38 u). Los 14 controles (D-Pad, L, Z, R, C) verificados en el emulador por los bits que lee el juego. `func_80248824` es en realidad `init_controllers`.
- **Sprites del mando (28-nov-2026):** los controles se dibujan con `assets/controls_atlas.png` (en realidad un JPEG 864x1152 con extension .png; coordenadas en `kSprites`). Se carga por `AAssetManager` + JNI `BitmapFactory.decodeStream`; el fondo (conectado al borde, brillo < 56) se vuelve transparente con alfa segun el brillo (sin halo sobre la imagen). El atlas no trae icono de Start (capuchon tenido de rojo + triangulo) y trae el capuchon dibujado sobre la base: `buildAtlas` lo copia a un hueco libre y rellena la base. Pulsado = mas brillante. Copiar tambien `assets/` al sincronizar plantillas. Los 17 controles verificados por los bits que lee el juego (el log `PAD leido` se corta a las 60 entradas por proceso: reiniciar la app antes de probar).
- **ESTANDAR DE PLANTILLA: controles texturizados (28-nov-2026):** todo port Android que genere `N64RecompStudio.exe` incluye por defecto los botones con textura. `exportAndroidProject` copia la plantilla completa (`copyDirectoryRecursive`, solo omite `.gradle`/`build`/`.cxx`), asi que `assets/controls_atlas.png` llega a `app/src/main/assets/` sin codigo adicional (verificado con una exportacion en carpeta temporal). El exe usa `build/Release/templates/`, que `cmake --build build --config Release` actualiza desde `templates/` en cada ejecucion, aunque no vuelva a enlazar (comprobado). No quitar el atlas ni volver al dibujo geometrico.
- **Menu recompilado:** `.menu` = `0x8016F000`..`0x80177710` (ROM `0x21F4C0`). Verificado: titulo -> Start -> selector de archivos -> intro -> jardines del castillo con Mario en movimiento.
- **goddard sin recompilar** (desde `0x80177710`): `load_mario_head` (`0x8037ED48`) se salta avanzando `sCurrentCmd`; las llamadas indirectas devuelven una display list vacia en `0x80700000` (y un valor != 0: cuidado si un script lo interpreta).
- **Segmento `.engine` y `LevelCommandTable`:**
  - `func_80248824` (`load_engine_code_segment`) recompilado nativamente en `funcs_70.c`.
  - Tabla `.data` de `.engine` (`0x00108624`..`0x00108A08`, `0x3E4` bytes) restaurada en `0x8038B8A4` (corregido 28-nov-2026: antes `0x8038B800`, desplazada 0xA4). Verificado: `sStackTop` (`0x8038B8B0`) = `0x8038BDA0` y `LevelCommandTable[0]` (`0x8038B8B8`) = `0x8037E2C4` (load_and_execute); cmd 0x3C = `0x80380434`. Solo se restaura si `0x8038B8B8 != 0x8037E2C4`.
- **Pipeline Grafico OpenGL ES 3.0 (`rcp_hle.cpp` / `main.cpp`):**
  - Solo display lists reales (via `send_display_list`); eliminados los reenvios con direcciones fijas. Viewport **4:3**.
  - Paso 1 (MVP, profundidad, culling, luces) y Paso 2 (TMEM, `SETTIMG`/`SETTILE`/`LOADBLOCK`/`LOADTILE`/`LOADTLUT`, RGBA16/32, CI4/CI8, IA4/8/16, I4/8, cache, combinador RDP de 1 ciclo, blend y recorte alfa) VERIFICADOS en logo y pantalla de titulo. Solo RGBA16 e IA8 se han visto en pantalla; CI y el resto sin probar.
  - `SP_DMA` (`0x04040000`..`0x04040010`) conectado a `rcp_hle_write_dmem` y `rcp_hle_submit_task`.

## Proximo Paso Pendiente (planificar antes de tocar)
1. `G_TEXRECT` sin implementar: faltan textos y HUD (selector de archivos sin nombres).
2. Rendimiento ~11 cuadros por segundo en los jardines.
3. EEPROM (guardado) y audio sin implementar.
4. Sin comprobar: multitactil (varios dedos a la vez). B invade el borde derecho de la imagen y Start queda sobre ella.

## Entorno Activo y Flujo Rapido de Compilacion / Prueba
- **Emulador Android activo:** Hay un emulador Android conectado y listo via `E:\Programs\sdk\platform-tools\adb.exe` (IMPORTANTE: `adb` NO esta en el PATH global; invocar siempre `& "E:\Programs\sdk\platform-tools\adb.exe"` o anteponer `$env:PATH = "E:\Programs\sdk\platform-tools;" + $env:PATH`) (paquete `com.n64recomp.nsme`).
- **Compilacion rapida sin GUI (~9s):** Tras editar `templates/android_ndk/app/src/main/cpp/main.cpp` o `rcp_hle.cpp` y copiarlo a `build/Release/android_projects/NSME/app/src/main/cpp/`, compilar directamente por CLI sin regenerar ni limpiar nada:
  `cd E:\Programs\N64RecompStudio\build\Release\android_projects\NSME; & "C:\Users\cheke\.gradle\wrapper\dists\gradle-9.9.1-bin\dol8b552jwt4yhd7ihm3iahwb\gradle-9.9.1\bin\gradle.bat" assembleDebug --offline --build-cache --max-workers=4`
- **Instalacion y verificacion en emulador activo:**
  - APK generado: `build\Release\android_projects\NSME\app\build\outputs\apk\debug\app-debug.apk`
  - Instalar y leer log: `adb install -r <apk> && adb logcat -c && adb shell monkey -p com.n64recomp.nsme -c android.intent.category.LAUNCHER 1 && adb logcat -s N64RecompPort`
