// Destino Meta Quest (OpenXR): la pantalla de la N64 y el menu se dibujan con el mismo codigo que en Android
// (renderFrame de main.cpp) en una textura que el compositor muestra como una pantalla curva flotante.
#pragma once

#include <EGL/egl.h>
#include <android_native_app_glue.h>
#include <cstdint>

// Inicia OpenXR con el contexto EGL ya creado. false: no hay runtime OpenXR o visor; la app sigue como Android normal
bool quest_init(struct android_app* app, EGLDisplay display, EGLConfig config, EGLContext context);
bool quest_active();
// OpenXR dibuja con su propio contexto actual: lo recupera (la ventana de Android puede quitarselo)
void quest_make_current();
// Un cuadro: eventos, espera al visor, dibujo con `render(ancho, alto)` (deja el cuadro en el framebuffer enlazado) y entrega
void quest_frame(void (*render)(int width, int height));
void quest_shutdown();

// Lo que quest_main.cpp necesita de main.cpp (esta definido alli)
extern "C" {
void n64_xr_pad(uint16_t buttons, int8_t stickX, int8_t stickY);  // mandos Touch -> puerto 1
void n64_xr_menu_toggle(void);                                   // boton Menu del mando izquierdo
int n64_xr_menu_capturing(void);                                 // 1 mientras el menu espera un boton para asignarlo
void n64_xr_menu_capture_pad(int padInput);                      // asigna ese boton (PadInput de menu_overlay.h)
void n64_xr_menu_key(int direction);                             // 1 arriba, 2 abajo, 3 izquierda, 4 derecha
void n64_xr_menu_pointer(int phase, float x, float y, int width, int height);  // 0 pulsa, 1 mueve, 2 suelta (pixeles)
}
