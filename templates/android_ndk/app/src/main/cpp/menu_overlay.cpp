// El panel se compone con android.graphics.Canvas (JNI): piezas de menu_atlas.jpg y texto del sistema. Solo se
// vuelve a componer cuando algo cambia; GL lo dibuja como una textura que se desliza desde la izquierda.
#include "menu_overlay.h"

#include "gameshark.h"

#include <GLES3/gl3.h>
#include <android/asset_manager.h>
#include <android/log.h>
#ifdef N64_WINDOWS
#include <wincodec.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define MENU_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

namespace {

// ---- Geometria (unidades de diseno: la pantalla mide 1080 de alto) --------------------------
constexpr float kPanelW = 900.f, kRefH = 1080.f;
constexpr float kEdgeZone = 42.f, kHandleHalf = 105.f, kHandleW = 40.f;
constexpr float kSwipeToOpen = 90.f;
constexpr int kVisibleOpacity = 20;  // por debajo no se recuerda como opacidad a restaurar
// Version de los controles de fabrica: al cambiarla, los ajustes guardados toman la opacidad nueva
constexpr int kPadDefaults = 2;
// Meta Quest: pagina "Pantalla VR" (se llega desde la fila de la relacion de aspecto)

constexpr int kCheatRows = 8;  // trucos por pagina
// Hasta CHEATS, la pagina principal; desde CH_BACK, la pagina "Mods / Trucos"
constexpr int kCtrlRows = 7;
enum TabId { TAB_GENERAL = 0, TAB_CONTROLS, TAB_GYRO, TAB_GRAPHICS, TAB_CHEATS, TAB_COUNT };
enum Item {
    NONE = -1, CLOSE,
    TAB0, TAB1, TAB2, TAB3, TAB4,
    SLOT1, SLOT2, SLOT3, SAVE, LOAD, VOLUME, RUMBLE_PAK, EXPANSION_PAK,
    ASPECT, FRAME_RATE, RENDER_SCALE, MSAA_SAMPLES, SHADER_CACHE, SHOW_FPS, VR_OPEN,
    OPACITY, TOGGLE_PAD, GYRO_MODE, GYRO_TRIG, GYRO_SENS, GYRO_TARGET, GYRO_INVY, GYRO_DEADZONE, GYRO_CALIB, DZ_OPEN, DZ_BACK, DZ_AIM_STYLE, DZ_GYRO, DZ_STICK_L, DZ_STICK_R, DZ_HORIZ_MODE,
    CT_ROW0, CT_PREV = CT_ROW0 + kCtrlRows, CT_NEXT, CT_RESET,
    CH_ROW0, CH_PREV = CH_ROW0 + kCheatRows, CH_NEXT, CH_ALL_OFF,
    VR_BACK, VR_DIST, VR_SIZE, VR_CURVE, VR_MODE, VR_SENS, VR_FOLLOW, VR_HEIGHT, VR_SIDE,
    RESUME, RESET,
    ITEM_COUNT
};
bool isSlider(int item) { return item == OPACITY || item == VOLUME || (item >= VR_DIST && item <= VR_CURVE) || item == VR_SENS || item == VR_HEIGHT || item == VR_SIDE; }
struct Box { float x, y, w, h; };
Box kBoxes[ITEM_COUNT]{};
bool g_boxesReady = false;
void ensureBoxes() {
    if (g_boxesReady) return;
    g_boxesReady = true;
    kBoxes[CLOSE] = { 776, 30, 76, 76 };
    kBoxes[TAB0] = { 48, 118, 152, 62 }; kBoxes[TAB1] = { 208, 118, 154, 62 };
    kBoxes[TAB2] = { 370, 118, 162, 62 }; kBoxes[TAB3] = { 540, 118, 152, 62 }; kBoxes[TAB4] = { 700, 118, 152, 62 };
    kBoxes[SLOT1] = { 48, 260, 257, 76 }; kBoxes[SLOT2] = { 321.5f, 260, 257, 76 }; kBoxes[SLOT3] = { 595, 260, 257, 76 };
    kBoxes[SAVE] = { 48, 356, 394, 76 }; kBoxes[LOAD] = { 458, 356, 394, 76 };
    kBoxes[VOLUME] = { 124, 636, 540, 68 };
    kBoxes[RUMBLE_PAK] = { 48, 790, 394, 68 }; kBoxes[EXPANSION_PAK] = { 458, 790, 394, 68 };
    kBoxes[ASPECT] = { 620, 252, 232, 68 }; kBoxes[FRAME_RATE] = { 620, 336, 232, 68 };
    kBoxes[RENDER_SCALE] = { 620, 420, 232, 68 }; kBoxes[MSAA_SAMPLES] = { 620, 504, 232, 68 };
    kBoxes[SHADER_CACHE] = { 620, 588, 232, 68 }; kBoxes[SHOW_FPS] = { 620, 672, 232, 68 };
    kBoxes[VR_OPEN] = { 48, 764, 804, 72 };
    kBoxes[OPACITY] = { 48, 224, 492, 68 }; kBoxes[TOGGLE_PAD] = { 660, 224, 192, 68 };
    kBoxes[GYRO_MODE] = { 530, 224, 322, 54 }; kBoxes[GYRO_TRIG] = { 530, 284, 322, 54 };
    kBoxes[GYRO_SENS] = { 530, 344, 322, 54 }; kBoxes[GYRO_TARGET] = { 530, 404, 322, 54 };
    kBoxes[GYRO_INVY] = { 530, 464, 322, 54 }; kBoxes[GYRO_DEADZONE] = { 530, 524, 322, 54 };
    kBoxes[GYRO_CALIB] = { 48, 696, 804, 60 }; kBoxes[DZ_OPEN] = { 48, 764, 804, 60 };
    kBoxes[DZ_BACK] = { 776, 30, 76, 76 };
    kBoxes[DZ_AIM_STYLE] = { 490, 224, 362, 64 }; kBoxes[DZ_HORIZ_MODE] = { 490, 304, 362, 64 };
    kBoxes[DZ_GYRO] = { 580, 384, 272, 64 }; kBoxes[DZ_STICK_L] = { 580, 464, 272, 64 };
    kBoxes[DZ_STICK_R] = { 580, 544, 272, 64 };
    for (int i = 0; i < kCtrlRows; ++i) kBoxes[CT_ROW0 + i] = { 48.f, 232.f + i * 80.f, 804.f, 72.f };
    kBoxes[CT_PREV] = { 48, 794, 394, 58 }; kBoxes[CT_NEXT] = { 458, 794, 394, 58 }; kBoxes[CT_RESET] = { 48, 860, 804, 54 };
    for (int i = 0; i < kCheatRows; ++i) kBoxes[CH_ROW0 + i] = { 48.f, 244.f + i * 74.f, 804.f, 68.f };
    kBoxes[CH_PREV] = { 48, 838, 394, 56 }; kBoxes[CH_NEXT] = { 458, 838, 394, 56 }; kBoxes[CH_ALL_OFF] = { 48, 900, 804, 52 };
    kBoxes[VR_BACK] = { 776, 30, 76, 76 };
    kBoxes[VR_DIST] = { 48, 196, 804, 76 }; kBoxes[VR_SIZE] = { 48, 356, 804, 76 }; kBoxes[VR_CURVE] = { 48, 516, 804, 76 };
    kBoxes[VR_MODE] = { 48, 676, 804, 76 }; kBoxes[VR_SENS] = { 48, 836, 804, 76 };
    kBoxes[VR_FOLLOW] = { 440, 30, 320, 76 };
    kBoxes[VR_HEIGHT] = { 48, 936, 396, 76 }; kBoxes[VR_SIDE] = { 456, 936, 396, 76 };
    kBoxes[RESUME] = { 48, 932, 394, 80 }; kBoxes[RESET] = { 458, 932, 394, 80 };
}

// ---- Piezas del atlas (rectangulo en menu_atlas.jpg, 864 x 1152) ---------------------------
enum Piece { PANEL, BUTTON, BUTTON_ON, TRACK, TRACK_FILL, KNOB, I_PAUSE, I_PAD, I_STATE, I_EXIT, I_BACK, I_SPEAKER, I_SCREEN, PIECE_COUNT };
struct PieceDef { int x, y, w, h; float radiusLeft, radiusRight; bool icon; };
const PieceDef kPieces[PIECE_COUNT] = {
    { 36, 74, 291, 502, 0, 16, false }, { 37, 666, 284, 63, 13, 13, false }, { 345, 666, 284, 63, 13, 13, false },
    { 41, 835, 276, 12, 6, 6, false }, { 353, 836, 180, 10, 5, 5, false }, { 658, 819, 47, 47, 23.5f, 23.5f, false },
    { 58, 963, 34, 44, 0, 0, true }, { 244, 963, 59, 40, 0, 0, true }, { 348, 959, 50, 48, 0, 0, true },
    { 449, 959, 49, 48, 0, 0, true }, { 559, 964, 24, 39, 0, 0, true }, { 49, 1061, 51, 41, 0, 0, true }, { 148, 1058, 53, 47, 0, 0, true },
};

// ---- Estado ----------------------------------------------------------------------------------
android_app* g_app = nullptr;
MenuSettings g_set;
bool g_captureGyroTrig = false;
std::atomic<bool> g_gyroRecalibReq{ false };
std::atomic<float> g_gyroLiveX{ 0.f }, g_gyroLiveY{ 0.f }, g_gyroLiveNoise{ 0.f }, g_gyroCalibProg{ 0.f };
std::atomic<float> g_stLRawX{ 0.f }, g_stLRawY{ 0.f }, g_stLOutX{ 0.f }, g_stLOutY{ 0.f };
std::atomic<float> g_stRRawX{ 0.f }, g_stRRawY{ 0.f }, g_stROutX{ 0.f }, g_stROutY{ 0.f };
int g_lastOpacity = kShownPadOpacity;
int g_gameFps = 60;
bool g_fpsAdjustable = false;
std::string g_status, g_slotInfo[kMenuSlots];
bool g_open = false, g_dirty = true, g_settingsUnsaved = false, g_padFocus = false;
float g_progress = 0.f;  // 0 cerrado, 1 abierto
uint64_t g_lastDrawNs = 0, g_resetArmedUntil = 0;
int g_tab = TAB_GENERAL;
bool g_vrPage = false;     // pagina "Pantalla VR" abierta
bool g_tunePage = false;   // sub-pagina "Zonas muertas y estilo" abierta

int g_ctrlPageIdx = 0;
int g_captureSlot = -1;
std::string g_controlsFolder;
ControlMap g_ctrlMap{};

void resetDefaultControls() {
    g_ctrlMap = {};
    g_ctrlMap.slots[BIND_A]       = { PAD_SOUTH,     PAD_NONE, 'X' };
    g_ctrlMap.slots[BIND_B]       = { PAD_WEST,      PAD_EAST, 'C' };
    g_ctrlMap.slots[BIND_Z]       = { PAD_L2,        PAD_R2,   'Z' };
    g_ctrlMap.slots[BIND_START]   = { PAD_START,     PAD_NONE, 0x0D };
    g_ctrlMap.slots[BIND_L]       = { PAD_L1,        PAD_NONE, 'A' };
    g_ctrlMap.slots[BIND_R]       = { PAD_R1,        PAD_NONE, 'S' };
#ifndef N64_WINDOWS  // en Android R2 siempre ha sido R, no Z
    g_ctrlMap.slots[BIND_Z].padAlt = PAD_NONE;
    g_ctrlMap.slots[BIND_R].padAlt = PAD_R2;
#endif
    g_ctrlMap.slots[BIND_C_UP]    = { PAD_RS_UP,     PAD_NORTH,'I' };
    g_ctrlMap.slots[BIND_C_DOWN]  = { PAD_RS_DOWN,   PAD_NONE, 'K' };
    g_ctrlMap.slots[BIND_C_LEFT]  = { PAD_RS_LEFT,   PAD_NONE, 'J' };
    g_ctrlMap.slots[BIND_C_RIGHT] = { PAD_RS_RIGHT,  PAD_NONE, 'L' };
    g_ctrlMap.slots[BIND_D_UP]    = { PAD_DPAD_UP,   PAD_NONE, 'T' };
    g_ctrlMap.slots[BIND_D_DOWN]  = { PAD_DPAD_DOWN, PAD_NONE, 'G' };
    g_ctrlMap.slots[BIND_D_LEFT]  = { PAD_DPAD_LEFT, PAD_NONE, 'F' };
    g_ctrlMap.slots[BIND_D_RIGHT] = { PAD_DPAD_RIGHT,PAD_NONE, 'H' };
}

std::string g_cfgPath;
std::string controlsCfgPath() {
    if (!g_controlsFolder.empty()) return g_controlsFolder + "/controls.cfg";
    if (!g_cfgPath.empty()) {
        const size_t sl = g_cfgPath.find_last_of("/\\");
        if (sl != std::string::npos) return g_cfgPath.substr(0, sl) + "/controls.cfg";
    }
    return {};
}

void saveControls() {
    const std::string path = controlsCfgPath();
    if (path.empty()) return;
    if (FILE* f = std::fopen(path.c_str(), "w")) {
        std::fprintf(f, "v1\n");
        for (int i = 0; i < BIND_COUNT; ++i)
            std::fprintf(f, "%d %d %d\n", g_ctrlMap.slots[i].pad, g_ctrlMap.slots[i].padAlt, g_ctrlMap.slots[i].vk);
        std::fclose(f);
    }
}

void loadControls() {
    resetDefaultControls();
    const std::string path = controlsCfgPath();
    if (path.empty()) return;
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    int ver = 0;
    if (std::fscanf(f, "v%d", &ver) == 1 && ver == 1) {
        for (int i = 0; i < BIND_COUNT; ++i) {
            int p = 0, pa = 0, vk = 0;
            if (std::fscanf(f, "%d %d %d", &p, &pa, &vk) == 3) {
                g_ctrlMap.slots[i].pad = std::clamp(p, 0, PAD_INPUT_COUNT - 1);
                g_ctrlMap.slots[i].padAlt = std::clamp(pa, 0, PAD_INPUT_COUNT - 1);
                g_ctrlMap.slots[i].vk = vk;
            }
        }
    }
    std::fclose(f);
}int g_page = 0;
std::string g_cheatFolder;
int g_focus = RESUME, g_pressed = NONE;
int g_pointer = -1;      // dedo que maneja el panel abierto
int g_edgePointer = -1;  // dedo que empezo en el borde con el menu cerrado
float g_edgeX = 0.f, g_edgeY = 0.f;
bool g_pressOutside = false;

uint64_t nowNs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int shownFps() { return g_set.fpsLimit ? g_set.fpsLimit : g_gameFps; }

void saveSettings() {
    if (!g_settingsUnsaved || g_cfgPath.empty()) return;
    if (FILE* f = std::fopen(g_cfgPath.c_str(), "w")) {
        std::fprintf(f, "%d %d %d %d %d %d\n", g_set.padOpacity, g_set.volume, g_set.fullScreen ? 1 : 0, g_set.slot, g_set.fpsLimit, kPadDefaults);
        std::fprintf(f, "gfx %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %f %f %f\n", g_set.renderScale, g_set.msaaSamples, g_set.shaderCache ? 1 : 0, g_set.showFps ? 1 : 0, g_set.gyroMode, g_set.gyroSensitivity, g_set.gyroTriggerPad, g_set.gyroTarget, g_set.gyroInvertY ? 1 : 0, g_set.gyroDeadzone, g_set.gyroAimStyle, g_set.stickLeftDeadzone, g_set.stickRightDeadzone, g_set.gyroHorizMode, g_set.gyroCalibrated ? 1 : 0, g_set.gyroBiasX, g_set.gyroBiasY, g_set.gyroBiasZ);
        std::fprintf(f, "vr %d %d %d %d %d %d %d %d\n", g_set.vrDistance, g_set.vrSize, g_set.vrCurve, g_set.aimMode, g_set.aimSensitivity, g_set.vrFollow,
                     g_set.vrOffsetY, g_set.vrOffsetX);
        std::fprintf(f, "pak2 %d %d\n", g_set.rumblePak ? 1 : 0, g_set.expansionPak ? 1 : 0);
        std::fclose(f);
        g_settingsUnsaved = false;
    }
}

void loadSettings() {
    FILE* f = std::fopen(g_cfgPath.c_str(), "r");
    if (!f) return;
    // El limite de FPS y la version de los controles faltan en archivos anteriores
    int opacity = kDefaultPadOpacity, volume = 0, full = 0, slot = 0, fps = 0, padDefaults = 0;
    if (std::fscanf(f, "%d %d %d %d %d %d", &opacity, &volume, &full, &slot, &fps, &padDefaults) >= 4) {
        if (padDefaults != kPadDefaults) opacity = kDefaultPadOpacity;
        g_set.fpsLimit = fps == 30 || fps == 60 ? fps : 0;
        g_set.padOpacity = std::clamp(opacity, 0, 100);  // el volumen guardado no se repone: siempre se arranca al 50 %
        g_set.fullScreen = full != 0; g_set.slot = std::clamp(slot, 0, kMenuSlots - 1);
        if (g_set.padOpacity >= kVisibleOpacity) g_lastOpacity = g_set.padOpacity;
        int distance = g_set.vrDistance, size = g_set.vrSize, curve = g_set.vrCurve, mode = g_set.aimMode, sensitivity = g_set.aimSensitivity;
        int follow = 0, offsetY = g_set.vrOffsetY, offsetX = g_set.vrOffsetX;
        int sc = 3, ms = 2, shc = 1, sfps = 1, gm = 1, gs = 80, gt = 7, gtar = 0, ginv = 0, gdz = 20, gast = 0, dzl = 15, dzr = 50, ghm = 0, gcal = 0; float gbx = 0.f, gby = 0.f, gbz = 0.f;
        const int gfxRead = std::fscanf(f, " gfx %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %f %f %f", &sc, &ms, &shc, &sfps, &gm, &gs, &gt, &gtar, &ginv, &gdz, &gast, &dzl, &dzr,
                                         &ghm, &gcal, &gbx, &gby, &gbz);
        if (gfxRead >= 3) {
            g_set.renderScale = std::clamp(sc, 1, 12);
            g_set.msaaSamples = (ms == 2 || ms == 4) ? ms : 0;
            g_set.shaderCache = shc != 0;
            if (gfxRead >= 4) g_set.showFps = sfps != 0;
            if (gfxRead >= 6) { g_set.gyroMode = std::clamp(gm, 0, 3); g_set.gyroSensitivity = std::clamp(gs, 40, 200); } if (gfxRead >= 7 && gt > 0 && gt < PAD_INPUT_COUNT) g_set.gyroTriggerPad = gt; if (gfxRead >= 9) { g_set.gyroTarget = (gtar == 1) ? 1 : 0; g_set.gyroInvertY = ginv != 0; } if (gfxRead >= 10) g_set.gyroDeadzone = std::clamp(gdz, 0, 35); if (gfxRead >= 13) { g_set.gyroAimStyle = std::clamp(gast, 0, 2); g_set.stickLeftDeadzone = std::clamp(dzl, 5, 35); g_set.stickRightDeadzone = std::clamp(dzr, 10, 75); } if (gfxRead >= 14) g_set.gyroHorizMode = std::clamp(ghm, 0, 2); if (gfxRead >= 18) { g_set.gyroCalibrated = gcal != 0; g_set.gyroBiasX = gbx; g_set.gyroBiasY = gby; g_set.gyroBiasZ = gbz; }
        }
        const int read = std::fscanf(f, " vr %d %d %d %d %d %d %d %d", &distance, &size, &curve, &mode, &sensitivity, &follow, &offsetY, &offsetX);
        int rumble = 1, expansion = 1;
        if (std::fscanf(f, " pak2 %d %d", &rumble, &expansion) == 2) { g_set.rumblePak = rumble != 0; g_set.expansionPak = expansion != 0; }
        if (read >= 5) {
            g_set.vrFollow = follow != 0;
            if (read >= 8) { g_set.vrOffsetY = std::clamp(offsetY, 0, 100); g_set.vrOffsetX = std::clamp(offsetX, 0, 100); }
            g_set.vrDistance = std::clamp(distance, 0, 100); g_set.vrSize = std::clamp(size, 0, 100);
            g_set.vrCurve = std::clamp(curve, 0, 100); g_set.aimMode = std::clamp(mode, 0, 2);
            g_set.aimSensitivity = std::clamp(sensitivity, 0, 100);
        }
    }
    std::fclose(f);
}

// ---- JNI: Bitmap, Canvas y Paint ------------------------------------------------------------
#ifndef N64_WINDOWS
struct Java {
    jclass bitmap = nullptr, canvas = nullptr, paint = nullptr, rect = nullptr, rectF = nullptr;
    jobject argb8888 = nullptr, alignLeft = nullptr, alignCenter = nullptr, alignRight = nullptr, styleFill = nullptr, styleStroke = nullptr;
    jmethodID createEmpty, createFrom, erase, copyPixels, canvasInit, drawBitmap, drawText, drawRoundRect, paintInit, setColor, setTextSize,
        setTextAlign, setBold, setStyle, setStroke, setAlpha, rectInit, rectFInit;
    jobject pieces[PIECE_COUNT] = {};
    bool ready = false;
} j;
float atlasScale = 1.f;  // resolucion real del atlas respecto a la de diseno (864 x 1152)

// Entorno JNI del hilo de render mientras vive el objeto
struct Env {
    JNIEnv* env = nullptr;
    Env() { if (g_app && g_app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) env = nullptr; if (env) env->PushLocalFrame(64); }
    ~Env() {
        if (!env) return;
        if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
        env->PopLocalFrame(nullptr);
        g_app->activity->vm->DetachCurrentThread();
    }
};

jobject enumValue(JNIEnv* env, const char* cls, const char* name) {
    jclass c = env->FindClass(cls);
    const std::string sig = std::string("L") + cls + ";";
    return env->NewGlobalRef(env->GetStaticObjectField(c, env->GetStaticFieldID(c, name, sig.c_str())));
}

void initJava(JNIEnv* env) {
    auto global = [env](const char* name) { return static_cast<jclass>(env->NewGlobalRef(env->FindClass(name))); };
    j.bitmap = global("android/graphics/Bitmap"); j.canvas = global("android/graphics/Canvas"); j.paint = global("android/graphics/Paint");
    j.rect = global("android/graphics/Rect"); j.rectF = global("android/graphics/RectF");
    j.argb8888 = enumValue(env, "android/graphics/Bitmap$Config", "ARGB_8888");
    j.alignLeft = enumValue(env, "android/graphics/Paint$Align", "LEFT");
    j.alignCenter = enumValue(env, "android/graphics/Paint$Align", "CENTER");
    j.alignRight = enumValue(env, "android/graphics/Paint$Align", "RIGHT");
    j.styleFill = enumValue(env, "android/graphics/Paint$Style", "FILL");
    j.styleStroke = enumValue(env, "android/graphics/Paint$Style", "STROKE");
    j.createEmpty = env->GetStaticMethodID(j.bitmap, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    j.createFrom = env->GetStaticMethodID(j.bitmap, "createBitmap", "([IIILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    j.erase = env->GetMethodID(j.bitmap, "eraseColor", "(I)V");
    j.copyPixels = env->GetMethodID(j.bitmap, "copyPixelsToBuffer", "(Ljava/nio/Buffer;)V");
    j.canvasInit = env->GetMethodID(j.canvas, "<init>", "(Landroid/graphics/Bitmap;)V");
    j.drawBitmap = env->GetMethodID(j.canvas, "drawBitmap", "(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/RectF;Landroid/graphics/Paint;)V");
    j.drawText = env->GetMethodID(j.canvas, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
    j.drawRoundRect = env->GetMethodID(j.canvas, "drawRoundRect", "(Landroid/graphics/RectF;FFLandroid/graphics/Paint;)V");
    j.paintInit = env->GetMethodID(j.paint, "<init>", "(I)V");
    j.setColor = env->GetMethodID(j.paint, "setColor", "(I)V");
    j.setTextSize = env->GetMethodID(j.paint, "setTextSize", "(F)V");
    j.setTextAlign = env->GetMethodID(j.paint, "setTextAlign", "(Landroid/graphics/Paint$Align;)V");
    j.setBold = env->GetMethodID(j.paint, "setFakeBoldText", "(Z)V");
    j.setStyle = env->GetMethodID(j.paint, "setStyle", "(Landroid/graphics/Paint$Style;)V");
    j.setStroke = env->GetMethodID(j.paint, "setStrokeWidth", "(F)V");
    j.setAlpha = env->GetMethodID(j.paint, "setAlpha", "(I)V");
    j.rectInit = env->GetMethodID(j.rect, "<init>", "(IIII)V");
    j.rectFInit = env->GetMethodID(j.rectF, "<init>", "(FFFF)V");
}

// Recorta una pieza del atlas: las formas con una mascara de esquinas redondeadas (el fondo blanco queda fuera);
// los iconos oscuros se convierten en claros usando su oscuridad como transparencia
jobject makePiece(JNIEnv* env, const std::vector<jint>& atlas, int atlasW, int atlasH, const PieceDef& d) {
    const float sx = atlasW / 864.f, sy = atlasH / 1152.f;
    const int x0 = (int)std::lround(d.x * sx), y0 = (int)std::lround(d.y * sy);
    const int w = (int)std::lround(d.w * sx), h = (int)std::lround(d.h * sy);
    if (x0 < 0 || y0 < 0 || x0 + w > atlasW || y0 + h > atlasH || w < 1 || h < 1) return nullptr;
    std::vector<jint> out((size_t)w * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t p = (uint32_t)atlas[(size_t)(y0 + y) * atlasW + x0 + x];
            uint32_t color = p & 0x00FFFFFFu;
            float alpha;
            if (d.icon) {
                const float lum = (((p >> 16) & 255u) + ((p >> 8) & 255u) + (p & 255u)) / 3.f;
                alpha = std::clamp((245.f - lum) / (245.f - 75.f), 0.f, 1.f);
                color = 0x00E6E8ECu;
            } else {
                const float px = x + 0.5f, py = y + 0.5f;
                const float r = (px < w * 0.5f ? d.radiusLeft : d.radiusRight) * sx;
                const float dx = std::max({ r - px, px - (w - r), 0.f }), dy = std::max({ r - py, py - (h - r), 0.f });
                alpha = std::clamp(r - std::hypot(dx, dy) + 0.5f, 0.f, 1.f);
            }
            out[(size_t)y * w + x] = (jint)(color | ((uint32_t)std::lround(alpha * 255.f) << 24));
        }
    jintArray pixels = env->NewIntArray(w * h);
    env->SetIntArrayRegion(pixels, 0, w * h, out.data());
    jobject bitmap = env->CallStaticObjectMethod(j.bitmap, j.createFrom, pixels, w, h, j.argb8888);
    env->DeleteLocalRef(pixels);
    return bitmap ? env->NewGlobalRef(bitmap) : nullptr;
}

bool loadAtlas(JNIEnv* env) {
    AAsset* asset = AAssetManager_open(g_app->activity->assetManager, "menu_atlas.jpg", AASSET_MODE_BUFFER);
    if (!asset) { MENU_LOGI("Menu: falta assets/menu_atlas.jpg"); return false; }
    const void* data = AAsset_getBuffer(asset);
    const jsize size = (jsize)AAsset_getLength(asset);
    jbyteArray bytes = env->NewByteArray(size);
    if (data && bytes) env->SetByteArrayRegion(bytes, 0, size, static_cast<const jbyte*>(data));
    AAsset_close(asset);
    jclass factory = env->FindClass("android/graphics/BitmapFactory");
    jobject bitmap = env->CallStaticObjectMethod(factory,
        env->GetStaticMethodID(factory, "decodeByteArray", "([BII)Landroid/graphics/Bitmap;"), bytes, 0, size);
    if (!bitmap || env->ExceptionCheck()) { MENU_LOGI("Menu: no se pudo decodificar menu_atlas.jpg"); return false; }
    const jint w = env->CallIntMethod(bitmap, env->GetMethodID(j.bitmap, "getWidth", "()I"));
    const jint h = env->CallIntMethod(bitmap, env->GetMethodID(j.bitmap, "getHeight", "()I"));
    jintArray pixels = env->NewIntArray(w * h);
    env->CallVoidMethod(bitmap, env->GetMethodID(j.bitmap, "getPixels", "([IIIIIII)V"), pixels, 0, w, 0, 0, w, h);
    std::vector<jint> argb((size_t)w * h);
    env->GetIntArrayRegion(pixels, 0, w * h, argb.data());
    if (env->ExceptionCheck()) return false;
    atlasScale = w / 864.f;
    for (int i = 0; i < PIECE_COUNT; ++i) if (!(j.pieces[i] = makePiece(env, argb, w, h, kPieces[i]))) return false;
    MENU_LOGI("Menu: atlas cargado %dx%d", w, h);
    return true;
}

// Lienzo sobre un Bitmap nuevo, en unidades de diseno
struct Painter {
    JNIEnv* env; float s; jobject bitmap, canvas, paint;
    Painter(JNIEnv* e, float scale, int w, int h) : env(e), s(scale) {
        bitmap = env->CallStaticObjectMethod(j.bitmap, j.createEmpty, w, h, j.argb8888);
        canvas = env->NewObject(j.canvas, j.canvasInit, bitmap);
        paint = env->NewObject(j.paint, j.paintInit, 1 | 2);  // antialias y filtrado
    }
    jobject rectF(float x, float y, float w, float h) { return env->NewObject(j.rectF, j.rectFInit, x * s, y * s, (x + w) * s, (y + h) * s); }
    // Dibuja el recorte (en pixeles de la pieza ya cargada) en el rectangulo de destino
    void image(Piece piece, int sx, int sy, int sw, int sh, float x, float y, float w, float h, int alpha) {
        if (sw <= 0 || sh <= 0 || w <= 0.f || h <= 0.f) return;
        env->CallVoidMethod(paint, j.setAlpha, alpha);
        jobject src = env->NewObject(j.rect, j.rectInit, sx, sy, sx + sw, sy + sh), dst = rectF(x, y, w, h);
        env->CallVoidMethod(canvas, j.drawBitmap, j.pieces[piece], src, dst, paint);
        env->DeleteLocalRef(src); env->DeleteLocalRef(dst);
    }
    // Pieza estirada conservando sus esquinas: `border` en pixeles del atlas, `corner` su tamano en pantalla
    void sliced(Piece piece, const Box& b, int border, float corner, int alpha = 255) {
        const PieceDef& d = kPieces[piece];
        corner = std::min({ corner, b.w * 0.5f, b.h * 0.5f });
        auto px = [](int v) { return (int)std::lround(v * atlasScale); };
        const int srcX[4] = { 0, px(border), px(d.w - border), px(d.w) }, srcY[4] = { 0, px(border), px(d.h - border), px(d.h) };
        const float dstX[4] = { b.x, b.x + corner, b.x + b.w - corner, b.x + b.w }, dstY[4] = { b.y, b.y + corner, b.y + b.h - corner, b.y + b.h };
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                image(piece, srcX[col], srcY[row], srcX[col + 1] - srcX[col], srcY[row + 1] - srcY[row],
                      dstX[col], dstY[row], dstX[col + 1] - dstX[col], dstY[row + 1] - dstY[row], alpha);
    }
    // Icono centrado cuyo lado mayor mide `size`
    void icon(Piece piece, float cx, float cy, float size) {
        const PieceDef& d = kPieces[piece];
        const float k = size / std::max(d.w, d.h);
        const int w = (int)std::lround(d.w * atlasScale), h = (int)std::lround(d.h * atlasScale);
        image(piece, 0, 0, w, h, cx - d.w * k * 0.5f, cy - d.h * k * 0.5f, d.w * k, d.h * k, 255);
    }
    void text(const std::string& value, float x, float y, float size, uint32_t color, jobject align, bool bold = false) {
        env->CallVoidMethod(paint, j.setStyle, j.styleFill);
        env->CallVoidMethod(paint, j.setColor, (jint)color);
        env->CallVoidMethod(paint, j.setTextSize, size * s);
        env->CallVoidMethod(paint, j.setTextAlign, align);
        env->CallVoidMethod(paint, j.setBold, (jboolean)bold);
        jstring str = env->NewStringUTF(value.c_str());
        env->CallVoidMethod(canvas, j.drawText, str, x * s, y * s, paint);
        env->DeleteLocalRef(str);
    }
    void roundRect(const Box& b, float radius, uint32_t color, float stroke = 0.f) {
        env->CallVoidMethod(paint, j.setStyle, stroke > 0.f ? j.styleStroke : j.styleFill);
        env->CallVoidMethod(paint, j.setStroke, stroke * s);
        env->CallVoidMethod(paint, j.setColor, (jint)color);
        jobject r = rectF(b.x, b.y, b.w, b.h);
        env->CallVoidMethod(canvas, j.drawRoundRect, r, radius * s, radius * s, paint);
        env->DeleteLocalRef(r);
        env->CallVoidMethod(paint, j.setStyle, j.styleFill);
    }
    void rotate(float degrees, float cx, float cy) { env->CallVoidMethod(canvas, env->GetMethodID(j.canvas, "rotate", "(FFF)V"), degrees, cx, cy); }
    void upload(GLuint texture, int w, int h);
};
#else  // N64_WINDOWS: el mismo lienzo, compuesto por CPU (WIC decodifica el atlas, GDI dibuja el texto)
struct Java {
    int alignLeft = 0, alignCenter = 1, alignRight = 2;
    bool ready = false;
} j;
float atlasScale = 1.f;  // resolucion real del atlas respecto a la de diseno (864 x 1152)

struct Env { void* env = &atlasScale; };  // sin JNI: solo indica que se puede dibujar

// Imagen RGBA con alfa premultiplicado (flotantes 0..1 por canal)
struct Img { int w = 0, h = 0; std::vector<float> px; };
Img g_pieces[PIECE_COUNT];

// Recorta una pieza del atlas: las formas con una mascara de esquinas redondeadas (el fondo blanco queda fuera);
// los iconos oscuros se convierten en claros usando su oscuridad como transparencia
bool makePiece(const std::vector<uint32_t>& atlas, int atlasW, int atlasH, const PieceDef& d, Img& out) {
    const float sx = atlasW / 864.f, sy = atlasH / 1152.f;
    const int x0 = (int)std::lround(d.x * sx), y0 = (int)std::lround(d.y * sy);
    const int w = (int)std::lround(d.w * sx), h = (int)std::lround(d.h * sy);
    if (x0 < 0 || y0 < 0 || x0 + w > atlasW || y0 + h > atlasH || w < 1 || h < 1) return false;
    out.w = w; out.h = h; out.px.assign((size_t)w * h * 4, 0.f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t p = atlas[(size_t)(y0 + y) * atlasW + x0 + x];
            uint32_t color = p & 0x00FFFFFFu;
            float alpha;
            if (d.icon) {
                const float lum = (((p >> 16) & 255u) + ((p >> 8) & 255u) + (p & 255u)) / 3.f;
                alpha = std::clamp((245.f - lum) / (245.f - 75.f), 0.f, 1.f);
                color = 0x00E6E8ECu;
            } else {
                const float px = x + 0.5f, py = y + 0.5f;
                const float r = (px < w * 0.5f ? d.radiusLeft : d.radiusRight) * sx;
                const float dx = std::max({ r - px, px - (w - r), 0.f }), dy = std::max({ r - py, py - (h - r), 0.f });
                alpha = std::clamp(r - std::hypot(dx, dy) + 0.5f, 0.f, 1.f);
            }
            float* o = &out.px[((size_t)y * w + x) * 4];
            o[0] = ((color >> 16) & 255u) / 255.f * alpha; o[1] = ((color >> 8) & 255u) / 255.f * alpha;
            o[2] = (color & 255u) / 255.f * alpha; o[3] = alpha;
        }
    return true;
}

bool loadAtlas() {
    AAsset* asset = AAssetManager_open(g_app->activity->assetManager, "menu_atlas.jpg", AASSET_MODE_BUFFER);
    if (!asset) { MENU_LOGI("Menu: falta assets/menu_atlas.jpg"); return false; }
    const BYTE* data = static_cast<const BYTE*>(AAsset_getBuffer(asset));
    const DWORD size = (DWORD)AAsset_getLength(asset);
    std::vector<uint32_t> argb;
    UINT w = 0, h = 0;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(data), size)) &&
            SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            argb.resize((size_t)w * h);
            if (FAILED(converter->CopyPixels(nullptr, w * 4, (UINT)(argb.size() * 4), reinterpret_cast<BYTE*>(argb.data())))) argb.clear();
        }
        if (converter) converter->Release();
        if (frame) frame->Release();
        if (decoder) decoder->Release();
        if (stream) stream->Release();
        if (factory) factory->Release();
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    AAsset_close(asset);
    if (argb.empty()) { MENU_LOGI("Menu: no se pudo decodificar menu_atlas.jpg"); return false; }
    atlasScale = w / 864.f;
    for (int i = 0; i < PIECE_COUNT; ++i) if (!makePiece(argb, (int)w, (int)h, kPieces[i], g_pieces[i])) return false;
    MENU_LOGI("Menu: atlas cargado %ux%u", w, h);
    return true;
}

// Lienzo en la CPU (RGBA premultiplicado), en unidades de diseno
struct Painter {
    float s; int w, h;
    std::vector<float> px;
    bool rotated = false; float rcx = 0.f, rcy = 0.f;  // giro de 180 grados alrededor de (rcx, rcy), en pixeles
    Painter(void*, float scale, int width, int height) : s(scale), w(width), h(height), px((size_t)width * height * 4, 0.f) {}

    // Mezcla (source-over) un pixel premultiplicado
    void blend(int x, int y, float r, float g, float b, float a) {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.f) return;
        float* d = &px[((size_t)y * w + x) * 4];
        const float k = 1.f - a;
        d[0] = r + d[0] * k; d[1] = g + d[1] * k; d[2] = b + d[2] * k; d[3] = a + d[3] * k;
    }
    // Destino de la imagen -> posicion antes del giro
    void unrotate(float& x, float& y) const { if (rotated) { x = 2.f * rcx - x; y = 2.f * rcy - y; } }
    void bounds(float x0, float y0, float x1, float y1, int& ix0, int& iy0, int& ix1, int& iy1) const {
        if (rotated) { const float a = 2.f * rcx - x1, b = 2.f * rcy - y1, c = 2.f * rcx - x0, d = 2.f * rcy - y0; x0 = a; y0 = b; x1 = c; y1 = d; }
        ix0 = std::max(0, (int)std::floor(x0)); iy0 = std::max(0, (int)std::floor(y0));
        ix1 = std::min(w, (int)std::ceil(x1)); iy1 = std::min(h, (int)std::ceil(y1));
    }
    void rotate(float degrees, float cx, float cy) { (void)degrees; rotated = true; rcx = cx; rcy = cy; }

    // Dibuja el recorte (en pixeles de la pieza ya cargada) en el rectangulo de destino
    void image(Piece piece, int sx, int sy, int sw, int sh, float x, float y, float width, float height, int alpha) {
        if (sw <= 0 || sh <= 0 || width <= 0.f || height <= 0.f) return;
        const Img& src = g_pieces[piece];
        if (!src.w) return;
        const float x0 = x * s, y0 = y * s, x1 = (x + width) * s, y1 = (y + height) * s, a = alpha / 255.f;
        int ix0, iy0, ix1, iy1;
        bounds(x0, y0, x1, y1, ix0, iy0, ix1, iy1);
        for (int py = iy0; py < iy1; ++py)
            for (int pxl = ix0; pxl < ix1; ++pxl) {
                float qx = pxl + 0.5f, qy = py + 0.5f;
                unrotate(qx, qy);  // el mismo punto antes del giro
                if (qx < x0 || qx >= x1 || qy < y0 || qy >= y1) continue;
                const float u = sx + (qx - x0) / (x1 - x0) * sw - 0.5f, v = sy + (qy - y0) / (y1 - y0) * sh - 0.5f;
                const int u0 = (int)std::floor(u), v0 = (int)std::floor(v);
                const float fu = u - u0, fv = v - v0;
                float c[4] = { 0, 0, 0, 0 };
                for (int k = 0; k < 4; ++k) {
                    const int cx = std::clamp(u0 + (k & 1), sx, sx + sw - 1), cy = std::clamp(v0 + (k >> 1), sy, sy + sh - 1);
                    const float wgt = ((k & 1) ? fu : 1.f - fu) * ((k >> 1) ? fv : 1.f - fv);
                    const float* p = &src.px[((size_t)std::clamp(cy, 0, src.h - 1) * src.w + std::clamp(cx, 0, src.w - 1)) * 4];
                    for (int ch = 0; ch < 4; ++ch) c[ch] += p[ch] * wgt;
                }
                const int ox = pxl, oy = py;
                blend(ox, oy, c[0] * a, c[1] * a, c[2] * a, c[3] * a);
            }
    }
    // Pieza estirada conservando sus esquinas: `border` en pixeles del atlas, `corner` su tamano en pantalla
    void sliced(Piece piece, const Box& b, int border, float corner, int alpha = 255) {
        const PieceDef& d = kPieces[piece];
        corner = std::min({ corner, b.w * 0.5f, b.h * 0.5f });
        auto pxv = [](int v) { return (int)std::lround(v * atlasScale); };
        const int srcX[4] = { 0, pxv(border), pxv(d.w - border), pxv(d.w) }, srcY[4] = { 0, pxv(border), pxv(d.h - border), pxv(d.h) };
        const float dstX[4] = { b.x, b.x + corner, b.x + b.w - corner, b.x + b.w }, dstY[4] = { b.y, b.y + corner, b.y + b.h - corner, b.y + b.h };
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                image(piece, srcX[col], srcY[row], srcX[col + 1] - srcX[col], srcY[row + 1] - srcY[row],
                      dstX[col], dstY[row], dstX[col + 1] - dstX[col], dstY[row + 1] - dstY[row], alpha);
    }
    // Icono centrado cuyo lado mayor mide `size`
    void icon(Piece piece, float cx, float cy, float size) {
        const PieceDef& d = kPieces[piece];
        const float k = size / std::max(d.w, d.h);
        const int iw = (int)std::lround(d.w * atlasScale), ih = (int)std::lround(d.h * atlasScale);
        image(piece, 0, 0, iw, ih, cx - d.w * k * 0.5f, cy - d.h * k * 0.5f, d.w * k, d.h * k, 255);
    }
    // Texto de GDI: se dibuja en blanco sobre negro en un DIB y el gris es la cobertura
    void text(const std::string& value, float x, float y, float size, uint32_t color, int align, bool bold = false) {
        if (value.empty()) return;
        const int wide = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), (int)value.size(), nullptr, 0);
        if (wide <= 0) return;
        std::wstring text((size_t)wide, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, value.c_str(), (int)value.size(), text.data(), wide);
        HDC dc = CreateCompatibleDC(nullptr);
        const int height = std::max(6, (int)std::lround(size * s));
        HFONT font = CreateFontW(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(dc, font);
        SIZE extent{};
        GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &extent);
        const int pad = height / 2 + 4, bw = extent.cx + pad * 2, bh = extent.cy + pad * 2;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = bw; info.bmiHeader.biHeight = -bh;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib && bits) {
            HGDIOBJ oldBitmap = SelectObject(dc, dib);
            std::memset(bits, 0, (size_t)bw * bh * 4);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            SetTextAlign(dc, TA_LEFT | TA_BASELINE | TA_NOUPDATECP);
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            const int baseline = pad + metrics.tmAscent;
            TextOutW(dc, pad, baseline, text.c_str(), (int)text.size());
            GdiFlush();
            const float ox = (align == 1 ? x * s - extent.cx * 0.5f : align == 2 ? x * s - (float)extent.cx : x * s);
            const int dx = (int)std::lround(ox) - pad, dy = (int)std::lround(y * s) - baseline;
            const float a = ((color >> 24) & 255u) / 255.f, cr = ((color >> 16) & 255u) / 255.f, cg = ((color >> 8) & 255u) / 255.f, cb = (color & 255u) / 255.f;
            const uint32_t* src = static_cast<const uint32_t*>(bits);
            for (int ty = 0; ty < bh; ++ty)
                for (int tx = 0; tx < bw; ++tx) {
                    const uint32_t p = src[(size_t)ty * bw + tx];
                    const float cover = (((p >> 16) & 255u) + ((p >> 8) & 255u) + (p & 255u)) / (3.f * 255.f) * a;
                    if (cover > 0.f) blend(tx + dx, ty + dy, cr * cover, cg * cover, cb * cover, cover);
                }
            SelectObject(dc, oldBitmap);
        }
        if (dib) DeleteObject(dib);
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
    }
    void roundRect(const Box& b, float radius, uint32_t color, float stroke = 0.f) {
        const float x0 = b.x * s, y0 = b.y * s, x1 = (b.x + b.w) * s, y1 = (b.y + b.h) * s, r = radius * s, half = stroke * s * 0.5f;
        const float a = ((color >> 24) & 255u) / 255.f, cr = ((color >> 16) & 255u) / 255.f, cg = ((color >> 8) & 255u) / 255.f, cb = (color & 255u) / 255.f;
        int ix0, iy0, ix1, iy1;
        bounds(x0 - half - 1.f, y0 - half - 1.f, x1 + half + 1.f, y1 + half + 1.f, ix0, iy0, ix1, iy1);
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, hx = (x1 - x0) * 0.5f - r, hy = (y1 - y0) * 0.5f - r;
        for (int py = iy0; py < iy1; ++py)
            for (int pxl = ix0; pxl < ix1; ++pxl) {
                float qx = pxl + 0.5f, qy = py + 0.5f;
                unrotate(qx, qy);
                const float dx = std::max(std::fabs(qx - cx) - hx, 0.f), dy = std::max(std::fabs(qy - cy) - hy, 0.f);
                const float dist = std::hypot(dx, dy) - r;  // negativo dentro
                const float cover = stroke > 0.f ? std::clamp(half + 0.5f - std::fabs(dist), 0.f, 1.f) : std::clamp(0.5f - dist, 0.f, 1.f);
                if (cover > 0.f) blend(pxl, py, cr * a * cover, cg * a * cover, cb * a * cover, a * cover);
            }
    }
    // Sube el lienzo a la textura (RGBA, alfa premultiplicado)
    void upload(GLuint texture, int width, int height);
};
#endif  // N64_WINDOWS

constexpr uint32_t kWhite = 0xFFF2F3F5u, kGrey = 0xFFB4BAC4u, kDim = 0xFF8C929Cu;

void button(Painter& p, int item, const std::string& label, bool selected = false, Piece icon = PIECE_COUNT, float textSize = 32.f) {
    const Box& b = kBoxes[item];
    p.sliced(selected || g_pressed == item ? BUTTON_ON : BUTTON, b, 16, 19.f);
    float cx = b.x + b.w * 0.5f;
    if (icon != PIECE_COUNT) { p.icon(icon, b.x + 52.f, b.y + b.h * 0.5f, 34.f); cx += 24.f; }
    p.text(label, cx, b.y + b.h * 0.5f + textSize * 0.36f, textSize, kWhite, j.alignCenter, selected);
}

void slider(Painter& p, int item, int value) {
    const Box& b = kBoxes[item];
    const float cy = b.y + b.h * 0.5f, left = b.x + 26.f, width = b.w - 52.f, knob = left + width * value / 100.f;
    p.sliced(TRACK, { left - 8.f, cy - 8.f, width + 16.f, 16.f }, 6, 8.f);
    if (value > 0) p.sliced(TRACK_FILL, { left - 8.f, cy - 7.f, knob - left + 16.f, 14.f }, 5, 7.f);
    p.icon(KNOB, knob, cy, 56.f);
}

int cheatPages() { return std::max(1, (gameshark::count() + kCheatRows - 1) / kCheatRows); }

// true si el elemento existe en la pagina visible
bool visible(int item) {
    if (g_vrPage) return item >= VR_BACK && item <= VR_SIDE;
    if (g_tunePage) return item >= DZ_BACK && item <= DZ_HORIZ_MODE;
    if (item == CLOSE || item == RESUME || item == RESET || (item >= TAB0 && item <= TAB4)) return true;
    if (g_tab == TAB_GENERAL) return (item >= SLOT1 && item <= LOAD) || item == VOLUME || item == RUMBLE_PAK || item == EXPANSION_PAK;
    if (g_tab == TAB_CONTROLS) {
#ifndef N64_WINDOWS
        if (item == OPACITY || item == TOGGLE_PAD) return true;
#endif
        return item >= CT_ROW0 && item <= CT_RESET;
    }
    if (g_tab == TAB_GYRO) {
        return item >= GYRO_MODE && item <= DZ_OPEN;
    }
    if (g_tab == TAB_GRAPHICS) {
        if (item == ASPECT || item == RENDER_SCALE || item == MSAA_SAMPLES || item == SHADER_CACHE || item == SHOW_FPS) return true;
        if (item == FRAME_RATE) return g_fpsAdjustable;
#ifdef N64_QUEST
        if (item == VR_OPEN) return true;
#endif
        return false;
    }
    if (g_tab == TAB_CHEATS) {
        if (gameshark::count() <= 0) return false;
        if (item >= CH_ROW0 && item < CH_ROW0 + kCheatRows) return g_page * kCheatRows + item - CH_ROW0 < gameshark::count();
        if (item == CH_PREV || item == CH_NEXT) return cheatPages() > 1;
        return item == CH_ALL_OFF;
    }
    return false;
}

// Primeros `limit` caracteres (no bytes) de un texto UTF-8
std::string shorten(const std::string& text, size_t limit) {
    size_t characters = 0;
    for (size_t i = 0; i < text.size(); ++i)
        if (((unsigned char)text[i] & 0xC0) != 0x80 && ++characters > limit) return text.substr(0, i) + "\u2026";
    return text;
}

void focusOutline(Painter& p) {
    if (!g_padFocus || !visible(g_focus)) return;
    const Box& b = kBoxes[g_focus];
    p.roundRect({ b.x - 6.f, b.y - 6.f, b.w + 12.f, b.h + 12.f }, 20.f, 0xFFFFD257u, 5.f);
}

const char* n64SlotName(int slot) {
    static const char* const kNames[BIND_COUNT] = {
        "Botón A", "Botón B", "Gatillo Z", "Start", "Botón L", "Botón R",
        "C-Arriba", "C-Abajo", "C-Izquierda", "C-Derecha",
        "Cruceta Arriba", "Cruceta Abajo", "Cruceta Izquierda", "Cruceta Derecha"
    };
    return (slot >= 0 && slot < BIND_COUNT) ? kNames[slot] : "?";
}

const char* padInputName(int pad) {
    static const char* const kPad[PAD_INPUT_COUNT] = {
        "-", "Cruz / A", "Círculo / B", "Cuadrado / X", "Triángulo / Y",
        "L1 / LB", "R1 / RB", "L2 / LT", "R2 / RT", "Options / Start", "Create / Back",
        "L3", "R3", "D-Pad Arriba", "D-Pad Abajo", "D-Pad Izquierda", "D-Pad Derecha",
        "Stick Der. Arriba", "Stick Der. Abajo", "Stick Der. Izq.", "Stick Der. Der."
    };
    return (pad >= 0 && pad < PAD_INPUT_COUNT) ? kPad[pad] : "?";
}

std::string vkInputName(int vk) {
    if (vk <= 0) return "-";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, (char)vk);
    switch (vk) {
        case 0x0D: return "Enter"; case 0x20: return "Espacio"; case 0x09: return "Tab";
        case 0x10: return "Shift"; case 0x11: return "Ctrl"; case 0x12: return "Alt";
        case 0x25: return "Flecha Izq"; case 0x26: return "Flecha Arr";
        case 0x27: return "Flecha Der"; case 0x28: return "Flecha Abj";
        default: { char b[16]; std::snprintf(b, sizeof(b), "Tecla 0x%02X", vk); return b; }
    }
}

void composeCheatsTab(Painter& p) {
    const int total = gameshark::count();
    if (total <= 0) {
        p.text("No hay trucos disponibles para este juego", 450.f, 440.f, 30.f, kGrey, j.alignCenter);
        p.text("Copia archivos .cht o .txt en:", 450.f, 495.f, 24.f, kDim, j.alignCenter);
        p.text(g_cheatFolder, 450.f, 530.f, 20.f, kDim, j.alignCenter);
        return;
    }
    std::string summary = std::to_string(total) + " trucos, " + std::to_string(gameshark::enabledCount()) + " activos";
    if (cheatPages() > 1) summary += "  ·  página " + std::to_string(g_page + 1) + " de " + std::to_string(cheatPages());
    p.text(summary, 48.f, 224.f, 26.f, kGrey, j.alignLeft);
    for (int row = 0; row < kCheatRows; ++row) {
        const int item = CH_ROW0 + row, index = g_page * kCheatRows + row;
        if (!visible(item)) continue;
        const Box& b = kBoxes[item];
        const bool on = gameshark::enabled(index), usable = gameshark::at(index).usable;
        p.sliced(on || g_pressed == item ? BUTTON_ON : BUTTON, b, 16, 19.f, usable ? 255 : 130);
        p.text(shorten(gameshark::at(index).name, usable ? 38 : 30), b.x + 24.f, b.y + 45.f, 28.f, usable ? kWhite : kDim, j.alignLeft);
        p.text(!usable ? "No compatible" : on ? "ON" : "OFF", b.x + b.w - 28.f, b.y + 46.f, usable ? 32.f : 24.f,
               on ? 0xFFFFD257u : usable ? kGrey : kDim, j.alignRight, on);
    }
    if (cheatPages() > 1) { button(p, CH_PREV, "Anterior", false, PIECE_COUNT, 28.f); button(p, CH_NEXT, "Siguiente", false, PIECE_COUNT, 28.f); }
    button(p, CH_ALL_OFF, "Desactivar todos", false, PIECE_COUNT, 26.f);
}

void composeControlsTab(Painter& p) {
#ifndef N64_WINDOWS
    slider(p, OPACITY, g_set.padOpacity);
    p.text(std::to_string(g_set.padOpacity) + " %", 645.f, 268.f, 28.f, kWhite, j.alignRight);
    button(p, TOGGLE_PAD, g_set.padOpacity > 0 ? "Ocultar" : "Mostrar", false, PIECE_COUNT, 28.f);
    p.text("Pulsa una acción y luego el botón o tecla  ·  Página " + std::to_string(g_ctrlPageIdx + 1) + "/2", 48.f, 304.f, 22.f, kGrey, j.alignLeft);
#else
    p.text("Pulsa una acción y luego el botón o tecla  ·  Página " + std::to_string(g_ctrlPageIdx + 1) + "/2", 48.f, 214.f, 23.f, kGrey, j.alignLeft);
#endif
    for (int row = 0; row < kCtrlRows; ++row) {
        const int item = CT_ROW0 + row, slot = g_ctrlPageIdx * kCtrlRows + row;
        if (slot >= BIND_COUNT) continue;
        const Box& b = kBoxes[item];
        const bool capturing = (g_captureSlot == slot);
        p.sliced(capturing || g_pressed == item ? BUTTON_ON : BUTTON, b, 16, 19.f);
        p.text(n64SlotName(slot), b.x + 24.f, b.y + 46.f, 28.f, kWhite, j.alignLeft, true);
        if (capturing) p.text("Pulsa botón o tecla...", b.x + b.w - 24.f, b.y + 46.f, 26.f, 0xFFFFD257u, j.alignRight, true);
        else {
            const ControlBinding& cb = g_ctrlMap.slots[slot];
            p.text(std::string(padInputName(cb.pad)) + "  |  " + vkInputName(cb.vk), b.x + b.w - 24.f, b.y + 46.f, 24.f, kGrey, j.alignRight);
        }
    }
    button(p, CT_PREV, "Anterior", false, PIECE_COUNT, 28.f);
    button(p, CT_NEXT, "Siguiente", false, PIECE_COUNT, 28.f);
    button(p, CT_RESET, "Restaurar por defecto", false, PIECE_COUNT, 26.f);
}
#ifdef N64_QUEST
float vrMetres(int value, float lo, float hi) { return lo + (hi - lo) * value / 100.f; }
std::string metresText(int value, float lo, float hi) { char t[16]; std::snprintf(t, sizeof(t), "%.1f m", vrMetres(value, lo, hi)); return t; }
const char* aimModeName() { return g_set.aimMode == 0 ? "Giroscopio: sensor del pulgar" : g_set.aimMode == 1 ? "Giroscopio: mantener el gatillo" : "Giroscopio: desactivado"; }
void composeVr(Painter& p) {
    p.icon(I_SCREEN, 70.f, 68.f, 46.f); p.text("Pantalla VR", 116.f, 85.f, 50.f, kWhite, j.alignLeft, true);
    button(p, VR_BACK, ""); p.icon(I_BACK, kBoxes[VR_BACK].x + 38.f, kBoxes[VR_BACK].y + 38.f, 36.f);
    button(p, VR_FOLLOW, g_set.vrFollow ? "Pegada a la cabeza" : "Flotante", g_set.vrFollow != 0, PIECE_COUNT, 26.f);
    p.text("Distancia", 48.f, 303.f, 30.f, kWhite, j.alignLeft); p.text(metresText(g_set.vrDistance, 1.f, 5.f), 852.f, 303.f, 30.f, kWhite, j.alignRight); slider(p, VR_DIST, g_set.vrDistance);
    p.text("Tamaño", 48.f, 463.f, 30.f, kWhite, j.alignLeft); p.text(metresText(g_set.vrSize, 1.f, 6.f), 852.f, 463.f, 30.f, kWhite, j.alignRight); slider(p, VR_SIZE, g_set.vrSize);
    p.text("Curvatura", 48.f, 623.f, 30.f, kWhite, j.alignLeft); p.text(g_set.vrCurve == 0 ? "plana" : std::to_string(g_set.vrCurve) + " %", 852.f, 623.f, 30.f, kWhite, j.alignRight); slider(p, VR_CURVE, g_set.vrCurve);
    button(p, VR_MODE, aimModeName(), g_set.aimMode != 2, PIECE_COUNT, 32.f);
    p.text("Sensibilidad del giro", 48.f, 810.f, 30.f, kWhite, j.alignLeft); p.text(std::to_string(g_set.aimSensitivity) + " %", 852.f, 810.f, 30.f, kWhite, j.alignRight); slider(p, VR_SENS, g_set.aimSensitivity);
    slider(p, VR_HEIGHT, g_set.vrOffsetY); slider(p, VR_SIDE, g_set.vrOffsetX);
    focusOutline(p);
}
#endif

void composeTunePage(Painter& p) {
    p.icon(I_PAD, 70.f, 68.f, 44.f);
    p.text("Zonas muertas y apuntado", 116.f, 84.f, 40.f, kWhite, j.alignLeft, true);
    button(p, DZ_BACK, "");
    p.icon(I_BACK, kBoxes[DZ_BACK].x + 38.f, kBoxes[DZ_BACK].y + 38.f, 36.f);

    const char* kAimNames[3] = { "Velocidad (Ratón)", "Puntero Virtual (Wii)", "Inyección 1:1 (RDRAM)" };
    p.text("Estilo de apuntado Giro", 48.f, 266.f, 27.f, kWhite, j.alignLeft);
    button(p, DZ_AIM_STYLE, kAimNames[std::clamp(g_set.gyroAimStyle, 0, 2)], g_set.gyroAimStyle > 0, PIECE_COUNT, 23.f);

    const char* kHorizNames[3] = { "Puntero (Yaw)", "Volante (Roll)", "Combinado" };
    p.text("Uso / Eje horizontal", 48.f, 346.f, 27.f, kWhite, j.alignLeft);
    button(p, DZ_HORIZ_MODE, kHorizNames[std::clamp(g_set.gyroHorizMode, 0, 2)], g_set.gyroHorizMode > 0, PIECE_COUNT, 24.f);

    p.text("Compensar zona muerta Giro", 48.f, 426.f, 27.f, kWhite, j.alignLeft);
    button(p, DZ_GYRO, std::to_string(g_set.gyroDeadzone) + " %", g_set.gyroDeadzone > 0, PIECE_COUNT, 25.f);

    p.text("Zona muerta Stick Izquierdo", 48.f, 506.f, 27.f, kWhite, j.alignLeft);
    button(p, DZ_STICK_L, std::to_string(g_set.stickLeftDeadzone) + " %", false, PIECE_COUNT, 25.f);

    p.text("Zona muerta Stick Derecho / C", 48.f, 586.f, 27.f, kWhite, j.alignLeft);
    button(p, DZ_STICK_R, std::to_string(g_set.stickRightDeadzone) + " %", false, PIECE_COUNT, 25.f);

    p.text("Puntero ignora giro de muñeca; Volante usa inclinación lateral", 48.f, 668.f, 21.f, kGrey, j.alignLeft);
}

void composePanel(Painter& p, float height) {
    ensureBoxes();
    p.sliced(PANEL, { 0.f, 0.f, kPanelW, height }, 20, 34.f, 232);
    if (g_tunePage) { composeTunePage(p); return; }
#ifdef N64_QUEST
    if (g_vrPage) { composeVr(p); return; }
#endif
    p.icon(I_PAUSE, 70.f, 68.f, 44.f);
    p.text("Pausa", 114.f, 84.f, 48.f, kWhite, j.alignLeft, true);
    button(p, CLOSE, "");
    p.icon(I_BACK, kBoxes[CLOSE].x + 38.f, kBoxes[CLOSE].y + 38.f, 36.f);

    const int activeCheats = gameshark::enabledCount();
    const std::string cheatTabLabel = activeCheats ? "Trucos (" + std::to_string(activeCheats) + ")" : "Trucos";
    button(p, TAB0, "General", g_tab == TAB_GENERAL, PIECE_COUNT, 22.f);
    button(p, TAB1, "Controles", g_tab == TAB_CONTROLS, PIECE_COUNT, 22.f);
    button(p, TAB2, "Giroscopio", g_tab == TAB_GYRO, PIECE_COUNT, 22.f);
    button(p, TAB3, "Gráficos", g_tab == TAB_GRAPHICS, PIECE_COUNT, 22.f);
    button(p, TAB4, cheatTabLabel, g_tab == TAB_CHEATS, PIECE_COUNT, 21.f);

    if (g_tab == TAB_GENERAL) {
        p.icon(I_STATE, 72.f, 224.f, 38.f);
        p.text("Estados guardados", 112.f, 235.f, 32.f, kGrey, j.alignLeft, true);
        for (int i = 0; i < kMenuSlots; ++i) button(p, SLOT1 + i, "Ranura " + std::to_string(i + 1), g_set.slot == i, PIECE_COUNT, 30.f);
        button(p, SAVE, "Guardar", false, I_STATE, 30.f);
        button(p, LOAD, "Cargar", false, I_EXIT, 30.f);
        p.text(g_status.empty() ? "Ranura " + std::to_string(g_set.slot + 1) + ": " + g_slotInfo[g_set.slot] : g_status,
               450.f, 472.f, 27.f, g_status.empty() ? kDim : kWhite, j.alignCenter);
        p.icon(I_SPEAKER, 72.f, 526.f, 40.f);
        p.text("Audio", 112.f, 537.f, 32.f, kGrey, j.alignLeft, true);
        p.icon(I_SPEAKER, 76.f, kBoxes[VOLUME].y + 36.f, 44.f);
        slider(p, VOLUME, g_set.volume);
        p.text(std::to_string(g_set.volume) + " %", 852.f, kBoxes[VOLUME].y + 47.f, 30.f, kWhite, j.alignRight);
        p.text("Guardado automático por juego (Game ID)", 450.f, 750.f, 24.f, kDim, j.alignCenter);
        button(p, RUMBLE_PAK, g_set.rumblePak ? "☑ Rumble Pak" : "☐ Rumble Pak", g_set.rumblePak, PIECE_COUNT, 27.f);
        button(p, EXPANSION_PAK, g_set.expansionPak ? "☑ Expansion Pak" : "☐ Expansion Pak", g_set.expansionPak, PIECE_COUNT, 27.f);
        p.text("Sin Rumble queda el Controller Pak · se aplica al reiniciar", 450.f, 896.f, 22.f, kDim, j.alignCenter);
    } else if (g_tab == TAB_CONTROLS) {
        composeControlsTab(p);
    } else if (g_tab == TAB_GYRO) {
        p.icon(I_PAD, 72.f, 200.f, 34.f);
#ifdef N64_QUEST
        p.text("Giroscopio de los mandos Touch (mando derecho)", 112.f, 210.f, 27.f, kGrey, j.alignLeft, true);
#else
        p.text("Giroscopio DualSense PS5", 112.f, 210.f, 27.f, kGrey, j.alignLeft, true);
#endif
        const char* kGyroNames[4] = { "Desactivado", "Mantener botón", "Toggle (Botón)", "Siempre activo" };
        p.text("Modo de activación", 48.f, 260.f, 25.f, kWhite, j.alignLeft);
        button(p, GYRO_MODE, kGyroNames[std::clamp(g_set.gyroMode, 0, 3)], g_set.gyroMode > 0, PIECE_COUNT, 23.f);
        p.text("Botón activador", 48.f, 320.f, 25.f, kWhite, j.alignLeft);
#ifdef N64_QUEST
        button(p, GYRO_TRIG, g_set.aimMode == 0 ? "Sensor del pulgar" : g_set.aimMode == 1 ? "Gatillo derecho" : "Ninguno", g_set.aimMode != 2 && (g_set.gyroMode == 1 || g_set.gyroMode == 2), PIECE_COUNT, 23.f);
#else
        button(p, GYRO_TRIG, g_captureGyroTrig ? "Pulsa botón..." : padInputName(g_set.gyroTriggerPad), g_captureGyroTrig || g_set.gyroMode == 1 || g_set.gyroMode == 2, PIECE_COUNT, 23.f);
#endif
        p.text("Sensibilidad", 48.f, 380.f, 25.f, kWhite, j.alignLeft);
        button(p, GYRO_SENS, std::to_string(g_set.gyroSensitivity) + " %", g_set.gyroMode > 0, PIECE_COUNT, 24.f);
        p.text("Controla (Destino)", 48.f, 440.f, 25.f, kWhite, j.alignLeft);
        button(p, GYRO_TARGET, g_set.gyroTarget == 1 ? "Botones C" : "Stick Analógico", g_set.gyroMode > 0, PIECE_COUNT, 23.f);
        p.text("Eje vertical (Y)", 48.f, 500.f, 25.f, kWhite, j.alignLeft);
        button(p, GYRO_INVY, g_set.gyroInvertY ? "Invertido" : "Normal", g_set.gyroInvertY, PIECE_COUNT, 23.f);
        p.text("Compensar zona muerta", 48.f, 560.f, 25.f, kWhite, j.alignLeft);
        button(p, GYRO_DEADZONE, std::to_string(g_set.gyroDeadzone) + " %", g_set.gyroDeadzone > 0, PIECE_COUNT, 24.f);

        // Monitor en tiempo real tipo Steam Input (y=588..686) usando piezas nativas del atlas
        p.sliced(BUTTON, { 48.f, 588.f, 804.f, 96.f }, 16, 14.f, 220);
        const float cx = 104.f, cy = 636.f, rad = 36.f;
        p.sliced(TRACK, { cx - rad, cy - rad, rad * 2.f, rad * 2.f }, 8, rad, 255);
        p.sliced(TRACK, { cx - 1.5f, cy - rad + 4.f, 3.f, rad * 2.f - 8.f }, 2, 1.f, 160);
        p.sliced(TRACK, { cx - rad + 4.f, cy - 1.5f, rad * 2.f - 8.f, 3.f }, 2, 1.f, 160);
        const float dotX = cx + std::clamp(g_gyroLiveX.load() * 28.f, -28.f, 28.f);
        const float dotY = cy - std::clamp(g_gyroLiveY.load() * 28.f, -28.f, 28.f);
        const float noise = g_gyroLiveNoise.load();
        p.icon(KNOB, dotX, dotY, 24.f);

        const float prog = g_gyroCalibProg.load();
        if (prog > 0.f && prog < 1.f) {
            p.text("Calibrando (3 seg)... deja el mando quieto sobre la mesa", 160.f, 626.f, 22.f, kWhite, j.alignLeft, true);
            p.sliced(TRACK, { 160.f, 646.f, 666.f, 18.f }, 8, 9.f, 255);
            p.sliced(TRACK_FILL,  { 160.f, 646.f, std::max(18.f, 666.f * prog), 18.f }, 8, 9.f, 255);
        } else {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Ruido sensor: %.4f rad/s  (%s)", noise, noise < 0.015f ? "Quieto / Estable" : "En movimiento");
            p.text(buf, 160.f, 628.f, 22.f, kWhite, j.alignLeft, true);
            p.text(g_set.gyroCalibrated ? "Estado: Calibrado y guardado" : "Consejo: Apoya el mando y pulsa Calibrar (3 seg)", 160.f, 662.f, 20.f, kGrey, j.alignLeft);
        }

        button(p, GYRO_CALIB, (prog > 0.f && prog < 1.f) ? "Calibrando..." : "Calibrar y centrar (3 segundos)", false, PIECE_COUNT, 24.f);
        button(p, DZ_OPEN, "Zonas muertas y estilo de apuntado...", g_set.gyroAimStyle > 0, PIECE_COUNT, 24.f);
    } else if (g_tab == TAB_GRAPHICS) {
        p.icon(I_SCREEN, 72.f, 214.f, 38.f);
        p.text("Calidad gráfica y pantalla", 112.f, 225.f, 31.f, kGrey, j.alignLeft, true);
        p.text("Relación de aspecto", 48.f, 297.f, 29.f, kWhite, j.alignLeft);
        button(p, ASPECT, g_set.fullScreen ? "Completa" : "4:3", false, PIECE_COUNT, 28.f);
        if (g_fpsAdjustable) {
            p.text("Límite de FPS", 48.f, 381.f, 29.f, kWhite, j.alignLeft);
            button(p, FRAME_RATE, std::to_string(shownFps()) + " FPS", false, PIECE_COUNT, 28.f);
        }
        char resBuf[32];
        const int sc = std::clamp(g_set.renderScale, 1, 12);
        if (sc == 6) std::snprintf(resBuf, sizeof(resBuf), "2K (1920×1440)");
        else if (sc == 9) std::snprintf(resBuf, sizeof(resBuf), "4K (2880×2160)");
        else if (sc == 12) std::snprintf(resBuf, sizeof(resBuf), "4K+ (3840×2880)");
        else std::snprintf(resBuf, sizeof(resBuf), "%dx (%d×%d)", sc, 320 * sc, 240 * sc);
        p.text("Resolución interna", 48.f, 465.f, 29.f, kWhite, j.alignLeft);
        button(p, RENDER_SCALE, resBuf, sc > 1, PIECE_COUNT, 24.f);
        p.text("Suavizado MSAA", 48.f, 549.f, 29.f, kWhite, j.alignLeft);
        button(p, MSAA_SAMPLES, g_set.msaaSamples == 0 ? "Off" : std::to_string(g_set.msaaSamples) + "x", g_set.msaaSamples > 0, PIECE_COUNT, 28.f);
        p.text("Caché de shaders", 48.f, 633.f, 29.f, kWhite, j.alignLeft);
        button(p, SHADER_CACHE, g_set.shaderCache ? "Activada" : "Desactivada", g_set.shaderCache, PIECE_COUNT, 27.f);
        p.text("Contador de FPS", 48.f, 717.f, 29.f, kWhite, j.alignLeft);
        button(p, SHOW_FPS, g_set.showFps ? "Activado" : "Desactivado", g_set.showFps, PIECE_COUNT, 27.f);
#ifdef N64_QUEST
        button(p, VR_OPEN, "Configurar Pantalla VR y apuntado", false, I_SCREEN, 28.f);
#endif
    } else if (g_tab == TAB_CHEATS) {
        composeCheatsTab(p);
    }

    button(p, RESUME, "Reanudar", false, PIECE_COUNT, 34.f);
    button(p, RESET, g_resetArmedUntil ? "¿Reiniciar? Toca otra vez" : "Reiniciar", g_resetArmedUntil != 0, PIECE_COUNT,
           g_resetArmedUntil ? 26.f : 34.f);
    p.text("Esc / Create / Select abren y cierran el menú", 450.f, 1048.f, 23.f, kDim, j.alignCenter);
    focusOutline(p);
}

// ---- GL --------------------------------------------------------------------------------------
GLuint g_prog = 0, g_vao = 0, g_vbo = 0, g_panelTex = 0, g_handleTex = 0, g_whiteTex = 0, g_fpsTex = 0;
int g_shownLiveFps = -1; float g_liveFps = 0.f;
GLint g_uColor = -1;
int g_texW = 0, g_texH = 0, g_handleW = 0, g_handleH = 0;
std::vector<uint8_t> g_pixels;

#ifdef N64_WINDOWS
void Painter::upload(GLuint texture, int width, int height) {
    g_pixels.resize((size_t)width * height * 4);
    const float* srcPx = px.data(); uint8_t* dstPx = g_pixels.data(); const size_t nPx = g_pixels.size(); for (size_t i = 0; i < nPx; ++i) { const float v = srcPx[i]; dstPx[i] = v <= 0.f ? 0u : (v >= 1.f ? 255u : (uint8_t)(v * 255.f + 0.5f)); }
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_pixels.data());
}
#else
void uploadBitmap(JNIEnv* env, jobject bitmap, GLuint texture, int w, int h) {
    g_pixels.resize((size_t)w * h * 4);
    jobject buffer = env->NewDirectByteBuffer(g_pixels.data(), (jlong)g_pixels.size());
    env->CallVoidMethod(bitmap, j.copyPixels, buffer);  // RGBA con alfa premultiplicado
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_pixels.data());
    env->CallVoidMethod(bitmap, env->GetMethodID(j.bitmap, "recycle", "()V"));
}
void Painter::upload(GLuint texture, int w, int h) { uploadBitmap(env, bitmap, texture, w, h); }
#endif

GLuint makeTexture() {
    GLuint id = 0;
    glGenTextures(1, &id); glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}

void ensureGl() {
    if (g_prog) return;
    auto compile = [](GLenum type, const char* src) { GLuint sh = glCreateShader(type); glShaderSource(sh, 1, &src, nullptr); glCompileShader(sh); return sh; };
    GLuint vs = compile(GL_VERTEX_SHADER, "#version 300 es\nlayout(location=0)in vec2 p;layout(location=1)in vec2 u;out vec2 v;void main(){v=u;gl_Position=vec4(p,0,1);}");
    GLuint fs = compile(GL_FRAGMENT_SHADER, "#version 300 es\nprecision mediump float;in vec2 v;uniform sampler2D t;uniform vec4 uColor;out vec4 c;void main(){c=texture(t,v)*uColor;}");
    g_prog = glCreateProgram(); glAttachShader(g_prog, vs); glAttachShader(g_prog, fs); glLinkProgram(g_prog);
    glDeleteShader(vs); glDeleteShader(fs);
    g_uColor = glGetUniformLocation(g_prog, "uColor");
    glGenVertexArrays(1, &g_vao); glGenBuffers(1, &g_vbo);
    g_panelTex = makeTexture(); g_handleTex = makeTexture(); g_whiteTex = makeTexture(); g_fpsTex = makeTexture();
    const uint32_t white = 0xFFFFFFFFu;
    glBindTexture(GL_TEXTURE_2D, g_whiteTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    g_texW = g_texH = g_handleW = g_handleH = 0; g_dirty = true;
}

void quad(GLuint texture, float x, float y, float w, float h, int screenW, int screenH, float r, float g, float b, float a) {
    const float x0 = x / screenW * 2.f - 1.f, x1 = (x + w) / screenW * 2.f - 1.f;
    const float y0 = 1.f - y / screenH * 2.f, y1 = 1.f - (y + h) / screenH * 2.f;
    const float v[] = { x0, y0, 0, 0, x1, y0, 1, 0, x0, y1, 0, 1, x1, y1, 1, 1 };
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform4f(g_uColor, r, g, b, a);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// ---- Interaccion -----------------------------------------------------------------------------
MenuAction open() {
    if (g_open) return MenuAction::None;
    g_open = true; g_dirty = true; g_pressed = NONE; g_pointer = -1; g_focus = RESUME; g_padFocus = false;
    g_status.clear(); g_resetArmedUntil = 0; g_lastDrawNs = nowNs(); g_vrPage = false; g_tunePage = false; g_captureSlot = -1; g_captureGyroTrig = false;
    return MenuAction::Opened;
}

MenuAction close() {
    if (!g_open) return MenuAction::None;
    g_open = false; g_dirty = true; g_pressed = NONE; g_pointer = -1; g_resetArmedUntil = 0; g_captureSlot = -1; g_lastDrawNs = nowNs();
    saveSettings();
    return MenuAction::Closed;
}

MenuAction changed() { g_settingsUnsaved = true; g_dirty = true; return MenuAction::SettingsChanged; }

MenuAction setSlider(int item, int value) {
    value = std::clamp(value, 0, 100);
    int& target = item == OPACITY ? g_set.padOpacity : item == VOLUME ? g_set.volume : item == VR_DIST ? g_set.vrDistance
                : item == VR_SIZE ? g_set.vrSize : item == VR_CURVE ? g_set.vrCurve : item == VR_HEIGHT ? g_set.vrOffsetY
                : item == VR_SIDE ? g_set.vrOffsetX : g_set.aimSensitivity;
    if (value == target) return MenuAction::None;
    target = value;
    return changed();
}

MenuAction activate(int item) {
    g_dirty = true;
    if (item != RESET) g_resetArmedUntil = 0;
    if (item >= TAB0 && item <= TAB4) {
        g_tab = item - TAB0;
        g_captureSlot = -1;
        return MenuAction::None;
    }
    if (item >= CT_ROW0 && item < CT_ROW0 + kCtrlRows) {
        const int slot = g_ctrlPageIdx * kCtrlRows + (item - CT_ROW0);
        if (slot < BIND_COUNT) g_captureSlot = (g_captureSlot == slot) ? -1 : slot;
        return MenuAction::None;
    }
    if (item >= CH_ROW0 && item < CH_ROW0 + kCheatRows) {
        const int index = g_page * kCheatRows + item - CH_ROW0;
        if (index >= gameshark::count() || !gameshark::at(index).usable) return MenuAction::None;
        gameshark::setEnabled(index, !gameshark::enabled(index));
        return MenuAction::CheatsChanged;
    }
    switch (item) {
        case CLOSE: case RESUME: return close();
        case CT_PREV: case CT_NEXT: g_captureSlot = -1; g_ctrlPageIdx = (g_ctrlPageIdx + 1) % 2; return MenuAction::None;
        case CT_RESET: g_captureSlot = -1; resetDefaultControls(); saveControls(); return MenuAction::SettingsChanged;
        case DZ_OPEN: g_tunePage = true; g_focus = DZ_AIM_STYLE; g_dirty = true; return MenuAction::None;
        case DZ_BACK: g_tunePage = false; g_focus = DZ_OPEN; g_dirty = true; return MenuAction::None;
        case DZ_AIM_STYLE: g_set.gyroAimStyle = (g_set.gyroAimStyle + 1) % 3; return changed();
        case DZ_HORIZ_MODE: g_set.gyroHorizMode = (g_set.gyroHorizMode + 1) % 3; return changed();
        case DZ_GYRO: g_set.gyroDeadzone = (g_set.gyroDeadzone >= 35) ? 0 : g_set.gyroDeadzone + 5; return changed();
        case DZ_STICK_L: g_set.stickLeftDeadzone = (g_set.stickLeftDeadzone >= 35) ? 5 : g_set.stickLeftDeadzone + 5; return changed();
        case DZ_STICK_R: g_set.stickRightDeadzone = (g_set.stickRightDeadzone >= 75) ? 10 : g_set.stickRightDeadzone + 5; return changed();
        case VR_BACK: g_vrPage = false; g_focus = VR_OPEN; return MenuAction::None;
        case VR_OPEN: g_vrPage = true; g_focus = VR_DIST; return MenuAction::None;
        case VR_MODE: g_set.aimMode = (g_set.aimMode + 1) % 3; return changed();
        case VR_FOLLOW: g_set.vrFollow = !g_set.vrFollow; return changed();
        case CH_PREV: g_page = (g_page + cheatPages() - 1) % cheatPages(); return MenuAction::None;
        case CH_NEXT: g_page = (g_page + 1) % cheatPages(); return MenuAction::None;
        case CH_ALL_OFF:
            for (int i = 0; i < gameshark::count(); ++i) gameshark::setEnabled(i, false);
            return MenuAction::CheatsChanged;
        case TOGGLE_PAD:
            if (g_set.padOpacity >= kVisibleOpacity) g_lastOpacity = g_set.padOpacity;
            g_set.padOpacity = g_set.padOpacity > 0 ? 0 : g_lastOpacity;
            return changed();
        case SLOT1: case SLOT2: case SLOT3: g_set.slot = item - SLOT1; g_status.clear(); return changed();
        case SAVE: return MenuAction::SaveState;
        case LOAD: return MenuAction::LoadState;
        case ASPECT: g_set.fullScreen = !g_set.fullScreen; return changed();
        case RENDER_SCALE: {
            static const int kSteps[] = { 1, 2, 3, 4, 6, 9, 12 };
            int next = 1;
            for (int i = 0; i < 7; ++i) if (kSteps[i] == g_set.renderScale) { next = kSteps[(i + 1) % 7]; break; }
            g_set.renderScale = next;
            return changed();
        }
        case MSAA_SAMPLES: g_set.msaaSamples = (g_set.msaaSamples == 0) ? 2 : (g_set.msaaSamples == 2 ? 4 : 0); return changed();
        case SHADER_CACHE: g_set.shaderCache = !g_set.shaderCache; return changed();
        case GYRO_MODE: g_set.gyroMode = (g_set.gyroMode + 1) % 4; g_captureGyroTrig = false; return changed();
#ifdef N64_QUEST
        case GYRO_TRIG: g_set.aimMode = (g_set.aimMode + 1) % 3; return changed();  // en el visor el activador es el sensor del pulgar o el gatillo
#else
        case GYRO_TRIG: g_captureGyroTrig = !g_captureGyroTrig; g_captureSlot = -1; g_dirty = true; return MenuAction::None;
#endif
        case GYRO_SENS: g_set.gyroSensitivity = (g_set.gyroSensitivity >= 200) ? 40 : g_set.gyroSensitivity + 40; return changed();
        case GYRO_TARGET: g_set.gyroTarget = (g_set.gyroTarget + 1) % 2; return changed();
        case GYRO_INVY: g_set.gyroInvertY = !g_set.gyroInvertY; return changed();
        case GYRO_DEADZONE: g_set.gyroDeadzone = (g_set.gyroDeadzone >= 30) ? 0 : g_set.gyroDeadzone + 5; return changed();
        case GYRO_CALIB: g_gyroRecalibReq.store(true); menu_set_status("Giroscopio calibrado y centrado"); return MenuAction::None;
        case SHOW_FPS: g_set.showFps = !g_set.showFps; return changed();
        case RUMBLE_PAK: g_set.rumblePak = !g_set.rumblePak; menu_set_status("Reinicia el juego para aplicar"); return changed();
        case EXPANSION_PAK: g_set.expansionPak = !g_set.expansionPak; menu_set_status("Reinicia el juego para aplicar"); return changed();
        case FRAME_RATE: {
            if (!g_fpsAdjustable) return MenuAction::None;
            const int next = shownFps() == 60 ? 30 : 60;
            g_set.fpsLimit = next == g_gameFps ? 0 : next;
            return changed();
        }
        case RESET:
            if (g_resetArmedUntil && nowNs() < g_resetArmedUntil) { g_resetArmedUntil = 0; saveSettings(); return MenuAction::Reset; }
            g_resetArmedUntil = nowNs() + 4000000000ull;
            return MenuAction::None;
        default: return MenuAction::None;
    }
}

// Elemento bajo un punto (en unidades de diseno); la zona de toque excede un poco al dibujo
int itemAt(float x, float y) {
    for (int i = 0; i < ITEM_COUNT; ++i) {
        const Box& b = kBoxes[i];
        if (visible(i) && x >= b.x - 4.f && x <= b.x + b.w + 4.f && y >= b.y - 4.f && y <= b.y + b.h + 4.f) return i;
    }
    return NONE;
}

int sliderValue(int item, float x) {
    const Box& b = kBoxes[item];
    return (int)std::lround((x - b.x - 26.f) / (b.w - 52.f) * 100.f);
}

}  // namespace

void menu_load_settings(const char* dataDir) {
    if (dataDir) g_cfgPath = std::string(dataDir) + "/menu.cfg";
    loadSettings();
}

void menu_init(struct android_app* app) {
    g_app = app;
    for (auto& info : g_slotInfo) info = "vacía";
    if (app->activity->internalDataPath) g_cfgPath = std::string(app->activity->internalDataPath) + "/menu.cfg";
    loadSettings();
    loadControls();
    if (j.ready) return;
#ifdef N64_WINDOWS
    j.ready = loadAtlas();
#else
    Env scope;
    if (!scope.env) return;
    initJava(scope.env);
    j.ready = !scope.env->ExceptionCheck() && loadAtlas(scope.env);
#endif
}

const MenuSettings& menu_settings() { return g_set; }
MenuSettings& menu_settings_mut() { return g_set; }
void menu_save_settings_now() { saveSettings(); }
void menu_save_controls_now() { saveControls(); }
void menu_reset_controls_now() { resetDefaultControls(); saveControls(); }
const char* menu_status_text() { return g_status.c_str(); }
const char* menu_slot_info_text(int slot) { return (slot >= 0 && slot < kMenuSlots) ? g_slotInfo[slot].c_str() : ""; }
float menu_live_fps() { return g_liveFps; }
void menu_set_stick_telemetry(float lRawX, float lRawY, float lOutX, float lOutY, float rRawX, float rRawY, float rOutX, float rOutY) {
    g_stLRawX.store(lRawX); g_stLRawY.store(lRawY); g_stLOutX.store(lOutX); g_stLOutY.store(lOutY);
    g_stRRawX.store(rRawX); g_stRRawY.store(rRawY); g_stROutX.store(rOutX); g_stROutY.store(rOutY);
}
void menu_get_stick_telemetry(float& lRawX, float& lRawY, float& lOutX, float& lOutY, float& rRawX, float& rRawY, float& rOutX, float& rOutY) {
    lRawX = g_stLRawX.load(); lRawY = g_stLRawY.load(); lOutX = g_stLOutX.load(); lOutY = g_stLOutY.load();
    rRawX = g_stRRawX.load(); rRawY = g_stRRawY.load(); rOutX = g_stROutX.load(); rOutY = g_stROutY.load();
}
void menu_get_gyro_telemetry(float& gx, float& gy, float& noise, float& calibProg) {
    gx = g_gyroLiveX.load(); gy = g_gyroLiveY.load(); noise = g_gyroLiveNoise.load(); calibProg = g_gyroCalibProg.load();
}
void menu_set_frame_rate(int gameFps, bool adjustable) {
    g_gameFps = gameFps; g_fpsAdjustable = adjustable; g_dirty = true;
    kBoxes[VOLUME].y = adjustable ? 822.f : 746.f;
}
bool menu_is_open() { return g_open; }
void menu_close() { close(); }
void menu_set_status(const char* text) { g_status = text ? text : ""; g_dirty = true; }
void menu_set_live_fps(float fps) { g_liveFps = fps; }
bool menu_consume_gyro_recalibrate() { return g_gyroRecalibReq.exchange(false); }
void menu_set_gyro_telemetry(float gx, float gy, float noise, float calibProgress) {
    g_gyroLiveX.store(gx);
    g_gyroLiveY.store(gy);
    g_gyroLiveNoise.store(noise);
    const float prevP = g_gyroCalibProg.exchange(calibProgress);
    if (g_open && g_tab == TAB_GYRO && !g_tunePage && !g_vrPage) {
        static uint64_t s_lastTextAt = 0;
        const uint64_t now = nowNs();
        const bool stateFlip = (prevP <= 0.f && calibProgress > 0.f) || (prevP < 1.f && calibProgress >= 1.f);
        if (stateFlip || (now - s_lastTextAt >= 250000000ull)) {
            s_lastTextAt = now;
            g_dirty = true;
        }
    }
}
void menu_save_gyro_bias(float bx, float by, float bz) {
    g_set.gyroBiasX = bx; g_set.gyroBiasY = by; g_set.gyroBiasZ = bz; g_set.gyroCalibrated = true;
    saveSettings();
    menu_set_status("Calibrado (3s) y guardado");
}
void menu_set_cheat_folder(const char* folder) { g_cheatFolder = folder ? folder : ""; g_dirty = true; }
void menu_set_controls_folder(const char* folder) {
    g_controlsFolder = folder ? folder : "";
    loadControls();
    g_dirty = true;
}
const ControlMap& menu_control_map() { return g_ctrlMap; }
bool menu_is_capturing() { return g_open && ((g_tab == TAB_CONTROLS && g_captureSlot >= 0) || (g_tab == TAB_GYRO && g_captureGyroTrig)); }
bool menu_capture_pad(int padInput) {
    if (!menu_is_capturing() || padInput <= PAD_NONE || padInput >= PAD_INPUT_COUNT) return false;
    if (g_captureGyroTrig) { g_set.gyroTriggerPad = padInput; if (g_set.gyroMode == 0 || g_set.gyroMode == 3) g_set.gyroMode = 2; g_captureGyroTrig = false; saveSettings(); g_dirty = true; return true; }
    g_ctrlMap.slots[g_captureSlot].pad = padInput;
    g_ctrlMap.slots[g_captureSlot].padAlt = PAD_NONE;
    g_captureSlot = -1;
    g_dirty = true;
    saveControls();
    return true;
}
bool menu_capture_key(int vkCode) {
    if (!menu_is_capturing() || vkCode <= 0) return false;
    if (vkCode == 0x1B) { g_captureSlot = -1; g_dirty = true; return true; } // Esc cancela captura
    g_ctrlMap.slots[g_captureSlot].vk = vkCode;
    g_captureSlot = -1;
    g_dirty = true;
    saveControls();
    return true;
}
void menu_set_slot_info(int slot, const char* text) {
    if (slot >= 0 && slot < kMenuSlots) { g_slotInfo[slot] = text ? text : ""; g_dirty = true; }
}

bool menu_pointer_down(int pointerId, float x, float y, int width, int height, MenuAction& action) {
    action = MenuAction::None;
    if (!j.ready || height <= 0) return false;
    (void)width;
    const float s = height / kRefH;
    if (!g_open) {
        if (x > kEdgeZone * s || g_edgePointer >= 0) return false;
        g_edgePointer = pointerId; g_edgeX = x; g_edgeY = y;
        return true;
    }
    if (g_pointer >= 0) return true;  // un solo dedo maneja el panel
    g_pointer = pointerId; g_padFocus = false; g_dirty = true;
    const float px = x / s, py = y / s;
    g_pressOutside = px > kPanelW;
    g_pressed = g_pressOutside ? NONE : itemAt(px, py);
    if (isSlider(g_pressed)) { g_resetArmedUntil = 0; action = setSlider(g_pressed, sliderValue(g_pressed, px)); }
    return true;
}

bool menu_pointer_move(int pointerId, float x, float y, int width, int height, MenuAction& action) {
    action = MenuAction::None;
    (void)width;
    const float s = height / kRefH;
    if (pointerId == g_edgePointer) {
        if (!g_open && x - g_edgeX > kSwipeToOpen * s && std::fabs(y - g_edgeY) < x - g_edgeX) action = open();
        return true;
    }
    if (!g_open) return false;
    if (pointerId == g_pointer && isSlider(g_pressed)) action = setSlider(g_pressed, sliderValue(g_pressed, x / s));
    return true;
}

bool menu_pointer_up(int pointerId, float x, float y, int width, int height, MenuAction& action) {
    action = MenuAction::None;
    (void)width;
    const float s = height / kRefH;
    if (pointerId == g_edgePointer) {  // toque sobre el tirador (sin arrastrar)
        g_edgePointer = -1;
        const bool onHandle = x <= kHandleW * s * 1.4f && std::fabs(y - height * 0.5f) <= kHandleHalf * s;
        if (!g_open && onHandle && std::hypot(x - g_edgeX, y - g_edgeY) < 30.f * s) action = open();
        return true;
    }
    if (!g_open) return false;
    if (pointerId != g_pointer) return true;
    g_pointer = -1;
    const int pressed = g_pressed;
    g_pressed = NONE; g_dirty = true;
    const float px = x / s, py = y / s;
    if (g_pressOutside) { if (px > kPanelW) action = close(); }
    else if (isSlider(pressed)) {
        if (g_set.padOpacity >= kVisibleOpacity) g_lastOpacity = g_set.padOpacity;
        saveSettings();
    }
    else if (pressed != NONE && itemAt(px, py) == pressed) { action = activate(pressed); saveSettings(); }
    return true;
}

void menu_pointer_cancel() { g_pointer = g_edgePointer = -1; g_pressed = NONE; g_dirty = true; }

MenuAction menu_toggle() { return !j.ready || menu_is_capturing() ? MenuAction::None : g_open ? close() : open(); }

MenuAction menu_key(MenuKey key) {
    if (!g_open) return MenuAction::None;
    if (g_captureSlot >= 0 || g_captureGyroTrig) return MenuAction::None;  // asignando un boton: nada navega ni cierra (B tambien se asigna)
    if (key == MenuKey::Back) {
        if (g_tunePage) { g_dirty = true; return activate(DZ_BACK); }
    if (g_vrPage) { g_dirty = true; return activate(VR_BACK); }
        return close();
    }
    g_dirty = true;
    if (!g_padFocus) { g_padFocus = true; if (key != MenuKey::Select) return MenuAction::None; }
    if (g_tunePage) {
        static const int kDz[] = { DZ_BACK, DZ_AIM_STYLE, DZ_HORIZ_MODE, DZ_GYRO, DZ_STICK_L, DZ_STICK_R };
        const int nDz = 6; int idx = 0;
        for (int i = 0; i < nDz; ++i) if (kDz[i] == g_focus) idx = i;
        if (key == MenuKey::Up) g_focus = kDz[(idx + nDz - 1) % nDz];
        else if (key == MenuKey::Down) g_focus = kDz[(idx + 1) % nDz];
        else if (key == MenuKey::Select) return activate(g_focus);
        return MenuAction::None;
    }
    if (g_vrPage) {
        static const int kVr[] = { VR_BACK, VR_DIST, VR_SIZE, VR_CURVE, VR_MODE, VR_SENS };
        size_t at = 1;
        for (size_t i = 0; i < 6; ++i) if (kVr[i] == g_focus) at = i;
        MenuAction result = MenuAction::None;
        if (key == MenuKey::Up) g_focus = kVr[(at + 5) % 6];
        else if (key == MenuKey::Down) g_focus = kVr[(at + 1) % 6];
        else if ((key == MenuKey::Left || key == MenuKey::Right) && isSlider(g_focus)) {
            const int now = g_focus == VR_DIST ? g_set.vrDistance : g_focus == VR_SIZE ? g_set.vrSize : g_focus == VR_CURVE ? g_set.vrCurve : g_set.aimSensitivity;
            result = setSlider(g_focus, now + (key == MenuKey::Left ? -10 : 10));
        } else if (key == MenuKey::Select || key == MenuKey::Left || key == MenuKey::Right) result = activate(g_focus);
        saveSettings();
        return result;
    }

    std::vector<int> nav{ TAB0 + g_tab, CLOSE };
    if (g_tab == TAB_GENERAL) {
        nav.insert(nav.end(), { SLOT1, SLOT2, SLOT3, SAVE, LOAD, VOLUME, RUMBLE_PAK, EXPANSION_PAK });
    } else if (g_tab == TAB_CONTROLS) {
#ifndef N64_WINDOWS
        nav.insert(nav.end(), { OPACITY, TOGGLE_PAD });
#endif
        nav.insert(nav.end(), { CT_ROW0, CT_ROW0+1, CT_ROW0+2, CT_ROW0+3, CT_ROW0+4, CT_ROW0+5, CT_ROW0+6, CT_PREV, CT_RESET });
    } else if (g_tab == TAB_GYRO) {
        nav.insert(nav.end(), { GYRO_MODE, GYRO_TRIG, GYRO_SENS, GYRO_TARGET, GYRO_INVY, GYRO_DEADZONE, GYRO_CALIB, DZ_OPEN });
    } else if (g_tab == TAB_GRAPHICS) {
        nav.insert(nav.end(), { ASPECT, RENDER_SCALE, MSAA_SAMPLES, SHADER_CACHE, SHOW_FPS });
        if (g_fpsAdjustable) nav.push_back(FRAME_RATE);
#ifdef N64_QUEST
        nav.push_back(VR_OPEN);
#endif
    } else if (g_tab == TAB_CHEATS && gameshark::count() > 0) {
        for (int r = 0; r < kCheatRows; ++r) if (visible(CH_ROW0 + r)) nav.push_back(CH_ROW0 + r);
        if (visible(CH_PREV)) nav.push_back(CH_PREV);
        if (visible(CH_ALL_OFF)) nav.push_back(CH_ALL_OFF);
    }
    nav.insert(nav.end(), { RESUME, RESET });

    int at = 0;
    for (int i = 0; i < (int)nav.size(); ++i) if (nav[i] == g_focus) at = i;
    MenuAction action = MenuAction::None;
    if (key == MenuKey::Up) { g_focus = nav[(at + (int)nav.size() - 1) % (int)nav.size()]; g_resetArmedUntil = 0; }
    else if (key == MenuKey::Down) { g_focus = nav[(at + 1) % (int)nav.size()]; g_resetArmedUntil = 0; }
    else if (key == MenuKey::Left || key == MenuKey::Right) {
        const int step = key == MenuKey::Left ? -1 : 1;
        if (g_focus >= TAB0 && g_focus <= TAB3) { action = activate(TAB0 + (g_tab + step + 4) % 4); g_focus = TAB0 + g_tab; }
        else if (g_focus == OPACITY || g_focus == VOLUME) action = setSlider(g_focus, (g_focus == OPACITY ? g_set.padOpacity : g_set.volume) + step * 10);
        else if (g_focus >= SLOT1 && g_focus <= SLOT3) { g_focus = SLOT1 + (g_focus - SLOT1 + step + 3) % 3; action = activate(g_focus); }
        else if (g_focus == SAVE || g_focus == LOAD) g_focus = (g_focus == SAVE) ? LOAD : SAVE;
        else if (g_focus == RESUME || g_focus == RESET) g_focus = (g_focus == RESUME) ? RESET : RESUME;
        else if (g_focus == CT_PREV || g_focus == CT_NEXT) g_focus = (g_focus == CT_PREV) ? CT_NEXT : CT_PREV;
        else if (g_focus == CH_PREV || g_focus == CH_NEXT) g_focus = (g_focus == CH_PREV) ? CH_NEXT : CH_PREV;
    } else if (key == MenuKey::Select) {
        action = activate(g_focus);
        if (g_focus >= TAB0 && g_focus <= TAB3) g_focus = TAB0 + g_tab;
    }
    saveSettings();
    return action;
}

bool menu_needs_redraw() {
    if (g_resetArmedUntil && nowNs() >= g_resetArmedUntil) { g_resetArmedUntil = 0; g_dirty = true; }
    return g_dirty || g_progress != (g_open ? 1.f : 0.f);
}

void menu_gl_lost() {
    // El contexto libera programa, texturas y buffers; ensureGl los vuelve a crear
    g_prog = g_vao = g_vbo = g_panelTex = g_handleTex = g_whiteTex = g_fpsTex = 0; g_shownLiveFps = -1;
    g_texW = g_texH = g_handleW = g_handleH = 0;
    g_dirty = true;
}

void menu_draw(int width, int height) {
    if (!j.ready || width <= 0 || height <= 0) return;
    const uint64_t now = nowNs();
    static uint64_t s_fpsWinStart = 0;
    static uint32_t s_fpsWinFrames = 0;
    ++s_fpsWinFrames;
    if (!s_fpsWinStart) s_fpsWinStart = now;
    else if (now - s_fpsWinStart >= 400000000ull) {
        g_liveFps = (float)s_fpsWinFrames * 1e9f / (float)(now - s_fpsWinStart);
        s_fpsWinFrames = 0; s_fpsWinStart = now;
    }
    const float step = std::min(0.05f, (now - g_lastDrawNs) / 1e9f) / 0.18f;  // 180 ms de recorrido
    g_lastDrawNs = now;
    g_progress = g_open ? std::min(1.f, g_progress + step) : std::max(0.f, g_progress - step);

#ifdef N64_WINDOWS
    menu_win_imgui_render(width, height);
    return;
#endif
    GLint previousVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
    glActiveTexture(GL_TEXTURE0);
    ensureGl();
    const float s = height / kRefH;
    const int panelW = std::min(width, (int)std::lround(kPanelW * s));
    const int handleW = std::max(1, (int)std::lround(kHandleW * s)), handleH = std::max(1, (int)std::lround(kHandleHalf * 2.f * s));

    if (g_handleW != handleW || g_handleH != handleH) {
        Env scope;
        if (scope.env) {
            Painter p(scope.env, s, handleW, handleH);
            p.roundRect({ -24.f, 0.f, kHandleW + 24.f, kHandleHalf * 2.f }, 22.f, 0xB0404248u);
            // El atlas trae la flecha hacia la izquierda: se dibuja girada media vuelta
            p.rotate(180.f, kHandleW * 0.45f * s, kHandleHalf * s);
            p.icon(I_BACK, kHandleW * 0.45f, kHandleHalf, 36.f);
            p.upload(g_handleTex, handleW, handleH);
            g_handleW = handleW; g_handleH = handleH;
        }
    }
    if (g_progress > 0.f && (g_dirty || g_texW != panelW || g_texH != height)) {
        Env scope;
        if (scope.env) {
            Painter p(scope.env, s, panelW, height);
            composePanel(p, kRefH);
            p.upload(g_panelTex, panelW, height);
            g_texW = panelW; g_texH = height;
        }
    }
    g_dirty = false;

    glViewport(0, 0, width, height);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // texturas con alfa premultiplicado
    glUseProgram(g_prog);
    glBindVertexArray(g_vao); glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
    if (g_progress > 0.f) {
        const float eased = 1.f - (1.f - g_progress) * (1.f - g_progress);
        quad(g_whiteTex, 0, 0, (float)width, (float)height, width, height, 0, 0, 0, 0.45f * eased);
        const float panelX = -(float)panelW * (1.f - eased);
        quad(g_panelTex, panelX, 0, (float)panelW, (float)height, width, height, 1, 1, 1, 1);
        if (g_tab == TAB_GYRO && !g_tunePage && !g_vrPage) {
            const float dotX = (104.f + std::clamp(g_gyroLiveX.load() * 28.f, -28.f, 28.f)) * s + panelX;
            const float dotY = (636.f - std::clamp(g_gyroLiveY.load() * 28.f, -28.f, 28.f)) * s;
            const float ds = 14.f * s;
            const float nz = g_gyroLiveNoise.load();
            const float cr = nz < 0.015f ? 0.22f : (nz < 0.05f ? 0.96f : 1.0f);
            const float cg = nz < 0.015f ? 0.85f : (nz < 0.05f ? 0.65f : 0.35f);
            const float cb = nz < 0.015f ? 0.54f : (nz < 0.05f ? 0.14f : 0.37f);
            quad(g_whiteTex, dotX - ds * 0.5f, dotY - ds * 0.5f, ds, ds, width, height, cr, cg, cb, 1.f);

            const float prog = g_gyroCalibProg.load();
            if (prog > 0.f && prog < 1.f) {
                quad(g_whiteTex, 160.f * s + panelX, 646.f * s, 666.f * prog * s, 18.f * s, width, height, 0.22f, 0.85f, 0.54f, 1.f);
            }
        }
    } else {
        quad(g_handleTex, 0, (height - handleH) * 0.5f, (float)handleW, (float)handleH, width, height, 1, 1, 1, 1);
    }
    if (g_set.showFps && g_liveFps > 0.f) {
        const int curFps = (int)std::lround(g_liveFps);
        const int fw = std::max(1, (int)std::lround(170.f * s)), fh = std::max(1, (int)std::lround(52.f * s));
        if (curFps != g_shownLiveFps) {
            Env scope;
            if (scope.env) {
                Painter p(scope.env, s, fw, fh);
                p.roundRect({ 0.f, 0.f, 170.f, 52.f }, 14.f, 0xC8181A20u);
                p.text(std::to_string(curFps) + " FPS", 85.f, 36.f, 28.f, 0xFFFFD257u, j.alignCenter, true);
                p.upload(g_fpsTex, fw, fh);
                g_shownLiveFps = curFps;
            }
        }
        quad(g_fpsTex, (float)(width - fw - (int)(16.f * s)), 16.f * s, (float)fw, (float)fh, width, height, 1, 1, 1, 1);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray((GLuint)previousVao);
}
