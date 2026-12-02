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
enum Item { NONE = -1, CLOSE, OPACITY, TOGGLE_PAD, SLOT1, SLOT2, SLOT3, SAVE, LOAD, ASPECT, FRAME_RATE, VOLUME, RESUME, RESET, CHEATS,
            CH_BACK, CH_ROW0, CH_PREV = CH_ROW0 + kCheatRows, CH_NEXT, CH_ALL_OFF,
            VR_BACK, VR_DIST, VR_SIZE, VR_CURVE, VR_MODE, VR_SENS, VR_FOLLOW, VR_HEIGHT, VR_SIDE, ITEM_COUNT };
bool isSlider(int item) { return item == OPACITY || item == VOLUME || (item >= VR_DIST && item <= VR_CURVE) || item == VR_SENS || item == VR_HEIGHT || item == VR_SIDE; }
struct Box { float x, y, w, h; };
Box kBoxes[ITEM_COUNT] = {  // la fila del volumen sube si el juego no tiene la de FPS
    { 776, 30, 76, 76 },                                                // cerrar
    { 48, 196, 492, 76 }, { 660, 196, 192, 76 },                        // opacidad, mostrar / ocultar
    { 48, 356, 257, 76 }, { 321.5f, 356, 257, 76 }, { 595, 356, 257, 76 },  // ranuras
    { 48, 448, 394, 76 }, { 458, 448, 394, 76 },                        // guardar, cargar
    { 560, 652, 292, 72 },                                              // relacion de aspecto
    { 560, 736, 292, 72 },                                              // limite de FPS
    { 116, 822, 604, 72 },                                              // volumen
    { 48, 924, 394, 86 }, { 458, 924, 394, 86 },                        // reanudar, reiniciar
    { 430, 30, 320, 76 },                                               // mods / trucos
    { 776, 30, 76, 76 },                                                // trucos: volver
    { 48, 176, 804, 76 }, { 48, 260, 804, 76 }, { 48, 344, 804, 76 }, { 48, 428, 804, 76 },   // trucos: filas
    { 48, 512, 804, 76 }, { 48, 596, 804, 76 }, { 48, 680, 804, 76 }, { 48, 764, 804, 76 },
    { 48, 850, 394, 68 }, { 458, 850, 394, 68 },                        // anterior, siguiente
    { 48, 926, 804, 60 },                                               // desactivar todos
    { 776, 30, 76, 76 },                                                // VR: volver
    { 48, 196, 804, 76 }, { 48, 356, 804, 76 }, { 48, 516, 804, 76 },  // VR: distancia, tamano, curvatura
    { 48, 676, 804, 76 }, { 48, 836, 804, 76 },                         // VR: modo de apuntado, sensibilidad
    { 440, 30, 320, 76 },                                               // VR: flotante / pegada a la cabeza
    { 48, 936, 396, 76 }, { 456, 936, 396, 76 },                        // VR: altura, lateral
};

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
int g_lastOpacity = kShownPadOpacity;
int g_gameFps = 60;
bool g_fpsAdjustable = false;
std::string g_status, g_slotInfo[kMenuSlots];
bool g_open = false, g_dirty = true, g_settingsUnsaved = false, g_padFocus = false;
float g_progress = 0.f;  // 0 cerrado, 1 abierto
uint64_t g_lastDrawNs = 0, g_resetArmedUntil = 0;
bool g_cheatPage = false;  // pagina "Mods / Trucos" abierta
bool g_vrPage = false;     // pagina "Pantalla VR" abierta
int g_page = 0;
std::string g_cheatFolder;
int g_focus = RESUME, g_pressed = NONE;
int g_pointer = -1;      // dedo que maneja el panel abierto
int g_edgePointer = -1;  // dedo que empezo en el borde con el menu cerrado
float g_edgeX = 0.f, g_edgeY = 0.f;
bool g_pressOutside = false;
std::string g_cfgPath;

uint64_t nowNs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int shownFps() { return g_set.fpsLimit ? g_set.fpsLimit : g_gameFps; }

void saveSettings() {
    if (!g_settingsUnsaved || g_cfgPath.empty()) return;
    if (FILE* f = std::fopen(g_cfgPath.c_str(), "w")) {
        std::fprintf(f, "%d %d %d %d %d %d\n", g_set.padOpacity, g_set.volume, g_set.fullScreen ? 1 : 0, g_set.slot, g_set.fpsLimit, kPadDefaults);
        std::fprintf(f, "vr %d %d %d %d %d %d %d %d\n", g_set.vrDistance, g_set.vrSize, g_set.vrCurve, g_set.aimMode, g_set.aimSensitivity, g_set.vrFollow,
                     g_set.vrOffsetY, g_set.vrOffsetX);
        std::fclose(f);
        g_settingsUnsaved = false;
    }
}

void loadSettings() {
    FILE* f = std::fopen(g_cfgPath.c_str(), "r");
    if (!f) return;
    // El limite de FPS y la version de los controles faltan en archivos anteriores
    int opacity = kDefaultPadOpacity, volume = 100, full = 0, slot = 0, fps = 0, padDefaults = 0;
    if (std::fscanf(f, "%d %d %d %d %d %d", &opacity, &volume, &full, &slot, &fps, &padDefaults) >= 4) {
        if (padDefaults != kPadDefaults) opacity = kDefaultPadOpacity;
        g_set.fpsLimit = fps == 30 || fps == 60 ? fps : 0;
        g_set.padOpacity = std::clamp(opacity, 0, 100); g_set.volume = std::clamp(volume, 0, 100);
        g_set.fullScreen = full != 0; g_set.slot = std::clamp(slot, 0, kMenuSlots - 1);
        if (g_set.padOpacity >= kVisibleOpacity) g_lastOpacity = g_set.padOpacity;
        int distance = g_set.vrDistance, size = g_set.vrSize, curve = g_set.vrCurve, mode = g_set.aimMode, sensitivity = g_set.aimSensitivity;
        int follow = 0, offsetY = g_set.vrOffsetY, offsetX = g_set.vrOffsetX;
        const int read = std::fscanf(f, " vr %d %d %d %d %d %d %d %d", &distance, &size, &curve, &mode, &sensitivity, &follow, &offsetY, &offsetX);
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
#ifdef N64_WINDOWS
    if (!g_cheatPage && (item == OPACITY || item == TOGGLE_PAD)) return false;  // no hay pantalla tactil
#endif
    if (!g_cheatPage) return item <= CHEATS && (item != FRAME_RATE || g_fpsAdjustable) && (item != CHEATS || gameshark::count() > 0);
    if (item >= CH_ROW0 && item < CH_ROW0 + kCheatRows) return g_page * kCheatRows + item - CH_ROW0 < gameshark::count();
    if (item == CH_PREV || item == CH_NEXT) return cheatPages() > 1;
    if (item == CH_ALL_OFF) return gameshark::count() > 0;
    return item == CH_BACK;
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

void composeCheats(Painter& p) {
    p.icon(I_STATE, 70.f, 68.f, 46.f);
    p.text("Mods / Trucos", 116.f, 85.f, 50.f, kWhite, j.alignLeft, true);
    button(p, CH_BACK, "");
    p.icon(I_BACK, kBoxes[CH_BACK].x + 38.f, kBoxes[CH_BACK].y + 38.f, 36.f);
    const int total = gameshark::count();  // la pagina solo existe si hay alguno
    std::string summary = std::to_string(total) + " trucos, " + std::to_string(gameshark::enabledCount()) + " activos";
    if (cheatPages() > 1) summary += "  -  pagina " + std::to_string(g_page + 1) + " de " + std::to_string(cheatPages());
    p.text(summary, 48.f, 150.f, 28.f, kGrey, j.alignLeft);
    for (int row = 0; row < kCheatRows; ++row) {
        const int item = CH_ROW0 + row, index = g_page * kCheatRows + row;
        if (!visible(item)) continue;
        const Box& b = kBoxes[item];
        const bool on = gameshark::enabled(index), usable = gameshark::at(index).usable;
        p.sliced(on || g_pressed == item ? BUTTON_ON : BUTTON, b, 16, 19.f, usable ? 255 : 130);
        p.text(shorten(gameshark::at(index).name, usable ? 38 : 30), b.x + 24.f, b.y + 49.f, 30.f, usable ? kWhite : kDim, j.alignLeft);
        p.text(!usable ? "No compatible" : on ? "ON" : "OFF", b.x + b.w - 28.f, b.y + 50.f, usable ? 36.f : 26.f,
               on ? 0xFFFFD257u : usable ? kGrey : kDim, j.alignRight, on);
    }
    if (cheatPages() > 1) { button(p, CH_PREV, "Anterior"); button(p, CH_NEXT, "Siguiente"); }
    button(p, CH_ALL_OFF, "Desactivar todos");
    p.text("Codigos 80, 81, D0 y D1, aplicados en cada retrazo", 450.f, 1008.f, 20.f, kDim, j.alignCenter);
    p.text("Mas trucos (.cht / .txt): " + g_cheatFolder, 450.f, 1030.f, 18.f, kDim, j.alignCenter);
    focusOutline(p);
}

#ifdef N64_QUEST
// Medidas de la pantalla flotante, como las lee quest_main.cpp (metros)
float vrMetres(int value, float lo, float hi) { return lo + (hi - lo) * value / 100.f; }
std::string metresText(int value, float lo, float hi) {
    char text[16];
    std::snprintf(text, sizeof(text), "%.1f m", vrMetres(value, lo, hi));
    return text;
}
const char* aimModeName() {
    return g_set.aimMode == 0 ? "Sensor del pulgar" : g_set.aimMode == 1 ? "Mantener el gatillo" : "Desactivado";
}

void composeVr(Painter& p) {
    p.icon(I_SCREEN, 70.f, 68.f, 46.f);
    p.text("Pantalla VR", 116.f, 85.f, 50.f, kWhite, j.alignLeft, true);
    button(p, VR_BACK, "");
    p.icon(I_BACK, kBoxes[VR_BACK].x + 38.f, kBoxes[VR_BACK].y + 38.f, 36.f);
    button(p, VR_FOLLOW, g_set.vrFollow ? "Pegada a la cabeza" : "Flotante", g_set.vrFollow != 0, PIECE_COUNT, 26.f);
    p.text(g_set.vrFollow ? "Pantalla pegada a la cabeza" : "Pantalla flotante", 48.f, 171.f, 32.f, kGrey, j.alignLeft, true);
    p.text("Distancia", 48.f, 303.f, 30.f, kWhite, j.alignLeft);
    p.text(metresText(g_set.vrDistance, 1.f, 5.f), 852.f, 303.f, 30.f, kWhite, j.alignRight);
    slider(p, VR_DIST, g_set.vrDistance);
    p.text("Tamaño", 48.f, 463.f, 30.f, kWhite, j.alignLeft);
    p.text(metresText(g_set.vrSize, 1.f, 6.f), 852.f, 463.f, 30.f, kWhite, j.alignRight);
    slider(p, VR_SIZE, g_set.vrSize);
    p.text("Curvatura", 48.f, 623.f, 30.f, kWhite, j.alignLeft);
    p.text(g_set.vrCurve == 0 ? "plana" : std::to_string(g_set.vrCurve) + " %", 852.f, 623.f, 30.f, kWhite, j.alignRight);
    slider(p, VR_CURVE, g_set.vrCurve);
    p.text("Apuntado por orientación (mando derecho)", 48.f, 657.f, 28.f, kGrey, j.alignLeft, true);
    button(p, VR_MODE, aimModeName(), g_set.aimMode != 2, PIECE_COUNT, 32.f);
    p.text("Sensibilidad", 48.f, 810.f, 30.f, kWhite, j.alignLeft);
    p.text(std::to_string(g_set.aimSensitivity) + " %", 852.f, 810.f, 30.f, kWhite, j.alignRight);
    slider(p, VR_SENS, g_set.aimSensitivity);
    auto centimetres = [](int v) { const int cm = (int)std::lround((v - 50) * 1.2); return cm == 0 ? std::string("centrada") : (cm > 0 ? "+" : "") + std::to_string(cm) + " cm"; };
    p.text("Altura", 48.f, 920.f, 30.f, kWhite, j.alignLeft);
    p.text(centimetres(g_set.vrOffsetY), 444.f, 920.f, 28.f, kWhite, j.alignRight);
    slider(p, VR_HEIGHT, g_set.vrOffsetY);
    p.text("Lateral", 456.f, 920.f, 30.f, kWhite, j.alignLeft);
    p.text(centimetres(g_set.vrOffsetX), 852.f, 920.f, 28.f, kWhite, j.alignRight);
    slider(p, VR_SIDE, g_set.vrOffsetX);
    focusOutline(p);
}
#endif

void composePanel(Painter& p, float height) {
    p.sliced(PANEL, { 0.f, 0.f, kPanelW, height }, 20, 34.f, 232);  // translucido: el juego se adivina detras
    if (g_cheatPage) { composeCheats(p); return; }
#ifdef N64_QUEST
    if (g_vrPage) { composeVr(p); return; }
#endif

    p.icon(I_PAUSE, 70.f, 68.f, 46.f);
    p.text("Pausa", 116.f, 85.f, 50.f, kWhite, j.alignLeft, true);
    button(p, CLOSE, "");
    p.icon(I_BACK, kBoxes[CLOSE].x + 38.f, kBoxes[CLOSE].y + 38.f, 36.f);
    if (visible(CHEATS)) {  // cada menu es el de su juego: sin trucos no hay boton
        const int active = gameshark::enabledCount();
        button(p, CHEATS, active ? "Mods / Trucos (" + std::to_string(active) + ")" : "Mods / Trucos", active > 0, PIECE_COUNT, 30.f);
    }

#ifdef N64_WINDOWS
    p.icon(I_PAD, 72.f, 160.f, 44.f);
    p.text("Teclado y mando", 112.f, 171.f, 32.f, kGrey, j.alignLeft, true);
    p.text("Esc: menú  ·  Alt+Enter: pantalla completa", 48.f, 222.f, 26.f, kWhite, j.alignLeft);
    p.text("Flechas: stick  ·  X: A  ·  C: B  ·  Z: Z  ·  Enter: Start", 48.f, 262.f, 24.f, kDim, j.alignLeft);
#else
    p.icon(I_PAD, 72.f, 160.f, 44.f);
    p.text("Controles táctiles", 112.f, 171.f, 32.f, kGrey, j.alignLeft, true);
    slider(p, OPACITY, g_set.padOpacity);
    p.text(std::to_string(g_set.padOpacity) + " %", 645.f, 245.f, 30.f, kWhite, j.alignRight);
    button(p, TOGGLE_PAD, g_set.padOpacity > 0 ? "Ocultar" : "Mostrar", false, PIECE_COUNT, 30.f);
#endif

    p.icon(I_STATE, 72.f, 318.f, 40.f);
    p.text("Estados guardados", 112.f, 330.f, 32.f, kGrey, j.alignLeft, true);
    for (int i = 0; i < kMenuSlots; ++i) button(p, SLOT1 + i, "Ranura " + std::to_string(i + 1), g_set.slot == i);
    button(p, SAVE, "Guardar", false, I_STATE);
    button(p, LOAD, "Cargar", false, I_EXIT);
    p.text(g_status.empty() ? "Ranura " + std::to_string(g_set.slot + 1) + ": " + g_slotInfo[g_set.slot] : g_status,
           450.f, 567.f, 28.f, g_status.empty() ? kDim : kWhite, j.alignCenter);

    p.icon(I_SCREEN, 72.f, 622.f, 42.f);
    p.text("Pantalla y audio", 112.f, 633.f, 32.f, kGrey, j.alignLeft, true);
#ifdef N64_QUEST
    p.text("Pantalla VR y apuntado", 48.f, 699.f, 32.f, kWhite, j.alignLeft);  // en VR la pantalla ya es 4:3
    button(p, ASPECT, "Abrir");
#else
    p.text("Relación de aspecto", 48.f, 699.f, 32.f, kWhite, j.alignLeft);
    button(p, ASPECT, g_set.fullScreen ? "Completa" : "4:3");
#endif
    if (g_fpsAdjustable) {  // solo los juegos que pueden ir a 60
        p.text("Límite de FPS", 48.f, 783.f, 32.f, kWhite, j.alignLeft);
        button(p, FRAME_RATE, std::to_string(shownFps()) + " FPS");
    }
    p.icon(I_SPEAKER, 76.f, kBoxes[VOLUME].y + 36.f, 46.f);
    slider(p, VOLUME, g_set.volume);
    p.text(std::to_string(g_set.volume) + " %", 852.f, kBoxes[VOLUME].y + 47.f, 30.f, kWhite, j.alignRight);

    button(p, RESUME, "Reanudar", false, PIECE_COUNT, 36.f);
    button(p, RESET, g_resetArmedUntil ? "¿Reiniciar? Toca otra vez" : "Reiniciar", g_resetArmedUntil != 0, PIECE_COUNT,
           g_resetArmedUntil ? 28.f : 36.f);
    p.text("Atrás o Select abren y cierran el menú", 450.f, 1048.f, 24.f, kDim, j.alignCenter);

    focusOutline(p);
}

// ---- GL --------------------------------------------------------------------------------------
GLuint g_prog = 0, g_vao = 0, g_vbo = 0, g_panelTex = 0, g_handleTex = 0, g_whiteTex = 0;
GLint g_uColor = -1;
int g_texW = 0, g_texH = 0, g_handleW = 0, g_handleH = 0;
std::vector<uint8_t> g_pixels;

#ifdef N64_WINDOWS
void Painter::upload(GLuint texture, int width, int height) {
    g_pixels.resize((size_t)width * height * 4);
    for (size_t i = 0; i < g_pixels.size(); ++i) g_pixels[i] = (uint8_t)std::lround(std::clamp(px[i], 0.f, 1.f) * 255.f);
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
    g_panelTex = makeTexture(); g_handleTex = makeTexture(); g_whiteTex = makeTexture();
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
    g_status.clear(); g_resetArmedUntil = 0; g_lastDrawNs = nowNs(); g_cheatPage = false; g_vrPage = false;
    return MenuAction::Opened;
}

MenuAction close() {
    if (!g_open) return MenuAction::None;
    g_open = false; g_dirty = true; g_pressed = NONE; g_pointer = -1; g_resetArmedUntil = 0; g_lastDrawNs = nowNs();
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
    if (item >= CH_ROW0 && item < CH_ROW0 + kCheatRows) {
        const int index = g_page * kCheatRows + item - CH_ROW0;
        if (index >= gameshark::count() || !gameshark::at(index).usable) return MenuAction::None;
        gameshark::setEnabled(index, !gameshark::enabled(index));
        return MenuAction::CheatsChanged;
    }
    switch (item) {
        case CLOSE: case RESUME: return close();
        case CHEATS: g_cheatPage = true; g_page = 0; g_focus = gameshark::count() ? CH_ROW0 : CH_BACK; return MenuAction::None;
        case CH_BACK: g_cheatPage = false; g_focus = CHEATS; return MenuAction::None;
        case VR_BACK: g_vrPage = false; g_focus = ASPECT; return MenuAction::None;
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
#ifdef N64_QUEST
        case ASPECT: g_vrPage = true; g_focus = VR_DIST; return MenuAction::None;
#else
        case ASPECT: g_set.fullScreen = !g_set.fullScreen; return changed();
#endif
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

void menu_init(struct android_app* app) {
    g_app = app;
    for (auto& info : g_slotInfo) info = "vacía";
    if (app->activity->internalDataPath) g_cfgPath = std::string(app->activity->internalDataPath) + "/menu.cfg";
    loadSettings();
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
void menu_set_frame_rate(int gameFps, bool adjustable) {
    g_gameFps = gameFps; g_fpsAdjustable = adjustable; g_dirty = true;
    kBoxes[VOLUME].y = adjustable ? 822.f : 746.f;
}
bool menu_is_open() { return g_open; }
void menu_close() { close(); }
void menu_set_status(const char* text) { g_status = text ? text : ""; g_dirty = true; }
void menu_set_cheat_folder(const char* folder) { g_cheatFolder = folder ? folder : ""; g_dirty = true; }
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

MenuAction menu_toggle() { return !j.ready ? MenuAction::None : g_open ? close() : open(); }

MenuAction menu_key(MenuKey key) {
    if (!g_open) return MenuAction::None;
    if (key == MenuKey::Back) {
        if (g_vrPage) { g_dirty = true; return activate(VR_BACK); }
        if (!g_cheatPage) return close();
        g_dirty = true;
        return activate(CH_BACK);
    }
    g_dirty = true;
    if (!g_padFocus) { g_padFocus = true; if (key != MenuKey::Select) return MenuAction::None; }
    if (g_vrPage) {  // filas: volver, tres deslizadores, modo, sensibilidad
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
    if (g_cheatPage) {  // filas: volver, cada truco, anterior / siguiente, desactivar todos
        std::vector<int> order{ CH_BACK };
        for (int row = 0; row < kCheatRows; ++row) if (visible(CH_ROW0 + row)) order.push_back(CH_ROW0 + row);
        if (visible(CH_PREV)) order.push_back(CH_PREV);
        if (visible(CH_ALL_OFF)) order.push_back(CH_ALL_OFF);
        const int wanted = g_focus == CH_NEXT ? CH_PREV : g_focus;
        size_t at = 0;
        for (size_t i = 0; i < order.size(); ++i) if (order[i] == wanted) at = i;
        MenuAction result = MenuAction::None;
        if (key == MenuKey::Up) g_focus = order[(at + order.size() - 1) % order.size()];
        else if (key == MenuKey::Down) g_focus = order[(at + 1) % order.size()];
        else if (key == MenuKey::Left || key == MenuKey::Right) {
            if (g_focus == CH_PREV || g_focus == CH_NEXT) g_focus = key == MenuKey::Left ? CH_PREV : CH_NEXT;
            else if (cheatPages() > 1) result = activate(key == MenuKey::Left ? CH_PREV : CH_NEXT);
        } else if (key == MenuKey::Select) result = activate(g_focus);
        if (!visible(g_focus)) g_focus = CH_BACK;
        return result;
    }
    // Filas del panel, de arriba abajo
    static const int kRows[][3] = { { CHEATS, CLOSE }, { OPACITY, TOGGLE_PAD }, { SLOT1, SLOT2, SLOT3 }, { SAVE, LOAD }, { ASPECT }, { FRAME_RATE }, { VOLUME }, { RESUME, RESET } };
    static const int kRowSize[] = { 2, 2, 3, 2, 1, 1, 1, 2 };
    constexpr int kRowCount = 8;
    int row = 0, column = 0;
    for (int r = 0; r < kRowCount; ++r) for (int c = 0; c < kRowSize[r]; ++c) if (kRows[r][c] == g_focus) { row = r; column = c; }
    MenuAction action = MenuAction::None;
    if (key == MenuKey::Up || key == MenuKey::Down) {
        const int step = key == MenuKey::Up ? kRowCount - 1 : 1;
        row = (row + step) % kRowCount;
        if (kRows[row][0] == FRAME_RATE && !g_fpsAdjustable) row = (row + step) % kRowCount;
        g_focus = kRows[row][std::min(column, kRowSize[row] - 1)];
        if (!visible(g_focus)) g_focus = CLOSE;
        g_resetArmedUntil = 0;
    } else if (key == MenuKey::Left || key == MenuKey::Right) {
        const int step = key == MenuKey::Left ? -1 : 1;
        if (g_focus == OPACITY || g_focus == VOLUME) action = setSlider(g_focus, (g_focus == OPACITY ? g_set.padOpacity : g_set.volume) + step * 10);
        else if (visible(kRows[row][std::clamp(column + step, 0, kRowSize[row] - 1)])) g_focus = kRows[row][std::clamp(column + step, 0, kRowSize[row] - 1)];
    } else if (key == MenuKey::Select) {
        action = activate(g_focus);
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
    g_prog = g_vao = g_vbo = g_panelTex = g_handleTex = g_whiteTex = 0;
    g_texW = g_texH = g_handleW = g_handleH = 0;
    g_dirty = true;
}

void menu_draw(int width, int height) {
    if (!j.ready || width <= 0 || height <= 0) return;
    const uint64_t now = nowNs();
    const float step = std::min(0.05f, (now - g_lastDrawNs) / 1e9f) / 0.18f;  // 180 ms de recorrido
    g_lastDrawNs = now;
    g_progress = g_open ? std::min(1.f, g_progress + step) : std::max(0.f, g_progress - step);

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
        quad(g_panelTex, -(float)panelW * (1.f - eased), 0, (float)panelW, (float)height, width, height, 1, 1, 1, 1);
    } else {
        quad(g_handleTex, 0, (height - handleH) * 0.5f, (float)handleW, (float)handleH, width, height, 1, 1, 1, 1);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray((GLuint)previousVao);
}
