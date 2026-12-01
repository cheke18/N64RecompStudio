# Plantilla Meta Quest 2 / 3 (OpenXR)

Esto no es un proyecto completo: es lo que se superpone a `templates/android_ndk` al exportar para Meta Quest
(`exportAndroidProject` con destino Quest). El motor (`rcp_hle.cpp`, `audio_hle.cpp`, `menu_overlay.cpp`, `savestate.cpp`,
`main.cpp`, parches y trucos) es el mismo; aqui solo estan las diferencias:

| Archivo | Para que |
|---|---|
| `app/src/main/AndroidManifest.xml` | Categoria `com.oculus.intent.category.VR`, seguimiento de cabeza, manos opcional, cargador de OpenXR |
| `app/src/main/cpp/quest.h`, `quest_main.cpp` | Bucle OpenXR: pantalla curva flotante, rayo del menu, mandos Touch, apuntado |

`CMakeLists.txt` del motor compila `quest_main.cpp` (y define `N64_QUEST`) solo si el archivo existe.

El exportador anade ademas, desde `third_party/openxr` (se crea con `python scripts/preparar_openxr.py`):

- `app/src/main/cpp/openxr/include/` (cabeceras de Khronos)
- `app/src/main/jniLibs/arm64-v8a/libopenxr_loader.so` (cargador de Khronos)

Mandos Touch -> N64: A, B (tambien Y), gatillos = Z, agarre izquierdo = L, derecho = R, X = Start, stick izquierdo =
stick (pulsado: cruceta), stick derecho = botones C. El boton Menu del izquierdo abre el menu y el gatillo derecho hace
clic con el rayo. Apuntado por orientacion del mando derecho: sensor del pulgar, mantener el gatillo o desactivado
(menu > Pantalla VR).
