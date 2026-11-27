# N64RecompStudio — Memoria Técnica y Estado del Proyecto

## 1. Arquitectura General
- **Host / Herramienta Desktop (Windows C++20 + ImGui + DirectX 11)**:
  - `src/RomAnalyzer.cpp`: Detecta automáticamente `.z64` / `.n64` / `.v64`, normaliza a Big Endian (`.z64`), lee cabecera (`gameId`, `entryPoint`), escanea funciones MIPS con prólogo `addiu $sp, $sp, -N` **y** destinos directos `jal` (incluyendo funciones leaf sin stack) hasta 4 MB (`0x401000`), y soporta secciones overlay como `.engine` de Super Mario 64 (`rom=0x000F5580 -> vram=0x80378800, size=0x13490`).
  - `src/RecompilerEngine.cpp`: Ejecuta `third_party/N64Recomp/build/Release/N64Recomp.exe` generando `funcs_*.c`, `funcs.h` y `normalized.z64`.
  - `src/AndroidExporter.cpp`:
    - Copia plantilla Android NDK (`templates/android_ndk/`) y archivos recompilados a `app/src/main/cpp/recomp/`.
    - Reemplaza accesos directos `MEM_W`/`MEM_H`/`MEM_B`/`MEM_HU`/`MEM_BU` por helpers seguros (`n64_mem_read*` / `n64_mem_write*`) con interceptación MMIO (`0x04000000`–`0x1FC00800`) y protección de límites RDRAM (`8 MB`).
    - Inyecta hooks HLE universales por firma de instrucciones MIPS para `libultra`:
      - `osCreateThread` -> `n64_on_os_create_thread` (lanza cada `OSThread` del juego en su propio `std::thread` con stack y contexto independiente).
      - `osRecvMesg` / `osSendMesg` -> `n64_os_recv_mesg` / `n64_os_send_mesg` (colas de mensajes thread-safe con pulso VBlank de 60 Hz sin divisiones por cero `break 7`).
      - `osPiStartDma` -> `n64_os_pi_start_dma` (transferencias DMA cartucho -> RDRAM con endianness `^ 3` y validación de rango `[0x80000000, 0x80800000)`).
    - Genera `func_table.c` (búsqueda binaria por VRAM) y `missing_stubs.c` (excluyendo prefijos `n64_*` y `rcp_*`).
    - Actualiza `AndroidManifest.xml` con título de la ROM y orientación horizontal (`sensorLandscape`), `settings.gradle` y `app/build.gradle`.
  - `src/ApkBuilder.cpp`: Compila con Gradle (`assembleDebug` o `assembleRelease` con firma `jarsigner` / `apksigner`) y genera `build/Release/apk_out/<GAMEID>.apk`.

## 2. Runtime Nativo Android (`templates/android_ndk/app/src/main/cpp/`)
- **`main.cpp`**:
  - `NativeActivity` + `EGL` + `OpenGL ES 3.0`.
  - Lee `normalized.z64` desde `AAssetManager`, detecta el `bootproc` real saltando el stub de cabecera (`0x80000400` -> `JR r10` / `lui+addiu` como `0x80246DF8` en SM64) manteniendo la carga en RDRAM alineada a `rawEp2`.
  - Manejador `SIGSEGV` / `SIGBUS` (`sigsetjmp` / `siglongjmp`) para evitar cierres abruptos.
  - Emulación MMIO (`VI` a 60 Hz, `MI_INTR`, `PI DMA`, `SI/PIF` boot handshake `0x1FC007FC`, `SP_DMEM` / `SP_DRAM_ADDR` / `SP_STATUS`).
  - Controles táctiles en pantalla (stick analógico izquierdo + botones A, B, Z, Start) mapeados al registro de mando N64.
- **`rcp_hle.h` / `rcp_hle.cpp`**:
  - Intérprete HLE de microcódigos **Fast3D / F3DEX / F3DEX2** y **RDP** sobre **OpenGL ES 3.0** (`G_VTX`, `G_TRI1`, `G_TRI2`, `G_QUAD`, `G_MTX`, `G_POPMTX`, `G_DL`, `G_ENDDL`, `G_SETPRIMCOLOR`, `G_SETENVCOLOR`, `G_FILLRECT`, `G_SETTIMG`, `G_LOADBLOCK`, `G_SETTILE`, `G_TEXTURE`).
  - Renderiza el framebuffer N64 en quad fullscreen con shader GLSL y superpone los controles táctiles.

## 3. Estado Actual Verificado en Emulador (`Pixel_7-N64_tests`)
- **ROM probada**: `Super Mario 64 (USA).z64` (`NSME`).
- **Compilación**: 3,832 funciones analizadas -> 75 archivos C recompilados -> `NSME.apk` compilado y ejecutado en `arm64-v8a` con **`fault=0`**.
- **Ejecución verificada en `logcat -s N64RecompPort`**:
  - `BOOTPROC (JR r10) = 0x80246DF8` ejecutado.
  - Los 5 hilos reales de Super Mario 64 arrancan y corren en paralelo:
    - `id=1` (`0x80246CF0` `thread1_idle`)
    - `id=0` (`0x80328590` `vi_manager`)
    - `id=3` (`0x802469B8` `thread3_main`)
    - `id=4` (`0x80249500` `thread4_sound`)
    - `id=5` (`0x80248AF0` `thread5_game_loop`)
  - `osPiStartDma` ejecutó 38 transferencias válidas desde la ROM hacia RDRAM (`0x80378800` `.engine`, niveles, texturas) sin corromper la pila.
  - `thread5_game_loop` (`0x80248AF0`) ya ejecuta el bucle principal del juego a 60 FPS (`display_and_vsync` `0x80248090` -> llama a `func_80246c10` = `send_display_list(&gGfxPool->spTask)`).

## 4. Próximo Paso Inmediato (Siguiente Sesión)
1. Inspeccionar **`func_80246c10`** (`send_display_list(&gGfxPool->spTask)` en `build/Release/recomp_out/NSME/funcs_0.c`) para ver por qué la tarea `OSTask*` enviada en `ctx->r4` (`$a0`) aún no dispara `rcp_hle_submit_task` (`sp=0, draws=0`).
2. Conectar directamente `OSTask*` (`ctx->r4` en `send_display_list` / `osSpTaskLoad` / `osSpTaskStartGo`) a `rcp_hle_submit_task(rdram, taskAddr)` y disparar `MI_INTR` (`SP | DP`) para que las Display Lists 3D de Super Mario 64 se dibujen en OpenGL ES 3.0.
3. Verificar texturas CI4/CI8/RGBA16/IA8 y profundidad Z-buffer en `rcp_hle.cpp`, y probar otras ROMs (`NGEE` GoldenEye, Zelda OoT, Mario Kart 64).
