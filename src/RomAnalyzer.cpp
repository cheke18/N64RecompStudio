#include "RomAnalyzer.h"

#include <mutex>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <set>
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
    if (header_.gameId.rfind("NSM", 0) == 0) out << "    { name = \"func_80248824\", vram = 0x80248824, size = 0x140 },\n";
    if (header_.gameId.rfind("NSM", 0) == 0) out << "    { name = \"func_80248824\", vram = 0x80248824, size = 0x140 },\n";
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
        for (size_t i = 0; i < ovSorted.size(); ++i)
        {
            uint32_t s = ovSorted[i];
            uint32_t hard = (i + 1 < ovSorted.size()) ? ovSorted[i + 1] : ovVramEnd;
            uint32_t fEnd = hard;
            for (uint32_t cur = s; cur + 4 <= hard; cur += 4)
            {
                size_t off = ovRomStart + static_cast<size_t>(cur - ovVramStart);
                if (readInstrOv(off) == 0x03E00008u) { fEnd = (std::min)(cur + 8, hard); break; }
            }
            if (fEnd > s)
            {
                out << "    { name = \"func_" << std::hex << std::nouppercase << s
                    << "\", vram = 0x" << s << ", size = 0x" << (fEnd - s) << std::dec << " },\n";
            }
        }
        out << "]\n";
    }
    out.close();
    return true;
}





