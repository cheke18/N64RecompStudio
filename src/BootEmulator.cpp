#include "BootEmulator.h"
#include "TaskProgress.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <intrin.h>

namespace
{
    constexpr uint32_t kRamSize = 0x800000u;
    constexpr uint64_t kViPeriod = 600000;  // instrucciones entre retrazos
    enum : uint32_t { MI_SP = 1, MI_SI = 2, MI_AI = 4, MI_VI = 8, MI_PI = 16, MI_DP = 32 };
    enum Event { EvVi, EvTimer, EvPi, EvSi, EvSp, EvDp, EvAi, EvCount };

    inline uint64_t sext32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

    class Machine
    {
    public:
        Machine(const uint8_t* rom, size_t size) : rom_(rom), romSize_(size), ram_(kRamSize, 0), seen_(kRamSize / 4, 0)
        {
            for (auto& due : due_) due = ~0ull;
        }

        BootSnapshot run(uint32_t loadAddress, int cic, uint64_t maxInstructions, uint64_t stallLimit, TaskProgress* task)
        {
            boot(loadAddress, cic);
            uint64_t lastNew = 0;
            while (count_ < maxInstructions && !halted_)
            {
                if (task && (count_ & 0x3FFFFFu) == 0)
                {
                    if (task->cancelled()) break;
                    task->advance(static_cast<double>(count_) / static_cast<double>(maxInstructions));
                }
                if (count_ >= nextEvent_) processEvents();
                if (irq_ && !delay_) { takeException(0, 0x180u); }
                uint32_t insn = 0;
                current_ = pc_;
                inDelay_ = delay_;
                delay_ = false;
                if (!fetch(pc_, insn)) { ++count_; continue; }
                pc_ = npc_;
                npc_ = pc_ + 4;
                execute(insn);
                r_[0] = 0;
                ++count_;
                if (newCode_) { newCode_ = false; lastNew = count_; }
                if (count_ - lastNew > stallLimit) break;
            }
            BootSnapshot out;
            out.instructions = count_;
            for (uint32_t i = 0; i < kRamSize / 4; ++i)
                if (seen_[i]) out.executed.push_back(i * 4);
            out.ram = std::move(ram_);
            return out;
        }

    private:
        const uint8_t* rom_;
        size_t romSize_;
        std::vector<uint8_t> ram_, seen_;
        uint8_t spMem_[0x2000] = {}, pif_[64] = {};
        uint64_t r_[32] = {}, hi_ = 0, lo_ = 0, f_[32] = {}, cop0_[32] = {};
        uint32_t pc_ = 0, npc_ = 0, current_ = 0, fcr31_ = 0;
        bool delay_ = false, inDelay_ = false, irq_ = false, llbit_ = false, halted_ = false, newCode_ = false;
        uint64_t count_ = 0, due_[EvCount], nextEvent_ = 0;
        uint32_t countOffset_ = 0;
        struct Tlb { uint64_t hi = 0, lo0 = 0, lo1 = 0; uint32_t mask = 0; bool used = false; } tlb_[32];
        uint32_t miIntr_ = 0, miMask_ = 0, miMode_ = 0;
        uint32_t spRegs_[8] = {}, spStatus_ = 1, spPc_ = 0, spSemaphore_ = 0;
        uint32_t piDram_ = 0, piCart_ = 0, siDram_ = 0, vi_[16] = {};
        uint32_t aiDram_ = 0, ioScratch_[64] = {};

        // ---- Arranque como lo deja IPL3 ----
        void boot(uint32_t loadAddress, int cic)
        {
            std::memcpy(spMem_, rom_, (std::min)(romSize_, static_cast<size_t>(0x1000)));
            const uint32_t off = loadAddress & 0x7FFFFFu;
            if (romSize_ > 0x1000 && off < kRamSize)
                std::memcpy(ram_.data() + off, rom_ + 0x1000, (std::min)({ romSize_ - 0x1000, static_cast<size_t>(0x100000), static_cast<size_t>(kRamSize - off) }));
            const uint8_t country = romSize_ > 0x3E ? rom_[0x3E] : 'E';
            const bool pal = country && std::strchr("DFIPSUXY", country) != nullptr;
            const uint32_t tv = country == 'B' ? 2u : pal ? 0u : 1u;
            write32Ram(0x300, tv);
            write32Ram(0x304, 0);
            write32Ram(0x308, 0xB0000000u);
            write32Ram(0x30C, 0);
            write32Ram(0x310, cic >= 6000 ? static_cast<uint32_t>(cic - 6100) : 0);
            write32Ram(0x314, 0);
            write32Ram(0x318, kRamSize);
            if (cic == 6105) { write32Ram(0x2E8, 0xC86E2000u); write32Ram(0x2FE1C0, 0xAD170014u); write32Ram(0x2FB1F4, 0xAD090010u); }
            const uint32_t seed = cic == 6103 ? 0x78u : cic == 6105 ? 0x91u : cic == 6106 ? 0x85u : 0x3Fu;
            r_[11] = sext32(0xA4000040u);
            r_[19] = 0;                      // osRomType: cartucho
            r_[20] = tv;
            r_[22] = seed;
            r_[29] = sext32(0xA4001FF0u);
            r_[31] = sext32(0xA4001550u);
            cop0_[12] = 0x34000000u;         // CU1 | CU0 | FR
            cop0_[15] = 0x0B22u;
            cop0_[16] = 0x7006E463u;
            pc_ = loadAddress;
            npc_ = pc_ + 4;
            schedule(EvVi, kViPeriod);
        }

        // ---- Memoria ----
        uint32_t read32Ram(uint32_t a) const
        {
            uint32_t v;
            std::memcpy(&v, ram_.data() + a, 4);
            return _byteswap_ulong(v);
        }
        void write32Ram(uint32_t a, uint32_t v)
        {
            v = _byteswap_ulong(v);
            std::memcpy(ram_.data() + a, &v, 4);
        }

        bool translate(uint32_t va, bool store, uint32_t& pa)
        {
            if (va >= 0x80000000u && va < 0xC0000000u) { pa = va & 0x1FFFFFFFu; return true; }
            const uint32_t asid = static_cast<uint32_t>(cop0_[10]) & 0xFFu;
            for (const Tlb& t : tlb_)
            {
                if (!t.used) continue;
                const uint32_t mask = t.mask | 0x1FFFu;
                if ((va & ~mask) != (static_cast<uint32_t>(t.hi) & ~mask)) continue;
                if (!((t.lo0 & t.lo1) & 1u) && (static_cast<uint32_t>(t.hi) & 0xFFu) != asid) continue;
                const uint32_t odd = (mask + 1u) >> 1;
                const uint64_t lo = (va & odd) ? t.lo1 : t.lo0;
                if (!(lo & 2u)) { tlbException(va, store, false); return false; }
                pa = ((static_cast<uint32_t>(lo >> 6) << 12) & ~(odd - 1u)) | (va & (odd - 1u));
                return true;
            }
            tlbException(va, store, true);
            return false;
        }

        void tlbException(uint32_t va, bool store, bool miss)
        {
            cop0_[8] = sext32(va);
            cop0_[4] = (cop0_[4] & ~0x7FFFF0ull) | ((va >> 9) & 0x7FFFF0u);
            cop0_[10] = sext32((va & 0xFFFFE000u) | (static_cast<uint32_t>(cop0_[10]) & 0xFFu));
            takeException(store ? 3u : 2u, miss && !(cop0_[12] & 2u) ? 0u : 0x180u);
        }

        bool fetch(uint32_t va, uint32_t& insn)
        {
            uint32_t pa;
            if (!translate(va, false, pa)) return false;
            if (pa < kRamSize)
            {
                pa &= ~3u;
                if (!seen_[pa >> 2]) { seen_[pa >> 2] = 1; newCode_ = true; }
                insn = read32Ram(pa);
                return true;
            }
            insn = ioRead(pa & ~3u);
            return true;
        }

        uint32_t load32(uint32_t pa) { return pa < kRamSize ? read32Ram(pa) : ioRead(pa); }

        bool read(uint32_t va, unsigned bytes, uint64_t& out)
        {
            uint32_t pa;
            if (!translate(va & ~(bytes - 1u), false, pa)) return false;
            if (bytes == 8) { out = (static_cast<uint64_t>(load32(pa)) << 32) | load32(pa + 4); return true; }
            const uint32_t word = load32(pa & ~3u);
            if (bytes == 4) out = word;
            else if (bytes == 2) out = (word >> ((2u - (pa & 2u)) * 8u)) & 0xFFFFu;
            else out = (word >> ((3u - (pa & 3u)) * 8u)) & 0xFFu;
            return true;
        }

        bool write(uint32_t va, unsigned bytes, uint64_t value)
        {
            uint32_t pa;
            if (!translate(va & ~(bytes - 1u), true, pa)) return false;
            if (pa < kRamSize)
            {
                if (pa + bytes > kRamSize) return true;
                for (unsigned i = 0; i < bytes; ++i) ram_[pa + i] = static_cast<uint8_t>(value >> (8u * (bytes - 1u - i)));
                return true;
            }
            if (pa >= 0x04000000u && pa < 0x04002000u)
            {
                const uint32_t at = pa - 0x04000000u;
                for (unsigned i = 0; i < bytes && at + i < 0x2000u; ++i) spMem_[at + i] = static_cast<uint8_t>(value >> (8u * (bytes - 1u - i)));
                return true;
            }
            if (bytes == 8) { ioWrite(pa, static_cast<uint32_t>(value >> 32)); ioWrite(pa + 4, static_cast<uint32_t>(value)); }
            else if (bytes == 4) ioWrite(pa, static_cast<uint32_t>(value));
            else if (bytes == 2) ioWrite(pa & ~3u, static_cast<uint32_t>(value) << ((2u - (pa & 2u)) * 8u));
            else ioWrite(pa & ~3u, static_cast<uint32_t>(value) << ((3u - (pa & 3u)) * 8u));
            return true;
        }

        // ---- Registros de la consola ----
        static uint32_t be(const uint8_t* p) { return (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

        uint32_t ioRead(uint32_t pa)
        {
            if (pa >= 0x04000000u && pa < 0x04002000u) return be(spMem_ + ((pa - 0x04000000u) & ~3u));
            if (pa >= 0x04040000u && pa < 0x04040020u)
            {
                const uint32_t reg = (pa >> 2) & 7u;
                if (reg == 4) return spStatus_;
                if (reg == 5 || reg == 6) return 0;
                if (reg == 7) { const uint32_t v = spSemaphore_; spSemaphore_ = 1; return v; }
                return spRegs_[reg];
            }
            if (pa == 0x04080000u) return spPc_;
            if (pa >= 0x04100000u && pa < 0x04100020u) return 0;
            if (pa >= 0x04300000u && pa < 0x04300010u)
            {
                switch (pa & 0xCu) { case 0: return miMode_; case 4: return 0x02020102u; case 8: return miIntr_; default: return miMask_; }
            }
            if (pa >= 0x04400000u && pa < 0x04400040u)
                return (pa & 0x3Cu) == 0x10u ? static_cast<uint32_t>((count_ / 1200u) % 525u) : vi_[(pa >> 2) & 15u];
            if (pa >= 0x04500000u && pa < 0x04500018u) return 0;
            if (pa >= 0x04600000u && pa < 0x04600034u) return pa == 0x04600000u ? piDram_ : pa == 0x04600004u ? piCart_ : pa == 0x04600010u ? 0u : ioScratch_[(pa >> 2) & 15u];
            if (pa >= 0x04700000u && pa < 0x04700020u) return pa == 0x0470000Cu ? 0x14u : 0u;
            if (pa >= 0x04800000u && pa < 0x04800020u) return 0;
            if (pa >= 0x10000000u && pa < 0x1FC00000u)
            {
                const uint32_t at = pa - 0x10000000u;
                return at + 4 <= romSize_ ? be(rom_ + at) : 0u;
            }
            if (pa >= 0x1FC007C0u && pa < 0x1FC00800u) return be(pif_ + ((pa - 0x1FC007C0u) & ~3u));
            return 0;
        }

        void setMi(uint32_t bits) { miIntr_ |= bits; updateIrq(); }
        void clearMi(uint32_t bits) { miIntr_ &= ~bits; updateIrq(); }

        void spDma(bool toSp, uint32_t value)
        {
            const uint32_t length = ((value & 0xFFFu) | 7u) + 1u, rows = ((value >> 12) & 0xFFu) + 1u, skip = (value >> 20) & 0xFF8u;
            uint32_t mem = spRegs_[0] & 0x1FF8u, dram = spRegs_[1] & 0x7FFFF8u;
            for (uint32_t row = 0; row < rows; ++row, dram += skip)
                for (uint32_t i = 0; i < length; ++i, ++dram)
                {
                    const uint32_t at = (mem & 0x1000u) | ((mem + i + row * length) & 0xFFFu);
                    if (dram >= kRamSize) break;
                    if (toSp) spMem_[at] = ram_[dram]; else ram_[dram] = spMem_[at];
                }
        }

        void piDma(bool toRam, uint32_t length)
        {
            const uint32_t cart = piCart_ & 0x1FFFFFFFu;
            uint32_t dram = piDram_ & 0x7FFFFFu;
            if (toRam)
                for (uint32_t i = 0; i < length && dram + i < kRamSize; ++i)
                {
                    uint8_t v = 0;
                    if (cart >= 0x10000000u && cart - 0x10000000u + i < romSize_) v = rom_[cart - 0x10000000u + i];
                    ram_[dram + i] = v;
                }
            schedule(EvPi, 200u + length / 4u);
        }

        // Ejecuta los comandos joybus de la RAM del PIF: un mando en el puerto 1 sin pulsaciones y una EEPROM vacia
        void joybus()
        {
            for (int i = 0, channel = 0; i < 63;)
            {
                const uint8_t tx = pif_[i];
                if (tx == 0xFE) break;
                if (tx == 0xFF || tx == 0xFD) { ++i; continue; }
                if (tx == 0) { ++i; ++channel; continue; }
                if (i + 1 >= 63) break;
                const uint8_t t = tx & 0x3F, rx = pif_[i + 1] & 0x3F;
                if (i + 2 + t + rx > 64) break;
                const uint8_t command = pif_[i + 2];
                uint8_t* reply = pif_ + i + 2 + t;
                if (channel == 0 && (command == 0x00 || command == 0xFF) && rx >= 3) { reply[0] = 0x05; reply[1] = 0x00; reply[2] = 0x02; }
                else if (channel == 0 && command == 0x01) std::memset(reply, 0, rx);
                else if (channel == 4 && (command == 0x00 || command == 0xFF) && rx >= 3) { reply[0] = 0x00; reply[1] = 0x80; reply[2] = 0x00; }
                else if (channel == 4 && (command == 0x04 || command == 0x05)) std::memset(reply, 0, rx);
                else pif_[i + 1] |= 0x80;
                i += 2 + t + rx;
                ++channel;
            }
        }

        void ioWrite(uint32_t pa, uint32_t v)
        {
            if (pa >= 0x04040000u && pa < 0x04040020u)
            {
                const uint32_t reg = (pa >> 2) & 7u;
                if (reg == 2 || reg == 3) { spDma(reg == 2, v); return; }
                if (reg == 7) { spSemaphore_ = 0; return; }
                if (reg != 4) { spRegs_[reg] = v; return; }
                if (v & 0x4u) spStatus_ &= ~2u;
                if (v & 0x8u) clearMi(MI_SP);
                if (v & 0x10u) setMi(MI_SP);
                if (v & 0x80u) spStatus_ &= ~0x40u;
                if (v & 0x100u) spStatus_ |= 0x40u;
                for (uint32_t s = 0; s < 8; ++s)
                {
                    if (v & (0x200u << (2 * s))) spStatus_ &= ~(0x80u << s);
                    if (v & (0x400u << (2 * s))) spStatus_ |= 0x80u << s;
                }
                if (v & 0x2u) spStatus_ |= 1u;
                if (v & 0x1u) { spStatus_ &= ~1u; schedule(EvSp, 2000); }
                return;
            }
            if (pa == 0x04080000u) { spPc_ = v & 0xFFCu; return; }
            if (pa == 0x04100004u) return;  // DPC_END: el aviso DP llega con la tarea grafica
            if (pa == 0x04300000u) { if (v & 0x800u) clearMi(MI_DP); return; }
            if (pa == 0x0430000Cu)
            {
                for (uint32_t b = 0; b < 6; ++b)
                {
                    if (v & (1u << (2 * b))) miMask_ &= ~(1u << b);
                    if (v & (2u << (2 * b))) miMask_ |= 1u << b;
                }
                updateIrq();
                return;
            }
            if (pa >= 0x04400000u && pa < 0x04400040u)
            {
                if ((pa & 0x3Cu) == 0x10u) clearMi(MI_VI); else vi_[(pa >> 2) & 15u] = v;
                return;
            }
            if (pa == 0x04500000u) { aiDram_ = v; return; }
            if (pa == 0x04500004u) { if (v) schedule(EvAi, kViPeriod); return; }
            if (pa == 0x0450000Cu) { clearMi(MI_AI); return; }
            if (pa == 0x04600000u) { piDram_ = v; return; }
            if (pa == 0x04600004u) { piCart_ = v; return; }
            if (pa == 0x04600008u || pa == 0x0460000Cu) { piDma(pa == 0x0460000Cu, (v & 0xFFFFFFu) + 1u); return; }
            if (pa == 0x04600010u) { if (v & 2u) clearMi(MI_PI); return; }
            if (pa >= 0x04600014u && pa < 0x04600034u) { ioScratch_[(pa >> 2) & 15u] = v; return; }
            if (pa == 0x04800000u) { siDram_ = v & 0x7FFFF8u; return; }
            if (pa == 0x04800004u)  // PIF -> RDRAM
            {
                joybus();
                if (siDram_ + 64 <= kRamSize) std::memcpy(ram_.data() + siDram_, pif_, 64);
                schedule(EvSi, 1000);
                return;
            }
            if (pa == 0x04800010u)  // RDRAM -> PIF
            {
                if (siDram_ + 64 <= kRamSize) std::memcpy(pif_, ram_.data() + siDram_, 64);
                schedule(EvSi, 1000);
                return;
            }
            if (pa == 0x04800018u) { clearMi(MI_SI); return; }
            if (pa >= 0x1FC007C0u && pa < 0x1FC00800u)
            {
                const uint32_t at = (pa - 0x1FC007C0u) & ~3u;
                for (int b = 0; b < 4; ++b) pif_[at + b] = static_cast<uint8_t>(v >> (24 - 8 * b));
                if (at == 60) pif_[63] &= 0x7F;
            }
        }

        // ---- Eventos e interrupciones ----
        void schedule(Event e, uint64_t after)
        {
            due_[e] = count_ + after;
            nextEvent_ = (std::min)(nextEvent_, due_[e]);
        }

        void processEvents()
        {
            for (int e = 0; e < EvCount; ++e)
            {
                if (due_[e] > count_) continue;
                due_[e] = ~0ull;
                switch (e)
                {
                case EvVi: setMi(MI_VI); schedule(EvVi, kViPeriod); break;
                case EvTimer: cop0_[13] |= 0x8000u; updateIrq(); break;
                case EvPi: setMi(MI_PI); break;
                case EvSi: setMi(MI_SI); break;
                case EvAi: setMi(MI_AI); break;
                case EvDp: setMi(MI_DP); break;
                case EvSp:
                {
                    spStatus_ |= 1u | 2u | 0x200u;  // parado, break y tarea terminada (senal 2)
                    if (be(spMem_ + 0xFC0) == 1u) schedule(EvDp, 4000);
                    if (spStatus_ & 0x40u) setMi(MI_SP);
                    break;
                }
                default: break;
                }
            }
            nextEvent_ = ~0ull;
            for (uint64_t due : due_) nextEvent_ = (std::min)(nextEvent_, due);
        }

        void updateIrq()
        {
            if (miIntr_ & miMask_) cop0_[13] |= 0x400u; else cop0_[13] &= ~0x400ull;
            const uint32_t status = static_cast<uint32_t>(cop0_[12]);
            irq_ = (status & 1u) && !(status & 6u) && (status & static_cast<uint32_t>(cop0_[13]) & 0xFF00u);
        }

        void takeException(uint32_t code, uint32_t vector)
        {
            const bool interrupt = code == 0;
            // En una interrupcion `pc_` es la instruccion que falta por ejecutar; en un fallo, `current_`
            if (!(cop0_[12] & 2u))
            {
                const uint32_t at = interrupt ? pc_ : current_;
                const bool slot = interrupt ? false : inDelay_;
                cop0_[14] = sext32(slot ? at - 4 : at);
                if (slot) cop0_[13] |= 0x80000000ull; else cop0_[13] &= ~0x80000000ull;
            }
            cop0_[13] = (cop0_[13] & ~0x7Cull) | (code << 2);
            cop0_[12] |= 2u;
            pc_ = 0x80000000u + vector;
            npc_ = pc_ + 4;
            delay_ = false;
            updateIrq();
        }

        uint32_t countRegister() const { return static_cast<uint32_t>(count_ >> 1) + countOffset_; }

        void scheduleTimer()
        {
            const uint32_t distance = static_cast<uint32_t>(cop0_[11]) - countRegister();
            schedule(EvTimer, static_cast<uint64_t>(distance ? distance : 0xFFFFFFFFu) * 2u);
        }

        // ---- Instrucciones ----
        void branch(bool taken, uint32_t target, bool likely)
        {
            if (taken) { npc_ = target; delay_ = true; }
            else if (likely) { pc_ = npc_; npc_ = pc_ + 4; }
            else delay_ = true;
        }

        void cop0Op(uint32_t insn)
        {
            const uint32_t rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u;
            if (rs == 0 || rs == 1)
            {
                uint64_t v = rd == 9 ? countRegister() : cop0_[rd];
                if (rd == 1) v = 31;
                r_[rt] = rs == 0 ? sext32(static_cast<uint32_t>(v)) : v;
            }
            else if (rs == 4 || rs == 5)
            {
                const uint64_t v = rs == 4 ? sext32(static_cast<uint32_t>(r_[rt])) : r_[rt];
                if (rd == 9) { countOffset_ = static_cast<uint32_t>(v) - static_cast<uint32_t>(count_ >> 1); scheduleTimer(); }
                else if (rd == 11) { cop0_[11] = v; cop0_[13] &= ~0x8000ull; scheduleTimer(); }
                else if (rd == 13) cop0_[13] = (cop0_[13] & ~0x300ull) | (v & 0x300u);
                else cop0_[rd] = v;
                updateIrq();
            }
            else if (rs >= 16)
            {
                const uint32_t funct = insn & 63u;
                if (funct == 1)  // tlbr
                {
                    const Tlb& t = tlb_[cop0_[0] & 31u];
                    cop0_[5] = t.mask; cop0_[10] = t.hi; cop0_[2] = t.lo0; cop0_[3] = t.lo1;
                }
                else if (funct == 2 || funct == 6)  // tlbwi / tlbwr
                {
                    Tlb& t = tlb_[funct == 2 ? cop0_[0] & 31u : (count_ % 31u)];
                    t.mask = static_cast<uint32_t>(cop0_[5]) & 0x01FFE000u;
                    t.hi = cop0_[10]; t.lo0 = cop0_[2]; t.lo1 = cop0_[3]; t.used = true;
                }
                else if (funct == 8)  // tlbp
                {
                    cop0_[0] = 0x80000000u;
                    for (uint32_t i = 0; i < 32; ++i)
                    {
                        const Tlb& t = tlb_[i];
                        const uint32_t mask = t.mask | 0x1FFFu;
                        if (t.used && (static_cast<uint32_t>(t.hi) & ~mask) == (static_cast<uint32_t>(cop0_[10]) & ~mask) &&
                            (((t.lo0 & t.lo1) & 1u) || (t.hi & 0xFF) == (cop0_[10] & 0xFF))) { cop0_[0] = i; break; }
                    }
                }
                else if (funct == 24)  // eret
                {
                    if (cop0_[12] & 4u) { pc_ = static_cast<uint32_t>(cop0_[30]); cop0_[12] &= ~4ull; }
                    else { pc_ = static_cast<uint32_t>(cop0_[14]); cop0_[12] &= ~2ull; }
                    npc_ = pc_ + 4;
                    llbit_ = false;
                    updateIrq();
                }
            }
        }

        // Con FR=0 el registro impar es la mitad alta del par
        bool wide() const { return (cop0_[12] & 0x04000000u) != 0; }
        uint32_t fGet32(uint32_t n) const { return (!wide() && (n & 1u)) ? static_cast<uint32_t>(f_[n - 1] >> 32) : static_cast<uint32_t>(f_[n]); }
        void fSet32(uint32_t n, uint32_t v)
        {
            if (!wide() && (n & 1u)) f_[n - 1] = (f_[n - 1] & 0xFFFFFFFFull) | (static_cast<uint64_t>(v) << 32);
            else f_[n] = (f_[n] & ~0xFFFFFFFFull) | v;
        }
        uint64_t fGet64(uint32_t n) const { return f_[wide() ? n : (n & ~1u)]; }
        void fSet64(uint32_t n, uint64_t v) { f_[wide() ? n : (n & ~1u)] = v; }
        float fs(uint32_t n) const { const uint32_t v = fGet32(n); float out; std::memcpy(&out, &v, 4); return out; }
        double fd(uint32_t n) const { const uint64_t v = fGet64(n); double out; std::memcpy(&out, &v, 8); return out; }
        void setS(uint32_t n, float v) { uint32_t b; std::memcpy(&b, &v, 4); fSet32(n, b); }
        void setD(uint32_t n, double v) { uint64_t b; std::memcpy(&b, &v, 8); fSet64(n, b); }

        double roundMode(double v, uint32_t mode) const
        {
            switch (mode & 3u) { case 1: return std::trunc(v); case 2: return std::ceil(v); case 3: return std::floor(v); default: return std::nearbyint(v); }
        }
        static int64_t toInt(double v) { return (v > -9.2e18 && v < 9.2e18) ? static_cast<int64_t>(v) : 0; }

        void cop1Op(uint32_t insn)
        {
            const uint32_t rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, fsr = (insn >> 11) & 31u, fdr = (insn >> 6) & 31u, funct = insn & 63u;
            switch (rs)
            {
            case 0: r_[rt] = sext32(fGet32(fsr)); return;
            case 1: r_[rt] = fGet64(fsr); return;
            case 2: r_[rt] = sext32(fsr == 31 ? fcr31_ : 0xA00u); return;
            case 4: fSet32(fsr, static_cast<uint32_t>(r_[rt])); return;
            case 5: fSet64(fsr, r_[rt]); return;
            case 6: if (fsr == 31) fcr31_ = static_cast<uint32_t>(r_[rt]); return;
            case 8:
            {
                const bool condition = (fcr31_ & 0x800000u) != 0;
                const uint32_t target = current_ + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(insn)) * 4);
                branch(condition == ((rt & 1u) != 0), target, (rt & 2u) != 0);
                return;
            }
            default: break;
            }
            if (rs == 20 || rs == 21)  // desde entero
            {
                const double v = rs == 20 ? static_cast<double>(static_cast<int32_t>(fGet32(fsr))) : static_cast<double>(static_cast<int64_t>(fGet64(fsr)));
                if (funct == 32) setS(fdr, static_cast<float>(v)); else if (funct == 33) setD(fdr, v);
                return;
            }
            if (rs != 16 && rs != 17) return;
            const bool single = rs == 16;
            const double a = single ? fs(fsr) : fd(fsr), b = single ? fs(rt) : fd(rt);
            auto store = [&](double v) { if (single) setS(fdr, static_cast<float>(v)); else setD(fdr, v); };
            switch (funct)
            {
            case 0: if (single) setS(fdr, fs(fsr) + fs(rt)); else setD(fdr, a + b); break;
            case 1: if (single) setS(fdr, fs(fsr) - fs(rt)); else setD(fdr, a - b); break;
            case 2: if (single) setS(fdr, fs(fsr) * fs(rt)); else setD(fdr, a * b); break;
            case 3: if (single) setS(fdr, fs(fsr) / fs(rt)); else setD(fdr, a / b); break;
            case 4: store(std::sqrt(a)); break;
            case 5: store(std::fabs(a)); break;
            case 6: if (single) fSet32(fdr, fGet32(fsr)); else fSet64(fdr, fGet64(fsr)); break;
            case 7: store(-a); break;
            case 8: case 9: case 10: case 11: fSet64(fdr, static_cast<uint64_t>(toInt(roundMode(a, funct - 8)))); break;
            case 12: case 13: case 14: case 15: fSet32(fdr, static_cast<uint32_t>(toInt(roundMode(a, funct - 12)))); break;
            case 32: setS(fdr, static_cast<float>(a)); break;
            case 33: setD(fdr, a); break;
            case 36: fSet32(fdr, static_cast<uint32_t>(toInt(roundMode(a, fcr31_)))); break;
            case 37: fSet64(fdr, static_cast<uint64_t>(toInt(roundMode(a, fcr31_)))); break;
            default:
                if (funct >= 48)
                {
                    const bool unordered = std::isnan(a) || std::isnan(b);
                    const bool result = (unordered && (funct & 1u)) || (!unordered && (((funct & 2u) && a == b) || ((funct & 4u) && a < b)));
                    if (result) fcr31_ |= 0x800000u; else fcr31_ &= ~0x800000u;
                }
                break;
            }
        }

        void execute(uint32_t insn)
        {
            const uint32_t op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u, sa = (insn >> 6) & 31u;
            const int64_t imm = static_cast<int16_t>(insn);
            const uint32_t uimm = insn & 0xFFFFu;
            const uint32_t target = current_ + 4 + static_cast<uint32_t>(static_cast<int32_t>(imm) * 4);
            const uint64_t s = r_[rs], t = r_[rt];
            const uint32_t s32 = static_cast<uint32_t>(s), t32 = static_cast<uint32_t>(t);
            const uint32_t address = static_cast<uint32_t>(s + imm);
            uint64_t v = 0;
            switch (op)
            {
            case 0:
                switch (insn & 63u)
                {
                case 0: r_[rd] = sext32(t32 << sa); break;
                case 2: r_[rd] = sext32(t32 >> sa); break;
                case 3: r_[rd] = sext32(static_cast<uint32_t>(static_cast<int64_t>(t) >> sa)); break;
                case 4: r_[rd] = sext32(t32 << (s & 31)); break;
                case 6: r_[rd] = sext32(t32 >> (s & 31)); break;
                case 7: r_[rd] = sext32(static_cast<uint32_t>(static_cast<int64_t>(t) >> (s & 31))); break;
                case 8: npc_ = s32; delay_ = true; break;
                case 9: r_[rd] = sext32(current_ + 8); npc_ = s32; delay_ = true; break;
                case 12: takeException(8, 0x180u); break;
                case 13: takeException(9, 0x180u); break;
                case 16: r_[rd] = hi_; break;
                case 17: hi_ = s; break;
                case 18: r_[rd] = lo_; break;
                case 19: lo_ = s; break;
                case 20: r_[rd] = t << (s & 63); break;
                case 22: r_[rd] = t >> (s & 63); break;
                case 23: r_[rd] = static_cast<uint64_t>(static_cast<int64_t>(t) >> (s & 63)); break;
                case 24: { const int64_t p = static_cast<int64_t>(static_cast<int32_t>(s32)) * static_cast<int32_t>(t32); lo_ = sext32(static_cast<uint32_t>(p)); hi_ = sext32(static_cast<uint32_t>(static_cast<uint64_t>(p) >> 32)); break; }
                case 25: { const uint64_t p = static_cast<uint64_t>(s32) * t32; lo_ = sext32(static_cast<uint32_t>(p)); hi_ = sext32(static_cast<uint32_t>(p >> 32)); break; }
                case 26:
                {
                    const int64_t a = static_cast<int32_t>(s32), b = static_cast<int32_t>(t32);
                    if (!b) { lo_ = a < 0 ? 1 : ~0ull; hi_ = sext32(s32); }
                    else { lo_ = sext32(static_cast<uint32_t>(a / b)); hi_ = sext32(static_cast<uint32_t>(a % b)); }
                    break;
                }
                case 27:
                    if (!t32) { lo_ = ~0ull; hi_ = sext32(s32); }
                    else { lo_ = sext32(s32 / t32); hi_ = sext32(s32 % t32); }
                    break;
                case 28: { int64_t high = 0; lo_ = static_cast<uint64_t>(_mul128(static_cast<int64_t>(s), static_cast<int64_t>(t), &high)); hi_ = static_cast<uint64_t>(high); break; }
                case 29: { uint64_t high = 0; lo_ = _umul128(s, t, &high); hi_ = high; break; }
                case 30:
                {
                    const int64_t a = static_cast<int64_t>(s), b = static_cast<int64_t>(t);
                    if (!b) { lo_ = a < 0 ? 1 : ~0ull; hi_ = s; }
                    else if (b == -1) { lo_ = static_cast<uint64_t>(0) - s; hi_ = 0; }
                    else { lo_ = static_cast<uint64_t>(a / b); hi_ = static_cast<uint64_t>(a % b); }
                    break;
                }
                case 31: if (!t) { lo_ = ~0ull; hi_ = s; } else { lo_ = s / t; hi_ = s % t; } break;
                case 32: case 33: r_[rd] = sext32(s32 + t32); break;
                case 34: case 35: r_[rd] = sext32(s32 - t32); break;
                case 36: r_[rd] = s & t; break;
                case 37: r_[rd] = s | t; break;
                case 38: r_[rd] = s ^ t; break;
                case 39: r_[rd] = ~(s | t); break;
                case 42: r_[rd] = static_cast<int64_t>(s) < static_cast<int64_t>(t); break;
                case 43: r_[rd] = s < t; break;
                case 44: case 45: r_[rd] = s + t; break;
                case 46: case 47: r_[rd] = s - t; break;
                case 56: r_[rd] = t << sa; break;
                case 58: r_[rd] = t >> sa; break;
                case 59: r_[rd] = static_cast<uint64_t>(static_cast<int64_t>(t) >> sa); break;
                case 60: r_[rd] = t << (sa + 32); break;
                case 62: r_[rd] = t >> (sa + 32); break;
                case 63: r_[rd] = static_cast<uint64_t>(static_cast<int64_t>(t) >> (sa + 32)); break;
                default: break;
                }
                break;
            case 1:
            {
                const bool negative = static_cast<int64_t>(s) < 0;
                if ((rt & 0x0Cu) != 0) break;
                if (rt & 16u) r_[31] = sext32(current_ + 8);
                branch((rt & 1u) ? !negative : negative, target, (rt & 2u) != 0);
                break;
            }
            case 2: case 3:
                if (op == 3) r_[31] = sext32(current_ + 8);
                npc_ = ((current_ + 4) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
                delay_ = true;
                break;
            case 4: branch(s == t, target, false); break;
            case 5: branch(s != t, target, false); break;
            case 6: branch(static_cast<int64_t>(s) <= 0, target, false); break;
            case 7: branch(static_cast<int64_t>(s) > 0, target, false); break;
            case 8: case 9: r_[rt] = sext32(s32 + static_cast<uint32_t>(imm)); break;
            case 10: r_[rt] = static_cast<int64_t>(s) < imm; break;
            case 11: r_[rt] = s < static_cast<uint64_t>(imm); break;
            case 12: r_[rt] = s & uimm; break;
            case 13: r_[rt] = s | uimm; break;
            case 14: r_[rt] = s ^ uimm; break;
            case 15: r_[rt] = sext32(uimm << 16); break;
            case 16: cop0Op(insn); break;
            case 17: cop1Op(insn); break;
            case 20: branch(s == t, target, true); break;
            case 21: branch(s != t, target, true); break;
            case 22: branch(static_cast<int64_t>(s) <= 0, target, true); break;
            case 23: branch(static_cast<int64_t>(s) > 0, target, true); break;
            case 24: case 25: r_[rt] = s + static_cast<uint64_t>(imm); break;
            case 26: case 27:  // ldl / ldr
            {
                if (!read(address & ~7u, 8, v)) break;
                const unsigned shift = (op == 26 ? (address & 7u) : 7u - (address & 7u)) * 8u;
                if (op == 26) r_[rt] = shift ? ((v << shift) | (t & ((1ull << shift) - 1))) : v;
                else r_[rt] = shift ? ((v >> shift) | (t & ~(~0ull >> shift))) : v;
                break;
            }
            case 32: if (read(address, 1, v)) r_[rt] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(v))); break;
            case 33: if (read(address, 2, v)) r_[rt] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(v))); break;
            case 34: case 38:  // lwl / lwr
            {
                if (!read(address & ~3u, 4, v)) break;
                const uint32_t w = static_cast<uint32_t>(v);
                const unsigned shift = (op == 34 ? (address & 3u) : 3u - (address & 3u)) * 8u;
                if (op == 34) r_[rt] = sext32(shift ? ((w << shift) | (t32 & ((1u << shift) - 1u))) : w);
                else r_[rt] = sext32(shift ? ((w >> shift) | (t32 & ~(0xFFFFFFFFu >> shift))) : w);
                break;
            }
            case 35: case 48: if (read(address, 4, v)) { r_[rt] = sext32(static_cast<uint32_t>(v)); if (op == 48) llbit_ = true; } break;
            case 36: if (read(address, 1, v)) r_[rt] = v; break;
            case 37: if (read(address, 2, v)) r_[rt] = v; break;
            case 39: if (read(address, 4, v)) r_[rt] = v; break;
            case 40: write(address, 1, t); break;
            case 41: write(address, 2, t); break;
            case 42: case 46:  // swl / swr
            {
                if (!read(address & ~3u, 4, v)) break;
                const uint32_t w = static_cast<uint32_t>(v);
                const unsigned shift = (op == 42 ? (address & 3u) : 3u - (address & 3u)) * 8u;
                uint32_t out;
                if (op == 42) out = shift ? ((t32 >> shift) | (w & ~(0xFFFFFFFFu >> shift))) : t32;
                else out = shift ? ((t32 << shift) | (w & ((1u << shift) - 1u))) : t32;
                write(address & ~3u, 4, out);
                break;
            }
            case 43: write(address, 4, t); break;
            case 44: case 45:  // sdl / sdr
            {
                if (!read(address & ~7u, 8, v)) break;
                const unsigned shift = (op == 44 ? (address & 7u) : 7u - (address & 7u)) * 8u;
                uint64_t out;
                if (op == 44) out = shift ? ((t >> shift) | (v & ~(~0ull >> shift))) : t;
                else out = shift ? ((t << shift) | (v & ((1ull << shift) - 1))) : t;
                write(address & ~7u, 8, out);
                break;
            }
            case 49: if (read(address, 4, v)) fSet32(rt, static_cast<uint32_t>(v)); break;
            case 52: case 55: if (read(address, 8, v)) { r_[rt] = v; if (op == 52) llbit_ = true; } break;
            case 53: if (read(address, 8, v)) fSet64(rt, v); break;
            case 56: if (llbit_) { if (write(address, 4, t)) r_[rt] = 1; } else r_[rt] = 0; break;
            case 57: write(address, 4, fGet32(rt)); break;
            case 60: if (llbit_) { if (write(address, 8, t)) r_[rt] = 1; } else r_[rt] = 0; break;
            case 61: write(address, 8, fGet64(rt)); break;
            case 63: write(address, 8, t); break;
            default: break;
            }
        }
    };
}

BootSnapshot runBootEmulation(const uint8_t* rom, size_t size, uint32_t loadAddress, int cic, uint64_t maxInstructions,
                              uint64_t stallLimit, TaskProgress* task)
{
    if (!rom || size < 0x2000) return {};
    Machine machine(rom, size);
    return machine.run(loadAddress, cic, maxInstructions, stallLimit, task);
}
