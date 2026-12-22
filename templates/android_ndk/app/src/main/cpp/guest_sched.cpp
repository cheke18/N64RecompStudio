#include "guest_sched.h"
#include <thread>

#include <android/log.h>
#include <chrono>
#include <condition_variable>
#include <vector>

#include "recomp.h"

namespace gsched {

std::atomic<bool> g_preempt{ false };

namespace {

using Clock = std::chrono::steady_clock;

struct Thread {
    uint32_t key = 0;
    uint32_t pointer = 0;  // como la nombra el juego: puede ser una direccion de la TLB
    Wait wait = Wait::None;
    uint32_t queue = 0;
    uint64_t order = 0;  // antiguedad entre los de igual prioridad
    std::atomic<bool> dead{ false };
    bool stopped = false;  // osStopThread: no corre hasta otro osStartThread
    std::atomic<bool> demoted{ false };  // perdio el turno sin enterarse: debe recuperarlo en su siguiente punto de relevo
    Clock::time_point wake{};
    std::condition_variable cv;
};

std::mutex* g_mutex = nullptr;
uint8_t* g_ram = nullptr;
std::atomic<bool> g_active{ false };
std::vector<Thread*> g_threads;  // nunca se liberan: son pocos y su hilo nativo puede seguir consultandolos
std::atomic<Thread*> g_running{ nullptr };  // se escribe con el mutex; preemptPoint lo consulta sin el
uint64_t g_order = 0;
Clock::time_point g_preemptSince;
thread_local Thread* t_self = nullptr;
thread_local bool t_interruptsOff = false;  // __osDisableInt: no cede el turno a otro mas prioritario

int32_t word(uint32_t physical) { return (int32_t)n64_mem_read32(g_ram, (uint64_t)(0x80000000u + physical)); }
int32_t priority(const Thread* t) { return word(t->key + 4u); }

Thread* find(uint32_t key) {
    for (Thread* t : g_threads) if (!t->dead && t->key == key) return t;
    return nullptr;
}

bool ready(const Thread* t) {
    if (t->dead || t->stopped) return false;
    if (t->wait == Wait::None) return true;
    if (t->wait == Wait::Host) return false;
    if (t->wait == Wait::Sleep) return Clock::now() >= t->wake;
    const uint32_t q = t->queue & 0x007FFFFFu;
    const int32_t valid = word(q + 8u), count = word(q + 16u);
    return t->wait == Wait::Recv ? valid > 0 : valid < (count > 0 ? count : 1);
}

Thread* best(const Thread* excluded) {
    Thread* found = nullptr;
    int32_t foundPriority = 0;
    for (Thread* t : g_threads) {
        if (t == excluded || !ready(t)) continue;
        const int32_t p = priority(t);
        if (!found || p > foundPriority || (p == foundPriority && t->order < found->order)) { found = t; foundPriority = p; }
    }
    return found;
}

// __osRunningThread del juego. libultra guarda seguidos el hilo centinela { next = 0, pri = -1 }, __osRunQueue (que aqui
// siempre apunta al centinela: las colas de hilos no se usan), __osActiveQueue y __osRunningThread. Hay juegos que la leen
// para saber que hilo son (Battle for Naboo: sin ella mandaba la respuesta de su gestor de pak a un hilo nulo y giraba)
uint32_t g_runningSlot = 0;  // direccion fisica de __osRunningThread, 0 = sin encontrar
int g_runningScans = 0;
bool sentinelAt(uint32_t p) {
    const uint32_t queue = (uint32_t)word(p + 8u);
    if (word(p) != 0 || word(p + 4u) != -1 || (queue & 0x007FFFFFu) != p) return false;
    const uint32_t top = queue >> 29;
    return top == 4u || (top != 0u && top < 4u);  // KSEG0 o una ventana de la TLB
}
void findRunningSlot() {
    if (g_runningSlot || g_runningScans >= 16) return;
    ++g_runningScans;
    for (uint32_t p = 0x400u; p < 0x007FFFE0u; p += 4u) {
        if (!sentinelAt(p)) continue;
        const uint32_t active = (uint32_t)word(p + 12u) & 0x007FFFFFu;
        bool known = false;  // la cabeza de la lista de hilos creados: uno de los que ya conocemos
        for (const Thread* t : g_threads) if (t->key == active) known = true;
        if (!known) continue;
        g_runningSlot = p + 16u;
        __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "__osRunningThread del juego en 0x%06X", g_runningSlot);
        return;
    }
}
void publishRunning(const Thread* t) {
    if (g_runningSlot && t->pointer && sentinelAt(g_runningSlot - 16u)) n64_mem_write32(g_ram, (uint64_t)(0x80000000u + g_runningSlot), t->pointer);
}

// Si nadie tiene el turno, se entrega al listo de mayor prioridad
void schedule() {
    if (g_running) return;
    if (Thread* next = best(nullptr)) {
        g_running = next;
        g_preempt = false;  // es el de mayor prioridad: cualquier aviso anterior era para otro
        next->wait = Wait::None;
        publishRunning(next);
        next->cv.notify_one();
    }
}

void release(Thread* self) {
    if (g_running == self) g_running = nullptr;
}

// Quien recibe el turno es avisado; solo hace falta sondear si nadie lo tiene (esperas con plazo)
void waitTurn(std::unique_lock<std::mutex>& lk, Thread* self) {
    while (g_running != self) {
        schedule();
        if (g_running != self) self->cv.wait_for(lk, std::chrono::milliseconds(g_running ? 50 : 4));
    }
}

void acquire(std::unique_lock<std::mutex>& lk) {
    Thread* self = t_self;
    waitTurn(lk, self);
    self->wait = Wait::None;
    self->demoted = false;
}

}  // namespace

void init(std::mutex* queues, uint8_t* rdram) {
    g_mutex = queues;
    g_ram = rdram;
    g_active = true;
}

bool active() { return g_active.load(std::memory_order_relaxed); }
bool isGuest() { return t_self != nullptr; }
uint32_t currentKey() { return t_self ? t_self->key : 0u; }

bool start(uint32_t key, uint32_t pointer) {
    if (Thread* t = find(key)) {  // ya existe: osStartThread solo reanuda uno detenido
        if (t->stopped) { t->stopped = false; t->order = ++g_order; }
        if (pointer) t->pointer = pointer;
        return false;
    }
    auto* t = new Thread;
    t->key = key;
    t->pointer = pointer;
    t->order = ++g_order;
    g_threads.push_back(t);
    findRunningSlot();
    return true;
}

void adopt(uint32_t key, std::unique_lock<std::mutex>& lk) {
    t_self = find(key);
    if (t_self) acquire(lk);
}

void stop(std::unique_lock<std::mutex>& lk, uint32_t key) {
    Thread* t = find(key);
    if (!t) return;
    t->stopped = true;
    if (t != t_self) return;  // otro hilo: solo el actual tiene el turno
    release(t);
    schedule();
    acquire(lk);
}

void destroy(std::unique_lock<std::mutex>& lk, uint32_t key) {
    Thread* t = find(key);
    if (!t) return;
    t->dead = true;  // un osCreateThread posterior con la misma estructura crea un hilo nuevo
    if (t != t_self) return;
    release(t);
    schedule();
    while (true) t->cv.wait(lk);  // el hilo se destruye a si mismo: no vuelve nunca
}

void exit() {
    if (!t_self) return;
    t_self->dead = true;
    release(t_self);
    t_self = nullptr;
    schedule();
}

void retireAll() {
    for (Thread* t : g_threads) t->dead = true;  // los que esperan turno ya no lo reciben
    g_running = nullptr;
    t_self = nullptr;     // el hilo actual sigue como el de arranque
    g_runningSlot = 0;    // la libultra nueva tiene __osRunningThread en otro sitio
    g_runningScans = 0;
}

bool holds() { return t_self && g_running == t_self; }

void orphan(std::unique_lock<std::mutex>& lk) {
    Thread* self = t_self;
    if (!self) return;
    self->wait = Wait::Host;  // nunca esta listo
    release(self);
    schedule();
    while (true) self->cv.wait(lk);
}

void waitSlice(std::unique_lock<std::mutex>& lk, Wait kind, uint32_t queue) {
    Thread* self = t_self;
    if (!self) return;
    self->wait = kind;
    self->queue = queue;
    self->demoted = false;
    if (g_running == self) { g_running = nullptr; self->order = ++g_order; }
    schedule();
    if (g_running != self) {
        // Con el turno ocupado quien lo entregue avisa: sondear cada 4 ms gastaba mas CPU que el propio juego
        self->cv.wait_for(lk, std::chrono::milliseconds(g_running ? 50 : 4));
        schedule();
    }
}

void signal() {
    if (!g_running) { schedule(); return; }
    const Thread* next = best(g_running);
    if (next && priority(next) > priority(g_running) && !g_preempt.load()) {
        g_preemptSince = Clock::now();
        g_preempt = true;
    }
}

bool waiterAbove(uint32_t queue) {
    if (!t_self || g_running != t_self) return false;
    for (const Thread* t : g_threads)
        if (!t->dead && !t->stopped && t->wait == Wait::Recv && ((t->queue ^ queue) & 0x007FFFFFu) == 0u && priority(t) > priority(t_self))
            return true;
    return false;
}

void checkpoint(std::unique_lock<std::mutex>& lk) {
    Thread* self = t_self;
    if (!self) return;
    if (g_running != self) {
        if (self->demoted || g_running == nullptr) acquire(lk);
        return;
    }
    if (t_interruptsOff) return;
    const Thread* next = best(self);
    g_preempt = false;
    if (next && priority(next) > priority(self)) {
        g_running = nullptr;  // conserva su antiguedad: vuelve el primero entre los de su prioridad
        schedule();
        acquire(lk);
    }
}

void yield(std::unique_lock<std::mutex>& lk) {
    Thread* self = t_self;
    if (!self || g_running != self) return;
    g_running = nullptr;
    self->order = ++g_order;
    schedule();
    acquire(lk);
}

void sleep(std::unique_lock<std::mutex>& lk, uint32_t ms) {
    Thread* self = t_self;
    if (!self) return;
    self->wait = Wait::Sleep;
    self->wake = Clock::now() + std::chrono::milliseconds(ms);
    release(self);
    waitTurn(lk, self);
}

bool detach(std::unique_lock<std::mutex>&) {
    Thread* self = t_self;
    if (!self || g_running != self || t_interruptsOff) return false;
    self->wait = Wait::Host;
    release(self);
    schedule();
    return true;
}

void attach(std::unique_lock<std::mutex>& lk) {
    Thread* self = t_self;
    if (!self) return;
    self->wait = Wait::None;  // conserva su antiguedad: vuelve el primero entre los de su prioridad
    signal();
    acquire(lk);
}

void watchdog() {
    if (!g_active) return;
    std::lock_guard<std::mutex> lk(*g_mutex);
    static Clock::time_point s_last;
    const Clock::time_point now = Clock::now();
    if (now - s_last > std::chrono::milliseconds(100)) g_preemptSince = now;  // hubo una parada (segundo plano)
    s_last = now;
    {   // diagnostico: estado de cada hilo del juego cada 4 s (8 veces), para ver quien espera a quien
        static Clock::time_point s_dump = now;
        static int s_dumps = 0;
        if (s_dumps < 8 && now - s_dump > std::chrono::seconds(4)) {
            s_dump = now; ++s_dumps;
            static const char* const kinds[] = { "listo", "Recv", "Send", "Sleep", "Host" };
            for (const Thread* t : g_threads) {
                if (t->dead) continue;
                __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", "HILOS #%d: 0x%06X pri=%d %s%s cola=0x%06X (ocupados %d de %d) %s", s_dumps, t->key, priority(t),
                                    kinds[(int)t->wait], t->stopped ? " (parado)" : "", t->queue & 0x7FFFFFu, word((t->queue & 0x7FFFFFu) + 8u),
                                    word((t->queue & 0x7FFFFFu) + 16u), g_running.load() == t ? "CORRIENDO" : "");
            }
        }
    }
    if (!g_running) { schedule(); return; }
    // Hay mensajes que llegan sin avisar al planificador (colas que el juego rellena, avisos del runtime): si quien corre
    // es menos prioritario que un hilo listo, se pide el relevo (Harvest Moon 64, Hot Wheels, EA: hilos de pri 150/254
    // con un mensaje pendiente que no corrian nunca)
    if (!g_preempt.load()) {
        const Thread* ready = best(g_running);
        if (ready && priority(ready) > priority(g_running)) { g_preemptSince = now; g_preempt = true; }
    }
    if (!g_preempt.load() || now - g_preemptSince < std::chrono::milliseconds(100)) return;
    const Thread* next = best(g_running);
    if (!next || priority(next) <= priority(g_running)) { g_preempt = false; return; }
    static int s_logs = 0;
    if (s_logs < 20) { ++s_logs; __android_log_print(ANDROID_LOG_WARN, "N64RecompPort", "Planificador: el hilo 0x%06X no entrega el turno", g_running.load()->key); }
    g_running.load()->demoted = true;
    g_running = nullptr;
    g_preempt = false;
    schedule();
}

bool interruptsEnabled() { return !t_interruptsOff; }
void interrupts(bool enabled) { t_interruptsOff = !enabled; }

void parkIfRetired() {
    if (t_self && t_self->dead.load(std::memory_order_relaxed)) for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
}

void preemptPoint() {
    if (t_interruptsOff) return;
    Thread* self = t_self;
    // El aviso es para quien tiene el turno (o lo perdio sin saberlo). Se comprueba sin el mutex: esto corre
    // en cada entrada a una funcion mientras haya aviso, y los demas hilos no deben disputar el candado
    if (!self || (g_running.load(std::memory_order_relaxed) != self && !self->demoted.load(std::memory_order_relaxed))) return;
    std::unique_lock<std::mutex> lk(*g_mutex);
    if (g_running == self || self->demoted) checkpoint(lk);
}

}  // namespace gsched
