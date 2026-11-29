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
  - `n64_os_recv_mesg` desbloquea colas criticas a 60 Hz (`spins == 16`): `0x8033B010` (`gSPTaskDoneQueue` -> `2u`), `0x8033B028` (`gGfxVblankQueue` -> `1u`), `0x8033AE08` (`gIntrMesgQueue` -> `0x66`/`0x68`), y `0x8033AF78` (`gDmaMesgQueue`).
- **Carga del segmento main (28-nov-2026):** `loadRomFromAssets` debe copiar con `g_rdram[(off+i)^3u]` (antes `memcpy` crudo dejaba la `.data` con bytes invertidos: `gAudioHeapSize` leia `0x50110300` y `audio_init` borraba toda la RAM en carrera con el hilo 5). Con el fix: el juego llega a `dma=41` y emite su primer frame.
- **Falso NMI corregido (28-nov-2026):** nunca enviar `0x68` a `gIntrMesgQueue` (`0x8033AE08`): es `MESG_NMI_REQUEST` y dejaba `gResetTimer=1`. Solo `0x66` (vblank).
- **BLOQUEO ACTUAL:** faltan en la recompilacion 14/61 handlers de `LevelCommandTable` (funciones hoja sin prologo, solo referenciadas por tabla): `8037E47C 8037E4FC 8037E620 8037E650 8037E780 8037EA18 8037EA70 8037EB98 8037F130 80380274 8037F920 8038024C 80380300 80380434`. `get_function` devuelve un `missing_lookup` silencioso; con `SLEEP` (`0x8037E47C`) `level_script_execute` entra en bucle infinito tras el primer frame (`gGlobalTimer` `0x8032D5D4` = 1). `sp/draws` suben solo por reenvios del HLE con DL fijas: NO son progreso del juego.
- **Segmento `.engine` y `LevelCommandTable`:**
  - `func_80248824` (`load_engine_code_segment`) recompilado nativamente en `funcs_70.c`.
  - Tabla `.data` de `.engine` (`0x00108624`..`0x00108A08`, `0x3E4` bytes) restaurada en `0x8038B8A4` (corregido 28-nov-2026: antes `0x8038B800`, desplazada 0xA4). Verificado: `sStackTop` (`0x8038B8B0`) = `0x8038BDA0` y `LevelCommandTable[0]` (`0x8038B8B8`) = `0x8037E2C4` (load_and_execute); cmd 0x3C = `0x80380434`. Solo se restaura si `0x8038B8B8 != 0x8037E2C4`.
- **Pipeline Grafico OpenGL ES 3.0 (`rcp_hle.cpp` / `main.cpp`):**
  - Captura continua de Display Lists Fast3D (`dl=0x80207D50`, `sp=361 draws=361`) con viewport centrado en relacion de aspecto **4:3**.
  - `SP_DMA` (`0x04040000`..`0x04040010`) conectado a `rcp_hle_write_dmem` y `rcp_hle_submit_task`.

## Proximo Paso Pendiente (Tras aprobar el plan de Ornith 1.5)
1. Verificar transicion de nivel post-intro (`dma >= 22`) con `mq == 0x8033AF78u` activo para confirmar captura de Display Lists 3D (`File Select` / `Castle Grounds`).
2. Revisar `rcp_hle.cpp` para decodificar geometria 3D con matriz MVP y texturas RGBA16/CI4/CI8.
## Entorno Activo y Flujo Rapido de Compilacion / Prueba
- **Emulador Android activo:** Hay un emulador Android conectado y listo via `E:\Programs\sdk\platform-tools\adb.exe` (IMPORTANTE: `adb` NO esta en el PATH global; invocar siempre `& "E:\Programs\sdk\platform-tools\adb.exe"` o anteponer `$env:PATH = "E:\Programs\sdk\platform-tools;" + $env:PATH`) (paquete `com.n64recomp.nsme`).
- **Compilacion rapida sin GUI (~9s):** Tras editar `templates/android_ndk/app/src/main/cpp/main.cpp` o `rcp_hle.cpp` y copiarlo a `build/Release/android_projects/NSME/app/src/main/cpp/`, compilar directamente por CLI sin regenerar ni limpiar nada:
  `cd E:\Programs\N64RecompStudio\build\Release\android_projects\NSME; & "C:\Users\cheke\.gradle\wrapper\dists\gradle-9.9.1-bin\dol8b552jwt4yhd7ihm3iahwb\gradle-9.9.1\bin\gradle.bat" assembleDebug --offline --build-cache --max-workers=4`
- **Instalacion y verificacion en emulador activo:**
  - APK generado: `build\Release\android_projects\NSME\app\build\outputs\apk\debug\app-debug.apk`
  - Instalar y leer log: `adb install -r <apk> && adb logcat -c && adb shell monkey -p com.n64recomp.nsme -c android.intent.category.LAUNCHER 1 && adb logcat -s N64RecompPort`
