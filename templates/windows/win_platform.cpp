// Capa de plataforma del puerto de Windows: lo que en Android dan el sistema y la NDK (registro, assets, EGL, AAudio)
// reimplementado con Win32, WGL (OpenGL 3.3 nucleo) y WASAPI, para que el motor (main.cpp, rcp_hle.cpp,
// audio_hle.cpp, menu_overlay.cpp...) se compile sin cambios de logica.
#include <android/log.h>
#include <android/asset_manager.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <aaudio/AAudio.h>

#include <mmdeviceapi.h>
#include <audioclient.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ---- Carpetas ---------------------------------------------------------------------------------
std::string win_exe_dir() {
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path, n);
    const size_t slash = s.find_last_of("\\/");
    return slash == std::string::npos ? "." : s.substr(0, slash);
}

// ---- Registro ---------------------------------------------------------------------------------
namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
bool g_logChecked = false;
}

extern "C" int __android_log_print(int priority, const char* tag, const char* format, ...) {
    char line[2048];
    va_list args;
    va_start(args, format);
    const int n = _vsnprintf(line, sizeof(line) - 2, format, args);
    va_end(args);
    if (n < 0) return 0;
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logChecked) {  // el archivo solo se escribe si se pide: el juego registra muchisimo
        g_logChecked = true;
        const std::string path = win_exe_dir() + "\\n64port.log";
        if (std::getenv("N64_LOG") || GetFileAttributesA((win_exe_dir() + "\\log.txt").c_str()) != INVALID_FILE_ATTRIBUTES)
            g_logFile = std::fopen(path.c_str(), "w");
    }
    line[n] = '\n'; line[n + 1] = 0;
    if (g_logFile) { std::fputs(line, g_logFile); std::fflush(g_logFile); }  // el proceso se puede cerrar a la fuerza: sin perder lineas
    if (IsDebuggerPresent()) OutputDebugStringA(line);
    return n;
}

// ---- Assets: la carpeta assets\ junto al .exe -------------------------------------------------
struct AAssetManager { int unused; };
struct AAsset { std::vector<uint8_t> data; };
struct AAssetDir { std::vector<std::string> names; size_t next = 0; };

AAssetManager g_assetManager{ 0 };
AAssetManager* win_asset_manager() { return &g_assetManager; }

extern "C" AAsset* AAssetManager_open(AAssetManager*, const char* name, int) {
    const std::string path = win_exe_dir() + "\\assets\\" + name;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    auto* asset = new AAsset();
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    asset->data.resize(size > 0 ? (size_t)size : 0);
    if (size > 0 && std::fread(asset->data.data(), 1, (size_t)size, f) != (size_t)size) { std::fclose(f); delete asset; return nullptr; }
    std::fclose(f);
    return asset;
}
extern "C" const void* AAsset_getBuffer(AAsset* asset) { return asset->data.data(); }
extern "C" long AAsset_getLength(AAsset* asset) { return (long)asset->data.size(); }
extern "C" void AAsset_close(AAsset* asset) { delete asset; }

extern "C" AAssetDir* AAssetManager_openDir(AAssetManager*, const char* name) {
    const std::string folder = win_exe_dir() + "\\assets\\" + name;
    WIN32_FIND_DATAA data;
    HANDLE h = FindFirstFileA((folder + "\\*").c_str(), &data);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    auto* dir = new AAssetDir();
    do { if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) dir->names.push_back(data.cFileName); } while (FindNextFileA(h, &data));
    FindClose(h);
    return dir;
}
extern "C" const char* AAssetDir_getNextFileName(AAssetDir* dir) { return dir->next < dir->names.size() ? dir->names[dir->next++].c_str() : nullptr; }
extern "C" void AAssetDir_close(AAssetDir* dir) { delete dir; }

// ---- OpenGL: funciones posteriores a 1.1 ----------------------------------------------------------
extern "C" {
void (APIENTRY* glActiveTexture)(GLenum);
void (APIENTRY* glAttachShader)(GLuint, GLuint);
void (APIENTRY* glBindBuffer)(GLenum, GLuint);
void (APIENTRY* glBindVertexArray)(GLuint);
void (APIENTRY* glBufferData)(GLenum, GLsizeiptr, const void*, GLenum);
void (APIENTRY* glBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void*);
void (APIENTRY* glCompileShader)(GLuint);
GLuint (APIENTRY* glCreateProgram)(void);
GLuint (APIENTRY* glCreateShader)(GLenum);
void (APIENTRY* glDeleteBuffers)(GLsizei, const GLuint*);
void (APIENTRY* glDeleteProgram)(GLuint);
void (APIENTRY* glDeleteShader)(GLuint);
void (APIENTRY* glDeleteVertexArrays)(GLsizei, const GLuint*);
void (APIENTRY* glDisableVertexAttribArray)(GLuint);
void (APIENTRY* glEnableVertexAttribArray)(GLuint);
void (APIENTRY* glGenBuffers)(GLsizei, GLuint*);
void (APIENTRY* glGenVertexArrays)(GLsizei, GLuint*);
void (APIENTRY* glGetProgramiv)(GLuint, GLenum, GLint*);
void (APIENTRY* glGetProgramInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*);
void (APIENTRY* glGetShaderInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*);
void (APIENTRY* glGetShaderiv)(GLuint, GLenum, GLint*);
GLint (APIENTRY* glGetUniformLocation)(GLuint, const GLchar*);
void (APIENTRY* glLinkProgram)(GLuint);
void (APIENTRY* n64_glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*);
void (APIENTRY* glUniform1f)(GLint, GLfloat);
void (APIENTRY* glUniform1i)(GLint, GLint);
void (APIENTRY* glUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
void (APIENTRY* glUniform4fv)(GLint, GLsizei, const GLfloat*);
void (APIENTRY* glUniform4i)(GLint, GLint, GLint, GLint, GLint);
void (APIENTRY* glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*);
void (APIENTRY* glUseProgram)(GLuint);
void (APIENTRY* glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
void (APIENTRY* glGenFramebuffers)(GLsizei, GLuint*);
void (APIENTRY* glDeleteFramebuffers)(GLsizei, const GLuint*);
void (APIENTRY* glBindFramebuffer)(GLenum, GLuint);
void (APIENTRY* glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
void (APIENTRY* glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
GLenum (APIENTRY* glCheckFramebufferStatus)(GLenum);
void (APIENTRY* glGenRenderbuffers)(GLsizei, GLuint*);
void (APIENTRY* glDeleteRenderbuffers)(GLsizei, const GLuint*);
void (APIENTRY* glBindRenderbuffer)(GLenum, GLuint);
void (APIENTRY* glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
void (APIENTRY* glRenderbufferStorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
void (APIENTRY* glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
void (APIENTRY* glProgramParameteri)(GLuint, GLenum, GLint);
void (APIENTRY* glGetProgramBinary)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
void (APIENTRY* glProgramBinary)(GLuint, GLenum, const void*, GLsizei);
}
typedef void (APIENTRY* PFNGLCLEARDEPTHPROC)(double);

extern "C" void n64_glShaderSourceCompat(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    std::string source;
    for (GLsizei i = 0; i < count; ++i) {
        if (lengths && lengths[i] >= 0) source.append(strings[i], (size_t)lengths[i]);
        else source.append(strings[i]);
    }
    const char* es = "#version 300 es";
    const size_t at = source.find(es);
    if (at != std::string::npos) source.replace(at, std::strlen(es), "#version 330 core");
    const char* text = source.c_str();
    n64_glShaderSource(shader, 1, &text, nullptr);
}
extern "C" void n64_glClearDepthf(GLfloat depth) { glClearDepth((double)depth); }

static bool loadGlFunctions() {
    bool ok = true;
    auto load = [&ok](const char* name) -> void* {
        void* p = (void*)wglGetProcAddress(name);
        if (!p || p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1) {
            HMODULE gl = GetModuleHandleA("opengl32.dll");
            p = gl ? (void*)GetProcAddress(gl, name) : nullptr;
        }
        if (!p) { ok = false; __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", "OpenGL: falta %s", name); }
        return p;
    };
#define LOADGL(fn) fn = reinterpret_cast<decltype(fn)>(load(#fn))
    LOADGL(glActiveTexture); LOADGL(glAttachShader); LOADGL(glBindBuffer); LOADGL(glBindVertexArray); LOADGL(glBufferData);
    LOADGL(glBufferSubData); LOADGL(glCompileShader); LOADGL(glCreateProgram); LOADGL(glCreateShader); LOADGL(glDeleteBuffers);
    LOADGL(glDeleteProgram); LOADGL(glDeleteShader); LOADGL(glDeleteVertexArrays); LOADGL(glDisableVertexAttribArray);
    LOADGL(glEnableVertexAttribArray); LOADGL(glGenBuffers); LOADGL(glGenVertexArrays); LOADGL(glGetProgramiv);
    LOADGL(glGetProgramInfoLog); LOADGL(glGetShaderInfoLog); LOADGL(glGetShaderiv); LOADGL(glGetUniformLocation);
    LOADGL(glLinkProgram); LOADGL(glUniform1f); LOADGL(glUniform1i); LOADGL(glUniform4f); LOADGL(glUniform4fv);
    LOADGL(glUniform4i); LOADGL(glUniformMatrix4fv); LOADGL(glUseProgram); LOADGL(glVertexAttribPointer);
    LOADGL(glGenFramebuffers); LOADGL(glDeleteFramebuffers); LOADGL(glBindFramebuffer);
    LOADGL(glFramebufferTexture2D); LOADGL(glFramebufferRenderbuffer); LOADGL(glCheckFramebufferStatus);
    LOADGL(glGenRenderbuffers); LOADGL(glDeleteRenderbuffers); LOADGL(glBindRenderbuffer);
    LOADGL(glRenderbufferStorage); LOADGL(glRenderbufferStorageMultisample); LOADGL(glBlitFramebuffer);
    glProgramParameteri = reinterpret_cast<decltype(glProgramParameteri)>(wglGetProcAddress("glProgramParameteri"));
    glGetProgramBinary = reinterpret_cast<decltype(glGetProgramBinary)>(wglGetProcAddress("glGetProgramBinary"));
    glProgramBinary = reinterpret_cast<decltype(glProgramBinary)>(wglGetProcAddress("glProgramBinary"));
#undef LOADGL
    n64_glShaderSource = reinterpret_cast<decltype(n64_glShaderSource)>(load("glShaderSource"));
    return ok;
}

// ---- EGL sobre WGL ------------------------------------------------------------------------------
namespace {
struct WinSurface { ANativeWindow* window; HDC dc; };
struct WinContext { HGLRC rc; };
HDC g_lastDc = nullptr;
EGLint g_eglError = EGL_SUCCESS;
bool g_glLoaded = false;

typedef HGLRC (WINAPI* PFNWGLCREATECONTEXTATTRIBSARB)(HDC, HGLRC, const int*);
typedef BOOL (WINAPI* PFNWGLSWAPINTERVALEXT)(int);
}

extern "C" {
EGLDisplay eglGetDisplay(EGLNativeDisplayType) { static int display; return &display; }
EGLBoolean eglInitialize(EGLDisplay, EGLint* major, EGLint* minor) { if (major) *major = 1; if (minor) *minor = 4; return EGL_TRUE; }
EGLBoolean eglTerminate(EGLDisplay) { return EGL_TRUE; }
EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig* configs, EGLint, EGLint* count) {
    static int config;
    if (configs) *configs = &config;
    if (count) *count = 1;
    return EGL_TRUE;
}

EGLSurface eglCreateWindowSurface(EGLDisplay, EGLConfig, EGLNativeWindowType window, const EGLint*) {
    if (!window || !window->hwnd) { g_eglError = 0x300B; return EGL_NO_SURFACE; }
    HDC dc = GetDC(window->hwnd);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24; pfd.cStencilBits = 8; pfd.iLayerType = PFD_MAIN_PLANE;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) {
        __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", "WGL: formato de pixel no disponible (%lu)", GetLastError());
        ReleaseDC(window->hwnd, dc);
        g_eglError = 0x3009;
        return EGL_NO_SURFACE;
    }
    g_lastDc = dc;
    return new WinSurface{ window, dc };
}

EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint*) {
    if (!g_lastDc) { g_eglError = 0x3009; return EGL_NO_CONTEXT; }
    // Un contexto antiguo sirve para pedir al controlador el de 3.3 nucleo
    HGLRC legacy = wglCreateContext(g_lastDc);
    if (!legacy || !wglMakeCurrent(g_lastDc, legacy)) { g_eglError = 0x3009; return EGL_NO_CONTEXT; }
    auto create = reinterpret_cast<PFNWGLCREATECONTEXTATTRIBSARB>(wglGetProcAddress("wglCreateContextAttribsARB"));
    HGLRC rc = nullptr;
    if (create) {
        const int attribs[] = { 0x2091, 3, 0x2092, 3, 0x9126, 0x00000001, 0 };  // 3.3, perfil nucleo
        rc = create(g_lastDc, nullptr, attribs);
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(legacy);
    if (!rc) {
        __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", "WGL: el controlador no ofrece OpenGL 3.3 nucleo");
        g_eglError = 0x3009;
        return EGL_NO_CONTEXT;
    }
    return new WinContext{ rc };
}

EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface draw, EGLSurface, EGLContext context) {
    if (!draw || !context) return wglMakeCurrent(nullptr, nullptr) ? EGL_TRUE : EGL_FALSE;
    auto* surface = static_cast<WinSurface*>(draw);
    if (!wglMakeCurrent(surface->dc, static_cast<WinContext*>(context)->rc)) { g_eglError = 0x3002; return EGL_FALSE; }
    if (!g_glLoaded) {
        g_glLoaded = true;
        if (!loadGlFunctions()) return EGL_FALSE;
        if (auto vsync = reinterpret_cast<PFNWGLSWAPINTERVALEXT>(wglGetProcAddress("wglSwapIntervalEXT"))) vsync(1);
        __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "OpenGL: %s | %s", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER));
    }
    return EGL_TRUE;
}

EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface surface) {
    auto* s = static_cast<WinSurface*>(surface);
    if (!s) return EGL_FALSE;
    if (g_lastDc == s->dc) g_lastDc = nullptr;
    ReleaseDC(s->window->hwnd, s->dc);
    delete s;
    return EGL_TRUE;
}
EGLBoolean eglDestroyContext(EGLDisplay, EGLContext context) {
    auto* c = static_cast<WinContext*>(context);
    if (!c) return EGL_FALSE;
    wglDeleteContext(c->rc);
    delete c;
    return EGL_TRUE;
}
EGLBoolean eglQuerySurface(EGLDisplay, EGLSurface surface, EGLint attribute, EGLint* value) {
    auto* s = static_cast<WinSurface*>(surface);
    RECT r{};
    if (!s || !GetClientRect(s->window->hwnd, &r)) return EGL_FALSE;
    if (attribute == EGL_WIDTH) *value = r.right - r.left;
    else if (attribute == EGL_HEIGHT) *value = r.bottom - r.top;
    else return EGL_FALSE;
    return EGL_TRUE;
}
EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface surface) { return SwapBuffers(static_cast<WinSurface*>(surface)->dc) ? EGL_TRUE : EGL_FALSE; }
EGLint eglGetError(void) { const EGLint e = g_eglError; g_eglError = EGL_SUCCESS; return e; }
EGLBoolean eglReleaseThread(void) { return EGL_TRUE; }
}  // extern "C"

// ---- AAudio sobre WASAPI --------------------------------------------------------------------------
struct AAudioStreamBuilder {
    int32_t rate = 48000, channels = 2;
    AAudioStream_dataCallback data = nullptr; void* dataUser = nullptr;
};
struct AAudioStream {
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    HANDLE event = nullptr, quit = nullptr;
    std::thread thread;
    AAudioStreamBuilder cfg;
    UINT32 bufferFrames = 0;
    std::atomic<bool> running{ false };
};

extern "C" {
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder** builder) { *builder = new AAudioStreamBuilder(); return AAUDIO_OK; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder*, aaudio_format_t) {}
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder* b, int32_t channels) { b->channels = channels; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder* b, int32_t rate) { b->rate = rate; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder*, aaudio_performance_mode_t) {}
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder* b, AAudioStream_dataCallback cb, void* user) { b->data = cb; b->dataUser = user; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder*, AAudioStream_errorCallback, void*) {}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder* b) { delete b; return AAUDIO_OK; }

static void audioThread(AAudioStream* s) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const HANDLE handles[2] = { s->event, s->quit };
    while (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) {
        if (!s->running.load()) continue;
        UINT32 padding = 0;
        if (FAILED(s->client->GetCurrentPadding(&padding))) continue;
        const UINT32 frames = s->bufferFrames > padding ? s->bufferFrames - padding : 0;
        if (!frames) continue;
        BYTE* buffer = nullptr;
        if (FAILED(s->render->GetBuffer(frames, &buffer))) continue;
        s->cfg.data(s, s->cfg.dataUser, buffer, (int32_t)frames);
        s->render->ReleaseBuffer(frames, 0);
    }
    CoUninitialize();
}

aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder* b, AAudioStream** out) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    auto* s = new AAudioStream();
    s->cfg = *b;
    aaudio_result_t result = AAUDIO_ERROR_UNAVAILABLE;
    do {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&enumerator))) break;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) break;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&s->client))) break;
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM; format.nChannels = 2; format.nSamplesPerSec = (DWORD)b->rate; format.wBitsPerSample = 16;
        format.nBlockAlign = 4; format.nAvgBytesPerSec = format.nSamplesPerSec * 4;
        // El sistema convierte la frecuencia del juego (p. ej. 32006 Hz) a la de la tarjeta
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (FAILED(s->client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 750000, 0, &format, nullptr))) break;
        s->event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        s->quit = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        if (FAILED(s->client->SetEventHandle(s->event))) break;
        if (FAILED(s->client->GetBufferSize(&s->bufferFrames))) break;
        if (FAILED(s->client->GetService(__uuidof(IAudioRenderClient), (void**)&s->render))) break;
        s->thread = std::thread(audioThread, s);
        result = AAUDIO_OK;
    } while (false);
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    if (result != AAUDIO_OK) {
        if (s->render) s->render->Release();
        if (s->client) s->client->Release();
        if (s->event) CloseHandle(s->event);
        if (s->quit) CloseHandle(s->quit);
        delete s;
        return result;
    }
    *out = s;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestStart(AAudioStream* s) {
    s->running = true;
    SetEvent(s->event);  // rellena el buffer antes de arrancar
    return SUCCEEDED(s->client->Start()) ? AAUDIO_OK : AAUDIO_ERROR_UNAVAILABLE;
}
aaudio_result_t AAudioStream_requestPause(AAudioStream* s) { s->running = false; s->client->Stop(); return AAUDIO_OK; }
aaudio_result_t AAudioStream_requestStop(AAudioStream* s) { s->running = false; s->client->Stop(); return AAUDIO_OK; }
aaudio_result_t AAudioStream_close(AAudioStream* s) {
    s->running = false;
    SetEvent(s->quit);
    if (s->thread.joinable()) s->thread.join();
    s->client->Stop();
    s->render->Release(); s->client->Release();
    CloseHandle(s->event); CloseHandle(s->quit);
    delete s;
    return AAUDIO_OK;
}
int32_t AAudioStream_getSampleRate(AAudioStream* s) { return s->cfg.rate; }
const char* AAudio_convertResultToText(aaudio_result_t r) { return r == AAUDIO_OK ? "AAUDIO_OK" : "WASAPI no disponible"; }
}  // extern "C"
