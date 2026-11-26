#include <unistd.h>
#include <android/log.h>
#include <android/asset_manager.h>
#include <android/native_activity.h>
#include <android/input.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <atomic>
#include <csignal>
#include <csetjmp>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <chrono>
static auto g_bootTime = std::chrono::steady_clock::now();
static std::atomic<uint32_t> g_miIntr{ 0 };
static std::atomic<uint32_t> g_miMask{ 0 };
static std::atomic<uint32_t> g_spTasks{ 0 };

static uint32_t getN64TickCount() {
    auto now = std::chrono::steady_clock::now();
    uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_bootTime).count();
    return (uint32_t)(ns / 21ULL); // ~46.875 MHz (mitad de reloj CPU 93.75 MHz)
}
#include <thread>
#include <vector>
#include <algorithm>
#include "recomp.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", __VA_ARGS__)

alignas(4096) static uint8_t g_rdram[16 * 1024 * 1024];
static uint32_t g_f_odd_buf = 0; static uint32_t* g_f_odd = &g_f_odd_buf;
static int32_t g_sec_addr_buf = 0; static int32_t* g_section_addresses = &g_sec_addr_buf;

static uint32_t g_entryPoint = 0x80000400u;
static std::atomic<bool> g_cpuRunning{ false };
static std::atomic<bool> g_cpuFaulted{ false };
static std::atomic<uint32_t> g_viOrigin{ 0x00100000u };
static std::atomic<uint32_t> g_viWidth{ 320u };
static std::atomic<uint32_t> g_dmaCount{ 0 };
static std::atomic<uint32_t> g_mmioOps{ 0 };

struct PadState {
    std::atomic<uint16_t> buttons{ 0 };
    std::atomic<int8_t> stickX{ 0 };
    std::atomic<int8_t> stickY{ 0 };
    std::atomic<float> normX{ 0.0f };
    std::atomic<float> normY{ 0.0f };
};
static PadState g_pad1;

static thread_local sigjmp_buf t_jmpBuf;
static thread_local volatile sig_atomic_t t_inCpu = 0;

static void cpuFaultHandler(int sig) {
    if (t_inCpu) siglongjmp(t_jmpBuf, sig);
    _exit(1);
}

extern "C" {
    int32_t* section_addresses = g_section_addresses;
    void cop0_status_write(recomp_context* ctx, gpr value) { if (ctx) ctx->status_reg = (uint32_t)value; }
    gpr cop0_status_read(recomp_context* ctx) { return ctx ? (gpr)ctx->status_reg : 0; }
    void switch_error(const char* f, uint32_t v, uint32_t j) { LOGE("switch_error %s 0x%08X 0x%08X", f ? f : "?", v, j); }
    void do_break(uint32_t v) { LOGE("do_break 0x%08X", v); }
    void recomp_syscall_handler(uint8_t* r, recomp_context* c, int32_t v) { (void)r; (void)c; (void)v; }
    void pause_self(uint8_t* r) { (void)r; std::this_thread::sleep_for(std::chrono::milliseconds(16)); }
}

static uint32_t readBE32(const uint8_t* p) {
    return ((uint32_t)(*(p + 0)) << 24) | ((uint32_t)(*(p + 1)) << 16) | ((uint32_t)(*(p + 2)) << 8) | (uint32_t)(*(p + 3));
}

static std::vector<uint8_t> g_romCopy;
static uint32_t g_piDramAddr = 0;
static uint32_t g_piCartAddr = 0;
static uint32_t g_siDramAddr = 0;
static uint32_t g_viScanline = 0;

extern "C" void n64_mmio_init(const uint8_t* romData, size_t romSize, uint8_t* rdram) {
    (void)rdram;
    if (romData && romSize > 0) g_romCopy.assign(romData, romData + romSize);
}

extern "C" uint32_t n64_mmio_read32(uint32_t paddr) {
    g_mmioOps++;
    if (paddr == 0x04400010u) {
        uint32_t ticks = getN64TickCount();
        return ((ticks / 1500u) % 262u) * 2u; // VI_CURRENT sincronizado a 60 Hz
    }
    if (paddr == 0x04400004u) return g_viOrigin.load();
    if (paddr == 0x04400008u) return g_viWidth.load();
    if (paddr == 0x04300008u) return g_miIntr.load();
    if (paddr == 0x0430000Cu) return g_miMask.load();
    if (paddr == 0x04040010u) return 0x0001; // SP_STATUS_HALT (tarea RCP lista)
    if (paddr == 0x0410000Cu || paddr == 0x04600010u || paddr == 0x04800018u) return 0;
    if (paddr >= 0x10000000u && paddr < 0x1FC00000u) {
        uint32_t romOff = paddr - 0x10000000u;
        if (romOff + 4 <= g_romCopy.size()) return readBE32(g_romCopy.data() + romOff);
    }
    return 0;
}

extern "C" void n64_mmio_write32(uint32_t paddr, uint32_t val) {
    g_mmioOps++;
    if (paddr == 0x04400004u) { g_viOrigin = val & 0x007FFFFFu; return; }
    if (paddr == 0x04400010u) { g_miIntr.fetch_and(~0x08u); return; }
    if (paddr == 0x04040010u) { g_spTasks++; g_miIntr.fetch_or(0x21u); return; }
    if (paddr == 0x04400008u && val > 0 && val <= 640) { g_viWidth = val; return; }
    if (paddr == 0x04600000u) { g_piDramAddr = val & 0x007FFFFFu; return; }
    if (paddr == 0x04600004u) { g_piCartAddr = val; return; }
    if (paddr == 0x0460000Cu) {
        uint32_t len = (val & 0x00FFFFFFu) + 1u;
        uint32_t cartOff = (g_piCartAddr >= 0x10000000u) ? (g_piCartAddr - 0x10000000u) : (g_piCartAddr & 0x0FFFFFFFu);
        if (cartOff < g_romCopy.size() && g_piDramAddr < 0x00800000u) {
            size_t n = std::min<size_t>(len, std::min(g_romCopy.size() - cartOff, (size_t)(0x00800000u - g_piDramAddr)));
            std::memcpy(g_rdram + g_piDramAddr, g_romCopy.data() + cartOff, n);
            g_dmaCount++; g_miIntr.fetch_or(0x10u);
            LOGI("PI DMA #%u: cart=0x%X -> rdram=0x%X (%zu bytes)", g_dmaCount.load(), cartOff, g_piDramAddr, n);
        }
        return;
    }
    if (paddr == 0x04800000u) { g_siDramAddr = val & 0x007FFFFFu; return; }
    if (paddr == 0x04800004u && g_siDramAddr + 64 <= 0x00800000u) {
        uint16_t btns = g_pad1.buttons.load();
        g_rdram[g_siDramAddr + 4] = (uint8_t)(btns >> 8);
        g_rdram[g_siDramAddr + 5] = (uint8_t)(btns & 0xFF);
        g_rdram[g_siDramAddr + 6] = (uint8_t)g_pad1.stickX.load();
        g_rdram[g_siDramAddr + 7] = (uint8_t)g_pad1.stickY.load();
    }
}
static bool loadRomFromAssets(AAssetManager* mgr) {
    if (!mgr) return false;
    AAsset* asset = AAssetManager_open(mgr, "normalized.z64", AASSET_MODE_BUFFER);
    if (!asset) return false;
    off_t size = AAsset_getLength(asset);
    const uint8_t* buf = (const uint8_t*)AAsset_getBuffer(asset);
    if (buf && size > 0x1000) {
        g_entryPoint = readBE32(buf + 0x08);
        n64_mmio_init(buf, (size_t)size, g_rdram);
        uint32_t off = (g_entryPoint >= 0x80000000u && g_entryPoint < 0x80800000u) ? (g_entryPoint - 0x80000000u) : 0x400u;
        size_t payload = std::min<size_t>((size_t)(size - 0x1000), (8 * 1024 * 1024) - off);
        std::memcpy(g_rdram + off, buf + 0x1000, payload);
    }
    AAsset_close(asset);
    return true;
}

static void cpuThreadMain() {
    struct sigaction sa{};
    sa.sa_handler = cpuFaultHandler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);

    recomp_context ctx{};
    ctx.r29 = 0xFFFFFFFF807FFF00ULL;
    ctx.f_odd = g_f_odd;

    recomp_func_t* entryFn = get_function((int32_t)g_entryPoint);
    for (uint32_t a = 0x80000400u; !entryFn && a < 0x80400000u; a += 4) entryFn = get_function((int32_t)a);
    if (!entryFn) return;

    g_cpuRunning = true;
    if (sigsetjmp(t_jmpBuf, 1) == 0) { t_inCpu = 1; entryFn(g_rdram, &ctx); t_inCpu = 0; }
    else { t_inCpu = 0; g_cpuFaulted = true; }
    g_cpuRunning = false;
}

struct EglState {
    EGLDisplay display = EGL_NO_DISPLAY; EGLSurface surface = EGL_NO_SURFACE; EGLContext context = EGL_NO_CONTEXT;
    GLuint texProg = 0, uiProg = 0, tex = 0, vao = 0;
    int width = 0, height = 0;
    std::vector<uint32_t> rgbaBuffer;
};
static EglState g_egl;

static GLuint makeProg(const char* vsS, const char* fsS) {
    auto c = [](GLenum t, const char* s) { GLuint sh = glCreateShader(t); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh); return sh; };
    GLuint vs = c(GL_VERTEX_SHADER, vsS), fs = c(GL_FRAGMENT_SHADER, fsS), p = glCreateProgram();
    glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p); glDeleteShader(vs); glDeleteShader(fs);
    return p;
}

static bool initEgl(ANativeWindow* win, EglState& e) {
    if (!win) return false;
    e.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(e.display, nullptr, nullptr);
    const EGLint at[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0; eglChooseConfig(e.display, at, &cfg, 1, &n);
    e.surface = eglCreateWindowSurface(e.display, cfg, win, nullptr);
    const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    e.context = eglCreateContext(e.display, cfg, EGL_NO_CONTEXT, ca);
    if (!eglMakeCurrent(e.display, e.surface, e.surface, e.context)) return false;
    eglQuerySurface(e.display, e.surface, EGL_WIDTH, &e.width);
    eglQuerySurface(e.display, e.surface, EGL_HEIGHT, &e.height);
    e.texProg = makeProg("#version 300 es\nlayout(location=0)in vec2 p;layout(location=1)in vec2 u;out vec2 v;void main(){v=u;gl_Position=vec4(p,0,1);}",
                         "#version 300 es\nprecision mediump float;in vec2 v;uniform sampler2D t;out vec4 c;void main(){c=texture(t,v);}");
    e.uiProg  = makeProg("#version 300 es\nlayout(location=0)in vec2 p;void main(){gl_Position=vec4(p,0,1);}",
                         "#version 300 es\nprecision mediump float;uniform vec4 uC;out vec4 c;void main(){c=uC;}");
    glGenVertexArrays(1, &e.vao); glGenTextures(1, &e.tex); glBindTexture(GL_TEXTURE_2D, e.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    e.rgbaBuffer.resize(320 * 240, 0xFF0E131Fu);
    return true;
}

static void destroyEgl(EglState& e) {
    if (e.display != EGL_NO_DISPLAY) {
        eglMakeCurrent(e.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (e.context != EGL_NO_CONTEXT) eglDestroyContext(e.display, e.context);
        if (e.surface != EGL_NO_SURFACE) eglDestroySurface(e.display, e.surface);
        eglTerminate(e.display);
    }
    e.display = EGL_NO_DISPLAY;
}
static void drawCircle(EglState& e, float cx, float cy, float rPx, float r, float g, float b, float a) {
    std::vector<float> v(76, 0.0f);
    v.at(0) = (cx / e.width) * 2.f - 1.f;
    v.at(1) = 1.f - (cy / e.height) * 2.f;
    for (int i = 0; i <= 36; ++i) {
        float ang = i * 6.2831853f / 36.f;
        v.at((i + 1) * 2) = ((cx + std::cos(ang) * rPx) / e.width) * 2.f - 1.f;
        v.at((i + 1) * 2 + 1) = 1.f - ((cy + std::sin(ang) * rPx) / e.height) * 2.f;
    }
    glUseProgram(e.uiProg); glUniform4f(glGetUniformLocation(e.uiProg, "uC"), r, g, b, a);
    GLuint bId = 0; glGenBuffers(1, &bId); glBindBuffer(GL_ARRAY_BUFFER, bId);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(v.size() * sizeof(float)), v.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 38); glDeleteBuffers(1, &bId);
}

static void renderFrame(EglState& e, uint32_t frameIdx) {
    g_miIntr.fetch_or(0x08u);
    if (e.display == EGL_NO_DISPLAY || e.width <= 0 || e.height <= 0) return;
    const uint32_t fbW = 320, fbH = 240;
    uint32_t orig = g_viOrigin.load() & 0x007FFFFFu;
    bool hasPx = false;
    if (orig + fbW * fbH * 2 <= 8 * 1024 * 1024) {
        const uint8_t* s = g_rdram + orig;
        for (uint32_t i = 0; i < fbW * fbH; ++i) {
            uint16_t p = ((uint16_t)s[i * 2] << 8) | s[i * 2 + 1];
            if (p != 0) hasPx = true;
            e.rgbaBuffer[i] = 0xFF000000u | ((((p >> 1) & 31) * 255 / 31) << 16) | ((((p >> 6) & 31) * 255 / 31) << 8) | (((p >> 11) & 31) * 255 / 31);
        }
    }
    if (!hasPx) {
        uint32_t fill = std::min<uint32_t>(240, 20 + g_dmaCount.load() * 12 + ((frameIdx * 4) % 240) / 4);
        for (uint32_t y = 0; y < fbH; ++y)
            for (uint32_t x = 0; x < fbW; ++x)
                e.rgbaBuffer[y * fbW + x] = (y >= 116 && y <= 124 && x >= 40 && x <= 280)
                    ? ((x - 40 < fill) ? (g_cpuFaulted.load() ? 0xFF4040E0u : 0xFF38D470u) : 0xFF283246u) : 0xFF141923u;
    }
    glViewport(0, 0, e.width, e.height); glClearColor(0.04f, 0.05f, 0.08f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    float asp = (float)e.width / e.height, tAsp = 4.f / 3.f;
    float sx = (asp > tAsp) ? (tAsp / asp) : 1.f, sy = (asp > tAsp) ? 1.f : (asp / tAsp);
    glUseProgram(e.texProg); glBindVertexArray(e.vao); glBindTexture(GL_TEXTURE_2D, e.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, fbW, fbH, 0, GL_RGBA, GL_UNSIGNED_BYTE, e.rgbaBuffer.data());
    const float q[] = { -sx,-sy,0,1, sx,-sy,1,1, -sx,sy,0,0, sx,sy,1,0 };
    GLuint vbo = 0; glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo); glBufferData(GL_ARRAY_BUFFER, sizeof(q), q, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glDeleteBuffers(1, &vbo);

    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    float u = std::min((float)e.width, (float)e.height), bx = u * 0.24f, by = e.height - u * 0.24f, r = u * 0.14f;
    drawCircle(e, bx, by, r, 1, 1, 1, 0.18f);
    drawCircle(e, bx + g_pad1.normX.load() * r * 0.65f, by - g_pad1.normY.load() * r * 0.65f, r * 0.45f, 1, 1, 1, 0.48f);
    uint16_t b = g_pad1.buttons.load();
    drawCircle(e, e.width - u * 0.16f, e.height - u * 0.20f, u * 0.085f, 0.2f, 0.55f, 1.f, (b & 0x8000) ? 0.8f : 0.35f);
    drawCircle(e, e.width - u * 0.32f, e.height - u * 0.30f, u * 0.085f, 0.2f, 0.85f, 0.45f, (b & 0x4000) ? 0.8f : 0.35f);
    drawCircle(e, e.width * 0.50f, e.height - u * 0.10f, u * 0.055f, 0.95f, 0.3f, 0.3f, (b & 0x1000) ? 0.8f : 0.35f);
    glDisable(GL_BLEND); eglSwapBuffers(e.display, e.surface);
}

static int32_t handleInput(struct android_app* app, AInputEvent* ev) {
    if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t act = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(ev, 0), y = AMotionEvent_getY(ev, 0);
    int32_t w = ANativeWindow_getWidth(app->window), h = ANativeWindow_getHeight(app->window);
    if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL) {
        g_pad1.buttons = 0; g_pad1.stickX = 0; g_pad1.stickY = 0; g_pad1.normX = 0; g_pad1.normY = 0;
    } else if (w > 0 && h > 0) {
        float u = std::min((float)w, (float)h);
        if (x < w * 0.45f) {
            float dx = std::max(-1.f, std::min(1.f, (x - u * 0.24f) / (u * 0.14f)));
            float dy = std::max(-1.f, std::min(1.f, -(y - (h - u * 0.24f)) / (u * 0.14f)));
            g_pad1.normX = dx; g_pad1.normY = dy; g_pad1.stickX = (int8_t)(dx * 80); g_pad1.stickY = (int8_t)(dy * 80);
        } else {
            g_pad1.buttons = (std::abs(x - w * 0.5f) < u * 0.1f) ? 0x1000 : ((y > h - u * 0.25f) ? 0x8000 : 0x4000);
        }
    }
    return 1;
}

static void handleCmd(struct android_app* app, int32_t cmd) {
    if (cmd == APP_CMD_INIT_WINDOW && app->window) initEgl(app->window, g_egl);
    else if (cmd == APP_CMD_TERM_WINDOW) destroyEgl(g_egl);
}

extern "C" void android_main(struct android_app* state) {
    state->onAppCmd = handleCmd; state->onInputEvent = handleInput;
    if (state && state->activity && state->activity->assetManager) loadRomFromAssets(state->activity->assetManager);
    std::thread(cpuThreadMain).detach();
    uint32_t f = 0;
    while (state && !state->destroyRequested) {
        int ev = 0; struct android_poll_source* src = nullptr;
        while (ALooper_pollOnce(0, nullptr, &ev, (void**)&src) >= 0) { if (src) src->process(state, src); if (state->destroyRequested) break; }
        renderFrame(g_egl, f++); std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    destroyEgl(g_egl);
}



