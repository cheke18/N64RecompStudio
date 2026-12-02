// Menu lateral deslizable (assets/menu_atlas.jpg): ajustes, estados guardados y reanudar / reiniciar.
// Todas las funciones se llaman desde el hilo de render. El menu no toca la emulacion: devuelve acciones.
#pragma once

#include <android_native_app_glue.h>

enum class MenuAction { None, Opened, Closed, SettingsChanged, SaveState, LoadState, Reset, CheatsChanged };
enum class MenuKey { Up, Down, Left, Right, Select, Back };

// Opacidad de fabrica de los controles tactiles. En Meta Quest no hay pantalla tactil: ocultos de fabrica
#ifdef N64_QUEST
constexpr int kDefaultPadOpacity = 0;
#else
constexpr int kDefaultPadOpacity = 35;
#endif
constexpr int kShownPadOpacity = 35;  // la que vuelve al pulsar "Mostrar"

struct MenuSettings {
    int padOpacity = kDefaultPadOpacity;  // controles tactiles, 0..100 (0 = ocultos y sin responder)
    int volume = 100;         // 0..100
    bool fullScreen = false;  // false = 4:3
    int slot = 0;             // ranura de estado elegida, 0..2
    int fpsLimit = 0;         // 30 o 60; 0 = el propio del juego
    // Meta Quest (se guardan con el resto, por juego): la pantalla flotante y el apuntado por orientacion
    int vrDistance = 35;      // 0..100 -> 1,0 a 5,0 m
    int vrSize = 40;          // 0..100 -> 1,0 a 6,0 m de ancho
    int vrCurve = 70;         // 0..100: 0 plana, 100 envuelve al espectador
    int aimMode = 0;          // 0 sensor del pulgar derecho, 1 mantener el gatillo derecho, 2 desactivado
    int aimSensitivity = 50;  // 0..100
    int vrOffsetY = 40;       // 0..100: 50 = sin desplazar; cada paso son 1,2 cm hacia arriba (mas) o abajo (menos)
    int vrOffsetX = 50;       // 0..100: 50 = centrada; a la derecha (mas) o a la izquierda
    int vrFollow = 0;         // 0 pantalla flotante en el espacio, 1 pegada a la cabeza (para jugar acostado)
};
constexpr int kMenuSlots = 3;

// Carga el atlas y los ajustes guardados en la carpeta de datos de la app
void menu_init(struct android_app* app);
const MenuSettings& menu_settings();
// Limite propio del juego (30 o 60) y si se puede cambiar (solo los proyectos con planificador marcan el ritmo)
void menu_set_frame_rate(int gameFps, bool adjustable);
bool menu_is_open();
void menu_close();

// Carpeta donde el usuario puede copiar mas trucos (se muestra en la pagina "Mods / Trucos")
void menu_set_cheat_folder(const char* folder);

// Texto de la linea de estado y descripcion de cada ranura ("vacia", fecha...)
void menu_set_status(const char* text);
void menu_set_slot_info(int slot, const char* text);

// Gesto del borde izquierdo y toques del panel. Devuelve true si el dedo `pointerId` es del menu.
bool menu_pointer_down(int pointerId, float x, float y, int width, int height, MenuAction& action);
bool menu_pointer_move(int pointerId, float x, float y, int width, int height, MenuAction& action);
bool menu_pointer_up(int pointerId, float x, float y, int width, int height, MenuAction& action);
void menu_pointer_cancel();

// Abrir / cerrar (tecla Atras, Select del mando) y navegacion con mando
MenuAction menu_toggle();
MenuAction menu_key(MenuKey key);

// true mientras haya algo nuevo que dibujar (animacion o cambios)
bool menu_needs_redraw();
// El contexto EGL se va a destruir: olvidar sus objetos
void menu_gl_lost();
// Dibuja el tirador o el panel sobre el cuadro actual
void menu_draw(int width, int height);
