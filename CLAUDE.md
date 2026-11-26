# AGENT_MEMORY.md - N64RecompStudio

## REGLAS CRITICAS DE PROTECCION (NO ROMPER EL PIPELINE)
1. **NO sobrescribir archivos existentes completos** (`src/main.cpp`, `src/AndroidExporter.cpp`, `templates/android_ndk/app/src/main/cpp/recomp.h`). Aplicar solo cambios incrementales y verificados.
2. **NO tocar `third_party/N64Recomp` ni `recomp.h` en las macros `MEM_*` o `CVT_L_D`**: ya resuelven MMIO (`n64_mem_read*`/`n64_mem_write*`), `missing_stubs.c` y `func_table.c` para ROMs comerciales.
3. **Sincronizar siempre plantillas**: cualquier cambio en `templates/android_ndk/` debe copiarse tambien a `build/Release/templates/android_ndk/`.
4. **Verificar compilacion** tras cada cambio con: `cmake --build build --config Release`.

---
## Estado del Proyecto (Actualizado: Noviembre 2026)

**N64RecompStudio** es una herramienta de escritorio C++17 (Win32 + DirectX 11 + Dear ImGui) que analiza ROMs de Nintendo 64 (`.z64`, `.n64`, `.v64`), detecta funciones MIPS automáticamente, las recompila estáticamente a código C mediante el motor `N64Recomp` integrado y genera/compila proyectos nativos Android NDK (`arm64-v8a`) listos para instalar como `.apk`.

---

## Hitos Completados

### 1. Interfaz de Escritorio (`src/main.cpp`)
- **Selección y normalización de ROMs**: soporte nativo `.z64`, `.v64` (byte-swapped) y `.n64` (word-swapped) con filtro `GetOpenFileNameA` robusto.
- **3 Paneles Redimensionables**: divisores arrastrables (`VSplitter` ↔ y `HSplitter` ↕) entre el panel de controles izquierdo, la tabla virtualizada de funciones MIPS (`ImGuiListClipper`) y la consola de salida inferior.
- **Consola por Etapas con Colores y Resumen**:
  - Colores diferenciados por etapa (`Etapa 1: Carga ROM`, `Etapa 2: Recompilar a C`, `Etapa 3: Exportar Android`, `Etapa 4: Compilar APK` y rojo para errores).
  - Botones `Copiar Ultima Etapa`, `Copiar Todo` y `Limpiar`.
  - Logs resumidos cuando la exportación y compilación Gradle terminan sin errores (mostrando salida completa únicamente si hay fallo).

### 2. Motor de Recompilación Estática (`src/RecompilerEngine.cpp` + `third_party/N64Recomp`)
- Generación dinámica de archivo de símbolos en formato TOML compatible con `N64Recomp::Context::from_symbol_file`.
- Manejo seguro de funciones con saltos fuera de rango o bloques no estándar sin colgar el hilo de compilación.
- Probado y compilado con éxito en ROMs comerciales reales: **GoldenEye 007 (`NGEE.apk`)**, **Super Mario 64 (`NSME.apk`)**, **Perfect Dark (`NPDE.apk`)** y **Resident Evil 2 (`NERE.apk`)**.

### 3. Exportador y Compilador Android NDK (`src/AndroidExporter.cpp`)
- **Generación automática de `recomp/missing_stubs.c`**: detecta todas las funciones declaradas en `funcs.h` o llamadas como `static_0_XXXXXXXX` que fueron omitidas durante la recompilación y genera stubs vacíos para evitar errores de enlazado (`ld: error: undefined symbol`).
- **Generación automática de `recomp/func_table.c`**: construye una tabla ordenada por dirección VRAM (`0x8000XXXX`) e implementa `get_function(int32_t vram)` con búsqueda binaria `O(log n)` para llamadas indirectas (`jalr`) y arranque desde `entryPoint`.
- **Redirección segura de accesos a memoria (`MEM_W` / `MEM_H` / `MEM_B`)**: convierte escrituras y lecturas en `recomp.h` y `funcs_*.c` hacia `n64_mem_read*` / `n64_mem_write*` (`n64_mmio.h`).
- **Compilación Gradle automatizada**: soporta firma Debug automática o firma Release con `.jks` y copia el resultado a `apk_out/<GAMEID>.apk`.

### 4. Runtime Nativo Android (`templates/android_ndk/app/src/main/cpp/`)
- **Hilo de CPU MIPS protegido**: lee el `entryPoint` real desde `assets/normalized.z64` (`offset 0x08`), carga el payload en `g_rdram` (16 MB alineados) y ejecuta `entryFn(g_rdram, &ctx)` con protección `SIGSEGV`/`SIGBUS` mediante `sigaction` + `sigsetjmp`.
- **Emulación MMIO (`n64_mmio.h` + `main.cpp`)**:
  - **PI DMA (`0x04600000`)**: transfiere bloques reales desde `normalized.z64` hacia `g_rdram` al escribir `PI_WR_LEN` (`0x0460000C`) y dispara `MI_INTR_PI`.
  - **VI (`0x04400000`)**: actualiza `g_viOrigin` y `g_viWidth`, responde `VI_CURRENT` sincronizado a 60 Hz y dispara `MI_INTR_VI`.
  - **SI / PIF (`0x04800000`)**: escribe el estado de botones y stick analógico del mando P1 en `g_rdram` durante el DMA de lectura PIF.
  - **SP / DP (`0x04040010` / `0x0410000C`)**: reporta estado listo y dispara interrupciones `MI_INTR_SP` / `MI_INTR_DP`.
- **Renderizado EGL / OpenGL ES 3.0 + Controles Táctiles Vectoriales**:
  - Viewport 4:3 centrado para el framebuffer del juego.
  - Controles táctiles dibujados a resolución nativa del dispositivo (stick analógico izquierdo móvil + botones A, B y Start funcionales).

---

## Próximos Pasos (Hoja de Ruta)

1. **Capa 3 — Intérprete HLE de Display Lists 3D (`rcp_hle.h` / `rcp_hle.cpp`)**:
   - Interceptar el envío de `OSTask` al RSP (`SP_STATUS_REG` `0x04040010`) y leer `DMEM` (`0x04000FC0`) para obtener `data_ptr` y `data_size` de la Display List en `g_rdram`.
   - Implementar comandos gráficos Fast3D / F3DEX / F3DEX2 sobre OpenGL ES 3.0: `G_FILLRECT`, `G_TEXRECT`, `G_VTX`, `G_MTX`, `G_TRI1`, `G_TRI2`, `G_SETTIMG` y decodificación de texturas RGBA16 / CI8 / IA8.
2. **Emulación de Hilos `libultra` y Audio AI**:
   - Enlazar las colas de mensajes `osRecvMesg` / `osSendMesg` con las interrupciones `MI_INTR` y conectar salida de audio OpenSL ES / AAudio desde `AI_DRAM_ADDR` (`0x04500000`).
3. **Exportador Nativo de Windows (`.exe`)**:
   - Añadir botón `Exportar Proyecto Windows (.exe)` en `src/main.cpp` con plantilla SDL2 + OpenGL 3.3 y compilación directa con CMake/MSVC.


---

## Respaldo y Control de Versiones (Git / GitHub)

- **Usuario GitHub**: `cheke18` (`bb8eagl@gmail.com`)
- **Repositorio**: `https://github.com`

### Comandos de Checkpoint y Sincronización
```powershell
git config --global user.name "cheke18"
git config --global user.email "bb8eagl@gmail.com"
git add AGENT_MEMORY.md CLAUDE.md src/ templates/ CMakeLists.txt
git commit -m "Checkpoint: avance N64RecompStudio"
git push -u origin main
```

### Recuperación Rápida ante Cambios Rotos
```powershell
git checkout -- .
```
