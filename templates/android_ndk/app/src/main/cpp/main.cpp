#include "rcp_hle.h"
#include "audio_hle.h"
#include "n64_boot.h"
#include "menu_overlay.h"
#include "pak_table.h"
#ifdef N64_QUEST
#include "quest.h"  // destino Meta Quest (templates/quest_openxr)
#endif
#include "savestate.h"
#include "guest_sched.h"
#include "gameshark.h"
#include <dirent.h>
#include "mips_interp.h"
#include "rsp_lle.h"
#include <sys/stat.h>
#include <ctime>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <android/log.h>
#include <android/asset_manager.h>
#include <android/native_activity.h>
#include <android/input.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
static std::atomic<uint32_t> g_lastThread5Fn{ 0 };
static bool g_noControllerPak = false;  // cartuchos que no admiten Controller Pak (se presenta solo el Rumble Pak)
static bool g_rumbleOnly = false;       // segun la lista solo admite Rumble Pak: con el puesto no hay Controller Pak
static bool g_isSm64 = false;  // activa los apanios propios de Super Mario 64

static thread_local uint32_t tl_threadId = 0;
#include <csignal>
#include <csetjmp>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <chrono>
static auto g_bootTime = std::chrono::steady_clock::now();
static std::atomic<uint32_t> g_miIntr{ 0 };
static std::atomic<uint32_t> g_spImemWord{ 0 };  // primera palabra de IMEM, la unica que algun juego lee
static std::atomic<uint32_t> g_miMask{ 0 };
static std::atomic<uint32_t> g_spTasks{ 0 };

static uint32_t getN64TickCount() {
    auto now = std::chrono::steady_clock::now();
    uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_bootTime).count();
    return (uint32_t)(ns / 21ULL); // ~46.875 MHz (mitad de reloj CPU 93.75 MHz)
}
#include <thread>
#include <cctype>
#include <vector>
#include <algorithm>
#include <array>
#include "recomp.h"

#ifdef N64_WINDOWS
#define N64_RENAME(from, to) (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1)
#else
#define N64_RENAME(from, to) std::rename(from, to)
#endif
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", __VA_ARGS__)

alignas(4096) static uint8_t g_rdram[16 * 1024 * 1024];
extern "C" uint8_t* n64_rdram_base = g_rdram;  // func_table.c distingue overlays por su codigo en RDRAM
static int32_t g_sec_addr_buf = 0; static int32_t* g_section_addresses = &g_sec_addr_buf;

// Lo define func_table.c: direccion de las funciones menos la de su codigo en RAM (juegos de Acclaim enlazados en 0x00200000 + RAM)
extern "C" const uint32_t n64_vram_shift;
// func_table.c: 0 = FR=0; 1 = juego compilado con FR=1; 2 = ademas el juego activa FR solo en el hilo que lo usa
extern "C" const uint8_t n64_fpu_fr1;
// FR=0: $f(n) impar = mitad alta de $f(n-1). FR=1: cada uno es un registro propio
static void setFloatMode(recomp_context& c, bool fr1) {
    c.mips3_float_mode = fr1;
    c.f_odd = fr1 ? &c.f1.u32l : &c.f0.u32h;
}
static void initCpuModes(recomp_context& c) {
    const bool fr1 = n64_fpu_fr1 == 1u;
    setFloatMode(c, fr1);
    c.status_reg = fr1 ? 0x0400FF01u : 0x0000FF01u;  // SR de un hilo de libultra: interrupciones habilitadas (algunos juegos lo comprueban)
}
extern "C" void n64_set_guest_context(recomp_context* ctx);
static void detectTlbDemand();
static uint32_t g_entryPoint = 0x80000400u;
static uint32_t g_entryGp = 0;  // $gp que fija entry.s (se salta: el recompilador entra directo en bootproc)
static bool g_entryViaInterp = false;  // el arranque es un trozo de codigo del cartucho sin funcion recompilada: lo ejecuta el interprete
struct BootCall { uint32_t target; uint32_t a0, a1, a2, a3; };
static std::vector<BootCall> g_bootCalls;
static std::vector<uint32_t> g_threadEntries;

static std::atomic<bool> g_cpuRunning{ false };
static std::atomic<bool> g_cpuFaulted{ false };
static std::atomic<uint32_t> g_viOrigin{ 0x00100000u };
static std::atomic<uint32_t> g_viWidth{ 320u };
// Formato (bits 0-1 de VI_STATUS: 2 = 16 bits, 3 = 32), ventana visible y escalas: para el cuadro de la CPU
static std::atomic<uint32_t> g_viStatus{ 2u }, g_viHStart{ 0x006C02ECu }, g_viVStart{ 0x002501FFu };
static std::atomic<uint32_t> g_viXScale{ 0x200u }, g_viYScale{ 0x400u };
static std::atomic<uint32_t> g_viRawWidth{ 320u };  // incluye los anchos dobles de los modos entrelazados
// Lineas del framebuffer que saca el VI: con 640 de ancho y solo ~237 la pantalla es 640x240, no 640x480
static void updateViHeight() {
    const uint32_t v = g_viVStart.load(), scale = g_viYScale.load() & 0xFFFu;
    const uint32_t start = (v >> 16) & 0x3FFu, end = v & 0x3FFu;
    const uint32_t lines = end > start ? ((end - start) / 2u * scale) >> 10 : 0u;
    rcp_hle_set_vi_half_height(g_viRawWidth.load() == 640u && lines > 0u && lines <= 300u);
    if (lines > 0u) rcp_hle_set_vi_rows(lines, scale);
}
// Columnas del framebuffer que saca el VI. Con la imagen en negro (H_VIDEO a 0) vale la ultima
static void updateViColumns() {
    const uint32_t h = g_viHStart.load(), scale = g_viXScale.load() & 0xFFFu;
    const uint32_t start = (h >> 16) & 0x3FFu, end = h & 0x3FFu;
    if (end > start && scale) rcp_hle_set_vi_columns(((end - start) * scale) >> 10, scale);
}
static std::atomic<uint32_t> g_dmaCount{ 0 };
static std::atomic<uint32_t> g_mmioOps{ 0 };
static std::atomic<uint32_t> g_lastMmioRead{ 0 };
static std::atomic<uint32_t> g_lastMmioWrite{ 0 };
extern "C" std::atomic<uint32_t> g_lastFuncCall{ 0 };
// Segundo plano (app oculta o sin foco): ningun hilo hace trabajo hasta que vuelve
static std::atomic<bool> g_background{ false };
static std::mutex g_backgroundMutex;
static std::condition_variable g_backgroundCv;
static void waitWhileBackground() {
    std::unique_lock<std::mutex> lk(g_backgroundMutex);
    g_backgroundCv.wait(lk, [] { return !g_background.load(); });
}
// Dentro de los bucles de espera sin llamadas (los anade el exportador): relevo como en n64_trace_func
extern "C" void n64_spin_yield(void) {
    if (__builtin_expect(g_background.load(std::memory_order_relaxed), 0)) waitWhileBackground();
    if (__builtin_expect(gsched::g_preempt.load(std::memory_order_relaxed), 0)) gsched::preemptPoint();
    gsched::parkIfRetired();
}
extern "C" void n64_spin_yield_slow(void) {  // bucles de espera que ademas escriben (limitador de cuadros de Madden 99): una de cada 256 vueltas
    static thread_local uint32_t t_spins = 0;
    if ((++t_spins & 255u) == 0u) n64_spin_yield();
}

#ifdef N64_WINDOWS
// Depuracion en Windows: las ultimas funciones recompiladas de cada hilo, para ver quien hace accesos fuera de la memoria
static thread_local uint32_t tl_recentFn[8];
static thread_local uint32_t tl_recentPos = 0;
#define N64_NOTE_FUNC(v) (tl_recentFn[tl_recentPos++ & 7u] = (v))
static void noteWildAccess(const char* what, uint32_t paddr) {
    static std::atomic<uint32_t> s_count{ 0 };
    const uint32_t c = ++s_count;
    if (c != 200000u && c != 20000000u && c != 400000000u) return;
    LOGI("ACCESO FUERA DE MEMORIA #%u (%s 0x%08X); ultimas funciones: %08X %08X %08X %08X %08X %08X %08X %08X", c, what, paddr,
         tl_recentFn[(tl_recentPos - 1) & 7u], tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u],
         tl_recentFn[(tl_recentPos - 5) & 7u], tl_recentFn[(tl_recentPos - 6) & 7u], tl_recentFn[(tl_recentPos - 7) & 7u], tl_recentFn[(tl_recentPos - 8) & 7u]);
}
// Un hilo que da vueltas leyendo o escribiendo hardware / cartucho sin parar: aviso con las ultimas funciones recompiladas
static void noteHotMmio(uint32_t paddr) {
    static std::atomic<uint32_t> s_hot{ 0 };
    const uint32_t c = ++s_hot;
    if (c != 30000000u && c != 300000000u) return;
    LOGI("MMIO CALIENTE #%u (0x%08X); ultimas funciones: %08X %08X %08X %08X %08X %08X %08X %08X", c, paddr,
         tl_recentFn[(tl_recentPos - 1) & 7u], tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u],
         tl_recentFn[(tl_recentPos - 5) & 7u], tl_recentFn[(tl_recentPos - 6) & 7u], tl_recentFn[(tl_recentPos - 7) & 7u], tl_recentFn[(tl_recentPos - 8) & 7u]);
}
// Direcciones fisicas donde no hay nada: ni RDRAM (8 MiB), ni registros del RCP, ni cartucho, ni PIF
static inline bool isUnmappedPhysical(uint32_t p) {
    return (p >= 0x00800000u && p < 0x04000000u) || (p >= 0x04900000u && p < 0x08000000u) || (p >= 0x08100000u && p < 0x10000000u) ||
           (p >= 0x1FC00800u);
}
#else
#define N64_NOTE_FUNC(v) ((void)0)
#endif
extern "C" void n64_trace_func(uint32_t vram) {  // se llama en cada funcion recompilada: sin barreras de memoria
    N64_NOTE_FUNC(vram);
    // Detiene tambien a los hilos del juego que dan vueltas sin esperar ningun mensaje
    if (__builtin_expect(g_background.load(std::memory_order_relaxed), 0)) waitWhileBackground();
    if (__builtin_expect(gsched::g_preempt.load(std::memory_order_relaxed), 0)) gsched::preemptPoint();
    g_lastFuncCall.store(vram, std::memory_order_relaxed); if (tl_threadId == 5) g_lastThread5Fn.store(vram, std::memory_order_relaxed);
}

struct PadState {
    std::atomic<uint16_t> buttons{ 0 };
    std::atomic<int8_t> stickX{ 0 };
    std::atomic<int8_t> stickY{ 0 };
    std::atomic<float> normX{ 0.0f };
    std::atomic<float> normY{ 0.0f };
    std::atomic<uint16_t> latched{ 0 };  // pulsaciones aun no leidas por el juego (toques mas cortos que un cuadro)
};
static PadState g_pad1;     // controles tactiles
static PadState g_gamepad;  // mando fisico (Bluetooth / USB)
static PadState g_xrPad;    // mandos Quest Touch (solo el destino Meta Quest los escribe)

// Lo que lee el juego en el puerto 1: botones de ambos mandos y el stick que este mas inclinado
static void readController(uint16_t& buttons, int8_t& x, int8_t& y) {
    buttons = (uint16_t)(g_pad1.buttons.load() | g_pad1.latched.exchange(0) | g_gamepad.buttons.load() | g_gamepad.latched.exchange(0) |
                         g_xrPad.buttons.load() | g_xrPad.latched.exchange(0));
    x = g_pad1.stickX.load(); y = g_pad1.stickY.load();
    for (const PadState* other : { &g_gamepad, &g_xrPad }) {
        const int gx = other->stickX.load(), gy = other->stickY.load();
        if (gx * gx + gy * gy > x * x + y * y) { x = (int8_t)gx; y = (int8_t)gy; }
    }
}

#ifdef N64_WINDOWS
// Equivalente de SIGSEGV + siglongjmp: un acceso no mapeado del codigo recompilado termina solo el hilo del juego
// (g_cpuFaulted) y el resto del proceso sigue, en vez de cerrarse
static thread_local jmp_buf t_jmpBuf;
static thread_local volatile int t_inCpu = 0;
static LONG CALLBACK vectoredFaultHandler(PEXCEPTION_POINTERS info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (!t_inCpu || (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_INT_DIVIDE_BY_ZERO))
        return EXCEPTION_CONTINUE_SEARCH;
    t_inCpu = 0;
    longjmp(t_jmpBuf, 1);
}
#define N64_SIGSETJMP() setjmp(t_jmpBuf)
static void installFaultHandlers() {
    static std::once_flag once;
    std::call_once(once, [] { AddVectoredExceptionHandler(1, vectoredFaultHandler); });
}
#else
static thread_local sigjmp_buf t_jmpBuf;
static thread_local volatile sig_atomic_t t_inCpu = 0;

static void cpuFaultHandler(int sig) {
    if (t_inCpu) siglongjmp(t_jmpBuf, sig);
    _exit(1);
}
#define N64_SIGSETJMP() sigsetjmp(t_jmpBuf, 1)
static void installFaultHandlers() {
    struct sigaction sa{};
    sa.sa_handler = cpuFaultHandler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
}
#endif

// Contexto de arranque (el codigo que corre antes del primer hilo del juego): se abandona con el mismo salto que un
// fallo, pero sin contarlo como tal
static thread_local bool t_bootContext = false, t_bootLeft = false;
static void leaveBootContext() {
    t_bootLeft = true;
    t_inCpu = 0;
#ifdef N64_WINDOWS
    longjmp(t_jmpBuf, 1);
#else
    siglongjmp(t_jmpBuf, 1);
#endif
}

#include <map>
#include <mutex>
struct OsThreadInfo { uint32_t id; uint32_t entry; uint32_t arg; uint32_t sp; bool started; uint32_t gp = 0; };
// $gp de quien llama a osCreateThread (lo escribe el gancho): el hilo nuevo lo hereda, como si libultra lo conservara
extern "C" uint32_t n64_creator_gp = 0;
static std::mutex g_osThreadMutex;
static std::map<uint32_t, OsThreadInfo> g_osThreads;

static void adoptScheduledThread(uint32_t key);  // con el planificador activo (definidas mas abajo)
static void leaveScheduledThread();

static void runOsThreadEntry(uint32_t key, uint32_t id, uint32_t entry, uint32_t arg, uint32_t sp) {
    installFaultHandlers();

    recomp_context tctx{};
    tctx.r4 = (int32_t)arg;
    {   // Codigo compilado con $gp (Starshot: malloc lee un indicador con lb 1872($gp)): el hilo nuevo empieza con el $gp global
        std::lock_guard<std::mutex> lk(g_osThreadMutex);
        auto it = g_osThreads.find(key);
        if (it != g_osThreads.end() && it->second.gp >= 0x80000000u) tctx.r28 = (int64_t)(int32_t)it->second.gp;
    }
    // Como libultra (context.sp = sp - 16): la funcion de entrada guarda su argumento por encima de su marco, y sin
    // ese hueco pisaba lo que hubiera tras la pila (Cruis'n World: el tipo de los avisos de retrazo de su planificador)
    // La pila puede estar en memoria que la TLB mapea bajo 0x80000000 (Indiana Jones: 0x40050000): se conserva la direccion virtual
    const bool tlbStack = sp >= 0x00000410u && (sp < 0x80000000u || sp >= 0xC0000000u) && g_n64TlbUsed != 0 && n64_tlb_lookup(sp - 16u) < 0x00800000u;
    tctx.r29 = ((sp >= 0x80000410u && sp < 0x80800000u) || tlbStack) ? (int64_t)(int32_t)(sp - 16u) : 0xFFFFFFFF807EF000ULL;
    initCpuModes(tctx);

    tl_threadId = id; LOGI("OSThread id=%u INICIANDO entry=0x%08X sp=0x%08X", id, entry, sp); if (id == 5) { std::thread([](){ std::this_thread::sleep_for(std::chrono::seconds(2)); for(int i=0;i<5;++i){ std::this_thread::sleep_for(std::chrono::seconds(2)); LOGI("THREAD 5 CHECK #%d: t5Fn=0x%08X lastFn=0x%08X dma=%u sp=%u draws=%u", i+1, g_lastThread5Fn.load(), g_lastFuncCall.load(), g_dmaCount.load(), g_spTasks.load(), rcp_hle_get_draw_calls()); } }).detach(); }
    savestate::threadBegin(key, &tctx);
    n64_set_guest_context(&tctx);
    adoptScheduledThread(key);
    if (N64_SIGSETJMP() == 0) {
        t_inCpu = 1;
        // El hilo puede empezar en codigo cargado en ejecucion (Resident Evil 2): entonces lo ejecuta el interprete
        LOOKUP_FUNC(entry)(g_rdram, &tctx);
        t_inCpu = 0;
        // Al volver de su entrada el hilo se destruye a si mismo y su OSThread queda en OS_STATE_RUNNING, como en la
        // consola: NFL Blitz 2001 solo da por terminados sus procesos cuando lo ve asi
        if (gsched::active()) n64_mem_write16(g_rdram, (0x80000000u | key) + 0x10u, 4u);
    } else {
        t_inCpu = 0;
        LOGE("OSThread id=%u detenido por senal en lastFn=0x%08X", id, g_lastFuncCall.load());
    }
    savestate::threadEnd();
    leaveScheduledThread();
    LOGI("OSThread id=%u finalizo", id);
}

// Direcciones donde puede haber codigo: KSEG0 o las zonas que GoldenEye y Perfect Dark mapean con la TLB
static bool isCodeAddress(uint32_t a) {
    return (a >= 0x80000450u && a < 0x80800000u) || (a >= 0x70000450u && a < 0x70800000u) || (a >= 0x7F000000u && a < 0x7F800000u) ||
           (n64_vram_shift && a >= 0x450u && a < 0x00800000u);
}

static std::mutex g_mqMutex;  // colas de mensajes y planificador

// Colas e hilos del juego en memoria que la TLB mapea bajo 0x80000000 (Indiana Jones: pila e hilos en 0x40050000): se trabaja
// con la direccion de KSEG0 equivalente para las comprobaciones de rango
static inline bool tlbSegment(uint32_t a) { return a < 0x80000000u || a >= 0xC0000000u; }  // lo que pasa por la TLB
static inline uint32_t tlbRam(uint32_t a) {
    // NULL no se traduce aunque el juego mapee la direccion 0 (Bomberman 64): en las funciones de hilos es "este hilo"
    if (a != 0u && tlbSegment(a) && g_n64TlbUsed != 0) { const uint32_t m = n64_tlb_lookup(a); if (m < 0x00800000u) return 0x80000000u | m; }
    return a;
}

extern "C" void n64_on_os_create_thread(uint8_t* rdram, uint32_t tAddr, uint32_t id, uint32_t entry, uint32_t arg, uint32_t sp) {
    (void)rdram;
    // Juegos enlazados en una direccion virtual que la TLB mapea sobre la RAM (Conker: 0x10001050 -> 0x80001050): el
    // hilo arranca en la direccion de KSEG0 que corresponde, que es donde esta el codigo
    // virtual 0x002xxxxx (codigo enlazado con TLB, Acclaim): se conserva; la tabla la resuelve y el interprete la lee por la TLB
    if (!n64_vram_shift && tlbSegment(entry) && g_n64TlbUsed != 0) {
        const uint32_t mapped = n64_tlb_lookup(entry);
        // Solo si los `jal` del codigo siguen valiendo en KSEG0 (mismos 28 bits bajos). Con 0x00100000 -> RAM 0 se
        // conserva la direccion virtual: desde KSEG0 sus llamadas caerian 1 MiB mas arriba
        if (mapped < 0x00800000u && ((mapped ^ entry) & 0x0FFFFFFFu) == 0 && (entry & 0xF0000000u) != 0x10000000u) entry = 0x80000000u | mapped;
    }
    // Con paginacion propia la pagina de la entrada puede no estar aun: la trae el refill del juego al ejecutarla
    const bool paged = n64_tlb_demand != 0 && (entry & 3u) == 0 && ((entry >= 0x1000u && entry < 0x80000000u) || entry >= 0xC0000000u);
    // Tambien en KSEG2 (Gauntlet Legends enlaza el juego entero en 0xE0000000 -> RAM 0)
    const bool tlbCode = paged || (tlbSegment(entry) && g_n64TlbUsed != 0 && n64_tlb_lookup(entry) < 0x00800000u);
    if (!tlbCode && !isCodeAddress(entry)) { LOGI("osCreateThread ignorado: entry=0x%08X (TLB %u paginas)", entry, g_n64TlbUsed); return; }
    {
        std::lock_guard<std::mutex> lk(g_osThreadMutex);
        auto& slot = g_osThreads[tAddr & 0x007FFFFFu];
        if (slot.started && slot.entry == entry) return;
        slot = { id, entry, arg, sp, !gsched::active(), n64_creator_gp };
    }
    if (gsched::active()) {  // corre cuando el juego llame a osStartThread
        // Crear de nuevo sobre la misma estructura deja atras al hilo anterior: sin esto osStartThread reanudaria
        // aquel en vez de arrancar la entrada nueva (Resident Evil 2 reutiliza la estructura para sus overlays)
        const uint32_t key = tAddr & 0x007FFFFFu;
        std::unique_lock<std::mutex> lk(g_mqMutex);
        if (key != gsched::currentKey()) gsched::destroy(lk, key);
        LOGI("osCreateThread -> id=%u entry=0x%08X sp=0x%08X", id, entry, sp);
        return;
    }
    LOGI("osCreateThread -> LANZANDO id=%u entry=0x%08X sp=0x%08X", id, entry, sp);
    const uint32_t key = tAddr & 0x007FFFFFu;
    std::thread([key, id, entry, arg, sp]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        runOsThreadEntry(key, id, entry, arg, sp);
    }).detach();
}

#include <set>
static std::set<uint32_t> g_blockingQueues;   // solo para registrar cada cola una vez
static std::set<uint32_t> g_silentQueues;  // colas de osSetEventMesg para eventos que no se generan (sin pulsos)
static std::multiset<uint32_t> g_waitingQueues; // colas con un hilo bloqueado ahora mismo

// ---- Perfilado ligero: una linea PERF cada 5 s ----
#include <map>
#include <mutex>
static uint64_t perfNowNs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
struct WaitPerf { uint32_t waits = 0, pending = 0; uint64_t ns = 0; };
static std::map<uint64_t, WaitPerf> g_waitPerf;  // (hilo << 32) | cola; protegido por g_mqMutex
struct RenderPerf { uint64_t blitNs = 0, rcpNs = 0, hudNs = 0, swapNs = 0, idleNs = 0; uint32_t frames = 0; };
static RenderPerf g_renderPerf;  // solo el hilo de render

// ---- VBlank a 60 Hz y entrega de eventos ----
#include <condition_variable>
static std::condition_variable g_mqCv;  // se avisa al encolar un mensaje y en cada VBlank
static void adoptScheduledThread(uint32_t key) {
    if (!gsched::active()) return;
    std::unique_lock<std::mutex> lk(g_mqMutex);
    gsched::adopt(key, lk);
}
static void leaveScheduledThread() {
    if (!gsched::active()) return;
    std::lock_guard<std::mutex> lk(g_mqMutex);
    gsched::exit();
}
static uint32_t g_vblankTick = 0;       // protegido por g_mqMutex
static uint32_t g_siDmaTick = 0;        // retrazo del ultimo acceso directo al SI (protegido por g_mqMutex)
static thread_local bool t_siUser = false;  // este hilo hace accesos al SI por si mismo
static thread_local bool t_siPending = false;  // este hilo inicio un acceso al SI y aun no ha recogido su aviso
static thread_local uint32_t t_siCount = 0;    // esperas del SI en el retrazo actual sin haberse quedado bloqueado
// Una cola atendida por pulsos periodicos guarda, como en la consola, el evento que llego mientras nadie
// esperaba: la siguiente espera lo recibe sin aguardar otro VBlank. Protegido por g_mqMutex.
struct QueueHistory { uint32_t tick = 0; bool periodic = false, pulsed = false; uint64_t sentNs = 0; };  // sentNs: ultimo mensaje real
static std::map<uint32_t, QueueHistory> g_queueHistory;
static std::atomic<bool> g_padDirty{ true };  // el mando cambio: redibujar sin esperar un cuadro del juego
// Pausa (menu abierto): no hay VBlank ni eventos y los hilos del juego quedan esperando mensajes
static std::atomic<bool> g_emuPaused{ false };
static std::atomic<int> g_stepVblanks{ 0 };   // VBlanks a entregar en pausa (para alcanzar un punto guardable)
// Tras una pausa los temporizadores no deben creer que las colas llevan mucho sin recibir. Requiere g_mqMutex
static void refreshQueueClockLocked() {
    const uint64_t now = perfNowNs();
    for (auto& entry : g_queueHistory) if (entry.second.sentNs) entry.second.sentNs = now;
}

static std::vector<uint8_t> g_romCopy;

// Super Mario 64 (US): la .data del segmento del motor se repone leyendola de la ROM del usuario (0x3E4 bytes desde
// 0x108624). Si la palabra de control no esta ahi es otra version del juego y no se toca nada
static void restoreSm64EngineData(uint8_t* rdram) {
    if (g_romCopy.size() < 0x108624u + 0x3E4u) return;
    auto word = [](size_t at) {
        const uint8_t* p = g_romCopy.data() + at;
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    };
    if (word(0x108638u) != 0x8037E2C4u) return;
    for (uint32_t k = 0; k < 0x3E4u / 4u; ++k) n64_mem_write32(rdram, 0x8038B8A4u + k*4u, word(0x108624u + k*4u));
}

// ---- Eventos de libultra ---------------------------------------------------------------------
// El exportador avisa de cada osSetEventMesg / osViSetEvent: el runtime envia esos mensajes como lo harian
// las interrupciones, y el planificador propio del juego (graficos, audio) funciona sin trucos por juego.
enum { OS_EVENT_SP = 4, OS_EVENT_SI = 5, OS_EVENT_AI = 6, OS_EVENT_VI = 7, OS_EVENT_PI = 8, OS_EVENT_DP = 9, OS_EVENT_COUNT = 16 };
struct OsEvent { uint32_t mq = 0, msg = 0; };
extern "C" volatile int n64_libultra_by_sig;  // mips_interp.cpp
static OsEvent g_osEvents[OS_EVENT_COUNT], g_viEvent;  // protegidos por g_mqMutex
static uint32_t g_viRetrace = 1;
static std::atomic<bool> g_nativeEvents{ false };      // el juego registro VI y SP
static void postOsEvent(uint8_t* rdram, int event);
extern "C" void n64_os_send_mesg(uint8_t* rdram, recomp_context* ctx);
static void pulseOsEventQueues(uint8_t* rdram, bool vblank);
static void scheduleDpInterrupt(uint8_t* rdram);
static uint32_t g_loadedSpTaskAddr = 0;
static std::atomic<uint32_t> g_dpPending{ 0 };    // avisos DP retenidos...
static std::atomic<uint32_t> g_dpCountdown{ 0 };  // ...y retrazos que faltan para entregarlos
// Retrazos que dura como minimo un cuadro. 1 salvo en los juegos cuyas escenas avanzan por cuadro dibujado y en la
// consola van a 30 porque el dibujo no da para mas: a 60 correrian el doble (Donkey Kong 64)
static std::atomic<uint32_t> g_defaultRetraces{ 1 };  // el del juego
static std::atomic<uint32_t> g_frameRetraces{ 1 };    // el que se aplica: el menu puede cambiarlo
// El menu solo ofrece 60 / 30 FPS en los juegos que pueden ir a 60 sin acelerarse
static std::atomic<bool> g_supports60{ false };
static std::atomic<uint32_t> g_newFrames{ 0 };         // cambios de framebuffer visible; no se reinicia: cada medida resta la anterior

extern "C" void n64_os_sp_task_load(uint8_t* rdram, recomp_context* ctx) {
    uint32_t taskVaddr = tlbRam((uint32_t)ctx->r4);
    g_loadedSpTaskAddr = taskVaddr;
    uint32_t phys = taskVaddr & 0x007FFFFFu;
    if (phys + 0x40u <= 0x00800000u) {
        for (uint32_t i = 0; i < 0x40u; i += 4u) {
            uint32_t w = (uint32_t)n64_mem_read32(rdram, (uint64_t)(taskVaddr + i));
            rcp_hle_write_dmem(0x04000FC0u + i, w);
        }
    }
}

// Tareas con un microcodigo que no se traduce a alto nivel: graficos sin lista de ordenes (decodificadores de video
// propios), audio sin lista de ordenes (el motor de Factor 5 de Resident Evil 2) y las de otros tipos (JPEG)
static bool needsRspEmulation(uint32_t type) {
    if (type == 1u) return rcp_hle_read_dmem(0xFF0u) == 0u;
    // Con tamano 0 es un cuadro de audio vacio (Doom 64 los envia cuando va justo): emularlo dejaba el microcodigo
    // girando para siempre
    if (type == 2u) { const uint32_t size = rcp_hle_read_dmem(0xFF4u); return size != 0u && size < 0x40u; }
    return type >= 3u && type < 8u;
}

// Coste de la emulacion del RSP, para la linea PERF
static std::atomic<uint64_t> g_rspNs{ 0 };
static std::atomic<uint32_t> g_rspTasks{ 0 };
static void emulateRspTask(uint8_t* rdram) {
    uint8_t dmem[0x1000];
    for (uint32_t at = 0; at < 0x1000u; at += 4) {
        const uint32_t w = rcp_hle_read_dmem(at);
        dmem[at] = (uint8_t)(w >> 24); dmem[at + 1] = (uint8_t)(w >> 16); dmem[at + 2] = (uint8_t)(w >> 8); dmem[at + 3] = (uint8_t)w;
    }
    const uint64_t started = perfNowNs();
    rsp_lle_run_task(rdram, dmem);
    g_rspNs += perfNowNs() - started; ++g_rspTasks;
    for (uint32_t at = 0; at < 0x1000u; at += 4)
        rcp_hle_write_dmem(at, ((uint32_t)dmem[at] << 24) | ((uint32_t)dmem[at + 1] << 16) | ((uint32_t)dmem[at + 2] << 8) | dmem[at + 3]);
}

// Graficos con un microcodigo propio (Factor 5, Boss Game): se emula el RSP y sus ordenes para el RDP se dibujan como las
// demas. La DMEM y las ordenes se conservan mientras la tarea espera a la CPU. Siempre con g_rspMutex tomado
static std::vector<uint32_t> s_gfxCommands;
static uint8_t s_gfxDmem[0x1000];
static void scheduleDpInterrupt(uint8_t* rdram);
// Avisos que la tarea grafica ha producido; se publican despues de soltar g_rspMutex (publicarlos puede relevar de hilo y
// el que entra puede querer el RSP)
static thread_local std::vector<int> t_gfxEvents;
// La tarea espera a la CPU. Si el microcodigo pidio una interrupcion, ha cerrado un trozo: se dibuja lo que lleva y el
// juego recibe el aviso. Como el manejador de libultra, con SIG3 es un aviso a mitad de tarea (OS_EVENT_SP_BREAK): la senal
// se baja y el microcodigo, que esperaba eso, sigue
static RspResult graphicsAdvance(uint8_t* rdram, RspResult result) {
    while (result == RspResult::Waiting && rsp_lle_graphics_take_interrupts()) {
        if (s_gfxCommands.size() >= 2u) {
            rcp_hle_submit_rdp_stream(rdram, s_gfxCommands.data(), s_gfxCommands.size());
            if (rcp_hle_task_full_sync()) t_gfxEvents.push_back(OS_EVENT_DP);
            s_gfxCommands.clear();
        }
        if (!(rsp_lle_graphics_status() & 0x400u)) { t_gfxEvents.push_back(OS_EVENT_SP); break; }
        t_gfxEvents.push_back(11);  // OS_EVENT_SP_BREAK
        result = rsp_lle_signal_graphics(0x8000u, &s_gfxCommands, true);  // CLR_SIG3
    }
    return result;
}
static void postGraphicsEvents(uint8_t* rdram) {
    std::vector<int> events;
    events.swap(t_gfxEvents);
    for (int event : events) {
        if (event == OS_EVENT_DP) { scheduleDpInterrupt(rdram); continue; }
        g_miIntr.fetch_or(0x01u);
        postOsEvent(rdram, event);
    }
}
static void publishGraphicsDmem() {
    for (uint32_t at = 0; at < 0x1000u; at += 4)
        rcp_hle_write_dmem(at, ((uint32_t)s_gfxDmem[at] << 24) | ((uint32_t)s_gfxDmem[at + 1] << 16) | ((uint32_t)s_gfxDmem[at + 2] << 8) | s_gfxDmem[at + 3]);
}
// Devuelve false si la tarea queda esperando una senal de la CPU
static bool emulateGraphicsTask(uint8_t* rdram) {
    s_gfxCommands.clear();
    for (uint32_t at = 0; at < 0x1000u; at += 4) {
        const uint32_t w = rcp_hle_read_dmem(at);
        s_gfxDmem[at] = (uint8_t)(w >> 24); s_gfxDmem[at + 1] = (uint8_t)(w >> 16); s_gfxDmem[at + 2] = (uint8_t)(w >> 8); s_gfxDmem[at + 3] = (uint8_t)w;
    }
    const uint64_t started = perfNowNs();
    RspResult result = rsp_lle_run_graphics(rdram, s_gfxDmem, &s_gfxCommands);
    result = graphicsAdvance(rdram, result);
    g_rspNs += perfNowNs() - started; ++g_rspTasks;
    if (result == RspResult::Waiting) return false;
    publishGraphicsDmem();
    rcp_hle_submit_rdp_stream(rdram, s_gfxCommands.data(), s_gfxCommands.size());
    return true;
}

// El RSP trabaja mientras los demas hilos del juego siguen: SP_STATUS no puede decir "parado" hasta que acabe. libultra lo
// mira antes de copiar la cabecera de la tarea siguiente, y la de otro hilo pisaba la DMEM en uso (Battle for Naboo)
static std::atomic<bool> g_rspBusy{ false };
static std::mutex g_rspMutex;  // hay un solo RSP: una tarea cada vez
// Soltar el turno mientras se dibuja deja correr a hilos menos prioritarios antes de que quien lanzo la tarea la anote:
// en la consola sigue enseguida, porque el RSP trabaja aparte. Solo importa si uno de esos hilos tambien lanza tareas
// (Perfect Dark: su hilo de audio veia el RSP libre a media tarea grafica del planificador, los avisos SP llegaban
// cruzados y el juego se quedaba mudo). Entonces quien lanza conserva el turno
static std::set<uint32_t> g_rspLaunchers;  // hilos que han lanzado tareas; protegido por g_mqMutex
static bool lowerThreadLaunchesRsp(uint8_t* rdram) {
    const uint32_t self = gsched::currentKey();
    g_rspLaunchers.insert(self);
    const int32_t own = n64_mem_read32(rdram, (uint64_t)(0x80000000u + self + 4u));
    for (uint32_t key : g_rspLaunchers)
        if (key != self && n64_mem_read32(rdram, (uint64_t)(0x80000000u + key + 4u)) < own) return true;
    return false;
}

static void completeRspTask(uint8_t* rdram, uint32_t type, bool emulated);
static void findCachePatches(const uint8_t* rdram);

// Ejecuta la tarea cuya cabecera esta en DMEM (0xFC0) y avisa como las interrupciones SP y DP.
// `rsp` llega tomado y se suelta al acabar la tarea
static void runRspTask(uint8_t* rdram, std::unique_lock<std::mutex>& rsp) {
    const uint32_t type = rcp_hle_read_dmem(0xFC0u);
    const uint32_t count = ++g_spTasks;
    // La cabecera se anota antes: un microcodigo emulado usa la DMEM y la sobrescribe
    const uint32_t data = rcp_hle_read_dmem(0xFF0u), bytes = rcp_hle_read_dmem(0xFF4u);
    if (type == 1u) findCachePatches(rdram);
    // En la consola el RSP trabaja a la vez que la CPU. Dibujar o emular un microcodigo lleva varios milisegundos:
    // con el turno retenido, los demas hilos del juego esperaban (Zelda perdia retrazos de su hilo de audio en las
    // escenas cargadas y el sonido se cortaba)
    // El audio con voces MP3 se emula (la traduccion no las decodifica)
    const bool mp3 = type == 2u && !needsRspEmulation(type) && audio_hle_needs_rsp(rdram, data, bytes);
    const bool emulated = mp3 || needsRspEmulation(type), ownGraphics = type == 1u && !emulated && rcp_hle_needs_rsp(rdram);
    bool detached = false;
    if (gsched::isGuest()) {
        std::unique_lock<std::mutex> lk(g_mqMutex);
        const bool keepTurn = lowerThreadLaunchesRsp(rdram);  // se anotan tambien los que lanzan audio
        if (!keepTurn && (emulated || type == 1u)) {
            g_rspBusy = true;
            detached = gsched::detach(lk);
        }
    }
    bool finished = true;
    if (emulated) emulateRspTask(rdram);
    else if (ownGraphics) finished = emulateGraphicsTask(rdram);
    else if (type == 1u) rcp_hle_submit_task(rdram, 0x00800000u);   // M_GFXTASK
    else if (type == 2u) audio_hle_run_task(rdram, data, bytes);    // M_AUDTASK
    g_rspBusy = false;
    rsp.unlock();
    if (detached) {
        std::unique_lock<std::mutex> lk(g_mqMutex);
        gsched::attach(lk);
    }
    if (count <= 12 || count % 600 == 0) LOGI("Tarea RSP #%u: tipo=%u datos=0x%08X bytes=%u", count, type, data, bytes);
    if (ownGraphics) postGraphicsEvents(rdram);
    if (finished) completeRspTask(rdram, type, emulated);
}

// Avisos de fin de tarea
static void completeRspTask(uint8_t* rdram, uint32_t type, bool emulated) {
    g_miIntr.fetch_or(0x01u);
    postOsEvent(rdram, OS_EVENT_SP);
    if (type == 1u) {
        // La consola no muestra un framebuffer nuevo antes de que pasen los retrazos de su cuadro. Aqui el dibujo
        // acaba al instante y un juego que cuenta con que tarde (Donkey Kong 64) lanzaba hasta 200 cuadros por
        // segundo: sus sonidos desbordaban la cola de eventos y el audio se quedaba en un bucle. El aviso de dibujo
        // terminado se retiene hasta cumplir el plazo; varias tareas sobre el mismo framebuffer no esperan
        static uint32_t s_image = 0, s_frameTick = ~0u;
        uint32_t wait = 0;
        const uint32_t image = rcp_hle_color_image();
        // Solo cuentan las imagenes que llegan a la pantalla (junto a un origen reciente del VI): Dark Rift reparte cada
        // cuadro en seis listas con destinos fuera de pantalla y, con un retrazo cada una, el audio se quedaba sin muestras
        static uint32_t s_shown[4] = {}, s_shownNext = 0;
        const uint32_t origin = g_viOrigin.load() & 0x00FFFFFFu;
        if (origin && std::find(std::begin(s_shown), std::end(s_shown), origin) == std::end(s_shown)) s_shown[s_shownNext++ & 3u] = origin;
        const bool shown = image && std::any_of(std::begin(s_shown), std::end(s_shown), [image](uint32_t o) { return o && o - image + 0x4000u < 0x8000u; });
        // Un framebuffer recien estrenado (arranque, despues de una carga) aun no ha llegado al VI: hasta entonces volver al
        // que ya se veia no contaba como otro cuadro y no habia freno. Donkey Kong 64 hacia hasta 23 cuadros en un retrazo,
        // relanzaba su musica en cada uno, llenaba la cola de eventos del secuenciador y el audio acababa en un bucle
        struct Drawn { uint32_t first, last; };
        static std::map<uint32_t, Drawn> s_drawn;  // protegido por g_mqMutex
        bool fresh = false;
        if (gsched::active() && g_nativeEvents.load() && image && !shown && !emulated) {
            std::lock_guard<std::mutex> lk(g_mqMutex);
            const uint32_t tick = g_vblankTick;
            Drawn& drawn = s_drawn.try_emplace(image, Drawn{ tick, tick }).first->second;
            if (tick - drawn.last > 60u) drawn.first = tick;
            drawn.last = tick;
            fresh = tick - drawn.first < 30u;  // pasado ese plazo sin verse, es un dibujo fuera de pantalla
        }
        if (gsched::active() && g_nativeEvents.load() && image != s_image && (shown || fresh)) {
            std::lock_guard<std::mutex> lk(g_mqMutex);
            const int32_t early = s_frameTick == ~0u ? 0 : (int32_t)(s_frameTick + g_frameRetraces.load() - g_vblankTick);
            wait = early > 0 ? (uint32_t)early : 0u;
            s_frameTick = g_vblankTick + wait;
        }
        if (shown || fresh) s_image = image;
        // Sin G_RDPFULLSYNC en la lista no hay interrupcion DP (Knife Edge: su planificador se detiene si llega una de mas)
        if (!emulated && !rcp_hle_task_full_sync()) {}
        else if (wait) { ++g_dpPending; g_dpCountdown = wait; }
        // Con microcodigo emulado el aviso va al momento: retrasado, Resident Evil 2 se atascaba tras su primera pantalla
        else if (emulated) { g_miIntr.fetch_or(0x20u); postOsEvent(rdram, OS_EVENT_DP); }
        else scheduleDpInterrupt(rdram);
    }

}

extern "C" void n64_os_sp_task_start_go(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t a0 = tlbRam((uint32_t)ctx->r4);  // r4 llega extendido en signo a 64 bits
    const uint32_t taskVaddr = (a0 >= 0x80000400u && a0 < 0x80800000u) ? a0 : g_loadedSpTaskAddr;
    {
        std::unique_lock<std::mutex> rsp(g_rspMutex);
        if (taskVaddr >= 0x80000400u && taskVaddr + 0x40u < 0x80800000u)
            for (uint32_t i = 0; i < 0x40u; i += 4u)
                rcp_hle_write_dmem(0x04000FC0u + i, (uint32_t)n64_mem_read32(rdram, (uint64_t)(taskVaddr + i)));
        runRspTask(rdram, rsp);
    }
    if (!g_nativeEvents.load()) pulseOsEventQueues(rdram, false);
}

// Gancho en la funcion del juego que envia la display list: solo la ejecuta si su planificador no recibe eventos
extern "C" void n64_on_send_display_list(uint8_t* rdram, recomp_context* ctx) {
    if (!g_nativeEvents.load()) n64_os_sp_task_start_go(rdram, ctx);
}

// ---- Mando (HLE de libultra: osContInit / osContStartReadData / osContGetReadData) ----
static bool isRdramRange(uint32_t a, uint32_t bytes) { return a >= 0x80000400u && a < 0x80800000u - bytes; }
static void pifStatusRequest();

extern "C" void n64_os_cont_init(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t bits = (uint32_t)ctx->r5, status = (uint32_t)ctx->r6;
    if (isRdramRange(bits, 1)) n64_mem_write8(rdram, bits, 0x01);  // solo hay mando en el puerto 1
    if (isRdramRange(status, 16)) {
        for (uint32_t port = 0; port < 4; ++port) {  // OSContStatus { u16 type; u8 status; u8 errno; }
            const uint32_t s = status + port * 4u;
            n64_mem_write16(rdram, s, port == 0 ? 0x0005u : 0u);       // CONT_TYPE_NORMAL
            n64_mem_write8(rdram, s + 2u, port == 0 ? 0x01 : 0);       // CONT_CARD_ON: hay Controller Pak
            n64_mem_write8(rdram, s + 3u, port == 0 ? 0u : 0x08u);     // CONT_NO_RESPONSE_ERROR
        }
    }
    pifStatusRequest();
    LOGI("osContInit HLE: mando en puerto 1 (bits=0x%08X status=0x%08X)", bits, status);
    ctx->r2 = 0;
}

static bool scheduleSiMessage(uint32_t mq, uint32_t message);
static uint32_t siEventMessage(uint32_t mq);

extern "C" void n64_os_cont_start_read_data(uint8_t* rdram, recomp_context* ctx) {
    // La lectura tarda: Cruis'n USA marca "lectura en curso" antes de pedirla y su hilo principal espera a verla puesta
    // y luego quitada. Avisando al instante nunca la veia y se quedaba en la pantalla de copyright
    // El aviso es el del evento SI: Chopper Attack lee en la misma cola los retrazos y distingue por el mensaje registrado
    const uint32_t message = siEventMessage(tlbRam((uint32_t)ctx->r4));
    if (!scheduleSiMessage(tlbRam((uint32_t)ctx->r4), message)) {
        recomp_context msg{};
        msg.r4 = ctx->r4;
        msg.r5 = (gpr)(int32_t)message;
        n64_os_send_mesg(rdram, &msg);
    }
    pifStatusRequest();
    ctx->r2 = 0;
}

extern "C" void n64_os_cont_get_read_data(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t pads = tlbRam((uint32_t)ctx->r4);
    if (!isRdramRange(pads, 24)) return;
    uint16_t buttons; int8_t sx, sy;
    readController(buttons, sx, sy);
    for (uint32_t port = 0; port < 4; ++port) {  // OSContPad { u16 button; s8 stick_x, stick_y; u8 errno; } (6 bytes)
        const uint32_t pad = pads + port * 6u;
        n64_mem_write16(rdram, pad, port == 0 ? buttons : 0u);
        n64_mem_write8(rdram, pad + 2u, port == 0 ? (uint8_t)sx : 0);
        n64_mem_write8(rdram, pad + 3u, port == 0 ? (uint8_t)sy : 0);
        n64_mem_write8(rdram, pad + 4u, port == 0 ? 0u : 0x08u);
    }
    static uint16_t s_lastButtons = 0; static int s_lastZone = 0; static int s_logs = 0;
    const int zone = (sx > 40) - (sx < -40) + 3 * ((sy > 40) - (sy < -40));
    if ((buttons != s_lastButtons || zone != s_lastZone) && s_logs < 60) {
        ++s_logs; LOGI("PAD leido por el juego: botones=0x%04X stick=(%d,%d)", buttons, sx, sy);
    }
    s_lastButtons = buttons; s_lastZone = zone;
}

// ---- Guardado persistente: EEPROM (4/16 Kbit) y SRAM en internalDataPath ---------------------
struct SaveStore { const char* name; std::vector<uint8_t> data; bool dirty; };
static std::mutex g_saveMutex;
static SaveStore g_eeprom{ "eeprom.bin", std::vector<uint8_t>(2048, 0xFF), false };
static SaveStore g_sram{ "sram.bin", std::vector<uint8_t>(0x20000, 0x00), false };
static SaveStore g_flash{ "flash.bin", std::vector<uint8_t>(0x20000, 0xFF), false };  // FlashRAM de 1 Mbit
static SaveStore g_pak{ "controller_pak.bin", std::vector<uint8_t>(0x8000, 0x00), false };  // Controller Pak de 256 Kbit
static std::string g_saveDir;
static bool g_eeprom16k = false;

// Controller Pak recien formateado: bloque de identificacion (cuatro copias), tabla de paginas libres (dos) y
// tabla de notas vacia, como lo deja la consola. Pagina = 256 bytes
static void formatControllerPak(std::vector<uint8_t>& pak) {
    std::fill(pak.begin(), pak.end(), 0);
    for (int i = 0; i < 32; ++i) pak[i] = (uint8_t)(i == 0 ? 0x81 : i);
    uint8_t id[32] = {};
    for (int i = 0; i < 24; ++i) id[i] = (uint8_t)(0x4E + i * 7);  // numero de serie
    id[25] = 0x01; id[26] = 0x01;                                  // dispositivo 1, un banco
    uint16_t sum = 0;
    for (int i = 0; i < 28; i += 2) sum = (uint16_t)(sum + ((id[i] << 8) | id[i + 1]));
    const uint16_t inverse = (uint16_t)(0xFFF2u - sum);
    id[28] = (uint8_t)(sum >> 8); id[29] = (uint8_t)sum; id[30] = (uint8_t)(inverse >> 8); id[31] = (uint8_t)inverse;
    for (int copy : { 0x20, 0x60, 0x80, 0xC0 }) std::memcpy(&pak[copy], id, 32);
    for (int table : { 0x100, 0x200 }) {
        for (int page = 5; page < 128; ++page) pak[table + page * 2 + 1] = 0x03;  // libre
        uint8_t check = 0;
        for (int i = 10; i < 256; ++i) check = (uint8_t)(check + pak[table + i]);
        pak[table + 1] = check;
    }
}

// Carpeta de partidas propia de esta ROM: <datos>/saves/<ID>-<huella de todo su contenido>. Android ya separa los
// datos por aplicacion, pero dos ROMs con el mismo identificador (un hack, una traduccion u otra revision) comparten
// aplicacion: asi ninguna ve ni pisa las partidas de otra. Vacia si no se puede crear (entonces no se guarda)
static std::string romSaveDir(const char* base) {
    if (!base || g_romCopy.size() < 0x1000) return "";
    uint64_t hash = 0xCBF29CE484222325ull;  // FNV-1a por palabras de 8 bytes
    for (size_t at = 0; at < g_romCopy.size(); at += 8) {
        uint64_t word = 0;
        std::memcpy(&word, g_romCopy.data() + at, std::min<size_t>(8, g_romCopy.size() - at));
        hash = (hash ^ word) * 0x100000001B3ull;
        hash ^= hash >> 32;  // la multiplicacion solo arrastra hacia arriba: sin esto dos cambios podrian anularse
    }
    char id[5] = {};
    for (int i = 0; i < 4; ++i) { const char c = (char)g_romCopy[0x3B + i]; id[i] = std::isalnum((unsigned char)c) ? c : '_'; }
    char name[32] = {};
    std::snprintf(name, sizeof(name), "%s-%016llx", id, (unsigned long long)hash);
    const std::string root = std::string(base) + "/saves", dir = root + "/" + name;
    mkdir(root.c_str(), 0700);
    mkdir(dir.c_str(), 0700);
    struct stat info{};
    if (stat(dir.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) { LOGE("Guardado: no se pudo crear %s", dir.c_str()); return ""; }
    return dir;
}

static void loadSaves(const char* dir) {
    std::lock_guard<std::mutex> lk(g_saveMutex);
    formatControllerPak(g_pak.data);  // lo sustituye el archivo guardado, si existe
    g_saveDir = romSaveDir(dir);
    LOGI("Partidas de esta ROM en: %s", g_saveDir.empty() ? "(sin carpeta: no se guardara)" : g_saveDir.c_str());
    if (!g_saveDir.empty()) menu_set_controls_folder(g_saveDir.c_str());
    // Juegos conocidos con EEPROM de 16 Kbit; el resto se declara de 4 Kbit (se guardan 2 KB en ambos casos)
    static const char* const k16k[] = { "NB7", "NDO", "NFU", "NPD", "NMV", "NMX", "NYS", "NNB", "NM8" };  // con 4 Kbit se paran: Yoshi_s Story, NBA Courtside (lee mas alla del bloque 64); Mario Tennis no guarda
    for (const char* id : k16k)
        if (g_romCopy.size() > 0x3E && std::memcmp(g_romCopy.data() + 0x3B, id, 3) == 0) g_eeprom16k = true;
    for (SaveStore* store : { &g_eeprom, &g_sram, &g_flash, &g_pak }) {
        if (g_saveDir.empty()) break;
        const std::string path = g_saveDir + "/" + store->name;
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            const size_t read = std::fread(store->data.data(), 1, store->data.size(), f);
            std::fclose(f);
            LOGI("Guardado cargado: %s (%zu bytes)", path.c_str(), read);
        }
    }
}

// Escribe lo modificado en un archivo temporal y lo renombra: un cierre a medias no corrompe la partida
static void flushSaves() {
    std::lock_guard<std::mutex> lk(g_saveMutex);
    if (g_saveDir.empty()) return;
    for (SaveStore* store : { &g_eeprom, &g_sram, &g_flash, &g_pak }) {
        if (!store->dirty) continue;
        const std::string path = g_saveDir + "/" + store->name, temp = path + ".tmp";
        FILE* f = std::fopen(temp.c_str(), "wb");
        if (!f) { LOGE("Guardado: no se pudo crear %s", temp.c_str()); continue; }
        bool ok = std::fwrite(store->data.data(), 1, store->data.size(), f) == store->data.size();
        ok = std::fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
        std::fclose(f);
        if (ok && N64_RENAME(temp.c_str(), path.c_str()) == 0) { store->dirty = false; LOGI("Guardado escrito: %s", path.c_str()); }
        else LOGE("Guardado: fallo al escribir %s", path.c_str());
    }
}

static bool isSramAddress(uint32_t device) { return device >= 0x08000000u && device < 0x08100000u; }


static void sramTransfer(uint8_t* rdram, bool toRdram, uint32_t device, uint32_t dram, uint32_t bytes) {
    std::lock_guard<std::mutex> lk(g_saveMutex);
    uint32_t offset = device - 0x08000000u;
    if (offset >= 0x40000u) offset = (offset >> 18) * 0x8000u + (offset & 0x7FFFu);  // juegos con bancos de 32 KB
    for (uint32_t i = 0; i < bytes && offset + i < g_sram.data.size() && dram + i < 0x00800000u; ++i) {
        if (toRdram) rdram[(dram + i) ^ 3u] = g_sram.data[offset + i];
        else if (g_sram.data[offset + i] != rdram[(dram + i) ^ 3u]) { g_sram.data[offset + i] = rdram[(dram + i) ^ 3u]; g_sram.dirty = true; }
    }
    static int s_logs = 0;
    if (s_logs < 12) { ++s_logs; LOGI("SRAM %s: 0x%08X %u bytes", toRdram ? "lectura" : "escritura", device, bytes); }
}

// FlashRAM: comparte direccion con la SRAM; se reconoce porque el juego escribe ordenes en 0x08010000. Se
// declara como el chip MX29L1101 (direccionado por bytes, paginas de 128 bytes y sectores de 16 KB)
enum class FlashMode : uint32_t { Idle, Read, Status, Erase, Write };
struct FlashState { uint32_t present, mode, eraseOffset, writeOffset, wholeChip; uint8_t page[128]; };
static FlashState g_flashState{};  // protegido por g_saveMutex
static const uint32_t kFlashId[2] = { 0x11118001u, 0x00C2001Du };
// Byte de estado que se lee en 0x08000000: libultra da por bueno un borrado solo con 0x08 y una escritura solo
// con 0x04. Con otro valor, Command & Conquer repetia el borrado para siempre
static std::atomic<uint32_t> g_flashStatus{ 0x01u };

static void flashCommand(uint32_t command) {
    std::lock_guard<std::mutex> lk(g_saveMutex);
    FlashState& f = g_flashState;
    if (!f.present) { f.present = 1; LOGI("Guardado: el juego usa FlashRAM"); }
    switch (command >> 24) {
        case 0x4B: f.eraseOffset = (command & 0xFFFFu) * 128u; f.wholeChip = 0; f.mode = (uint32_t)FlashMode::Erase; break;
        case 0x3C: f.wholeChip = 1; f.mode = (uint32_t)FlashMode::Erase; break;
        case 0x78: f.mode = (uint32_t)FlashMode::Erase; g_flashStatus = 0x08u; break;
        case 0xB4: f.mode = (uint32_t)FlashMode::Write; break;
        case 0xA5: f.writeOffset = (command & 0xFFFFu) * 128u; f.mode = (uint32_t)FlashMode::Write; g_flashStatus = 0x04u; break;
        case 0xD2:  // ejecutar
            if (f.mode == (uint32_t)FlashMode::Erase) {
                const size_t from = f.wholeChip ? 0 : (f.eraseOffset & ~0x3FFFu), size = f.wholeChip ? g_flash.data.size() : 0x4000u;
                if (from + size <= g_flash.data.size()) { std::memset(g_flash.data.data() + from, 0xFF, size); g_flash.dirty = true; }
            } else if (f.mode == (uint32_t)FlashMode::Write && f.writeOffset + 128u <= g_flash.data.size()) {
                std::memcpy(g_flash.data.data() + f.writeOffset, f.page, 128); g_flash.dirty = true;
            }
            f.mode = (uint32_t)FlashMode::Status;
            break;
        case 0xE1: f.mode = (uint32_t)FlashMode::Status; g_flashStatus = 0x01u; break;
        case 0xF0: f.mode = (uint32_t)FlashMode::Read; break;
        default: break;
    }
}

static void flashTransfer(uint8_t* rdram, bool toRdram, uint32_t device, uint32_t dram, uint32_t bytes) {
    std::lock_guard<std::mutex> lk(g_saveMutex);
    FlashState& f = g_flashState;
    const uint32_t offset = device - 0x08000000u;
    for (uint32_t i = 0; i < bytes && dram + i < 0x00800000u; ++i) {
        if (!toRdram) {  // llena el bufer de pagina que escribira la siguiente orden
            if (i < 128) f.page[i] = rdram[(dram + i) ^ 3u];
        } else if (f.mode == (uint32_t)FlashMode::Status) {
            rdram[(dram + i) ^ 3u] = i < 8 ? (uint8_t)(kFlashId[i / 4] >> (24 - 8 * (i % 4))) : 0;
        } else {
            rdram[(dram + i) ^ 3u] = offset + i < g_flash.data.size() ? g_flash.data[offset + i] : 0xFF;
        }
    }
}

// Transferencia PI con la memoria de guardado del cartucho
static void cartSaveTransfer(uint8_t* rdram, bool toRdram, uint32_t device, uint32_t dram, uint32_t bytes) {
    if (g_flashState.present) flashTransfer(rdram, toRdram, device, dram, bytes);
    else sramTransfer(rdram, toRdram, device, dram, bytes);
}

// PIF: ejecuta los comandos joybus que libultra deja en su RAM (mandos y EEPROM)
static uint8_t g_pifRam[64];
static bool g_pifUnread = false;  // el juego escribio ordenes en la PIF RAM y todavia no las ha leido
// libultra real deja en la PIF RAM la ultima peticion; con el mando en HLE nadie la escribe y un osContStartQuery
// posterior (con __osContLastCmd a 0 no la reescribe) leia la PIF vacia: ningun puerto tenia Controller Pak
static void pifStatusRequest() {
    if (g_pifUnread) return;  // en la consola el cerrojo del SI impide pisar la transferencia de otro hilo
    std::memset(g_pifRam, 0, sizeof(g_pifRam));
    static const uint8_t kQuery[8] = { 0xFF, 0x01, 0x03, 0x00, 0xFF, 0xFF, 0xFF, 0xFF };
    for (int port = 0; port < 4; ++port) std::memcpy(g_pifRam + port * 8, kQuery, sizeof(kQuery));
    g_pifRam[32] = 0xFE;
    g_pifRam[63] = 1;
}

// CRC de los 32 bytes de datos del Controller Pak (polinomio 0x85)
static uint8_t pakCrc(const uint8_t* data) {
    uint8_t crc = 0;
    for (int i = 0; i <= 32; ++i)
        for (int bit = 7; bit >= 0; --bit) {
            const uint8_t tap = (crc & 0x80) ? 0x85 : 0x00;
            crc = (uint8_t)(crc << 1);
            if (i < 32 && (data[i] & (1 << bit))) crc |= 1;
            crc ^= tap;
        }
    return crc;
}

// Motor del Rumble Pak: lo aplica cada plataforma (mando XInput / DualSense en Windows, vibrador en Android)
extern "C" void n64_set_rumble(int on);
static uint8_t g_rumbleProbe = 0;  // ultimo valor escrito en el bloque 0x8000 (osMotorInit lo relee)

static bool joybusCommand(int channel, const uint8_t* cmd, int tx, uint8_t* res, int rx) {
    if (tx < 1) return false;
    if (channel == 0) {  // mando en el puerto 1
        if (cmd[0] == 0x00 || cmd[0] == 0xFF) { if (rx >= 3) { res[0] = 0x05; res[1] = 0x00; res[2] = 0x01; } return true; }  // con accesorio
        if ((cmd[0] == 0x02 && tx >= 3 && rx >= 33) || (cmd[0] == 0x03 && tx >= 35 && rx >= 1)) {  // leer / escribir el accesorio
            const uint32_t address = (((uint32_t)cmd[1] << 8) | cmd[2]) & 0xFFE0u;  // los 5 bits bajos son su CRC
            std::lock_guard<std::mutex> lk(g_saveMutex);
            // El mando 1 se presenta a la vez como Controller Pak (memoria, por debajo de 0x8000) y como Rumble Pak
            const bool rumble = menu_settings().rumblePak;
            // Por encima de la memoria queda la vibracion (0x8000 sondeo, 0xC000 motor)
            const bool inPak = !g_noControllerPak && !(g_rumbleOnly && rumble) && address + 32u <= g_pak.data.size();
            if (cmd[0] == 0x02) {
                if (inPak) std::memcpy(res, g_pak.data.data() + address, 32);
                else std::memset(res, rumble && address == 0x8000u && g_rumbleProbe == 0x80u ? 0x80 : 0, 32);
                res[32] = pakCrc(res);
            } else {
                if (address == 0x8000u) g_rumbleProbe = cmd[3 + 31];
                if (address == 0xC000u && rumble) n64_set_rumble(cmd[3 + 31] != 0);
                if (inPak && std::memcmp(g_pak.data.data() + address, cmd + 3, 32) != 0) { std::memcpy(g_pak.data.data() + address, cmd + 3, 32); g_pak.dirty = true; }
                res[0] = pakCrc(cmd + 3);
            }
            return true;
        }
        if (cmd[0] == 0x01 && rx >= 4) {
            uint16_t buttons; int8_t x, y;
            readController(buttons, x, y);
            res[0] = (uint8_t)(buttons >> 8); res[1] = (uint8_t)buttons; res[2] = (uint8_t)x; res[3] = (uint8_t)y;
            return true;
        }
        return false;
    }
    if (channel != 4) return false;  // puertos 2-4 vacios
    std::lock_guard<std::mutex> lk(g_saveMutex);
    static int s_logs = 0;
    if (cmd[0] == 0x00 || cmd[0] == 0xFF) {  // estado: tipo de EEPROM
        if (rx >= 3) { res[0] = 0x00; res[1] = g_eeprom16k ? 0xC0 : 0x80; res[2] = 0x00; }
        if (s_logs < 40) { ++s_logs; LOGI("EEPROM estado: %s", g_eeprom16k ? "16 Kbit" : "4 Kbit"); }
        return true;
    }
    if (tx < 2) return false;
    const size_t offset = (size_t)cmd[1] * 8u;
    if (cmd[0] == 0x04 && rx >= 8) {
        std::memcpy(res, g_eeprom.data.data() + offset, 8);
        if (s_logs < 40) { ++s_logs; LOGI("EEPROM lectura: bloque %u", cmd[1]); }
        return true;
    }
    if (cmd[0] == 0x05 && tx >= 10) {
        if (std::memcmp(g_eeprom.data.data() + offset, cmd + 2, 8) != 0) { std::memcpy(g_eeprom.data.data() + offset, cmd + 2, 8); g_eeprom.dirty = true; }
        if (rx >= 1) res[0] = 0x00;
        static int s_writes = 0;
        if (s_writes < 40) { ++s_writes; LOGI("EEPROM escritura: bloque %u", cmd[1]); }
        return true;
    }
    return false;
}

// Reto del chip CIC-NUS-6105 (orden 0x02 en el ultimo byte): algunos juegos de esa placa lo piden por el PIF y, con
// una respuesta que no cuadra, dejan de comportarse bien. Algoritmo publico de X-Scale (el que usan los emuladores)
static bool g_pifChallenged = false;  // la siguiente lectura devuelve la respuesta, sin ejecutar ordenes
static void pifCicChallenge() {
    static const uint8_t lut0[16] = { 0x4, 0x7, 0xA, 0x7, 0xE, 0x5, 0xE, 0x1, 0xC, 0xF, 0x8, 0xF, 0x6, 0x3, 0x6, 0x9 };
    static const uint8_t lut1[16] = { 0x4, 0x1, 0xA, 0x7, 0xE, 0x5, 0xE, 0x1, 0xC, 0x9, 0x8, 0x5, 0x6, 0x3, 0xC, 0x9 };
    uint8_t challenge[30], response[30];
    for (int i = 0; i < 15; ++i) { challenge[2 * i] = g_pifRam[48 + i] >> 4; challenge[2 * i + 1] = g_pifRam[48 + i] & 0xF; }
    uint8_t key = 0xB;
    const uint8_t* lut = lut0;
    for (int i = 0; i < 30; ++i) {
        const uint8_t r = (uint8_t)((key + 5 * challenge[i]) & 0xF);
        response[i] = r;
        key = lut[r];
        const int sign = (r >> 3) & 1, magnitude = (sign ? ~r : r) & 7;
        int mod = magnitude % 3 == 1 ? sign : 1 - sign;
        if (lut == lut1 && (r == 0x1 || r == 0x9)) mod = 1;
        if (lut == lut1 && (r == 0xB || r == 0xE)) mod = 0;
        lut = mod ? lut1 : lut0;
    }
    g_pifRam[46] = g_pifRam[47] = 0;
    for (int i = 0; i < 15; ++i) g_pifRam[48 + i] = (uint8_t)((response[2 * i] << 4) | response[2 * i + 1]);
    g_pifRam[63] = 0;
    g_pifChallenged = true;
    static int s_logs = 0;
    if (s_logs < 4) { ++s_logs; LOGI("PIF: reto del CIC respondido"); }
}

static void pifRunCommands() {
    int channel = 0;
    for (int i = 0; i < 63;) {
        const uint8_t t = g_pifRam[i];
        if (t == 0xFE) break;
        if (t == 0x00) { ++channel; ++i; continue; }
        if (t == 0xFF || t == 0xFD) { ++i; continue; }
        const int tx = t & 0x3F, rx = g_pifRam[i + 1] & 0x3F;
        if (i + 2 + tx + rx > 64) break;
        if (!joybusCommand(channel, g_pifRam + i + 2, tx, g_pifRam + i + 2 + tx, rx)) g_pifRam[i + 1] |= 0x80;  // sin respuesta
        i += 2 + tx + rx;
        ++channel;
    }
}

extern "C" { uint8_t n64_code_dirty[2048]; }
static void markCodeDirty(uint32_t dramOff, uint32_t nbytes) {
    if (!nbytes || dramOff >= 0x800000u) return;
    const uint32_t last = (std::min)(dramOff + nbytes - 1u, 0x7FFFFFu);
    for (uint32_t page = dramOff >> 12; page <= (last >> 12); ++page) n64_code_dirty[page & 0x7FFu] = 1;
}

// Codigo que el juego reescribe en memoria despues de arrancar: World Driver Championship convierte unos "xori" de la ROM en
// ordenes CACHE (aqui no hacen nada) y la funcion recompilada, hecha con lo de la ROM, calculaba basura. Las funciones con
// un parche asi se ejecutan con el interprete, que lee lo que hay en memoria (n64_patched_code la consulta la tabla)
static std::vector<uint32_t> s_bootImage;  // lo que IPL3 copio, en palabras como las de RDRAM
static uint32_t s_bootAt = 0;
static uint32_t s_patched[128];
static std::atomic<uint32_t> s_patchedCount{0};
extern "C" int n64_patched_code(uint32_t vram, uint32_t bytes) {
    const uint32_t count = s_patchedCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < count; ++i) if (s_patched[i] - (vram & 0x1FFFFFFFu) < bytes) return 1;
    return 0;
}
static void findCachePatches(const uint8_t* rdram) {
    static uint32_t s_tasks = 0;
    if (++s_tasks > 200u && s_tasks % 16u) return;
    const uint32_t* now = reinterpret_cast<const uint32_t*>(rdram + s_bootAt);
    for (size_t block = 0; block < s_bootImage.size(); block += 1024u) {
        const size_t words = (std::min<size_t>)(1024u, s_bootImage.size() - block);
        if (!std::memcmp(now + block, s_bootImage.data() + block, words * 4u)) continue;
        for (size_t i = block; i < block + words; ++i) {
            if (now[i] == s_bootImage[i] || (now[i] >> 26) != 0x2Fu || (s_bootImage[i] >> 26) == 0x2Fu) continue;
            const uint32_t at = s_bootAt + (uint32_t)i * 4u, count = s_patchedCount.load();
            if (count >= 128u || n64_patched_code(at, 4u)) continue;
            s_patched[count] = at;
            s_patchedCount.store(count + 1u, std::memory_order_release);
            markCodeDirty(at, 4u);
            if (count < 4u) LOGI("Codigo reescrito por el juego en 0x%08X: esa funcion pasa al interprete", 0x80000000u | at);
        }
    }
}

extern "C" void n64_os_pi_start_dma(uint8_t* rdram, recomp_context* ctx) {
    uint32_t mb      = tlbRam((uint32_t)ctx->r4);
    int32_t  dir     = (int32_t)ctx->r6;
    uint32_t devAddr = (uint32_t)ctx->r7;
    uint32_t vAddr   = tlbRam((uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10u)));
    uint32_t nbytes  = (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x14u));
    uint32_t mq      = tlbRam((uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x18u)));

    const uint32_t device = devAddr & 0x1FFFFFFFu;
    if (isSramAddress(device) && nbytes > 0 && nbytes <= 0x20000u && vAddr >= 0x80000000u && vAddr < 0x80800000u) {
        cartSaveTransfer(rdram, dir == 0, device, vAddr & 0x007FFFFFu, nbytes);
    } else if (dir == 0 && nbytes > 0 && nbytes <= 0x800000u && vAddr >= 0x80000000u && vAddr < 0x80800000u && !g_romCopy.empty()) {
        uint32_t dramOff = vAddr & 0x007FFFFFu;
        uint32_t romOff  = devAddr & 0x0FFFFFFFu;
        for (uint32_t i = 0; i < nbytes; ++i) {
            if ((size_t)(romOff + i) < g_romCopy.size() && (dramOff + i) < 0x800000u) {
                rdram[(dramOff + i) ^ 3u] = g_romCopy[romOff + i];
            }
        }
        markCodeDirty(dramOff, nbytes);
        uint32_t c = ++g_dmaCount;
        if (c <= 25 || (c % 50 == 0)) {
            LOGI("osPiStartDma #%u: rom=0x%08X -> vaddr=0x%08X (%u bytes)", c, romOff, vAddr, nbytes);
        }
    }

    // libultra deja anotada la transferencia en el OSIoMesg antes de devolverlo como aviso: la cache de instrumentos de
    // Conker busca por dramAddr a cual de sus cargas corresponde (sin ella la musica y los efectos no sonaban nunca)
    if (mb >= 0x80000400u && mb + 0x14u <= 0x80800000u) {
        n64_mem_write32(rdram, (uint64_t)(mb + 0x04u), (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x18u)));  // retQueue
        n64_mem_write32(rdram, (uint64_t)(mb + 0x08u), (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10u)));  // dramAddr
        n64_mem_write32(rdram, (uint64_t)(mb + 0x0Cu), devAddr);
        n64_mem_write32(rdram, (uint64_t)(mb + 0x10u), nbytes);
    }
    if (mq >= 0x80000400u && mq < 0x80800000u) {
        recomp_context tmp{};
        tmp.r4 = (int32_t)mq;
        tmp.r5 = (int32_t)mb;
        n64_os_send_mesg(rdram, &tmp);
    }
    ctx->r2 = 0;
}
// Requiere g_mqMutex tomado
// Avisos de tarea terminada (SP / DP) que no cupieron en la cola del juego. Aqui las tareas acaban al instante,
// con la cola aun llena de retrazos: perder el aviso dejaba al planificador del juego esperando para siempre
static uint32_t g_deferredEvents[2];  // SP, DP; protegido por g_mqMutex
static void deliverDeferredLocked(uint8_t* rdram);

static int enqueueMesgLocked(uint8_t* rdram, uint32_t mq, uint32_t msg, bool front = false) {
    int32_t validCount = n64_mem_read32(rdram, (uint64_t)(mq + 0x08u));
    int32_t first      = n64_mem_read32(rdram, (uint64_t)(mq + 0x0Cu));
    int32_t msgCount   = n64_mem_read32(rdram, (uint64_t)(mq + 0x10u));
    uint32_t msgArr    = tlbRam((uint32_t)n64_mem_read32(rdram, (uint64_t)(mq + 0x14u)));

    if (msgCount <= 0) msgCount = 1;
    if (validCount >= msgCount) return -1;

    int32_t slot = (first + validCount) % msgCount;
    if (front) {  // osJamMesg: delante del primero
        slot = (first + msgCount - 1) % msgCount;
        n64_mem_write32(rdram, (uint64_t)(mq + 0x0Cu), (uint32_t)slot);
    }
    if (msgArr >= 0x80000400u && msgArr < 0x80800000u) {
        n64_mem_write32(rdram, (uint64_t)(msgArr + (uint32_t)(slot * 4)), msg);
    }
    n64_mem_write32(rdram, (uint64_t)(mq + 0x08u), (uint32_t)(validCount + 1));
    return 0;
}

// Aviso de un temporizador del juego que ha despertado a un hilo y este aun no ha atendido (su siguiente llamada a una
// cola). En la consola lo atiende al momento, mucho antes del retrazo siguiente; aqui ese hilo puede quedarse sin CPU
// (otro retiene el turno, PC ocupado) y el retrazo se le adelantaba. Protegido por g_mqMutex
static struct { uint32_t mq = 0, thread = 0; } g_timerWake;
static void timerWakeHandledLocked() {
    if (g_timerWake.thread && g_timerWake.thread == gsched::currentKey()) g_timerWake = {};
}

// El mensaje sigue en la cola sin recoger. Con el mutex de las colas tomado
static bool queueHoldsLocked(uint8_t* rdram, uint32_t mq, uint32_t msg) {
    const int32_t valid = n64_mem_read32(rdram, (uint64_t)(mq + 0x08u)), first = n64_mem_read32(rdram, (uint64_t)(mq + 0x0Cu)),
                  count = n64_mem_read32(rdram, (uint64_t)(mq + 0x10u));
    const uint32_t messages = tlbRam((uint32_t)n64_mem_read32(rdram, (uint64_t)(mq + 0x14u)));
    if (count <= 0 || valid > count || messages < 0x80000400u || messages >= 0x80800000u) return false;
    for (int32_t i = 0; i < valid; ++i)
        if ((uint32_t)n64_mem_read32(rdram, (uint64_t)(messages + (uint32_t)((first + i) % count) * 4u)) == msg) return true;
    return false;
}

// "No se apilan retrazos sin recoger", tambien cuando los reparte el planificador del juego: a quien va atrasado no se le
// repite el mismo aviso en una cola donde ademas otro hilo espera hueco para sus respuestas. Glover pide un cuadro nuevo
// en cada retrazo mientras su hilo grafico no haya enviado el anterior; si ese hilo se retrasaba (PC ocupado) atendia
// despues varias peticiones seguidas, llenaba la cola de tareas con la de respuestas llena y todo quedaba parado
static std::set<uint32_t> g_retraceRelays;    // hilos cuyo ultimo mensaje es el retrazo del VI; con g_mqMutex
static std::set<uint32_t> g_blockSendQueues;  // colas con envios OS_MESG_BLOCK; con g_mqMutex

static void sendMesg(uint8_t* rdram, recomp_context* ctx, bool front) {
    uint32_t mq = tlbRam((uint32_t)ctx->r4);
    uint32_t msg = (uint32_t)ctx->r5;
    if (mq < 0x80000400u || mq >= 0x80800000u) { ctx->r2 = -1; return; }
    // Envio bloqueante (OS_MESG_BLOCK) a una cola llena: el hilo espera hueco, como en la consola
    const bool block = (int32_t)ctx->r6 == 1 && gsched::isGuest();
    {
        std::unique_lock<std::mutex> lk(g_mqMutex);
        timerWakeHandledLocked();
        if ((int32_t)ctx->r6 == 1) g_blockSendQueues.insert(mq);
        else if (msg >= 0x80000400u && gsched::isGuest() && g_retraceRelays.count(gsched::currentKey()) &&  // un entero puede ser una cuenta
                 g_blockSendQueues.count(mq) && queueHoldsLocked(rdram, mq, msg)) {
            ctx->r2 = 0;
            return;
        }
        bool waited = false;
        for (;;) {
            if (!waited || gsched::holds()) {
                ctx->r2 = enqueueMesgLocked(rdram, mq, msg, front);
                if (ctx->r2 == 0 || !block) break;
            }
            waited = true;
            if (g_background.load()) g_mqCv.wait(lk, [] { return !g_background.load(); });
            else gsched::waitSlice(lk, gsched::Wait::Send, mq);
        }
        if (ctx->r2 == 0) {
            QueueHistory& h = g_queueHistory[mq]; h.pulsed = false; h.sentNs = perfNowNs();
            if (gsched::active()) gsched::signal();
        }
        g_mqCv.notify_all();
        if (gsched::isGuest()) gsched::checkpoint(lk);
    }
}

extern "C" void n64_os_send_mesg(uint8_t* rdram, recomp_context* ctx) { sendMesg(rdram, ctx, false); }
extern "C" void n64_os_jam_mesg(uint8_t* rdram, recomp_context* ctx) { sendMesg(rdram, ctx, true); }

static bool postEventLocked(uint8_t* rdram, const OsEvent& ev) {
    if (ev.mq < 0x80000400u || ev.mq >= 0x80800000u || enqueueMesgLocked(rdram, ev.mq, ev.msg) != 0) return false;
    QueueHistory& h = g_queueHistory[ev.mq]; h.pulsed = false; h.sentNs = perfNowNs();
    if (gsched::active()) gsched::signal();
    return true;
}

static void deliverDeferredLocked(uint8_t* rdram) {
    for (int i = 0; i < 2; ++i) {
        if (!g_deferredEvents[i] || !postEventLocked(rdram, g_osEvents[i ? OS_EVENT_DP : OS_EVENT_SP])) continue;
        --g_deferredEvents[i];
        g_mqCv.notify_all();
    }
}

static std::map<uint32_t, uint32_t> g_siQueuesEver;  // colas que algun hilo registro para el SI -> su mensaje (g_mqMutex)
static void postOsEvent(uint8_t* rdram, int event) {
    std::unique_lock<std::mutex> lk(g_mqMutex);
    const OsEvent target = g_osEvents[event];  // como la consola: la ultima cola registrada
    const bool sent = postEventLocked(rdram, target);
    if (!sent && gsched::active() && (event == OS_EVENT_SP || event == OS_EVENT_DP) && g_osEvents[event].mq) {
        ++g_deferredEvents[event == OS_EVENT_DP ? 1 : 0];
        static int s_logs = 0;
        if (s_logs < 8) { ++s_logs; LOGI("Aviso %s aplazado: cola 0x%08X llena", event == OS_EVENT_DP ? "DP" : "SP", g_osEvents[event].mq); }
    }
    if (!sent) return;
    g_mqCv.notify_all();
    // Como la interrupcion de la consola: el hilo mas prioritario que esperaba el aviso corre antes de que siga quien lo
    // provoca. Sin esto el planificador grafico de Hybrid Heaven recogia el aviso SP que esperaba el de audio. Solo en
    // ese caso: relevar en todos los avisos frenaba a Hot Wheels (60 -> 32 FPS) y South Park (20 -> 17)
    if (gsched::active() && gsched::waiterAbove(target.mq)) {
        gsched::signal();
        gsched::checkpoint(lk);
    }
}

static void updateNativeEventsLocked() {
    const bool native = (g_viEvent.mq != 0 || g_osEvents[OS_EVENT_VI].mq != 0) && g_osEvents[OS_EVENT_SP].mq != 0;
    if (native && !g_nativeEvents.exchange(true)) LOGI("Eventos libultra activos: VI -> 0x%08X, SP -> 0x%08X", g_viEvent.mq ? g_viEvent.mq : g_osEvents[OS_EVENT_VI].mq, g_osEvents[OS_EVENT_SP].mq);
}

static std::atomic<bool> g_mapsTlb{false};  // el juego ha usado osMapTLB (ver n64_tlb_data_fault)
extern "C" void n64_on_os_set_event_mesg(uint8_t* rdram, recomp_context* ctx) {  // (evento, cola, mensaje)
    (void)rdram;
    const uint32_t event = (uint32_t)ctx->r4;
    if (event >= OS_EVENT_COUNT) {
        // Eventos que este runtime no genera (RDB 18/19...): su cola no debe recibir mensajes inventados, o el hilo que la
        // atiende (rmon de Harvest Moon, pri 149, lee un puerto de depuracion sin fin) se pone a girar y deja sin CPU al juego
        std::lock_guard<std::mutex> lk(g_mqMutex);
        g_silentQueues.insert(tlbRam((uint32_t)ctx->r5));
        return;
    }
    std::lock_guard<std::mutex> lk(g_mqMutex);
    g_osEvents[event] = { tlbRam((uint32_t)ctx->r5), (uint32_t)ctx->r6 };
    if (event == 12u /* OS_EVENT_FAULT */ && g_mapsTlb.load()) n64_data_faults = 1;
    if (event == OS_EVENT_SI) g_siQueuesEver[g_osEvents[event].mq] = g_osEvents[event].msg;
    { static int s_logs = 0; if (s_logs < 24) { ++s_logs; LOGI("osSetEventMesg evento=%u cola=0x%08X", event, (uint32_t)ctx->r5); } }
    updateNativeEventsLocked();
}

extern "C" void n64_on_os_vi_set_event(uint8_t* rdram, recomp_context* ctx) {  // (cola, mensaje, cada cuantos VBlank)
    (void)rdram;
    std::lock_guard<std::mutex> lk(g_mqMutex);
    g_viEvent = { tlbRam((uint32_t)ctx->r4), (uint32_t)ctx->r5 };
    g_viRetrace = std::max(1u, (uint32_t)ctx->r6 & 0xFFFFu);
    updateNativeEventsLocked();
}

// En la consola solo corre un hilo a la vez y manda la prioridad: quien despierta deja que antes lleguen a su
// siguiente espera los hilos mas prioritarios que esten ejecutando (p. ej. el planificador antes que el audio).
// El plazo evita bloqueos si uno de ellos no vuelve a esperar. Se llama con g_mqMutex tomado
static void yieldToHigherPriority(uint8_t* rdram, std::unique_lock<std::mutex>& lk) {
    const uint64_t limit = perfNowNs() + 4000000ull;
    while (savestate::outranked(rdram) && perfNowNs() < limit) g_mqCv.wait_for(lk, std::chrono::microseconds(200));
}

// Volver a crear una cola con un hilo esperando en ella: en la consola ese hilo queda fuera de su lista y ya no recibe
// nada (Fighter's Destiny 2 repite el arranque de los mandos; el hilo antiguo se llevaba el aviso del SI y todo paraba)
static std::map<uint32_t, uint32_t> g_queueEpoch;  // protegido por g_mqMutex
extern "C" void n64_on_os_create_mesg_queue(uint8_t* rdram, recomp_context* ctx) {  // (cola, mensajes, cuantos)
    (void)rdram;
    const uint32_t mq = tlbRam((uint32_t)ctx->r4);
    std::lock_guard<std::mutex> lk(g_mqMutex);
    if (!gsched::active() || !g_waitingQueues.count(mq)) return;
    ++g_queueEpoch[mq];
    LOGI("osCreateMesgQueue: 0x%08X vuelve a crearse con un hilo esperando; queda fuera de la cola", mq);
}

extern "C" void n64_os_recv_mesg(uint8_t* rdram, recomp_context* ctx) {
    uint32_t mq = tlbRam((uint32_t)ctx->r4);
    uint32_t msgOutPtr = tlbRam((uint32_t)ctx->r5);
    int32_t flag = (int32_t)ctx->r6;
    if (mq < 0x80000400u || mq >= 0x80800000u) { ctx->r2 = -1; return; }

    if (g_isSm64 && mq == 0x8033AF78u) {
        if ((uint32_t)n64_mem_read32(rdram, 0x8038B8B8u) != 0x8037E2C4u) restoreSm64EngineData(rdram);
        static bool s_loggedEng = false; if (!s_loggedEng) { s_loggedEng = true; LOGI("ENGINE .data restaurado: 0x8038B8B8=0x%08X", (uint32_t)n64_mem_read32(rdram, 0x8038B8B8u)); } 
    }
    if (flag == 1) {
        std::lock_guard<std::mutex> lk(g_mqMutex);
        if (g_blockingQueues.insert(mq).second) {
#ifdef N64_WINDOWS
            LOGI("osRecvMesg BLOCKING en mq=0x%08X (tid=%u); ultimas funciones: %08X %08X %08X %08X", mq, tl_threadId,
                 tl_recentFn[(tl_recentPos - 1) & 7u], tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u]);
#else
            LOGI("osRecvMesg BLOCKING en mq=0x%08X", mq);
#endif
        }
    }
    // Una cola puede vivir en la pila: solo es valido escribir en ella mientras su duenio espera
    struct WaitScope {
        uint32_t q; bool on; bool pending = false; uint64_t t0 = 0;
        WaitScope(uint32_t queue, bool active) : q(queue), on(active) { if (on) { t0 = perfNowNs(); std::lock_guard<std::mutex> lk(g_mqMutex); g_waitingQueues.insert(q); } }
        ~WaitScope() {
            if (!on) return;
            std::lock_guard<std::mutex> lk(g_mqMutex);
            auto it = g_waitingQueues.find(q); if (it != g_waitingQueues.end()) g_waitingQueues.erase(it);
            WaitPerf& p = g_waitPerf[((uint64_t)tl_threadId << 32) | q]; ++p.waits; p.pending += pending; p.ns += perfNowNs() - t0;
        }
    } waitScope(mq, flag == 1);

    uint64_t start = perfNowNs();
    std::unique_lock<std::mutex> lk(g_mqMutex);  // se libera antes de que se destruya waitScope
    struct WaitMark { bool on = false; ~WaitMark() { if (on) savestate::waitLeave(); } } waitMark;  // con el mutex aun tomado
    const uint32_t epoch = g_queueEpoch.count(mq) ? g_queueEpoch[mq] : 0u;
    timerWakeHandledLocked();
    bool siPaced = false;
    for (;;) {
        if (flag == 1 && gsched::isGuest() && epoch != (g_queueEpoch.count(mq) ? g_queueEpoch[mq] : 0u)) gsched::orphan(lk);
        // Cada acceso al SI tarda en la consola (unos 0,3 ms) y mientras corren los hilos menos prioritarios. Aqui es
        // instantaneo: un hilo de mandos que sondea sin esperar a ningun retrazo (Nightmare Creatures, prioridad 15) no
        // soltaba nunca el turno y el hilo principal (prioridad 10) no llegaba a correr. Tras 24 esperas del SI en un
        // mismo retrazo, cada una cede 1 ms. La cuenta vuelve a cero cuando el hilo se queda de verdad bloqueado (cola
        // vacia): quien atiende pedidos de otro hilo (Triple Play 2000, vibracion) no deja sin turno a nadie, y
        // frenarlo tenia el candado del SI tomado en cada retrazo, sin que el juego volviera a leer el mando
        // Varios hilos usan el SI con la misma cola de aviso, pero otro hilo registro despues la suya (Aidyn Chronicles: un
        // trabajo del hilo de pila 0x800E3A20 queda como destino del evento y el aviso nunca llegaba a la cola que esperan
        // el hilo de los mandos y el principal). Quien inicio un acceso al SI y espera en una cola que fue de SI recibe
        // su aviso aunque el evento vaya ahora a otra
        if (flag == 1 && t_siPending && g_siQueuesEver.count(mq)) {
            t_siPending = false;
            if (mq != g_osEvents[OS_EVENT_SI].mq && n64_mem_read32(rdram, (uint64_t)(mq + 0x08u)) <= 0) {
                if (msgOutPtr >= 0x80000400u && msgOutPtr < 0x80800000u) n64_mem_write32(rdram, (uint64_t)msgOutPtr, g_siQueuesEver[mq]);
                static int s_logs = 0;
                if (s_logs < 4) { ++s_logs; LOGI("Aviso del SI entregado a la cola 0x%08X (el evento iba a 0x%08X)", mq, g_osEvents[OS_EVENT_SI].mq); }
                ctx->r2 = 0;
                return;
            }
        }
        if (!siPaced && flag == 1 && t_siUser && gsched::isGuest() && mq == g_osEvents[OS_EVENT_SI].mq) {
            static thread_local uint32_t t_siTick = ~0u;
            if (t_siTick != g_vblankTick) { t_siTick = g_vblankTick; t_siCount = 0; }
            if (++t_siCount > 24u && gsched::holds()) { siPaced = true; gsched::sleep(lk, 1); continue; }
        }
        int32_t validCount = n64_mem_read32(rdram, (uint64_t)(mq + 0x08u));
        int32_t first      = n64_mem_read32(rdram, (uint64_t)(mq + 0x0Cu));
        int32_t msgCount   = n64_mem_read32(rdram, (uint64_t)(mq + 0x10u));
        uint32_t msgArr    = tlbRam((uint32_t)n64_mem_read32(rdram, (uint64_t)(mq + 0x14u)));
        if (msgCount <= 0) msgCount = 1;

        const bool scheduled = gsched::isGuest();
        // Con planificador, un hilo que espera solo recoge el mensaje cuando le toca el turno
        if (validCount > 0 && (!scheduled || flag != 1 || gsched::holds())) {
            uint32_t val = (msgArr >= 0x80000400u && msgArr < 0x80800000u)
                ? (uint32_t)n64_mem_read32(rdram, (uint64_t)(msgArr + (uint32_t)(first * 4)))
                : 0u;
            if (msgOutPtr >= 0x80000400u && msgOutPtr < 0x80800000u) {
                n64_mem_write32(rdram, (uint64_t)msgOutPtr, val);
            }
            if (scheduled) {
                if ((mq == g_viEvent.mq && val == g_viEvent.msg) || (mq == g_osEvents[OS_EVENT_VI].mq && val == g_osEvents[OS_EVENT_VI].msg))
                    g_retraceRelays.insert(gsched::currentKey());
                else g_retraceRelays.erase(gsched::currentKey());
            }
            n64_mem_write32(rdram, (uint64_t)(mq + 0x0Cu), (uint32_t)((first + 1) % msgCount));
            n64_mem_write32(rdram, (uint64_t)(mq + 0x08u), (uint32_t)(validCount - 1));
            if (flag == 1) { QueueHistory& h = g_queueHistory[mq]; h.tick = g_vblankTick; h.periodic = h.pulsed; }
            if (mq == g_timerWake.mq && !g_timerWake.thread) g_timerWake.thread = gsched::currentKey();
            deliverDeferredLocked(rdram);  // acaba de quedar un hueco
            if (gsched::active()) { gsched::signal(); if (scheduled) gsched::checkpoint(lk); }
            else if (waitMark.on) yieldToHigherPriority(rdram, lk);
            ctx->r2 = 0;
            return;
        }
        if (flag != 1) {
            // Sondeo sin bloqueo en bucle (Automobili Lamborghini): en la consola la interrupcion que llena otra cola desaloja
            // al hilo que sondea; aqui, sin este punto de relevo, esperaba los 100 ms del vigilante en cada vuelta
            if (scheduled) gsched::checkpoint(lk);
            ctx->r2 = -1; return;
        }
        auto h = g_queueHistory.find(mq);
        if (!gsched::active() && h != g_queueHistory.end() && h->second.periodic && g_vblankTick != h->second.tick && g_vblankTick - h->second.tick <= 8u) {
            if (msgOutPtr >= 0x80000400u && msgOutPtr < 0x80800000u) n64_mem_write32(rdram, (uint64_t)msgOutPtr, 0u);
            h->second.tick = g_vblankTick;
            ctx->r2 = 0;
            waitScope.pending = true;
            return;
        }
        const bool paused = g_emuPaused.load();
        if (paused) start = perfNowNs();  // la pausa no cuenta para el plazo
        const uint64_t waited = perfNowNs() - start;
        if (waited >= 5000000000ull && !gsched::active()) break;  // en la consola una espera no caduca
        // Recogida de una lectura del SI que nadie ha pedido. En la consola cada acceso al SI o al cartucho tarda, y entre
        // medias llega un retrazo en el que el hilo de los mandos vuelve a leer; aqui son instantaneos y Armorines esperaba
        // ese aviso con el candado de los mandos tomado, para siempre. Solo para un hilo que usa el SI, tras 8 retrazos
        // sin un solo acceso
        if (scheduled && t_siUser && !paused && mq == g_osEvents[OS_EVENT_SI].mq && n64_mem_read32(rdram, (uint64_t)(mq + 0x08u)) <= 0 &&
            g_vblankTick - g_siDmaTick >= 8u) {
            g_siDmaTick = g_vblankTick;
            static int s_logs = 0;
            if (s_logs < 8) { ++s_logs; LOGI("Espera del SI sin accesos en curso (cola 0x%08X): se entrega el aviso", mq); }
            if (postEventLocked(rdram, g_osEvents[OS_EVENT_SI])) continue;
        }
        if (n64_mem_read32(rdram, (uint64_t)(mq + 0x08u)) <= 0) t_siCount = 0;  // bloqueo de verdad: ver las esperas del SI
        const bool firstWait = !waitMark.on;
        savestate::waitEnter(mq, msgOutPtr, paused); waitMark.on = true;
        if (firstWait) g_mqCv.notify_all();
        if (g_background.load()) g_mqCv.wait(lk, [] { return !g_background.load(); });
        else if (scheduled) gsched::waitSlice(lk, gsched::Wait::Recv, mq);
        else g_mqCv.wait_for(lk, std::chrono::milliseconds(4));  // el plazo cubre escrituras que no pasan por send
    }
    ctx->r2 = -1;
}

// Entrega un mensaje vacio a cada cola con un hilo bloqueado y sin mensajes. `vblank` avanza el contador.
static void pulseOsEventQueues(uint8_t* rdram, bool vblank) {
    {
        std::lock_guard<std::mutex> lk(g_mqMutex);
        if (vblank) ++g_vblankTick;
        // Con planificador y eventos reales cada cola tiene remitente: un mensaje inventado rompe el juego. Vale
        // en cuanto osSetEventMesg avisa de los gestores de video o cartucho: durante el arranque, antes de que
        // el juego registre SP, un mensaje falso hacia creer terminada una carga que seguia en curso
        if (gsched::active() && (g_nativeEvents.load() || g_osEvents[OS_EVENT_VI].mq != 0 || g_osEvents[OS_EVENT_PI].mq != 0))
            { g_mqCv.notify_all(); return; }
        const uint64_t now = perfNowNs();
        for (auto it = g_waitingQueues.begin(); it != g_waitingQueues.end(); it = g_waitingQueues.upper_bound(*it)) {
            if (g_silentQueues.count(*it)) continue;
            // Una cola que el juego aun no ha creado (msgCount 0) no se puede despertar: libultra no la habria dejado esperar
            // (Aidyn Chronicles: el hilo principal pide el semaforo del gestor de DMA antes de que su hilo lo cree)
            if (n64_mem_read32(rdram, (uint64_t)(*it + 0x10u)) <= 0) continue;
            const auto h = g_queueHistory.find(*it);
            if (h != g_queueHistory.end() && h->second.sentNs && now - h->second.sentNs < 500000000ull) continue;  // tiene remitente real
            if (n64_mem_read32(rdram, (uint64_t)(*it + 0x08u)) <= 0 && enqueueMesgLocked(rdram, *it, 0) == 0) g_queueHistory[*it].pulsed = true;
        }
    }
    g_mqCv.notify_all();
}

static void flushSaves();

// ---- Temporizadores (osSetTimer) -------------------------------------------------------------
// La interrupcion de comparacion de la CPU no existe: el exportador engancha osSetTimer y un hilo entrega el
// mensaje a su hora. El tiempo del juego no avanza en pausa. Protegido por g_timerMutex (se toma antes que g_mqMutex)
struct GuestTimer { uint32_t addr, mq, msg, event; uint64_t due, interval; bool ai = false; };  // due e interval en ns de juego
static std::mutex g_timerMutex;
static std::condition_variable g_timerCv;
static std::vector<GuestTimer> g_timers;
static uint64_t g_gameTimeNs = 0;
// Un temporizador periodico de menos de un cuadro (Mace: 1 ms) vence varias veces entre retrazos y no guarda orden con
// ellos: no los retiene. Como siempre habia uno vencido, cada retrazo se retrasaba los 100 ms (3 fps y audio cortado)
static bool fastPeriodic(const GuestTimer& t) { return t.interval && t.interval < 16000000ull; }
static std::atomic<int> g_aiSlot{ -1 };  // bufer de audio en espera: 1 = lo hay, 0 = ya se dio el aviso, -1 = el juego no usa avisos
static uint64_t cyclesToNs(uint64_t cycles) { return cycles > (1ull << 50) ? (1ull << 55) : cycles * 64u / 3u; }  // 46,875 MHz

// Pone al dia el reloj del juego (con g_timerMutex tomado). Tambien antes de armar un temporizador: su plazo se contaba
// desde la ultima vuelta del hilo, que sin temporizadores duerme sin limite, y el primero nacia ya vencido (hasta 20 ms
// antes). En Donkey Kong 64 el aviso de audio de 6 ms llegaba al momento, el retrazo siguiente lo volvia a armar y el
// segundo mensaje dejaba al hilo de audio esperando para siempre una tarea que nadie habia lanzado
static std::chrono::steady_clock::time_point g_timerClock = std::chrono::steady_clock::now();
static void advanceGameTimeLocked() {
    const auto now = std::chrono::steady_clock::now();
    const uint64_t elapsed = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_timerClock).count();
    g_timerClock = now;
    if (!g_emuPaused.load()) g_gameTimeNs += std::min<uint64_t>(elapsed, 20000000ull);
}

static void timerThreadMain() {
    std::unique_lock<std::mutex> lk(g_timerMutex);
    for (;;) {
        if (g_timers.empty()) g_timerCv.wait(lk, [] { return !g_timers.empty(); });
        else g_timerCv.wait_for(lk, std::chrono::milliseconds(2));
        if (g_background.load()) { lk.unlock(); waitWhileBackground(); lk.lock(); g_timerClock = std::chrono::steady_clock::now(); }
        advanceGameTimeLocked();
        if (g_emuPaused.load()) continue;
        bool sent = false;
        for (size_t i = 0; i < g_timers.size();) {
            GuestTimer& t = g_timers[i];
            // Mientras esta armado, el enlace `next` de su OSTimer apunta a si mismo; osStopTimer lo pone a cero
            // addr = 0: aviso de la interfaz de audio o del RDP (event), que no tienen OSTimer
            const bool armed = t.addr == 0 || (uint32_t)n64_mem_read32(g_rdram, t.addr) == t.addr;
            if (armed && g_gameTimeNs < t.due) { ++i; continue; }
            if (t.ai) g_aiSlot.store(0);  // cabe otro bufer de audio
            if (armed && t.event) { g_miIntr.fetch_or(0x20u); postOsEvent(g_rdram, (int)t.event); }  // dibujo terminado
            else if (armed) {
                std::lock_guard<std::mutex> queues(g_mqMutex);
                const bool wakes = t.addr && !fastPeriodic(t) && gsched::active() && g_waitingQueues.count(t.mq);
                if (postEventLocked(g_rdram, { t.mq, t.msg })) { sent = true; if (wakes) g_timerWake = { t.mq, 0 }; }
            }
            if (armed && t.interval) { t.due = std::max(t.due + t.interval, g_gameTimeNs); ++i; continue; }
            if (armed && t.addr) { n64_mem_write32(g_rdram, t.addr, 0); n64_mem_write32(g_rdram, t.addr + 4u, 0); }
            g_timers.erase(g_timers.begin() + (std::ptrdiff_t)i);
        }
        if (sent) g_mqCv.notify_all();
    }
}

extern "C" void n64_os_set_timer(uint8_t* rdram, recomp_context* ctx) {  // (OSTimer*, countdown, interval, cola, mensaje)
    const uint32_t timer = tlbRam((uint32_t)ctx->r4);
    if (timer < 0x80000400u || timer >= 0x807FFFE0u) { ctx->r2 = -1; return; }
    auto arg = [&](uint32_t at) { return (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + at)); };
    uint64_t countdown = ((uint64_t)(uint32_t)ctx->r6 << 32) | (uint32_t)ctx->r7;
    // Una cuenta "negativa" es un calculo del juego que en la consola no se da: Cruis'n USA resta a su periodo lo que
    // tardo en llegar la lectura del mando, y tras un tiron del PC no volvia a leerlo nunca. Se dispara enseguida
    if ((int64_t)countdown < 0) countdown = 46875u;
    const uint64_t interval = ((uint64_t)arg(0x10) << 32) | arg(0x14);
    const uint32_t mq = tlbRam(arg(0x18)), msg = arg(0x1C);
    {
        std::lock_guard<std::mutex> lk(g_timerMutex);
        for (size_t i = 0; i < g_timers.size();) if (g_timers[i].addr == timer) g_timers.erase(g_timers.begin() + (std::ptrdiff_t)i); else ++i;
        // Los campos de la estructura, como los deja libultra
        n64_mem_write32(rdram, timer, timer); n64_mem_write32(rdram, timer + 4u, timer);
        n64_mem_write32(rdram, timer + 8u, (uint32_t)(interval >> 32)); n64_mem_write32(rdram, timer + 12u, (uint32_t)interval);
        n64_mem_write32(rdram, timer + 16u, (uint32_t)(countdown >> 32)); n64_mem_write32(rdram, timer + 20u, (uint32_t)countdown);
        n64_mem_write32(rdram, timer + 24u, mq); n64_mem_write32(rdram, timer + 28u, msg);
        advanceGameTimeLocked();
        if (g_timers.size() < 64)
            g_timers.push_back({ timer, mq, msg, 0, g_gameTimeNs + cyclesToNs(countdown ? countdown : interval), cyclesToNs(interval) });
    }
    g_timerCv.notify_all();
    ctx->r2 = 0;
}

// Interrupcion de la interfaz de audio. La consola admite dos buferes (el que suena y uno en espera) e interrumpe
// cuando uno empieza a sonar, porque ya cabe otro: quien lo genera al recibirla (Resident Evil 2) tiene lo que dura el
// actual para entregarlo. Avisando al terminar, cada bufer llegaba tarde y el audio se cortaba (otros juegos preguntan
// cuanto queda y no registran el aviso). Un bufer entregado tarde no corre el calendario: el aviso siguiente se
// adelanta hasta recuperar el retraso, que mientras tanto absorbe el colchon de salida (con buferes de 9 ms, cada
// tropiezo se perdia para siempre y faltaba un 9 % de las muestras). Tras una parada larga se empieza de nuevo
static void scheduleAiInterrupt(uint32_t bytes, uint32_t rate) {
    if (!gsched::active() || !bytes || !rate) return;
    OsEvent event;
    { std::lock_guard<std::mutex> lk(g_mqMutex); event = g_osEvents[OS_EVENT_AI]; }
    if (!event.mq) return;
    {
        std::lock_guard<std::mutex> lk(g_timerMutex);
        static uint64_t s_end = 0;  // en tiempo de juego
        const uint64_t starts = g_gameTimeNs > s_end + 100000000ull ? g_gameTimeNs : s_end;
        s_end = starts + (uint64_t)(bytes / 4u) * 1000000000ull / rate;
        if (g_timers.size() < 64) g_timers.push_back({ 0, event.mq, event.msg, 0, starts, 0, true });
        g_aiSlot.store(1);
    }
    g_timerCv.notify_all();
}

// Fin de la lectura de mandos (osContStartReadData) en la cola `mq`, unos 2-4 ms despues. false: avisar ya
static uint32_t siEventMessage(uint32_t mq) {
    std::lock_guard<std::mutex> lk(g_mqMutex);
    return g_osEvents[OS_EVENT_SI].mq == mq ? g_osEvents[OS_EVENT_SI].msg : 0u;
}

static bool scheduleSiMessage(uint32_t mq, uint32_t message) {
    if (!gsched::active() || !g_nativeEvents.load() || !mq) return false;
    {
        std::lock_guard<std::mutex> lk(g_timerMutex);
        if (g_timers.size() >= 64) return false;
        g_timers.push_back({ 0, mq, message, 0, g_gameTimeNs + 3000000ull, 0 });
    }
    g_timerCv.notify_all();
    return true;
}

// El RDP tarda: el aviso de dibujo terminado no puede llegar antes de que siga el hilo que envio la tarea. Top Gear
// Hyper-Bike marca "dibujo en curso" despues de osSpTaskStartGo y quien recibe el aviso borra la marca: entregado al
// instante la borraba antes de que se pusiera y el juego esperaba para siempre. Llega unos milisegundos despues
static void scheduleDpInterrupt(uint8_t* rdram) {
    if (gsched::active() && g_nativeEvents.load()) {
        std::unique_lock<std::mutex> lk(g_timerMutex);
        if (g_timers.size() < 64) {
            // Varias listas en un mismo retrazo (Wipeout 64 reparte cada cuadro en unas siete): las siguientes a la
            // primera son trozos pequenos y con 4 ms cada una el cuadro no cabia en su tiempo (21 fps en vez de 30)
            static uint32_t s_dpTick = ~0u;  // protegido por g_timerMutex
            const uint64_t delay = s_dpTick == g_vblankTick ? 500000ull : 4000000ull;
            s_dpTick = g_vblankTick;
            g_timers.push_back({ 0, 0, 0, (uint32_t)OS_EVENT_DP, g_gameTimeNs + delay, 0 });
            lk.unlock();
            g_timerCv.notify_all();
            return;
        }
    }
    g_miIntr.fetch_or(0x20u); postOsEvent(rdram, OS_EVENT_DP);
}

// Un temporizador del juego ya vencido y sin entregar, o su aviso sin atender (como mucho 100 ms de espera)
static bool timerPending() {
    {
        std::lock_guard<std::mutex> lk(g_timerMutex);
        advanceGameTimeLocked();
        for (const GuestTimer& t : g_timers)
            if (t.addr && !fastPeriodic(t) && t.due <= g_gameTimeNs && (uint32_t)n64_mem_read32(g_rdram, t.addr) == t.addr) return true;
    }
    std::lock_guard<std::mutex> lk(g_mqMutex);
    return g_timerWake.mq != 0;
}

// El gestor de video espera en su cola y aun no ha recogido el retrazo anterior. En la consola la interrupcion lo atiende
// al momento; aqui, sin CPU, se le juntaban varios y el juego los procesaba seguidos. Con el mutex de las colas tomado
static bool retraceUntakenLocked(uint8_t* rdram, const OsEvent& vi) {
    return gsched::active() && g_waitingQueues.count(vi.mq) && queueHoldsLocked(rdram, vi.mq, vi.msg);
}

// Reloj de VBlank independiente del dibujado: 60 Hz sobre un calendario fijo
static void vblankThreadMain() {
    const std::chrono::nanoseconds period(16666667);
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        if (g_background.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));  // los hilos del juego acaban lo que tenian
            flushSaves();
            waitWhileBackground();
        }
        next += period;
        const auto now = std::chrono::steady_clock::now();
        if (next + period * 4 < now) next = now;  // tras una pausa larga no soltar una rafaga
        std::this_thread::sleep_until(next);
        // El retrazo va detras de los avisos de temporizador que ya debian haber llegado (ver timerPending)
        for (int ms = 0; timerPending(); ++ms) {
            if (ms >= 100) { std::lock_guard<std::mutex> lk(g_mqMutex); g_timerWake = {}; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        bool tick = !g_emuPaused.load();
        if (!tick && g_stepVblanks.load() > 0) {
            std::lock_guard<std::mutex> lk(g_mqMutex);
            refreshQueueClockLocked();
            tick = true;
        }
        if (tick) {
            if (g_dpCountdown.load() > 0 && --g_dpCountdown == 0)
                for (uint32_t pending = g_dpPending.exchange(0); pending > 0; --pending) {
                    g_miIntr.fetch_or(0x20u); postOsEvent(g_rdram, OS_EVENT_DP);
                }
            g_miIntr.fetch_or(0x08u);
            static uint32_t s_retrace = 0;
            {
                std::lock_guard<std::mutex> lk(g_mqMutex);
                deliverDeferredLocked(g_rdram);  // antes de que el retrazo ocupe el hueco
                // Con el planificador, el VBlank llega como en la consola a la cola del gestor de video de libultra:
                // el cambia de framebuffer (algunos juegos esperan a verlo) y avisa al juego. Sin gestor, o en
                // los proyectos antiguos, el aviso va directo a la cola de osViSetEvent
                if ((gsched::active() || n64_libultra_by_sig) && g_osEvents[OS_EVENT_VI].mq != 0) {
                    if (!retraceUntakenLocked(g_rdram, g_osEvents[OS_EVENT_VI])) postEventLocked(g_rdram, g_osEvents[OS_EVENT_VI]);
                }
                else if (++s_retrace >= g_viRetrace) { s_retrace = 0; postEventLocked(g_rdram, g_viEvent); }
            }
            pulseOsEventQueues(g_rdram, true);  // avisa tambien a quien espera (colas sin remitente, p. ej. temporizadores)
            if (g_stepVblanks.load() > 0) --g_stepVblanks;
            gameshark::apply(g_rdram);  // trucos activos, una vez por retrazo como el GameShark
        }
        gsched::watchdog();
        static uint32_t s_flush = 0;
        if (++s_flush >= 30) { s_flush = 0; flushSaves(); }
    }
}
extern "C" void n64_on_os_start_thread(uint8_t* rdram, uint32_t tAddr) {
    (void)rdram;
    OsThreadInfo info{};
    bool shouldLaunch = false;
    {
        std::lock_guard<std::mutex> lk(g_osThreadMutex);
        auto it = g_osThreads.find(tAddr & 0x007FFFFFu);
        if (it != g_osThreads.end() && !it->second.started) {
            it->second.started = true;
            info = it->second;
            shouldLaunch = true;
        }
    }
    if (shouldLaunch) {
        std::thread(runOsThreadEntry, tAddr & 0x007FFFFFu, info.id, info.entry, info.arg, info.sp).detach();
    }
}

// ---- Hilos de libultra con planificador (ganchos que sustituyen a la funcion original) --------
extern "C" void n64_os_start_thread(uint8_t* rdram, recomp_context* ctx) {  // (OSThread*)
    const uint32_t thread = tlbRam((uint32_t)ctx->r4);
    if (thread < 0x80000400u || thread >= 0x807FFFE0u || !gsched::active()) return;
    const uint32_t key = thread & 0x007FFFFFu;
    detectTlbDemand();
    OsThreadInfo info{};
    {
        std::lock_guard<std::mutex> lk(g_osThreadMutex);
        auto it = g_osThreads.find(key);
        if (it == g_osThreads.end()) { LOGE("osStartThread: hilo 0x%08X sin crear", thread); return; }
        info = it->second;
    }
    std::unique_lock<std::mutex> lk(g_mqMutex);
    n64_mem_write16(rdram, thread + 0x10u, 2u);  // OS_STATE_RUNNABLE
    if (gsched::start(key, (uint32_t)ctx->r4)) std::thread(runOsThreadEntry, key, info.id, info.entry, info.arg, info.sp).detach();
    gsched::signal();
    if (gsched::isGuest()) { gsched::checkpoint(lk); return; }
    // Desde el arranque (todavia sin hilo actual) libultra despacha y no vuelve nunca. Si volviera, el codigo de arranque
    // se repetiria creando los hilos sin fin (Mario Tennis, cuyo descompresor llama al juego con `j`)
    if (t_bootContext) { lk.unlock(); leaveBootContext(); }
}

extern "C" void n64_os_set_thread_pri(uint8_t* rdram, recomp_context* ctx) {  // (OSThread* o NULL, prioridad)
    uint32_t thread = tlbRam((uint32_t)ctx->r4);
    std::unique_lock<std::mutex> lk(g_mqMutex);
    if (!thread && gsched::currentKey()) thread = 0x80000000u | gsched::currentKey();
    if (thread < 0x80000400u || thread >= 0x807FFFE0u) return;
    n64_mem_write32(rdram, thread + 4u, (uint32_t)ctx->r5);
    if (!gsched::active()) return;
    gsched::signal();
    if (gsched::isGuest()) gsched::checkpoint(lk);
}

extern "C" void n64_os_stop_thread(uint8_t* rdram, recomp_context* ctx) {  // (OSThread* o NULL)
    uint32_t thread = tlbRam((uint32_t)ctx->r4);
    if (!thread && gsched::currentKey()) thread = 0x80000000u | gsched::currentKey();
    if (thread < 0x80000400u || thread >= 0x807FFFE0u || !gsched::active()) return;
    std::unique_lock<std::mutex> lk(g_mqMutex);
    n64_mem_write16(rdram, thread + 0x10u, 1u);  // OS_STATE_STOPPED
    gsched::stop(lk, thread & 0x007FFFFFu);
    gsched::signal();
}

extern "C" void n64_os_destroy_thread(uint8_t* rdram, recomp_context* ctx) {  // (OSThread* o NULL)
    uint32_t thread = tlbRam((uint32_t)ctx->r4);
    if (!thread && gsched::currentKey()) thread = 0x80000000u | gsched::currentKey();
    if (thread < 0x80000400u || thread >= 0x807FFFE0u || !gsched::active()) return;
    const uint32_t key = thread & 0x007FFFFFu;
    std::unique_lock<std::mutex> lk(g_mqMutex);
    if (key == gsched::currentKey()) { n64_mem_write16(rdram, thread + 0x10u, 4u); savestate::threadEnd(); }  // OS_STATE_RUNNING
    gsched::destroy(lk, key);
    gsched::signal();
}

// __osDisableInt / __osRestoreInt: se siguen ejecutando (llevan el registro Status), pero el planificador necesita
// saberlo: en la consola nadie quita el turno a un hilo con las interrupciones desactivadas. Resident Evil 2 lanza la
// tarea grafica dentro de una de esas secciones y apunta despues quien espera su final
static thread_local bool t_intDisabledByHook = false;
extern "C" void n64_on_os_disable_int(uint8_t* rdram, recomp_context* ctx) { (void)rdram; ctx->r2 = gsched::interruptsEnabled() ? 1 : 0; t_intDisabledByHook = true; gsched::interrupts(false); }
// Si el juego trae un __osDisableInt que el exportador no engancha, el Status que devuelve (IE a 0 en el contexto recompilado) llega aqui como
// "las interrupciones estaban apagadas" y el hilo se quedaba sin interrupciones para siempre: osStartThread no cedia el turno al hilo
// recien creado y mas prioritario (Aidyn Chronicles pedia el semaforo del gestor de DMA antes de que su hilo lo creara). Solo se
// apagan al restaurar si el apagado paso por el gancho
extern "C" void n64_on_os_restore_int(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const bool on = (ctx->r4 & 1) != 0;
    if (on || t_intDisabledByHook) gsched::interrupts(on);
    if (on) t_intDisabledByHook = false;
}
// osSetIntMask(mascara): OS_IM_NONE (solo el bit IE) deja a nadie interrumpir al hilo. La libreria de audio protege con el sus
// listas de eventos; si el planificador cedia el turno ahi dentro, otro hilo cambiaba la lista a medias y un nodo acababa
// apuntandose a si mismo (el hilo de audio de los juegos de Acclaim giraba para siempre)
extern "C" void n64_on_os_set_int_mask(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const uint32_t mask = (uint32_t)ctx->r4;
    gsched::interrupts((mask & 1u) != 0u && (mask & 0x003FFF00u) != 0u);
}

// osGetThreadPri / osGetThreadId con NULL: "el hilo actual". Sin esto leian __osRunningThread, que aqui nadie
// actualiza, y Donkey Kong 64 "restauraba" una prioridad basura que dejaba sin turno al audio
extern "C" void n64_on_os_get_thread(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    if ((uint32_t)ctx->r4 == 0 && gsched::currentKey()) ctx->r4 = (int32_t)(0x80000000u | gsched::currentKey());
}

extern "C" void n64_os_yield_thread(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram; (void)ctx;
    std::unique_lock<std::mutex> lk(g_mqMutex);
    gsched::yield(lk);
}

// osYieldThread de un modulo USO: 1080 Snowboarding espera dandole vueltas (cerca de un millon por segundo). Tomar el
// candado en cada una retrasaba la entrega de los eventos (huecos de audio): solo una de cada 64 pasa por el planificador
extern "C" void n64_os_yield_module(uint8_t* rdram, recomp_context* ctx) {
    static thread_local uint32_t t_yields = 0;
    if ((++t_yields & 63u) != 0u) { n64_spin_yield(); return; }
    n64_os_yield_thread(rdram, ctx);
}

// __f_to_ll de libultra (float -> entero de 64 bits en v0:v1): el recompilador no traduce trunc.l.s
extern "C" void n64_f_to_ll(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const float f = ctx->f12.fl;
    const int64_t value = (f > -9.2e18f && f < 9.2e18f) ? (int64_t)f : 0;
    ctx->r2 = (int32_t)(value >> 32);
    ctx->r3 = (int32_t)value;
}

extern "C" void n64_os_get_count(uint8_t* rdram, recomp_context* ctx) {  // registro Count: 46,875 MHz
    (void)rdram;
    // En la consola el juego arranca con el contador ya avanzado (IPL3 copia y comprueba el cartucho). Sin ese
    // margen osContInit espera medio segundo y Resident Evil 2 busca el mando antes de que termine
    static const uint64_t s_start = perfNowNs() - 600000000ull;
    ctx->r2 = (int32_t)(uint32_t)((perfNowNs() - s_start) * 3u / 64u);
}

extern "C" {
    int32_t* section_addresses = g_section_addresses;
    // El bit FR (26) no cambia nada aqui: el codigo recompilado guarda siempre $f(n) impar en la mitad alta de $f(n-1), que
    // para numeros de 32 bits es un hueco propio igual que con FR=1 (Battle for Naboo lo activa en su producto de matrices)
    // Con n64_fpu_fr1 = 2 si cambia: el hilo que no lo activa sigue con FR=0, donde `mtc1 $zero, $f1` borra la mitad alta de
    // $f0 (_getRate de libultra; con FR=1 quedaba basura y Battlezone se colgaba en un bucle sin fin al pulsar Start)
    void cop0_status_write(recomp_context* ctx, gpr value) {
        if (!ctx) return;
        ctx->status_reg = (uint32_t)value;
        if (n64_fpu_fr1 == 2u) setFloatMode(*ctx, (ctx->status_reg & 0x04000000u) != 0);
    }
    gpr cop0_status_read(recomp_context* ctx) { return ctx ? (gpr)ctx->status_reg : 0; }
    void switch_error(const char* f, uint32_t v, uint32_t j) { LOGE("switch_error %s 0x%08X 0x%08X", f ? f : "?", v, j); }
#ifdef N64_WINDOWS
    void do_break(uint32_t v) {
        LOGE("do_break 0x%08X (tid=%u); ultimas funciones: %08X %08X %08X %08X", v, tl_threadId,
             tl_recentFn[(tl_recentPos - 1) & 7u], tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u]);
    }
#else
    void do_break(uint32_t v) { LOGE("do_break 0x%08X", v); }
#endif
    // `syscall` dentro de codigo recompilado: es un salto sin retorno, lo atiende el manejador del juego
    void recomp_syscall_handler(uint8_t* r, recomp_context* c, int32_t v) { n64_interp_call(r, c, (uint32_t)v); }
extern "C" void n64_log_jalr(uint32_t vram, int found) {
    // Llamada indirecta a una direccion sin funcion recompilada ni codigo que interpretar: registrar una vez
    if (!found) {
        static std::mutex s_mu; static std::set<uint32_t> s_missing; std::lock_guard<std::mutex> lk(s_mu);
        if (s_missing.size() < 64 && s_missing.insert(vram).second) {
#ifdef N64_WINDOWS
            LOGE("LOOKUP sin funcion: 0x%08X (tid=%u); ultimas funciones: %08X %08X %08X %08X", vram, tl_threadId,
                 tl_recentFn[(tl_recentPos - 1) & 7u], tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u]);
#else
            LOGE("LOOKUP sin funcion: 0x%08X (tid=%u)", vram, tl_threadId);
#endif
        }
    }
    static int s_j = 0;
    if (g_isSm64 && g_dmaCount.load() >= 22 && s_j < 20) { ++s_j;
        if (vram == 0u) { restoreSm64EngineData(g_rdram); } uint32_t spc = (uint32_t)n64_mem_read32(g_rdram, 0x8038BE28u); uint32_t scmd = (spc >= 0x80000400u && spc < 0x80800000u) ? (uint32_t)(uint8_t)n64_mem_read8(g_rdram, spc) : 0xFFu; LOGI("JALR #%d: target=0x%08X caller=0x%08X pc=0x%08X cmd=0x%02X", s_j, vram, g_lastFuncCall.load(), spc, scmd);
    }
}
void n64_missing_func_stub(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    static int s_miss = 0;
    if (++s_miss <= 25) LOGI("LOOKUP_FUNC fallback #%d -> r2=1 (t5Fn=0x%08X)", s_miss, g_lastThread5Fn.load());
    ctx->r2 = 1;
}
    // `j self` del juego (el bucle ocioso de un hilo que baja su prioridad a 0, o la espera final del arranque): en la
    // consola no termina nunca. Si volvia tras la pausa, la ejecucion caia en el codigo que sigue en memoria, que suele
    // ser el cuerpo del hilo siguiente: el hilo ocioso repetia la inicializacion del audio, el reproductor se anadia dos
    // veces a su propia lista y esta quedaba ciclica (el hilo de audio de NTIE, NWIE y NWWE giraba para siempre)
    void pause_self(uint8_t* r) {
        (void)r;
        for (;;) {
            if (g_background.load()) waitWhileBackground();
            else if (gsched::isGuest()) {  // bucle ocioso: no retiene el turno
                std::unique_lock<std::mutex> lk(g_mqMutex);
                gsched::sleep(lk, 16);
            }
            else std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }
}

static uint32_t readBE32(const uint8_t* p) {
    return ((uint32_t)(*(p + 0)) << 24) | ((uint32_t)(*(p + 1)) << 16) | ((uint32_t)(*(p + 2)) << 8) | (uint32_t)(*(p + 3));
}


static uint32_t g_piDramAddr = 0;
static uint32_t g_piCartAddr = 0;
static uint32_t g_siDramAddr = 0;
static uint32_t g_viScanline = 0;

// ---- TLB (HLE de osMapTLB / osUnmapTLB / osUnmapTLBAll / __osProbeTLB) ----------------------
extern "C" { N64TlbPage g_n64TlbPages[N64_TLB_PAGES]; uint32_t g_n64TlbUsed = 0, g_n64TlbLast = 0; }

static void setTlbEntry(uint32_t index, uint32_t pageMask, uint32_t vaddr, uint32_t evenPaddr, uint32_t oddPaddr) {
    if (index >= N64_TLB_PAGES / 2) return;
    const uint32_t span = pageMask | 0x1FFFu, size = (span + 1u) >> 1, base = vaddr & ~span;
    const uint32_t paddr[2] = { evenPaddr, oddPaddr };
    for (uint32_t half = 0; half < 2; ++half)  // paddr -1 = pagina no valida
        g_n64TlbPages[index * 2 + half] = { base + half * size, paddr[half] == 0xFFFFFFFFu ? 0u : size, paddr[half] };
    g_n64TlbUsed = std::max(g_n64TlbUsed, index * 2 + 2);
}

// __osFaultedThread: se localiza en el manejador de excepciones de libultra (vector 0x80000180: lui k0 / addiu k0 /
// jr k0), donde hace `sw k0, __osFaultedThread` justo antes de marcar el hilo como detenido y con fallo
static uint32_t findFaultedThreadVar(const uint8_t* rdram) {
    auto word = [rdram](uint32_t p) { return *(const uint32_t*)(rdram + p); };
    if ((word(0x180) & 0xFFFF0000u) != 0x3C1A0000u || (word(0x184) & 0xFFFF0000u) != 0x275A0000u) return 0;
    const uint32_t handler = n64_vaddr_to_paddr((word(0x180) << 16) + (uint32_t)(int32_t)(int16_t)word(0x184)) & 0x1FFFFFFFu;
    for (uint32_t p = handler; p < handler + 0x1000u && p + 16u <= 0x00800000u; p += 4) {
        if ((word(p) & 0xFFFF0000u) == 0x3C010000u && (word(p + 4) & 0xFFFF0000u) == 0xAC3A0000u &&
            word(p + 8) == 0x24090001u && word(p + 12) == 0xA7490010u)
            return (word(p) << 16) + (uint32_t)(int32_t)(int16_t)word(p + 4);
    }
    return 0;
}

// Carga del codigo sin recompilar en una pagina que la TLB no cubre: paginacion bajo demanda (NFL Quarterback Club 2001
// lee sus archivos proyectados en memoria virtual). Hace lo que __osException: anota el fallo en el OSThread, avisa a
// OS_EVENT_FAULT y detiene el hilo hasta que el gestor de memoria del juego cargue la pagina y lo reanude
static std::atomic<bool> g_interpWritesTlb{false};
static void raiseTlbFault(uint8_t* rdram, uint32_t vaddr) {
    constexpr int OS_EVENT_FAULT = 12;
    static std::atomic<uint32_t> s_var{0};
    uint32_t var = s_var.load(std::memory_order_relaxed);
    if (!var) s_var.store(var = findFaultedThreadVar(rdram), std::memory_order_relaxed);
    if (var < 0x80000400u || var >= 0x80800000u) return;
    std::unique_lock<std::mutex> lk(g_mqMutex);
    if (!g_osEvents[OS_EVENT_FAULT].mq) return;
    const uint32_t key = gsched::currentKey(), thread = 0x80000000u | key;
    n64_mem_write32(rdram, var, thread);
    n64_mem_write32(rdram, thread + 0x120u, 2u << 2);  // Cause: TLBL
    n64_mem_write32(rdram, thread + 0x124u, vaddr);    // BadVAddr
    n64_mem_write16(rdram, thread + 0x10u, 1u);        // OS_STATE_STOPPED
    n64_mem_write16(rdram, thread + 0x12u, 2u);        // OS_FLAG_FAULT
    if (!postEventLocked(rdram, g_osEvents[OS_EVENT_FAULT])) { n64_mem_write16(rdram, thread + 0x10u, 2u); return; }
    static int s_logs = 0;
    if (s_logs < 8) { ++s_logs; LOGI("Fallo de TLB en 0x%08X: lo resuelve el juego", vaddr); }
    g_mqCv.notify_all();
    gsched::stop(lk, key);  // vuelve cuando el gestor llama a osStartThread
}

extern "C" void n64_tlb_fault(uint8_t* rdram, uint32_t vaddr) {
    if (!g_interpWritesTlb.load(std::memory_order_relaxed) || !gsched::isGuest()) return;
    raiseTlbFault(rdram, vaddr);
}
extern "C" { uint32_t n64_data_faults = 0; }
extern "C" uint32_t n64_tlb_data_fault(uint32_t vaddr) {
    static thread_local bool t_inside = false;  // el propio aviso lee memoria del juego
    if (t_inside || !gsched::isGuest()) return 0xFFFFFFFFu;
    t_inside = true;
    raiseTlbFault(g_rdram, vaddr);
    t_inside = false;
    return n64_tlb_lookup(vaddr);
}

// tlbwi / tlbwr y tlbp ejecutados por el interprete (el osMapTLB del codigo sin recompilar, Acclaim), con los
// registros de CP0 tal como quedan en la consola
// Entradas que el juego escribio con tlbwi / tlbwr, tambien las invalidas (un refill propio deja una entrada sin pagina y el
// pager la busca despues con tlbp para escribirla en su sitio: Indiana Jones)
// El juego escribe la TLB por su cuenta y tiene su propio refill. Se mira al escribirla y al crear hilos: Battle for Naboo
// escribe su unica entrada fija antes de instalar los vectores
static void detectTlbDemand() {
    if (n64_tlb_demand || !g_rdram || !g_interpWritesTlb.load(std::memory_order_relaxed)) return;
    const uint32_t* vectors = (const uint32_t*)g_rdram;  // libultra pone el mismo salto en los dos vectores; quien pagina, no
    // Con los dos saltos iguales solo lo delata que escriba con `tlbwr` (Conker pagina desde su manejador unico)
    if ((vectors[0] >> 16) != 0x3C1Au || (!n64_tlb_random_used && vectors[0] == vectors[0x60] && vectors[1] == vectors[0x61])) return;
    n64_tlb_demand = 1;
    LOGI("TLB: el juego trae sus paginas con su propio refill (%08X %08X)", vectors[0], vectors[1]);
}
struct TlbShadow { uint32_t hi = 0, mask = 0; bool used = false; };
static TlbShadow g_tlbShadow[64];
extern "C" void n64_tlb_write(uint32_t index, uint32_t pageMask, uint32_t entryHi, uint32_t lo0, uint32_t lo1) {
    g_interpWritesTlb.store(true, std::memory_order_relaxed);
    detectTlbDemand();
    if (index < 64u) g_tlbShadow[index] = { entryHi & 0xFFFFE000u, pageMask, true };
    auto paddr = [](uint32_t lo) { return (lo & 2u) ? (lo >> 6) << 12 : 0xFFFFFFFFu; };  // bit 1: pagina valida
    setTlbEntry(index, pageMask, entryHi, paddr(lo0), paddr(lo1));
    static int s_logs = 0;
    if ((lo0 | lo1) & 2u) if (s_logs < 12) { ++s_logs; LOGI("TLB escrita #%u: vaddr=0x%08X mascara=0x%X lo0=0x%08X lo1=0x%08X", index, entryHi, pageMask, lo0, lo1); }
}
extern "C" uint32_t n64_tlb_probe(uint32_t entryHi) {  // indice de la entrada que cubre la pagina, o el bit 31
    for (uint32_t i = 0; i < 64u; ++i)
        if (g_tlbShadow[i].used && ((entryHi ^ g_tlbShadow[i].hi) & 0xFFFFE000u & ~g_tlbShadow[i].mask) == 0u) return i;
    for (uint32_t i = 0; i + 1 < g_n64TlbUsed; i += 2)
        for (uint32_t half = 0; half < 2; ++half)
            if ((entryHi & 0xFFFFE000u) - g_n64TlbPages[i + half].start < g_n64TlbPages[i + half].size) return i / 2;
    return 0x80000000u;
}

extern "C" void n64_os_map_tlb(uint8_t* rdram, recomp_context* ctx) {  // (index, pageMask, vaddr, even, odd, asid)
    const uint32_t index = (uint32_t)ctx->r4, mask = (uint32_t)ctx->r5, vaddr = (uint32_t)ctx->r6, even = (uint32_t)ctx->r7;
    const uint32_t odd = (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10));
    setTlbEntry(index, mask, vaddr, even, odd);
    static int s_logs = 0;
    if (s_logs < 12) { ++s_logs; LOGI("TLB map #%u: vaddr=0x%08X mascara=0x%X par=0x%08X impar=0x%08X", index, vaddr, mask, even, odd); }
    g_mapsTlb.store(true);
    if (g_osEvents[12].mq) n64_data_faults = 1;
}

extern "C" void n64_os_unmap_tlb(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const uint32_t index = (uint32_t)ctx->r4;
    if (index < 64u) g_tlbShadow[index].used = false;
    if (index < N64_TLB_PAGES / 2) g_n64TlbPages[index * 2].size = g_n64TlbPages[index * 2 + 1].size = 0;
}

extern "C" void n64_os_unmap_tlb_range(uint8_t* rdram, recomp_context* ctx) {  // (primera, ultima) entradas, ambas incluidas
    (void)rdram;
    const uint32_t first = (uint32_t)ctx->r4, last = (uint32_t)ctx->r5;
    for (uint32_t index = first; index <= last && index < N64_TLB_PAGES / 2; ++index) {
        if (index < 64u) g_tlbShadow[index].used = false;
        g_n64TlbPages[index * 2].size = g_n64TlbPages[index * 2 + 1].size = 0;
    }
}

extern "C" void n64_os_unmap_tlb_all(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram; (void)ctx;
#ifdef N64_WINDOWS
    LOGI("osUnmapTLBAll (%u paginas); ultimas funciones: %08X %08X %08X %08X", g_n64TlbUsed, tl_recentFn[(tl_recentPos - 1) & 7u],
         tl_recentFn[(tl_recentPos - 2) & 7u], tl_recentFn[(tl_recentPos - 3) & 7u], tl_recentFn[(tl_recentPos - 4) & 7u]);
#else
    LOGI("osUnmapTLBAll (%u paginas)", g_n64TlbUsed);
#endif
    // El bucle baja hasta la entrada 1 (`bne`): la 0 sigue en la consola. Con los juegos que escriben la TLB por su cuenta es el
    // mapa fijo de su codigo (Battle for Naboo: 0x40000000 -> RAM; borrarla detenia el juego)
    const TlbShadow first = g_tlbShadow[0];
    const N64TlbPage keep[2] = { g_n64TlbPages[0], g_n64TlbPages[1] };
    g_n64TlbUsed = 0;
    for (TlbShadow& e : g_tlbShadow) e.used = false;
    std::memset(g_n64TlbPages, 0, sizeof(g_n64TlbPages));
    if (first.used) { g_tlbShadow[0] = first; g_n64TlbPages[0] = keep[0]; g_n64TlbPages[1] = keep[1]; g_n64TlbUsed = 2; }
}

extern "C" void n64_os_probe_tlb(uint8_t* rdram, recomp_context* ctx) {  // direccion fisica, o -1
    (void)rdram;
    const uint32_t vaddr = (uint32_t)ctx->r4;
    if (vaddr >= 0x80000000u && vaddr < 0xC0000000u) { ctx->r2 = (int64_t)(int32_t)(vaddr & 0x1FFFFFFFu); return; }
    ctx->r2 = (int64_t)(int32_t)n64_tlb_lookup(vaddr);
}

extern "C" void n64_mmio_init(const uint8_t* romData, size_t romSize, uint8_t* rdram) {
    (void)rdram;
    if (romData && romSize > 0) g_romCopy.assign(romData, romData + romSize);
}

// Reloj de video (NTSC o PAL segun el pais de la ROM), del que sale la frecuencia de audio
static uint32_t videoClock() {
    const bool pal = g_romCopy.size() > 0x3E && g_romCopy[0x3E] != 0 && std::strchr("DFIPSUXY", g_romCopy[0x3E]) != nullptr;
    return pal ? 49656530u : 48681812u;
}
static std::atomic<uint32_t> g_aiRate{ 0 }, g_aiControl{ 0 };
static void setAudioRate(uint32_t hz) { g_aiRate = hz; audio_out_set_rate(hz); LOGI("AI: frecuencia %u Hz", hz); }

extern "C" void n64_os_ai_set_frequency(uint8_t* rdram, recomp_context* ctx) {  // (Hz) -> frecuencia real
    (void)rdram;
    const uint32_t wanted = std::max(1u, (uint32_t)ctx->r4);
    const uint32_t divider = std::max(1u, (videoClock() + wanted / 2) / wanted);
    setAudioRate(videoClock() / divider);
    ctx->r2 = (int32_t)(videoClock() / divider);
}

// AI_LEN en la consola es lo que queda del bufer que suena, sin contar el que espera. Aqui se mide toda la cola del
// altavoz: se descuenta el ultimo entregado si aun hay algo por delante. Contandolo, Star Soldier (entrega y despues
// pregunta) se creia siempre servido, generaba su minimo (1056 muestras cada dos retrazos, menos que las 1067 que
// suenan) y el audio tenia huecos constantes. Nunca mas que el bufer mas grande entregado: un juego que resta esto al
// tamano de su cuadro podia quedar en negativo y mudo para siempre (Mike Piazza)
//
// Quien pregunta nada mas entregar (GoldenEye) tiene ese bufer esperando, no sonando: se descuenta siempre. Sin esto, con
// menos que el colchon por delante se le contaba el recien entregado, se creia servido y se quedaba con la cola casi vacia:
// cualquier retraso dejaba el altavoz sin muestras (~60 ms de silencio con el rearranque del colchon)
static std::atomic<uint32_t> g_aiLargest{ 0 }, g_aiLast{ 0 };
static std::atomic<uint64_t> g_aiPushNs{ 0 };
static void noteAiBuffer(uint32_t len) {
    if (!len) return;
    g_aiPushNs.store(perfNowNs(), std::memory_order_relaxed);
    g_aiLast.store(len, std::memory_order_relaxed);
    if (len > g_aiLargest.load(std::memory_order_relaxed)) g_aiLargest.store(len, std::memory_order_relaxed);
}
static uint32_t aiRemaining() {
    uint32_t pending = audio_out_pending_bytes();
    const uint32_t largest = g_aiLargest.load(std::memory_order_relaxed), last = g_aiLast.load(std::memory_order_relaxed);
    if (pending > last) pending -= last;
    else if (perfNowNs() - g_aiPushNs.load(std::memory_order_relaxed) < 2000000ull) pending = 0;
    return largest && pending > largest ? largest : pending;
}

extern "C" void n64_os_ai_set_next_buffer(uint8_t* rdram, recomp_context* ctx) {  // (buf, size) -> 0 o -1 si la cola esta llena
    (void)rdram;
    const uint32_t vaddr = (uint32_t)ctx->r4;
    // Un tamano negativo (el juego resta la cola acumulada al objetivo y se pasa) no es un buffer: con la mascara llenaria la cola de basura y alimentaria el error
    if ((uint32_t)ctx->r5 & 0xFFFC0000u) { ctx->r2 = 0; return; }
    const uint32_t len = (uint32_t)ctx->r5 & 0x3FFF8u;
    if (audio_out_pending_bytes() >= 32768u) { ctx->r2 = -1; return; }
    noteAiBuffer(len);
    if (len > 0u) {
        const uint32_t paddr = (vaddr >= 0x80000000u && vaddr < 0xC0000000u) ? (vaddr & 0x007FFFFFu) : (n64_tlb_lookup(vaddr) & 0x007FFFFFu);
        audio_out_push(g_rdram, paddr, len);
        scheduleAiInterrupt(len, g_aiRate);
    }
    ctx->r2 = 0;
}

extern "C" void n64_os_ai_device_busy(uint8_t* rdram, recomp_context* ctx) {  // __osAiDeviceBusy: 1 si el FIFO del AI esta lleno
    (void)rdram;
    ctx->r2 = audio_out_pending_bytes() >= 16384u ? 1 : 0;
}

// Escribir en el cartucho no cambia la ROM, pero el PI retiene el valor y la lectura siguiente lo devuelve. Toy Story 2
// pasa a libmus una direccion de la ROM como banco de efectos y el bucle solo termina gracias a esto (bit 32 = hay valor)
static std::atomic<uint64_t> g_cartLatch{ 0 };

extern "C" uint32_t n64_mmio_read32(uint32_t paddr) {
    g_lastMmioRead = paddr;
    g_mmioOps++;
#ifdef N64_WINDOWS
    if (isUnmappedPhysical(paddr)) noteWildAccess("lectura", paddr);
    // Sin lector 64DD el bus del cartucho devuelve la mitad baja de la direccion repetida. Con cero, F-Zero X creia que habia
    // lector, arrancaba su controlador y se quedaba esperando al disco
    if (paddr >= 0x05000000u && paddr < 0x06000000u) return (paddr & 0xFFFFu) * 0x00010001u;
    noteHotMmio(paddr);
#endif
    if (paddr == 0x04400010u) {
        uint32_t ticks = getN64TickCount();
        return ((ticks / 1500u) % 262u) * 2u; // VI_CURRENT sincronizado a 60 Hz
    }
    if (paddr == 0x08000000u && g_flashState.present) return (kFlashId[0] & 0xFFFFFF00u) | g_flashStatus.load();  // estado de la FlashRAM
    if (paddr == 0x04400004u) return g_viOrigin.load();
    if (paddr == 0x04400008u) return g_viWidth.load();
    if (paddr == 0x04300008u) return g_miIntr.load();
    if (paddr == 0x0430000Cu) return g_miMask.load();
    if (paddr >= 0x04000000u && paddr < 0x04001000u) return rcp_hle_read_dmem(paddr);
    if (paddr == 0x04001000u) return g_spImemWord;
    if (paddr == 0x04040010u) {  // SP_STATUS: parado, salvo con una tarea en curso o esperando a la CPU
        if (rsp_lle_graphics_waiting()) return rsp_lle_graphics_status();
        return g_rspBusy.load() ? 0x0000u : 0x0001u;
    }
    if (paddr == 0x04500004u) return aiRemaining();  // AI_LEN
    if (paddr == 0x0450000Cu) {  // AI_STATUS: DMA_ON (bit 25), DMA_BUSY (bit 30), FIFO_FULL (bit 31)
        uint32_t st = g_aiControl.load() ? 0x02000000u : 0u;
        const uint32_t pending = audio_out_pending_bytes();
        if (pending > 0u) st |= 0x40000000u;
        // Quien ya recibio el aviso de "cabe otro" no puede ver la cola llena: Top Gear Hyper-Bike lo comprueba y se para
        if (pending >= 16384u && g_aiSlot.load() != 0) st |= 0x80000000u;
        return st;
    }
    if (paddr == 0x04600010u) g_cartLatch = 0;  // quien mira PI_STATUS ya esperó a que la escritura termine
    if (paddr == 0x0410000Cu || paddr == 0x04600010u || paddr == 0x04800018u) return 0;
    if (paddr >= 0x10000000u && paddr < 0x1FC00000u) {
        const uint64_t latched = g_cartLatch.exchange(0);
        if (latched >> 32) return (uint32_t)latched;
        uint32_t romOff = paddr - 0x10000000u;
        if (romOff + 4 <= g_romCopy.size()) return readBE32(g_romCopy.data() + romOff);
    }
    return 0;
}

extern "C" void n64_mmio_write32(uint32_t paddr, uint32_t val) {
    g_lastMmioWrite = paddr;
    g_mmioOps++;
#ifdef N64_WINDOWS
    if (isUnmappedPhysical(paddr)) noteWildAccess("escritura", paddr);
    noteHotMmio(paddr);
#endif
    if (paddr == 0x08010000u) { flashCommand(val); return; }
    if (paddr >= 0x10000000u && paddr < 0x1FC00000u) g_cartLatch = (1ull << 32) | val;
    if (paddr == 0x04400004u) {
        const uint32_t origin = val & 0x007FFFFFu;
        static uint32_t s_buffer = 0;  // los dos campos entrelazados de un mismo cuadro estan a pocas lineas
        if (origin > s_buffer + 0x1000u || s_buffer > origin + 0x1000u) { s_buffer = origin; ++g_newFrames; }
        g_viOrigin = origin;
        rcp_hle_vi_origin(g_rdram, origin);
        return;
    }
    if (paddr == 0x04400010u) { g_miIntr.fetch_and(~0x08u); return; }
    if (paddr >= 0x04000000u && paddr < 0x04001000u) { rcp_hle_write_dmem(paddr, val); return; }
    if (paddr == 0x04001000u) { g_spImemWord = val; return; }
    static uint32_t s_spMemAddr = 0, s_spDramAddr = 0;
    if (paddr == 0x04040000u) { s_spMemAddr = val & 0x1FFFu; return; }
    if (paddr == 0x04040004u) { s_spDramAddr = val & 0x007FFFFFu; return; }
    if (paddr == 0x04040008u) {
        if (s_spMemAddr & 0x1000u) return;  // carga del microcodigo en IMEM: no se ejecuta
        uint32_t len = (val & 0xFFFu) + 1u;
        for (uint32_t i = 0; i + 4 <= len && (s_spDramAddr + i + 4) <= 0x800000u; i += 4) {
            uint32_t w = *(uint32_t*)(g_rdram + s_spDramAddr + i);
            rcp_hle_write_dmem(0x04000000u + ((s_spMemAddr + i) & 0xFFCu), w);
        }
        return;
    }
    // DPC_START / DPC_END: la CPU entrega al RDP una lista de comandos (osDpSetNextBuffer; Killer Instinct Gold antepone una a
    // cada tarea grafica para borrar el framebuffer). Se ejecuta aqui y, si lleva Full Sync, llega el aviso de dibujo terminado
    static uint32_t s_dpcStart = 0;
    if (paddr == 0x04100000u) { s_dpcStart = val & 0x00FFFFF8u; return; }
    if (paddr == 0x04100004u) {
        const uint32_t end = val & 0x00FFFFF8u;
        if (end > s_dpcStart && end - s_dpcStart <= 0x10000u && end <= 0x00800000u) {
            bool fullSync = false;
            for (uint32_t at = s_dpcStart; at + 8u <= end && !fullSync; at += 8u) fullSync = (g_rdram[(at ^ 3u)] & 0x3Fu) == 0x29u;
            rcp_hle_submit_rdp_list(g_rdram, s_dpcStart, end - s_dpcStart);
            if (fullSync) scheduleDpInterrupt(g_rdram);
        }
        return;
    }
    if (paddr == 0x04040010u) {
        // Senales para una tarea grafica que espera a la CPU (CLR_SIG0..SET_SIG7)
        if ((val & 0x01u) == 0u && (val & 0x01FFFE00u) != 0u) {
            std::unique_lock<std::mutex> rsp(g_rspMutex);
            const uint64_t started = perfNowNs();
            const RspResult result = graphicsAdvance(g_rdram, rsp_lle_signal_graphics(val, &s_gfxCommands));
            g_rspNs += perfNowNs() - started;
            if (result == RspResult::Finished || result == RspResult::Failed) {
                publishGraphicsDmem();
                rcp_hle_submit_rdp_stream(g_rdram, s_gfxCommands.data(), s_gfxCommands.size());
                rsp.unlock();
                postGraphicsEvents(g_rdram);
                completeRspTask(g_rdram, 1u, false);
                return;
            }
            rsp.unlock();
            postGraphicsEvents(g_rdram);
            return;
        }
        if ((val & 0x01u) != 0u) {  // SP_CLR_HALT: ejecutar la tarea del RSP
                std::unique_lock<std::mutex> rsp(g_rspMutex);
            runRspTask(g_rdram, rsp);
        }
        return;
    }
    static uint32_t s_aiDramAddr = 0;
    if (paddr == 0x04500000u) { s_aiDramAddr = val & 0x00FFFFF8u; return; }
    if (paddr == 0x04500004u && (val & 0xFFFC0000u)) return;  // longitud negativa: ver n64_os_ai_set_next_buffer
    if (paddr == 0x04500004u) { noteAiBuffer(val & 0x3FFF8u); audio_out_push(g_rdram, s_aiDramAddr, val & 0x3FFF8u); scheduleAiInterrupt(val & 0x3FFF8u, g_aiRate); return; }
    if (paddr == 0x04500008u) { g_aiControl = val & 1u; return; }
    if (paddr == 0x04500010u) {  // AI_DACRATE: frecuencia = reloj de video / (valor + 1)
        setAudioRate(videoClock() / ((val & 0x3FFFu) + 1u)); return;
    }
    if (paddr == 0x04400008u) g_viRawWidth = val;
    // Los modos entrelazados de alta resolucion ponen el doble del ancho (1280: lineas de 640, una si y otra no en cada
    // campo). Sin partirlo se quedaba el ancho del modo anterior: en Vigilante 8 2nd Offense, 320, y la pantalla de carga
    // salia cortada por la mitad y los coches de los menus no se dibujaban
    if (paddr == 0x04400008u && val > 640u && val <= 1280u) val /= 2u;
    if (paddr == 0x04400008u && val > 0 && val <= 640) { g_viWidth = val; rcp_hle_set_vi_width(val); updateViHeight(); return; }
    if (paddr == 0x04400000u) { g_viStatus = val; return; }
    if (paddr == 0x04400024u) { g_viHStart = val; updateViColumns(); return; }
    if (paddr == 0x04400028u) { g_viVStart = val; updateViHeight(); return; }
    if (paddr == 0x04400030u) { g_viXScale = val; updateViColumns(); return; }
    if (paddr == 0x04400034u) { g_viYScale = val; updateViHeight(); return; }
    if (paddr == 0x04600000u) { g_piDramAddr = val & 0x007FFFFFu; return; }
    if (paddr == 0x04600004u) { g_piCartAddr = val; return; }
    if (paddr == 0x04600008u || paddr == 0x0460000Cu) {  // PI_RD_LEN (RDRAM -> cartucho) / PI_WR_LEN (cartucho -> RDRAM)
        const bool toRdram = paddr == 0x0460000Cu;
        const uint32_t len = (val & 0x00FFFFFFu) + 1u, device = g_piCartAddr & 0x1FFFFFFFu;
        if (isSramAddress(device)) cartSaveTransfer(g_rdram, toRdram, device, g_piDramAddr, len);
        else if (toRdram) {
            const uint32_t cartOff = (device >= 0x10000000u) ? device - 0x10000000u : device;
            if (cartOff < g_romCopy.size() && g_piDramAddr < 0x00800000u) {
                const size_t n = std::min<size_t>(len, std::min(g_romCopy.size() - cartOff, (size_t)(0x00800000u - g_piDramAddr)));
                for (size_t i = 0; i < n; ++i) g_rdram[(g_piDramAddr + i) ^ 3u] = g_romCopy[cartOff + i];
                markCodeDirty(g_piDramAddr, (uint32_t)n);
                g_dmaCount++;
            }
        }
        g_miIntr.fetch_or(0x10u);
        postOsEvent(g_rdram, OS_EVENT_PI);
        return;
    }
    if (paddr == 0x04800000u) { g_siDramAddr = val & 0x007FFFFFu; return; }
    if ((paddr == 0x04800004u || paddr == 0x04800010u) && g_siDramAddr + 64 <= 0x00800000u) {
        if (paddr == 0x04800010u) {  // SI_PIF_ADDR_WR64B: RDRAM -> PIF
            for (uint32_t i = 0; i < 64; ++i) g_pifRam[i] = g_rdram[(g_siDramAddr + i) ^ 3u];
            g_pifChallenged = false;
            g_pifUnread = true;
            if (g_pifRam[63] == 0x02) pifCicChallenge();
        } else {                     // SI_PIF_ADDR_RD64B: ejecutar y devolver PIF -> RDRAM
            g_pifUnread = false;
            if (!g_pifChallenged) pifRunCommands();
            g_pifChallenged = false;
            for (uint32_t i = 0; i < 64; ++i) g_rdram[(g_siDramAddr + i) ^ 3u] = g_pifRam[i];
        }
        t_siUser = true; t_siPending = true;
        { std::lock_guard<std::mutex> lk(g_mqMutex); g_siDmaTick = g_vblankTick; }
        postOsEvent(g_rdram, OS_EVENT_SI);
        return;
    }
}
static bool loadRomFromAssets(AAssetManager* mgr) {
    if (!mgr) return false;
    AAsset* asset = AAssetManager_open(mgr, "normalized.z64", AASSET_MODE_BUFFER);
    if (!asset) return false;
    off_t size = AAsset_getLength(asset);
    const uint8_t* buf = (const uint8_t*)AAsset_getBuffer(asset);
    if (buf && size > 0x1000) {
        const uint32_t headerEntry = readBE32(buf + 0x08);
        const int cic = n64boot::detectCic(buf, (size_t)size);
        const uint32_t loadAddr = n64boot::loadAddress(headerEntry, cic);  // 6103 / 6106 cargan mas abajo
        g_isSm64 = std::memcmp(buf + 0x3B, "NSM", 3) == 0;
        g_noControllerPak = std::memcmp(buf + 0x3B, "NCT", 3) == 0;  // Chameleon Twist: con uno puesto no pasa del aviso
        // Las casillas empiezan segun lo que admite el cartucho (lo que guarde el jugador manda: menu_init va despues)
        const int paks = pakFlagsFor(readBE32(buf + 0x10));
        g_rumbleOnly = paks >= 0 && (paks & (PAK_CONTROLLER | PAK_RUMBLE)) == PAK_RUMBLE;
        if (paks >= 0) {
            // Guardar la partida manda: si el cartucho solo guarda en el Controller Pak, ese es el puesto (con Rumble
            // muchos juegos ni lo miran: Superman, NFL Blitz)
            menu_settings_mut().rumblePak = (paks & PAK_RUMBLE) != 0 && (paks & PAK_SAVES_ON_PAK) == 0;
            menu_settings_mut().expansionPak = (paks & PAK_NO_EXPANSION) == 0;
        }
        // Donkey Kong 64, Knockout Kings 2000 y NFL Quarterback Club 99 avanzan por cuadro dibujado (en KK2000 y QB Club el
        // reloj corre el doble a 60 que a 30) y su consola no llega a 60
        static const char* const k30[] = { "NDO", "NKK", "NQ9" };
        g_defaultRetraces = 1u;
        for (const char* id : k30) if (std::memcmp(buf + 0x3B, id, 3) == 0) g_defaultRetraces = 2u;
        LOGI("ROM %.4s: CIC %d, entrada de cabecera 0x%08X, carga en 0x%08X", (const char*)(buf + 0x3B), cic, headerEntry, loadAddr);
        n64_mmio_init(buf, (size_t)size, g_rdram);
        // entry.s (inicio del codigo cargado) acaba saltando a bootproc con `jr` o `jal`
        g_entryPoint = loadAddr;
        std::vector<uint32_t> regs(32, 0);
        // Una funcion corta sin llamadas que acaba en `jr` (memset / bzero): el arranque de algunos juegos (Army Men)
        // la llama varias veces para limpiar memoria antes de saltar a su bootproc, que es la siguiente llamada
        auto isLeafFunction = [&](uint32_t target) {
            if (target < loadAddr) return false;
            const size_t at = 0x1000 + (size_t)(target - loadAddr);
            for (size_t i = 0; i < 24 && at + i * 4 + 4 <= (size_t)size; ++i) {
                const uint32_t insn = readBE32(buf + at + i * 4), op = insn >> 26, fn = insn & 0x3Fu;
                if (op == 0x03u || (op == 0u && fn == 0x09u)) return false;  // jal / jalr: llama a otras
                if (op == 0u && fn == 0x08u) return true;                    // jr
            }
            return false;
        };
        // Rutina que programa la TLB (mtc0 + tlbwi, el osMapTLB de Acclaim: Armorines, Turok 2 / 3, Shadow Man, South Park,
        // Re-Volt...): no es el bootproc. El arranque la llama con (indice, mascara, direccion virtual, pagina par) y salta
        // con jalr / jr a una direccion virtual que esa pagina traduce a la RAM
        auto isTlbMapper = [&](uint32_t target) {
            if (target < loadAddr) return false;
            const size_t at = 0x1000 + (size_t)(target - loadAddr);
            for (size_t i = 0; i < 64 && at + i * 4 + 4 <= (size_t)size; ++i) {
                const uint32_t insn = readBE32(buf + at + i * 4);
                if (insn == 0x42000002u) return true;   // tlbwi
                if (insn == 0x03E00008u) return false;  // jr ra: fin de la rutina
            }
            return false;
        };
        // La rutina de mapeo recibe (indice, mascara, vaddr, paginaPar) y la pagina impar en 16($sp). Re-Volt deja la par
        // invalida y mapea solo la impar (vaddr 0x100000 -> RAM 0)
        struct { bool seen = false; uint32_t mask = 0, vaddr = 0, even = 0, odd = 0, index = 0; bool haveOdd = false; } mapper;
        uint32_t stackOdd = 0; bool haveStackOdd = false;
        for (size_t i = 0; i < 64 && (0x1000 + i * 4 + 4) <= (size_t)size; ++i) {
            uint32_t insn = readBE32(buf + 0x1000 + i * 4);
            uint32_t op = insn >> 26;
            uint32_t rs = (insn >> 21) & 0x1Fu;
            uint32_t rt = (insn >> 16) & 0x1Fu;
            uint16_t imm = (uint16_t)(insn & 0xFFFFu);
            if (op == 0x2Bu && rs == 29u && imm == 16u) { stackOdd = regs.at(rt); haveStackOdd = true; }  // sw rt, 16($sp)
            if (op == 0x03u && isTlbMapper((loadAddr & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2))) {
                mapper.seen = true; mapper.index = regs.at(4); mapper.mask = regs.at(5); mapper.vaddr = regs.at(6); mapper.even = regs.at(7);
                mapper.odd = stackOdd; mapper.haveOdd = haveStackOdd;
                continue;
            }
            if (mapper.seen && op == 0u && ((insn & 0x3Fu) == 0x09u || ((insn & 0x3Fu) == 0x08u && rs != 31u))) {  // jalr / jr
                const uint32_t t = regs.at(rs), vbase = mapper.vaddr & ~0x1FFFu, page = ((mapper.mask >> 13) + 1u) << 12;
                uint32_t phys = 0xFFFFFFFFu;
                if (t >= vbase && t - vbase < page && mapper.even != 0xFFFFFFFFu) phys = mapper.even + (t - vbase);
                else if (t >= vbase + page && t - vbase < page * 2u) {
                    if (mapper.haveOdd && mapper.odd != 0xFFFFFFFFu) phys = mapper.odd + (t - vbase - page);
                    else if (mapper.even != 0xFFFFFFFFu) phys = mapper.even + (t - vbase);  // impar a continuacion de la par
                }
                if (phys < 0x00800000u) {
                    g_entryPoint = 0x80000000u | phys; g_entryViaInterp = true;
                    if (n64_vram_shift) { g_entryPoint += n64_vram_shift; g_entryViaInterp = false; }  // la funcion se llama por su direccion virtual
                    LOGI("BOOTPROC (TLB 0x%08X -> RAM) = 0x%08X", t, g_entryPoint);
                    // La rutina de mapeo que se salta tambien dejaba la pagina en la TLB: los punteros virtuales del juego
                    // (entradas de hilos, tablas de funciones) la necesitan. Se supone la pagina impar a continuacion de la par
                    // En el indice que usa el arranque (Re-Volt: 31): el juego mapea despues el indice 0 y no debe pisar esta pagina
                    setTlbEntry(mapper.index < 32u ? mapper.index : 0u, mapper.mask, mapper.vaddr, mapper.even,
                                mapper.haveOdd ? mapper.odd : mapper.even + ((((mapper.mask | 0x1FFFu) + 1u) >> 1)));
                    break;
                }
            }
            if (op == 0x0Fu && rt > 0) regs.at(rt) = (uint32_t)imm << 16;
            else if ((op == 0x08u || op == 0x09u) && rt > 0) regs.at(rt) = regs.at(rs) + (int32_t)(int16_t)imm;
            else if (op == 0x0Du && rt > 0) regs.at(rt) = regs.at(rs) | (uint32_t)imm;
            else if (op == 0x03u) {
                uint32_t target = (loadAddr & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
                if (target >= 0x80000400u && target < 0x80800000u && isLeafFunction(target)) continue;
                if (target >= 0x80000400u && target < 0x80800000u) {
                    // Arranque de juegos con el codigo comprimido (Acclaim: ECW, Armorines, Extreme-G...): el trozo inicial copia el
                    // cartucho, llama a un descompresor y salta con `jr <registro>` al codigo ya descomprimido.
                    // Esa llamada no es el bootproc: hay que ejecutar el propio trozo (el interprete lo hace con la RDRAM cargada)
                    bool jumpsAfter = false;
                    for (size_t k = 1; k <= 40 && 0x1000 + (i + k) * 4 + 4 <= (size_t)size; ++k) {
                        const uint32_t w = readBE32(buf + 0x1000 + (i + k) * 4), wop = w >> 26, fn = w & 0x3Fu, wrs = (w >> 21) & 0x1Fu;
                        if (wop == 0x03u || (wop == 0u && fn == 0x09u)) break;
                        if (wop == 0u && fn == 0x08u && wrs != 31u) { jumpsAfter = true; break; }
                    }
                    if (jumpsAfter) {
                        g_entryViaInterp = true; g_entryPoint = loadAddr;
                        LOGI("BOOTPROC: el arranque de cartucho (0x%08X) comprime / copia su codigo y salta a el con jr; se interpreta desde 0x%08X", target, loadAddr);
                        break;
                    }
                    g_entryPoint = target; LOGI("BOOTPROC (JAL) = 0x%08X", target); break;
                }
            } else if (op == 0u && (insn & 0x3Fu) == 0x08u) {
                uint32_t target = regs.at(rs);
                if (target >= 0x80000400u && target < 0x80800000u) { g_entryPoint = target; LOGI("BOOTPROC (JR r%u) = 0x%08X", rs, target); break; }
            }
        }

        // Un bootproc que programa la TLB no se puede recompilar (coprocesador 0). La zona que mapea (0x70000000 ->
        // comienzo de la RAM) ya funciona sin TLB, asi que basta con seguir su salto final
        for (int hop = 0; hop < 3 && g_entryPoint >= loadAddr && g_entryPoint - loadAddr < 0x100000u; ++hop) {
            const size_t start = 0x1000 + (size_t)(g_entryPoint - loadAddr);
            std::vector<uint32_t> hopRegs(32, 0);
            bool usesTlb = false;
            uint32_t target = 0;
            uint32_t cp0[32] = {};
            for (size_t i = 0; i < 64 && start + i * 4 + 4 <= (size_t)size; ++i) {
                const uint32_t insn = readBE32(buf + start + i * 4);
                const uint32_t op = insn >> 26, rs = (insn >> 21) & 0x1Fu, rt = (insn >> 16) & 0x1Fu;
                const uint16_t imm = (uint16_t)(insn & 0xFFFFu);
                if (op == 0x10u && rs == 4u) cp0[(insn >> 11) & 0x1Fu] = hopRegs.at(rt);  // mtc0
                if (insn == 0x42000002u) usesTlb = true;  // tlbwi
                else if (op == 0x0Fu && rt > 0) hopRegs.at(rt) = (uint32_t)imm << 16;
                else if ((op == 0x08u || op == 0x09u) && rt > 0) hopRegs.at(rt) = hopRegs.at(rs) + (int32_t)(int16_t)imm;
                else if (op == 0x0Du && rt > 0) hopRegs.at(rt) = hopRegs.at(rs) | (uint32_t)imm;
                else if (op == 0u && (insn & 0x3Fu) == 0x08u) { target = hopRegs.at(rs); break; }
            }
            bool keptVirtual = false;
            if (usesTlb && !isCodeAddress(target)) {
                // Pagina par de EntryHi / PageMask / EntryLo0 (Conker salta a 0x10001050, que es la RAM desde 0)
                const uint32_t vbase = cp0[10] & ~0x1FFFu, page = ((cp0[5] >> 13) + 1u) << 12, phys = (target - vbase) + ((cp0[2] >> 6) << 12);
                if (cp0[10] != 0 && target >= vbase && target - vbase < page * 2u && phys >= 0x400u && phys < 0x00800000u) {
                    // Enlazado en 0x10000000 (Conker): el juego sigue en su direccion virtual, porque ademas tiene codigo en
                    // 0x15000000 que trae su paginador y sus `jal` solo llegan alli desde esa region
                    keptVirtual = target >= 0x10000000u && target < 0x20000000u && !n64_vram_shift;
                    LOGI("Bootproc con TLB: 0x%08X es RAM 0x%08X%s", target, 0x80000000u | phys, keptVirtual ? " (se ejecuta en la virtual)" : "");
                    if (!keptVirtual) target = 0x80000000u | phys;
                    g_entryViaInterp = true;
                    if (n64_vram_shift) { target += n64_vram_shift; g_entryViaInterp = false; }
                    // Lo que el arranque dejo en la TLB (EntryHi / PageMask / EntryLo0 y 1) sigue valiendo mientras corre el juego:
                    // sus punteros virtuales (entradas de hilos) se resuelven con ella
                    setTlbEntry(0, cp0[5], cp0[10] & ~0x1FFFu, (cp0[2] >> 6) << 12, (cp0[3] & 2u) ? (cp0[3] >> 6) << 12 : 0xFFFFFFFFu);
                }
            }
            if (keptVirtual) g_entryPoint = target;
            if (keptVirtual || !usesTlb || !isCodeAddress(target)) break;
            LOGI("Bootproc con TLB: sigue en 0x%08X", target);
            g_entryPoint = target;
        }

                // Escanear el cuerpo de bootproc (g_entryPoint) para extraer sus JAL y entrypoints de osCreateThread ($a2 = r6)
        g_bootCalls.clear();
        g_threadEntries.clear();
        if (g_entryPoint >= loadAddr && g_entryPoint - loadAddr < 0x100000u) {
            size_t bpOff = 0x1000 + (size_t)(g_entryPoint - loadAddr);
            std::vector<uint32_t> bregs(32, 0);
            for (size_t k = 0; k < 80 && (bpOff + k * 4 + 4) <= (size_t)size; ++k) {
                uint32_t insn = readBE32(buf + bpOff + k * 4);
                uint32_t op = insn >> 26;
                uint32_t rs = (insn >> 21) & 0x1Fu;
                uint32_t rt = (insn >> 16) & 0x1Fu;
                uint16_t imm = (uint16_t)(insn & 0xFFFFu);
                if (op == 0x0Fu && rt > 0) bregs.at(rt) = (uint32_t)imm << 16;
                else if ((op == 0x08u || op == 0x09u) && rt > 0) bregs.at(rt) = bregs.at(rs) + (int32_t)(int16_t)imm;
                else if (op == 0x0Du && rt > 0) bregs.at(rt) = bregs.at(rs) | (uint32_t)imm;
                else if (op == 0x03u) {
                    uint32_t tgt = (g_entryPoint & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
                    g_bootCalls.push_back({ tgt, bregs.at(4), bregs.at(5), bregs.at(6), bregs.at(7) });
                    if (bregs.at(6) >= 0x80000450u && bregs.at(6) < 0x80800000u) {
                        g_threadEntries.push_back(bregs.at(6));
                        LOGI("Hilo OS detectado en bootproc -> entry=0x%08X", bregs.at(6));
                    }
                } else if (insn == 0x03E00008u) break; // jr $ra
            }
        }
        const uint32_t off = loadAddr - 0x80000000u;
        // IPL3 solo copia 1 MiB desde ROM 0x1000
        size_t payload = std::min<size_t>(std::min<size_t>((size_t)(size - 0x1000), 0x100000), (8 * 1024 * 1024) - off);
        for (size_t i = 0; i < payload; ++i) g_rdram[(off + i) ^ 3u] = buf[0x1000 + i];
        s_bootAt = off;
        s_bootImage.resize(n64_vram_shift ? 0u : payload / 4u);
        for (size_t i = 0; i < s_bootImage.size(); ++i) s_bootImage[i] = readBE32(buf + 0x1000 + i * 4u);
        // Variables que IPL3 deja en la memoria baja y que libultra y los juegos consultan
        auto setWord = [](uint32_t at, uint32_t value) {
            for (uint32_t b = 0; b < 4; ++b) g_rdram[(at + b) ^ 3u] = (uint8_t)(value >> (24 - 8 * b));
        };
        const char country = (char)buf[0x3E];
        const bool pal = std::strchr("DFIPSUXY", country) != nullptr && country != 0;
        setWord(0x300u, country == 'B' ? 2u : pal ? 0u : 1u);  // osTvType: PAL 0, NTSC 1, MPAL 2
        setWord(0x308u, 0xB0000000u);                          // osRomBase
        setWord(0x30Cu, 0u);                                   // osResetType: encendido en frio
        const uint32_t memSize = menu_settings().expansionPak ? 0x00800000u : 0x00400000u;
        setWord(0x318u, memSize);                              // osMemSize: 8 MiB con Expansion Pak
        if (cic == 6105) setWord(0x3F0u, memSize);             // donde lo deja el IPL3 del 6105
        LOGI("Accesorios: Expansion Pak %s, Rumble Pak %s", menu_settings().expansionPak ? "puesto" : "quitado", menu_settings().rumblePak ? "puesto" : "quitado");
        // El IPL3 copia su ultima rutina al principio de la RAM y salta a ella, y alli se queda. Excitebike 64 lee una de
        // sus instrucciones (0x80000284): si no esta, se cree copiado y carga sus recursos encima de su propio codigo.
        // Banjo-Kazooie compara las de 0x800001D0 y 0x800001D8 (proteccion): sin la segunda fija la camara en 750..1250 y
        // corta el escenario. Pokemon Stadium lee 0x80000010, 0x90, 0x110 y 0x190. Solo faltan los huecos de los vectores
        if ((cic == 6102 || cic == 6103) && readBE32(buf + 0x498) == 0x8D0D0000u && readBE32(buf + 0x4AC) == 0xAD2DFFFCu) {
            const uint32_t end = 0x4C0u + (cic == 6103 ? 0x2A8u : 0x2B4u);
            for (uint32_t at = 0; 0x4C0u + at < end; at += 4u)
                if (at >= 0x200u || (at & 0x7Fu) >= 0x10u) setWord(at, readBE32(buf + 0x4C0 + at));  // los vectores no
        }
        // El CIC del cartucho (6101..6106): Conker (6105) no arranca su hilo principal si no lo lee en 0x80000310
        // (el IPL3 del 6106 escribe 6104: Yoshi's Story lo comprueba)
        if (cic >= 6101 && cic <= 6106) setWord(0x310u, cic == 6106 ? 6104u : (uint32_t)cic);
        // El IPL3 del CIC 6105 deja estas marcas. Donkey Kong 64 las comprueba: sin la primera se cuelga al arrancar
        // y sin la segunda deja de liberar memoria y se queda en un bucle a los pocos segundos. Banjo-Tooie compara ademas
        // la primera con su pareja 0x802FB1F4 (dos instrucciones que quedan del propio IPL3): sin ambas no coloca los
        // personajes ni la camara y se queda en el primer plano de la introduccion
        if (cic == 6105) { setWord(0x2FE1C0u, 0xAD170014u); setWord(0x2E8u, 0xC86E2000u); setWord(0x2FB1F4u, 0xAD090010u); }
        // El IPL3 del 6106 (F-Zero X, Yoshi's Story, Cruis'n World) descifra su ultima rutina al principio de la RAM y la
        // deja ahi. Cruis'n World mira su ultima palabra (0x800002B8) y, si no esta, se borra a si mismo
        if (readBE32(buf + 0x458) == 0x3C010260u && readBE32(buf + 0x45C) == 0x3421BCD5u && readBE32(buf + 0x460) == 0x02C10019u) {
            uint32_t key = 0x85u * 0x0260BCD5u + 1u;  // 0x85: semilla del chip
            for (uint32_t at = 0; at < 0x2BCu; at += 4u, key *= 0x0260BCD5u) setWord(at, readBE32(buf + 0x4F0 + at) ^ key);
            // Esa rutina rellena de unos la memoria del RSP y deja su marca al principio de IMEM (Yoshi's Story mira
            // las dos cosas: con DMEM a cero se salta la descripcion de sus recursos y se queda en pantalla de ruido)
            for (uint32_t at = 0; at < 0x1000u; at += 4u) rcp_hle_write_dmem(0x04000000u + at, 0xFFFFFFFFu);
            g_spImemWord = 0x17D8u;
        }
        // El IPL3 del 6103 deja la memoria del RSP llena de unos y 0x17D7 en la primera palabra de IMEM: Kobe Bryant's NBA
        // Courtside lo suma a otras dos pruebas de la maquina (la ROM y esto) y, si no son 3, su reloj de juego no avanza
        // y no llega a dibujar nada
        if (cic == 6103) {
            for (uint32_t at = 0; at < 0x1000u; at += 4u) rcp_hle_write_dmem(0x04000000u + at, 0xFFFFFFFFu);
            g_spImemWord = 0x17D7u;
        }
        // entry.s (que no se ejecuta: se salta directo a bootproc) borra la BSS. Patron estandar de libultra:
        // lui t0,hi; lui t1,lenHi; addiu t0,t0,lo; ori t1,t1,lenLo
        // $gp que deja entry.s (`lui gp,hi; addiu gp,gp,lo`): bootproc y los hilos de juegos compilados con $gp lo usan
        {
            uint32_t gp = 0; bool have = false;
            for (uint32_t i = 0; i < 64; ++i) {
                const uint32_t w = readBE32(buf + 0x1000 + i * 4u);
                if ((w >> 16) == 0x3C1Cu) { gp = (w & 0xFFFFu) << 16; have = true; }
                else if (have && ((w >> 16) == 0x279Cu || (w >> 16) == 0x373Cu)) {  // addiu / ori gp,gp,lo
                    gp = (w >> 26) == 9u ? gp + (uint32_t)(int32_t)(int16_t)(w & 0xFFFFu) : (gp | (w & 0xFFFFu));
                    if (gp >= 0x80000400u && gp < 0x80800000u) { g_entryGp = gp; LOGI("gp de entry.s: 0x%08X", gp); }
                    break;
                }
            }
        }
        const uint32_t e0 = readBE32(buf + 0x1000), e1 = readBE32(buf + 0x1004), e2 = readBE32(buf + 0x1008), e3 = readBE32(buf + 0x100C);
        if ((e0 >> 16) == 0x3C08u && (e1 >> 16) == 0x3C09u && (e2 >> 16) == 0x2508u && (e3 >> 16) == 0x3529u) {
            const uint32_t bss = ((e0 & 0xFFFFu) << 16) + (uint32_t)(int32_t)(int16_t)(e2 & 0xFFFFu);
            const uint32_t len = ((e1 & 0xFFFFu) << 16) | (e3 & 0xFFFFu);
            if (bss >= 0x80000400u && (uint64_t)bss + len <= 0x80800000ull) {
                std::memset(g_rdram + (bss - 0x80000000u), 0, len);
                LOGI("BSS borrada como entry.s: 0x%08X + 0x%X bytes", bss, len);
            }
        } else {
            // Variante de EA (FIFA 99, NBA Live...): carga sp, forma el inicio y el fin de la BSS con lui + addiu/ori y la borra
            // con un bucle `addiu t0,t0,4; sltu at,t0,t1; bne at,zero; sw zero,-4(t0)`. Se evalua la secuencia de cargas
            // inmediatas de las primeras instrucciones y se busca el sltu del bucle
            // Otra variante frecuente (Gex, Mario Party, Paper Mario...): la de libultra con `addiu` tambien para la longitud:
            // `sw zero,0(t0); sw zero,4(t0); addi t0,t0,8; addi t1,t1,-8; bne t1,zero`
            uint32_t value[32] = {};
            bool known[32] = {};
            known[0] = true;      // $zero vale 0 (ori t1,zero,len: Bomberman Hero)
            uint32_t stored = 0;  // destino del primer `sw zero`
            uint32_t pendingCount = 0, pendingReg = 0;  // cuenta atras que se decrementa ANTES de los `sw zero` (Hudson)
            // Mas alla de las 16 primeras instrucciones solo se sigue buscando otro bucle de borrado (Starshot: borra la BSS
            // y despues la sbss con un segundo bucle identico); un salto/llamada ya es codigo del juego
            for (uint32_t i = 0; i < 40; ++i) {
                const uint32_t w = readBE32(buf + 0x1000 + i * 4u);
                const uint32_t op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;
                if (i >= 16 && (op == 2u || op == 3u || (op == 0u && ((w & 0x3Fu) == 8u || (w & 0x3Fu) == 9u)))) break;
                if (op == 0x0F) { value[rt] = (w & 0xFFFFu) << 16; known[rt] = true; }
                else if ((op == 0x08 || op == 0x09 || op == 0x0D) && known[rs] && rt != 0) {
                    const uint32_t next = readBE32(buf + 0x1000 + (i + 1u) * 4u);
                    // la cuenta atras de la longitud, justo antes de su `bne rt,zero`: el bucle borra `value` bytes
                    if (op != 0x0D && rs == rt && (w & 0x8000u) && !stored && value[rt] && (int16_t)(w & 0xFFFFu) == -8) { pendingCount = value[rt]; pendingReg = rt; }
                    if (op != 0x0D && rs == rt && (w & 0x8000u) && stored && (next >> 16) == (0x1400u | (rt << 5))) {
                        if (stored >= 0x80000400u && (uint64_t)stored + value[rt] <= 0x80800000ull) {
                            std::memset(g_rdram + (stored - 0x80000000u), 0, value[rt]);
                            LOGI("BSS borrada como entry.s (cuenta atras): 0x%08X + 0x%X bytes", stored, value[rt]);
                        }
                        break;
                    }
                    value[rt] = op != 0x0D ? value[rs] + (uint32_t)(int32_t)(int16_t)(w & 0xFFFFu) : (value[rs] | (w & 0xFFFFu));
                    known[rt] = true;
                } else if (op == 0x05 && pendingReg && rs == pendingReg && rt == 0 && stored) {  // bne contador,zero tras los sw: borra `pendingCount` bytes
                    if (stored >= 0x80000400u && (uint64_t)stored + pendingCount <= 0x80800000ull) {
                        std::memset(g_rdram + (stored - 0x80000000u), 0, pendingCount);
                        LOGI("BSS borrada como entry.s (cuenta atras previa): 0x%08X + 0x%X bytes", stored, pendingCount);
                    }
                    break;
                } else if (op == 0x2B && rt == 0 && known[rs] && !stored) {
                    stored = value[rs] + (uint32_t)(int32_t)(int16_t)(w & 0xFFFFu);
                } else if (op == 0 && (w & 0x3Fu) == 0x21u && known[rs] && known[rt] && ((w >> 11) & 31u) != 0) {  // addu rd, rs, rt: fin = inicio + longitud (NHL 99)
                    value[(w >> 11) & 31u] = value[rs] + value[rt]; known[(w >> 11) & 31u] = true;
                } else if (op == 0 && (w & 0x3Fu) == 0x2Bu && (((w >> 11) & 31u) == 1u || (readBE32(buf + 0x1000 + (i + 1u) * 4u) >> 16) == (0x1400u | (((w >> 11) & 31u) << 5)))) {  // sltu $at (o $t2: South Park), rs, rt
                    const uint32_t a = value[(w >> 21) & 31u], b = value[(w >> 16) & 31u];
                    if (known[(w >> 21) & 31u] && known[(w >> 16) & 31u] && a >= 0x80000404u && b > a && b <= 0x80800000u) {
                        // addiu rs,rs,4 precede al sltu: el bucle borra desde el valor inicial hasta b
                        std::memset(g_rdram + (a - 4u - 0x80000000u), 0, b - a + 4u);
                        LOGI("BSS borrada como entry.s (EA): 0x%08X + 0x%X bytes", a - 4u, b - a + 4u);
                        // puede haber un segundo bucle igual a continuacion: se sigue con las mismas variables
                        stored = 0; pendingReg = 0;
                        for (uint32_t k = 0; k < 32; ++k) if (k != 0) known[k] = false;
                        continue;
                    }
                    break;
                }
            }
        }
    }
    AAsset_close(asset);
    return true;
}

// Lo define func_table.c cuando el proyecto lleva el gancho de osStartThread
#ifdef N64_WINDOWS
extern "C" const int n64_guest_scheduler;
extern "C" const int n64_guest_scheduler_absent = 0;
#pragma comment(linker, "/alternatename:n64_guest_scheduler=n64_guest_scheduler_absent")
#else
extern "C" const int n64_guest_scheduler __attribute__((weak));
#endif

// Libultra reconocida por firma en la RDRAM (mips_interp.cpp): solo antes de que exista ningun hilo del juego
extern "C" void n64_enable_guest_scheduler(uint8_t* rdram) {
    std::lock_guard<std::mutex> lk(g_osThreadMutex);
    if (gsched::active() || !g_osThreads.empty()) return;
    gsched::init(&g_mqMutex, rdram);
    LOGI("Planificador de hilos por prioridad activo (libultra interpretada)");
}

static void cpuThreadMain() {
    installFaultHandlers();

    recomp_context ctx{};
    ctx.r29 = 0xFFFFFFFF807FFF00ULL;
    if (g_entryGp) ctx.r28 = (int64_t)(int32_t)g_entryGp;
    initCpuModes(ctx);

    recomp_func_t* entryFn = get_function((int32_t)g_entryPoint);
    if (g_entryViaInterp) entryFn = LOOKUP_FUNC(g_entryPoint);  // sin funcion recompilada: el interprete
    // La tabla devuelve la funcion vacia para una direccion sin funcion (1080 Snowboarding: N64Recomp empieza la del bootproc
    // dos instrucciones despues): el interprete ejecuta entonces el codigo del cartucho
    else if (entryFn && entryFn == get_function(0)) {
        entryFn = LOOKUP_FUNC(g_entryPoint);
        if (entryFn == get_function(0)) entryFn = nullptr;
        else LOGI("Bootproc 0x%08X sin funcion recompilada: se interpreta", g_entryPoint);
    }
    g_cpuRunning = true;
    savestate::threadBegin(0, &ctx);
    n64_set_guest_context(&ctx);
    t_bootContext = true;
    if (N64_SIGSETJMP() == 0) {
        t_inCpu = 1;
        if (entryFn) {
            LOGI("Ejecutando bootproc recompilado en 0x%08X", g_entryPoint);
            entryFn(g_rdram, &ctx);
        } else {
            bool ranBootCall = false;
            for (const auto& bc : g_bootCalls) {
                recomp_func_t* fn = get_function((int32_t)bc.target);
                if (fn) {
                    ctx.r4 = (int32_t)bc.a0; ctx.r5 = (int32_t)bc.a1;
                    ctx.r6 = (int32_t)bc.a2; ctx.r7 = (int32_t)bc.a3;
                    LOGI("BootCall -> 0x%08X (a2=0x%08X)", bc.target, bc.a2);
                    ranBootCall = true;
                    fn(g_rdram, &ctx);
                }
            }
            bool ranAny = false;
            for (const auto& bc : g_bootCalls) {
                LOGI("BootCall scan: target=0x%08X a0=0x%08X a1=0x%08X a2=0x%08X", bc.target, bc.a0, bc.a1, bc.a2);
            }
            for (uint32_t thEntry : g_threadEntries) {
                recomp_func_t* thFn = get_function((int32_t)thEntry);
                if (thFn) {
                    ranAny = true;
                    g_entryPoint = thEntry;
                    ctx.r4 = 0;
                    LOGI("Arrancando hilo principal OS en 0x%08X", thEntry);
                    thFn(g_rdram, &ctx);
                }
            }            if (!ranAny) {
                for (uint32_t a = 0x80000450u; a < 0x80400000u; a += 4) {
                    recomp_func_t* f = get_function((int32_t)a);
                    if (f) { g_entryPoint = a; LOGI("Fallback entry -> 0x%08X", a); ranAny = true; f(g_rdram, &ctx); break; }
                }
            }
            // Nada se recompilo en el arranque (N64Recomp empezo la funcion algunas instrucciones despues del bootproc, como
            // en 1080 Snowboarding): el interprete ejecuta el codigo del cartucho desde su punto de entrada
            if (!ranAny && !ranBootCall) {
                if (recomp_func_t* ifn = LOOKUP_FUNC(g_entryPoint)) {
                    LOGI("Bootproc sin funcion recompilada: se interpreta desde 0x%08X", g_entryPoint);
                    ifn(g_rdram, &ctx);
                }
            }
        }
        t_inCpu = 0;
    }
    else { t_inCpu = 0; if (!t_bootLeft) g_cpuFaulted = true; }
    t_bootContext = false;
    savestate::threadEnd();
    g_cpuRunning = false;
}

// El juego carga otro programa encima del suyo y salta a su entrada con hilos vivos (Excitebike 64). En la consola no
// vuelven a correr (la libultra nueva empieza de cero); aqui seguian recibiendo avisos y escribian sobre el programa
// nuevo. Se retiran y el programa arranca en un contexto de arranque limpio
static void reloadedProgramMain() {
    installFaultHandlers();
    recomp_context ctx{};
    ctx.r29 = 0xFFFFFFFF807FFF00ULL;
    initCpuModes(ctx);
    t_bootContext = true;
    if (N64_SIGSETJMP() == 0) {
        t_inCpu = 1;
        LOOKUP_FUNC(0x80000400u)(g_rdram, &ctx);
    }
    t_inCpu = 0;
    t_bootContext = false;
}

// Devuelve 0 si no hay nada que retirar; si retira, el hilo que llama no vuelve
extern "C" int n64_program_restart() {
    if (!gsched::isGuest()) return 0;
    { std::lock_guard<std::mutex> lk(g_osThreadMutex); g_osThreads.clear(); }
    {
        std::lock_guard<std::mutex> timers(g_timerMutex);
        std::lock_guard<std::mutex> lk(g_mqMutex);
        g_timers.clear();
        for (auto& e : g_osEvents) e = {};
        g_viEvent = {};
        g_siQueuesEver.clear();
        g_deferredEvents[0] = g_deferredEvents[1] = 0;
        gsched::retireAll();
    }
    savestate::threadEnd();
    LOGI("El juego carga otro programa: hilos del anterior retirados");
    std::thread(reloadedProgramMain).detach();
    for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
}

// ---- Atlas de iconos del mando (assets/controls_atlas.png) -----------------------------------
// Coordenadas de diseno del atlas (864 x 1152); las UV son relativas, asi que admite otra resolucion.
static const float kAtlasW = 864.f, kAtlasH = 1152.f;
enum SpriteId { SPR_L, SPR_R, SPR_Z, SPR_DPAD, SPR_STICK_BASE, SPR_C_UP, SPR_C_DOWN, SPR_C_LEFT, SPR_C_RIGHT, SPR_B, SPR_A, SPR_STICK_CAP };
// Centro y radio del cuerpo (sin sombra) en el atlas; pad = margen extra que se dibuja para la sombra
struct Sprite { float cx, cy, r, pad; };
static const Sprite kSprites[] = {
    { 170.0f, 169.0f, 84.5f, 1.12f }, { 431.5f, 169.0f, 84.5f, 1.12f }, { 693.0f, 169.0f, 84.5f, 1.12f },   // L R Z
    { 238.5f, 481.5f, 157.0f, 1.05f }, { 623.0f, 481.5f, 154.5f, 1.06f },                                  // cruceta, base del stick
    { 153.5f, 778.5f, 68.0f, 1.12f }, { 339.0f, 778.5f, 68.0f, 1.12f }, { 524.0f, 778.5f, 68.0f, 1.12f }, { 709.5f, 778.5f, 68.0f, 1.12f },  // C
    { 310.5f, 994.5f, 75.0f, 1.12f }, { 552.5f, 994.5f, 75.0f, 1.12f },                                    // B A
    { 110.0f, 998.0f, 79.5f, 1.02f },  // capuchon del stick: copiado a un hueco libre al cargar
};
struct AtlasImage { int w = 0, h = 0; std::vector<uint8_t> rgba; };
static AtlasImage g_atlas;

// ARGB (Bitmap) -> RGBA con el fondo negro transparente; separa el capuchon del stick de su base
static void buildAtlas(const std::vector<jint>& argb, int w, int h) {
    const int kClear = 6, kSolid = 56;  // brillo <= kClear: transparente; el fondo es lo conectado al borde con brillo < kSolid
    auto brightness = [&](int i) {
        const uint32_t p = (uint32_t)argb[i];
        return (int)std::max({ (p >> 16) & 255u, (p >> 8) & 255u, p & 255u });
    };
    // Solo es fondo lo casi negro conectado con el borde: las sombras interiores de los botones se conservan
    std::vector<uint8_t> background((size_t)w * h, 0);
    std::vector<int> stack;
    auto visit = [&](int i) { if (!background[i] && brightness(i) < kSolid) { background[i] = 1; stack.push_back(i); } };
    for (int x = 0; x < w; ++x) { visit(x); visit((h - 1) * w + x); }
    for (int y = 0; y < h; ++y) { visit(y * w); visit(y * w + w - 1); }
    while (!stack.empty()) {
        const int i = stack.back(); stack.pop_back();
        const int x = i % w, y = i / w;
        if (x > 0) visit(i - 1);
        if (x < w - 1) visit(i + 1);
        if (y > 0) visit(i - w);
        if (y < h - 1) visit(i + w);
    }
    g_atlas.w = w; g_atlas.h = h; g_atlas.rgba.assign((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; ++i) {
        const uint32_t p = (uint32_t)argb[i];
        uint8_t* out = &g_atlas.rgba[(size_t)i * 4];
        out[0] = (p >> 16) & 255u; out[1] = (p >> 8) & 255u; out[2] = p & 255u;
        out[3] = 255;
        if (background[i]) {
            // El resplandor alrededor del boton es luz sobre negro: alfa = su brillo y el color se reescala,
            // asi no se ve como un halo oscuro cuando cae sobre la imagen del juego
            const int alpha = std::max(0, std::min(255, (brightness(i) - kClear) * 255 / (255 - kClear)));
            for (int c = 0; c < 3; ++c) out[c] = alpha > 0 ? (uint8_t)std::min(255, out[c] * 255 / alpha) : 0;
            out[3] = (uint8_t)alpha;
        }
    }
    // El atlas trae el capuchon dibujado sobre la base: copiarlo (recorte circular) y rellenar su hueco
    const float sx = w / kAtlasW, sy = h / kAtlasH;
    const float capX = 623.5f * sx, capY = 482.0f * sy, capR = kSprites[SPR_STICK_CAP].r * sx, hole = 87.0f * sx;
    const int dx = (int)std::lround(kSprites[SPR_STICK_CAP].cx * sx - capX), dy = (int)std::lround(kSprites[SPR_STICK_CAP].cy * sy - capY);
    auto texel = [&](int x, int y) { return &g_atlas.rgba[((size_t)y * w + x) * 4]; };
    const int reach = (int)hole + 2;
    for (int y = (int)capY - reach; y <= (int)capY + reach; ++y)
        for (int x = (int)capX - reach; x <= (int)capX + reach; ++x) {
            const int tx = x + dx, ty = y + dy;
            if (x < 0 || y < 0 || x >= w || y >= h || tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            const float cover = std::max(0.f, std::min(1.f, capR + 0.5f - std::hypot(x - capX, y - capY)));
            std::memcpy(texel(tx, ty), texel(x, y), 3);
            texel(tx, ty)[3] = (uint8_t)(cover * 255.f);
        }
    const int top = (int)(capY - hole) - 1, bottom = (int)(capY + hole) + 1;
    if (top < 0 || bottom >= h) return;
    uint8_t upper[3], lower[3];
    std::memcpy(upper, texel((int)capX, top), 3); std::memcpy(lower, texel((int)capX, bottom), 3);
    for (int y = top; y <= bottom; ++y)
        for (int x = (int)(capX - hole) - 1; x <= (int)(capX + hole) + 1; ++x) {
            const float blend = std::max(0.f, std::min(1.f, (hole - std::hypot(x - capX, y - capY)) / (3.f * sx)));
            const float t = (float)(y - top) / (float)(bottom - top);
            uint8_t* q = texel(x, y);
            for (int c = 0; c < 3; ++c) q[c] = (uint8_t)(q[c] + (upper[c] + (lower[c] - upper[c]) * t - q[c]) * blend);
        }
}

// Decodifica assets/controls_atlas.png con android.graphics.BitmapFactory (JNI), sin librerias extra
#ifdef N64_WINDOWS
static bool loadControlsAtlas(struct android_app*) { return false; }
#else
static bool loadControlsAtlas(struct android_app* app) {
    AAsset* asset = AAssetManager_open(app->activity->assetManager, "controls_atlas.png", AASSET_MODE_BUFFER);
    if (!asset) { LOGE("Mando: falta assets/controls_atlas.png"); return false; }
    const void* data = AAsset_getBuffer(asset);
    const jsize size = (jsize)AAsset_getLength(asset);
    JavaVM* vm = app->activity->vm;
    JNIEnv* env = nullptr;
    bool ok = false;
    if (data && size > 0 && vm->AttachCurrentThread(&env, nullptr) == JNI_OK) {
        if (env->PushLocalFrame(16) == 0) {
            jbyteArray bytes = env->NewByteArray(size);
            jclass streamClass = env->FindClass("java/io/ByteArrayInputStream");
            jclass factory = env->FindClass("android/graphics/BitmapFactory");
            if (bytes && streamClass && factory) {
                env->SetByteArrayRegion(bytes, 0, size, static_cast<const jbyte*>(data));
                jobject stream = env->NewObject(streamClass, env->GetMethodID(streamClass, "<init>", "([B)V"), bytes);
                jmethodID decode = env->GetStaticMethodID(factory, "decodeStream", "(Ljava/io/InputStream;)Landroid/graphics/Bitmap;");
                jobject bitmap = env->CallStaticObjectMethod(factory, decode, stream);
                if (bitmap && !env->ExceptionCheck()) {
                    jclass bitmapClass = env->GetObjectClass(bitmap);
                    const jint w = env->CallIntMethod(bitmap, env->GetMethodID(bitmapClass, "getWidth", "()I"));
                    const jint h = env->CallIntMethod(bitmap, env->GetMethodID(bitmapClass, "getHeight", "()I"));
                    jintArray pixels = (w > 0 && h > 0) ? env->NewIntArray(w * h) : nullptr;
                    if (pixels) {
                        env->CallVoidMethod(bitmap, env->GetMethodID(bitmapClass, "getPixels", "([IIIIIII)V"), pixels, 0, w, 0, 0, w, h);
                        std::vector<jint> argb((size_t)w * h);
                        env->GetIntArrayRegion(pixels, 0, w * h, argb.data());
                        if (!env->ExceptionCheck()) { buildAtlas(argb, w, h); ok = true; }
                    }
                    env->CallVoidMethod(bitmap, env->GetMethodID(bitmapClass, "recycle", "()V"));
                }
            }
            if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
            env->PopLocalFrame(nullptr);
        }
        vm->DetachCurrentThread();
    }
    AAsset_close(asset);
    if (ok) LOGI("Mando: atlas cargado %dx%d", g_atlas.w, g_atlas.h);
    else LOGE("Mando: no se pudo decodificar controls_atlas.png");
    return ok;
}
#endif

struct EglState {
    EGLDisplay display = EGL_NO_DISPLAY; EGLSurface surface = EGL_NO_SURFACE; EGLContext context = EGL_NO_CONTEXT;
    EGLConfig config = nullptr;
    GLuint texProg = 0, uiProg = 0, tex = 0, vao = 0;
    GLuint spriteProg = 0, atlasTex = 0, hudVbo = 0;  // overlay del mando
    std::vector<float> spriteVerts;                   // lote pendiente: x,y,u,v
    float batchColor[4] = { 1, 1, 1, 1 }, batchAdd = 0.f;
    GLint uTint = -1, uAdd = -1;
    int width = 0, height = 0;
    std::vector<uint32_t> rgbaBuffer;
};
// Android puede crear una actividad nueva antes de destruir la anterior: cada hilo de interfaz tiene su propio
// EGL y solo el mas reciente dibuja, atiende la entrada y decide la pausa
static thread_local EglState g_egl;
static bool g_xrRendering = false;  // Meta Quest: renderFrame dibuja en el framebuffer enlazado por OpenXR, sin ventana
static std::atomic<uint32_t> g_uiOwner{ 0 };
static thread_local uint32_t tl_uiGeneration = 0;
static bool ownsUi() { return tl_uiGeneration == g_uiOwner.load(); }

static GLuint makeProg(const char* vsS, const char* fsS) {
    auto c = [](GLenum t, const char* s) { GLuint sh = glCreateShader(t); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh); return sh; };
    GLuint vs = c(GL_VERTEX_SHADER, vsS), fs = c(GL_FRAGMENT_SHADER, fsS), p = glCreateProgram();
    glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p); glDeleteShader(vs); glDeleteShader(fs);
    return p;
}

static void destroyEgl(EglState& e);

// La ventana desaparece (segundo plano, giro): se suelta solo la superficie. Recrear el contexto en cada vuelta
// obligaria a compilar shaders y subir texturas otra vez, y en algunos controladores pierde memoria
static void releaseSurface(EglState& e) {
    if (e.display == EGL_NO_DISPLAY || e.surface == EGL_NO_SURFACE) return;
    eglMakeCurrent(e.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(e.display, e.surface);
    e.surface = EGL_NO_SURFACE;
}

static bool initEgl(ANativeWindow* win, EglState& e) {
    if (!win) return false;
    if (e.display != EGL_NO_DISPLAY && e.context != EGL_NO_CONTEXT) {  // contexto conservado: nueva superficie
        releaseSurface(e);
        e.surface = eglCreateWindowSurface(e.display, e.config, win, nullptr);
        if (e.surface != EGL_NO_SURFACE && eglMakeCurrent(e.display, e.surface, e.surface, e.context)) return true;
        LOGE("EGL: no se pudo reutilizar el contexto (0x%X), se recrea", eglGetError());
    }
    if (e.display != EGL_NO_DISPLAY) destroyEgl(e);
    e.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(e.display, nullptr, nullptr);
#ifdef N64_QUEST
    const EGLint surfaceTypes = EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
#else
    const EGLint surfaceTypes = EGL_WINDOW_BIT;
#endif
    const EGLint at[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, surfaceTypes, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_NONE };
    EGLConfig cfg; EGLint n = 0; eglChooseConfig(e.display, at, &cfg, 1, &n);
    e.surface = eglCreateWindowSurface(e.display, cfg, win, nullptr);
    const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    e.context = eglCreateContext(e.display, cfg, EGL_NO_CONTEXT, ca);
    e.config = cfg;
    if (e.surface == EGL_NO_SURFACE || e.context == EGL_NO_CONTEXT || !eglMakeCurrent(e.display, e.surface, e.surface, e.context)) {
        LOGE("EGL: no se pudo iniciar (0x%X)", eglGetError());
        destroyEgl(e);
        return false;
    }
    eglQuerySurface(e.display, e.surface, EGL_WIDTH, &e.width);
    eglQuerySurface(e.display, e.surface, EGL_HEIGHT, &e.height);
    e.texProg = makeProg("#version 300 es\nlayout(location=0)in vec2 p;layout(location=1)in vec2 u;out vec2 v;void main(){v=u;gl_Position=vec4(p,0,1);}",
                         "#version 300 es\nprecision mediump float;in vec2 v;uniform sampler2D t;out vec4 c;void main(){c=texture(t,v);}");
    e.uiProg  = makeProg("#version 300 es\nlayout(location=0)in vec2 p;void main(){gl_Position=vec4(p,0,1);}",
                         "#version 300 es\nprecision mediump float;uniform vec4 uC;out vec4 c;void main(){c=uC;}");
    e.spriteProg = makeProg("#version 300 es\nlayout(location=0)in vec2 p;layout(location=1)in vec2 u;out vec2 v;void main(){v=u;gl_Position=vec4(p,0,1);}",
                            "#version 300 es\nprecision mediump float;in vec2 v;uniform sampler2D t;uniform vec4 uTint;uniform float uAdd;out vec4 c;"
                            "void main(){vec4 s=texture(t,v);c=vec4(min(s.rgb*uTint.rgb+uAdd,1.0),s.a*uTint.a);}");
    e.uTint = glGetUniformLocation(e.spriteProg, "uTint"); e.uAdd = glGetUniformLocation(e.spriteProg, "uAdd");
    e.atlasTex = 0;
    if (!g_atlas.rgba.empty()) {
        glGenTextures(1, &e.atlasTex); glBindTexture(GL_TEXTURE_2D, e.atlasTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g_atlas.w, g_atlas.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_atlas.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        LOGI("Mando: textura del atlas lista (glError=0x%X)", glGetError());
    }
    glGenBuffers(1, &e.hudVbo); e.spriteVerts.clear();
    glGenVertexArrays(1, &e.vao); glGenTextures(1, &e.tex); glBindTexture(GL_TEXTURE_2D, e.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    e.rgbaBuffer.resize(320 * 240, 0xFF0E131Fu);
    return true;
}

static void destroyEgl(EglState& e) {
    if (e.display != EGL_NO_DISPLAY) {
        // Los nombres de objetos GL se repiten en el contexto nuevo: cada modulo debe olvidar los suyos
        if (ownsUi()) { rcp_hle_gl_lost(); menu_gl_lost(); }
        e.texProg = e.uiProg = e.spriteProg = e.tex = e.atlasTex = e.hudVbo = e.vao = 0;

        eglMakeCurrent(e.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (e.context != EGL_NO_CONTEXT) eglDestroyContext(e.display, e.context);
        if (e.surface != EGL_NO_SURFACE) eglDestroySurface(e.display, e.surface);
        eglTerminate(e.display);
    }
    e.display = EGL_NO_DISPLAY; e.surface = EGL_NO_SURFACE; e.context = EGL_NO_CONTEXT;
}
// ---- Overlay del mando N64 -------------------------------------------------------------------
// Un solo layout (en pixeles) para dibujar (sprites del atlas) y para detectar toques.
struct TouchButton { uint16_t mask; float cx, cy, r; SpriteId sprite; };

// Tamano de los controles tactiles respecto al diseno original (los centros no cambian)
constexpr float kPadScale = 0.85f;
static std::array<TouchButton, 10> padLayout(float w, float h) {
    const float u = std::min(w, h), k = u * kPadScale;
    const float cX = w - u * 0.22f, cY = h - u * 0.62f, cOff = k * 0.11f, cR = k * 0.055f;  // rombo de botones C
    return {{
        { 0x8000, w - u * 0.16f, h - u * 0.20f, k * 0.085f, SPR_A },
        { 0x4000, w - u * 0.36f, h - u * 0.27f, k * 0.085f, SPR_B },
        { 0x2000, u * 0.18f,     h - u * 0.47f, k * 0.070f, SPR_Z },          // bajo la cruceta
        { 0x1000, w * 0.50f,     h - u * 0.10f, k * 0.055f, SPR_STICK_CAP },  // Start: no esta en el atlas (ver drawPad)
        { 0x0020, u * 0.18f,     u * 0.09f,     k * 0.070f, SPR_L },          // sobre la cruceta
        { 0x0010, w - u * 0.17f, u * 0.13f,     k * 0.075f, SPR_R },
        { 0x0008, cX,            cY - cOff,     cR,         SPR_C_UP },
        { 0x0004, cX,            cY + cOff,     cR,         SPR_C_DOWN },
        { 0x0002, cX - cOff,     cY,            cR,         SPR_C_LEFT },
        { 0x0001, cX + cOff,     cY,            cR,         SPR_C_RIGHT },
    }};
}
static void stickGeometry(float h, float u, float& cx, float& cy, float& r) { cx = u * 0.24f; cy = h - u * 0.24f; r = u * 0.14f * kPadScale; }

// Cruceta (D-Pad): `half` = media longitud de cada eje, `arm` = medio ancho del brazo. Cabe en el margen
// izquierdo (0.38 u en pantallas 20:9) entre L y Z sin tapar la imagen 4:3 ni el stick.
struct DPadGeometry { float cx, cy, half, arm; };
static DPadGeometry dpadGeometry(float u) { return { u * 0.18f, u * 0.31f, u * 0.13f * kPadScale, u * 0.045f * kPadScale }; }

// Bits del D-Pad para un toque (8 direcciones, admite diagonales). `inside`: el toque pertenece a la cruceta.
static uint16_t dpadBits(const DPadGeometry& d, float x, float y, bool& inside) {
    const float dx = x - d.cx, dy = y - d.cy, dist = std::hypot(dx, dy);
    inside = dist <= d.half * 1.12f;
    if (!inside || dist < d.arm * 0.6f) return 0;  // centro: zona muerta
    const float edge = 0.3827f * dist;             // sin(22.5 grados)
    uint16_t bits = 0;
    if (-dy > edge) bits |= 0x0800;  // D-Up
    if (dy > edge)  bits |= 0x0400;  // D-Down
    if (-dx > edge) bits |= 0x0200;  // D-Left
    if (dx > edge)  bits |= 0x0100;  // D-Right
    return bits;
}

struct Tint { float r = 1.f, g = 1.f, b = 1.f; };
static float g_padAlpha = 1.f;  // opacidad elegida en el menu para los controles tactiles

// Dibuja de una vez los sprites acumulados (comparten tono)
static void flushSprites(EglState& e) {
    if (e.spriteVerts.empty()) return;
    glUseProgram(e.spriteProg);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, e.atlasTex);
    glUniform4fv(e.uTint, 1, e.batchColor); glUniform1f(e.uAdd, e.batchAdd);
    glBindBuffer(GL_ARRAY_BUFFER, e.hudVbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(e.spriteVerts.size() * sizeof(float)), e.spriteVerts.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(e.spriteVerts.size() / 4));
    glDisableVertexAttribArray(1);
    e.spriteVerts.clear();
}

// Anade un sprite centrado en (cx,cy) cuyo cuerpo mide `r` en pantalla. `region` (x0,y0,x1,y1 en unidades de r)
// limita el dibujo a una parte, p. ej. un brazo de la cruceta. Pulsado = mas brillante y opaco.
static void drawSprite(EglState& e, SpriteId id, float cx, float cy, float r, bool on, Tint tint = {}, const float* region = nullptr) {
    if (!e.atlasTex) return;
    const Sprite& s = kSprites[id];
    const float full[4] = { -s.pad, -s.pad, s.pad, s.pad };
    const float* q = region ? region : full;
    const float gain = on ? 1.40f : 1.0f, add = on ? 0.10f : 0.0f;
    const float color[4] = { tint.r * gain, tint.g * gain, tint.b * gain, (on ? 1.0f : 0.85f) * g_padAlpha };
    if (std::memcmp(color, e.batchColor, sizeof(color)) != 0 || add != e.batchAdd) {
        flushSprites(e);
        std::memcpy(e.batchColor, color, sizeof(color)); e.batchAdd = add;
    }
    auto vertex = [&](float ux, float uy) {
        e.spriteVerts.push_back(((cx + ux * r) / e.width) * 2.f - 1.f);
        e.spriteVerts.push_back(1.f - ((cy + uy * r) / e.height) * 2.f);
        e.spriteVerts.push_back((s.cx + ux * s.r) / kAtlasW);
        e.spriteVerts.push_back((s.cy + uy * s.r) / kAtlasH);
    };
    vertex(q[0], q[1]); vertex(q[2], q[1]); vertex(q[0], q[3]);
    vertex(q[2], q[1]); vertex(q[2], q[3]); vertex(q[0], q[3]);
}

// Triangulo de "play" sobre el boton Start: cada segmento es un rectangulo estrecho
static void drawStartIcon(EglState& e, float cx, float cy, float r, float alpha) {
    static const float kPlay[] = { -.30f,-.50f,.50f,0,  .50f,0,-.30f,.50f,  -.30f,.50f,-.30f,-.50f };
    std::vector<float> v;
    const float scale = r * 0.62f, half = r * 0.07f;
    for (int i = 0; i < 3; ++i) {
        const float* q = kPlay + i * 4;
        const float x0 = cx + q[0] * scale, y0 = cy + q[1] * scale, x1 = cx + q[2] * scale, y1 = cy + q[3] * scale;
        float dx = x1 - x0, dy = y1 - y0;
        const float len = std::sqrt(dx * dx + dy * dy);
        dx *= half / len; dy *= half / len;
        const float px[6] = { x0 - dx - dy, x0 - dx + dy, x1 + dx - dy, x0 - dx + dy, x1 + dx + dy, x1 + dx - dy };
        const float py[6] = { y0 - dy + dx, y0 - dy - dx, y1 + dy + dx, y0 - dy - dx, y1 + dy - dx, y1 + dy + dx };
        for (int k = 0; k < 6; ++k) { v.push_back((px[k] / e.width) * 2.f - 1.f); v.push_back(1.f - (py[k] / e.height) * 2.f); }
    }
    flushSprites(e);  // el icono va encima de lo ya acumulado
    glUseProgram(e.uiProg); glUniform4f(glGetUniformLocation(e.uiProg, "uC"), 1.f, 1.f, 1.f, alpha * g_padAlpha);
    glBindBuffer(GL_ARRAY_BUFFER, e.hudVbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(v.size() * sizeof(float)), v.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(v.size() / 2));
}

static void drawPad(EglState& e) {
    const float u = std::min((float)e.width, (float)e.height);
    const uint16_t pressed = g_pad1.buttons.load();

    float sx, sy, sr;
    stickGeometry((float)e.height, u, sx, sy, sr);
    const float nx = g_pad1.normX.load(), ny = g_pad1.normY.load();
    const float capR = sr * kSprites[SPR_STICK_CAP].r / kSprites[SPR_STICK_BASE].r;
    drawSprite(e, SPR_STICK_BASE, sx, sy, sr, false);
    drawSprite(e, SPR_STICK_CAP, sx + nx * sr * 0.40f, sy - ny * sr * 0.40f, capR, nx != 0.f || ny != 0.f);  // no se sale de la base

    for (const TouchButton& btn : padLayout((float)e.width, (float)e.height)) {
        const bool on = (pressed & btn.mask) != 0;
        if (btn.mask == 0x1000) {  // Start: capuchon tenido de rojo con un icono de play
            drawSprite(e, btn.sprite, btn.cx, btn.cy, btn.r, on, Tint{ 1.05f, 0.30f, 0.30f });
            drawStartIcon(e, btn.cx, btn.cy, btn.r, on ? 1.0f : 0.85f);
        } else {
            drawSprite(e, btn.sprite, btn.cx, btn.cy, btn.r, on);
        }
    }

    const DPadGeometry d = dpadGeometry(u);
    drawSprite(e, SPR_DPAD, d.cx, d.cy, d.half, false);
    static const struct { uint16_t mask; float region[4]; } kArms[4] = {
        { 0x0800, { -0.36f, -0.97f, 0.36f, -0.36f } }, { 0x0400, { -0.36f, 0.36f, 0.36f, 0.97f } },
        { 0x0200, { -0.97f, -0.36f, -0.36f, 0.36f } }, { 0x0100, { 0.36f, -0.36f, 0.97f, 0.36f } } };
    for (const auto& arm : kArms)
        if (pressed & arm.mask) drawSprite(e, SPR_DPAD, d.cx, d.cy, d.half, true, {}, arm.region);
    flushSprites(e);
}

static struct android_app* g_androidApp = nullptr;

#ifndef N64_WINDOWS
// El juego enciende y apaga el motor del Rumble Pak muchas veces por segundo: solo se llama a Java al cambiar
extern "C" void n64_set_rumble(int on) {
    static std::atomic<int> current{ 0 };
    if (current.exchange(on ? 1 : 0) == (on ? 1 : 0) || !g_androidApp) return;
    JavaVM* vm = g_androidApp->activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    jobject activity = g_androidApp->activity->clazz;
    jclass activityClass = env->GetObjectClass(activity);
    jstring service = env->NewStringUTF("vibrator");
    jobject vibrator = env->CallObjectMethod(activity, env->GetMethodID(activityClass, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), service);
    if (vibrator && !env->ExceptionCheck()) {
        jclass vibratorClass = env->GetObjectClass(vibrator);
        if (on) env->CallVoidMethod(vibrator, env->GetMethodID(vibratorClass, "vibrate", "(J)V"), (jlong)2000);  // se corta al apagar
        else env->CallVoidMethod(vibrator, env->GetMethodID(vibratorClass, "cancel", "()V"));
        env->DeleteLocalRef(vibratorClass);
        env->DeleteLocalRef(vibrator);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(service);
    env->DeleteLocalRef(activityClass);
    if (attached) vm->DetachCurrentThread();
}
#endif
static void renderFrame(EglState& e, uint32_t frameIdx) {
    if (e.display == EGL_NO_DISPLAY || (e.surface == EGL_NO_SURFACE && !g_xrRendering)) return;
    // La ventana puede cambiar de tamano tras crearse la superficie (rotacion al volver de segundo plano)
    if (!g_xrRendering) {
        eglQuerySurface(e.display, e.surface, EGL_WIDTH, &e.width);
        eglQuerySurface(e.display, e.surface, EGL_HEIGHT, &e.height);
    }
    if (e.width <= 0 || e.height <= 0) return;
    const uint64_t t0 = perfNowNs();
    uint32_t fbW = 320, fbH = 240;
    uint32_t orig = g_viOrigin.load() & 0x007FFFFFu;
    // Si el RCP ha entregado un cuadro hace poco, el framebuffer en RDRAM no se ha dibujado (contiene restos):
    // solo se muestra el de la CPU cuando el juego no usa el RCP
    static uint32_t s_rcpFrames = 0;
    static uint64_t s_rcpSeenNs = 0;
    const uint32_t rcpFrames = rcp_hle_get_draw_calls();
    if (rcpFrames != s_rcpFrames) { s_rcpFrames = rcpFrames; s_rcpSeenNs = t0; }
    static bool s_wasActive = false;
    if (g_emuPaused.load() && s_wasActive) s_rcpSeenNs = t0;  // en pausa se conserva el ultimo cuadro
    const bool rcpActive = s_rcpSeenNs != 0 && t0 - s_rcpSeenNs < 1000000000ull;
    s_wasActive = rcpActive;
    bool hasPx = false;
    // Cuadro pintado por la CPU (videos, pantallas fijas), como lo describe el VI: ancho de linea en memoria, parte
    // visible (ventana por escala) y 16 o 32 bits. La RDRAM tiene las palabras invertidas: un pixel de 16 bits esta
    // en su direccion con el bit 1 cambiado. `window` es el trozo de la pantalla de la consola que ocupa
    float window[4] = { 0.f, 0.f, 1.f, 1.f };
    // Con osViBlack (H_START vacio) o el VI sin tipo de imagen la consola no saca nada. Los juegos lo ponen mientras
    // cargan y reutilizan la memoria de los framebuffers: se veia como ruido (Knockout Kings 2000)
    const uint32_t viH = g_viHStart.load();
    const bool viOff = (viH & 0x3FFu) <= ((viH >> 16) & 0x3FFu) || (g_viStatus.load() & 3u) == 0u;
    static bool s_viWasOff = false;
    static uint32_t s_offDraws = 0;
    if (viOff && !s_viWasOff) s_offDraws = rcpFrames;
    s_viWasOff = viOff;
    const bool viBlank = viOff && !rcpActive;
    // Tras apagar el VI, el ultimo cuadro del RCP no vuelve a la pantalla hasta que dibuje otro
    const bool rcpStale = !rcpActive && rcpFrames == s_offDraws;
    if (!rcpActive && !viBlank) {
        const uint32_t stride = std::min(640u, std::max(160u, g_viWidth.load()));
        const uint32_t h = g_viHStart.load(), v = g_viVStart.load();
        const int left = (int)((h >> 16) & 0x3FFu), right = (int)(h & 0x3FFu), top = (int)((v >> 16) & 0x3FFu), bottom = (int)(v & 0x3FFu);
        uint32_t visible = right > left ? (uint32_t)(right - left) * (g_viXScale.load() & 0xFFFu) / 1024u : 0u;
        uint32_t lines = bottom > top ? (uint32_t)((bottom - top) / 2) * (g_viYScale.load() & 0xFFFu) / 1024u : 0u;
        // Puede sacar por linea mas puntos que el ancho en memoria (Namco Museum 64: 353 de 336). Recortado, la imagen
        // quedaba estirada y corrida a la derecha: lo que sobra se deja en negro (en la consola cae fuera de la tele)
        if (visible < 64u || visible > 640u) visible = std::min(stride, 640u);
        if (lines < 32u || lines > 480u) lines = stride * 3u / 4u;
        // Ventana NTSC completa: 640 puntos desde 108 y 237 lineas (474 medias lineas) desde 37
        const float wx0 = (left - 108) / 640.f, wx1 = (right - 108) / 640.f, wy0 = (top - 37) / 474.f, wy1 = (bottom - 37) / 474.f;
        if (wx1 - wx0 > 0.1f && wy1 - wy0 > 0.1f) {
            window[0] = std::max(0.f, wx0); window[1] = std::max(0.f, wy0); window[2] = std::min(1.f, wx1); window[3] = std::min(1.f, wy1);
        }
        const bool wide = (g_viStatus.load() & 3u) == 3u;
        const uint32_t bytes = wide ? 4u : 2u;
        const uint32_t base = orig & ~(bytes - 1u);
        if (base + stride * lines * bytes <= 8u * 1024u * 1024u) {
            fbW = visible; fbH = lines;
            if (e.rgbaBuffer.size() < (size_t)fbW * fbH) e.rgbaBuffer.resize((size_t)fbW * fbH);
            for (uint32_t y = 0; y < fbH; ++y)
                for (uint32_t x = 0; x < fbW; ++x) {
                    const uint32_t at = base + (y * stride + x) * bytes;
                    uint32_t& out = e.rgbaBuffer[y * fbW + x];
                    if (x >= stride) { out = 0xFF000000u; continue; }
                    if (wide) {
                        const uint32_t p = *reinterpret_cast<const uint32_t*>(g_rdram + at);
                        if (p >> 8) hasPx = true;
                        out = 0xFF000000u | (((p >> 8) & 0xFFu) << 16) | (((p >> 16) & 0xFFu) << 8) | (p >> 24);
                    } else {
                        const uint16_t p = *reinterpret_cast<const uint16_t*>(g_rdram + (at ^ 2u));
                        if (p != 0) hasPx = true;
                        out = 0xFF000000u | ((((p >> 1) & 31) * 255 / 31) << 16) | ((((p >> 6) & 31) * 255 / 31) << 8) | (((p >> 11) & 31) * 255 / 31);
                    }
                }
        }
    }
    // Un juego que usa el RCP y pasa a pintar con la CPU (video de Resident Evil 2): si la imagen de un mismo framebuffer
    // cambia sin cuadros del RCP, manda la CPU y no se vuelve a pintar encima el ultimo cuadro (un negro de fundido).
    // Una pantalla fija del RCP no cambia la RDRAM, y se sigue repintando como antes
    static bool s_cpuOwns = false;
    static struct { uint32_t origin; uint64_t hash; } s_seen[4];
    static uint32_t s_seenNext = 0;
    if (rcpActive) { s_cpuOwns = false; for (auto& seen : s_seen) seen = {}; }
    else if (!s_cpuOwns && hasPx) {
        uint64_t hash = 1469598103934665603ull;
        for (size_t i = 0; i < (size_t)fbW * fbH; i += 7) hash = (hash ^ e.rgbaBuffer[i]) * 1099511628211ull;
        bool known = false;
        for (auto& seen : s_seen)
            if (seen.origin == orig) { known = true; s_cpuOwns = seen.hash != hash; }
        if (!known) s_seen[s_seenNext++ & 3u] = { orig, hash };
    }
    // La barra de arranque es solo para antes de la primera imagen (o si el juego ha fallado): a mitad de partida salia
    // en las cargas
    const bool gameShown = s_rcpSeenNs != 0 || s_cpuOwns;
    const bool bootBar = !rcpActive && !hasPx && (!gameShown || g_cpuFaulted.load());
    const bool drawQuad = !rcpActive && (hasPx || bootBar);
    if (bootBar) {
        fbW = 320; fbH = 240;
        window[0] = window[1] = 0.f; window[2] = window[3] = 1.f;
        uint32_t fill = std::min<uint32_t>(240, 20 + g_dmaCount.load() * 12 + ((frameIdx * 4) % 240) / 4);
        for (uint32_t y = 0; y < fbH; ++y)
            for (uint32_t x = 0; x < fbW; ++x)
                e.rgbaBuffer[y * fbW + x] = (y >= 116 && y <= 124 && x >= 40 && x <= 280)
                    ? ((x - 40 < fill) ? (g_cpuFaulted.load() ? 0xFF4040E0u : 0xFF38D470u) : 0xFF283246u) : 0xFF141923u;
    }
    glViewport(0, 0, e.width, e.height); glClearColor(0.04f, 0.05f, 0.08f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    const bool stretch = menu_settings().fullScreen;
    float asp = (float)e.width / e.height, tAsp = stretch ? (float)e.width / e.height : 4.f / 3.f;
    float sx = (asp > tAsp) ? (tAsp / asp) : 1.f, sy = (asp > tAsp) ? 1.f : (asp / tAsp);
    if (rcpActive || gameShown) {  // fondo negro en la zona de juego (igual que el viewport del RCP)
        const int gw = (asp > tAsp) ? (int)(e.height * tAsp) : e.width, gh = (asp > tAsp) ? e.height : (int)(e.width / tAsp);
        glEnable(GL_SCISSOR_TEST); glScissor((e.width - gw) / 2, (e.height - gh) / 2, gw, gh);
        glClearColor(0.f, 0.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT); glDisable(GL_SCISSOR_TEST);
    }
    glUseProgram(e.texProg); glBindVertexArray(e.vao); glBindTexture(GL_TEXTURE_2D, e.tex);
    if (drawQuad) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, fbW, fbH, 0, GL_RGBA, GL_UNSIGNED_BYTE, e.rgbaBuffer.data());
    const float qx0 = -sx + 2.f * sx * window[0], qx1 = -sx + 2.f * sx * window[2];
    const float qy0 = sy - 2.f * sy * window[3], qy1 = sy - 2.f * sy * window[1];
    const float q[] = { qx0,qy0,0,1, qx1,qy0,1,1, qx0,qy1,0,0, qx1,qy1,1,0 };
    GLuint vbo = 0; glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo); glBufferData(GL_ARRAY_BUFFER, sizeof(q), q, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
    if (drawQuad) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDeleteBuffers(1, &vbo);

    const uint64_t t1 = perfNowNs();
    if (!s_cpuOwns && !viBlank && !rcpStale) rcp_hle_render_gl(e.width, e.height);
    const uint64_t t2 = perfNowNs();
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    g_padAlpha = menu_settings().padOpacity / 100.f;
#ifndef N64_WINDOWS
    if (g_padAlpha > 0.f) drawPad(e);
#endif
    menu_draw(e.width, e.height);
    glDisable(GL_BLEND);
    const uint64_t t3 = perfNowNs();
    const bool swapped = g_xrRendering || eglSwapBuffers(e.display, e.surface) == EGL_TRUE;
    const uint64_t t4 = perfNowNs();
    if (!swapped && eglGetError() == EGL_CONTEXT_LOST) {  // reinicio del controlador grafico: se recrea todo
        LOGE("EGL: contexto perdido, se recrea");
        destroyEgl(e);
        if (g_androidApp && g_androidApp->window) initEgl(g_androidApp->window, e);
    }
    g_renderPerf.blitNs += t1 - t0; g_renderPerf.rcpNs += t2 - t1; g_renderPerf.hudNs += t3 - t2; g_renderPerf.swapNs += t4 - t3; ++g_renderPerf.frames;
}

static void logPerf() {
    static uint64_t s_last = perfNowNs();
    const uint64_t now = perfNowNs();
    if (now - s_last < 5000000000ull) return;
    const double secs = (now - s_last) / 1e9; s_last = now;
    RcpPerf rcp{}; rcp_hle_take_perf(&rcp);
    const RenderPerf r = g_renderPerf; g_renderPerf = {};
    const double nr = std::max(1u, r.frames), nt = std::max(1u, rcp.tasks), ng = std::max(1u, rcp.renders);
    // Un juego que pinta con la CPU (Namco Museum 64, videos) no lanza tareas graficas: sus cuadros son los cambios
    // de framebuffer visible
    static uint32_t s_frames = 0;
    const uint32_t frames = g_newFrames.load(), flips = frames - s_frames;
    s_frames = frames;
    LOGI("PERF juego=%.1f fps pantalla=%.1f fps | parser=%.2f ms/tarea | render(ms/cuadro): blit=%.2f rcp=%.2f (subida=%.2f) hud=%.2f swap=%.2f reposo=%.2f | glDraw=%.0f",
         (rcp.tasks ? rcp.tasks : flips) / secs, r.frames / secs, rcp.submitNs / 1e6 / nt, r.blitNs / 1e6 / nr, r.rcpNs / 1e6 / nr, rcp.uploadNs / 1e6 / nr,
         r.hudNs / 1e6 / nr, r.swapNs / 1e6 / nr, r.idleNs / 1e6 / nr, rcp.glDraws / ng);
    AudioPerf audio{}; audio_hle_take_perf(&audio);
    LOGI("PERF audio: %.0f tareas/s %u comandos (desconocidos %u) | entrada %.0f muestras/s, salida %.0f/s, silencio %llu, descartadas %llu | pico %u recortadas %llu | %u Hz -> %u Hz",
         audio.tasks / secs, audio.commands, audio.unknownCommands, audio.framesIn / secs, audio.framesOut / secs,
         (unsigned long long)audio.silentFrames, (unsigned long long)audio.droppedFrames, audio.peak, (unsigned long long)audio.clipped,
         audio.rate, audio.deviceRate);
    if (const uint64_t interpreted = n64_interp_take_count()) LOGI("PERF interprete: %.2f M instrucciones/s", interpreted / secs / 1e6);
    const uint64_t rspNs = g_rspNs.exchange(0);
    const uint32_t rspTasks = g_rspTasks.exchange(0);
    if (const uint64_t emulated = rsp_lle_take_count())
        LOGI("PERF RSP emulado: %.2f M instrucciones/s, %.0f tareas/s, %.0f ms de CPU por segundo", emulated / secs / 1e6, rspTasks / secs, rspNs / 1e6 / secs);
    std::vector<std::pair<uint64_t, WaitPerf>> waits;
    { std::lock_guard<std::mutex> lk(g_mqMutex); waits.assign(g_waitPerf.begin(), g_waitPerf.end()); g_waitPerf.clear(); }
    std::sort(waits.begin(), waits.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
    for (size_t i = 0; i < waits.size() && i < 8; ++i) {
        const WaitPerf& w = waits[i].second;
        LOGI("PERF espera hilo=%u cola=0x%08X: %u (pendientes %u) media=%.2f ms, %.1f ms por cuadro de juego", (uint32_t)(waits[i].first >> 32),
             (uint32_t)waits[i].first, w.waits, w.pending, w.ns / 1e6 / std::max(1u, w.waits), w.ns / 1e6 / nt);
    }
}

// ---- Pausa, estados guardados y menu lateral -------------------------------------------------
static bool g_activityResumed = true, g_hasFocus = true;  // ciclo de vida de la actividad
static uint16_t g_keyBits = 0, g_axisBits = 0;  // mando fisico: botones por teclas y por ejes (hilo de render)
static uint32_t g_keyPads = 0, g_axisPads = 0;  // Android: entradas pulsadas (bit n = PadInput n), antes de aplicar el mapa de controles

static void releaseControllers() {
    for (PadState* pad : { &g_pad1, &g_gamepad, &g_xrPad }) {
        pad->buttons = 0; pad->latched = 0; pad->stickX = 0; pad->stickY = 0; pad->normX = 0.f; pad->normY = 0.f;
    }
    g_keyBits = g_axisBits = 0; g_keyPads = 0;
    g_padDirty = true;
}

// La emulacion se detiene con el menu abierto o en segundo plano; el audio la acompana
static void updatePause() {
    const bool background = !g_activityResumed || !g_hasFocus;
    const bool paused = background || menu_is_open();
    const bool wasBackground = g_background.load(), wasPaused = g_emuPaused.load();
    if (background == wasBackground && paused == wasPaused) return;
    {
        std::lock_guard<std::mutex> lk(g_mqMutex);
        std::lock_guard<std::mutex> gate(g_backgroundMutex);
        if (!paused) refreshQueueClockLocked();
        if (paused != wasPaused) g_stepVblanks = 0;
        g_emuPaused = paused;
        g_background = background;
    }
    g_mqCv.notify_all();
    g_backgroundCv.notify_all();
    if (paused != wasPaused || background != wasBackground) audio_out_set_paused(paused);
    if (paused) flushSaves();
    if (background != wasBackground) LOGI("App en %s", background ? "segundo plano: juego y audio detenidos" : "primer plano");
    if (paused != wasPaused) LOGI("Emulacion %s", paused ? "en pausa" : "reanudada");
}

// Estado de la consola que no esta en la RDRAM
struct HostState {
    OsEvent events[OS_EVENT_COUNT], vi;
    uint32_t viRetrace, nativeEvents, miIntr, miMask, viOrigin, viWidth, piDram, piCart, siDram, tlbUsed;
    uint8_t pif[64];
    uint32_t dmem[1024];
    uint32_t timerCount, unused;
    GuestTimer timers[64];  // due = tiempo que faltaba al guardar
};
static HostState g_hostState;

static void captureHostState() {
    HostState& h = g_hostState;
    std::memcpy(h.events, g_osEvents, sizeof(h.events)); h.vi = g_viEvent; h.viRetrace = g_viRetrace;
    h.nativeEvents = g_nativeEvents.load(); h.miIntr = g_miIntr.load(); h.miMask = g_miMask.load();
    h.viOrigin = g_viOrigin.load(); h.viWidth = g_viWidth.load();
    h.piDram = g_piDramAddr; h.piCart = g_piCartAddr; h.siDram = g_siDramAddr; h.tlbUsed = g_n64TlbUsed;
    std::memcpy(h.pif, g_pifRam, sizeof(h.pif));
    for (uint32_t i = 0; i < 1024; ++i) h.dmem[i] = rcp_hle_read_dmem(i * 4u);
    h.timerCount = (uint32_t)std::min<size_t>(g_timers.size(), 64);
    std::memset(h.timers, 0, sizeof(h.timers));
    for (uint32_t i = 0; i < h.timerCount; ++i) {
        h.timers[i] = g_timers[i];
        h.timers[i].due = g_timers[i].due > g_gameTimeNs ? g_timers[i].due - g_gameTimeNs : 0;
    }
}

static void applyHostState() {
    const HostState& h = g_hostState;
    std::memcpy(g_osEvents, h.events, sizeof(h.events)); g_viEvent = h.vi; g_viRetrace = h.viRetrace;
    g_nativeEvents = h.nativeEvents != 0; g_miIntr = h.miIntr; g_miMask = h.miMask;
    g_viOrigin = h.viOrigin; g_viWidth = h.viWidth;
    g_piDramAddr = h.piDram; g_piCartAddr = h.piCart; g_siDramAddr = h.siDram; g_n64TlbUsed = h.tlbUsed;
    std::memcpy(g_pifRam, h.pif, sizeof(h.pif));
    for (uint32_t i = 0; i < 1024; ++i) rcp_hle_write_dmem(i * 4u, h.dmem[i]);
    g_timers.assign(h.timers, h.timers + std::min<uint32_t>(h.timerCount, 64));
    for (GuestTimer& t : g_timers) t.due += g_gameTimeNs;
}

static std::vector<savestate::Region> stateRegions() {
    return { { "rdram", g_rdram, 0x00800000u }, { "host", &g_hostState, sizeof(g_hostState) }, { "tlb", g_n64TlbPages, sizeof(g_n64TlbPages) },
             { "eeprom", g_eeprom.data.data(), g_eeprom.data.size() }, { "sram", g_sram.data.data(), g_sram.data.size() },
             { "flash", g_flash.data.data(), g_flash.data.size() }, { "pak", g_pak.data.data(), g_pak.data.size() },
             { "flashst", &g_flashState, sizeof(g_flashState) } };
}

static std::string statePath(int slot) { return g_saveDir + "/state_" + std::to_string(slot + 1) + ".bin"; }

static void refreshSlotInfo() {
    for (int slot = 0; slot < kMenuSlots; ++slot) {
        struct stat info{};
        char text[64] = "vacía";
        if (stat(statePath(slot).c_str(), &info) == 0) {
            const time_t when = info.st_mtime;
            tm local{};
            localtime_r(&when, &local);
            std::strftime(text, sizeof(text), "guardada el %d/%m a las %H:%M", &local);
        }
        menu_set_slot_info(slot, text);
    }
}

// Guardar y cargar se hacen en varios cuadros: hay que esperar a que todos los hilos del juego esten detenidos
struct StateOp { bool active = false, loading = false; int slot = 0, steps = 0; uint64_t nextTry = 0; };
static StateOp g_stateOp;
static void applyMenu(MenuAction action);

static void startStateOp(bool loading) {
    if (g_saveDir.empty()) { menu_set_status("No hay carpeta de partidas"); return; }
    const int slot = menu_settings().slot;
    struct stat info{};
    if (loading && stat(statePath(slot).c_str(), &info) != 0) { menu_set_status("Esa ranura está vacía"); return; }
    g_stateOp = { true, loading, slot, 0, perfNowNs() + 60000000ull };
    menu_set_status(loading ? "Cargando..." : "Guardando...");
}

static void stateTick() {
    if (!g_stateOp.active) return;
    if (perfNowNs() < g_stateOp.nextTry || g_stepVblanks.load() > 0) return;
    const char* gameId = g_romCopy.size() > 0x3E ? reinterpret_cast<const char*>(g_romCopy.data() + 0x3B) : "????";
    savestate::Result result = savestate::Result::Retry;
    std::string error = "el juego está ocupado";
    {
        std::lock_guard<std::mutex> timers(g_timerMutex);  // antes que g_mqMutex, como el hilo de temporizadores
        std::lock_guard<std::mutex> lk(g_mqMutex);
        if (savestate::quiescent(g_rdram)) {
            std::lock_guard<std::mutex> saves(g_saveMutex);
            captureHostState();
            if (g_stateOp.loading) {
                result = savestate::load(statePath(g_stateOp.slot), gameId, stateRegions(), error);
                if (result == savestate::Result::Ok) {
                    applyHostState();
                    g_eeprom.dirty = g_sram.dirty = g_flash.dirty = g_pak.dirty = true;  // el guardado vuelve a ese momento
                    refreshQueueClockLocked();
                }
            } else {
                result = savestate::save(statePath(g_stateOp.slot), gameId, stateRegions(), error);
            }
        }
    }
    if (result == savestate::Result::Retry && g_stateOp.steps < 180) {  // avanzar un VBlank y volver a mirar
        ++g_stateOp.steps; g_stepVblanks = 1; g_stateOp.nextTry = perfNowNs() + 25000000ull;
        return;
    }
    const StateOp done = g_stateOp;
    g_stateOp = {};
    const std::string slotName = "ranura " + std::to_string(done.slot + 1);
    LOGI("%s %s: %s tras %d VBlank%s%s", done.loading ? "Cargar" : "Guardar", slotName.c_str(),
         result == savestate::Result::Ok ? "correcto" : "fallido", done.steps,
         result == savestate::Result::Ok ? "" : " - ", result == savestate::Result::Ok ? "" : error.c_str());
    if (result != savestate::Result::Ok) { menu_set_status((std::string(done.loading ? "No se pudo cargar: " : "No se pudo guardar: ") + error).c_str()); return; }
    refreshSlotInfo();
    if (done.loading) { menu_close(); applyMenu(MenuAction::Closed); }  // a jugar desde el punto cargado
    else menu_set_status(("Estado guardado en la " + slotName).c_str());
}

static void applySettings() {
    rcp_hle_set_stretch(menu_settings().fullScreen);
    rcp_hle_set_quality(menu_settings().renderScale, menu_settings().msaaSamples, menu_settings().shaderCache ? 1 : 0, g_saveDir.empty() ? nullptr : g_saveDir.c_str());
    audio_out_set_volume(menu_settings().volume);
    const int fps = (g_supports60.load() && g_defaultRetraces.load() <= 2u) ? menu_settings().fpsLimit : 0;
    g_frameRetraces = fps == 30 ? 2u : fps == 60 ? 1u : g_defaultRetraces.load();
    g_padDirty = true;
}

static void showFrameRateOption() {
    menu_set_frame_rate(g_defaultRetraces.load() == 2u ? 30 : 60, gsched::active() && g_supports60.load());
}

// Comprobados a 60 sin acelerarse; los demas se reconocen al verlos (ver detectFrameRate)
static void loadFrameRateSupport() {
    const bool known = g_romCopy.size() >= 0x40 && std::memcmp(g_romCopy.data() + 0x3B, "NGE", 3) == 0;
    bool seen = false;
    if (!g_saveDir.empty()) if (FILE* f = std::fopen((g_saveDir + "/fps60").c_str(), "r")) { seen = true; std::fclose(f); }
    g_supports60 = known || (seen && g_defaultRetraces.load() == 1u);  // la marca de antes no vale si va a 30
}

// Un juego que a su ritmo de fabrica presenta 50 o mas cuadros distintos por segundo durante 10 s seguidos puede ir
// a 60: la opcion aparece en su menu y se recuerda. Los que van a 20 o 30 nunca la ven
static void detectFrameRate() {
    static uint64_t s_last = 0;
    static int s_streak = 0;
    static uint32_t s_frames = 0;
    const uint64_t now = perfNowNs();
    if (now - s_last < 1000000000ull) return;
    const double seconds = (now - s_last) / 1e9;
    s_last = now;
    const uint32_t frames = g_newFrames.load();
    const double fps = (frames - s_frames) / seconds;
    s_frames = frames;
    if (g_supports60.load() || g_emuPaused.load() || g_defaultRetraces.load() != 1u || !gsched::active() || seconds > 1.5) { s_streak = 0; return; }
    s_streak = (fps >= 50.0 && fps <= 66.0) ? s_streak + 1 : 0;
    if (s_streak < 10) return;
    g_supports60 = true;
    if (!g_saveDir.empty()) if (FILE* f = std::fopen((g_saveDir + "/fps60").c_str(), "w")) std::fclose(f);
    LOGI("El juego va a 60 FPS: el menu ofrece el limite 60 / 30");
    showFrameRateOption();
    applySettings();
}

// Reiniciar: el codigo recompilado no puede deshacer sus hilos, asi que se relanza el proceso
static void restartApp() {
    flushSaves();
    audio_out_close();
    LOGI("Reinicio solicitado desde el menu");
#ifdef N64_WINDOWS
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    STARTUPINFOA startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessA(exe, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) { CloseHandle(process.hProcess); CloseHandle(process.hThread); ExitProcess(0); }
    menu_set_status("No se pudo reiniciar");
    return;
#else
    JavaVM* vm = g_androidApp->activity->vm;
    JNIEnv* env = nullptr;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
    jobject activity = g_androidApp->activity->clazz;
    jclass activityClass = env->GetObjectClass(activity);
    jobject manager = env->CallObjectMethod(activity, env->GetMethodID(activityClass, "getPackageManager", "()Landroid/content/pm/PackageManager;"));
    jobject name = env->CallObjectMethod(activity, env->GetMethodID(activityClass, "getPackageName", "()Ljava/lang/String;"));
    jclass managerClass = env->GetObjectClass(manager);
    jobject launch = env->CallObjectMethod(manager, env->GetMethodID(managerClass, "getLaunchIntentForPackage", "(Ljava/lang/String;)Landroid/content/Intent;"), name);
    jclass intentClass = env->FindClass("android/content/Intent");
    if (launch && intentClass) {
        jobject component = env->CallObjectMethod(launch, env->GetMethodID(intentClass, "getComponent", "()Landroid/content/ComponentName;"));
        jobject restart = env->CallStaticObjectMethod(intentClass,
            env->GetStaticMethodID(intentClass, "makeRestartActivityTask", "(Landroid/content/ComponentName;)Landroid/content/Intent;"), component);
        env->CallVoidMethod(activity, env->GetMethodID(activityClass, "startActivity", "(Landroid/content/Intent;)V"), restart);
        if (!env->ExceptionCheck()) _exit(0);
    }
    env->ExceptionDescribe(); env->ExceptionClear();
    vm->DetachCurrentThread();
    menu_set_status("No se pudo reiniciar");
#endif
}

// ---- Trucos GameShark: assets/mods/ del APK y <datos externos de la app>/mods/ --------------
static bool isCheatFile(const std::string& name) {
    std::string low = name;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);
    const auto ends = [&low](const char* suffix) {
        const size_t n = std::strlen(suffix);
        return low.size() >= n && low.compare(low.size() - n, n, suffix) == 0;
    };
    return (ends(".cht") || ends(".txt")) && !ends("mod.txt");  // mod.txt describe el mod, no lleva codigos
}

constexpr size_t kMaxCheatFile = 4u * 1024u * 1024u;

static void collectCheatFiles(const std::string& folder, int depth, std::vector<std::string>& out) {
    DIR* dir = opendir(folder.c_str());
    if (!dir) return;
    while (const dirent* entry = readdir(dir)) {
        if (entry->d_name[0] == '.') continue;
        const std::string path = folder + "/" + entry->d_name;
        struct stat info{};
        if (stat(path.c_str(), &info) != 0) continue;
        if (S_ISDIR(info.st_mode)) { if (depth < 3) collectCheatFiles(path, depth + 1, out); }
        else if (isCheatFile(path) && (size_t)info.st_size <= kMaxCheatFile && out.size() < 200) out.push_back(path);
    }
    closedir(dir);
}

// Carpeta externa propia de la app. getExternalFilesDir la crea: Android no deja hacerlo con mkdir
#ifdef N64_WINDOWS
std::string win_exe_dir();
static std::string externalFilesFolder(struct android_app*) { return win_exe_dir(); }  // los trucos van en mods\ junto al .exe
#else
static std::string externalFilesFolder(struct android_app* app) {
    std::string path;
    JavaVM* vm = app->activity->vm;
    JNIEnv* env = nullptr;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return path;
    if (env->PushLocalFrame(16) == 0) {
        jclass activity = env->GetObjectClass(app->activity->clazz);
        jmethodID get = env->GetMethodID(activity, "getExternalFilesDir", "(Ljava/lang/String;)Ljava/io/File;");
        jobject file = get ? env->CallObjectMethod(app->activity->clazz, get, nullptr) : nullptr;
        if (file && !env->ExceptionCheck()) {
            jclass type = env->GetObjectClass(file);
            jstring text = (jstring)env->CallObjectMethod(file, env->GetMethodID(type, "getAbsolutePath", "()Ljava/lang/String;"));
            if (text && !env->ExceptionCheck()) {
                const char* chars = env->GetStringUTFChars(text, nullptr);
                if (chars) { path = chars; env->ReleaseStringUTFChars(text, chars); }
            }
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->PopLocalFrame(nullptr);
    }
    vm->DetachCurrentThread();
    return path;
}
#endif

// Los trucos activos se recuerdan por su nombre en la carpeta de partidas de esta ROM
static void saveCheats() {
    if (g_saveDir.empty()) return;
    const std::string path = g_saveDir + "/cheats.cfg";
    if (FILE* f = std::fopen(path.c_str(), "w")) {
        for (int i = 0; i < gameshark::count(); ++i)
            if (gameshark::enabled(i)) std::fprintf(f, "%s\n", gameshark::at(i).name.c_str());
        std::fclose(f);
    }
}

static void loadCheats(struct android_app* app) {
    std::vector<gameshark::Cheat> cheats;
    const uint32_t crc1 = g_romCopy.size() >= 0x18 ? readBE32(g_romCopy.data() + 0x10) : 0u;
    const uint32_t crc2 = g_romCopy.size() >= 0x18 ? readBE32(g_romCopy.data() + 0x14) : 0u;
    if (AAssetManager* manager = app->activity->assetManager) {
        std::vector<std::string> names;
        if (AAssetDir* dir = AAssetManager_openDir(manager, "mods")) {
            while (const char* name = AAssetDir_getNextFileName(dir)) if (isCheatFile(name)) names.push_back(name);
            AAssetDir_close(dir);
        }
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            AAsset* asset = AAssetManager_open(manager, ("mods/" + name).c_str(), AASSET_MODE_BUFFER);
            if (!asset) continue;
            const void* data = AAsset_getBuffer(asset);
            const size_t size = (size_t)AAsset_getLength(asset);
            if (data && size <= kMaxCheatFile) gameshark::parse(std::string((const char*)data, size), crc1, crc2, cheats);
            AAsset_close(asset);
        }
    }
    std::string folder = externalFilesFolder(app);
    if (!folder.empty()) {
        folder += "/mods";
        mkdir(folder.c_str(), 0770);
        std::vector<std::string> files;
        collectCheatFiles(folder, 0, files);
        std::sort(files.begin(), files.end());
        for (const std::string& path : files) {
            FILE* f = std::fopen(path.c_str(), "rb");
            if (!f) continue;
            std::string text;
            char block[4096];
            for (size_t n; text.size() <= kMaxCheatFile && (n = std::fread(block, 1, sizeof(block), f)) > 0;) text.append(block, n);
            std::fclose(f);
            gameshark::parse(text, crc1, crc2, cheats);
        }
        const size_t android = folder.find("Android/data/");
        menu_set_cheat_folder((android == std::string::npos ? folder : folder.substr(android)).c_str());
    }
    gameshark::load(std::move(cheats));
    if (!g_saveDir.empty()) {
        if (FILE* f = std::fopen((g_saveDir + "/cheats.cfg").c_str(), "r")) {
            char line[512];
            while (std::fgets(line, sizeof(line), f)) {
                std::string name = line;
                while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
                for (int i = 0; i < gameshark::count(); ++i)
                    if (!gameshark::enabled(i) && gameshark::at(i).name == name) { gameshark::setEnabled(i, true); break; }
            }
            std::fclose(f);
        }
    }
    LOGI("Trucos: %d leidos, %d activos", gameshark::count(), gameshark::enabledCount());
}

static void applyMenu(MenuAction action) {
    switch (action) {
        case MenuAction::None: return;
        case MenuAction::Opened: updatePause(); releaseControllers(); refreshSlotInfo(); break;
        case MenuAction::Closed: g_stateOp = {}; releaseControllers(); updatePause(); break;
        case MenuAction::SettingsChanged: applySettings(); break;
        case MenuAction::SaveState: if (!g_stateOp.active) startStateOp(false); break;
        case MenuAction::LoadState: if (!g_stateOp.active) startStateOp(true); break;
        case MenuAction::Reset: restartApp(); break;
        case MenuAction::CheatsChanged:
            saveCheats();
            LOGI("Trucos: %d activos", gameshark::enabledCount());
            break;
    }
    g_padDirty = true;
}

// ---- Mando fisico (Bluetooth / USB) ----------------------------------------------------------
static void publishGamepad() {
    const uint16_t buttons = (uint16_t)(g_keyBits | g_axisBits);
    g_gamepad.latched.fetch_or((uint16_t)(buttons & ~g_gamepad.buttons.load()));
    g_gamepad.buttons = buttons;
}

#ifndef N64_WINDOWS

// Boton del mando -> entrada de la pagina de controles (para asignarlo); 0 si no es de mando
static int padInputForKey(int32_t key) {
    switch (key) {
        case AKEYCODE_BUTTON_A: return PAD_SOUTH;   case AKEYCODE_BUTTON_B: return PAD_EAST;
        case AKEYCODE_BUTTON_X: return PAD_WEST;    case AKEYCODE_BUTTON_Y: return PAD_NORTH;
        case AKEYCODE_BUTTON_L1: return PAD_L1;     case AKEYCODE_BUTTON_R1: return PAD_R1;
        case AKEYCODE_BUTTON_L2: return PAD_L2;     case AKEYCODE_BUTTON_R2: return PAD_R2;
        case AKEYCODE_BUTTON_START: return PAD_START; case AKEYCODE_BUTTON_SELECT: return PAD_SELECT;
        case AKEYCODE_BUTTON_THUMBL: return PAD_L3; case AKEYCODE_BUTTON_THUMBR: return PAD_R3;
        case AKEYCODE_DPAD_UP: return PAD_DPAD_UP;  case AKEYCODE_DPAD_DOWN: return PAD_DPAD_DOWN;
        case AKEYCODE_DPAD_LEFT: return PAD_DPAD_LEFT; case AKEYCODE_DPAD_RIGHT: return PAD_DPAD_RIGHT;
        default: return 0;
    }
}

static int32_t handleKey(const AInputEvent* ev) {
    const int32_t key = AKeyEvent_getKeyCode(ev);
    const bool down = AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN, first = down && AKeyEvent_getRepeatCount(ev) == 0;
    // Asignando un boton: ninguna tecla hace nada salvo asignarse (ni B, ni Atras, ni Select abren o cierran nada)
    if (menu_is_capturing()) {
        if (first) { const int pad = padInputForKey(key); if (pad) applyMenu(menu_capture_pad(pad) ? MenuAction::SettingsChanged : MenuAction::None); }
        return key == AKEYCODE_VOLUME_UP || key == AKEYCODE_VOLUME_DOWN ? 0 : 1;
    }
    // Atras (tambien el gesto desde el borde) y Select / Mode del mando abren y cierran el menu
    if (key == AKEYCODE_BACK || key == AKEYCODE_BUTTON_SELECT || key == AKEYCODE_BUTTON_MODE) {
        if (first) applyMenu(menu_toggle());
        return 1;
    }
    const int pad = padInputForKey(key);
    const bool confirm = key == AKEYCODE_BUTTON_A || key == AKEYCODE_DPAD_CENTER || key == AKEYCODE_ENTER;
    if (menu_is_open()) {
        if ((!pad || pad == PAD_L3 || pad == PAD_R3) && !confirm) return 0;
        if (down) {
            if (confirm) { if (first) applyMenu(menu_key(MenuKey::Select)); }
            else if (key == AKEYCODE_DPAD_UP) applyMenu(menu_key(MenuKey::Up));
            else if (key == AKEYCODE_DPAD_DOWN) applyMenu(menu_key(MenuKey::Down));
            else if (key == AKEYCODE_DPAD_LEFT) applyMenu(menu_key(MenuKey::Left));
            else if (key == AKEYCODE_DPAD_RIGHT) applyMenu(menu_key(MenuKey::Right));
            else if (first && (key == AKEYCODE_BUTTON_B || key == AKEYCODE_BUTTON_START)) applyMenu(menu_key(MenuKey::Back));
        }
        return 1;
    }
    if (!pad) return 0;  // volumen y demas teclas las gestiona el sistema
    if (down) g_keyPads |= 1u << pad; else g_keyPads &= ~(1u << pad);
    g_keyBits = control_map_buttons(menu_control_map(), g_keyPads);
    publishGamepad();
    return 1;
}

static int32_t handleJoystick(const AInputEvent* ev) {
    auto axis = [ev](int32_t id) { return AMotionEvent_getAxisValue(ev, id, 0); };
    float x = axis(AMOTION_EVENT_AXIS_X), y = -axis(AMOTION_EVENT_AXIS_Y);  // Android: hacia abajo es positivo
    const float length = std::hypot(x, y), dead = 0.12f;
    const float scale = length > dead ? std::min(1.f, (length - dead) / (0.95f - dead)) / length : 0.f;  // zona muerta circular
    x *= scale; y *= scale;
    const float hatX = axis(AMOTION_EVENT_AXIS_HAT_X), hatY = axis(AMOTION_EVENT_AXIS_HAT_Y);
    // Gatillos, stick derecho y cruceta, como entradas del mapa de controles
    uint32_t pads = 0;
    const float rx = axis(AMOTION_EVENT_AXIS_Z), ry = axis(AMOTION_EVENT_AXIS_RZ);  // stick derecho
    if (ry < -0.5f) pads |= 1u << PAD_RS_UP;
    if (ry > 0.5f)  pads |= 1u << PAD_RS_DOWN;
    if (rx < -0.5f) pads |= 1u << PAD_RS_LEFT;
    if (rx > 0.5f)  pads |= 1u << PAD_RS_RIGHT;
    // Gatillos: segun el mando llegan como LTRIGGER / RTRIGGER o como BRAKE / GAS
    if (std::max(axis(AMOTION_EVENT_AXIS_LTRIGGER), axis(AMOTION_EVENT_AXIS_BRAKE)) > 0.35f) pads |= 1u << PAD_L2;
    if (std::max(axis(AMOTION_EVENT_AXIS_RTRIGGER), axis(AMOTION_EVENT_AXIS_GAS)) > 0.35f) pads |= 1u << PAD_R2;
    if (hatY < -0.5f) pads |= 1u << PAD_DPAD_UP;
    if (hatY > 0.5f)  pads |= 1u << PAD_DPAD_DOWN;
    if (hatX < -0.5f) pads |= 1u << PAD_DPAD_LEFT;
    if (hatX > 0.5f)  pads |= 1u << PAD_DPAD_RIGHT;
    const uint32_t pressed = pads & ~g_axisPads;
    g_axisPads = pads;
    // Un paso del menu por cada inclinacion desde el centro (cruceta o stick)
    static int s_direction = 0;
    const float mx = hatX != 0.f ? hatX : x, my = hatY != 0.f ? hatY : -y;
    const int direction = my < -0.5f ? 1 : my > 0.5f ? 2 : mx < -0.5f ? 3 : mx > 0.5f ? 4 : 0;
    const bool step = direction && direction != s_direction;
    s_direction = direction;
    if (menu_is_capturing()) {  // asignando un boton: nada navega; lo que siga apretado al terminar no cuenta como paso nuevo
        for (int p = 1; p < PAD_INPUT_COUNT; ++p)
            if (pressed & (1u << p)) { applyMenu(menu_capture_pad(p) ? MenuAction::SettingsChanged : MenuAction::None); break; }
        return 1;
    }
    if (menu_is_open()) {
        static const MenuKey kKeys[] = { MenuKey::Up, MenuKey::Down, MenuKey::Left, MenuKey::Right };
        if (step) applyMenu(menu_key(kKeys[direction - 1]));
        return 1;
    }
    g_axisBits = control_map_buttons(menu_control_map(), pads);
    g_gamepad.stickX = (int8_t)std::lround(x * 80.f); g_gamepad.stickY = (int8_t)std::lround(y * 80.f);
    publishGamepad();
    return 1;
}

static int32_t handleTouch(struct android_app* app, AInputEvent* ev) {
    const int32_t action = AMotionEvent_getAction(ev), act = action & AMOTION_EVENT_ACTION_MASK;
    const int32_t w = ANativeWindow_getWidth(app->window), h = ANativeWindow_getHeight(app->window);
    const size_t actionIndex = (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const bool down = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN;
    const bool allUp = act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL;
    static int32_t s_stickPointer = -1;  // dedo que controla el stick: lo conserva aunque se salga de la zona
    if (act == AMOTION_EVENT_ACTION_DOWN) s_stickPointer = -1;
    // El menu se queda con los dedos del borde izquierdo y, abierto, con todos
    static std::set<int32_t> s_menuPointers;
    if (act == AMOTION_EVENT_ACTION_DOWN) s_menuPointers.clear();
    for (size_t p = 0; p < AMotionEvent_getPointerCount(ev); ++p) {
        const int32_t id = AMotionEvent_getPointerId(ev, p);
        const float x = AMotionEvent_getX(ev, p), y = AMotionEvent_getY(ev, p);
        MenuAction action = MenuAction::None;
        if (down) {
            if (p == actionIndex && menu_pointer_down(id, x, y, w, h, action)) s_menuPointers.insert(id);
        } else if (s_menuPointers.count(id)) {
            if (act == AMOTION_EVENT_ACTION_MOVE) menu_pointer_move(id, x, y, w, h, action);
            else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && p == actionIndex) {
                menu_pointer_up(id, x, y, w, h, action);
                s_menuPointers.erase(id);
            }
        }
        applyMenu(action);
    }
    if (act == AMOTION_EVENT_ACTION_CANCEL) { menu_pointer_cancel(); s_menuPointers.clear(); }
    if (menu_is_open()) { s_stickPointer = -1; g_padDirty = true; return 1; }
    const bool padEnabled = menu_settings().padOpacity > 0;  // oculto del todo: tampoco responde

    uint16_t buttons = 0;
    float nx = 0.f, ny = 0.f;
    if (!allUp && padEnabled && w > 0 && h > 0) {
        float sx, sy, sr;
        stickGeometry((float)h, (float)std::min(w, h), sx, sy, sr);
        const auto layout = padLayout((float)w, (float)h);
        for (size_t p = 0; p < AMotionEvent_getPointerCount(ev); ++p) {
            const int32_t id = AMotionEvent_getPointerId(ev, p);
            if (act == AMOTION_EVENT_ACTION_POINTER_UP && p == actionIndex) {
                if (id == s_stickPointer) s_stickPointer = -1;
                continue;
            }
            if (s_menuPointers.count(id)) continue;
            const float x = AMotionEvent_getX(ev, p), y = AMotionEvent_getY(ev, p);
            if (id != s_stickPointer) {
                bool onDpad = false;
                const uint16_t direction = dpadBits(dpadGeometry((float)std::min(w, h)), x, y, onDpad);
                if (onDpad) { buttons |= direction; continue; }
                // boton mas cercano dentro de su zona de toque (algo mayor que el dibujo)
                const TouchButton* hit = nullptr;
                float best = 1.35f;
                for (const TouchButton& btn : layout) {
                    const float d = std::hypot(x - btn.cx, y - btn.cy) / btn.r;
                    if (d < best) { best = d; hit = &btn; }
                }
                if (hit) { buttons |= hit->mask; continue; }
                if (down && p == actionIndex && s_stickPointer < 0 && std::hypot(x - sx, y - sy) < sr * 2.2f) s_stickPointer = id;
            }
            if (id == s_stickPointer) {
                nx = (x - sx) / sr; ny = -(y - sy) / sr;
                const float len = std::hypot(nx, ny);
                if (len > 1.f) { nx /= len; ny /= len; }
            }
        }
    } else {
        s_stickPointer = -1;
    }
    g_pad1.latched.fetch_or((uint16_t)(buttons & ~g_pad1.buttons.load()));
    g_pad1.buttons = buttons; g_pad1.normX = nx; g_pad1.normY = ny; g_padDirty = true;
    g_pad1.stickX = (int8_t)std::lround(nx * 80.f); g_pad1.stickY = (int8_t)std::lround(ny * 80.f);
    return 1;
}

static int32_t handleInput(struct android_app* app, AInputEvent* ev) {
    if (!ownsUi()) return 0;
    const int32_t type = AInputEvent_getType(ev), source = AInputEvent_getSource(ev);
    if (type == AINPUT_EVENT_TYPE_KEY) return handleKey(ev);
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((source & AINPUT_SOURCE_CLASS_JOYSTICK) != 0) return handleJoystick(ev);
    return (source & AINPUT_SOURCE_CLASS_POINTER) != 0 ? handleTouch(app, ev) : 0;
}

static void handleCmd(struct android_app* app, int32_t cmd) {
    if (!ownsUi()) {  // actividad sustituida: solo suelta su pantalla (sus pausas no afectan al juego)
        if (cmd == APP_CMD_TERM_WINDOW) destroyEgl(g_egl);
        return;
    }
    if (cmd == APP_CMD_INIT_WINDOW && app->window) initEgl(app->window, g_egl);
    else if (cmd == APP_CMD_TERM_WINDOW) releaseSurface(g_egl);
    else if (cmd == APP_CMD_PAUSE) { g_activityResumed = false; updatePause(); flushSaves(); }
    else if (cmd == APP_CMD_RESUME) { g_activityResumed = true; updatePause(); }
    else if (cmd == APP_CMD_STOP) { flushSaves(); audio_out_close(); }  // se libera el dispositivo de audio
    else if (cmd == APP_CMD_LOW_MEMORY) rcp_hle_trim_textures();
    else if (cmd == APP_CMD_WINDOW_RESIZED || cmd == APP_CMD_CONFIG_CHANGED) g_padDirty = true;  // giro de pantalla
    else if (cmd == APP_CMD_GAINED_FOCUS) { g_hasFocus = true; updatePause(); g_padDirty = true; }
    else if (cmd == APP_CMD_LOST_FOCUS) {
        g_hasFocus = false;
        releaseControllers(); menu_pointer_cancel();  // no dejar botones pulsados
        updatePause();
    }
}
#endif  // !N64_WINDOWS

#ifdef N64_QUEST
// ---- Meta Quest: lo que usa quest_main.cpp ----------------------------------------------------
constexpr int kXrPointer = 100;  // identificador de "dedo" del rayo ante el menu

extern "C" void n64_xr_pad(uint16_t buttons, int8_t stickX, int8_t stickY) {
    g_xrPad.latched.fetch_or((uint16_t)(buttons & ~g_xrPad.buttons.load()));
    g_xrPad.buttons = buttons; g_xrPad.stickX = stickX; g_xrPad.stickY = stickY;
}
extern "C" void n64_xr_menu_toggle(void) { applyMenu(menu_toggle()); }
extern "C" int n64_xr_menu_capturing(void) { return menu_is_capturing() ? 1 : 0; }
extern "C" void n64_xr_menu_capture_pad(int padInput) { applyMenu(menu_capture_pad(padInput) ? MenuAction::SettingsChanged : MenuAction::None); }
extern "C" void n64_xr_menu_key(int direction) {
    static const MenuKey kKeys[] = { MenuKey::Up, MenuKey::Down, MenuKey::Left, MenuKey::Right };
    if (direction >= 1 && direction <= 4) applyMenu(menu_key(kKeys[direction - 1]));
}
extern "C" void n64_xr_menu_pointer(int phase, float x, float y, int width, int height) {
    MenuAction action = MenuAction::None;
    if (phase == 0) menu_pointer_down(kXrPointer, x, y, width, height, action);
    else if (phase == 1) menu_pointer_move(kXrPointer, x, y, width, height, action);
    else menu_pointer_up(kXrPointer, x, y, width, height, action);
    applyMenu(action);
}
// Dibuja el cuadro completo (juego y menu) en el framebuffer que OpenXR ha dejado enlazado
static void renderXr(int width, int height) {
    static uint32_t s_frame = 0;
    g_egl.width = width; g_egl.height = height;
    g_xrRendering = true;
    renderFrame(g_egl, s_frame++);
    g_xrRendering = false;
}
#endif

#ifdef N64_WINDOWS
#include "win_main.inc"
#else
extern "C" void android_main(struct android_app* state) {
    state->onAppCmd = handleCmd; state->onInputEvent = handleInput;
    // Android puede destruir la actividad y crear otra en el mismo proceso. Los hilos del juego no se pueden
    // terminar ni repetir: siguen dormidos y la actividad nueva solo recupera la pantalla y los menus
    static bool s_gameStarted = false;
    tl_uiGeneration = ++g_uiOwner;
    g_androidApp = state;
    rcp_hle_gl_lost(); menu_gl_lost();  // los objetos GL que hubiera son de otro contexto
    g_activityResumed = true; g_hasFocus = true;
    if (!s_gameStarted) {
        menu_load_settings(state->activity->internalDataPath);
        if (state->activity->assetManager) { loadRomFromAssets(state->activity->assetManager); loadControlsAtlas(state); }
        rcp_hle_init();
        loadSaves(state->activity->internalDataPath);
        loadCheats(state);  // antes de arrancar los hilos del juego
    }
    menu_init(state);
    applySettings();
    g_stateOp = {};
    releaseControllers();
    if (!s_gameStarted) {
        s_gameStarted = true;
        if (&n64_guest_scheduler && n64_guest_scheduler) { gsched::init(&g_mqMutex, g_rdram); LOGI("Planificador de hilos por prioridad activo"); }
        std::thread(cpuThreadMain).detach();
        std::thread(vblankThreadMain).detach();
        std::thread(timerThreadMain).detach();
    } else {
        LOGI("Actividad recreada: el juego continua donde estaba");
    }
    loadFrameRateSupport();
    showFrameRateOption();
    applySettings();
    uint32_t f = 0, frameSeq = 0;
    uint64_t lastDraw = 0;
#ifdef N64_QUEST
    bool xrTried = false;
#endif
    while (state && !state->destroyRequested) {
        int ev = 0; struct android_poll_source* src = nullptr;
        // En segundo plano se bloquea hasta el siguiente evento de Android: ni dibuja ni consulta
        while (ALooper_pollOnce(g_background.load() ? -1 : 0, nullptr, &ev, (void**)&src) >= 0) { if (src) src->process(state, src); if (state->destroyRequested) break; }
        if (state->destroyRequested) break;
        if (!ownsUi()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        if (g_background.load()) continue;
        detectFrameRate();
        static uint32_t s_statusFrame = 0;
        if (f % 120 == 1 && s_statusFrame != f) {
            s_statusFrame = f;
            LOGI("STATUS: entry=0x%08X cpuRun=%d fault=%d dma=%u mmio=%u sp=%u draws=%u",
                 g_entryPoint, (int)g_cpuRunning.load(), (int)g_cpuFaulted.load(),
                 g_dmaCount.load(), g_mmioOps.load(), g_spTasks.load(), rcp_hle_get_draw_calls()); LOGI("MMIO_POLL: lastR=0x%08X lastW=0x%08X lastFn=0x%08X", g_lastMmioRead.load(), g_lastMmioWrite.load(), g_lastFuncCall.load()); if (g_isSm64) {
            uint32_t p68=(uint32_t)n64_mem_read32(g_rdram,0x8033B068u), p6c=(uint32_t)n64_mem_read32(g_rdram,0x8033B06Cu);
            uint32_t g0=(uint32_t)n64_mem_read32(g_rdram,0x80207D50u), g1=(uint32_t)n64_mem_read32(g_rdram,0x80207D54u);
            uint32_t e0=(p6c>=0x80207D70u && p6c<0x80250000u)?(uint32_t)n64_mem_read32(g_rdram,p6c-0x10u):0u;
            uint32_t e1=(p6c>=0x80207D70u && p6c<0x80250000u)?(uint32_t)n64_mem_read32(g_rdram,p6c-0x08u):0u;
            LOGI("GFX_PTRS: 68=0x%08X 6C=0x%08X | start=[%08X %08X] end=[%08X %08X]", p68, p6c, g0, g1, e0, e1);
        }
        }
#ifdef N64_QUEST
        // Con el contexto EGL listo se intenta OpenXR; si no hay visor ni runtime, la app sigue como en Android
        if (!xrTried && g_egl.display != EGL_NO_DISPLAY && g_egl.context != EGL_NO_CONTEXT) {
            xrTried = true;
            if (!quest_init(state, g_egl.display, g_egl.config, g_egl.context)) LOGE("OpenXR no esta disponible: se dibuja en la ventana de Android");
        }
        if (quest_active()) {  // xrWaitFrame marca el ritmo; los cuadros de la consola se toman en renderFrame
            stateTick();
            quest_frame(renderXr);
            logPerf();
            continue;
        }
#endif
        // Dibujar en cuanto el juego entrega un cuadro o cambia el mando; sin novedades, a 20 Hz.
        // La espera corta mantiene atendida la entrada tactil.
        const uint64_t idle0 = perfNowNs();
        const uint32_t seq = rcp_hle_wait_frame(frameSeq, 4);
        g_renderPerf.idleNs += perfNowNs() - idle0;
        const bool padChanged = g_padDirty.exchange(false);
        stateTick();
        if (seq != frameSeq || padChanged || menu_needs_redraw() || perfNowNs() - lastDraw >= 50000000ull) {
            frameSeq = seq; lastDraw = perfNowNs();
            renderFrame(g_egl, f++);
        }
        logPerf();
    }
    // Actividad destruida. Si ninguna la ha sustituido: dejar el juego detenido y soltar el audio
    flushSaves();
    if (ownsUi()) {
        g_activityResumed = false;
        updatePause();
        audio_out_close();
        menu_pointer_cancel();
        g_androidApp = nullptr;
    }
#ifdef N64_QUEST
    quest_shutdown();
#endif
    destroyEgl(g_egl);
    eglReleaseThread();  // este hilo termina
}
#endif  // N64_WINDOWS


