# CLAUDE.md — N64RecompStudio (Manual Maestro Multi-Hilo)

## 1. Reglas de Memoria y Repositorio
- **Repositorio activo:** `E:\Programs\N64RecompStudio` (rama `main`). Nunca trabajes en worktrees temporales ni dupliques el proyecto.
- **Prioridad actual:** Llevar todo el catálogo de N64 al 100% funcional en **Windows (`.exe`)** antes de volver a Android/Quest (en Android/Quest basta verificar sintaxis arm64 si se toca código compartido).
- **Memoria viva (`Agent_Memory.md`):** Lee solo las últimas 150 líneas de `Agent_Memory.md` al iniciar para conocer el estado reciente. Al terminar cada arreglo validado, **AÑADE** un bloque fechado al final. **NUNCA** borres, resumas ni sobrescribas entradas anteriores.

## 2. Estrategia Multi-Hilo y Ahorro de Tokens (OBLIGATORIO)
1. **Delegación a subagentes en paralelo:** Usa subagentes (`Task` / `Explore`) para tareas pesadas o ruidosas:
   - Ejecutar compilaciones y lotes de regresión en paralelo (`NSME`, `NGEE`, `NFXE`, `NKTE`).
   - Analizar volcados largos (`n64port.log`, desensamblados MIPS, `lote_windows.jsonl`).
   - Cada subagente debe devolver al hilo principal **únicamente** un resumen ejecutivo de 3–5 líneas (FPS, estado de audio, causa raíz o confirmación de verde). Nunca vuelques logs crudos de cientos de líneas en el hilo principal.
2. **Regresión inteligente por impacto:**
   - Si solo modificaste **heurísticas del exportador/analizador** (`RomAnalyzer.cpp`, `AndroidExporter.cpp`, `RecompilerEngine.cpp`) o **diagnósticos**, valida con el juego objetivo + 2 juegos rápidos (`NGEE`, `NSME`).
   - Ejecuta la **regresión completa de 4 juegos** (`NSME`, `NGEE`, `NFXE`, `NKTE`) en paralelo vía subagente **solo cuando modifiques el runtime compartido** (`main.cpp`, `guest_sched.cpp`, `rcp_hle.cpp`, `audio_hle.cpp`, `mips_interp.cpp`, `rsp_lle.cpp`).
3. **Cero trabajo redundante:** No re-explores el repositorio entero ni repitas diagnósticos ya cerrados en `Agent_Memory.md`.

## 3. Reglas de Operación y Protección de SSD
1. **Edición quirúrgica:** Nunca sobrescribas archivos completos ni toques `third_party/N64Recomp` o macros `MEM_*`/`CVT_L_D` de `recomp.h`. Aplica soluciones genéricas (nunca hacks por GameID salvo ajustes documentados de hardware/ciclo).
2. **Sincronización de plantillas:** Cualquier cambio en `templates/android_ndk/`, `templates/windows/` o `templates/quest_openxr/` debe reflejarse en `build/Release/templates/` (`cmake --build build --config Release`).
3. **Limpieza obligatoria de SSD:** Elimina siempre los subdirectorios residuales de prueba (`build/Release/win_out/_lote/*`) al cerrar cada bloque.
4. **Autonomía total:** Avanza por bloques de forma continua sin detenerte a pedir permiso entre pasos; detente solo ante comandos destructivos fuera del flujo.
5. **Volumen:** todos los juegos arrancan al 50 % (nunca al 100 %), en las pruebas y en los ports del usuario; no reponer el volumen guardado (`menu_overlay`).

## 4. Arquitectura y Herramientas Rápidas
- **Compilar estudio/CLI:** `cmake --build build --config Release`
- **Pruebas Windows:** `python scripts/probar_windows.py` (`--ids <ID1,ID2>`, `--plantilla`, `--limite 1500`). Verifica siempre capturas, `fps_juego` y `draws` (la métrica "imagen" sola puede marcar ruido o pantalla negra).
- **Depuración (solo en copia `_dbg`, nunca en plantillas):** `python scripts/muestrear_hilos.py --pila`, muestreo de `pc` en `mips_interp.cpp` (>100 M instr/s), o revisión de datos IPL3 (`osCicId`, DMEM, IMEM). Mantener `scheduleDpInterrupt` solo en listas dibujadas, nunca en `rsp_lle.cpp`.
- **Dispositivos ADB (`E:\Programs\sdk\platform-tools\adb.exe`):** Tablet Samsung y Meta Quest 2, números de serie con `adb devices` (el Quest no se toca salvo indicación explícita).
