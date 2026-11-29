#include "RomAnalyzer.h"

#include <mutex>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <set>
#include <map>
#include <iterator>
#include <algorithm>

RomAnalyzer::RomAnalyzer() {}
RomAnalyzer::~RomAnalyzer() {}

void RomAnalyzer::normalizeToBigEndian(std::vector<uint8_t>& romData)
{
    if (romData.size() < 4) return;
    if (romData.at(0) == 0x37 && romData.at(1) == 0x80 && romData.at(2) == 0x40 && romData.at(3) == 0x12)
    {
        for (size_t i = 0; i + 1 < romData.size(); i += 2)
            std::swap(romData[i], romData[i + 1]);
    }
    else if (romData.at(0) == 0x40 && romData.at(1) == 0x12 && romData.at(2) == 0x37 && romData.at(3) == 0x80)
    {
        for (size_t i = 0; i + 3 < romData.size(); i += 4)
        {
            std::swap(romData[i], romData[i + 3]);
            std::swap(romData[i + 1], romData[i + 2]);
        }
    }
}

bool RomAnalyzer::detectFormat(uint8_t* data, size_t size)
{
    if (!data || size < 64) return false;
    if (*(data + 0) == 0x80 && *(data + 1) == 0x37 && *(data + 2) == 0x12 && *(data + 3) == 0x40)
    {
        header_.format = "Big Endian (.z64)";
        return true;
    }
    if (*(data + 0) == 0x37 && *(data + 1) == 0x80 && *(data + 2) == 0x40 && *(data + 3) == 0x12)
    {
        for (size_t i = 0; i + 1 < size; i += 2)
            std::swap(data[i], data[i + 1]);
        header_.format = "Byte-swapped (.v64)";
        return true;
    }
    if (*(data + 0) == 0x40 && *(data + 1) == 0x12 && *(data + 2) == 0x37 && *(data + 3) == 0x80)
    {
        for (size_t i = 0; i + 3 < size; i += 4)
        {
            std::swap(data[i], data[i + 3]);
            std::swap(data[i + 1], data[i + 2]);
        }
        header_.format = "Little Endian (.n64)";
        return true;
    }
    return false;
}

bool RomAnalyzer::readHeader(const uint8_t* data, size_t size)
{
    if (!data || size < 64) return false;
    auto readBE32Local = [&](size_t offset) -> uint32_t {
        return (static_cast<uint32_t>(data[offset]) << 24) |
               (static_cast<uint32_t>(data[offset + 1]) << 16) |
               (static_cast<uint32_t>(data[offset + 2]) << 8) |
               static_cast<uint32_t>(data[offset + 3]);
    };

    header_.entryPoint = readBE32Local(0x08);
    header_.crc1 = readBE32Local(0x10);
    header_.crc2 = readBE32Local(0x14);

    std::string rawTitle(reinterpret_cast<const char*>(data + 0x20), 20);
    while (!rawTitle.empty() && (rawTitle.back() == ' ' || rawTitle.back() == '\0')) rawTitle.pop_back();
    header_.title = rawTitle.empty() ? "UNKNOWN_N64" : rawTitle;

    std::string rawId(reinterpret_cast<const char*>(data + 0x3B), 4);
    while (!rawId.empty() && (rawId.back() == ' ' || rawId.back() == '\0')) rawId.pop_back();
    header_.gameId = rawId.empty() ? "N64X" : rawId;
    header_.size = static_cast<uint64_t>(size);
    return true;
}

bool RomAnalyzer::scanFunctions(const uint8_t* data, size_t size)
{
    functions_.clear();
    if (!data || size <= 0x1000) return false;

    auto readInstr = [&](size_t off) -> uint32_t {
        return (static_cast<uint32_t>(data[off]) << 24) |
               (static_cast<uint32_t>(data[off + 1]) << 16) |
               (static_cast<uint32_t>(data[off + 2]) << 8) |
               static_cast<uint32_t>(data[off + 3]);
    };

    uint32_t baseVram = (header_.entryPoint >= 0x80000000u && header_.entryPoint < 0x80800000u) ? header_.entryPoint : 0x80000400u;
    size_t scanLimit = (std::min)(size, static_cast<size_t>(0x401000));
    uint32_t maxVram = baseVram + static_cast<uint32_t>((scanLimit - 0x1000) & ~3ull);

        std::set<uint32_t> entries;
    // Detectar bootproc desde entry.s (LUI + ADDIU/ORI + JR $rs o JAL)
    std::vector<uint32_t> regs(32, 0);
    for (size_t i = 0; i < 32 && (0x1000 + i * 4 + 4) <= scanLimit; ++i)
    {
        uint32_t insn = readInstr(0x1000 + i * 4);
        uint32_t op = insn >> 26;
        uint32_t rs = (insn >> 21) & 0x1Fu;
        uint32_t rt = (insn >> 16) & 0x1Fu;
        uint16_t imm = static_cast<uint16_t>(insn & 0xFFFFu);
        if (op == 0x0Fu && rt > 0) regs.at(rt) = static_cast<uint32_t>(imm) << 16;
        else if ((op == 0x08u || op == 0x09u) && rt > 0) regs.at(rt) = regs.at(rs) + static_cast<int32_t>(static_cast<int16_t>(imm));
        else if (op == 0x0Du && rt > 0) regs.at(rt) = regs.at(rs) | static_cast<uint32_t>(imm);
        else if (op == 0x03u)
        {
            uint32_t tgt = (header_.entryPoint & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
            if (tgt >= baseVram && tgt < maxVram) { entries.insert(tgt); break; }
        }
        else if (op == 0u && (insn & 0x3Fu) == 0x08u)
        {
            uint32_t tgt = regs.at(rs);
            if (tgt >= baseVram && tgt < maxVram) { entries.insert(tgt); break; }
        }
    }
    for (size_t offset = 0x1000; offset + 4 <= scanLimit; offset += 4)
    {
        uint32_t instr = readInstr(offset);
        uint32_t vram = baseVram + static_cast<uint32_t>(offset - 0x1000);
        if ((instr & 0xFFFF0000u) == 0x27BD0000u && (instr & 0x8000u) != 0)
        {
            if (vram >= baseVram) entries.insert(vram);
        }
        if ((instr >> 26) == 3u)
        {
            uint32_t target = (baseVram & 0xF0000000u) | ((instr & 0x03FFFFFFu) << 2);
            if (target >= baseVram && target < maxVram) entries.insert(target);
        }
    }

    std::vector<uint32_t> sorted(entries.begin(), entries.end());
    for (size_t i = 0; i < sorted.size(); ++i)
    {
        uint32_t start = sorted[i];
        uint32_t hardLimit = (i + 1 < sorted.size()) ? sorted[i + 1] : (std::min)(start + 0x2000u, maxVram);
        if (hardLimit <= start) continue;

        uint32_t funcEnd = 0;
        for (uint32_t cur = start; cur + 4 <= hardLimit; cur += 4)
        {
            size_t off = 0x1000 + static_cast<size_t>(cur - baseVram);
            if (off + 4 > scanLimit) break;
            if (readInstr(off) == 0x03E00008u)
            {
                funcEnd = (std::min)(cur + 8, hardLimit);
                break;
            }
        }
        if (funcEnd == 0 || funcEnd <= start) continue;

        // Verificar que ningun branch o jump salte fuera de [start, funcEnd)
        bool hasOutBranch = false;
        for (uint32_t cur = start; cur + 4 <= funcEnd; cur += 4)
        {
            size_t off = 0x1000 + static_cast<size_t>(cur - baseVram);
            uint32_t instr = readInstr(off);
            uint32_t op = (instr >> 26) & 0x3Fu;

            bool isBranch = (op >= 0x04 && op <= 0x07) ||
                            (op >= 0x14 && op <= 0x17) ||
                            (op == 0x01) ||
                            (op == 0x11 && ((instr >> 21) & 0x1Fu) == 0x08);
            if (isBranch)
            {
                int16_t imm = static_cast<int16_t>(instr & 0xFFFFu);
                uint32_t target = cur + 4 + (static_cast<int32_t>(imm) << 2);
                if (target < start || target >= funcEnd)
                {
                    hasOutBranch = true;
                    break;
                }
            }
            if (op == 0x02) // J target
            {
                uint32_t target = (cur & 0xF0000000u) | ((instr & 0x03FFFFFFu) << 2);
                if (target < start || target >= funcEnd)
                {
                    hasOutBranch = true;
                    break;
                }
            }
        }
        if (hasOutBranch) continue;

        std::ostringstream nameSs;
        nameSs << "func_" << std::hex << std::nouppercase << start;
        functions_.push_back({ nameSs.str(), start, funcEnd - start });
    }

    return !functions_.empty();
}

bool RomAnalyzer::loadRom(const std::string& filePath)
{
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return false;
    std::streamsize fileSize = file.tellg();
    if (fileSize < 64) return false;
    file.seekg(0, std::ios::beg);
    romData_.resize(static_cast<size_t>(fileSize));
    if (!file.read(reinterpret_cast<char*>(romData_.data()), fileSize)) return false;

    filePath_ = filePath;
    if (!detectFormat(romData_.data(), romData_.size())) return false;
    if (!readHeader(romData_.data(), romData_.size())) return false;
    scanFunctions(romData_.data(), romData_.size());
    return true;
}

namespace
{
    // Segunda pasada: funciones que la deteccion por prologo/primer `jr ra` pierde:
    //  - destinos de JAL descartados porque tienen retornos tempranos;
    //  - funciones (hoja o no) que solo se alcanzan a traves de tablas de punteros.
    struct CodeRange { uint32_t vramStart; uint32_t textEnd; size_t romStart; };
    // Limites de .text especificos de SM64 US
    const CodeRange kSm64Main{ 0x80246000u, 0x8032D560u, 0x1000 };
    const CodeRange kSm64Engine{ 0x80378800u, 0x8038B8A0u, 0x000F5580 };
    // Segmento cargado en 0x8016F000: menu (callbacks geo de la intro, selector de archivos y de estrellas)
    // y, desde 0x80177710, goddard (cabeza de Mario). La seccion incluye ademas sus datos y tablas de saltos.
    const CodeRange kSm64Menu{ 0x8016F000u, 0x801A7830u, 0x0021F4C0 };
    const uint32_t kSm64MenuSectionSize = 0x4A9E0u;

    // `known` (vram -> size) son las funciones ya exportadas; no se modifican.
    // Devuelve pares {vram, size} de las funciones nuevas.
    std::vector<std::pair<uint32_t, uint32_t>> findMissingFunctions(
        const std::vector<uint8_t>& rom, const CodeRange& range, const std::vector<CodeRange>& callers,
        const std::map<uint32_t, uint32_t>& known)
    {
        constexpr uint32_t kJrRa = 0x03E00008u;
        const uint32_t lo = range.vramStart, hi = range.textEnd;
        std::vector<std::pair<uint32_t, uint32_t>> found;
        if (hi <= lo || range.romStart + (hi - lo) > rom.size()) return found;

        auto romWord = [&](size_t off) -> uint32_t {
            return (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                   (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
        };
        auto word = [&](uint32_t vram) { return romWord(range.romStart + (vram - lo)); };
        auto signExt = [](uint32_t insn) { return static_cast<int32_t>(static_cast<int16_t>(insn & 0xFFFFu)); };
        auto branchTarget = [&](uint32_t insn, uint32_t vram, uint32_t& target) {
            const uint32_t op = insn >> 26;
            const bool isBranch = (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01 ||
                                  (op == 0x11 && ((insn >> 21) & 0x1Fu) == 0x08);
            if (isBranch) target = vram + 4 + static_cast<uint32_t>(signExt(insn) * 4);
            return isBranch;
        };
        // Fin real: primer `jr ra` (o `j`) que ningun salto condicional anterior rebasa. 0 = no encontrado
        auto functionEnd = [&](uint32_t start) -> uint32_t {
            uint32_t farthest = start, target = 0;
            for (uint32_t cur = start; cur + 4 <= hi; cur += 4)
            {
                const uint32_t insn = word(cur);
                if (branchTarget(insn, cur, target)) farthest = (std::max)(farthest, target);
                if ((insn == kJrRa || (insn >> 26) == 0x02) && cur >= farthest) return cur + 8;
            }
            return 0;
        };

        // Direcciones ya cubiertas por funciones conocidas (hasta su fin real, sin pisar la siguiente)
        std::vector<bool> covered((hi - lo) / 4, false);
        for (auto it = known.begin(); it != known.end(); ++it)
        {
            const uint32_t start = it->first;
            if (start < lo || start >= hi) continue;
            auto nextIt = std::next(it);
            const uint32_t next = (nextIt != known.end() && nextIt->first < hi) ? nextIt->first : hi;
            const uint32_t declared = start + it->second;
            const uint32_t real = functionEnd(start);
            const uint32_t end = (std::max)(declared, (std::min)(real ? real : declared, next));
            for (uint32_t a = start; a < end && a < hi; a += 4) covered[(a - lo) / 4] = true;
        }

        // Referencias: palabras de 32 bits en toda la ROM y pares lui + addiu/ori en el codigo
        std::set<uint32_t> refs;
        auto addRef = [&](uint32_t v) { if (v >= lo && v < hi && (v & 3u) == 0) refs.insert(v); };
        for (size_t off = 0x1000; off + 4 <= rom.size(); off += 4) addRef(romWord(off));
        uint32_t hiRegs[32] = {};
        bool hiSet[32] = {};
        // En todas las secciones: una puede construir punteros a funciones de otra
        for (const CodeRange& c : callers)
        {
            for (uint32_t a = c.vramStart; a + 4 <= c.textEnd; a += 4)
            {
                const uint32_t insn = romWord(c.romStart + (a - c.vramStart));
                const uint32_t op = insn >> 26, rs = (insn >> 21) & 0x1Fu, rt = (insn >> 16) & 0x1Fu;
                if (op == 0x0F) { hiRegs[rt] = insn << 16; hiSet[rt] = true; }
                else if (op == 0x09 && hiSet[rs]) addRef(hiRegs[rs] + static_cast<uint32_t>(signExt(insn)));
                else if (op == 0x0D && hiSet[rs]) addRef(hiRegs[rs] + (insn & 0xFFFFu));
            }
        }

        // La candidata debe venir justo despues de un retorno (admitiendo relleno de ceros)
        auto afterReturn = [&](uint32_t p) {
            uint32_t a = p - 4;
            while (a >= lo + 4 && word(a) == 0 && word(a - 4) != kJrRa) a -= 4;
            return a >= lo + 4 && word(a - 4) == kJrRa;
        };

        // Destinos de JAL desde cualquier seccion de codigo
        std::set<uint32_t> calls;
        for (const CodeRange& c : callers)
        {
            for (uint32_t a = c.vramStart; a + 4 <= c.textEnd; a += 4)
            {
                const uint32_t insn = romWord(c.romStart + (a - c.vramStart));
                if ((insn >> 26) != 0x03) continue;
                const uint32_t target = 0x80000000u | ((insn & 0x03FFFFFFu) << 2);
                if (target >= lo && target < hi) calls.insert(target);
            }
        }

        // Funciones de hardware (cop0, cache, registros RCP 0xA4xxxxxx): se dejan al HLE
        auto touchesHardware = [&](uint32_t from, uint32_t to) {
            for (uint32_t a = from; a < to; a += 4)
            {
                const uint32_t insn = word(a), op = insn >> 26;
                if (op == 0x10 || op == 0x2F) return true;
                if (op == 0x0F && (insn & 0xFF00u) == 0xA400u) return true;
            }
            return false;
        };

        std::set<uint32_t> candidates(calls);
        candidates.insert(refs.begin(), refs.end());
        uint32_t lastEnd = lo;
        for (uint32_t p : candidates)
        {
            if (known.count(p) || word(p) == 0) continue;
            const bool called = calls.count(p) != 0;
            // Un puntero solo es creible si cae fuera de lo conocido y justo despues de un retorno
            if (!called && (p < lastEnd || covered[(p - lo) / 4] || !afterReturn(p))) continue;
            const uint32_t end = functionEnd(p);
            if (end == 0 || end > hi || touchesHardware(p, end)) continue;

            const bool hasFrame = (word(p) >> 16) == 0x27BDu && (word(p) & 0x8000u) != 0;
            bool valid = true, hasBound = false;
            for (uint32_t a = p; valid && a < end; a += 4)
            {
                const uint32_t insn = word(a), op = insn >> 26, funct = insn & 0x3Fu;
                uint32_t target = 0;
                // Sin llamada directa ni prologo, solo se admite una funcion hoja estricta
                if (!called && !hasFrame && (op == 0x02 || op == 0x03 || (op == 0 && funct == 0x09))) valid = false;
                else if (op == 0x0B) hasBound = true;                                           // sltiu
                else if (!called && op == 0 && funct == 0x08 && insn != kJrRa)
                {
                    // `jr reg` solo se admite como tabla de saltos de un switch: sltiu ... lw reg; [nop]; jr reg
                    uint32_t prev = (a > p) ? word(a - 4) : 0;
                    if (prev == 0 && a >= p + 8) prev = word(a - 8);  // hueco de carga que deja IDO
                    valid = hasBound && (prev >> 26) == 0x23 && ((prev >> 16) & 0x1Fu) == ((insn >> 21) & 0x1Fu);
                }
                else if (branchTarget(insn, a, target) && (target < p || target >= end)) valid = false;
            }
            if (!valid) continue;

            found.push_back({ p, end - p });
            if (!called) lastEnd = end;
        }
        return found;
    }

    void writeFunctionEntry(std::ofstream& out, uint32_t vram, uint32_t size)
    {
        out << "    { name = \"func_" << std::hex << std::nouppercase << vram
            << "\", vram = 0x" << vram << ", size = 0x" << size << std::dec << " },\n";
    }
}

std::vector<std::pair<uint32_t, uint32_t>> RomAnalyzer::codeRanges() const
{
    if (header_.gameId.rfind("NSME", 0) != 0) return {};
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (const CodeRange& r : { kSm64Main, kSm64Engine, kSm64Menu }) ranges.push_back({ r.vramStart, r.textEnd });
    return ranges;
}

bool RomAnalyzer::exportToml(const std::string& outputPath) const
{
    if (functions_.empty()) return false;
    std::ofstream out(outputPath, std::ios::trunc);
    if (!out.is_open()) return false;

    uint32_t baseVram = (header_.entryPoint >= 0x80000000u && header_.entryPoint < 0x80800000u) ? header_.entryPoint : 0x80000400u;
    uint64_t sectionSize = (header_.size > 0x1000) ? ((header_.size - 0x1000) & ~3ull) : 0;

    out << "[[section]]\n";
    out << "rom = 0x1000\n";
    out << "vram = 0x" << std::hex << baseVram << std::dec << "\n";
    out << "size = 0x" << std::hex << sectionSize << std::dec << "\n";
    out << "name = \".text\"\n\n";
    out << "functions = [\n";

    for (const auto& func : functions_)
    {
        if (func.vramAddress < 0x80001000u) continue;
        if (header_.gameId.rfind("NSM", 0) == 0 && func.vramAddress >= 0x80378800u) continue;
        out << "    { name = \"" << func.name << "\", vram = 0x"
            << std::hex << func.vramAddress << ", size = 0x"
            << func.size << std::dec << " },\n";
    }
    if (header_.gameId.rfind("NSM", 0) == 0 && std::none_of(functions_.begin(), functions_.end(), [](const FunctionInfo& f) { return f.vramAddress == 0x80248824u; })) out << "    { name = \"func_80248824\", vram = 0x80248824, size = 0x140 },\n";
    const bool isSm64Us = header_.gameId.rfind("NSME", 0) == 0 && baseVram == 0x80246000u && romData_.size() >= 0x00108A10;
    if (isSm64Us)
    {
        std::map<uint32_t, uint32_t> known;
        for (const auto& func : functions_)
            if (func.vramAddress >= 0x80001000u && func.vramAddress < 0x80378800u) known[func.vramAddress] = func.size;
        known[0x80248824u] = 0x140u;
        for (const auto& fn : findMissingFunctions(romData_, kSm64Main, { kSm64Main, kSm64Engine, kSm64Menu }, known))
            writeFunctionEntry(out, fn.first, fn.second);
    }
    out << "]\n";

    // Seccion overlay .engine de Super Mario 64 (rom=0x000F5580 -> vram=0x80378800, size=0x13490)
    if (header_.gameId.rfind("NSM", 0) == 0 && romData_.size() >= 0x00108A10)
    {
        auto readInstrOv = [&](size_t off) -> uint32_t {
            return (static_cast<uint32_t>(romData_[off]) << 24) |
                   (static_cast<uint32_t>(romData_[off + 1]) << 16) |
                   (static_cast<uint32_t>(romData_[off + 2]) << 8) |
                   static_cast<uint32_t>(romData_[off + 3]);
        };
        const size_t ovRomStart = 0x000F5580;
        const size_t ovSize = 0x00013490;
        const uint32_t ovVramStart = 0x80378800u;
        const uint32_t ovVramEnd = ovVramStart + static_cast<uint32_t>(ovSize);

        std::set<uint32_t> ovEntries;
        ovEntries.insert(ovVramStart);
        for (size_t off = ovRomStart; off + 4 <= ovRomStart + ovSize; off += 4)
        {
            uint32_t insn = readInstrOv(off);
            uint32_t v = ovVramStart + static_cast<uint32_t>(off - ovRomStart);
            if ((insn & 0xFFFF0000u) == 0x27BD0000u && (insn & 0x8000u) != 0) ovEntries.insert(v);
            if ((insn >> 26) == 3u)
            {
                uint32_t tgt = 0x80000000u | ((insn & 0x03FFFFFFu) << 2);
                if (tgt >= ovVramStart && tgt < ovVramEnd) ovEntries.insert(tgt);
            }
        }

        out << "\n[[section]]\n";
        out << "rom = 0x" << std::hex << ovRomStart << std::dec << "\n";
        out << "vram = 0x" << std::hex << ovVramStart << std::dec << "\n";
        out << "size = 0x" << std::hex << ovSize << std::dec << "\n";
        out << "name = \".engine\"\n\n";
        out << "functions = [\n";

        std::vector<uint32_t> ovSorted(ovEntries.begin(), ovEntries.end());
        std::map<uint32_t, uint32_t> ovKnown;
        for (size_t i = 0; i < ovSorted.size(); ++i)
        {
            uint32_t s = ovSorted[i];
            uint32_t hard = (i + 1 < ovSorted.size()) ? ovSorted[i + 1] : ovVramEnd;
            uint32_t fEnd = hard;
            bool returned = false;
            for (uint32_t cur = s; cur + 4 <= hard; cur += 4)
            {
                size_t off = ovRomStart + static_cast<size_t>(cur - ovVramStart);
                if (readInstrOv(off) == 0x03E00008u) { fEnd = (std::min)(cur + 8, hard); returned = true; break; }
            }
            // Un `addiu sp` que no es la primera instruccion parte la funcion en dos: seguir hasta su retorno
            for (uint32_t cur = hard; isSm64Us && !returned && cur + 8 <= ovVramEnd; cur += 4)
            {
                size_t off = ovRomStart + static_cast<size_t>(cur - ovVramStart);
                if (readInstrOv(off) == 0x03E00008u) { fEnd = cur + 8; returned = true; }
            }
            if (fEnd > s)
            {
                out << "    { name = \"func_" << std::hex << std::nouppercase << s
                    << "\", vram = 0x" << s << ", size = 0x" << (fEnd - s) << std::dec << " },\n";
                ovKnown[s] = fEnd - s;
            }
        }
        if (isSm64Us)
        {
            for (const auto& fn : findMissingFunctions(romData_, kSm64Engine, { kSm64Main, kSm64Engine, kSm64Menu }, ovKnown))
                writeFunctionEntry(out, fn.first, fn.second);
        }
        out << "]\n";
    }
    if (header_.gameId.rfind("NSME", 0) == 0 && romData_.size() >= kSm64Menu.romStart + kSm64MenuSectionSize)
    {
        out << "\n[[section]]\n" << "rom = 0x" << std::hex << kSm64Menu.romStart << "\nvram = 0x" << kSm64Menu.vramStart
            << "\nsize = 0x" << kSm64MenuSectionSize << std::dec << "\nname = \".menu\"\n\nfunctions = [\n";
        for (const auto& fn : findMissingFunctions(romData_, kSm64Menu, { kSm64Menu, kSm64Main, kSm64Engine }, {}))
            writeFunctionEntry(out, fn.first, fn.second);
        out << "]\n";
    }
    out.close();
    return true;
}





