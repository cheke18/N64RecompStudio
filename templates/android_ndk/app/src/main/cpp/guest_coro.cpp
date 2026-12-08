// Corrutinas del juego (ver n64_coro.h). Solo Windows por ahora: en Android longjmp se queda como estaba
#include "n64_coro.h"
#include "n64_mmio.h"

extern "C" void n64_run_guest(uint8_t* rdram, recomp_context* ctx, uint32_t vram);  // mips_interp.cpp

#ifdef N64_WINDOWS

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <android/log.h>
#include <map>
#include <mutex>

namespace {

// El campo `ra` del jmp_buf del juego guarda esta marca: asi se distingue un punto de vuelta nuestro de un proceso
// recien creado, cuyo `ra` es la funcion por la que empieza
constexpr uint32_t kToken = 0x5E700000u;

struct Point { uint32_t token; void* fiber; jmp_buf host; };
struct Pending { Point* point; uint32_t buffer, value; };
struct Start { uint8_t* rdram; recomp_context* ctx; recomp_func_t* self; uint32_t buffer, value; };

std::mutex g_mutex;
std::map<uint32_t, Point*> g_points;      // jmp_buf del juego -> punto de vuelta
std::map<uint32_t, void*> g_ownFibers;    // jmp_buf con el que nacio una fibra
uint32_t g_nextToken = 0;

// Cambios de tarea (n64_switch_*): cada tarea se distingue por el $sp que guarda al irse y recupera al volver.
// La marca va en `ra`: una direccion guardada que no la tenga es la funcion por la que empieza una tarea nueva
constexpr uint32_t kSwitchToken = 0x5E800000u;
std::map<uint32_t, void*> g_tasks;
thread_local uint32_t t_savedSp = 0, t_loadedSp = 0;
struct Task { uint8_t* rdram; recomp_context* ctx; uint32_t entry; };
thread_local Task t_task{};

thread_local Pending t_pending{};
thread_local Start t_start{};
thread_local bool t_restoring = false;

void* currentFiber() {
    if (!IsThreadAFiber()) ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    return GetCurrentFiber();
}

// La rutina del juego restaura sus registros desde el jmp_buf y deja en v0 el valor devuelto
void restoreRegisters(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self, uint32_t buffer, uint32_t value) {
    ctx->r4 = (gpr)(int32_t)buffer;
    ctx->r5 = (gpr)(int32_t)value;
    t_restoring = true;
    self(rdram, ctx);
}

// Otra fibra nos ha cedido el turno para volver a un punto nuestro
void arrive(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self) {
    const Pending pending = t_pending;
    t_pending = {};
    if (!pending.point) return;
    restoreRegisters(rdram, ctx, self, pending.buffer, pending.value);
    longjmp(pending.point->host, 1);
}

void CALLBACK fiberMain(void*) {
    const Start start = t_start;
    restoreRegisters(start.rdram, start.ctx, start.self, start.buffer, start.value);
    n64_run_guest(start.rdram, start.ctx, (uint32_t)start.ctx->r31);
    // Un proceso no deberia volver: se aparca esta fibra y sigue la que estuviera esperando
    for (;;) {
        void* other = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            for (const auto& entry : g_points)
                if (entry.second->fiber != GetCurrentFiber()) { other = entry.second->fiber; break; }
        }
        __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "Corrutina: la funcion del proceso 0x%08X ha vuelto", start.buffer);
        if (!other) { Sleep(1000); continue; }
        SwitchToFiber(other);
    }
}

void CALLBACK taskMain(void*) {
    const Task task = t_task;
    const uint32_t exit = (uint32_t)task.ctx->r31;  // adonde iria la tarea si su funcion vuelve
    n64_run_guest(task.rdram, task.ctx, task.entry);
    if (exit >= 0x80000400u && exit < 0x80800000u) n64_run_guest(task.rdram, task.ctx, exit);
    for (;;) {
        __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "Corrutina: la tarea 0x%08X ha vuelto", task.entry);
        void* other = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            for (const auto& entry : g_tasks)
                if (entry.second != GetCurrentFiber()) { other = entry.second; break; }
        }
        if (!other) { Sleep(1000); continue; }
        SwitchToFiber(other);
    }
}

}  // namespace

extern "C" void n64_switch_enter(recomp_context* ctx) { ctx->r31 = (gpr)(int32_t)kSwitchToken; }
extern "C" void n64_switch_save(recomp_context* ctx) { t_savedSp = (uint32_t)ctx->r29; }
extern "C" void n64_switch_load(recomp_context* ctx) { t_loadedSp = (uint32_t)ctx->r29; }

// Los registros de la tarea de destino ya estan en `ctx` (los ha cargado la rutina del juego desde su pila)
extern "C" void n64_switch_leave(uint8_t* rdram, recomp_context* ctx, uint32_t target) {
    const uint32_t from = t_savedSp, to = t_loadedSp;  // from = 0: la tarea que se va no guardo nada (ha terminado)
    t_savedSp = 0;
    const bool resumes = target == kSwitchToken;
    if (resumes && to == from) return;
    void* here = currentFiber();
    void* next = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (from) g_tasks[from] = here;
        const auto found = g_tasks.find(to);
        if (found != g_tasks.end()) {
            if (resumes) next = found->second;
            else {  // tarea nueva sobre la pila de otra que ya no existe
                if (found->second != here) DeleteFiber(found->second);
                g_tasks.erase(found);
            }
        }
    }
    if (!resumes) {
        t_task = { rdram, ctx, target };
        next = CreateFiberEx(64 * 1024, 4 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, taskMain, nullptr);
        if (next) {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_tasks[to] = next;
        }
    }
    if (next && next != here) SwitchToFiber(next);
    else if (!next) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "Corrutina: no hay tarea para sp=0x%08X", to);
}

extern "C" jmp_buf* n64_setjmp_mark(uint8_t* rdram, recomp_context* ctx, uint32_t raOffset) {
    const uint32_t buffer = (uint32_t)ctx->r4;
    void* fiber = currentFiber();
    std::lock_guard<std::mutex> lk(g_mutex);
    Point*& point = g_points[buffer];
    if (!point) { point = new Point(); point->token = kToken | (++g_nextToken & 0xFFFFFu); }
    point->fiber = fiber;
    n64_mem_write32(rdram, (uint64_t)(int32_t)(buffer + raOffset), point->token);
    return &point->host;
}

extern "C" int n64_longjmp(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self, uint32_t raOffset) {
    if (t_restoring) { t_restoring = false; return 0; }
    const uint32_t buffer = (uint32_t)ctx->r4, value = (uint32_t)ctx->r5;
    const uint32_t token = (uint32_t)n64_mem_read32(rdram, (uint64_t)(int32_t)(buffer + raOffset));
    void* here = currentFiber();
    Point* point = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto it = g_points.find(buffer);
        if (it != g_points.end() && it->second->token == token) point = it->second;
    }
    if (point) {
        t_pending = { point, buffer, value };
        if (point->fiber != here) SwitchToFiber(point->fiber);
        arrive(rdram, ctx, self);
        return 1;
    }
    if ((token & 0xFFF00000u) == kToken) return 0;  // marca de otro jmp_buf copiado: sin soporte
    // Proceso nuevo: su fibra empieza por la funcion que diga `ra`. Si ese jmp_buf tuvo antes otra, ya no se usa
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto old = g_ownFibers.find(buffer);
        if (old != g_ownFibers.end() && old->second != here) {
            for (auto it = g_points.begin(); it != g_points.end();) {
                if (it->second->fiber == old->second) { delete it->second; it = g_points.erase(it); }
                else ++it;
            }
            DeleteFiber(old->second);
            g_ownFibers.erase(old);
        }
    }
    t_start = { rdram, ctx, self, buffer, value };
    void* fiber = CreateFiberEx(64 * 1024, 4 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, fiberMain, nullptr);
    if (!fiber) return 0;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_ownFibers[buffer] = fiber;
    }
    t_pending = {};
    SwitchToFiber(fiber);
    arrive(rdram, ctx, self);
    return 1;
}

#else

extern "C" jmp_buf* n64_setjmp_mark(uint8_t*, recomp_context*, uint32_t) { return nullptr; }
extern "C" int n64_longjmp(uint8_t*, recomp_context*, recomp_func_t*, uint32_t) { return 0; }
extern "C" void n64_switch_enter(recomp_context*) {}
extern "C" void n64_switch_save(recomp_context*) {}
extern "C" void n64_switch_load(recomp_context*) {}
extern "C" void n64_switch_leave(uint8_t* rdram, recomp_context* ctx, uint32_t target) { n64_run_guest(rdram, ctx, target); }

#endif
