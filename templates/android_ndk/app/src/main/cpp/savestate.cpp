#include "savestate.h"
#include "mips_interp.h"
#include "n64_mmio.h"

#include <android/log.h>
#ifndef N64_WINDOWS
#include <link.h>
#include <unistd.h>
#include <unwind.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

#ifdef N64_WINDOWS
#define N64_RENAME(from, to) (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1)
#else
#define N64_RENAME(from, to) std::rename(from, to)
#endif
#define SS_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

namespace savestate {
namespace {

constexpr char kMagic[8] = { 'N', '6', '4', 'S', 'T', 'A', 'T', 'E' };
constexpr uint32_t kVersion = 1;
constexpr size_t kMaxFrames = 96;

struct GameThread {
    uint32_t key = 0;
    recomp_context* ctx = nullptr;
    bool finished = false, everBlocked = false, blocked = false;
    uint32_t queue = 0, msgOut = 0;
    std::vector<uint64_t> frames;  // vacio = aun sin anotar en esta pausa
};

std::mutex g_listMutex;
std::vector<GameThread*> g_threads;  // los registros no se liberan: hay pocos y viven lo que el proceso
thread_local GameThread* t_self = nullptr;

// ---- Identidad de la biblioteca: rango de codigo y build-id ----------------------------------
struct Module { uintptr_t base = 0, end = 0; std::vector<uint8_t> buildId; };

#ifdef N64_WINDOWS
// El ejecutable: su rango de codigo y una marca (fecha de enlazado + tamano) que distingue compilaciones
const Module& module() {
    static const Module m = [] {
        Module found;
        const uint8_t* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        found.base = reinterpret_cast<uintptr_t>(base);
        found.end = found.base + nt->OptionalHeader.SizeOfImage;
        const uint32_t stamp[3] = { nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage, nt->OptionalHeader.SizeOfCode };
        found.buildId.assign(reinterpret_cast<const uint8_t*>(stamp), reinterpret_cast<const uint8_t*>(stamp) + sizeof(stamp));
        return found;
    }();
    return m;
}

// Direcciones de retorno dentro del ejecutable, relativas a su base
void captureFrames(std::vector<uint64_t>& frames) {
    void* stack[kMaxFrames];
    const USHORT count = CaptureStackBackTrace(0, (DWORD)kMaxFrames, stack, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const uintptr_t pc = reinterpret_cast<uintptr_t>(stack[i]);
        if (pc >= module().base && pc < module().end) frames.push_back(pc - module().base);
    }
}
#else
int findModule(dl_phdr_info* info, size_t, void* out) {
    const uintptr_t here = reinterpret_cast<uintptr_t>(&findModule);
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    bool mine = false;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& p = info->dlpi_phdr[i];
        if (p.p_type != PT_LOAD) continue;
        const uintptr_t start = info->dlpi_addr + p.p_vaddr, end = start + p.p_memsz;
        lo = std::min(lo, start); hi = std::max(hi, end);
        mine = mine || (here >= start && here < end);
    }
    if (!mine) return 0;
    Module& m = *static_cast<Module*>(out);
    m.base = lo; m.end = hi;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& p = info->dlpi_phdr[i];
        if (p.p_type != PT_NOTE) continue;
        const uint8_t* at = reinterpret_cast<const uint8_t*>(info->dlpi_addr + p.p_vaddr);
        const uint8_t* stop = at + p.p_memsz;
        while (at + 12 <= stop) {
            uint32_t nameSize, descSize, type;
            std::memcpy(&nameSize, at, 4); std::memcpy(&descSize, at + 4, 4); std::memcpy(&type, at + 8, 4);
            const uint8_t* desc = at + 12 + ((nameSize + 3u) & ~3u);
            if (desc + descSize > stop) break;
            if (type == 3 /* NT_GNU_BUILD_ID */ && descSize && descSize <= 64) m.buildId.assign(desc, desc + descSize);
            at = desc + ((descSize + 3u) & ~3u);
        }
    }
    return 1;
}

const Module& module() {
    static const Module m = [] {
        Module found;
        dl_iterate_phdr(findModule, &found);
        if (found.buildId.empty()) {  // sin build-id: el tamano de la biblioteca distingue compilaciones
            const uint64_t size = found.end - found.base;
            found.buildId.assign(reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
        }
        return found;
    }();
    return m;
}

// Direcciones de retorno dentro de esta biblioteca, relativas a su base (iguales entre ejecuciones)
_Unwind_Reason_Code addFrame(_Unwind_Context* context, void* out) {
    auto& frames = *static_cast<std::vector<uint64_t>*>(out);
    const uintptr_t pc = _Unwind_GetIP(context);
    if (pc >= module().base && pc < module().end) frames.push_back(pc - module().base);
    return frames.size() < kMaxFrames ? _URC_NO_REASON : _URC_END_OF_STACK;
}

void captureFrames(std::vector<uint64_t>& frames) { _Unwind_Backtrace(addFrame, &frames); }
#endif

// ---- Archivo ---------------------------------------------------------------------------------
struct Writer {
    std::vector<uint8_t> out;
    void raw(const void* p, size_t n) { const uint8_t* b = static_cast<const uint8_t*>(p); out.insert(out.end(), b, b + n); }
    void u32(uint32_t v) { raw(&v, 4); }
};
struct Reader {
    const uint8_t* at; const uint8_t* end; bool ok = true;
    const uint8_t* take(size_t n) {
        if (!ok || (size_t)(end - at) < n) { ok = false; return nullptr; }
        const uint8_t* p = at; at += n; return p;
    }
    uint32_t u32() { uint32_t v = 0; if (const uint8_t* p = take(4)) std::memcpy(&v, p, 4); return v; }
};

struct SavedThread { uint32_t key, queue, msgOut; uint64_t sp; std::vector<uint64_t> frames; const uint8_t* ctx; };

}  // namespace

void threadBegin(uint32_t key, recomp_context* ctx) {
    auto* thread = new GameThread;
    thread->key = key; thread->ctx = ctx;
    std::lock_guard<std::mutex> lk(g_listMutex);
    g_threads.push_back(thread);
    t_self = thread;
}

void threadEnd() {
    std::lock_guard<std::mutex> lk(g_listMutex);
    if (t_self) { t_self->finished = true; t_self->blocked = false; t_self->ctx = nullptr; }
    t_self = nullptr;
}

void waitEnter(uint32_t queue, uint32_t msgOut, bool paused) {
    GameThread* t = t_self;
    if (!t) return;
    t->blocked = t->everBlocked = true;
    t->queue = queue; t->msgOut = msgOut;
    if (paused && t->frames.empty()) {
        captureFrames(t->frames);
        // El interprete guarda su posicion en variables del host: un estado solo vale si coincide
        uint64_t guest[48];
        const size_t count = n64_interp_frames(guest, 48);
        t->frames.insert(t->frames.end(), guest, guest + count);
    }
}

void waitLeave() {
    if (GameThread* t = t_self) { t->blocked = false; t->frames.clear(); }
}

bool quiescent(uint8_t* rdram) {
    std::lock_guard<std::mutex> lk(g_listMutex);
    bool any = false;
    for (const GameThread* t : g_threads) {
        if (t->finished || !t->everBlocked) continue;  // terminado, o un bucle ocioso que nunca espera
        if (!t->blocked || t->frames.empty() || n64_mem_read32(rdram, (uint64_t)(t->queue + 8u)) > 0) return false;
        any = true;
    }
    return any;
}

bool outranked(uint8_t* rdram) {
    GameThread* self = t_self;
    if (!self || !self->key) return false;  // el hilo de arranque no tiene estructura OSThread
    auto priority = [rdram](uint32_t key) { return n64_mem_read32(rdram, (uint64_t)(0x80000000u + key + 4u)); };
    const int32_t mine = priority(self->key);
    std::lock_guard<std::mutex> lk(g_listMutex);
    for (const GameThread* t : g_threads)
        if (t != self && t->key && !t->finished && t->everBlocked && !t->blocked && priority(t->key) > mine) return true;
    return false;
}

Result save(const std::string& path, const char gameId[4], const std::vector<Region>& regions, std::string& error) {
    Writer w;
    w.raw(kMagic, 8); w.u32(kVersion); w.raw(gameId, 4);
    w.u32((uint32_t)module().buildId.size()); w.raw(module().buildId.data(), module().buildId.size());
    w.u32((uint32_t)sizeof(recomp_context));
    {
        std::lock_guard<std::mutex> lk(g_listMutex);
        uint32_t count = 0;
        for (const GameThread* t : g_threads) count += !t->finished && t->everBlocked;
        w.u32(count);
        for (const GameThread* t : g_threads) {
            if (t->finished || !t->everBlocked) continue;
            w.u32(t->key); w.u32(t->queue); w.u32(t->msgOut);
            w.u32((uint32_t)t->frames.size()); w.raw(t->frames.data(), t->frames.size() * 8);
            w.raw(t->ctx, sizeof(recomp_context));
        }
    }
    w.u32((uint32_t)regions.size());
    for (const Region& r : regions) {
        char tag[8] = {};
        std::strncpy(tag, r.tag, 7);
        w.raw(tag, 8); w.u32((uint32_t)r.size); w.raw(r.data, r.size);
    }
    // Archivo temporal y renombrado: un cierre a medias conserva el estado anterior
    const std::string temp = path + ".tmp";
    FILE* f = std::fopen(temp.c_str(), "wb");
    if (!f) { error = "no se pudo crear el archivo"; return Result::Fail; }
    bool ok = std::fwrite(w.out.data(), 1, w.out.size(), f) == w.out.size();
    ok = std::fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
    std::fclose(f);
    if (!ok || N64_RENAME(temp.c_str(), path.c_str()) != 0) { std::remove(temp.c_str()); error = "falló la escritura (¿queda espacio?)"; return Result::Fail; }
    SS_LOGI("Estado guardado: %s (%zu bytes)", path.c_str(), w.out.size());
    return Result::Ok;
}

Result load(const std::string& path, const char gameId[4], const std::vector<Region>& regions, std::string& error) {
    std::vector<uint8_t> file;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (size > 0 && size < (64 << 20)) { file.resize((size_t)size); if (std::fread(file.data(), 1, file.size(), f) != file.size()) file.clear(); }
        std::fclose(f);
    }
    if (file.empty()) { error = "la ranura está vacía"; return Result::Fail; }

    // Primero se valida todo; nada se modifica si algo no encaja
    Reader r{ file.data(), file.data() + file.size() };
    const uint8_t* magic = r.take(8);
    if (!magic || std::memcmp(magic, kMagic, 8) != 0 || r.u32() != kVersion) { error = "archivo no reconocido"; return Result::Fail; }
    const uint8_t* game = r.take(4);
    if (!game || std::memcmp(game, gameId, 4) != 0) { error = "es de otro juego"; return Result::Fail; }
    const uint32_t idSize = r.u32();
    const uint8_t* id = r.take(idSize);
    if (!id || idSize != module().buildId.size() || std::memcmp(id, module().buildId.data(), idSize) != 0) {
        error = "es de otra compilación de la app"; return Result::Fail;
    }
    if (r.u32() != sizeof(recomp_context)) { error = "archivo no reconocido"; return Result::Fail; }
    const uint32_t count = r.u32();
    if (count > 64) { error = "archivo dañado"; return Result::Fail; }
    std::vector<SavedThread> saved(count);
    for (SavedThread& s : saved) {
        s.key = r.u32(); s.queue = r.u32(); s.msgOut = r.u32();
        const uint32_t n = r.u32();
        if (n > kMaxFrames) { error = "archivo dañado"; return Result::Fail; }
        if (const uint8_t* p = r.take(n * 8)) { s.frames.resize(n); std::memcpy(s.frames.data(), p, n * 8); }
        s.ctx = r.take(sizeof(recomp_context));
        if (s.ctx) std::memcpy(&s.sp, s.ctx + offsetof(recomp_context, r29), 8);
    }
    if (r.u32() != regions.size()) { error = "archivo dañado"; return Result::Fail; }
    std::vector<const uint8_t*> data;
    for (const Region& region : regions) {
        const uint8_t* tag = r.take(8);
        const uint32_t size = r.u32();
        const uint8_t* bytes = r.take(size);
        if (!tag || !bytes || std::strncmp(reinterpret_cast<const char*>(tag), region.tag, 7) != 0 || size != region.size) {
            error = "archivo dañado"; return Result::Fail;
        }
        data.push_back(bytes);
    }

    std::lock_guard<std::mutex> lk(g_listMutex);
    std::vector<GameThread*> match(saved.size(), nullptr);
    size_t live = 0;
    for (const GameThread* t : g_threads) live += !t->finished && t->everBlocked;
    for (size_t i = 0; i < saved.size(); ++i) {
        const SavedThread& s = saved[i];
        for (GameThread* t : g_threads) {
            if (t->finished || !t->blocked || t->key != s.key || t->queue != s.queue || t->msgOut != s.msgOut) continue;
            if ((uint64_t)t->ctx->r29 != s.sp || t->frames != s.frames || std::find(match.begin(), match.end(), t) != match.end()) continue;
            match[i] = t;
            break;
        }
        if (!match[i]) { error = "el juego está en otro punto (hilo " + std::to_string(i) + ")"; return Result::Retry; }
    }
    if (live != saved.size()) { error = "el juego tiene otros hilos activos"; return Result::Retry; }

    for (size_t i = 0; i < regions.size(); ++i) std::memcpy(regions[i].data, data[i], regions[i].size);
    for (size_t i = 0; i < saved.size(); ++i) {
        recomp_context* ctx = match[i]->ctx;
        std::memcpy(ctx, saved[i].ctx, sizeof(recomp_context));
        ctx->f_odd = ctx->mips3_float_mode ? &ctx->f1.u32l : &ctx->f0.u32h;  // puntero interno: apunta al propio contexto de esta ejecucion
    }
    SS_LOGI("Estado cargado: %s (%zu hilos)", path.c_str(), saved.size());
    return Result::Ok;
}

}  // namespace savestate
