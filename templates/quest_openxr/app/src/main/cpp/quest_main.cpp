// Frontend OpenXR para Meta Quest 2 / 3.
//
// - Una sola textura con la imagen de la consola y el menu (la que dibuja renderFrame) se entrega al compositor como
//   una capa cilindrica: una pantalla curva flotante cuya distancia, tamano y curvatura se eligen en el menu.
// - Con el menu abierto, un rayo sale del mando derecho (capa de proyeccion con transparencia) y sus clics llegan al
//   menu como toques sobre la textura.
// - Mandos Quest Touch -> puerto 1; apuntado por orientacion del mando derecho -> stick.
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES

#include "quest.h"

#include "menu_overlay.h"

#include <GLES3/gl3.h>
#include <android/log.h>
#include <jni.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define QLOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "Quest: " __VA_ARGS__)
#define QLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", "Quest: " __VA_ARGS__)

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kScreenW = 1440, kScreenH = 1080;  // textura de la pantalla (4:3)
constexpr float kAspect = 4.f / 3.f;

struct Vec3 { float x = 0, y = 0, z = 0; };
struct Quat { float x = 0, y = 0, z = 0, w = 1; };

Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 operator*(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
Vec3 normalize(Vec3 a) { const float n = std::sqrt(dot(a, a)); return n > 1e-9f ? a * (1.f / n) : Vec3{ 0, 0, -1 }; }
Quat conjugate(Quat q) { return { -q.x, -q.y, -q.z, q.w }; }
Quat multiply(Quat a, Quat b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
Vec3 rotate(Quat q, Vec3 v) {
    const Vec3 u{ q.x, q.y, q.z };
    return u * (2.f * dot(u, v)) + v * (q.w * q.w - dot(u, u)) + cross(u, v) * (2.f * q.w);
}
Vec3 vec(const XrVector3f& v) { return { v.x, v.y, v.z }; }
Quat quat(const XrQuaternionf& q) { return { q.x, q.y, q.z, q.w }; }

// ---- Estado de OpenXR --------------------------------------------------------------------
android_app* g_app = nullptr;
EGLDisplay g_display = EGL_NO_DISPLAY;
EGLContext g_context = EGL_NO_CONTEXT;
EGLSurface g_pbuffer = EGL_NO_SURFACE;
XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
XrSession g_session = XR_NULL_HANDLE;
XrSpace g_local = XR_NULL_HANDLE;
XrSpace g_viewSpace = XR_NULL_HANDLE;
// Donde esta la pantalla dentro del espacio LOCAL: delante de la cabeza en el ultimo recentrado
float g_centerY = 0.f, g_yaw = 0.f;
Vec3 g_anchor;
bool g_recenter = true;       // recentrar en cuanto haya pose de la cabeza (al empezar, al cambiar el origen del sistema)
bool g_menuAfterSystem = false, g_seenFocus = false;
XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
bool g_active = false, g_running = false, g_haveCylinder = false, g_srgb = false, g_perfSettings = false, g_handInteraction = false;

XrSwapchain g_screenSwap = XR_NULL_HANDLE;
std::vector<XrSwapchainImageOpenGLESKHR> g_screenImages;
struct EyeSwap { XrSwapchain swap = XR_NULL_HANDLE; std::vector<XrSwapchainImageOpenGLESKHR> images; int w = 0, h = 0; } g_eye[2];

// Entrada
XrActionSet g_set = XR_NULL_HANDLE;
XrAction g_aTrigger, g_aSqueeze, g_aStick, g_aStickClick, g_aA, g_aB, g_aX, g_aY, g_aMenu, g_aThumbRest, g_aAim;
XrPath g_hand[2];
XrSpace g_aimSpace[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };

// GL
GLuint g_gameFbo = 0, g_gameTex = 0, g_gameDepth = 0, g_swapFbo = 0;
GLuint g_blitProg = 0, g_laserProg = 0, g_emptyVao = 0, g_laserVao = 0, g_laserVbo = 0;
GLint g_uDecode = -1, g_uVp = -1;

const char* resultName(XrResult r) {
    static char text[XR_MAX_RESULT_STRING_SIZE];
    if (g_instance != XR_NULL_HANDLE && XR_SUCCEEDED(xrResultToString(g_instance, r, text))) return text;
    std::snprintf(text, sizeof(text), "%d", (int)r);
    return text;
}
#define XR_OK(call) ([&] { const XrResult r_ = (call); if (XR_FAILED(r_)) QLOGE("%s fallo: %s", #call, resultName(r_)); return XR_SUCCEEDED(r_); }())

// ---- Pantalla flotante ----------------------------------------------------------------------
struct Screen {
    float distance, width, height, radius, angle, centerZ;  // metros y radianes
    float offsetX, offsetY;                                  // desplazamiento elegido en el menu (m): derecha y arriba
    bool curved;
};

Screen screenFromSettings() {
    const MenuSettings& s = menu_settings();
    Screen k{};
    k.distance = 1.f + 4.f * s.vrDistance / 100.f;
    k.width = 1.f + 5.f * s.vrSize / 100.f;
    k.height = k.width / kAspect;
    k.offsetX = (s.vrOffsetX - 50) * 0.012f; k.offsetY = (s.vrOffsetY - 50) * 0.012f;  // +-60 cm
    // 0 = casi plana (radio 20 veces la distancia), 100 = el cilindro envuelve al espectador (radio = distancia)
    const float flat = 1.f - s.vrCurve / 100.f;
    k.radius = k.distance * (1.f + 19.f * flat * flat);
    k.angle = k.width / k.radius;
    k.centerZ = k.radius - k.distance;  // centro del cilindro: la superficie pasa por z = -distancia
    k.curved = g_haveCylinder;
    return k;
}

// Donde corta un rayo (en espacio LOCAL) a la pantalla: u, v en 0..1 sobre la textura (v hacia abajo) y distancia
bool intersectScreen(const Screen& k, Vec3 origin, Vec3 direction, float& u, float& v, float& distance) {
    // Pegada a la cabeza el rayo ya llega en el espacio de la vista: la pantalla esta en el origen y mira a -z
    const bool follow = menu_settings().vrFollow != 0;
    const float centerY = (follow ? 0.f : g_centerY) + k.offsetY;
    if (!follow) {  // al sistema de la pantalla: origen en su ancla y mirando a -z
        const float c = std::cos(g_yaw), s = std::sin(g_yaw);
        auto toScreen = [&](Vec3 p) { return Vec3{ p.x * c - p.z * s, p.y, p.x * s + p.z * c }; };
        origin = toScreen(origin - Vec3{ g_anchor.x, 0.f, g_anchor.z });
        direction = toScreen(direction);
    }
    origin.x -= k.offsetX;  // desplazar la pantalla a un lado es desplazar el rayo al otro
    if (k.curved) {
        const float px = origin.x, pz = origin.z - k.centerZ;
        const float a = direction.x * direction.x + direction.z * direction.z;
        if (a < 1e-6f) return false;
        const float b = 2.f * (px * direction.x + pz * direction.z), c = px * px + pz * pz - k.radius * k.radius;
        const float disc = b * b - 4.f * a * c;
        if (disc < 0.f) return false;
        const float t = (-b + std::sqrt(disc)) / (2.f * a);  // el espectador esta dentro: sale por la raiz lejana
        if (t <= 0.f) return false;
        const Vec3 hit = origin + direction * t;
        const float phi = std::atan2(hit.x, -(hit.z - k.centerZ));
        const float dy = hit.y - centerY;
        if (std::fabs(phi) > k.angle * 0.5f || std::fabs(dy) > k.height * 0.5f) return false;
        u = 0.5f + phi / k.angle; v = 0.5f - dy / k.height; distance = t;
        return true;
    }
    if (direction.z > -1e-4f) return false;
    const float t = (-k.distance - origin.z) / direction.z;
    if (t <= 0.f) return false;
    const Vec3 hit = origin + direction * t;
    if (std::fabs(hit.x) > k.width * 0.5f || std::fabs(hit.y - centerY) > k.height * 0.5f) return false;
    u = 0.5f + hit.x / k.width; v = 0.5f - (hit.y - centerY) / k.height; distance = t;
    return true;
}

// ---- GL -----------------------------------------------------------------------------------
GLuint compile(GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512]; glGetShaderInfoLog(shader, sizeof(log), nullptr, log); QLOGE("shader: %s", log); }
    return shader;
}

GLuint program(const char* vs, const char* fs) {
    GLuint p = glCreateProgram();
    const GLuint a = compile(GL_VERTEX_SHADER, vs), b = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, a); glAttachShader(p, b); glLinkProgram(p);
    glDeleteShader(a); glDeleteShader(b);
    return p;
}

void createGl() {
    glGenTextures(1, &g_gameTex);
    glBindTexture(GL_TEXTURE_2D, g_gameTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kScreenW, kScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &g_gameDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_gameDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, kScreenW, kScreenH);
    glGenFramebuffers(1, &g_gameFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_gameFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_gameTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_gameDepth);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) QLOGE("el framebuffer de la pantalla esta incompleto (0x%X)", status);
    glGenFramebuffers(1, &g_swapFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // Pasa la textura de la pantalla a la imagen de la cadena. Si es sRGB, el hardware vuelve a codificar lo que se
    // escribe: la salida se pasa antes a lineal para que los colores de la consola queden como estaban
    g_blitProg = program("#version 300 es\nout vec2 v;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);v=p;gl_Position=vec4(p*2.0-1.0,0,1);}",
                         "#version 300 es\nprecision highp float;in vec2 v;uniform sampler2D t;uniform float uDecode;out vec4 c;"
                         "void main(){vec4 s=texture(t,v);vec3 lo=s.rgb/12.92,hi=pow((s.rgb+0.055)/1.055,vec3(2.4));"
                         "c=vec4(mix(s.rgb,mix(lo,hi,step(vec3(0.04045),s.rgb)),uDecode),1.0);}");
    g_uDecode = glGetUniformLocation(g_blitProg, "uDecode");
    glGenVertexArrays(1, &g_emptyVao);

    // Rayo y punto del puntero: cintas orientadas al espectador, con alfa premultiplicado
    g_laserProg = program("#version 300 es\nlayout(location=0)in vec3 p;layout(location=1)in vec3 a;uniform mat4 uVP;out vec3 q;"
                          "void main(){q=a;gl_Position=uVP*vec4(p,1);}",
                          "#version 300 es\nprecision mediump float;in vec3 q;out vec4 c;"
                          "void main(){float w=q.z<0.5?1.0-smoothstep(0.35,1.0,abs(q.x)):1.0-smoothstep(0.55,1.0,length(q.xy));"
                          "vec3 col=q.z<0.5?vec3(0.35,0.75,1.0):vec3(1.0);float al=w*(q.z<0.5?0.85:1.0);c=vec4(col*al,al);}");
    g_uVp = glGetUniformLocation(g_laserProg, "uVP");
    glGenVertexArrays(1, &g_laserVao); glGenBuffers(1, &g_laserVbo);
}

void destroyGl() {
    if (g_gameFbo) glDeleteFramebuffers(1, &g_gameFbo);
    if (g_swapFbo) glDeleteFramebuffers(1, &g_swapFbo);
    if (g_gameTex) glDeleteTextures(1, &g_gameTex);
    if (g_gameDepth) glDeleteRenderbuffers(1, &g_gameDepth);
    if (g_blitProg) glDeleteProgram(g_blitProg);
    if (g_laserProg) glDeleteProgram(g_laserProg);
    if (g_emptyVao) glDeleteVertexArrays(1, &g_emptyVao);
    if (g_laserVao) glDeleteVertexArrays(1, &g_laserVao);
    if (g_laserVbo) glDeleteBuffers(1, &g_laserVbo);
    g_gameFbo = g_swapFbo = g_gameTex = g_gameDepth = g_blitProg = g_laserProg = g_emptyVao = g_laserVao = g_laserVbo = 0;
}

// Cadena de imagenes con el formato que mejor sirva: sRGB si el runtime lo ofrece
bool createSwapchain(int width, int height, XrSwapchain& swap, std::vector<XrSwapchainImageOpenGLESKHR>& images) {
    uint32_t count = 0;
    xrEnumerateSwapchainFormats(g_session, 0, &count, nullptr);
    std::vector<int64_t> formats(count);
    xrEnumerateSwapchainFormats(g_session, count, &count, formats.data());
    int64_t chosen = 0;
    for (int64_t f : formats) if (f == GL_SRGB8_ALPHA8) chosen = f;
    if (!chosen) for (int64_t f : formats) if (f == GL_RGBA8) chosen = f;
    if (!chosen) { QLOGE("el runtime no ofrece GL_SRGB8_ALPHA8 ni GL_RGBA8"); return false; }
    g_srgb = chosen == GL_SRGB8_ALPHA8;
    XrSwapchainCreateInfo info{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.format = chosen; info.sampleCount = 1; info.width = (uint32_t)width; info.height = (uint32_t)height;
    info.faceCount = 1; info.arraySize = 1; info.mipCount = 1;
    if (!XR_OK(xrCreateSwapchain(g_session, &info, &swap))) return false;
    uint32_t n = 0;
    xrEnumerateSwapchainImages(swap, 0, &n, nullptr);
    images.assign(n, { XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR });
    xrEnumerateSwapchainImages(swap, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
    QLOGI("cadena %dx%d con %u imagenes, formato 0x%llX%s", width, height, n, (unsigned long long)chosen, g_srgb ? " (sRGB)" : "");
    return true;
}

// Imagen siguiente de la cadena como destino de dibujo (framebuffer g_swapFbo). false si no hay
bool acquire(XrSwapchain swap, const std::vector<XrSwapchainImageOpenGLESKHR>& images) {
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (!XR_OK(xrAcquireSwapchainImage(swap, &acquireInfo, &index))) return false;
    XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    waitInfo.timeout = XR_INFINITE_DURATION;
    if (!XR_OK(xrWaitSwapchainImage(swap, &waitInfo)) || index >= images.size()) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, g_swapFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[index].image, 0);
    return true;
}

void release(XrSwapchain swap) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    XrSwapchainImageReleaseInfo info{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    XR_OK(xrReleaseSwapchainImage(swap, &info));
}

// ---- Entrada --------------------------------------------------------------------------------
XrAction makeAction(const char* name, const char* title, XrActionType type, bool bothHands = true) {
    XrActionCreateInfo info{ XR_TYPE_ACTION_CREATE_INFO };
    std::strncpy(info.actionName, name, sizeof(info.actionName) - 1);
    std::strncpy(info.localizedActionName, title, sizeof(info.localizedActionName) - 1);
    info.actionType = type;
    info.countSubactionPaths = bothHands ? 2u : 0u;
    info.subactionPaths = g_hand;
    XrAction action = XR_NULL_HANDLE;
    XR_OK(xrCreateAction(g_set, &info, &action));
    return action;
}

XrPath path(const char* text) {
    XrPath p = XR_NULL_PATH;
    xrStringToPath(g_instance, text, &p);
    return p;
}

bool setupInput() {
    xrStringToPath(g_instance, "/user/hand/left", &g_hand[0]);
    xrStringToPath(g_instance, "/user/hand/right", &g_hand[1]);
    XrActionSetCreateInfo setInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
    std::strcpy(setInfo.actionSetName, "juego"); std::strcpy(setInfo.localizedActionSetName, "Juego");
    if (!XR_OK(xrCreateActionSet(g_instance, &setInfo, &g_set))) return false;
    g_aTrigger = makeAction("gatillo", "Gatillo", XR_ACTION_TYPE_FLOAT_INPUT);
    g_aSqueeze = makeAction("agarre", "Agarre", XR_ACTION_TYPE_FLOAT_INPUT);
    g_aStick = makeAction("stick", "Stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    g_aStickClick = makeAction("stick_pulsado", "Stick pulsado", XR_ACTION_TYPE_BOOLEAN_INPUT);
    g_aA = makeAction("a", "A", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
    g_aB = makeAction("b", "B", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
    g_aX = makeAction("x", "X", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
    g_aY = makeAction("y", "Y", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
    g_aMenu = makeAction("menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
    g_aThumbRest = makeAction("reposapulgar", "Reposapulgares", XR_ACTION_TYPE_BOOLEAN_INPUT);
    g_aAim = makeAction("apuntar", "Apuntar", XR_ACTION_TYPE_POSE_INPUT);

    struct Binding { XrAction action; const char* path; };
    const Binding bindings[] = {
        { g_aTrigger, "/user/hand/left/input/trigger/value" }, { g_aTrigger, "/user/hand/right/input/trigger/value" },
        { g_aSqueeze, "/user/hand/left/input/squeeze/value" }, { g_aSqueeze, "/user/hand/right/input/squeeze/value" },
        { g_aStick, "/user/hand/left/input/thumbstick" }, { g_aStick, "/user/hand/right/input/thumbstick" },
        { g_aStickClick, "/user/hand/left/input/thumbstick/click" }, { g_aStickClick, "/user/hand/right/input/thumbstick/click" },
        { g_aA, "/user/hand/right/input/a/click" }, { g_aB, "/user/hand/right/input/b/click" },
        { g_aX, "/user/hand/left/input/x/click" }, { g_aY, "/user/hand/left/input/y/click" },
        { g_aMenu, "/user/hand/left/input/menu/click" },
        { g_aThumbRest, "/user/hand/left/input/thumbrest/touch" }, { g_aThumbRest, "/user/hand/right/input/thumbrest/touch" },
        { g_aAim, "/user/hand/left/input/aim/pose" }, { g_aAim, "/user/hand/right/input/aim/pose" },
    };
    std::vector<XrActionSuggestedBinding> suggested;
    for (const Binding& b : bindings) suggested.push_back({ b.action, path(b.path) });
    XrInteractionProfileSuggestedBinding profile{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    profile.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    profile.suggestedBindings = suggested.data();
    profile.countSuggestedBindings = (uint32_t)suggested.size();
    if (!XR_OK(xrSuggestInteractionProfileBindings(g_instance, &profile))) return false;
    if (g_handInteraction) {  // perfil de manos: mismo puntero y el pellizco/agarre como gatillo y agarre (si falla, solo se pierden las manos)
        const Binding handBindings[] = {
            { g_aTrigger, "/user/hand/left/input/pinch_ext/value" }, { g_aTrigger, "/user/hand/right/input/pinch_ext/value" },
            { g_aSqueeze, "/user/hand/left/input/grasp_ext/value" }, { g_aSqueeze, "/user/hand/right/input/grasp_ext/value" },
            { g_aAim, "/user/hand/left/input/aim/pose" }, { g_aAim, "/user/hand/right/input/aim/pose" },
        };
        std::vector<XrActionSuggestedBinding> handSuggested;
        for (const Binding& b : handBindings) handSuggested.push_back({ b.action, path(b.path) });
        XrInteractionProfileSuggestedBinding handProfile{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
        handProfile.interactionProfile = path("/interaction_profiles/ext/hand_interaction_ext");
        handProfile.suggestedBindings = handSuggested.data();
        handProfile.countSuggestedBindings = (uint32_t)handSuggested.size();
        if (XR_FAILED(xrSuggestInteractionProfileBindings(g_instance, &handProfile))) QLOGI("manos: el visor no acepto el perfil de manos");
    }

    for (int hand = 0; hand < 2; ++hand) {
        XrActionSpaceCreateInfo space{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
        space.action = g_aAim; space.subactionPath = g_hand[hand]; space.poseInActionSpace.orientation.w = 1.f;
        XR_OK(xrCreateActionSpace(g_session, &space, &g_aimSpace[hand]));
    }
    XrSessionActionSetsAttachInfo attach{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    attach.countActionSets = 1; attach.actionSets = &g_set;
    return XR_OK(xrAttachSessionActionSets(g_session, &attach));
}

bool boolState(XrAction action, int hand) {
    XrActionStateBoolean s{ XR_TYPE_ACTION_STATE_BOOLEAN };
    XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO };
    info.action = action; info.subactionPath = hand < 0 ? XR_NULL_PATH : g_hand[hand];
    return XR_SUCCEEDED(xrGetActionStateBoolean(g_session, &info, &s)) && s.isActive && s.currentState;
}
float floatState(XrAction action, int hand) {
    XrActionStateFloat s{ XR_TYPE_ACTION_STATE_FLOAT };
    XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO };
    info.action = action; info.subactionPath = g_hand[hand];
    return XR_SUCCEEDED(xrGetActionStateFloat(g_session, &info, &s)) && s.isActive ? s.currentState : 0.f;
}
void stickState(int hand, float& x, float& y) {
    XrActionStateVector2f s{ XR_TYPE_ACTION_STATE_VECTOR2F };
    XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO };
    info.action = g_aStick; info.subactionPath = g_hand[hand];
    x = y = 0.f;
    if (XR_SUCCEEDED(xrGetActionStateVector2f(g_session, &info, &s)) && s.isActive) { x = s.currentState.x; y = s.currentState.y; }
}

struct Aim { bool valid = false; Vec3 origin, direction; Quat orientation; };
Aim locateAim(int hand, XrTime time, XrSpace base = XR_NULL_HANDLE) {
    if (base == XR_NULL_HANDLE) base = g_local;
    Aim aim;
    XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
    if (g_aimSpace[hand] == XR_NULL_HANDLE || XR_FAILED(xrLocateSpace(g_aimSpace[hand], base, time, &location))) return aim;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if ((location.locationFlags & need) != need) return aim;
    aim.valid = true;
    aim.origin = vec(location.pose.position);
    aim.orientation = quat(location.pose.orientation);
    aim.direction = normalize(rotate(aim.orientation, { 0, 0, -1 }));
    return aim;
}

// Lo que el juego ve del visor en este cuadro
struct Pointer { bool hit = false; float u = 0, v = 0, distance = 0; Aim aim; };
Pointer g_pointer;

// Apuntado por orientacion: giro del mando respecto a donde estaba al empezar -> stick
struct AimState { bool active = false; Quat reference; float x = 0, y = 0; } g_aiming;

[[maybe_unused]] void aimToStick(const Aim& aim, bool wanted, float& sx, float& sy) {
    if (!wanted || !aim.valid) { g_aiming.active = false; return; }
    if (!g_aiming.active) { g_aiming.active = true; g_aiming.reference = aim.orientation; g_aiming.x = g_aiming.y = 0.f; }
    const Vec3 forward = normalize(rotate(multiply(conjugate(g_aiming.reference), aim.orientation), { 0, 0, -1 }));
    const float yaw = std::atan2(forward.x, -forward.z), pitch = std::asin(std::clamp(forward.y, -1.f, 1.f));
    // Sensibilidad: 35 grados de giro para el tope del stick con 0 %, 8 grados con 100 %
    const float full = (35.f - 27.f * menu_settings().aimSensitivity / 100.f) * kPi / 180.f, dead = 1.0f * kPi / 180.f;
    auto shape = [&](float angle) {
        const float magnitude = std::max(0.f, std::fabs(angle) - dead) / (full - dead);
        return std::copysign(std::min(1.f, magnitude), angle);
    };
    // Suavizado ligero: el pulso de la mano no debe mover el stick
    g_aiming.x += (shape(yaw) - g_aiming.x) * 0.5f; g_aiming.y += (shape(pitch) - g_aiming.y) * 0.5f;
    sx += g_aiming.x; sy += g_aiming.y;
}

// Giroscopio del mando derecho: la velocidad de giro se saca del cambio de orientacion entre cuadros (los mandos Touch no
// entregan el giroscopio en crudo) y pasa por el mismo reparto de ajustes que el DualSense de Windows: modo, destino,
// eje vertical, zona muerta, estilo y modo horizontal. Boton activador: el de la pagina VR (sensor del pulgar o gatillo)
struct GyroState {
    bool havePrev = false, toggled = false, prevHeld = false, wasActive = false;
    Quat prev; XrTime prevTime = 0;
    float smoothX = 0, smoothY = 0, pointerX = 0, pointerY = 0, dt = 1.f / 72.f;
} g_gyro;

constexpr float kGyroScale = 1.5f;  // rad/s del mando -> unidades del DualSense (0,5 era demasiado flojo en el visor)

void gyroUpdate(const Aim& aim, XrTime time, bool held, float& sx, float& sy, uint16_t& buttons, bool apply) {
    const MenuSettings& cfg = menu_settings();
    if (menu_consume_gyro_recalibrate()) { g_gyro.pointerX = g_gyro.pointerY = 0.f; g_gyro.smoothX = g_gyro.smoothY = 0.f; }
    float omegaX = 0.f, omegaY = 0.f, omegaZ = 0.f;
    if (aim.valid && g_gyro.havePrev && time > g_gyro.prevTime) {
        const float dt = g_gyro.dt = std::clamp((float)(time - g_gyro.prevTime) * 1e-9f, 0.004f, 0.05f);
        Quat d = multiply(conjugate(g_gyro.prev), aim.orientation);  // giro en los ejes del propio mando
        if (d.w < 0.f) d = { -d.x, -d.y, -d.z, -d.w };
        const float s = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (s > 1e-6f) {
            const float angle = 2.f * std::atan2(s, d.w) / dt;
            omegaX = d.x / s * angle; omegaY = d.y / s * angle; omegaZ = d.z / s * angle;
        }
    }
    g_gyro.havePrev = aim.valid; g_gyro.prev = aim.orientation; g_gyro.prevTime = time;

    // Mismos ejes que el DualSense: guinada a la derecha -> +X, cabeceo hacia arriba -> +Y (rad/s del mando por kGyroScale)
    const int hMode = cfg.gyroHorizMode;
    const float yawVal = -omegaY * kGyroScale, rollVal = -omegaZ * kGyroScale;
    float rawX = hMode == 1 ? rollVal : hMode == 2 ? yawVal + rollVal * 0.45f : yawVal;
    float rawY = omegaX * kGyroScale * (cfg.gyroInvertY ? -1.f : 1.f);
    menu_set_gyro_telemetry(rawX, rawY, 0.f, 0.f);

    // Activacion: modo de la pestana Giroscopio; el boton, el de la pagina VR (Desactivado la apaga)
    const int mode = cfg.aimMode == 2 ? 0 : cfg.gyroMode;
    if (mode == 2 && held && !g_gyro.prevHeld) g_gyro.toggled = !g_gyro.toggled;
    if (mode != 2) g_gyro.toggled = false;
    g_gyro.prevHeld = held;
    const bool active = apply && aim.valid && (mode == 3 || (mode == 1 && held) || (mode == 2 && g_gyro.toggled));
    if (!active) { g_gyro.smoothX = g_gyro.smoothY = g_gyro.pointerX = g_gyro.pointerY = 0.f; g_gyro.wasActive = false; return; }
    if (!g_gyro.wasActive) g_gyro.pointerX = g_gyro.pointerY = 0.f;
    g_gyro.wasActive = true;
    static int s_logCount = 0;
    if (++s_logCount % 144 == 0) QLOGI("giroscopio activo: giro %.2f %.2f rad/s (mando %.2f %.2f %.2f)", rawX, rawY, omegaX, omegaY, omegaZ);

    const float sens = (cfg.gyroSensitivity / 100.f) * 1.15f * (cfg.aimSensitivity / 50.f);
    if (std::fabs(rawX) < 0.018f) rawX = 0.f;
    if (std::fabs(rawY) < 0.018f) rawY = 0.f;
    g_gyro.smoothX = g_gyro.smoothX * 0.25f + rawX * 0.75f;
    g_gyro.smoothY = g_gyro.smoothY * 0.25f + rawY * 0.75f;
    auto microBoost = [](float v) { const float m = std::fabs(v); return m < 0.014f ? 0.f : (v > 0.f ? 1.f : -1.f) * std::pow(m, 0.78f); };
    if (cfg.gyroTarget == 1) {  // Botones C
        const float threshold = 0.14f / std::max(0.4f, cfg.gyroSensitivity / 100.f * cfg.aimSensitivity / 50.f);
        if (g_gyro.smoothX < -threshold) buttons |= 0x0002;
        if (g_gyro.smoothX > threshold) buttons |= 0x0001;
        if (g_gyro.smoothY > threshold) buttons |= 0x0008;
        if (g_gyro.smoothY < -threshold) buttons |= 0x0004;
    } else if (cfg.gyroAimStyle >= 1) {  // puntero virtual: el giro mueve un punto que empuja el stick
        g_gyro.pointerX = std::clamp(g_gyro.pointerX + microBoost(g_gyro.smoothX) * sens * g_gyro.dt * 2.1f, -1.f, 1.f);
        g_gyro.pointerY = std::clamp(g_gyro.pointerY + microBoost(g_gyro.smoothY) * sens * g_gyro.dt * 2.1f, -1.f, 1.f);
        sx = std::clamp(sx + g_gyro.pointerX, -1.f, 1.f); sy = std::clamp(sy + g_gyro.pointerY, -1.f, 1.f);
    } else {  // velocidad: el giro es el stick
        const float floorDz = std::clamp(cfg.gyroDeadzone / 100.f, 0.f, 0.35f);
        auto natural = [&](float v) { const float b = microBoost(v); return b == 0.f ? 0.f : (b > 0.f ? 1.f : -1.f) * std::min(1.f, floorDz + std::fabs(b) * sens); };
        sx = std::clamp(sx + natural(g_gyro.smoothX), -1.f, 1.f); sy = std::clamp(sy + natural(g_gyro.smoothY), -1.f, 1.f);
    }
}

void processInput(XrTime time, bool focused, const Screen& screen) {
    if (!focused) { n64_xr_pad(0, 0, 0); g_pointer = {}; return; }
    XrActiveActionSet active{ g_set, XR_NULL_PATH };
    XrActionsSyncInfo sync{ XR_TYPE_ACTIONS_SYNC_INFO };
    sync.countActiveActionSets = 1; sync.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(g_session, &sync))) return;

    static bool s_menuHeld = false, s_bHeld = false, s_triggerHeld = false, s_pointerDown = false;
    const bool menuNow = boolState(g_aMenu, -1);
    // Asignando un boton: ningun boton hace nada salvo asignarse (B y Menu incluidos; el menu ni navega ni se cierra)
    static bool s_capHeld[PAD_INPUT_COUNT] = {};
    if (n64_xr_menu_capturing()) {
        const float tl = floatState(g_aTrigger, 0), tr = floatState(g_aTrigger, 1);
        bool now[PAD_INPUT_COUNT] = {};
        now[PAD_SOUTH] = boolState(g_aA, -1); now[PAD_EAST] = boolState(g_aB, -1);
        now[PAD_WEST] = boolState(g_aX, -1); now[PAD_NORTH] = boolState(g_aY, -1);
        now[PAD_L1] = floatState(g_aSqueeze, 0) > 0.6f; now[PAD_R1] = floatState(g_aSqueeze, 1) > 0.6f;
        now[PAD_L2] = tl > 0.7f; now[PAD_R2] = tr > 0.7f;
        now[PAD_START] = menuNow;
        now[PAD_L3] = boolState(g_aStickClick, 0); now[PAD_R3] = boolState(g_aStickClick, 1);
        for (int p = 1; p < PAD_INPUT_COUNT; ++p) {
            if (now[p] && !s_capHeld[p] && n64_xr_menu_capturing()) n64_xr_menu_capture_pad(p);
            s_capHeld[p] = now[p];
        }
        // lo que siga apretado al terminar no cuenta como pulsacion nueva
        s_menuHeld = menuNow; s_bHeld = boolState(g_aB, -1); s_triggerHeld = tl > 0.4f || tr > 0.4f;
        if (s_pointerDown) { n64_xr_menu_pointer(2, -1.f, -1.f, kScreenW, kScreenH); s_pointerDown = false; }
        n64_xr_pad(0, 0, 0);
        return;
    }
    for (bool& held : s_capHeld) held = false;
    if (menuNow && !s_menuHeld) n64_xr_menu_toggle();
    s_menuHeld = menuNow;

    const Aim right = locateAim(1, time), left = locateAim(0, time);
    const float triggerRight = floatState(g_aTrigger, 1), triggerLeft = floatState(g_aTrigger, 0);
    // Mano del puntero: la derecha; si no esta localizada (mando apagado, solo manos) o la izquierda aprieta y la derecha no, la otra
    static int s_pointerHand = 1;
    if (s_pointerHand == 1 && (!right.valid || (left.valid && triggerLeft > 0.7f && triggerRight < 0.3f))) { if (left.valid) s_pointerHand = 0; }
    else if (s_pointerHand == 0 && (!left.valid || (right.valid && triggerRight > 0.7f && triggerLeft < 0.3f))) { if (right.valid) s_pointerHand = 1; }
    const Aim& aimed = s_pointerHand == 1 ? right : left;
    const float triggerAimed = s_pointerHand == 1 ? triggerRight : triggerLeft;
    static bool s_loggedValid = false; static int s_loggedHand = -1;
    if (aimed.valid != s_loggedValid || s_pointerHand != s_loggedHand) {
        s_loggedValid = aimed.valid; s_loggedHand = s_pointerHand;
        QLOGI("puntero: mano %s %s (derecha %d, izquierda %d)", s_pointerHand ? "derecha" : "izquierda", aimed.valid ? "localizada" : "SIN localizar", right.valid, left.valid);
    }
    g_pointer = {};
    g_pointer.aim = aimed;
    if (menu_settings().vrFollow) {
        const Aim inView = locateAim(s_pointerHand, time, g_viewSpace);
        if (inView.valid) g_pointer.hit = intersectScreen(screen, inView.origin, inView.direction, g_pointer.u, g_pointer.v, g_pointer.distance);
    } else if (aimed.valid) {
        g_pointer.hit = intersectScreen(screen, aimed.origin, aimed.direction, g_pointer.u, g_pointer.v, g_pointer.distance);
    }

    static float s_lastX = -1.f, s_lastY = -1.f;  // ultimo punto sobre la pantalla con el gatillo pulsado
    if (menu_is_open()) {
        static int s_diag = 0;
        if (s_diag++ % 72 == 0)
            QLOGI("puntero: mando=%d origen=(%.2f %.2f %.2f) dir=(%.2f %.2f %.2f) toca=%d u=%.2f v=%.2f gatillo=%.2f ancla=(%.2f %.2f) rumbo=%.0f",
                  aimed.valid, aimed.origin.x, aimed.origin.y, aimed.origin.z, aimed.direction.x, aimed.direction.y, aimed.direction.z,
                  g_pointer.hit, g_pointer.u, g_pointer.v, triggerAimed, g_anchor.x, g_anchor.z, g_yaw * 180.f / kPi);  // el rayo manda: el gatillo es el clic y B vuelve atras; el juego no recibe nada
        n64_xr_pad(0, 0, 0);
        { float nx = 0.f, ny = 0.f; uint16_t nb = 0; gyroUpdate(right, time, false, nx, ny, nb, false); }
        const bool down = triggerAimed > (s_triggerHeld ? 0.4f : 0.7f);
        if (g_pointer.hit) { s_lastX = g_pointer.u * kScreenW; s_lastY = g_pointer.v * kScreenH; }
        if (down && !s_pointerDown) {
            if (g_pointer.hit) { n64_xr_menu_pointer(0, s_lastX, s_lastY, kScreenW, kScreenH); s_pointerDown = true; }
        } else if (down) {
            if (g_pointer.hit) n64_xr_menu_pointer(1, s_lastX, s_lastY, kScreenW, kScreenH);
        } else if (s_pointerDown) {
            n64_xr_menu_pointer(2, s_lastX, s_lastY, kScreenW, kScreenH);
            s_pointerDown = false;
        }
        s_triggerHeld = down;
        // Navegar con los sticks (un paso por cada inclinacion); B no hace nada en el menu: solo se cierra con el boton Menu
        static int s_stickStep = 0;
        float mx = 0.f, my = 0.f; stickState(0, mx, my);
        { float rx2 = 0.f, ry2 = 0.f; stickState(1, rx2, ry2); if (std::hypot(rx2, ry2) > std::hypot(mx, my)) { mx = rx2; my = ry2; } }
        const int step = my > 0.6f ? 1 : my < -0.6f ? 2 : mx < -0.6f ? 3 : mx > 0.6f ? 4 : 0;
        if (step && step != s_stickStep) n64_xr_menu_key(step);
        s_stickStep = step;
        s_bHeld = boolState(g_aB, -1);
        return;
    }
    if (s_pointerDown) { n64_xr_menu_pointer(2, -1.f, -1.f, kScreenW, kScreenH); s_pointerDown = false; }
    s_bHeld = boolState(g_aB, -1); s_triggerHeld = false;

    // Mandos Touch -> botones y stick de la N64
    uint16_t buttons = 0;
    if (boolState(g_aA, -1)) buttons |= 0x8000;                 // A
    if (s_bHeld || boolState(g_aY, -1)) buttons |= 0x4000;      // B (tambien con Y)
    if (triggerLeft > 0.5f || triggerRight > 0.5f) buttons |= 0x2000;  // Z
    if (boolState(g_aX, -1)) buttons |= 0x1000;                 // Start
    if (floatState(g_aSqueeze, 0) > 0.5f) buttons |= 0x0020;    // L
    if (floatState(g_aSqueeze, 1) > 0.5f) buttons |= 0x0010;    // R
    float lx, ly, rx, ry;
    stickState(0, lx, ly); stickState(1, rx, ry);
    float sx = 0.f, sy = 0.f;
    if (boolState(g_aStickClick, 0)) {  // stick izquierdo pulsado: cruceta en vez de stick
        if (ly > 0.5f) buttons |= 0x0800;
        if (ly < -0.5f) buttons |= 0x0400;
        if (lx < -0.5f) buttons |= 0x0200;
        if (lx > 0.5f) buttons |= 0x0100;
    } else if (std::hypot(lx, ly) > 0.12f) { sx = lx; sy = ly; }
    if (ry > 0.5f) buttons |= 0x0008;   // C arriba
    if (ry < -0.5f) buttons |= 0x0004;  // C abajo
    if (rx < -0.5f) buttons |= 0x0002;  // C izquierda
    if (rx > 0.5f) buttons |= 0x0001;   // C derecha

    // Giroscopio del mando derecho
    const int source = menu_settings().aimMode;
    gyroUpdate(right, time, source == 0 ? boolState(g_aThumbRest, 1) : source == 1 && triggerRight > 0.5f, sx, sy, buttons, true);
    const float length = std::hypot(sx, sy);
    if (length > 1.f) { sx /= length; sy /= length; }
    n64_xr_pad(buttons, (int8_t)std::lround(sx * 80.f), (int8_t)std::lround(sy * 80.f));
}

// ---- Dibujo del cuadro -------------------------------------------------------------------------
void identityPose(XrPosef& pose) { pose = {}; pose.orientation.w = 1.f; }

void drawScreen(void (*render)(int, int)) {
    quest_make_current();
    glBindFramebuffer(GL_FRAMEBUFFER, g_gameFbo);
    glViewport(0, 0, kScreenW, kScreenH);
    render(kScreenW, kScreenH);
    {   // Diagnostico: que color tiene lo que el juego dibujo (negro aqui = fallo del dibujo; no negro = fallo del paso al visor)
        static unsigned s_diag = 0;
        if (s_diag++ % 360 == 0) {
            unsigned long sum = 0; unsigned peak = 0; int n = 0;
            for (int gy = 0; gy < 9; ++gy) for (int gx = 0; gx < 16; ++gx) {
                unsigned char px[4] = { 0, 0, 0, 0 };
                glReadPixels((gx * 2 + 1) * kScreenW / 32, (gy * 2 + 1) * kScreenH / 18, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
                const unsigned v = px[0] + px[1] + px[2]; sum += v; if (v > peak) peak = v; ++n;
            }
            QLOGI("imagen del juego: brillo medio %.1f, maximo %u (de 765), glError=0x%X, fbo=%u", n ? (double)sum / n : 0.0, peak, glGetError(), g_gameFbo);
        }
    }
    if (!acquire(g_screenSwap, g_screenImages)) return;
    glViewport(0, 0, kScreenW, kScreenH);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE);
    glUseProgram(g_blitProg);
    glUniform1f(g_uDecode, g_srgb ? 1.f : 0.f);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, g_gameTex);
    glBindVertexArray(g_emptyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    if (menu_is_open() && g_pointer.hit) {  // cursor dentro de la propia imagen: se ve aunque el rayo no se dibuje
        const int cx = (int)(g_pointer.u * kScreenW), cy = (int)((1.f - g_pointer.v) * kScreenH);
        glEnable(GL_SCISSOR_TEST);
        auto box = [&](int r, float c) { glScissor(cx - r, cy - r, 2 * r + 1, 2 * r + 1); glClearColor(c, c, c, 1.f); glClear(GL_COLOR_BUFFER_BIT); };
        box(13, 0.f); box(9, 1.f); box(4, 0.f);
        glDisable(GL_SCISSOR_TEST);
    }
    release(g_screenSwap);
}

void perspective(float* m, const XrFovf& fov, float nearZ, float farZ) {
    const float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight), u = std::tan(fov.angleUp), d = std::tan(fov.angleDown);
    std::memset(m, 0, 16 * sizeof(float));
    m[0] = 2.f / (r - l); m[5] = 2.f / (u - d);
    m[8] = (r + l) / (r - l); m[9] = (u + d) / (u - d);
    m[10] = -(farZ + nearZ) / (farZ - nearZ); m[11] = -1.f;
    m[14] = -2.f * farZ * nearZ / (farZ - nearZ);
}

// Matriz vista (inversa de la pose del ojo), por columnas
void viewMatrix(float* m, const XrPosef& pose) {
    const Quat inverse = conjugate(quat(pose.orientation));
    const Vec3 x = rotate(inverse, { 1, 0, 0 }), y = rotate(inverse, { 0, 1, 0 }), z = rotate(inverse, { 0, 0, 1 });
    const Vec3 t = rotate(inverse, vec(pose.position)) * -1.f;
    m[0] = x.x; m[1] = y.x; m[2] = z.x; m[3] = 0;
    m[4] = x.y; m[5] = y.y; m[6] = z.y; m[7] = 0;
    m[8] = x.z; m[9] = y.z; m[10] = z.z; m[11] = 0;
    m[12] = t.x; m[13] = t.y; m[14] = t.z; m[15] = 1;
}

void multiply4(float* out, const float* a, const float* b) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            float s = 0.f;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = s;
        }
}

// El rayo y el punto, para un ojo. Cada vertice: posicion (3) y atributo (3: x lateral, y, 0 = rayo / 1 = punto)
void drawLaser(const XrView& view, const EyeSwap& eye) {
    const Vec3 start = g_pointer.aim.origin + g_pointer.aim.direction * 0.05f;
    const float length = g_pointer.hit ? g_pointer.distance : 4.f;
    const Vec3 end = g_pointer.aim.origin + g_pointer.aim.direction * length;
    const Vec3 eyePos = vec(view.pose.position);
    const Vec3 side = normalize(cross(end - start, (start + end) * 0.5f - eyePos)) * 0.004f;
    std::vector<float> v;
    auto push = [&](Vec3 p, float a, float b, float c) { v.insert(v.end(), { p.x, p.y, p.z, a, b, c }); };
    push(start - side, -1, 0, 0); push(start + side, 1, 0, 0); push(end - side, -1, 0, 0);
    push(start + side, 1, 0, 0); push(end + side, 1, 0, 0); push(end - side, -1, 0, 0);
    if (g_pointer.hit) {  // punto de 2 cm orientado al espectador
        const Vec3 toEye = normalize(eyePos - end);
        const Vec3 right = normalize(cross({ 0, 1, 0 }, toEye)) * 0.012f, up = normalize(cross(toEye, right)) * 0.012f;
        push(end - right - up, -1, -1, 1); push(end + right - up, 1, -1, 1); push(end - right + up, -1, 1, 1);
        push(end + right - up, 1, -1, 1); push(end + right + up, 1, 1, 1); push(end - right + up, -1, 1, 1);
    }
    float proj[16], viewM[16], vp[16];
    perspective(proj, view.fov, 0.05f, 30.f);
    viewMatrix(viewM, view.pose);
    multiply4(vp, proj, viewM);
    glViewport(0, 0, eye.w, eye.h);
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(g_laserProg);
    glUniformMatrix4fv(g_uVp, 1, GL_FALSE, vp);
    glBindVertexArray(g_laserVao); glBindBuffer(GL_ARRAY_BUFFER, g_laserVbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(v.size() * sizeof(float)), v.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, (void*)12);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(v.size() / 6));
    glBindBuffer(GL_ARRAY_BUFFER, 0); glBindVertexArray(0);
    glDisable(GL_BLEND);
}

// Pone la pantalla delante de donde mira el espectador. `onlyIfFar`: solo si esta a mas de 20 grados de la mirada
void recenterScreen(XrTime time, bool onlyIfFar) {
    XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
    if (g_viewSpace == XR_NULL_HANDLE || XR_FAILED(xrLocateSpace(g_viewSpace, g_local, time, &location))) return;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if ((location.locationFlags & need) != need) return;
    const Vec3 head = vec(location.pose.position);
    const Vec3 forward = rotate(quat(location.pose.orientation), { 0, 0, -1 });
    float fx = forward.x, fz = forward.z;
    const float length = std::sqrt(fx * fx + fz * fz);
    if (length < 0.2f) return;  // mirando casi vertical: el rumbo no esta definido
    fx /= length; fz /= length;
    const float yaw = std::atan2(-fx, -fz);  // Ry(yaw) lleva -z hacia la mirada
    if (onlyIfFar) {
        float diff = std::fabs(yaw - g_yaw);
        if (diff > kPi) diff = 2.f * kPi - diff;
        if (diff < 20.f * kPi / 180.f && !g_recenter) return;
    }
    g_yaw = yaw; g_anchor = head; g_centerY = head.y;
    g_recenter = false;
    QLOGI("pantalla centrada (rumbo %.0f grados, altura %.2f m)", yaw * 180.f / kPi, head.y);
}

void handleSessionState(XrSessionState state) {
    // Tras el boton Quest (menu del sistema) el visor vuelve a FOCUSED: se abre el menu del juego con el rayo
    if (state == XR_SESSION_STATE_FOCUSED && g_state == XR_SESSION_STATE_VISIBLE && g_seenFocus) { g_menuAfterSystem = true; g_recenter = true; }
    if (state == XR_SESSION_STATE_FOCUSED) g_seenFocus = true;
    g_state = state;
    QLOGI("sesion: estado %d", (int)state);
    if (state == XR_SESSION_STATE_READY) {
        XrSessionBeginInfo info{ XR_TYPE_SESSION_BEGIN_INFO };
        info.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        g_running = XR_OK(xrBeginSession(g_session, &info));
        if (g_running) QLOGI("sesion iniciada: OpenXR funciona");
    } else if (state == XR_SESSION_STATE_STOPPING) {
        XR_OK(xrEndSession(g_session));
        g_running = false;
    } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
        g_running = false;
        if (g_app) ANativeActivity_finish(g_app->activity);
    }
}

void pollEvents() {
    for (;;) {
        XrEventDataBuffer event{ XR_TYPE_EVENT_DATA_BUFFER };
        if (xrPollEvent(g_instance, &event) != XR_SUCCESS) return;
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            handleSessionState(reinterpret_cast<XrEventDataSessionStateChanged*>(&event)->state);
        else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) { g_running = false; if (g_app) ANativeActivity_finish(g_app->activity); }
        else if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
            for (int hand = 0; hand < 2; ++hand) {
                XrInteractionProfileState state{ XR_TYPE_INTERACTION_PROFILE_STATE };
                char text[XR_MAX_PATH_LENGTH] = "ninguno"; uint32_t used = 0;
                if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(g_session, g_hand[hand], &state)) && state.interactionProfile != XR_NULL_PATH)
                    xrPathToString(g_instance, state.interactionProfile, sizeof(text), &used, text);
                QLOGI("mandos: perfil de interaccion cambiado (%s): %s", hand ? "derecha" : "izquierda", text);
            }
        }
        else if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) g_recenter = true;  // el espectador recentro con el boton Quest
    }
}

}  // namespace

bool quest_active() { return g_active; }

void quest_make_current() {
    if (g_display == EGL_NO_DISPLAY || g_context == EGL_NO_CONTEXT) return;
    if (eglGetCurrentContext() != g_context) eglMakeCurrent(g_display, g_pbuffer, g_pbuffer, g_context);
}

bool quest_init(struct android_app* app, EGLDisplay display, EGLConfig config, EGLContext context) {
    g_app = app; g_display = display; g_context = context;
    PFN_xrInitializeLoaderKHR initializeLoader = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&initializeLoader))) || !initializeLoader) {
        QLOGE("el cargador de OpenXR no ofrece xrInitializeLoaderKHR");
        return false;
    }
    XrLoaderInitInfoAndroidKHR loader{ XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
    loader.applicationVM = app->activity->vm;
    loader.applicationContext = app->activity->clazz;
    if (!XR_OK(initializeLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loader)))) return false;

    uint32_t count = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
    std::vector<XrExtensionProperties> properties(count, { XR_TYPE_EXTENSION_PROPERTIES });
    xrEnumerateInstanceExtensionProperties(nullptr, count, &count, properties.data());
    auto has = [&](const char* name) { for (const auto& p : properties) if (std::strcmp(p.extensionName, name) == 0) return true; return false; };
    QLOGI("extensiones del runtime: %u", count);
    if (!has(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME)) { QLOGE("el runtime no ofrece %s", XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME); return false; }
    std::vector<const char*> extensions{ XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME };
    const bool androidCreate = has(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    if (androidCreate) extensions.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    g_perfSettings = has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    if (g_perfSettings) extensions.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    g_haveCylinder = has(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    if (g_haveCylinder) extensions.push_back(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    // Manos sin mandos (el visor pasa a seguimiento de manos cuando se dejan los mandos): el rayo y el pellizco hacen de gatillo
    g_handInteraction = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME) && has(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    if (g_handInteraction) { extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME); extensions.push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME); }

    XrInstanceCreateInfoAndroidKHR androidInfo{ XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
    androidInfo.applicationVM = app->activity->vm;
    androidInfo.applicationActivity = app->activity->clazz;
    XrInstanceCreateInfo create{ XR_TYPE_INSTANCE_CREATE_INFO };
    create.next = androidCreate ? &androidInfo : nullptr;
    std::strcpy(create.applicationInfo.applicationName, "N64Recomp Quest");
    create.applicationInfo.applicationVersion = 1;
    std::strcpy(create.applicationInfo.engineName, "N64Recomp");
    create.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    create.enabledExtensionCount = (uint32_t)extensions.size();
    create.enabledExtensionNames = extensions.data();
    if (!XR_OK(xrCreateInstance(&create, &g_instance))) return false;
    XrInstanceProperties instanceProperties{ XR_TYPE_INSTANCE_PROPERTIES };
    if (XR_SUCCEEDED(xrGetInstanceProperties(g_instance, &instanceProperties)))
        QLOGI("runtime: %s %u.%u.%u", instanceProperties.runtimeName, XR_VERSION_MAJOR(instanceProperties.runtimeVersion),
              XR_VERSION_MINOR(instanceProperties.runtimeVersion), XR_VERSION_PATCH(instanceProperties.runtimeVersion));

    XrSystemGetInfo systemInfo{ XR_TYPE_SYSTEM_GET_INFO };
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!XR_OK(xrGetSystem(g_instance, &systemInfo, &g_system))) return false;
    XrSystemProperties systemProperties{ XR_TYPE_SYSTEM_PROPERTIES };
    if (XR_SUCCEEDED(xrGetSystemProperties(g_instance, g_system, &systemProperties)))
        QLOGI("sistema: %s", systemProperties.systemName);

    PFN_xrGetOpenGLESGraphicsRequirementsKHR graphicsRequirements = nullptr;
    xrGetInstanceProcAddr(g_instance, "xrGetOpenGLESGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&graphicsRequirements));
    if (!graphicsRequirements) { QLOGE("falta xrGetOpenGLESGraphicsRequirementsKHR"); return false; }
    XrGraphicsRequirementsOpenGLESKHR requirements{ XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
    if (!XR_OK(graphicsRequirements(g_instance, g_system, &requirements))) return false;

    // Contexto de OpenXR: el que ya usa el juego, sin depender de la ventana de Android (que puede perderse)
    const EGLint pbufferAttributes[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    g_pbuffer = eglCreatePbufferSurface(display, config, pbufferAttributes);
    if (g_pbuffer == EGL_NO_SURFACE) QLOGI("sin superficie auxiliar (0x%X): se usa el contexto sin superficie", eglGetError());
    if (!eglMakeCurrent(display, g_pbuffer, g_pbuffer, context)) { QLOGE("eglMakeCurrent fallo (0x%X)", eglGetError()); return false; }

    XrGraphicsBindingOpenGLESAndroidKHR binding{ XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
    binding.display = display; binding.config = config; binding.context = context;
    XrSessionCreateInfo sessionInfo{ XR_TYPE_SESSION_CREATE_INFO };
    sessionInfo.next = &binding; sessionInfo.systemId = g_system;
    if (!XR_OK(xrCreateSession(g_instance, &sessionInfo, &g_session))) return false;

    XrReferenceSpaceCreateInfo spaceInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    identityPose(spaceInfo.poseInReferenceSpace);
    if (!XR_OK(xrCreateReferenceSpace(g_session, &spaceInfo, &g_local))) return false;
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!XR_OK(xrCreateReferenceSpace(g_session, &spaceInfo, &g_viewSpace))) return false;
    if (g_perfSettings) {  // el audio y el juego no deben cortarse por el ahorro de energia del visor
        PFN_xrPerfSettingsSetPerformanceLevelEXT setLevel = nullptr;
        xrGetInstanceProcAddr(g_instance, "xrPerfSettingsSetPerformanceLevelEXT", reinterpret_cast<PFN_xrVoidFunction*>(&setLevel));
        if (setLevel) {
            const XrResult cpu = setLevel(g_session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
            const XrResult gpu = setLevel(g_session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
            QLOGI("rendimiento sostenido alto: CPU=%d GPU=%d", (int)cpu, (int)gpu);
        }
    }

    createGl();
    if (!createSwapchain(kScreenW, kScreenH, g_screenSwap, g_screenImages)) return false;
    // Capas del rayo: un ojo cada una, a menor resolucion (solo lleva un trazo fino)
    uint32_t viewCount = 0;
    xrEnumerateViewConfigurationViews(g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr);
    std::vector<XrViewConfigurationView> views(viewCount, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
    xrEnumerateViewConfigurationViews(g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, viewCount, &viewCount, views.data());
    for (int eye = 0; eye < 2 && eye < (int)viewCount; ++eye) {
        g_eye[eye].w = (int)(views[eye].recommendedImageRectWidth * 0.6f);
        g_eye[eye].h = (int)(views[eye].recommendedImageRectHeight * 0.6f);
        if (!createSwapchain(g_eye[eye].w, g_eye[eye].h, g_eye[eye].swap, g_eye[eye].images)) { g_eye[eye].swap = XR_NULL_HANDLE; QLOGE("sin capa de puntero"); }
    }
    if (!setupInput()) QLOGE("los mandos no se pudieron configurar");
    g_active = true;
    QLOGI("OpenXR inicializado (capa %s, distancia %.1f m, ancho %.1f m)", g_haveCylinder ? "cilindrica" : "plana",
          screenFromSettings().distance, screenFromSettings().width);
    return true;
}

void quest_frame(void (*render)(int width, int height)) {
    if (!g_active) return;
    pollEvents();
    if (!g_running) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); return; }

    XrFrameState frame{ XR_TYPE_FRAME_STATE };
    XrFrameWaitInfo waitInfo{ XR_TYPE_FRAME_WAIT_INFO };
    if (!XR_OK(xrWaitFrame(g_session, &waitInfo, &frame))) return;
    XrFrameBeginInfo beginInfo{ XR_TYPE_FRAME_BEGIN_INFO };
    if (!XR_OK(xrBeginFrame(g_session, &beginInfo))) return;

    static bool s_wasOpen = false;
    if (g_state == XR_SESSION_STATE_FOCUSED) {
        if (g_menuAfterSystem) {  // volver del menu del sistema abre el menu del juego: el rayo funciona sin tocar el juego
            g_menuAfterSystem = false;
            if (!menu_is_open()) n64_xr_menu_toggle();
        }
        if (g_recenter) recenterScreen(frame.predictedDisplayTime, false);
        else if (menu_is_open() && !s_wasOpen) recenterScreen(frame.predictedDisplayTime, true);  // el menu aparece donde se mira
    }
    s_wasOpen = menu_is_open();
    const Screen screen = screenFromSettings();
    processInput(frame.predictedDisplayTime, g_state == XR_SESSION_STATE_FOCUSED, screen);

    XrCompositionLayerCylinderKHR cylinder{ XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR };
    XrCompositionLayerQuad quad{ XR_TYPE_COMPOSITION_LAYER_QUAD };
    XrCompositionLayerProjection projection{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    XrCompositionLayerProjectionView projectionViews[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    const XrCompositionLayerBaseHeader* layers[2];
    uint32_t layerCount = 0;

    if (frame.shouldRender) {
        const bool follow = menu_settings().vrFollow != 0;
        drawScreen(render);
        XrSwapchainSubImage sub{};
        sub.swapchain = g_screenSwap; sub.imageRect = { { 0, 0 }, { kScreenW, kScreenH } };
        if (screen.curved) {
            cylinder.space = follow ? g_viewSpace : g_local; cylinder.eyeVisibility = XR_EYE_VISIBILITY_BOTH; cylinder.subImage = sub;
            if (follow) {
                identityPose(cylinder.pose);
                cylinder.pose.position = { screen.offsetX, screen.offsetY, screen.centerZ };
            } else {
                cylinder.pose.orientation = { 0.f, std::sin(g_yaw * 0.5f), 0.f, std::cos(g_yaw * 0.5f) };
                cylinder.pose.position = { g_anchor.x + screen.centerZ * std::sin(g_yaw) + screen.offsetX * std::cos(g_yaw), g_centerY + screen.offsetY,
                                           g_anchor.z + screen.centerZ * std::cos(g_yaw) - screen.offsetX * std::sin(g_yaw) };
            }
            cylinder.radius = screen.radius; cylinder.centralAngle = screen.angle; cylinder.aspectRatio = kAspect;
            layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&cylinder);
        } else {
            quad.space = follow ? g_viewSpace : g_local; quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH; quad.subImage = sub;
            if (follow) {
                identityPose(quad.pose);
                quad.pose.position = { screen.offsetX, screen.offsetY, -screen.distance };
            } else {
                quad.pose.orientation = { 0.f, std::sin(g_yaw * 0.5f), 0.f, std::cos(g_yaw * 0.5f) };
                quad.pose.position = { g_anchor.x - screen.distance * std::sin(g_yaw) + screen.offsetX * std::cos(g_yaw), g_centerY + screen.offsetY,
                                       g_anchor.z - screen.distance * std::cos(g_yaw) - screen.offsetX * std::sin(g_yaw) };
            }
            quad.size = { screen.width, screen.height };
            layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad);
        }
        // El rayo se quito a proposito (pegado a la cabeza no servia): el cursor es el punto sobre la imagen
        constexpr bool kDrawLaser = false;
        if (kDrawLaser && menu_is_open() && g_pointer.aim.valid && g_eye[0].swap != XR_NULL_HANDLE && g_eye[1].swap != XR_NULL_HANDLE) {
            XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
            XrViewState viewState{ XR_TYPE_VIEW_STATE };
            XrViewLocateInfo locate{ XR_TYPE_VIEW_LOCATE_INFO };
            locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locate.displayTime = frame.predictedDisplayTime; locate.space = g_local;
            uint32_t located = 0;
            if (XR_SUCCEEDED(xrLocateViews(g_session, &locate, &viewState, 2, &located, views)) && located == 2 &&
                (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
                for (int eye = 0; eye < 2; ++eye) {
                    if (!acquire(g_eye[eye].swap, g_eye[eye].images)) continue;
                    glViewport(0, 0, g_eye[eye].w, g_eye[eye].h);
                    glClearColor(0.f, 0.f, 0.f, 0.f); glClear(GL_COLOR_BUFFER_BIT);
                    drawLaser(views[eye], g_eye[eye]);
                    release(g_eye[eye].swap);
                    projectionViews[eye].pose = views[eye].pose; projectionViews[eye].fov = views[eye].fov;
                    projectionViews[eye].subImage.swapchain = g_eye[eye].swap;
                    projectionViews[eye].subImage.imageRect = { { 0, 0 }, { g_eye[eye].w, g_eye[eye].h } };
                }
                projection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                projection.space = g_local; projection.viewCount = 2; projection.views = projectionViews;
                layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&projection);
            }
        }
    }

    XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
    endInfo.displayTime = frame.predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = layerCount; endInfo.layers = layers;
    XR_OK(xrEndFrame(g_session, &endInfo));

    static uint32_t s_frames = 0;
    if (++s_frames == 1 || s_frames % 600 == 0) QLOGI("cuadro %u entregado (estado %d, %u capas)", s_frames, (int)g_state, layerCount);
}

void quest_shutdown() {
    if (!g_active) return;
    g_active = false; g_running = false;
    quest_make_current();
    for (EyeSwap& eye : g_eye) if (eye.swap != XR_NULL_HANDLE) xrDestroySwapchain(eye.swap);
    if (g_screenSwap != XR_NULL_HANDLE) xrDestroySwapchain(g_screenSwap);
    for (XrSpace s : g_aimSpace) if (s != XR_NULL_HANDLE) xrDestroySpace(s);
    if (g_viewSpace != XR_NULL_HANDLE) xrDestroySpace(g_viewSpace);
    if (g_local != XR_NULL_HANDLE) xrDestroySpace(g_local);
    if (g_set != XR_NULL_HANDLE) xrDestroyActionSet(g_set);
    destroyGl();
    if (g_session != XR_NULL_HANDLE) xrDestroySession(g_session);
    if (g_instance != XR_NULL_HANDLE) xrDestroyInstance(g_instance);
    g_session = XR_NULL_HANDLE; g_instance = XR_NULL_HANDLE;
    if (g_pbuffer != EGL_NO_SURFACE) { eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroySurface(g_display, g_pbuffer); g_pbuffer = EGL_NO_SURFACE; }
}
