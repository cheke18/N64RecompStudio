// Corrutinas del juego (ver n64_coro.h). Solo Windows por ahora: en Android longjmp se queda como estaba
#include "n64_coro.h"
#include "n64_mmio.h"

extern "C" void n64_run_guest(uint8_t* rdram, recomp_context* ctx, uint32_t vram);  // mips_interp.cpp
extern "C" void n64_interp_restore(uint8_t* rdram, recomp_context* ctx, uint32_t vram);
extern "C" int n64_interp_run_to(uint8_t* rdram, recomp_context* ctx, uint32_t vram, uint32_t stopAt, uint32_t raOffset, uint32_t* saved);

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
#include <vector>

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

// Tareas cooperativas (n64_green_*): se distinguen por el $sp con el que ceden
std::map<uint32_t, void*> g_green;          // $sp de la tarea suspendida -> su fibra
std::map<void*, void*> g_greenCaller;       // fibra de tarea -> fibra del planificador que le dio el turno
std::vector<void*> g_greenDone;             // fibras de tareas que ya volvieron, por borrar
thread_local Task t_green{};

thread_local Pending t_pending{};
thread_local Start t_start{};
thread_local bool t_restoring = false;
thread_local bool t_justRestored = false;  // el longjmp del juego se esta ejecutando para restaurar registros (ver n64_longjmp_tail)

// Corrutinas en la pila de quien las reanuda (n64_coro_branch)
struct Branch { uint8_t* rdram; recomp_context* ctx; const recomp_context* entry; recomp_func_t* self; uint32_t buffer; };
std::map<uint32_t, void*> g_branches;       // jmp_buf del que la lanzo -> su fibra
std::map<void*, void*> g_branchWaiting;     // fibra de la corrutina -> la que espera en su arranque (hasta que ceda)
thread_local Branch t_branch{};
thread_local uint32_t t_branchMark = 0;     // jmp_buf cuyo setjmp no se vuelve a marcar (lo repite la fibra nueva)

// Una fibra tiene una sola pila de host, asi que como mucho un contexto guardado vivo: las entradas con $sp anteriores sobran.
// Dejarlas permitia borrar dos veces la misma fibra (monton corrupto) o saltar a una ya borrada. Con g_mutex tomado
void forgetTask(void* fiber) {
    for (auto it = g_tasks.begin(); it != g_tasks.end();) {
        if (it->second == fiber) it = g_tasks.erase(it);
        else ++it;
    }
}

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
    // Si la funcion del proceso vuelve, lo hace a donde diga $ra, que el motor deja apuntando a su propio inicio: vuelve a empezar
    // (WWF Attitude tiene procesos que acaban su trabajo y se relanzan despues de ceder el turno)
    uint32_t at = (uint32_t)start.ctx->r31;
    for (;;) {
        n64_run_guest(start.rdram, start.ctx, at);
        const uint32_t back = (uint32_t)start.ctx->r31;
        if (back != at || back < 0x80000400u || back >= 0x80800000u) break;
    }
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

// Repite la rutina de arranque desde su principio: su setjmp sigue apuntando a la pila de quien la lanzo, asi que el cuerpo
// queda en esta fibra. Solo se llega a volver si el cuerpo no cedio nunca y no acaba con un longjmp
void CALLBACK branchMain(void*) {
    const Branch branch = t_branch;
    *branch.ctx = *branch.entry;
    t_branchMark = branch.buffer;
    branch.self(branch.rdram, branch.ctx);
    for (;;) {
        void* caller = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            const auto found = g_branchWaiting.find(GetCurrentFiber());
            if (found != g_branchWaiting.end()) { caller = found->second; g_branchWaiting.erase(found); }
        }
        t_pending = {};
        if (caller) { SwitchToFiber(caller); continue; }
        __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "Corrutina: la de 0x%08X ha vuelto sin nadie esperando", branch.buffer);
        Sleep(1000);
    }
}

void CALLBACK greenMain(void*) {
    const Task task = t_green;
    n64_run_guest(task.rdram, task.ctx, task.entry);
    void* here = GetCurrentFiber();
    void* caller = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        caller = g_greenCaller[here];
        g_greenCaller.erase(here);
        g_greenDone.push_back(here);
    }
    SwitchToFiber(caller);  // la tarea ha terminado: no se vuelve aqui
}

}  // namespace

extern "C" void n64_green_run(uint8_t* rdram, recomp_context* ctx, uint32_t target, uint32_t resume) {
    void* here = currentFiber();
    void* next = nullptr;
    const uint32_t key = (uint32_t)ctx->r29;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        for (void* done : g_greenDone) DeleteFiber(done);
        g_greenDone.clear();
        const auto found = g_green.find(key);
        if (found != g_green.end()) {
            if (target == resume) next = found->second;
            else if (found->second != here) { g_greenCaller.erase(found->second); DeleteFiber(found->second); }
            g_green.erase(found);
        }
    }
    if (!next) {
        if (target == resume) { n64_run_guest(rdram, ctx, target); return; }  // sin fibra: solo restaura y vuelve
        t_green = { rdram, ctx, target };
        next = CreateFiberEx(64 * 1024, 4 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, greenMain, nullptr);
        if (!next) { n64_run_guest(rdram, ctx, target); return; }
    }
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_greenCaller[next] = here;
    }
    SwitchToFiber(next);
}

extern "C" int n64_green_leave(uint8_t*, recomp_context* ctx) {
    void* here = currentFiber();
    void* caller = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto found = g_greenCaller.find(here);
        if (found == g_greenCaller.end()) return 0;  // no es una tarea: el epilogo sigue como esta
        caller = found->second;
        g_green[(uint32_t)ctx->r29] = here;
    }
    SwitchToFiber(caller);
    return 1;
}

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
        if (from) { forgetTask(here); g_tasks[from] = here; }
        const auto found = g_tasks.find(to);
        if (found != g_tasks.end()) {
            if (resumes) next = found->second;
            else {  // tarea nueva sobre la pila de otra que ya no existe
                void* const old = found->second;
                forgetTask(old);
                if (old != here) DeleteFiber(old);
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
    if (t_branchMark == buffer) {  // fibra nueva de n64_coro_branch: el punto sigue siendo el de quien la lanzo
        t_branchMark = 0;
        n64_mem_write32(rdram, (uint64_t)(int32_t)(buffer + raOffset), point->token);
        return nullptr;
    }
    point->fiber = fiber;
    n64_mem_write32(rdram, (uint64_t)(int32_t)(buffer + raOffset), point->token);
    return &point->host;
}

extern "C" int n64_coro_branch(uint8_t* rdram, recomp_context* ctx, const recomp_context* entry, recomp_func_t* self, recomp_func_t* longjmpFn) {
    const uint32_t buffer = (uint32_t)ctx->r4;
    void* here = currentFiber();
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto old = g_branches.find(buffer);
        if (old != g_branches.end() && old->second != here) {  // la corrutina anterior de este objeto ya no se usa
            for (auto it = g_points.begin(); it != g_points.end();) {
                if (it->second->fiber == old->second) { delete it->second; it = g_points.erase(it); }
                else ++it;
            }
            g_branchWaiting.erase(old->second);
            DeleteFiber(old->second);
            g_branches.erase(old);
        }
    }
    t_branch = { rdram, ctx, entry, self, buffer };
    void* fiber = CreateFiberEx(64 * 1024, 4 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, branchMain, nullptr);
    if (!fiber) return 0;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_branches[buffer] = fiber;
        g_branchWaiting[fiber] = here;
    }
    t_pending = {};
    SwitchToFiber(fiber);
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_branchWaiting.erase(fiber);
    }
    arrive(rdram, ctx, longjmpFn);  // ha cedido (longjmp a nuestro punto): no vuelve
    return 1;                       // ha terminado sin ceder: el resto de la rutina ya se ejecuto en la fibra
}

extern "C" int n64_longjmp(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self, uint32_t raOffset) {
    if (t_restoring) { t_restoring = false; t_justRestored = true; return 0; }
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

// Resto del longjmp del juego cuando esta sin traducir: si es una restauracion de registros, se interpreta hasta su `jr ra`
extern "C" void n64_longjmp_tail(uint8_t* rdram, recomp_context* ctx, uint32_t vram) {
    if (t_justRestored) { t_justRestored = false; n64_interp_restore(rdram, ctx, vram); }
    else n64_interp_call(rdram, ctx, vram);
}

// Cambio de proceso de una sola rutina: la mitad que guarda el contexto se ejecuta en el interprete hasta el salto al longjmp.
// Aqui el proceso que se va queda marcado como un setjmp (su marco de host es este) y el salto va por n64_longjmp
extern "C" void n64_task_switch(uint8_t* rdram, recomp_context* ctx, uint32_t entry, uint32_t longjmpAddr, recomp_func_t* longjmpFn, uint32_t raOffset) {
    uint32_t cur = 0;
    const uint32_t returnTo = (uint32_t)ctx->r31;  // un llamador interpretado sigue en $ra al volver
    if (!n64_interp_run_to(rdram, ctx, entry, longjmpAddr, raOffset, &cur) || !cur) return;  // termino sola: nada que cambiar
    const uint32_t next = (uint32_t)ctx->r4;
    jmp_buf* jb = nullptr;
    {
        void* fiber = currentFiber();
        std::lock_guard<std::mutex> lk(g_mutex);
        Point*& point = g_points[cur];
        if (!point) { point = new Point(); point->token = kToken | (++g_nextToken & 0xFFFFFu); }
        point->fiber = fiber;
        n64_mem_write32(rdram, (uint64_t)(int32_t)(cur + raOffset), point->token);
        jb = &point->host;
    }
    if (setjmp(*jb)) { ctx->r2 = (gpr)(int32_t)cur; ctx->r31 = (gpr)(int32_t)returnTo; return; }  // volvemos: el longjmp del juego deja en v0 la estructura del proceso
    ctx->r4 = (gpr)(int32_t)next;
    ctx->r5 = 0;
    n64_longjmp(rdram, ctx, longjmpFn, raOffset);
}

// Cambio de proceso de una rutina que guarda en $a1 y carga de $a0: el proceso que se va queda como un setjmp en la estructura de
// $a1 (se escriben los mismos registros que la rutina: $sp, $fp, $gp y $s0-$s7; $ra lo ocupa la marca) y se salta al longjmp de
// la de $a0. Al volver a el con un longjmp, el del juego restaura esos registros y este setjmp sigue donde se quedo
// Devuelve 1 si el cambio se ha hecho (el llamador sale), 0 si el cuerpo de la rutina debe ejecutarse (restaurar los registros del proceso al
// que se cambia; con `selfSwap` no hay un longjmp aparte y se usa el cuerpo de la propia rutina, que antes guarda en $a1: una zona libre de la
// RDRAM, ya que lo guardado ya esta en la estructura del proceso que se va)
extern "C" int n64_swap_context(uint8_t* rdram, recomp_context* ctx, uint32_t, recomp_func_t* longjmpFn, uint32_t raOffset, uint32_t selfSwap) {
    if (t_restoring) { t_restoring = false; return 0; }
    const uint32_t next = (uint32_t)ctx->r4, cur = (uint32_t)ctx->r5;
    const uint32_t returnTo = (uint32_t)ctx->r31;
    const gpr regs[11] = { ctx->r29, ctx->r30, ctx->r28, ctx->r16, ctx->r17, ctx->r18, ctx->r19, ctx->r20, ctx->r21, ctx->r22, ctx->r23 };
    jmp_buf* jb = nullptr;
    {
        void* fiber = currentFiber();
        std::lock_guard<std::mutex> lk(g_mutex);
        Point*& point = g_points[cur];
        if (!point) { point = new Point(); point->token = kToken | (++g_nextToken & 0xFFFFFu); }
        point->fiber = fiber;
        jb = &point->host;
        // Mismo orden que la rutina: $ra(0) $sp(4) $fp(8) $gp(12) $s0..$s7(16..44)
        const uint32_t offsets[11] = { 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44 };
        n64_mem_write32(rdram, (uint64_t)(int32_t)(cur + raOffset), point->token);
        for (int i = 0; i < 11; ++i) n64_mem_write32(rdram, (uint64_t)(int32_t)(cur + raOffset + offsets[i]), (uint32_t)regs[i]);
    }
    if (setjmp(*jb)) { ctx->r31 = (gpr)(int32_t)returnTo; return 1; }
    ctx->r4 = (gpr)(int32_t)next;
    ctx->r5 = (gpr)(int32_t)(selfSwap ? 0x80000240u : 0u);
    if (!n64_longjmp(rdram, ctx, longjmpFn, raOffset)) {  // sin soporte para esa estructura: se ejecuta el cuerpo normal
        ctx->r4 = (gpr)(int32_t)next; ctx->r5 = (gpr)(int32_t)cur; ctx->r31 = (gpr)(int32_t)returnTo;
        return 0;
    }
    return 1;
}

// Arranque de un proceso en pila nueva: el proceso corre en una fibra propia y quien lo lanza espera a que alguno haga longjmp a su estructura
extern "C" void n64_spawn_stack(uint8_t* rdram, recomp_context* ctx, recomp_func_t* longjmpFn) {
    const uint32_t entry = (uint32_t)ctx->r5;
    ctx->r29 = ctx->r4;  // $sp = $a0
    ctx->r4 = ctx->r6;   // $a0 = $a2
    t_task = { rdram, ctx, entry };
    void* fiber = CreateFiberEx(64 * 1024, 4 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, taskMain, nullptr);
    if (!fiber) { n64_run_guest(rdram, ctx, entry); return; }
    t_pending = {};
    SwitchToFiber(fiber);
    arrive(rdram, ctx, longjmpFn);  // alguien ha hecho longjmp a un punto de este proceso: se completa aqui
}

#else

extern "C" void n64_spawn_stack(uint8_t* rdram, recomp_context* ctx, recomp_func_t*) {
    const uint32_t entry = (uint32_t)ctx->r5;
    ctx->r29 = ctx->r4;
    ctx->r4 = ctx->r6;
    n64_run_guest(rdram, ctx, entry);
}
extern "C" int n64_swap_context(uint8_t*, recomp_context*, uint32_t, recomp_func_t*, uint32_t, uint32_t) { return 0; }
extern "C" void n64_task_switch(uint8_t* rdram, recomp_context* ctx, uint32_t entry, uint32_t, recomp_func_t*, uint32_t) { n64_interp_call(rdram, ctx, entry); }
extern "C" jmp_buf* n64_setjmp_mark(uint8_t*, recomp_context*, uint32_t) { return nullptr; }
extern "C" int n64_longjmp(uint8_t*, recomp_context*, recomp_func_t*, uint32_t) { return 0; }
extern "C" int n64_coro_branch(uint8_t*, recomp_context*, const recomp_context*, recomp_func_t*, recomp_func_t*) { return 0; }
extern "C" void n64_longjmp_tail(uint8_t* rdram, recomp_context* ctx, uint32_t vram) { n64_interp_call(rdram, ctx, vram); }
extern "C" void n64_green_run(uint8_t* rdram, recomp_context* ctx, uint32_t target, uint32_t) { n64_run_guest(rdram, ctx, target); }
extern "C" int n64_green_leave(uint8_t*, recomp_context*) { return 0; }
extern "C" void n64_switch_enter(recomp_context*) {}
extern "C" void n64_switch_save(recomp_context*) {}
extern "C" void n64_switch_load(recomp_context*) {}
extern "C" void n64_switch_leave(uint8_t* rdram, recomp_context* ctx, uint32_t target) { n64_run_guest(rdram, ctx, target); }

#endif

// Salida de proceso al estilo longjmp (ver n64_coro.h): marcas anidadas de este hilo, la mas reciente primero
namespace {
thread_local n64_esc_mark* t_escTop = nullptr;
}

extern "C" void n64_esc_enter(n64_esc_mark* mark, recomp_context* ctx) {
    mark->sp = (uint32_t)ctx->r29;
    mark->prev = t_escTop;
    t_escTop = mark;
}

extern "C" void n64_esc_leave(n64_esc_mark* mark) {
    if (t_escTop == mark) t_escTop = mark->prev;
}

extern "C" void n64_esc_after(recomp_context* ctx) {
    const uint32_t sp = (uint32_t)ctx->r29;
    for (n64_esc_mark* mark = t_escTop; mark; mark = mark->prev) {
        if (mark->sp != sp) continue;
        t_escTop = mark->prev;
        longjmp(mark->jb, 1);
    }
}
