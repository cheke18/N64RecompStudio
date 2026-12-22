#include "rsp_lle.h"

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#define RSP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "N64RecompPort", __VA_ARGS__)

namespace {

constexpr uint32_t kRamSize = 0x800000u;
constexpr uint64_t kMaxSteps = 60000000ull;  // una tarea real no llega a un segundo de RSP

std::atomic<uint64_t> g_executed{ 0 };

struct Tables {
    uint16_t reciprocal[512], inverseRoot[512];
    Tables() {
        reciprocal[0] = 0xFFFF;
        for (uint64_t i = 1; i < 512; ++i) reciprocal[i] = (uint16_t)((((1ull << 34) / (i + 512)) + 1) >> 8);
        for (uint64_t i = 0; i < 512; ++i) {
            const uint64_t a = (i + 512) >> (i & 1);
            uint64_t b = 1ull << 17;
            while (a * (b + 1) * (b + 1) < (1ull << 44)) ++b;
            inverseRoot[i] = (uint16_t)(b >> 1);
        }
    }
};

inline int32_t clampSigned(int64_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int32_t)v; }
inline uint32_t swap32(uint32_t w) { return (w >> 24) | ((w >> 8) & 0xFF00u) | ((w << 8) & 0xFF0000u) | (w << 24); }
inline int64_t wrap48(int64_t v) { return (int64_t)((uint64_t)v << 16) >> 16; }

class Rsp {
public:
    std::vector<uint32_t>* rdp = nullptr;  // destino de las ordenes para el RDP
    bool canWait = false;  // tarea grafica: puede quedar esperando una senal de la CPU y seguir despues
    bool waiting = false;
    unsigned interrupts = 0;  // SP_SET_INTR pedidos por la tarea grafica a mitad de su trabajo

    // Senales que la CPU escribe en SP_STATUS
    void cpuSignals(uint32_t value) {
        for (unsigned i = 0; i < 8; ++i) {
            if (value & (1u << (9 + 2 * i))) signals &= ~(1u << i);
            if (value & (1u << (10 + 2 * i))) signals |= 1u << i;
        }
    }
    uint32_t status() const { return signals << 7; }

    bool run(uint8_t* rdramIn, uint8_t* dmemIn) {
        rdram = rdramIn;
        dmem = dmemIn;
        std::memset(r, 0, sizeof(r));
        // rspboot: lo carga la CPU en IMEM a partir de la cabecera de la tarea
        const uint32_t boot = word(0xFC8) & 0x7FFFFFu, size = std::min<uint32_t>(word(0xFCC) ? word(0xFCC) : 0x100u, 0x1000u);
        for (uint32_t i = 0; i < size && boot + i < kRamSize; ++i) imem[i] = rdram[(boot + i) ^ 3u];
        pc = 0;
        nextPc = 4;
        return execute();
    }

    // Sigue desde donde se quedo (o desde el principio, llamada por run)
    bool execute() {
        uint32_t next = nextPc;
        waiting = false;
        idleReads = 0;
        bool halted = false;
        uint64_t steps = 0;
        uint32_t at0 = 0;
        while (!halted && !waiting && steps < kMaxSteps) {
            const uint32_t at = pc & 0xFFCu;
            at0 = at;
            uint32_t insn;
            std::memcpy(&insn, imem + at, 4);
            insn = swap32(insn);
            pc = next;
            next = pc + 4;
            step(insn, at, next, halted);
            r[0] = 0;
            ++steps;
        }
        g_executed.fetch_add(steps, std::memory_order_relaxed);
        nextPc = next;
        if (!halted && !waiting) {
            RSP_LOGE("RSP sin terminar: pc=0x%03X tarea=%08X %08X %08X %08X", at0, word(0xFC0), word(0xFF0), word(0xFF4), word(0xFC4));
            char line[400]; int n = 0;
            for (unsigned i = 0; i < 32; ++i) n += snprintf(line + n, sizeof(line) - n, "%08X ", r[i]);
            RSP_LOGE("RSP registros: %s", line);
        }
        return halted;
    }

private:
    uint8_t* rdram = nullptr;
    uint8_t* dmem = nullptr;
    uint8_t imem[0x1000] = {};
    uint32_t r[32] = {};
    uint32_t pc = 0;
    uint8_t v[32][16] = {};      // byte 0 = mitad alta del elemento 0
    int64_t acc[8] = {};         // 48 bits por carril
    bool vcoLow[8] = {}, vcoHigh[8] = {}, vccLow[8] = {}, vccHigh[8] = {}, vce[8] = {};
    int16_t divIn = 0, divOut = 0;
    bool divDouble = false;
    uint32_t dmaMem = 0, dmaRam = 0, signals = 0, dpc[4] = {};
    uint32_t nextPc = 0;
    unsigned idleReads = 0;      // lecturas de SP_STATUS seguidas sin ningun efecto: el microcodigo esta esperando
    uint32_t dpAt = 0;           // hasta donde ha leido el RDP
    bool dpStart = false, dpXbus = false;  // DPC_START sin usar todavia; las ordenes estan en la DMEM

    void sendToRdp(uint32_t end) {
        if (dpStart) { dpAt = dpc[0]; dpStart = false; }
        if (rdp && end > dpAt && end - dpAt <= 0x100000u && rdp->size() < 0x400000u)
            for (uint32_t a = dpAt; a + 4u <= end; a += 4u) {
                if (dpXbus) rdp->push_back(word(a & 0xFFCu));
                else {
                    uint32_t w = 0;
                    if (a + 4u <= kRamSize) std::memcpy(&w, rdram + a, 4);
                    rdp->push_back(w);
                }
            }
        dpAt = end;
    }

    uint32_t word(uint32_t a) const {
        if ((a & 3u) == 0) { uint32_t w; std::memcpy(&w, dmem + (a & 0xFFCu), 4); return swap32(w); }
        return ((uint32_t)dmem[a & 0xFFF] << 24) | ((uint32_t)dmem[(a + 1) & 0xFFF] << 16) |
               ((uint32_t)dmem[(a + 2) & 0xFFF] << 8) | dmem[(a + 3) & 0xFFF];
    }
    uint16_t half(uint32_t a) const { return (uint16_t)((dmem[a & 0xFFF] << 8) | dmem[(a + 1) & 0xFFF]); }
    void storeBytes(uint32_t a, uint32_t value, unsigned n) {
        idleReads = 0;
        if (n == 4 && (a & 3u) == 0) { value = swap32(value); std::memcpy(dmem + (a & 0xFFCu), &value, 4); return; }
        for (unsigned i = 0; i < n; ++i) dmem[(a + i) & 0xFFF] = (uint8_t)(value >> (8u * (n - 1u - i)));
    }
    uint8_t mem(uint32_t a) const { return dmem[a & 0xFFF]; }
    void setMem(uint32_t a, uint8_t value) { idleReads = 0; dmem[a & 0xFFF] = value; }

    uint16_t element(unsigned reg, unsigned i) const { return (uint16_t)((v[reg][2 * i] << 8) | v[reg][2 * i + 1]); }
    void setElement(unsigned reg, unsigned i, uint16_t value) { v[reg][2 * i] = (uint8_t)(value >> 8); v[reg][2 * i + 1] = (uint8_t)value; }

    void dma(uint32_t value, bool toRsp) {
        const uint32_t length = ((value & 0xFFFu) | 7u) + 1u, count = ((value >> 12) & 0xFFu) + 1u, skip = (value >> 20) & 0xFF8u;
        uint8_t* bank = (dmaMem & 0x1000u) ? imem : dmem;
        uint32_t at = dmaMem & 0xFF8u, ram = dmaRam & 0xFFFFF8u;
        for (uint32_t c = 0; c < count; ++c) {
            for (uint32_t i = 0; i < length; ++i) {
                const uint32_t a = ram + i;
                if (toRsp) bank[(at + i) & 0xFFF] = a < kRamSize ? rdram[a ^ 3u] : 0;
                else if (a < kRamSize) rdram[a ^ 3u] = bank[(at + i) & 0xFFF];
            }
            at = (at + length) & 0xFFF;
            ram += length + skip;
        }
        dmaMem = (dmaMem & 0x1000u) | at;
        dmaRam = ram;
    }

    uint32_t readControl(unsigned reg) {
        switch (reg) {
        case 0: return dmaMem;
        case 1: return dmaRam;
        case 4:                        // en marcha, sin DMA pendiente
            if (canWait && ++idleReads > 256u) waiting = true;
            return signals << 7;
        case 8: return dpc[0];
        case 9: return dpc[1];
        case 10: return dpc[1];        // el RDP ha consumido todo
        case 11: return 0x80u | (dpXbus ? 1u : 0u);  // listo para otra orden
        default: return 0;
        }
    }
    void writeControl(unsigned reg, uint32_t value) {
        idleReads = 0;
        switch (reg) {
        case 0: dmaMem = value & 0x1FFFu; break;
        case 1: dmaRam = value & 0xFFFFFFu; break;
        case 2: dma(value, true); break;
        case 3: dma(value, false); break;
        case 4:
            if (canWait && (value & 0x10u)) ++interrupts;
            for (unsigned i = 0; i < 8; ++i) {
                if (value & (1u << (9 + 2 * i))) signals &= ~(1u << i);
                if (value & (1u << (10 + 2 * i))) signals |= 1u << i;
            }
            break;
        case 8: case 9: {
            dpc[reg - 8] = value & 0xFFFFF8u;
            if (reg == 8) { dpStart = true; dpc[1] = dpc[0]; }
            else sendToRdp(dpc[1]);
            static bool s_logged = false;
            if (!s_logged && !rdp) { s_logged = true; RSP_LOGE("RSP: el microcodigo envia ordenes al RDP, que aqui no se ejecutan"); }
            break;
        }
        case 11:
            if (value & 1u) dpXbus = false;
            if (value & 2u) dpXbus = true;
            break;
        default: break;
        }
    }

    void step(uint32_t insn, uint32_t at, uint32_t& next, bool& halted) {
        const unsigned op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u, sa = (insn >> 6) & 31u;
        const int32_t imm = (int16_t)insn;
        const uint32_t uimm = insn & 0xFFFFu, addr = r[rs] + (uint32_t)imm;
        auto branch = [&](bool taken) { if (taken) next = (at + 4 + ((uint32_t)imm << 2)) & 0xFFFu; };
        switch (op) {
        case 0:
            switch (insn & 63u) {
            case 0: r[rd] = r[rt] << sa; break;
            case 2: r[rd] = r[rt] >> sa; break;
            case 3: r[rd] = (uint32_t)((int32_t)r[rt] >> sa); break;
            case 4: r[rd] = r[rt] << (r[rs] & 31u); break;
            case 6: r[rd] = r[rt] >> (r[rs] & 31u); break;
            case 7: r[rd] = (uint32_t)((int32_t)r[rt] >> (r[rs] & 31u)); break;
            case 8: next = r[rs] & 0xFFCu; break;
            case 9: { const uint32_t target = r[rs] & 0xFFCu; r[rd] = (at + 8) & 0xFFFu; next = target; break; }
            case 13: halted = true; break;
            case 32: case 33: r[rd] = r[rs] + r[rt]; break;
            case 34: case 35: r[rd] = r[rs] - r[rt]; break;
            case 36: r[rd] = r[rs] & r[rt]; break;
            case 37: r[rd] = r[rs] | r[rt]; break;
            case 38: r[rd] = r[rs] ^ r[rt]; break;
            case 39: r[rd] = ~(r[rs] | r[rt]); break;
            case 42: r[rd] = (int32_t)r[rs] < (int32_t)r[rt]; break;
            case 43: r[rd] = r[rs] < r[rt]; break;
            default: break;
            }
            break;
        case 1: {
            const bool negative = (int32_t)r[rs] < 0;
            if (rt & 0x10u) r[31] = (at + 8) & 0xFFFu;
            branch((rt & 1u) ? !negative : negative);
            break;
        }
        case 2: next = (insn << 2) & 0xFFCu; break;
        case 3: r[31] = (at + 8) & 0xFFFu; next = (insn << 2) & 0xFFCu; break;
        case 4: branch(r[rs] == r[rt]); break;
        case 5: branch(r[rs] != r[rt]); break;
        case 6: branch((int32_t)r[rs] <= 0); break;
        case 7: branch((int32_t)r[rs] > 0); break;
        case 8: case 9: r[rt] = addr; break;
        case 10: r[rt] = (int32_t)r[rs] < imm; break;
        case 11: r[rt] = r[rs] < (uint32_t)imm; break;
        case 12: r[rt] = r[rs] & uimm; break;
        case 13: r[rt] = r[rs] | uimm; break;
        case 14: r[rt] = r[rs] ^ uimm; break;
        case 15: r[rt] = uimm << 16; break;
        case 16:
            if (rs == 0) r[rt] = readControl(rd);
            else if (rs == 4) writeControl(rd, r[rt]);
            break;
        case 18: vectorUnit(insn); break;
        case 32: r[rt] = (uint32_t)(int32_t)(int8_t)mem(addr); break;
        case 33: r[rt] = (uint32_t)(int32_t)(int16_t)half(addr); break;
        case 35: case 39: r[rt] = word(addr); break;
        case 36: r[rt] = mem(addr); break;
        case 37: r[rt] = half(addr); break;
        case 40: setMem(addr, (uint8_t)r[rt]); break;
        case 41: storeBytes(addr, r[rt], 2); break;
        case 43: storeBytes(addr, r[rt], 4); break;
        case 50: vectorLoad(insn); break;
        case 58: vectorStore(insn); break;
        default: break;
        }
    }

    // ---- Cargas y almacenamientos vectoriales ----------------------------------------------
    static uint32_t scaled(uint32_t insn, const uint32_t* base) {
        static const int scale[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
        const unsigned kind = (insn >> 11) & 31u;
        const int offset = (int)(insn & 0x7Fu) - ((insn & 0x40u) ? 128 : 0);
        return base[(insn >> 21) & 31u] + (uint32_t)(offset * (kind < 12 ? scale[kind] : 1));
    }

    void vectorLoad(uint32_t insn) {
        const unsigned vt = (insn >> 16) & 31u, kind = (insn >> 11) & 31u, e = (insn >> 7) & 15u;
        uint32_t a = scaled(insn, r);
        switch (kind) {
        case 0: case 1: case 2: case 3: {
            const unsigned n = 1u << kind;
            if (e + n <= 16u && (a & 0xFFFu) + n <= 0x1000u) { std::memcpy(v[vt] + e, dmem + (a & 0xFFFu), n); break; }
            for (unsigned i = e; i < std::min(e + n, 16u); ++i) v[vt][i] = mem(a++);
            break;
        }
        case 4: {
            const unsigned n = 16u - (a & 15u);
            if (n == 16u && e == 0) { std::memcpy(v[vt], dmem + (a & 0xFFFu), 16); break; }
            for (unsigned i = e; i < std::min(e + n, 16u); ++i) v[vt][i] = mem(a++);
            break;
        }
        case 5: {
            const unsigned start = 16u - ((a & 15u) - e);
            a &= ~15u;
            for (unsigned i = start; i < 16u; ++i) v[vt][i & 15u] = mem(a++);
            break;
        }
        case 6: case 7: case 8: {
            const uint32_t index = (a & 7u) - e;
            a &= ~7u;
            for (unsigned i = 0; i < 8; ++i)
                setElement(vt, i, (uint16_t)(mem(a + ((index + i * (kind == 8 ? 2u : 1u)) & 15u)) << (kind == 6 ? 8 : 7)));
            break;
        }
        case 9: {
            const uint32_t index = (a & 7u) - e;
            a &= ~7u;
            uint8_t tmp[16];
            for (unsigned i = 0; i < 4; ++i) {
                const uint16_t first = (uint16_t)(mem(a + ((index + i * 4u) & 15u)) << 7);
                const uint16_t second = (uint16_t)(mem(a + ((index + i * 4u + 8u) & 15u)) << 7);
                tmp[2 * i] = (uint8_t)(first >> 8); tmp[2 * i + 1] = (uint8_t)first;
                tmp[2 * i + 8] = (uint8_t)(second >> 8); tmp[2 * i + 9] = (uint8_t)second;
            }
            for (unsigned i = e; i < std::min(e + 8u, 16u); ++i) v[vt][i] = tmp[i];
            break;
        }
        case 11: {
            const uint32_t begin = a & ~7u;
            uint32_t p = begin + ((e + (a & 8u)) & 15u);
            const unsigned first = vt & ~7u;
            unsigned offset = e >> 1;
            for (unsigned i = 0; i < 8; ++i) {
                v[first + offset][i * 2] = mem(p++); if (p == begin + 16) p = begin;
                v[first + offset][i * 2 + 1] = mem(p++); if (p == begin + 16) p = begin;
                offset = (offset + 1) & 7u;
            }
            break;
        }
        default: break;
        }
    }

    void vectorStore(uint32_t insn) {
        const unsigned vt = (insn >> 16) & 31u, kind = (insn >> 11) & 31u, e = (insn >> 7) & 15u;
        uint32_t a = scaled(insn, r);
        idleReads = 0;
        switch (kind) {
        case 0: case 1: case 2: case 3:
            if (e + (1u << kind) <= 16u && (a & 0xFFFu) + (1u << kind) <= 0x1000u) { std::memcpy(dmem + (a & 0xFFFu), v[vt] + e, (size_t)1 << kind); break; }
            for (unsigned i = e; i < e + (1u << kind); ++i) setMem(a++, v[vt][i & 15u]); break;
        case 4: {
            if ((a & 15u) == 0 && e == 0) { std::memcpy(dmem + (a & 0xFFFu), v[vt], 16); break; }
            const unsigned end = e + (16u - (a & 15u)); for (unsigned i = e; i < end; ++i) setMem(a++, v[vt][i & 15u]); break; }
        case 5: {
            const unsigned end = e + (a & 15u), base = 16u - (a & 15u);
            a &= ~15u;
            for (unsigned i = e; i < end; ++i) setMem(a++, v[vt][(i + base) & 15u]);
            break;
        }
        case 6: case 7:
            for (unsigned i = e; i < e + 8u; ++i) {
                const bool upper = ((i & 15u) < 8u) == (kind == 6);
                setMem(a++, upper ? v[vt][(i & 7u) * 2] : (uint8_t)(element(vt, i & 7u) >> 7));
            }
            break;
        case 8: {
            const uint32_t index = a & 7u;
            a &= ~7u;
            for (unsigned i = 0; i < 8; ++i) {
                const unsigned byte = e + i * 2;
                setMem(a + ((index + i * 2) & 15u), (uint8_t)((v[vt][byte & 15u] << 1) | (v[vt][(byte + 1) & 15u] >> 7)));
            }
            break;
        }
        case 9: {
            const uint32_t base = a & 7u;
            a &= ~7u;
            int s[4] = { -1, -1, -1, -1 };
            auto pick = [&s](int p, int q, int t, int u) { s[0] = p; s[1] = q; s[2] = t; s[3] = u; };
            switch (e) {
            case 0: case 15: pick(0, 1, 2, 3); break;
            case 1: pick(6, 7, 4, 5); break;
            case 4: pick(1, 2, 3, 0); break;
            case 5: pick(7, 4, 5, 6); break;
            case 8: pick(4, 5, 6, 7); break;
            case 11: pick(3, 0, 1, 2); break;
            case 12: pick(5, 6, 7, 4); break;
            default: break;
            }
            for (unsigned i = 0; i < 4; ++i) setMem(a + ((base + i * 4) & 15u), s[i] < 0 ? 0 : (uint8_t)(element(vt, s[i]) >> 7));
            break;
        }
        case 10: {
            uint32_t base = a & 7u;
            a &= ~7u;
            for (unsigned i = e; i < e + 16u; ++i) setMem(a + (base++ & 15u), v[vt][i & 15u]);
            break;
        }
        case 11: {
            const unsigned start = vt & ~7u;
            unsigned byte = 16u - (e & ~1u);
            uint32_t base = (a & 7u) - (e & ~1u);
            a &= ~7u;
            for (unsigned i = start; i < start + 8; ++i) {
                setMem(a + (base++ & 15u), v[i][byte++ & 15u]);
                setMem(a + (base++ & 15u), v[i][byte++ & 15u]);
            }
            break;
        }
        default: break;
        }
    }

    // ---- Unidad vectorial ------------------------------------------------------------------
    void vectorUnit(uint32_t insn) {
        const unsigned rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u;
        if (!(insn & (1u << 25))) {  // traspasos con los registros escalares
            const unsigned e = (insn >> 7) & 15u;
            if (rs == 0) r[rt] = (uint32_t)(int32_t)(int16_t)((v[rd][e] << 8) | v[rd][(e + 1) & 15u]);
            else if (rs == 4) { v[rd][e] = (uint8_t)(r[rt] >> 8); if (e < 15) v[rd][e + 1] = (uint8_t)r[rt]; }
            else if (rs == 2) {
                uint32_t value = 0;
                for (unsigned i = 0; i < 8; ++i) {
                    if ((rd & 3u) == 0) value |= (vcoLow[i] << i) | (vcoHigh[i] << (8 + i));
                    else if ((rd & 3u) == 1) value |= (vccLow[i] << i) | (vccHigh[i] << (8 + i));
                    else value |= vce[i] << i;
                }
                r[rt] = (uint32_t)(int32_t)(int16_t)value;
            } else if (rs == 6) {
                for (unsigned i = 0; i < 8; ++i) {
                    const bool low = (r[rt] >> i) & 1u, high = (r[rt] >> (8 + i)) & 1u;
                    if ((rd & 3u) == 0) { vcoLow[i] = low; vcoHigh[i] = high; }
                    else if ((rd & 3u) == 1) { vccLow[i] = low; vccHigh[i] = high; }
                    else vce[i] = low;
                }
            }
            return;
        }
        const unsigned e = (insn >> 21) & 15u, vt = rt, vs = rd, vd = (insn >> 6) & 31u, fn = insn & 63u;
        int16_t s[8], t[8];
        lanesOf(vs, s);
        if (e < 2) lanesOf(vt, t);
        else if (e >= 8) { const int16_t only = (int16_t)element(vt, e & 7u); for (unsigned i = 0; i < 8; ++i) t[i] = only; }
        else for (unsigned i = 0; i < 8; ++i) t[i] = (int16_t)element(vt, e < 4 ? (i & ~1u) | (e & 1u) : (i & ~3u) | (e & 3u));
        if (fn >= 48) { divideUnit(fn, e, vt, rd & 7u, vd, t); return; }
        // Un bucle propio por orden: decidirla dentro de cada carril costaba tanto como la cuenta, y los juegos que
        // dibujan con el RSP emulado (Factor 5) no llegaban a su ritmo
        switch (fn) {
#define RSP_LANES(n) case n: lanes<n>(e, vs, vd, s, t); return;
#define RSP_LANES8(n) RSP_LANES(n) RSP_LANES(n + 1) RSP_LANES(n + 2) RSP_LANES(n + 3) RSP_LANES(n + 4) RSP_LANES(n + 5) RSP_LANES(n + 6) RSP_LANES(n + 7)
        RSP_LANES8(0) RSP_LANES8(8) RSP_LANES8(16) RSP_LANES8(24) RSP_LANES8(32) RSP_LANES8(40)
#undef RSP_LANES8
#undef RSP_LANES
        default: return;
        }
    }

    void lanesOf(unsigned reg, int16_t* out) const {
        uint16_t raw[8];
        std::memcpy(raw, v[reg], 16);
        for (unsigned i = 0; i < 8; ++i) out[i] = (int16_t)(uint16_t)((raw[i] >> 8) | (raw[i] << 8));
    }

    template <unsigned fn> void lanes(unsigned e, unsigned vs, unsigned vd, const int16_t* s, const int16_t* t) {
        uint16_t result[8];
        for (unsigned i = 0; i < 8; ++i) {
            const int32_t a = s[i], b = t[i];
            const uint32_t ua = (uint16_t)a, ub = (uint16_t)b;
            int64_t& c = acc[i];
            uint16_t out = 0;
            auto low = [&c](uint16_t value) { c = wrap48((c & ~0xFFFFll) | value); };
            auto signedMid = [&c]() { return (uint16_t)clampSigned(c >> 16); };
            auto unsignedMid = [&c]() { return (uint16_t)(c < 0 ? 0 : (c >> 16) > 32767 ? 0xFFFF : (c >> 16)); };
            auto lowClamp = [&c]() { const int64_t high = c >> 16; return (uint16_t)(high < -32768 ? 0 : high > 32767 ? 0xFFFF : c); };
            switch (fn) {
            case 0: c = (int64_t)a * b * 2 + 0x8000; out = signedMid(); break;
            case 1: c = (int64_t)a * b * 2 + 0x8000; out = unsignedMid(); break;
            case 2: case 10: {
                int64_t product = b;
                if (vs & 1u) product *= 65536;
                if ((fn == 2) == (c >= 0)) c = wrap48(c + product);
                out = signedMid(); break;
            }
            case 3: {
                int64_t product = (int64_t)a * b;
                if (product < 0) product += 31;
                c = product * 65536;
                out = (uint16_t)(clampSigned(product >> 1) & ~15); break;
            }
            case 4: c = (ua * ub) >> 16; out = (uint16_t)c; break;
            case 5: c = (int64_t)a * (int64_t)ub; out = (uint16_t)(c >> 16); break;
            case 6: c = (int64_t)ua * (int64_t)b; out = (uint16_t)c; break;
            case 7: c = (int64_t)a * b * 65536; out = signedMid(); break;
            case 8: c = wrap48(c + (int64_t)a * b * 2); out = signedMid(); break;
            case 9: c = wrap48(c + (int64_t)a * b * 2); out = unsignedMid(); break;
            case 11: {
                int64_t product = c >> 16;
                if (product < 0 && !(product & 32)) product += 32;
                else if (product >= 32 && !(product & 32)) product -= 32;
                c = wrap48((product * 65536) | (c & 0xFFFF));
                out = (uint16_t)(clampSigned(product >> 1) & ~15); break;
            }
            case 12: c = wrap48(c + (int64_t)((ua * ub) >> 16)); out = lowClamp(); break;
            case 13: c = wrap48(c + (int64_t)a * (int64_t)ub); out = signedMid(); break;
            case 14: c = wrap48(c + (int64_t)ua * (int64_t)b); out = lowClamp(); break;
            case 15: c = wrap48(c + (int64_t)a * b * 65536); out = signedMid(); break;
            case 16: { const int32_t sum = a + b + vcoLow[i]; low((uint16_t)sum); out = (uint16_t)clampSigned(sum); vcoLow[i] = vcoHigh[i] = false; break; }
            case 17: { const int32_t dif = a - b - vcoLow[i]; low((uint16_t)dif); out = (uint16_t)clampSigned(dif); vcoLow[i] = vcoHigh[i] = false; break; }
            case 19:
                if (a < 0) { out = b == -32768 ? 0x7FFF : (uint16_t)-b; low(b == -32768 ? 0x8000 : out); }
                else { out = a == 0 ? 0 : (uint16_t)b; low(out); }
                break;
            case 20: { const uint32_t sum = ua + ub; out = (uint16_t)sum; low(out); vcoLow[i] = sum >> 16; vcoHigh[i] = false; break; }
            case 21: { const int32_t dif = (int32_t)ua - (int32_t)ub; out = (uint16_t)dif; low(out); vcoLow[i] = dif < 0; vcoHigh[i] = dif != 0; break; }
            case 29: out = (uint16_t)(e == 8 ? c >> 32 : e == 9 ? c >> 16 : e == 10 ? c : 0); break;
            case 32: case 33: case 34: case 35: {
                const bool cond = fn == 32 ? (a < b || (a == b && vcoLow[i] && vcoHigh[i]))
                                : fn == 33 ? (a == b && !vcoHigh[i])
                                : fn == 34 ? (a != b || vcoHigh[i])
                                : (a > b || (a == b && !(vcoLow[i] && vcoHigh[i])));
                out = (uint16_t)(cond ? a : b); low(out);
                vccLow[i] = cond; vccHigh[i] = false; vcoLow[i] = vcoHigh[i] = false; break;
            }
            case 36: {
                if (vcoLow[i]) {
                    if (!vcoHigh[i]) {
                        const uint16_t sum = (uint16_t)(ua + ub);
                        const bool carry = ua + ub > 0xFFFF;
                        vccLow[i] = vce[i] ? (!sum || !carry) : (!sum && !carry);
                    }
                    out = vccLow[i] ? (uint16_t)-b : (uint16_t)a;
                } else {
                    if (!vcoHigh[i]) vccHigh[i] = (int32_t)ua - (int32_t)ub >= 0;
                    out = (uint16_t)(vccHigh[i] ? b : a);
                }
                low(out); vcoLow[i] = vcoHigh[i] = vce[i] = false; break;
            }
            case 37: {
                if ((a ^ b) < 0) {
                    const int16_t sum = (int16_t)(a + b);
                    vccLow[i] = sum <= 0; vccHigh[i] = b < 0; vcoLow[i] = true;
                    vcoHigh[i] = sum != 0 && ua != (ub ^ 0xFFFFu); vce[i] = sum == -1;
                    out = vccLow[i] ? (uint16_t)-b : (uint16_t)a;
                } else {
                    const int16_t dif = (int16_t)(a - b);
                    vccLow[i] = b < 0; vccHigh[i] = dif >= 0; vcoLow[i] = false;
                    vcoHigh[i] = dif != 0 && ua != (ub ^ 0xFFFFu); vce[i] = false;
                    out = (uint16_t)(vccHigh[i] ? b : a);
                }
                low(out); break;
            }
            case 38: {
                if ((a ^ b) < 0) { vccHigh[i] = b < 0; vccLow[i] = a + b + 1 <= 0; out = (uint16_t)(vccLow[i] ? ~b : a); }
                else { vccLow[i] = b < 0; vccHigh[i] = a - b >= 0; out = (uint16_t)(vccHigh[i] ? b : a); }
                low(out); vcoLow[i] = vcoHigh[i] = vce[i] = false; break;
            }
            case 39: out = (uint16_t)(vccLow[i] ? a : b); low(out); vcoLow[i] = vcoHigh[i] = false; break;
            case 40: out = (uint16_t)(a & b); low(out); break;
            case 41: out = (uint16_t)~(a & b); low(out); break;
            case 42: out = (uint16_t)(a | b); low(out); break;
            case 43: out = (uint16_t)~(a | b); low(out); break;
            case 44: out = (uint16_t)(a ^ b); low(out); break;
            case 45: out = (uint16_t)~(a ^ b); low(out); break;
            default: low((uint16_t)(a + b)); break;  // ordenes sin definir: solo tocan el acumulador
            }
            result[i] = (uint16_t)((out >> 8) | (out << 8));
        }
        std::memcpy(v[vd], result, 16);
    }

    // VRCP / VRSQ / VMOV: un solo elemento; `t` es vt con la seleccion de elementos ya aplicada
    void divideUnit(unsigned fn, unsigned e, unsigned vt, unsigned de, unsigned vd, const int16_t* t) {
        static const Tables tables;
        if (fn == 55 || fn == 63) return;  // vnop
        const uint16_t source = element(vt, e & 7u);
        for (unsigned i = 0; i < 8; ++i) acc[i] = wrap48((acc[i] & ~0xFFFFll) | (uint16_t)t[i]);
        if (fn == 51) { setElement(vd, de, (uint16_t)t[de]); return; }
        if (fn == 50 || fn == 54) { divDouble = true; divIn = (int16_t)source; setElement(vd, de, (uint16_t)divOut); return; }
        const bool root = fn >= 52, useDouble = (fn == 49 || fn == 53) && divDouble;
        const int32_t input = useDouble ? (int32_t)(((uint32_t)(uint16_t)divIn << 16) | source) : (int16_t)source;
        const int32_t mask = input >> 31;
        int32_t data = input ^ mask;
        if (input > -32768) data -= mask;
        uint32_t result;
        if (data == 0) result = 0x7FFFFFFFu;
        else if (input == -32768) result = 0xFFFF0000u;
        else {
            const unsigned shift = (unsigned)__builtin_clz((uint32_t)data);
            const unsigned index = (((uint32_t)data << shift) & 0x7FFFFFFFu) >> 22;
            const uint32_t entry = root ? tables.inverseRoot[(index & 0x1FEu) | (shift & 1u)] : tables.reciprocal[index];
            result = ((0x10000u | entry) << 14) >> (root ? (31u - shift) >> 1 : 31u - shift);
            result ^= (uint32_t)mask;
        }
        divDouble = false;
        divOut = (int16_t)(result >> 16);
        setElement(vd, de, (uint16_t)result);
    }
};

}  // namespace

bool rsp_lle_run_task(uint8_t* rdram, uint8_t* dmem, std::vector<uint32_t>* rdp) {
    static Rsp rsp;  // los registros vectoriales y la IMEM se conservan entre tareas, como en el chip
    static std::mutex mutex;
    std::lock_guard<std::mutex> lk(mutex);
    rsp.rdp = rdp;
    const bool finished = rsp.run(rdram, dmem);
    rsp.rdp = nullptr;
    if (!finished) {
        static int s_logs = 0;
        if (s_logs < 8) { ++s_logs; RSP_LOGE("RSP: el microcodigo no ha terminado"); }
    }
    return finished;
}

// El RSP de los graficos tiene su propio estado: mientras espera, las tareas de audio usan el otro
static Rsp g_graphicsRsp;
static std::atomic<bool> g_graphicsWaiting{ false };

static RspResult finishGraphics(bool halted) {
    const bool waiting = !halted && g_graphicsRsp.waiting;
    g_graphicsWaiting = waiting;
    g_graphicsRsp.rdp = nullptr;
    return halted ? RspResult::Finished : waiting ? RspResult::Waiting : RspResult::Failed;
}

RspResult rsp_lle_run_graphics(uint8_t* rdram, uint8_t* dmem, std::vector<uint32_t>* rdp) {
    g_graphicsRsp.canWait = true;
    g_graphicsRsp.rdp = rdp;
    return finishGraphics(g_graphicsRsp.run(rdram, dmem));
}

bool rsp_lle_graphics_waiting() { return g_graphicsWaiting.load(); }

unsigned rsp_lle_graphics_take_interrupts() {
    const unsigned n = g_graphicsRsp.interrupts;
    g_graphicsRsp.interrupts = 0;
    return n;
}

uint32_t rsp_lle_graphics_status() { return g_graphicsRsp.status(); }

RspResult rsp_lle_signal_graphics(uint32_t value, std::vector<uint32_t>* rdp, bool resume) {
    g_graphicsRsp.cpuSignals(value);
    if (!resume || !g_graphicsWaiting.load()) return RspResult::Idle;
    g_graphicsRsp.rdp = rdp;
    return finishGraphics(g_graphicsRsp.execute());
}

uint64_t rsp_lle_take_count() { return g_executed.exchange(0, std::memory_order_relaxed); }
