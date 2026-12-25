#include "mips_interp.h"

#include <android/log.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>

#include "n64_mmio.h"
#include "libultra_sig.h"
#include "guest_sched.h"

#define INTERP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)
#define INTERP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", __VA_ARGS__)

extern "C" {
void n64_trace_func(uint32_t vram);
void n64_spin_yield(void);
void n64_os_get_count(uint8_t* rdram, recomp_context* ctx);
void n64_log_jalr(uint32_t vram, int found);
// Ganchos de libultra del runtime (main.cpp) a los que apunta el reconocedor por firma (libultra_sig.h)
void n64_on_os_create_thread(uint8_t* rdram, uint32_t tAddr, uint32_t id, uint32_t entry, uint32_t arg, uint32_t sp);
void n64_os_recv_mesg(uint8_t*, recomp_context*); void n64_os_send_mesg(uint8_t*, recomp_context*); void n64_os_jam_mesg(uint8_t*, recomp_context*);
void n64_os_pi_start_dma(uint8_t*, recomp_context*); void n64_os_set_timer(uint8_t*, recomp_context*);
void n64_os_start_thread(uint8_t*, recomp_context*); void n64_os_set_thread_pri(uint8_t*, recomp_context*);
void n64_os_stop_thread(uint8_t*, recomp_context*); void n64_os_destroy_thread(uint8_t*, recomp_context*); void n64_os_yield_thread(uint8_t*, recomp_context*);
void n64_on_os_create_mesg_queue(uint8_t*, recomp_context*);
void n64_tlb_write(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); uint32_t n64_tlb_probe(uint32_t); void n64_tlb_fault(uint8_t*, uint32_t);
void n64_on_os_get_thread(uint8_t*, recomp_context*); void n64_on_os_disable_int(uint8_t*, recomp_context*); void n64_on_os_restore_int(uint8_t*, recomp_context*); void n64_on_os_set_int_mask(uint8_t*, recomp_context*);
void n64_on_os_set_event_mesg(uint8_t*, recomp_context*); void n64_on_os_vi_set_event(uint8_t*, recomp_context*); void n64_on_send_display_list(uint8_t*, recomp_context*);
void n64_os_cont_init(uint8_t*, recomp_context*); void n64_os_cont_start_read_data(uint8_t*, recomp_context*); void n64_os_cont_get_read_data(uint8_t*, recomp_context*);
extern uint8_t* n64_rdram_base;
extern const uint32_t n64_vram_shift;  // func_table.c: juegos enlazados en 0x00200000 + RAM (direcciones virtuales 0x002xxxxx)
// Lo define func_table.c: 0 si las instrucciones en RDRAM ya no son las de la funcion recompilada en `vram`
int n64_function_matches(uint32_t vram) __attribute__((weak));
}

namespace {

constexpr uint32_t kReturn = 0x0000DEA0u;      // direccion de retorno que marca la salida (no es codigo valido)
constexpr uint32_t kVector = 0x80000180u;      // vector general de excepciones
constexpr uint32_t kCauseSyscall = 8u << 2;
constexpr int kMaxExceptionSteps = 96;         // un manejador que atiende `syscall` sale mucho antes
constexpr size_t kMaxDepth = 48;

// El juego carga codigo en ejecucion: las funciones recompiladas se comprueban contra la RDRAM antes de usarlas
std::atomic<bool> g_dynamicCode{ false };
std::atomic<uint64_t> g_executed{ 0 };

struct Frame { uint32_t pc; uint32_t ra; };
thread_local Frame t_frames[kMaxDepth];
thread_local size_t t_depth = 0;
thread_local uint32_t t_pendingTarget = 0;
thread_local recomp_context* t_guestContext = nullptr;  // registros del hilo del juego que corre en este hilo nativo
thread_local uint32_t t_fcr31 = 0;
uint32_t t_cp0[11] = {};  // registros de la TLB: Index(0), EntryLo0/1(2,3), Context(4), PageMask(5), Wired(6), BadVAddr(8), EntryHi(10)
uint32_t t_tlbRandom = 31;  // del procesador, no de cada hilo: solo corre el que tiene el turno
inline bool isTlbRegister(unsigned rd) { return rd == 0 || rd == 2 || rd == 3 || rd == 4 || rd == 5 || rd == 6 || rd == 8 || rd == 10; }

inline uint64_t sext32(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }

bool logOnce(uint32_t key) {
    static std::mutex mutex;
    static std::set<uint32_t> seen;
    std::lock_guard<std::mutex> lk(mutex);
    return seen.size() < 96 && seen.insert(key).second;
}

recomp_func_t* noopFunction() {
    static recomp_func_t* const noop = get_function(0);
    return noop;
}

// Codigo enlazado en una ventana de la TLB que conserva los 28 bits bajos (Factor 5: 0x40001234 -> RAM 0x1234): la funcion
// recompilada de KSEG0 es la misma, y sus `jal` tambien valen. 0 si `vram` no es de una ventana asi
inline uint32_t identityAlias(uint32_t vram) {
    if ((vram >= 0x80000000u && vram < 0xC0000000u) || n64_vram_shift || g_n64TlbUsed == 0) return 0;
    const uint32_t p = n64_tlb_lookup(vram);
    return p >= 0x400u && p < 0x00800000u && ((p ^ vram) & 0x0FFFFFFFu) == 0 ? (0x80000000u | p) : 0u;
}

// Un `jal` del codigo recompilado conserva los 4 bits altos de KSEG0, pero el juego corre desde una ventana de la TLB
// (0x40000000 -> RAM 0) y llama a codigo paginado mas alla de la RAM: 0x810D5428 es 0x410D5428. 0 si no hay ventana
inline uint32_t windowAlias(uint32_t vram) {
    if (vram < 0x80800000u || vram >= 0xA0000000u || g_n64TlbUsed == 0) return 0;
    for (uint32_t i = 0; i < g_n64TlbUsed; ++i) {
        const N64TlbPage& page = g_n64TlbPages[i];
        // Tambien una ventana de KSEG2 (Gauntlet Legends: 0xE0000000 -> RAM 0, y sus overlays paginados en 0xE0800000)
        if (page.size >= 0x00100000u && (page.start < 0x80000000u || page.start >= 0xC0000000u) && ((page.start ^ page.paddr) & 0x0FFFFFFFu) == 0u)
            return (page.start & 0xF0000000u) | (vram & 0x0FFFFFFFu);
    }
    return 0;
}

// Funcion recompilada que corresponde a lo que hay ahora en `vram`, o nullptr
recomp_func_t* nativeAt(uint32_t vram) {
    if (const uint32_t alias = identityAlias(vram)) vram = alias;
    recomp_func_t* fn = get_function((int32_t)vram);
    if (!fn || fn == noopFunction()) return nullptr;
    if (n64_function_matches && !n64_function_matches(vram)) return nullptr;
    return fn;
}

// La ventana 0x70000000 que GoldenEye y Perfect Dark fijan en su arranque sobre la RAM, sin que quede en la TLB de libultra
// (Perfect Dark copia ahi su descompresor: sin ella no arrancaba)
inline bool inBootWindow(uint32_t a) { return a - 0x70000000u < 0x00800000u; }
// Por debajo de 0x80000000 solo hay codigo si algo lo mapea: un puntero sin reubicar no debe ejecutar nada
inline bool hasMemory(uint32_t a) { return a >= 0x80000000u || n64_tlb_lookup(a) != 0xFFFFFFFFu || inBootWindow(a); }

// El codigo enlazado por TLB (Acclaim) se lee a traves de ella: se prueba primero la ultima entrada que sirvio, porque
// recorrer la tabla en cada instruccion dejaba el interprete en 10 M/s. La entrada se vuelve a comprobar cada vez
thread_local uint32_t t_codeSlot = 0;
inline uint32_t codeLookup(uint32_t vaddr) {
    const N64TlbPage& last = g_n64TlbPages[t_codeSlot];
    if (vaddr - last.start < last.size) return last.paddr + (vaddr - last.start);
    for (uint32_t i = 0; i < g_n64TlbUsed; ++i) {
        const N64TlbPage& page = g_n64TlbPages[i];
        if (vaddr - page.start < page.size) { t_codeSlot = i; return page.paddr + (vaddr - page.start); }
    }
    return 0xFFFFFFFFu;
}

inline bool fetch(const uint8_t* rdram, uint32_t pc, uint32_t& insn) {
    if (pc & 3u) return false;
    uint32_t p;
    if (pc >= 0x80000000u) p = n64_vaddr_to_paddr(pc);
    else if ((p = codeLookup(pc)) == 0xFFFFFFFFu) {
        if (!inBootWindow(pc)) return false;
        p = pc & 0x007FFFFFu;
    }
    if (p >= 0x00800000u) return false;
    std::memcpy(&insn, rdram + p, 4);
    return true;
}

// true si en `vram` hay algo que puede ser el comienzo de una rutina
bool looksLikeCode(const uint8_t* rdram, uint32_t vram) {
    // Una pagina que la TLB mapea abajo tambien es codigo, aunque sea la direccion 0 (Bomberman 64 llama asi a su sistema)
    const bool mapped = (vram < 0x80000000u || vram >= 0xC0000000u) && n64_tlb_lookup(vram) != 0xFFFFFFFFu;
    if (!mapped && vram < 0x80000400u && !(vram >= 0x70000400u && vram < 0x7F800000u) && !(n64_vram_shift && vram >= 0x400u && vram < 0x00800000u)) return false;
    if (!mapped && vram >= 0x80800000u) return false;
    uint32_t insn = 0;
    if (!fetch(rdram, vram, insn)) return false;
    // Unos `nop` delante de la primera instruccion (la entrada de Madden NFL 2002 apunta dos palabras antes del codigo)
    for (uint32_t skipped = 0; insn == 0u; ++skipped)
        if (skipped >= 3u || !fetch(rdram, vram + 4u * (skipped + 1u), insn)) return false;
    const uint32_t op = insn >> 26;
    return op != 18 && op != 19 && op != 28 && op != 29 && op != 30 && op != 31 && op != 50 && op != 54 && op != 58 && op != 62;
}

// ---- libultra reconocida por firma en la RDRAM (ver libultra_sig.h) ------------------------------------------------
using HookFn = void (*)(uint8_t*, recomp_context*);
struct HookName { const char* name; HookFn fn; };
const HookName kHooks[] = {
    { "n64_os_recv_mesg", n64_os_recv_mesg }, { "n64_os_send_mesg", n64_os_send_mesg }, { "n64_os_jam_mesg", n64_os_jam_mesg },
    { "n64_os_pi_start_dma", n64_os_pi_start_dma }, { "n64_os_set_timer", n64_os_set_timer }, { "n64_os_start_thread", n64_os_start_thread },
    { "n64_os_set_thread_pri", n64_os_set_thread_pri }, { "n64_os_stop_thread", n64_os_stop_thread },
    { "n64_os_destroy_thread", n64_os_destroy_thread }, { "n64_os_yield_thread", n64_os_yield_thread },
    { "n64_on_os_get_thread", n64_on_os_get_thread }, { "n64_on_os_disable_int", n64_on_os_disable_int },
    { "n64_on_os_restore_int", n64_on_os_restore_int }, { "n64_on_os_set_int_mask", n64_on_os_set_int_mask }, { "n64_on_os_set_event_mesg", n64_on_os_set_event_mesg },
    { "n64_on_os_vi_set_event", n64_on_os_vi_set_event }, { "n64_on_send_display_list", n64_on_send_display_list },
    { "n64_os_cont_init", n64_os_cont_init }, { "n64_os_cont_start_read_data", n64_os_cont_start_read_data },
    { "n64_os_cont_get_read_data", n64_os_cont_get_read_data }, { "n64_on_os_create_mesg_queue", n64_on_os_create_mesg_queue },
};

struct SigEntry { uint32_t vram = 0, check = 0; HookFn fn = nullptr; bool createThread = false, replaces = false, valid = false; };
constexpr size_t kSigCache = 4096;
thread_local SigEntry t_sig[kSigCache];

// 0 = nada que hacer, 1 = el gancho solo observo (sigue el codigo del juego), 2 = el gancho sustituyo a la funcion
// El juego corre su libultra en el interprete (reconocida por firma): su gestor de video tambien
extern "C" volatile int n64_libultra_by_sig = 0;
extern "C" void n64_enable_guest_scheduler(uint8_t* rdram);  // main.cpp
extern "C" int n64_program_restart();                         // main.cpp
// osStartThread en la RDRAM: una funcion con el estado OS_STATE_STOPPED (8) a la que la firma reconoce
static bool hasStartThread(uint8_t* rdram) {
    for (uint32_t at = 0; at < 0x00800000u; at += 4u) {
        uint32_t w = 0;
        if (!fetch(rdram, 0x80000000u + at, w) || (w & 0xFFFF8000u) != 0x27BD8000u) continue;  // addiu $sp, $sp, -N
        bool stopped = false;
        for (uint32_t i = 1; i < 48u && !stopped; ++i) stopped = fetch(rdram, 0x80000000u + at + i * 4u, w) && (w & 0xFFE0FFFFu) == 0x24000008u;
        if (!stopped) continue;
        const n64sig::Match m = n64sig::classify([rdram](uint32_t pc, uint32_t& v) { return fetch(rdram, pc, v); }, 0x80000000u + at);
        if (m.name && std::strcmp(m.name, "n64_os_start_thread") == 0) return true;
    }
    return false;
}
int applyLibultraHook(uint8_t* rdram, recomp_context* ctx, uint32_t vram) {
    // El codigo que la TLB mapea abajo (Acclaim / Iguana: 0x00100400 -> RAM 0) lleva la misma libultra
    const bool mapped = (vram < 0x80000000u || vram >= 0xC0000000u) && n64_tlb_lookup(vram) < 0x00800000u;
    if (!mapped && (vram < 0x80000400u || vram >= 0x80800000u)) return 0;
    uint32_t check = 2166136261u;
    for (uint32_t i = 0; i < 12; ++i) {
        uint32_t w = 0;
        if (!fetch(rdram, vram + i * 4u, w)) break;
        check = (check ^ w) * 16777619u;
    }
    SigEntry& e = t_sig[(vram >> 2) & (kSigCache - 1)];
    if (!(e.valid && e.vram == vram && e.check == check)) {
        e = SigEntry{};
        e.valid = true; e.vram = vram; e.check = check;
        const n64sig::Match m = n64sig::classify([rdram](uint32_t pc, uint32_t& w) { return fetch(rdram, pc, w); }, vram);
        if (m.name) {
            e.replaces = m.replaces;
            if (std::strcmp(m.name, "n64_on_os_create_thread") == 0) e.createThread = true;
            else for (const HookName& h : kHooks) if (std::strcmp(h.name, m.name) == 0) e.fn = h.fn;
            if (e.fn || e.createThread) n64_libultra_by_sig = true;
            if (e.fn || e.createThread) INTERP_LOGI("Libultra por firma: %s en 0x%08X (%s)", m.name, vram, m.replaces ? "sustituye" : "observa");
        }
    }
    if (e.createThread) {
        // Sin el gancho del exportador no hay planificador: los hilos correrian a la vez en varios nucleos y el juego se
        // corrompe (NFL Quarterback Club). Se activa antes del primer hilo
        static std::once_flag s_sched;
        std::call_once(s_sched, [rdram] { if (hasStartThread(rdram)) n64_enable_guest_scheduler(rdram); });
        n64_on_os_create_thread(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6, (uint32_t)ctx->r7,
                                (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10)));
        return 1;
    }
    if (!e.fn) return 0;
    e.fn(rdram, ctx);
    return e.replaces ? 2 : 1;
}

enum class Flow { Next, Jump, Call, Branch, Skip, Syscall, Eret, Bad };

class Cpu {
public:
    uint32_t stopAt = 0, watchRa = 0, savedBase = 0;  // ver n64_interp_run_to
    bool stopped = false;
    bool stopAtReturn = false;  // longjmp del juego dentro de una restauracion: se detiene en su `jr ra` dejando $ra cargado
    Cpu(uint8_t* rdramIn, recomp_context* ctxIn) : rdram(rdramIn), ctx(ctxIn), r(&ctxIn->r0), f(&ctxIn->f0) {}

    bool miss(uint32_t vaddr) { return tlbRefill(vaddr); }

    void run(uint32_t entry) {
        const uint64_t savedRa = r[31];
        r[31] = sext32(kReturn);
        const size_t depth = t_depth;
        if (depth < kMaxDepth) t_frames[depth] = { entry, (uint32_t)savedRa };
        ++t_depth;

        const uint32_t entrySp = (uint32_t)r[29];
        uint32_t pc = entry;
        uint64_t executed = 0;
        uint32_t loops = 0;
        while (pc != kReturn) {
            uint32_t insn = 0;
            if (!fetch(rdram, pc, insn) && !(tlbRefill(pc) && fetch(rdram, pc, insn))) { fail(pc, 0, "direccion sin codigo"); break; }
            uint32_t target = 0, link = 0;
            const Flow flow = step(insn, pc, target, link);
            r[0] = 0;
            ++executed;
            if (flow == Flow::Next) { pc += 4; }
            else if (flow == Flow::Skip) { pc += 8; }  // rama probable no tomada: se salta el hueco de retardo
            else if (flow == Flow::Jump || flow == Flow::Call || flow == Flow::Branch) {
                if (link) r[link] = sext32(pc + 8);
                uint32_t slot = 0, unusedTarget = 0, unusedLink = 0;
                if ((!fetch(rdram, pc + 4, slot) && !(tlbRefill(pc + 4) && fetch(rdram, pc + 4, slot))) || step(slot, pc + 4, unusedTarget, unusedLink) != Flow::Next) { fail(pc + 4, slot, "hueco de retardo"); break; }
                r[0] = 0;
                ++executed;
                if (flow == Flow::Branch) {
                    if (target <= pc && (++loops & 63u) == 0u) n64_spin_yield();
                    pc = target;
                    continue;
                }
                if (target == kReturn) break;
                // `jr` (no retorno) a la entrada del programa con el juego ya en marcha: ha cargado otro programa encima
                if (flow == Flow::Jump && target == 0x80000400u && (insn >> 26) == 0 && ((insn >> 21) & 31u) != 31u) n64_program_restart();
                if (stopAt && target == stopAt) { stopped = true; break; }  // cambio de proceso: se detiene antes del longjmp
                if (stopAtReturn && flow == Flow::Jump && (insn >> 26) == 0 && ((insn >> 21) & 31u) == 31u) { stopped = true; keepRa = true; break; }
                // Entrada a mitad de funcion (salto indirecto desde codigo recompilado): el `ra` que guardo su
                // principio es el del host, no una direccion a la que seguir. Al deshacerse la pila, se retorna
                const bool isReturn = flow == Flow::Jump && (insn >> 26) == 0 && ((insn >> 21) & 31u) == 31u;
                if (isReturn && (uint32_t)r[29] >= entrySp) {
                    uint32_t probe = 0;
                    if (target == (uint32_t)savedRa || !fetch(rdram, target, probe)) break;
                }
                jumpedFrom = pc;
                if (target >= 0x80800000u) if (const uint32_t alias = windowAlias(target)) target = alias;
                if (!hasMemory(target) && !(tlbRefill(target) && hasMemory(target))) { fail(pc, insn, "salto fuera de la memoria"); break; }
                if (flow == Flow::Call) {
                    if (recomp_func_t* fn = nativeAt(target)) {
                        if (depth < kMaxDepth) t_frames[depth].pc = pc;
                        fn(rdram, ctx);
                        // La funcion vuelve a donde diga `ra`: puede haberlo cambiado (el cargador de overlays lo hace)
                        pc = link == 31 ? (uint32_t)r[31] : pc + 8;
                    } else if (applyLibultraHook(rdram, ctx, target) == 2) {
                        pc = link == 31 ? (uint32_t)r[31] : pc + 8;
                    } else {
                        n64_trace_func(target);
                        pc = target;
                    }
                } else {
                    // `jr ra` es un retorno dentro del codigo invitado; los demas saltos pueden ir a una funcion nativa
                    recomp_func_t* fn = isReturn || inRefill ? nullptr : nativeAt(target);
                    if (fn) {  // salto de cola: al volver se retorna a quien nos llamo
                        if (depth < kMaxDepth) t_frames[depth].pc = pc;
                        fn(rdram, ctx);
                        pc = (uint32_t)r[31];
                    } else if (!isReturn && applyLibultraHook(rdram, ctx, target) == 2) {
                        pc = (uint32_t)r[31];
                    } else {
                        if (target <= pc && (++loops & 63u) == 0u) n64_spin_yield();
                        pc = target;
                    }
                }
            }
            else if (flow == Flow::Syscall) {
                if (!enterException(pc)) { fail(pc, insn, "syscall sin manejador"); break; }
            }
            else if (flow == Flow::Eret && inRefill) { refillDone = true; break; }
            else { fail(pc, insn, "instruccion no soportada"); break; }
            if (executed >= 0x40000u) { g_executed.fetch_add(executed, std::memory_order_relaxed); executed = 0; n64_spin_yield(); }
        }
        g_executed.fetch_add(executed, std::memory_order_relaxed);
        --t_depth;
        if (!keepRa) r[31] = savedRa;
    }

private:
    uint8_t* rdram;
    recomp_context* ctx;
    uint64_t* r;
    fpr* f;
    bool inException = false, inRefill = false, refillDone = false;
    uint32_t causeNow = kCauseSyscall;
    uint32_t epc = 0, exceptionStatus = 0;
    uint32_t jumpedFrom = 0;  // ultimo salto, para el diagnostico
    bool keepRa = false;

    void fail(uint32_t pc, uint32_t insn, const char* what) {
        if (logOnce(pc))
            INTERP_LOGE("Interprete: %s en 0x%08X (0x%08X), salto desde 0x%08X, v0=0x%08X a0=0x%08X t0=0x%08X t3=0x%08X ra=0x%08X", what, pc, insn,
                        jumpedFrom, (uint32_t)r[2], (uint32_t)r[4], (uint32_t)r[8], (uint32_t)r[11], (uint32_t)r[31]);
        r[2] = 0;
    }

    // Fallo de TLB al saltar a codigo virtual sin pagina (Factor 5, Indiana Jones y Battle for Naboo: paginacion bajo demanda
    // con su propio refill en el vector 0x80000000, que escribe la entrada con `tlbwr` y trae la pagina de la ROM). Se ejecuta
    // el vector con BadVAddr / Context / EntryHi como los deja la consola, hasta `eret`. true si lo ejecuto entero
    bool tlbRefill(uint32_t vaddr) {
        if (inRefill || inException || (vaddr >= 0x80000000u && vaddr < 0xC0000000u) || g_n64TlbUsed == 0) return false;
        uint32_t first = 0;
        if (!fetch(rdram, 0x80000000u, first) || (first >> 16) != 0x3C1Au) return false;  // el vector empieza con `lui k0`
        g_dynamicCode.store(true, std::memory_order_relaxed);
        t_cp0[8] = vaddr;
        t_cp0[10] = vaddr & 0xFFFFE000u;
        t_cp0[4] = (t_cp0[4] & 0xFF800000u) | (((vaddr >> 13) & 0x7FFFFu) << 4);
        const uint32_t savedEpc = epc, savedStatus = exceptionStatus, savedCause = causeNow;
        epc = vaddr;
        exceptionStatus = ctx->status_reg | 2u;  // EXL
        inRefill = true; inException = true; refillDone = false;
        const bool interrupts = gsched::interruptsEnabled();
        gsched::interrupts(false);  // dentro de la excepcion no hay relevo
        causeNow = 2u << 2;  // TLBL
        // Si ya hay una entrada para ese par de paginas y solo le falta esta mitad, la consola no pasa por el refill: va directa
        // al vector general. Con el refill quedaban dos entradas del mismo par y, al reutilizar el marco, el pager solo anulaba
        // una: Battle for Naboo ejecutaba una pagina con el contenido de otra
        const bool present = n64_tlb_demand && !(n64_tlb_probe(vaddr & 0xFFFFE000u) & 0x80000000u);
        if (present) refillDone = true; else run(0x80000000u);
        bool general = false;
        if (refillDone && n64_tlb_lookup(vaddr) == 0xFFFFFFFFu) {
            // El refill dejo la entrada invalida (pagina aun sin traer): la repeticion del acceso es un fallo "TLB invalida",
            // que atiende el vector general (0x80000180): el pager del juego trae la pagina y la escribe con `tlbwi`
            refillDone = false; general = true;
            run(0x80000180u);
        }
        inRefill = false; inException = false;
        gsched::interrupts(interrupts);
        epc = savedEpc; exceptionStatus = savedStatus; causeNow = savedCause;
        static int s_logs = 0;
        if (s_logs < 12) { ++s_logs; INTERP_LOGI("Interprete: fallo de TLB en 0x%08X atendido por el juego (%s%s)", vaddr, general ? "refill + general, " : "refill, ", refillDone ? "eret" : "sin eret"); }
        return refillDone;
    }

    // Ejecuta el vector de excepciones del juego con Cause = syscall y EPC = `pc`; al volver, `pc` es el destino
    bool enterException(uint32_t& pc) {
        if (inException) return false;
        g_dynamicCode.store(true, std::memory_order_relaxed);
        const uint32_t from = pc;
        epc = pc;
        exceptionStatus = ctx->status_reg | 2u;  // EXL
        inException = true;
        uint32_t at = kVector;
        bool done = false;
        for (int steps = 0; steps < kMaxExceptionSteps && !done; ++steps) {
            uint32_t insn = 0, target = 0, link = 0;
            if (!fetch(rdram, at, insn)) break;
            const Flow flow = step(insn, at, target, link);
            r[0] = 0;
            if (flow == Flow::Next) at += 4;
            else if (flow == Flow::Skip) at += 8;
            else if (flow == Flow::Jump || flow == Flow::Branch) {
                uint32_t slot = 0, t = 0, l = 0;
                if (!fetch(rdram, at + 4, slot) || step(slot, at + 4, t, l) != Flow::Next) break;
                r[0] = 0;
                at = target;
            }
            else if (flow == Flow::Eret) done = true;
            else break;
        }
        inException = false;
        if (!done || epc == from) return false;
        pc = epc;
        if (logOnce(0x80000000u ^ epc)) INTERP_LOGI("Interprete: syscall en 0x%08X atendido por el juego en 0x%08X", from, epc);
        return true;
    }

    uint32_t& single(unsigned i) { return (ctx->mips3_float_mode || !(i & 1u)) ? f[i].u32l : f[i - 1].u32h; }
    uint64_t& wide(unsigned i) { return f[ctx->mips3_float_mode ? i : (i & ~1u)].u64; }
    float readS(unsigned i) { float v; std::memcpy(&v, &single(i), 4); return v; }
    double readD(unsigned i) { double v; std::memcpy(&v, &wide(i), 8); return v; }
    void writeS(unsigned i, float v) { std::memcpy(&single(i), &v, 4); }
    void writeD(unsigned i, double v) { std::memcpy(&wide(i), &v, 8); }

    static double roundWith(double v, unsigned mode) {
        switch (mode & 3u) {
        case 1: return std::trunc(v);
        case 2: return std::ceil(v);
        case 3: return std::floor(v);
        default: return std::nearbyint(v);
        }
    }
    static uint32_t toWord(double v) { return (v >= -2147483648.0 && v <= 2147483647.0) ? (uint32_t)(int32_t)v : 0x7FFFFFFFu; }
    static uint64_t toLong(double v) { return (v > -9.2e18 && v < 9.2e18) ? (uint64_t)(int64_t)v : 0x7FFFFFFFFFFFFFFFull; }

    uint64_t load64(uint64_t a) {
        const uint64_t hi = (uint32_t)n64_mem_read32(rdram, a), lo = (uint32_t)n64_mem_read32(rdram, a + 4);
        return (hi << 32) | lo;
    }
    void store64(uint64_t a, uint64_t v) {
        n64_mem_write32(rdram, a, (uint32_t)(v >> 32));
        n64_mem_write32(rdram, a + 4, (uint32_t)v);
    }
    // Accesos sin alinear: `left` cubre desde la direccion hasta el final del dato; `right`, desde el principio
    uint64_t loadPartial(uint64_t a, uint64_t old, unsigned size, bool left) {
        const unsigned off = (unsigned)a & (size - 1u), n = left ? size - off : off + 1u;
        uint64_t v = old;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned shift = left ? (size - 1u - i) * 8u : i * 8u;
            const uint64_t byte = (uint8_t)n64_mem_read8(rdram, left ? a + i : a - i);
            v = (v & ~(0xFFull << shift)) | (byte << shift);
        }
        return v;
    }
    void storePartial(uint64_t a, uint64_t v, unsigned size, bool left) {
        const unsigned off = (unsigned)a & (size - 1u), n = left ? size - off : off + 1u;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned shift = left ? (size - 1u - i) * 8u : i * 8u;
            n64_mem_write8(rdram, left ? a + i : a - i, (uint8_t)(v >> shift));
        }
    }

    Flow branch(bool taken, bool likely, uint32_t pc, uint32_t insn, uint32_t& target) {
        if (taken) { target = pc + 4 + ((uint32_t)(int32_t)(int16_t)insn << 2); return Flow::Branch; }
        if (likely) return Flow::Skip;
        target = pc + 8;
        return Flow::Branch;
    }

    Flow step(uint32_t insn, uint32_t pc, uint32_t& target, uint32_t& link) {
        const unsigned op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u;
        const int64_t imm = (int16_t)insn;
        const uint32_t uimm = insn & 0xFFFFu;
        const uint64_t addr = r[rs] + (uint64_t)imm;
        // Carga de una pagina virtual sin mapear (por encima de la RDRAM, fuera de KSEG): fallo de TLB, la trae el juego
        constexpr uint64_t kLoads = (3ull << 26) | (0xFFull << 32) | (3ull << 48) | (1ull << 52) | (1ull << 53) | (1ull << 55);
        if ((uint32_t)addr - 0x00800000u < 0x7F800000u && ((kLoads >> op) & 1u) && !inBootWindow((uint32_t)addr) &&
            n64_tlb_lookup((uint32_t)addr) == 0xFFFFFFFFu) n64_tlb_fault(rdram, (uint32_t)addr);
        switch (op) {
        case 0: return special(insn, pc, target, link);
        case 1: {  // REGIMM
            const bool negative = (int64_t)r[rs] < 0;
            const bool taken = (rt & 1u) ? !negative : negative;
            if (rt >= 0x10 && rt <= 0x13) {  // con enlace
                r[31] = sext32(pc + 8);
                const Flow flow = branch(taken, (rt & 2u) != 0, pc, insn, target);
                return (flow == Flow::Branch && taken) ? Flow::Call : flow;
            }
            if (rt <= 3) return branch(taken, (rt & 2u) != 0, pc, insn, target);
            return (rt >= 8 && rt <= 14) ? Flow::Next : Flow::Bad;  // trampas
        }
        case 2: target = ((pc + 4) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2); return Flow::Jump;
        case 3: target = ((pc + 4) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2); link = 31; return Flow::Call;
        case 4: case 20: return branch(r[rs] == r[rt], op == 20, pc, insn, target);
        case 5: case 21: return branch(r[rs] != r[rt], op == 21, pc, insn, target);
        case 6: case 22: return branch((int64_t)r[rs] <= 0, op == 22, pc, insn, target);
        case 7: case 23: return branch((int64_t)r[rs] > 0, op == 23, pc, insn, target);
        case 8: case 9: r[rt] = sext32((uint32_t)r[rs] + (uint32_t)imm); break;
        case 10: r[rt] = (int64_t)r[rs] < imm; break;
        case 11: r[rt] = r[rs] < (uint64_t)imm; break;
        case 12: r[rt] = r[rs] & uimm; break;
        case 13: r[rt] = r[rs] | uimm; break;
        case 14: r[rt] = r[rs] ^ uimm; break;
        case 15: r[rt] = sext32(uimm << 16); break;
        case 16: return cop0(insn);
        case 17: return cop1(insn, pc, target);
        case 24: case 25: r[rt] = r[rs] + (uint64_t)imm; break;
        case 26: r[rt] = loadPartial(addr, r[rt], 8, true); break;
        case 27: r[rt] = loadPartial(addr, r[rt], 8, false); break;
        case 32: r[rt] = (uint64_t)(int64_t)(int8_t)n64_mem_read8(rdram, addr); break;
        case 33: r[rt] = (uint64_t)(int64_t)(int16_t)n64_mem_read16(rdram, addr); break;
        case 34: r[rt] = sext32((uint32_t)loadPartial(addr, r[rt], 4, true)); break;
        case 35: r[rt] = sext32((uint32_t)n64_mem_read32(rdram, addr)); break;
        case 36: r[rt] = (uint8_t)n64_mem_read8(rdram, addr); break;
        case 37: r[rt] = (uint16_t)n64_mem_read16(rdram, addr); break;
        case 38: r[rt] = sext32((uint32_t)loadPartial(addr, r[rt], 4, false)); break;
        case 39: r[rt] = (uint32_t)n64_mem_read32(rdram, addr); break;
        case 40: n64_mem_write8(rdram, addr, (uint8_t)r[rt]); break;
        case 41: n64_mem_write16(rdram, addr, (uint16_t)r[rt]); break;
        case 42: storePartial(addr, r[rt], 4, true); break;
        case 43:
            n64_mem_write32(rdram, addr, (uint32_t)r[rt]);
            if (watchRa && rt == 31u && (uint32_t)(int32_t)(int16_t)(insn & 0xFFFFu) == watchRa) savedBase = (uint32_t)r[rs];
            break;
        case 44: storePartial(addr, r[rt], 8, true); break;
        case 45: storePartial(addr, r[rt], 8, false); break;
        case 46: storePartial(addr, r[rt], 4, false); break;
        case 47: break;  // cache
        case 48: r[rt] = sext32((uint32_t)n64_mem_read32(rdram, addr)); break;  // ll
        case 49: single(rt) = (uint32_t)n64_mem_read32(rdram, addr); break;
        case 52: r[rt] = load64(addr); break;  // lld
        case 53: wide(rt) = load64(addr); break;
        case 55: r[rt] = load64(addr); break;
        case 56: n64_mem_write32(rdram, addr, (uint32_t)r[rt]); r[rt] = 1; break;  // sc
        case 57: n64_mem_write32(rdram, addr, single(rt)); break;
        case 60: store64(addr, r[rt]); r[rt] = 1; break;  // scd
        case 61: store64(addr, wide(rt)); break;
        case 63: store64(addr, r[rt]); break;
        default: return Flow::Bad;
        }
        return Flow::Next;
    }

    Flow special(uint32_t insn, uint32_t pc, uint32_t& target, uint32_t& link) {
        (void)pc;
        const unsigned rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u, sa = (insn >> 6) & 31u;
        const uint64_t a = r[rs], b = r[rt];
        switch (insn & 63u) {
        case 0: r[rd] = sext32((uint32_t)b << sa); break;
        case 2: r[rd] = sext32((uint32_t)b >> sa); break;
        case 3: r[rd] = sext32((uint32_t)((int64_t)b >> sa)); break;
        case 4: r[rd] = sext32((uint32_t)b << (a & 31u)); break;
        case 6: r[rd] = sext32((uint32_t)b >> (a & 31u)); break;
        case 7: r[rd] = sext32((uint32_t)((int64_t)b >> (a & 31u))); break;
        case 8: target = (uint32_t)a; return Flow::Jump;
        case 9: target = (uint32_t)a; link = rd; return Flow::Call;
        case 12: return Flow::Syscall;
        case 13: do_break(pc); break;
        case 15: break;  // sync
        case 16: r[rd] = ctx->hi; break;
        case 17: ctx->hi = a; break;
        case 18: r[rd] = ctx->lo; break;
        case 19: ctx->lo = a; break;
        case 20: r[rd] = b << (a & 63u); break;
        case 22: r[rd] = b >> (a & 63u); break;
        case 23: r[rd] = (uint64_t)((int64_t)b >> (a & 63u)); break;
        case 24: { const int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b; ctx->lo = sext32((uint32_t)p); ctx->hi = sext32((uint32_t)(p >> 32)); break; }
        case 25: { const uint64_t p = (uint64_t)(uint32_t)a * (uint32_t)b; ctx->lo = sext32((uint32_t)p); ctx->hi = sext32((uint32_t)(p >> 32)); break; }
        case 26: {
            const int32_t n = (int32_t)a, d = (int32_t)b;
            if (d == 0) { ctx->lo = sext32(n < 0 ? 1u : 0xFFFFFFFFu); ctx->hi = sext32((uint32_t)n); }
            else if (n == INT32_MIN && d == -1) { ctx->lo = sext32((uint32_t)n); ctx->hi = 0; }
            else { ctx->lo = sext32((uint32_t)(n / d)); ctx->hi = sext32((uint32_t)(n % d)); }
            break;
        }
        case 27: {
            const uint32_t n = (uint32_t)a, d = (uint32_t)b;
            if (d == 0) { ctx->lo = ~0ull; ctx->hi = sext32(n); }
            else { ctx->lo = sext32(n / d); ctx->hi = sext32(n % d); }
            break;
        }
        case 28: { int64_t low, high; DMULT((int64_t)a, (int64_t)b, &low, &high); ctx->lo = (uint64_t)low; ctx->hi = (uint64_t)high; break; }
        case 29: { uint64_t low, high; DMULTU(a, b, &low, &high); ctx->lo = low; ctx->hi = high; break; }
        case 30: {
            const int64_t n = (int64_t)a, d = (int64_t)b;
            if (d == 0) { ctx->lo = n < 0 ? 1ull : ~0ull; ctx->hi = a; }
            else if (n == INT64_MIN && d == -1) { ctx->lo = a; ctx->hi = 0; }
            else { ctx->lo = (uint64_t)(n / d); ctx->hi = (uint64_t)(n % d); }
            break;
        }
        case 31:
            if (b == 0) { ctx->lo = ~0ull; ctx->hi = a; }
            else { ctx->lo = a / b; ctx->hi = a % b; }
            break;
        case 32: case 33: r[rd] = sext32((uint32_t)a + (uint32_t)b); break;
        case 34: case 35: r[rd] = sext32((uint32_t)a - (uint32_t)b); break;
        case 36: r[rd] = a & b; break;
        case 37: r[rd] = a | b; break;
        case 38: r[rd] = a ^ b; break;
        case 39: r[rd] = ~(a | b); break;
        case 42: r[rd] = (int64_t)a < (int64_t)b; break;
        case 43: r[rd] = a < b; break;
        case 44: case 45: r[rd] = a + b; break;
        case 46: case 47: r[rd] = a - b; break;
        case 48: case 49: case 50: case 51: case 52: case 54: break;  // trampas
        case 56: r[rd] = b << sa; break;
        case 58: r[rd] = b >> sa; break;
        case 59: r[rd] = (uint64_t)((int64_t)b >> sa); break;
        case 60: r[rd] = b << (sa + 32u); break;
        case 62: r[rd] = b >> (sa + 32u); break;
        case 63: r[rd] = (uint64_t)((int64_t)b >> (sa + 32u)); break;
        default: return Flow::Bad;
        }
        return Flow::Next;
    }

    Flow cop0(uint32_t insn) {
        const unsigned rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u;
        if (rs == 0 || rs == 1) {  // mfc0, dmfc0
            uint32_t value = 0;
            if (rd == 9) {
                const uint64_t keep = r[2];
                n64_os_get_count(rdram, ctx);
                value = (uint32_t)r[2];
                r[2] = keep;
            }
            else if (rd == 12) value = inException ? exceptionStatus : ctx->status_reg;
            else if (rd == 13) value = inException ? causeNow : 0u;
            else if (rd == 14) value = epc;
            else if (isTlbRegister(rd)) value = t_cp0[rd];
            r[rt] = sext32(value);
            return Flow::Next;
        }
        if (rs == 4 || rs == 5) {  // mtc0, dmtc0
            if (rd == 12) { if (inException) exceptionStatus = (uint32_t)r[rt]; else cop0_status_write(ctx, r[rt]); }
            else if (rd == 14) epc = (uint32_t)r[rt];
            else if (isTlbRegister(rd)) t_cp0[rd] = (uint32_t)r[rt];
            return Flow::Next;
        }
        if (rs == 16 && (insn & 63u) == 24u) {  // eret
            if (!inException) return Flow::Bad;
            cop0_status_write(ctx, exceptionStatus & ~2u);
            return Flow::Eret;
        }
        if (rs != 16) return Flow::Bad;
        const uint32_t funct = insn & 63u;
        if (funct == 2u) n64_tlb_write(t_cp0[0] & 63u, t_cp0[5], t_cp0[10], t_cp0[2], t_cp0[3]);  // tlbwi
        else if (funct == 6u) {                                                                    // tlbwr
            n64_tlb_random_used = 1;
            if (t_tlbRandom <= (t_cp0[6] & 31u) || t_tlbRandom > 31u) t_tlbRandom = 31u; else --t_tlbRandom;
            n64_tlb_write(t_tlbRandom, t_cp0[5], t_cp0[10], t_cp0[2], t_cp0[3]);
        }
        else if (funct == 8u) t_cp0[0] = n64_tlb_probe(t_cp0[10]);                                  // tlbp
        return Flow::Next;  // tlbr: nadie usa lo leido
    }

    Flow cop1(uint32_t insn, uint32_t pc, uint32_t& target) {
        const unsigned fmt = (insn >> 21) & 31u, ft = (insn >> 16) & 31u, fs = (insn >> 11) & 31u, fd = (insn >> 6) & 31u;
        switch (fmt) {
        case 0: r[ft] = sext32(single(fs)); return Flow::Next;
        case 1: r[ft] = wide(fs); return Flow::Next;
        case 2: r[ft] = sext32(fs == 31 ? t_fcr31 : 0xB00u); return Flow::Next;
        case 4: single(fs) = (uint32_t)r[ft]; return Flow::Next;
        case 5: wide(fs) = r[ft]; return Flow::Next;
        case 6: if (fs == 31) t_fcr31 = (uint32_t)r[ft]; return Flow::Next;
        case 8: {
            const bool condition = (t_fcr31 & (1u << 23)) != 0;
            return branch((ft & 1u) ? condition : !condition, (ft & 2u) != 0, pc, insn, target);
        }
        default: break;
        }
        const unsigned fn = insn & 63u;
        if (fmt == 16 || fmt == 17) {
            const bool d = fmt == 17;
            const double a = d ? readD(fs) : (double)readS(fs);
            const double b = d ? readD(ft) : (double)readS(ft);
            if (fn >= 48) {  // c.cond
                const bool unordered = std::isnan(a) || std::isnan(b);
                const bool result = (unordered && (fn & 1u)) || (!unordered && a == b && (fn & 2u)) || (!unordered && a < b && (fn & 4u));
                t_fcr31 = result ? t_fcr31 | (1u << 23) : t_fcr31 & ~(1u << 23);
                return Flow::Next;
            }
            switch (fn) {
            case 0: if (d) writeD(fd, a + b); else writeS(fd, readS(fs) + readS(ft)); break;
            case 1: if (d) writeD(fd, a - b); else writeS(fd, readS(fs) - readS(ft)); break;
            case 2: if (d) writeD(fd, a * b); else writeS(fd, readS(fs) * readS(ft)); break;
            case 3: if (d) writeD(fd, a / b); else writeS(fd, readS(fs) / readS(ft)); break;
            case 4: if (d) writeD(fd, std::sqrt(a)); else writeS(fd, std::sqrt(readS(fs))); break;
            case 5: if (d) writeD(fd, std::fabs(a)); else writeS(fd, std::fabs(readS(fs))); break;
            case 6: if (d) wide(fd) = wide(fs); else single(fd) = single(fs); break;
            case 7: if (d) writeD(fd, -a); else writeS(fd, -readS(fs)); break;
            case 8: case 9: case 10: case 11: wide(fd) = toLong(roundWith(a, fn == 8 ? 0u : fn - 8u)); break;
            case 12: case 13: case 14: case 15: single(fd) = toWord(roundWith(a, fn == 12 ? 0u : fn - 12u)); break;
            case 32: writeS(fd, (float)a); break;
            case 33: writeD(fd, a); break;
            case 36: single(fd) = toWord(roundWith(a, t_fcr31)); break;
            case 37: wide(fd) = toLong(roundWith(a, t_fcr31)); break;
            default: return Flow::Bad;
            }
            return Flow::Next;
        }
        if (fmt == 20 || fmt == 21) {  // desde entero de 32 o 64 bits
            const double value = fmt == 20 ? (double)(int32_t)single(fs) : (double)(int64_t)wide(fs);
            if (fn == 32) writeS(fd, fmt == 20 ? (float)(int32_t)single(fs) : (float)(int64_t)wide(fs));
            else if (fn == 33) writeD(fd, value);
            else return Flow::Bad;
            return Flow::Next;
        }
        return Flow::Bad;
    }
};

void runPending(uint8_t* rdram, recomp_context* ctx) { n64_interp_call(rdram, ctx, t_pendingTarget); }

}  // namespace

// Juegos enlazados en 0x00200000 + RAM (Acclaim): el codigo recompilado se nombra 0x802xxxxx pero vive en la direccion
// virtual 0x002xxxxx, que la TLB lleva a RAM. El interprete lo lee por la direccion virtual
static inline uint32_t virtualCode(uint32_t v) {
    return (n64_vram_shift && v >= 0x80000000u + n64_vram_shift && v < 0x80800000u) ? (v & 0x7FFFFFFFu) : v;
}

// Rutina que en el cartucho parece de hardware (o no es reconocible) pero que el juego puede haber descomprimido o cargado
// encima (Extreme-G: el arranque descomprime el programa sobre su propia zona): si lo que hay ahora en memoria ya no es
// lo del cartucho, es codigo del juego y se interpreta; si no, es la rutina de hardware sin efecto aqui
extern "C" void n64_interp_call_if_changed(uint8_t* rdram, recomp_context* ctx, uint32_t vram, uint32_t romWord) {
    if (n64_mem_read32(rdram, (uint64_t)vram) != (int32_t)romWord && n64_mem_read32(rdram, (uint64_t)vram) != 0) { n64_interp_call(rdram, ctx, vram); return; }
    ctx->r2 = 0;
}

// Registros con los que atender un fallo de TLB del codigo recompilado (el manejador del juego guarda y restaura en su pila)
extern "C" void n64_set_guest_context(recomp_context* ctx) { t_guestContext = ctx; }

extern "C" uint32_t n64_tlb_demand = 0;
extern "C" uint32_t n64_tlb_random_used = 0;
// Acceso a memoria virtual sin pagina con un juego que pagina por su cuenta (n64_vaddr_to_paddr)
extern "C" uint32_t n64_tlb_miss(uint32_t vaddr) {
    static thread_local bool t_busy = false;
    if (t_busy || !t_guestContext || vaddr < 0x1000u) return 0xFFFFFFFFu;
    t_busy = true;
    recomp_context scratch = *t_guestContext;
    const bool done = Cpu(n64_rdram_base, &scratch).miss(vaddr);
    t_busy = false;
    return done ? n64_tlb_lookup(vaddr) : 0xFFFFFFFFu;
}

extern "C" void n64_interp_call(uint8_t* rdram, recomp_context* ctx, uint32_t vram) {
    vram = virtualCode(vram);
    if (vram >= 0x80800000u && vram < 0xA0000000u) {
        vram = windowAlias(vram);
        if (!vram) { ctx->r2 = 0; return; }
    }
    if (logOnce(vram)) INTERP_LOGI("Interprete: codigo sin recompilar en 0x%08X", vram);
    n64_trace_func(vram);
    if (applyLibultraHook(rdram, ctx, vram) == 2) return;
    Cpu(rdram, ctx).run(vram);
}

// Cambio de proceso propio del juego (guest_coro.cpp): ejecuta `vram` hasta que salte a `stopAt` (su longjmp) sin hacer el salto.
// `saved` es la estructura del proceso que se va (la base del `sw $ra, raOffset(base)` que ejecuto). 0 si la rutina termino sola
extern "C" int n64_interp_run_to(uint8_t* rdram, recomp_context* ctx, uint32_t vram, uint32_t stopAt, uint32_t raOffset, uint32_t* saved) {
    vram = virtualCode(vram);
    if (logOnce(vram)) INTERP_LOGI("Interprete: codigo sin recompilar en 0x%08X", vram);
    n64_trace_func(vram);
    Cpu cpu(rdram, ctx);
    cpu.stopAt = stopAt; cpu.watchRa = raOffset;
    cpu.run(vram);
    *saved = cpu.savedBase;
    return cpu.stopped ? 1 : 0;
}

// Restaura el contexto con la rutina longjmp del propio juego (interpretada): corre hasta su `jr ra` sin seguirlo, para que la
// fibra arranque despues en la funcion a la que apunta $ra
extern "C" void n64_interp_restore(uint8_t* rdram, recomp_context* ctx, uint32_t vram) {
    vram = virtualCode(vram);
    Cpu cpu(rdram, ctx);
    cpu.stopAtReturn = true;
    cpu.run(vram);
}

// Arranque de una corrutina del juego (guest_coro.cpp): la funcion recompilada o, si no la hay, el interprete
extern "C" void n64_run_guest(uint8_t* rdram, recomp_context* ctx, uint32_t vram) {
    if (recomp_func_t* fn = nativeAt(virtualCode(vram))) fn(rdram, ctx);
    else n64_interp_call(rdram, ctx, vram);
}

// 1 si la funcion recompilada en `vram` ya no es lo que hay en RDRAM (llamadas directas, ver N64_STALE)
extern "C" int n64_code_stale(uint32_t vram) { return n64_function_matches && !n64_function_matches(vram) ? 1 : 0; }

// Resultado de LOOKUP_FUNC: la funcion recompilada o, si no la hay para lo que esta en memoria, el interprete.
// La llamada ocurre justo despues, asi que el destino se pasa por una variable del hilo
extern "C" recomp_func_t* n64_resolve_lookup(uint32_t vram, recomp_func_t* fn) {
    // Se comprueba siempre: un juego puede cargar un modulo encima de codigo recompilado (Beetle Adventure Racing)
    // sin dar ninguna otra senal. Con codigo enlazado por TLB (vramShift) la direccion no dice donde esta en RAM
    const bool found = fn && fn != noopFunction() &&
        ((n64_vram_shift && !g_dynamicCode.load(std::memory_order_relaxed)) || !n64_function_matches || n64_function_matches(vram));
    if (!found && (vram < 0x80000000u || vram >= 0xC0000000u)) if (recomp_func_t* native = identityAlias(vram) ? nativeAt(vram) : nullptr) return native;
    uint32_t at = virtualCode(vram);
    if (!found && at >= 0x80800000u) if (const uint32_t alias = windowAlias(at)) at = alias;
    const bool paged = n64_tlb_demand && (at < 0x80000000u || at >= 0xC0000000u) && n64_tlb_lookup(at) == 0xFFFFFFFFu && n64_tlb_miss(at) != 0xFFFFFFFFu;
    const bool code = !found && (paged || looksLikeCode(n64_rdram_base, at));
    n64_log_jalr(vram, found || code);
    if (found) return fn;
    if (!code) return noopFunction();
    t_pendingTarget = at;
    return runPending;
}

extern "C" size_t n64_interp_frames(uint64_t* out, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < t_depth && i < kMaxDepth && n < max; ++i)
        out[n++] = ((uint64_t)t_frames[i].pc << 32) | t_frames[i].ra;
    return n;
}

extern "C" uint64_t n64_interp_take_count(void) { return g_executed.exchange(0, std::memory_order_relaxed); }
