// Menu lateral deslizable (assets/menu_atlas.jpg): ajustes, estados guardados y reanudar / reiniciar.
// Todas las funciones se llaman desde el hilo de render. El menu no toca la emulacion: devuelve acciones.
#pragma once

#include <android_native_app_glue.h>
#include <cstdint>

enum class MenuAction { None, Opened, Closed, SettingsChanged, SaveState, LoadState, Reset, CheatsChanged };
enum class MenuKey { Up, Down, Left, Right, Select, Back };

#ifdef N64_QUEST
constexpr int kDefaultPadOpacity = 0;
#else
constexpr int kDefaultPadOpacity = 35;
#endif
constexpr int kShownPadOpacity = 35;

// Codigos unificados de entrada fisica de mando (DualSense / Xbox / WinMM)
enum PadInput : int {
    PAD_NONE = 0,
    PAD_SOUTH,      // Cruz (PS) / A (Xbox)
    PAD_EAST,       // Circulo (PS) / B (Xbox)
    PAD_WEST,       // Cuadrado (PS) / X (Xbox)
    PAD_NORTH,      // Triangulo (PS) / Y (Xbox)
    PAD_L1,
    PAD_R1,
    PAD_L2,
    PAD_R2,
    PAD_START,      // Options / Start
    PAD_SELECT,     // Create / Back
    PAD_L3,
    PAD_R3,
    PAD_DPAD_UP,
    PAD_DPAD_DOWN,
    PAD_DPAD_LEFT,
    PAD_DPAD_RIGHT,
    PAD_RS_UP,
    PAD_RS_DOWN,
    PAD_RS_LEFT,
    PAD_RS_RIGHT,
    PAD_INPUT_COUNT
};

enum N64BindSlot : int {
    BIND_A = 0,
    BIND_B,
    BIND_Z,
    BIND_START,
    BIND_L,
    BIND_R,
    BIND_C_UP,
    BIND_C_DOWN,
    BIND_C_LEFT,
    BIND_C_RIGHT,
    BIND_D_UP,
    BIND_D_DOWN,
    BIND_D_LEFT,
    BIND_D_RIGHT,
    BIND_COUNT
};

struct ControlBinding {
    int pad = PAD_NONE;      // principal mando
    int padAlt = PAD_NONE;   // secundario mando (ej. B = Cuadrado o Circulo, Z = L2 o R2)
    int vk = 0;              // tecla Windows (WPARAM)
};

struct ControlMap {
    ControlBinding slots[BIND_COUNT];
};

// Botones de N64 (bits de osContPad) que activan las entradas fisicas pulsadas (bit n = PadInput n)
inline uint16_t control_map_buttons(const ControlMap& map, uint32_t pads) {
    static constexpr uint16_t kBits[BIND_COUNT] = {
        0x8000, 0x4000, 0x2000, 0x1000, 0x0020, 0x0010,
        0x0008, 0x0004, 0x0002, 0x0001, 0x0800, 0x0400, 0x0200, 0x0100
    };
    uint16_t bits = 0;
    pads &= ~1u;  // PAD_NONE no es una entrada
    for (int i = 0; i < BIND_COUNT; ++i)
        if (pads & ((1u << map.slots[i].pad) | (1u << map.slots[i].padAlt))) bits |= kBits[i];
    return bits;
}

struct MenuSettings {
    int padOpacity = kDefaultPadOpacity;
    int volume = 50;  // cada arranque empieza a la mitad (ver loadSettings)
    bool fullScreen = false;
    int slot = 0;
    int fpsLimit = 0;
#ifdef N64_WINDOWS
    int renderScale = 4;      // 1..12 (320x240 -> 3840x2880 4K)
    int msaaSamples = 2;      // 0, 2, 4
#else
    int renderScale = 2;      // en el movil y el visor, de fabrica mas ligero (se cambia en Graficos)
    int msaaSamples = 0;
#endif
    bool shaderCache = true;  // cache binaria de shaders por juego
    bool showFps = true;      // contador de FPS en esquina
    bool rumblePak = true;    // Rumble Pak en el mando 1 (convive con el Controller Pak)
    bool expansionPak = true; // 8 MiB de RAM (osMemSize); el juego lo lee al arrancar
    int gyroMode = 1;         // 0=Off, 1=Al mantener boton, 2=Siempre
    int gyroTriggerPad = 7;   // PadInput activador (7 = PAD_L2)
    int gyroSensitivity = 80; // 40..200 %
    int gyroTarget = 0;       // 0=Stick N64, 1=Botones C
    bool gyroInvertY = false; // invertir eje vertical
    int gyroDeadzone = 20;      // 0..35 % compensacion zona muerta
#ifdef N64_QUEST
    int gyroAimStyle = 1;       // 0=Velocidad, 1=Puntero Wii, 2=Inyeccion RDRAM (en el visor, el puntero Wii)
#else
    int gyroAimStyle = 0;       // 0=Velocidad, 1=Puntero Wii, 2=Inyeccion RDRAM
#endif
    int stickLeftDeadzone = 15; // 5..35 % zona muerta stick izquierdo
    int stickRightDeadzone = 50;// 10..75 % zona muerta stick derecho / C
    int gyroHorizMode = 0;      // 0=Puntero (Yaw), 1=Volante (Roll), 2=Combinado
    float gyroBiasX = 0.f, gyroBiasY = 0.f, gyroBiasZ = 0.f;
    bool gyroCalibrated = false;
    int vrDistance = 35;
    int vrSize = 40;
    int vrCurve = 70;
    int aimMode = 0;
    int aimSensitivity = 50;
    int vrOffsetY = 40;
    int vrOffsetX = 50;
    int vrFollow = 0;
};
constexpr int kMenuSlots = 3;

void menu_init(struct android_app* app);
// Solo los ajustes guardados: el arranque los necesita (Expansion Pak) antes de cargar la ROM
void menu_load_settings(const char* dataDir);
const MenuSettings& menu_settings();
MenuSettings& menu_settings_mut();
void menu_save_settings_now();
void menu_save_controls_now();
void menu_reset_controls_now();
const char* menu_status_text();
const char* menu_slot_info_text(int slot);
float menu_live_fps();
void menu_get_gyro_telemetry(float& gx, float& gy, float& noise, float& calibProg);
void menu_set_stick_telemetry(float lRawX, float lRawY, float lOutX, float lOutY, float rRawX, float rRawY, float rOutX, float rOutY);
void menu_get_stick_telemetry(float& lRawX, float& lRawY, float& lOutX, float& lOutY, float& rRawX, float& rRawY, float& rOutX, float& rOutY);
void menu_win_imgui_render(int width, int height);
void menu_set_frame_rate(int gameFps, bool adjustable);
bool menu_is_open();
void menu_close();

void menu_set_cheat_folder(const char* folder);
void menu_set_controls_folder(const char* folder);
const ControlMap& menu_control_map();
bool menu_is_capturing();
bool menu_capture_pad(int padInput);
bool menu_capture_key(int vkCode);

void menu_set_status(const char* text);
void menu_set_slot_info(int slot, const char* text);

bool menu_pointer_down(int pointerId, float x, float y, int width, int height, MenuAction& action);
bool menu_pointer_move(int pointerId, float x, float y, int width, int height, MenuAction& action);
bool menu_pointer_up(int pointerId, float x, float y, int width, int height, MenuAction& action);
void menu_pointer_cancel();

MenuAction menu_toggle();
MenuAction menu_key(MenuKey key);

bool menu_needs_redraw();
void menu_gl_lost();
void menu_set_live_fps(float fps);
bool menu_consume_gyro_recalibrate();
void menu_set_gyro_telemetry(float gx, float gy, float noise, float calibProgress);
void menu_save_gyro_bias(float bx, float by, float bz);
void menu_draw(int width, int height);